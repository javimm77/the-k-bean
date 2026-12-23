cmake_minimum_required(VERSION 3.22)
project(TheKBean VERSION 2.0.1 LANGUAGES C CXX)

if(APPLE)
    if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        message(FATAL_ERROR "Configure the macOS build for Apple Silicon with the macos preset.")
    endif()
    # Every arm64 Mac meets the deployment target; tune scheduling for M-series cores.
    add_compile_options(-fsigned-char -mcpu=apple-m1)
elseif(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows)$")
    message(FATAL_ERROR "The K-Bean supports Linux, Windows and macOS on Apple Silicon")
endif()

# Profile-guided optimization for the emulator hot paths (Apple clang). Generate
# a profile with tools/pgo/generate.sh, then configure with
# -DTHEKBEAN_PGO_PROFILE=<path to .profdata>. A stale profile is ignored per function.
set(THEKBEAN_PGO_PROFILE "" CACHE FILEPATH "Apple clang profile data to optimize with")
option(THEKBEAN_PGO_GENERATE "Build instrumented to record a PGO profile" OFF)
if(APPLE AND THEKBEAN_PGO_GENERATE)
    add_compile_options(-fprofile-instr-generate)
    add_link_options(-fprofile-instr-generate)
elseif(APPLE AND THEKBEAN_PGO_PROFILE)
    if(NOT EXISTS "${THEKBEAN_PGO_PROFILE}")
        message(FATAL_ERROR "THEKBEAN_PGO_PROFILE does not exist: ${THEKBEAN_PGO_PROFILE}")
    endif()
    add_compile_options("-fprofile-instr-use=${THEKBEAN_PGO_PROFILE}"
        -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date)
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
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # A shared object exports every function that is not hidden, and an exported function can be
    # replaced when the object is loaded. GCC therefore neither inlines the engine's functions
    # nor calls them directly, and a host that loads another plugin built on the same emulator
    # could mix the two. Nothing outside the plugin calls these functions. Hide them, as JUCE
    # hides the plugin's own.
    set_target_properties(asmjit dsp56kBase dsp56kEmu pod_mode1_board pod_headless_board pod_plugin_engine
        PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    # The emulated DSP runs through many small functions of the emulator and the board. Optimized
    # together they inline. pod_plugin_engine stays out: with it the DSP reimplementation ran
    # 2% more instructions (GCC 15).
    include(CheckIPOSupported)
    check_ipo_supported(RESULT thekbean_linux_lto LANGUAGES CXX)
    if(thekbean_linux_lto)
        set_property(TARGET dsp56kEmu pod_mode1_board pod_headless_board
            PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    endif()
endif()
