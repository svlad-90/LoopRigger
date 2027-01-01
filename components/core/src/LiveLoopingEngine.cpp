#include "loop_rigger/core/LiveLoopingEngine.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace loop_rigger::core {

namespace {

int clampIndex(int value, int limit)
{
    if (value < 0 || value >= limit) {
        throw std::out_of_range("controller command index is outside the target range");
    }
    return value;
}

float clampLevel(float value)
{
    return std::clamp(value, 0.0F, 1.0F);
}

float clampTempo(float value)
{
    return std::clamp(value, kMinTempoBpm, kMaxTempoBpm);
}

float commandTempo(float value)
{
    if (value >= 0.0F && value <= 1.0F) {
        return kMinTempoBpm + value * (kMaxTempoBpm - kMinTempoBpm);
    }
    return value;
}

} // namespace

LiveLoopingEngine::LiveLoopingEngine()
{
    resetAll();
}

const EngineState& LiveLoopingEngine::state() const
{
    return state_;
}

void LiveLoopingEngine::handle(const ControllerCommand& command)
{
    switch (command.type) {
    case CommandType::SelectInputPresetPage: {
        auto& input = inputState(command.inputTarget);
        input.selectedPage = clampIndex(command.index, kInputPresetPages);
        appendEvent(toString(command.inputTarget) + " preset page selected: " + std::to_string(input.selectedPage + 1));
        break;
    }
    case CommandType::SelectInputPreset: {
        auto& input = inputState(command.inputTarget);
        input.selectedPreset = clampIndex(command.index, kInputPresetsPerPage);
        appendEvent(toString(command.inputTarget) + " preset selected: " + std::to_string(input.selectedPreset + 1));
        break;
    }
    case CommandType::SetInputVolume: {
        auto& input = inputState(command.inputTarget);
        input.volume = clampLevel(command.value);
        appendEvent(toString(command.inputTarget) + " volume: " + std::to_string(input.volume));
        break;
    }
    case CommandType::SetInputFxLevel: {
        auto& input = inputState(command.inputTarget);
        input.fxLevel = clampLevel(command.value);
        appendEvent(toString(command.inputTarget) + " FX level: " + std::to_string(input.fxLevel));
        break;
    }
    case CommandType::ToggleInputFxHold: {
        auto& input = inputState(command.inputTarget);
        input.fxHold = !input.fxHold;
        appendEvent(toString(command.inputTarget) + " FX hold toggled");
        break;
    }
    case CommandType::SetInputFxParameter: {
        auto& input = inputState(command.inputTarget);
        const auto parameter = clampIndex(command.index, kInputFxParameters);
        input.fxParameters[parameter] = clampLevel(command.value);
        appendEvent(toString(command.inputTarget) + " FX parameter " + std::to_string(parameter + 1) + ": " + std::to_string(input.fxParameters[parameter]));
        break;
    }
    case CommandType::SelectClockDivision: {
        auto& surface = state_.yaeltex;
        const auto key = clampIndex(command.index, kClockDivisions);
        surface.selectedClockDivision = key;
        state_.transport.playing = true;
        break;
    }
    case CommandType::ReleaseRepeater:
        // Grid keys latch; lifting the finger does not stop the scheduled pad.
        break;
    case CommandType::DropRepeater:
        state_.yaeltex.selectedClockDivision = -1;
        state_.yaeltex.repeaterSlot = -1;
        break;
    case CommandType::SelectFractionalLength:
        if (recordingBarsForGrid(command.index) == 0.0)
            break;
        if (state_.yaeltex.extraMute) {
            state_.sampler.arpBeats = recordingBarsForGrid(command.index) * kBeatsPerBar;
            break;
        }
        state_.selectedSampleLengthBars = recordingBarsForGrid(command.index);
        appendEvent("sample length selected: " + std::to_string(state_.selectedSampleLengthBars) + " bars");
        break;
    case CommandType::SetTempo:
        state_.transport.bpm = clampTempo(commandTempo(command.value));
        appendEvent("tempo: " + std::to_string(state_.transport.bpm));
        break;
    case CommandType::SelectLooper: {
        const auto looperIndex = clampIndex(command.index, kLoopers);
        if (state_.selectedLooper != looperIndex) {
            stopOtherRecordings(-1, -1);
            for (auto& track : state_.loopers[state_.selectedLooper].tracks)
                track.selected = false;
        }
        state_.selectedLooper = looperIndex;
        appendEvent("looper selected: " + std::to_string(state_.selectedLooper + 1));
        break;
    }
    case CommandType::SelectSampleLength: {
        if (state_.yaeltex.extraMute) {
            state_.sampler.arpBeats = std::max(1, command.index);
            break;
        }
        state_.selectedSampleLengthBars = std::max(1, command.index) / kBeatsPerBar;
        appendEvent("sample length selected: " + std::to_string(state_.selectedSampleLengthBars) + " bars");
        break;
    }
    case CommandType::ToggleTrackRecording: {
        const auto trackIndex = recordingTarget(command.index);
        if (trackIndex < 0) {
            appendEvent("resample requires an empty destination and a playing source");
            break;
        }
        auto& track = state_.loopers[state_.selectedLooper].tracks[trackIndex];
        if (track.state == TrackState::Recording || track.state == TrackState::Resampling) {
            if (track.state == TrackState::Resampling)
                finishResample(state_.selectedLooper, trackIndex);
            track.state = TrackState::Playing;
            state_.resampleMode = ResampleMode::Off;
            appendEvent("track stopped: L" + std::to_string(state_.selectedLooper + 1) + " T" + std::to_string(trackIndex + 1));
        } else {
            state_.transport.playing = true;
            stopOtherRecordings(state_.selectedLooper, trackIndex);
            if (state_.resampleMode != ResampleMode::Off) {
                auto& bank = state_.loopers[state_.selectedLooper];
                const bool all = state_.resampleMode == ResampleMode::AllLoopers;
                const bool explicitSelection = std::any_of(bank.tracks.begin(), bank.tracks.end(),
                    [](const auto& t) { return t.selected; });
                for (auto& looper : state_.loopers)
                    for (auto& source : looper.tracks)
                        source.resampleSource = source.state == TrackState::Playing
                            && (all || (&looper == &bank && (!explicitSelection || source.selected)));
                track.selected = false;
            }
            track.overdub = state_.overdubEnabled && track.state == TrackState::Playing
                && state_.resampleMode == ResampleMode::Off;
            if (!track.overdub)
                track.sampleLengthBars = state_.selectedSampleLengthBars;
            track.state = state_.resampleMode == ResampleMode::Off ? TrackState::Recording : TrackState::Resampling;
            appendEvent("track started: L" + std::to_string(state_.selectedLooper + 1) + " T" + std::to_string(trackIndex + 1) + " as " + toString(track.state));
        }
        break;
    }
    case CommandType::ClearTrack: {
        const auto trackIndex = clampIndex(command.index, kTracksPerLooper);
        auto& track = state_.loopers[state_.selectedLooper].tracks[trackIndex];
        if (track.state == TrackState::Resampling)
            handle(ControllerCommand{command.controller, CommandType::StopResampling});
        track = TrackStateData{};
        appendEvent("track cleared: L" + std::to_string(state_.selectedLooper + 1) + " T" + std::to_string(trackIndex + 1));
        break;
    }
    case CommandType::ToggleExtraMute:
        state_.yaeltex.extraMute = !state_.yaeltex.extraMute;
        break;
    case CommandType::ReleaseHeldMutes:
        for (auto& bank : state_.loopers) {
            if (bank.heldMute && bank.isMuted())
                bank.volume = kNominalLoopVolume;
            bank.heldMute = false;
            for (auto& track : bank.tracks) {
                if (track.heldMute && track.isMuted())
                    track.volume = kNominalLoopVolume;
                track.heldMute = false;
            }
        }
        break;
    case CommandType::ReleaseTrackMute: {
        const auto index = clampIndex(command.index, kTracksPerLooper);
        // Selection may have changed since the physical button went down.
        for (auto& bank : state_.loopers) {
            auto& track = bank.tracks[index];
            if (track.heldMute && state_.yaeltex.extraMute && track.isMuted())
                track.volume = kNominalLoopVolume;
            track.heldMute = false;
        }
        break;
    }
    case CommandType::ReleaseLooperMute: {
        auto& bank = state_.loopers[clampIndex(command.index, kLoopers)];
        if (bank.heldMute && state_.yaeltex.extraMute && bank.isMuted())
            bank.volume = kNominalLoopVolume;
        bank.heldMute = false;
        break;
    }
    case CommandType::ToggleTrackMute: {
        const auto trackIndex = clampIndex(command.index, kTracksPerLooper);
        auto& track = state_.loopers[state_.selectedLooper].tracks[trackIndex];
        track.heldMute = state_.yaeltex.extraMute;
        track.volume = !track.heldMute && track.isMuted() ? kNominalLoopVolume : 0.0F;
        appendEvent("track mute toggled");
        break;
    }
    case CommandType::ToggleLooperMute: {
        const auto looperIndex = clampIndex(command.index, kLoopers);
        auto& looper = state_.loopers[looperIndex];
        looper.heldMute = state_.yaeltex.extraMute;
        looper.volume = !looper.heldMute && looper.isMuted() ? kNominalLoopVolume : 0.0F;
        appendEvent("looper mute toggled");
        break;
    }
    case CommandType::PressTrackGate: {
        const auto i = clampIndex(command.index, kTracksPerLooper);
        for (auto& bank : state_.loopers)
            if (bank.tracks[i].gateHeld)
                return;
        auto& track = state_.loopers[state_.selectedLooper].tracks[i];
        track.gateHeld = true;
        if (track.isMuted())
            track.volume = kNominalLoopVolume;
        break;
    }
    case CommandType::PressLooperGate: {
        auto& bank = state_.loopers[clampIndex(command.index, kLoopers)];
        bank.gateHeld = true;
        if (bank.isMuted())
            bank.volume = kNominalLoopVolume;
        break;
    }
    case CommandType::ReleaseAllGates:
    case CommandType::ReleaseTrackGate:
    case CommandType::ReleaseLooperGate: {
        const bool all = command.type == CommandType::ReleaseAllGates;
        for (int l = 0; l < kLoopers; ++l) {
            auto& bank = state_.loopers[l];
            if (bank.gateHeld && (all || (command.type == CommandType::ReleaseLooperGate && command.index == l))) {
                bank.gateHeld = false;
                    bank.volume = 0.0F;
            }
            for (int t = 0; t < kTracksPerLooper; ++t) {
                auto& track = bank.tracks[t];
                if (track.gateHeld && (all || (command.type == CommandType::ReleaseTrackGate && command.index == t))) {
                    track.gateHeld = false;
                    track.volume = 0.0F;
                }
            }
        }
        break;
    }
    case CommandType::ToggleTrackInvert: {
        const auto trackIndex = clampIndex(command.index, kTracksPerLooper);
        auto& track = state_.loopers[state_.selectedLooper].tracks[trackIndex];
        track.inverted = !track.inverted;
        appendEvent("track invert toggled");
        break;
    }
    case CommandType::ToggleLooperInvert: {
        const auto looperIndex = clampIndex(command.index, kLoopers);
        auto& looper = state_.loopers[looperIndex];
        looper.inverted = !looper.inverted;
        appendEvent("looper invert toggled");
        break;
    }
    case CommandType::SetTrackVolume: {
        const auto trackIndex = clampIndex(command.index, kTracksPerLooper);
        state_.loopers[state_.selectedLooper].tracks[trackIndex].volume = clampLevel(command.value);
        appendEvent("track volume changed");
        break;
    }
    case CommandType::SetTrackPan: {
        const auto trackIndex = clampIndex(command.index, kTracksPerLooper);
        state_.loopers[state_.selectedLooper].tracks[trackIndex].pan = clampLevel(command.value);
        appendEvent("track pan changed");
        break;
    }
    case CommandType::ResetVolumePan:
        for (auto& bank : state_.loopers) {
            bank.volume = kNominalLoopVolume;
            bank.pan = 0.5F;
            for (auto& track : bank.tracks) {
                track.volume = kNominalLoopVolume;
                track.pan = 0.5F;
            }
        }
        appendEvent("looper and track levels reset");
        break;
    case CommandType::SetLooperPan: {
        const auto looperIndex = clampIndex(command.index, kLoopers);
        state_.loopers[looperIndex].pan = clampLevel(command.value);
        appendEvent("looper pan changed");
        break;
    }
    case CommandType::SetLooperVolume: {
        const auto looperIndex = clampIndex(command.index, kLoopers);
        state_.loopers[looperIndex].volume = clampLevel(command.value);
        appendEvent("looper volume changed");
        break;
    }
    case CommandType::ToggleTrackSelection: {
        const auto trackIndex = clampIndex(command.index, kTracksPerLooper);
        auto& track = state_.loopers[state_.selectedLooper].tracks[trackIndex];
        track.selected = !track.selected;
        appendEvent("track selection toggled");
        break;
    }
    case CommandType::StartTransport:
        state_.transport.playing = true;
        appendEvent("transport started");
        break;
    case CommandType::StopRecording:
        stopOtherRecordings(-1, -1);
        state_.resampleMode = ResampleMode::Off;
        appendEvent("recording stopped");
        break;
    case CommandType::StopTransport:
        state_.sampler.randomHeld = false;
        state_.sampler.randDown = false;
        state_.yaeltex.selectedClockDivision = -1;
        state_.yaeltex.repeaterSlot = -1;
        state_.transport.playing = false;
        appendEvent("transport stopped");
        break;
    case CommandType::AlignTransport:
        ++state_.transport.alignmentGeneration;
        appendEvent("transport downbeat aligned");
        break;
    case CommandType::RestartAllLoopers:
        state_.transport.playing = true;
        ++state_.transport.restartGeneration;
        appendEvent("all loopers restart queued");
        break;
    case CommandType::SelectRoutingSource:
        state_.routing.source = static_cast<RoutingSource>(clampIndex(command.index, 9));
        appendEvent("routing source: " + toString(state_.routing.source));
        break;
    case CommandType::SelectRoutingTarget:
        state_.routing.target = static_cast<RoutingTarget>(clampIndex(command.index, 4));
        appendEvent("routing target: " + toString(state_.routing.target));
        break;
    case CommandType::SelectCenterFxSlot:
        state_.centerFx.selectedSlot = clampIndex(command.index, kCenterFxSlots);
        appendEvent("center FX slot: " + std::to_string(state_.centerFx.selectedSlot + 1));
        break;
    case CommandType::SelectCenterFxBank:
        state_.centerFx.selectedBank = clampIndex(command.index, kCenterFxBanks);
        appendEvent("center FX bank: " + std::to_string(state_.centerFx.selectedBank + 1));
        break;
    case CommandType::SetCenterFxParameter: {
        const auto parameter = clampIndex(command.index, kCenterFxParameters);
        state_.centerFx.parameters[parameter] = clampLevel(command.value);
        appendEvent("center FX parameter " + std::to_string(parameter + 1) + ": " + std::to_string(state_.centerFx.parameters[parameter]));
        break;
    }
    case CommandType::SetCenterFxJoystick: {
        const auto joystick = clampIndex(command.index, kCenterFxJoysticks);
        state_.centerFx.joysticks[joystick] = clampLevel(command.value);
        appendEvent("center FX joystick " + std::to_string(joystick + 1) + ": " + std::to_string(state_.centerFx.joysticks[joystick]));
        break;
    }
    case CommandType::TriggerRemixerMacro:
        if (command.index == 6) {
            auto& sampler = state_.sampler;
            sampler.toggleMode = !sampler.toggleMode;
            break;
        }
        appendEvent("remixer macro: " + std::to_string(command.index + 1));
        break;
    case CommandType::ReleaseRandInScale:
        if (state_.sampler.randDown && !state_.sampler.toggleMode)
            state_.sampler.randomHeld = false;
        state_.sampler.randDown = false;
        break;
    case CommandType::TriggerRemixerMode: {
        auto& sampler = state_.sampler;
        auto& scale = sampler.scale;
        const auto mode = clampIndex(command.index, kRemixerModes);
        if (mode == kRandInScaleMode) {
            if (sampler.randDown)
                break;
            sampler.randDown = true;
            if (sampler.randomHeld) {
                // In Hold, take over a latched phrase without restarting it.
                if (sampler.toggleMode)
                    sampler.randomHeld = false;
                break;
            }
            ++sampler.randomGeneration;
            sampler.sequencePad = sampler.activePad;
            sampler.sequenceBank = sampler.activeBank;
            sampler.randomHeld = true;
            if (sampler.activePad >= 0)
                state_.transport.playing = true;
            break;
        }
        if (mode == 18) {
            sampler.sequence.size = 0;
            break;
        }
        if (mode == 5) {
            scale.major = !scale.major;
            break;
        }
        if (mode == 6 || mode == 10 || mode == 14) {
            scale.major = false;
            scale.minor = mode == 6 ? MinorScale::Natural : mode == 10 ? MinorScale::Harmonic : MinorScale::Melodic;
            break;
        }
        if (const auto step = PadScale::degree(mode); step >= 0) {
            auto& seq = sampler.sequence;
            if (seq.size < seq.steps.size())
                seq.steps[seq.size++] = step;
            const auto sound = sampler.randomHeld ? sampler.sequencePad : sampler.activePad;
            if (sound >= 0) {
                auto& pad = sampler.slots[sound];
                pad.triggerBank = sampler.randomHeld ? sampler.sequenceBank : sampler.activeBank;
                pad.semitones = scale.offset(step);
                pad.playing = true;
                ++pad.triggerCount;
            }
            break;
        }
        state_.yaeltex.selectedRemixerMode = clampIndex(command.index, kRemixerModes);
        appendEvent("remixer mode: " + std::to_string(state_.yaeltex.selectedRemixerMode + 1));
        break;
    }
    case CommandType::TriggerAnimationSlot:
        state_.yaeltex.selectedAnimationSlot = clampIndex(command.index, kAnimationSlots);
        appendEvent("animation slot: " + std::to_string(state_.yaeltex.selectedAnimationSlot + 1));
        break;
    case CommandType::TriggerPresetSlot:
        // L1 is the key. Its sidechain controls must not edit any destination.
        if (state_.selectedLooper == 0 && (command.index == 0 || command.index == 1))
            break;
        if (command.index == 0) {
            auto& enabled = state_.sidechain.enabled[state_.selectedLooper];
            enabled = !enabled;
            appendEvent("looper sidechain: " + std::to_string(enabled));
            break;
        }
        if (command.index == 1) {
            state_.sidechain.monitorPads = !state_.sidechain.monitorPads;
            appendEvent("pad sidechain monitor: " + std::to_string(state_.sidechain.monitorPads));
            break;
        }
        state_.yaeltex.selectedPresetSlot = clampIndex(command.index, kPresetSlots);
        {
            auto& sampler = state_.sampler;
            sampler.bank = state_.yaeltex.selectedPresetSlot - 2;
            for (int i = 0; i < kSamplerSlots; ++i)
                sampler.slots[i].loaded = sampler.bank < SamplerState::factoryBanks && !sampler.cleared[sampler.bank][i];
        }
        appendEvent("preset slot: " + std::to_string(state_.yaeltex.selectedPresetSlot + 1));
        break;
    case CommandType::SetSidechainParameter: {
        if (state_.selectedLooper == 0)
            break;
        const auto parameter = clampIndex(command.index, kSidechainParameters);
        const auto track = parameter % kTracksPerLooper;
        const auto level = clampLevel(command.value);
        if (parameter < kTracksPerLooper) {
            state_.sidechain.depth[state_.selectedLooper][track] = level;
        } else if (parameter < 2 * kTracksPerLooper) {
            state_.sidechain.decay[track] = level;
        } else {
            state_.sidechain.tension[track] = level;
        }
        appendEvent("sidechain parameter " + std::to_string(parameter + 1) + ": " + std::to_string(level));
        break;
    }
    case CommandType::SetTopFxParameter: {
        const auto parameter = clampIndex(command.index, kTopFxParameters);
        state_.yaeltex.topFxParameters[parameter] = clampLevel(command.value);
        appendEvent("top FX parameter " + std::to_string(parameter + 1) + ": " + std::to_string(state_.yaeltex.topFxParameters[parameter]));
        break;
    }
    case CommandType::SetMasterParameter: {
        const auto parameter = clampIndex(command.index, kMasterParameters);
        state_.master.parameters[parameter] = clampLevel(command.value);
        appendEvent("master parameter " + std::to_string(parameter + 1) + ": " + std::to_string(state_.master.parameters[parameter]));
        break;
    }
    case CommandType::TriggerSamplerSlot: {
        const auto slot = clampIndex(command.index, kSamplerSlots);
        if (!state_.sampler.slots[slot].loaded)
            break;
        if (state_.yaeltex.selectedClockDivision >= 0 && state_.yaeltex.repeaterSlot < 0) {
            state_.yaeltex.repeaterSlot = slot;
            state_.yaeltex.repeaterBank = state_.sampler.bank;
            // A new copy starts at unity, independent of the previous take's Vol/Drop.
            state_.yaeltex.topFxParameters[0] = 1.0F;
            ++state_.yaeltex.repeatAnchorGeneration;
            state_.transport.playing = true;
        }
        state_.sampler.activePad = slot;
        if (state_.sampler.randomHeld && state_.sampler.sequencePad < 0) {
            state_.sampler.sequencePad = slot;
            state_.sampler.sequenceBank = state_.sampler.bank;
            state_.transport.playing = true;
        }
        state_.sampler.activeBank = state_.sampler.bank;
        state_.sampler.slots[slot].semitones = 0;
        state_.sampler.slots[slot].triggerBank = state_.sampler.bank;
        ++state_.sampler.slots[slot].triggerCount;
        state_.sampler.slots[slot].playing = true;
        appendEvent("sampler slot triggered: " + std::to_string(slot + 1));
        break;
    }
    case CommandType::ClearSamplerSlot: {
        const auto slot = clampIndex(command.index, kSamplerSlots);
        if (state_.sampler.activePad == slot && state_.sampler.activeBank == state_.sampler.bank)
            state_.sampler.activePad = -1;
        state_.sampler.slots[slot].loaded = false;
        state_.sampler.cleared[state_.sampler.bank][slot] = true;
        if (state_.sampler.slots[slot].triggerBank == state_.sampler.bank)
            state_.sampler.slots[slot].playing = false;
        appendEvent("sampler slot cleared: " + std::to_string(slot + 1));
        break;
    }
    case CommandType::StartResampleSelectedLooper:
    case CommandType::StartResampleAllLoopers: {
        const auto mode = command.type == CommandType::StartResampleSelectedLooper
            ? ResampleMode::SelectedLooper : ResampleMode::AllLoopers;
        const bool disarm = state_.resampleMode == mode;
        stopOtherRecordings(-1, -1);
        state_.overdubEnabled = false;
        state_.resampleMode = disarm ? ResampleMode::Off : mode;
        appendEvent("resample mode: " + toString(state_.resampleMode));
        break;
    }
    case CommandType::ToggleOverdub:
        if (state_.resampleMode != ResampleMode::Off) {
            handle(ControllerCommand{command.controller, CommandType::StopResampling});
        } else {
            state_.overdubEnabled = !state_.overdubEnabled;
            appendEvent(state_.overdubEnabled ? "overdub" : "replace");
        }
        break;
    case CommandType::StopResampling:
        if (state_.resampleMode != ResampleMode::Off)
            stopOtherRecordings(-1, -1);
        state_.resampleMode = ResampleMode::Off;
        appendEvent("resample mode off");
        break;
    case CommandType::ResetLooper:
        // Discard the destination without committing the bounce's mixer changes.
        state_.resampleMode = ResampleMode::Off;
        for (auto& bank : state_.loopers)
            for (auto& source : bank.tracks)
                source.resampleSource = false;
        resetLooper(state_.selectedLooper);
        appendEvent("selected looper reset");
        break;
    case CommandType::ResetAll:
        resetAll();
        appendEvent("all state reset");
        break;
    }
}

