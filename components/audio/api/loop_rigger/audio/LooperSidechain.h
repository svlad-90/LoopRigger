#pragma once

#include "loop_rigger/audio/AudioTypes.h"
#include "loop_rigger/core/EngineState.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace loop_rigger::audio {

// Call in looper order, once per frame. L1 is the key, never a target.
class LooperSidechain {
public:
    static constexpr bool defaultEnabled = true;

    using Keys = std::array<StereoFrame, core::kTracksPerLooper>;
    using Levels = core::SidechainSettings::Levels;

    void prepare(double rate) noexcept
    {
        *this = {};
        rate_ = rate;
        pumpAttack_ = static_cast<float>(-std::expm1(-1 / (.0015 * rate)));
        depthStep_ = static_cast<float>(-std::expm1(-1 / (.005 * rate)));
        for (std::size_t i = 0; i < bands_.size(); ++i) {
            const auto hz = 50.0 * (1 << i);
            if (hz >= rate * .45)
                break;
            auto& band = bands_[count_++];
            const auto g = std::tan(3.141592653589793 * hz / rate);
            band.g = static_cast<float>(g);
            band.a = static_cast<float>(1 / (1 + g * (g + damping)));
            const auto coefficient = [rate](double ms) {
                return static_cast<float>(-std::expm1(-1000 / (ms * rate)));
            };
            band.attack = coefficient(hz < 150 ? 5 : 2);
            band.release = coefficient(hz < 150 ? 145 : hz < 2000 ? 95 : 60);
        }
        configure({}, true);
        depth_ = targetDepth_;
        pumpMix_ = targetMix_;
        tension_ = settings_.tension;
    }

    // Called at block boundaries. Decay spans 1/8 to 4 times the nominal release.
    void configure(const core::SidechainSettings& settings, bool initialize = false) noexcept
    {
        for (int t = 0; t < core::kTracksPerLooper; ++t) {
            if (initialize || settings.decay[t] != settings_.decay[t]) {
                const auto scale = std::exp2(5.0 * (settings.decay[t] - .6F));
                // Linear ramp length, independent of the pitch of the trigger.
                pumpStep_[t] = static_cast<float>(1 / (rate_ * (.035 + .615 * settings.decay[t] * settings.decay[t])));
                for (int i = 0; i < count_; ++i) {
                    auto& b = bands_[i];
                    b.keys[t].release = static_cast<float>(-std::expm1(std::log1p(-b.release) / scale));
                }
            }
            for (int l = 1; l < core::kLoopers; ++l) {
                const auto v = settings.depth[l][t];
                // Keep the nominal 0.1 setting at 0.32, but allow a deep cut at full travel.
                targetDepth_[l - 1][t] = 1.152F * v / (.26F + v);
                targetMix_[l - 1][t] = std::clamp((v - .7F) / .3F, 0.F, 1.F);
            }
        }
        settings_ = settings;
    }

    void detect(const Keys& keys) noexcept
    {
        ++frame_;
        pumpCut_.fill(0);
        for (int t = 0; t < core::kTracksPerLooper; ++t) {
            const auto peak = std::max(std::abs(keys[t].left), std::abs(keys[t].right));
            const auto target = std::clamp((peak - .016F) / .104F, 0.F, 1.F);
            auto& level = pump_[t];
            if (target > level)
                level += pumpAttack_ * (target - level);
            else
                level = std::max(target, level - pumpStep_[t]);
            tension_[t] += depthStep_ * (settings_.tension[t] - tension_[t]);
            // Crossfade between fast opening and a held dip, preserving both endpoints.
            const auto fast = level * level * level;
            const auto held = 1.F - (1.F - level) * (1.F - level) * (1.F - level);
            const auto amount = .99F * (fast + tension_[t] * (held - fast));
            for (int l = 0; l < core::kLoopers - 1; ++l) {
                depth_[l][t] += depthStep_ * (targetDepth_[l][t] - depth_[l][t]);
                pumpMix_[l][t] += depthStep_ * (targetMix_[l][t] - pumpMix_[l][t]);
                pumpCut_[l] = std::max(pumpCut_[l], amount * pumpMix_[l][t]);
            }
        }
        for (int i = 0; i < count_; ++i) {
            auto& b = bands_[i];
            b.cut.fill(0);
            for (int t = 0; t < core::kTracksPerLooper; ++t) {
                auto& key = b.keys[t];
                const auto value = key.filter.filter(keys[t], b);
                const auto peak = std::max(std::abs(value.left), std::abs(value.right));
                const auto excess = std::max(0.F, peak - .016F);
                const auto target = excess / (excess + .08F);
                // High tension holds the initial dip and speeds up the tail.
                const auto curve = 1.F + (tension_[t] - .8F) * (1.F - 2.F * key.level);
                key.level += (target - key.level) * (target > key.level ? b.attack : key.release * curve);
                // Overlapping hits share a band; never stack four cuts on the same peak.
                for (int l = 0; l < core::kLoopers - 1; ++l)
                    b.cut[l] = std::max(b.cut[l], depth_[l][t] * key.level);
            }
        }
    }

