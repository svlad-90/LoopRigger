#include "loop_rigger/control/ControlMapping.h"
#include "loop_rigger/control/ClearLooperGesture.h"
#include "loop_rigger/core/LiveLoopingEngine.h"

#if LIVELOOPING_HAS_PROFILE_IO
#include "loop_rigger/profile_io/ProfileLoader.h"
#include "loop_rigger/profile_io/SurfaceLayoutGeometry.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <tuple>

using loop_rigger::core::CommandType;
using loop_rigger::core::ControllerCommand;
using loop_rigger::core::ControllerId;
using loop_rigger::core::InputTarget;
using loop_rigger::core::LiveLoopingEngine;
using loop_rigger::core::kRemixerModes;
using loop_rigger::control::MidiEvent;
using loop_rigger::control::MidiMapper;
using loop_rigger::control::MidiMessageType;
using loop_rigger::core::ResampleMode;
using loop_rigger::core::TrackState;
using loop_rigger::control::WidgetEvent;
using loop_rigger::control::WidgetEventType;
using loop_rigger::control::makeMicKaossPadProfile;
using loop_rigger::control::makeSynthKaossPadProfile;
using loop_rigger::control::makeYaeltexLiveLoopingProfile;
using loop_rigger::control::normalizeMidiValue;
#if LIVELOOPING_HAS_PROFILE_IO
using loop_rigger::profile_io::loadControllerProfileFromFile;
using loop_rigger::profile_io::loadControlSurfaceLayoutFromFile;
using loop_rigger::profile_io::loadDevicePackageFromDirectory;
using loop_rigger::profile_io::hasScript;
using loop_rigger::profile_io::containsSurfaceBounds;
using loop_rigger::profile_io::findSurfaceGroupGeometry;
using loop_rigger::profile_io::profileSurfaceLayout;
using loop_rigger::profile_io::summarizeSurfaceGroups;
using loop_rigger::profile_io::surfaceBoundsOverlap;
using loop_rigger::profile_io::visualSurfaceBounds;
#endif

namespace {

int failures = 0;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << "\n";
    }
}

void expectYaeltexFeedbackContract(
    const loop_rigger::control::ControllerProfile& profile,
    const std::string& context)
{
    std::set<std::tuple<int, int, int>> feedbackAddresses;
    for (const auto& widget : profile.widgets) {
        if (!widget.feedback.has_value()) {
            continue;
        }
        const auto& feedbackMidi = widget.feedback->midi;
        const auto address = std::make_tuple(static_cast<int>(feedbackMidi.type), feedbackMidi.channel, feedbackMidi.number);
        expect(feedbackAddresses.insert(address).second, context + " feedback addresses must be unique: " + widget.id);
        const auto hasMatchingInput = std::any_of(profile.bindings.begin(), profile.bindings.end(), [&](const auto& binding) {
            return binding.widgetId == widget.id
                && binding.midi.has_value()
                && binding.midi->type == feedbackMidi.type
                && binding.midi->channel == feedbackMidi.channel
                && binding.midi->number == feedbackMidi.number;
        });
        expect(hasMatchingInput, context + " feedback must match the physical input binding: " + widget.id);
    }
}

ControllerCommand inputCommand(InputTarget target, CommandType type, int index = 0, float value = 0.0F)
{
    ControllerCommand command;
    command.controller = target == InputTarget::Mic ? ControllerId::MicKaossPad : ControllerId::SynthKaossPad;
    command.inputTarget = target;
    command.type = type;
    command.index = index;
    command.value = value;
    return command;
}

ControllerCommand yaeltexCommand(CommandType type, int index = 0, float value = 0.0F)
{
    ControllerCommand command;
    command.controller = ControllerId::Yaeltex;
    command.type = type;
    command.index = index;
    command.value = value;
    return command;
}

void testInputControllerCommands()
{
    LiveLoopingEngine engine;

    engine.handle(inputCommand(InputTarget::Mic, CommandType::SelectInputPresetPage, 2));
    engine.handle(inputCommand(InputTarget::Mic, CommandType::SelectInputPreset, 5));
    engine.handle(inputCommand(InputTarget::Mic, CommandType::SetInputVolume, 0, 1.25F));
    engine.handle(inputCommand(InputTarget::Mic, CommandType::ToggleInputFxHold));
    engine.handle(inputCommand(InputTarget::Synth, CommandType::SelectInputPreset, 3));
    engine.handle(inputCommand(InputTarget::Synth, CommandType::SetInputFxParameter, 4, 0.42F));

    const auto& state = engine.state();
    expect(state.mic.selectedPage == 2, "mic page should be zero-based page 3");
    expect(state.mic.selectedPreset == 5, "mic preset should be zero-based preset 6");
    expect(state.mic.volume == 1.0F, "mic volume should clamp to 1.0");
    expect(state.mic.fxHold, "mic FX hold should toggle on");
    expect(state.synth.selectedPreset == 3, "synth preset should be zero-based preset 4");
    expect(state.synth.fxParameters[4] == 0.42F, "synth FX parameter should be stored");
}

void testYaeltexLooperCommands()
{
    LiveLoopingEngine engine;

    engine.handle(yaeltexCommand(CommandType::SelectLooper, 1));
    engine.handle(yaeltexCommand(CommandType::SelectSampleLength, 8));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));

    auto state = engine.state();
    expect(state.selectedLooper == 1, "selected looper should be zero-based looper 2");
    expect(state.selectedSampleLengthBars == 2, "Eight beats should span two bars");
    expect(state.transport.playing, "recording should start transport playback");
    expect(state.loopers[1].tracks[0].state == TrackState::Recording, "L2 T1 should start recording");
    expect(state.loopers[1].tracks[0].sampleLengthBars == 2, "L2 T1 should use selected length");

    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    state = engine.state();
    expect(state.loopers[1].tracks[0].state == TrackState::Playing, "L2 T1 should switch to playing");

    engine.handle(yaeltexCommand(CommandType::StartResampleAllLoopers));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 1));
    state = engine.state();
    expect(state.resampleMode == ResampleMode::AllLoopers, "resample mode should remain all-loopers while resampling");
    expect(state.loopers[1].tracks[1].state == TrackState::Resampling, "L2 T2 should start resampling");

    engine.handle(yaeltexCommand(CommandType::ResetLooper));
    state = engine.state();
    expect(state.loopers[1].tracks[0].state == TrackState::Empty, "reset looper clears L2 T1");
    expect(state.loopers[1].tracks[1].state == TrackState::Empty, "reset looper clears L2 T2");
}

void testChangingLooperClosesRecording()
{
    LiveLoopingEngine engine;

    engine.handle(yaeltexCommand(CommandType::SelectLooper, 0));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 2));
    auto state = engine.state();
    expect(state.loopers[0].tracks[2].state == TrackState::Recording, "L1 T3 should start recording");

    engine.handle(yaeltexCommand(CommandType::SelectLooper, 1));
    state = engine.state();
    expect(state.selectedLooper == 1, "selected looper should switch to L2");
    expect(state.loopers[0].tracks[2].state == TrackState::Playing, "switching looper should close previous recording into playback");
    expect(state.loopers[1].tracks[2].state == TrackState::Empty, "new selected looper should not inherit previous recording");
}

void testTrackRecordingUsesSelectedLengthUntilStopped()
{
    LiveLoopingEngine engine;

    engine.handle(yaeltexCommand(CommandType::SelectLooper, 2));
    engine.handle(yaeltexCommand(CommandType::SelectSampleLength, 4));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    engine.handle(yaeltexCommand(CommandType::StartResampleSelectedLooper));
    expect(engine.recordingTarget(-1) == 1 && engine.recordingTarget(0) == -1, "Only free tapes accept resampling");
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 1));

    auto state = engine.state();
    expect(state.loopers[2].tracks[1].state == TrackState::Resampling, "L3 T2 should remain in resampling until explicitly stopped");
    expect(state.loopers[2].tracks[1].sampleLengthBars == 1, "Four beats should record one bar");

    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 1));
    state = engine.state();
    expect(state.loopers[2].tracks[1].state == TrackState::Playing, "second record press should close L3 T2 into playback");
    expect(state.resampleMode == ResampleMode::Off, "stopping recording should stop resample mode");
    expect(state.loopers[2].tracks[0].volume == 0 && state.loopers[2].tracks[1].volume == 1,
           "Local bounce must replace the source in the monitor");

    engine.handle(yaeltexCommand(CommandType::SetTrackVolume, 0, 0.6F));
    engine.handle(yaeltexCommand(CommandType::SetLooperVolume, 2, 0.4F));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackSelection, 1));
    engine.handle(yaeltexCommand(CommandType::StartResampleSelectedLooper));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, -1));
    state = engine.state();
    expect(!state.loopers[2].tracks[0].resampleSource && state.loopers[2].tracks[1].resampleSource,
           "Select T must isolate local sources");
    engine.handle(yaeltexCommand(CommandType::StopRecording));
    state = engine.state();
    expect(state.loopers[2].volume == 0.4F && state.loopers[2].tracks[0].volume == 0.6F
           && !state.loopers[2].tracks[1].selected, "Local bounce retains bank and unrelated tracks");
    engine.handle(yaeltexCommand(CommandType::SelectLooper, 0));
    engine.handle(yaeltexCommand(CommandType::StartResampleAllLoopers));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, -1));
    expect(engine.state().loopers[2].tracks[2].resampleSource, "Remote tape contributes to all");
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, -1));
    state = engine.state();
    expect(state.loopers[2].volume == 0 && state.loopers[2].tracks[2].state == TrackState::Playing
           && state.loopers[0].volume == 1 && state.loopers[0].tracks[0].state == TrackState::Playing,
           "All replaces the mix but keeps original tapes");
}

void testSampleLengthSelectionDoesNotResizeRecordedTracks()
{
    LiveLoopingEngine engine;
    expect(engine.state().selectedSampleLengthBars == 0.25, "Default recording length must be one beat");
    const MidiMapper mapper(makeYaeltexLiveLoopingProfile());
    for (int i = 0; i < 8; ++i) {
        const auto grid = mapper.mapMidi({MidiMessageType::ControlChange, 0, 36 + i, 127});
        if (grid)
            engine.handle(*grid);
        expect(grid && engine.state().yaeltex.selectedClockDivision == i, "Repeater grid should select its own division");
        const auto up = mapper.mapMidi({MidiMessageType::ControlChange, 0, 36 + i, 0});
        expect(up && up->type == CommandType::ReleaseRepeater && up->index == i, "Each key must deliver its release");
        if (up)
            engine.handle(*up);
        expect(engine.state().yaeltex.repeaterSlot == -1, "Grid waits for explicit pad selection");
        if (i < 6) {
            const auto fraction = mapper.mapMidi({MidiMessageType::ControlChange, 0, 80 + i, 0});
            if (fraction)
                engine.handle(*fraction);
            expect(fraction && engine.state().selectedSampleLengthBars == 0.125 / (1 << i), "Fraction CC must select a fraction of a beat");
            if (up)
                engine.handle(*up);
            expect(engine.state().selectedSampleLengthBars == 0.125 / (1 << i), "Repeater must not resize recording");
        }
        const auto cmd = mapper.mapMidi({MidiMessageType::ControlChange, 0, 72 + i, 0});
        if (cmd)
            engine.handle(*cmd);
        expect(cmd && engine.state().selectedSampleLengthBars == 0.25 * (1 << i), "Length CC must select its beat count");
    }

    engine.handle(yaeltexCommand(CommandType::SelectLooper, 0));
    engine.handle(yaeltexCommand(CommandType::SelectSampleLength, 4));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    engine.completeTrackRecording(0, 0);

    engine.handle(yaeltexCommand(CommandType::SelectSampleLength, 2));
    auto state = engine.state();
    expect(state.selectedSampleLengthBars == 0.5, "Two beats should select half a bar");
    expect(!engine.state().overdubEnabled, "Default mode replaces tape");
    engine.handle(yaeltexCommand(CommandType::ToggleOverdub));
    expect(state.loopers[0].tracks[0].sampleLengthBars == 1, "Changing length must preserve the recorded bar");
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    expect(engine.state().loopers[0].tracks[0].sampleLengthBars == 1, "Overdub keeps original tape length");
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));

    engine.handle(yaeltexCommand(CommandType::SelectLooper, 1));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    state = engine.state();
    expect(state.loopers[1].tracks[0].sampleLengthBars == 0.5, "Next recording should take two beats");
}

void testPadScale()
{
    LiveLoopingEngine engine;
    const auto press = [&](int mode) { engine.handle(yaeltexCommand(CommandType::TriggerRemixerMode, mode)); };
    const auto& sampler = engine.state().sampler;
    press(8);
    expect(sampler.activePad == -1, "Degrees wait for a pad");
    engine.handle(yaeltexCommand(CommandType::TriggerPresetSlot, 3));
    engine.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, 2));
    const auto& pad = sampler.slots[2];
    const auto check = [&](std::array<int, 8> notes) {
        const auto count = pad.triggerCount;
        int step = 0;
        for (int mode : {8, 12, 16, 20, 9, 13, 17, 21}) {
            press(mode);
            expect(pad.triggerBank == 1 && pad.semitones == notes[step], "Scale degree on selected bass");
            ++step;
        }
        expect(pad.triggerCount == count + 8, "Each degree starts one strike");
    };
    check({0, 2, 3, 5, 7, 8, 10, 12});
    press(5);
    check({0, 2, 4, 5, 7, 9, 11, 12});
    press(14);
    check({0, 2, 3, 5, 7, 9, 11, 12});
    press(5);
    press(5);
    check({0, 2, 3, 5, 7, 9, 11, 12});
    press(5);
    press(6);
    check({0, 2, 3, 5, 7, 8, 10, 12});
    press(10);
    check({0, 2, 3, 5, 7, 8, 11, 12});
    engine.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, 2));
    expect(pad.semitones == 0, "Direct hit restores root");
    engine.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, 5));
    press(16);
    expect(sampler.slots[5].semitones == 3 && pad.semitones == 0, "Latest pad owns degrees");
}

