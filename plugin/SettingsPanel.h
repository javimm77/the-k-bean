#pragma once

#include "PluginProcessor.h"

namespace pod {

// Shared by editors on the message thread. Re-read the settings file when
// opening the sheet so another host's changes are picked up as well.
struct InterfacePreferences {
    PluginProcessor::InterfaceSettings values = PluginProcessor::interfaceSettings();
};

class SettingsPanel final : public juce::Component {
public:
    using Preferences = PluginProcessor::InterfaceSettings;
    enum Page { Audio, Interface, Firmware, About };

    explicit SettingsPanel(PluginProcessor& owner) : processor(owner) {
        setComponentID("pod-settings-panel");
        setFocusContainerType(FocusContainerType::keyboardFocusContainer);
        setWantsKeyboardFocus(true);
        addAndMakeVisible(close);
        close.setComponentID("pod-settings-close");
        close.onClick = [this] { hide(); };
        constexpr std::array names{"Audio", "Interface", "Firmware", "About"};
        for (int i = 0; i < 4; ++i) {
            addAndMakeVisible(tabs[i]);
            tabs[i].setButtonText(names[i]);
            tabs[i].setComponentID("pod-tab-" + juce::String(names[i]));
            tabs[i].onClick = [this, i] { select(Page(i)); };
        }
        add(Audio, latency, "pod-latency");
        add(Audio, audioNote);
        add(Interface, compact, "pod-blink-compact");
        add(Interface, hardware, "pod-blink-hardware");
        add(Interface, normalLabel);
        add(Interface, fineLabel);
        add(Interface, defaults, "pod-reset-preferences");
        add(Interface, preferenceNote);
        preferenceNote.setMinimumHorizontalScale(1.0f);
        normalLabel.setText("Mouse wheel step", juce::dontSendNotification);
        fineLabel.setText("Shift + wheel step", juce::dontSendNotification);
        auto configureStep = [this](juce::Slider& slider, const char* id, const char* title) {
            add(Interface, slider, id);
            slider.setTitle(title);
            slider.setSliderStyle(juce::Slider::IncDecButtons);
            slider.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 76, 30);
            slider.setRange(0.01, 10.0, 0.01);
            slider.setNumDecimalPlacesToDisplay(2);
            slider.valueFromTextFunction = [&slider](const juce::String& text) {
                auto value = text.trim().replaceCharacter(',', '.');
                return value.containsOnly("0123456789.") && value.containsAnyOf("0123456789") &&
                       value.indexOfChar('.') == value.lastIndexOfChar('.') ? value.getDoubleValue() : slider.getValue();
            };
            slider.onValueChange = [this] { save(); };
        };
        configureStep(normal, "pod-wheel-step", "Mouse wheel step");
        configureStep(fine, "pod-fine-step", "Shift + wheel step");
        compact.onClick = hardware.onClick = [this] { save(); };
        defaults.onClick = [this] { showPreferences({}); save(); };
        add(Firmware, firmwareStatus, "pod-firmware-status");
        add(Firmware, path, "pod-firmware-path");
        add(Firmware, error);
        add(Firmware, locate, "pod-firmware");
        add(Firmware, reveal, "pod-firmware-reveal");
        reveal.setEnabled(false);
        locate.onClick = [this] {
            const auto file = processor.firmwareStatus().activeFile;
            chooser = std::make_unique<juce::FileChooser>("Locate Moto POD 2.54 firmware", file, "*.mpf");
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [safe = juce::Component::SafePointer<SettingsPanel>(this)](const auto& selection) {
                    if (safe && selection.getResult() != juce::File{}) {
                        safe->processor.loadFirmware(selection.getResult());
                        safe->refresh();
                    }
                });
        };
        reveal.onClick = [this] {
            auto file = processor.firmwareStatus().activeFile;
            if (file.existsAsFile())
                file.revealToUser();
            else
                reveal.setEnabled(false);
        };
        add(About, repository, "pod-github");
        repository.onClick = [] { juce::URL("https://github.com/javimm77/the-k-bean").launchInDefaultBrowser(); };
        for (auto* label : {&audioNote, &preferenceNote, &path, &error})
            label->setFont(juce::FontOptions(14.0f));
        for (auto* label : {&latency, &firmwareStatus})
            label->setColour(juce::Label::textColourId, juce::Colour(0xffffad50));
        error.setColour(juce::Label::textColourId, juce::Colour(0xffffafa5));
        showPreferences(shared->values);
    }

    const Preferences& preferences() const { return shared->values; }
    void addAudio(juce::Component& control) { add(Audio, control); }
    void show(Page first) {
        shared->values = PluginProcessor::interfaceSettings();
        showPreferences(shared->values);
        select(first);
        setVisible(true);
        toFront(true);
        refresh();
    }
    void hide() {
        setVisible(false);
        if (auto* parent = getParentComponent(); parent && parent->isShowing())
            parent->grabKeyboardFocus();
    }
    void refresh() {
        if (!isVisible())
            return;
        if (shown != shared->values)
            showPreferences(shared->values);
        if (page != Audio && page != Firmware)
            return;
        const auto info = processor.firmwareStatus();
        const bool active = info.activeFile != juce::File{};
        const auto samples = processor.getLatencySamples();
        const auto rate = processor.preparedRate();
        latency.setText(rate > 0 ? "Reported latency    " + juce::String(samples) + " samples   /   " +
                        juce::String(1000.0 * samples / rate, 2) + " ms at " + juce::String(rate, 0) + " Hz"
                        : "Reported latency available when audio starts", juce::dontSendNotification);
        audioNote.setText(info.error.isEmpty() ? "Saved with this project. Switching engines or processing restarts effect tails."
                                               : info.error, juce::dontSendNotification);
        firmwareStatus.setText(active ? "Moto POD 2.54   /   Validated" : "Moto POD 2.54   /   Required", juce::dontSendNotification);
        path.setText(active ? info.activeFile.getFullPathName() : "Select your own Moto POD 2.54 MPF to enable audio.",
                     juce::dontSendNotification);
        path.setTooltip(path.getText());
        error.setText(info.error, juce::dontSendNotification);
        locate.setButtonText(active ? "Change firmware..." : "Locate firmware...");
        if (info.activeFile != lastFile) {
            lastFile = info.activeFile;
            reveal.setEnabled(active);
        }
    }

    juce::Rectangle<int> content() const { return card().reduced(26, 0).withTrimmedTop(112); }
    void resized() override {
        auto area = card().reduced(26, 14);
        close.setBounds(area.removeFromTop(34).removeFromRight(76));
        area.removeFromTop(13);
        auto strip = area.removeFromTop(33);
        const int width = strip.getWidth() / 4;
        for (auto& tab : tabs)
            tab.setBounds(strip.removeFromLeft(width).reduced(2, 0));
        auto body = content();
        latency.setBounds(body.withTrimmedTop(136).removeFromTop(32));
        audioNote.setBounds(body.withTrimmedTop(169).removeFromTop(40));
        compact.setBounds(body.withWidth(306).withHeight(32));
        hardware.setBounds(body.withTrimmedLeft(314).withHeight(32));
        normalLabel.setBounds(body.translated(0, 51).withSize(148, 32));
        normal.setBounds(body.translated(149, 51).withSize(146, 32));
        fineLabel.setBounds(body.translated(314, 51).withSize(148, 32));
        fine.setBounds(body.translated(463, 51).withSize(146, 32));
        preferenceNote.setBounds(body.translated(0, 97).withHeight(48));
        defaults.setBounds(body.translated(0, 161).withSize(222, 34));
        firmwareStatus.setBounds(body.withHeight(32));
        path.setBounds(body.translated(0, 34).withHeight(54));
        error.setBounds(body.translated(0, 90).withHeight(56));
        locate.setBounds(body.translated(0, 161).withSize(200, 34));
        reveal.setBounds(body.translated(213, 161).withSize(170, 34));
        repository.setBounds(body.translated(0, 161).withSize(212, 34));
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xac080404));
        const auto box = card().toFloat();
        g.setGradientFill({juce::Colour(0xff3d2021), box.getTopLeft(), juce::Colour(0xff181415), box.getBottomLeft(), false});
        g.fillRoundedRectangle(box, 12);
        g.setColour(juce::Colour(0xff995853));
        g.drawRoundedRectangle(box, 12, 1);
        g.setColour(juce::Colour(0xfff8e9da));
        g.setFont(juce::FontOptions(23.0f, juce::Font::bold));
        g.drawText("Settings", card().translated(28, 12).withSize(250, 36), juce::Justification::centredLeft);
        if (page == About) {
            auto text = content().reduced(4, 0);
            g.drawText("The K-Bean   " JucePlugin_VersionString, text.removeFromTop(36), juce::Justification::centredLeft);
            g.setFont(juce::FontOptions(15.0f));
            for (const auto* line : {"Javier Marcelo Mora and contributors   /   GNU AGPL v3 only",
                                     "macOS port by John Chiodi (JT)   /   CPU improvements by Patrick Demichiel",
                                     "Built with JUCE, DSP56300 and AsmJit.",
                                     "Independent project. Line 6 and POD are trademarks of their respective owners."})
                g.drawFittedText(line, text.removeFromTop(27), juce::Justification::centredLeft, 1);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (!card().contains(e.getPosition()) && !e.mods.isPopupMenu())
            hide();
    }