std::string LiveLoopingEngine::renderTextSnapshot() const
{
    std::ostringstream out;
    out << "LiveLooping state\n";
    out << "Mic   page=" << state_.mic.selectedPage + 1 << " preset=" << state_.mic.selectedPreset + 1
        << " vol=" << state_.mic.volume << " fx=" << state_.mic.fxLevel << " hold=" << (state_.mic.fxHold ? "yes" : "no") << "\n";
    out << "Synth page=" << state_.synth.selectedPage + 1 << " preset=" << state_.synth.selectedPreset + 1
        << " vol=" << state_.synth.volume << " fx=" << state_.synth.fxLevel << " hold=" << (state_.synth.fxHold ? "yes" : "no") << "\n";
    out << "Selected looper=" << state_.selectedLooper + 1
        << " sampleLengthBars=" << state_.selectedSampleLengthBars
        << " resample=" << toString(state_.resampleMode) << "\n";
    out << "Transport playing=" << (state_.transport.playing ? "yes" : "no")
        << " restartGeneration=" << state_.transport.restartGeneration
        << " bpm=" << state_.transport.bpm << "\n";
    out << "Routing source=" << toString(state_.routing.source)
        << " target=" << toString(state_.routing.target)
        << " centerFx=slot " << state_.centerFx.selectedSlot + 1
        << "/bank " << state_.centerFx.selectedBank + 1 << "\n";
    out << "Yaeltex clock=" << state_.yaeltex.selectedClockDivision + 1
        << " remixerMode=" << state_.yaeltex.selectedRemixerMode + 1
        << " animation=" << state_.yaeltex.selectedAnimationSlot + 1
        << " preset=" << state_.yaeltex.selectedPresetSlot + 1 << "\n";

    for (int looper = 0; looper < kLoopers; ++looper) {
        out << "L" << looper + 1 << " vol=" << state_.loopers[looper].volume;
        if (state_.loopers[looper].isMuted()) {
            out << " muted";
        }
        if (state_.loopers[looper].inverted) {
            out << " inverted";
        }
        out << ": ";
        for (int track = 0; track < kTracksPerLooper; ++track) {
            const auto& trackState = state_.loopers[looper].tracks[track];
            out << "T" << track + 1 << "=" << toString(trackState.state)
                << "/" << trackState.sampleLengthBars << "bar";
            if (trackState.isMuted()) {
                out << "m";
            }
            if (trackState.inverted) {
                out << "i";
            }
            if (trackState.selected) {
                out << "*";
            }
            out << " ";
        }
        out << "\n";
    }

    out << "Recent events:\n";
    for (const auto& event : state_.eventLog) {
        out << "  - " << event << "\n";
    }
    return out.str();
}

