#include "loop_rigger/audio/LoopTapeEngine.h"
#include "loop_rigger/audio/Repeater.h"
#include "loop_rigger/audio/DrumPads.h"
#include "loop_rigger/audio/SamplerDistortion.h"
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
    engine.processTrackSample(track, 0, 0, 32, {}, 1.0F, {0.6F, 0.6F});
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

void testTempoChangesPreservePhaseAndChangeSpeed()
{
    loop_rigger::audio::LoopTapeEngine engine;
    loop_rigger::audio::RealtimeAudioState state;
    state.bpm = 60.0F;
    auto& track = state.loopers[0].tracks[0];
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 1, 60.0F, 4.0}), "tempo test tape should prepare");
    engine.synchronize(state);
    engine.processTrackSample(track, 0, 0, 0, {0.8F, 0.8F}, 1.0F);
    engine.processTrackSample(track, 0, 0, 15, {0.4F, 0.4F}, 1.0F);

    track.state = loop_rigger::core::TrackState::Playing;
    state.bpm = 120.0F;
    engine.synchronize(state, {nullptr, 15});
    const auto frame = engine.processTrackSample(track, 0, 0, 15, {}, 1.0F);
    expect(near(frame.left, 0.4F), "Changing tempo must not jump to another tape position");
    expect(near(engine.processTrackSample(track, 0, 0, 23, {}, 1.0F).left, 0.4F), "Double tempo halves the cycle");
    expect(engine.telemetry(23).tracks[0][0].positionSamples == 15, "Display must follow tape speed");
    state.bpm = 30.0F;
    engine.synchronize(state, {nullptr, 23});
    expect(near(engine.processTrackSample(track, 0, 0, 24, {}, 1.0F).left, 0.6F), "Interpolate across wrap");
    expect(near(engine.processTrackSample(track, 0, 0, 25, {}, 1.0F).left, 0.8F), "Slow playback reaches the downbeat");
    expect(std::abs(engine.transportBeats(25, 4.0) - 8.0) < 0.00001, "Transport must retain beat phase");
    ++state.alignmentGeneration;
    engine.synchronize(state, {nullptr, 31});
    expect(engine.transportBeats(31, 4.0) == 0 && engine.playbackBeats(31, 4.0) == 8.75,
           "Align changes the grid, not the audio clock");
    expect(near(engine.processTrackSample(track, 0, 0, 31, {}, 1.0F).left, 0.0F)
           && engine.telemetry(31).tracks[0][0].positionSamples == 3,
           "Alignment must not jump to the nonzero attack");
    state.bpm = 60.0F;
    engine.synchronize(state, {nullptr, 33});
    expect(engine.transportBeats(36, 4.0) == 1 && engine.playbackBeats(36, 4.0) == 9.75,
           "Aligned grid and tape continue at the same rate after tempo changes");
    ++state.restartGeneration;
    engine.synchronize(state);
    expect(engine.transportBeats(0, 4.0) == 0, "Hard restart clears the grid offset");
    expect(engine.telemetry(0).tracks[0][0].positionSamples == 0, "Restart resets tempo history");
    state.bpm = 120.0F;
    track.state = loop_rigger::core::TrackState::Recording;
    engine.synchronize(state);
    for (int i = 0; i < 8; ++i)
        engine.processTrackSample(track, 0, 0, i, {0.25F, 0.25F}, 1.0F);
    track.state = loop_rigger::core::TrackState::Playing;
    state.bpm = 60.0F;
    engine.synchronize(state, {nullptr, 8});
    for (int i = 8; i < 24; ++i)
        expect(near(engine.processTrackSample(track, 0, 0, i, {}, 1.0F).left, 0.25F), "Fast overwrite must not leave holes");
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

    loop_rigger::audio::LoopTapeEngine changed;
    track.state = loop_rigger::core::TrackState::Empty;
    changed.synchronize(state);
    state.bpm = 120.0F;
    changed.synchronize(state, {&history, 4, 4, 1.0F});
    track.state = loop_rigger::core::TrackState::Recording;
    expect(changed.prepareRecording({0, 0, 1, 120.0F, 4.0}), "Prepare tape after tempo change");
    changed.synchronize(state, {&history, 4, 4, 1.0F});
    expect(changed.telemetry(4).tracks[0][0].recordedSamples == 2, "Pre-roll must use the previous block's tempo");
    track.state = loop_rigger::core::TrackState::Playing;
    changed.synchronize(state);
    expect(near(changed.processTrackSample(track, 0, 0, 10, {}, 1.0F).left, previous[0]), "Pre-roll attack must retain phase");
}

} // namespace

