#include "PluginProcessor.h"

#include <algorithm>
#include <cmath>

namespace pod {
namespace {

constexpr auto cream = 0xfff8e9da;
constexpr auto dim = 0xffe6bbb1;
constexpr auto dark = 0xff281619;
constexpr auto accent = 0xffffb38c;

// Model IDs use the Line 6 MIDI Controller Reference. The physical detent
// order comes from the firmware's decoder tables in PanelLayout.
constexpr std::array ampNames{
    "Tube Preamp", "POD Clean", "POD Crunch", "POD Drive", "POD Layer", "Small Tweed", "Tweed Blues", "Black Panel",
    "Modern Class A", "Brit Class A", "Brit Blues", "Brit Classic", "Brit Hi Gain", "Rectified '94", "Modern Hi Gain", "Fuzz Box",
    "Jazz Clean", "Boutique 1", "Boutique 2", "Brit Class A 2", "Brit Class A 3", "Small Tweed 2", "Black Panel 2", "Boutique 3",
    "California Crunch 1", "California Crunch 2", "Rectified 2", "Modern Hi Gain 2", "Line 6 Twang", "Line 6 Crunch 2", "Line 6 Blues", "Line 6 Insane"
};
constexpr std::array effectNames{
    "Chorus 2", "Flanger 1", "Rotary", "Flanger 2", "Delay + Chorus 1", "Delay + Tremolo", "Delay", "Delay + Compressor",
    "Chorus 1", "Tremolo", "Bypass", "Compressor", "Delay + Chorus 2", "Delay + Flanger 1", "Delay + Swell", "Delay + Flanger 2"
};
constexpr std::array cabinetNames{
    "1x8 Tweed Champ", "1x12 Tweed Deluxe", "1x12 AC15", "1x12 Blackface Deluxe", "1x12 Flextone",
    "2x12 Blackface Twin", "2x12 AC30", "2x12 Chieftain", "2x12 POD", "4x10 Bassman", "4x10 POD",
    "4x12 V30", "4x12 '70s", "4x12 Off Axis", "4x12 POD", "No Cabinet"
};
constexpr std::array potNames{"Drive", "Bass", "Middle", "Treble", "Channel Volume", "Reverb", "Effect Tweak"};
constexpr std::array tapNames{"Drive Boost", "Delay Feedback", "Delay Level", "Presence Boost", "Volume Boost", "Reverb Decay", "Fine Speed"};

struct ButtonInfo { const char* name; int key; unsigned bit; int led; };
constexpr std::array buttons{
    ButtonInfo{"Next", 'Q', 8, -1}, ButtonInfo{"Manual", 'W', 6, 2},
    ButtonInfo{"MIDI", 'E', 10, 3}, ButtonInfo{"Save", 'R', 5, 6},
    ButtonInfo{"Previous", 'A', 7, -1}, ButtonInfo{"Tuner", 'S', 9, 8},
    ButtonInfo{"Noise Gate", 'D', 11, 5}, ButtonInfo{"Tap", 'F', 4, 7}
};
constexpr unsigned tapMask = HeadlessArm::tapButtonMask;
constexpr unsigned effectsSelector = 0, ampSelector = 1, cabinetSelector = 2;
constexpr unsigned selectorDetents = 16;
constexpr auto selectorStart = juce::MathConstants<float>::pi;
constexpr auto selectorStep = juce::MathConstants<float>::twoPi / selectorDetents;
constexpr unsigned tunerLamp = 1u << 8, flatLamp = 1u << 9, sharpLamp = 1u << 10;
constexpr int advancedHeight = 150;
constexpr int hardwareHeight = 210, hardwareFooterHeight = 78;
using AdvancedControl = PluginProcessor::AdvancedControl;

// A timer tick can see a snapshot from before the last wheel event. Keep
// accumulating from the displayed value until the board catches up. Bound
// the wait for rejected edits, paused hosts and external changes.
struct WheelTarget {
    void start() { until = juce::Time::getMillisecondCounterHiRes() + 250; }
    bool waiting(bool reached) {
        if (reached)
            until = 0;
        return until != 0 && until > juce::Time::getMillisecondCounterHiRes();
    }
    double until = 0;
};

class PanelKnob final : public juce::Slider {
public:
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override {
        const juce::ScopedValueSetter edit(wheeling, true);
        juce::Slider::mouseWheelMove(event, wheel);
    }

    double snapValue(double value, DragMode mode) override {
        // A Visual boost reads back as either zero or ten. A fractional wheel
        // step would always snap back before reaching the midpoint.
        if (wheeling && boost && value != getValue())
            return value > getValue() ? getMaximum() : getMinimum();
        return juce::Slider::snapValue(value, mode);
    }

    bool boost = false;
    unsigned sample() const { return static_cast<unsigned>(std::lround(102.3 * getValue())); }
    bool wheeling = false;
    WheelTarget target;
};

class ModelBox final : public juce::ComboBox {
public:
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override {
        if (!isEnabled() || isPopupActive() || event.mods.isAnyMouseButtonDown())
            return;
        const auto delta = (wheel.isReversed ? -1 : 1) * wheel.deltaY;
        if (!delta)
            return;
        if (wheel.isSmooth) {
            if (delta * remainder < 0)
                remainder = 0;
            remainder += delta;
            if (std::abs(remainder) < 0.2f)
                return;
        }
        remainder = 0;
        // List order differs from firmware IDs, particularly for Effects and Tap.
        const auto index = getSelectedItemIndex() + (delta < 0 ? 1 : -1);
        if (juce::isPositiveAndBelow(index, getNumItems())) {
            target.start();
            setSelectedItemIndex(index, juce::sendNotificationSync);
        }
    }

    WheelTarget target;
private:
    float remainder = 0;
};

class SelectorDial final : public juce::Slider {
public:
    SelectorDial() {
        setSliderStyle(RotaryHorizontalVerticalDrag);
        setRange(0, selectorDetents - 1, 1);
        setRotaryParameters(selectorStart, selectorStart + selectorDetents * selectorStep, false);
        setTextBoxStyle(NoTextBox, false, 0, 0);
        setWantsKeyboardFocus(true);
    }

    // The full circle has 16 intervals, including the one from detent 15 back to 0.
    double valueToProportionOfLength(double value) override { return value / selectorDetents; }
    double proportionOfLengthToValue(double proportion) override {
        return wrapDetent(juce::roundToInt(proportion * selectorDetents));
    }

    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override {
        if (!isEnabled() || event.mods.isAnyMouseButtonDown())
            return;
        const auto delta = std::abs(wheel.deltaX) > std::abs(wheel.deltaY) ? -wheel.deltaX : wheel.deltaY;
        if (delta == 0.0f || event.eventTime == lastWheelTime)
            return;
        lastWheelTime = event.eventTime;
        target.start();
        const ScopedDragNotification drag(*this);
        step((delta > 0) != wheel.isReversed ? 1 : -1);
    }

    WheelTarget target;

    bool keyPressed(const juce::KeyPress& key) override {
        if (!isEnabled() || key.getModifiers().isAnyModifierKeyDown())
            return false;
        if (key == juce::KeyPress::rightKey || key == juce::KeyPress::upKey)
            step(1);
        else if (key == juce::KeyPress::leftKey || key == juce::KeyPress::downKey)
            step(-1);
        else
            return false;
        return true;
    }

private:
    static int wrapDetent(int detent) {
        constexpr auto count = static_cast<int>(selectorDetents);
        return (detent + count) % count;
    }

    void step(int direction) {
        setValue(wrapDetent(static_cast<int>(getValue()) + direction), juce::sendNotificationSync);
    }

