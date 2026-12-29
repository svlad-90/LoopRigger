#include "loop_rigger/audio/RealtimeStateQueue.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace loop_rigger::audio {

namespace {

constexpr std::size_t kQueueSlots = 1024;
static_assert(std::is_trivially_copyable_v<RealtimeAudioState>);
static_assert(std::atomic<std::size_t>::is_always_lock_free);

} // namespace

struct RealtimeStateQueue::Impl {
    std::array<RealtimeAudioState, kQueueSlots> states{};
    alignas(64) std::atomic<std::size_t> writePosition{0};
    alignas(64) std::atomic<std::size_t> readPosition{0};
};

RealtimeStateQueue::RealtimeStateQueue()
    : impl_(std::make_unique<Impl>())
{
}

RealtimeStateQueue::~RealtimeStateQueue() = default;
RealtimeStateQueue::RealtimeStateQueue(RealtimeStateQueue&&) noexcept = default;
RealtimeStateQueue& RealtimeStateQueue::operator=(RealtimeStateQueue&&) noexcept = default;

void RealtimeStateQueue::reset() noexcept
{
    impl_->readPosition.store(0, std::memory_order_relaxed);
    impl_->writePosition.store(0, std::memory_order_relaxed);
}

bool RealtimeStateQueue::push(const RealtimeAudioState& state) noexcept
{
    const auto write = impl_->writePosition.load(std::memory_order_relaxed);
    const auto next = (write + 1) % kQueueSlots;
    if (next == impl_->readPosition.load(std::memory_order_acquire)) {
        return false;
    }
    impl_->states[write] = state;
    impl_->writePosition.store(next, std::memory_order_release);
    return true;
}

bool RealtimeStateQueue::canPush() const noexcept
{
    const auto write = impl_->writePosition.load(std::memory_order_relaxed);
    const auto next = (write + 1) % kQueueSlots;
    return next != impl_->readPosition.load(std::memory_order_acquire);
}

bool RealtimeStateQueue::pop(RealtimeAudioState& state) noexcept
{
    const auto read = impl_->readPosition.load(std::memory_order_relaxed);
    if (read == impl_->writePosition.load(std::memory_order_acquire)) {
        return false;
    }
    state = impl_->states[read];
    impl_->readPosition.store((read + 1) % kQueueSlots, std::memory_order_release);
    return true;
}

} // namespace loop_rigger::audio
