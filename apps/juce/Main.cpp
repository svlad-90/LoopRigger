#if defined(_WIN32) && ! defined(NOMINMAX)
#define NOMINMAX 1
#endif

#include "loop_rigger/control/ControlMapping.h"
#include "loop_rigger/control/ClearLooperGesture.h"
#include "loop_rigger/audio/HostGraphProcessor.h"
#include "loop_rigger/audio/HostGraphRuntime.h"
#include "loop_rigger/audio/HostGraphSpec.h"
#include "loop_rigger/audio/LoopTapeEngine.h"
#include "loop_rigger/audio/LooperSidechain.h"
#include "loop_rigger/audio/BarPosition.h"
#include "loop_rigger/audio/RealtimeStateQueue.h"
#include "loop_rigger/audio/RealtimeTelemetryQueue.h"
#include "loop_rigger/audio/RollingInputBuffer.h"
#include "loop_rigger/core/LiveLoopingEngine.h"
#include "loop_rigger/midi_io/MidiDeviceBridge.h"
#include "loop_rigger/midi_io/MidiFeedbackDiff.h"

#if LIVELOOPING_HAS_PROFILE_IO
#include "loop_rigger/profile_io/ProfileLoader.h"
#include "loop_rigger/profile_io/SurfaceLayoutGeometry.h"
#endif

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_extra/juce_gui_extra.h>

#if JUCE_WINDOWS
#include <windows.h>
#endif

#include "loop_rigger/audio/DrumPads.h"
#include "loop_rigger/audio/Repeater.h"
#include "loop_rigger/audio/RandomScaleArp.h"
#include "loop_rigger/audio/SamplerDistortion.h"
#include <algorithm>
#include <deque>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <utility>
#include <vector>

using loop_rigger::control::ControllerProfile;
using loop_rigger::control::ControllerWidget;
using loop_rigger::core::LiveLoopingEngine;
using loop_rigger::control::MidiMapper;
using loop_rigger::control::MidiEvent;
using loop_rigger::control::WidgetEvent;
using loop_rigger::control::WidgetEventType;
using loop_rigger::control::WidgetType;
using loop_rigger::control::makeMicKaossPadProfile;
using loop_rigger::control::makeSynthKaossPadProfile;
using loop_rigger::control::makeYaeltexLiveLoopingProfile;
#if LIVELOOPING_HAS_PROFILE_IO
using loop_rigger::profile_io::ControlSurfaceLayout;
using loop_rigger::profile_io::SurfaceBounds;
using loop_rigger::profile_io::SurfaceElement;
using loop_rigger::profile_io::SurfaceElementShape;
using loop_rigger::profile_io::SurfaceElementRole;
using loop_rigger::profile_io::loadControllerProfileFromFile;
using loop_rigger::profile_io::loadControlSurfaceLayoutFromFile;
using loop_rigger::profile_io::visualSurfaceBounds;
#endif

namespace {

constexpr int kGroupHeaderHeight = 22;
constexpr int kProductWindowWidth = 1420;
constexpr int kProductWindowHeight = 860;
constexpr int kPseudoDevicesPreferredWidth = 1520;
constexpr int kPseudoDevicesPreferredHeight = 900;
constexpr int kPseudoDevicesMinimumWidth = 560;
constexpr int kPseudoDevicesMinimumHeight = 360;
#if LIVELOOPING_HAS_PROFILE_IO
constexpr float kEditSnapStep = 4.0F;
#endif
constexpr double kPi = 3.14159265358979323846;

juce::String displayGroupName(juce::String group)
{
    return group.replaceCharacter('_', ' ');
}

#if LIVELOOPING_HAS_PROFILE_IO
ControllerProfile loadProfileOrFallback(const char* fileName, ControllerProfile fallback)
{
    try {
        return loadControllerProfileFromFile(std::string(LIVELOOPING_PROFILE_DIR) + "/" + fileName);
    } catch (const std::exception&) {
        return fallback;
    }
}

std::optional<ControlSurfaceLayout> loadOptionalLayout(const char* fileName)
{
    try {
        return loadControlSurfaceLayoutFromFile(std::string(LIVELOOPING_LAYOUT_DIR) + "/" + fileName);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}
#endif

class ProfileSurfaceComponent final : public juce::Component,
                                      private juce::Timer,
                                      private juce::KeyListener {
public:
    ProfileSurfaceComponent(
        LiveLoopingEngine& engine,
        ControllerProfile profile,
        std::function<bool(const loop_rigger::core::ControllerCommand&)> beforeCommand = {},
        std::function<void()> afterCommand = {},
        const loop_rigger::audio::RealtimeTelemetry* telemetry = nullptr
#if LIVELOOPING_HAS_PROFILE_IO
        ,
        std::optional<ControlSurfaceLayout> layout = std::nullopt,
        std::string layoutPath = {},
        bool showEditToolbar = true
#endif
        )
        : engine_(engine),
          mapper_(std::move(profile)),
          beforeCommand_(std::move(beforeCommand)),
          afterCommand_(std::move(afterCommand)),
          telemetry_(telemetry),
          kind_(mapper_.profile().id.find("yaeltex") != std::string::npos ? SurfaceKind::Yaeltex : SurfaceKind::Kaoss)
#if LIVELOOPING_HAS_PROFILE_IO
          ,
          layout_(std::move(layout)),
          layoutPath_(std::move(layoutPath)),
          showEditToolbar_(showEditToolbar)
#endif
    {
        setWantsKeyboardFocus(true);
        setOpaque(true);
        for (const auto& widget : mapper_.profile().widgets) {
            addWidget(widget);
        }
        rebuildControlIndex();
#if LIVELOOPING_HAS_PROFILE_IO
        if (layout_.has_value()) {
            profileLayoutGui_ = showEditToolbar_ && std::getenv("LIVELOOPING_PROFILE_GUI") != nullptr;
            if (showEditToolbar_) {
                setupEditToolbar();
            }
            startTimerHz(24);
        }
#endif
    }

    int getPreferredWidth() const
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (layout_.has_value() && layout_->baseWidth > 0) {
            return layout_->baseWidth;
        }
#endif
        return kind_ == SurfaceKind::Yaeltex ? kPseudoDevicesPreferredWidth : 1100;
    }

    int getPreferredHeight() const
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (layout_.has_value() && layout_->baseHeight > 0) {
            return layout_->baseHeight;
        }
#endif
        return kind_ == SurfaceKind::Yaeltex ? kPseudoDevicesPreferredHeight : 760;
    }

#if LIVELOOPING_HAS_PROFILE_IO
    struct RuntimeProfile {
        int paintSamples = 0;
        double paintTotalMs = 0.0;
        double paintMaxMs = 0.0;
        int hitTestSamples = 0;
        double hitTestTotalMs = 0.0;
        double hitTestMaxMs = 0.0;
        int hitTestScannedTotal = 0;
        int widgetRepaints = 0;
        int fullRepaints = 0;
        std::int64_t repaintAreaPixels = 0;
    };

    void resetRuntimeProfile()
    {
        layoutPaintSamples_ = 0;
        layoutPaintTotalMs_ = 0.0;
        layoutPaintMaxMs_ = 0.0;
        layoutHitTestSamples_ = 0;
        layoutHitTestTotalMs_ = 0.0;
        layoutHitTestMaxMs_ = 0.0;
        layoutHitTestScannedTotal_ = 0;
        widgetRepaints_ = 0;
        fullRepaints_ = 0;
        repaintAreaPixels_ = 0;
        nextProfilePaintClip_ = {};
    }

    RuntimeProfile runtimeProfile() const
    {
        return {
            layoutPaintSamples_,
            layoutPaintTotalMs_,
            layoutPaintMaxMs_,
            layoutHitTestSamples_,
            layoutHitTestTotalMs_,
            layoutHitTestMaxMs_,
            layoutHitTestScannedTotal_,
            widgetRepaints_,
            fullRepaints_,
            repaintAreaPixels_,
        };
    }

    bool profileClickWidget(const std::string& widgetId, float value = 1.0F)
    {
        auto* control = findControl(widgetId);
        if (control == nullptr) {
            return false;
        }

        if (const auto* widget = findLayoutWidget(widgetId)) {
            const auto bounds = scaledBounds(widget->bounds);
            const auto center = bounds.getCentre().toFloat();
            if (findLayoutControlAt(center) == nullptr) {
                return false;
            }
        }

        if (control->type == WidgetType::Button) {
            control->buttonLatched = !control->buttonLatched;
            dispatch({widgetId, WidgetEventType::Press, control->buttonLatched ? 1.0F : 0.0F});
        } else {
            control->value = juce::jlimit(0.0F, 1.0F, value);
            dispatch({widgetId, WidgetEventType::Change, control->value});
        }
        repaintWidget(widgetId);
        return true;
    }

    void profilePaintOffscreen()
    {
        juce::Image image(juce::Image::ARGB, juce::jmax(1, getWidth()), juce::jmax(1, getHeight()), true);
        juce::Graphics graphics(image);
        if (!nextProfilePaintClip_.isEmpty()) {
            graphics.reduceClipRegion(nextProfilePaintClip_);
        }
        paint(graphics);
        nextProfilePaintClip_ = {};
    }
#endif

    void paint(juce::Graphics& graphics) override
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (layout_.has_value()) {
            paintLayoutSurface(graphics);
            return;
        }
#endif
        if (kind_ == SurfaceKind::Yaeltex) {
            paintYaeltex(graphics);
        } else {
            paintKaoss(graphics);
        }
    }

    void resized() override
    {
        layoutByGroup(kind_ == SurfaceKind::Yaeltex ? 14 : 12, kind_ == SurfaceKind::Yaeltex ? 10 : 8);
#if LIVELOOPING_HAS_PROFILE_IO
        invalidateLayoutCaches();
        layoutEditToolbar();
#endif
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        return handleKeyPress(key);
    }

    bool keyPressed(const juce::KeyPress& key, juce::Component*) override
    {
        return handleKeyPress(key);
    }

    bool handleKeyPress(const juce::KeyPress& key)
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (!layout_.has_value()) {
            return false;
        }

        if (key.getTextCharacter() == 'e' || key.getTextCharacter() == 'E') {
            setEditMode(!editMode_);
            return true;
        }
        const auto character = key.getTextCharacter();
        const auto keyCode = key.getKeyCode();
        const auto wantsUndo = (character == 'z' || character == 'Z' || character == 26 || keyCode == 'z' || keyCode == 'Z')
            && (key.getModifiers().isCtrlDown() || key.getModifiers().isCommandDown());
        if (editMode_ && wantsUndo) {
            undoLastEdit();
            return true;
        }
        if (editMode_ && selectedElement_ >= 0) {
            const auto amount = key.getModifiers().isShiftDown() ? 10.0F : 1.0F;
            const auto resize = key.getModifiers().isAltDown();
            if (keyCode == juce::KeyPress::leftKey) {
                nudgeSelected(-amount, 0.0F, resize);
                return true;
            }
            if (keyCode == juce::KeyPress::rightKey) {
                nudgeSelected(amount, 0.0F, resize);
                return true;
            }
            if (keyCode == juce::KeyPress::upKey) {
                nudgeSelected(0.0F, -amount, resize);
                return true;
            }
            if (keyCode == juce::KeyPress::downKey) {
                nudgeSelected(0.0F, amount, resize);
                return true;
            }
        }
        if (editMode_ && (key.getTextCharacter() == 's' || key.getTextCharacter() == 'S')) {
            saveLayout();
            return true;
        }
        if (editMode_ && key.getKeyCode() == juce::KeyPress::deleteKey) {
            selectedElement_ = -1;
            repaint();
            return true;
        }
#else
        juce::ignoreUnused(key);
#endif
        return false;
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (!editMode_ || !layout_.has_value()) {
            handleLayoutMouseDown(event);
            return;
        }

        grabKeyboardFocus();
        selectedElement_ = findElementAt(event.position);
        editDragMode_ = EditDragMode::None;
        if (selectedElement_ >= 0) {
            pushUndoSnapshot();
            const auto bounds = scaledBounds(layout_->elements[static_cast<size_t>(selectedElement_)].bounds);
            editDragMode_ = resizeHandle(bounds).contains(event.position.roundToInt()) ? EditDragMode::Resize : EditDragMode::Move;
            editStartMouse_ = event.position;
            editStartBounds_ = layout_->elements[static_cast<size_t>(selectedElement_)].bounds;
        }
        updateEditToolbar();
        repaint();
#else
        juce::ignoreUnused(event);
#endif
    }

    void mouseDrag(const juce::MouseEvent& event) override
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (!editMode_ || !layout_.has_value() || selectedElement_ < 0 || editDragMode_ == EditDragMode::None) {
            handleLayoutMouseDrag(event);
            return;
        }

        auto& element = layout_->elements[static_cast<size_t>(selectedElement_)];
        const auto delta = toLayoutDelta(event.position - editStartMouse_);
        auto bounds = editStartBounds_;
        if (editDragMode_ == EditDragMode::Resize) {
            bounds.width = juce::jmax(4.0F, editStartBounds_.width + delta.x);
            bounds.height = juce::jmax(4.0F, editStartBounds_.height + delta.y);
        } else {
            bounds.x = editStartBounds_.x + delta.x;
            bounds.y = editStartBounds_.y + delta.y;
        }
        element.bounds = clampBounds(snapBounds(bounds, event.mods.isShiftDown()));
        invalidateLayoutCaches();
        layoutByGroup(kind_ == SurfaceKind::Yaeltex ? 14 : 12, kind_ == SurfaceKind::Yaeltex ? 10 : 8);
        updateEditToolbar();
        repaint();
#else
        juce::ignoreUnused(event);
#endif
    }

    void mouseUp(const juce::MouseEvent& event) override
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (!editMode_) {
            handleLayoutMouseUp(event);
            return;
        }
        editDragMode_ = EditDragMode::None;
#else
        juce::ignoreUnused(event);
#endif
    }

    void mouseMove(const juce::MouseEvent& event) override
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (!editMode_) {
            setLayoutHover(findLayoutControlAt(event.position));
            return;
        }
#endif
        juce::ignoreUnused(event);
    }

    void mouseExit(const juce::MouseEvent& event) override
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (!editMode_) {
            juce::ignoreUnused(event);
            setLayoutHover(nullptr);
            return;
        }
#endif
        juce::ignoreUnused(event);
    }

private:
    class SurfaceButton final : public juce::TextButton {
    public:
        using juce::TextButton::TextButton;

        std::function<void()> onPointerStateChanged;

        void mouseEnter(const juce::MouseEvent& event) override
        {
            juce::TextButton::mouseEnter(event);
            notifyPointerStateChanged();
        }

        void mouseExit(const juce::MouseEvent& event) override
        {
            juce::TextButton::mouseExit(event);
            notifyPointerStateChanged();
        }

        void mouseDown(const juce::MouseEvent& event) override
        {
            juce::TextButton::mouseDown(event);
            notifyPointerStateChanged();
        }

        void mouseDrag(const juce::MouseEvent& event) override
        {
            juce::TextButton::mouseDrag(event);
            notifyPointerStateChanged();
        }

        void mouseUp(const juce::MouseEvent& event) override
        {
            juce::TextButton::mouseUp(event);
            notifyPointerStateChanged();
        }

    private:
        void notifyPointerStateChanged()
        {
            if (onPointerStateChanged != nullptr) {
                onPointerStateChanged();
            }
        }
    };

    enum class SurfaceKind {
        Kaoss,
        Yaeltex
    };

    struct Group {
        juce::String name;
        std::unique_ptr<juce::Label> label;
        int requiredRows = 1;
    };

    struct Control {
        juce::Component* component = nullptr;
        juce::String id;
        juce::String group;
        WidgetType type = WidgetType::Button;
        int row = 0;
        int column = 0;
        int width = 1;
        int height = 1;
        float value = 0.0F;
        float valueX = 0.5F;
        float valueY = 0.5F;
        bool buttonLatched = false;
        bool showPan = false;
        double activeUntilMs = 0.0;
        std::optional<loop_rigger::control::WidgetFeedback> feedback;
    };

    struct WidgetVisualState {
        bool ringOff = false;
        bool clearHighlight = false;
        WidgetVisualState(bool isHover = false, bool isDown = false, bool isActive = false, bool hasControlValue = false, float controlValue = 0.0F)
            : hover(isHover), down(isDown), active(isActive), hasValue(hasControlValue), value(controlValue)
        {
        }

        bool hover;
        bool down;
        bool active;
        bool hasValue;
        float value;
        float valueX = 0.5F;
        float valueY = 0.5F;
        juce::Colour accent = juce::Colour(0xff31b8d8);
    };

#if LIVELOOPING_HAS_PROFILE_IO
    enum class EditDragMode {
        None,
        Move,
        Resize
    };
#endif

    Group& ensureGroup(const ControllerWidget& widget)
    {
        const auto groupName = juce::String(widget.group);
        for (auto& group : groups_) {
            if (group.name == groupName) {
                group.requiredRows = juce::jmax(group.requiredRows, widget.row + widget.height);
                return group;
            }
        }

        groups_.push_back({});
        auto& group = groups_.back();
        group.name = groupName;
        group.requiredRows = juce::jmax(1, widget.row + widget.height);
        group.label = std::make_unique<juce::Label>();
        group.label->setText(displayGroupName(groupName), juce::dontSendNotification);
        group.label->setJustificationType(juce::Justification::centredLeft);
        group.label->setColour(juce::Label::textColourId, juce::Colours::white);
        group.label->setFont(juce::Font(juce::FontOptions(16.0F)));
        addAndMakeVisible(*group.label);
        return group;
    }

    void addWidget(const ControllerWidget& widget)
    {
        ensureGroup(widget);

#if LIVELOOPING_HAS_PROFILE_IO
        if (layout_.has_value()) {
            controls_.push_back(makeControl(nullptr, widget));
            return;
        }
#endif

        if (widget.type == WidgetType::Button) {
            auto button = std::make_unique<SurfaceButton>(widget.label);
            button->setWantsKeyboardFocus(false);
            button->addKeyListener(this);
            const auto isYaeltex = kind_ == SurfaceKind::Yaeltex;
            button->setColour(juce::TextButton::buttonColourId, isYaeltex ? juce::Colour(0xffeceff0) : juce::Colour(0xff151a1f));
            button->setColour(juce::TextButton::buttonOnColourId, isYaeltex ? juce::Colour(0xffd00010) : juce::Colour(0xff4c1018));
            button->setColour(juce::TextButton::textColourOffId, isYaeltex ? juce::Colours::black : juce::Colours::white);
            button->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            button->onClick = [this, id = widget.id] {
                if (suffixNumber(id, "mute_") >= 9 || suffixNumber(id, "top_grid_") > 0 || id == "remixer_mode_23")
                    return;
                dispatch({id, WidgetEventType::Press, 1.0F});
                releaseClear(id);
                repaintWidget(id);
            };
            button->onStateChange = [this, id = widget.id, key = button.get(), down = false]() mutable {
                if ((suffixNumber(id, "mute_") >= 9 || suffixNumber(id, "top_grid_") > 0 || id == "remixer_mode_23")
                    && down != key->isDown()) {
                    down = key->isDown();
                    dispatch({id, WidgetEventType::Press, down ? 1.0F : 0.0F});
                }
                repaintWidget(id);
            };
            button->onPointerStateChanged = [this, id = widget.id] {
                repaintWidget(id);
            };
#if LIVELOOPING_HAS_PROFILE_IO
            if (layout_.has_value()) {
                button->setAlpha(0.0F);
            }
#endif
            addAndMakeVisible(*button);
            controls_.push_back(makeControl(button.get(), widget));
            buttons_.push_back(std::move(button));
            return;
        }

        struct SurfaceSlider final : juce::Slider {
            std::function<void()> onSingleClick;
            void mouseUp(const juce::MouseEvent& e) override
            {
                juce::Slider::mouseUp(e);
                if (onSingleClick && !e.mouseWasDraggedSinceMouseDown())
                    onSingleClick();
            }
        };
        auto slider = std::make_unique<SurfaceSlider>();
        slider->setWantsKeyboardFocus(false);
        slider->addKeyListener(this);
        slider->setRange(0.0, 1.0, 0.001);
        if (widget.id == "master_tempo") {
            slider->onSingleClick = [this, id = widget.id] {
                dispatch({id, WidgetEventType::Press, 1.0F});
            };
        } else if (widget.id == "top_vol_drop") {
            slider->setValue(engine_.state().yaeltex.topFxParameters[0], juce::dontSendNotification);
            slider->onSingleClick = [this, id = widget.id] {
                dispatch({id, WidgetEventType::Press, 1.0F});
            };
        } else if (isSamplerEncoder(widget.id)) {
            if (const auto reset = mapper_.mapWidget({widget.id, WidgetEventType::Press, 1.0F})) {
                slider->setValue(engine_.state().master.parameters[reset->index], juce::dontSendNotification);
                slider->onSingleClick = [this, id = widget.id] {
                    dispatch({id, WidgetEventType::Press, 1.0F});
                };
            }
        }
        slider->setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        slider->setName(widget.label);
        slider->setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xffcf141c));
        slider->setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xff5e666c));
        slider->setColour(juce::Slider::thumbColourId, juce::Colours::white);
        slider->setColour(juce::Slider::textBoxTextColourId, juce::Colours::white);
        slider->setColour(juce::Slider::textBoxOutlineColourId, juce::Colour(0xff8a8f95));
        slider->setColour(juce::Slider::textBoxBackgroundColourId, juce::Colour(0xff151a1f));
        if (widget.type == WidgetType::Fader || (kind_ == SurfaceKind::Kaoss && widget.group == "levels")) {
            slider->setSliderStyle(juce::Slider::LinearVertical);
        } else {
            slider->setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        }
        slider->onValueChange = [this, id = widget.id, slider = slider.get()] {
            dispatch({id, WidgetEventType::Change, static_cast<float>(slider->getValue())});
            repaintWidget(id);
        };
        slider->onDragStart = [this, id = widget.id] {
            repaintWidget(id);
        };
        slider->onDragEnd = [this, id = widget.id] {
            repaintWidget(id);
        };
#if LIVELOOPING_HAS_PROFILE_IO
        if (layout_.has_value()) {
            slider->setAlpha(0.0F);
        }
#endif
        addAndMakeVisible(*slider);
        controls_.push_back(makeControl(slider.get(), widget));
        sliders_.push_back(std::move(slider));
    }

#if LIVELOOPING_HAS_PROFILE_IO
    juce::Rectangle<int> scaledBounds(const SurfaceBounds& bounds) const
    {
        const auto transform = layoutTransform();
        return {
            static_cast<int>(std::round(transform.offsetX + bounds.x * transform.scale)),
            static_cast<int>(std::round(transform.offsetY + bounds.y * transform.scale)),
            static_cast<int>(std::round(bounds.width * transform.scale)),
            static_cast<int>(std::round(bounds.height * transform.scale)),
        };
    }

    juce::Rectangle<int> scaledBoundsForElement(size_t index) const
    {
        ensureLayoutCaches();
        if (index < layoutScaledBounds_.size()) {
            return layoutScaledBounds_[index];
        }
        return {};
    }

    void invalidateLayoutCaches() const
    {
        layoutCacheDirty_ = true;
        staticLayoutImageDirty_ = true;
    }

    void ensureLayoutCaches() const
    {
        if (!layout_.has_value() || !layoutCacheDirty_) {
            return;
        }

        layoutScaledBounds_.clear();
        layoutScaledBounds_.reserve(layout_->elements.size());
        layoutVisualBounds_.clear();
        layoutVisualBounds_.reserve(layout_->elements.size());
        layoutWidgetElementIndices_.clear();
        for (size_t index = 0; index < layout_->elements.size(); ++index) {
            const auto& element = layout_->elements[index];
            layoutScaledBounds_.push_back(scaledBounds(element.bounds));
            layoutVisualBounds_.push_back(scaledBounds(visualSurfaceBounds(element)));
            if (element.role == SurfaceElementRole::Widget) {
                layoutWidgetElementIndices_.push_back(index);
            }
        }
        layoutCacheDirty_ = false;
    }

    void ensureStaticLayoutImage()
    {
        if (!layout_.has_value()) {
            return;
        }

        ensureLayoutCaches();
        const auto area = getLocalBounds();
        if (!staticLayoutImageDirty_ && staticLayoutImage_.isValid()
            && staticLayoutImage_.getWidth() == area.getWidth()
            && staticLayoutImage_.getHeight() == area.getHeight()) {
            return;
        }

        staticLayoutImage_ = juce::Image(juce::Image::ARGB, juce::jmax(1, area.getWidth()), juce::jmax(1, area.getHeight()), true);
        juce::Graphics imageGraphics(staticLayoutImage_);
        imageGraphics.fillAll(juce::Colour(0xff090909));
        for (const auto& element : layout_->elements) {
            if (element.role != SurfaceElementRole::Widget) {
                paintLayoutDecoration(imageGraphics, element);
            }
        }
        staticLayoutImageDirty_ = false;
    }

    struct LayoutTransform {
        float scale = 1.0F;
        float offsetX = 0.0F;
        float offsetY = 0.0F;
    };

    LayoutTransform layoutTransform() const
    {
        const auto area = getLocalBounds();
        const auto scaleX = layout_->baseWidth > 0 ? static_cast<float>(area.getWidth()) / static_cast<float>(layout_->baseWidth) : 1.0F;
        const auto scaleY = layout_->baseHeight > 0 ? static_cast<float>(area.getHeight()) / static_cast<float>(layout_->baseHeight) : 1.0F;
        const auto scale = juce::jmin(scaleX, scaleY);
        const auto canvasWidth = static_cast<float>(layout_->baseWidth) * scale;
        const auto canvasHeight = static_cast<float>(layout_->baseHeight) * scale;
        return {
            scale,
            static_cast<float>(area.getX()) + (static_cast<float>(area.getWidth()) - canvasWidth) * 0.5F,
            static_cast<float>(area.getY()) + (static_cast<float>(area.getHeight()) - canvasHeight) * 0.5F,
        };
    }

    juce::Point<float> toLayoutDelta(juce::Point<float> screenDelta) const
    {
        const auto transform = layoutTransform();
        const auto scale = transform.scale > 0.0F ? transform.scale : 1.0F;
        return {screenDelta.x / scale, screenDelta.y / scale};
    }

    SurfaceBounds clampBounds(SurfaceBounds bounds) const
    {
        bounds.width = juce::jmax(4.0F, bounds.width);
        bounds.height = juce::jmax(4.0F, bounds.height);
        bounds.x = juce::jlimit(0.0F, static_cast<float>(layout_->baseWidth) - bounds.width, bounds.x);
        bounds.y = juce::jlimit(0.0F, static_cast<float>(layout_->baseHeight) - bounds.height, bounds.y);
        return bounds;
    }

    SurfaceBounds snapBounds(SurfaceBounds bounds, bool bypassSnap) const
    {
        if (!snapToGrid_ || bypassSnap) {
            return bounds;
        }

        bounds.x = snapValue(bounds.x);
        bounds.y = snapValue(bounds.y);
        bounds.width = snapValue(bounds.width);
        bounds.height = snapValue(bounds.height);
        return bounds;
    }

    static float snapValue(float value)
    {
        return std::round(value / kEditSnapStep) * kEditSnapStep;
    }

    juce::Rectangle<int> resizeHandle(juce::Rectangle<int> bounds) const
    {
        return {bounds.getRight() - 10, bounds.getBottom() - 10, 14, 14};
    }

    int findElementAt(juce::Point<float> position) const
    {
        ensureLayoutCaches();
        for (int index = static_cast<int>(layout_->elements.size()) - 1; index >= 0; --index) {
            if (layoutScaledBounds_[static_cast<size_t>(index)].contains(position.roundToInt())) {
                return index;
            }
        }
        return -1;
    }

    const SurfaceElement* findLayoutWidget(const juce::String& widgetId) const
    {
        if (!layout_.has_value()) {
            return nullptr;
        }

        ensureLayoutCaches();
        for (const auto index : layoutWidgetElementIndices_) {
            const auto& element = layout_->elements[index];
            if (element.role == SurfaceElementRole::Widget
                && (element.widgetId == widgetId.toStdString() || element.id == widgetId.toStdString())) {
                return &element;
            }
        }
        return nullptr;
    }
#endif

    void repaintWidget(const std::string& widgetId)
    {
#if LIVELOOPING_HAS_PROFILE_IO
        auto repainted = false;
        if (layout_.has_value()) {
            ensureLayoutCaches();
            for (const auto index : layoutWidgetElementIndices_) {
                const auto& element = layout_->elements[index];
                if (element.role == SurfaceElementRole::Widget && (element.widgetId == widgetId || element.id == widgetId)) {
                    repaint(layoutVisualBounds_[index]);
                    ++widgetRepaints_;
                    repaintAreaPixels_ += static_cast<std::int64_t>(layoutVisualBounds_[index].getWidth())
                        * static_cast<std::int64_t>(layoutVisualBounds_[index].getHeight());
                    nextProfilePaintClip_ = nextProfilePaintClip_.isEmpty()
                        ? layoutVisualBounds_[index]
                        : nextProfilePaintClip_.getUnion(layoutVisualBounds_[index]);
                    repainted = true;
                }
            }
        }
        if (repainted) {
            return;
        }
#else
        juce::ignoreUnused(widgetId);
#endif
        ++fullRepaints_;
        repaintAreaPixels_ += static_cast<std::int64_t>(getWidth()) * static_cast<std::int64_t>(getHeight());
        nextProfilePaintClip_ = getLocalBounds();
        repaint();
    }

