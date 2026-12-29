#pragma once

#include "loop_rigger/core/EngineState.h"

#include <array>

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
    int transportSample = 0;
    std::array<std::array<TrackTapeTelemetry, core::kTracksPerLooper>, core::kLoopers> tracks{};
};

} // namespace loop_rigger::audio
