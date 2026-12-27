# Building The K-Bean

The source builds a Release VST3 bundle and standalone app on Linux and Windows x86-64. The experimental Apple Silicon port builds VST3, Audio Unit and standalone formats. The first CMake configure downloads pinned JUCE and DSP56300 source revisions and the AsmJit submodule. JUCE supplies the VST3 SDK and the zlib implementation used by the firmware loader. All formats need the firmware at runtime.

Both DSP engines are built into every format. Choose one in **Settings → Audio** at runtime. The source archive with dependencies already contains `build/deps/`. To build offline, skip the download steps and use the disconnected CMake commands under [Manual dependency setup](#manual-dependency-setup).

## GitHub Actions

With write access, open [Actions → Build The K-Bean](https://github.com/javimm77/the-k-bean/actions/workflows/build.yml), select **Run workflow** and choose a branch and target. The default **all** runs the three builds independently. Choose **linux**, **windows** or **macos** to build just one platform.

```sh
gh workflow run build.yml --repo javimm77/the-k-bean --ref main -f platform=all
```

Download the artifacts from the run summary within three days. Windows and Linux each include the VST3 and standalone app in one ZIP. macOS produces one ZIP with VST3 and AU and another with the standalone app. Extract the inner ZIP to preserve bundle layout and executable permissions. These builds do not require firmware or publish a release. Pull requests also run the macOS check.

## Linux

Install a C++20 compiler, CMake 3.22 or newer, Ninja, Git and the JUCE desktop development packages. On Debian or Ubuntu use the following packages.

```sh
sudo apt install build-essential cmake ninja-build git pkg-config libfreetype-dev \
  libfontconfig1-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev \
  libxinerama-dev libxrandr-dev libxrender-dev libgl-dev libasound2-dev
cmake --preset linux -DBUILD_TESTING=OFF
cmake --build --preset linux --target TheKBean_VST3 TheKBean_Standalone --parallel 4
```

The bundle is at `build/vst3-linux/plugin/TheKBean_artefacts/Release/VST3/The K-Bean.vst3`. The standalone executable is in `Standalone/The K-Bean` under the same `Release` directory. Add `-DTHEKBEAN_BUILD_STANDALONE=OFF` to configure a plug-in-only build without the ALSA development package, then build `TheKBean_VST3`.

## macOS (Apple Silicon)

Install Xcode Command Line Tools and CMake, then follow the [macOS build and installation guide](BUILD_MACOS.md).

## Windows

Install Git for Windows and Visual Studio with **Desktop development with C++**, the x64 MSVC toolset and a Windows SDK. For Visual Studio 2026 use CMake 4.2 or newer. From PowerShell in the cloned source directory, run the following commands.

```powershell
cmake --preset vs2026 -DBUILD_TESTING=OFF
cmake --build --preset vs2026-release --target TheKBean_VST3 TheKBean_Standalone --parallel 4
```

The same configure command generates `build/vst3-vs2026/TheKBean.slnx` for opening in Visual Studio. Select **Release** and **x64**, then build **TheKBean_VST3** or **TheKBean_Standalone**. PowerShell builds already use MSBuild. The bundle is at `build/vst3-vs2026/plugin/TheKBean_artefacts/Release/VST3/The K-Bean.vst3`. The executable is in `Standalone/The K-Bean.exe` under the same `Release` directory. The pinned JUCE tree supplies the ASIO headers.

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
cmake --build --preset linux --target TheKBean_VST3 TheKBean_Standalone --parallel 4
```

**Windows with Visual Studio 2026**

```powershell
cmake --preset vs2026 -DBUILD_TESTING=OFF -DFETCHCONTENT_FULLY_DISCONNECTED=ON `
  "-DFETCHCONTENT_SOURCE_DIR_JUCE=$PWD/build/deps/juce" `
  "-DDSP56300_SOURCE_DIR=$PWD/build/deps/dsp56300"
cmake --build --preset vs2026-release --target TheKBean_VST3 TheKBean_Standalone --parallel 4
```

For Visual Studio 2022 substitute the `vs2022` and `vs2022-release` presets. If you placed the dependencies elsewhere, point the two source-directory options to those absolute paths.
