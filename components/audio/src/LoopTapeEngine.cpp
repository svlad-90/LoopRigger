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
    double lengthBars = 0;
    double periodSamples = 0;
    double recordedBpm = 1;
    int recordedSamples = 0;
    bool hasAudio = false;
};

float clampSample(float value) noexcept
{
    return std::clamp(value, -1.0F, 1.0F);
}

double loopLengthSamples(double sampleLengthBars, float bpm, double sampleRate)
{
    const auto seconds = sampleLengthBars
        * core::kBeatsPerBar * 60.0 / std::max(1.0F, bpm);
    return std::max(1.0, seconds * sampleRate);
}

int tapePosition(const LoopTape& tape, double sample) noexcept
{
    // Round each cycle boundary against transport, not the preceding cycle.
    const auto cycle = std::floor((sample + 0.5) / tape.periodSamples);
    const auto start = std::round(cycle * tape.periodSamples);
    return std::clamp(static_cast<int>(sample - start), 0, tape.lengthSamples - 1);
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
    bool overdub = false;
    double previousWriteCell = -1;
    StereoFrame beforeWrite{};
};

bool takePreparedTape(TrackStorage& storage, double lengthBars) noexcept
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
    double sourceSample,
    double speed,
    StereoFrame input,
    float inputGain,
    StereoFrame monitoredInstrument = {},
    bool overdub = false) noexcept
{
    if (tape.lengthSamples <= 0) {
        return {input.left * inputGain, input.right * inputGain};
    }
    const auto left = input.left * inputGain;
    const auto right = input.right * inputGain;
    // At higher speeds one input frame crosses several physical tape cells.
    const auto end = std::ceil(sourceSample + speed);
    for (auto i = std::ceil(sourceSample); i < end; ++i) {
        const auto position = static_cast<std::size_t>(tapePosition(tape, i));
        const bool mix = overdub && tape.written[position];
        tape.left[position] = clampSample((mix ? tape.left[position] : 0.0F) + left + monitoredInstrument.left);
        tape.right[position] = clampSample((mix ? tape.right[position] : 0.0F) + right + monitoredInstrument.right);
        if (!tape.written[position]) {
            tape.written[position] = true;
            ++tape.recordedSamples;
            tape.hasAudio = true;
        }
    }
    return {left, right};
}

void seedRecordingFromHistory(
    TrackStorage& storage,
    const RecordingSyncContext& context,
    double startPosition,
    double speed) noexcept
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
        storage.active.lengthSamples,
        availableBeforeBlock,
        context.currentTransportSample
    });
    for (int offset = 0; offset < sampleCount; ++offset) {
        const auto samplesBeforeStart = sampleCount - offset;
        writeTapeSample(
            storage.active,
            std::max(0.0, startPosition - samplesBeforeStart * speed),
            speed,
            context.inputHistory->frameBeforeCurrentBlock(samplesBeforeStart),
            context.inputGain);
    }
}

} // namespace

struct LoopTapeEngine::Impl {
    double weightedSamples = 0;
    double previousBlockBpm = 0;
    int anchor = 0;
    int generation = 0;
    unsigned alignmentGeneration = 0;
    double gridOrigin = 0;
    double bpm = 0;

