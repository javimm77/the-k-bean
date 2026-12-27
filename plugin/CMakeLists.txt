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
juce_add_binary_data(KBeanArtwork NAMESPACE KBeanArtwork HEADER_NAME KBeanArtwork.h SOURCES assets/Enclosure.png)
set_target_properties(KBeanArtwork PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(TheKBean PRIVATE KBeanArtwork)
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

if(NOT WIN32)
    # Headless host that drives PluginProcessor like a DAW, for CPU, latency and regression
    # measurements (not built by default).
    add_executable(kbean_bench EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/tools/bench/host.cpp)
    target_compile_features(kbean_bench PRIVATE cxx_std_20)
    target_include_directories(kbean_bench PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} $<TARGET_PROPERTY:TheKBean,INCLUDE_DIRECTORIES>)
    target_compile_definitions(kbean_bench PRIVATE $<TARGET_PROPERTY:TheKBean,COMPILE_DEFINITIONS>)
    target_link_libraries(kbean_bench PRIVATE TheKBean)
endif()

# Self-check of the stack switch that the inline board runs on (not built by default).
find_package(Threads REQUIRED)
add_executable(kbean_fiber_check EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/tools/bench/fiber_check.cpp)
target_compile_features(kbean_fiber_check PRIVATE cxx_std_20)
target_link_libraries(kbean_fiber_check PRIVATE pod_headless_board Threads::Threads)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The same host with the plugin's code in a shared object that is linked the way the VST3
    # is. Its numbers are the ones that hold inside a DAW (not built by default).
    add_library(kbean_bench_plugin SHARED EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/tools/bench/host.cpp)
    target_compile_features(kbean_bench_plugin PRIVATE cxx_std_20)
    target_include_directories(kbean_bench_plugin PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} $<TARGET_PROPERTY:TheKBean,INCLUDE_DIRECTORIES>)
    target_compile_definitions(kbean_bench_plugin PRIVATE
        $<TARGET_PROPERTY:TheKBean,COMPILE_DEFINITIONS> KBEAN_BENCH_IN_SHARED_OBJECT)
    target_link_libraries(kbean_bench_plugin PRIVATE TheKBean)
    target_link_options(kbean_bench_plugin PRIVATE -Wl,--no-undefined)
    add_executable(kbean_bench_shared EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/tools/bench/shared_main.cpp)
    target_link_libraries(kbean_bench_shared PRIVATE kbean_bench_plugin)
endif()
