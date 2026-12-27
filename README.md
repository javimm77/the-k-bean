# The K-Bean

The K-Bean recreates the Line 6 POD 2.0 guitar amp, cabinet and effects processor. It is available as a VST3 plug-in and a standalone app for Windows and Linux x86-64, with experimental standalone, VST3 and Audio Unit builds for Apple Silicon. It targets the newer FBV-compatible hardware revision known as the **Moto POD**, running firmware **2.54**. [Line 6 firmware version notes](https://kb.line6.com/eprom-upgrade-and-f-a-q).

**New in 3.1** — Right-click **Tap** to keep secondary controls available while you edit. Open **Settings** to configure audio, the mouse wheel and the Tap lamp.

Switch between the redesigned Compact and Hardware panels, hold **Shift** while scrolling to fine-tune a knob, or try **Settings → Audio → Oversampling** to reduce amplifier aliasing. Oversampling is off by default, so existing sessions keep their original sound.

Choose between two DSP engines in **Settings → Audio**. New instances use the faster C++ engine. Older projects reopen with the original DSP emulator. Both require your own copy of firmware 2.54. [Download](#download) · [Choose an engine](#choose-a-dsp-engine) · [Build from source](#build-from-source)

**Compact**

![Compact view with edited preset 2D and firmware 2.54 loaded](assets/the-k-bean-compact.png)

**Hardware**

![Hardware view with the same edited preset 2D and firmware 2.54 loaded](assets/the-k-bean-hardware.png)

## How it works

- Both engines process 24-bit samples at 31,250 Hz, with resampling to the host rate. **DSP Reimplementation** runs the guitar algorithms in C++ using fixed-point arithmetic and data from the firmware. **Original DSP** runs the firmware on an emulated DSP56364. AsmJit recompiles selected instruction sequences for the host CPU. [DSP56300 emulator](https://github.com/dsp56300/dsp56300) · [AsmJit](https://github.com/dsp56300/asmjit).
- Native C++ reimplements the behavior of the original LPC2210 ARM controller. It handles the panel, MIDI, preset storage and the timing of messages to the DSP. Unicorn served as the development reference for comparing the C++ controller against the original ARM firmware. [Unicorn](https://www.unicorn-engine.org/).
- JUCE provides the plug-in wrappers, standalone audio and MIDI setup, and both editor layouts. Its source tree includes the Steinberg VST3 SDK and the zlib implementation used to read the firmware container. [JUCE](https://github.com/juce-framework/JUCE) · [Third-party notices](THIRD_PARTY_NOTICES.md).

## What this version covers

The K-Bean includes 32 amp models, 15 cabinets plus No Cabinet, effects and the original factory presets. You can use all 36 preset slots, select Manual mode, set Tap tempo, tune your guitar, switch A.I.R. between Direct and Amp, and edit parameters over DAW MIDI. The plug-in adds input and output trim and saves the active tone and control settings with the DAW project.

The physical FBV pedalboard and its connector protocol are outside the plug-in's scope. Use DAW MIDI for external control. The original analog input and output circuitry is also outside the emulation boundary. Your audio interface provides the guitar input. Switch between the Compact and Hardware editors from either view.

## Download

[Download the latest published release](https://github.com/javimm77/the-k-bean/releases/latest). Check the version on the release page before downloading. The source on `main` may be newer than the available binaries.

- **For a DAW**, choose the plug-in ZIP for Windows x86-64, Linux x86-64 or macOS arm64. All include VST3. The Mac ZIP also includes the Audio Unit. Follow the [installation and firmware steps](#install-and-load-the-firmware).
- **To play without a DAW**, choose the ZIP with `standalone` in its name and follow the [audio and MIDI setup steps](#run-the-standalone-app).
- **To build offline**, choose the `source-with-dependencies.tar.gz` archive for your release and follow the [manual build instructions](BUILDING.md#manual-dependency-setup).

All builds require your local firmware 2.54 MPF. The release page lists checksums for the packages.

**macOS on Apple Silicon.** The experimental downloads require macOS 15 or newer. Playback with firmware on a Mac is still pending. If you can test it, please report your macOS version and audio interface, and the DAW version if applicable. [macOS build guide](BUILD_MACOS.md) · [GitHub Issues](https://github.com/javimm77/the-k-bean/issues/new).

## Choose a DSP engine

Open **Settings → Audio** in either editor layout. Use **DSP Engine** to choose how this instance runs the POD algorithms.

| Engine | When to use it |
| --- | --- |
| **DSP Reimplementation** | The default for new instances and the first standalone launch. Use it for lower CPU load when playing or running multiple tracks. |
| **Original DSP** | Runs the original DSP program. Projects and standalone settings saved before 2.0 select this engine automatically. |

**Oversampling** is off by default, including when you open older sessions. Turn it on in Settings → Audio to reduce aliasing in the amplifier. DSP Reimplementation processes the drive curve at 750 kHz while effects stay at 31,250 Hz. The difference can be subtle with a guitar. This option uses more CPU and adds about 1.87 ms of latency, which the plug-in reports to your host. That adds 90 samples at 48 kHz or 180 samples at 96 kHz. Original DSP disables the switch and ignores the setting. Switching back restores your choice.

The DAW saves the setting per instance. The standalone app restores it after a normal exit. Change it between takes because switching briefly pauses audio and restarts effect tails. Save a separate copy of the project if you plan to use an earlier build.

**Audio Processing** controls where the engine runs. You can use either setting with either DSP engine.

- **Inline** runs synchronous processing on the calling thread. This is the default on Windows and Linux. It is experimental on macOS.
- **Worker** uses a separate thread. Try it if your host has trouble with Inline. This is the macOS default.

**DSP Buffer** is independent. Choosing one block still uses a background thread for buffered audio. The project saves Audio Processing for each instance and the standalone app remembers it on normal exit. Existing projects without this setting use the platform default. Setting `KBEAN_INLINE=0` (Worker) or `KBEAN_INLINE=1` (Inline) before launch changes that default. Saved choices take precedence.

Change either menu between takes. Audio pauses briefly, MIDI arriving during that pause is discarded and delay and reverb tails restart. The current preset or Manual tone, unsaved edits, routing, gains and buffer setting stay in place. The tuner and service modes always use the emulator. Return to guitar mode to change either menu. Save a separate project copy if you need to return to an earlier plug-in version.

**Upgrading from 1.x.** Replace the old bundle and rescan your plug-ins. Open an existing project, select DSP Reimplementation if you want to switch, then save a new copy. The DAW saves the engine with each instance. The standalone app remembers it on normal exit. Keep your original project if you may return to 1.x.

**Performance.** In a 48 kHz single-track test with 64-sample blocks and DSP Buffer at 0, the C++ engine used about 91% less process CPU time on Windows and 85% less on Linux under WSL2. With oversampling off, both engines produced identical audio in these tests and reported 84 samples of latency. These figures come from a Ryzen 9 9950X3D running a dedicated JUCE test host with the editor closed. Results vary with the computer, driver and workload. At 96 kHz, start with 128 samples in the audio interface settings. If you hear crackles, try a larger buffer.

## Build from source

From the source directory, run the commands for your platform. CMake downloads the pinned dependencies during configure. The [build guide](BUILDING.md) covers the prerequisites, Visual Studio solutions, output paths and [manual dependency setup](BUILDING.md#manual-dependency-setup) if the automatic downloads fail.

**Linux**

```sh
cmake --preset linux -DBUILD_TESTING=OFF
cmake --build --preset linux --target TheKBean_VST3 --parallel 4
```

**Windows with Visual Studio 2026**

```powershell
cmake --preset vs2026 -DBUILD_TESTING=OFF
cmake --build --preset vs2026-release --target TheKBean_VST3 --parallel 4
```

Use the `TheKBean_Standalone` target to build the desktop application. On Linux, that build also needs `libasound2-dev`. See [Building The K-Bean](BUILDING.md) for all formats.

## Run the standalone app

1. Launch `The K-Bean.exe` on Windows or `The K-Bean.app` on macOS. On Linux, double-click `The K-Bean` or run `./The\ K-Bean` from the extracted directory. On macOS, allow access to the audio input when prompted. The experimental app uses an ad-hoc signature, so Gatekeeper can block the download. [macOS installation guide](BUILD_MACOS.md#run-the-standalone-app).
2. Click **Load firmware… → Locate firmware…** and select your local Moto POD 2.54 MPF. The editor displays **Moto POD 2.54 / Validated** after validation. The app can reuse the firmware location saved by the plug-in on the same computer.
3. Open **Options → Audio/MIDI Settings**. Select your audio interface and enable the mono channel your guitar is plugged into and both output channels. Windows offers WASAPI and ASIO. Linux uses ALSA and macOS uses CoreAudio. Choose the sample rate and buffer size there, starting at 128 samples if your device supports it. Select MIDI input or output devices in the same dialog.
4. When you are ready to monitor your guitar, uncheck **Mute audio input**. The app starts with the input muted on first launch to prevent feedback. Close the app normally to save device settings and the current tone. **Options** also lets you save or load a state file.

## Install and load the firmware

1. Copy the complete `The K-Bean.vst3` bundle to a VST3 directory your DAW scans. On Windows the standard directory is `C:\Program Files\Common Files\VST3`. On Linux, use `~/.vst3` or the DAW's configured search path. For macOS, see the [VST3 and Audio Unit install paths](BUILD_MACOS.md#install-the-plug-in). Rescan your plug-ins and insert **The K-Bean** on a guitar track.
2. The original **2.54 firmware** for the FBV-compatible POD 2.0 is available from the official Line 6 website. The expected MPF is 82,150 bytes. Its SHA-256 is `b5b2fd40a79fdc53cdf417617f2afecf0f8f91adb4fdbe4614728d4bc166f0df`. Keep your copy in a stable local directory.
3. Open the plug-in editor and click **Load firmware… → Locate firmware…**. Select the MPF. The editor shows **Moto POD 2.54 / Validated** after validation. The plug-in extracts what it needs in memory and remembers your local path. Use **Settings → Firmware** to change the file or show its location. Output stays silent while the firmware is unavailable.

## Play and edit

- Select **Hardware** below the plug-in name to open the curved panel. **Output Level** is the lower-left knob. Hover over a level or tone knob to reveal its editable value. Compact keeps these values visible. Model names appear around the two selector dials, which wrap in both directions as you drag, scroll or use the arrow keys with the dial focused. Hold **Tap** or **F** to show the second amp bank and turn Effects to select a cabinet. Use **Compact** for the separate model menus. The plug-in remembers the layout on this computer and keeps the current sound and edits during the switch. **Real / Visual** controls how the knob positions are displayed in either layout.
- Feed a dry mono guitar signal to the plug-in. On a stereo track it uses the left input. Set **Input Gain** for the DI level. The **Clip** indicator reports an input-stage peak. **Output Level** applies to both plug-in outputs and goes up to +12 dB. **Channel Volume** belongs to the preset.
- Use the arrows to select a channel from **1A** to **9D**. **Visual** displays the active controls after a recall. **Real** displays the physical control positions and the active values or model names below them. The separate **Cabinet** menu displays the active cabinet in either view. The **A.I.R.** switch starts in **Direct** on a new instance.
- Hover over **Amp Models**, **Cabinet** or **Effects** in Compact and scroll to step through the list without opening it. Hold **Tap** over Effects to step through cabinets. In either layout, scroll over a knob for a direct adjustment or drag it to use the original panel response. Hold **Shift** while scrolling for finer adjustments.
- Right-click **Tap** to lock the secondary functions without tapping a new tempo. **Tap Lock** stays lit until you right-click anywhere in the editor or press **Esc**. Left-click as usual to tap a tempo.
- **Settings → Interface** lets you disable tempo blinking separately for Compact and Hardware. Type a wheel step and a Shift + wheel step or use the − and + buttons. Defaults are 0.35 and 0.05 in displayed units, with at least one available step per event. Model selectors and menus keep their normal increments. These preferences apply across projects on this computer. **Restore interface defaults** leaves your sound unchanged.
- **Settings → Audio** shows the processing latency reported to the host in samples and milliseconds. This excludes the audio interface. Audio settings are saved with the instance. **About** shows the version, credits, license and project link.
- With the editor focused, the top row uses **Q W E R** for Next, Manual, MIDI and Save. The bottom row uses **A S D F** for Previous, Tuner, Noise Gate and Tap. Hold **F** or the on-screen Tap button to see secondary knob functions and choose cabinets from the Effects selector.
- In Tuner, the left arrow means flat, the right arrow means sharp, and both arrows mean the input is within the tuning window. A dash means the tuner has no valid note.
- Open **Advanced** to adjust Reverb Type, Gate Threshold, Gate Decay and A.I.R. Room. It also offers Cabinet Tuning, Service Tests and Factory Reset. Factory Reset clears the instance's saved presets and settings after confirmation.
- **DSP Buffer** starts at 0 blocks. If playback crackles at a small interface buffer, try **1 block** with playback stopped. The plug-in reports one extra host block of latency in that mode.

Use **Save** on the panel to write a tone to a slot in the instance's simulated device memory. Save the DAW project to capture the instance's active tone and control settings, including unsaved edits. A reopened project starts the DSP afresh with those settings. Make the same local firmware available when reopening on a different computer.

## MIDI

Route MIDI to the same instance as the guitar audio and match its receive channel. In REAPER, for example, send MIDI from a MIDI track to the guitar track with audio disabled on the send. The editor's MIDI indicator flashes as messages arrive.

| Message | Function |
| --- | --- |
| Program Change data byte 0 | Manual |
| Program Change data bytes 1–36 | Presets 1A–9D in bank order |
| Program Change data byte 37 | Tuner |
| CC 13 | Drive |
| CCs 14, 15, 16 | Bass, Middle, Treble |
| CCs 17, 18 | Channel Volume, Reverb level |
| CCs 22, 23, 24 | Noise Gate enable, threshold, decay |
| CCs 32, 34 | Delay Feedback, Delay Level |
| CC 37 | Reverb Type |
| CC 72 | A.I.R. Room |

Some DAWs label programs starting at 1 even though the MIDI data byte starts at 0. For the other controller assignments use the POD 2.0 FBV section of the [Line 6 MIDI Controller Reference](https://line6.com/data/6/0a060b316ac34f0593546810e/application/pdf/MIDI%20Continuous%20Controller%20Reference%20-%20English%20%28%20Rev%20F%20%29.pdf#page=37).

## License

The K-Bean's own source code is licensed under the GNU Affero General Public License, version 3 only (AGPL-3.0-only). This includes the project's code at the `v1.0.0` tag. The original firmware is supplied by the user. The K-Bean is an independent project. Line 6 and POD identify compatible firmware and device controls. [License](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md).