#if LIVELOOPING_HAS_PROFILE_IO
    const Control* findControl(const std::string& widgetId) const
    {
        const auto iterator = controlIndex_.find(widgetId);
        if (iterator != controlIndex_.end() && iterator->second < controls_.size()) {
            return &controls_[iterator->second];
        }
        return nullptr;
    }

    Control* findControl(const std::string& widgetId)
    {
        const auto iterator = controlIndex_.find(widgetId);
        if (iterator != controlIndex_.end() && iterator->second < controls_.size()) {
            return &controls_[iterator->second];
        }
        return nullptr;
    }

    void rebuildControlIndex()
    {
        controlIndex_.clear();
        controlIndex_.reserve(controls_.size());
        for (size_t index = 0; index < controls_.size(); ++index) {
            controlIndex_[controls_[index].id.toStdString()] = index;
        }
    }

    const Control* findLayoutControlAt(juce::Point<float> position) const
    {
        if (!layout_.has_value()) {
            return nullptr;
        }

        const auto startTime = juce::Time::getMillisecondCounterHiRes();
        const auto point = position.roundToInt();
        const Control* result = nullptr;
        auto scanned = 0;
        ensureLayoutCaches();
        for (int index = static_cast<int>(layoutWidgetElementIndices_.size()) - 1; index >= 0; --index) {
            const auto elementIndex = layoutWidgetElementIndices_[static_cast<size_t>(index)];
            const auto& element = layout_->elements[elementIndex];
            ++scanned;
            if (layoutVisualBounds_[elementIndex].contains(point)) {
                result = !element.widgetId.empty() ? findControl(element.widgetId) : nullptr;
                if (result == nullptr) {
                    result = findControl(element.id);
                }
                break;
            }
        }
        recordLayoutHitTestProfile(juce::Time::getMillisecondCounterHiRes() - startTime, scanned);
        return result;
    }

    const SurfaceElement* findLayoutElementAt(const juce::String& widgetId, juce::Point<float> position) const
    {
        if (!layout_.has_value()) {
            return nullptr;
        }

        ensureLayoutCaches();
        for (int index = static_cast<int>(layoutWidgetElementIndices_.size()) - 1; index >= 0; --index) {
            const auto elementIndex = layoutWidgetElementIndices_[static_cast<size_t>(index)];
            const auto& element = layout_->elements[elementIndex];
            if (element.role == SurfaceElementRole::Widget
                && (element.widgetId == widgetId.toStdString() || element.id == widgetId.toStdString())
                && layoutVisualBounds_[elementIndex].contains(position.roundToInt())) {
                return &element;
            }
        }
        return findLayoutWidget(widgetId);
    }

    const SurfaceElement* findLayoutElementById(const juce::String& elementId) const
    {
        if (!layout_.has_value()) {
            return nullptr;
        }

        for (const auto& element : layout_->elements) {
            if (element.id == elementId.toStdString()) {
                return &element;
            }
        }
        return nullptr;
    }

    void repaintLayoutWidget(const juce::String& widgetId)
    {
        if (widgetId.isNotEmpty()) {
            repaintWidget(widgetId.toStdString());
        }
    }

    void setLayoutHover(const Control* control)
    {
        const auto nextId = control != nullptr ? control->id : juce::String();
        if (layoutHoverWidget_ == nextId) {
            return;
        }
        repaintLayoutWidget(layoutHoverWidget_);
        layoutHoverWidget_ = nextId;
        repaintLayoutWidget(layoutHoverWidget_);
    }

    bool inactiveSidechainControl(const juce::String& id) const
    {
        return engine_.state().selectedLooper == 0
            && (id == "preset_on_off" || id == "preset_default"
                || id.startsWith("sidechain_stash_t") || id.startsWith("sidechain_decay_t"));
    }

    void handleLayoutMouseDown(const juce::MouseEvent& event)
    {
        if (!layout_.has_value()) {
            juce::ignoreUnused(event);
            return;
        }

        grabKeyboardFocus();
        const auto* control = findLayoutControlAt(event.position);
        setLayoutHover(control);
        if (control && inactiveSidechainControl(control->id))
            control = nullptr;
        layoutDownWidget_ = control != nullptr ? control->id : juce::String();
        if (control == nullptr) {
            layoutDragElement_.clear();
            return;
        }

        const auto* element = findLayoutElementAt(control->id, event.position);
        if (control->type == WidgetType::Button) {
            layoutDragElement_.clear();
            dispatch({control->id.toStdString(), WidgetEventType::Press, 1.0F});
            if (auto* mutableControl = findControl(control->id.toStdString())) {
                mutableControl->activeUntilMs = juce::Time::getMillisecondCounterHiRes() + 220.0;
            }
        } else if (kind_ == SurfaceKind::Yaeltex && control->type == WidgetType::Knob
                   && control->id != "master_tempo" && control->id != "top_vol_drop"
                   && !isSamplerEncoder(control->id) && event.getNumberOfClicks() == 2) {
            layoutDragElement_.clear();
            if (auto* mutableControl = findControl(control->id.toStdString())) {
                mutableControl->buttonLatched = !mutableControl->buttonLatched;
                dispatch({
                    control->id.toStdString(),
                    WidgetEventType::Press,
                    mutableControl->buttonLatched ? 1.0F : 0.0F,
                });
            }
        } else if (auto* mutableControl = findControl(control->id.toStdString())) {
            layoutDragElement_ = element != nullptr ? juce::String(element->id) : juce::String();
            layoutDragStartPosition_ = event.position;
            if (mutableControl->id.startsWith("sidechain_decay_t")) {
                mutableControl->showPan = event.mods.isShiftDown();
                const auto t = suffixNumber(mutableControl->id, "sidechain_decay_t") - 1;
                const auto& sc = engine_.state().sidechain;
                mutableControl->value = mutableControl->showPan ? sc.tension[t] : sc.decay[t];
            }
            layoutDragStartValue_ = mutableControl->value;
            if (element != nullptr
                && (element->shape == SurfaceElementShape::Fader || element->shape == SurfaceElementShape::Joystick)) {
                updateLayoutControlValue(*mutableControl, event.position, element, false);
            }
        }
        repaintWidget(control->id.toStdString());
    }

    void handleLayoutMouseDrag(const juce::MouseEvent& event)
    {
        if (!layout_.has_value() || layoutDownWidget_.isEmpty()) {
            juce::ignoreUnused(event);
            return;
        }

        if (auto* control = findControl(layoutDownWidget_.toStdString())) {
            setLayoutHover(control);
            if (control->type != WidgetType::Button) {
                updateLayoutControlValue(*control, event.position, findLayoutElementById(layoutDragElement_), true);
            }
            repaintWidget(control->id.toStdString());
        }
    }

    void handleLayoutMouseUp(const juce::MouseEvent& event)
    {
        if (!layout_.has_value()) {
            juce::ignoreUnused(event);
            return;
        }

        const auto previousDown = layoutDownWidget_;
        if ((isSamplerEncoder(previousDown) || previousDown == "top_vol_drop" || previousDown == "master_tempo")
            && !samplerDragged_ && !event.mouseWasDraggedSinceMouseDown())
            dispatch({previousDown.toStdString(), WidgetEventType::Press, 1.0F});
        samplerDragged_ = false;
        releaseClear(previousDown);
        if (previousDown.startsWith("mute_") || previousDown.startsWith("top_grid_") || previousDown == "remixer_mode_23")
            dispatch({previousDown.toStdString(), WidgetEventType::Press, 0.0F});
        layoutDownWidget_.clear();
        layoutDragElement_.clear();
        setLayoutHover(findLayoutControlAt(event.position));
        repaintLayoutWidget(previousDown);
    }

    void timerCallback() override
    {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        const auto oldLed = clearGesture_.led();
        clearGesture_.expire(engine_.state().selectedLooper, now);
        if (oldLed != clearGesture_.led())
            repaintWidget("bottom_extra_clear_l");
        const auto oldGlobalLed = globalClear_.led();
        globalClear_.expire(0, now);
        if (oldGlobalLed != globalClear_.led())
            repaintWidget("reset_all");
        const auto oldMixLed = mixReset_.led();
        mixReset_.expire(0, now);
        if (oldMixLed != mixReset_.led())
            repaintWidget("reset_volume_pan");
        for (auto& control : controls_) {
            if (control.activeUntilMs > 0.0 && control.activeUntilMs <= now) {
                control.activeUntilMs = 0.0;
                repaintWidget(control.id.toStdString());
            }
        }
        if (telemetry_ != nullptr && kind_ == SurfaceKind::Yaeltex) {
            const auto& engineState = engine_.state();
            if (lastTelemetryLooper_ != engineState.selectedLooper) {
                lastTelemetryLooper_ = engineState.selectedLooper;
                lastTapeProgress_.fill(-1.0F);
            }
            for (int track = 0; track < loop_rigger::core::kTracksPerLooper; ++track) {
                const auto progress = tapeProgress(
                    engineState.selectedLooper,
                    track,
                    engineState.loopers[engineState.selectedLooper].tracks[track].state);
                if (std::abs(progress - lastTapeProgress_[track]) < 0.005F) {
                    continue;
                }
                lastTapeProgress_[track] = progress;
                repaintWidget("record_t" + std::to_string(track + 1));
            }
        }
    }

    void updateLayoutControlValue(Control& control, juce::Point<float> position, const SurfaceElement* element, bool relativeDrag)
    {
        if (element == nullptr) {
            return;
        }

        const auto interactionBounds = scaledBounds(visualSurfaceBounds(*element)).toFloat();
        const auto bounds = scaledBounds(element->bounds).toFloat();
        float value = control.value;
        if (element->shape == SurfaceElementShape::Fader) {
            const auto track = interactionBounds.reduced(0.0F, 4.0F);
            value = 1.0F - ((position.y - track.getY()) / juce::jmax(1.0F, track.getHeight()));
        } else if (element->shape == SurfaceElementShape::Joystick) {
            const auto pad = interactionBounds.reduced(8.0F);
            const auto valueX = (position.x - pad.getX()) / juce::jmax(1.0F, pad.getWidth());
            const auto valueY = (position.y - pad.getY()) / juce::jmax(1.0F, pad.getHeight());
            const auto clampedX = juce::jlimit(0.0F, 1.0F, valueX);
            const auto clampedY = juce::jlimit(0.0F, 1.0F, valueY);
            if (std::abs(clampedX - control.valueX) < 0.001F && std::abs(clampedY - control.valueY) < 0.001F) {
                return;
            }
            control.valueX = clampedX;
            control.valueY = clampedY;
            control.value = clampedX;
            dispatch({control.id.toStdString(), WidgetEventType::Change, control.value});
            return;
        } else if (relativeDrag) {
            value = layoutDragStartValue_ - ((position.y - layoutDragStartPosition_.y) / 180.0F);
        } else {
            value = (position.x - bounds.getX()) / juce::jmax(1.0F, bounds.getWidth());
        }

        const auto clamped = juce::jlimit(0.0F, 1.0F, value);
        if (std::abs(clamped - control.value) < 0.001F) {
            return;
        }
        samplerDragged_ = true;
        control.value = clamped;
        dispatch({control.id.toStdString(), WidgetEventType::Change, control.value});
    }

    static int suffixNumber(const juce::String& id, const char* prefix)
    {
        const auto prefixText = juce::String(prefix);
        if (!id.startsWith(prefixText)) {
            return -1;
        }

        const auto suffix = id.substring(prefixText.length());
        return suffix.containsOnly("0123456789") ? suffix.getIntValue() : -1;
    }

    static bool hasActiveTrackState(loop_rigger::core::TrackState state)
    {
        return state == loop_rigger::core::TrackState::Recording
            || state == loop_rigger::core::TrackState::Playing
            || state == loop_rigger::core::TrackState::Resampling;
    }

    static juce::Colour trackStateAccent(loop_rigger::core::TrackState state)
    {
        if (state == loop_rigger::core::TrackState::Recording || state == loop_rigger::core::TrackState::Resampling) {
            return juce::Colour(0xffe32626);
        }
        if (state == loop_rigger::core::TrackState::Playing) {
            return juce::Colour(0xff24d947);
        }
        return juce::Colour(0xff31b8d8);
    }

    float tapeProgress(int looper, int track, loop_rigger::core::TrackState state) const
    {
        if (telemetry_ == nullptr || looper < 0 || looper >= loop_rigger::core::kLoopers
            || track < 0 || track >= loop_rigger::core::kTracksPerLooper) {
            return 0.0F;
        }
        const auto& tape = telemetry_->tracks[looper][track];
        return state == loop_rigger::core::TrackState::Recording
                || state == loop_rigger::core::TrackState::Resampling
            ? tape.recordedFraction()
            : tape.phase();
    }

    static juce::Colour yaeltexLedColour(int value)
    {
        if (value == 13)
            return juce::Colour(0xffffb320);
        if (value == 1) {
            return juce::Colour(0xffe32626);
        }
        if (value == 37 || value == 66) {
            return juce::Colour(0xff24d947);
        }
        if (value >= 80) {
            return juce::Colour(0xff31b8d8);
        }
        return juce::Colour(0xff6b747a);
    }

    bool trackOrLooperIsPlaying(int index, bool looper) const
    {
        const auto& state = engine_.state();
        if (looper) {
            const auto& looperState = state.loopers[index];
            return std::any_of(looperState.tracks.begin(), looperState.tracks.end(), [](const auto& track) {
                return hasActiveTrackState(track.state);
            });
        }
        return hasActiveTrackState(state.loopers[state.selectedLooper].tracks[index].state);
    }

    const loop_rigger::core::InputControllerState& currentInputState() const
    {
        const auto& state = engine_.state();
        return mapper_.profile().controller == loop_rigger::core::ControllerId::SynthKaossPad ? state.synth : state.mic;
    }

    static bool indexMatches(int value, int oneBasedIndex, int limit)
    {
        return oneBasedIndex >= 1 && oneBasedIndex <= limit && value == oneBasedIndex - 1;
    }


    bool isEngineActive(const Control& control) const
    {
        const auto& state = engine_.state();
        const auto& id = control.id;
        const auto controller = mapper_.profile().controller;

        if (controller == loop_rigger::core::ControllerId::MicKaossPad || controller == loop_rigger::core::ControllerId::SynthKaossPad) {
            const auto& input = currentInputState();
            if (const auto preset = suffixNumber(id, "preset_"); preset > 0) {
                return indexMatches(input.selectedPreset, preset, loop_rigger::core::kInputPresetsPerPage);
            }
            if (const auto page = suffixNumber(id, "page_"); page > 0) {
                return indexMatches(input.selectedPage, page, loop_rigger::core::kInputPresetPages);
            }
            return id == "hold" && input.fxHold;
        }

        if (controller != loop_rigger::core::ControllerId::Yaeltex) {
            return false;
        }

        if (const auto looper = suffixNumber(id, "looper_"); looper > 0) {
            if (indexMatches(state.selectedLooper, looper, loop_rigger::core::kLoopers)) {
                return true;
            }
            const auto& looperState = state.loopers[looper - 1];
            return std::any_of(looperState.tracks.begin(), looperState.tracks.end(), [](const auto& track) {
                return hasActiveTrackState(track.state);
            });
        }
        if (const auto length = suffixNumber(id, "sample_length_"); length > 0) {
            return (state.yaeltex.extraMute ? state.sampler.arpBeats : state.selectedSampleLengthBars * loop_rigger::core::kBeatsPerBar) == length;
        }
        if (const auto fraction = suffixNumber(id, "fraction_"); fraction > 0) {
            return (state.yaeltex.extraMute ? state.sampler.arpBeats / loop_rigger::core::kBeatsPerBar : state.selectedSampleLengthBars) == loop_rigger::core::recordingBarsForGrid(fraction - 1);
        }
        if (id == "length_extra")
            return state.yaeltex.extraMute;
        if (const auto clock = suffixNumber(id, "top_grid_"); clock > 0) {
            return state.yaeltex.selectedClockDivision == clock - 1;
        }
        if (const auto mute = suffixNumber(id, "mute_"); mute > 0 && mute <= 16) {
            const auto local = (mute - 1) % 8;
            const auto index = local % 4;
            if (mute <= 4) {
                return state.loopers[state.selectedLooper].tracks[index].isMuted();
            }
            if (mute <= 8) {
                return state.loopers[index].isMuted();
            }
            if (mute <= 12) {
                return state.loopers[state.selectedLooper].tracks[index].gateHeld;
            }
            return state.loopers[index].gateHeld;
        }
        if (const auto track = suffixNumber(id, "record_t"); track > 0 && track <= loop_rigger::core::kTracksPerLooper) {
            return hasActiveTrackState(state.loopers[state.selectedLooper].tracks[track - 1].state);
        }
        if (const auto track = suffixNumber(id, "select_t"); track > 0 && track <= loop_rigger::core::kTracksPerLooper) {
            return state.loopers[state.selectedLooper].tracks[track - 1].selected;
        }
        if (id == "bottom_record") {
            return state.resampleMode == loop_rigger::core::ResampleMode::Off;
        }
        if (id == "transport_start") {
            return state.transport.playing;
        }
        if (id == "transport_stop") {
            for (const auto& looper : state.loopers)
                for (const auto& track : looper.tracks)
                    if (track.state == loop_rigger::core::TrackState::Recording
                        || track.state == loop_rigger::core::TrackState::Resampling)
                        return true;
            return false;
        }
        if (id == "resample_selected") {
            return state.resampleMode == loop_rigger::core::ResampleMode::SelectedLooper;
        }
        if (id == "resample_all") {
            return state.resampleMode == loop_rigger::core::ResampleMode::AllLoopers;
        }
        if (id == "routing_mic") {
            return state.routing.source == loop_rigger::core::RoutingSource::Mic;
        }
        if (id == "routing_synth") {
            return state.routing.source == loop_rigger::core::RoutingSource::Synth;
        }
        if (id == "routing_looper") {
            return state.routing.source == loop_rigger::core::RoutingSource::Looper1;
        }
        if (id == "routing_looper_2") {
            return state.routing.source == loop_rigger::core::RoutingSource::Looper2;
        }
        if (id == "routing_looper_3") {
            return state.routing.source == loop_rigger::core::RoutingSource::Looper3;
        }
        if (id == "routing_looper_4") {
            return state.routing.source == loop_rigger::core::RoutingSource::Looper4;
        }
        if (id == "routing_looper_all") {
            return state.routing.source == loop_rigger::core::RoutingSource::AllLoopers;
        }
        if (id == "routing_recording_bus") {
            return state.routing.source == loop_rigger::core::RoutingSource::RecordingBus;
        }
        if (const auto slot = suffixNumber(id, "center_fx_slot_"); slot > 0) {
            return indexMatches(state.centerFx.selectedSlot, slot, loop_rigger::core::kCenterFxSlots);
        }
        if (const auto bank = suffixNumber(id, "center_fx_bank_"); bank > 0) {
            return indexMatches(state.centerFx.selectedBank, bank, loop_rigger::core::kCenterFxBanks);
        }
        if (const auto mode = suffixNumber(id, "remixer_mode_"); mode > 0) {
            if (mode - 1 == loop_rigger::core::kRandInScaleMode)
                return state.sampler.randomHeld;
            const auto& scale = state.sampler.scale;
            using loop_rigger::core::MinorScale;
            switch (mode - 1) {
            case 5: return scale.major;
            case 6: return !scale.major && scale.minor == MinorScale::Natural;
            case 10: return !scale.major && scale.minor == MinorScale::Harmonic;
            case 14: return !scale.major && scale.minor == MinorScale::Melodic;
            default: return indexMatches(state.yaeltex.selectedRemixerMode, mode, loop_rigger::core::kRemixerModes);
            }
        }
        if (const auto slot = suffixNumber(id, "animation_"); slot > 0) {
            return indexMatches(state.yaeltex.selectedAnimationSlot, slot, loop_rigger::core::kAnimationSlots);
        }
        // One-shot pads use the press timer only; loaded slots stay available between hits.

        if (id == "preset_on_off")
            return state.sidechain.enabled[state.selectedLooper];
        if (id == "remixer_extra_2")
            return state.sampler.toggleMode;
        if (id == "preset_default")
            return state.sidechain.enabled[state.selectedLooper] && state.sidechain.monitorPads;
        const char* presetSlotIds[] = {"preset_on_off", "preset_default", "preset_pr1", "preset_pr2", "preset_pr3", "preset_pr4", "preset_pr5", "preset_pr6"};
        for (int slot = 0; slot < loop_rigger::core::kPresetSlots; ++slot) {
            if (id == presetSlotIds[slot]) {
                return state.yaeltex.selectedPresetSlot == slot;
            }
        }

        return false;
    }

    int yaeltexFeedbackValue(const Control& control) const
    {
        if (!control.feedback.has_value()) {
            return 24;
        }

        const auto& feedback = control.feedback.value();
        const auto& palette = feedback.palette;
        const auto& state = engine_.state();
        const auto& id = control.id;
        if (const auto* gesture = clearFor(id))
            return gesture->led();
        if (id == "remixer_extra_2")
            return state.sampler.toggleMode ? 13 : 120;
        if ((id == "preset_on_off" || id == "preset_default") && !state.sidechain.enabled[state.selectedLooper])
            return 0;
        if (id == "preset_on_off" || id == "preset_default")
            return isEngineActive(control) ? 37 : 1;
        if (id == "bottom_record" && state.resampleMode == loop_rigger::core::ResampleMode::Off)
            return state.overdubEnabled ? 13 : 120;
        if (const auto key = suffixNumber(id, "top_grid_"); key > 0) {
            const auto selected = state.yaeltex.selectedClockDivision;
            if (selected < 0)
                return palette.off;
            if (key - 1 == selected)
                return state.yaeltex.repeaterSlot < 0 ? 13 : 37;
            return 120;
        }
        if (const auto slot = suffixNumber(id, "sampler_slot_"); slot > 0 && state.yaeltex.repeaterSlot == slot - 1
            && state.yaeltex.repeaterBank == state.sampler.bank)
            return 37;
        const auto momentaryActive = control.buttonLatched || control.activeUntilMs > juce::Time::getMillisecondCounterHiRes();

        if (const auto mode = suffixNumber(id, "remixer_mode_"); mode > 0) {
            if (mode == 19)
                return state.sampler.sequence.size ? 13 : 120;
            if (mode - 1 == loop_rigger::core::kRandInScaleMode)
                return state.sampler.randomHeld ? (state.sampler.toggleMode ? 13 : 37) : 120;
            if (loop_rigger::core::PadScale::degree(mode - 1) >= 0)
                return momentaryActive ? 37 : 120;
            if (mode == 6)
                return state.sampler.scale.major ? 37 : 13;
            if (mode == 7 || mode == 11 || mode == 15)
                return isEngineActive(control) ? 37 : 120;
        }
        switch (feedback.role) {
        case loop_rigger::control::FeedbackRole::None:
            return palette.off;
        case loop_rigger::control::FeedbackRole::Momentary:
            return (momentaryActive || isEngineActive(control)) ? palette.selected : palette.off;
        case loop_rigger::control::FeedbackRole::Selection:
            return isEngineActive(control) ? palette.selected : palette.off;
        case loop_rigger::control::FeedbackRole::Looper: {
            const auto looper = suffixNumber(id, "looper_");
            if (looper > 0 && looper <= loop_rigger::core::kLoopers) {
                if (state.selectedLooper == looper - 1) {
                    return palette.selected;
                }
                return trackOrLooperIsPlaying(looper - 1, true) ? palette.playing : palette.off;
            }
            return palette.off;
        }
        case loop_rigger::control::FeedbackRole::TrackRecord: {
            const auto track = suffixNumber(id, "record_t");
            if (track > 0 && track <= loop_rigger::core::kTracksPerLooper) {
                const auto trackState = state.loopers[state.selectedLooper].tracks[track - 1].state;
                if (trackState == loop_rigger::core::TrackState::Recording || trackState == loop_rigger::core::TrackState::Resampling) {
                    if (trackState == loop_rigger::core::TrackState::Recording
                        && state.loopers[state.selectedLooper].tracks[track - 1].overdub)
                        return 13;
                    return palette.red;
                }
                return trackState == loop_rigger::core::TrackState::Playing ? palette.green : palette.off;
            }
            return palette.off;
        }
        case loop_rigger::control::FeedbackRole::Mute: {
            const auto mute = suffixNumber(id, "mute_");
            if (mute <= 0 || mute > 8) {
                return palette.off;
            }
            const auto index = (mute - 1) % 4;
            const auto looper = mute > 4;
            const auto muted = looper ? state.loopers[index].isMuted() : state.loopers[state.selectedLooper].tracks[index].isMuted();
            if (muted) {
                return palette.red;
            }
            return trackOrLooperIsPlaying(index, looper) ? palette.playing : palette.off;
        }
        case loop_rigger::control::FeedbackRole::Invert:
            return isEngineActive(control) ? palette.green : palette.off;
        }

        return palette.off;
    }

    static void setVisualValue(WidgetVisualState& state, float value)
    {
        state.hasValue = true;
        state.value = juce::jlimit(0.0F, 1.0F, value);
        state.valueX = state.value;
        state.valueY = 0.5F;
    }

    void applyEngineValue(const Control& control, WidgetVisualState& visual) const
    {
        const auto& id = control.id;
        const auto& state = engine_.state();
        const auto controller = mapper_.profile().controller;

        if (controller == loop_rigger::core::ControllerId::MicKaossPad || controller == loop_rigger::core::ControllerId::SynthKaossPad) {
            const auto& input = currentInputState();
            if (id == "input_volume" || id == "input_volume_knob" || id == "input_volume_fader") {
                setVisualValue(visual, input.volume);
            } else if (id == "fx_level" || id == "fx_level_knob" || id == "fx_level_fader") {
                setVisualValue(visual, input.fxLevel);
            } else if (const auto parameter = suffixNumber(id, "fx_parameter_"); parameter > 0 && parameter <= loop_rigger::core::kInputFxParameters) {
                setVisualValue(visual, input.fxParameters[parameter - 1]);
            }
            return;
        }

        if (controller != loop_rigger::core::ControllerId::Yaeltex) {
            return;
        }

        if (const auto mute = suffixNumber(id, "mute_"); mute > 0 && mute <= 16) {
            visual.accent = mute <= 8 ? juce::Colour(0xffe32626) : juce::Colour(0xffffd21f);
        } else if (const auto track = suffixNumber(id, "record_t"); track > 0 && track <= loop_rigger::core::kTracksPerLooper) {
            const auto trackState = state.loopers[state.selectedLooper].tracks[track - 1].state;
            visual.accent = trackStateAccent(trackState);
            setVisualValue(visual, tapeProgress(state.selectedLooper, track - 1, trackState));
        } else if (const auto looper = suffixNumber(id, "looper_"); looper > 0 && looper <= loop_rigger::core::kLoopers) {
            const auto& looperState = state.loopers[looper - 1];
            const auto playing = std::any_of(looperState.tracks.begin(), looperState.tracks.end(), [](const auto& track) {
                return hasActiveTrackState(track.state);
            });
            visual.accent = state.selectedLooper == looper - 1 ? juce::Colour(0xff31b8d8) : (playing ? juce::Colour(0xff24d947) : visual.accent);
        }

        if (const auto track = suffixNumber(id, "vol_pan_t"); track > 0 && track <= loop_rigger::core::kTracksPerLooper) {
            const auto& target = state.loopers[state.selectedLooper].tracks[track - 1];
            setVisualValue(visual, control.showPan ? target.pan : target.volume);
        } else if (const auto looper = suffixNumber(id, "vol_pan_l"); looper > 0 && looper <= loop_rigger::core::kLoopers) {
            const auto& target = state.loopers[looper - 1];
            setVisualValue(visual, control.showPan ? target.pan : target.volume);
        } else if (id == "center_fx_dry_wet") {
            setVisualValue(visual, state.centerFx.parameters[0]);
        } else if (id == "center_fx_lfo1_speed") {
            setVisualValue(visual, state.centerFx.parameters[1]);
        } else if (id == "center_fx_lfo2_speed") {
            setVisualValue(visual, state.centerFx.parameters[2]);
        } else if (id == "center_fx_drop") {
            setVisualValue(visual, state.centerFx.parameters[3]);
        } else if (id == "top_vol_drop") {
            setVisualValue(visual, state.yaeltex.topFxParameters[0]);
        } else if (id == "top_reverb") {
            setVisualValue(visual, state.yaeltex.topFxParameters[1]);
        } else if (id == "top_transpose") {
            setVisualValue(visual, state.yaeltex.topFxParameters[2]);
        } else if (id == "top_phaser") {
            setVisualValue(visual, state.yaeltex.topFxParameters[3]);
        } else if (const auto joystick = suffixNumber(id, "center_fx_joystick_"); joystick > 0 && joystick <= loop_rigger::core::kCenterFxJoysticks) {
            setVisualValue(visual, state.centerFx.joysticks[joystick - 1]);
            visual.valueX = visual.value;
        } else if (const auto track = suffixNumber(id, "sidechain_stash_t"); track > 0 && track <= loop_rigger::core::kTracksPerLooper) {
            setVisualValue(visual, state.sidechain.depth[state.selectedLooper][track - 1]);
        } else if (const auto track = suffixNumber(id, "sidechain_decay_t"); track > 0 && track <= loop_rigger::core::kTracksPerLooper) {
            setVisualValue(visual, control.showPan ? state.sidechain.tension[track - 1] : state.sidechain.decay[track - 1]);
        } else if (id == "master_tempo") {
            setVisualValue(visual, loop_rigger::core::tempoPosition(state.transport.bpm));
        } else if (id == "master_pitch_shift") {
            setVisualValue(visual, state.master.parameters[1]);
        } else if (id == "master_volume") {
            setVisualValue(visual, state.master.parameters[2]);
        } else if (id == "master_pitch_dry_wet") {
            setVisualValue(visual, state.master.parameters[3]);
        } else if (id == "master_output_volume") {
            setVisualValue(visual, state.master.parameters[4]);
        } else if (id == "master_distortion") {
            setVisualValue(visual, state.master.parameters[5]);
        } else if (id == "master_pan") {
            setVisualValue(visual, state.master.parameters[6]);
        } else if (id == "master_distortion_dry_wet") {
            setVisualValue(visual, state.master.parameters[7]);
        }
    }

    WidgetVisualState visualStateFor(const SurfaceElement& element) const
    {
        WidgetVisualState state;
        if (element.role != SurfaceElementRole::Widget) {
            return state;
        }

        const auto* control = !element.widgetId.empty() ? findControl(element.widgetId) : nullptr;
        if (control == nullptr) {
            control = findControl(element.id);
        }
        if (control != nullptr) {
            state.hover = control->component != nullptr ? control->component->isMouseOver() : layoutHoverWidget_ == control->id;
            state.down = control->component != nullptr ? control->component->isMouseButtonDown() : layoutDownWidget_ == control->id;
            state.active = control->buttonLatched || control->activeUntilMs > juce::Time::getMillisecondCounterHiRes();
            state.active = state.active || isEngineActive(*control);
            if (control->id.startsWith("sidechain_stash_t") || control->id.startsWith("sidechain_decay_t")) {
                const auto& engineState = engine_.state();
                state.ringOff = !engineState.sidechain.enabled[engineState.selectedLooper];
            }
            if (const auto* gesture = clearFor(control->id))
                state.active = state.clearHighlight = gesture->led() != loop_rigger::control::ClearLooperGesture::idle;
            if (kind_ == SurfaceKind::Yaeltex && control->type == WidgetType::Knob && state.active) {
                state.down = true;
            }
            if (control->component == nullptr && control->type != WidgetType::Button) {
                state.hasValue = true;
                state.value = control->value;
                state.valueX = control->valueX;
                state.valueY = control->valueY;
            } else if (const auto* slider = dynamic_cast<const juce::Slider*>(control->component)) {
                state.hasValue = true;
                state.value = static_cast<float>(juce::jlimit(0.0, 1.0, slider->getValue()));
                state.valueX = state.value;
                state.valueY = 0.5F;
            }
            applyEngineValue(*control, state);
            if (kind_ == SurfaceKind::Yaeltex && control->feedback.has_value()) {
                const auto ledValue = yaeltexFeedbackValue(*control);
                state.accent = yaeltexLedColour(ledValue);
                if (state.clearHighlight) {
                    using Clear = loop_rigger::control::ClearLooperGesture;
                    if (ledValue == Clear::first)
                        state.accent = juce::Colour(0xff9be22d);
                    else if (ledValue == Clear::waiting)
                        state.accent = juce::Colour(0xffffac16);
                }
                const auto& palette = control->feedback->palette;
                if (control->id == "preset_on_off" || control->id == "preset_default")
                    state.active = ledValue != 0;
                else if (control->id.startsWith("top_grid_") || control->id.startsWith("remixer_mode_"))
                    state.active = ledValue != palette.off;
                else
                    state.active = state.active || (ledValue != palette.off && ledValue != palette.dim);
            }
        }
        return state;
    }

    void paintLayoutSurface(juce::Graphics& graphics)
    {
        const auto startTime = juce::Time::getMillisecondCounterHiRes();
        if (!editMode_) {
            ensureStaticLayoutImage();
            if (staticLayoutImage_.isValid()) {
                graphics.drawImageAt(staticLayoutImage_, 0, 0);
            } else {
                graphics.fillAll(juce::Colour(0xff090909));
            }
            paintLayoutWidgets(graphics);
            recordLayoutPaintProfile(juce::Time::getMillisecondCounterHiRes() - startTime);
            return;
        }

        graphics.fillAll(juce::Colour(0xff090909));
        graphics.setColour(juce::Colour(0xee151b20));
        graphics.fillRect(getLocalBounds().withHeight(48));

        for (const auto& element : layout_->elements) {
            paintLayoutDecoration(graphics, element);
        }
        paintEditOverlay(graphics);
        recordLayoutPaintProfile(juce::Time::getMillisecondCounterHiRes() - startTime);
    }

    void paintLayoutWidgets(juce::Graphics& graphics)
    {
        ensureLayoutCaches();
        const auto clip = graphics.getClipBounds();
        for (const auto index : layoutWidgetElementIndices_) {
            if (layoutVisualBounds_[index].intersects(clip)) {
                paintLayoutDecoration(graphics, layout_->elements[index]);
            }
        }
    }

    void recordLayoutPaintProfile(double elapsedMs) const
    {
        layoutPaintTotalMs_ += elapsedMs;
        layoutPaintMaxMs_ = std::max(layoutPaintMaxMs_, elapsedMs);
        ++layoutPaintSamples_;
        if (!profileLayoutGui_) {
            return;
        }
        if (layoutPaintSamples_ % 120 == 0) {
            juce::Logger::writeToLog(
                "layout-profile paint surface=" + juce::String(kind_ == SurfaceKind::Yaeltex ? "yaeltex" : "kaoss")
                + " samples=" + juce::String(layoutPaintSamples_)
                + " avg_ms=" + juce::String(layoutPaintTotalMs_ / static_cast<double>(layoutPaintSamples_), 3)
                + " max_ms=" + juce::String(layoutPaintMaxMs_, 3)
                + " widgets=" + juce::String(static_cast<int>(layoutWidgetElementIndices_.size()))
                + " elements=" + juce::String(static_cast<int>(layout_->elements.size())));
        }
    }

    void recordLayoutHitTestProfile(double elapsedMs, int scanned) const
    {
        layoutHitTestTotalMs_ += elapsedMs;
        layoutHitTestMaxMs_ = std::max(layoutHitTestMaxMs_, elapsedMs);
        layoutHitTestScannedTotal_ += scanned;
        ++layoutHitTestSamples_;
        if (!profileLayoutGui_) {
            return;
        }
        if (layoutHitTestSamples_ % 240 == 0) {
            juce::Logger::writeToLog(
                "layout-profile hit-test surface=" + juce::String(kind_ == SurfaceKind::Yaeltex ? "yaeltex" : "kaoss")
                + " samples=" + juce::String(layoutHitTestSamples_)
                + " avg_ms=" + juce::String(layoutHitTestTotalMs_ / static_cast<double>(layoutHitTestSamples_), 3)
                + " max_ms=" + juce::String(layoutHitTestMaxMs_, 3)
                + " avg_scanned=" + juce::String(static_cast<double>(layoutHitTestScannedTotal_) / static_cast<double>(layoutHitTestSamples_), 1)
                + " widgets=" + juce::String(static_cast<int>(layoutWidgetElementIndices_.size()))
                + " elements=" + juce::String(static_cast<int>(layout_->elements.size())));
        }
    }

    void paintEditOverlay(juce::Graphics& graphics)
    {
        if (!editMode_) {
            return;
        }

        for (int index = 0; index < static_cast<int>(layout_->elements.size()); ++index) {
            const auto& element = layout_->elements[static_cast<size_t>(index)];
            const auto bounds = scaledBounds(element.bounds);
            if (!bounds.intersects(graphics.getClipBounds())) {
                continue;
            }
            const auto selected = index == selectedElement_;
            graphics.setColour(selected ? juce::Colour(0xffffd21f) : juce::Colour(0x6631b8d8));
            graphics.drawRect(bounds, selected ? 2 : 1);
            if (selected) {
                graphics.fillRect(resizeHandle(bounds));
                graphics.setColour(juce::Colour(0xdd000000));
                auto labelBounds = bounds.withHeight(20).translated(0, -22);
                labelBounds.setWidth(juce::jmax(labelBounds.getWidth(), 260));
                graphics.fillRect(labelBounds);
                graphics.setColour(juce::Colours::white);
                const auto text = juce::String(element.id) + "  x=" + juce::String(element.bounds.x, 1)
                    + " y=" + juce::String(element.bounds.y, 1)
                    + " w=" + juce::String(element.bounds.width, 1)
                    + " h=" + juce::String(element.bounds.height, 1);
                graphics.drawText(text, labelBounds.reduced(4, 0), juce::Justification::centredLeft);
            }
        }
    }

    void paintLayoutDecoration(juce::Graphics& graphics, const SurfaceElement& element)
    {
        const auto bounds = scaledBounds(element.bounds);
        const auto paintBounds = element.role == SurfaceElementRole::Widget ? scaledBounds(visualSurfaceBounds(element)) : bounds;
        if (!paintBounds.intersects(graphics.getClipBounds())) {
            return;
        }
        const auto variant = juce::String(element.variant);
        const auto darkPanel = kind_ == SurfaceKind::Yaeltex ? juce::Colours::black : juce::Colour(0xff1d2023);
        const auto softPanel = kind_ == SurfaceKind::Yaeltex ? juce::Colour(0xff101010) : juce::Colour(0xff252b30);
        const auto border = kind_ == SurfaceKind::Yaeltex ? juce::Colour(0xffd00010) : juce::Colour(0xff454b4f);
        const auto state = visualStateFor(element);

        switch (element.shape) {
        case SurfaceElementShape::RoundRect:
            if (variant == "wood_frame") {
                graphics.setColour(juce::Colour(0xffc6904d));
                graphics.fillRoundedRectangle(bounds.toFloat(), 18.0F);
                graphics.setColour(juce::Colour(0xff7a4b21));
                graphics.drawRoundedRectangle(bounds.toFloat(), 18.0F, 4.0F);
            } else if (variant == "hardware_button" || variant == "interactive_button") {
                drawHardwareButton(graphics, bounds, element.label, buttonFill(juce::Colour(0xffe9edee), state), juce::Colours::black, 5.0F, state);
            } else if (variant == "kaoss_button") {
                drawHardwareButton(graphics, bounds, element.label, buttonFill(juce::Colour(0xff8090a0), state), juce::Colours::black, 6.0F, state);
            } else if (variant == "kaoss_light_button") {
                drawHardwareButton(graphics, bounds, element.label, buttonFill(juce::Colour(0xffbfc6db), state), juce::Colours::black, 6.0F, state);
            } else if (variant == "kaoss_red_button") {
                drawHardwareButton(graphics, bounds, element.label, buttonFill(juce::Colour(0xffd35a70), state), juce::Colours::black, 30.0F, state);
            } else if (variant.startsWith("arcade_")) {
                drawYaeltexArcadeButton(graphics, bounds, buttonFill(arcadeColour(variant), state), element.label, state);
            } else {
                graphics.setColour(variant == "display" ? juce::Colours::black : (variant == "top_deck" ? softPanel : darkPanel));
                graphics.fillRoundedRectangle(bounds.toFloat(), variant == "top_deck" ? 6.0F : 14.0F);
                graphics.setColour(border);
                graphics.drawRoundedRectangle(bounds.toFloat(), variant == "top_deck" ? 6.0F : 14.0F, 2.0F);
            }
            break;
        case SurfaceElementShape::Rect:
            if (variant == "xy_pad") {
                drawKaossPad(graphics, bounds);
            } else {
                graphics.setColour(variant == "inner_panel" ? juce::Colour(0xff131619) : darkPanel);
                graphics.fillRect(bounds);
                graphics.setColour(variant == "inner_panel" ? juce::Colour(0xff131619) : border);
                graphics.drawRect(bounds, variant == "faceplate" ? 2 : 1);
            }
            break;
        case SurfaceElementShape::Text:
            drawFittedLabel(graphics, element.label, bounds, juce::Colours::white, layoutFontSize(variant), 4.5F);
            break;
        case SurfaceElementShape::Circle:
            if (variant == "screw") {
                drawScrew(graphics, bounds.getCentreX(), bounds.getCentreY());
            } else if (variant == "led_red") {
                graphics.setColour(juce::Colour(0xffff3648));
                graphics.fillEllipse(bounds.toFloat());
            } else {
                graphics.setColour(darkPanel);
                graphics.fillEllipse(bounds.toFloat());
                graphics.setColour(border);
                graphics.drawEllipse(bounds.toFloat(), 2.0F);
            }
            break;
        case SurfaceElementShape::Line:
            graphics.setColour(juce::Colour(0xffeeeeee));
            graphics.drawLine(
                static_cast<float>(bounds.getX()),
                static_cast<float>(bounds.getY()),
                static_cast<float>(bounds.getRight()),
                static_cast<float>(bounds.getBottom()),
                2.0F);
            break;
        case SurfaceElementShape::Knob:
            if (variant == "metal_knob") {
                drawKaossMetalKnob(graphics, bounds.getCentreX(), bounds.getCentreY(), bounds.getWidth() / 2, element.label, state);
            } else {
                drawKnobInBounds(graphics, bounds, element.label, state);
            }
            break;
        case SurfaceElementShape::Fader:
            drawFader(graphics, bounds, state);
            break;
        case SurfaceElementShape::Joystick:
            drawJoystick(graphics, bounds, element.label, variant == "joystick_value_2" ? "Value 2" : "Value 1", state);
            break;
        }
    }
