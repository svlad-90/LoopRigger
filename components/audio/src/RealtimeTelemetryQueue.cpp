#include "loop_rigger/audio/RealtimeTelemetryQueue.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace loop_rigger::audio {

namespace {

constexpr std::size_t kQueueSlots = 128;
static_assert(std::is_trivially_copyable_v<RealtimeTelemetry>);
static_assert(std::atomic<std::size_t>::is_always_lock_free);

} // namespace

struct RealtimeTelemetryQueue::Impl {
    std::array<RealtimeTelemetry, kQueueSlots> values{};
    alignas(64) std::atomic<std::size_t> writePosition{0};
    alignas(64) std::atomic<std::size_t> readPosition{0};
};

RealtimeTelemetryQueue::RealtimeTelemetryQueue()
    : impl_(std::make_unique<Impl>())
{
}

RealtimeTelemetryQueue::~RealtimeTelemetryQueue() = default;
RealtimeTelemetryQueue::RealtimeTelemetryQueue(RealtimeTelemetryQueue&&) noexcept = default;
RealtimeTelemetryQueue& RealtimeTelemetryQueue::operator=(RealtimeTelemetryQueue&&) noexcept = default;

void RealtimeTelemetryQueue::reset() noexcept
{
    impl_->readPosition.store(0, std::memory_order_relaxed);
    impl_->writePosition.store(0, std::memory_order_relaxed);
}

bool RealtimeTelemetryQueue::push(const RealtimeTelemetry& telemetry) noexcept
{
    const auto write = impl_->writePosition.load(std::memory_order_relaxed);
    const auto next = (write + 1) % kQueueSlots;
    if (next == impl_->readPosition.load(std::memory_order_acquire)) {
        return false;
    }
    impl_->values[write] = telemetry;
    impl_->writePosition.store(next, std::memory_order_release);
    return true;
}

bool RealtimeTelemetryQueue::pop(RealtimeTelemetry& telemetry) noexcept
{
    const auto read = impl_->readPosition.load(std::memory_order_relaxed);
    if (read == impl_->writePosition.load(std::memory_order_acquire)) {
        return false;
    }
    telemetry = impl_->values[read];
    impl_->readPosition.store((read + 1) % kQueueSlots, std::memory_order_release);
    return true;
}

} // namespace loop_rigger::audio