void testYaeltexPerformanceCommands()
{
    LiveLoopingEngine engine;

    engine.handle(yaeltexCommand(CommandType::StartTransport));
    engine.handle(yaeltexCommand(CommandType::RestartAllLoopers));
    engine.handle(yaeltexCommand(CommandType::SelectRoutingSource, 0));
    engine.handle(yaeltexCommand(CommandType::SelectRoutingTarget, 2));
    engine.handle(yaeltexCommand(CommandType::SelectCenterFxSlot, 4));
    engine.handle(yaeltexCommand(CommandType::SelectCenterFxBank, 2));
    engine.handle(yaeltexCommand(CommandType::SetCenterFxParameter, 0, 0.75F));
    engine.handle(yaeltexCommand(CommandType::SetCenterFxJoystick, 1, 0.25F));
    engine.handle(yaeltexCommand(CommandType::SetTempo, 0, 0.5F));
    engine.handle(yaeltexCommand(CommandType::SetMasterParameter, 4, 0.5F));
    for (const auto& slot : engine.state().sampler.slots)
        expect(slot.loaded && !slot.playing, "Default sounds should be ready and silent");
    engine.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, 6));
    engine.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, 6));
    expect(engine.state().sampler.slots[6].triggerCount == 2, "Repeat hits must retrigger");
    engine.handle(yaeltexCommand(CommandType::ClearSamplerSlot, 5));
    engine.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, 5));
    expect(!engine.state().sampler.slots[5].loaded && !engine.state().sampler.slots[5].playing,
           "Cleared pads should not restore the factory sound on press");
    engine.handle(yaeltexCommand(CommandType::SetLooperVolume, 3, 0.35F));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackSelection, 2));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackMute, 1));
    engine.handle(yaeltexCommand(CommandType::ToggleLooperMute, 2));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackInvert, 3));
    engine.handle(yaeltexCommand(CommandType::ToggleLooperInvert, 1));
    engine.handle(yaeltexCommand(CommandType::SelectClockDivision, 5));
    engine.handle(yaeltexCommand(CommandType::SetTopFxParameter, 1, 0.45F));
    engine.handle(yaeltexCommand(CommandType::TriggerRemixerMode, 19));
    engine.handle(yaeltexCommand(CommandType::TriggerAnimationSlot, 3));
    engine.handle(yaeltexCommand(CommandType::TriggerPresetSlot, 6));

    const auto& state = engine.state();
    expect(state.transport.playing, "transport should be playing");
    expect(state.transport.restartGeneration == 1, "restart all should increment restart generation");
    expect(state.transport.bpm == 130.0F, "normalized tempo command should map 0.5 to 130 BPM");
    expect(state.routing.source == loop_rigger::core::RoutingSource::Mic, "routing source should select mic");
    expect(state.routing.target == loop_rigger::core::RoutingTarget::Sampler, "routing target should select sampler");
    expect(state.centerFx.selectedSlot == 4, "center FX should select zero-based slot 5");
    expect(state.centerFx.selectedBank == 2, "center FX should select zero-based bank 3");
    expect(state.centerFx.parameters[0] == 0.75F, "center FX parameter should store value");
    expect(state.centerFx.joysticks[1] == 0.25F, "center FX joystick should store value");
    expect(state.master.parameters[4] == 0.5F, "master parameter should store value");
    expect(!state.sampler.slots[6].loaded && state.sampler.slots[6].triggerBank == 0, "Empty bank preserves previous strike source");
    expect(state.sampler.slots[6].playing, "sampler slot should become playing");
    expect(state.loopers[3].volume == 0.35F, "looper volume command should target its indexed looper");
    expect(state.loopers[state.selectedLooper].tracks[2].selected, "track selection command should toggle track selection on the selected looper");
    expect(state.loopers[state.selectedLooper].tracks[1].volume == 0, "Mute zeros selected track fader");
    expect(state.loopers[2].volume == 0, "Mute zeros indexed looper fader");
    expect(state.loopers[state.selectedLooper].tracks[3].inverted, "track invert command should toggle selected looper track invert");
    expect(state.loopers[1].inverted, "looper invert command should toggle indexed looper invert");
    expect(state.yaeltex.selectedClockDivision == 5, "clock division command should store selected division");
    expect(state.yaeltex.topFxParameters[1] == 0.45F, "top FX parameter should store value");
    expect(state.yaeltex.selectedRemixerMode == 19, "remixer mode command should store selected mode");
    expect(state.yaeltex.selectedAnimationSlot == 3, "animation command should store selected slot");
    expect(state.yaeltex.selectedPresetSlot == 6, "preset command should store selected slot");
    engine.handle(yaeltexCommand(CommandType::SelectLooper, 1));
    engine.handle(yaeltexCommand(CommandType::SetSidechainParameter, 7, 0.25F));
    expect(state.sidechain.decay[3] == 0.25F, "Decay belongs to the L1 source");
}

void testKaossPadMapping()
{
    const MidiMapper micMapper(makeMicKaossPadProfile());
    const auto mappedPreset = micMapper.mapMidi({MidiMessageType::ControlChange, 0, 51, 127});
    expect(mappedPreset.has_value(), "mic preset MIDI event should map to a command");
    expect(mappedPreset->controller == ControllerId::MicKaossPad, "mic preset command should carry mic controller id");
    expect(mappedPreset->inputTarget == InputTarget::Mic, "mic preset command should target mic input");
    expect(mappedPreset->type == CommandType::SelectInputPreset, "mic preset MIDI should select input preset");
    expect(mappedPreset->index == 2, "CC 51 should map to preset 3");

    const auto ignoredRelease = micMapper.mapMidi({MidiMessageType::ControlChange, 0, 51, 0});
    expect(!ignoredRelease.has_value(), "zero-valued button release should not emit a command");
    expect(micMapper.hasMidiBinding({MidiMessageType::ControlChange, 0, 51, 0}),
           "a suppressed button release should still be recognized as a bound MIDI address");
    expect(!micMapper.hasMidiBinding({MidiMessageType::ControlChange, 15, 127, 0}),
           "an unknown MIDI address should not be reported as bound");

    const auto mappedVolume = micMapper.mapMidi({MidiMessageType::ControlChange, 0, 93, 64});
    expect(mappedVolume.has_value(), "mic volume CC should map to a command");
    expect(mappedVolume->type == CommandType::SetInputVolume, "mic volume CC should set input volume");
    expect(mappedVolume->value > 0.50F && mappedVolume->value < 0.51F, "MIDI 64 should normalize close to 0.5");

    const auto mappedVolumeKnob = micMapper.mapWidget({"input_volume_knob", WidgetEventType::Change, 0.25F});
    expect(mappedVolumeKnob.has_value(), "mic input volume knob widget should map to a command");
    expect(mappedVolumeKnob->type == CommandType::SetInputVolume, "mic input volume knob should set input volume");
    expect(mappedVolumeKnob->value == 0.25F, "mic input volume knob should use event value");

    const auto mappedVolumeFader = micMapper.mapWidget({"input_volume_fader", WidgetEventType::Change, 0.75F});
    expect(mappedVolumeFader.has_value(), "mic input volume fader widget should map to a command");
    expect(mappedVolumeFader->type == CommandType::SetInputVolume, "mic input volume fader should set input volume");
    expect(mappedVolumeFader->value == 0.75F, "mic input volume fader should use event value");

    const auto mappedFxKnob = micMapper.mapWidget({"fx_level_knob", WidgetEventType::Change, 0.35F});
    expect(mappedFxKnob.has_value(), "mic FX level knob widget should map to a command");
    expect(mappedFxKnob->type == CommandType::SetInputFxLevel, "mic FX level knob should set input FX level");
    expect(mappedFxKnob->value == 0.35F, "mic FX level knob should use event value");

    const auto mappedFxFader = micMapper.mapWidget({"fx_level_fader", WidgetEventType::Change, 0.65F});
    expect(mappedFxFader.has_value(), "mic FX level fader widget should map to a command");
    expect(mappedFxFader->type == CommandType::SetInputFxLevel, "mic FX level fader should set input FX level");
    expect(mappedFxFader->value == 0.65F, "mic FX level fader should use event value");

    const auto mappedHold = micMapper.mapWidget({"hold", WidgetEventType::Press, 1.0F});
    expect(mappedHold.has_value(), "mic hold widget should map to a command");
    expect(mappedHold->type == CommandType::ToggleInputFxHold, "mic hold widget should toggle FX hold");
    expect(mappedHold->inputTarget == InputTarget::Mic, "mic hold widget should target mic input");

    const MidiMapper synthMapper(makeSynthKaossPadProfile());
    const auto mappedWidget = synthMapper.mapWidget({"page_2", WidgetEventType::Press, 1.0F});
    expect(mappedWidget.has_value(), "synth page widget should map to a command");
    expect(mappedWidget->controller == ControllerId::SynthKaossPad, "synth widget command should carry synth controller id");
    expect(mappedWidget->inputTarget == InputTarget::Synth, "synth page widget should target synth input");
    expect(mappedWidget->type == CommandType::SelectInputPresetPage, "synth page widget should select page");
    expect(mappedWidget->index == 1, "page_2 should map to zero-based page 2");

    const auto mappedSynthHold = synthMapper.mapWidget({"hold", WidgetEventType::Press, 1.0F});
    expect(mappedSynthHold.has_value(), "synth hold widget should map to a command");
    expect(mappedSynthHold->type == CommandType::ToggleInputFxHold, "synth hold widget should toggle FX hold");
    expect(mappedSynthHold->inputTarget == InputTarget::Synth, "synth hold widget should target synth input");
}

void checkMasterRows(const MidiMapper& mapper)
{
    LiveLoopingEngine tempo;
    const auto position = [&] { return loop_rigger::core::tempoPosition(tempo.state().transport.bpm); };
    expect(std::round(position() * 127.0F) == 56, "Startup tempo ring should show 124 BPM");
    for (int cc : {0, 56, 64, 127}) {
        const auto turn = mapper.mapMidi({MidiMessageType::ControlChange, 0, 8, cc});
        if (turn)
            tempo.handle(*turn);
        expect(turn && turn->type == CommandType::SetTempo && std::round(position() * 127.0F) == cc,
               "Tempo feedback must round-trip CC8 including endpoints");
    }
    for (int ccNumber : {14, 15}) {
        for (int value : {0, 127}) {
            const auto mapped = mapper.mapMidi({MidiMessageType::ControlChange, 0, ccNumber, value});
            expect(mapped && mapped->type == CommandType::SetMasterParameter
                   && mapped->index == (ccNumber == 14 ? 5 : 7) && mapped->value == value / 127.0F,
                   "Sampler distortion and mix must both reach zero and maximum");
        }
    }
    LiveLoopingEngine engine;
    const auto reset = mapper.mapMidi({MidiMessageType::ControlChange, 0, 87, 127});
    const auto gui = mapper.mapWidget({"reset_volume_pan", WidgetEventType::Press, 1.0F});
    expect(reset && gui && reset->type == CommandType::ResetVolumePan && gui->type == reset->type,
           "Length row last key resets volume and pan");
    expect(!mapper.mapMidi({MidiMessageType::ControlChange, 0, 87, 0}), "Ignore reset release");
    const char* ids[] = {"master_output_volume", "master_pan", "master_distortion", "master_distortion_dry_wet",
                         "master_pitch_shift", "master_pitch_dry_wet"};
    const int numbers[] = {10, 11, 14, 15, 12, 13};
    const int indices[] = {4, 6, 5, 7, 1, 3};
    const float defaults[] = {1.0F, 0.5F, 0.0F, 0.0F, 0.5F, 1.0F};
    for (int i = 0; i < 6; ++i) {
        for (const int value : {0, 64, 127}) {
            const auto turn = mapper.mapMidi({MidiMessageType::ControlChange, 0, numbers[i], value});
            const bool centred = numbers[i] == 11 || numbers[i] == 12;
            const float expected = centred && value == 64 ? 0.5F : value / 127.0F;
            expect(turn && turn->index == indices[i] && turn->value == expected, "Sampler encoder range and centre");
        }
        const auto press = mapper.mapMidi({MidiMessageType::ControlChange, 2, numbers[i], 127});
        const auto click = mapper.mapWidget({ids[i], WidgetEventType::Press, 1.0F});
        expect(press && click && press->type == CommandType::SetMasterParameter && click->type == press->type
               && press->index == indices[i] && click->index == indices[i]
               && press->value == defaults[i] && click->value == defaults[i], "Sampler reset must affect only its own knob");
        expect(!mapper.mapMidi({MidiMessageType::ControlChange, 2, numbers[i], 0}), "CC release cannot reset");
        expect(!mapper.hasMidiBinding({MidiMessageType::Note, 2, numbers[i], 127}), "No Note alias for sampler switches");
        if (press) {
            engine.handle(yaeltexCommand(CommandType::SetMasterParameter, indices[i], 0.3F));
            engine.handle(*press);
            expect(engine.state().master.parameters[indices[i]] == defaults[i], "Single press resets sampler parameter");
        }
    }
    engine.handle(yaeltexCommand(CommandType::SetTrackVolume, 1, 0.2F));
    engine.handle(yaeltexCommand(CommandType::SetTrackPan, 1, 0.9F));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackMute, 1));
    engine.handle(yaeltexCommand(CommandType::SelectLooper, 2));
    engine.handle(yaeltexCommand(CommandType::SetLooperVolume, 2, 0.4F));
    engine.handle(yaeltexCommand(CommandType::SetLooperPan, 2, 0.1F));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    loop_rigger::control::ClearLooperGesture confirmation;
    if (reset && confirmation.update(0, true, 0))
        engine.handle(*reset);
    confirmation.update(0, false, 50);
    expect(engine.state().loopers[2].volume == 0.4F && confirmation.led() == 13,
           "First press only arms the mix reset");
    if (reset && confirmation.update(0, true, 999))
        engine.handle(*reset);
    const auto& state = engine.state();
    expect(state.loopers[0].tracks[1].volume == 1 && state.loopers[0].tracks[1].pan == 0.5F
           && !state.loopers[0].tracks[1].isMuted(), "Reset restores zeroed FL faders too");
    expect(state.loopers[2].volume == 1 && state.loopers[2].pan == 0.5F
           && state.loopers[2].tracks[0].state == TrackState::Recording && state.transport.playing,
           "Reset bank without restarting transport or stopping recording");
    const auto centre = mapper.mapMidi({MidiMessageType::ControlChange, 0, 11, 64});
    expect(centre && centre->value == 0.5F, "Pan CC64 must be exactly centred");
    const int cc[] = {9, 13, 10, 14};
    for (int i = 0; i < 4; ++i) {
        const auto cmd = mapper.mapMidi({MidiMessageType::ControlChange, 0, cc[i], 84});
        expect(cmd && cmd->type == CommandType::SetMasterParameter && cmd->index == i + 2,
               "Master encoder position mismatch for CC " + std::to_string(cc[i]));
    }
}