#endif

    juce::Font layoutFont(const juce::String& variant) const
    {
        return juce::Font(juce::FontOptions(layoutFontSize(variant)).withStyle("Bold"));
    }

    float layoutFontSize(const juce::String& variant) const
    {
        if (variant == "brand") {
            return 30.0F;
        }
        if (variant == "brand_sub") {
            return 18.0F;
        }
        if (variant == "display_text") {
            return 30.0F;
        }
        if (variant == "panel_label") {
            return 12.0F;
        }
        return 24.0F;
    }

    juce::Colour arcadeColour(const juce::String& variant) const
    {
        if (variant == "arcade_red") {
            return juce::Colour(0xffe32626);
        }
        if (variant == "arcade_blue") {
            return juce::Colour(0xff20aeea);
        }
        if (variant == "arcade_yellow") {
            return juce::Colour(0xffffd21f);
        }
        return juce::Colour(0xff24d947);
    }

    juce::Colour buttonFill(juce::Colour base, const WidgetVisualState& state) const
    {
        if (state.clearHighlight)
            return state.accent;
        if (state.down) {
            return base.interpolatedWith(state.accent, 0.45F);
        }
        if (state.active) {
            return base.interpolatedWith(state.accent, 0.32F);
        }
        if (state.hover) {
            return base.interpolatedWith(juce::Colour(0xff31b8d8), 0.24F).brighter(0.08F);
        }
        return base;
    }

    void drawFader(juce::Graphics& graphics, juce::Rectangle<int> area, WidgetVisualState state = WidgetVisualState())
    {
        const auto rail = area.withSizeKeepingCentre(14, area.getHeight());
        graphics.setColour(juce::Colour(0xff050505));
        graphics.fillRoundedRectangle(rail.toFloat(), 5.0F);
        graphics.setColour(juce::Colour(0xff20252a));
        graphics.drawRoundedRectangle(rail.toFloat(), 5.0F, 1.0F);
        graphics.setColour(juce::Colour(0xffd8d0c6));
        const auto thumbHeight = juce::jlimit(18, 32, area.getHeight() / 4);
        const auto thumbY = state.hasValue
            ? area.getBottom() - static_cast<int>(std::round(static_cast<float>(area.getHeight()) * state.value)) - thumbHeight / 2
            : area.getY() + area.getHeight() / 2 - thumbHeight / 2;
        const auto thumb = area.withHeight(thumbHeight).withY(juce::jlimit(area.getY(), area.getBottom() - thumbHeight, thumbY));
        graphics.fillRoundedRectangle(thumb.toFloat(), 4.0F);
        graphics.setColour(juce::Colour(0xfff3eadf));
        graphics.fillRoundedRectangle(thumb.reduced(2, 2).toFloat(), 3.0F);
        if (state.down || state.hover) {
            graphics.setColour(state.down ? juce::Colour(0xffff3155) : juce::Colour(0xffffd6dc));
            graphics.drawRoundedRectangle(thumb.expanded(2, 2).toFloat(), 5.0F, state.down ? 2.0F : 1.2F);
        }
    }

    void drawKaossPad(juce::Graphics& graphics, juce::Rectangle<int> pad)
    {
        graphics.setColour(juce::Colour(0xff2e3337));
        graphics.fillRoundedRectangle(pad.expanded(42, 38).toFloat(), 8.0F);
        graphics.setColour(juce::Colour(0xff090b0e));
        graphics.fillRoundedRectangle(pad.toFloat(), 8.0F);
        graphics.setColour(juce::Colour(0xffd01824));
        graphics.drawRoundedRectangle(pad.toFloat(), 8.0F, 4.0F);
        graphics.setColour(juce::Colour(0x55d01824));
        for (int x = 1; x < 8; ++x) {
            const auto gx = pad.getX() + x * pad.getWidth() / 8;
            graphics.drawVerticalLine(gx, static_cast<float>(pad.getY()), static_cast<float>(pad.getBottom()));
        }
        for (int y = 1; y < 6; ++y) {
            const auto gy = pad.getY() + y * pad.getHeight() / 6;
            graphics.drawHorizontalLine(gy, static_cast<float>(pad.getX()), static_cast<float>(pad.getRight()));
        }
        graphics.setColour(juce::Colour(0x77ff2638));
        for (int index = 0; index < 16; ++index) {
            const auto cellX = index % 8;
            const auto cellY = (index * 5) % 6;
            graphics.fillRect(
                pad.getX() + cellX * pad.getWidth() / 8 + 4,
                pad.getY() + cellY * pad.getHeight() / 6 + 4,
                pad.getWidth() / 8 - 8,
                pad.getHeight() / 6 - 8);
        }
    }

    void drawScrew(juce::Graphics& graphics, int x, int y)
    {
        graphics.setColour(juce::Colour(0xff050505));
        graphics.fillEllipse(static_cast<float>(x - 5), static_cast<float>(y - 5), 10.0F, 10.0F);
        graphics.setColour(juce::Colour(0xff343434));
        graphics.drawLine(static_cast<float>(x - 3), static_cast<float>(y + 2), static_cast<float>(x + 3), static_cast<float>(y - 2), 1.2F);
    }

    void drawPanelLabel(juce::Graphics& graphics, const juce::String& text, juce::Rectangle<int> area, float size = 11.0F)
    {
        drawFittedLabel(graphics, text, area, juce::Colour(0xfff0f0f0), size, 5.5F);
    }

    void drawFittedLabel(
        juce::Graphics& graphics,
        const juce::String& text,
        juce::Rectangle<int> area,
        juce::Colour colour,
        float preferredSize,
        float minimumSize = 6.0F)
    {
        if (text.isEmpty() || area.isEmpty()) {
            return;
        }

        auto size = preferredSize;
        auto font = juce::Font(juce::FontOptions(size).withStyle("Bold"));
        const auto maxWidth = static_cast<float>(juce::jmax(1, area.reduced(2, 0).getWidth()));
        juce::StringArray lines;
        lines.addLines(text);
        if (lines.isEmpty()) {
            lines.add(text);
        }
        auto maxLineWidth = [&lines](const juce::Font& candidateFont) {
            auto width = 0.0F;
            for (const auto& line : lines) {
                width = std::max(width, textWidth(candidateFont, line));
            }
            return width;
        };
        while (size > minimumSize
               && (maxLineWidth(font) > maxWidth
                   || static_cast<float>(lines.size()) * font.getHeight() > static_cast<float>(area.getHeight()))) {
            size -= 0.5F;
            font = juce::Font(juce::FontOptions(size).withStyle("Bold"));
        }
        graphics.setColour(juce::Colour(0xfff0f0f0));
        graphics.setColour(colour);
        graphics.setFont(font);
        const auto lineHeight = juce::jmax(1, static_cast<int>(std::ceil(font.getHeight())));
        const auto totalHeight = lineHeight * lines.size();
        auto lineArea = area.reduced(1, 0).withHeight(totalHeight).withCentre(area.getCentre());
        for (const auto& line : lines) {
            graphics.drawText(line, lineArea.removeFromTop(lineHeight), juce::Justification::centred, false);
        }
    }

    static float textWidth(const juce::Font& font, const juce::String& text)
    {
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText(font, text, 0.0F, 0.0F);
        return glyphs.getBoundingBox(0, glyphs.getNumGlyphs(), true).getWidth();
    }

    void drawHardwareButton(
        juce::Graphics& graphics,
        juce::Rectangle<int> area,
        const juce::String& text,
        juce::Colour fill,
        juce::Colour textColour,
        float corner = 4.0F,
        WidgetVisualState state = WidgetVisualState())
    {
        if (kind_ == SurfaceKind::Yaeltex && text.isNotEmpty()) {
            drawYaeltexKeycapButton(graphics, area, text, fill, textColour, corner, state);
            return;
        }

        if (state.down) {
            area.translate(1, 1);
        }
        const auto displayFill = state.down
            ? fill
            : (state.active ? fill.brighter(0.18F) : (state.hover ? fill.interpolatedWith(juce::Colour(0xff31b8d8), 0.20F).brighter(0.10F) : fill));
        graphics.setColour(juce::Colour(0x77000000));
        graphics.fillRoundedRectangle(area.translated(2, 2).toFloat(), corner);
        graphics.setColour(displayFill);
        graphics.fillRoundedRectangle(area.toFloat(), corner);
        graphics.setColour(state.hover || state.down || state.active ? state.accent : juce::Colour(0xff9ca4a8));
        graphics.drawRoundedRectangle(area.toFloat(), corner, state.hover || state.down || state.active ? 1.8F : 1.0F);
        if (text.isNotEmpty()) {
            drawFittedLabel(graphics, text, area.reduced(3), textColour, 12.0F, 6.0F);
        }
        if (state.hover || state.down || state.active) {
            graphics.setColour(state.down ? juce::Colour(0xddffffff) : state.accent.withAlpha(state.active ? 0.80F : 0.66F));
            graphics.drawRoundedRectangle(area.reduced(1).toFloat(), corner, state.down ? 2.6F : 2.0F);
        }
    }

    void drawYaeltexKeycapButton(
        juce::Graphics& graphics,
        juce::Rectangle<int> area,
        const juce::String& text,
        juce::Colour fill,
        juce::Colour textColour,
        float corner,
        WidgetVisualState state)
    {
        auto shifted = area;
        if (state.down) {
            shifted.translate(1, 1);
        }
        const auto displayFill = state.down || state.clearHighlight
            ? fill
            : (state.active ? fill.brighter(0.18F) : (state.hover ? fill.interpolatedWith(juce::Colour(0xff31b8d8), 0.20F).brighter(0.10F) : fill));

        const auto labelHeight = juce::jlimit(10, 16, shifted.getHeight() / 3);
        auto keycap = shifted.withTrimmedBottom(labelHeight);
        if (keycap.getHeight() < 12) {
            keycap = shifted;
        }
        auto labelArea = shifted.withTop(keycap.getBottom()).withHeight(labelHeight);

        graphics.setColour(juce::Colour(0x77000000));
        graphics.fillRoundedRectangle(keycap.translated(2, 2).toFloat(), corner);
        graphics.setColour(displayFill);
        graphics.fillRoundedRectangle(keycap.toFloat(), corner);
        if (state.hasValue && (state.active || state.value > 0.0F)) {
            const auto progressTrack = keycap.withTop(keycap.getBottom() - 4).reduced(2, 0);
            graphics.setColour(juce::Colour(0x99000000));
            graphics.fillRoundedRectangle(progressTrack.toFloat(), 1.0F);
            auto progressFill = progressTrack;
            progressFill.setWidth(static_cast<int>(std::round(
                static_cast<float>(progressTrack.getWidth()) * juce::jlimit(0.0F, 1.0F, state.value))));
            graphics.setColour(state.accent);
            graphics.fillRoundedRectangle(progressFill.toFloat(), 1.0F);
        }
        graphics.setColour(state.hover || state.down || state.active ? state.accent : juce::Colour(0xff9ca4a8));
        graphics.drawRoundedRectangle(keycap.toFloat(), corner, state.hover || state.down || state.active ? 1.8F : 1.0F);

        if (!labelArea.isEmpty()) {
            graphics.setColour(juce::Colour(0xffe7e8e2));
            graphics.fillRoundedRectangle(labelArea.reduced(1, 0).toFloat(), 1.5F);
            drawFittedLabel(graphics, text, labelArea, textColour, 8.5F, 4.5F);
        }

        if (state.hover || state.down || state.active) {
            graphics.setColour(state.down ? juce::Colour(0xddffffff) : state.accent.withAlpha(state.active ? 0.80F : 0.66F));
            graphics.drawRoundedRectangle(keycap.reduced(1).toFloat(), corner, state.down ? 2.6F : 2.0F);
        }
    }

    void drawKnob(juce::Graphics& graphics, int centreX, int centreY, int radius, const juce::String& label, WidgetVisualState state = WidgetVisualState())
    {
        graphics.setColour(juce::Colour(0xffd8d8d8));
        for (int tick = 0; !state.ringOff && tick < 19; ++tick) {
            const auto angle = juce::MathConstants<float>::pi * (0.72F + static_cast<float>(tick) * 1.56F / 18.0F);
            const auto inner = static_cast<float>(radius + 9);
            const auto outer = static_cast<float>(radius + 18);
            const auto x1 = static_cast<float>(centreX) + std::cos(angle) * inner;
            const auto y1 = static_cast<float>(centreY) + std::sin(angle) * inner;
            const auto x2 = static_cast<float>(centreX) + std::cos(angle) * outer;
            const auto y2 = static_cast<float>(centreY) + std::sin(angle) * outer;
            graphics.drawLine(x1, y1, x2, y2, 2.0F);
        }

        graphics.setColour(juce::Colour(0xff070707));
        graphics.fillEllipse(static_cast<float>(centreX - radius), static_cast<float>(centreY - radius), static_cast<float>(radius * 2), static_cast<float>(radius * 2));
        if (state.hover || state.down || state.active) {
            graphics.setColour(state.down ? juce::Colour(0x7731b8d8) : (state.active ? juce::Colour(0x6631b8d8) : juce::Colour(0x4425a9c8)));
            graphics.fillEllipse(static_cast<float>(centreX - radius), static_cast<float>(centreY - radius), static_cast<float>(radius * 2), static_cast<float>(radius * 2));
        }
        graphics.setColour(juce::Colour(0xff303030));
        graphics.drawEllipse(static_cast<float>(centreX - radius), static_cast<float>(centreY - radius), static_cast<float>(radius * 2), static_cast<float>(radius * 2), 2.0F);
        graphics.setColour(juce::Colour(0xfff2f2f2));
        const auto value = state.hasValue ? state.value : 0.68F;
        const auto angle = juce::MathConstants<float>::pi * (0.72F + value * 1.56F);
        const auto pointerInner = static_cast<float>(radius * 0.15F);
        const auto pointerOuter = static_cast<float>(radius * 0.9F);
        graphics.drawLine(
            static_cast<float>(centreX) + std::cos(angle) * pointerInner,
            static_cast<float>(centreY) + std::sin(angle) * pointerInner,
            static_cast<float>(centreX) + std::cos(angle) * pointerOuter,
            static_cast<float>(centreY) + std::sin(angle) * pointerOuter,
            5.0F);
        drawPanelLabel(graphics, label, {centreX - 52, centreY + radius + 15, 104, 16}, 9.5F);
    }

    void drawKnobInBounds(juce::Graphics& graphics, juce::Rectangle<int> area, const juce::String& label, WidgetVisualState state = WidgetVisualState())
    {
        auto labelArea = area.removeFromBottom(18);
        const auto knobArea = area.reduced(2, 2).withTrimmedBottom(4);
        const auto outerRadius = juce::jmax(14, juce::jmin(knobArea.getWidth(), knobArea.getHeight()) / 2);
        const auto radius = juce::jmax(8, outerRadius - 18);
        drawKnob(graphics, knobArea.getCentreX(), knobArea.getCentreY(), radius, {}, state);
        drawPanelLabel(graphics, label, labelArea, 9.5F);
    }

    void drawJoystick(juce::Graphics& graphics, juce::Rectangle<int> area, const juce::String& rangeLabel, const juce::String& valueLabel, WidgetVisualState state = WidgetVisualState())
    {
        graphics.setColour(juce::Colour(0xff111111));
        graphics.fillRoundedRectangle(area.toFloat(), 12.0F);
        graphics.setColour(state.down ? juce::Colour(0xff31b8d8) : (state.hover || state.active ? juce::Colour(0xff5c6d75) : juce::Colour(0xff282828)));
        graphics.drawRoundedRectangle(area.toFloat(), 12.0F, state.down ? 5.0F : 4.0F);
        auto well = area.reduced(17);
        graphics.setColour(juce::Colour(0xff050505));
        graphics.fillRoundedRectangle(well.toFloat(), 7.0F);
        graphics.setColour(state.down ? juce::Colour(0xff31b8d8) : (state.hover || state.active ? juce::Colour(0xff435057) : juce::Colour(0xff1f1f1f)));
        graphics.drawRoundedRectangle(well.toFloat(), 7.0F, state.down ? 2.5F : 2.0F);
        graphics.setColour(state.down ? juce::Colour(0xff303a3f) : juce::Colour(0xff202020));
        constexpr auto handleDiameter = 24.0F;
        constexpr auto handleRadius = handleDiameter * 0.5F;
        const auto maxOffsetX = juce::jmax(0.0F, static_cast<float>(well.getWidth()) * 0.5F - handleRadius);
        const auto maxOffsetY = juce::jmax(0.0F, static_cast<float>(well.getHeight()) * 0.5F - handleRadius);
        const auto offsetX = state.hasValue ? static_cast<int>(std::round((state.valueX - 0.5F) * 2.0F * static_cast<float>(maxOffsetX))) : 0;
        const auto offsetY = state.hasValue ? static_cast<int>(std::round((state.valueY - 0.5F) * 2.0F * static_cast<float>(maxOffsetY))) : 0;
        graphics.fillEllipse(
            static_cast<float>(well.getCentreX()) - handleRadius + static_cast<float>(offsetX),
            static_cast<float>(well.getCentreY()) - handleRadius + static_cast<float>(offsetY),
            handleDiameter,
            handleDiameter);
        graphics.setColour(state.down ? juce::Colour(0xffd8f4fb) : (state.hover || state.active ? juce::Colour(0xff8a969b) : juce::Colour(0xff565656)));
        graphics.drawLine(
            static_cast<float>(well.getCentreX()) - handleRadius + 2.0F + static_cast<float>(offsetX),
            static_cast<float>(well.getCentreY()) - handleRadius + 2.0F + static_cast<float>(offsetY),
            static_cast<float>(well.getCentreX()) + handleRadius - 2.0F + static_cast<float>(offsetX),
            static_cast<float>(well.getCentreY()) + handleRadius - 2.0F + static_cast<float>(offsetY),
            3.0F);
        drawPanelLabel(graphics, valueLabel, {area.getRight() - 22, area.getY() + 8, 18, area.getHeight() - 16}, 12.0F);
        drawPanelLabel(graphics, rangeLabel, {area.getX(), area.getBottom() + 8, area.getWidth(), 18}, 13.0F);
    }

    void drawYaeltexButtonGrid(juce::Graphics& graphics, int x, int y, int columns, int rows, const juce::StringArray& labels)
    {
        int labelIndex = 0;
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                const auto label = labelIndex < labels.size() ? labels[labelIndex] : juce::String();
                drawHardwareButton(graphics, {x + column * 70, y + row * 50, 54, 30}, label, juce::Colour(0xffe9edee), juce::Colours::black, 5.0F);
                ++labelIndex;
            }
        }
    }

    void drawYaeltexArcadeButton(juce::Graphics& graphics, juce::Rectangle<int> area, juce::Colour colour, const juce::String& label, WidgetVisualState state = WidgetVisualState())
    {
        auto buttonArea = area.toFloat();
        if (state.down) {
            buttonArea.translate(2.0F, 2.0F);
        }
        const auto diameter = juce::jmin(buttonArea.getWidth(), buttonArea.getHeight());
        buttonArea = buttonArea.withSizeKeepingCentre(diameter, diameter);
        const auto shadow = buttonArea.translated(diameter * 0.07F, diameter * 0.07F);
        graphics.setColour(juce::Colour(0xaa000000));
        graphics.fillEllipse(shadow);
        graphics.setColour(colour);
        graphics.fillEllipse(buttonArea);
        graphics.setColour(colour.brighter(0.45F));
        graphics.fillEllipse(
            buttonArea.getX() + diameter * 0.12F,
            buttonArea.getY() + diameter * 0.10F,
            diameter * 0.44F,
            diameter * 0.26F);
        graphics.setColour(juce::Colour(0xff101010));
        graphics.drawEllipse(buttonArea, 2.0F);
        if (state.hover || state.down || state.active) {
            graphics.setColour(state.down ? juce::Colour(0xddffffff) : (state.active ? juce::Colour(0xaa31b8d8) : juce::Colour(0x66ffffff)));
            graphics.drawEllipse(buttonArea.reduced(2.0F), state.down ? 3.0F : 2.0F);
        }
        drawPanelLabel(
            graphics,
            label,
            {
                static_cast<int>(std::round(buttonArea.getRight() - diameter * 0.30F)),
                static_cast<int>(std::round(buttonArea.getBottom() - diameter * 0.30F)),
                static_cast<int>(std::round(diameter * 0.35F)),
                static_cast<int>(std::round(diameter * 0.28F)),
            },
            13.0F);
    }

    void drawKaossMetalKnob(juce::Graphics& graphics, int centreX, int centreY, int radius, const juce::String& label, WidgetVisualState state = WidgetVisualState())
    {
        graphics.setColour(juce::Colour(0xffc7b7a2));
        graphics.fillEllipse(static_cast<float>(centreX - radius), static_cast<float>(centreY - radius), static_cast<float>(radius * 2), static_cast<float>(radius * 2));
        graphics.setColour(juce::Colour(0xff2f2926));
        graphics.fillEllipse(static_cast<float>(centreX - radius + 10), static_cast<float>(centreY - radius + 10), static_cast<float>((radius - 10) * 2), static_cast<float>((radius - 10) * 2));
        if (state.hover || state.down) {
            graphics.setColour(state.down ? juce::Colour(0x66ffffff) : juce::Colour(0x33ffffff));
            graphics.fillEllipse(static_cast<float>(centreX - radius + 10), static_cast<float>(centreY - radius + 10), static_cast<float>((radius - 10) * 2), static_cast<float>((radius - 10) * 2));
        }
        graphics.setColour(juce::Colour(0xfff4eadc));
        const auto value = state.hasValue ? state.value : 0.68F;
        const auto angle = juce::MathConstants<float>::pi * (0.72F + value * 1.56F);
        graphics.drawLine(
            static_cast<float>(centreX),
            static_cast<float>(centreY),
            static_cast<float>(centreX) + std::cos(angle) * static_cast<float>(radius - 5),
            static_cast<float>(centreY) + std::sin(angle) * static_cast<float>(radius - 5),
            3.0F);
        graphics.setColour(juce::Colour(0xffd6d9dc));
        graphics.setFont(juce::Font(juce::FontOptions(11.0F).withStyle("Bold")));
        graphics.drawText(label, centreX - 52, centreY - radius - 34, 104, 28, juce::Justification::centred);
    }

    void paintKaoss(juce::Graphics& graphics)
    {
        graphics.fillAll(juce::Colour(0xff090909));

        auto body = surfaceBodyBounds();
        graphics.setColour(juce::Colour(0xff1d2023));
        graphics.fillRoundedRectangle(body.toFloat(), 18.0F);
        graphics.setColour(juce::Colour(0xff454b4f));
        graphics.drawRoundedRectangle(body.toFloat(), 18.0F, 3.0F);
        graphics.setColour(juce::Colour(0xff131619));
        graphics.fillRect(body.reduced(220, 100));

        auto topDeck = body.reduced(180, 36).removeFromTop(190);
        graphics.setColour(juce::Colour(0xff252b30));
        graphics.fillRoundedRectangle(topDeck.toFloat(), 6.0F);

        drawPanelLabel(graphics, "INPUT VOLUME", {body.getX() + 40, body.getY() + 52, 110, 22}, 11.0F);
        drawPanelLabel(graphics, "FX DEPTH", {body.getX() + 40, body.getY() + 186, 110, 22}, 11.0F);
        drawKaossMetalKnob(graphics, body.getRight() - 88, body.getY() + 116, 34, "PROGRAM\nBPM");

        graphics.setColour(juce::Colour(0xff070707));
        graphics.fillRoundedRectangle(static_cast<float>(body.getX() + 66), static_cast<float>(body.getY() + 360), 18.0F, 230.0F, 5.0F);
        graphics.setColour(juce::Colour(0xffd8d0c6));
        graphics.fillRoundedRectangle(static_cast<float>(body.getX() + 47), static_cast<float>(body.getY() + 346), 58.0F, 18.0F, 3.0F);
        drawHardwareButton(graphics, {body.getX() + 42, body.getY() + 640, 94, 46}, "HOLD", juce::Colour(0xffbec3dc), juce::Colours::black, 6.0F);

        drawFittedLabel(graphics, "KORG", {body.getX() + 220, body.getY() + 42, 160, 44}, juce::Colours::white, 34.0F, 8.0F);
        drawFittedLabel(graphics, "KAOSS PAD", {body.getX() + 405, body.getY() + 42, 240, 44}, juce::Colours::white, 31.0F, 8.0F);
        drawFittedLabel(graphics, "KP3+", {body.getRight() - 300, body.getY() + 50, 120, 34}, juce::Colours::white, 24.0F, 8.0F);

        auto display = juce::Rectangle<int>(body.getX() + 410, body.getY() + 104, 160, 54);
        graphics.setColour(juce::Colours::black);
        graphics.fillRoundedRectangle(display.toFloat(), 4.0F);
        drawFittedLabel(graphics, "FLT.1", display, juce::Colour(0xffff3155), 34.0F, 8.0F);
        drawHardwareButton(graphics, {display.getRight() + 22, display.getY(), 72, 24}, "PROG", juce::Colours::black, juce::Colours::white, 4.0F);
        drawHardwareButton(graphics, {display.getRight() + 104, display.getY(), 80, 24}, "WRITE", juce::Colour(0xff8190a0), juce::Colours::black, 4.0F);
        drawHardwareButton(graphics, {display.getRight() + 104, display.getY() + 35, 80, 24}, "SHIFT", juce::Colour(0xff8190a0), juce::Colours::black, 4.0F);

        graphics.setColour(juce::Colour(0xffb4b8bb));
        graphics.drawLine(static_cast<float>(body.getX() + 214), static_cast<float>(body.getY() + 196), static_cast<float>(body.getRight() - 214), static_cast<float>(body.getY() + 196), 2.0F);
        drawPanelLabel(graphics, "PROGRAM MEMORY", {body.getX() + 430, body.getY() + 176, 220, 18}, 12.0F);

        const auto pad = kaossPadBounds();
        graphics.setColour(juce::Colour(0xff2e3337));
        graphics.fillRoundedRectangle(pad.expanded(42, 38).toFloat(), 8.0F);
        graphics.setColour(juce::Colour(0xff090b0e));
        graphics.fillRoundedRectangle(pad.toFloat(), 8.0F);
        graphics.setColour(juce::Colour(0xffd01824));
        graphics.drawRoundedRectangle(pad.toFloat(), 8.0F, 4.0F);
        graphics.setColour(juce::Colour(0x55d01824));
        for (int x = 1; x < 8; ++x) {
            const auto gx = pad.getX() + x * pad.getWidth() / 8;
            graphics.drawVerticalLine(gx, static_cast<float>(pad.getY()), static_cast<float>(pad.getBottom()));
        }
        for (int y = 1; y < 6; ++y) {
            const auto gy = pad.getY() + y * pad.getHeight() / 6;
            graphics.drawHorizontalLine(gy, static_cast<float>(pad.getX()), static_cast<float>(pad.getRight()));
        }
        graphics.setColour(juce::Colour(0x77ff2638));
        for (int index = 0; index < 16; ++index) {
            const auto cellX = index % 8;
            const auto cellY = (index * 5) % 6;
            graphics.fillRect(
                pad.getX() + cellX * pad.getWidth() / 8 + 4,
                pad.getY() + cellY * pad.getHeight() / 6 + 4,
                pad.getWidth() / 8 - 8,
                pad.getHeight() / 6 - 8);
        }

        drawHardwareButton(graphics, {body.getRight() - 126, body.getY() + 214, 78, 62}, "TAP/\nRANGE", juce::Colour(0xffd35a70), juce::Colours::black, 30.0F);
        drawHardwareButton(graphics, {body.getRight() - 118, body.getY() + 354, 78, 44}, "AUTO BPM", juce::Colour(0xffbfc6db), juce::Colours::black, 6.0F);
        drawHardwareButton(graphics, {body.getRight() - 118, body.getY() + 436, 78, 44}, "PAD\nMOTION", juce::Colour(0xff8090a0), juce::Colours::black, 6.0F);
        drawHardwareButton(graphics, {body.getRight() - 118, body.getY() + 514, 78, 44}, "MUTE", juce::Colour(0xff8090a0), juce::Colours::black, 6.0F);
        drawHardwareButton(graphics, {body.getRight() - 128, body.getY() + 618, 92, 50}, "SAMPLING", juce::Colour(0xff6d7f90), juce::Colours::black, 6.0F);

        drawPanelLabel(graphics, "SAMPLE BANK", {body.getX() + 360, body.getBottom() - 154, 420, 18}, 12.0F);
    }

    void paintYaeltex(juce::Graphics& graphics)
    {
        graphics.fillAll(juce::Colour(0xff090909));

        auto frame = getLocalBounds().reduced(18);
        graphics.setColour(juce::Colour(0xffc6904d));
        graphics.fillRoundedRectangle(frame.toFloat(), 18.0F);
        graphics.setColour(juce::Colour(0xff7a4b21));
        graphics.drawRoundedRectangle(frame.toFloat(), 18.0F, 4.0F);

        auto body = surfaceBodyBounds();
        graphics.setColour(juce::Colours::black);
        graphics.fillRect(body);
        graphics.setColour(juce::Colour(0xffd00010));
        graphics.drawRect(body, 2);

        drawScrew(graphics, body.getX() + 14, body.getY() + 14);
        drawScrew(graphics, body.getRight() - 14, body.getY() + 14);
        drawScrew(graphics, body.getX() + 14, body.getBottom() - 14);
        drawScrew(graphics, body.getRight() - 14, body.getBottom() - 14);

        graphics.setColour(juce::Colours::white);
        graphics.setFont(juce::Font(juce::FontOptions(34.0F).withStyle("Bold")));
        graphics.drawText("LIVELOOPING", body.getX() + 58, body.getY() + 24, 300, 42, juce::Justification::centredLeft);
        graphics.setFont(juce::Font(juce::FontOptions(18.0F).withStyle("Bold")));
        graphics.drawText("YAELTEX", body.getX() + 62, body.getY() + 64, 150, 24, juce::Justification::centredLeft);

        graphics.setColour(juce::Colour(0xffeeeeee));
        const int left = body.getX() + 34;
        const int top = body.getY() + 114;
        const int right = body.getRight() - 34;
        graphics.drawLine(static_cast<float>(left), static_cast<float>(top), static_cast<float>(right), static_cast<float>(top), 2.0F);
        graphics.drawLine(static_cast<float>(left), static_cast<float>(top + 160), static_cast<float>(right), static_cast<float>(top + 160), 2.0F);
        graphics.drawLine(static_cast<float>(left), static_cast<float>(top + 310), static_cast<float>(right), static_cast<float>(top + 310), 2.0F);
        graphics.drawVerticalLine(body.getX() + 560, static_cast<float>(top), static_cast<float>(body.getBottom() - 40));
        graphics.drawVerticalLine(body.getX() + 995, static_cast<float>(body.getY() + 18), static_cast<float>(body.getBottom() - 40));

        drawYaeltexButtonGrid(graphics, body.getX() + 720, body.getY() + 24, 4, 2, {"4", "2", "1", "1/2", "1/4", "1/8", "1/16", "1/32"});
        drawYaeltexButtonGrid(graphics, body.getX() + 118, body.getY() + 158, 8, 2, {"Mute T1", "Mute T2", "Mute T3", "Mute T4", "Mute L1", "Mute L2", "Mute L3", "Mute L4", "Inv T1", "Inv T2", "Inv T3", "Inv T4", "Inv L1", "Inv L2", "Inv L3", "Inv L4"});
        drawYaeltexButtonGrid(graphics, body.getX() + 622, body.getY() + 312, 6, 2, {"FX1", "FX2", "FX3", "FX4", "FX5", "B1", "FX6", "FX7", "FX8", "FX9", "FX10", "B4"});
        drawYaeltexButtonGrid(graphics, body.getX() + 1010, body.getY() + 330, 4, 8, {"FRZ", "Drop", "Extra", "REC", "RST", "RST all", "Extra 2", "STOP", "Gate", "Gate all", "Extra 3", "REV", "CTRL", "Min/Maj", "Nat.", "Reverb", "I", "V", "Harm.", "Delay", "II", "VI", "Melod.", "Phaser", "III", "VII", "", "", "IV", "VIII", "Rand", "CLEAR"});
        drawYaeltexButtonGrid(graphics, body.getX() + 622, body.getY() + 636, 8, 2, {"Ani.1", "Ani.2", "Ani.3", "Ani.4", "Ani.5", "Ani.6", "Ani.7", "Ani.8", "On/off", "Default", "Pr.1", "Pr.2", "Pr.3", "Pr.4", "Pr.5", "Pr.6"});

        for (int i = 0; i < 4; ++i) {
            drawKnob(graphics, body.getX() + 650 + i * 120, body.getY() + 262, 24, i == 0 ? "Dry/Wet" : (i == 1 ? "LFO1 Speed" : (i == 2 ? "LFO2 Speed" : "Drop FX")));
            drawKnob(graphics, body.getX() + 875 + i * 120, body.getY() + 110, 24, i == 0 ? "Vol/Drop" : (i == 1 ? "Reverb" : (i == 2 ? "Transpose" : "Phaser")));
            drawKnob(graphics, body.getX() + 105 + i * 145, body.getY() + 705, 28, "Vol/Pan T" + juce::String(i + 1));
            drawKnob(graphics, body.getX() + 665 + i * 116, body.getY() + 744, 23, "Sidechain");
        }

        drawJoystick(graphics, {body.getX() + 610, body.getY() + 420, 96, 96}, "Range 1", "Value 1");
        drawJoystick(graphics, {body.getX() + 820, body.getY() + 420, 96, 96}, "Range 2", "Value 2");

        const int masterX = body.getX() + 1245;
        drawKnob(graphics, masterX, body.getY() + 330, 30, "Master tempo");
        drawKnob(graphics, masterX + 120, body.getY() + 330, 30, "Pitch shift");
        drawKnob(graphics, masterX, body.getY() + 465, 30, "Master vol.");
        drawKnob(graphics, masterX + 120, body.getY() + 465, 30, "Pitch dry/wet");
        drawKnob(graphics, masterX, body.getY() + 600, 30, "VOLUME");
        drawKnob(graphics, masterX + 120, body.getY() + 600, 30, "Distortion");
        drawKnob(graphics, masterX, body.getY() + 735, 30, "Pan");
        drawKnob(graphics, masterX + 120, body.getY() + 735, 30, "Dist dry/wet");

        drawYaeltexArcadeButton(graphics, {body.getX() + 1130, body.getY() + 648, 68, 68}, juce::Colour(0xff24d947), "1");
        drawYaeltexArcadeButton(graphics, {body.getX() + 1212, body.getY() + 648, 68, 68}, juce::Colour(0xffe32626), "2");
        drawYaeltexArcadeButton(graphics, {body.getX() + 1294, body.getY() + 648, 68, 68}, juce::Colour(0xff20aeea), "3");
        drawYaeltexArcadeButton(graphics, {body.getX() + 1376, body.getY() + 648, 68, 68}, juce::Colour(0xffffd21f), "4");
        drawYaeltexArcadeButton(graphics, {body.getX() + 1130, body.getY() + 735, 68, 68}, juce::Colour(0xff24d947), "5");
        drawYaeltexArcadeButton(graphics, {body.getX() + 1212, body.getY() + 735, 68, 68}, juce::Colour(0xffe32626), "6");
        drawYaeltexArcadeButton(graphics, {body.getX() + 1294, body.getY() + 735, 68, 68}, juce::Colour(0xff20aeea), "7");
        drawYaeltexArcadeButton(graphics, {body.getX() + 1376, body.getY() + 735, 68, 68}, juce::Colour(0xffffd21f), "8");
    }

    juce::Rectangle<int> kaossPadBounds() const
    {
        const auto body = surfaceBodyBounds();
        return {body.getX() + 270, body.getY() + 320, 560, 300};
    }

    juce::Rectangle<int> surfaceBodyBounds() const
    {
        if (kind_ == SurfaceKind::Yaeltex) {
            return getLocalBounds().reduced(18).reduced(26);
        }
        return getLocalBounds().reduced(22);
    }

    juce::Rectangle<int> gridCell(const juce::Rectangle<int>& origin, int row, int column, int horizontalGap, int verticalGap, int width = 1, int height = 1) const
    {
        return {
            origin.getX() + column * (origin.getWidth() + horizontalGap),
            origin.getY() + row * (origin.getHeight() + verticalGap),
            width * origin.getWidth() + (width - 1) * horizontalGap,
            height * origin.getHeight() + (height - 1) * verticalGap,
        };
    }

    juce::Rectangle<int> yaeltexGroupOrigin(const juce::String& groupName) const
    {
        const auto body = surfaceBodyBounds();
        if (groupName == "looper_select") {
            return {body.getX() + 58, body.getY() + 308, 76, 64};
        }
        if (groupName == "sample_length") {
            return {body.getX() + 58, body.getY() + 406, 52, 40};
        }
        if (groupName == "track_record") {
            return {body.getX() + 58, body.getY() + 512, 76, 56};
        }
        if (groupName == "track_clear") {
            return {body.getX() + 58, body.getY() + 604, 76, 48};
        }
        if (groupName == "track_volume_pan") {
            return {body.getX() + 66, body.getY() + 666, 78, 78};
        }
        if (groupName == "resampling") {
            return {body.getX() + 360, body.getY() + 794, 104, 54};
        }
        if (groupName == "session") {
            return {body.getX() + 404, body.getY() + 54, 76, 54};
        }
        return {body.getX() + 40, body.getY() + 650, 90, 56};
    }

    juce::Rectangle<int> kaossGroupOrigin(const juce::String& groupName) const
    {
        const auto body = surfaceBodyBounds();
        if (groupName == "presets") {
            return {body.getX() + 300, body.getY() + 225, 68, 44};
        }
        if (groupName == "pages") {
            return {body.getX() + 320, body.getBottom() - 94, 92, 52};
        }
        if (groupName == "levels") {
            return {body.getX() + 62, body.getY() + 76, 44, 110};
        }
        if (groupName == "fx_parameters") {
            return {body.getX() + 382, body.getY() + 600, 78, 82};
        }
        return {body.getX() + 40, body.getY() + 620, 92, 58};
    }

    juce::Rectangle<int> controlBounds(const Control& control, int horizontalGap, int verticalGap) const
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (const auto* element = findLayoutWidget(control.id)) {
            return scaledBounds(element->bounds);
        }
