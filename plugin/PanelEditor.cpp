#include "KBeanArtwork.h"
#include "PluginProcessor.h"
#include "SettingsPanel.h"

#include <algorithm>
#include <cmath>

namespace pod {
namespace {

constexpr auto cream = 0xfff8e9da;
constexpr auto dim = 0xffe6bbb1;
constexpr auto dark = 0xff191515;
constexpr auto accent = 0xffffad50;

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
constexpr int advancedHeight = 111;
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

// A secondary click belongs to the editor, never to the button underneath.
template<class Base>
class PrimaryClick : public Base {
public:
    using Base::Base;
    void mouseDown(const juce::MouseEvent& e) override {
        ignore = e.mods.isPopupMenu();
        if (!ignore)
            Base::mouseDown(e);
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (!ignore)
            Base::mouseDrag(e);
    }
    void mouseUp(const juce::MouseEvent& e) override {
        if (!ignore)
            Base::mouseUp(e);
        ignore = false;
    }
private:
    bool ignore = false;
};

using PanelButton = PrimaryClick<juce::TextButton>;

class FineSlider : public PrimaryClick<juce::Slider> {
public:
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override {
        const juce::ScopedValueSetter fine(fineWheel, event.mods.isShiftDown());
        const juce::ScopedValueSetter edit(wheeling, true);
        juce::Slider::mouseWheelMove(event, wheel);
    }

    double snapValue(double value, DragMode mode) override {
        if (wheeling && value != getValue()) {
            const auto& prefs = preferences->values;
            const auto requested = (fineWheel ? prefs.fine : prefs.wheel) / 100.0;
            const auto resolution = getInterval() > 0 ? getInterval() : (getMaximum() - getMinimum()) / 127;
            // Keep fractional pot positions over successive detents. Otherwise a 0.25
            // step rounded to six 8-bit positions would drift over a full sweep.
            const auto direction = value > getValue() ? 1 : -1;
            if (getValue() != lastSnapped || direction != lastDirection || requested != lastRequest)
                continuous = getValue();
            lastRequest = requested;
            lastDirection = direction;
            continuous = std::clamp(continuous + direction * std::max(requested, resolution), getMinimum(), getMaximum());
            lastSnapped = getNormalisableRange().snapToLegalValue(continuous);
            return lastSnapped;
        }
        lastDirection = 0;
        return juce::Slider::snapValue(value, mode);
    }

    bool wheeling = false;
private:
    juce::SharedResourcePointer<InterfacePreferences> preferences;
    bool fineWheel = false;
    int lastDirection = 0;
    double continuous = 0, lastSnapped = 0, lastRequest = 0;
};

class PanelKnob final : public FineSlider {
public:
    double snapValue(double value, DragMode mode) override {
        // A Visual boost reads back as either zero or ten. A fractional wheel
        // step would always snap back before reaching the midpoint.
        if (wheeling && boost && value != getValue())
            return value > getValue() ? getMaximum() : getMinimum();
        return FineSlider::snapValue(value, mode);
    }

