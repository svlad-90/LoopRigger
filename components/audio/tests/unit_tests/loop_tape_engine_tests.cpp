#include "loop_rigger/audio/LoopTapeEngine.h"
#include "loop_rigger/audio/LooperSidechain.h"
#include "loop_rigger/audio/Repeater.h"
#include "loop_rigger/audio/RandomScaleArp.h"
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

void testLooperSidechain()
{
    using namespace loop_rigger::audio;
    expect(LooperSidechain::defaultEnabled, "Sidechain starts enabled");
    RealtimeTelemetry::Reduction reading;
    expect(reading.reductionDb() == 0, "Empty destination shows no reduction");
    reading.add(1, -1, .5F, -.5F);
    expect(std::abs(reading.reductionDb() - 6.0206F) < .001F, "Half amplitude displays 6 dB reduction");
    LooperSidechain duck;
    for (const int rate : {44100, 48000, 96000}) {
        duck.prepare(rate);
        const auto tone = [rate](int i, int hz) {
            return .25F * static_cast<float>(std::sin(6.28318530718 * hz * i / rate));
        };
        double low = 0, mid = 0, high = 0, reference = 0;
        for (int i = 0; i < rate; ++i) {
            const auto bass = tone(i, 50);
            const auto body = tone(i, 800);
            const auto hat = tone(i, 6400);
            LooperSidechain::Keys keys{};
            if (i < rate / 3) {
                keys[0].right = bass;
                keys[1].right = body;
            }
            duck.detect(keys);
            expect(duck.process(0, 0, {bass, body}).left == bass, "Key remains dry");
            const auto l2 = duck.process(1, 0, {bass, bass});
            const auto l3 = duck.process(2, 0, {body, 0});
            const auto l4 = duck.process(3, 0, {hat, bass});
            expect(l2.left == l2.right && l2.left == l4.right, "Stereo linked across target loopers");
            if (i > rate / 6 && i < rate / 3) {
                low += l2.left * l2.left;
                mid += l3.left * l3.left;
                high += l4.left * l4.left;
                reference += bass * bass;
            }
            if (i > rate * .95)
                expect(std::abs(l2.left - bass) < .002F, "Gain recovers after key stops");
        }
        expect(low < reference * .75 && mid < reference * .75, "Two simultaneous key peaks duck both bands");
        expect(high > reference * .95 && high < reference * 1.05, "Unrelated highs stay clear");
        duck.reset();
        double hatEnergy = 0, dryEnergy = 0;
        for (int i = 0; i < rate / 4; ++i) {
            const auto hat = tone(i, 6400);
            LooperSidechain::Keys keys{};
            keys[3].left = hat;
            duck.detect(keys);
            const auto out = duck.process(3, 1, {hat, tone(i, 50)});
            if (i > rate / 8) {
                hatEnergy += out.left * out.left;
                dryEnergy += hat * hat;
                expect(std::abs(out.right - tone(i, 50)) < .002F, "Treble leaves distant bass alone");
            }
        }
        expect(hatEnergy < dryEnergy * .75, "Hat ducks matching treble");
        duck.detect({});
        duck.detect({});
        const auto resumed = duck.process(3, 1, {});
        expect(resumed.left == 0 && resumed.right == 0, "Muted tracks cannot leak old filter history");
        duck.reset();
        duck.detect({});
        expect(duck.process(1, 0, {.5F, -.5F}).left == .5F, "Silent key preserves unity");
    }
    // Measure real before/after energy, not the sidechain control envelope.
    duck.prepare(48000);
    loop_rigger::core::SidechainSettings loud;
    loud.depth[1] = {.7F, 0, 0, 0};
    duck.configure(loud);
    RealtimeTelemetry meter;
    for (int i = 0; i < 24000; ++i) {
        const auto x = .25F * static_cast<float>(std::sin(6.28318530718 * 50 * i / 48000));
        LooperSidechain::Keys keys{};
        keys[0].left = x;
        duck.detect(keys);
        const auto output = duck.process(1, 0, {x, x});
        if (i >= 12000)
            meter.sidechainEnergy[0].add(x, x, output.left, output.right);
    }
    const auto& measured = meter.sidechainEnergy[0];
    expect(measured.dry > 0 && measured.wet < measured.dry * .16 && measured.wet > measured.dry * .01,
           "End of spectral range attenuates matched bass by 8-20 dB");

    // At full travel, a short bass hit should duck even a distant high tone.
    for (const int rate : {44100, 48000, 96000}) {
        duck.prepare(rate);
        loud.depth[1] = {1, 0, 0, 0};
        loud.depth[2].fill(0);
        loud.depth[3] = {.1F, 0, 0, 0};
        loud.decay[0] = loud.tension[0] = 1.F;
        duck.configure(loud);
        RealtimeTelemetry::Reduction dip{}, hold{}, tail{}, distant{};
        for (int i = 0; i < rate; ++i) {
            const auto time = static_cast<double>(i) / rate;
            LooperSidechain::Keys keys{};
            if (time >= .1 && time < .18)
                keys[0].right = .35F * static_cast<float>(std::sin(6.28318530718 * 55 * time));
            const auto x = .25F * static_cast<float>(std::sin(6.28318530718 * 6400 * time));
            duck.detect(keys);
            const auto out = duck.process(1, 0, {x, -x});
            expect(near(out.left, -out.right), "Full-band duck preserves stereo balance");
            expect(near(duck.process(2, 0, {x, x}).left, x), "Full-band duck respects zero routing");
            const auto treble = duck.process(3, 0, {x, x});
            if (time >= .1 && time < .34)
                distant.add(x, x, treble.left, treble.right);
            if (time > .14 && time < .18)
                dip.add(x, -x, out.left, out.right);
            if (time > .30 && time < .34)
                hold.add(x, -x, out.left, out.right);
            if (time > .9)
                tail.add(x, -x, out.left, out.right);
        }
        expect(distant.dry > 0 && std::abs(distant.wet / distant.dry - 1) < .01,
               "Unrelated treble at nominal depth stays within one percent of dry energy");
        expect(dip.reductionDb() > 35 && dip.reductionDb() < 45, "Maximum controls give deep broadband ducking");
        expect(hold.reductionDb() > 25 && tail.reductionDb() < .1F, "Max tension holds then fully releases");
    }

    // Monitoring and tape playback share attenuation but not their filter memory.
    duck.prepare(48000);
    loop_rigger::core::SidechainSettings monitor;
    monitor.depth[1] = {1, 0, 0, 0};
    monitor.monitorPads = false;
    monitor.enabled[2] = false;
    duck.configure(monitor);
    const StereoFrame dryPad{.25F, -.25F};
    for (int i = 0; i < 4800; ++i) {
        LooperSidechain::Keys keys{};
        keys[0].left = .4F;
        duck.detect(keys);
        expect(duck.monitorPads(1, dryPad).left == dryPad.left, "Disabled monitoring keeps pads dry");
    }
    monitor.monitorPads = true;
    duck.configure(monitor);
    for (int i = 0; i < 1024; ++i) {
        LooperSidechain::Keys keys{};
        keys[0].left = .4F;
        duck.detect(keys);
        const auto live = duck.monitorPads(1, dryPad);
        const auto tape = duck.process(1, 0, dryPad);
        expect(near(live.left, tape.left) && near(live.right, tape.right) && live.left < .03F,
               "Live pads follow the destination without sharing tape cursors");
        expect(duck.monitorPads(0, dryPad).left == dryPad.left, "Pads never duck on L1");
        expect(duck.monitorPads(2, dryPad).left == dryPad.left && duck.process(2, 0, dryPad).left == dryPad.left,
               "Bypassed destination leaves pads and tapes dry");
    }

    // Same frequency, different source tapes and receiving banks.
    const auto recovery = [&](float decay, float tension) {
        duck.prepare(48000);
        loop_rigger::core::SidechainSettings params;
        params.depth[1] = {1, 0, 0, 0};
        params.depth[2] = {0, 1, 0, 0};
        params.depth[3].fill(0);
        params.decay[0] = decay;
        params.tension[0] = tension;
        duck.configure(params);
        double energy = 0;
        for (int i = 0; i < 14400; ++i) {
            const auto x = .35F * static_cast<float>(std::sin(6.28318530718 * 800 * i / 48000));
            LooperSidechain::Keys keys{};
            if (i < 4800)
                keys[0].left = x;
            duck.detect(keys);
            const auto wet = duck.process(1, 0, {x, x});
            if (i >= 6000 && i < 9600)
                energy += wet.left * wet.left;
            if (i >= 4800) {
                expect(near(duck.process(2, 0, {x, x}).left, x), "L3 ignores T1 when only T2 is routed");
                expect(near(duck.process(3, 0, {x, x}).left, x), "Zero depth disables L4");
            }
        }
        return energy;
    };
    expect(recovery(0, .8F) > recovery(1, .8F) * 1.2, "Higher decay prolongs the dip");
    expect(std::abs(recovery(.6F, 0) - recovery(.6F, 1)) > .1, "Tension reshapes recovery");
}