void checkYaeltexButtons(const MidiMapper& mapper)
{
    LiveLoopingEngine arp;
    const auto down = mapper.mapMidi({MidiMessageType::ControlChange, 1, 7, 127});
    const auto arpRelease = mapper.mapMidi({MidiMessageType::ControlChange, 1, 7, 0});
    const auto& arpWidgets = mapper.profile().widgets;
    const auto randKey = std::find_if(arpWidgets.begin(), arpWidgets.end(), [](const auto& w) {
        return w.id == "remixer_mode_23";
    });
    expect(randKey != arpWidgets.end() && randKey->feedback
           && randKey->feedback->midi.type == MidiMessageType::ControlChange
           && randKey->feedback->midi.channel == 1 && randKey->feedback->midi.number == 7,
           "Rand in Scale sends LED feedback on physical ch2 CC7");
    expect(down && arpRelease && down->type == CommandType::TriggerRemixerMode && down->index == 22
           && arpRelease->type == CommandType::ReleaseRandInScale, "Rand in Scale has two physical edges");
    if (down && arpRelease) {
        arp.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, 4));
        arp.handle(*down);
        const auto& state = arp.state();
        expect(state.sampler.randomHeld && state.transport.playing && state.sampler.activePad == 4,
               "Rand in Scale follows the last pad");
        arp.handle(*arpRelease);
        expect(!state.sampler.randomHeld && state.transport.playing, "Release leaves running transport alone");
        arp.handle(*down);
        arp.handle(yaeltexCommand(CommandType::StopTransport));
        expect(!state.sampler.randomHeld, "Stop clears the held arp");
        expect(!mapper.mapMidi({MidiMessageType::ControlChange, 1, 2, 127})
               && !mapper.mapMidi({MidiMessageType::ControlChange, 1, 2, 0}), "Extra 3 must not toggle the sequencer");
        const auto extra = mapper.mapMidi({MidiMessageType::ControlChange, 1, 1, 127});
        expect(extra && extra->type == CommandType::TriggerRemixerMacro && extra->index == 6
               && !mapper.mapMidi({MidiMessageType::ControlChange, 1, 1, 0}), "Extra 2 toggles on press only");
        if (extra) {
            arp.handle(*down);
            const auto generation = state.sampler.randomGeneration;
            arp.handle(*extra);
            arp.handle(*arpRelease);
            expect(state.sampler.toggleMode && state.sampler.randomHeld && state.sampler.randomGeneration == generation,
                   "Extra 2 latches a held phrase in place");
            arp.handle(yaeltexCommand(CommandType::TriggerPresetSlot, 3));
            arp.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, 2));
            expect(state.sampler.sequencePad == 4 && state.sampler.sequenceBank == 0
                   && state.sampler.activePad == 2 && state.sampler.activeBank == 1, "Live hits cannot steal the phrase");
            arp.handle(*down);
            arp.handle(*arpRelease);
            expect(!state.sampler.randomHeld, "Second toggle press stops playback");
            arp.handle(*down);
            arp.handle(*arpRelease);
            expect(state.sampler.randomHeld && state.sampler.sequencePad == 2 && state.sampler.sequenceBank == 1,
                   "Next phrase takes the newly selected pad");
            arp.handle(*extra);
            arp.handle(*down);
            arp.handle(*arpRelease);
            expect(!state.sampler.randomHeld && !state.sampler.toggleMode, "Hold takes over and ends on release");
        }
    }
    expect(arp.state().sampler.arpBeats == .25, "Sequencer starts at a quarter beat");
    arp.handle(yaeltexCommand(CommandType::SelectSampleLength, 8));
    arp.handle(yaeltexCommand(CommandType::ToggleExtraMute));
    arp.handle(yaeltexCommand(CommandType::SelectFractionalLength, 0));
    expect(arp.state().selectedSampleLengthBars == 2 && arp.state().sampler.arpBeats == .5,
           "Extra edits sequencer interval independently");
    arp.handle(yaeltexCommand(CommandType::TriggerRemixerMode, 8));
    expect(arp.state().sampler.sequence.size == 1, "Degree appended");
    const auto resetSeq = mapper.mapMidi({MidiMessageType::ControlChange, 1, 6, 127});
    if (resetSeq)
        arp.handle(*resetSeq);
    expect(arp.state().sampler.sequence.size == 0, "Reset clears sequence");
    LiveLoopingEngine kicks;
    for (const auto* id : {"preset_on_off", "preset_default"}) {
        const auto& widgets = mapper.profile().widgets;
        const auto it = std::find_if(widgets.begin(), widgets.end(), [&](const auto& w) { return w.id == id; });
        const int cc = std::string(id) == "preset_on_off" ? 28 : 29;
        expect(it != widgets.end() && it->feedback && it->feedback->midi.channel == 1
               && it->feedback->midi.number == cc && it->feedback->midi.type == MidiMessageType::ControlChange,
               "Sidechain LEDs must use physical ch2 CC28/29");
    }
    const auto onOff = mapper.mapMidi({MidiMessageType::ControlChange, 1, 28, 127});
    const auto monitor = mapper.mapMidi({MidiMessageType::ControlChange, 1, 29, 127});
    expect(onOff && monitor && !mapper.mapMidi({MidiMessageType::ControlChange, 1, 28, 0})
           && !mapper.mapMidi({MidiMessageType::ControlChange, 1, 29, 0}), "Sidechain buttons respond only to presses");
    if (onOff && monitor) {
        LiveLoopingEngine pads;
        const auto& state = pads.state();
        pads.handle(yaeltexCommand(CommandType::TriggerPresetSlot, 4));
        pads.handle(*onOff);
        pads.handle(*monitor);
        expect(!state.sidechain.enabled[0] && state.sidechain.monitorPads, "L1 stays dry with pad monitoring enabled");
        pads.handle(yaeltexCommand(CommandType::SelectLooper, 1));
        expect(state.sidechain.enabled[1] && state.sidechain.monitorPads, "L2 monitors pads at startup");
        pads.handle(*onOff);
        expect(state.sidechain.monitorPads && !state.sidechain.enabled[1] && state.sidechain.enabled[2],
               "On/Off bypasses L2 alone");
        pads.handle(yaeltexCommand(CommandType::SelectLooper, 0));
        pads.handle(*monitor);
        expect(state.sidechain.monitorPads, "L1 cannot disarm monitoring for other loopers");
        pads.handle(yaeltexCommand(CommandType::SelectLooper, 2));
        expect(state.sidechain.monitorPads && state.sampler.bank == 2 && state.yaeltex.selectedPresetSlot == 4,
               "Monitoring follows selection without changing the sound bank");
        pads.handle(*monitor);
        expect(!state.sidechain.monitorPads && !state.sidechain.enabled[1], "Monitor and looper switches are independent");
    }
    const auto pr3 = mapper.mapMidi({MidiMessageType::ControlChange, 1, 32, 127});
    expect(pr3.has_value(), "Pr.3 is bound");
    if (pr3)
        kicks.handle(*pr3);
    kicks.handle(yaeltexCommand(CommandType::SelectClockDivision, 2));
    for (int pad = 0; pad < 8; ++pad) {
        kicks.handle(yaeltexCommand(CommandType::TriggerSamplerSlot, pad));
        const auto& slot = kicks.state().sampler.slots[pad];
        expect(slot.loaded && slot.triggerBank == 2 && slot.triggerCount == 1, "Pr.3 has eight playable kicks");
    }
    kicks.handle(yaeltexCommand(CommandType::TriggerPresetSlot, 2));
    expect(kicks.state().yaeltex.repeaterBank == 2 && kicks.state().yaeltex.repeaterSlot == 0,
           "Leaving Pr.3 keeps the first kick repeating");
    LiveLoopingEngine sc;
    const auto& settings = sc.state().sidechain;
    for (int i = 0; i < 4; ++i) {
        expect(settings.depth[0][i] == 0 && settings.depth[1][i] == .1F
               && settings.decay[i] == .6F && settings.tension[i] == .8F, "FL sidechain defaults");
        const auto turn = [&](int channel, int cc, int value) {
            const auto mapped = mapper.mapMidi({MidiMessageType::ControlChange, channel, cc, value});
            expect(mapped && mapped->type == CommandType::SetSidechainParameter, "Sidechain encoder binding");
            if (mapped)
                sc.handle(*mapped);
        };
        sc.handle(yaeltexCommand(CommandType::SelectLooper, 0));
        turn(0, 20 + i, 127);
        turn(0, 28 + i, 0);
        turn(2, 28 + i, 127);
        expect(settings.depth[0][i] == 0 && settings.decay[i] == .6F && settings.tension[i] == .8F,
               "L1 ignores depth, decay and tension encoders");
        sc.handle(yaeltexCommand(CommandType::SelectLooper, 1));
        turn(0, 20 + i, 127);
        turn(0, 28 + i, 0);
        turn(2, 28 + i, 127);
        sc.handle(yaeltexCommand(CommandType::SelectLooper, 2));
        turn(0, 20 + i, 0);
        expect(settings.depth[1][i] == 1 && settings.depth[2][i] == 0 && settings.depth[3][i] == .1F,
               "Depth including zero is local to the destination");
        expect(settings.decay[i] == 0 && settings.tension[i] == 1, "Sources share envelope settings");
        turn(2, 28 + i, 0);
        expect(settings.tension[i] == 0, "Shifted tension accepts zero");
    }
    for (const int mode : {37, 38}) {
        LiveLoopingEngine bounce;
        const auto cc = [&](int number, int value) {
            const auto cmd = mapper.mapMidi({MidiMessageType::ControlChange, 1, number, value});
            if (cmd)
                bounce.handle(*cmd);
        };
        for (int i = 0; i < 2; ++i) {
            cc(8 + i, 127);
            cc(8 + i, 0);
            cc(16 + i, 127);
        }
        cc(mode, 127);
        cc(mode, 0);
        expect(bounce.recordingTarget(3) == 3, "L1 T1+T2 can bounce to empty T4");
        cc(11, 0);
        const auto& tracks = bounce.state().loopers[0].tracks;
        expect(tracks[3].state == TrackState::Resampling && tracks[0].resampleSource && tracks[1].resampleSource,
               "Record T4 starts bounce on the zero edge with both sources");
        cc(11, 127);
        expect(tracks[3].state == TrackState::Playing && bounce.state().resampleMode == ResampleMode::Off,
               "Second T4 strike closes the bounce");
    }

    LiveLoopingEngine repeater;
    auto key = [&](int channel, int cc, int value) {
        const auto action = mapper.mapMidi({MidiMessageType::ControlChange, channel, cc, value});
        if (action)
            repeater.handle(*action);
    };
    const auto& surface = repeater.state().yaeltex;
    key(0, 38, 127);
    expect(surface.repeaterSlot == -1, "No live input capture when arming grid");
    key(1, 41, 127);
    key(1, 41, 0);
    expect(surface.repeaterSlot == 1 && repeater.state().sampler.slots[1].triggerCount == 1,
           "Selecting a pad also plays it immediately, but release does not");
    key(1, 41, 127);
    key(1, 41, 0);
    expect(surface.repeaterSlot == 1 && repeater.state().sampler.slots[1].triggerCount == 2,
           "Pressing the same pad retriggers without cancelling the grid");
    expect(repeater.state().transport.playing, "Repeater starts the common clock");
    key(1, 31, 127);
    key(1, 41, 127);
    key(1, 41, 0);
    expect(surface.repeaterBank == 0 && repeater.state().sampler.slots[1].triggerBank == 1,
           "New bank plays live without replacing the repeat source");
    key(1, 30, 127);
    const auto sync = mapper.mapWidget({"master_tempo", WidgetEventType::Press, 1.0F});
    expect(sync && sync->type == CommandType::AlignTransport, "Tempo click aligns without rewinding");
    const auto previousBpm = repeater.state().transport.bpm;
    const auto previousGeneration = repeater.state().transport.restartGeneration;
    const auto previousAlignment = repeater.state().transport.alignmentGeneration;
    key(2, 8, 127);
    key(2, 8, 0);
    expect(repeater.state().transport.restartGeneration == previousGeneration
           && repeater.state().transport.alignmentGeneration == previousAlignment + 1
           && repeater.state().transport.bpm == previousBpm && surface.repeaterSlot == 1,
           "Tempo press resets phase once, preserving BPM and capture");
    expect(surface.repeaterSlot == 1 && surface.selectedClockDivision == 2, "Keep selected pad");
    key(0, 41, 0);
    expect(surface.repeaterSlot == 1, "Other releases do not cancel repeat");
    key(0, 38, 0);
    key(0, 43, 127);
    key(0, 43, 0);
    expect(surface.selectedClockDivision == 7 && surface.repeaterSlot == 1, "Resize without losing pad");
    key(1, 47, 127);
    expect(surface.repeaterSlot == 1 && repeater.state().sampler.slots[7].triggerCount == 1,
           "Other pads play live without stealing the repeat");
    repeater.handle(yaeltexCommand(CommandType::ClearSamplerSlot, 1));
    expect(surface.repeaterSlot == 1, "Clearing source leaves the captured voice alone");
    repeater.handle(yaeltexCommand(CommandType::ClearSamplerSlot, 7));
    key(1, 47, 127);
    expect(surface.repeaterSlot == 1, "Empty pad cannot replace repeat");
    key(1, 40, 127);
    key(0, 0, 0);
    expect(surface.topFxParameters[0] == 0 && surface.selectedClockDivision == 7, "Vol zero is not Drop");
    key(2, 0, 127);
    expect(surface.selectedClockDivision == -1 && surface.repeaterSlot == -1, "Vol/Drop press exits playback");
    key(1, 40, 127);
    expect(repeater.state().sampler.slots[0].triggerCount == 2, "Live hits work before and after Drop");
    key(0, 36, 127);
    expect(surface.repeaterSlot == -1, "Next activation starts without the old sound");
    key(1, 47, 127);
    expect(surface.repeaterSlot == -1, "Empty pad cannot start repeat");
    key(1, 43, 127);
    expect(surface.repeaterSlot == 3, "After Drop a different sound can be latched");
    expect(surface.topFxParameters[0] == 1.0F, "New copy must not inherit previous silence");
    key(0, 0, 12);
    key(1, 40, 127);
    key(0, 38, 127);
    expect(surface.topFxParameters[0] == 12.0F / 127 && surface.repeaterSlot == 3,
           "Changing rate or playing live must retain adjusted repeat level");
    key(2, 0, 127);
    key(0, 36, 127);
    key(1, 43, 127);
    expect(surface.repeaterSlot == 3 && surface.topFxParameters[0] == 1.0F,
           "Selecting the same pad again starts at unity too");
    key(2, 0, 127);
    key(0, 36, 0);
    expect(surface.repeaterSlot == -1 && surface.selectedClockDivision == -1, "Release after Drop stays off");
    const auto mouse = mapper.mapWidget({"top_grid_4", WidgetEventType::Press, 1.0F});
    const auto gridUp = mapper.mapWidget({"top_grid_4", WidgetEventType::Press, 0.0F});
    const auto drop = mapper.mapWidget({"top_vol_drop", WidgetEventType::Press, 1.0F});
    expect(mouse && gridUp && drop && mouse->type == CommandType::SelectClockDivision
           && gridUp->type == CommandType::ReleaseRepeater && drop->type == CommandType::DropRepeater,
           "Virtual repeater edges and encoder click");
    LiveLoopingEngine gate;
    gate.handle(yaeltexCommand(CommandType::SetTrackVolume, 0, 0.3F));
    gate.handle(yaeltexCommand(CommandType::ToggleTrackMute, 0));
    auto edge = [&](int cc, int value) {
        const auto cmd = mapper.mapMidi({MidiMessageType::ControlChange, 0, cc, value});
        if (cmd)
            gate.handle(*cmd);
    };
    edge(48, 127);
    edge(57, 127);
    expect(!gate.state().loopers[0].tracks[0].isMuted() && gate.state().loopers[1].gateHeld,
           "Gate opens muted track and independent bank");
    gate.handle(yaeltexCommand(CommandType::SelectLooper, 1));
    edge(48, 0);
    const auto& original = gate.state().loopers[0].tracks[0];
    expect(original.isMuted() && !original.inverted && original.volume == 0.0F
           && !gate.state().loopers[1].tracks[0].isMuted(), "Release zeros original tape without polarity changes");
    const auto up = mapper.mapWidget({"mute_14", WidgetEventType::Press, 0.0F});
    if (up)
        gate.handle(*up);
    expect(gate.state().loopers[1].isMuted() && !gate.state().loopers[1].inverted, "GUI release closes looper");
    edge(57, 127);
    gate.handle(yaeltexCommand(CommandType::ReleaseAllGates));
    expect(gate.state().loopers[1].isMuted(), "Disconnect closes held gates");
    LiveLoopingEngine extra;
    auto send = [&](int cc, int value) {
        const auto cmd = mapper.mapMidi({MidiMessageType::ControlChange, 0, cc, value});
        if (cmd)
            extra.handle(*cmd);
    };
    send(44, 127);
    send(44, 0);
    send(86, 127);
    send(86, 0);
    expect(extra.state().yaeltex.extraMute, "Extra latches on press");
    extra.handle(yaeltexCommand(CommandType::SetTrackVolume, 1, 0.3F));
    send(44, 127);
    send(45, 127);
    send(54, 127);
    expect(extra.state().loopers[0].tracks[1].isMuted() && extra.state().loopers[2].isMuted(),
           "Extra holds track and looper independently");
    extra.handle(yaeltexCommand(CommandType::SelectLooper, 1));
    send(44, 0);
    send(45, 0);
    expect(extra.state().loopers[0].tracks[0].volume == 1 && extra.state().loopers[0].tracks[1].volume == 1
           && extra.state().loopers[2].isMuted(), "FL release sets both silent and attenuated tracks to maximum");
    send(54, 0);
    expect(!extra.state().loopers[2].isMuted(), "Looper release restores sound");
    send(52, 127);
    send(86, 127);
    send(52, 0);
    expect(!extra.state().yaeltex.extraMute && extra.state().loopers[0].isMuted(), "Normal mode ignores release");
    send(52, 127);
    send(52, 0);
    expect(extra.state().loopers[0].volume == 1, "Normal press toggles back to maximum");
    for (int mode = 0; mode < 2; ++mode) {
        if (mode)
            send(86, 127);
        for (int i = 0; i < 4; ++i) {
            send(48 + i, 127);
            send(56 + i, 127);
            expect(extra.state().loopers[1].tracks[i].volume == 1 && extra.state().loopers[i].volume == 1,
                   "Inverse mute opens regardless of Extra");
            send(48 + i, 0);
            send(56 + i, 0);
            expect(extra.state().loopers[1].tracks[i].volume == 0 && extra.state().loopers[i].volume == 0,
                   "Inverse mute always closes on release");
        }
    }
    const auto checkClear = [&](const std::string& id, int channel, int cc, CommandType type) {
        bool clearLed = false;
        for (const auto& widget : mapper.profile().widgets)
            if (widget.id == id && widget.feedback)
                clearLed = widget.feedback->midi.type == MidiMessageType::ControlChange
                    && widget.feedback->midi.channel == channel && widget.feedback->midi.number == cc;
        expect(clearLed, id + " requires matching LED feedback");
        loop_rigger::control::ClearLooperGesture gesture;
        const int values[] = {127, 0, 127, 0};
        const int colours[] = {25, 13, 1, 24};
        expect(gesture.led() == 24, id + " starts at FL idle");
        for (int edge = 0; edge < 4; ++edge) {
            const auto cmd = mapper.mapMidi({MidiMessageType::ControlChange, channel, cc, values[edge]});
            expect(values[edge] ? cmd && cmd->type == type : !cmd,
                   id + " releases must not dispatch a reset");
            const bool erase = gesture.update(0, cmd.has_value(), edge * 50.0);
            expect(erase == (edge == 2) && gesture.led() == colours[edge],
                   id + " colour/erase mismatch at MIDI edge " + std::to_string(edge));
        }
    };
    checkClear("bottom_extra_clear_l", 1, 39, CommandType::ResetLooper);
    checkClear("reset_all", 0, 33, CommandType::ResetAll);
    checkClear("reset_volume_pan", 0, 87, CommandType::ResetVolumePan);
    LiveLoopingEngine fresh;
    const auto record = mapper.mapWidget({"bottom_record", WidgetEventType::Press, 1.0F});
    const auto hardware = mapper.mapMidi({MidiMessageType::ControlChange, 1, 36, 127});
    expect(fresh.recordingTarget(-2) == -1 && fresh.recordingTarget(loop_rigger::core::kTracksPerLooper) == -1,
           "Reject invalid indices without throwing");
    if (record && hardware) {
        expect(record->type == CommandType::ToggleOverdub && hardware->type == CommandType::ToggleOverdub,
               "Bottom Record switches write mode");
        fresh.handle(*record);
        expect(fresh.state().overdubEnabled, "Record enables overdub");
        fresh.handle(*hardware);
        expect(!fresh.state().overdubEnabled, "Next press restores replacement");
        expect(fresh.state().loopers[0].tracks[0].state == TrackState::Empty && !fresh.state().transport.playing,
               "Bottom Record must not start a take");
        fresh.handle(yaeltexCommand(CommandType::StartResampleAllLoopers));
        fresh.handle(*hardware);
        expect(fresh.state().resampleMode == ResampleMode::Off, "Hardware Record cancels all-loopers mode");
        fresh.handle(yaeltexCommand(CommandType::StartResampleSelectedLooper));
        fresh.handle(*record);
        expect(fresh.state().resampleMode == ResampleMode::Off, "GUI Record cancels local mode");
        fresh.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
        fresh.handle(*hardware);
        expect(fresh.state().loopers[0].tracks[0].state == TrackState::Recording, "Leave live recording running");
    } else {
        expect(false, "Both bottom Record bindings are required");
    }
    LiveLoopingEngine mix;
    for (int i = 0; i < 4; ++i) {
        for (int cc : {16 + i, 24 + i}) {
            for (int value : {0, 64, 127}) {
                const auto cmd = mapper.mapMidi({MidiMessageType::ControlChange, 2, cc, value});
                if (cmd)
                    mix.handle(*cmd);
                const auto& state = mix.state();
                const auto actual = cc < 24 ? state.loopers[0].tracks[i].pan : state.loopers[i].pan;
                expect(cmd && actual == (value == 64 ? 0.5F : value == 0 ? 0.0F : 1.0F), "Pan must reach both ends and exact centre");
            }
            const auto zero = mapper.mapMidi({MidiMessageType::ControlChange, 0, cc, 0});
            expect(zero && zero->value == 0.0F, "Volume must reach silence");
        }
    }
    std::set<std::tuple<int, int, int>> addresses;
    for (const auto& widget : mapper.profile().widgets) {
        if (widget.type != loop_rigger::control::WidgetType::Button)
            continue;
        for (const auto& binding : mapper.profile().bindings) {
            if (binding.widgetId != widget.id || !binding.midi)
                continue;
            const auto& midi = *binding.midi;
            expect(addresses.emplace(static_cast<int>(midi.type), midi.channel, midi.number).second,
                   "Duplicate button address: " + widget.id);
            const bool alternating = widget.id.rfind("record_t", 0) == 0 || widget.id.rfind("select_t", 0) == 0
                || widget.id.rfind("fraction_", 0) == 0
                || widget.id.rfind("looper_", 0) == 0 || widget.id.rfind("sample_length_", 0) == 0
                || widget.id.rfind("center_fx_slot_", 0) == 0 || widget.id.rfind("center_fx_bank_", 0) == 0;
            for (int value : {127, 0, 127, 0}) {
                const loop_rigger::control::MidiEvent event{midi.type, midi.channel, midi.number, value};
                expect(mapper.hasMidiBinding(event), "Unknown button: " + widget.id);
                const auto cmd = mapper.mapMidi(event);
                if (!value && (binding.command.type == CommandType::PressTrackGate || binding.command.type == CommandType::PressLooperGate)) {
                    const auto release = binding.command.type == CommandType::PressTrackGate
                        ? CommandType::ReleaseTrackGate : CommandType::ReleaseLooperGate;
                    expect(cmd && cmd->type == release && cmd->index == binding.command.index, "Gate release: " + widget.id);
                    continue;
                }
                if (!value && (binding.command.type == CommandType::ToggleTrackMute || binding.command.type == CommandType::ToggleLooperMute)) {
                    const auto release = binding.command.type == CommandType::ToggleTrackMute
                        ? CommandType::ReleaseTrackMute : CommandType::ReleaseLooperMute;
                    expect(cmd && cmd->type == release && cmd->index == binding.command.index, "Mute release: " + widget.id);
                    continue;
                }
                if (!value && binding.command.type == CommandType::SelectClockDivision) {
                    expect(cmd && cmd->type == CommandType::ReleaseRepeater && cmd->index == binding.command.index,
                           "Repeater release: " + widget.id);
                    continue;
                }
                if (!value && widget.id == "remixer_mode_23") {
                    expect(cmd && cmd->type == CommandType::ReleaseRandInScale, "Arp stops on release");
                    continue;
                }
                expect(cmd.has_value() == (alternating || value != 0), "Incorrect zero handling: " + widget.id);
                if (cmd)
                    expect(cmd->type == binding.command.type && cmd->index == binding.command.index,
                           "Wrong button target: " + widget.id);
            }
        }
    }
    // I-VIII, Min/Maj, Nat., Harm., Melod. from the physical MIDI trace.
    constexpr int modes[] = {8, 12, 16, 20, 9, 13, 17, 21, 5, 6, 10, 14};
    constexpr int numbers[] = {116, 117, 118, 119, 108, 109, 110, 111, 107, 3, 4, 5};
    for (int i = 0; i < 12; ++i) {
        const int channel = i < 9 ? 0 : 1;
        const auto cmd = mapper.mapMidi({MidiMessageType::ControlChange, channel, numbers[i], 127});
        expect(cmd && cmd->type == CommandType::TriggerRemixerMode && cmd->index == modes[i], "Physical scale key");
        expect(!mapper.mapMidi({MidiMessageType::ControlChange, channel, numbers[i], 0}), "Ignore scale release");
        const auto id = "remixer_mode_" + std::to_string(modes[i] + 1);
        const auto& widgets = mapper.profile().widgets;
        const auto key = std::find_if(widgets.begin(), widgets.end(), [&](const auto& w) { return w.id == id; });
        expect(key != widgets.end() && key->feedback && key->feedback->midi.channel == channel
               && key->feedback->midi.number == numbers[i], "Scale LED matches physical key");
    }
    expect(addresses.size() == 128, "Yaeltex button count: " + std::to_string(addresses.size()));
}

