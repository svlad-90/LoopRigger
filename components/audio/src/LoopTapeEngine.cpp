#include "loop_rigger/audio/LoopTapeEngine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace loop_rigger::audio {

namespace {

struct LoopTape {
    std::vector<float> left;
    std::vector<float> right;
    std::vector<bool> written;
    int lengthSamples = 0;
    int lengthBars = 0;
    int recordedSamples = 0;
    bool hasAudio = false;
};

float clampSample(float value) noexcept
{
    return std::clamp(value, -1.0F, 1.0F);
}

int loopLengthSamples(int sampleLengthBars, float bpm, double sampleRate)
{
    constexpr auto beatsPerBar = 4.0;
    const auto seconds = static_cast<double>(std::max(1, sampleLengthBars))
        * beatsPerBar * 60.0 / std::max(1.0F, bpm);
    return std::max(1, static_cast<int>(std::round(seconds * sampleRate)));
}

bool isRecording(core::TrackState state) noexcept
{
    return state == core::TrackState::Recording || state == core::TrackState::Resampling;
}

void clearTapeMetadata(LoopTape& tape) noexcept
{
    tape.lengthSamples = 0;
    tape.lengthBars = 0;
    tape.recordedSamples = 0;
    tape.hasAudio = false;
}

enum class PreparedState : std::uint8_t {
    Free,
    Preparing,
    Ready,
    Consuming
};

static_assert(std::atomic<PreparedState>::is_always_lock_free);

struct TrackStorage {
    LoopTape active;
    LoopTape prepared;
    std::atomic<PreparedState> preparedState{PreparedState::Free};
    bool acceptingRecording = false;
};

bool takePreparedTape(TrackStorage& storage, int lengthBars) noexcept
{
    auto expected = PreparedState::Ready;
    if (!storage.preparedState.compare_exchange_strong(
            expected,
            PreparedState::Consuming,
            std::memory_order_acquire,
            std::memory_order_relaxed)) {
        return false;
    }

    const auto matches = storage.prepared.lengthBars == lengthBars
        && storage.prepared.lengthSamples > 0;
    if (matches) {
        using std::swap;
        swap(storage.active, storage.prepared);
    }
    storage.preparedState.store(PreparedState::Free, std::memory_order_release);
    return matches;
}

void discardPreparedTape(TrackStorage& storage) noexcept
{
    auto expected = PreparedState::Ready;
    if (storage.preparedState.compare_exchange_strong(
            expected,
            PreparedState::Consuming,
            std::memory_order_acquire,
            std::memory_order_relaxed)) {
        storage.preparedState.store(PreparedState::Free, std::memory_order_release);
    }
}

StereoFrame writeTapeSample(
    LoopTape& tape,
    int absoluteSample,
    StereoFrame input,
    float inputGain) noexcept
{
    if (tape.lengthSamples <= 0) {
        return {input.left * inputGain, input.right * inputGain};
    }
    const auto normalizedSample = absoluteSample >= 0 ? absoluteSample : 0;
    const auto tapeIndex = normalizedSample % tape.lengthSamples;
    const auto position = static_cast<std::size_t>(tapeIndex);
    const auto left = input.left * inputGain;
    const auto right = input.right * inputGain;
    if (tape.written[position]) {
        tape.left[position] = clampSample(tape.left[position] + left);
        tape.right[position] = clampSample(tape.right[position] + right);
    } else {
        tape.left[position] = left;
        tape.right[position] = right;
        tape.written[position] = true;
        ++tape.recordedSamples;
        tape.hasAudio = true;
    }
    return {tape.left[position], tape.right[position]};
}

void seedRecordingFromHistory(
    TrackStorage& storage,
    const RecordingSyncContext& context) noexcept
{
    if (!storage.acceptingRecording || context.inputHistory == nullptr
        || context.preRollSamples <= 0 || context.currentTransportSample <= 0) {
        return;
    }

    const auto availableBeforeBlock = std::max(
        0,
        context.inputHistory->historySize() - context.inputHistory->currentBlockSize());
    const auto sampleCount = std::min({
        context.preRollSamples,
        availableBeforeBlock,
        context.currentTransportSample
    });
    const auto firstTransportSample = context.currentTransportSample - sampleCount;
    for (int offset = 0; offset < sampleCount; ++offset) {
        const auto samplesBeforeStart = sampleCount - offset;
        writeTapeSample(
            storage.active,
            firstTransportSample + offset,
            context.inputHistory->frameBeforeCurrentBlock(samplesBeforeStart),
            context.inputGain);
    }
}

} // namespace

struct LoopTapeEngine::Impl {
    std::array<std::array<TrackStorage, core::kTracksPerLooper>, core::kLoopers> tracks;
    std::array<std::array<core::TrackState, core::kTracksPerLooper>, core::kLoopers> previousStates{};
};

LoopTapeEngine::LoopTapeEngine()
    : impl_(std::make_unique<Impl>())
{
}

LoopTapeEngine::~LoopTapeEngine() = default;
LoopTapeEngine::LoopTapeEngine(LoopTapeEngine&&) noexcept = default;
LoopTapeEngine& LoopTapeEngine::operator=(LoopTapeEngine&&) noexcept = default;

void LoopTapeEngine::reset()
{
    impl_ = std::make_unique<Impl>();
}