    juce::Time lastWheelTime;
};

void drawHardwareKnob(juce::Graphics& g, juce::Rectangle<float> bounds, float position,
                      float start, float end, bool cyclic, bool enabled) {
    const juce::Graphics::ScopedSaveState save(g);
    const auto centre = bounds.getCentre();
    const auto radius = std::min({bounds.getWidth() * 0.48f, bounds.getHeight() * 0.48f, 47.0f});
    if (radius < 8.0f)
        return;
    g.setOpacity(enabled ? 1.0f : 0.48f);
    const auto ring = juce::Rectangle<float>(2 * radius, 2 * radius).withCentre(centre);
    const auto dial = ring.reduced(radius * 0.22f);
    const auto cap = dial.reduced(radius * 0.18f);
    const auto angle = start + position * (end - start);

    g.setColour(juce::Colour(0x65360d17));
    g.fillEllipse(dial.expanded(4).translated(0, 3));
    g.setColour(juce::Colour(0xfff1bea0));
    const auto steps = cyclic ? selectorDetents : 10u;
    const auto tickCount = cyclic ? steps : steps + 1;
    for (unsigned step = 0; step < tickCount; ++step) {
        const auto tick = start + (end - start) * (static_cast<float>(step) / steps);
        const auto length = step % 5 == 0 ? 5.0f : 2.8f;
        g.drawLine({centre.getPointOnCircumference(radius - length, tick),
                    centre.getPointOnCircumference(radius, tick)}, step % 5 == 0 ? 1.5f : 1.0f);
    }

    auto skirt = juce::ColourGradient(juce::Colour(0xff535050), dial.getCentreX(), dial.getY(),
                                     juce::Colour(0xff161418), dial.getCentreX(), dial.getBottom(), false);
    skirt.addColour(0.55, juce::Colour(0xff28262a));
    g.setGradientFill(skirt);
    g.fillEllipse(dial);
    g.setColour(juce::Colour(0xff1a1519));
    g.drawEllipse(dial, 1.2f);
    g.setColour(juce::Colour(0xff635c58));
    for (int rib = 0; rib < 36; ++rib) {
        const auto edge = rib * juce::MathConstants<float>::twoPi / 36.0f;
        g.drawLine({centre.getPointOnCircumference(cap.getWidth() * 0.5f, edge),
                    centre.getPointOnCircumference(dial.getWidth() * 0.5f - 1.5f, edge)}, 0.85f);
    }

    auto face = juce::ColourGradient(juce::Colour(0xff736b63), cap.getTopLeft(),
                                    juce::Colour(0xff262329), cap.getBottomRight(), false);
    face.addColour(0.36, juce::Colour(0xff494346));
    g.setGradientFill(face);
    g.fillEllipse(cap);
    g.setColour(juce::Colour(0xff968575));
    g.drawEllipse(cap, 0.9f);
    juce::Path grip;
    grip.addRoundedRectangle(centre.x - radius * 0.19f, centre.y - radius * 0.55f,
                             radius * 0.38f, radius * 0.95f, 3.0f);
    grip.applyTransform(juce::AffineTransform::rotation(angle, centre.x, centre.y));
    g.setColour(juce::Colour(0xff2e2a2d));
    g.fillPath(grip);
    g.setColour(juce::Colour(0xff686064));
    g.strokePath(grip, juce::PathStrokeType(0.8f));
    g.setColour(juce::Colour(0xffffd6a5));
    g.drawLine({centre.getPointOnCircumference(radius * 0.31f, angle),
                centre.getPointOnCircumference(radius * 0.58f, angle)}, 3.0f);
}

void drawHardwareEnclosure(juce::Graphics& g, juce::Rectangle<float> area) {
    juce::Path shell;
    shell.startNewSubPath(500, 4);
    shell.cubicTo(726, 4, 923, 105, 979, 260);
    shell.cubicTo(1025, 385, 978, 519, 906, 599);
    shell.cubicTo(845, 666, 774, 669, 692, 640);
    shell.cubicTo(601, 609, 570, 586, 500, 586);
    shell.cubicTo(430, 586, 399, 609, 308, 640);
    shell.cubicTo(226, 669, 155, 666, 94, 599);
    shell.cubicTo(22, 519, -25, 385, 21, 260);
    shell.cubicTo(77, 105, 274, 4, 500, 4);
    shell.closeSubPath();
    shell.applyTransform(juce::AffineTransform::scale(area.getWidth() / 1000.0f, area.getHeight() / 660.0f)
                             .translated(area.getX(), area.getY()));

    g.setColour(juce::Colour(0xff120d10));
    g.fillPath(shell, juce::AffineTransform::translation(0, 5));
    auto enamel = juce::ColourGradient(juce::Colour(0xffeb7160), area.getCentreX(), area.getY(),
                                      juce::Colour(0xff51131e), area.getCentreX(), area.getBottom(), false);
    enamel.addColour(0.16, juce::Colour(0xffbf4946));
    enamel.addColour(0.48, juce::Colour(0xff912a37));
    enamel.addColour(0.86, juce::Colour(0xff761c2b));
    g.setGradientFill(enamel);
    g.fillPath(shell);
    g.setColour(juce::Colour(0xff5d2430));
    g.strokePath(shell, juce::PathStrokeType(4.0f));
    g.setColour(juce::Colour(0xffe89071));
    g.strokePath(shell, juce::PathStrokeType(1.0f));
}

class PanelLook final : public juce::LookAndFeel_V4 {
public:
    PanelLook() {
        setColour(juce::Label::textColourId, juce::Colour(cream));
        setColour(juce::Slider::textBoxTextColourId, juce::Colour(cream));
        setColour(juce::Slider::textBoxBackgroundColourId, juce::Colour(dark));
        setColour(juce::Slider::textBoxOutlineColourId, juce::Colour(0xff674247));
        setColour(juce::Slider::trackColourId, juce::Colour(accent));
        setColour(juce::Slider::thumbColourId, juce::Colour(cream));
        setColour(juce::ComboBox::backgroundColourId, juce::Colour(dark));
        setColour(juce::ComboBox::textColourId, juce::Colour(cream));
        setColour(juce::TextButton::buttonColourId, juce::Colour(dark));
        setColour(juce::TextButton::textColourOffId, juce::Colour(cream));
    }

    bool isHardware() const { return hardware; }
    void setHardware(bool enabled) { hardware = enabled; }

