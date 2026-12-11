add_library(pod_plugin_engine STATIC Firmware.cpp StreamingBoard.cpp)
target_compile_features(pod_plugin_engine PUBLIC cxx_std_20)
target_compile_definitions(pod_plugin_engine PRIVATE JUCE_USE_CURL=0)
target_link_libraries(pod_plugin_engine PUBLIC pod_headless_board PRIVATE juce::juce_cryptography)
if(WIN32)
    target_link_libraries(pod_plugin_engine PRIVATE avrt)
elseif(APPLE)
    target_link_libraries(pod_plugin_engine PRIVATE "-framework CoreAudio")
endif()

option(THEKBEAN_BUILD_STANDALONE "Build the standalone desktop application" ON)
set(THEKBEAN_FORMATS VST3)
if(THEKBEAN_BUILD_STANDALONE)
    list(APPEND THEKBEAN_FORMATS Standalone)
endif()
if(APPLE)
    list(APPEND THEKBEAN_FORMATS AU)
endif()

juce_add_plugin(TheKBean
    COMPANY_NAME "The K-Bean Project"
    BUNDLE_ID org.thekbean.plugin
    # Keep both codes so existing DAW sessions can resolve the VST3 classes.
    PLUGIN_MANUFACTURER_CODE PodF
    PLUGIN_CODE Mot2
    PRODUCT_NAME "The K-Bean"
    FORMATS ${THEKBEAN_FORMATS}
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT TRUE
    MICROPHONE_PERMISSION_ENABLED ${THEKBEAN_BUILD_STANDALONE}
    MICROPHONE_PERMISSION_TEXT "The K-Bean needs access to your audio interface input to process your guitar signal."
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    VST3_CATEGORIES Fx Distortion
)
target_sources(TheKBean PRIVATE AudioBridge.cpp PanelEditor.cpp PluginProcessor.cpp)
target_compile_features(TheKBean PRIVATE cxx_std_20)
target_compile_definitions(TheKBean PRIVATE
    JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 JUCE_VST3_CAN_REPLACE_VST2=0 NOMINMAX)
target_link_libraries(TheKBean PRIVATE
    pod_plugin_engine juce::juce_audio_processors juce::juce_recommended_config_flags)

if(TARGET TheKBean_Standalone)
    target_link_libraries(TheKBean PRIVATE juce::juce_audio_utils)
    if(WIN32)
        target_compile_definitions(TheKBean PRIVATE JUCE_ASIO=1)
    endif()
endif()

if(BUILD_TESTING)
    include("${PROJECT_SOURCE_DIR}/tools/verification/vst3/checks.cmake" OPTIONAL)
endif()

# Deterministic offline render for regression and speed checks (not built by default).
add_executable(kbean_render EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/tools/bench/render.cpp)
target_compile_features(kbean_render PRIVATE cxx_std_20)
target_compile_definitions(kbean_render PRIVATE JUCE_USE_CURL=0)
target_include_directories(kbean_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(kbean_render PRIVATE pod_plugin_engine juce::juce_core)
