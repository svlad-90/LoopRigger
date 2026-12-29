#pragma once

#include "loop_rigger/audio/AudioTypes.h"
#include "loop_rigger/core/EngineState.h"

#include <array>

namespace loop_rigger::audio {

struct TrackAudioState {
    core::TrackState state = core::TrackState::Empty;
    double sampleLengthBars = 1;
    float volume = core::kNominalLoopVolume;
    float pan = 0.5F;
    bool muted = false;
    bool inverted = false;
};

struct LooperAudioState {
    float volume = core::kNominalLoopVolume;
    bool muted = false;
    bool inverted = false;
    std::array<TrackAudioState, core::kTracksPerLooper> tracks{};
};

struct SamplerSlotAudioState {
    unsigned triggerCount = 0;
    bool loaded = false;
    bool playing = false;
};

inline float loopPlaybackGain(float looperVolume, float trackVolume) noexcept
{
    // Both faders at their starting position should pass the recorded level unchanged.
    return (looperVolume * trackVolume) / (core::kNominalLoopVolume * core::kNominalLoopVolume);
}

inline StereoFrame balanceTrack(StereoFrame frame, float pan) noexcept
{
    if (pan > 0.5F)
        frame.left *= 2.0F * (1.0F - pan);
    else
        frame.right *= 2.0F * pan;
    return frame;
}

struct RealtimeAudioState {
    float micVolume = 0.8F;
    std::array<LooperAudioState, core::kLoopers> loopers{};
    std::array<SamplerSlotAudioState, core::kSamplerSlots> samplerSlots{};
    bool transportPlaying = false;
    int restartGeneration = 0;
    float bpm = core::kDefaultTempoBpm;
    core::ResampleMode resampleMode = core::ResampleMode::Off;
};

} // namespace loop_rigger::audio
