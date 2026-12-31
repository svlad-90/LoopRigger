#pragma once

#include "loop_rigger/core/EngineState.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace loop_rigger::audio {

struct TrackTapeTelemetry {
    int lengthSamples = 0;
    int recordedSamples = 0;
    int positionSamples = 0;
    bool hasAudio = false;
    bool acceptingRecording = false;

    float phase() const noexcept;
    float recordedFraction() const noexcept;
};

struct RealtimeTelemetry {
    // Energy over the same time window on each side of the processor.
    struct Reduction {
        double dry = 0, wet = 0;
        float reductionDb() const noexcept
        {
            if (dry <= 1.e-7 || wet >= dry)
                return 0.F;
            return static_cast<float>(-10 * std::log10(std::max(1.e-8, wet / dry)));
        }
        void add(float inLeft, float inRight, float outLeft, float outRight) noexcept
        {
            dry += inLeft * inLeft + inRight * inRight;
            wet += outLeft * outLeft + outRight * outRight;
        }
    };
    std::array<float, core::kTracksPerLooper> sidechainKeys{};
    float sidechainSourcePeak = 0;
    std::array<Reduction, core::kLoopers - 1> sidechainEnergy{};
    int transportSample = 0;
    std::array<std::array<TrackTapeTelemetry, core::kTracksPerLooper>, core::kLoopers> tracks{};
};

} // namespace loop_rigger::audio
