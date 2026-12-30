#pragma once

#include <cmath>

namespace loop_rigger::audio {

// Use accumulated transport beats so tempo changes preserve the current phase.
inline int barSixteenth(double beats) noexcept
{
    if (!std::isfinite(beats) || beats < 0)
        return -1;
    return static_cast<int>(std::fmod(beats, 4.0) * 4.0);
}

} // namespace loop_rigger::audio
