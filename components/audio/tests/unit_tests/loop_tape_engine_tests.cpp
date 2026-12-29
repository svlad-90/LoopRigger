#include "loop_rigger/audio/LoopTapeEngine.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <new>
#include <string>

namespace {

std::atomic<bool> countMemoryOperations{false};
std::atomic<int> allocationCount{0};
std::atomic<int> deallocationCount{0};

} // namespace

void* operator new(std::size_t size)
{
    if (countMemoryOperations.load(std::memory_order_relaxed)) {
        allocationCount.fetch_add(1, std::memory_order_relaxed);
    }
    if (auto* memory = std::malloc(size)) {
        return memory;
    }
    throw std::bad_alloc();
}

void operator delete(void* memory) noexcept
{
    if (countMemoryOperations.load(std::memory_order_relaxed)) {
        deallocationCount.fetch_add(1, std::memory_order_relaxed);
    }
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept
{
    operator delete(memory);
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

void testRecordPlaybackAndSameLengthOverdub()
{
    loop_rigger::audio::LoopTapeEngine engine;
    loop_rigger::audio::RealtimeAudioState state;
    state.bpm = 60.0F;
    auto& track = state.loopers[0].tracks[0];
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;

    expect(engine.prepareRecording({0, 0, 1, 60.0F, 4.0}), "recording storage should prepare");
    engine.synchronize(state);
    auto frame = engine.processTrackSample(track, 0, 0, 0, {0.25F, -0.25F}, 1.0F);
    expect(near(frame.left, 0.25F) && near(frame.right, -0.25F), "first pass should record input");

    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 0, {}, 1.0F);
    expect(near(frame.left, 0.25F) && near(frame.right, -0.25F), "playback should return recorded input");

    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 1, 60.0F, 4.0}), "overdub candidate should prepare");
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 0, {0.5F, 0.25F}, 1.0F);
    expect(near(frame.left, 0.75F) && near(frame.right, 0.0F), "same-length recording should overdub existing tape");
}

void testDifferentLengthStartsCleanTape()
{
    loop_rigger::audio::LoopTapeEngine engine;
    loop_rigger::audio::RealtimeAudioState state;
    state.bpm = 60.0F;
    auto& track = state.loopers[0].tracks[0];
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 1, 60.0F, 4.0}), "initial tape should prepare");
    engine.synchronize(state);
    engine.processTrackSample(track, 0, 0, 0, {0.8F, 0.8F}, 1.0F);

    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    track.sampleLengthBars = 2;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 2, 60.0F, 4.0}), "replacement tape should prepare");
    engine.synchronize(state);

    const auto frame = engine.processTrackSample(track, 0, 0, 0, {0.1F, 0.2F}, 1.0F);
    expect(near(frame.left, 0.1F) && near(frame.right, 0.2F), "different length should replace old tape content");
}

void testRecordedTapeDoesNotResizeWithTempo()
{
    loop_rigger::audio::LoopTapeEngine engine;
    loop_rigger::audio::RealtimeAudioState state;
    state.bpm = 60.0F;
    auto& track = state.loopers[0].tracks[0];
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 1, 60.0F, 4.0}), "tempo test tape should prepare");
    engine.synchronize(state);
    engine.processTrackSample(track, 0, 0, 15, {0.4F, 0.4F}, 1.0F);

    track.state = loop_rigger::core::TrackState::Playing;
    state.bpm = 120.0F;
    engine.synchronize(state);
    const auto frame = engine.processTrackSample(track, 0, 0, 15, {}, 1.0F);
    expect(near(frame.left, 0.4F), "tempo changes should not resize an existing physical tape");
}

void testRealtimePathDoesNotManageMemory()
{
    loop_rigger::audio::LoopTapeEngine engine;
    loop_rigger::audio::RealtimeAudioState state;
    state.bpm = 60.0F;
    auto& track = state.loopers[0].tracks[0];
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 1, 60.0F, 4.0}), "realtime test tape should prepare");
    loop_rigger::audio::RollingInputBuffer history;
    expect(history.prepare(8), "realtime history should prepare");
    const float input[] = {0.1F, 0.2F, 0.3F, 0.4F};
    history.pushBlock(input, input, 4);
    history.pushBlock(input, input, 4);

    allocationCount.store(0, std::memory_order_relaxed);
    deallocationCount.store(0, std::memory_order_relaxed);
    countMemoryOperations.store(true, std::memory_order_relaxed);
    engine.synchronize(state, {&history, 4, 4, 1.0F});
    engine.processTrackSample(track, 0, 0, 0, {0.2F, 0.2F}, 1.0F);
    track.state = loop_rigger::core::TrackState::Empty;
    engine.synchronize(state);
    countMemoryOperations.store(false, std::memory_order_relaxed);

    const auto allocations = allocationCount.load(std::memory_order_relaxed);
    const auto deallocations = deallocationCount.load(std::memory_order_relaxed);
    expect(allocations == 0, "realtime tape path must not allocate");
    expect(deallocations == 0, "realtime tape path must not free storage");
}

void testRecordingStartsWithPhaseAlignedPreRoll()
{
    loop_rigger::audio::RollingInputBuffer history;
    expect(history.prepare(16), "pre-roll history should prepare");
    const float previous[] = {0.1F, 0.2F, 0.3F, 0.4F};
    const float current[] = {0.0F, 0.0F, 0.0F, 0.0F};
    history.pushBlock(previous, previous, 4);
    history.pushBlock(current, current, 4);

    loop_rigger::audio::LoopTapeEngine engine;
    loop_rigger::audio::RealtimeAudioState state;
    state.bpm = 60.0F;
    auto& track = state.loopers[0].tracks[0];
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 1, 60.0F, 4.0}), "pre-roll tape should prepare");
    engine.synchronize(state, {&history, 4, 4, 1.0F});
    const auto telemetry = engine.telemetry(6).tracks[0][0];
    expect(telemetry.lengthSamples == 16, "telemetry should expose physical tape length");
    expect(telemetry.recordedSamples == 4, "telemetry should expose recorded coverage");
    expect(telemetry.positionSamples == 6, "telemetry should expose shared-transport tape phase");
    expect(telemetry.acceptingRecording, "telemetry should expose active recording state");

    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    for (int sample = 0; sample < 4; ++sample) {
        const auto frame = engine.processTrackSample(track, 0, 0, sample, {}, 1.0F);
        expect(near(frame.left, previous[sample]), "pre-roll should keep its original shared-transport position");
    }
}

} // namespace

int main()
{
    testRecordPlaybackAndSameLengthOverdub();
    testDifferentLengthStartsCleanTape();
    testRecordedTapeDoesNotResizeWithTempo();
    testRealtimePathDoesNotManageMemory();
    testRecordingStartsWithPhaseAlignedPreRoll();
    std::cout << "Loop tape engine tests passed\n";
    return 0;
}
