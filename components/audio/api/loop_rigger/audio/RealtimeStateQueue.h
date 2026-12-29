#pragma once

#include "loop_rigger/audio/RealtimeAudioState.h"

#include <memory>

namespace loop_rigger::audio {

class RealtimeStateQueue {
public:
    RealtimeStateQueue();
    ~RealtimeStateQueue();

    RealtimeStateQueue(RealtimeStateQueue&&) noexcept;
    RealtimeStateQueue& operator=(RealtimeStateQueue&&) noexcept;

    RealtimeStateQueue(const RealtimeStateQueue&) = delete;
    RealtimeStateQueue& operator=(const RealtimeStateQueue&) = delete;

    // Reset only while producer and consumer are stopped.
    void reset() noexcept;

    // Single-producer / single-consumer operations. Neither allocates or locks.
    bool canPush() const noexcept;
    bool push(const RealtimeAudioState& state) noexcept;
    bool pop(RealtimeAudioState& state) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace loop_rigger::audio