bool LoopTapeEngine::prepareRecording(const RecordingPreparation& preparation)
{
    if (preparation.looperIndex < 0 || preparation.looperIndex >= core::kLoopers
        || preparation.trackIndex < 0 || preparation.trackIndex >= core::kTracksPerLooper
        || preparation.lengthBars <= 0 || preparation.bpm <= 0.0F
        || preparation.sampleRate <= 0.0) {
        return false;
    }

    auto& storage = impl_->tracks[preparation.looperIndex][preparation.trackIndex];
    auto state = storage.preparedState.load(std::memory_order_acquire);
    while (state == PreparedState::Free || state == PreparedState::Ready) {
        if (storage.preparedState.compare_exchange_weak(
                state,
                PreparedState::Preparing,
                std::memory_order_acquire,
                std::memory_order_relaxed)) {
            try {
                auto& tape = storage.prepared;
                tape.lengthBars = preparation.lengthBars;
                tape.lengthSamples = loopLengthSamples(
                    preparation.lengthBars,
                    preparation.bpm,
                    preparation.sampleRate);
                tape.left.assign(static_cast<std::size_t>(tape.lengthSamples), 0.0F);
                tape.right.assign(static_cast<std::size_t>(tape.lengthSamples), 0.0F);
                tape.written.assign(static_cast<std::size_t>(tape.lengthSamples), false);
                tape.recordedSamples = 0;
                tape.hasAudio = false;
                storage.preparedState.store(PreparedState::Ready, std::memory_order_release);
                return true;
            } catch (...) {
                clearTapeMetadata(storage.prepared);
                storage.preparedState.store(PreparedState::Free, std::memory_order_release);
                return false;
            }
        }
    }
    return false;
}

void LoopTapeEngine::reclaimUnusedStorage()
{
    for (auto& looper : impl_->tracks) {
        for (auto& storage : looper) {
            auto expected = PreparedState::Free;
            if (!storage.preparedState.compare_exchange_strong(
                    expected,
                    PreparedState::Preparing,
                    std::memory_order_acquire,
                    std::memory_order_relaxed)) {
                continue;
            }
            storage.prepared = {};
            storage.preparedState.store(PreparedState::Free, std::memory_order_release);
        }
    }
}

void LoopTapeEngine::synchronize(
    const RealtimeAudioState& state,
    RecordingSyncContext context) noexcept
{
    for (int looper = 0; looper < core::kLoopers; ++looper) {
        for (int track = 0; track < core::kTracksPerLooper; ++track) {
            const auto previous = impl_->previousStates[looper][track];
            const auto& trackState = state.loopers[looper].tracks[track];
            const auto current = trackState.state;
            auto& storage = impl_->tracks[looper][track];
            auto& tape = storage.active;

            if (isRecording(current)) {
                const auto startedRecording = !isRecording(previous);
                if (!isRecording(previous)) {
                    storage.acceptingRecording = false;
                }
                const auto canOverdub = tape.hasAudio
                    && tape.lengthBars == trackState.sampleLengthBars
                    && tape.lengthSamples > 0;
                if (!storage.acceptingRecording && canOverdub) {
                    storage.acceptingRecording = true;
                    discardPreparedTape(storage);
                } else if (!storage.acceptingRecording) {
                    storage.acceptingRecording = takePreparedTape(storage, trackState.sampleLengthBars);
                }
                if (startedRecording) {
                    seedRecordingFromHistory(storage, context);
                }
            } else if (current == core::TrackState::Playing && isRecording(previous)) {
                tape.hasAudio = tape.recordedSamples > 0;
                storage.acceptingRecording = false;
            } else if (current == core::TrackState::Empty) {
                clearTapeMetadata(tape);
                storage.acceptingRecording = false;
                discardPreparedTape(storage);
            }

            impl_->previousStates[looper][track] = current;
        }
    }
}

StereoFrame LoopTapeEngine::processTrackSample(
    const TrackAudioState& trackState,
    int looperIndex,
    int trackIndex,
    int absoluteSample,
    StereoFrame input,
    float inputGain) noexcept
{
    if (looperIndex < 0 || looperIndex >= core::kLoopers
        || trackIndex < 0 || trackIndex >= core::kTracksPerLooper) {
        return {};
    }

    auto& storage = impl_->tracks[looperIndex][trackIndex];
    auto& tape = storage.active;
    if (isRecording(trackState.state) && !storage.acceptingRecording) {
        return {input.left * inputGain, input.right * inputGain};
    }
    if (tape.lengthSamples <= 0) {
        return isRecording(trackState.state)
            ? StereoFrame{input.left * inputGain, input.right * inputGain}
            : StereoFrame{};
    }

    const auto normalizedSample = absoluteSample >= 0 ? absoluteSample : 0;
    const auto tapeIndex = normalizedSample % tape.lengthSamples;
    const auto position = static_cast<std::size_t>(tapeIndex);

    if (isRecording(trackState.state)) {
        return writeTapeSample(tape, absoluteSample, input, inputGain);
    }

    if (trackState.state != core::TrackState::Playing || !tape.hasAudio || !tape.written[position]) {
        return {};
    }
    return {tape.left[position], tape.right[position]};
}

RealtimeTelemetry LoopTapeEngine::telemetry(int transportSample) const noexcept
{
    RealtimeTelemetry result;
    result.transportSample = std::max(0, transportSample);
    for (int looper = 0; looper < core::kLoopers; ++looper) {
        for (int track = 0; track < core::kTracksPerLooper; ++track) {
            const auto& storage = impl_->tracks[looper][track];
            const auto& tape = storage.active;
            auto& output = result.tracks[looper][track];
            output.lengthSamples = tape.lengthSamples;
            output.recordedSamples = tape.recordedSamples;
            output.positionSamples = tape.lengthSamples > 0
                ? result.transportSample % tape.lengthSamples
                : 0;
            output.hasAudio = tape.hasAudio;
            output.acceptingRecording = storage.acceptingRecording;
        }
    }
    return result;
}

} // namespace loop_rigger::audio
