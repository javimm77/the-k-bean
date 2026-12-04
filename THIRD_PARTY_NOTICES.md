# Third-party notices

This source snapshot is for private review. The license of The K-Bean's own source and the distribution terms for the combined binary are to be confirmed before a public release.

| Dependency | Pinned revision and upstream terms |
| --- | --- |
| DSP56300 emulator | [Revision `8b731966f9792789adc39fe180a8cf68508f816a`, GNU GPL v3](https://github.com/dsp56300/dsp56300/blob/8b731966f9792789adc39fe180a8cf68508f816a/LICENSE.md). The build uses the emulator core with local DMA, timeline and recompiler changes applied by `engine/mode1_dma_hooks.cmake` and `engine/timeline_hooks.cmake`. |
| AsmJit | [DSP56300 submodule revision `3577608cab0bc509f856ebf6e41b2f9d9f71acc4`, Zlib license](https://github.com/asmjit/asmjit/blob/3577608cab0bc509f856ebf6e41b2f9d9f71acc4/LICENSE.md). |
| JUCE | [Version `8.0.17-security`, revision `dabd5ad13cd869cba41046947fffc8e5ce5cd662`, AGPLv3 or commercial terms](https://github.com/juce-framework/JUCE/blob/dabd5ad13cd869cba41046947fffc8e5ce5cd662/LICENSE.md). JUCE's license file lists notices for its bundled libraries. |
| Steinberg VST3 SDK | [MIT license in the pinned JUCE tree](https://github.com/juce-framework/JUCE/blob/dabd5ad13cd869cba41046947fffc8e5ce5cd662/modules/juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt). VST is a trademark of Steinberg Media Technologies GmbH. |
| zlib | [Zlib license in the pinned JUCE tree](https://github.com/juce-framework/JUCE/blob/dabd5ad13cd869cba41046947fffc8e5ce5cd662/modules/juce_core/zip/zlib/LICENSE). |

Firmware, product manuals, and manufacturer artwork are outside this source distribution. Line 6 and POD are used to identify compatible firmware and controls.
