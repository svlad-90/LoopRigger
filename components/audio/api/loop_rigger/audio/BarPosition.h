#pragma once

#include <cmath>
#include <cstdint>

namespace loop_rigger::audio {

// Eight eighth notes per 4/4 bar, anchored to the shared transport.
inline int barEighth(std::int64_t sample, double rate, double bpm) noexcept
{
    if (sample < 0 || !(rate > 0) || !(bpm > 0))
        return -1;
    const auto eighths = static_cast<double>(sample) * bpm / (30.0 * rate);
    return static_cast<int>(std::fmod(eighths, 8.0));
}

} // namespace loop_rigger::audio