void testSlowOverdubMonitor()
{
    loop_rigger::audio::LoopTapeEngine engine;
    loop_rigger::audio::RealtimeAudioState state;
    auto& track = state.loopers[0].tracks[0];
    state.bpm = 120.F;
    track.sampleLengthBars = 1;
    track.state = loop_rigger::core::TrackState::Recording;
    expect(engine.prepareRecording({0, 0, 1, 120.F, 8.0}), "Prepare for half-speed take");
    engine.synchronize(state);
    engine.processTrackSample(track, 0, 0, 0, {.2F, .2F}, 1.F);
    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    state.bpm = 60.F;
    track.overdub = true;
    track.state = loop_rigger::core::TrackState::Recording;
    engine.synchronize(state);
    engine.processTrackSample(track, 0, 0, 0, {.4F, 0}, 1.F, {0, .4F});
    const auto half = engine.processTrackSample(track, 0, 0, 1, {}, 1.F);
    expect(near(half.left, .1F) && near(half.right, .1F), "No previous live mic or pad in slow monitor");
    for (int i = 2; i < 32; ++i)
        engine.processTrackSample(track, 0, 0, i, {}, 1.F);
    const auto lap = engine.processTrackSample(track, 0, 0, 32, {}, 1.F);
    expect(near(lap.left, .6F) && near(lap.right, .6F), "Both inputs play on next lap");
}