    bool boost = false;
    unsigned sample() const { return static_cast<unsigned>(std::lround(102.3 * getValue())); }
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

class SelectorDial final : public PrimaryClick<juce::Slider> {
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

// The highlights stay fixed under the studio light. Only the marker moves.
juce::Image renderKnob(bool glossy) {
    juce::Image image(juce::Image::ARGB, 256, 256, true);
    juce::Graphics g(image);
    const auto ring = image.getBounds().toFloat().reduced(3);
    const auto centre = ring.getCentre();
    g.setColour(juce::Colours::black);
    g.fillEllipse(ring);
    g.setGradientFill({juce::Colour(0xff918885), ring.getTopLeft(), juce::Colour(0xff090707), ring.getBottomLeft(), false});
    g.fillEllipse(ring.reduced(5));
    if (!glossy) {
        for (int i = 0; i < 128; ++i) {
            const auto t = i * juce::MathConstants<float>::twoPi / 128;
            g.setColour(juce::Colour(0xc0100906));
            g.drawLine({centre.getPointOnCircumference(108, t), centre.getPointOnCircumference(120, t)}, 3);
            g.setColour(juce::Colour(0x62fff1db));
            g.drawLine({centre.getPointOnCircumference(109, t + 0.02f), centre.getPointOnCircumference(118, t + 0.02f)}, 1);
        }
    }
    const auto face = ring.reduced(glossy ? 10 : 16);
    g.setColour(juce::Colours::black);
    g.fillEllipse(face.expanded(3));
    if (glossy) {
        juce::ColourGradient glass(juce::Colour(0xffada9a6), 58, 24, juce::Colour(0xff171517), 197, 217, false);
        glass.addColour(0.18, juce::Colour(0xff373435));
        glass.addColour(0.44, juce::Colour(0xff171617));
        glass.addColour(0.45, juce::Colour(0xff050405));
        g.setGradientFill(glass);
        g.fillEllipse(face);
        g.setColour(juce::Colour(0xff595658));
        g.drawEllipse(face, 2);
    } else {
        g.setColour(juce::Colour(0xff151211));
        g.fillEllipse(face);
        for (int i = 0; i < 720; ++i) {
            const auto t = i * juce::MathConstants<float>::twoPi / 720;
            const auto light = std::pow(std::cos(t + 0.87f), 6);
            g.setColour(juce::Colour(0xffffebce).withAlpha(float(0.02 + light * 0.10)));
            g.drawLine({centre, centre.getPointOnCircumference(108, t)}, 1.4f);
        }
        g.setColour(juce::Colour(0x12ffede0));
        for (int i = 2; i < 108; i += 4)
            g.drawEllipse(face.reduced(i), 1);
    }
    return image;
}

class PanelLook final : public juce::LookAndFeel_V4 {
public:
    PanelLook() {
        setColour(juce::Label::textColourId, juce::Colour(cream));
        setColour(juce::Slider::textBoxTextColourId, juce::Colour(cream));
        setColour(juce::Slider::textBoxBackgroundColourId, juce::Colour(dark));
        setColour(juce::Slider::textBoxOutlineColourId, juce::Colour(0xff846d5c));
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

    juce::Slider::SliderLayout getSliderLayout(juce::Slider& slider) override {
        auto layout = LookAndFeel_V4::getSliderLayout(slider);
        if (hardware && slider.isRotary() && slider.getTextBoxPosition() == juce::Slider::TextBoxBelow) {
            layout.sliderBounds = slider.getLocalBounds();
            layout.textBoxBounds = layout.textBoxBounds.withHeight(18).withBottomY(slider.getHeight());
        }
        return layout;
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float position,
                          float start, float end, juce::Slider& slider) override {
        const auto bounds = juce::Rectangle<float>(x, y, width, height);
        const auto centre = bounds.getCentre();
        const auto radius = std::min(width, height) * 0.46f;
        if (radius < 6)
            return;
        const auto angle = start + position * (end - start);
        const auto r = radius * (hardware ? 0.87f : 0.94f);
        auto dial = juce::Rectangle<float>(r * 2, r * 2).withCentre(centre);
        for (int i = 1; i <= 5; ++i) {
            g.setColour(juce::Colour(0x37000000));
            g.fillEllipse(dial.expanded(i).translated(0, 3));
        }
        if (hardware) {
            g.setColour(juce::Colour(cream));
            const auto cyclic = !slider.getRotaryParameters().stopAtEnd;
            const auto steps = cyclic ? selectorDetents : 10u;
            for (unsigned step = 0; step < steps + (cyclic ? 0u : 1u); ++step) {
                const auto tick = start + (end - start) * step / steps;
                g.drawLine({centre.getPointOnCircumference(radius * 0.94f, tick),
                            centre.getPointOnCircumference(radius * 1.07f, tick)}, 1.3f);
            }
        } else {
            juce::Path arc;
            arc.addCentredArc(centre.x, centre.y, radius, radius, 0, start, end, true);
            g.setColour(juce::Colour(0xff200807));
            g.strokePath(arc, juce::PathStrokeType(3.5f));
            if (position > 0) {
                arc.clear();
                arc.addCentredArc(centre.x, centre.y, radius, radius, 0, start, angle, true);
                g.setColour(juce::Colour(0x55ff5511));
                g.strokePath(arc, juce::PathStrokeType(7));
                g.setColour(juce::Colour(0xffff852b));
                g.strokePath(arc, juce::PathStrokeType(3.5f));
                g.setColour(juce::Colour(0xffffefab));
                g.strokePath(arc, juce::PathStrokeType(1.7f));
            }
        }
        g.setOpacity(slider.isEnabled() ? 1.0f : 0.6f);
        g.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
        g.drawImage(hardware ? glossyKnob : metalKnob, dial);
        g.setColour(juce::Colour(cream));
        g.drawLine({centre.getPointOnCircumference(r * (hardware ? 0.38f : 0.23f), angle),
                    centre.getPointOnCircumference(r * 0.83f, angle)}, 2.6f);
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& button, bool highlighted, bool down) override {
        if (button.getComponentID() == "pod-settings") {
            const float y = button.getHeight() / 2.0f + (down ? 1.0f : 0.0f);
            g.setColour(juce::Colour(cream));
            g.drawEllipse(14, y - 5, 10, 10, 2.2f);
            g.fillEllipse(17.5f, y - 1.5f, 3, 3);
            for (int i = 0; i < 8; ++i) {
                const auto angle = i * juce::MathConstants<float>::pi / 4;
                const juce::Point<float> centre(19, y);
                g.drawLine({centre.getPointOnCircumference(5, angle), centre.getPointOnCircumference(8, angle)}, 2.6f);
            }
            g.setFont(juce::FontOptions(15.0f));
            g.drawFittedText(button.getButtonText(), button.getLocalBounds().withTrimmedLeft(32).withTrimmedRight(8),
                             juce::Justification::centred, 1);
            return;
        }
        if (!hardware || !button.getComponentID().startsWith("pod-button-"))
            return LookAndFeel_V4::drawButtonText(g, button, highlighted, down);
        g.setColour(juce::Colour(cream).withAlpha(button.isEnabled() ? 1.0f : 0.5f));
        g.setFont(juce::FontOptions(14.0f));
        const auto text = button.getButtonText();
        g.drawFittedText(text == "Noise Gate" ? "Noise\nGate" : text,
                         button.getLocalBounds().reduced(4, 2).translated(0, down ? 1 : 0),
                         juce::Justification::centred, 2, 0.65f);
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& colour,
                              bool highlighted, bool down) override {
        const auto area = button.getLocalBounds().toFloat().reduced(1);
        const auto cap = area.reduced(1.5f).translated(0, down ? 1.0f : -0.5f);
        const auto base = colour.brighter(highlighted ? 0.22f : 0.0f);
        g.setColour(juce::Colour(0xee050303));
        g.fillRoundedRectangle(area, 5);
        juce::ColourGradient finish(base.brighter(down ? 0.1f : 0.52f), cap.getTopLeft(),
                                    base.darker(0.5f), cap.getBottomLeft(), false);
        finish.addColour(0.12, base.brighter(down ? 0.05f : 0.16f));
        finish.addColour(0.65, base);
        g.setGradientFill(finish);
        g.fillRoundedRectangle(cap, 4);
        g.setColour(juce::Colour(button.hasKeyboardFocus(false) || button.getToggleState() ? accent : 0xff726864));
        g.drawRoundedRectangle(cap, 4, 0.75f);
    }

private:
    const juce::Image glossyKnob = renderKnob(true), metalKnob = renderKnob(false);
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
        const auto glass = digits.reduced(tunerLights ? 1.0f : 12.0f, 1);
        g.setGradientFill({juce::Colour(0xff060304), glass.getTopLeft(), juce::Colour(0xff210909), glass.getBottomLeft(), false});
        g.fillRoundedRectangle(glass, 9);
        g.setColour(juce::Colour(0xff664342));
        g.drawRoundedRectangle(glass, 9, 1);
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
                const auto lit = (glyphs[digit] & (1u << bit)) != 0;
                if (lit) {
                    g.setColour(juce::Colour(0x24ff3000));
                    g.fillRoundedRectangle(segments[bit].translated(3.0f + 34.0f * digit, 1).expanded(1.6f), 3);
                }
                g.setColour(juce::Colour(lit ? 0xffff4930 : 0xff351718));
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
            g.setGradientFill({juce::Colour(lights[i] ? 0xffffce64 : 0xff92302a), lamp.getCentre().translated(-1, -1),
                               juce::Colour(lights[i] ? 0xfff72e09 : 0xff1e0302), lamp.getBottomRight(), true});
            g.fillEllipse(lamp);
            g.setColour(juce::Colour(0xaaffded3));
            g.fillEllipse(lamp.getX() + 2, lamp.getY() + 2, 3, 1.7f);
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
        : AudioProcessorEditor(owner), processor(owner), settings(owner),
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
        addAndMakeVisible(settingsButton);
        settingsButton.setComponentID("pod-settings");
        settingsButton.onClick = [this] {
            tapLocked = false;
            keyButtons = 0;
            sendButtons();
            settings.show(processor.firmwareStatus().activeFile == juce::File{} ? SettingsPanel::Firmware : SettingsPanel::Audio);
            timerCallback();
        };
        addMouseListener(&popupListener, true);
        addAndMakeVisible(power);
        power.setComponentID("pod-power");
        power.setTooltip("Hold F for service tests, R for Cabinet Tuning, or Q + A for factory reset while powering on");
        power.onClick = [this] {
            tapLocked = false;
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
        input.setComponentID("pod-input-gain");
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
                    processor.postPanel(tapLocked ? ControlEventKind::PanelMenuDetent : ControlEventKind::PanelSelector,
                                        i + (tapLocked ? 2 : 0), view->layout.rawSelector[i][detent]);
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
        addChildComponent(settings);
        buttonControls.back().setTooltip("Hold TAP or F for secondary functions. Right-click TAP to lock. Right-click anywhere or press Escape to release.");
        setResizable(true, true);
        setSize(924, 418 + (look.isHardware() ? hardwareHeight : 0));
        resizePanel(getHeight());
        timerCallback();
        startTimerHz(30);
    }

    ~PanelEditor() override {
        stopTimer();
        removeMouseListener(&popupListener);
        mouseButtons = keyButtons = 0;
        sendButtons();
        setLookAndFeel(nullptr);
    }

    void mouseDown(const juce::MouseEvent&) override { grabKeyboardFocus(); }

    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff120e0e));
        if (look.isHardware()) {
            paintHardware(g);
            return;
        }
        const auto face = getLocalBounds().toFloat().reduced(2);
        g.setGradientFill({juce::Colour(0xff8a0d18), face.getTopLeft(), juce::Colour(0xff43050c), face.getBottomRight(), false});
        g.fillRoundedRectangle(face, 10);
        const auto footer = getHeight() - 70 - (advancedPanel.isVisible() ? advancedHeight : 0);
        juce::Random grain(2026);
        for (int y = 6; y < footer; ++y) {
            g.setColour(juce::Colours::white.withAlpha(grain.nextFloat() * 0.032f));
            g.drawHorizontalLine(y, 4, getWidth() - 4);
        }
        g.setColour(juce::Colour(dark));
        g.fillRect(3, footer, getWidth() - 6, getHeight() - footer - 9);
        g.setColour(juce::Colour(0xffc15e62));
        g.drawRoundedRectangle(face, 10, 1);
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
        settings.setBounds(getLocalBounds());
        auto audio = settings.content();
        auto left = audio.removeFromLeft(audio.getWidth() / 2).withTrimmedRight(10);
        auto right = audio.withTrimmedLeft(10);
        engineLabel.setBounds(left.removeFromTop(25));
        processingLabel.setBounds(right.removeFromTop(25));
        engineMenu.control.setBounds(left.removeFromTop(34));
        processingMenu.control.setBounds(right.removeFromTop(34));
        left.removeFromTop(17);
        right.removeFromTop(17);
        oversampling.setBounds(left.removeFromTop(36));
        dspBuffer.setBounds(right.removeFromTop(36));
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
    struct PopupListener : juce::MouseListener {
        explicit PopupListener(PanelEditor& parent) : editor(parent) {}
        void mouseDown(const juce::MouseEvent& e) override {
            if (!e.mods.isPopupMenu())
                return;
            auto& tap = editor.buttonControls.back();
            const auto* target = e.originalComponent;
            editor.tapLocked = !editor.tapLocked && !editor.settings.isVisible() && editor.view &&
                               editor.view->state.advancedAvailable && (target == &tap || tap.isParentOf(target));
            editor.timerCallback();
        }
        PanelEditor& editor;
    };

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
        if (hardware && enclosure.isNull())
            enclosure = juce::ImageCache::getFromMemory(KBeanArtwork::Enclosure_png, KBeanArtwork::Enclosure_pngSize);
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
        const auto area = getLocalBounds().toFloat().withTrimmedBottom(hardwareFooterHeight + 20.0f + extra);
        const auto scale = std::min(area.getWidth() / 1536, area.getHeight() / 880);
        const auto plate = area.withSizeKeepingCentre(1536 * scale, 880 * scale);
        return {plate.getX() + 120 * scale, plate.getY() + 10 * scale, 1272 * scale, 846 * scale};
    }