void testYaeltexMapping()
{
    const MidiMapper mapper(makeYaeltexLiveLoopingProfile());
    checkYaeltexButtons(mapper);
    checkMasterRows(mapper);
    expect(!mapper.profile().widgets.empty(), "Yaeltex profile should expose widgets");
    expect(mapper.profile().widgets.front().group == "looper_select", "Yaeltex widgets should carry layout groups");

    const auto mappedLooper = mapper.mapMidi({MidiMessageType::ControlChange, 0, 61, 127});
    expect(mappedLooper.has_value(), "Yaeltex looper CC should map to a command");
    expect(mappedLooper->controller == ControllerId::Yaeltex, "Yaeltex command should carry Yaeltex controller id");
    expect(mappedLooper->type == CommandType::SelectLooper, "Yaeltex looper CC should select looper");
    expect(mappedLooper->index == 1, "CC 61 should map to looper 2");

    const auto mappedLength = mapper.mapMidi({MidiMessageType::ControlChange, 0, 75, 127});
    expect(mappedLength.has_value(), "Yaeltex sample length CC should map to a command");
    expect(mappedLength->type == CommandType::SelectSampleLength, "Yaeltex length CC should select sample length");
    expect(mappedLength->index == 8, "CC 75 should map to 8 bars");

    const auto mappedRecord = mapper.mapMidi({MidiMessageType::ControlChange, 1, 8, 127});
    for (int track = 0; track < 4; ++track) {
        for (int value : {0, 127, 0, 127}) {
            const auto press = mapper.mapMidi({MidiMessageType::ControlChange, 1, 8 + track, value});
            expect(press && press->type == CommandType::ToggleTrackRecording && press->index == track, "Each record press must toggle its track");
        }
    }
    expect(mappedRecord.has_value(), "Yaeltex record CC should map to a command");
    expect(mappedRecord->type == CommandType::ToggleTrackRecording, "Yaeltex record CC should toggle recording");
    expect(mappedRecord->index == 0, "CC 8 on channel 1 should map to track 1");

    const auto mappedTempo = mapper.mapMidi({MidiMessageType::ControlChange, 0, 8, 64});
    expect(mappedTempo.has_value(), "Yaeltex tempo CC should map to a command");
    expect(mappedTempo->type == CommandType::SetTempo, "Yaeltex master tempo should set transport tempo");
    expect(mappedTempo->value > 0.5F && mappedTempo->value < 0.51F, "Yaeltex tempo CC value should normalize");

    const auto mappedTrackPan = mapper.mapMidi({MidiMessageType::ControlChange, 2, 18, 64});
    expect(mappedTrackPan.has_value(), "Yaeltex track pan CC should map to a command");
    expect(mappedTrackPan->type == CommandType::SetTrackPan, "Yaeltex channel 2 Vol/Pan T3 should set track pan");
    expect(mappedTrackPan->index == 2, "CC 18 on channel 2 should map to track 3 pan");
    expect(mappedTrackPan->value == 0.5F, "CC 64 must be exact centre");

    const auto mappedPseudoKnob = mapper.mapWidget({"vol_pan_t3", WidgetEventType::Change, 0.25F});
    expect(mappedPseudoKnob.has_value(), "Yaeltex pseudo knob should map to a command");
    expect(mappedPseudoKnob->type == CommandType::SetTrackVolume, "Vol/Pan T3 should set track volume initially");
    expect(mappedPseudoKnob->index == 2, "Vol/Pan T3 should target zero-based track 3");
    expect(mappedPseudoKnob->value == 0.25F, "pseudo knob value should pass through");

    const auto mappedRoutingSource = mapper.mapMidi({MidiMessageType::ControlChange, 0, 64, 127});
    expect(mappedRoutingSource.has_value(), "Yaeltex routing widget should map to a command");
    expect(mappedRoutingSource->type == CommandType::SelectRoutingSource, "MIC should select routing source");
    expect(mappedRoutingSource->index == 0, "MIC should map to routing source index 0");

    const auto mappedFxSlot = mapper.mapMidi({MidiMessageType::ControlChange, 0, 92, 127});
    expect(mappedFxSlot.has_value(), "Yaeltex FX slot widget should map to a command");
    expect(mappedFxSlot->type == CommandType::SelectCenterFxSlot, "FX slot should select center FX slot");
    expect(mappedFxSlot->index == 4, "FX5 should map to zero-based slot 5");

    const auto mappedSamplerSlot = mapper.mapMidi({MidiMessageType::ControlChange, 1, 46, 127});
    expect(mappedSamplerSlot.has_value(), "Yaeltex sampler widget should map to a command");
    expect(mappedSamplerSlot->type == CommandType::TriggerSamplerSlot, "sampler button should trigger sampler slot");
    expect(mappedSamplerSlot->index == 6, "sampler button 7 should map to zero-based slot 7");

    const auto mappedTrackSelect = mapper.mapWidget({"select_t3", WidgetEventType::Press, 1.0F});
    expect(mappedTrackSelect.has_value(), "Yaeltex track select widget should map to a command");
    expect(mappedTrackSelect->type == CommandType::ToggleTrackSelection, "Select T3 should toggle track selection");
    expect(mappedTrackSelect->index == 2, "Select T3 should map to zero-based track 3");

    const auto mappedLooperVolume = mapper.mapWidget({"vol_pan_l4", WidgetEventType::Change, 0.4F});
    expect(mappedLooperVolume.has_value(), "Yaeltex looper volume widget should map to a command");
    expect(mappedLooperVolume->type == CommandType::SetLooperVolume, "Vol/Pan L4 should set looper volume");
    expect(mappedLooperVolume->index == 3, "Vol/Pan L4 should map to zero-based looper 4");
    expect(mappedLooperVolume->value == 0.4F, "looper volume value should pass through");

    const auto mappedClockDivision = mapper.mapWidget({"top_grid_6", WidgetEventType::Press, 1.0F});
    expect(mappedClockDivision.has_value(), "Yaeltex clock division widget should map to a command");
    expect(mappedClockDivision->type == CommandType::SelectClockDivision, "top grid should select clock division");
    expect(mappedClockDivision->index == 5, "top_grid_6 should map to zero-based clock division 6");

    const auto mappedMuteTrack = mapper.mapWidget({"mute_2", WidgetEventType::Press, 1.0F});
    expect(mappedMuteTrack.has_value(), "Yaeltex Mute T2 widget should map to a command");
    expect(mappedMuteTrack->type == CommandType::ToggleTrackMute, "Mute T2 should toggle track mute");
    expect(mappedMuteTrack->index == 1, "Mute T2 should map to zero-based track 2");

    const auto mappedMuteLooper = mapper.mapWidget({"mute_8", WidgetEventType::Press, 1.0F});
    expect(mappedMuteLooper.has_value(), "Yaeltex Mute L4 widget should map to a command");
    expect(mappedMuteLooper->type == CommandType::ToggleLooperMute, "Mute L4 should toggle looper mute");
    expect(mappedMuteLooper->index == 3, "Mute L4 should map to zero-based looper 4");

    const auto mappedInvertTrack = mapper.mapWidget({"mute_11", WidgetEventType::Press, 1.0F});
    expect(mappedInvertTrack.has_value(), "Yaeltex Inv T3 widget should map to a command");
    expect(mappedInvertTrack->type == CommandType::PressTrackGate, "Gate T3 opens track");
    expect(mappedInvertTrack->index == 2, "Inv T3 should map to zero-based track 3");

    const auto mappedInvertLooper = mapper.mapWidget({"mute_14", WidgetEventType::Press, 1.0F});
    expect(mappedInvertLooper.has_value(), "Yaeltex Inv L2 widget should map to a command");
    expect(mappedInvertLooper->type == CommandType::PressLooperGate, "Gate L2 opens bank");
    expect(mappedInvertLooper->index == 1, "Inv L2 should map to zero-based looper 2");

    const auto mappedTopFx = mapper.mapMidi({MidiMessageType::ControlChange, 0, 1, 89});
    expect(mappedTopFx.has_value(), "Yaeltex top FX knob should map to a command");
    expect(mappedTopFx->type == CommandType::SetTopFxParameter, "top Reverb should set top FX parameter");
    expect(mappedTopFx->index == 1, "top Reverb should map to zero-based top FX parameter 2");
    expect(mappedTopFx->value > 0.7F && mappedTopFx->value < 0.71F, "top FX CC value should normalize");

    const auto mappedRemixerMode = mapper.mapWidget({"remixer_mode_24", WidgetEventType::Press, 1.0F});
    expect(mappedRemixerMode.has_value(), "Yaeltex remixer mode widget should map to a command");
    expect(mappedRemixerMode->type == CommandType::TriggerRemixerMode, "remixer mode button should trigger remixer mode");
    expect(mappedRemixerMode->index == 23, "remixer_mode_24 should map to zero-based mode 24");

    const auto mappedAnimation = mapper.mapWidget({"animation_4", WidgetEventType::Press, 1.0F});
    expect(mappedAnimation.has_value(), "Yaeltex animation widget should map to a command");
    expect(mappedAnimation->type == CommandType::TriggerAnimationSlot, "animation button should trigger animation slot");
    expect(mappedAnimation->index == 3, "animation_4 should map to zero-based animation slot 4");

    const auto mappedPresetSlot = mapper.mapWidget({"preset_pr5", WidgetEventType::Press, 1.0F});
    for (int i = 0; i < 6; ++i) {
        const auto preset = mapper.mapMidi({MidiMessageType::ControlChange, 1, 30 + i, 127});
        expect(preset && preset->type == CommandType::TriggerPresetSlot && preset->index == i + 2, "Physical Pr bank");
    }
    expect(mappedPresetSlot.has_value(), "Yaeltex preset slot widget should map to a command");
    expect(mappedPresetSlot->type == CommandType::TriggerPresetSlot, "preset button should trigger preset slot");
    expect(mappedPresetSlot->index == 6, "preset_pr5 should map to zero-based preset slot 7");

    const auto mappedSidechain = mapper.mapWidget({"sidechain_decay_t4", WidgetEventType::Change, 0.3F});
    expect(mappedSidechain.has_value(), "Yaeltex sidechain knob should map to a command");
    expect(mappedSidechain->type == CommandType::SetSidechainParameter, "sidechain knob should set sidechain parameter");
    expect(mappedSidechain->index == 7, "sidechain_decay_t4 should map to zero-based sidechain parameter 8");
    expect(mappedSidechain->value == 0.3F, "sidechain value should pass through");

    const auto mappedBottomRecord = mapper.mapWidget({"bottom_record", WidgetEventType::Press, 1.0F});
    expect(mappedBottomRecord.has_value(), "Yaeltex bottom record widget should map to a command");
    expect(mappedBottomRecord->type == CommandType::ToggleOverdub, "Bottom Record chooses write mode");

    const auto mappedBottomClear = mapper.mapWidget({"bottom_extra_clear_l", WidgetEventType::Press, 1.0F});
    expect(mappedBottomClear.has_value(), "Yaeltex bottom Extra/Clear L widget should map to a command");
    expect(mappedBottomClear->type == CommandType::ResetLooper, "bottom Extra/Clear L should reset selected looper");

    const auto widgetById = [&mapper](const std::string& id) -> const loop_rigger::control::ControllerWidget* {
        for (const auto& widget : mapper.profile().widgets) {
            if (widget.id == id) {
                return &widget;
            }
        }
        return nullptr;
    };
    const auto* looperWidget = widgetById("looper_2");
    expect(looperWidget != nullptr && looperWidget->feedback.has_value(), "Yaeltex looper widget should expose LED feedback metadata");
    if (looperWidget != nullptr && looperWidget->feedback.has_value()) {
        expect(looperWidget->feedback->midi.channel == 0, "Yaeltex looper LED should use reference MIDI channel");
        expect(looperWidget->feedback->midi.number == 61, "Yaeltex looper 2 LED should use reference CC 61");
        expect(looperWidget->feedback->role == loop_rigger::control::FeedbackRole::Looper, "Yaeltex looper LED should use looper state role");
        expect(looperWidget->feedback->palette.playing == 66, "Yaeltex looper playing LED should match reference value");
        expect(looperWidget->feedback->palette.selected == 120, "Yaeltex looper selected LED should match reference value");
    }

    const auto* recordWidget = widgetById("record_t1");
    expect(recordWidget != nullptr && recordWidget->feedback.has_value(), "Yaeltex record widget should expose LED feedback metadata");
    if (recordWidget != nullptr && recordWidget->feedback.has_value()) {
        expect(recordWidget->feedback->midi.channel == 1, "Yaeltex record LED should use reference MIDI channel");
        expect(recordWidget->feedback->midi.number == 8, "Yaeltex record T1 LED should use reference CC 8");
        expect(recordWidget->feedback->role == loop_rigger::control::FeedbackRole::TrackRecord, "Yaeltex record LED should use track record role");
        expect(recordWidget->feedback->palette.red == 1, "Yaeltex record red LED should match reference value");
        expect(recordWidget->feedback->palette.green == 37, "Yaeltex record playing LED should match reference green value");
    }

    const auto* muteWidget = widgetById("mute_6");
    expect(muteWidget != nullptr && muteWidget->feedback.has_value(), "Yaeltex looper mute widget should expose LED feedback metadata");
    if (muteWidget != nullptr && muteWidget->feedback.has_value()) {
        expect(muteWidget->feedback->midi.channel == 0, "Yaeltex looper mute LED should use reference MIDI channel");
        expect(muteWidget->feedback->midi.number == 53, "Yaeltex looper mute L2 LED should use reference CC 53");
        expect(muteWidget->feedback->role == loop_rigger::control::FeedbackRole::Mute, "Yaeltex mute LED should use mute role");
    }

    const auto* centerFxSlotWidget = widgetById("center_fx_slot_6");
    expect(centerFxSlotWidget != nullptr && centerFxSlotWidget->feedback.has_value(), "Yaeltex center FX slot widget should expose LED feedback metadata");
    if (centerFxSlotWidget != nullptr && centerFxSlotWidget->feedback.has_value()) {
        expect(centerFxSlotWidget->feedback->midi.channel == 0, "Yaeltex center FX slot LED should use reference MIDI channel");
        expect(centerFxSlotWidget->feedback->midi.number == 96, "Yaeltex center FX slot 6 LED should use reference CC 96");
        expect(centerFxSlotWidget->feedback->role == loop_rigger::control::FeedbackRole::Selection, "Yaeltex center FX slot LED should use selection role");
    }

    const auto* transportStopWidget = widgetById("transport_stop");
    expect(transportStopWidget && transportStopWidget->feedback && transportStopWidget->feedback->midi.number == 35,
           "Stop Rec must use its own LED instead of Clear");
    LiveLoopingEngine session;
    session.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    const auto stop = mapper.mapMidi({MidiMessageType::ControlChange, 0, 35, 127});
    if (stop)
        session.handle(*stop);
    expect(stop && session.state().transport.playing
           && session.state().loopers[0].tracks[0].state == loop_rigger::core::TrackState::Playing,
           "Stop Rec should finish recording without stopping transport");

    expectYaeltexFeedbackContract(mapper.profile(), "fallback Yaeltex profile");

    expect(normalizeMidiValue(-10) == 0.0F, "negative MIDI values should clamp to zero");
    expect(normalizeMidiValue(200) == 1.0F, "large MIDI values should clamp to one");
}

