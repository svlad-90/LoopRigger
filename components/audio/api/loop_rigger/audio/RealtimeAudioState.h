#pragma once

#include "loop_rigger/audio/AudioTypes.h"
#include "loop_rigger/core/EngineState.h"

#include <array>

namespace loop_rigger::audio {

struct TrackAudioState {
    bool overdub = false;
    core::TrackState state = core::TrackState::Empty;
    double sampleLengthBars = 1;
    float volume = core::kNominalLoopVolume;
    float pan = 0.5F;
    bool muted = false;
    bool inverted = false;
    bool resampleSource = false;
};

struct LooperAudioState {
    float volume = core::kNominalLoopVolume;
    float pan = 0.5F;
    bool muted = false;
    bool inverted = false;
    std::array<TrackAudioState, core::kTracksPerLooper> tracks{};
};

struct SamplerSlotAudioState {
    int semitones = 0;
    int triggerBank = 0;
    unsigned triggerCount = 0;
    bool loaded = false;
    bool playing = false;
};

inline float loopPlaybackGain(float looperVolume, float trackVolume) noexcept
{
    return looperVolume * trackVolume;
}

inline StereoFrame balanceTrack(StereoFrame frame, float pan) noexcept
{
    if (pan > 0.5F)
        frame.left *= 2.0F * (1.0F - pan);
    else
        frame.right *= 2.0F * pan;
    return frame;
}

// The detector follows the tape, independent of both playback faders.
inline StereoFrame sidechainKey(StereoFrame tape, const LooperAudioState& bank, int index) noexcept
{
    const auto& track = bank.tracks[index];
    if (track.inverted != bank.inverted)
        tape = {-tape.left, -tape.right};
    return balanceTrack(balanceTrack(tape, track.pan), bank.pan);
}

// Local takes pass through their original looper strip again on playback.
inline StereoFrame resampleFrame(core::ResampleMode mode, const TrackAudioState& track,
                                 StereoFrame tape, StereoFrame monitor) noexcept
{
    if (!track.resampleSource || track.state != core::TrackState::Playing || track.muted)
        return {};
    if (mode == core::ResampleMode::AllLoopers)
        return monitor;
    if (mode != core::ResampleMode::SelectedLooper)
        return {};
    const auto gain = track.inverted ? -track.volume : track.volume;
    return balanceTrack({tape.left * gain, tape.right * gain}, track.pan);
}

struct RealtimeAudioState {
    core::ScaleSequence sequence;
    bool randomHeld = false;
    unsigned randomGeneration = 0;
    int scalePad = -1;
    int scaleBank = 0;
    core::PadScale padScale;
    double arpBeats = 0.25;
    core::SidechainSettings sidechain;
    int selectedLooper = 0;
    int repeaterDivision = -1;
    int repeaterSlot = -1;
    int repeaterBank = 0;
    unsigned repeatAnchorGeneration = 0;
    float repeaterGain = 1.0F;
    float samplerVolume = 1.0F;
    float samplerPitch = 0.5F;
    float samplerPitchMix = 1.0F;
    float samplerPan = 0.5F;
    float samplerDrive = 0.0F;
    float samplerMix = 0.0F;
    StereoFrame mixPad(float sample) const noexcept
    {
        const auto level = sample * samplerVolume;
        return balanceTrack({level, level}, samplerPan);
    }
    float micVolume = 0.8F;
    std::array<LooperAudioState, core::kLoopers> loopers{};
    std::array<SamplerSlotAudioState, core::kSamplerSlots> samplerSlots{};
    bool transportPlaying = false;
    int restartGeneration = 0;
    unsigned alignmentGeneration = 0;
    float bpm = core::kDefaultTempoBpm;
    core::ResampleMode resampleMode = core::ResampleMode::Off;
};

} // namespace loop_rigger::audio