    juce::PopupMenu::Options getOptionsForComboBoxPopupMenu(juce::ComboBox& box, juce::Label& label) override {
        auto options = LookAndFeel_V4::getOptionsForComboBoxPopupMenu(box, label);
        if (box.getComponentID() == "pod-amp")
            return options.withItemThatMustBeVisible(0).withStandardItemHeight(24);
        return options;
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float position,
                          float start, float end, juce::Slider& slider) override {
        if (hardware) {
            drawHardwareKnob(g, juce::Rectangle<float>(x, y, width, height), position, start, end,
                             !slider.getRotaryParameters().stopAtEnd, slider.isEnabled());
            return;
        }
        const auto bounds = juce::Rectangle<float>(x, y, width, height).reduced(5);
        const auto center = bounds.getCentre();
        const auto radius = std::min(bounds.getWidth(), bounds.getHeight()) / 2;
        if (radius < 6)
            return;
        const auto angle = start + position * (end - start);
        g.setOpacity(slider.isEnabled() ? 1.0f : 0.45f);
        juce::Path arc;
        arc.addCentredArc(center.x, center.y, radius, radius, 0, start, end, true);
        g.setColour(juce::Colour(0xff3f181e));
        g.strokePath(arc, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        if (position > 0) {
            arc.clear();
            arc.addCentredArc(center.x, center.y, radius, radius, 0, start, angle, true);
            g.setColour(juce::Colour(accent));
            g.strokePath(arc, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
        const auto dial = juce::Rectangle<float>(2 * radius, 2 * radius).withCentre(center).reduced(6);
        g.setColour(juce::Colour(dark));
        g.fillEllipse(dial);
        g.setColour(juce::Colour(0xff66454b));
        g.drawEllipse(dial, 1);
        g.setColour(juce::Colour(cream));
        g.drawLine({center.getPointOnCircumference(radius * 0.27f, angle),
                    center.getPointOnCircumference(radius - 10, angle)}, 2.5f);
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& colour,
                              bool highlighted, bool down) override {
        if (!hardware) {
            LookAndFeel_V4::drawButtonBackground(g, button, colour, highlighted, down);
            return;
        }
        const auto bounds = button.getLocalBounds().toFloat().reduced(1.0f);
        const auto base = colour.brighter(highlighted ? 0.4f : 0.15f).withMultipliedAlpha(button.isEnabled() ? 1.0f : 0.64f);
        g.setColour(juce::Colour(0xff28131b));
        g.fillRoundedRectangle(bounds, 6);
        const auto cap = bounds.reduced(1.3f).translated(0, down ? 0.6f : -0.5f);
        g.setGradientFill({base.brighter(0.55f), cap.getTopLeft(), base.darker(0.35f), cap.getBottomLeft(), false});
        g.fillRoundedRectangle(cap, 5);
        g.setColour(juce::Colour(button.hasKeyboardFocus(false) ? accent : 0xff896158));
        g.drawRoundedRectangle(cap, 5, 0.8f);
    }

private:
    bool hardware = false;
};

class Display final : public juce::Component {
public:
    Display() { setTitle("The K-Bean display"); setComponentID("pod-display"); }

    void setState(std::array<std::uint8_t, 3> next, unsigned lights) {
        const auto tuningLights = (lights & tunerLamp) ? lights & (tunerLamp | flatLamp | sharpLamp) : 0;
        if (glyphs != next || tunerLights != tuningLights) {
            glyphs = next;
            tunerLights = tuningLights;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override {
        auto digits = getLocalBounds().toFloat();
        g.setColour(juce::Colour(0xff1c1013));
        g.fillRoundedRectangle(digits.reduced(tunerLights ? 0.0f : 12.0f, 0), 9);
        if (tunerLights) {
            g.setFont(juce::FontOptions(10.0f));
            paintTuningLamp(g, digits.removeFromLeft(28), true, tunerLights & flatLamp);
            paintTuningLamp(g, digits.removeFromRight(28), false, tunerLights & sharpLamp);
        }
        const auto scale = std::min(digits.getWidth() / 106.0f, digits.getHeight() / 54.0f);
        const auto center = digits.getCentre();
        g.addTransform(juce::AffineTransform::scale(scale).translated(center.x - 53 * scale, center.y - 27 * scale));
        const std::array<juce::Rectangle<float>, 8> segments{{
            {6, 4, 16, 3.5f}, {22, 8, 3.5f, 16}, {22, 27, 3.5f, 16}, {6, 44, 16, 3.5f},
            {2, 27, 3.5f, 16}, {2, 8, 3.5f, 16}, {6, 24, 16, 3.5f}, {27, 44, 3.5f, 3.5f}
        }};
        for (unsigned digit = 0; digit < glyphs.size(); ++digit) {
            for (unsigned bit = 0; bit < segments.size(); ++bit) {
                g.setColour(juce::Colour(glyphs[digit] & (1u << bit) ? 0xffff654e : 0xff391e23));
                g.fillRoundedRectangle(segments[bit].translated(3.0f + 34.0f * digit, 1), 1.2f);
            }
        }
    }

private:
    static void paintTuningLamp(juce::Graphics& g, juce::Rectangle<float> area, bool flat, bool lit) {
        const auto x = area.getCentreX();
        const auto y = area.getCentreY() - 6.0f;
        const auto tip = flat ? -5.0f : 5.0f;
        juce::Path arrow;
        arrow.addTriangle(x + tip, y, x - tip, y - 5, x - tip, y + 5);
        g.setColour(juce::Colour(lit ? 0xffff654e : 0xff532a2e));
        g.fillPath(arrow);
        g.setColour(juce::Colour(lit ? cream : dim));
        g.drawText(flat ? "Flat" : "Sharp", area.withTop(y + 7).withHeight(12), juce::Justification::centred);
    }

    std::array<std::uint8_t, 3> glyphs{};
    unsigned tunerLights = 0;
};

class Indicators final : public juce::Component {
public:
    Indicators() { setTitle("Clip, MIDI and Edited indicators"); setComponentID("pod-indicators"); }

    void setLights(std::array<bool, 3> next) {
        if (lights != next) {
            lights = next;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override {
        constexpr std::array names{"Clip", "MIDI", "Edited"};
        auto row = getLocalBounds().withTrimmedTop(12);
        g.setFont(juce::FontOptions(12));
        for (unsigned i = 0; i < lights.size(); ++i) {
            auto cell = row.removeFromLeft(row.getWidth() / static_cast<int>(lights.size() - i));
            const auto top = cell.removeFromTop(17).toFloat();
            const auto lamp = juce::Rectangle<float>(11, 11).withCentre(top.getCentre());
            g.setColour(juce::Colour(dark));
            g.fillEllipse(lamp.expanded(1));
            g.setColour(juce::Colour(lights[i] ? 0xffff8868 : 0xff532a2e));
            g.fillEllipse(lamp);
            g.setColour(juce::Colour(cream));
            g.drawText(names[i], cell.removeFromTop(17), juce::Justification::centred);
        }
    }

private:
    std::array<bool, 3> lights{};
};

class PanelEditor final : public juce::AudioProcessorEditor, private juce::Timer, private juce::KeyListener {
public:
    explicit PanelEditor(PluginProcessor& owner)
        : AudioProcessorEditor(owner), processor(owner),
          inputAttachment(owner.inputGainParameter(), input),
          outputAttachment(owner.outputLevelParameter(), output) {
        look.setHardware(PluginProcessor::prefersHardwarePanel());
        setLookAndFeel(&look);
        setWantsKeyboardFocus(true);
        setFocusContainerType(FocusContainerType::keyboardFocusContainer);
        addKeyListener(this);
        addAndMakeVisible(firmwareError);
        firmwareError.setJustificationType(juce::Justification::centredRight);
        firmwareError.setColour(juce::Label::textColourId, juce::Colour(cream));
        addAndMakeVisible(locate);
        locate.setComponentID("pod-firmware");
        locate.onClick = [this] { openFirmwareMenu(); };
        addAndMakeVisible(power);
        power.setComponentID("pod-power");
        power.setTooltip("Hold F for service tests, R for Cabinet Tuning, or Q + A for factory reset while powering on");
        power.onClick = [this] {
            const auto enabling = !processor.poweredOn();
            const auto pressed = mouseButtons | keyButtons;
            if (processor.setPower(enabling, pressed))
                sentButtons = enabling ? pressed : 0;
            timerCallback();
        };
        addAndMakeVisible(display);
        addAndMakeVisible(indicators);
        addAndMakeVisible(visual);
        visual.setComponentID("pod-visual");
        visual.onClick = [this] {
            processor.setVisualPanel(!processor.visualPanel());
            timerCallback();
        };
        addAndMakeVisible(appearance);
        appearance.setComponentID("pod-panel-appearance");
        appearance.setTitle("Panel appearance");
        appearance.onClick = [this] {
            const auto height = getHeight() + (look.isHardware() ? -hardwareHeight : hardwareHeight);
            look.setHardware(!look.isHardware());
            PluginProcessor::rememberHardwarePanel(look.isHardware());
            updateAppearanceButton();
            resizePanel(height);
            timerCallback();
        };
        configureGain(input, inputLabel, "Input Gain (dB)");
        configureGain(output, outputLabel, "Output Level (dB)");
        output.setComponentID("pod-output-level");
        outputLabel.setComponentID("pod-output-level-label");
        configureAdvanced();
        for (unsigned i = 0; i < pots.size(); ++i)
            configurePot(pots[i], i);
        constexpr std::array selectorIds{"pod-effects", "pod-amp", "pod-cabinet"};
        for (unsigned i = 0; i < selectors.size(); ++i) {
            auto& selector = selectors[i];
            addAndMakeVisible(selector.label);
            addAndMakeVisible(selector.control);
            addAndMakeVisible(selector.active);
            selector.control.setComponentID(selectorIds[i]);
            selector.control.onChange = [this, i] { selectModel(i); };
        }
        for (unsigned i = 0; i < selectorDials.size(); ++i) {
            auto& dial = selectorDials[i];
            addChildComponent(dial);
            dial.setComponentID(i == ampSelector ? "pod-amp-dial" : "pod-effects-dial");
            dial.onValueChange = [this, i] {
                if (view) {
                    const auto detent = static_cast<unsigned>(selectorDials[i].getValue());
                    processor.postPanel(ControlEventKind::PanelSelector, i, view->layout.rawSelector[i][detent]);
                }
            };
            for (unsigned detent = 0; detent < selectorDetents; ++detent) {
                auto& label = selectorLegends[i][detent];
                addChildComponent(label);
                label.setInterceptsMouseClicks(false, false);
                label.setComponentID(juce::String(i == ampSelector ? "pod-amp-legend-" : "pod-effects-legend-") + juce::String(detent));
            }
        }
        auto& amps = selectors[ampSelector].control;
        amps.addSectionHeading("Panel models");
        for (unsigned i = 0; i < 16; ++i)
            amps.addItem(ampNames[i], i + 1);
        amps.getRootMenu()->addColumnBreak();
        amps.addSectionHeading("Tap models");
        for (unsigned i = 16; i < ampNames.size(); ++i)
            amps.addItem(ampNames[i], i + 1);
        for (unsigned i = 0; i < cabinetNames.size(); ++i)
            selectors[cabinetSelector].control.addItem(cabinetNames[i], i + 1);
        for (unsigned i = 0; i < buttons.size(); ++i) {
            auto& control = buttonControls[i];
            control.setButtonText(i == 0 ? juce::String::charToString(0x25b2) :
                                  i == 4 ? juce::String::charToString(0x25bc) : juce::String(buttons[i].name));
            control.setTitle(buttons[i].name);
            control.setTooltip(juce::String(buttons[i].name) + " (" + juce::String::charToString(buttons[i].key) + ")");
            control.setComponentID(juce::String("pod-button-") + buttons[i].name);
            addAndMakeVisible(control);
            control.onStateChange = [this, i] {
                const auto mask = 1u << buttons[i].bit;
                mouseButtons = (mouseButtons & ~mask) | (buttonControls[i].isDown() ? mask : 0);
                sendButtons();
            };
        }
        for (auto* control : {&air, &stereo})
            addAndMakeVisible(*control);
        air.setComponentID("pod-air");
        stereo.setComponentID("pod-stereo");
        air.onClick = [this] {
            if (view) {
                const auto next = view->state.adc[7] < 512 ? 1023 : 0;
                processor.postPanel(ControlEventKind::PanelAdc, 7, next);
            }
        };
        stereo.onClick = [this] {
            if (view)
                processor.postPanel(ControlEventKind::PanelDigitalBit, 1, !(view->state.digital & 2));
        };
        updateAppearanceButton();
        setResizable(true, true);
        setSize(924, 418 + (look.isHardware() ? hardwareHeight : 0));
        resizePanel(getHeight());
        timerCallback();
        startTimerHz(30);
    }

    ~PanelEditor() override {
        stopTimer();
        mouseButtons = keyButtons = 0;
        sendButtons();
        setLookAndFeel(nullptr);
    }

    void mouseDown(const juce::MouseEvent&) override { grabKeyboardFocus(); }

    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff21191c));
        if (look.isHardware()) {
            paintHardware(g);
            return;
        }
        const auto face = getLocalBounds().toFloat().reduced(8);
        g.setGradientFill({juce::Colour(0xffaa343f), face.getTopLeft(), juce::Colour(0xff651f2b), face.getBottomRight(), false});
        g.fillRoundedRectangle(face, 20);
        g.setColour(juce::Colour(0xffc15e62));
        g.drawRoundedRectangle(face, 20, 1);
        g.setColour(juce::Colour(cream));
        g.setFont(juce::FontOptions(29, juce::Font::bold));
        g.drawText(processor.getName(), 30, 22, 180, 34, juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xffcf7375));
        const auto extraHeight = advancedPanel.isVisible() ? advancedHeight : 0;
        g.drawHorizontalLine(getHeight() - 70 - extraHeight, 28.0f, static_cast<float>(getWidth() - 28));
        if (extraHeight)
            g.drawHorizontalLine(getHeight() - advancedHeight - 20, 28.0f, static_cast<float>(getWidth() - 28));
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(28, 20);
        if (advancedPanel.isVisible())
            layoutAdvanced(bounds.removeFromBottom(advancedHeight));
        if (look.isHardware()) {
            layoutHardwareFooter(bounds.removeFromBottom(hardwareFooterHeight));
            layoutHardware();
        } else {
            layoutFooter(bounds.removeFromBottom(42));
            layoutCompact(bounds);
        }
    }

private:
    struct Pot {
        juce::Label label, active;
        PanelKnob slider;
        bool dragging = false;
    };
    template<class Control = juce::ComboBox>
    struct Menu {
        Control control;
        int handledItem = 0;

        bool canRefresh() const {
            // JUCE closes the popup before it delivers the new item's onChange.
            return !control.isPopupActive() && control.getSelectedId() == handledItem;
        }

        void showItem(int item) {
            control.setSelectedId(item, juce::dontSendNotification);
            handledItem = control.getSelectedId();
        }
    };

    struct Selector : Menu<ModelBox> {
        juce::Label label, active;
    };

    void updateAppearanceButton() {
        const auto hardware = look.isHardware();
        appearance.setButtonText(hardware ? "Compact" : "Hardware");
        appearance.setTooltip(hardware ? "Switch to the compact panel" : "Switch to the hardware panel");
        for (auto& dial : selectorDials)
            dial.setVisible(hardware);
        for (auto& legend : selectorLegends)
            for (auto& label : legend)
                label.setVisible(hardware);
        output.setSliderStyle(hardware ? juce::Slider::RotaryHorizontalVerticalDrag : juce::Slider::LinearHorizontal);
        output.setTextBoxStyle(hardware ? juce::Slider::TextBoxBelow : juce::Slider::TextBoxRight,
                               false, hardware ? 60 : 72, hardware ? 25 : 26);
        outputLabel.setText(hardware ? "Output Level" : "Output Level (dB)", juce::dontSendNotification);
        outputLabel.setJustificationType(hardware ? juce::Justification::centred : juce::Justification::centredLeft);
        for (unsigned i = 0; i < selectors.size(); ++i) {
            auto& selector = selectors[i];
            const auto alignment = hardware ? juce::Justification::centred : juce::Justification::centredLeft;
            selector.label.setJustificationType(alignment);
            selector.active.setJustificationType(alignment);
            if (hardware)
                selector.control.hidePopup();
            selector.control.setVisible(!hardware);
            const auto showLabel = !hardware || i != cabinetSelector;
            selector.label.setVisible(showLabel);
            selector.active.setVisible(showLabel);
        }
    }

    void resizePanel(int height) {
        const auto extra = (look.isHardware() ? hardwareHeight : 0) + (advancedPanel.isVisible() ? advancedHeight : 0);
        setResizeLimits(880, 385 + extra, 1260, 620 + extra);
        setSize(getWidth(), height);
        resized();
        repaint();
    }

    juce::Rectangle<float> hardwareFace() const {
        const auto extra = advancedPanel.isVisible() ? advancedHeight : 0;
        const auto area = getLocalBounds().toFloat().reduced(10, 8).withTrimmedBottom(96.0f + extra);
        constexpr float aspect = 1000.0f / 660.0f;
        return area.withSizeKeepingCentre(std::min(area.getWidth(), area.getHeight() * aspect),
                                          std::min(area.getHeight(), area.getWidth() / aspect));
    }

    void paintHardware(juce::Graphics& g) const {
        drawHardwareEnclosure(g, hardwareFace());

        const auto panel = display.getBounds().getUnion(indicators.getBounds()).getUnion(buttonControls.back().getBounds());
        const auto inset = panel.toFloat().expanded(12, 6);
        g.setColour(juce::Colour(0xff631e2d));
        g.fillRoundedRectangle(inset.expanded(3), 15);
        g.setGradientFill({juce::Colour(0xff3d2c30), inset.getTopLeft(), juce::Colour(0xff1a1016), inset.getBottomRight(), false});
        g.fillRoundedRectangle(inset, 13);
        g.setColour(juce::Colour(0xffad6063));
        g.drawRoundedRectangle(inset, 13, 1);

        g.setColour(juce::Colour(cream));
        g.setFont(juce::FontOptions(29.0f, juce::Font::bold));
        g.drawFittedText(processor.getName(), hardwareTitle, juce::Justification::centred, 1);

        g.setColour(juce::Colour(0xff503039));
        if (advancedPanel.isVisible())
            g.drawHorizontalLine(advancedPanel.getY(), 28.0f, static_cast<float>(getWidth() - 28));
    }

    void layoutFooter(juce::Rectangle<int> bottom) {
        advanced.setBounds(bottom.removeFromRight(104).reduced(4, 7));
        const auto gainWidth = (bottom.getWidth() - 223) / 2;
        layoutGain(bottom.removeFromLeft(gainWidth), input, inputLabel);
        layoutGain(bottom.removeFromLeft(gainWidth), output, outputLabel);
        air.setBounds(bottom.removeFromLeft(115).reduced(4, 7));
        stereo.setBounds(bottom.removeFromLeft(108).reduced(4, 7));
    }

    void layoutHardwareFooter(juce::Rectangle<int> bounds) {
        auto controls = bounds.removeFromTop(37);
        appearance.setBounds(controls.removeFromLeft(98).reduced(4, 4));
        visual.setBounds(controls.removeFromLeft(86).reduced(4, 4));
        power.setBounds(controls.removeFromLeft(98).reduced(4, 4));
        air.setBounds(controls.removeFromLeft(111).reduced(4, 4));
        stereo.setBounds(controls.removeFromLeft(96).reduced(4, 4));
        advanced.setBounds(controls.removeFromRight(111).reduced(4, 4));
        locate.setBounds(controls.removeFromRight(190).reduced(4, 4));
        layoutGain(bounds.removeFromLeft(285), input, inputLabel);
        firmwareError.setBounds(bounds.reduced(4, 7));
    }

    void layoutCompact(juce::Rectangle<int> bounds) {
        auto header = bounds.removeFromTop(58);
        auto brand = header.removeFromLeft(178);
        appearance.setBounds(brand.removeFromBottom(22).removeFromLeft(106));
        auto firmwareArea = header.removeFromRight(164).withTrimmedTop(8);
        locate.setBounds(firmwareArea.removeFromTop(37).reduced(0, 2));
        firmwareError.setBounds(firmwareArea);
        display.setBounds(header.removeFromLeft(164).reduced(2, 0));
        visual.setBounds(header.removeFromLeft(86).reduced(2, 12));
        power.setBounds(header.removeFromLeft(104).reduced(4, 12));
        indicators.setBounds(header.withSizeKeepingCentre(124, header.getHeight()));
        bounds.removeFromTop(10);
        auto switching = bounds.removeFromBottom(82);
        layoutSelectors(switching.removeFromLeft(switching.getWidth() * 60 / 100));
        layoutButtons(switching.withHeight(76));
        bounds.removeFromBottom(12);
        layoutPots(bounds);
    }

    void layoutHardware() {
        const auto face = hardwareFace();
        const auto region = [face](float x, float y, float width, float height) {
            return juce::Rectangle<float>(face.getX() + x * face.getWidth(), face.getY() + y * face.getHeight(),
                                          width * face.getWidth(), height * face.getHeight()).toNearestInt();
        };
        constexpr std::array arc{
            juce::Point{0.148f, 0.350f}, juce::Point{0.267f, 0.206f}, juce::Point{0.417f, 0.143f},
            juce::Point{0.583f, 0.143f}, juce::Point{0.724f, 0.206f}, juce::Point{0.852f, 0.350f},
            juce::Point{0.895f, 0.566f}
        };
        for (unsigned i = 0; i < pots.size(); ++i) {
            auto cell = region(arc[i].x - 0.064f, arc[i].y - 0.055f, 0.128f, 0.228f);
            pots[i].active.setBounds(cell.removeFromBottom(16));
            pots[i].label.setBounds(cell.removeFromBottom(19));
            pots[i].slider.setBounds(cell);
        }
        auto outputArea = region(0.038f, 0.543f, 0.134f, 0.212f);
        outputLabel.setBounds(outputArea.removeFromBottom(19));
        output.setBounds(outputArea);

        hardwareTitle = region(0.300f, 0.316f, 0.400f, 0.080f);
        auto controls = region(0.240f, 0.424f, 0.520f, 0.192f);
        auto screen = controls.removeFromLeft(controls.getWidth() * 39 / 100).reduced(0, 2);
        indicators.setBounds(screen.removeFromBottom(40));
        display.setBounds(screen);
        layoutButtons(controls);

        layoutHardwareSelector(ampSelector, region(0.242f, 0.739f, 0.09f, 0.142f), face.getWidth());
        layoutHardwareSelector(effectsSelector, region(0.665f, 0.739f, 0.09f, 0.142f), face.getWidth());
    }

    void layoutHardwareSelector(unsigned i, juce::Rectangle<int> bounds, float faceWidth) {
        auto& selector = selectors[i];
        selectorDials[i].setBounds(bounds);
        const auto centre = bounds.getCentre();
        const auto line = juce::roundToInt(faceWidth * 0.014f);
        const auto width = juce::roundToInt(faceWidth * 0.155f);
        const auto labelRadius = bounds.getWidth() * 0.45f + line * 0.6f;
        for (unsigned detent = 0; detent < selectorDetents; ++detent) {
            const auto side = detent < 8 ? -1 : 1;
            const auto centred = detent == 0 || detent == 8;
            const auto row = detent <= 8 ? 4 - static_cast<int>(detent) : static_cast<int>(detent) - 12;
            const auto angle = selectorStart + detent * selectorStep;
            const auto edge = juce::roundToInt(centre.x + std::sin(angle) * labelRadius) + 2 * side;
            const auto x = centred ? centre.x - width / 2 : edge - (side < 0 ? width : 0);
            auto& label = selectorLegends[i][detent];
            label.setBorderSize({0, 0, 0, 0});
            label.setFont(juce::FontOptions(line * 0.87f, juce::Font::bold));
            label.setJustificationType(centred ? juce::Justification::centred :
                                       side < 0 ? juce::Justification::centredRight : juce::Justification::centredLeft);
            label.setBounds(x, centre.y + row * line - line / 2, width, line);
        }
        selector.label.setBounds(centre.x - width / 2, centre.y - 6 * line, width, line);
        selector.active.setBounds(centre.x - width / 2, centre.y - 7 * line, width, line);
    }

    void layoutSelectors(juce::Rectangle<int> bounds) {
        const auto width = bounds.getWidth() / 3;
        layoutSelector(selectors[ampSelector], bounds.removeFromLeft(width));
        layoutSelector(selectors[cabinetSelector], bounds.removeFromLeft(width));
        layoutSelector(selectors[effectsSelector], bounds);
    }

    void layoutButtons(juce::Rectangle<int> bounds) {
        for (unsigned row = 0; row < 2; ++row) {
            auto line = bounds.removeFromTop(bounds.getHeight() / (2 - row));
            for (unsigned col = 0; col < 4; ++col)
                buttonControls[row * 4 + col].setBounds(line.removeFromLeft(line.getWidth() / (4 - col)).reduced(3, 4));
        }
    }

    void layoutPots(juce::Rectangle<int> bounds) {
        for (unsigned i = 0; i < pots.size(); ++i) {
            auto cell = bounds.removeFromLeft(bounds.getWidth() / (pots.size() - i)).reduced(4, 0);
            pots[i].label.setBounds(cell.removeFromTop(25));
            pots[i].active.setBounds(cell.removeFromBottom(24));
            pots[i].slider.setBounds(cell);
        }
    }

    void configureAdvanced() {
        addAndMakeVisible(advanced);
        addChildComponent(advancedPanel);
        advancedPanel.setComponentID("pod-advanced-panel");
        advanced.setComponentID("pod-advanced");
        advanced.onClick = [this] {
            const auto show = !advancedPanel.isVisible();
            const auto height = getHeight() + (show ? advancedHeight : -advancedHeight);
            advancedPanel.setVisible(show);
            advanced.setToggleState(show, juce::dontSendNotification);
            resizePanel(height);
        };
        advancedPanel.addAndMakeVisible(reverbTypeLabel);
        reverbTypeLabel.setText("Reverb Type", juce::dontSendNotification);
        advancedPanel.addAndMakeVisible(reverbType);
        reverbType.setComponentID("pod-reverb-type");
        reverbType.setTitle("Reverb Type");
        reverbType.addItem("Spring", 1);
        reverbType.addItem("Room", 2);
        reverbType.onChange = [this] {
            if (const auto selected = reverbType.getSelectedId())
                processor.postAdvanced(AdvancedControl::ReverbType, selected == 2 ? 127 : 0);
        };
        constexpr std::array names{"Gate Threshold", "Gate Decay", "A.I.R. Room"};
        constexpr std::array ids{"pod-gate-threshold", "pod-gate-decay", "pod-air-room"};
        constexpr std::array controls{AdvancedControl::GateThreshold, AdvancedControl::GateDecay, AdvancedControl::AirRoom};
        for (unsigned i = 0; i < advancedValues.size(); ++i) {
            auto& slider = advancedValues[i];
            auto& label = advancedLabels[i];
            advancedPanel.addAndMakeVisible(label);
            label.setText(names[i], juce::dontSendNotification);
            advancedPanel.addAndMakeVisible(slider);
            slider.setComponentID(ids[i]);
            slider.setTitle(names[i]);
            slider.setSliderStyle(juce::Slider::LinearHorizontal);
            slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 57, 26);
            slider.setRange(0.0, 10.0, 0.0);
            slider.setNumDecimalPlacesToDisplay(2);
            slider.onValueChange = [this, i, control = controls[i]] {
                processor.postAdvanced(control, static_cast<std::uint8_t>(std::lround(12.7 * advancedValues[i].getValue())));
            };
        }
        advancedValues.back().setTooltip("A.I.R. Room is audible in Direct mode");

        auto& dspEngine = engineMenu.control;
        advancedPanel.addAndMakeVisible(dspEngine);
        dspEngine.setComponentID("pod-dsp-engine");
        dspEngine.setTitle("DSP Engine");
        dspEngine.setTooltip("Switch between takes. Audio pauses briefly and effect tails restart.");
        dspEngine.addItem("Original DSP", 1);
        dspEngine.addItem("DSP Reimplementation", 2);
        dspEngine.onChange = [this] {
            if (const auto id = engineMenu.control.getSelectedId()) {
                engineMenu.handledItem = id;
                processor.setDspEngine(id == 1 ? DspEngine::Original : DspEngine::Reimplementation);
                timerCallback();
            }
        };
        advancedPanel.addAndMakeVisible(engineLabel);
        engineLabel.setText("DSP Engine", juce::dontSendNotification);
        advancedPanel.addAndMakeVisible(processingLabel);
        processingLabel.setText("Audio Processing", juce::dontSendNotification);
        auto& processing = processingMenu.control;
        advancedPanel.addAndMakeVisible(processing);
        processing.setComponentID("pod-audio-processing");
        processing.setTitle("Audio Processing");
        processing.setTooltip("Inline runs on the host audio thread. Worker uses a separate thread. "
                              "Switch between takes. Audio pauses briefly and effect tails restart.");
#ifdef __APPLE__
        processing.addItem("Inline (Experimental)", 1);
#else
        processing.addItem("Inline (Recommended)", 1);
#endif
        processing.addItem("Worker (Compatibility)", 2);
        processing.onChange = [this] {
            if (const auto id = processingMenu.control.getSelectedId()) {
                processingMenu.handledItem = id;
                processor.setAudioProcessing(id == 1 ? AudioProcessing::Inline : AudioProcessing::Worker);
                timerCallback();
            }
        };
        advancedPanel.addAndMakeVisible(dspBuffer);
        dspBuffer.setComponentID("pod-dsp-buffer");
        dspBuffer.setTitle("DSP Buffer");
        dspBuffer.setTooltip("Trade one additional host audio block of latency for more DSP scheduling time");
        dspBuffer.onClick = [this] {
            processor.setBufferedAudio(!processor.bufferedAudio());
            refreshAdvanced();
        };

        constexpr std::array startupIds{"pod-cabinet-tuning", "pod-service-tests", "pod-factory-reset"};
        for (unsigned i = 0; i < startupButtons.size(); ++i) {
            advancedPanel.addAndMakeVisible(startupButtons[i]);
            startupButtons[i].setComponentID(startupIds[i]);
        }
        startupButtons[0].onClick = [this] { startWithButtons(HeadlessArm::saveButtonMask); };
        startupButtons[1].onClick = [this] { startWithButtons(tapMask); };
        startupButtons[2].onClick = [this] {
            juce::AlertWindow::showAsync(juce::MessageBoxOptions{}
                .withIconType(juce::MessageBoxIconType::WarningIcon)
                .withTitle("Factory reset " + processor.getName() + "?")
                .withMessage("This erases the user presets, model defaults and global settings in this instance.")
                .withButton("Reset")
                .withButton("Cancel")
                .withAssociatedComponent(this), [safe = juce::Component::SafePointer<PanelEditor>(this)](int result) {
                    if (safe && result == 1)
                        safe->startWithButtons(HeadlessArm::startupArrowMask);
                });
        };
    }

    void layoutAdvanced(juce::Rectangle<int> bounds) {
        advancedPanel.setBounds(bounds);
        auto row = advancedPanel.getLocalBounds().withTrimmedTop(8);
        auto startup = row.removeFromBottom(39).reduced(3, 5);
        const int width = startup.getWidth() / 4;
        for (auto& button : startupButtons)
            button.setBounds(startup.removeFromLeft(width).reduced(3, 0));
        dspBuffer.setBounds(startup.reduced(3, 0));
        auto audio = row.removeFromBottom(39).reduced(6, 5);
        auto engine = audio.removeFromLeft(audio.getWidth() / 2);
        engineLabel.setBounds(engine.removeFromLeft(100));
        engineMenu.control.setBounds(engine.withTrimmedRight(16));
        processingLabel.setBounds(audio.removeFromLeft(145));
        processingMenu.control.setBounds(audio);
        const auto column = row.getWidth() / 4;
        auto reverb = row.removeFromLeft(column).reduced(6, 0);
        reverbTypeLabel.setBounds(reverb.removeFromTop(22));
        reverbType.setBounds(reverb.removeFromTop(30));
        for (unsigned i = 0; i < advancedValues.size(); ++i) {
            auto cell = row.removeFromLeft(column).reduced(6, 0);
            advancedLabels[i].setBounds(cell.removeFromTop(22));
            advancedValues[i].setBounds(cell.removeFromTop(30));
        }
    }

    void refreshAdvanced() {
        const auto buffered = processor.bufferedAudio();
        dspBuffer.setButtonText(buffered ? "DSP Buffer: 1 block" : "DSP Buffer: 0 blocks");
        dspBuffer.setToggleState(buffered, juce::dontSendNotification);
        const auto available = view && view->state.advancedAvailable;
        engineMenu.control.setEnabled(!view || available);
        if (engineMenu.canRefresh())
            engineMenu.showItem(processor.dspEngine() == DspEngine::Original ? 1 : 2);
        processingMenu.control.setEnabled(!view || available);
        if (processingMenu.canRefresh())
            processingMenu.showItem(processor.audioProcessing() == AudioProcessing::Inline ? 1 : 2);
        reverbType.setEnabled(available);
        if (!reverbType.isPopupActive())
            reverbType.setSelectedId(view ? 1 + view->state.roomReverb : 0, juce::dontSendNotification);
        for (auto& slider : advancedValues)
            slider.setEnabled(available);
        if (!view)
            return;
        const auto& state = view->state;
        const std::array values{state.gateThreshold, state.gateDecay, state.airRoom};
        for (unsigned i = 0; i < values.size(); ++i) {
            auto& slider = advancedValues[i];
            const auto* editor = dynamic_cast<juce::TextEditor*>(getCurrentlyFocusedComponent());
            if (!slider.isMouseButtonDown(true) && !(editor && slider.isParentOf(editor)))
                slider.setValue(10.0 * std::min(int(values[i]), 254) / 254.0, juce::dontSendNotification);
        }
    }

    void chooseFirmware(const juce::File& activeFile) {
        chooser = std::make_unique<juce::FileChooser>("Locate Moto POD 2.54 firmware", activeFile, "*.mpf");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe = juce::Component::SafePointer<PanelEditor>(this)](const auto& selection) {
                if (safe && selection.getResult() != juce::File{}) {
                    safe->processor.loadFirmware(selection.getResult());
                    safe->timerCallback();
                }
            });
    }