void testSamplerDistortion()
{
    using loop_rigger::audio::SamplerDistortion;
    SamplerDistortion clean, wet, half, zeroDrive;
    for (auto* fx : {&clean, &wet, &half, &zeroDrive})
        fx->prepare(48000);
    for (int i = 0; i < 128; ++i) {
        const float input = i == 0 ? 0.8F : 0.0F;
        const auto dry = clean.process(input, 1, 0);
        const auto distorted = wet.process(input, 1, 1);
        const auto blend = half.process(input, 1, 0.5F);
        expect(dry == (i == SamplerDistortion::latencySamples ? 0.8F : 0.0F), "Dry impulse retains exact amplitude");
        expect(zeroDrive.process(input, 0, 1) == dry, "Zero drive is clean");
        expect(near(blend, (dry + distorted) * 0.5F), "Dry and wet must share timing");
        if (i == SamplerDistortion::latencySamples)
            expect(std::abs(distorted) < 0.6F && distorted > 0.1F, "Drive rounds a high peak");
        if (i > 2 * SamplerDistortion::latencySamples)
            expect(distorted == 0.0F, "Filter tails decay to silence");
    }
    wet.prepare(44100);
    float level = 0;
    for (int i = 0; i < 128; ++i)
        level = wet.process(0.25F, 1, 1);
    expect(std::abs(level - 0.25F) < 0.001F, "Compensate at reference level");
    wet.prepare(48000);
    expect(wet.process(0, 1, 1) == 0, "Audio restart clears history");
}

void testRepeater()
{
    using namespace loop_rigger::audio;
    Repeater repeat;
    RealtimeAudioState state;
    state.transportPlaying = true;
    state.repeaterDivision = 2;
    repeat.synchronize(state, 0);
    expect(repeat.triggerAt(0, 0.01) == -1, "Grid alone must not trigger");
    state.repeaterSlot = 4;
    state.samplerSlots[4].loaded = true;
    state.samplerSlots[2].loaded = true;
    for (int key = 0; key < 8; ++key) {
        state.repeaterDivision = key;
        repeat.synchronize(state, 0);
        expect(Repeater::hitsPerBar(key) == (1 << key), "Ruler and audio share bar subdivisions");
        const int interval = 2560 >> key;
        for (int sample = 1; sample <= interval * 3; ++sample)
            expect(repeat.triggerAt(sample / 640.0, 1.0 / 640) == (sample % interval ? -1 : 4),
                   "Only selected pad triggers once per subdivision");
    }
    state.repeaterDivision = 2;
    repeat.synchronize(state, 0);
    expect(repeat.triggerAt(1.7, 0.01) == -1, "No off-grid manual hit");
    state.repeaterSlot = 2;
    repeat.synchronize(state, 1.0);
    expect(repeat.triggerAt(1.99, 0.01) == -1 && repeat.triggerAt(2.0, 0.01) == 2, "Replace on next beat");
    LoopTapeEngine clock;
    state.bpm = 120;
    clock.synchronize(state);
    ++state.alignmentGeneration;
    clock.synchronize(state, {nullptr, 1760});
    repeat.synchronize(state, 2.75);
    expect(clock.playbackBeats(1760, 1280) == 2.75, "Alignment must not seek a playing tape");
    for (int i = 0; i < 640 * 12; ++i) {
        const auto beat = clock.playbackBeats(1760 + i, 1280);
        const int hit = repeat.triggerAt(beat, 1.0 / 640);
        expect(hit == (i % 640 == 160 ? 2 : -1), "Silent ruler alignment preserves the live strike's anchor");
    }
    state.repeaterSlot = -1;
    repeat.synchronize(state, 4.0);
    expect(repeat.triggerAt(4.0, 0.01) == -1, "Drop cancels future hits");
    state.repeaterSlot = 4;
    repeat.synchronize(state, 4.125);
    expect(repeat.triggerAt(4.125, 0.01) == -1 && repeat.triggerAt(5.125, 0.01) == 4,
           "New selection starts with a live hit, then a full interval");
    state.samplerSlots[4].loaded = false;
    repeat.synchronize(state, 5.5);
    expect(repeat.triggerAt(6.125, 0.01) == 4, "Captured repeat survives a cleared source");
    // Press ten milliseconds early, then cross the beat in a different audio block.
    state.samplerSlots[4].loaded = true;
    state.samplerSlots[4].playing = true;
    state.bpm = 124;
    state.repeaterDivision = 2;
    Repeater latched;
    constexpr double stride = 124.0 / (60.0 * 48000);
    int count = 0;
    for (int i = 0; i < 96000; ++i) {
        if (i % 257 == 0)
            latched.synchronize(state, 1.0 + (i - 480) * stride);
        const auto beat = 1.0 + (i - 480) * stride;
        if (latched.triggerAt(beat, stride) >= 0) {
            ++count;
            expect(std::abs(i - count / stride) < 1.0, "Each period starts from the original off-grid strike");
        }
    }
    expect(count == 4, "Four full intervals after off-grid selection");
    state.repeaterDivision = 3;
    ++state.samplerSlots[4].triggerCount;
    latched.synchronize(state, 5.2);
    const auto anchor = 1.0 - 480 * stride;
    expect(latched.triggerAt(anchor + 4.5, stride) == 4, "Live pad and rate change retain original groove");
    expect(std::abs(latched.markerOffset(0) - (anchor - 0.5)) < 1.0e-8, "Ruler marks offset of playing copy");
    ++state.repeatAnchorGeneration;
    latched.synchronize(state, 5.625);
    expect(latched.triggerAt(5.625, stride) == -1 && latched.triggerAt(6.125, stride) == 4,
           "Drop and relatch of the same pad between callbacks refreshes anchor");
}