InputControllerState& LiveLoopingEngine::inputState(InputTarget target)
{
    return target == InputTarget::Mic ? state_.mic : state_.synth;
}

void LiveLoopingEngine::appendEvent(std::string event)
{
    state_.eventLog.push_back(std::move(event));
    if (state_.eventLog.size() > 10) {
        state_.eventLog.erase(state_.eventLog.begin());
    }
}

void LiveLoopingEngine::resetAll()
{
    const auto scale = state_.sampler.scale;
    state_ = EngineState{};
    state_.sampler.scale = scale;
    state_.mic.fxParameters.fill(0.0F);
    state_.synth.fxParameters.fill(0.0F);
    for (int looper = 0; looper < kLoopers; ++looper) {
        resetLooper(looper);
    }
}

void LiveLoopingEngine::resetLooper(int looperIndex)
{
    auto& looper = state_.loopers[clampIndex(looperIndex, kLoopers)];
    looper = LooperState{};
    for (auto& track : looper.tracks) {
        track.sampleLengthBars = state_.selectedSampleLengthBars;
    }
}

int LiveLoopingEngine::recordingTarget(int requested) const noexcept
{
    if (requested < -1 || requested >= kTracksPerLooper)
        return -1;
    const auto& tracks = state_.loopers[state_.selectedLooper].tracks;
    if (state_.resampleMode == ResampleMode::Off)
        return requested == -1 ? 0 : requested;
    int freeTrack = -1;
    for (int i = 0; i < kTracksPerLooper; ++i) {
        if (tracks[i].state == TrackState::Resampling)
            return requested < 0 || requested == i ? i : -1;
        if (tracks[i].state == TrackState::Empty && freeTrack < 0)
            freeTrack = i;
    }
    const auto target = requested < 0 ? freeTrack : requested;
    if (target < 0 || tracks[target].state != TrackState::Empty)
        return -1;
    const bool selectedOnly = state_.resampleMode == ResampleMode::SelectedLooper
        && std::any_of(tracks.begin(), tracks.end(), [](const auto& t) { return t.selected; });
    for (int l = 0; l < kLoopers; ++l) {
        if (state_.resampleMode == ResampleMode::SelectedLooper && l != state_.selectedLooper)
            continue;
        const auto& bank = state_.loopers[l];
        if (bank.isMuted())
            continue;
        for (const auto& source : bank.tracks)
            if (source.state == TrackState::Playing && (!selectedOnly || source.selected)
                && !source.isMuted())
                return target;
    }
    return -1;
}

