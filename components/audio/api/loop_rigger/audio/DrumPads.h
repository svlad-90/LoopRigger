#pragma once

#include <array>
#include <cmath>
#include <vector>

namespace loop_rigger::audio {

class DrumPads {
public:
    void prepare(double rate)
    {
        unsigned seed = 42;
        double previous = 0;
        for (auto& sound : sounds_)
            sound.resize(static_cast<std::size_t>(rate * 0.6));
        for (std::size_t i = 0; i < sounds_[0].size(); ++i) {
            const double t = i / rate;
            seed = seed * 1664525u + 1013904223u;
            const double noise = (seed >> 8) / 8388608.0 - 1.0;
            const double high = (noise - previous) * 0.5;
            previous = noise;
            const auto tone = [t](double hz) { return std::sin(6.28318530718 * hz * t); };
            const auto decay = [t](double speed) { return std::exp(-speed * t); };
            const auto hit = [t](double delay) { return t < delay ? 0.0 : std::exp(-120 * (t - delay)); };
            const double gain = 0.46 * std::min(1.0, t * 2500) * std::min(1.0, (0.6 - t) * 100);
            sounds_[0][i] = gain * decay(10) * std::sin(6.28318530718 * (51*t + 3*(1-decay(42))));
            sounds_[1][i] = gain * noise * (hit(0)+hit(.011)+hit(.022)+.65*hit(.034)+.42*decay(19));
            sounds_[2][i] = gain * high * decay(65);
            sounds_[3][i] = gain * high * decay(10);
            sounds_[4][i] = gain * (.6*tone(186)*decay(25) + .75*noise*decay(18));
            sounds_[5][i] = gain * decay(31) * (.6*tone(470)+.4*tone(1710));
            sounds_[6][i] = gain * decay(12) * std::sin(6.28318530718 * (107*t + 1-decay(28)));
            sounds_[7][i] = gain * decay(16) * (.45*tone(540)+.35*tone(845)+.2*tone(1240));
        }
        positions_.fill(sounds_[0].size());
    }

    void trigger(std::size_t pad) noexcept
    {
        if (pad < sounds_.size())
            positions_[pad] = 0;
    }

    float next() noexcept
    {
        float mix = 0;
        for (std::size_t i = 0; i < sounds_.size(); ++i)
            if (positions_[i] < sounds_[i].size())
                mix += sounds_[i][positions_[i]++];
        return mix;
    }

private:
    std::array<std::vector<float>, 8> sounds_;
    std::array<std::size_t, 8> positions_{};
};

} // namespace loop_rigger::audio
