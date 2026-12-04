# Building The K-Bean

The source builds a Release VST3 bundle on Linux, Windows x86-64, and macOS Apple Silicon (plus an Audio Unit `.component` on macOS). The first CMake configure downloads pinned JUCE and DSP56300 source revisions and the AsmJit submodule. JUCE supplies the VST3 SDK and the zlib implementation used by the firmware loader. The firmware is needed when running the plug-in.

## Linux

Install a C++20 compiler, CMake 3.22 or newer, Ninja, Git and the JUCE desktop development packages. On Debian or Ubuntu use the following packages.

```sh
sudo apt install build-essential cmake ninja-build git pkg-config libfreetype-dev \
  libfontconfig1-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev \
  libxinerama-dev libxrandr-dev libxrender-dev libgl-dev
cmake --preset linux -DBUILD_TESTING=OFF
cmake --build --preset linux --target TheKBean_VST3 --parallel 4
```

The bundle is at `build/vst3-linux/plugin/TheKBean_artefacts/Release/VST3/The K-Bean.vst3`.

## macOS (Apple Silicon)

Install Xcode Command Line Tools and CMake, then run the preset build commands from your cloned source directory. See [BUILD_MACOS.md](BUILD_MACOS.md) for SDK paths and troubleshooting.

## Windows

Install Git for Windows and Visual Studio with **Desktop development with C++**, the x64 MSVC toolset and a Windows SDK. For Visual Studio 2026 use CMake 4.2 or newer. From PowerShell in the cloned source directory, run the following commands.

```powershell
cmake --preset vs2026 -DBUILD_TESTING=OFF
cmake --build --preset vs2026-release --target TheKBean_VST3 --parallel 4
```

The same configure command generates `build/vst3-vs2026/TheKBean.slnx` for opening in Visual Studio. Build **TheKBean_VST3** with the **Release** and **x64** configuration. A build from PowerShell already uses MSBuild to compile the plug-in. The bundle is at `build/vst3-vs2026/plugin/TheKBean_artefacts/Release/VST3/The K-Bean.vst3`.

For Visual Studio 2022, use the `vs2022` and `vs2022-release` presets with CMake 3.22 or newer. The solution and bundle are under `build/vst3-vs2022` and the solution extension is `.sln`.

## Manual dependency setup

If CMake cannot download dependencies, run the following Git commands from the project root on a connected machine. Use Bash on Linux or PowerShell on Windows.

```sh
git clone https://github.com/juce-framework/JUCE.git build/deps/juce
git -C build/deps/juce checkout --detach dabd5ad13cd869cba41046947fffc8e5ce5cd662
git clone https://github.com/dsp56300/dsp56300.git build/deps/dsp56300
git -C build/deps/dsp56300 checkout --detach 8b731966f9792789adc39fe180a8cf68508f816a
git -C build/deps/dsp56300 submodule update --init --recursive source/asmjit
```

If you prefer downloading ZIPs, use the archives at these exact revisions. Extract the contents of each ZIP's top-level folder into the listed directory, so each `CMakeLists.txt` sits directly inside its destination.

| Source ZIP | Destination relative to the project root |
| --- | --- |
| [JUCE](https://github.com/juce-framework/JUCE/archive/dabd5ad13cd869cba41046947fffc8e5ce5cd662.zip) | `build/deps/juce/` |
| [DSP56300](https://github.com/dsp56300/dsp56300/archive/8b731966f9792789adc39fe180a8cf68508f816a.zip) | `build/deps/dsp56300/` |
| [AsmJit submodule](https://github.com/dsp56300/asmjit/archive/3577608cab0bc509f856ebf6e41b2f9d9f71acc4.zip) | `build/deps/dsp56300/source/asmjit/` |

With the ZIP method, extract DSP56300 before adding AsmJit. The DSP56300 source ZIP omits the AsmJit submodule's files. To build on another machine, copy the populated `build/deps/` directory to the project root on that machine.

**Linux**

```sh
cmake --preset linux -DBUILD_TESTING=OFF -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
  "-DFETCHCONTENT_SOURCE_DIR_JUCE=$PWD/build/deps/juce" \
  "-DDSP56300_SOURCE_DIR=$PWD/build/deps/dsp56300"
cmake --build --preset linux --target TheKBean_VST3 --parallel 4
```

**Windows with Visual Studio 2026**

```powershell
cmake --preset vs2026 -DBUILD_TESTING=OFF -DFETCHCONTENT_FULLY_DISCONNECTED=ON `
  "-DFETCHCONTENT_SOURCE_DIR_JUCE=$PWD/build/deps/juce" `
  "-DDSP56300_SOURCE_DIR=$PWD/build/deps/dsp56300"
cmake --build --preset vs2026-release --target TheKBean_VST3 --parallel 4
```

**macOS** (Offline build flags available)

For Visual Studio 2022 substitute the `vs2022` and `vs2022-release` presets. If you placed the dependencies elsewhere, point the two source-directory options to those absolute paths.