void testPadRecording()
{
    loop_rigger::audio::DrumPads pads;
    pads.prepare(48000);
    pads.trigger(0);
    pads.triggerRepeat(0);
    float livePeak = 0;
    for (int i = 0; i < 128; ++i)
        livePeak = std::max(livePeak, std::abs(pads.next(0.0F)));
    expect(livePeak > 0.001F, "Live pad remains audible at zero repeat gain even on a grid edge");
    pads.prepare(48000);
    pads.triggerRepeat(0);
    for (int i = 0; i < 128; ++i)
        expect(pads.next(0.0F) == 0, "Vol zero silences only automatic strikes");
    pads.prepare(48000);
    loop_rigger::audio::DrumPads manual, copy;
    manual.prepare(48000);
    manual.setPitch(.5F, 0.F);
    manual.trigger(0, 1, 12);
    int crossings = 0;
    float previous = 0;
    for (int i = 0; i < 12000; ++i) {
        const float value = manual.next();
        if (previous <= 0 && value > 0)
            ++crossings;
        previous = value;
    }
    expect(crossings == 28, "Octave doubles 55 Hz to 110 Hz even with pitch effect dry");
    std::array<float, 8> signatures{};
    for (int source = 0; source < 16; ++source) {
        manual.prepare(48000);
        manual.trigger(source % 8, source / 8);
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0, z1 = 0, z2 = 0, energy = 0;
        // BS.1770 K weighting at 48 kHz, fixed window for short one-shots.
        for (int frame = 0; frame < 28800; ++frame) {
            const double x = manual.next();
            expect(std::abs(x) < .75, "Single pad leaves mixing headroom");
            const double y = 1.53512486*x - 2.69169619*x1 + 1.19839281*x2 + 1.69065929*y1 - .73248077*y2;
            const double z = y - 2*y1 + y2 + 1.99004745*z1 - .99007225*z2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            z2 = z1;
            z1 = z;
            energy += z*z;
        }
        const auto level = 10 * std::log10(energy / 28800);
        if (source >= 8)
            expect(std::abs(level + 18.5) < .3, "Bass bank loudness");
        else
            expect(level > -24 && level < -21, "Percussion level with peak-limited trims");
    }
    for (int pad = 0; pad < 8; ++pad) {
        manual.prepare(48000);
        copy.prepare(48000);
        manual.trigger(pad, 1);
        copy.triggerRepeat(pad, 1);
        for (int frame = 0; frame < 2048; ++frame) {
            const auto sample = manual.next();
            expect(near(sample, copy.next(1.0F)), "Bass repeat matches live strike");
            signatures[pad] += sample * sample;
        }
        expect(signatures[pad] > 1, "Bass sample must be audible");
        for (int prior = 0; prior < pad; ++prior)
            expect(!near(signatures[pad], signatures[prior]), "Bass pads have distinct envelopes");
    }
    for (int pad = 0; pad < 8; ++pad) {
        // Isolate each strike: live pads can overlap, but the repeater has one voice.
        manual.prepare(48000);
        copy.prepare(48000);
        manual.trigger(pad);
        copy.triggerRepeat(pad);
        for (int frame = 0; frame < 512; ++frame)
            expect(near(manual.next(), copy.next(1.0F)), "Unity repeat matches live strike for each pad");
    }
    manual.prepare(48000);
    copy.prepare(48000);
    for (int i = 0; i < 1024; ++i) {
        if (i == 0 || i == 480) {
            pads.triggerRepeat(0);
            copy.trigger(0);
        }
        if (i == 220 || i == 750) {
            pads.trigger(0);
            manual.trigger(0);
        }
        expect(near(pads.next(0.35F), manual.next() + 0.35F * copy.next()),
               "Same pad live and repeated must have independent cursors and gain");
    }
    pads.prepare(48000);
    loop_rigger::audio::LoopTapeEngine tape;
    loop_rigger::audio::RealtimeAudioState state;
    state.bpm = 120.0F;
    auto& track = state.loopers[0].tracks[0];
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(tape.prepareRecording({0, 0, 1, 120.0F, 48000.0}), "Prepare normal pad take");
    tape.synchronize(state);
    pads.trigger(0);
    float hit = 0;
    for (int i = 0; i < 128; ++i) {
        hit = pads.next();
        const auto monitor = tape.processTrackSample(track, 0, 0, i, {0.1F, 0.2F}, 0.5F, state.mixPad(hit));
        expect(near(monitor.left, 0.05F) && near(monitor.right, 0.1F), "Direct pad must not be monitored twice");
    }
    expect(std::abs(hit) > 0.001F, "Expected audible drum transient");
    state.samplerVolume = 0.5F;
    state.samplerPan = 1.0F;
    loop_rigger::audio::SamplerDistortion fx;
    fx.prepare(48000);
    float processed = 0;
    for (int i = 0; i < 64; ++i)
        processed = fx.process(0.8F, 1, 1);
    const auto live = state.mixPad(processed);
    tape.processTrackSample(track, 0, 0, 128, {0.1F, 0.2F}, 0.5F, live);
    state.samplerVolume = 0.0F;
    track.state = loop_rigger::core::TrackState::Playing;
    tape.synchronize(state);
    const auto replay = tape.processTrackSample(track, 0, 0, 96127, {}, 1.0F);
    const auto panned = tape.processTrackSample(track, 0, 0, 96128, {}, 1.0F);
    expect(near(panned.left, 0.05F) && near(panned.right, 0.1F + live.right) && near(live.right, 0.125F),
           "Sampler strip affects only the pad and is printed once to stereo tape");
    expect(near(replay.left, 0.05F + hit) && near(replay.right, 0.1F + hit), "Tape must retain mic and pad independently");
}