#endif
        if (kind_ == SurfaceKind::Kaoss) {
            const auto body = surfaceBodyBounds();
            if (control.id == "input_volume") {
                return {body.getX() + 72, body.getY() + 78, 24, 112};
            }
            if (control.id == "fx_level") {
                return {body.getX() + 72, body.getY() + 214, 24, 112};
            }
            if (control.group == "pages") {
                return gridCell(kaossGroupOrigin(control.group), 0, control.column, 58, 0, control.width, control.height);
            }
            if (control.group == "presets") {
                return gridCell(kaossGroupOrigin(control.group), control.row, control.column, 12, 8, control.width, control.height);
            }
            if (control.group == "fx_parameters") {
                return gridCell(kaossGroupOrigin(control.group), control.row, control.column, 13, 8, control.width, control.height);
            }
            return gridCell(kaossGroupOrigin(control.group), control.row, control.column, horizontalGap, verticalGap, control.width, control.height);
        }

        if (control.group == "sample_length") {
            return gridCell(yaeltexGroupOrigin(control.group), control.row, control.column, 9, 11, control.width, control.height);
        }
        if (control.group == "track_volume_pan") {
            return gridCell(yaeltexGroupOrigin(control.group), control.row, control.column, 67, 10, control.width, control.height);
        }
        if (control.group == "resampling") {
            return gridCell(yaeltexGroupOrigin(control.group), control.row, control.column, 18, 10, control.width, control.height);
        }
        if (control.group == "session") {
            return gridCell(yaeltexGroupOrigin(control.group), control.row, control.column, 20, 10, control.width, control.height);
        }
        return gridCell(yaeltexGroupOrigin(control.group), control.row, control.column, 14, 10, control.width, control.height);
    }

    void layoutByGroup(int horizontalGap, int verticalGap)
    {
        for (auto& group : groups_) {
            const auto origin = kind_ == SurfaceKind::Kaoss ? kaossGroupOrigin(group.name) : yaeltexGroupOrigin(group.name);
            group.label->setVisible(false);
            group.label->setBounds(origin.getX(), std::max(18, origin.getY() - kGroupHeaderHeight - 8), 260, kGroupHeaderHeight);

            for (auto& control : controls_) {
                if (control.group != group.name) {
                    continue;
                }

                if (control.component != nullptr) {
                    control.component->setBounds(controlBounds(control, horizontalGap, verticalGap));
                }
            }
        }
    }

    Control makeControl(juce::Component* component, const ControllerWidget& widget) const
    {
        const auto initialValue =
            (widget.id == "input_volume" || widget.id == "input_volume_knob" || widget.id == "input_volume_fader" ||
             widget.id == "fx_level" || widget.id == "fx_level_knob" || widget.id == "fx_level_fader") ?
                0.8F :
                0.0F;
        return Control{
            component,
            juce::String(widget.id),
            juce::String(widget.group),
            widget.type,
            widget.row,
            widget.column,
            widget.width,
            widget.height,
            initialValue,
            0.5F,
            0.5F,
            false,
            false,
            0.0,
            widget.feedback,
        };
    }

public:
    struct MidiDispatchResult {
        bool bound = false;
        bool commandApplied = false;
    };

    std::array<int, 3> clearLeds() const noexcept { return {clearGesture_.led(), globalClear_.led(), mixReset_.led()}; }

    static bool isSamplerEncoder(const juce::String& id)
    {
        return id == "master_output_volume" || id == "master_pan"
            || id == "master_pitch_shift" || id == "master_pitch_dry_wet"
            || id == "master_distortion" || id == "master_distortion_dry_wet";
    }

    MidiDispatchResult dispatchMidi(const MidiEvent& event)
    {
        const auto bound = mapper_.hasMidiBinding(event);
        const auto command = mapper_.mapMidi(event);

        WidgetEvent widgetEvent;
        widgetEvent.type = WidgetEventType::Change;
        widgetEvent.value = loop_rigger::control::normalizeMidiValue(event.value);
        for (const auto& binding : mapper_.profile().bindings) {
            if (!binding.midi.has_value()) {
                continue;
            }
            const auto& midi = binding.midi.value();
            if (midi.type == event.type && midi.channel == event.channel && midi.number == event.number) {
                widgetEvent.widgetId = binding.widgetId;
                break;
            }
        }
        if (event.type == loop_rigger::control::MidiMessageType::ControlChange && event.channel == 2 && isSamplerEncoder(widgetEvent.widgetId)) {
            widgetEvent.type = WidgetEventType::Press;
        }
        if (!command.has_value()) {
            if (event.value == 0 && releaseClear(widgetEvent.widgetId)) {
                repaint();
            }
            return {bound, false};
        }
        if (inactiveSidechainControl(widgetEvent.widgetId))
            return {bound, false};
        if (auto* control = findControl(widgetEvent.widgetId)) {
            control->showPan = command->type == loop_rigger::core::CommandType::SetTrackPan
                || command->type == loop_rigger::core::CommandType::SetLooperPan
                || (command->type == loop_rigger::core::CommandType::SetSidechainParameter
                    && command->index >= 2 * loop_rigger::core::kTracksPerLooper);
            control->activeUntilMs = juce::Time::getMillisecondCounterHiRes() + 140.0;
        }
        return {bound, applyCommand(widgetEvent, command.value())};
    }


    std::vector<loop_rigger::midi_io::MidiFeedbackValue> midiFeedbackSnapshot() const
    {
        std::vector<loop_rigger::midi_io::MidiFeedbackValue> result;
        result.reserve(controls_.size());
        for (const auto& control : controls_) {
            if (control.feedback.has_value()) {
                result.push_back({
                    control.feedback->midi,
                    yaeltexFeedbackValue(control),
                });
            }
        }
        return result;
    }

private:
    void dispatch(const WidgetEvent& event)
    {
        auto command = mapper_.mapWidget(event);
        if (command.has_value()) {
            if (command->type == loop_rigger::core::CommandType::SetSidechainParameter
                && command->index >= loop_rigger::core::kTracksPerLooper) {
                if (const auto* control = findControl(event.widgetId); control && control->showPan)
                    command->index += loop_rigger::core::kTracksPerLooper;
            }
            applyCommand(event, command.value());
        }
    }

    const loop_rigger::control::ClearLooperGesture* clearFor(const juce::String& id) const
    {
        if (id == "reset_volume_pan")
            return &mixReset_;
        if (id == "reset_all")
            return &globalClear_;
        return id == "bottom_extra_clear_l" ? &clearGesture_ : nullptr;
    }

    bool releaseClear(const juce::String& id)
    {
        const auto* gesture = clearFor(id);
        if (!gesture)
            return false;
        const auto now = juce::Time::getMillisecondCounterHiRes();
        if (gesture == &mixReset_)
            mixReset_.update(0, false, now);
        else if (gesture == &globalClear_)
            globalClear_.update(0, false, now);
        else
            clearGesture_.update(engine_.state().selectedLooper, false, now);
        return true;
    }

    bool applyCommand(const WidgetEvent& event, const loop_rigger::core::ControllerCommand& command)
    {
        using Command = loop_rigger::core::CommandType;
        if (command.type == Command::ToggleOverdub && event.widgetId == "bottom_record") {
            for (const auto& bank : engine_.state().loopers)
                for (const auto& track : bank.tracks)
                    if (track.state == loop_rigger::core::TrackState::Resampling)
                        return false;
        }
        if (command.type == Command::ResetLooper || command.type == Command::ResetAll
            || command.type == Command::ResetVolumePan) {
            const bool local = command.type == Command::ResetLooper;
            auto& gesture = local ? clearGesture_ : (command.type == Command::ResetAll ? globalClear_ : mixReset_);
            for (auto* other : {&clearGesture_, &globalClear_, &mixReset_})
                if (other != &gesture)
                    *other = {};
            if (!gesture.update(local ? engine_.state().selectedLooper : 0, true, juce::Time::getMillisecondCounterHiRes())) {
                repaint();
                return false;
            }
        }
        if (beforeCommand_ && !beforeCommand_(command)) {
            return false;
        }
        engine_.handle(command);
        if (command.type == Command::SetMasterParameter && isSamplerEncoder(event.widgetId)) {
            if (auto* control = findControl(event.widgetId)) {
                control->value = engine_.state().master.parameters[command.index];
                if (auto* slider = dynamic_cast<juce::Slider*>(control->component))
                    slider->setValue(control->value, juce::dontSendNotification);
            }
        }
        clearGesture_.expire(engine_.state().selectedLooper, juce::Time::getMillisecondCounterHiRes());
        if (afterCommand_) {
            afterCommand_();
        }
#if LIVELOOPING_HAS_PROFILE_IO
        repaintForCommand(event, command);
#else
        repaint();
#endif
        return true;
    }

