#include "loop_rigger/audio/RealtimeTelemetry.h"

#include <algorithm>

namespace loop_rigger::audio {

float TrackTapeTelemetry::phase() const noexcept
{
    return lengthSamples > 0
        ? std::clamp(static_cast<float>(positionSamples) / static_cast<float>(lengthSamples), 0.0F, 1.0F)
        : 0.0F;
}

float TrackTapeTelemetry::recordedFraction() const noexcept
{
    return lengthSamples > 0
        ? std::clamp(static_cast<float>(recordedSamples) / static_cast<float>(lengthSamples), 0.0F, 1.0F)
        : 0.0F;
}

} // namespace loop_rigger::audio
