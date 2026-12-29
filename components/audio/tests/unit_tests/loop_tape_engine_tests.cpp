#include "loop_rigger/audio/LoopTapeEngine.h"
#include "loop_rigger/audio/DrumPads.h"
#include "loop_rigger/audio/BarPosition.h"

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

void testRecordPlaybackAndOverwrite()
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
    engine.processTrackSample(track, 0, 0, 1, {0.3F, -0.3F}, 1.0F);

    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 0, {}, 1.0F);
    expect(near(frame.left, 0.25F) && near(frame.right, -0.25F), "playback should return recorded input");

    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 1, 60.0F, 4.0}), "replacement take should prepare");
    loop_rigger::audio::RollingInputBuffer history;
    expect(history.prepare(32), "Prepare a full cycle of silent history");
    const float silence[16]{};
    history.pushBlock(silence, silence, 16);
    history.pushBlock(silence, silence, 16);
    engine.synchronize(state, {&history, 16, 16, 1.0F});
    frame = engine.processTrackSample(track, 0, 0, 16, {0.5F, 0.25F}, 1.0F);
    expect(near(frame.left, 0.5F) && near(frame.right, 0.25F), "Monitor should exclude the old pass");
    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 16, {}, 1.0F);
    expect(near(frame.left, 0.5F) && near(frame.right, 0.25F), "New take replaces old audio");
    frame = engine.processTrackSample(track, 0, 0, 17, {}, 1.0F);
    expect(near(frame.left, 0.3F), "Unvisited tape must survive a partial take");
    track.state = loop_rigger::core::TrackState::Recording;
    engine.synchronize(state);
    engine.processTrackSample(track, 0, 0, 32, {}, 1.0F, 0.6F);
    frame = engine.processTrackSample(track, 0, 0, 48, {}, 1.0F);
    expect(near(frame.left, 0) && near(frame.right, 0), "Next pass should not monitor previous audio");
    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 64, {}, 1.0F);
    expect(near(frame.left, 0) && near(frame.right, 0), "Silence must erase a pad on wrap");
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

void testPadRecording()
{
    loop_rigger::audio::DrumPads pads;
    pads.prepare(48000);
    loop_rigger::audio::LoopTapeEngine tape;
    loop_rigger::audio::RealtimeAudioState state;
    auto& track = state.loopers[0].tracks[0];
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(tape.prepareRecording({0, 0, 1, 120.0F, 48000.0}), "Prepare normal pad take");
    tape.synchronize(state);
    pads.trigger(0);
    float hit = 0;
    for (int i = 0; i < 128; ++i) {
        hit = pads.next();
        const auto monitor = tape.processTrackSample(track, 0, 0, i, {0.1F, 0.2F}, 0.5F, hit);
        expect(near(monitor.left, 0.05F) && near(monitor.right, 0.1F), "Direct pad must not be monitored twice");
    }
    expect(std::abs(hit) > 0.001F, "Expected audible drum transient");
    track.state = loop_rigger::core::TrackState::Playing;
    tape.synchronize(state);
    const auto replay = tape.processTrackSample(track, 0, 0, 96127, {}, 1.0F);
    expect(near(replay.left, 0.05F + hit) && near(replay.right, 0.1F + hit), "Tape must retain mic and pad independently");
}

int main()
{
    testPadRecording();
    using loop_rigger::audio::barEighth;
    for (int i = 0; i < 16; ++i) {
        expect(barEighth(i * 12000, 48000, 120) == i % 8, "Eighth must advance on each boundary");
        expect(barEighth(i * 12000 + 11999, 48000, 120) == i % 8, "Eighth must not advance early");
    }
    expect(barEighth(44100, 44100, 120) == 4, "Bar indicator must respect device rate");
    expect(barEighth(0, 0, 124) == -1, "No audio clock should disable the indicator");
    for (int divisor = 2; divisor <= 64; divisor *= 2) {
        loop_rigger::audio::LoopTapeEngine tape;
        loop_rigger::audio::RealtimeAudioState state;
        auto& track = state.loopers[0].tracks[0];
        track.sampleLengthBars = 1.0 / divisor;
        track.state = loop_rigger::core::TrackState::Recording;
        expect(tape.prepareRecording({0, 0, track.sampleLengthBars, 124.0F, 48000.0}), "Prepare fractional tape");
        tape.synchronize(state);
        const auto bar = 48000.0 * 240 / 124;
        const int boundary = static_cast<int>(std::round(128 * bar));
        expect(tape.telemetry(boundary).tracks[0][0].positionSamples == 0, "Stay aligned after 128 bars");
        tape.processTrackSample(track, 0, 0, 0, {0.5F, 0.5F}, 1.0F);
        track.state = loop_rigger::core::TrackState::Playing;
        tape.synchronize(state);
        const int repeat = static_cast<int>(std::round(bar / divisor));
        expect(near(tape.processTrackSample(track, 0, 0, repeat, {}, 1.0F).left, 0.5F), "Repeat on fractional boundary");
    }
    testRecordPlaybackAndOverwrite();
    testDifferentLengthStartsCleanTape();
    testRecordedTapeDoesNotResizeWithTempo();
    testRealtimePathDoesNotManageMemory();
    testRecordingStartsWithPhaseAlignedPreRoll();
    std::cout << "Loop tape engine tests passed\n";
    return 0;
}