#if LIVELOOPING_HAS_PROFILE_IO
    void repaintIds(std::initializer_list<const char*> ids)
    {
        for (const auto* id : ids) {
            repaintWidget(id);
        }
    }

    void repaintNumberedIds(const char* prefix, int first, int last)
    {
        for (int index = first; index <= last; ++index) {
            repaintWidget((juce::String(prefix) + juce::String(index)).toStdString());
        }
    }

    void repaintSidechainControls()
    {
        repaintIds({"preset_on_off", "preset_default"});
        repaintNumberedIds("sidechain_stash_t", 1, loop_rigger::core::kTracksPerLooper);
        repaintNumberedIds("sidechain_decay_t", 1, loop_rigger::core::kTracksPerLooper);
    }

    void repaintSelectedTrackControls()
    {
        repaintNumberedIds("record_t", 1, loop_rigger::core::kTracksPerLooper);
        repaintNumberedIds("select_t", 1, loop_rigger::core::kTracksPerLooper);
        repaintNumberedIds("vol_pan_t", 1, loop_rigger::core::kTracksPerLooper);
        repaintNumberedIds("mute_", 1, 4);
        repaintNumberedIds("mute_", 9, 12);
        repaintIds({"bottom_record", "resample_selected", "resample_all"});
    }

    void repaintForCommand(const WidgetEvent& event, const loop_rigger::core::ControllerCommand& command)
    {
        using loop_rigger::core::CommandType;

        switch (command.type) {
        case CommandType::SelectInputPreset:
            repaintNumberedIds("preset_", 1, loop_rigger::core::kInputPresetsPerPage);
            return;
        case CommandType::SelectInputPresetPage:
            repaintNumberedIds("page_", 1, loop_rigger::core::kInputPresetPages);
            return;
        case CommandType::SelectLooper:
            repaintSidechainControls();
            repaintNumberedIds("looper_", 1, loop_rigger::core::kLoopers);
            repaintSelectedTrackControls();
            return;
        case CommandType::SelectSampleLength:
        case CommandType::SelectFractionalLength:
            repaintIds({"sample_length_1", "sample_length_2", "sample_length_4", "sample_length_8", "sample_length_16", "sample_length_32", "sample_length_64", "sample_length_128"});
            repaintNumberedIds("fraction_", 1, 6);
            return;
        case CommandType::ReleaseRepeater:
        case CommandType::DropRepeater:
        case CommandType::SelectClockDivision:
            repaintNumberedIds("sampler_slot_", 1, loop_rigger::core::kSamplerSlots);
            repaintNumberedIds("top_grid_", 1, loop_rigger::core::kClockDivisions);
            return;
        case CommandType::SetTempo:
            repaintWidget("master_tempo");
            return;
        case CommandType::ToggleTrackRecording:
            repaintSelectedTrackControls();
            return;
        case CommandType::ClearTrack:
            repaintSelectedTrackControls();
            return;
        case CommandType::ReleaseAllGates:
            repaintNumberedIds("mute_", 1, 16);
            repaintSelectedTrackControls();
            repaintNumberedIds("vol_pan_l", 1, loop_rigger::core::kLoopers);
            return;
        case CommandType::ToggleExtraMute:
        case CommandType::ReleaseHeldMutes:
            repaintWidget("length_extra");
            repaintIds({"sample_length_1", "sample_length_2", "sample_length_4", "sample_length_8", "sample_length_16", "sample_length_32", "sample_length_64", "sample_length_128"});
            repaintNumberedIds("fraction_", 1, 6);
            repaintNumberedIds("mute_", 1, 8);
            repaintSelectedTrackControls();
            repaintNumberedIds("vol_pan_l", 1, loop_rigger::core::kLoopers);
            return;
        case CommandType::PressTrackGate:
        case CommandType::ReleaseTrackGate:
        case CommandType::ReleaseTrackMute:
        case CommandType::ToggleTrackMute:
        case CommandType::ToggleTrackInvert:
        case CommandType::ToggleTrackSelection:
        case CommandType::SetTrackVolume:
        case CommandType::SetTrackPan:
            repaintSelectedTrackControls();
            return;
        case CommandType::PressLooperGate:
        case CommandType::ReleaseLooperGate:
            repaintNumberedIds("mute_", 13, 16);
            [[fallthrough]];
        case CommandType::ReleaseLooperMute:
        case CommandType::ToggleLooperMute:
        case CommandType::SetLooperVolume:
            repaintNumberedIds("mute_", 5, 8);
            repaintNumberedIds("vol_pan_l", 1, loop_rigger::core::kLoopers);
            return;
        case CommandType::ToggleLooperInvert:
            repaintNumberedIds("mute_", 13, 16);
            return;
        case CommandType::SetLooperPan:
            repaintNumberedIds("vol_pan_l", 1, loop_rigger::core::kLoopers);
            return;
        case CommandType::StopRecording:
            repaintSelectedTrackControls();
            repaintIds({"transport_stop", "resample_selected", "resample_all"});
            return;
        case CommandType::StartTransport:
        case CommandType::StopTransport:
            repaintNumberedIds("top_grid_", 1, loop_rigger::core::kClockDivisions);
            [[fallthrough]];
        case CommandType::AlignTransport:
        case CommandType::RestartAllLoopers:
            repaintIds({"transport_start", "transport_stop"});
            return;
        case CommandType::ResetVolumePan:
            repaintWidget("reset_volume_pan");
            repaintSelectedTrackControls();
            repaintNumberedIds("vol_pan_l", 1, loop_rigger::core::kLoopers);
            return;
        case CommandType::SelectRoutingSource:
            repaintIds({"routing_mic", "routing_synth", "routing_looper", "routing_looper_2", "routing_looper_3", "routing_looper_4", "routing_looper_all", "routing_recording_bus"});
            return;
        case CommandType::SelectCenterFxSlot:
            repaintNumberedIds("center_fx_slot_", 1, loop_rigger::core::kCenterFxSlots);
            return;
        case CommandType::SelectCenterFxBank:
            repaintNumberedIds("center_fx_bank_", 1, loop_rigger::core::kCenterFxBanks);
            return;
        case CommandType::ReleaseRandInScale:
        case CommandType::TriggerRemixerMode:
            repaintNumberedIds("remixer_mode_", 1, loop_rigger::core::kRemixerModes);
            return;
        case CommandType::TriggerAnimationSlot:
            repaintNumberedIds("animation_", 1, loop_rigger::core::kAnimationSlots);
            return;
        case CommandType::TriggerPresetSlot:
            if (command.index < 2) {
                repaintSidechainControls();
                return;
            }
            repaintNumberedIds("sampler_slot_", 1, loop_rigger::core::kSamplerSlots);
            repaintIds({"preset_on_off", "preset_default", "preset_pr1", "preset_pr2", "preset_pr3", "preset_pr4", "preset_pr5", "preset_pr6"});
            return;
        case CommandType::TriggerSamplerSlot:
        case CommandType::ClearSamplerSlot:
            repaintWidget("top_vol_drop");
            repaintNumberedIds("top_grid_", 1, loop_rigger::core::kClockDivisions);
            repaintNumberedIds("sampler_slot_", 1, loop_rigger::core::kSamplerSlots);
            return;
        case CommandType::StartResampleSelectedLooper:
        case CommandType::StartResampleAllLoopers:
        case CommandType::ToggleOverdub:
        case CommandType::StopResampling:
            repaintIds({"resample_selected", "resample_all"});
            repaintSelectedTrackControls();
            return;
        case CommandType::ResetLooper:
        case CommandType::ResetAll:
            repaintAllLayoutWidgets();
            return;
        case CommandType::SetInputVolume:
        case CommandType::SetInputFxLevel:
        case CommandType::SetInputFxParameter:
        case CommandType::ToggleInputFxHold:
        case CommandType::SelectRoutingTarget:
        case CommandType::SetCenterFxParameter:
        case CommandType::SetCenterFxJoystick:
        case CommandType::TriggerRemixerMacro:
            repaintWidget("remixer_mode_23");
            repaintWidget(event.widgetId);
            return;
        case CommandType::SetSidechainParameter:
        case CommandType::SetTopFxParameter:
        case CommandType::SetMasterParameter:
            repaintWidget(event.widgetId);
            return;
        }
    }

    void repaintAllLayoutWidgets()
    {
        if (!layout_.has_value()) {
            for (auto& control : controls_) {
                if (control.component != nullptr) {
                    control.component->repaint();
                }
            }
            return;
        }

        ensureLayoutCaches();
        for (const auto index : layoutWidgetElementIndices_) {
            repaint(layoutVisualBounds_[index]);
            ++widgetRepaints_;
            repaintAreaPixels_ += static_cast<std::int64_t>(layoutVisualBounds_[index].getWidth())
                * static_cast<std::int64_t>(layoutVisualBounds_[index].getHeight());
            nextProfilePaintClip_ = nextProfilePaintClip_.isEmpty()
                ? layoutVisualBounds_[index]
                : nextProfilePaintClip_.getUnion(layoutVisualBounds_[index]);
        }
    }

    void setupEditToolbar()
    {
        editModeButton_ = makeToolbarButton("Edit");
        editModeButton_->onClick = [this] {
            setEditMode(!editMode_);
        };

        saveLayoutButton_ = makeToolbarButton("Save");
        saveLayoutButton_->onClick = [this] {
            saveLayout();
        };

        undoButton_ = makeToolbarButton("Undo");
        undoButton_->onClick = [this] {
            undoLastEdit();
        };

        snapButton_ = makeToolbarButton("Snap 4");
        snapButton_->setClickingTogglesState(true);
        snapButton_->setToggleState(snapToGrid_, juce::dontSendNotification);
        snapButton_->onClick = [this] {
            snapToGrid_ = snapButton_ != nullptr && snapButton_->getToggleState();
            editorStatus_ = snapToGrid_ ? "Snap: 4 px" : "Snap: off";
            updateEditToolbar();
            repaint();
        };

        editorStatusLabel_ = std::make_unique<juce::Label>();
        editorStatusLabel_->setJustificationType(juce::Justification::centredLeft);
        editorStatusLabel_->setColour(juce::Label::textColourId, juce::Colours::white);
        editorStatusLabel_->setColour(juce::Label::backgroundColourId, juce::Colour(0x66182126));
        editorStatusLabel_->setFont(juce::Font(juce::FontOptions(13.0F)));
        addAndMakeVisible(*editorStatusLabel_);

        updateEditToolbar();
    }

    std::unique_ptr<juce::TextButton> makeToolbarButton(const juce::String& text)
    {
        auto button = std::make_unique<juce::TextButton>(text);
        button->setWantsKeyboardFocus(false);
        button->setColour(juce::TextButton::buttonColourId, juce::Colour(0xee20272d));
        button->setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xffd00010));
        button->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
        button->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        addAndMakeVisible(*button);
        return button;
    }

    void layoutEditToolbar()
    {
        if (!showEditToolbar_ || editModeButton_ == nullptr) {
            return;
        }

        auto toolbar = getLocalBounds().reduced(10).withHeight(30).translated(0, 6);
        editModeButton_->setBounds(toolbar.removeFromLeft(58));
        toolbar.removeFromLeft(8);
        saveLayoutButton_->setBounds(toolbar.removeFromLeft(58));
        toolbar.removeFromLeft(8);
        undoButton_->setBounds(toolbar.removeFromLeft(58));
        toolbar.removeFromLeft(8);
        snapButton_->setBounds(toolbar.removeFromLeft(72));
        toolbar.removeFromLeft(10);
        editorStatusLabel_->setBounds(toolbar);
    }

    void updateEditToolbar()
    {
        if (!showEditToolbar_ || editModeButton_ == nullptr) {
            return;
        }

        editModeButton_->setToggleState(editMode_, juce::dontSendNotification);
        saveLayoutButton_->setEnabled(editMode_ && !layoutPath_.empty());
        undoButton_->setEnabled(editMode_ && !undoStack_.empty());
        snapButton_->setEnabled(editMode_);
        snapButton_->setToggleState(snapToGrid_, juce::dontSendNotification);
        editorStatusLabel_->setText(editorStatus_.isNotEmpty() ? editorStatus_ : selectedElementSummary(), juce::dontSendNotification);
        editorStatusLabel_->setTooltip("E edit, S save, Ctrl+Z undo, arrows move, Shift changes step, Alt resizes, Shift-drag bypasses snap");
    }

    juce::String selectedElementSummary() const
    {
        if (!editMode_) {
            return "Edit mode off";
        }
        if (!layout_.has_value() || selectedElement_ < 0) {
            return "No selection";
        }

        const auto& element = layout_->elements[static_cast<size_t>(selectedElement_)];
        return juce::String(element.id)
            + "  x=" + juce::String(element.bounds.x, 1)
            + " y=" + juce::String(element.bounds.y, 1)
            + " w=" + juce::String(element.bounds.width, 1)
            + " h=" + juce::String(element.bounds.height, 1);
    }

    void nudgeSelected(float primaryDelta, float secondaryDelta, bool resize)
    {
        if (!layout_.has_value() || selectedElement_ < 0) {
            return;
        }

        pushUndoSnapshot();
        auto& element = layout_->elements[static_cast<size_t>(selectedElement_)];
        auto bounds = element.bounds;
        if (resize) {
            bounds.width += primaryDelta;
            bounds.height += secondaryDelta;
        } else {
            bounds.x += primaryDelta;
            bounds.y += secondaryDelta;
        }
        element.bounds = clampBounds(snapBounds(bounds, !snapToGrid_));
        invalidateLayoutCaches();
        editorStatus_.clear();
        layoutByGroup(kind_ == SurfaceKind::Yaeltex ? 14 : 12, kind_ == SurfaceKind::Yaeltex ? 10 : 8);
        updateEditToolbar();
        repaint();
    }

    void setEditMode(bool enabled)
    {
        editMode_ = enabled;
        invalidateLayoutCaches();
        selectedElement_ = -1;
        editDragMode_ = EditDragMode::None;
        editorStatus_ = editMode_
            ? "Edit mode: arrows move, Alt resizes, Shift changes step"
            : "Edit mode off";
        for (auto& control : controls_) {
            if (control.component != nullptr) {
                control.component->setInterceptsMouseClicks(!editMode_, !editMode_);
            }
        }
        grabKeyboardFocus();
        updateEditToolbar();
        repaint();
    }

    static const char* roleName(SurfaceElementRole role)
    {
        return role == SurfaceElementRole::Widget ? "widget" : "decoration";
    }

    static const char* shapeName(SurfaceElementShape shape)
    {
        switch (shape) {
        case SurfaceElementShape::Rect:
            return "rect";
        case SurfaceElementShape::RoundRect:
            return "round_rect";
        case SurfaceElementShape::Circle:
            return "circle";
        case SurfaceElementShape::Text:
            return "text";
        case SurfaceElementShape::Line:
            return "line";
        case SurfaceElementShape::Knob:
            return "knob";
        case SurfaceElementShape::Fader:
            return "fader";
        case SurfaceElementShape::Joystick:
            return "joystick";
        }
        return "rect";
    }

    static std::string jsonEscape(const std::string& value)
    {
        std::ostringstream out;
        for (const auto ch : value) {
            switch (ch) {
            case '\\':
                out << "\\\\";
                break;
            case '"':
                out << "\\\"";
                break;
            case '\n':
                out << "\\n";
                break;
            default:
                out << ch;
                break;
            }
        }
        return out.str();
    }

    static void writeJsonString(std::ostream& out, const char* key, const std::string& value, int indent, bool comma = true)
    {
        out << std::string(static_cast<size_t>(indent), ' ') << "\"" << key << "\": \"" << jsonEscape(value) << "\"";
        if (comma) {
            out << ",";
        }
        out << "\n";
    }

    static void writeJsonNumber(std::ostream& out, const char* key, float value, int indent, bool comma = true)
    {
        out << std::string(static_cast<size_t>(indent), ' ') << "\"" << key << "\": " << value;
        if (comma) {
            out << ",";
        }
        out << "\n";
    }

    void saveLayout()
    {
        if (!layout_.has_value() || layoutPath_.empty()) {
            editorStatus_ = "No layout path";
            updateEditToolbar();
            return;
        }

        std::ofstream out(layoutPath_);
        if (!out) {
            editorStatus_ = "Save failed";
            updateEditToolbar();
            return;
        }

        out << "{\n";
        writeJsonString(out, "id", layout_->id, 2);
        writeJsonString(out, "profileId", layout_->profileId, 2);
        out << "  \"baseWidth\": " << layout_->baseWidth << ",\n";
        out << "  \"baseHeight\": " << layout_->baseHeight << ",\n";
        out << "  \"elements\": [\n";
        for (size_t index = 0; index < layout_->elements.size(); ++index) {
            const auto& element = layout_->elements[index];
            out << "    {\n";
            writeJsonString(out, "id", element.id, 6);
            writeJsonString(out, "role", roleName(element.role), 6);
            writeJsonString(out, "shape", shapeName(element.shape), 6);
            writeJsonString(out, "variant", element.variant, 6);
            if (!element.label.empty()) {
                writeJsonString(out, "label", element.label, 6);
            }
            if (!element.widgetId.empty()) {
                writeJsonString(out, "widgetId", element.widgetId, 6);
            }
            if (!element.group.empty()) {
                writeJsonString(out, "group", element.group, 6);
            }
            out << "      \"bounds\": {\n";
            writeJsonNumber(out, "x", element.bounds.x, 8);
            writeJsonNumber(out, "y", element.bounds.y, 8);
            writeJsonNumber(out, "width", element.bounds.width, 8);
            writeJsonNumber(out, "height", element.bounds.height, 8, false);
            out << "      }\n";
            out << "    }" << (index + 1 == layout_->elements.size() ? "\n" : ",\n");
        }
        out << "  ]\n";
        out << "}\n";
        editorStatus_ = "Saved " + juce::Time::getCurrentTime().formatted("%H:%M:%S");
        updateEditToolbar();
    }

    void pushUndoSnapshot()
    {
        if (!layout_.has_value()) {
            return;
        }

        std::vector<SurfaceBounds> snapshot;
        snapshot.reserve(layout_->elements.size());
        for (const auto& element : layout_->elements) {
            snapshot.push_back(element.bounds);
        }
        undoStack_.push_back(std::move(snapshot));
        constexpr size_t kMaxUndoSteps = 128;
        if (undoStack_.size() > kMaxUndoSteps) {
            undoStack_.erase(undoStack_.begin());
        }
    }

    void undoLastEdit()
    {
        if (!layout_.has_value() || undoStack_.empty()) {
            return;
        }

        const auto snapshot = std::move(undoStack_.back());
        undoStack_.pop_back();
        const auto count = juce::jmin(snapshot.size(), layout_->elements.size());
        for (size_t index = 0; index < count; ++index) {
            layout_->elements[index].bounds = snapshot[index];
        }
        editorStatus_ = "Undo";
        invalidateLayoutCaches();
        layoutByGroup(kind_ == SurfaceKind::Yaeltex ? 14 : 12, kind_ == SurfaceKind::Yaeltex ? 10 : 8);
        updateEditToolbar();
        repaint();
    }
#endif

    LiveLoopingEngine& engine_;
    MidiMapper mapper_;
    loop_rigger::control::ClearLooperGesture clearGesture_;
    loop_rigger::control::ClearLooperGesture globalClear_;
    loop_rigger::control::ClearLooperGesture mixReset_;
    bool samplerDragged_ = false;
    std::function<bool(const loop_rigger::core::ControllerCommand&)> beforeCommand_;
    std::function<void()> afterCommand_;
    const loop_rigger::audio::RealtimeTelemetry* telemetry_ = nullptr;
    std::array<float, loop_rigger::core::kTracksPerLooper> lastTapeProgress_{{-1.0F, -1.0F, -1.0F, -1.0F}};
    int lastTelemetryLooper_ = -1;
    SurfaceKind kind_ = SurfaceKind::Kaoss;
#if LIVELOOPING_HAS_PROFILE_IO
    std::optional<ControlSurfaceLayout> layout_;
    std::string layoutPath_;
    bool editMode_ = false;
    int selectedElement_ = -1;
    EditDragMode editDragMode_ = EditDragMode::None;
    juce::Point<float> editStartMouse_;
    SurfaceBounds editStartBounds_;
    std::vector<std::vector<SurfaceBounds>> undoStack_;
    bool snapToGrid_ = true;
    juce::String layoutHoverWidget_;
    juce::String layoutDownWidget_;
    juce::String layoutDragElement_;
    juce::Point<float> layoutDragStartPosition_;
    float layoutDragStartValue_ = 0.0F;
    mutable bool layoutCacheDirty_ = true;
    mutable bool staticLayoutImageDirty_ = true;
    mutable std::vector<juce::Rectangle<int>> layoutScaledBounds_;
    mutable std::vector<juce::Rectangle<int>> layoutVisualBounds_;
    mutable std::vector<size_t> layoutWidgetElementIndices_;
    juce::Image staticLayoutImage_;
    bool profileLayoutGui_ = false;
    bool showEditToolbar_ = true;
    mutable int layoutPaintSamples_ = 0;
    mutable double layoutPaintTotalMs_ = 0.0;
    mutable double layoutPaintMaxMs_ = 0.0;
    mutable int layoutHitTestSamples_ = 0;
    mutable double layoutHitTestTotalMs_ = 0.0;
    mutable double layoutHitTestMaxMs_ = 0.0;
    mutable int layoutHitTestScannedTotal_ = 0;
    int widgetRepaints_ = 0;
    int fullRepaints_ = 0;
    std::int64_t repaintAreaPixels_ = 0;
    juce::Rectangle<int> nextProfilePaintClip_;
    juce::String editorStatus_;
    std::unique_ptr<juce::TextButton> editModeButton_;
    std::unique_ptr<juce::TextButton> saveLayoutButton_;
    std::unique_ptr<juce::TextButton> undoButton_;
    std::unique_ptr<juce::TextButton> snapButton_;
    std::unique_ptr<juce::Label> editorStatusLabel_;
#endif
    std::vector<Group> groups_;
    std::vector<Control> controls_;
    std::unordered_map<std::string, size_t> controlIndex_;
    std::vector<std::unique_ptr<juce::TextButton>> buttons_;
    std::vector<std::unique_ptr<juce::Slider>> sliders_;
};

std::unique_ptr<ProfileSurfaceComponent> makeProfileSurface(
    LiveLoopingEngine& engine,
    ControllerProfile profile,
    const char* profileFileName,
    const char* layoutFileName,
    bool showEditToolbar = true,
    std::function<bool(const loop_rigger::core::ControllerCommand&)> beforeCommand = {},
    std::function<void()> afterCommand = {},
    const loop_rigger::audio::RealtimeTelemetry* telemetry = nullptr);

// UI thread only. Keep all destinations on the same timeline when the player changes banks.
class SidechainHistory final : public juce::Component {
public:
    void push(const loop_rigger::audio::RealtimeTelemetry& packet)
    {
        auto& point = history_[cursor_];
        point.peaks = packet.sidechainKeys;
        for (std::size_t i = 0; i < point.cuts.size(); ++i)
            point.cuts[i] = packet.sidechainEnergy[i].reductionDb();
        cursor_ = (cursor_ + 1) % history_.size();
    }

    void refresh(int selected, bool running)
    {
        if (!running && running_)
            history_ = {};
        if (running || running_ != running || selected_ != selected)
            repaint();
        selected_ = selected;
        running_ = running;
    }

    void paint(juce::Graphics& g) override
    {
        if (!running_ || getWidth() < 150)
            return;
        auto area = getLocalBounds().toFloat().reduced(3.F, 2.F);
        const auto labels = area.removeFromLeft(85.F);
        const auto keyArea = area.removeFromTop(area.getHeight() * .56F);
        area.removeFromTop(3.F);
        const auto laneHeight = keyArea.getHeight() / loop_rigger::core::kTracksPerLooper;
        const auto step = area.getWidth() / static_cast<float>(history_.size());
        g.setFont(juce::Font(juce::FontOptions(12.F, juce::Font::bold)));
        g.setColour(juce::Colour(0xff47d8ed));
        g.drawText("L1   T1-T4", labels.withHeight(keyArea.getHeight()), juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xffffb320));
        const auto latest = (cursor_ + history_.size() - 1) % history_.size();
        const auto caption = selected_ == 0 ? juce::String("L1   dry")
            : "L" + juce::String(selected_ + 1) + "   " + juce::String(0.F - history_[latest].cuts[selected_ - 1], 1) + " dB";
        g.drawText(caption, labels.withY(area.getY()).withHeight(area.getHeight()), juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xff162329));
        g.fillRect(keyArea);
        g.fillRect(area);
        for (int i = 1; i < 6; ++i) {
            const auto x = area.getX() + i * area.getWidth() / 6;
            g.setColour(juce::Colour(0xff304047));
            g.drawVerticalLine(juce::roundToInt(x), keyArea.getY(), area.getBottom());
        }
        for (std::size_t i = 0; i < history_.size(); ++i) {
            const auto& point = history_[(cursor_ + i) % history_.size()];
            const auto x = area.getX() + static_cast<float>(i) * step;
            for (std::size_t t = 0; t < point.peaks.size(); ++t) {
                const auto y = keyArea.getY() + (static_cast<float>(t) + .5F) * laneHeight;
                const auto h = .46F * laneHeight * std::sqrt(std::min(1.F, point.peaks[t]));
                g.setColour(juce::Colour(t % 2 == 0 ? 0xff45e2fa : 0xff69b8ff));
                if (h > 0)
                    g.fillRect(x, y - h, step + .1F, 2 * h);
            }
            if (selected_ > 0) {
                const auto db = point.cuts[selected_ - 1];
                g.setColour(juce::Colour(0xffffb320));
                if (db > .01F)
                    g.fillRect(x, area.getY(), step + .1F, area.getHeight() * std::sqrt(std::min(1.F, db / 48.F)));
            }
        }
    }

private:
    struct Point {
        std::array<float, loop_rigger::core::kTracksPerLooper> peaks{};
        std::array<float, loop_rigger::core::kLoopers - 1> cuts{};
    };
    std::array<Point, 180> history_{};
    std::size_t cursor_ = 0;
    int selected_ = 0;
    bool running_ = false;
};

