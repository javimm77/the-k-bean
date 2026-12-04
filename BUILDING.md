# Building The K-Bean

The source builds a Release VST3 bundle on Linux and Windows x86-64. The first CMake configure downloads pinned JUCE and DSP56300 source revisions and the AsmJit submodule. JUCE supplies the VST3 SDK and the zlib implementation used by the firmware loader. The firmware is needed when running the plug-in.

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

## Windows

Install Git for Windows and Visual Studio with **Desktop development with C++**, the x64 MSVC toolset and a Windows SDK. For Visual Studio 2026 use CMake 4.2 or newer. From PowerShell in the cloned source directory, run the following commands.

```powershell
cmake --preset vs2026 -DBUILD_TESTING=OFF
cmake --build --preset vs2026-release --target TheKBean_VST3 --parallel 4
```

The same configure command generates `build/vst3-vs2026/TheKBean.slnx` for opening in Visual Studio. Build **TheKBean_VST3** with the **Release** and **x64** configuration. A build from PowerShell already uses MSBuild to compile the plug-in. The bundle is at `build/vst3-vs2026/plugin/TheKBean_artefacts/Release/VST3/The K-Bean.vst3`.

For Visual Studio 2022, use the `vs2022` and `vs2022-release` presets with CMake 3.22 or newer. The solution and bundle are under `build/vst3-vs2022` and the solution extension is `.sln`.

## Offline configure

On a connected machine, collect both exact revisions and initialize the AsmJit submodule.

```sh
git clone https://github.com/juce-framework/JUCE.git build/juce
git -C build/juce checkout --detach dabd5ad13cd869cba41046947fffc8e5ce5cd662
git clone https://github.com/dsp56300/dsp56300.git build/dsp56300
git -C build/dsp56300 checkout --detach 8b731966f9792789adc39fe180a8cf68508f816a
git -C build/dsp56300 submodule update --init --recursive source/asmjit
```

Transfer both source folders with their files intact. At configure time add `-DFETCHCONTENT_FULLY_DISCONNECTED=ON`, `-DFETCHCONTENT_SOURCE_DIR_JUCE=<absolute path to JUCE>` and `-DDSP56300_SOURCE_DIR=<absolute path to dsp56300>` to the preset command. Quote the full CMake arguments if the paths contain spaces. Use the same build command as above.