void testRandomScaleArp()
{
    using namespace loop_rigger::audio;
    RealtimeAudioState state;
    RandomScaleArp arp;
    state.randomHeld = state.transportPlaying = true;
    expect(!arp.synchronize(state, .25), "No sound before pad selection");
    state.scalePad = 2;
    state.scaleBank = 1;
    state.arpBeats = .5;
    expect(arp.synchronize(state, .25), "Press starts the clock");
    int last = -1;
    for (int i = 0; i < 64; ++i) {
        const auto beat = .25 + i * .5;
        const auto note = arp.next(beat, state);
        bool valid = false;
        for (int step = 0; step < 8; ++step)
            valid |= note == state.padScale.offset(step);
        expect(valid && note != last, "Draw a new degree from the current scale");
        last = note;
        expect(arp.next(beat + .499, state) == -1, "No extra hit before the next interval");
        if (i == 31)
            state.padScale.major = true;
    }
    state.randomHeld = false;
    expect(!arp.synchronize(state, 32.25) && arp.next(33, state) == -1, "Release cancels all future hits");
    state.randomHeld = true;
    state.arpBeats = 2;
    expect(arp.synchronize(state, 33) && arp.next(33, state) >= 0 && arp.next(34, state) < 0
           && arp.next(35, state) >= 0, "New press anchors the current record length");
    state.sequence.steps = {3, 3, 1};
    state.sequence.size = 3;
    expect(arp.next(37, state) == state.padScale.offset(3)
           && arp.next(39, state) == state.padScale.offset(3)
           && arp.next(41, state) == state.padScale.offset(1)
           && arp.next(43, state) == state.padScale.offset(3), "Sequence repeats in press order");
    state.sequence.size = 0;
    expect(arp.next(45, state) >= 0, "Empty sequence resumes random steps");

}