#if LIVELOOPING_HAS_PROFILE_IO
std::string profilePath(const std::string& fileName)
{
    return std::string(LIVELOOPING_PROFILE_DIR) + "/" + fileName;
}

std::string layoutPath(const std::string& fileName)
{
    return std::string(LIVELOOPING_LAYOUT_DIR) + "/" + fileName;
}

std::string devicePath(const std::string& directoryName)
{
    return std::string(LIVELOOPING_DEVICE_DIR) + "/" + directoryName;
}

std::set<std::string> widgetIds(const loop_rigger::control::ControllerProfile& profile)
{
    std::set<std::string> ids;
    for (const auto& widget : profile.widgets) {
        ids.insert(widget.id);
    }
    return ids;
}

const loop_rigger::control::ControllerWidget* findProfileWidget(
    const loop_rigger::control::ControllerProfile& profile,
    const std::string& id)
{
    for (const auto& widget : profile.widgets) {
        if (widget.id == id) {
            return &widget;
        }
    }
    return nullptr;
}

void expectProfileWidgetLabel(
    const loop_rigger::control::ControllerProfile& profile,
    const std::string& id,
    const std::string& label)
{
    const auto* widget = findProfileWidget(profile, id);
    expect(widget != nullptr, "profile widget should exist for label check: " + id);
    if (widget != nullptr) {
        expect(widget->label == label, "profile widget label should match hardware reference: " + id);
    }
}

