#pragma once

#include <array>

namespace loop_rigger::audio {

// One mono sampler bus, before its stereo balance. No allocations on the audio thread.
class SamplerDistortion {
public:
    static constexpr int latencySamples = 16;
    void prepare(double sampleRate) noexcept;
    float process(float input, float drive, float mix) noexcept;

private:
    static constexpr int factor = 4;
    static constexpr int taps = latencySamples * factor + 1;
    std::array<float, taps> filter_{};
    std::array<float, latencySamples + 1> input_{};
    std::array<float, taps> wet_{};
    int inputPos_ = 0;
    int wetPos_ = 0;
    int remaining_ = 0;
    float smoothing_ = 1.0F;
    float drive_ = 0.0F;
    float mix_ = 0.0F;
    bool first_ = true;
};

} // namespace loop_rigger::audio