private:
    juce::Rectangle<int> card() const { return getLocalBounds().withSizeKeepingCentre(668, 334); }
    void add(Page group, juce::Component& child, const char* id = nullptr) {
        if (id)
            child.setComponentID(id);
        pages[group].push_back(&child);
        addChildComponent(child);
        child.setVisible(page == group);
    }
    void select(Page next) {
        page = next;
        refresh();
        for (unsigned i = 0; i < tabs.size(); ++i) {
            tabs[i].setToggleState(i == page, juce::dontSendNotification);
            for (auto* child : pages[i])
                child->setVisible(i == page);
        }
        repaint();
    }
    void showPreferences(const Preferences& values) {
        shown = values;
        compact.setToggleState(values.blinkCompact, juce::dontSendNotification);
        hardware.setToggleState(values.blinkHardware, juce::dontSendNotification);
        normal.setValue(values.wheel / 100.0, juce::dontSendNotification);
        fine.setValue(values.fine / 100.0, juce::dontSendNotification);
        preferenceNote.setText("These settings apply to all instances.\nWheel steps use the displayed units. Model selectors keep their usual steps.", juce::dontSendNotification);
    }
    void save() {
        shown = shared->values = Preferences{compact.getToggleState(), hardware.getToggleState(),
                          juce::roundToInt(normal.getValue() * 100), juce::roundToInt(fine.getValue() * 100)};
        if (!PluginProcessor::saveInterfaceSettings(shared->values))
            preferenceNote.setText("Could not save interface preferences.", juce::dontSendNotification);
    }

    PluginProcessor& processor;
    juce::SharedResourcePointer<InterfacePreferences> shared;
    Preferences shown;
    juce::File lastFile;
    Page page = Audio;
    std::array<std::vector<juce::Component*>, 4> pages;
    std::array<juce::TextButton, 4> tabs;
    juce::TextButton close{"Close"}, defaults{"Restore interface defaults"}, locate, reveal{"Show in folder"}, repository{"View project on GitHub"};
    juce::ToggleButton compact{"Blink TAP in Compact"}, hardware{"Blink TAP in Hardware"};
    juce::Label normalLabel, fineLabel, preferenceNote, latency, audioNote, firmwareStatus, error, path;
    juce::Slider normal, fine;
    std::unique_ptr<juce::FileChooser> chooser;
};
} // namespace pod
