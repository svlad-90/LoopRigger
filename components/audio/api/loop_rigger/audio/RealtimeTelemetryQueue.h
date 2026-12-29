#pragma once

#include "loop_rigger/audio/RealtimeTelemetry.h"

#include <memory>

namespace loop_rigger::audio {

class RealtimeTelemetryQueue {
public:
    RealtimeTelemetryQueue();
    ~RealtimeTelemetryQueue();

    RealtimeTelemetryQueue(RealtimeTelemetryQueue&&) noexcept;
    RealtimeTelemetryQueue& operator=(RealtimeTelemetryQueue&&) noexcept;

    RealtimeTelemetryQueue(const RealtimeTelemetryQueue&) = delete;
    RealtimeTelemetryQueue& operator=(const RealtimeTelemetryQueue&) = delete;

    void reset() noexcept;
    bool push(const RealtimeTelemetry& telemetry) noexcept;
    bool pop(RealtimeTelemetry& telemetry) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace loop_rigger::audio