class ProductComponent final : public juce::AudioAppComponent,
                               private juce::Timer,
                               private juce::AsyncUpdater {
public:
    explicit ProductComponent(LiveLoopingEngine& engine)
        : engine_(engine)
    {
        showDebugSnapshot_ = std::getenv("LIVELOOPING_SHOW_DEBUG_SNAPSHOT") != nullptr;
        midiBridge_->setInputAvailableCallback([this] {
            triggerAsyncUpdate();
        });

        title_.setText("LiveLooping host     Pads dry", juce::dontSendNotification);
        title_.setFont(juce::Font(juce::FontOptions(18.0F, juce::Font::bold)));
        title_.setColour(juce::Label::textColourId, juce::Colours::white);
        addAndMakeVisible(title_);
        addAndMakeVisible(duckMeter_);
        addAndMakeVisible(duckHistory_);
        duckMeter_.setFont(juce::Font(juce::FontOptions(14.F, juce::Font::bold)));
        duckMeter_.setJustificationType(juce::Justification::centredLeft);
        duckMeter_.setTooltip("L1 key and L2-L4 gain reduction. Vol above 70% adds full-band ducking. Graph: 0 to -48 dB.");

        setupToggle(audioEnabled_, "Audio", true);
        setupToggle(loop1Enabled_, "Looper 1", true, false);
        setupToggle(loop2Enabled_, "Looper 2", true, false);
        setupToggle(loop3Enabled_, "Looper 3", true, false);
        setupToggle(loop4Enabled_, "Looper 4", true, false);
        setupToggle(sidechainEnabled_, "Sidechain", loop_rigger::audio::LooperSidechain::defaultEnabled);
        setupToggle(resampleEnabled_, "Resample all", false);
        resampleEnabled_.onClick = [this] {
            if (!audioStateQueue_.canPush())
                return;
            loop_rigger::core::ControllerCommand command;
            command.controller = loop_rigger::core::ControllerId::PseudoGui;
            command.type = loop_rigger::core::CommandType::StartResampleAllLoopers;
            engine_.handle(command);
            publishAudioState();
            repaint();
        };
        audioSettingsButton_.setButtonText("Audio I/O");
        audioSettingsButton_.setWantsKeyboardFocus(false);
        audioSettingsButton_.onClick = [this] {
            showAudioSettings();
        };
        addAndMakeVisible(audioSettingsButton_);
        midiSettingsButton_.setButtonText("MIDI I/O");
        midiSettingsButton_.setWantsKeyboardFocus(false);
        midiSettingsButton_.onClick = [this] {
            showMidiSettings();
        };
        addAndMakeVisible(midiSettingsButton_);

        setupLevel(inputLevel_, "Input");
        setupLevel(outputLevel_, "Output");

        tempo_.setSliderStyle(juce::Slider::LinearHorizontal);
        tempo_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 72, 20);
        tempo_.setRange(loop_rigger::core::kMinTempoBpm, loop_rigger::core::kMaxTempoBpm, 1.0);
        tempo_.setValue(engine_.state().transport.bpm, juce::dontSendNotification);
        tempo_.onValueChange = [this] {
            loop_rigger::core::ControllerCommand command;
            command.controller = loop_rigger::core::ControllerId::PseudoGui;
            command.type = loop_rigger::core::CommandType::SetTempo;
            command.value = static_cast<float>(tempo_.getValue());
            if (!audioStateQueue_.canPush()) {
                return;
            }
            engine_.handle(command);
            publishAudioState();
        };
        addAndMakeVisible(tempo_);

        tempoLabel_.setText("BPM", juce::dontSendNotification);
        tempoLabel_.setColour(juce::Label::textColourId, juce::Colours::white);
        addAndMakeVisible(tempoLabel_);

        status_.setColour(juce::Label::textColourId, juce::Colours::white);
        status_.setJustificationType(juce::Justification::centredLeft);
        status_.setFont(juce::Font(juce::FontOptions(14.0F)));
        addAndMakeVisible(status_);

        if (showDebugSnapshot_) {
            snapshot_.setMultiLine(true);
            snapshot_.setReadOnly(true);
            snapshot_.setFont(juce::Font(juce::FontOptions(13.0F)));
            addAndMakeVisible(snapshot_);
        }

        const auto beforeCommand = [this](const auto& command) {
            return prepareRecordingForCommand(command);
        };
        const auto afterCommand = [this] {
            publishAudioState();
        };
        micSurface_ = makeProfileSurface(engine_, makeMicKaossPadProfile(), "kaoss_mic.json", "kaoss_pad.json", false, beforeCommand, afterCommand, &latestTelemetry_);
        yaeltexSurface_ = makeProfileSurface(engine_, makeYaeltexLiveLoopingProfile(), "yaeltex_livelooping.json", "yaeltex_livelooping.json", false, beforeCommand, afterCommand, &latestTelemetry_);
        synthSurface_ = makeProfileSurface(engine_, makeSynthKaossPadProfile(), "kaoss_synth.json", "kaoss_pad.json", false, beforeCommand, afterCommand, &latestTelemetry_);
        addAndMakeVisible(*micSurface_);
        addAndMakeVisible(*yaeltexSurface_);
        addAndMakeVisible(*synthSurface_);
        autoConnectMidi();

        runtime_ = loop_rigger::audio::buildHostGraphRuntime(loop_rigger::audio::makeDefaultLiveLoopingGraphSpec());
        setAudioChannels(2, 2);
        preferAsioIfAvailable();
        tryApplyLowLatencyAudioSetup(128);
        startTimerHz(24);
    }

    ~ProductComponent() override
    {
        stopTimer();
        clearMidiFeedback();
        midiBridge_->close();
        midiBridge_->setInputAvailableCallback({});
        cancelPendingUpdate();
        shutdownAudio();
    }

    void resized() override
    {
        auto bounds = getLocalBounds().reduced(12);
        auto heading = bounds.removeFromTop(66);
        duckHistory_.setBounds(heading.removeFromRight(juce::jmax(0, heading.getWidth() - 470)));
        title_.setBounds(heading.removeFromTop(28));
        duckMeter_.setBounds(heading);

        auto controls = bounds.removeFromTop(72);
        auto row = controls.removeFromTop(32);
        audioEnabled_.setBounds(row.removeFromLeft(86));
        sidechainEnabled_.setBounds(row.removeFromLeft(112));
        resampleEnabled_.setBounds(row.removeFromLeft(106));
        audioSettingsButton_.setBounds(row.removeFromLeft(104));
        row.removeFromLeft(8);
        midiSettingsButton_.setBounds(row.removeFromLeft(104));
        row.removeFromLeft(16);
        barBounds_ = row.removeFromLeft(juce::jmin(760, row.getWidth())).reduced(0, 1);

        row = controls.removeFromTop(32);
        const auto width = juce::jlimit(190, 300, (row.getWidth() - 416) / 2);
        for (auto* level : {&inputLevel_, &outputLevel_}) {
            auto strip = row.removeFromLeft(width);
            level->label.setBounds(strip.removeFromLeft(58));
            level->mute.setBounds(strip.removeFromRight(66));
            level->slider.setBounds(strip);
            row.removeFromLeft(8);
        }
        tempoLabel_.setBounds(row.removeFromLeft(46));
        tempo_.setBounds(row.removeFromLeft(230));
        row.removeFromLeft(16);
        status_.setBounds(row);

        if (showDebugSnapshot_) {
            snapshot_.setBounds(bounds.removeFromBottom(88));
            bounds.removeFromBottom(10);
        }

        auto devices = bounds;
        const auto gap = 10;
        const auto sideWidth = juce::jlimit(330, 460, static_cast<int>(std::round(static_cast<float>(devices.getWidth()) * 0.23F)));
        auto micBounds = devices.removeFromLeft(sideWidth);
        devices.removeFromLeft(gap);
        auto synthBounds = devices.removeFromRight(sideWidth);
        devices.removeFromRight(gap);
        micSurface_->setBounds(micBounds);
        yaeltexSurface_->setBounds(devices);
        synthSurface_->setBounds(synthBounds);
    }

    void paint(juce::Graphics& graphics) override
    {
        graphics.fillAll(juce::Colour(0xff090909));
        if (barBounds_.isEmpty() || !graphics.getClipBounds().intersects(barBounds_))
            return;
        auto ruler = barBounds_;
        const auto& surface = engine_.state().yaeltex;
        const int hits = loop_rigger::audio::Repeater::hitsPerBar(surface.selectedClockDivision);
        const bool armed = hits > 0 && surface.repeaterSlot < 0;
        if (hits > 0 && ruler.getWidth() > 465) {
            const auto info = ruler.removeFromRight(154);
            graphics.setFont(juce::Font(juce::FontOptions(13.0F, juce::Font::bold)));
            graphics.setColour(armed ? juce::Colour(0xffffb320) : juce::Colour(0xff48dc98));
            const auto label = armed ? juce::String("Pick pad") : "Pr." + juce::String(surface.repeaterBank + 1) + ":" + juce::String(surface.repeaterSlot + 1);
            graphics.drawText(label + "  /  " + juce::String(hits) + " per bar", info, juce::Justification::centred);
        }
        const auto lane = ruler.removeFromBottom(9);
        const auto width = ruler.getWidth() / 4;
        graphics.setFont(juce::Font(juce::FontOptions(14.0F, juce::Font::bold)));
        constexpr const char* labels[] = {"1", "e", "&", "a", "2", "e", "&", "a",
                                          "3", "e", "&", "a", "4", "e", "&", "a"};
        const auto step = (width - 4) / 4;
        for (int i = 0; i < 16; ++i) {
            const bool active = i == currentSixteenth_;
            const bool beat = i % 4 == 0;
            const auto cell = ruler.withX(ruler.getX() + (i / 4) * width + (i % 4) * step)
                                  .withWidth(step - 2);
            graphics.setColour(active ? juce::Colour(i == 0 ? 0xffffce42 : 0xff43d3e6)
                                      : juce::Colour(beat ? 0xff364246 : 0xff20282b));
            graphics.fillRoundedRectangle(cell.toFloat(), 3.0F);
            graphics.setColour(active ? juce::Colours::black : juce::Colour(0xffc7d0d2));
            graphics.drawText(juce::String(labels[i]), cell, juce::Justification::centred);
        }
        const auto cellWidth = width / 4.0F;
        const auto xAt = [&](float tick) {
            return ruler.getX() + tick * cellWidth;
        };
        if (hits > 0) {
            graphics.setColour(armed ? juce::Colour(0xffffb320) : juce::Colour(0xff48dc98));
            const auto mark = juce::jlimit(1.0F, 5.0F, width * 2.0F / hits);
            for (int i = 0; i < hits; ++i)
                graphics.fillRect(xAt(i * 16.0F / hits + repeatOffsetTicks_ / 8.0F), lane.getY() + 2.0F, mark, 6.0F);
            if (!armed && lastHitTick_ >= 0) {
                graphics.setColour(juce::Colour(0xffffce42));
                graphics.fillRect(xAt(lastHitTick_ / 8.0F), lane.getY() + 0.0F, 3.0F, 9.0F);
            }
        }
        if (currentTick_ >= 0) {
            graphics.setColour(juce::Colours::white);
            graphics.fillRect(xAt(currentTick_ / 8.0F), ruler.getY() + 0.0F, 1.5F, static_cast<float>(ruler.getHeight()));
        }
    }

    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override
    {
        sampleRate_.store(sampleRate);
        sampleCounter_.store(0);
        lastAudioBlockSamples_ = 0;
        loopTapeEngine_.reset();
        looperSidechain_.prepare(sampleRate);
        pads_.prepare(sampleRate);
        padDistortion_.prepare(sampleRate);
        audioStateQueue_.reset();
        telemetryQueue_.reset();
        droppedAudioStates_.store(0);
        droppedTelemetry_.store(0);
        latestTelemetry_ = {};
        duckMeterWindow_ = {};
        telemetryPublishAccumulator_ = 0;
        realtimeAudioState_ = makeRealtimeAudioState(engine_.state());
        loopTapeEngine_.synchronize(realtimeAudioState_);
        constexpr auto rollingHistorySeconds = 8.0;
        inputCapture_.prepare(std::max(
            samplesPerBlockExpected,
            static_cast<int>(std::ceil(sampleRate * rollingHistorySeconds))));
        buffers_ = loop_rigger::audio::makeHostGraphBuffers(runtime_, {2, samplesPerBlockExpected});
    }

    void getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill) override
    {
        auto* output = bufferToFill.buffer;
        if (output == nullptr) {
            return;
        }

        output->applyGain(bufferToFill.startSample, bufferToFill.numSamples, inputLevel_.gain.load());
        captureInputBlock(*output, bufferToFill.startSample, bufferToFill.numSamples);
        output->clear(bufferToFill.startSample, bufferToFill.numSamples);
        consumeAudioStateUpdates(sampleCounter_.load(), lastAudioBlockSamples_);
        lastAudioBlockSamples_ = bufferToFill.numSamples;
        if (!audioEnabledValue_.load() || !runtime_.errors.empty()) {
            return;
        }

        buffers_.config.blockSize = bufferToFill.numSamples;
        loop_rigger::audio::clearHostGraphBuffers(buffers_);
        const auto& engineState = realtimeAudioState_;

        fillGraphSources(bufferToFill.numSamples, engineState);
        const auto result = loop_rigger::audio::processHostGraphRuntime(runtime_, buffers_);

        const auto* master = loop_rigger::audio::findNodeBuffer(buffers_, runtime_, "master");
        const auto gain = outputLevel_.gain.load();
        if (master != nullptr && master->size() >= 2) {
            const auto samples = std::min(bufferToFill.numSamples, static_cast<int>((*master)[0].size()));
            for (int sample = 0; sample < samples; ++sample) {
                output->setSample(0, bufferToFill.startSample + sample, clamp((*master)[0][static_cast<std::size_t>(sample)] * gain));
                if (output->getNumChannels() > 1) {
                    output->setSample(1, bufferToFill.startSample + sample, clamp((*master)[1][static_cast<std::size_t>(sample)] * gain));
                }
            }
            audioPeak_.store(result.masterPeak * gain);
        }
        addDirectRecordingMonitor(*output, bufferToFill.startSample, bufferToFill.numSamples, engineState, gain);

        if (engineState.transportPlaying) {
            sampleCounter_.fetch_add(bufferToFill.numSamples);
        }
        publishRealtimeTelemetry(bufferToFill.numSamples);
    }

    void releaseResources() override
    {
    }