    void paintHardware(juce::Graphics& g) const {
        const auto face = hardwareFace();
        const auto scale = face.getWidth() / 1272;
        const auto surface = juce::Rectangle<float>(face.getX() - 120 * scale, face.getY() - 10 * scale,
                                                    1536 * scale, 1024 * scale);
        // Continue the dark walnut into the margins of unusually wide or tall windows.
        const auto plate = surface.getSmallestIntegerContainer();
        if (plate.getX() > 0) {
            g.drawImage(enclosure, 0, plate.getY(), plate.getX(), plate.getHeight(), 0, 0, 80, 1024);
            g.drawImage(enclosure, plate.getRight(), plate.getY(), getWidth() - plate.getRight(), plate.getHeight(),
                        1456, 0, 80, 1024);
        }
        if (plate.getY() > 0) {
            g.drawImage(enclosure, 0, 0, getWidth(), plate.getY(), 0, 905, 1536, 110);
            if (plate.getBottom() < appearance.getY())
                g.drawImage(enclosure, 0, plate.getBottom(), getWidth(), appearance.getY() - plate.getBottom(),
                            0, 905, 1536, 110);
        }
        g.drawImage(enclosure, surface);
        const auto footerY = appearance.getY() - 5.0f;
        const auto footer = getLocalBounds().toFloat().reduced(17, 15).withTop(footerY);
        g.setColour(juce::Colour(0xff151212));
        g.fillRoundedRectangle(footer, 7);
        g.setColour(juce::Colour(0xff615553));
        g.drawRoundedRectangle(footer, 7, 0.8f);

        const auto panel = display.getBounds().getUnion(indicators.getBounds()).getUnion(buttonControls.back().getBounds());
        const auto inset = panel.toFloat().expanded(12, 6);
        g.setColour(juce::Colour(0xff3d0005));
        g.fillRoundedRectangle(inset.expanded(4), 17);
        g.setGradientFill({juce::Colour(0xffff9a99), inset.getTopLeft(), juce::Colour(0xffff6966), inset.getBottomLeft(), false});
        g.drawRoundedRectangle(inset.expanded(4), 17, 1);
        g.setGradientFill({juce::Colour(0xff080708), inset.getTopLeft(), juce::Colour(0xff201c1c), inset.getBottomRight(), false});
        g.fillRoundedRectangle(inset, 13);
        g.setColour(juce::Colour(0xff716364));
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
        settingsButton.setBounds(controls.removeFromRight(190).reduced(4, 4));
        layoutGain(bounds.removeFromLeft(285), input, inputLabel);
        firmwareError.setBounds(bounds.reduced(4, 7));
    }

