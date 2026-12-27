#pragma once

#include "headless_arm.h"
#include "controller_dsp.h"

#include <array>
#include <atomic>
#include <memory>

namespace pod {

enum class AudioProcessing : std::uint8_t { Worker, Inline };
AudioProcessing defaultAudioProcessing();

class StreamingBoard {
public:
    using Stereo = std::array<std::uint32_t, 2>;
    using Image = std::shared_ptr<const std::vector<std::uint8_t>>;
    struct MidiMessage {
        std::size_t frame;
        std::vector<std::uint8_t> bytes;
    };
    struct RenderBuffers {
        std::vector<Stereo> input, output;
        std::vector<TimedControlEvent> events;
        std::vector<MidiMessage> reports;
    };
    static double additionalDelayFrames(DspEngine engine, bool oversample);
    static constexpr unsigned sampleRate = 31'250;
    static constexpr std::uint8_t localMidiChannel = 0xff;

    struct PowerOn { unsigned buttons = 0; };
    enum class AirRoute { Amp, Direct };
    enum class ProcessingMode { Offline, Realtime };

    explicit StreamingBoard(Image image, const std::optional<ProjectState>& state = {}, bool jit = true,
                            bool scanPanel = true, std::optional<PowerOn> powerOn = {},
                            AirRoute defaultAir = AirRoute::Direct, DspEngine engine = DspEngine::Original,
                            AudioProcessing processing = defaultAudioProcessing(), bool oversample = false);
    ~StreamingBoard();

    // Audio words use the low 24 bits. Event arrival is the zero-based frame within this block.
    void render(std::span<const Stereo> input, std::span<Stereo> output,
                std::span<TimedControlEvent> events, std::vector<MidiMessage>& reports, bool mirrorMono = false,
                ProcessingMode mode = ProcessingMode::Offline);
    // Transfer ownership of the buffers until finishRender. One render can be outstanding.
    void startRender(RenderBuffers& buffers, bool mirrorMono, ProcessingMode mode);
    void finishRender(RenderBuffers& buffers);
    ProjectState projectState(bool* normalApplication = nullptr, bool usePhysicalRouting = false,
                              bool* canSwitchEngine = nullptr);
    int currentProgram() const;
    const PanelState& panelState() const { return lastPanel; }
    const PanelLayout& panelLayout() const;

private:
    class Worker;
    std::unique_ptr<Worker> worker;
    PanelState lastPanel;
};

} // namespace pod