void expectLayoutWidgetsBelongToProfile(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const loop_rigger::control::ControllerProfile& profile)
{
    const auto ids = widgetIds(profile);
    for (const auto& element : layout.elements) {
        if (element.role != loop_rigger::profile_io::SurfaceElementRole::Widget) {
            continue;
        }
        expect(!element.widgetId.empty(), "layout widget elements should name a profile widget");
        expect(ids.count(element.widgetId) == 1, "layout widget should exist in controller profile: " + element.widgetId);
        expect(element.bounds.width > 0.0F, "layout widget should have positive width: " + element.id);
        expect(element.bounds.height > 0.0F, "layout widget should have positive height: " + element.id);
        expect(element.bounds.x >= 0.0F, "layout widget should stay inside canvas horizontally: " + element.id);
        expect(element.bounds.y >= 0.0F, "layout widget should stay inside canvas vertically: " + element.id);
        expect(element.bounds.x + element.bounds.width <= static_cast<float>(layout.baseWidth), "layout widget should not exceed canvas width: " + element.id);
        expect(element.bounds.y + element.bounds.height <= static_cast<float>(layout.baseHeight), "layout widget should not exceed canvas height: " + element.id);
    }
}

void expectLayoutElementsStayInsideCanvas(const loop_rigger::profile_io::ControlSurfaceLayout& layout)
{
    for (const auto& element : layout.elements) {
        expect(element.bounds.width >= 0.0F, "layout element should have non-negative width: " + element.id);
        expect(element.bounds.height >= 0.0F, "layout element should have non-negative height: " + element.id);
        expect(element.bounds.x >= 0.0F, "layout element should stay inside canvas horizontally: " + element.id);
        expect(element.bounds.y >= 0.0F, "layout element should stay inside canvas vertically: " + element.id);
        expect(element.bounds.x + element.bounds.width <= static_cast<float>(layout.baseWidth), "layout element should not exceed canvas width: " + element.id);
        expect(element.bounds.y + element.bounds.height <= static_cast<float>(layout.baseHeight), "layout element should not exceed canvas height: " + element.id);
    }
}

void expectBoundsEqual(
    const loop_rigger::profile_io::SurfaceBounds& bounds,
    float x,
    float y,
    float width,
    float height,
    const std::string& message)
{
    expect(bounds.x == x, message + " x");
    expect(bounds.y == y, message + " y");
    expect(bounds.width == width, message + " width");
    expect(bounds.height == height, message + " height");
}

void expectGroupGeometry(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& group,
    size_t widgetCount,
    float x,
    float y,
    float width,
    float height)
{
    const auto geometry = findSurfaceGroupGeometry(layout, group);
    expect(geometry.has_value(), "layout should expose group geometry: " + group);
    if (!geometry.has_value()) {
        return;
    }

    expect(geometry->elementCount == widgetCount, "group element count should match widget count: " + group);
    expect(geometry->widgetCount == widgetCount, "group widget count should match: " + group);
    expect(geometry->decorationCount == 0, "group should contain only widgets: " + group);
    expectBoundsEqual(geometry->bounds, x, y, width, height, "group bounds should match: " + group);
}

void expectLayoutWidgetGroupsBelongToProfile(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const loop_rigger::control::ControllerProfile& profile)
{
    const auto profileGroups = [&profile] {
        std::set<std::string> groups;
        for (const auto& widget : profile.widgets) {
            if (!widget.group.empty()) {
                groups.insert(widget.group);
            }
        }
        return groups;
    }();

    for (const auto& geometry : summarizeSurfaceGroups(layout)) {
        expect(profileGroups.count(geometry.group) == 1, "layout widget group should exist in controller profile: " + geometry.group);
    }
}

void expectGroupBoundsContainTheirElements(const loop_rigger::profile_io::ControlSurfaceLayout& layout)
{
    for (const auto& element : layout.elements) {
        if (element.group.empty()) {
            continue;
        }

        const auto geometry = findSurfaceGroupGeometry(layout, element.group);
        expect(geometry.has_value(), "group geometry should exist for element: " + element.id);
        if (geometry.has_value()) {
            expect(containsSurfaceBounds(geometry->bounds, element.bounds), "group bounds should contain element: " + element.id);
        }
    }
}

void expectGroupedWidgetsDoNotOverlap(const loop_rigger::profile_io::ControlSurfaceLayout& layout)
{
    for (size_t lhs = 0; lhs < layout.elements.size(); ++lhs) {
        const auto& left = layout.elements[lhs];
        if (left.group.empty() || left.role != loop_rigger::profile_io::SurfaceElementRole::Widget) {
            continue;
        }

        for (size_t rhs = lhs + 1; rhs < layout.elements.size(); ++rhs) {
            const auto& right = layout.elements[rhs];
            if (right.group == left.group && right.role == loop_rigger::profile_io::SurfaceElementRole::Widget) {
                expect(!surfaceBoundsOverlap(left.bounds, right.bounds), "grouped widgets should not overlap: " + left.id + " / " + right.id);
            }
        }
    }
}

void expectGroupedWidgetVisualBoundsDoNotOverlap(const loop_rigger::profile_io::ControlSurfaceLayout& layout, const std::string& group)
{
    for (size_t lhs = 0; lhs < layout.elements.size(); ++lhs) {
        const auto& left = layout.elements[lhs];
        if (left.group != group || left.role != loop_rigger::profile_io::SurfaceElementRole::Widget) {
            continue;
        }

        for (size_t rhs = lhs + 1; rhs < layout.elements.size(); ++rhs) {
            const auto& right = layout.elements[rhs];
            if (right.group == group && right.role == loop_rigger::profile_io::SurfaceElementRole::Widget) {
                expect(
                    !surfaceBoundsOverlap(visualSurfaceBounds(left), visualSurfaceBounds(right)),
                    "grouped widget visual repaint bounds should not overlap: " + left.id + " / " + right.id);
            }
        }
    }
}

void expectWidgetGroupsDoNotOverlap(const loop_rigger::profile_io::ControlSurfaceLayout& layout)
{
    const auto groups = summarizeSurfaceGroups(layout);
    for (size_t lhs = 0; lhs < groups.size(); ++lhs) {
        for (size_t rhs = lhs + 1; rhs < groups.size(); ++rhs) {
            expect(
                !surfaceBoundsOverlap(groups[lhs].bounds, groups[rhs].bounds),
                "widget groups should not overlap: " + groups[lhs].group + " / " + groups[rhs].group);
        }
    }
}

const loop_rigger::profile_io::SurfaceElement* findLayoutElement(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& id)
{
    for (const auto& element : layout.elements) {
        if (element.id == id) {
            return &element;
        }
    }
    return nullptr;
}

loop_rigger::profile_io::SurfaceBounds boundsForElements(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    std::initializer_list<const char*> elementIds)
{
    loop_rigger::profile_io::SurfaceBounds bounds {};
    bool hasBounds = false;
    for (const auto* id : elementIds) {
        const auto* element = findLayoutElement(layout, id);
        expect(element != nullptr, std::string("layout should expose block edge element: ") + id);
        if (element == nullptr) {
            continue;
        }

        if (!hasBounds) {
            bounds = element->bounds;
            hasBounds = true;
            continue;
        }

        const auto right = std::max(bounds.x + bounds.width, element->bounds.x + element->bounds.width);
        const auto bottom = std::max(bounds.y + bounds.height, element->bounds.y + element->bounds.height);
        bounds.x = std::min(bounds.x, element->bounds.x);
        bounds.y = std::min(bounds.y, element->bounds.y);
        bounds.width = right - bounds.x;
        bounds.height = bottom - bounds.y;
    }

    expect(hasBounds, "layout block should contain at least one edge element");
    return bounds;
}

void expectLayoutWidgetLabel(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& id,
    const std::string& label)
{
    const auto* element = findLayoutElement(layout, id);
    expect(element != nullptr, "layout widget should exist for label check: " + id);
    if (element != nullptr) {
        expect(element->label == label, "layout widget label should match hardware reference: " + id);
    }
}

void expectLayoutWidgetShape(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& id,
    loop_rigger::profile_io::SurfaceElementShape shape)
{
    const auto* element = findLayoutElement(layout, id);
    expect(element != nullptr, "layout widget should exist for shape check: " + id);
    if (element != nullptr) {
        expect(element->shape == shape, "layout widget shape should match hardware control type: " + id);
    }
}

void expectYaeltexRemixerReferenceLabels(
    const loop_rigger::control::ControllerProfile& profile,
    const loop_rigger::profile_io::ControlSurfaceLayout& layout)
{
    const char* macroIds[] = {
        "remixer_freeze",
        "remixer_drop",
        "remixer_extra_1",
        "remixer_record",
        "remixer_reset_current",
        "remixer_reset_all",
        "remixer_extra_2",
        "remixer_stop",
    };
    const char* macroLabels[] = {
        "FREEZE\ncurrent",
        "Drop",
        "Extra",
        "SEQ REC",
        "RESET\ncurrent",
        "RESET\nall",
        "Extra 2",
        "STOP\nSEQ REC",
    };
    for (size_t index = 0; index < std::size(macroIds); ++index) {
        expectProfileWidgetLabel(profile, macroIds[index], macroLabels[index]);
        expectLayoutWidgetLabel(layout, macroIds[index], macroLabels[index]);
    }

    const char* modeLabels[] = {
        "GATE\ncurrent",
        "GATE\nall",
        "Extra 3",
        "REVERSE",
        "CTRL all",
        "Min/Maj",
        "Nat.",
        "Reverb",
        "I",
        "V",
        "Harm.",
        "Delay",
        "II",
        "VI",
        "Melod.",
        "Phaser",
        "III",
        "VII",
        "Reset\nTransp.",
        "",
        "IV",
        "VIII",
        "Rand in\nSeq",
        "CLEAR",
    };
    static_assert(std::size(modeLabels) == kRemixerModes);
    for (size_t index = 0; index < std::size(modeLabels); ++index) {
        const auto id = "remixer_mode_" + std::to_string(index + 1);
        expectProfileWidgetLabel(profile, id, modeLabels[index]);
        expectLayoutWidgetLabel(layout, id, modeLabels[index]);
    }
}

void expectVisualBoundsContainRawBounds(const loop_rigger::profile_io::SurfaceElement& element)
{
    expect(containsSurfaceBounds(visualSurfaceBounds(element), element.bounds), "visual bounds should contain raw bounds: " + element.id);
}

void expectVisualBoundsAddsBottomRepaintMargin(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& elementId,
    float minimumMargin)
{
    const auto* element = findLayoutElement(layout, elementId);
    expect(element != nullptr, "layout element should exist for visual repaint profile: " + elementId);
    if (element == nullptr) {
        return;
    }

    const auto visualBounds = visualSurfaceBounds(*element);
    expectVisualBoundsContainRawBounds(*element);
    expect(
        visualBounds.y + visualBounds.height >= element->bounds.y + element->bounds.height + minimumMargin,
        "visual bounds should include bottom label/shadow repaint margin: " + elementId);
}