    void openFirmwareMenu() {
        const auto info = processor.firmwareStatus();
        if (info.activeFile == juce::File{}) {
            chooseFirmware({});
            return;
        }
        juce::PopupMenu menu;
        menu.addItem(1, "Choose another file...");
        menu.addItem(2, "Show in folder", info.activeFile.existsAsFile());
        menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(locate),
            [safe = juce::Component::SafePointer<PanelEditor>(this), file = info.activeFile](int choice) {
                if (!safe)
                    return;
                if (choice == 1)
                    safe->chooseFirmware(file);
                else if (choice == 2)
                    file.revealToUser();
            });
    }

    void configurePot(Pot& pot, unsigned index) {
        addAndMakeVisible(pot.label);
        pot.label.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(pot.active);
        pot.active.setJustificationType(juce::Justification::centred);
        pot.active.setColour(juce::Label::textColourId, juce::Colour(dim));
        addAndMakeVisible(pot.slider);
        pot.slider.setComponentID(juce::String("pod-pot-") + juce::String(index));
        pot.slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        pot.slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 60, 25);
        pot.slider.setRange(0, 10, 10.0 / 255);
        pot.slider.setNumDecimalPlacesToDisplay(2);
        pot.slider.onDragStart = [&pot] { pot.dragging = true; };
        pot.slider.onDragEnd = [&pot] { pot.dragging = false; };
        pot.slider.onValueChange = [this, &pot, index] {
            const auto kind = pot.slider.wheeling ? ControlEventKind::PanelWheel : ControlEventKind::PanelAdc;
            if (processor.postPanel(kind, index, pot.slider.sample()) && pot.slider.wheeling)
                pot.slider.target.start();
        };
    }

