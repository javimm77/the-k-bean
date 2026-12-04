# Building The K-Bean on macOS (Apple Silicon)

## Prerequisites

1. **Xcode Command Line Tools:**
   ```bash
   xcode-select --install
   ```
   *(If you hit `'algorithm' file not found` after a macOS update, reset or symlink your SDK C++ headers:)*
   ```bash
   sudo mkdir -p /Library/Developer/CommandLineTools/usr/include
   sudo ln -s /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr/include/c++ /Library/Developer/CommandLineTools/usr/include/c++
   ```
2. **CMake 3.22+:**
   ```bash
   brew install cmake
   ```

## Build Steps

### Option A: Online Build (Fetches JUCE & dsp56300 Automatically)
```bash
cmake --preset macos -DBUILD_TESTING=OFF
cmake --build --preset macos --target TheKBean_VST3 --parallel 4
```

### Option B: Offline Build (Using Pre-Populated `build/deps/`)
```bash
cmake --preset macos -DBUILD_TESTING=OFF \
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
  -DFETCHCONTENT_SOURCE_DIR_JUCE="\$PWD/build/deps/juce" \
  -DDSP56300_SOURCE_DIR="\$PWD/build/deps/dsp56300"

cmake --build --preset macos --target TheKBean_VST3 --parallel 4
```

*(Optional: For maximum single-machine performance on your specific Apple Silicon chip, append `-DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -mcpu=native"` to the configure step.)*

## Install & Ad-Hoc Sign the VST3 Plugin

Copy the compiled VST3 bundle to your user Plug-Ins folder and sign it so macOS Gatekeeper allows your DAW to load it:

```bash
mkdir -p ~/Library/Audio/Plug-Ins/VST3/
cp -R "build/vst3-macos/plugin/TheKBean_artefacts/Release/VST3/The K-Bean.vst3" ~/Library/Audio/Plug-Ins/VST3/
codesign --force --deep --sign - ~/Library/Audio/Plug-Ins/VST3/"The K-Bean.vst3"
```

Rescan VST3 plugins in your DAW to load **The K-Bean**.

## macOS Port Notes
- **AArch64 Fiber Switching (`engine/dsp_context.cpp`):** Replaces deprecated `ucontext` (`makecontext`/`swapcontext`) with a native 16-byte-aligned AAPCS64 assembly context switch.
- **ARM64 Bounded JIT (`engine/mode1_jit.cpp`):** Enables `dsp56kEmu`'s `HAVE_ARM64` backend for real-time performance on heavy amp + effects chains.
- **Real-Time Audio Scheduling (`plugin/StreamingBoard.cpp`):** Configures `QOS_CLASS_USER_INTERACTIVE` and Mach `THREAD_TIME_CONSTRAINT_POLICY` on the DSP worker thread.

## Audio Unit (AU) for Logic Pro & GarageBand

macOS builds also generate a native Audio Unit (`The K-Bean.component`) alongside the VST3:

```bash
cmake --build --preset macos --target TheKBean_VST3 TheKBean_AU --parallel 4

mkdir -p ~/Library/Audio/Plug-Ins/Components/
cp -R "build/vst3-macos/plugin/TheKBean_artefacts/Release/AU/The K-Bean.component" ~/Library/Audio/Plug-Ins/Components/
codesign --force --deep --sign - ~/Library/Audio/Plug-Ins/Components/"The K-Bean.component"
```