void expectGroupStartsAfterElement(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& group,
    const std::string& elementId,
    float horizontalGap)
{
    const auto geometry = findSurfaceGroupGeometry(layout, group);
    const auto* element = findLayoutElement(layout, elementId);
    expect(geometry.has_value(), "layout should expose group geometry: " + group);
    expect(element != nullptr, "layout should expose element: " + elementId);
    if (!geometry.has_value() || element == nullptr) {
        return;
    }

    expect(
        geometry->bounds.x >= element->bounds.x + element->bounds.width + horizontalGap,
        "group should not overlap visual brand area: " + group + " / " + elementId);
}

void expectGroupInsideElement(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& group,
    const std::string& elementId)
{
    const auto geometry = findSurfaceGroupGeometry(layout, group);
    const auto* element = findLayoutElement(layout, elementId);
    expect(geometry.has_value(), "layout should expose group geometry: " + group);
    expect(element != nullptr, "layout should expose containing element: " + elementId);
    if (!geometry.has_value() || element == nullptr) {
        return;
    }

    expect(containsSurfaceBounds(element->bounds, geometry->bounds), "group should stay inside containing frame: " + group + " / " + elementId);
}

void expectVerticalGapBetweenGroups(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& upperGroup,
    const std::string& lowerGroup,
    float verticalGap)
{
    const auto upper = findSurfaceGroupGeometry(layout, upperGroup);
    const auto lower = findSurfaceGroupGeometry(layout, lowerGroup);
    expect(upper.has_value(), "layout should expose upper group geometry: " + upperGroup);
    expect(lower.has_value(), "layout should expose lower group geometry: " + lowerGroup);
    if (!upper.has_value() || !lower.has_value()) {
        return;
    }

    expect(
        lower->bounds.y >= upper->bounds.y + upper->bounds.height + verticalGap,
        "widget groups should leave visual label clearance: " + upperGroup + " / " + lowerGroup);
}

void expectElementCentersAligned(
    const loop_rigger::profile_io::ControlSurfaceLayout& layout,
    const std::string& upperElementId,
    const std::string& lowerElementId,
    float tolerance)
{
    const auto* upper = findLayoutElement(layout, upperElementId);
    const auto* lower = findLayoutElement(layout, lowerElementId);
    expect(upper != nullptr, "layout should expose upper aligned element: " + upperElementId);
    expect(lower != nullptr, "layout should expose lower aligned element: " + lowerElementId);
    if (upper == nullptr || lower == nullptr) {
        return;
    }

    const auto upperCenter = upper->bounds.x + upper->bounds.width * 0.5F;
    const auto lowerCenter = lower->bounds.x + lower->bounds.width * 0.5F;
    expect(
        std::abs(upperCenter - lowerCenter) <= tolerance,
        "layout elements should share a visual column center: " + upperElementId + " / " + lowerElementId);
}

void expectYaeltexMainBlockGapsAligned(const loop_rigger::profile_io::ControlSurfaceLayout& layout)
{
    const auto leftBlock = boundsForElements(
        layout,
        {"vol_pan_t1", "vol_pan_t4", "bottom_record", "bottom_extra_clear_l", "looper_1", "looper_4"});
    const auto centerBlock = boundsForElements(
        layout,
        {"animation_1", "animation_8", "fx_bank_extra_2", "sidechain_stash_t1", "sidechain_decay_t4"});
    const auto rightBlock = boundsForElements(
        layout,
        {"top_vol_drop", "top_phaser", "remixer_freeze", "remixer_mode_24", "master_tempo", "master_distortion_dry_wet"});

    const auto leftToCenterGap = centerBlock.x - (leftBlock.x + leftBlock.width);
    const auto centerToRightGap = rightBlock.x - (centerBlock.x + centerBlock.width);
    expect(std::abs(leftToCenterGap - 55.0F) <= 1.0F, "left and center Yaeltex blocks should keep a 55px visual gap");
    expect(std::abs(centerToRightGap - 55.0F) <= 1.0F, "center and right Yaeltex blocks should keep a 55px visual gap");
    expect(std::abs(leftToCenterGap - centerToRightGap) <= 1.0F, "Yaeltex main block gaps should match");
}

void testJsonProfileLoading()
{
    const MidiMapper micMapper(loadControllerProfileFromFile(profilePath("kaoss_mic.json")));
    const auto mappedPreset = micMapper.mapMidi({MidiMessageType::ControlChange, 0, 51, 127});
    expect(mappedPreset.has_value(), "JSON mic profile should map preset MIDI");
    expect(mappedPreset->controller == ControllerId::MicKaossPad, "JSON mic command should carry mic controller id");
    expect(mappedPreset->inputTarget == InputTarget::Mic, "JSON mic command should target mic input");
    expect(mappedPreset->type == CommandType::SelectInputPreset, "JSON mic preset should select input preset");
    expect(mappedPreset->index == 2, "JSON mic CC 51 should map to preset 3");

    const MidiMapper synthMapper(loadControllerProfileFromFile(profilePath("kaoss_synth.json")));
    const auto mappedPage = synthMapper.mapWidget({"page_2", WidgetEventType::Press, 1.0F});
    expect(mappedPage.has_value(), "JSON synth profile should map page widget");
    expect(mappedPage->controller == ControllerId::SynthKaossPad, "JSON synth command should carry synth controller id");
    expect(mappedPage->inputTarget == InputTarget::Synth, "JSON synth page should target synth input");
    expect(mappedPage->index == 1, "JSON synth page_2 should map to zero-based page 2");

    const auto mappedSynthFxFader = synthMapper.mapWidget({"fx_level_fader", WidgetEventType::Change, 0.5F});
    expect(mappedSynthFxFader.has_value(), "JSON synth profile should map FX level fader widget");
    expect(mappedSynthFxFader->controller == ControllerId::SynthKaossPad, "JSON synth fader command should carry synth controller id");
    expect(mappedSynthFxFader->inputTarget == InputTarget::Synth, "JSON synth fader command should target synth input");
    expect(mappedSynthFxFader->type == CommandType::SetInputFxLevel, "JSON synth fader should set input FX level");
    expect(mappedSynthFxFader->value == 0.5F, "JSON synth fader should use event value");

    const MidiMapper yaeltexMapper(loadControllerProfileFromFile(profilePath("yaeltex_livelooping.json")));
    checkYaeltexButtons(yaeltexMapper);
    checkMasterRows(yaeltexMapper);
    const auto mappedLength = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 75, 127});
    expect(mappedLength.has_value(), "JSON Yaeltex profile should map sample length CC");
    expect(mappedLength->controller == ControllerId::Yaeltex, "JSON Yaeltex command should carry Yaeltex controller id");
    expect(mappedLength->type == CommandType::SelectSampleLength, "JSON Yaeltex length should select sample length");
    expect(mappedLength->index == 8, "JSON Yaeltex CC 75 should map to 8 bars");

    const auto mappedRecord = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 1, 9, 127});
    for (int track = 0; track < 4; ++track) {
        for (int value : {0, 127, 0, 127}) {
            const auto press = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 1, 8 + track, value});
            expect(press && press->type == CommandType::ToggleTrackRecording && press->index == track, "JSON record press must toggle its track");
        }
    }
    expect(mappedRecord.has_value(), "JSON Yaeltex profile should map track record CC");
    expect(mappedRecord->type == CommandType::ToggleTrackRecording, "JSON Yaeltex record CC should toggle recording");
    expect(mappedRecord->index == 1, "JSON Yaeltex CC 9 on channel 1 should map to track 2");

    const auto mappedKnob = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 18, 53});
    expect(mappedKnob.has_value(), "JSON Yaeltex profile should map pseudo knob");
    expect(mappedKnob->type == CommandType::SetTrackVolume, "JSON Vol/Pan T3 should set track volume");
    expect(mappedKnob->index == 2, "JSON Vol/Pan T3 should target zero-based track 3");
    expect(mappedKnob->value > 0.41F && mappedKnob->value < 0.42F, "JSON track volume CC should normalize");

    const auto mappedPan = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 2, 18, 64});
    expect(mappedPan.has_value(), "JSON Yaeltex profile should map Vol/Pan T3 channel 2");
    expect(mappedPan->type == CommandType::SetTrackPan, "JSON Vol/Pan T3 channel 2 should set track pan");
    expect(mappedPan->index == 2, "JSON Vol/Pan T3 channel 2 should target zero-based track 3");

    const auto mappedTempo = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 8, 64});
    expect(mappedTempo.has_value(), "JSON Yaeltex profile should map master tempo CC");
    expect(mappedTempo->type == CommandType::SetTempo, "JSON Yaeltex master tempo should set transport tempo");
    expect(mappedTempo->value > 0.5F && mappedTempo->value < 0.51F, "JSON Yaeltex tempo CC value should normalize");

    const auto mappedFxBank = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 95, 127});
    expect(mappedFxBank.has_value(), "JSON Yaeltex profile should map center FX bank");
    expect(mappedFxBank->type == CommandType::SelectCenterFxBank, "JSON B3 should select center FX bank");
    expect(mappedFxBank->index == 2, "JSON B3 should map to zero-based bank 3");

    const auto mappedMaster = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 10, 84});
    expect(mappedMaster.has_value(), "JSON Yaeltex profile should map master output volume");
    const auto* jsonRecordWidget = findProfileWidget(yaeltexMapper.profile(), "record_t2");
    expect(jsonRecordWidget != nullptr && jsonRecordWidget->feedback.has_value(), "JSON Yaeltex profile should be enriched with record LED feedback");
    if (jsonRecordWidget != nullptr && jsonRecordWidget->feedback.has_value()) {
        expect(jsonRecordWidget->feedback->midi.channel == 1, "JSON Yaeltex record LED should use reference MIDI channel");
        expect(jsonRecordWidget->feedback->midi.number == 9, "JSON Yaeltex record T2 LED should use reference CC 9");
        expect(jsonRecordWidget->feedback->role == loop_rigger::control::FeedbackRole::TrackRecord, "JSON Yaeltex record LED should use track record role");
    }

    const auto* jsonRoutingWidget = findProfileWidget(yaeltexMapper.profile(), "routing_recording_bus");
    expect(jsonRoutingWidget != nullptr && jsonRoutingWidget->feedback.has_value(), "JSON Yaeltex profile should be enriched with routing LED feedback");
    if (jsonRoutingWidget != nullptr && jsonRoutingWidget->feedback.has_value()) {
        expect(jsonRoutingWidget->feedback->midi.channel == 0, "JSON Yaeltex recording bus LED should use reference MIDI channel");
        expect(jsonRoutingWidget->feedback->midi.number == 67, "JSON Yaeltex recording bus LED should use reference CC 67");
        expect(jsonRoutingWidget->feedback->role == loop_rigger::control::FeedbackRole::Selection, "JSON Yaeltex recording bus LED should use selection role");
    }
    expectYaeltexFeedbackContract(yaeltexMapper.profile(), "JSON Yaeltex profile");
    expect(mappedMaster->type == CommandType::SetMasterParameter, "JSON master output should set master parameter");
    expect(mappedMaster->index == 4, "JSON output volume should map to master parameter 5");
    expect(mappedMaster->value > 0.66F && mappedMaster->value < 0.67F, "JSON master CC value should normalize");

    const auto mappedTrackSelect = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 1, 17, 127});
    expect(mappedTrackSelect.has_value(), "JSON Yaeltex profile should map track select");
    expect(mappedTrackSelect->type == CommandType::ToggleTrackSelection, "JSON Select T2 should toggle track selection");
    expect(mappedTrackSelect->index == 1, "JSON Select T2 should target zero-based track 2");

    const auto mappedLooperVolume = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 24, 25});
    expect(mappedLooperVolume.has_value(), "JSON Yaeltex profile should map looper volume");
    expect(mappedLooperVolume->type == CommandType::SetLooperVolume, "JSON Vol/Pan L1 should set looper volume");
    expect(mappedLooperVolume->index == 0, "JSON Vol/Pan L1 should target zero-based looper 1");
    expect(mappedLooperVolume->value > 0.19F && mappedLooperVolume->value < 0.2F, "JSON looper volume CC should normalize");

    const auto mappedClockDivision = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 43, 127});
    expect(mappedClockDivision.has_value(), "JSON Yaeltex profile should map clock division");
    expect(mappedClockDivision->type == CommandType::SelectClockDivision, "JSON top_grid_8 should select clock division");
    expect(mappedClockDivision->index == 7, "JSON top_grid_8 should map to zero-based clock division 8");

    const auto mappedSidechain = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 21, 70});
    expect(mappedSidechain.has_value(), "JSON Yaeltex profile should map sidechain knob");
    expect(mappedSidechain->type == CommandType::SetSidechainParameter, "JSON sidechain knob should set sidechain parameter");
    expect(mappedSidechain->index == 1, "JSON sidechain_stash_t2 should map to zero-based sidechain parameter 2");
    expect(mappedSidechain->value > 0.55F && mappedSidechain->value < 0.56F, "JSON sidechain CC value should normalize");

    const auto mappedMute = yaeltexMapper.mapMidi({MidiMessageType::ControlChange, 0, 58, 127});
    expect(mappedMute.has_value(), "JSON Yaeltex profile should map Inv L3");
    expect(mappedMute->type == CommandType::PressLooperGate, "JSON Gate L3 opens bank");
    expect(mappedMute->index == 2, "JSON Inv L3 should target zero-based looper 3");
}

