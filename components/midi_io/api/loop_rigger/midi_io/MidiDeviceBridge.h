#pragma once

#include "loop_rigger/control/ControlMapping.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace loop_rigger::midi_io {

struct MidiDeviceInfo {
    std::string identifier;
    std::string name;
};

struct MidiInputDiagnostics {
    std::uint64_t callbackMessages = 0;
    std::uint64_t decodedMessages = 0;
    std::uint64_t unsupportedMessages = 0;
    std::uint32_t lastMessage = 0;
};

class MidiDeviceBridge {
public:
    virtual ~MidiDeviceBridge() = default;

    virtual std::vector<MidiDeviceInfo> availableInputs() const = 0;
    virtual std::vector<MidiDeviceInfo> availableOutputs() const = 0;
    virtual bool open(const std::string& inputIdentifier, const std::string& outputIdentifier) = 0;
    virtual void close() = 0;
    virtual void setInputAvailableCallback(std::function<void()> callback) = 0;

    // JUCE's MIDI callback is the only producer; the message thread is the only consumer.
    virtual bool popInput(control::MidiEvent& event) noexcept = 0;
    virtual bool send(const control::MidiBinding& binding, int value) = 0;

    virtual std::string inputName() const = 0;
    virtual std::string outputName() const = 0;
    virtual std::string lastError() const = 0;
    virtual MidiInputDiagnostics inputDiagnostics() const noexcept = 0;
    virtual std::uint64_t droppedInputEvents() const noexcept = 0;
};

std::unique_ptr<MidiDeviceBridge> makeJuceMidiDeviceBridge();

} // namespace loop_rigger::midi_io