    // The pad bus is monitored separately from the dry input written to tape.
    StereoFrame monitorPads(int looper, StereoFrame input) noexcept
    {
        if (!settings_.monitorPads)
            return input;
        return processStrip(looper, core::kTracksPerLooper, input);
    }

    StereoFrame process(int looper, int track, StereoFrame input) noexcept
    {
        if (track < 0 || track >= core::kTracksPerLooper)
            return input;
        return processStrip(looper, track, input);
    }

private:
    StereoFrame processStrip(int looper, int track, StereoFrame input) noexcept
    {
        if (looper <= 0 || looper >= core::kLoopers || !settings_.enabled[looper])
            return input;
        auto& lane = strips_[looper - 1][track];
        // A muted or empty tape skips processing. Never replay stale filter history.
        if (lane.lastFrame + 1 != frame_)
            lane.filters = {};
        lane.lastFrame = frame_;
        auto output = input;
        // Subtract only the matching components from the undelayed dry signal.
        for (int i = 0; i < count_; ++i) {
            const auto& b = bands_[i];
            const auto part = lane.filters[i].filter(input, b);
            output.left -= b.cut[looper - 1] * part.left;
            output.right -= b.cut[looper - 1] * part.right;
        }
        const auto gain = 1.F - pumpCut_[looper - 1];
        return {output.left * gain, output.right * gain};
    }

public:
    void reset() noexcept
    {
        strips_ = {};
        pump_.fill(0);
        pumpCut_.fill(0);
        frame_ = 0;
        for (auto& b : bands_) {
            for (auto& key : b.keys) {
                key.filter = {};
                key.level = 0;
            }
            b.cut.fill(0);
        }
    }

private:
    static constexpr float damping = .5F;
    static constexpr int bandCount = 10;

    // State-variable bandpass, normalized to unity at its centre frequency.
    struct Filter {
        StereoFrame low{}, band{};

        template<class Coefficients>
        StereoFrame filter(StereoFrame input, const Coefficients& c) noexcept
        {
            const auto channel = [&](float x, float& lp, float& bp) {
                const auto v = c.a * (bp + c.g * (x - lp));
                lp += 2 * c.g * v;
                bp = 2 * v - bp;
                return damping * v;
            };
            return {channel(input.left, low.left, band.left), channel(input.right, low.right, band.right)};
        }
    };

    struct Band {
        struct Key {
            Filter filter;
            float release = 0, level = 0;
        };
        std::array<Key, core::kTracksPerLooper> keys{};
        std::array<float, core::kLoopers - 1> cut{};
        float g = 0, a = 0, attack = 0, release = 0;
    };
    core::SidechainSettings settings_;
    double rate_ = 0;
    float pumpAttack_ = 0;
    Levels pump_{}, pumpStep_{}, tension_{};
    std::array<Levels, core::kLoopers - 1> pumpMix_{}, targetMix_{};
    std::array<float, core::kLoopers - 1> pumpCut_{};
    std::array<Levels, core::kLoopers - 1> depth_{}, targetDepth_{};
    float depthStep_ = 0;
    int count_ = 0;
    std::array<Band, bandCount> bands_{};
    unsigned long long frame_ = 0;
    struct Strip {
        std::array<Filter, bandCount> filters{};
        unsigned long long lastFrame = 0;
    };
    std::array<std::array<Strip, core::kTracksPerLooper + 1>, core::kLoopers - 1> strips_{};
};

} // namespace loop_rigger::audio
