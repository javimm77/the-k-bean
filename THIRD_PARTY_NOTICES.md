# Third-party notices

The K-Bean's own source code, including its code at tag `v1.0.0`, is copyright Javier Marcelo Mora and contributors. It is licensed under the GNU Affero General Public License, version 3 only (AGPL-3.0-only). [License](LICENSE).

JUCE is used under AGPLv3. DSP56300 retains its GNU GPL v3 terms. The combined build uses the permission in section 13 of both licenses. The release page provides the corresponding source, including the pinned dependencies and the build rules for the local emulator changes. [Release 1.5 downloads and source](https://github.com/javimm77/the-k-bean/releases/tag/v1.5.0).

| Dependency | Pinned revision and upstream terms |
| --- | --- |
| DSP56300 emulator | Release 1.0 uses the emulator core with local DMA, timeline and recompiler changes from the December 2026 build. The build applies them through `engine/mode1_dma_hooks.cmake` and `engine/timeline_hooks.cmake`. [Pinned revision `8b731966f9792789adc39fe180a8cf68508f816a` and GNU GPL v3 license](https://github.com/dsp56300/dsp56300/blob/8b731966f9792789adc39fe180a8cf68508f816a/LICENSE.md). |
| AsmJit | [DSP56300 submodule revision `3577608cab0bc509f856ebf6e41b2f9d9f71acc4`, Zlib license](https://github.com/asmjit/asmjit/blob/3577608cab0bc509f856ebf6e41b2f9d9f71acc4/LICENSE.md). |
| JUCE | [Version `8.0.17-security`, revision `dabd5ad13cd869cba41046947fffc8e5ce5cd662`, AGPLv3 or commercial terms](https://github.com/juce-framework/JUCE/blob/dabd5ad13cd869cba41046947fffc8e5ce5cd662/LICENSE.md). JUCE's license file lists notices for its bundled libraries. |
| Steinberg VST3 SDK | [MIT license in the pinned JUCE tree](https://github.com/juce-framework/JUCE/blob/dabd5ad13cd869cba41046947fffc8e5ce5cd662/modules/juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt). VST is a trademark of Steinberg Media Technologies GmbH. |
| Steinberg ASIO headers | The Windows standalone build uses the headers bundled with JUCE under the [GNU GPL v3 option](https://github.com/juce-framework/JUCE/blob/dabd5ad13cd869cba41046947fffc8e5ce5cd662/modules/juce_audio_devices/native/asio/LICENSE.txt). ASIO is a trademark of Steinberg Media Technologies GmbH. |
| zlib | [Zlib license in the pinned JUCE tree](https://github.com/juce-framework/JUCE/blob/dabd5ad13cd869cba41046947fffc8e5ce5cd662/modules/juce_core/zip/zlib/LICENSE). |

Firmware, product manuals, and manufacturer artwork are outside this source distribution. Line 6 and POD are used to identify compatible firmware and controls.
