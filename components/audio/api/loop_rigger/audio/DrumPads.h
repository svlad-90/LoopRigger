#pragma once

#include <algorithm>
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

            // A1 one-shots. Truncate harmonics before pitch-up to keep the top end smooth.
            const auto phase = 6.28318530718 * 55 * t;
            double square = 0, saw = 0, triangle = 0, pulse = 0;
            for (int h = 1; h <= 31 && h * 55 < rate * .24; ++h) {
                const auto harmonic = std::sin(h * phase) / h;
                saw += harmonic;
                if (h % 4 != 0)
                    pulse += std::sin(h * .7853981633974483) * harmonic;
                if (h % 2 != 0) {
                    square += harmonic;
                    triangle += (h % 4 == 1 ? harmonic : -harmonic) / h;
                }
            }
            const auto bass = [&](double speed, double wave) {
                return static_cast<float>(gain * decay(speed) * wave);
            };
            sounds_[8][i] = bass(3, tone(55));
            sounds_[9][i] = bass(3, triangle);
            sounds_[10][i] = bass(3, square);
            sounds_[11][i] = bass(3, saw);
            sounds_[12][i] = bass(3, .6 * tone(55) + .4 * 1.41421356237 * pulse);
            sounds_[13][i] = bass(4, std::sin(phase + 1.6 * decay(7) * tone(165)));
            sounds_[14][i] = bass(3, .65 * tone(55) + .35 * tone(55.9));
            sounds_[15][i] = bass(5, std::tanh(2 * std::sin(phase + 1.2 * (1 - decay(55)))));
            // Pr.3: integrate an exponentially falling pitch for each kick body.
            const auto kick = [&](double hz, double drop, double sweep, double fade,
                                  double drive, double attack) {
                const auto cycles = hz * t + drop / sweep * (1 - decay(sweep));
                const auto body = std::sin(6.28318530718 * cycles);
                const auto transient = attack * decay(270) * (.7 * high + .3 * tone(2100));
                return static_cast<float>(gain * (decay(fade) * std::tanh(drive * body) + transient));
            };
            sounds_[16][i] = kick(76, 110, 75, 24, 1.2, .14); // Tight
            sounds_[17][i] = kick(62, 65, 36, 15, 1.6, .08) + gain * .24 * decay(37) * tone(131); // Dusty
            sounds_[18][i] = kick(57, 98, 56, 13, 1, .34) + gain * .28 * decay(28) * tone(168); // Acoustic
            sounds_[19][i] = kick(43, 82, 58, 4, 1.1, .03); // Sub
            sounds_[20][i] = kick(53, 165, 52, 9, 1.9, .45); // Punch
            sounds_[21][i] = kick(50, 145, 39, 7, 4.5, .15); // Driven
            sounds_[22][i] = kick(58, 420, 120, 17, 1.35, .08); // Snap
            sounds_[23][i] = kick(47, 105, 30, 8, 3, .6) + gain * .36 * noise * decay(26); // Industrial
        }
        // Separate bank targets: sustain needs more weight than bright transients.
        // Limit the boost on short percussion to leave room for their peaks.
        constexpr std::array<float, soundCount> trims{
            1.105F, .778F, 1.98F, .973F, 1.13F, 1.66F, 1.083F, 1.82F,
            1.041F, 1.026F, .863F, .703F, .931F, 1.036F, 1.163F, 1.138F,
            1.818F, 1.254F, 1.369F, 1.092F, .987F, .748F, 1.487F, .819F
        };
        for (std::size_t source = 0; source < soundCount; ++source)
            for (auto& sample : sounds_[source])
                sample *= trims[source];

        // A second, band-limited copy reduces aliasing when reading up to twice as fast.
        // Symmetric convolution here keeps the two attacks aligned without live latency.
        for (std::size_t pad = 0; pad < sounds_.size(); ++pad) {
            const auto& src = sounds_[pad];
            auto& filtered = lowpass_[pad];
            filtered.resize(src.size());
            for (std::size_t i = 0; i < src.size(); ++i) {
                float sum = 0;
                for (int j = -16; j <= 16; ++j) {
                    constexpr double pi = 3.141592653589793;
                    const auto p = static_cast<int>(i) + j;
                    if (p < 0 || p >= static_cast<int>(src.size()))
                        continue;
                    const auto sinc = j == 0 ? 0.5 : std::sin(pi * j * 0.5) / (pi * j);
                    sum += src[p] * static_cast<float>(sinc * (0.5 + 0.5 * std::cos(pi * j / 16)));
                }
                filtered[i] = sum;
            }
        }
        voices_.fill({});
        arpGain_ = 0;
        arpFade_ = std::exp(-1.0 / (.0006 * rate));
        smoothing_ = 1.0 - std::exp(-1.0 / (0.003 * rate));
        playing_ = false;
    }

    void trigger(std::size_t pad, std::size_t bank = 0, int semitones = 0) noexcept
    {
        if (pad >= padCount || bank >= bankCount)
            return;
        const auto source = bank * padCount + pad;
        voices_[source] = {source, 0, 0, std::exp2(std::clamp(semitones, 0, 12) / 12.0)};
    }

    void triggerArp(std::size_t pad, std::size_t bank, int semitones) noexcept
    {
        if (pad >= padCount || bank >= bankCount)
            return;
        const auto source = bank * padCount + pad;
        voices_[soundCount] = {source, 0, 0, std::exp2(std::clamp(semitones, 0, 12) / 12.0)};
        arpGain_ = 1;
        releasing_ = false;
    }

    void releaseArp() noexcept { releasing_ = true; }

    void triggerRepeat(std::size_t pad, std::size_t bank = 0) noexcept
    {
        // Share immutable sample data, never the live pad's playback cursors.
        if (pad >= padCount || bank >= bankCount)
            return;
        const auto source = bank * padCount + pad;
        if (voices_[source].source != source || voices_[source].position != 0)
            voices_.back() = {source, 0, 0};
    }

    void setPitch(float position, float mix) noexcept
    {
        targetRate_ = std::exp2(2.0 * std::clamp(position, 0.0F, 1.0F) - 1.0);
        targetMix_ = std::clamp(mix, 0.0F, 1.0F);
    }

    float next(float repeatLevel = 1.0F) noexcept
    {
        const auto alpha = playing_ ? smoothing_ : 1.0;
        rate_ += alpha * (targetRate_ - rate_);
        mix_ += alpha * (targetMix_ - mix_);
        float dry = 0, wet = 0;
        playing_ = false;
        if (releasing_ && arpGain_ > 0) {
            arpGain_ *= arpFade_;
            if (arpGain_ < .0001F) {
                voices_[soundCount] = {};
                arpGain_ = 0;
            }
        }
        for (auto& voice : voices_) {
            const auto i = voice.source;
            if (i >= sounds_.size())
                continue;
            const auto& sound = sounds_[i];
            const auto level = &voice == &voices_.back() ? repeatLevel
                : &voice == &voices_[soundCount] ? static_cast<float>(arpGain_) : 1.0F;
            // Scale transposition precedes the pitch effect, including its dry path.
            const auto advance = [&](double& cursor, double speed) {
                if (cursor >= sound.size())
                    return 0.0F;
                playing_ = true;
                const auto n = static_cast<std::size_t>(cursor);
                const auto fraction = static_cast<float>(cursor - n);
                cursor += speed;
                const auto read = [&](const auto& data) {
                    const auto nextValue = n + 1 < data.size() ? data[n + 1] : 0.0F;
                    return data[n] + fraction * (nextValue - data[n]);
                };
                const float raw = read(sound);
                const auto blend = static_cast<float>(std::clamp(speed - 1.0, 0.0, 1.0));
                return blend > 0 ? raw + blend * (read(lowpass_[i]) - raw) : raw;
            };
            dry += level * advance(voice.position, voice.noteRate);
            wet += level * advance(voice.shifted, voice.noteRate * rate_);
        }
        if (mix_ == 0.0 || dry == wet)
            return dry;
        if (mix_ == 1.0)
            return wet;
        return dry + static_cast<float>(mix_) * (wet - dry);
    }

private:
    static constexpr std::size_t padCount = 8;
    static constexpr std::size_t bankCount = 3;
    static constexpr std::size_t soundCount = padCount * bankCount;
    struct Voice {
        std::size_t source = soundCount;
        double position = 0;
        double shifted = 0;
        double noteRate = 1;
    };
    std::array<std::vector<float>, soundCount> sounds_;
    std::array<std::vector<float>, soundCount> lowpass_;
    std::array<Voice, soundCount + 2> voices_{};
    double arpGain_ = 0, arpFade_ = 0;
    bool releasing_ = false;
    double smoothing_ = 1, rate_ = 1, targetRate_ = 1, mix_ = 1, targetMix_ = 1;
    bool playing_ = false;
};

} // namespace loop_rigger::audio