    void layoutCompact(juce::Rectangle<int> bounds) {
        auto header = bounds.removeFromTop(58);
        auto brand = header.removeFromLeft(178);
        appearance.setBounds(brand.removeFromBottom(22).removeFromLeft(106));
        auto firmwareArea = header.removeFromRight(164).withTrimmedTop(8);
        settingsButton.setBounds(firmwareArea.removeFromTop(37).reduced(0, 2));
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
            auto cell = region(arc[i].x - 0.077f, arc[i].y - 0.07f, 0.154f, 0.14f);
            pots[i].slider.setBounds(cell);
            pots[i].label.setBounds(cell.withY(cell.getBottom()).withHeight(18));
            pots[i].active.setBounds(cell.withY(cell.getBottom() + 17).withHeight(15));
        }
        auto outputArea = region(0.030f, 0.496f, 0.154f, 0.14f);
        outputLabel.setBounds(outputArea.withY(outputArea.getBottom()).withHeight(19));
        output.setBounds(outputArea);

        hardwareTitle = region(0.300f, 0.271f, 0.400f, 0.083f);
        auto controls = region(0.240f, 0.396f, 0.520f, 0.192f);
        auto screen = controls.removeFromLeft(controls.getWidth() * 39 / 100).reduced(0, 2);
        indicators.setBounds(screen.removeFromBottom(40));
        display.setBounds(screen);
        layoutButtons(controls);

