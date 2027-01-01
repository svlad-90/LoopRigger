#pragma once

#include <array>
#include <string>
#include <vector>

namespace loop_rigger::core {

constexpr int kInputPresetPages = 4;
constexpr int kInputPresetsPerPage = 8;
constexpr int kInputFxParameters = 8;
constexpr int kLoopers = 4;
constexpr int kTracksPerLooper = 4;
constexpr int kCenterFxSlots = 10;
constexpr int kCenterFxBanks = 5;
constexpr int kCenterFxParameters = 4;
constexpr int kCenterFxJoysticks = 2;
constexpr int kSamplerSlots = 8;
constexpr int kMasterParameters = 8;
constexpr int kClockDivisions = 8;
constexpr double kBeatsPerBar = 4.0;
constexpr float kNominalLoopVolume = 1.0F;
constexpr double recordingBarsForGrid(int index) noexcept
{
    return index >= 0 && index < 6 ? 0.5 / (1 << index) / kBeatsPerBar : 0.0;
}
constexpr int kTopFxParameters = 4;
constexpr int kRemixerModes = 24;
constexpr int kAnimationSlots = 8;
constexpr int kPresetSlots = 8;
constexpr int kSidechainParameters = 3 * kTracksPerLooper;
constexpr float kMinTempoBpm = 80.0F;
constexpr float kMaxTempoBpm = 180.0F;
constexpr float kDefaultTempoBpm = 124.0F;

inline constexpr float tempoPosition(float bpm) noexcept
{
    return (bpm - kMinTempoBpm) / (kMaxTempoBpm - kMinTempoBpm);
}

enum class TrackState {
    Empty,
    Recording,
    Playing,
    Resampling
};

enum class ResampleMode {
    Off,
    SelectedLooper,
    AllLoopers
};

enum class RoutingSource {
    Mic,
    Synth,
    SelectedLooper,
    Looper1,
    Looper2,
    Looper3,
    Looper4,
    AllLoopers,
    RecordingBus
};

enum class RoutingTarget {
    SelectedTrack,
    SelectedLooper,
    Sampler,
    Master
};

struct InputControllerState {
    int selectedPage = 0;
    int selectedPreset = 0;
    float volume = 0.8F;
    float fxLevel = 0.8F;
    bool fxHold = false;
    std::array<float, kInputFxParameters> fxParameters{};
};

struct TrackStateData {
    bool gateHeld = false;
    bool heldMute = false;
    bool isMuted() const noexcept { return volume == 0.0F; }
    TrackState state = TrackState::Empty;
    bool overdub = false;
    double sampleLengthBars = 1;
    float volume = kNominalLoopVolume;
    float pan = 0.5F;
    bool inverted = false;
    bool selected = false;
    bool resampleSource = false;
};

struct SidechainSettings {
    using Levels = std::array<float, kTracksPerLooper>;
    std::array<Levels, kLoopers> depth{};
    std::array<bool, kLoopers> enabled{};
    bool monitorPads = false;
    Levels decay{};
    Levels tension{};

    SidechainSettings() noexcept
    {
        enabled.fill(true);
        enabled[0] = false;
        for (int l = 1; l < kLoopers; ++l)
            depth[l].fill(.1F);
        decay.fill(.6F);
        tension.fill(.8F);
    }
};

struct LooperState {
    bool gateHeld = false;
    bool heldMute = false;
    bool isMuted() const noexcept { return volume == 0.0F; }
    float volume = kNominalLoopVolume;
    float pan = 0.5F;
    bool inverted = false;
    std::array<TrackStateData, kTracksPerLooper> tracks{};
};

struct TransportState {
    bool playing = false;
    int restartGeneration = 0;
    unsigned alignmentGeneration = 0;
    float bpm = kDefaultTempoBpm;
};

struct RoutingState {
    RoutingSource source = RoutingSource::SelectedLooper;
    RoutingTarget target = RoutingTarget::SelectedTrack;
};

struct CenterFxState {
    int selectedSlot = 0;
    int selectedBank = 0;
    std::array<float, kCenterFxParameters> parameters{};
    std::array<float, kCenterFxJoysticks> joysticks{};
};

struct SamplerSlotState {
    int semitones = 0;
    int triggerBank = 0;
    unsigned triggerCount = 0;
    bool loaded = true;
    bool playing = false;
};

enum class MinorScale { Harmonic, Melodic, Natural };

struct PadScale {
    bool major = false;
    MinorScale minor = MinorScale::Natural;

    static int degree(int mode) noexcept
    {
        // The two columns on the controller are I-IV and V-VIII.
        if (mode < 8 || mode > 21 || mode % 4 > 1)
            return -1;
        return (mode - 8) / 4 + 4 * (mode % 4);
    }

    int offset(int step) const noexcept
    {
        constexpr int natural[] = {0, 2, 3, 5, 7, 8, 10, 12};
        const bool raiseThird = major && step == 2;
        const bool raiseSixth = (major || minor == MinorScale::Melodic) && step == 5;
        const bool raiseSeventh = (major || minor != MinorScale::Natural) && step == 6;
        return natural[step] + (raiseThird || raiseSixth || raiseSeventh ? 1 : 0);
    }
};

constexpr int kRandInScaleMode = 22;

struct ScaleSequence {
    std::array<int, 64> steps{};
    unsigned size = 0;
};

struct SamplerState {
    ScaleSequence sequence;
    double arpBeats = 0.25;
    bool randomHeld = false;
    bool toggleMode = false;
    bool randDown = false;
    int sequencePad = -1;
    int sequenceBank = 0;
    unsigned randomGeneration = 0;
    PadScale scale;
    int activePad = -1;
    int activeBank = 0;
    static constexpr int factoryBanks = 3;
    int bank = 0;
    std::array<std::array<bool, kSamplerSlots>, kPresetSlots - 2> cleared{};
    std::array<SamplerSlotState, kSamplerSlots> slots{};
};

constexpr int kSamplerPitch = 1;
constexpr int kSamplerPitchMix = 3;
constexpr int kSamplerVolume = 4;
constexpr int kSamplerDistortion = 5;
constexpr int kSamplerPan = 6;
constexpr int kSamplerDistortionMix = 7;
struct MasterState {
    std::array<float, kMasterParameters> parameters{0, 0.5F, 0, 1.0F, 1.0F, 0, 0.5F, 0};
};

struct YaeltexSurfaceState {
    bool extraMute = false;
    int selectedClockDivision = -1;
    int repeaterSlot = -1;
    int repeaterBank = 0;
    unsigned repeatAnchorGeneration = 0;
    std::array<float, kTopFxParameters> topFxParameters{1.0F};
    int selectedRemixerMode = 0;
    int selectedAnimationSlot = 0;
    int selectedPresetSlot = 2;
};

struct EngineState {
    InputControllerState mic;
    InputControllerState synth;
    SidechainSettings sidechain;
    std::array<LooperState, kLoopers> loopers{};
    TransportState transport;
    RoutingState routing;
    CenterFxState centerFx;
    SamplerState sampler;
    MasterState master;
    YaeltexSurfaceState yaeltex;
    int selectedLooper = 0;
    double selectedSampleLengthBars = 1.0 / kBeatsPerBar;
    ResampleMode resampleMode = ResampleMode::Off;
    bool overdubEnabled = false;
    std::vector<std::string> eventLog;
};

} // namespace loop_rigger::core
