#pragma once

#include "loop_rigger/audio/AudioTypes.h"
#include "loop_rigger/audio/RealtimeAudioState.h"
#include "loop_rigger/audio/RealtimeTelemetry.h"
#include "loop_rigger/audio/RollingInputBuffer.h"

#include <memory>

namespace loop_rigger::audio {

struct RecordingPreparation {
    int looperIndex = 0;
    int trackIndex = 0;
    double lengthBars = 1;
    float bpm = core::kDefaultTempoBpm;
    double sampleRate = 48000.0;
};

struct RecordingSyncContext {
    const RollingInputBuffer* inputHistory = nullptr;
    int currentTransportSample = 0;
    int preRollSamples = 0;
    float inputGain = 1.0F;
};

class LoopTapeEngine {
public:
    LoopTapeEngine();
    ~LoopTapeEngine();

    LoopTapeEngine(LoopTapeEngine&&) noexcept;
    LoopTapeEngine& operator=(LoopTapeEngine&&) noexcept;

    LoopTapeEngine(const LoopTapeEngine&) = delete;
    LoopTapeEngine& operator=(const LoopTapeEngine&) = delete;

    // Clears all tape storage and transition history. Not realtime-safe.
    void reset();

    // Allocates and clears a candidate tape outside the realtime thread. Call
    // before publishing a command that starts a new recording.
    bool prepareRecording(const RecordingPreparation& preparation);

    // Releases retired candidate storage outside the realtime thread.
    void reclaimUnusedStorage();

    // Applies control-state transitions at an audio block boundary. This and
    // processTrackSample() do not allocate, free, or lock.
    void synchronize(
        const RealtimeAudioState& state,
        RecordingSyncContext context = {}) noexcept;

    // The mono instrument already has a direct monitor path. Store it without
    // returning a second live copy through the recording track.
    StereoFrame processTrackSample(
        const TrackAudioState& trackState,
        int looperIndex,
        int trackIndex,
        int absoluteSample,
        StereoFrame input,
        float inputGain,
        StereoFrame monitoredInstrument = {}) noexcept;

    // Downbeat alignment moves the grid, never the running tape heads.
    double transportBeats(int sample, double sampleRate) const noexcept;
    double playbackBeats(int sample, double sampleRate) const noexcept;
    RealtimeTelemetry telemetry(int transportSample) const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace loop_rigger::audio
