#pragma once

#include <juce_core/juce_core.h>

namespace pod {

inline constexpr auto firmwarePathKey = "firmwarePath";

inline juce::File firmwareSettingsDirectory() {
    auto directory = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
#if JUCE_LINUX
    const auto xdg = juce::SystemStats::getEnvironmentVariable("XDG_CONFIG_HOME", {});
    if (juce::File::isAbsolutePath(xdg))
        directory = juce::File(xdg);
#endif
    return directory;
}

inline juce::File firmwareSettingsFile() {
    return firmwareSettingsDirectory().getChildFile("The K-Bean Project").getChildFile("The K-Bean.settings");
}

inline juce::File previousFirmwareSettingsFile() {
    return firmwareSettingsDirectory().getChildFile("POD Firmware Project").getChildFile("Moto POD.settings");
}

} // namespace pod
