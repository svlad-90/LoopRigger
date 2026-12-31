#pragma once

#include <cstdint>

namespace loop_rigger::core {

enum class ControllerId {
    MicKaossPad,
    SynthKaossPad,
    Yaeltex,
    PseudoGui
};

enum class InputTarget {
    Mic,
    Synth
};

enum class CommandType {
    SelectInputPresetPage,
    SelectInputPreset,
    SetInputVolume,
    SetInputFxLevel,
    ToggleInputFxHold,
    SetInputFxParameter,
    SelectClockDivision,
    ReleaseRepeater,
    DropRepeater,
    SelectFractionalLength,
    SetTempo,
    SelectLooper,
    SelectSampleLength,
    ToggleTrackRecording,
    ClearTrack,
    ToggleTrackMute,
    ToggleExtraMute,
    ReleaseTrackMute,
    ReleaseLooperMute,
    ReleaseHeldMutes,
    ToggleLooperMute,
    ToggleTrackInvert,
    PressTrackGate,
    ReleaseTrackGate,
    PressLooperGate,
    ReleaseLooperGate,
    ReleaseAllGates,
    ToggleLooperInvert,
    SetTrackVolume,
    SetTrackPan,
    SetLooperVolume,
    SetLooperPan,
    ResetVolumePan,
    ToggleTrackSelection,
    StartTransport,
    StopTransport,
    StopRecording,
    RestartAllLoopers,
    AlignTransport,
    SelectRoutingSource,
    SelectRoutingTarget,
    SelectCenterFxSlot,
    SelectCenterFxBank,
    SetCenterFxParameter,
    SetCenterFxJoystick,
    TriggerRemixerMacro,
    TriggerRemixerMode,
    ReleaseRandInScale,
    TriggerAnimationSlot,
    TriggerPresetSlot,
    SetSidechainParameter,
    SetTopFxParameter,
    SetMasterParameter,
    TriggerSamplerSlot,
    ClearSamplerSlot,
    StartResampleSelectedLooper,
    StartResampleAllLoopers,
    StopResampling,
    ToggleOverdub,
    ResetLooper,
    ResetAll
};

struct ControllerCommand {
    ControllerId controller = ControllerId::PseudoGui;
    CommandType type = CommandType::ResetAll;
    InputTarget inputTarget = InputTarget::Mic;
    int index = 0;
    int secondaryIndex = 0;
    float value = 0.0F;
};

} // namespace loop_rigger::core