void LiveLoopingEngine::finishResample(int looperIndex, int trackIndex)
{
    const bool all = state_.resampleMode == ResampleMode::AllLoopers;
    for (int l = 0; l < kLoopers; ++l) {
        auto& bank = state_.loopers[l];
        if (all && l != looperIndex)
            bank.volume = 0.0F;
        for (auto& source : bank.tracks) {
            if (source.resampleSource && l == looperIndex)
                source.volume = 0.0F;
            source.resampleSource = false;
            if (all || l == looperIndex)
                source.selected = false;
        }
    }
    auto& bank = state_.loopers[looperIndex];
    if (all) {
        bank.volume = kNominalLoopVolume;
        bank.pan = 0.5F;
        bank.inverted = false;
    }
    auto& target = bank.tracks[trackIndex];
    target.volume = kNominalLoopVolume;
    target.pan = 0.5F;
    target.inverted = false;
    state_.resampleMode = ResampleMode::Off;
}

void LiveLoopingEngine::stopOtherRecordings(int looperIndex, int trackIndex)
{
    for (int looper = 0; looper < kLoopers; ++looper) {
        for (int track = 0; track < kTracksPerLooper; ++track) {
            if (looper == looperIndex && track == trackIndex) {
                continue;
            }
            auto& candidate = state_.loopers[looper].tracks[track];
            if (candidate.state == TrackState::Recording || candidate.state == TrackState::Resampling) {
                if (candidate.state == TrackState::Resampling)
                    finishResample(looper, track);
                candidate.state = TrackState::Playing;
            }
        }
    }
}

