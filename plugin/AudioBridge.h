#pragma once

#include "StreamingBoard.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <deque>
#include <optional>
#include <span>
#include <vector>

namespace pod {

class AudioBridge {
public:
    void prepare(double hostRate, int maximumBlock, float inputGain, float outputGain);
    void reset(float inputGain, float outputGain);
    void discardRender(StreamingBoard* board);
    void setBuffered(StreamingBoard* board, bool enabled);
    int latencySamples(DspEngine engine, bool oversample) const;
    bool process(StreamingBoard& board, juce::AudioBuffer<float>& audio,
                 juce::MidiBuffer& midi, std::span<const TimedControlEvent> panel, int hostProgram,
                 float inputGain, float outputGain, StreamingBoard::ProcessingMode mode);

private:
    using Frame = std::array<float, 2>;

    // A 64-tap windowed-sinc resampler for one or two channels.
    class Converter {
    public:
        // maximumInput is the most frames one process call is expected to receive.
        void prepare(double inputRate, double outputRate, std::size_t channels, std::size_t maximumInput);
        void reset();
        unsigned delay() const { return bypass ? 0u : filterDelay; }

        // Takes the next input frames, interleaved, and returns the output frames they
        // complete, interleaved. The result is valid until the next call.
        std::span<const float> process(std::span<const float> input);

    private:
        static constexpr std::size_t taps = 64, phases = 256;
        static constexpr unsigned filterDelay = taps / 2;
        // One output frame: its filter phase and the input frames under the filter, newest first.
        struct Job {
            const float* weights;
            const float* window;
        };

        void convert(std::span<const float> input);

        std::vector<std::array<float, taps>> coefficients;
        // The latest input frames, newest first. They are written downwards from the end, and
        // the frames still under the filter move back there when the start is reached.
        std::vector<float> line;
        std::size_t newest = 0, lineFrames = 0, maximumInput = 1, channels = 1;
        std::vector<Job> jobs;
        std::vector<float> results;
        double inputRate = 0, outputRate = 0, phase = 0;
        bool bypass = true;
    };

    void queueMidi(const juce::MidiBuffer& input, int hostProgram);
    void queuePanel(std::span<const TimedControlEvent> panel);
    std::uint64_t toNativeFrame(int position) const;
    void collectRender(std::uint64_t startFrame);
    bool finishBufferedRender(StreamingBoard& board);
    int extraLatency() const { return buffered ? maximumBlock : 0; }

    Converter toNative, toHost;
    juce::SmoothedValue<float> smoothedInputGain{1.0f}, smoothedOutputGain{1.0f};
    double hostRate = StreamingBoard::sampleRate;
    int maximumBlock = 1, reserveFrames = 0;
    bool buffered = false;
    std::uint64_t hostFrame = 0, nativeFrame = 0;
    std::optional<std::uint64_t> bufferedStart;
    StreamingBoard::RenderBuffers block;
    std::vector<float> hostInput, nativeOutput; // One block on its way into and out of the converters.
    std::vector<Frame> hostOutput;
    std::deque<TimedControlEvent> queuedControls;
    std::deque<TimedControlEvent> queuedPanel;
    std::array<std::uint64_t, 12> nextDigitalEdge{};
    std::uint64_t panelMotionAfter = 0;
    std::deque<StreamingBoard::MidiMessage> queuedReports;
};

} // namespace pod
