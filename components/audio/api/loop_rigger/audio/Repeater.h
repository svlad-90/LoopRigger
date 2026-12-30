#pragma once

#include "loop_rigger/audio/RealtimeAudioState.h"

#include <cmath>

namespace loop_rigger::audio {

// The current pad is a reference, never a copy of the input or the master bus.
// Derive each strike from the integrated transport rather than rounding a delay.
class Repeater {
public:
    static int hitsPerBar(int division) noexcept
    {
        return division >= 0 && division < core::kClockDivisions ? 1 << division : 0;
    }

    // Called at the same sample as the live pad strike. Division changes and
    // later live strikes are not new selections, even if they use the same pad.
    void synchronize(const RealtimeAudioState& state, double firstBeat) noexcept
    {
        if (state.repeaterSlot < 0 || state.repeaterSlot >= core::kSamplerSlots
            || state.repeaterDivision < 0 || state.repeaterDivision >= core::kClockDivisions
            || !state.transportPlaying) {
            slot_ = -1;
            return;
        }
        if (slot_ != state.repeaterSlot || generation_ != state.repeatAnchorGeneration
            || restart_ != state.restartGeneration) {
            anchor_ = firstBeat;
            generation_ = state.repeatAnchorGeneration;
            restart_ = state.restartGeneration;
        }
        slot_ = state.repeaterSlot;
        stepsPerBeat_ = hitsPerBar(state.repeaterDivision) * 0.25;
    }

    double markerOffset(double gridOrigin) const noexcept
    {
        if (slot_ < 0)
            return 0;
        const auto phase = (anchor_ - gridOrigin) * stepsPerBeat_;
        return (phase - std::floor(phase)) / stepsPerBeat_;
    }

    int triggerAt(double beat, double beatsPerSample) const noexcept
    {
        if (slot_ < 0 || beatsPerSample <= 0)
            return -1;
        const double phase = (beat - anchor_) * stepsPerBeat_;
        const double previous = phase - beatsPerSample * stepsPerBeat_;
        // Absorb block-boundary roundoff without rounding the musical period.
        constexpr double tolerance = 1.0e-9;
        return phase + tolerance >= 1.0
            && std::floor(phase + tolerance) > std::floor(previous + tolerance) ? slot_ : -1;
    }

private:
    int slot_ = -1;
    double anchor_ = 0;
    unsigned generation_ = 0;
    int restart_ = 0;
    double stepsPerBeat_ = 1;
};

} // namespace loop_rigger::audio
