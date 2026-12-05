cmake_minimum_required(VERSION 3.22)
project(TheKBean VERSION 1.0.0 LANGUAGES C CXX)

if(APPLE)
    if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        message(FATAL_ERROR "Configure the macOS build for Apple Silicon with the macos preset.")
    endif()
    # Every arm64 Mac meets the deployment target; tune scheduling for M-series cores.
    add_compile_options(-fsigned-char -mcpu=apple-m1)
elseif(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows)$")
    message(FATAL_ERROR "The K-Bean supports Linux, Windows and macOS on Apple Silicon")
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
include(CTest)
include(FetchContent)

set(DSP56300_SOURCE_DIR "" CACHE PATH "Optional local pinned dsp56300 checkout")
if(NOT DSP56300_SOURCE_DIR)
    FetchContent_Declare(dsp56300
        GIT_REPOSITORY https://github.com/dsp56300/dsp56300.git
        GIT_TAG 8b731966f9792789adc39fe180a8cf68508f816a
        GIT_SUBMODULES source/asmjit
        GIT_SUBMODULES_RECURSE TRUE
        SOURCE_SUBDIR pod-no-automatic-add-subdirectory
    )
    FetchContent_MakeAvailable(dsp56300)
    set(DSP56300_SOURCE_DIR "${dsp56300_SOURCE_DIR}")
endif()
if(NOT EXISTS "${DSP56300_SOURCE_DIR}/source/asmjit/CMakeLists.txt")
    message(FATAL_ERROR "Initialize the dsp56300 AsmJit submodule with git submodule update --init --recursive.")
endif()

add_subdirectory(engine)

# JUCE 8.0.17-security also supplies the VST3 SDK and the MPF loader's zlib.
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG dabd5ad13cd869cba41046947fffc8e5ce5cd662
)
FetchContent_MakeAvailable(JUCE)
add_subdirectory(plugin)

if(MSVC OR APPLE)
    # Let the Release linker optimize the board, scheduler and emulator together.
    set_property(TARGET pod_mode1_board pod_headless_board pod_plugin_engine
        PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()
if(APPLE)
    set_property(TARGET dsp56kEmu PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()
