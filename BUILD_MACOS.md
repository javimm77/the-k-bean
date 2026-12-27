# Building The K-Bean on macOS

The experimental macOS preset targets Apple Silicon and macOS 15 or newer. It builds VST3 and Audio Unit (AUv2) plug-ins and a standalone app. The Apple Silicon port was contributed by Jt Chiodi.

## Build

Install the Xcode Command Line Tools and CMake 3.22 or newer. Run the following from the source directory.

```sh
cmake --preset macos -DBUILD_TESTING=OFF
cmake --build --preset macos --target TheKBean_VST3 TheKBean_AU TheKBean_Standalone --parallel 3
```

To use locally downloaded dependencies, follow the [manual dependency setup](BUILDING.md#manual-dependency-setup) and configure as follows. Use the same build command.

```sh
cmake --preset macos -DBUILD_TESTING=OFF -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
  "-DFETCHCONTENT_SOURCE_DIR_JUCE=$PWD/build/deps/juce" \
  "-DDSP56300_SOURCE_DIR=$PWD/build/deps/dsp56300"
```

## Install the plug-in

Copy the complete bundle for the format your DAW uses. The builds are in these directories under `build/vst3-macos/plugin/TheKBean_artefacts/Release/`.

| Bundle | Build subdirectory | Install directory |
| --- | --- | --- |
| `The K-Bean.vst3` | `VST3/` | `~/Library/Audio/Plug-Ins/VST3/` |
| `The K-Bean.component` | `AU/` | `~/Library/Audio/Plug-Ins/Components/` |

Rescan the plug-ins in your DAW and select your local firmware 2.54 MPF using **Load firmware… → Locate firmware…**. Preview downloads use an ad-hoc signature. Gatekeeper can block downloaded bundles pending Developer ID signing and notarization. Building locally is another way to try the port. [Apple's distribution documentation](https://developer.apple.com/macos/distribution/).

## Run the standalone app

Extract the standalone ZIP and launch `The K-Bean.app`. Local builds place it at `build/vst3-macos/plugin/TheKBean_artefacts/Release/Standalone/The K-Bean.app`. The experimental download uses an ad-hoc signature, and Gatekeeper can block it. Grant microphone access when prompted so CoreAudio can use your audio interface input. If you previously denied it, enable The K-Bean under **System Settings → Privacy & Security → Microphone**. Then select your interface in **Options → Audio/MIDI Settings**. [Standalone setup](README.md#run-the-standalone-app).

## Run the macOS workflow

In the GitHub repository, open **Actions**, select **Build The K-Bean**, click **Run workflow**, choose **macos** and start the run. After a successful run both the plug-in and standalone ZIPs appear under **Artifacts** on the run page. From the command line, run `gh workflow run build.yml --repo javimm77/the-k-bean --ref main -f platform=macos`.

The workflow checks the arm64 architecture and signatures, verifies the app's microphone usage description and runs Apple's Audio Unit validator with the firmware absent. For a test with sound, supply your local firmware and try playback, MIDI changes and state recall.
