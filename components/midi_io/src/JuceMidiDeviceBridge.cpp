#include "loop_rigger/midi_io/MidiDeviceBridge.h"

#include "loop_rigger/midi_io/MidiMessageCodec.h"

#include <juce_audio_devices/juce_audio_devices.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <utility>

namespace loop_rigger::midi_io {
namespace {

constexpr std::size_t kInputQueueCapacity = 256;

std::vector<MidiDeviceInfo> convertDevices(const juce::Array<juce::MidiDeviceInfo>& devices)
{
    std::vector<MidiDeviceInfo> result;
    result.reserve(static_cast<std::size_t>(devices.size()));
    for (const auto& device : devices) {
        result.push_back({device.identifier.toStdString(), device.name.toStdString()});
    }
    return result;
}

class JuceMidiDeviceBridge final : public MidiDeviceBridge,
                                   private juce::MidiInputCallback {
public:
    std::vector<MidiDeviceInfo> availableInputs() const override
    {
        return convertDevices(juce::MidiInput::getAvailableDevices());
    }

    std::vector<MidiDeviceInfo> availableOutputs() const override
    {
        return convertDevices(juce::MidiOutput::getAvailableDevices());
    }

    bool open(const std::string& inputIdentifier, const std::string& outputIdentifier) override
    {
        if (input_ && input_->getIdentifier().toStdString() != inputIdentifier) {
            input_->stop();
            input_.reset();
            inputName_.clear();
        }
        if (output_ && output_->getIdentifier().toStdString() != outputIdentifier) {
            output_.reset();
            outputName_.clear();
        }
        lastError_.clear();
        if (!input_) {
        readIndex_.store(writeIndex_.load(std::memory_order_acquire), std::memory_order_release);
        callbackMessages_.store(0, std::memory_order_relaxed);
        decodedMessages_.store(0, std::memory_order_relaxed);
        unsupportedMessages_.store(0, std::memory_order_relaxed);
        lastMessage_.store(0, std::memory_order_relaxed);
        droppedInputEvents_.store(0, std::memory_order_relaxed);
        }

        if (!input_ && !inputIdentifier.empty()) {
            input_ = juce::MidiInput::openDevice(juce::String(inputIdentifier), this);
            if (input_ == nullptr) {
                lastError_ = "could not open MIDI input";
            } else {
                inputName_ = input_->getName().toStdString();
                input_->start();
            }
        }

        if (!output_ && !outputIdentifier.empty()) {
            output_ = juce::MidiOutput::openDevice(juce::String(outputIdentifier));
            if (output_ == nullptr) {
                lastError_ += " could not open MIDI output";
            } else {
                outputName_ = output_->getName().toStdString();
            }
        }

        return lastError_.empty() && (input_ != nullptr || output_ != nullptr);
    }

    void close() override
    {
        if (input_ != nullptr) {
            input_->stop();
        }
        input_.reset();
        output_.reset();
        inputName_.clear();
        outputName_.clear();
        readIndex_.store(writeIndex_.load(std::memory_order_acquire), std::memory_order_release);
    }

    void setInputAvailableCallback(std::function<void()> callback) override
    {
        inputAvailableCallback_ = std::move(callback);
    }

    bool popInput(control::MidiEvent& event) noexcept override
    {
        const auto read = readIndex_.load(std::memory_order_relaxed);
        if (read == writeIndex_.load(std::memory_order_acquire)) {
            return false;
        }
        event = inputQueue_[read];
        readIndex_.store(nextIndex(read), std::memory_order_release);
        return true;
    }

    bool send(const control::MidiBinding& binding, int value) override
    {
        if (output_ == nullptr) {
            return false;
        }
        const auto packet = encodeMidiPacket(binding, value);
        output_->sendMessageNow(juce::MidiMessage(packet.data(), static_cast<int>(packet.size())));
        return true;
    }

    std::string inputName() const override { return inputName_; }
    std::string outputName() const override { return outputName_; }
    std::string lastError() const override { return lastError_; }
    MidiInputDiagnostics inputDiagnostics() const noexcept override
    {
        return {
            callbackMessages_.load(std::memory_order_relaxed),
            decodedMessages_.load(std::memory_order_relaxed),
            unsupportedMessages_.load(std::memory_order_relaxed),
            lastMessage_.load(std::memory_order_relaxed),
        };
    }
    std::uint64_t droppedInputEvents() const noexcept override { return droppedInputEvents_.load(); }

private:
    static std::size_t nextIndex(std::size_t index) noexcept
    {
        return (index + 1) % kInputQueueCapacity;
    }

    void handleIncomingMidiMessage(juce::MidiInput*, const juce::MidiMessage& message) override
    {
        const auto* data = message.getRawData();
        const auto size = message.getRawDataSize();
        callbackMessages_.fetch_add(1, std::memory_order_relaxed);
        if (data != nullptr) {
            const auto first = size > 0 ? static_cast<std::uint32_t>(data[0]) : 0U;
            const auto second = size > 1 ? static_cast<std::uint32_t>(data[1]) : 0U;
            const auto third = size > 2 ? static_cast<std::uint32_t>(data[2]) : 0U;
            const auto packedSize = static_cast<std::uint32_t>(std::min(size, 255));
            lastMessage_.store((packedSize << 24U) | (first << 16U) | (second << 8U) | third,
                               std::memory_order_relaxed);
        }
        if (data == nullptr || size < 3) {
            unsupportedMessages_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const auto event = decodeMidiPacket({data[0], data[1], data[2]});
        if (!event.has_value()) {
            unsupportedMessages_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        decodedMessages_.fetch_add(1, std::memory_order_relaxed);

        const auto write = writeIndex_.load(std::memory_order_relaxed);
        const auto next = nextIndex(write);
        if (next == readIndex_.load(std::memory_order_acquire)) {
            droppedInputEvents_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        inputQueue_[write] = event.value();
        writeIndex_.store(next, std::memory_order_release);
        if (inputAvailableCallback_) {
            inputAvailableCallback_();
        }
    }

    std::array<control::MidiEvent, kInputQueueCapacity> inputQueue_{};
    std::atomic<std::size_t> readIndex_{0};
    std::atomic<std::size_t> writeIndex_{0};
    std::atomic<std::uint64_t> callbackMessages_{0};
    std::atomic<std::uint64_t> decodedMessages_{0};
    std::atomic<std::uint64_t> unsupportedMessages_{0};
    std::atomic<std::uint32_t> lastMessage_{0};
    std::atomic<std::uint64_t> droppedInputEvents_{0};
    std::unique_ptr<juce::MidiInput> input_;
    std::unique_ptr<juce::MidiOutput> output_;
    std::string inputName_;
    std::string outputName_;
    std::string lastError_;
    std::function<void()> inputAvailableCallback_;
};

} // namespace

std::unique_ptr<MidiDeviceBridge> makeJuceMidiDeviceBridge()
{
    return std::make_unique<JuceMidiDeviceBridge>();
}

} // namespace loop_rigger::midi_io