void testJsonSurfaceLayoutLoading()
{
    const auto kaossLayout = loadControlSurfaceLayoutFromFile(layoutPath("kaoss_pad.json"));
    expect(kaossLayout.id == "kaoss_pad_kp3", "Kaoss layout should load id");
    expect(kaossLayout.baseWidth == 1200, "Kaoss layout should expose base width");
    expect(kaossLayout.baseHeight == 820, "Kaoss layout should expose base height");
    expect(kaossLayout.elements.size() >= 35, "Kaoss layout should include hardware and widget elements");
    expect(!kaossLayout.elements.front().variant.empty(), "layout elements should load render variants");

    const auto micProfile = loadControllerProfileFromFile(profilePath("kaoss_mic.json"));
    expectLayoutElementsStayInsideCanvas(kaossLayout);
    expectLayoutWidgetsBelongToProfile(kaossLayout, micProfile);
    expect(summarizeSurfaceGroups(kaossLayout).size() == 5, "Kaoss layout should expose five widget groups");
    expectLayoutWidgetGroupsBelongToProfile(kaossLayout, micProfile);
    expectGroupBoundsContainTheirElements(kaossLayout);
    expectGroupedWidgetsDoNotOverlap(kaossLayout);
    expectGroupGeometry(kaossLayout, "hold", 1, 64.0F, 662.0F, 94.0F, 46.0F);
    expectGroupGeometry(kaossLayout, "fx_parameters", 8, 308.0F, 358.0F, 512.0F, 268.0F);
    for (int index = 1; index <= 8; ++index) {
        expectLayoutWidgetShape(kaossLayout, "fx_parameter_" + std::to_string(index), loop_rigger::profile_io::SurfaceElementShape::Fader);
    }
    expectGroupGeometry(kaossLayout, "levels", 4, 76.0F, 100.0F, 94.0F, 478.0F);
    expectGroupGeometry(kaossLayout, "pages", 4, 342.0F, 712.0F, 542.0F, 46.0F);
    expectGroupGeometry(kaossLayout, "presets", 8, 322.0F, 247.0F, 628.0F, 44.0F);

    const auto yaeltexLayout = loadControlSurfaceLayoutFromFile(layoutPath("yaeltex_livelooping.json"));
    expect(yaeltexLayout.id == "yaeltex_livelooping", "Yaeltex layout should load id");
    expect(yaeltexLayout.profileId == "yaeltex.livelooping", "Yaeltex layout should target Yaeltex profile");
    expect(yaeltexLayout.baseWidth == 1520, "Yaeltex layout should expose base width");
    expect(yaeltexLayout.baseHeight == 1080, "Yaeltex layout should expose base height");
    expect(yaeltexLayout.elements.size() >= 80, "Yaeltex layout should include dense faceplate elements");

    const auto yaeltexProfile = loadControllerProfileFromFile(profilePath("yaeltex_livelooping.json"));
    expectLayoutElementsStayInsideCanvas(yaeltexLayout);
    expectLayoutWidgetsBelongToProfile(yaeltexLayout, yaeltexProfile);
    expect(summarizeSurfaceGroups(yaeltexLayout).size() == 26, "Yaeltex layout should expose twenty-six widget groups");
    expectLayoutWidgetGroupsBelongToProfile(yaeltexLayout, yaeltexProfile);
    expectGroupBoundsContainTheirElements(yaeltexLayout);
    expectGroupedWidgetsDoNotOverlap(yaeltexLayout);
    expectWidgetGroupsDoNotOverlap(yaeltexLayout);
    expectGroupGeometry(yaeltexLayout, "center_fx_bank", 6, 826.0F, 440.0F, 156.0F, 80.0F);
    expectGroupGeometry(yaeltexLayout, "center_fx_joystick", 2, 548.0F, 576.0F, 340.0F, 140.0F);
    expectGroupGeometry(yaeltexLayout, "center_fx_parameter", 4, 558.0F, 326.0F, 400.0F, 86.0F);
    expectGroupGeometry(yaeltexLayout, "clock_division", 8, 1051.0F, 66.0F, 372.0F, 89.0F);
    expectGroupGeometry(yaeltexLayout, "looper_select", 4, 112.0F, 350.0F, 376.0F, 64.0F);
    expectGroupGeometry(yaeltexLayout, "master_parameter", 8, 1287.0F, 318.0F, 158.0F, 414.0F);
    expectGroupGeometry(yaeltexLayout, "mute_invert", 16, 112.0F, 220.0F, 840.0F, 82.0F);
    expectGroupGeometry(yaeltexLayout, "remixer_macro", 8, 1041.0F, 396.0F, 228.0F, 82.0F);
    expectGroupGeometry(yaeltexLayout, "remixer_mode", 24, 1041.0F, 500.0F, 228.0F, 270.0F);
    expectGroupGeometry(yaeltexLayout, "routing_source", 8, 1037.0F, 292.0F, 248.0F, 82.0F);
    expectGroupGeometry(yaeltexLayout, "sample_length", 16, 108.0F, 447.0F, 383.0F, 91.0F);
    expectGroupGeometry(yaeltexLayout, "sampler", 8, 1045.0F, 808.0F, 382.0F, 187.0F);
    expectGroupGeometry(yaeltexLayout, "sidechain_parameter", 8, 550.0F, 884.0F, 376.0F, 164.0F);
    expectGroupGeometry(yaeltexLayout, "top_fx_parameter", 4, 1037.0F, 186.0F, 400.0F, 86.0F);
    expectGroupGeometry(yaeltexLayout, "track_volume_pan", 4, 109.0F, 764.0F, 382.0F, 92.0F);
    expectGroupGeometry(yaeltexLayout, "track_select", 4, 112.0F, 700.0F, 376.0F, 34.0F);
    expectGroupGeometry(yaeltexLayout, "looper_volume_pan", 4, 109.0F, 946.0F, 382.0F, 84.0F);
    expectGroupGeometry(yaeltexLayout, "animation_slot", 8, 546.0F, 772.0F, 408.0F, 28.0F);
    expectGroupGeometry(yaeltexLayout, "preset_slot", 8, 546.0F, 818.0F, 408.0F, 28.0F);
    expectGroupGeometry(yaeltexLayout, "bottom_record", 1, 109.0F, 876.0F, 82.0F, 42.0F);
    expectGroupGeometry(yaeltexLayout, "bottom_extra_clear", 1, 409.0F, 876.0F, 82.0F, 42.0F);
    expectGroupStartsAfterElement(yaeltexLayout, "session", "brand_main", 12.0F);
    expectGroupInsideElement(yaeltexLayout, "master_parameter", "faceplate");
    expectYaeltexRemixerReferenceLabels(yaeltexProfile, yaeltexLayout);
    expectYaeltexMainBlockGapsAligned(yaeltexLayout);
    expectGroupedWidgetVisualBoundsDoNotOverlap(yaeltexLayout, "sidechain_parameter");
    expectVerticalGapBetweenGroups(yaeltexLayout, "track_select", "track_volume_pan", 28.0F);
    expectVerticalGapBetweenGroups(yaeltexLayout, "center_fx_joystick", "animation_slot", 50.0F);
    expectVerticalGapBetweenGroups(yaeltexLayout, "preset_slot", "sidechain_parameter", 20.0F);
    expectVisualBoundsAddsBottomRepaintMargin(yaeltexLayout, "animation_1", 12.0F);
    expectVisualBoundsAddsBottomRepaintMargin(yaeltexLayout, "preset_on_off", 12.0F);
    expectVisualBoundsAddsBottomRepaintMargin(yaeltexLayout, "center_fx_joystick_1", 28.0F);
    expectElementCentersAligned(yaeltexLayout, "vol_pan_t1", "bottom_record", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "vol_pan_t2", "resample_selected", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "vol_pan_t3", "resample_all", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "vol_pan_t4", "bottom_extra_clear_l", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_1", "vol_pan_t1", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_2", "vol_pan_t2", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_3", "vol_pan_t3", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_4", "vol_pan_t4", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_1", "bottom_record", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_2", "resample_selected", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_3", "resample_all", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_4", "bottom_extra_clear_l", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "vol_pan_t1", "vol_pan_l1", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "vol_pan_t2", "vol_pan_l2", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "vol_pan_t3", "vol_pan_l3", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "vol_pan_t4", "vol_pan_l4", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_1", "mute_1", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_2", "mute_2", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_3", "mute_3", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_4", "mute_4", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_1", "mute_9", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_2", "mute_10", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_3", "mute_11", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "looper_4", "mute_12", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "center_fx_dry_wet", "mute_5", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "center_fx_lfo1_speed", "mute_6", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "center_fx_lfo2_speed", "mute_7", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "center_fx_drop", "mute_8", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "center_fx_dry_wet", "mute_13", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "center_fx_lfo1_speed", "mute_14", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "center_fx_lfo2_speed", "mute_15", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "center_fx_drop", "mute_16", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "mute_5", "transport_start", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "mute_6", "reset_all", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "mute_7", "record_seq", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "mute_8", "transport_stop", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "top_vol_drop", "top_grid_1", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "top_reverb", "top_grid_2", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "top_transpose", "top_grid_3", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "top_phaser", "top_grid_4", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "top_vol_drop", "top_grid_5", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "top_reverb", "top_grid_6", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "top_transpose", "top_grid_7", 1.0F);
    expectElementCentersAligned(yaeltexLayout, "top_phaser", "top_grid_8", 1.0F);
}

void testSurfaceLayoutInteractionProfile()
{
    const auto yaeltexLayout = loadControlSurfaceLayoutFromFile(layoutPath("yaeltex_livelooping.json"));
    const auto profile = profileSurfaceLayout(yaeltexLayout);

    expect(profile.elementCount == yaeltexLayout.elements.size(), "layout profile should count all elements");
    expect(profile.widgetCount > 100, "Yaeltex layout should expose a large interactive widget set");
    expect(profile.decorationCount > 0, "Yaeltex layout should have a cacheable static decoration layer");
    expect(profile.widgetCount < profile.elementCount, "Yaeltex interaction hit-testing should be able to skip decorations");
}

void testDevicePackageLoading()
{
    const auto micPackage = loadDevicePackageFromDirectory(devicePath("kaoss_mic"));
    expect(micPackage.manifest.id == "kaoss.mic", "mic package should load id");
    expect(micPackage.controllerProfile.id == "kaoss.mic", "mic package should load matching controller profile");
    expect(micPackage.controlSurfaceLayout.id == "kaoss_pad_kp3", "mic package should load shared Kaoss layout");
    expect(hasScript(micPackage.manifest), "mic package should expose placeholder script path");

    const auto synthPackage = loadDevicePackageFromDirectory(devicePath("kaoss_synth"));
    expect(synthPackage.manifest.id == "kaoss.synth", "synth package should load id");
    expect(synthPackage.controllerProfile.controller == ControllerId::SynthKaossPad, "synth package should load synth profile");
    expect(synthPackage.controlSurfaceLayout.profileId == "kaoss.*", "synth package should use shared Kaoss layout profile id");

    const auto yaeltexPackage = loadDevicePackageFromDirectory(devicePath("yaeltex_livelooping"));
    expect(yaeltexPackage.manifest.id == "yaeltex.livelooping", "Yaeltex package should load id");
    expect(yaeltexPackage.controllerProfile.id == "yaeltex.livelooping", "Yaeltex package should load matching profile");
    expect(yaeltexPackage.controlSurfaceLayout.profileId == "yaeltex.livelooping", "Yaeltex package should load matching layout");
    expect(!yaeltexPackage.manifest.scriptPath.empty(), "Yaeltex package should resolve script path");
}
#endif

} // namespace

void testClearLooper()
{
    loop_rigger::control::ClearLooperGesture clear;
    expect(!clear.update(0, true, 0) && clear.led() == 25, "Arm without erasing");
    expect(!clear.update(0, true, 10), "Duplicate press cannot confirm");
    expect(!clear.update(0, false, 50) && clear.led() == 13, "Release waits for confirmation");
    expect(clear.update(0, true, 999) && clear.led() == 1, "Second press at 999 ms clears");
    expect(!clear.update(0, false, 1010) && clear.led() == 24, "Release restores FL idle colour");
    clear.update(0, true, 1100);
    clear.update(0, false, 1120);
    expect(!clear.update(0, true, 2100), "At 1000 ms the first press has expired");
    clear.update(0, false, 2110);
    expect(!clear.update(1, true, 2120), "Confirmation cannot cross loopers");
    clear.update(1, false, 3200);
    expect(clear.led() == 24, "Long hold restores idle colour");
    clear.update(1, true, 4000);
    clear.update(1, false, 4010);
    clear.expire(1, 4999);
    expect(clear.led() == 13, "Keep waiting colour until the one-second deadline");
    clear.expire(1, 5000);
    expect(clear.led() == 24, "Timeout restores idle colour without a second press");

    LiveLoopingEngine engine;
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    engine.handle(yaeltexCommand(CommandType::SetLooperVolume, 0, 0.3F));
    engine.handle(yaeltexCommand(CommandType::SelectLooper, 1));
    engine.handle(yaeltexCommand(CommandType::SetLooperVolume, 1, 0.2F));
    engine.handle(yaeltexCommand(CommandType::StartResampleAllLoopers));
    engine.handle(yaeltexCommand(CommandType::ToggleTrackRecording, 0));
    engine.handle(yaeltexCommand(CommandType::ResetLooper));
    const auto& state = engine.state();
    expect(state.loopers[0].volume == 0.3F && state.loopers[0].tracks[0].state == TrackState::Playing
           && !state.loopers[0].tracks[0].resampleSource, "Discard bounce without silencing other loopers");
    expect(state.loopers[1].volume == 1 && state.loopers[1].tracks[0].state == TrackState::Empty
           && state.transport.playing && state.resampleMode == ResampleMode::Off, "Reset only destination strip and tapes");
}

int main()
{
    testClearLooper();
    testInputControllerCommands();
    testYaeltexLooperCommands();
    testChangingLooperClosesRecording();
    testTrackRecordingUsesSelectedLengthUntilStopped();
    testSampleLengthSelectionDoesNotResizeRecordedTracks();
    testPadScale();
    testYaeltexPerformanceCommands();
    testKaossPadMapping();
    testYaeltexMapping();
#if LIVELOOPING_HAS_PROFILE_IO
    testJsonProfileLoading();
    testJsonSurfaceLayoutLoading();
    testSurfaceLayoutInteractionProfile();
    testDevicePackageLoading();
#endif

    if (failures != 0) {
        std::cerr << failures << " smoke test assertion(s) failed\n";
        return EXIT_FAILURE;
    }

    std::cout << "core smoke tests passed\n";
    return EXIT_SUCCESS;
}