        layoutHardwareSelector(ampSelector, region(0.242f, 0.701f, 0.09f, 0.142f), face.getWidth());
        layoutHardwareSelector(effectsSelector, region(0.665f, 0.701f, 0.09f, 0.142f), face.getWidth());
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
        selector.active.setBounds(centre.x - width, centre.y + 5 * line, width * 2, line + 2);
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
        settings.addAudio(dspEngine);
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
        settings.addAudio(engineLabel);
        engineLabel.setText("DSP Engine", juce::dontSendNotification);
        settings.addAudio(processingLabel);
        processingLabel.setText("Audio Processing", juce::dontSendNotification);
        auto& processing = processingMenu.control;
        settings.addAudio(processing);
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
        settings.addAudio(oversampling);
        oversampling.setComponentID("pod-oversampling");
        oversampling.setTitle("Oversampling");
        oversampling.setTooltip("DSP Reimplementation only. Reduces aliasing and adds 1.87 ms of latency. "
                                 "Switch between takes. Audio pauses briefly and effect tails restart.");
        oversampling.onClick = [this] {
            processor.setOversampling(!processor.oversampling());
            timerCallback();
        };
        settings.addAudio(dspBuffer);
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
        const int width = startup.getWidth() / 3;
        for (auto& button : startupButtons)
            button.setBounds(startup.removeFromLeft(width).reduced(3, 0));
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
        settings.refresh();
        const auto buffered = processor.bufferedAudio();
        dspBuffer.setButtonText(buffered ? "DSP Buffer: 1 block" : "DSP Buffer: 0 blocks");
        dspBuffer.setToggleState(buffered, juce::dontSendNotification);
        const auto available = view && view->state.advancedAvailable;
        const bool native = processor.dspEngine() == DspEngine::Reimplementation;
        const bool active = native && processor.oversampling();
        oversampling.setEnabled(native && (!view || available));
        oversampling.setButtonText(active ? "Oversampling: On" : "Oversampling: Off");
        oversampling.setToggleState(active, juce::dontSendNotification);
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
            const auto kind = tapLocked ? ControlEventKind::PanelTapPot : pot.slider.wheeling ? ControlEventKind::PanelWheel : ControlEventKind::PanelAdc;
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
        tapLocked = false;
        if (processor.setPower(false, 0)) {
            sentButtons = 0;
            if (processor.setPower(true, mask))
                sentButtons = mask;
        }
        timerCallback();
    }

