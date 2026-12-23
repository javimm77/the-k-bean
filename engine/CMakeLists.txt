if(NOT EXISTS "${DSP56300_SOURCE_DIR}/source/dsp56kEmu/CMakeLists.txt")
    message(FATAL_ERROR "Set DSP56300_SOURCE_DIR to the pinned dsp56300 source checkout.")
endif()

set(DSP56K_FORCE_INTERPRETER ON CACHE BOOL "Use the DSP interpreter with bounded JIT blocks")
add_subdirectory("${DSP56300_SOURCE_DIR}" "${PROJECT_BINARY_DIR}/emulator" EXCLUDE_FROM_ALL)
include(mode1_dma_hooks.cmake)
include(timeline_hooks.cmake)

# The DSP needs an instruction hook inside the interpreter's blocking DO loop.
# Enable the core hooks without enabling the dependency's wxWidgets UI.
foreach(property COMPILE_DEFINITIONS INTERFACE_COMPILE_DEFINITIONS)
    get_target_property(definitions dsp56kEmu "${property}")
    list(TRANSFORM definitions REPLACE "^DSP56300_DEBUGGER=0$" "DSP56300_DEBUGGER=1")
    set_property(TARGET dsp56kEmu PROPERTY "${property}" "${definitions}")
endforeach()

add_library(pod_mode1_board STATIC
    mode1_board.cpp
    mode1_jit.cpp
    mode1_timeline.cpp)
target_include_directories(pod_mode1_board PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(pod_mode1_board PUBLIC cxx_std_20)
target_link_libraries(pod_mode1_board PUBLIC dsp56kEmu)

add_library(pod_headless_board STATIC EXCLUDE_FROM_ALL
    headless_arm.cpp
    headless_dsp.cpp
    headless_midi.cpp
    headless_panel.cpp
    headless_project_state.cpp
    headless_service.cpp
    recall_amplifier.cpp
    recall_effects.cpp)
target_link_libraries(pod_headless_board PUBLIC pod_mode1_board)
if(WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(pod_headless_board PRIVATE dsp_context.cpp)
    if(NOT WIN32)
        target_sources(pod_headless_board PRIVATE fiber.cpp)
    endif()
endif()
