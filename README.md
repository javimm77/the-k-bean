# The K-Bean

The K-Bean is a guitar amp, cabinet and effects plug-in for VST3 hosts on Windows and Linux x86-64. It runs the original DSP program at 31,250 Hz with a C++ controller and converts between that rate and the host's session rate.

## Install and load the firmware

1. Copy the complete `The K-Bean.vst3` bundle to a VST3 directory your DAW scans. On Windows the standard directory is `C:\Program Files\Common Files\VST3`. On Linux, use `~/.vst3` or the DAW's configured search path. Rescan the VST3 directories and insert **The K-Bean** on a guitar track. For a build from source, see [Building The K-Bean](BUILDING.md).
2. Obtain the Line 6 firmware update file for the FBV-compatible POD 2.0, version **2.54**. The expected MPF is 82,150 bytes. Its SHA-256 is `b5b2fd40a79fdc53cdf417617f2afecf0f8f91adb4fdbe4614728d4bc166f0df`. Keep your copy in a stable local directory.
3. Open the plug-in editor and click **Locate firmware…**. Select the MPF. The editor shows **Firmware OK · 2.54** after validation. The plug-in extracts what it needs in memory and remembers your local path. Use the same button to locate a different copy if you move it. Output stays silent while the firmware is unavailable.

## Play and edit

- Feed a dry mono guitar signal to the plug-in. On a stereo track it uses the left input. Set **Input Gain** for the DI level. The **Clip** indicator reports an input-stage peak. **Output Level** applies to both plug-in outputs and goes up to +12 dB. **Channel Volume** belongs to the preset.
- Use the arrows to select a channel from **1A** to **9D**. **Visual** displays the active controls after a recall. **Real** displays the physical control positions and their **Active** values. The separate **Cabinet** menu displays the active cabinet in either view. The **A.I.R.** switch starts in **Direct** on a new instance.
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

The K-Bean is an independent project. Line 6 and POD identify compatible firmware and device controls. The original firmware is supplied by the user. See [Third-party notices](THIRD_PARTY_NOTICES.md) for the software dependencies.
