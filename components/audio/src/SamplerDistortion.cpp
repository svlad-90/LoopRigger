#include "loop_rigger/audio/SamplerDistortion.h"

#include <algorithm>
#include <cmath>

namespace loop_rigger::audio {

void SamplerDistortion::prepare(double sampleRate) noexcept
{
    *this = SamplerDistortion{};
    smoothing_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.003 * std::max(sampleRate, 1.0))));
    // Symmetric windowed sinc for both conversion stages. Each contributes 8 frames.
    constexpr double pi = 3.141592653589793;
    constexpr double cutoff = 0.45 / factor;
    double sum = 0;
    for (int i = 0; i < taps; ++i) {
        const auto n = i - taps / 2;
        const auto angle = 2.0 * pi * i / (taps - 1);
        const auto window = 0.42 - 0.5 * std::cos(angle) + 0.08 * std::cos(2 * angle);
        const auto sinc = n == 0 ? 2 * cutoff : std::sin(2 * pi * cutoff * n) / (pi * n);
        filter_[i] = static_cast<float>(window * sinc);
        sum += filter_[i];
    }
    for (auto& coefficient : filter_)
        coefficient = static_cast<float>(coefficient / sum);
}

float SamplerDistortion::process(float input, float drive, float mix) noexcept
{
    drive = std::clamp(drive, 0.0F, 1.0F);
    mix = std::clamp(mix, 0.0F, 1.0F);
    const auto alpha = first_ ? 1.0F : smoothing_;
    first_ = false;
    drive_ += alpha * (drive - drive_);
    mix_ += alpha * (mix - mix_);
    if (std::abs(drive - drive_) < 0.00001F)
        drive_ = drive;
    if (std::abs(mix - mix_) < 0.00001F)
        mix_ = mix;

    if (input != 0.0F)
        remaining_ = 2 * latencySamples + 1;
    if (!remaining_)
        return 0.0F;
    --remaining_;
    input_[inputPos_] = input;
    const float dry = input_[(inputPos_ + 1) % (latencySamples + 1)];
    const float gain = 1.0F + 31.0F * drive_ * drive_;
    // Match the clean level at a typical pad amplitude, not at full-scale clipping.
    constexpr float reference = 0.25F;
    const float makeup = reference / std::tanh(reference * gain);
    float filtered = 0;
    for (int phase = 0; phase < factor; ++phase) {
        float up = 0;
        int pos = inputPos_;
        for (int i = phase; i < taps; i += factor) {
            up += input_[pos] * filter_[i];
            if (--pos < 0)
                pos = latencySamples;
        }
        wet_[wetPos_] = makeup * std::tanh(up * factor * gain);
        // Only phase zero survives decimation.
        if (phase == 0) {
            int j = wetPos_;
            for (float coefficient : filter_) {
                filtered += wet_[j] * coefficient;
                if (--j < 0)
                    j = taps - 1;
            }
        }
        wetPos_ = (wetPos_ + 1) % taps;
    }
    inputPos_ = (inputPos_ + 1) % (latencySamples + 1);
    const auto amount = mix_ * std::min(1.0F, drive_ * 10.0F);
    return dry + amount * (filtered - dry);
}

} // namespace loop_rigger::audio