void testResampleTape()
{
    using namespace loop_rigger::audio;
    using namespace loop_rigger::core;
    TrackAudioState source;
    source.state = TrackState::Playing;
    source.volume = 0.5F;
    source.pan = 0.25F;
    source.inverted = true;
    const StereoFrame raw{0.8F, 0.4F}, monitor{0.1F, 0.05F};
    expect(near(resampleFrame(ResampleMode::SelectedLooper, source, raw, monitor).left, 0), "Exclude unselected tape");
    source.resampleSource = true;
    const auto local = resampleFrame(ResampleMode::SelectedLooper, source, raw, monitor);
    expect(near(local.left, -0.4F) && near(local.right, -0.1F), "Print only track gain, polarity and balance");
    const auto all = resampleFrame(ResampleMode::AllLoopers, source, raw, monitor);
    expect(near(all.left, 0.1F) && near(all.right, 0.05F), "All prints the already mixed signal once");
    LoopTapeEngine tape;
    RealtimeAudioState state;
    state.bpm = 120;
    auto& target = state.loopers[0].tracks[1];
    target.state = TrackState::Resampling;
    expect(tape.prepareRecording({0, 1, 1, 120, 48000}), "Prepare bounce");
    tape.synchronize(state);
    tape.processTrackSample(target, 0, 1, 123, local, 1.0F);
    target.state = TrackState::Playing;
    tape.synchronize(state);
    const auto replay = tape.processTrackSample(target, 0, 1, 96123, {}, 1.0F);
    expect(near(replay.left, local.left) && near(replay.right, local.right), "Phase-aligned stereo bounce");
}

int main()
{
    testResampleTape();
    testSamplerDistortion();
    testRepeater();
    testPadRecording();
    using loop_rigger::audio::barSixteenth;
    for (int i = 0; i < 32; ++i) {
        expect(barSixteenth(i / 4.0) == i % 16, "Sixteenth must advance on each boundary");
        expect(barSixteenth((i * 6000 + 5999) / 24000.0) == i % 16, "Sixteenth must not advance early");
    }
    expect(barSixteenth(-1.0) == -1, "Invalid position should disable the indicator");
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
    testTempoChangesPreservePhaseAndChangeSpeed();
    testRealtimePathDoesNotManageMemory();
    testRecordingStartsWithPhaseAlignedPreRoll();
    std::cout << "Loop tape engine tests passed\n";
    return 0;
}