    void configureGain(juce::Slider& slider, juce::Label& label, const char* name) {
        addAndMakeVisible(label);
        label.setText(name, juce::dontSendNotification);
        addAndMakeVisible(slider);
        slider.setSliderStyle(juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 72, 26);
        slider.setTitle(name);
    }

    static void layoutGain(juce::Rectangle<int> row, juce::Slider& slider, juce::Label& label) {
        label.setBounds(row.removeFromLeft(108));
        slider.setBounds(row.reduced(6, 5));
    }

    static void layoutSelector(Selector& selector, juce::Rectangle<int> bounds) {
        bounds = bounds.reduced(6, 2);
        selector.label.setBounds(bounds.removeFromTop(20));
        selector.control.setBounds(bounds.removeFromTop(30));
        selector.active.setBounds(bounds.removeFromTop(22));
    }

    void sendButtons() {
        if (!processor.poweredOn()) {
            sentButtons = 0;
            return;
        }
        const auto pressed = mouseButtons | keyButtons;
        // Releases precede new presses. A failed enqueue is retried by the timer.
        for (bool down : {false, true}) {
            for (const auto& button : buttons) {
                const auto mask = 1u << button.bit;
                if (((pressed ^ sentButtons) & mask) && bool(pressed & mask) == down &&
                    processor.postPanel(ControlEventKind::PanelDigitalBit, button.bit, down))
                    sentButtons ^= mask;
            }
        }
    }