void testRecordPlaybackAndOverdub()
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
    engine.processTrackSample(track, 0, 0, 2, {0.4F, 0.4F}, 1.0F);
    engine.synchronize(state);
    engine.processTrackSample(track, 0, 0, 18, {}, 1.0F);

    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 0, {}, 1.0F);
    expect(near(frame.left, 0.25F) && near(frame.right, -0.25F), "playback should return recorded input");

    frame = engine.processTrackSample(track, 0, 0, 18, {}, 1.0F);
    expect(near(frame.left, 0) && near(frame.right, 0), "First recording still overwrites on wrap");
    track.overdub = true;
    track.state = loop_rigger::core::TrackState::Recording;
    loop_rigger::audio::RollingInputBuffer history;
    expect(history.prepare(32), "Prepare a full cycle of silent history");
    const float silence[16]{};
    history.pushBlock(silence, silence, 16);
    history.pushBlock(silence, silence, 16);
    engine.synchronize(state, {&history, 16, 16, 1.0F});
    frame = engine.processTrackSample(track, 0, 0, 16, {0.5F, 0.25F}, 1.0F);
    expect(near(frame.left, 0.75F) && near(frame.right, 0.F), "Monitor mixes tape and microphone");
    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 16, {}, 1.0F);
    expect(near(frame.left, 0.75F) && near(frame.right, 0.F), "Overdub adds both channels");
    frame = engine.processTrackSample(track, 0, 0, 17, {}, 1.0F);
    expect(near(frame.left, 0.3F), "Unvisited tape must survive a partial take");
    track.state = loop_rigger::core::TrackState::Recording;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 32, {}, 1.0F, {0.6F, 0.6F});
    expect(near(frame.left, .75F) && near(frame.right, 0), "Pad is monitored only via direct path");
    frame = engine.processTrackSample(track, 0, 0, 48, {}, 1.0F);
    expect(near(frame.left, 1) && near(frame.right, .6F), "Overdub persists across wraps with bounded peaks");
    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 64, {}, 1.0F);
    expect(near(frame.left, 1) && near(frame.right, .6F), "Silence preserves overdub");
    track.overdub = false;
    track.state = loop_rigger::core::TrackState::Recording;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 80, {}, 1.F);
    expect(near(frame.left, 0) && near(frame.right, 0), "Replace excludes existing audio");
    track.state = loop_rigger::core::TrackState::Playing;
    engine.synchronize(state);
    frame = engine.processTrackSample(track, 0, 0, 96, {}, 1.F);
    expect(near(frame.left, 0) && near(frame.right, 0), "Replace erases visited cells");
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
    track.overdub = true;
    track.state = loop_rigger::core::TrackState::Recording;
    engine.synchronize(state);
    for (int i = 0; i < 8; ++i)
        engine.processTrackSample(track, 0, 0, i, {0.25F, 0.25F}, 1.0F);
    track.state = loop_rigger::core::TrackState::Playing;
    state.bpm = 60.0F;
    engine.synchronize(state, {nullptr, 8});
    for (int i = 8; i < 24; ++i) {
        const auto expected = i == 8 ? 1.0F : i == 23 ? 0.65F : 0.25F;
        expect(near(engine.processTrackSample(track, 0, 0, i, {}, 1.0F).left, expected),
               "Fast overdub adds once per tape cell without holes");
    }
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
    for (int source = 0; source < 24; ++source) {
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
        if (source >= 16)
            expect(level > -22.1 && level < -20.9, "Kick bank target -21 dB with up to 1 dB peak allowance");
        else if (source >= 8)
            expect(std::abs(level + 18.5) < .3, "Bass bank loudness");
        else
            expect(level > -24 && level < -21, "Percussion level with peak-limited trims");
    }
    for (int pad = 0; pad < 8; ++pad) {
        manual.prepare(48000);
        copy.prepare(48000);
        manual.trigger(pad, 2);
        copy.triggerRepeat(pad, 2);
        for (int frame = 0; frame < 2048; ++frame) {
            const auto sample = manual.next();
            expect(near(sample, copy.next(1.F)), "Pr.3 repeat matches live kick");
            signatures[pad] += sample * sample;
        }
        expect(signatures[pad] > 1, "Kick must be audible");
        for (int prior = 0; prior < pad; ++prior)
            expect(!near(signatures[pad], signatures[prior]), "Kick attacks differ");
    }
    signatures.fill(0);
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
    testLooperSidechain();
    testSlowOverdubMonitor();
    testRandomScaleArp();
    testRecordPlaybackAndOverdub();
    testDifferentLengthStartsCleanTape();
    testTempoChangesPreservePhaseAndChangeSpeed();
    testRealtimePathDoesNotManageMemory();
    testRecordingStartsWithPhaseAlignedPreRoll();
    std::cout << "Loop tape engine tests passed\n";
    return 0;
}
