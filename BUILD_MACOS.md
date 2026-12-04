# Building The K-Bean on macOS

The experimental macOS preset targets Apple Silicon and macOS 15 or newer. It builds both VST3 and Audio Unit (AUv2) plug-ins. The Apple Silicon port was contributed by Jt Chiodi.

## Build

Install the Xcode Command Line Tools and CMake 3.22 or newer. Run the following from the source directory.

```sh
cmake --preset macos -DBUILD_TESTING=OFF
cmake --build --preset macos --target TheKBean_VST3 TheKBean_AU --parallel 3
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

Rescan the plug-ins in your DAW and select your local firmware 2.54 MPF using **Locate firmware…**. Preview downloads use an ad-hoc signature. Gatekeeper can block downloaded bundles pending Developer ID signing and notarization. Building locally is another way to try the port. [Apple's distribution documentation](https://developer.apple.com/macos/distribution/).

## Run the macOS workflow

In the GitHub repository, open **Actions**, select **macOS Build**, and click **Run workflow**. After a successful run the bundle ZIP appears under **Artifacts** on the run page. From the command line, run `gh workflow run macos.yml --repo javimm77/the-k-bean --ref main`.

The workflow checks the arm64 architecture and signatures of both bundles and runs Apple's Audio Unit validator with the firmware absent. For a test with sound, supply your local firmware and try playback, MIDI changes and session recall in your DAW.