private:
    static float clamp(float value)
    {
        return std::max(-1.0F, std::min(1.0F, value));
    }

    static float sine(double phase)
    {
        return static_cast<float>(std::sin(phase));
    }

    static float gate(double beatPosition, double startBeat, double lengthBeats)
    {
        const auto local = std::fmod(beatPosition - startBeat + 64.0, 4.0);
        if (local < 0.0 || local > lengthBeats) {
            return 0.0F;
        }
        const auto attack = std::min(1.0, local / 0.02);
        const auto release = std::min(1.0, (lengthBeats - local) / 0.08);
        return static_cast<float>(std::max(0.0, std::min(attack, release)));
    }

    static float smoothGain(float current, float target, double sampleRate)
    {
        const auto milliseconds = target > current ? 4.0 : 12.0;
        const auto coefficient = 1.0 - std::exp(-1.0 / (std::max(1.0, sampleRate) * milliseconds * 0.001));
        return current + (target - current) * static_cast<float>(coefficient);
    }

    void showAudioSettings()
    {
        auto selector = std::make_unique<AudioIoPanel>(*this);
        selector->setSize(620, 460);
        juce::CallOutBox::launchAsynchronously(std::move(selector), audioSettingsButton_.getScreenBounds(), nullptr);
    }

    void showMidiSettings()
    {
        auto selector = std::make_unique<MidiIoPanel>(*this);
        selector->setSize(700, 540);
        juce::CallOutBox::launchAsynchronously(std::move(selector), midiSettingsButton_.getScreenBounds(), nullptr);
    }

    void releaseHeldMutes()
    {
        engine_.handle({loop_rigger::core::ControllerId::Yaeltex, loop_rigger::core::CommandType::ReleaseRandInScale});
        if (engine_.state().yaeltex.selectedClockDivision >= 0)
            engine_.handle({loop_rigger::core::ControllerId::Yaeltex, loop_rigger::core::CommandType::DropRepeater});
        engine_.handle({loop_rigger::core::ControllerId::Yaeltex,
                        loop_rigger::core::CommandType::ReleaseAllGates});
        engine_.handle({loop_rigger::core::ControllerId::Yaeltex,
                        loop_rigger::core::CommandType::ReleaseHeldMutes});
        publishAudioState();
        yaeltexSurface_->repaint();
    }

    void autoConnectMidi()
    {
        const auto inputs = midiBridge_->availableInputs();
        const auto outputs = midiBridge_->availableOutputs();
        const auto findYaeltex = [](const auto& devices) {
            for (const auto& device : devices) {
                const auto description = juce::String(device.name + " " + device.identifier);
                if (description.containsIgnoreCase("yaeltex") || device.name == "LIVELOOPING") {
                    return device.identifier;
                }
            }
            return std::string{};
        };
        const auto input = midiAuto_ ? findYaeltex(inputs) : midiInputIdentifier_;
        const auto output = midiAuto_ ? findYaeltex(outputs) : midiOutputIdentifier_;
        const auto present = [](const auto& devices, const auto& id) {
            return std::any_of(devices.begin(), devices.end(), [&](const auto& d) { return d.identifier == id; });
        };
        if ((!midiBridge_->inputName().empty() && !present(inputs, midiInputIdentifier_))
            || (!midiBridge_->outputName().empty() && !present(outputs, midiOutputIdentifier_))) {
            midiBridge_->close();
            releaseHeldMutes();
            midiFeedbackDiff_.reset();
        }
        if (input == midiInputIdentifier_ && output == midiOutputIdentifier_
            && (input.empty() || !midiBridge_->inputName().empty())
            && (output.empty() || !midiBridge_->outputName().empty()))
            return;
        if (!input.empty() || !output.empty()) {
            applyMidiSetup(input, output, true);
        }
    }

    bool applyMidiSetup(const std::string& inputIdentifier, const std::string& outputIdentifier, bool automatic = false)
    {
        if (!automatic)
            midiAuto_ = false;
        if (outputIdentifier != midiOutputIdentifier_)
            clearMidiFeedback();
        // Explicit Apply must also recover stale handles with unchanged USB IDs.
        if (!automatic || inputIdentifier != midiInputIdentifier_)
            releaseHeldMutes();
        if (!automatic)
            midiBridge_->close();
        midiInputIdentifier_ = inputIdentifier;
        midiOutputIdentifier_ = outputIdentifier;
        if (midiBridge_->outputName().empty() || outputIdentifier != activeOutput_) {
            midiFeedbackDiff_.reset();
            scaleLedSent_.fill(-1);
            scaleSync_ = 0;
        }
        activeOutput_ = outputIdentifier;
        if (inputIdentifier.empty() && outputIdentifier.empty()) {
            midiBridge_->close();
            return true;
        }
        const auto opened = midiBridge_->open(inputIdentifier, outputIdentifier);
        if (opened && !midiBridge_->outputName().empty())
            publishMidiFeedback();
        return opened;
    }

    juce::String midiDeviceStatus() const
    {
        const auto diagnostics = midiBridge_->inputDiagnostics();
        const auto lastSize = (diagnostics.lastMessage >> 24U) & 0xffU;
        const auto lastStatus = (diagnostics.lastMessage >> 16U) & 0xffU;
        const auto lastData1 = (diagnostics.lastMessage >> 8U) & 0xffU;
        const auto lastData2 = diagnostics.lastMessage & 0xffU;
        auto status = juce::String("midi in ")
            + (midiBridge_->inputName().empty() ? "none" : juce::String(midiBridge_->inputName()))
            + " [" + juce::String(midiInputIdentifier_) + "]\nout "
            + (midiBridge_->outputName().empty() ? "none" : juce::String(midiBridge_->outputName()))
            + " [" + juce::String(midiOutputIdentifier_) + "]\ncallbacks "
            + juce::String(static_cast<juce::int64>(diagnostics.callbackMessages))
            + " decoded " + juce::String(static_cast<juce::int64>(diagnostics.decodedMessages))
            + " unsupported " + juce::String(static_cast<juce::int64>(diagnostics.unsupportedMessages))
            + " rx " + juce::String(midiReceived_)
            + " bound " + juce::String(midiBound_)
            + " commands " + juce::String(midiCommands_)
            + " unbound " + juce::String(midiUnbound_)
            + " tx " + juce::String(midiSent_)
            + " failed " + juce::String(midiSendFailures_)
            + " drops " + juce::String(static_cast<juce::int64>(midiBridge_->droppedInputEvents()));
        if (!midiBridge_->outputName().empty()) {
            status += "\nLED tx ch/CC:value";
            for (std::size_t i = 0; i < scaleCCs_.size(); ++i)
                status += " " + juce::String(1 + scaleCCs_[i] / 128) + "/" + juce::String(scaleCCs_[i] % 128)
                    + ":" + juce::String(scaleLedSent_[i]);
        }
        if (diagnostics.callbackMessages > 0) {
            status += "\nlast size " + juce::String(lastSize)
                + " bytes " + juce::String::toHexString(static_cast<int>(lastStatus)).paddedLeft('0', 2)
                + " " + juce::String::toHexString(static_cast<int>(lastData1)).paddedLeft('0', 2)
                + " " + juce::String::toHexString(static_cast<int>(lastData2)).paddedLeft('0', 2);
        }
        if (lastUnboundMidi_.has_value()) {
            const auto& event = lastUnboundMidi_.value();
            status += "\nlast unbound "
                + juce::String(event.type == loop_rigger::control::MidiMessageType::ControlChange ? "cc" : "note")
                + " channel " + juce::String(event.channel + 1)
                + " number " + juce::String(event.number)
                + " value " + juce::String(event.value);
        }
        if (!midiBridge_->lastError().empty()) {
            status += " error: " + juce::String(midiBridge_->lastError());
        }
        return status;
    }

    void drainMidiInput()
    {
        MidiEvent event;
        while (midiBridge_->popInput(event)) {
            ++midiReceived_;
            const auto previousClearLed = yaeltexSurface_->clearLeds();
            recordDiagnostic_.clear();
            const auto result = yaeltexSurface_->dispatchMidi(event);
            juce::String ringStatus;
            if (event.type == loop_rigger::control::MidiMessageType::ControlChange && event.channel == 2
                && event.value > 0 && result.commandApplied
                && event.number >= 10 && event.number <= 15) {
                // A local encoder can move without changing the last value sent by the host.
                const int value = (event.number == 10 || event.number == 13) ? 127
                    : (event.number == 11 || event.number == 12) ? 64 : 0;
                const loop_rigger::midi_io::MidiFeedbackValue ring{
                    {loop_rigger::control::MidiMessageType::ControlChange, 0, event.number}, value};
                const bool sent = midiBridge_->send(ring.binding, ring.value);
                if (sent) {
                    midiFeedbackDiff_.markSent(ring);
                    ++midiSent_;
                } else {
                    ++midiSendFailures_;
                }
                ringStatus = " ring ch 1 CC " + juce::String(event.number) + " value " + juce::String(value)
                    + (sent ? " sent" : " failed");
            }
            // Both edges can arrive in one timer tick. Preserve each palette change.
            if (previousClearLed != yaeltexSurface_->clearLeds())
                publishMidiFeedback();
            if (midiHistory_.size() == 1000)
                midiHistory_.pop_back();
            midiHistory_.push_front("#" + juce::String(midiReceived_)
                + " " + juce::String(juce::Time::getMillisecondCounter()) + "ms ch "
                + juce::String(event.channel + 1)
                + (event.type == loop_rigger::control::MidiMessageType::ControlChange ? " CC " : " Note ")
                + juce::String(event.number) + " value " + juce::String(event.value)
                + (result.commandApplied ? " applied" : result.bound ? " bound/no command" : " unbound")
                + ringStatus + recordDiagnostic_);
            if (result.bound) {
                ++midiBound_;
            } else {
                ++midiUnbound_;
                lastUnboundMidi_ = event;
            }
            if (result.commandApplied) {
                ++midiCommands_;
            }
        }
    }

    static constexpr std::array<int, 17> scaleCCs_{129, 134, 156, 157, 116, 117, 118, 119, 108, 109, 110, 111, 107, 131, 132, 133, 135};
    std::array<int, scaleCCs_.size()> scaleLedSent_{};
    std::size_t scaleSync_ = 0;

    void publishMidiFeedback(bool timerTick = false)
    {
        if (midiBridge_->outputName().empty()) {
            return;
        }
        auto snapshot = yaeltexSurface_->midiFeedbackSnapshot();
        // Shifted encoder values are persistent, not LEDs to black out at exit.
        const auto& state = engine_.state();
        const auto syncEncoder = [&](int cc, float volume, float pan) {
            snapshot.push_back({{loop_rigger::control::MidiMessageType::ControlChange, 0, cc}, juce::roundToInt(volume * 127.0F)});
            const auto value = pan <= 0.5F ? pan * 128.0F : 64.0F + (pan - 0.5F) * 126.0F;
            snapshot.push_back({{loop_rigger::control::MidiMessageType::ControlChange, 2, cc}, juce::roundToInt(value)});
        };
        const auto& tracks = state.loopers[state.selectedLooper].tracks;
        snapshot.push_back({{loop_rigger::control::MidiMessageType::ControlChange, 0, 0},
                            juce::roundToInt(state.yaeltex.topFxParameters[0] * 127.0F)});
        snapshot.push_back({{loop_rigger::control::MidiMessageType::ControlChange, 0, 8},
                            juce::roundToInt(loop_rigger::core::tempoPosition(state.transport.bpm) * 127.0F)});
        const auto syncLevel = [&](int cc, int parameter) {
            snapshot.push_back({{loop_rigger::control::MidiMessageType::ControlChange, 0, cc},
                                juce::roundToInt(state.master.parameters[parameter] * 127.0F)});
        };
        syncLevel(10, loop_rigger::core::kSamplerVolume);
        syncLevel(13, loop_rigger::core::kSamplerPitchMix);
        syncLevel(14, loop_rigger::core::kSamplerDistortion);
        syncLevel(15, loop_rigger::core::kSamplerDistortionMix);
        const auto syncCentered = [&](int cc, int parameter) {
            const auto v = state.master.parameters[parameter];
            snapshot.push_back({{loop_rigger::control::MidiMessageType::ControlChange, 0, cc},
                                juce::roundToInt(v <= 0.5F ? v * 128.0F : 64.0F + (v - 0.5F) * 126.0F)});
        };
        syncCentered(11, loop_rigger::core::kSamplerPan);
        syncCentered(12, loop_rigger::core::kSamplerPitch);
        for (int i = 0; i < loop_rigger::core::kTracksPerLooper; ++i)
            syncEncoder(16 + i, tracks[i].volume, tracks[i].pan);
        for (int i = 0; i < loop_rigger::core::kLoopers; ++i)
            syncEncoder(24 + i, state.loopers[i].volume, state.loopers[i].pan);
        const bool showSidechain = state.sidechain.enabled[state.selectedLooper];
        for (int t = 0; t < loop_rigger::core::kTracksPerLooper; ++t) {
            const auto send = [&](int channel, int cc, float v) {
                snapshot.push_back({{loop_rigger::control::MidiMessageType::ControlChange, channel, cc},
                                    showSidechain ? juce::roundToInt(127.F * v) : 0});
            };
            send(0, 20 + t, state.sidechain.depth[state.selectedLooper][t]);
            send(0, 28 + t, state.sidechain.decay[t]);
            send(2, 28 + t, state.sidechain.tension[t]);
        }
        auto changes = midiFeedbackDiff_.changes(snapshot);
        // One paced pass after the initial LED burst. Always read current state.
        if (timerTick && scaleSync_ < scaleCCs_.size()) {
            const auto cc = scaleCCs_[scaleSync_++];
            const auto matches = [cc](const auto& led) {
                return led.binding.type == loop_rigger::control::MidiMessageType::ControlChange
                    && led.binding.channel * 128 + led.binding.number == cc;
            };
            const auto current = std::find_if(snapshot.begin(), snapshot.end(), matches);
            if (current != snapshot.end() && std::none_of(changes.begin(), changes.end(), matches))
                changes.push_back(*current);
        }
        for (const auto& feedback : changes) {
            if (midiBridge_->send(feedback.binding, feedback.value)) {
                if (feedback.binding.type == loop_rigger::control::MidiMessageType::ControlChange) {
                    const auto it = std::find(scaleCCs_.begin(), scaleCCs_.end(), feedback.binding.channel * 128 + feedback.binding.number);
                    if (it != scaleCCs_.end())
                        scaleLedSent_[it - scaleCCs_.begin()] = feedback.value;
                }
                midiFeedbackDiff_.markSent(feedback);
                ++midiSent_;
            } else {
                ++midiSendFailures_;
            }
        }
    }

    void clearMidiFeedback()
    {
        if (midiBridge_->outputName().empty() || yaeltexSurface_ == nullptr) {
            return;
        }
        // The idle palette is a visible colour. Disconnect requires black.
        for (const auto& feedback : yaeltexSurface_->midiFeedbackSnapshot()) {
            midiBridge_->send(feedback.binding, 0);
        }
        midiFeedbackDiff_.reset();
    }

    bool hasAudioDeviceType(const juce::String& typeName)
    {
        for (const auto* type : deviceManager.getAvailableDeviceTypes()) {
            if (type != nullptr && type->getTypeName() == typeName) {
                return true;
            }
        }
        return false;
    }

    juce::StringArray availableAudioDeviceTypes()
    {
        juce::StringArray result;
        for (const auto* type : deviceManager.getAvailableDeviceTypes()) {
            if (type != nullptr) {
                result.add(type->getTypeName());
            }
        }
        return result;
    }

    juce::StringArray availableAudioDevices(bool input)
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        if (type == nullptr) {
            return {};
        }
        type->scanForDevices();
        return type->getDeviceNames(input);
    }

    juce::String audioDeviceListDebug(bool input)
    {
        auto devices = availableAudioDevices(input);
        if (devices.isEmpty()) {
            return "[]";
        }

        juce::StringArray quoted;
        for (const auto& device : devices) {
            quoted.add("'" + device + "'");
        }
        return "[" + quoted.joinIntoString("|") + "]";
    }

    static juce::BigInteger firstChannels(int count)
    {
        juce::BigInteger channels;
        if (count > 0) {
            channels.setRange(0, count, true);
        }
        return channels;
    }

    juce::String probeAudioDevice(const juce::String& inputDevice, const juce::String& outputDevice)
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        if (type == nullptr) {
            return "probe: no current type";
        }

        const auto deviceName = outputDevice.isNotEmpty() ? outputDevice : inputDevice;
        if (deviceName.isEmpty()) {
            return "probe: no selected device";
        }

        type->scanForDevices();

        struct ProbeCase {
            const char* label;
            int inputs;
            int outputs;
            double sampleRate;
            int bufferSize;
        };

        constexpr std::array cases {
            ProbeCase { "2x2 48k/128", 2, 2, 48000.0, 128 },
            ProbeCase { "1x2 48k/128", 1, 2, 48000.0, 128 },
            ProbeCase { "0x2 48k/128", 0, 2, 48000.0, 128 },
            ProbeCase { "2x2 default", 2, 2, 0.0, 0 },
            ProbeCase { "1x2 default", 1, 2, 0.0, 0 },
            ProbeCase { "0x2 default", 0, 2, 0.0, 0 },
        };

        juce::String result = "probe '" + deviceName + "'";
        for (const auto& test : cases) {
            auto probe = std::unique_ptr<juce::AudioIODevice>(type->createDevice(deviceName, deviceName));
            if (probe == nullptr) {
                probe = std::unique_ptr<juce::AudioIODevice>(type->createDevice(deviceName, {}));
            }
            if (probe == nullptr) {
                probe = std::unique_ptr<juce::AudioIODevice>(type->createDevice({}, deviceName));
            }
            if (probe == nullptr) {
                result += "\n  " + juce::String(test.label) + ": createDevice failed";
                continue;
            }

            auto error = probe->open(
                firstChannels(test.inputs),
                firstChannels(test.outputs),
                test.sampleRate,
                test.bufferSize);
            if (error.isEmpty()) {
                error = "ok " + juce::String(probe->getCurrentBufferSizeSamples())
                    + "s/" + juce::String(static_cast<int>(probe->getCurrentSampleRate())) + "Hz";
            }
            probe->close();
            result += "\n  " + juce::String(test.label) + ": " + error;
        }
        return result;
    }

    void applyAudioDeviceType(const juce::String& typeName)
    {
        if (typeName.isEmpty()) {
            return;
        }

        lastAudioSetupError_.clear();
        if (deviceManager.getCurrentAudioDeviceType() != typeName) {
            deviceManager.setCurrentAudioDeviceType(typeName, true);
        }
        tryOpenFirstDeviceForCurrentType();
        tryApplyLowLatencyAudioSetup(128);
    }

    void applyAudioDeviceSetup(
        const juce::String& inputDevice,
        const juce::String& outputDevice,
        double sampleRate,
        int bufferSize)
    {
        const auto asio = deviceManager.getCurrentAudioDeviceType() == "ASIO";
        auto selectedInput = inputDevice;
        auto selectedOutput = outputDevice;
        if (asio && selectedInput != selectedOutput) {
            const auto sharedDevice = selectedOutput.isNotEmpty() ? selectedOutput : selectedInput;
            selectedInput = sharedDevice;
            selectedOutput = sharedDevice;
        }

        auto setup = deviceManager.getAudioDeviceSetup();
        setup.inputDeviceName = selectedInput;
        setup.outputDeviceName = selectedOutput;
        if (sampleRate > 0.0) {
            setup.sampleRate = sampleRate;
        }
        if (bufferSize > 0) {
            setup.bufferSize = bufferSize;
        }

        lastAudioSetupAttempt_ = "attempt in '" + setup.inputDeviceName + "' out '" + setup.outputDeviceName + "'";
        lastAudioSetupError_ = deviceManager.setAudioDeviceSetup(setup, true);
        if (asio && lastAudioSetupError_.containsIgnoreCase("No such device")) {
            const auto sharedDevice = setup.outputDeviceName.isNotEmpty() ? setup.outputDeviceName : setup.inputDeviceName;
            if (sharedDevice.isNotEmpty()) {
                lastAudioSetupError_ = deviceManager.initialise(2, 2, nullptr, false, sharedDevice + "*");
                if (lastAudioSetupError_.isEmpty() && (sampleRate > 0.0 || bufferSize > 0)) {
                    auto fallbackSetup = deviceManager.getAudioDeviceSetup();
                    if (sampleRate > 0.0) {
                        fallbackSetup.sampleRate = sampleRate;
                    }
                    if (bufferSize > 0) {
                        fallbackSetup.bufferSize = bufferSize;
                    }
                    lastAudioSetupError_ = deviceManager.setAudioDeviceSetup(fallbackSetup, true);
                }
            }
        }
    }

    void tryOpenFirstDeviceForCurrentType()
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        if (type == nullptr) {
            return;
        }

        type->scanForDevices();
        const auto outputs = type->getDeviceNames(false);
        const auto inputs = type->hasSeparateInputsAndOutputs() ? type->getDeviceNames(true) : outputs;
        const auto output = !outputs.isEmpty() ? outputs[0] : juce::String();
        const auto input = !inputs.isEmpty() ? inputs[0] : output;
        applyAudioDeviceSetup(input, output, 48000.0, 128);
    }

    void preferAsioIfAvailable()
    {
        if (asioPreferenceAttempted_) {
            return;
        }
        asioPreferenceAttempted_ = true;

#if JUCE_WINDOWS
        if (!hasAudioDeviceType("ASIO") || deviceManager.getCurrentAudioDeviceType() == "ASIO") {
            return;
        }

        deviceManager.setCurrentAudioDeviceType("ASIO", true);
        auto* device = deviceManager.getCurrentAudioDevice();
        if (device == nullptr) {
            tryOpenFirstDeviceForCurrentType();
        }
#endif
    }

    void tryApplyLowLatencyAudioSetup(int preferredMaxBufferSamples)
    {
        auto* device = deviceManager.getCurrentAudioDevice();
        if (device == nullptr) {
            return;
        }

        const auto availableBuffers = device->getAvailableBufferSizes();
        auto bestBuffer = 0;
        for (const auto candidate : availableBuffers) {
            if (candidate <= 0) {
                continue;
            }
            if (bestBuffer == 0 || std::abs(candidate - preferredMaxBufferSamples) < std::abs(bestBuffer - preferredMaxBufferSamples)) {
                bestBuffer = candidate;
            }
        }

        if (bestBuffer <= 0 || bestBuffer == device->getCurrentBufferSizeSamples()) {
            return;
        }

        auto setup = deviceManager.getAudioDeviceSetup();
        setup.bufferSize = bestBuffer;
        const auto error = deviceManager.setAudioDeviceSetup(setup, true);
        if (error.isNotEmpty()) {
            lastAudioSetupError_ = error;
        }
    }

    juce::String audioDeviceStatus()
    {
        auto* device = deviceManager.getCurrentAudioDevice();
        const auto setup = deviceManager.getAudioDeviceSetup();
        auto prefix = "type '" + deviceManager.getCurrentAudioDeviceType()
            + "' setup in '" + setup.inputDeviceName
            + "' out '" + setup.outputDeviceName + "' "
            + lastAudioSetupAttempt_ + " ";
        if (device == nullptr) {
            auto status = prefix + "device none";
            if (deviceManager.getCurrentAudioDeviceType() == "ASIO") {
                status += " asio in " + audioDeviceListDebug(true) + " out " + audioDeviceListDebug(false);
            }
            if (lastAudioSetupError_.isNotEmpty()) {
                status += " audio setup: " + lastAudioSetupError_;
            }
            return status;
        }

        const auto sampleRate = device->getCurrentSampleRate();
        const auto bufferSize = device->getCurrentBufferSizeSamples();
        const auto bufferMs = sampleRate > 0.0 ? (static_cast<double>(bufferSize) * 1000.0 / sampleRate) : 0.0;
        auto status = prefix
            + device->getName()
            + " "
            + juce::String(bufferSize)
            + "s/"
            + juce::String(bufferMs, 1)
            + "ms";
        if (lastAudioSetupError_.isNotEmpty()) {
            status += " audio setup: " + lastAudioSetupError_;
        }
        return status;
    }

    class MidiIoPanel final : public juce::Component,
                              private juce::Timer {
    public:
        explicit MidiIoPanel(ProductComponent& owner)
            : owner_(owner)
        {
            setupRow(inputLabel_, input_, "Input");
            setupRow(outputLabel_, output_, "Output");

            refreshButton_.setButtonText("Refresh");
            refreshButton_.onClick = [this] { refresh(); };
            addAndMakeVisible(refreshButton_);

            applyButton_.setButtonText("Apply");
            applyButton_.onClick = [this] {
                owner_.applyMidiSetup(selectedIdentifier(input_, inputs_), selectedIdentifier(output_, outputs_));
                refreshStatus();
            };
            addAndMakeVisible(applyButton_);

            copyHistory_.setButtonText("Copy history");
            copyHistory_.onClick = [this] {
                juce::String history;
                for (const auto& line : owner_.midiHistory_)
                    history << line << "\n";
                juce::SystemClipboard::copyTextToClipboard(history);
            };
            addAndMakeVisible(copyHistory_);
            debug_.setMultiLine(true);
            debug_.setReadOnly(true);
            debug_.setScrollbarsShown(true);
            debug_.setCaretVisible(false);
            debug_.setFont(juce::Font(juce::FontOptions(13.0F)));
            debug_.setColour(juce::TextEditor::textColourId, juce::Colours::white);
            debug_.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0x20202020));
            addAndMakeVisible(debug_);

            refresh();
            startTimerHz(2);
        }

        void resized() override
        {
            auto bounds = getLocalBounds().reduced(18);
            layoutRow(bounds, inputLabel_, input_);
            layoutRow(bounds, outputLabel_, output_);
            auto actions = bounds.removeFromTop(34);
            applyButton_.setBounds(actions.removeFromRight(110));
            actions.removeFromRight(10);
            refreshButton_.setBounds(actions.removeFromRight(110));
            copyHistory_.setBounds(actions.removeFromLeft(135));
            bounds.removeFromTop(10);
            debug_.setBounds(bounds);
        }

    private:
        static void setupRow(juce::Label& label, juce::ComboBox& combo, const juce::String& text)
        {
            label.setText(text, juce::dontSendNotification);
            label.setColour(juce::Label::textColourId, juce::Colours::white);
            combo.setTextWhenNothingSelected("none");
        }

        void setupRow(juce::Label& label, juce::ComboBox& combo, const char* text)
        {
            setupRow(label, combo, juce::String(text));
            addAndMakeVisible(label);
            addAndMakeVisible(combo);
        }

        static void layoutRow(juce::Rectangle<int>& bounds, juce::Label& label, juce::ComboBox& combo)
        {
            auto row = bounds.removeFromTop(42);
            label.setBounds(row.removeFromLeft(90));
            combo.setBounds(row);
            bounds.removeFromTop(8);
        }

        static void fillDevices(
            juce::ComboBox& combo,
            const std::vector<loop_rigger::midi_io::MidiDeviceInfo>& devices,
            const std::string& selectedIdentifier)
        {
            combo.clear(juce::dontSendNotification);
            combo.addItem("none", 1);
            combo.setSelectedId(1, juce::dontSendNotification);
            for (std::size_t index = 0; index < devices.size(); ++index) {
                auto label = juce::String(devices[index].name);
                if (devices[index].identifier != devices[index].name) {
                    label += " [" + juce::String(devices[index].identifier) + "]";
                }
                combo.addItem(label, static_cast<int>(index) + 2);
                if (devices[index].identifier == selectedIdentifier) {
                    combo.setSelectedId(static_cast<int>(index) + 2, juce::dontSendNotification);
                }
            }
        }

        static std::string selectedIdentifier(
            const juce::ComboBox& combo,
            const std::vector<loop_rigger::midi_io::MidiDeviceInfo>& devices)
        {
            const auto index = combo.getSelectedId() - 2;
            if (index < 0 || index >= static_cast<int>(devices.size())) {
                return {};
            }
            return devices[static_cast<std::size_t>(index)].identifier;
        }


        void refresh()
        {
            inputs_ = owner_.midiBridge_->availableInputs();
            outputs_ = owner_.midiBridge_->availableOutputs();
            fillDevices(input_, inputs_, owner_.midiInputIdentifier_);
            fillDevices(output_, outputs_, owner_.midiOutputIdentifier_);
            refreshStatus();
        }

        void refreshStatus()
        {
            if (!debug_.getHighlightedRegion().isEmpty())
                return;
            if (lastReceived_ == owner_.midiReceived_ && lastStatus_ == owner_.midiDeviceStatus())
                return;
            lastReceived_ = owner_.midiReceived_;
            lastStatus_ = owner_.midiDeviceStatus();
            auto status = lastStatus_;
            for (const auto& line : owner_.midiHistory_)
                status << "\n" << line;
            if (debug_.getText() != status) {
                debug_.setText(status, juce::dontSendNotification);
            }
        }

        void timerCallback() override
        {
            refreshStatus();
        }

        ProductComponent& owner_;
        juce::Label inputLabel_;
        juce::Label outputLabel_;
        juce::ComboBox input_;
        juce::ComboBox output_;
        juce::TextButton copyHistory_;
        int lastReceived_ = -1;
        juce::String lastStatus_;
        juce::TextButton refreshButton_;
        juce::TextButton applyButton_;
        juce::TextEditor debug_;
        std::vector<loop_rigger::midi_io::MidiDeviceInfo> inputs_;
        std::vector<loop_rigger::midi_io::MidiDeviceInfo> outputs_;
    };

    class AudioIoPanel final : public juce::Component,
                               private juce::Timer {
    public:
        explicit AudioIoPanel(ProductComponent& owner)
            : owner_(owner)
        {
            addRow(typeLabel_, type_, "Type");
            addRow(inputLabel_, input_, "Input");
            addRow(outputLabel_, output_, "Output");
            addRow(rateLabel_, sampleRate_, "Sample rate");
            addRow(bufferLabel_, bufferSize_, "Buffer");

            test_.setButtonText("Test");
            test_.onClick = [this] {
                owner_.deviceManager.playTestSound();
            };
            addAndMakeVisible(test_);

            controlPanel_.setButtonText("Panel");
            controlPanel_.onClick = [this] {
                if (auto* device = owner_.deviceManager.getCurrentAudioDevice()) {
                    if (device->hasControlPanel()) {
                        device->showControlPanel();
                        refresh();
                    }
                }
            };
            addAndMakeVisible(controlPanel_);

            apply_.setButtonText("Apply");
            apply_.onClick = [this] {
                applySelectedSetup();
            };
            addAndMakeVisible(apply_);

            probe_.setButtonText("Probe");
            probe_.onClick = [this] {
                lastProbe_ = owner_.probeAudioDevice(comboText(input_), comboText(output_));
                setDebugText(owner_.audioDeviceStatus() + "\n" + lastProbe_);
            };
            addAndMakeVisible(probe_);

            debug_.setMultiLine(true);
            debug_.setReadOnly(true);
            debug_.setScrollbarsShown(true);
            debug_.setCaretVisible(false);
            debug_.setPopupMenuEnabled(true);
            debug_.setFont(juce::Font(juce::FontOptions(13.0F)));
            debug_.setColour(juce::TextEditor::textColourId, juce::Colour(0xffffd6d6));
            debug_.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0x20202020));
            debug_.setColour(juce::TextEditor::outlineColourId, juce::Colour(0x558fa0a6));
            addAndMakeVisible(debug_);

            type_.onChange = [this] {
                if (updating_) {
                    return;
                }
                owner_.applyAudioDeviceType(comboText(type_));
                refresh();
            };
            input_.onChange = [this] {
                if (!updating_) {
                    if (owner_.deviceManager.getCurrentAudioDeviceType() == "ASIO") {
                        output_.setSelectedId(input_.getSelectedId(), juce::dontSendNotification);
                    }
                    applySelectedSetup();
                }
            };
            output_.onChange = [this] {
                if (!updating_) {
                    if (owner_.deviceManager.getCurrentAudioDeviceType() == "ASIO") {
                        input_.setSelectedId(output_.getSelectedId(), juce::dontSendNotification);
                    }
                    applySelectedSetup();
                }
            };
            sampleRate_.onChange = [this] {
                if (!updating_) {
                    applySelectedSetup();
                }
            };
            bufferSize_.onChange = [this] {
                if (!updating_) {
                    applySelectedSetup();
                }
            };

            refresh();
            startTimerHz(2);
        }

        void resized() override
        {
            auto bounds = getLocalBounds().reduced(18);
            layoutRow(bounds, typeLabel_, type_);
            layoutRow(bounds, inputLabel_, input_);
            layoutRow(bounds, outputLabel_, output_);
            layoutRow(bounds, rateLabel_, sampleRate_);
            layoutRow(bounds, bufferLabel_, bufferSize_);
            bounds.removeFromTop(8);
            auto actions = bounds.removeFromTop(32);
            test_.setBounds(actions.removeFromRight(96));
            actions.removeFromRight(10);
            controlPanel_.setBounds(actions.removeFromRight(96));
            actions.removeFromRight(10);
            apply_.setBounds(actions.removeFromRight(96));
            actions.removeFromRight(10);
            probe_.setBounds(actions.removeFromRight(96));
            bounds.removeFromTop(10);
            debug_.setBounds(bounds);
        }

    private:
        static void addItems(juce::ComboBox& box, const juce::StringArray& items)
        {
            box.clear(juce::dontSendNotification);
            auto id = 1;
            for (const auto& item : items) {
                box.addItem(item, id++);
            }
        }

        static juce::String comboText(const juce::ComboBox& box)
        {
            auto trimmed = box.getText().trim();
            if ((trimmed.isEmpty() || trimmed == "none" || trimmed == "<< none >>") && box.getSelectedItemIndex() >= 0) {
                trimmed = box.getItemText(box.getSelectedItemIndex()).trim();
            }
            if (trimmed.isEmpty() || trimmed == "none" || trimmed == "<< none >>") {
                return {};
            }
            return trimmed;
        }

        static void selectText(juce::ComboBox& box, const juce::String& text)
        {
            const auto trimmed = text.trim();
            for (int id = 1; id <= box.getNumItems(); ++id) {
                if (box.getItemText(id - 1) == trimmed || box.getItemText(id - 1).startsWith(trimmed)) {
                    box.setSelectedId(id, juce::dontSendNotification);
                    return;
                }
            }
            box.setText(trimmed, juce::dontSendNotification);
        }

        static void selectTextOrFirst(juce::ComboBox& box, const juce::String& text)
        {
            if (text.trim().isNotEmpty()) {
                selectText(box, text);
            } else if (box.getNumItems() > 0) {
                box.setSelectedItemIndex(0, juce::dontSendNotification);
            } else {
                box.setText({}, juce::dontSendNotification);
            }
        }

        static void setupComboRow(juce::Label& label, juce::ComboBox& combo, const juce::String& text)
        {
            label.setText(text, juce::dontSendNotification);
            label.setColour(juce::Label::textColourId, juce::Colours::white);
            combo.setTextWhenNothingSelected("none");
        }

        void addRow(juce::Label& label, juce::ComboBox& combo, const juce::String& text)
        {
            setupComboRow(label, combo, text);
            addAndMakeVisible(label);
            addAndMakeVisible(combo);
        }

        static void layoutRow(juce::Rectangle<int>& bounds, juce::Label& label, juce::ComboBox& combo)
        {
            auto row = bounds.removeFromTop(42);
            label.setBounds(row.removeFromLeft(110));
            combo.setBounds(row);
            bounds.removeFromTop(8);
        }

        void refresh()
        {
            const juce::ScopedValueSetter<bool> scoped(updating_, true);
            addItems(type_, owner_.availableAudioDeviceTypes());
            selectText(type_, owner_.deviceManager.getCurrentAudioDeviceType());

            const auto inputs = owner_.availableAudioDevices(true);
            const auto outputs = owner_.availableAudioDevices(false);
            addItems(input_, inputs);
            addItems(output_, outputs);

            const auto setup = owner_.deviceManager.getAudioDeviceSetup();
            selectTextOrFirst(input_, setup.inputDeviceName);
            selectTextOrFirst(output_, setup.outputDeviceName);

            juce::StringArray rates;
            juce::StringArray buffers;
            if (auto* device = owner_.deviceManager.getCurrentAudioDevice()) {
                for (const auto rate : device->getAvailableSampleRates()) {
                    rates.add(juce::String(static_cast<int>(rate)) + " Hz");
                }
                for (const auto buffer : device->getAvailableBufferSizes()) {
                    const auto ms = device->getCurrentSampleRate() > 0.0
                        ? static_cast<double>(buffer) * 1000.0 / device->getCurrentSampleRate()
                        : 0.0;
                    buffers.add(juce::String(buffer) + " samples (" + juce::String(ms, 1) + " ms)");
                }
            }
            addItems(sampleRate_, rates);
            addItems(bufferSize_, buffers);
            controlPanel_.setEnabled(owner_.deviceManager.getCurrentAudioDevice() != nullptr
                && owner_.deviceManager.getCurrentAudioDevice()->hasControlPanel());
            if (setup.sampleRate > 0.0) {
                selectText(sampleRate_, juce::String(static_cast<int>(setup.sampleRate)) + " Hz");
            }
            if (setup.bufferSize > 0) {
                selectText(bufferSize_, juce::String(setup.bufferSize) + " samples");
            }
            setDebugText(currentDebugText());
        }

        void applySelectedSetup()
        {
            auto rate = 0.0;
            auto buffer = 0;
            const auto rateText = comboText(sampleRate_);
            const auto bufferText = comboText(bufferSize_);
            if (rateText.isNotEmpty()) {
                rate = rateText.getDoubleValue();
            }
            if (bufferText.isNotEmpty()) {
                buffer = bufferText.getIntValue();
            }

            const auto inputDevice = comboText(input_);
            const auto outputDevice = comboText(output_);
            owner_.applyAudioDeviceSetup(inputDevice, outputDevice, rate, buffer);
            if (owner_.deviceManager.getCurrentAudioDeviceType() == "ASIO"
                && owner_.deviceManager.getCurrentAudioDevice() == nullptr) {
                lastProbe_ = owner_.probeAudioDevice(inputDevice, outputDevice);
            } else {
                lastProbe_.clear();
            }
            refresh();
        }

        void timerCallback() override
        {
            setDebugText(currentDebugText());
        }

        juce::String currentDebugText() const
        {
            auto text = owner_.audioDeviceStatus();
            if (lastProbe_.isNotEmpty()) {
                text += "\n" + lastProbe_;
            }
            return text;
        }

        void setDebugText(const juce::String& text)
        {
            if (debug_.getText() != text) {
                debug_.setText(text, juce::dontSendNotification);
            }
        }

        ProductComponent& owner_;
        juce::Label typeLabel_;
        juce::Label inputLabel_;
        juce::Label outputLabel_;
        juce::Label rateLabel_;
        juce::Label bufferLabel_;
        juce::ComboBox type_;
        juce::ComboBox input_;
        juce::ComboBox output_;
        juce::ComboBox sampleRate_;
        juce::ComboBox bufferSize_;
        juce::TextButton test_;
        juce::TextButton controlPanel_;
        juce::TextButton apply_;
        juce::TextButton probe_;
        juce::TextEditor debug_;
        juce::String lastProbe_;
        bool updating_ = false;
    };

    static bool isPlayableTrack(loop_rigger::core::TrackState state)
    {
        return state == loop_rigger::core::TrackState::Recording
            || state == loop_rigger::core::TrackState::Playing
            || state == loop_rigger::core::TrackState::Resampling;
    }

    static std::string trackNodeId(int looper, int track)
    {
        return "looper_" + std::to_string(looper + 1) + "_track_" + std::to_string(track + 1);
    }

    void setupToggle(juce::ToggleButton& button, const juce::String& text, bool initialValue, bool visible = true)
    {
        button.setButtonText(text);
        button.setToggleState(initialValue, juce::dontSendNotification);
        if (visible) {
            addAndMakeVisible(button);
        }
        syncToggleAtomics();
        button.onClick = [this] {
            syncToggleAtomics();
        };
    }

    void syncToggleAtomics()
    {
        audioEnabledValue_.store(audioEnabled_.getToggleState());
        loop1Value_.store(loop1Enabled_.getToggleState());
        loop2Value_.store(loop2Enabled_.getToggleState());
        loop3Value_.store(loop3Enabled_.getToggleState());
        loop4Value_.store(loop4Enabled_.getToggleState());
        sidechainValue_.store(sidechainEnabled_.getToggleState());
    }

    void addToBlock(loop_rigger::audio::AudioBlock& block, int sample, float left, float right)
    {
        if (block.size() < 2 || sample < 0 || sample >= static_cast<int>(block[0].size())) {
            return;
        }
        block[0][static_cast<std::size_t>(sample)] += left;
        block[1][static_cast<std::size_t>(sample)] += right;
    }

    void captureInputBlock(const juce::AudioBuffer<float>& buffer, int startSample, int samples)
    {
        const auto* left = buffer.getNumChannels() > 0 ? buffer.getReadPointer(0, startSample) : nullptr;
        const auto* right = buffer.getNumChannels() > 1 ? buffer.getReadPointer(1, startSample) : nullptr;
        inputPeak_.store(inputCapture_.pushBlock(left, right, samples));
    }

    static bool hasActiveRecording(const loop_rigger::audio::RealtimeAudioState& state)
    {
        for (const auto& looper : state.loopers) {
            for (const auto& track : looper.tracks) {
                if (track.state == loop_rigger::core::TrackState::Recording) {
                    return true;
                }
            }
        }
        return false;
    }

    void addDirectRecordingMonitor(
        juce::AudioBuffer<float>& output,
        int startSample,
        int samples,
        const loop_rigger::audio::RealtimeAudioState& state,
        float masterGain)
    {
        if (output.getNumChannels() <= 0) {
            return;
        }

        const auto targetGain = hasActiveRecording(state) ? state.micVolume : 0.0F;
        const auto rate = sampleRate_.load();
        for (int sample = 0; sample < samples; ++sample) {
            monitorGain_ = smoothGain(monitorGain_, targetGain, rate);
            if (monitorGain_ <= 0.0001F) {
                continue;
            }
            const auto input = inputCapture_.currentBlockFrame(sample);
            const auto left = input.left * monitorGain_ * masterGain;
            const auto right = input.right * monitorGain_ * masterGain;
            output.addSample(0, startSample + sample, clamp(left));
            if (output.getNumChannels() > 1) {
                output.addSample(1, startSample + sample, clamp(right));
            }
        }
    }

    void fillGraphSources(int samples, const loop_rigger::audio::RealtimeAudioState& state)
    {
        int destinationLooper = -1;
        int destinationTrack = -1;
        std::array<std::array<loop_rigger::audio::AudioBlock*, loop_rigger::core::kTracksPerLooper>, loop_rigger::core::kLoopers> trackBuffers{};
        for (int looper = 0; looper < loop_rigger::core::kLoopers; ++looper) {
            for (int track = 0; track < loop_rigger::core::kTracksPerLooper; ++track) {
                trackBuffers[looper][track] = loop_rigger::audio::findNodeBuffer(buffers_, runtime_, trackNodeId(looper, track));
                if (state.loopers[looper].tracks[track].state == loop_rigger::core::TrackState::Resampling) {
                    destinationLooper = looper;
                    destinationTrack = track;
                }
            }
        }
        auto* sampler = loop_rigger::audio::findNodeBuffer(buffers_, runtime_, "one_shot_sampler");
        const auto rate = sampleRate_.load();
        if (state.restartGeneration != lastRestartGeneration_) {
            sampleCounter_.store(0);
            lastRestartGeneration_ = state.restartGeneration;
        }
        const auto start = sampleCounter_.load();
        const auto firstBeat = loopTapeEngine_.playbackBeats(start, rate);
        const auto beatsPerSample = std::max(1.0F, state.bpm) / (60.0 * rate);
        const auto transportGain = state.transportPlaying ? 1.0F : 0.0F;

        const auto gridStart = loopTapeEngine_.transportBeats(start, rate);
        if (state.repeaterSlot < 0 || state.repeaterSlot != previousRepeatSlot_ || state.repeaterDivision != previousDivision_)
            audioLastHit_.store(-1);
        previousRepeatSlot_ = state.repeaterSlot;
        previousDivision_ = state.repeaterDivision;
        repeater_.synchronize(state, firstBeat);
        const auto arpActive = randomArp_.synchronize(state, firstBeat);
        if (!arpActive)
            pads_.releaseArp();
        audioRepeatOffset_.store(static_cast<int>(std::floor(repeater_.markerOffset(firstBeat - gridStart) * 32.0 + 1.0e-7))
                                 % (128 / std::max(1, loop_rigger::audio::Repeater::hitsPerBar(state.repeaterDivision))));
        pads_.setPitch(state.samplerPitch, state.samplerPitchMix);
        const bool duck = sidechainValue_.load() && state.transportPlaying;
        if (!duck && duckingActive_)
            looperSidechain_.reset();
        if (duck)
            looperSidechain_.configure(state.sidechain);
        duckingActive_ = duck;
        for (int sample = 0; sample < samples; ++sample) {
            const auto absoluteSample = start + sample;
            const auto beat = firstBeat + sample * beatsPerSample;
            const auto gridBeat = gridStart + sample * beatsPerSample;
            if (const int hit = repeater_.triggerAt(beat, beatsPerSample); hit >= 0) {
                pads_.triggerRepeat(static_cast<std::size_t>(hit), state.repeaterBank);
                audioLastHit_.store(static_cast<int>(std::fmod(gridBeat * 32.0 + 1.0e-7, 128.0)));
            }
            if (arpActive) {
                if (const auto offset = randomArp_.next(beat, state); offset >= 0)
                    pads_.triggerArp(state.scalePad, state.scaleBank, offset);
            }
            const auto raw = pads_.next(state.repeaterGain);
            const auto instrument = state.mixPad(padDistortion_.process(raw, state.samplerDrive, state.samplerMix));
            loop_rigger::audio::LooperSidechain::Keys keys{};
            loop_rigger::audio::StereoFrame bounce{};

            for (int looper = 0; looper < loop_rigger::core::kLoopers; ++looper) {
                const auto& looperState = state.loopers[looper];
                loop_rigger::audio::StereoFrame drySum{}, wetSum{};
                for (int track = 0; track < loop_rigger::core::kTracksPerLooper; ++track) {
                    auto* block = trackBuffers[looper][track];
                    if (block == nullptr) {
                        continue;
                    }

                    const auto& trackState = looperState.tracks[track];
                    // The armed tape is a sink only. Sources are already monitored.
                    if (trackState.state == loop_rigger::core::TrackState::Resampling)
                        continue;
                    const auto playing = transportGain > 0.0F && isPlayableTrack(trackState.state);
                    const auto audible = playing && !looperState.muted && !trackState.muted;
                    const auto targetGain = audible ? loop_rigger::audio::loopPlaybackGain(looperState.volume, trackState.volume) : 0.0F;
                    trackGains_[looper][track] = smoothGain(trackGains_[looper][track], targetGain, rate);
                    if (trackGains_[looper][track] <= 0.0001F
                        && !(looper == 0 && playing)
                        && trackState.state != loop_rigger::core::TrackState::Recording
                        && trackState.state != loop_rigger::core::TrackState::Resampling) {
                        continue;
                    }

                    const auto input = inputCapture_.currentBlockFrame(sample);
                    const auto tapeFrame = loopTapeEngine_.processTrackSample(
                        trackState,
                        looper,
                        track,
                        absoluteSample,
                        input,
                        state.micVolume,
                        instrument);
                    auto left = tapeFrame.left;
                    auto right = tapeFrame.right;
                    if (looperState.inverted || trackState.inverted) {
                        left = -left;
                        right = -right;
                    }
                    left *= trackGains_[looper][track];
                    right *= trackGains_[looper][track];
                    const auto pan = juce::jlimit(0.0F, 1.0F, trackState.pan);
                    const auto trackFrame = loop_rigger::audio::balanceTrack({left, right}, pan);
                    auto balanced = loop_rigger::audio::balanceTrack(trackFrame, looperState.pan);
                    if (looper == 0) {
                        const auto key = loop_rigger::audio::sidechainKey(tapeFrame, looperState, track);
                        keys[track] = key;
                        const auto peak = std::max(std::abs(key.left), std::abs(key.right));
                        auto& trackPeak = duckMeterWindow_.sidechainKeys[track];
                        trackPeak = std::max(trackPeak, peak);
                        duckMeterWindow_.sidechainSourcePeak = std::max(duckMeterWindow_.sidechainSourcePeak, peak);
                    } else if (duck) {
                        drySum.left += balanced.left;
                        drySum.right += balanced.right;
                        balanced = looperSidechain_.process(looper, track, balanced);
                        wetSum.left += balanced.left;
                        wetSum.right += balanced.right;
                    }
                    if (trackState.resampleSource && audible) {
                        const auto source = loop_rigger::audio::resampleFrame(state.resampleMode, trackState, tapeFrame, balanced);
                        bounce.left += source.left;
                        bounce.right += source.right;
                    }
                    addToBlock(*block, sample, balanced.left, balanced.right);
                }
                // L1 keys are ready for this frame. Keep the tape input dry and
                // use the destination's envelope only on the separate live monitor.
                if (looper == state.selectedLooper && sampler != nullptr) {
                    const auto monitor = duck ? looperSidechain_.monitorPads(looper, instrument) : instrument;
                    addToBlock(*sampler, sample, monitor.left, monitor.right);
                    if (duck && looper > 0 && state.sidechain.monitorPads) {
                        drySum.left += instrument.left;
                        drySum.right += instrument.right;
                        wetSum.left += monitor.left;
                        wetSum.right += monitor.right;
                    }
                }
                if (duck && looper == 0)
                    looperSidechain_.detect(keys);
                else if (duck)
                    duckMeterWindow_.sidechainEnergy[looper - 1].add(drySum.left, drySum.right, wetSum.left, wetSum.right);
            }
            if (destinationLooper >= 0) {
                loopTapeEngine_.processTrackSample(state.loopers[destinationLooper].tracks[destinationTrack],
                    destinationLooper, destinationTrack, absoluteSample, bounce, 1.0F);
            }
        }
    }

    void timerCallback() override
    {
        drainMidiInput();
        publishMidiFeedback(true);
        drainRealtimeTelemetry();
        updateDuckMeter();
        const auto now = juce::Time::getMillisecondCounter();
        if (now - lastMidiScan_ >= 2000U) {
            lastMidiScan_ = now;
            autoConnectMidi();
        }
        loopTapeEngine_.reclaimUnusedStorage();
        const auto& state = engine_.state();
        resampleEnabled_.setToggleState(state.resampleMode == loop_rigger::core::ResampleMode::AllLoopers,
                                        juce::dontSendNotification);
        const auto tick = state.transport.playing && audioEnabledValue_.load() && runtime_.errors.empty()
            ? audioGridTick_.load()
            : -1;
        const auto hit = tick < 0 ? -1 : audioLastHit_.load();
        const auto offset = audioRepeatOffset_.load();
        if (tick != currentTick_ || hit != lastHitTick_ || offset != repeatOffsetTicks_ || state.yaeltex.selectedClockDivision != paintedDivision_
            || state.yaeltex.repeaterSlot != paintedPad_) {
            repeatOffsetTicks_ = offset;
            currentTick_ = tick;
            lastHitTick_ = hit;
            currentSixteenth_ = tick < 0 ? -1 : tick / 8;
            paintedDivision_ = state.yaeltex.selectedClockDivision;
            paintedPad_ = state.yaeltex.repeaterSlot;
            repaint(barBounds_);
        }
        if (std::abs(static_cast<float>(tempo_.getValue()) - state.transport.bpm) > 0.01F) {
            tempo_.setValue(state.transport.bpm, juce::dontSendNotification);
        }
        std::ostringstream status;
        status << "peak " << juce::String(audioPeak_.load(), 3)
               << "  in " << juce::String(inputPeak_.load(), 3)
               << "  sr " << static_cast<int>(sampleRate_.load())
               << "  graph errors " << runtime_.errors.size()
               << "  state drops " << droppedAudioStates_.load()
               << "  telemetry drops " << droppedTelemetry_.load()
               << "  transport " << (state.transport.playing ? "play" : "stop")
               << "  L" << state.selectedLooper + 1
               << "  bpm " << juce::String(state.transport.bpm, 1)
               << "  ";
        const auto beats = state.selectedSampleLengthBars * loop_rigger::core::kBeatsPerBar;
        if (beats < 1.0)
            status << "1/" << static_cast<int>(1.0 / beats);
        else
            status << beats;
        status << (beats == 1.0 ? " beat" : " beats")
               << "  resample " << loop_rigger::core::toString(state.resampleMode)
               << "  midi " << (midiBridge_->inputName().empty() ? "off" : midiBridge_->inputName())
               << "  " << audioDeviceStatus();
        const auto nextStatus = juce::String(status.str());
        if (nextStatus != lastStatus_) {
            lastStatus_ = nextStatus;
            status_.setText(lastStatus_, juce::dontSendNotification);
        }

        if (!showDebugSnapshot_) {
            return;
        }

        std::ostringstream text;
        text << engine_.renderTextSnapshot()
             << "\n\nAudio smoke\n"
             << "sample rate: " << static_cast<int>(sampleRate_.load()) << "\n"
             << "master peak: " << audioPeak_.load() << "\n"
             << "routing graph errors: " << runtime_.errors.size() << "\n"
             << "resample: " << loop_rigger::core::toString(state.resampleMode) << "\n";
        const auto nextSnapshot = juce::String(text.str());
        if (nextSnapshot != lastSnapshot_) {
            lastSnapshot_ = nextSnapshot;
            snapshot_.setText(lastSnapshot_, juce::dontSendNotification);
        }
    }

    void handleAsyncUpdate() override
    {
        drainMidiInput();
        publishMidiFeedback();
    }

    bool prepareRecordingForCommand(const loop_rigger::core::ControllerCommand& command)
    {
        const auto& state = engine_.state();
        const bool record = command.type == loop_rigger::core::CommandType::ToggleTrackRecording;
        if (record)
            recordDiagnostic_ = " L" + juce::String(state.selectedLooper + 1) + " T" + juce::String(command.index + 1)
                + " " + juce::String(loop_rigger::core::toString(state.resampleMode));
        if (!audioStateQueue_.canPush()) {
            if (record)
                recordDiagnostic_ += " audio queue full";
            return false;
        }
        if (!record) {
            return true;
        }

        const auto looper = juce::jlimit(0, loop_rigger::core::kLoopers - 1, state.selectedLooper);
        const auto track = engine_.recordingTarget(command.index);
        if (track < 0) {
            const auto& tracks = state.loopers[looper].tracks;
            if (std::any_of(tracks.begin(), tracks.end(), [](const auto& t) {
                    return t.state == loop_rigger::core::TrackState::Resampling;
                }))
                recordDiagnostic_ += " another track is resampling";
            else if (command.index >= 0 && command.index < loop_rigger::core::kTracksPerLooper
                     && tracks[command.index].state != loop_rigger::core::TrackState::Empty)
                recordDiagnostic_ += " destination occupied";
            else
                recordDiagnostic_ += " no audible playing source";
            return false;
        }
        const auto current = state.loopers[looper].tracks[track].state;
        if (current == loop_rigger::core::TrackState::Recording
            || current == loop_rigger::core::TrackState::Resampling) {
            return true;
        }

        if (current == loop_rigger::core::TrackState::Playing && state.overdubEnabled)
            return true;
        const auto prepared = loopTapeEngine_.prepareRecording({
            looper,
            track,
            state.selectedSampleLengthBars,
            state.transport.bpm,
            sampleRate_.load()
        });
        if (!prepared)
            recordDiagnostic_ += " tape preparation failed, sample rate " + juce::String(sampleRate_.load());
        return prepared;
    }

    static loop_rigger::audio::RealtimeAudioState makeRealtimeAudioState(
        const loop_rigger::core::EngineState& state)
    {
        loop_rigger::audio::RealtimeAudioState result;
        result.micVolume = state.mic.volume;
        result.samplerVolume = state.master.parameters[loop_rigger::core::kSamplerVolume];
        result.samplerPitch = state.master.parameters[loop_rigger::core::kSamplerPitch];
        result.samplerPitchMix = state.master.parameters[loop_rigger::core::kSamplerPitchMix];
        result.samplerPan = state.master.parameters[loop_rigger::core::kSamplerPan];
        result.samplerDrive = state.master.parameters[loop_rigger::core::kSamplerDistortion];
        result.samplerMix = state.master.parameters[loop_rigger::core::kSamplerDistortionMix];
        result.transportPlaying = state.transport.playing;
        result.restartGeneration = state.transport.restartGeneration;
        result.alignmentGeneration = state.transport.alignmentGeneration;
        result.bpm = state.transport.bpm;
        result.repeaterDivision = state.yaeltex.selectedClockDivision;
        result.repeaterSlot = state.yaeltex.repeaterSlot;
        result.repeaterBank = state.yaeltex.repeaterBank;
        result.repeatAnchorGeneration = state.yaeltex.repeatAnchorGeneration;
        result.randomHeld = state.sampler.randomHeld;
        result.randomGeneration = state.sampler.randomGeneration;
        result.scalePad = state.sampler.sequencePad;
        result.scaleBank = state.sampler.sequenceBank;
        result.padScale = state.sampler.scale;
        result.arpBeats = state.sampler.arpBeats;
        result.sequence = state.sampler.sequence;
        result.repeaterGain = state.yaeltex.topFxParameters[0];
        result.selectedLooper = state.selectedLooper;
        result.sidechain = state.sidechain;
        result.resampleMode = state.resampleMode;
        for (int looper = 0; looper < loop_rigger::core::kLoopers; ++looper) {
            const auto& sourceLooper = state.loopers[looper];
            auto& targetLooper = result.loopers[looper];
            targetLooper.volume = sourceLooper.volume;
            targetLooper.pan = sourceLooper.pan;
            targetLooper.muted = sourceLooper.isMuted();
            targetLooper.inverted = sourceLooper.inverted;
            for (int track = 0; track < loop_rigger::core::kTracksPerLooper; ++track) {
                const auto& sourceTrack = sourceLooper.tracks[track];
                auto& targetTrack = targetLooper.tracks[track];
                targetTrack.state = sourceTrack.state;
                targetTrack.overdub = sourceTrack.overdub;
                targetTrack.resampleSource = sourceTrack.resampleSource;
                targetTrack.sampleLengthBars = sourceTrack.sampleLengthBars;
                targetTrack.volume = sourceTrack.volume;
                targetTrack.pan = sourceTrack.pan;
                targetTrack.muted = sourceTrack.isMuted();
                targetTrack.inverted = sourceTrack.inverted;
            }
        }
        for (int slot = 0; slot < loop_rigger::core::kSamplerSlots; ++slot) {
            result.samplerSlots[slot].loaded = state.sampler.slots[slot].loaded;
            result.samplerSlots[slot].triggerBank = state.sampler.slots[slot].triggerBank;
            result.samplerSlots[slot].semitones = state.sampler.slots[slot].semitones;
            result.samplerSlots[slot].triggerCount = state.sampler.slots[slot].triggerCount;
            result.samplerSlots[slot].playing = state.sampler.slots[slot].playing;
        }
        return result;
    }

    void publishAudioState()
    {
        if (!audioStateQueue_.push(makeRealtimeAudioState(engine_.state()))) {
            droppedAudioStates_.fetch_add(1);
        }
    }

    void consumeAudioStateUpdates(int currentTransportSample, int preRollSamples) noexcept
    {
        loop_rigger::audio::RealtimeAudioState next;
        while (audioStateQueue_.pop(next)) {
            if (next.restartGeneration != lastRestartGeneration_) {
                currentTransportSample = 0;
                sampleCounter_.store(0);
                lastRestartGeneration_ = next.restartGeneration;
            }
            loopTapeEngine_.synchronize(next, {
                &inputCapture_,
                currentTransportSample,
                preRollSamples,
                next.micVolume
            });
            for (std::size_t i = 0; i < next.samplerSlots.size(); ++i)
                if (next.samplerSlots[i].playing && next.samplerSlots[i].triggerCount != realtimeAudioState_.samplerSlots[i].triggerCount) {
                    pads_.trigger(i, next.samplerSlots[i].triggerBank, next.samplerSlots[i].semitones);
                }
            realtimeAudioState_ = next;
        }
    }

    void updateDuckMeter()
    {
        const auto active = sidechainEnabled_.getToggleState() && audioEnabled_.getToggleState()
            && engine_.state().transport.playing && runtime_.errors.empty();
        const auto& sc = engine_.state().sidechain;
        const auto selected = engine_.state().selectedLooper;
        const bool monitoring = active && sc.monitorPads && sc.enabled[selected];
        const juce::String caption = monitoring
            ? "LiveLooping host     Pads -> L" + juce::String(selected + 1)
            : juce::String("LiveLooping host     Pads dry");
        if (caption != title_.getText())
            title_.setText(caption, juce::dontSendNotification);
        duckHistory_.refresh(engine_.state().selectedLooper, audioEnabled_.getToggleState()
            && engine_.state().transport.playing && runtime_.errors.empty());
        juce::String display = "SC OFF";
        bool reducing = false;
        if (active) {
            const auto peak = latestTelemetry_.sidechainSourcePeak;
            display = peak > .0001F ? "SC   L1  " + juce::String(juce::Decibels::gainToDecibels(peak), 1) + " dBFS"
                                    : "SC   L1  silent";
            for (std::size_t i = 0; i < duckHold_.size(); ++i) {
                const auto& e = latestTelemetry_.sidechainEnergy[i];
                if (!sc.enabled[i + 1]) {
                    duckHold_[i] = 0;
                    display += "     L" + juce::String(static_cast<int>(i + 2)) + "  off";
                    continue;
                }
                const auto db = e.reductionDb();
                duckHold_[i] = std::max({0.F, db, duckHold_[i] - .5F});
                reducing |= duckHold_[i] >= .1F;
                display += "     L" + juce::String(static_cast<int>(i + 2)) + "  "
                    + (duckHold_[i] >= .1F ? "-" + juce::String(duckHold_[i], 1) + " dB" : juce::String("0 dB"));
            }
        } else {
            duckHold_.fill(0);
            if (sidechainEnabled_.getToggleState())
                display = "SC   idle";
        }
        if (duckMeter_.getText() != display) {
            duckMeter_.setColour(juce::Label::textColourId, juce::Colour(reducing ? 0xffffb320 : 0xffa4afb1));
            duckMeter_.setText(display, juce::dontSendNotification);
        }
    }

    void publishRealtimeTelemetry(int processedSamples) noexcept
    {
        const auto beats = loopTapeEngine_.transportBeats(sampleCounter_.load(), sampleRate_.load());
        audioGridTick_.store(static_cast<int>(std::fmod(beats * 32.0 + 1.0e-7, 128.0)));
        const auto interval = std::max(1, static_cast<int>(sampleRate_.load() / 30.0));
        telemetryPublishAccumulator_ += std::max(0, processedSamples);
        if (telemetryPublishAccumulator_ < interval) {
            return;
        }
        telemetryPublishAccumulator_ %= interval;
        auto telemetry = loopTapeEngine_.telemetry(sampleCounter_.load());
        telemetry.sidechainKeys = duckMeterWindow_.sidechainKeys;
        telemetry.sidechainSourcePeak = duckMeterWindow_.sidechainSourcePeak;
        telemetry.sidechainEnergy = duckMeterWindow_.sidechainEnergy;
        duckMeterWindow_ = {};
        if (!telemetryQueue_.push(telemetry)) {
            droppedTelemetry_.fetch_add(1);
        }
    }

    void drainRealtimeTelemetry()
    {
        loop_rigger::audio::RealtimeTelemetry next;
        while (telemetryQueue_.pop(next)) {
            duckHistory_.push(next);
            latestTelemetry_ = next;
        }
    }

    LiveLoopingEngine& engine_;
    loop_rigger::audio::HostGraphRuntime runtime_;
    loop_rigger::audio::HostGraphBuffers buffers_;
    loop_rigger::audio::LoopTapeEngine loopTapeEngine_;
    loop_rigger::audio::LooperSidechain looperSidechain_;
    bool duckingActive_ = false;
    loop_rigger::audio::RealtimeStateQueue audioStateQueue_;
    loop_rigger::audio::RealtimeAudioState realtimeAudioState_;
    loop_rigger::audio::RealtimeTelemetryQueue telemetryQueue_;
    loop_rigger::audio::RealtimeTelemetry latestTelemetry_;
    loop_rigger::audio::RollingInputBuffer inputCapture_;
    std::unique_ptr<loop_rigger::midi_io::MidiDeviceBridge> midiBridge_ = loop_rigger::midi_io::makeJuceMidiDeviceBridge();
    loop_rigger::audio::RealtimeTelemetry duckMeterWindow_;
    std::array<float, loop_rigger::core::kLoopers - 1> duckHold_{};
    SidechainHistory duckHistory_;
    juce::Label duckMeter_;
    juce::Label title_;
    juce::ToggleButton audioEnabled_;
    juce::ToggleButton loop1Enabled_;
    juce::ToggleButton loop2Enabled_;
    juce::ToggleButton loop3Enabled_;
    juce::ToggleButton loop4Enabled_;
    juce::ToggleButton sidechainEnabled_;
    juce::ToggleButton resampleEnabled_;
    juce::TextButton audioSettingsButton_;
    juce::TextButton midiSettingsButton_;
    struct Level {
        juce::Label label;
        juce::Slider slider;
        juce::ToggleButton mute{"Mute"};
        std::atomic<float> gain;
        explicit Level(float initial) : gain(initial) {}
    };

    void setupLevel(Level& level, const juce::String& name)
    {
        level.label.setText(name, juce::dontSendNotification);
        level.label.setColour(juce::Label::textColourId, juce::Colours::white);
        level.slider.setSliderStyle(juce::Slider::LinearHorizontal);
        level.slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 46, 20);
        level.slider.setRange(0.0, 1.0, 0.01);
        level.slider.setValue(level.gain.load(), juce::dontSendNotification);
        level.mute.setColour(juce::ToggleButton::tickColourId, juce::Colours::orange);
        level.mute.setTitle(name + " mute");
        level.slider.setTitle(name + " gain");
        level.slider.onValueChange = level.mute.onClick = [&level] {
            level.gain.store(level.mute.getToggleState() ? 0.0F : static_cast<float>(level.slider.getValue()));
        };
        addAndMakeVisible(level.label);
        addAndMakeVisible(level.slider);
        addAndMakeVisible(level.mute);
    }

    Level inputLevel_{1.0F}, outputLevel_{0.7F};
    juce::Label tempoLabel_;
    juce::Rectangle<int> barBounds_;
    int currentSixteenth_ = -1;
    int currentTick_ = -1, lastHitTick_ = -1, paintedDivision_ = -1, paintedPad_ = -1;
    int repeatOffsetTicks_ = 0;
    juce::Slider tempo_;
    juce::Label status_;
    juce::TextEditor snapshot_;
    std::unique_ptr<ProfileSurfaceComponent> micSurface_;
    std::unique_ptr<ProfileSurfaceComponent> yaeltexSurface_;
    std::unique_ptr<ProfileSurfaceComponent> synthSurface_;
    std::atomic<double> sampleRate_{48000.0};
    std::atomic<int> sampleCounter_{0};
    std::atomic<int> audioGridTick_{0}, audioLastHit_{-1};
    std::atomic<int> audioRepeatOffset_{0};
    std::atomic<bool> audioEnabledValue_{true};
    std::atomic<bool> loop1Value_{true};
    std::atomic<bool> loop2Value_{true};
    std::atomic<bool> loop3Value_{true};
    std::atomic<bool> loop4Value_{true};
    std::atomic<bool> sidechainValue_{loop_rigger::audio::LooperSidechain::defaultEnabled};
    std::atomic<float> audioPeak_{0.0F};
    std::atomic<float> inputPeak_{0.0F};
    std::atomic<int> droppedAudioStates_{0};
    std::atomic<int> droppedTelemetry_{0};
    loop_rigger::midi_io::MidiFeedbackDiff midiFeedbackDiff_;
    std::string midiInputIdentifier_;
    std::string midiOutputIdentifier_;
    int midiReceived_ = 0;
    bool midiAuto_ = true;
    juce::uint32 lastMidiScan_ = 0;
    std::string activeOutput_;
    juce::String recordDiagnostic_;
    std::deque<juce::String> midiHistory_;
    int midiBound_ = 0;
    int midiCommands_ = 0;
    int midiUnbound_ = 0;
    int midiSent_ = 0;
    int midiSendFailures_ = 0;
    std::optional<MidiEvent> lastUnboundMidi_;
    std::array<std::array<float, loop_rigger::core::kTracksPerLooper>, loop_rigger::core::kLoopers> trackGains_{};
    int lastRestartGeneration_ = 0;
    int lastAudioBlockSamples_ = 0;
    int telemetryPublishAccumulator_ = 0;
    loop_rigger::audio::DrumPads pads_;
    loop_rigger::audio::RandomScaleArp randomArp_;
    loop_rigger::audio::Repeater repeater_;
    int previousRepeatSlot_ = -1, previousDivision_ = -1;
    loop_rigger::audio::SamplerDistortion padDistortion_;
    float monitorGain_ = 0.0F;
    juce::String lastStatus_;
    juce::String lastSnapshot_;
    bool showDebugSnapshot_ = false;
    bool asioPreferenceAttempted_ = false;
    juce::String lastAudioSetupAttempt_;
    juce::String lastAudioSetupError_;
};