void LiveLoopingEngine::completeTrackRecording(int looperIndex, int trackIndex)
{
    const auto safeLooper = clampIndex(looperIndex, kLoopers);
    const auto safeTrack = clampIndex(trackIndex, kTracksPerLooper);
    auto& track = state_.loopers[safeLooper].tracks[safeTrack];
    if (track.state != TrackState::Recording && track.state != TrackState::Resampling) {
        return;
    }

    if (track.state == TrackState::Resampling)
        finishResample(safeLooper, safeTrack);
    track.state = TrackState::Playing;
    state_.resampleMode = ResampleMode::Off;
    appendEvent("track completed: L" + std::to_string(safeLooper + 1) + " T" + std::to_string(safeTrack + 1));
}

std::string toString(ControllerId controller)
{
    switch (controller) {
    case ControllerId::MicKaossPad:
        return "mic-kaoss";
    case ControllerId::SynthKaossPad:
        return "synth-kaoss";
    case ControllerId::Yaeltex:
        return "yaeltex";
    case ControllerId::PseudoGui:
        return "pseudo-gui";
    }
    return "unknown";
}

std::string toString(InputTarget target)
{
    return target == InputTarget::Mic ? "mic" : "synth";
}

std::string toString(TrackState state)
{
    switch (state) {
    case TrackState::Empty:
        return "empty";
    case TrackState::Recording:
        return "recording";
    case TrackState::Playing:
        return "playing";
    case TrackState::Resampling:
        return "resampling";
    }
    return "unknown";
}

