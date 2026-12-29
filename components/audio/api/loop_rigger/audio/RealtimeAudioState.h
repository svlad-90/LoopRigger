#pragma once

#include "loop_rigger/core/EngineState.h"

#include <array>

namespace loop_rigger::audio {

struct TrackAudioState {
    core::TrackState state = core::TrackState::Empty;
    int sampleLengthBars = 4;
    float volume = 0.8F;
    float pan = 0.5F;
    bool muted = false;
    bool inverted = false;
};

struct LooperAudioState {
    float volume = 0.8F;
    bool muted = false;
    bool inverted = false;
    std::array<TrackAudioState, core::kTracksPerLooper> tracks{};
};

struct SamplerSlotAudioState {
    unsigned triggerCount = 0;
    bool loaded = false;
    bool playing = false;
};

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