std::unique_ptr<ProfileSurfaceComponent> makeProfileSurface(
    LiveLoopingEngine& engine,
    ControllerProfile profile,
    const char* profileFileName,
    const char* layoutFileName,
    bool showEditToolbar,
    std::function<bool(const loop_rigger::core::ControllerCommand&)> beforeCommand,
    std::function<void()> afterCommand,
    const loop_rigger::audio::RealtimeTelemetry* telemetry)
{
#if LIVELOOPING_HAS_PROFILE_IO
    profile = loadProfileOrFallback(profileFileName, std::move(profile));
    const auto layoutPath = std::string(LIVELOOPING_LAYOUT_DIR) + "/" + layoutFileName;
    return std::make_unique<ProfileSurfaceComponent>(engine, std::move(profile), std::move(beforeCommand), std::move(afterCommand), telemetry, loadOptionalLayout(layoutFileName), layoutPath, showEditToolbar);
#else
    juce::ignoreUnused(profileFileName);
    juce::ignoreUnused(layoutFileName);
    juce::ignoreUnused(showEditToolbar);
    return std::make_unique<ProfileSurfaceComponent>(engine, std::move(profile), std::move(beforeCommand), std::move(afterCommand), telemetry);
#endif
}

class PseudoDevicesComponent final : public juce::Component {
public:
    explicit PseudoDevicesComponent(LiveLoopingEngine& engine)
    {
        tabs_.setTabBarDepth(28);
        tabs_.addTab("Mic Kaoss", juce::Colours::darkslategrey,
            makeProfileSurface(engine, makeMicKaossPadProfile(), "kaoss_mic.json", "kaoss_pad.json").release(),
            true);
        tabs_.addTab("Synth Kaoss", juce::Colours::darkslategrey,
            makeProfileSurface(engine, makeSynthKaossPadProfile(), "kaoss_synth.json", "kaoss_pad.json").release(),
            true);
        tabs_.addTab("Yaeltex", juce::Colours::darkslategrey,
            makeProfileSurface(engine, makeYaeltexLiveLoopingProfile(), "yaeltex_livelooping.json", "yaeltex_livelooping.json").release(),
            true);
        viewport_.setViewedComponent(&tabs_, false);
        viewport_.setScrollBarsShown(true, true);
        viewport_.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::all);
        addAndMakeVisible(viewport_);
    }

    void resized() override
    {
        viewport_.setBounds(getLocalBounds());

        const auto visibleBounds = viewport_.getLocalBounds();
        const auto contentSize = contentBoundsFor(visibleBounds.getWidth(), visibleBounds.getHeight());
        tabs_.setBounds(0, 0, contentSize.getWidth(), contentSize.getHeight());

        if (auto* surface = currentSurface()) {
            surface->setBounds(tabs_.getLocalBounds().withTrimmedTop(tabs_.getTabBarDepth()));
        }
    }

private:
    juce::Rectangle<int> contentBoundsFor(int availableWidth, int availableHeight) const
    {
        auto preferredWidth = kPseudoDevicesPreferredWidth;
        auto preferredHeight = kPseudoDevicesPreferredHeight;
        if (const auto* surface = currentSurface()) {
            preferredWidth = surface->getPreferredWidth();
            preferredHeight = surface->getPreferredHeight() + tabs_.getTabBarDepth();
        }

        const auto scale = juce::jmin(
            availableWidth > 0 ? static_cast<float>(availableWidth) / static_cast<float>(preferredWidth) : 1.0F,
            availableHeight > 0 ? static_cast<float>(availableHeight) / static_cast<float>(preferredHeight) : 1.0F);
        const auto readableScale = juce::jmax(0.45F, juce::jmin(1.0F, scale));
        return {
            0,
            0,
            juce::jmax(availableWidth, static_cast<int>(std::round(static_cast<float>(preferredWidth) * readableScale))),
            juce::jmax(availableHeight, static_cast<int>(std::round(static_cast<float>(preferredHeight) * readableScale))),
        };
    }

    ProfileSurfaceComponent* currentSurface() const
    {
        return dynamic_cast<ProfileSurfaceComponent*>(tabs_.getCurrentContentComponent());
    }

    juce::Viewport viewport_;
    juce::TabbedComponent tabs_{juce::TabbedButtonBar::TabsAtTop};
};

#if LIVELOOPING_HAS_PROFILE_IO
struct UiProfileScenarioResult {
    juce::String name;
    ProfileSurfaceComponent::RuntimeProfile profile;
    int attemptedActions = 0;
    int appliedActions = 0;
    double warmupPaintMs = 0.0;
};

void runProfileActions(ProfileSurfaceComponent& surface, const std::vector<std::pair<std::string, float>>& actions)
{
    for (const auto& action : actions) {
        surface.profileClickWidget(action.first, action.second);
        surface.profilePaintOffscreen();
    }
}

UiProfileScenarioResult profileSurface(
    const juce::String& name,
    ProfileSurfaceComponent& surface,
    juce::Rectangle<int> bounds,
    const std::vector<std::pair<std::string, float>>& actions)
{
    surface.setBounds(bounds);
    surface.resized();
    const auto warmupStart = juce::Time::getMillisecondCounterHiRes();
    surface.profilePaintOffscreen();
    const auto warmupPaintMs = juce::Time::getMillisecondCounterHiRes() - warmupStart;
    surface.resetRuntimeProfile();

    UiProfileScenarioResult result;
    result.name = name;
    result.warmupPaintMs = warmupPaintMs;
    result.attemptedActions = static_cast<int>(actions.size());
    for (const auto& action : actions) {
        if (surface.profileClickWidget(action.first, action.second)) {
            ++result.appliedActions;
        }
        surface.profilePaintOffscreen();
    }
    result.profile = surface.runtimeProfile();
    return result;
}

void appendProfileJson(std::ostream& out, const UiProfileScenarioResult& result, bool last)
{
    const auto& profile = result.profile;
    const auto averagePaintMs = profile.paintSamples > 0 ? profile.paintTotalMs / static_cast<double>(profile.paintSamples) : 0.0;
    const auto averageHitTestMs = profile.hitTestSamples > 0 ? profile.hitTestTotalMs / static_cast<double>(profile.hitTestSamples) : 0.0;
    const auto averageHitTestScanned = profile.hitTestSamples > 0
        ? static_cast<double>(profile.hitTestScannedTotal) / static_cast<double>(profile.hitTestSamples)
        : 0.0;

    out << "    {\n"
        << "      \"surface\": \"" << result.name << "\",\n"
        << "      \"attemptedActions\": " << result.attemptedActions << ",\n"
        << "      \"appliedActions\": " << result.appliedActions << ",\n"
        << "      \"warmupPaintMs\": " << result.warmupPaintMs << ",\n"
        << "      \"paintSamples\": " << profile.paintSamples << ",\n"
        << "      \"paintAvgMs\": " << averagePaintMs << ",\n"
        << "      \"paintMaxMs\": " << profile.paintMaxMs << ",\n"
        << "      \"hitTestSamples\": " << profile.hitTestSamples << ",\n"
        << "      \"hitTestAvgMs\": " << averageHitTestMs << ",\n"
        << "      \"hitTestMaxMs\": " << profile.hitTestMaxMs << ",\n"
        << "      \"hitTestAvgScanned\": " << averageHitTestScanned << ",\n"
        << "      \"widgetRepaints\": " << profile.widgetRepaints << ",\n"
        << "      \"fullRepaints\": " << profile.fullRepaints << ",\n"
        << "      \"repaintAreaPixels\": " << profile.repaintAreaPixels << "\n"
        << "    }" << (last ? "\n" : ",\n");
}

int runUiProfileSmoke(LiveLoopingEngine& engine)
{
    auto mic = makeProfileSurface(engine, makeMicKaossPadProfile(), "kaoss_mic.json", "kaoss_pad.json", false);
    auto yaeltex = makeProfileSurface(engine, makeYaeltexLiveLoopingProfile(), "yaeltex_livelooping.json", "yaeltex_livelooping.json", false);
    auto synth = makeProfileSurface(engine, makeSynthKaossPadProfile(), "kaoss_synth.json", "kaoss_pad.json", false);

    using loop_rigger::control::MidiMessageType;
    for (const int number : {10, 11, 12, 13, 14, 15}) {
        const int indices[] = {4, 6, 1, 3, 5, 7};
        const auto index = indices[number - 10];
        const auto press = [&](int value) {
            return yaeltex->dispatchMidi({MidiMessageType::ControlChange, 2, number, value}).commandApplied;
        };
        yaeltex->dispatchMidi({MidiMessageType::ControlChange, 0, number, 37});
        const auto moved = engine.state().master.parameters[index];
        const auto initial = loop_rigger::core::MasterState{}.parameters[index];
        if (moved == initial || !press(127) || engine.state().master.parameters[index] != initial || press(0)) {
            std::cerr << "Sampler single press failed for CC " << number << "\n";
            return 1;
        }
    }

    const auto micActions = std::vector<std::pair<std::string, float>>{
        {"preset_1", 1.0F}, {"preset_4", 1.0F}, {"fx_level", 0.25F}, {"fx_level", 0.75F},
        {"fx_parameter_1", 0.20F}, {"fx_parameter_8", 0.80F}, {"hold", 1.0F},
    };
    const auto yaeltexActions = std::vector<std::pair<std::string, float>>{
        {"looper_1", 1.0F}, {"sample_length_8", 1.0F}, {"record_t1", 1.0F}, {"clear_t1", 1.0F},
        {"select_t1", 1.0F}, {"vol_pan_t1", 0.15F}, {"vol_pan_t1", 0.85F}, {"center_fx_slot_5", 1.0F},
        {"center_fx_dry_wet", 0.70F}, {"center_fx_joystick_1", 0.35F}, {"master_tempo", 0.60F},
        {"master_output_volume", 0.55F}, {"preset_pr3", 1.0F}, {"sampler_slot_4", 1.0F},
    };
    const auto synthActions = std::vector<std::pair<std::string, float>>{
        {"preset_2", 1.0F}, {"preset_7", 1.0F}, {"fx_level", 0.35F}, {"fx_level", 0.90F},
        {"fx_parameter_2", 0.30F}, {"fx_parameter_6", 0.70F}, {"hold", 1.0F},
    };

    const auto results = std::vector<UiProfileScenarioResult>{
        profileSurface("mic_kaoss", *mic, {0, 0, 420, 640}, micActions),
        profileSurface("yaeltex", *yaeltex, {0, 0, 920, 640}, yaeltexActions),
        profileSurface("synth_kaoss", *synth, {0, 0, 420, 640}, synthActions),
    };

    std::cout << "{\n"
              << "  \"scenario\": \"profile-ui-smoke\",\n"
              << "  \"surfaces\": [\n";
    for (size_t index = 0; index < results.size(); ++index) {
        appendProfileJson(std::cout, results[index], index + 1 == results.size());
    }
    std::cout << "  ]\n"
              << "}\n";
    return 0;
}
#endif

class Window final : public juce::DocumentWindow {
public:
    Window(const juce::String& name, std::unique_ptr<juce::Component> content, int width = kProductWindowWidth, int height = kProductWindowHeight)
        : DocumentWindow(name, juce::Colours::black, DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        setResizable(true, false);
        setResizeLimits(900, 560, 3200, 2200);
        setContentOwned(content.release(), true);
        if (width >= 1200) {
            const auto display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
            if (display != nullptr) {
                setBounds(display->userBounds.toNearestInt().reduced(80, 60));
            } else {
                centreWithSize(width, height);
            }
        } else {
            centreWithSize(width, height);
        }
        setVisible(true);
#if JUCE_WINDOWS
        if (width >= 1200) {
            if (auto* peer = getPeer()) {
                ShowWindow(static_cast<HWND>(peer->getNativeHandle()), SW_MAXIMIZE);
            }
        }
#endif
    }

    void closeButtonPressed() override
    {
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }
};

class App final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override
    {
        return "LiveLooping";
    }

    const juce::String getApplicationVersion() override
    {
        return "0.1.0";
    }

    void initialise(const juce::String& commandLine) override
    {
#if LIVELOOPING_HAS_PROFILE_IO
        if (commandLine.contains("--profile-ui-smoke")) {
            setApplicationReturnValue(runUiProfileSmoke(engine_));
            quit();
            return;
        }
#else
        juce::ignoreUnused(commandLine);
#endif
        productWindow_ = std::make_unique<Window>(
            "LiveLooping Product",
            std::make_unique<ProductComponent>(engine_),
            kProductWindowWidth,
            kProductWindowHeight);
    }

    void shutdown() override
    {
        productWindow_.reset();
    }

private:
    LiveLoopingEngine engine_;
    std::unique_ptr<Window> productWindow_;
};

} // namespace

START_JUCE_APPLICATION(App)
