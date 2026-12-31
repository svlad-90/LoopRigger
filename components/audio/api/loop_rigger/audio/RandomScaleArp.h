#pragma once

#include "loop_rigger/audio/RealtimeAudioState.h"

#include <cstdint>

namespace loop_rigger::audio {

// Audio-thread clock. Advance in playback beats so tempo changes preserve phase.
class RandomScaleArp {
public:
    bool synchronize(const RealtimeAudioState& state, double beat) noexcept
    {
        const bool armed = state.randomHeld && state.transportPlaying && state.scalePad >= 0
            && state.scalePad < core::kSamplerSlots && state.scaleBank >= 0
            && state.scaleBank < core::SamplerState::factoryBanks && state.arpBeats > 0;
        if (armed && (!active_ || generation_ != state.randomGeneration || beat < lastBeat_)) {
            lastBeat_ = beat;
            first_ = true;
            cursor_ = 0;
            previous_ = -1;
        }
        generation_ = state.randomGeneration;
        active_ = armed;
        return active_;
    }

    int next(double beat, const RealtimeAudioState& state) noexcept
    {
        if (!active_ || (!first_ && beat + 1.e-9 < lastBeat_ + state.arpBeats))
            return -1;
        lastBeat_ = first_ ? beat : lastBeat_ + state.arpBeats;
        // A shorter division or a transport jump must not replay missed notes.
        if (beat >= lastBeat_ + state.arpBeats)
            lastBeat_ = beat;
        first_ = false;
        const auto& seq = state.sequence;
        if (seq.size && seq.size <= seq.steps.size()) {
            cursor_ %= seq.size;
            return state.padScale.offset(seq.steps[cursor_++]);
        }
        cursor_ = 0;
        random_ ^= random_ << 13;
        random_ ^= random_ >> 17;
        random_ ^= random_ << 5;
        const auto choices = previous_ < 0 ? 8 : 7;
        int step = static_cast<int>((static_cast<std::uint64_t>(random_) * choices) >> 32);
        if (previous_ >= 0 && step >= previous_)
            ++step;
        previous_ = step;
        return state.padScale.offset(step);
    }

private:
    unsigned cursor_ = 0;
    bool active_ = false, first_ = true;
    unsigned generation_ = 0;
    double lastBeat_ = 0;
    int previous_ = -1;
    std::uint32_t random_ = 0x4138abcdU;
};

} // namespace loop_rigger::audio