    bool keyPressed(const juce::KeyPress& key, juce::Component*) override {
        if (key == juce::KeyPress::escapeKey && (settings.isVisible() || tapLocked)) {
            tapLocked = false;
            if (settings.isVisible())
                settings.hide();
            timerCallback();
            return true;
        }
        if (settings.isVisible() || !power.isEnabled() || key.getModifiers().isCommandDown() || key.getModifiers().isAltDown())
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
                selector.active.setText(!visualMode && active < modelNames.size() ? juce::String(modelNames[active]) : juce::String{},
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
        settingsButton.setButtonText(hasFirmware ? "Settings" : "Load firmware...");
        settingsButton.setTooltip("Audio, interface, firmware and project information");
        firmwareError.setText(info.error, juce::dontSendNotification);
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
        // A completed drag leaves keyboard focus on the knob. Only an open text editor keeps the value visible away from it.
        const auto updateReadout = [this](juce::Slider& knob) {
            for (auto* child : knob.getChildren())
                if (auto* label = dynamic_cast<juce::Label*>(child))
                    label->setVisible(!look.isHardware() || knob.isMouseOverOrDragging(true) ||
                                      label->isBeingEdited());
        };
        updateReadout(output);
        for (auto& pot : pots)
            updateReadout(pot.slider);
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
        if (!view || !view->state.advancedAvailable)
            tapLocked = false;
        const auto tap = tapLocked || (view && view->state.tap) || ((mouseButtons | keyButtons) & tapMask);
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
            pot.active.setText(isVisual ? (period ? value : juce::String{}) : value, juce::dontSendNotification);
        }
        refreshSelectors(tap, isVisual);
        refreshSelectorDials(tap, isVisual);
        refreshAdvanced();

        auto& tapButton = buttonControls.back();
        tapButton.setButtonText(tapLocked ? "Tap Lock" : "Tap");
        tapButton.setToggleState(tapLocked, juce::dontSendNotification);
        const auto& prefs = settings.preferences();
        const bool blink = look.isHardware() ? prefs.blinkHardware : prefs.blinkCompact;
        bool tapLit = blink && (lights & (1u << 7));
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
            const auto lit = led == 7 ? (tap || tapLit) : led >= 0 && (lights & (1u << led));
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
    SettingsPanel settings;
    PopupListener popupListener{*this};
    bool tapLocked = false;
    PanelButton settingsButton, visual, air, stereo, power, advanced{"Advanced"}, appearance;
    Display display;
    Indicators indicators;
    juce::Component advancedPanel;
    juce::Label reverbTypeLabel;
    juce::ComboBox reverbType;
    juce::TextButton dspBuffer, oversampling;
    Menu<> engineMenu, processingMenu;
    juce::Label engineLabel, processingLabel;
    std::array<juce::Label, 3> advancedLabels;
    std::array<FineSlider, 3> advancedValues;
    std::array<PanelButton, 3> startupButtons{
        PanelButton{"Cabinet Tuning"}, PanelButton{"Service Tests"}, PanelButton{"Factory Reset..."}
    };
    int lastProgram = -1;
    std::array<Pot, 7> pots;
    std::array<Selector, 3> selectors;
    std::array<SelectorDial, 2> selectorDials;
    std::array<std::array<juce::Label, selectorDetents>, 2> selectorLegends;
    std::array<PanelButton, 8> buttonControls;
    FineSlider input, output;
    juce::SliderParameterAttachment inputAttachment, outputAttachment;
    std::optional<PluginProcessor::PanelView> view;
    std::optional<bool> effectsMenuTap;
    std::optional<std::uint32_t> tapBlinkStart;
    juce::Image enclosure;
    juce::Rectangle<int> hardwareTitle;
    std::uint64_t tapLedChangedAt = 0;
    unsigned mouseButtons = 0, keyButtons = 0, sentButtons = 0;
};

} // namespace

juce::AudioProcessorEditor* PluginProcessor::createEditor() { return new PanelEditor(*this); }

} // namespace pod
