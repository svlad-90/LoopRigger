#include "loop_rigger/audio/RealtimeStateQueue.h"
#include "loop_rigger/audio/RealtimeTelemetryQueue.h"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <new>
#include <string>

namespace {

std::atomic<bool> countAllocations{false};
std::atomic<int> allocationCount{0};

} // namespace

void* operator new(std::size_t size)
{
    if (countAllocations.load(std::memory_order_relaxed)) {
        allocationCount.fetch_add(1, std::memory_order_relaxed);
    }
    if (auto* memory = std::malloc(size)) {
        return memory;
    }
    throw std::bad_alloc();
}

void operator delete(void* memory) noexcept
{
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept
{
    ::operator delete(memory);
}

namespace {

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testPreservesEveryTransitionInOrder()
{
    loop_rigger::audio::RealtimeStateQueue queue;
    loop_rigger::audio::RealtimeAudioState empty;
    loop_rigger::audio::RealtimeAudioState recording;
    loop_rigger::audio::RealtimeAudioState playing;
    recording.loopers[0].tracks[0].state = loop_rigger::core::TrackState::Recording;
    playing.loopers[0].tracks[0].state = loop_rigger::core::TrackState::Playing;

    expect(queue.push(empty), "empty transition should enqueue");
    expect(queue.push(recording), "record transition should enqueue");
    expect(queue.push(playing), "play transition should enqueue");

    loop_rigger::audio::RealtimeAudioState output;
    expect(queue.pop(output) && output.loopers[0].tracks[0].state == loop_rigger::core::TrackState::Empty,
        "empty transition should be consumed first");
    expect(queue.pop(output) && output.loopers[0].tracks[0].state == loop_rigger::core::TrackState::Recording,
        "record transition should be consumed second");
    expect(queue.pop(output) && output.loopers[0].tracks[0].state == loop_rigger::core::TrackState::Playing,
        "play transition should be consumed third");
    expect(!queue.pop(output), "queue should be empty after all transitions");
}

void testRealtimeOperationsDoNotAllocate()
{
    loop_rigger::audio::RealtimeStateQueue queue;
    loop_rigger::audio::RealtimeTelemetryQueue telemetryQueue;
    loop_rigger::audio::RealtimeAudioState input;
    loop_rigger::audio::RealtimeAudioState output;
    loop_rigger::audio::RealtimeTelemetry telemetryInput;
    loop_rigger::audio::RealtimeTelemetry telemetryOutput;
    telemetryInput.transportSample = 42;

    allocationCount.store(0, std::memory_order_relaxed);
    countAllocations.store(true, std::memory_order_relaxed);
    const auto pushed = queue.push(input);
    const auto popped = queue.pop(output);
    const auto telemetryPushed = telemetryQueue.push(telemetryInput);
    const auto telemetryPopped = telemetryQueue.pop(telemetryOutput);
    countAllocations.store(false, std::memory_order_relaxed);

    expect(pushed && popped, "realtime queue should transfer a snapshot");
    expect(telemetryPushed && telemetryPopped && telemetryOutput.transportSample == 42,
        "telemetry queue should transfer a snapshot");
    expect(allocationCount.load(std::memory_order_relaxed) == 0, "realtime queue operations must not allocate");
}

} // namespace

int main()
{
    testPreservesEveryTransitionInOrder();
    testRealtimeOperationsDoNotAllocate();
    std::cout << "Realtime state queue tests passed\n";
    return 0;
}
