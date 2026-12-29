#include "loop_rigger/audio/RollingInputBuffer.h"

#include <atomic>
#include <cmath>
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

void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

void operator delete[](void* memory) noexcept
{
    ::operator delete(memory);
}

void operator delete[](void* memory, std::size_t) noexcept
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

bool near(float actual, float expected)
{
    return std::abs(actual - expected) < 0.0001F;
}

void testCurrentBlockAndHistory()
{
    loop_rigger::audio::RollingInputBuffer buffer;
    expect(buffer.prepare(5), "rolling input storage should prepare");
    const float left[] = {0.1F, 0.2F, 0.3F};
    const float right[] = {-0.1F, -0.2F, -0.3F};
    const auto peak = buffer.pushBlock(left, right, 3);

    expect(near(peak, 0.3F), "push should report the input peak");
    expect(near(buffer.currentBlockFrame(1).left, 0.2F), "current block should preserve sample order");
    expect(near(buffer.historyFrame(0).right, -0.3F), "history zero should be the newest sample");
    expect(near(buffer.historyFrame(2).left, 0.1F), "history should reach the oldest valid sample");
    expect(buffer.historySize() == 3, "history size should report valid samples");
}

void testWrapAndMonoDuplication()
{
    loop_rigger::audio::RollingInputBuffer buffer;
    expect(buffer.prepare(5), "wrap storage should prepare");
    const float first[] = {1.0F, 2.0F, 3.0F};
    const float second[] = {4.0F, 5.0F, 6.0F, 7.0F};
    buffer.pushBlock(first, nullptr, 3);
    buffer.pushBlock(second, nullptr, 4);

    expect(buffer.historySize() == 5, "history should stop at capacity");
    expect(near(buffer.currentBlockFrame(0).left, 4.0F), "wrapped current block should retain its first sample");
    expect(near(buffer.currentBlockFrame(3).right, 7.0F), "mono input should duplicate into right channel");
    expect(near(buffer.frameBeforeCurrentBlock(1).left, 3.0F), "pre-roll lookup should start immediately before the current block");
    expect(near(buffer.historyFrame(4).left, 3.0F), "wrap should retain the newest capacity-sized window");
}

void testRealtimePushDoesNotAllocate()
{
    loop_rigger::audio::RollingInputBuffer buffer;
    expect(buffer.prepare(8), "realtime storage should prepare");
    const float samples[] = {0.1F, 0.2F, 0.3F, 0.4F};

    allocationCount.store(0, std::memory_order_relaxed);
    countAllocations.store(true, std::memory_order_relaxed);
    buffer.pushBlock(samples, samples, 4);
    const auto frame = buffer.currentBlockFrame(2);
    const auto history = buffer.historyFrame(0);
    buffer.reset();
    countAllocations.store(false, std::memory_order_relaxed);

    expect(allocationCount.load(std::memory_order_relaxed) == 0, "realtime rolling input path must not allocate");
    expect(near(frame.left, 0.3F) && near(history.right, 0.4F), "realtime reads should preserve captured samples");
}

} // namespace

int main()
{
    testCurrentBlockAndHistory();
    testWrapAndMonoDuplication();
    testRealtimePushDoesNotAllocate();
    std::cout << "Rolling input buffer tests passed\n";
    return 0;
}