    double position(int sample) const noexcept
    {
        return weightedSamples + (static_cast<double>(sample) - anchor) * bpm;
    }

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
                tape.recordedBpm = preparation.bpm;
                tape.periodSamples = loopLengthSamples(
                    preparation.lengthBars,
                    preparation.bpm,
                    preparation.sampleRate);
                tape.lengthSamples = static_cast<int>(std::ceil(tape.periodSamples));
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
    // Integrate tempo changes at block boundaries without moving the playhead.
    if (state.restartGeneration != impl_->generation) {
        impl_->previousBlockBpm = 0;
        impl_->generation = state.restartGeneration;
        impl_->alignmentGeneration = state.alignmentGeneration;
        impl_->gridOrigin = 0;
        impl_->anchor = 0;
        impl_->weightedSamples = 0;
    } else if (impl_->bpm > 0 && state.bpm != impl_->bpm) {
        // All updates at this boundary share the same preceding input block.
        if (impl_->anchor != context.currentTransportSample)
            impl_->previousBlockBpm = impl_->bpm;
        impl_->weightedSamples = impl_->position(context.currentTransportSample);
        impl_->anchor = context.currentTransportSample;
    }
    impl_->bpm = std::max(1.0F, state.bpm);
    if (state.alignmentGeneration != impl_->alignmentGeneration) {
        impl_->alignmentGeneration = state.alignmentGeneration;
        impl_->gridOrigin = impl_->position(context.currentTransportSample);
    }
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
                const auto canReuseTape = tape.hasAudio
                    && tape.lengthBars == trackState.sampleLengthBars
                    && tape.lengthSamples > 0;
                // Latch the mode for the take: wrapping a fresh recording is still destructive.
                if (startedRecording) {
                    storage.previousWriteCell = -1;
                    storage.overdub = trackState.overdub && previous == core::TrackState::Playing
                        && current == core::TrackState::Recording && canReuseTape;
                }
                if (!storage.acceptingRecording && canReuseTape) {
                    storage.acceptingRecording = true;
                    discardPreparedTape(storage);
                } else if (!storage.acceptingRecording) {
                    storage.acceptingRecording = takePreparedTape(storage, trackState.sampleLengthBars);
                }
                if (startedRecording && current == core::TrackState::Recording && !canReuseTape && storage.acceptingRecording) {
                    const auto historyBpm = impl_->anchor == context.currentTransportSample && impl_->previousBlockBpm > 0
                        ? impl_->previousBlockBpm : impl_->bpm;
                    seedRecordingFromHistory(storage, context,
                        impl_->position(context.currentTransportSample) / tape.recordedBpm,
                        historyBpm / tape.recordedBpm);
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
    float inputGain,
    StereoFrame monitoredInstrument) noexcept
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

    const auto source = std::max(0.0, impl_->position(absoluteSample) / tape.recordedBpm);
    if (isRecording(trackState.state) && !storage.overdub) {
        return writeTapeSample(tape, source, impl_->bpm / tape.recordedBpm, input, inputGain, monitoredInstrument);
    }
    if ((trackState.state != core::TrackState::Playing && !isRecording(trackState.state)) || !tape.hasAudio) {
        return {};
    }
    const auto base = std::floor(source);
    const auto a = tapePosition(tape, base);
    const auto b = tapePosition(tape, base + 1);
    const auto blend = static_cast<float>(source - base);
    const auto read = [&](int position) {
        return tape.written[position] ? StereoFrame{tape.left[position], tape.right[position]} : StereoFrame{};
    };
    // At fractional speed interpolation still needs the cell we just overwrote.
    // Use the unwrapped index so the new audio is heard on the next lap.
    const bool layering = trackState.state == core::TrackState::Recording;
    const auto first = layering && storage.previousWriteCell == base ? storage.beforeWrite : read(a);
    const auto second = read(b);
    StereoFrame result{first.left + blend * (second.left - first.left),
                       first.right + blend * (second.right - first.right)};
    if (layering) {
        const auto speed = impl_->bpm / tape.recordedBpm;
        const auto last = std::ceil(source + speed) - 1;
        if (last >= std::ceil(source)) {
            storage.previousWriteCell = last;
            storage.beforeWrite = read(tapePosition(tape, last));
        }
        const auto live = writeTapeSample(tape, source, speed,
                                          input, inputGain, monitoredInstrument, true);
        result.left += live.left;
        result.right += live.right;
    }
    return result;
}

double LoopTapeEngine::transportBeats(int sample, double sampleRate) const noexcept
{
    return (impl_->position(sample) - impl_->gridOrigin) / (60.0 * std::max(1.0, sampleRate));
}

double LoopTapeEngine::playbackBeats(int sample, double sampleRate) const noexcept
{
    return impl_->position(sample) / (60.0 * std::max(1.0, sampleRate));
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
                ? tapePosition(tape, std::floor(impl_->position(result.transportSample) / tape.recordedBpm))
                : 0;
            output.hasAudio = tape.hasAudio;
            output.acceptingRecording = storage.acceptingRecording;
        }
    }
    return result;
}

} // namespace loop_rigger::audio