    void startWithButtons(unsigned mask) {
        if (processor.setPower(false, 0)) {
            sentButtons = 0;
            if (processor.setPower(true, mask))
                sentButtons = mask;
        }
        timerCallback();
    }

    bool keyPressed(const juce::KeyPress& key, juce::Component*) override {
        if (!power.isEnabled() || key.getModifiers().isCommandDown() || key.getModifiers().isAltDown())
            return false;
        const auto code = juce::CharacterFunctions::toUpperCase(
            key.getTextCharacter() ? key.getTextCharacter() : static_cast<juce::juce_wchar>(key.getKeyCode()));
        for (const auto& button : buttons) {
            if (code != static_cast<juce::juce_wchar>(button.key))
                continue;
            keyButtons |= 1u << button.bit;
            sendButtons();
            timerCallback();
            return true;
        }
        return false;
    }

    bool keyStateChanged(bool, juce::Component*) override {
        const auto before = keyButtons;
        for (const auto& button : buttons)
            if (!juce::KeyPress::isKeyCurrentlyDown(button.key))
                keyButtons &= ~(1u << button.bit);
        sendButtons();
        return before != keyButtons;
    }

    void focusOfChildComponentChanged(FocusChangeType) override {
        if (!hasKeyboardFocus(true)) {
            keyButtons = 0;
            sendButtons();
        }
    }