std::string toString(ResampleMode mode)
{
    switch (mode) {
    case ResampleMode::Off:
        return "off";
    case ResampleMode::SelectedLooper:
        return "selected-looper";
    case ResampleMode::AllLoopers:
        return "all-loopers";
    }
    return "unknown";
}

std::string toString(RoutingSource source)
{
    switch (source) {
    case RoutingSource::Mic:
        return "mic";
    case RoutingSource::Synth:
        return "synth";
    case RoutingSource::SelectedLooper:
        return "selected-looper";
    case RoutingSource::Looper1:
        return "looper-1";
    case RoutingSource::Looper2:
        return "looper-2";
    case RoutingSource::Looper3:
        return "looper-3";
    case RoutingSource::Looper4:
        return "looper-4";
    case RoutingSource::AllLoopers:
        return "all-loopers";
    case RoutingSource::RecordingBus:
        return "recording-bus";
    }
    return "unknown";
}

std::string toString(RoutingTarget target)
{
    switch (target) {
    case RoutingTarget::SelectedTrack:
        return "selected-track";
    case RoutingTarget::SelectedLooper:
        return "selected-looper";
    case RoutingTarget::Sampler:
        return "sampler";
    case RoutingTarget::Master:
        return "master";
    }
    return "unknown";
}

} // namespace loop_rigger::core