    void selectModel(unsigned selector) {
        auto& menu = selectors[selector];
        const auto item = menu.control.getSelectedId();
        if (item == menu.handledItem)
            return;
        menu.handledItem = item;
        if (!view || item <= 0)
            return;
        const auto model = static_cast<unsigned>(item - 1);
        const auto& layout = view->layout;
        if (selector == ampSelector) {
            const bool upper = model >= 16;
            const auto detent = upper ? std::ranges::find(layout.upperAmps, model) - layout.upperAmps.begin() : model;
            if (detent < 16)
                processor.postPanel(ControlEventKind::PanelMenuDetent, ampSelector + 2 * upper, layout.rawSelector[ampSelector][detent]);
        } else if (selector == cabinetSelector || model >= 16) {
            const auto cabinet = model % 16;
            const auto detent = (cabinet + 1) % 16;
            processor.postPanel(ControlEventKind::PanelMenuDetent, cabinetSelector, layout.rawSelector[effectsSelector][detent]);
        } else {
            const auto detent = std::ranges::find(layout.effects, model) - layout.effects.begin();
            if (detent < 16)
                processor.postPanel(ControlEventKind::PanelMenuDetent, effectsSelector, layout.rawSelector[effectsSelector][detent]);
        }
    }

    void refreshSelectors(bool tap, bool visualMode) {
        auto& effects = selectors[effectsSelector];
        if (view && effectsMenuTap != tap && effects.canRefresh()) {
            effects.control.clear(juce::dontSendNotification);
            effects.handledItem = 0;
            effects.control.target = {};
            for (unsigned detent = 0; detent < 16; ++detent) {
                const auto model = tap ? (detent + 15) % 16 : view->layout.effects[detent];
                effects.control.addItem(tap ? cabinetNames[model] : effectNames[model], model + (tap ? 17 : 1));
            }
            effectsMenuTap = tap;
        }
        constexpr std::array names{"Effects", "Amp Models", "Cabinet"};
        for (unsigned i = 0; i < selectors.size(); ++i) {
            auto& selector = selectors[i];
            const bool tapEffects = i == effectsSelector && effectsMenuTap.value_or(tap);
            const auto* name = tapEffects ? "Cabinet (Tap)" : i == ampSelector && tap ? "Amp Models (Tap)" : names[i];
            selector.label.setText(name, juce::dontSendNotification);
            selector.control.setTitle(name);
            selector.control.setEnabled(bool(view));
            if (!view) {
                selector.showItem(0);
                selector.active.setText({}, juce::dontSendNotification);
                continue;
            }
            const auto& state = view->state;
            const auto& layout = view->layout;
            auto update = [&selector, visualMode](const auto& modelNames, unsigned active, unsigned shown, int firstItem) {
                const int item = shown < modelNames.size() ? firstItem + shown : 0;
                if (selector.canRefresh() && !selector.control.target.waiting(item == selector.handledItem))
                    selector.showItem(item);
                selector.active.setText(!visualMode && active < modelNames.size() ? "Active " + juce::String(modelNames[active]) : juce::String{},
                                        juce::dontSendNotification);
            };
            if (i == ampSelector) {
                const auto detent = state.detents[ampSelector];
                const auto shown = visualMode ? state.amp : tap ? layout.upperAmps[detent] : detent;
                update(ampNames, state.amp, shown, 1);
            } else if (tapEffects || i == cabinetSelector) {
                const auto shown = visualMode || i == cabinetSelector ? state.cabinet : (state.detents[effectsSelector] + 15) % 16;
                update(cabinetNames, state.cabinet, shown, tapEffects ? 17 : 1);
            } else {
                const auto shown = visualMode ? state.effect : layout.effects[state.detents[effectsSelector]];
                update(effectNames, state.effect, shown, 1);
            }
        }
    }

    void refreshFirmware() {
        const auto info = processor.firmwareStatus();
        const auto hasFirmware = info.activeFile != juce::File{};
        power.setEnabled(hasFirmware);
        for (auto& button : startupButtons)
            button.setEnabled(hasFirmware);
        power.setButtonText(hasFirmware && processor.poweredOn() ? "Power On" : "Power Off");
        power.setToggleState(hasFirmware && processor.poweredOn(), juce::dontSendNotification);
        locate.setButtonText(hasFirmware ? juce::String::fromUTF8("Firmware OK · 2.54") :
                             info.rejected ? juce::String::fromUTF8("Firmware error · Retry...") : "Locate firmware...");
        firmwareError.setText(info.error, juce::dontSendNotification);
        locate.setTooltip(info.error.isEmpty() ? (hasFirmware ? info.activeFile.getFullPathName() : "Choose Moto POD 2.54 firmware") : info.error);
    }

    void refreshSelectorDials(bool tap, bool visualMode) {
        if (!look.isHardware())
            return;
        for (unsigned i = 0; i < selectorDials.size(); ++i) {
            auto& dial = selectorDials[i];
            dial.setEnabled(bool(view));
            dial.setTitle(selectors[i].control.getTitle());
            if (!view) {
                for (auto& label : selectorLegends[i])
                    label.setText({}, juce::dontSendNotification);
                continue;
            }
            const auto& state = view->state;
            const auto& layout = view->layout;
            const auto amp = i == ampSelector;
            const auto active = amp ? state.amp : tap ? state.cabinet : state.effect;
            for (unsigned position = 0; position < selectorDetents; ++position) {
                const auto model = amp ? (tap ? layout.upperAmps[position] : position)
                                       : tap ? (position + selectorDetents - 1) % selectorDetents : layout.effects[position];
                const auto* name = amp ? ampNames[model] : tap ? cabinetNames[model] : effectNames[model];
                auto& label = selectorLegends[i][position];
                label.setText(name, juce::dontSendNotification);
                label.setColour(juce::Label::textColourId, juce::Colour(model == active ? cream : dim));
            }
            if (dial.isMouseButtonDown())
                continue;
            auto detent = static_cast<int>(state.detents[i]);
            if (visualMode) {
                if (i == ampSelector) {
                    const auto upper = std::ranges::find(layout.upperAmps, state.amp) - layout.upperAmps.begin();
                    detent = state.amp < 16 ? state.amp : upper < 16 ? static_cast<int>(upper) : detent;
                } else if (tap) {
                    detent = (state.cabinet + 1) % 16;
                } else {
                    const auto effect = std::ranges::find(layout.effects, state.effect) - layout.effects.begin();
                    if (effect < 16)
                        detent = static_cast<int>(effect);
                }
            }
            if (!dial.target.waiting(dial.getValue() == detent))
                dial.setValue(detent, juce::dontSendNotification);
        }
    }

    void timerCallback() override {
        const auto oldView = bool(view);
        view = processor.panelView();
        const auto enabled = bool(view);
        const auto isVisual = processor.visualPanel();
        if (enabled != oldView)
            effectsMenuTap.reset();
        const auto program = processor.getCurrentProgram();
        if (!enabled || program != lastProgram) {
            for (auto& pot : pots)
                pot.slider.target = {};
            for (auto& selector : selectors)
                selector.control.target = {};
            for (auto& dial : selectorDials)
                dial.target = {};
            lastProgram = program;
        }
        const auto tap = (view && view->state.tap) || ((mouseButtons | keyButtons) & tapMask);
        sendButtons();
        refreshFirmware();
        visual.setButtonText(isVisual ? "Visual" : "Real");
        visual.setTooltip("Show physical positions or active settings");
        const auto lights = enabled ? view->state.indicators : 0;
        display.setState(enabled ? view->state.glyphs : std::array<std::uint8_t, 3>{}, lights);
        indicators.setLights({
            enabled && (view->clipPulse || (lights & (1u << 0))),
            enabled && (view->midiPulse || (lights & (1u << 4))),
            bool(lights & (1u << 1))
        });
        for (unsigned i = 0; i < pots.size(); ++i) {
            auto& pot = pots[i];
            const auto* name = tap ? tapNames[i] : potNames[i];
            pot.slider.setEnabled(enabled);
            pot.label.setText(name, juce::dontSendNotification);
            pot.slider.setTitle(name);
            if (!enabled) {
                pot.active.setText({}, juce::dontSendNotification);
                continue;
            }
            const auto& state = view->state;
            const auto active = 10.0 * (tap ? state.tapTone[i] : state.tone[i]) / 255.0;
            const bool period = tap && i == 6;
            const bool toggle = tap && (i == 0 || i == 3 || i == 4);
            pot.slider.boost = isVisual && toggle;
            const auto* editor = dynamic_cast<juce::TextEditor*>(getCurrentlyFocusedComponent());
            if (!pot.dragging && !pot.slider.isMouseButtonDown(true) && !(editor && pot.slider.isParentOf(editor)) &&
                !pot.slider.target.waiting(state.adc[i] == pot.slider.sample()))
                pot.slider.setValue(isVisual && !period ? active : 10.0 * state.adc[i] / 1023, juce::dontSendNotification);
            const auto value = period ? juce::String(state.tempoMs) + " ms" : toggle ? (active > 0 ? "On" : "Off") : juce::String(active, 2);
            pot.active.setText(isVisual ? (period ? value : juce::String{}) : "Active " + value, juce::dontSendNotification);
        }
        refreshSelectors(tap, isVisual);
        refreshSelectorDials(tap, isVisual);
        refreshAdvanced();

        bool tapLit = lights & (1u << 7);
        if (tapLit && view->state.tapOnMs && view->state.tapOffMs) {
            const auto now = juce::Time::getMillisecondCounter();
            if (!tapBlinkStart || tapLedChangedAt != view->state.tapLedChangedAt) {
                tapBlinkStart = now;
                tapLedChangedAt = view->state.tapLedChangedAt;
            }
            const auto period = view->state.tapOnMs + view->state.tapOffMs;
            tapLit = (now - *tapBlinkStart) % period < view->state.tapOnMs;
        } else {
            tapBlinkStart.reset();
        }
        for (unsigned i = 0; i < buttons.size(); ++i) {
            buttonControls[i].setEnabled(enabled);
            const auto led = buttons[i].led;
            const auto lit = led == 7 ? tapLit : led >= 0 && (lights & (1u << led));
            buttonControls[i].setColour(juce::TextButton::buttonColourId, juce::Colour(lit ? 0xff83404a : dark));
        }
        air.setEnabled(enabled);
        stereo.setEnabled(enabled);
        air.setButtonText(enabled && view->state.adc[7] >= 512 ? "A.I.R. Direct" : "A.I.R. Amp");
        stereo.setButtonText(enabled && !(view->state.digital & 2) ? "Mono" : "Stereo");
    }

    PluginProcessor& processor;
    PanelLook look;
    juce::Label firmwareError, inputLabel, outputLabel;
    juce::TextButton locate{"Locate firmware..."}, visual, air, stereo, power, advanced{"Advanced"}, appearance;
    Display display;
    Indicators indicators;
    juce::Component advancedPanel;
    juce::Label reverbTypeLabel;
    juce::ComboBox reverbType;
    juce::TextButton dspBuffer;
    Menu<> engineMenu, processingMenu;
    juce::Label engineLabel, processingLabel;
    std::array<juce::Label, 3> advancedLabels;
    std::array<juce::Slider, 3> advancedValues;
    std::array<juce::TextButton, 3> startupButtons{
        juce::TextButton{"Cabinet Tuning"}, juce::TextButton{"Service Tests"}, juce::TextButton{"Factory Reset..."}
    };
    int lastProgram = -1;
    std::array<Pot, 7> pots;
    std::array<Selector, 3> selectors;
    std::array<SelectorDial, 2> selectorDials;
    std::array<std::array<juce::Label, selectorDetents>, 2> selectorLegends;
    std::array<juce::TextButton, 8> buttonControls;
    juce::Slider input, output;
    juce::SliderParameterAttachment inputAttachment, outputAttachment;
    std::unique_ptr<juce::FileChooser> chooser;
    std::optional<PluginProcessor::PanelView> view;
    std::optional<bool> effectsMenuTap;
    std::optional<std::uint32_t> tapBlinkStart;
    juce::Rectangle<int> hardwareTitle;
    std::uint64_t tapLedChangedAt = 0;
    unsigned mouseButtons = 0, keyButtons = 0, sentButtons = 0;
};

} // namespace

juce::AudioProcessorEditor* PluginProcessor::createEditor() { return new PanelEditor(*this); }

} // namespace pod
