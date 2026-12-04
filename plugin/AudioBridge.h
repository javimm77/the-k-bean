#pragma once

#include "StreamingBoard.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <deque>
#include <optional>

namespace pod {

class AudioBridge {
public:
    void prepare(double hostRate, int maximumBlock, float inputGain, float outputGain);
    void reset(float inputGain, float outputGain);
    void discardRender(StreamingBoard* board);
    void setBuffered(StreamingBoard* board, bool enabled);
    int latencySamples() const;
    bool process(StreamingBoard& board, juce::AudioBuffer<float>& audio,
                 juce::MidiBuffer& midi, std::span<const TimedControlEvent> panel, int hostProgram,
                 float inputGain, float outputGain, StreamingBoard::ProcessingMode mode);

private:
    using Frame = std::array<float, 2>;

    class Converter {
    public:
        void prepare(double inputRate, double outputRate);
        void reset();
        unsigned delay() const { return bypass ? 0u : filterDelay; }

        template<class Sink>
        void push(Frame input, Sink&& sink) {
            if (bypass) {
                sink(input);
                return;
            }
            head = (head + taps - 1) % taps;
            history[head] = input;
            phase += outputRate;
            while (phase >= inputRate) {
                phase -= inputRate;
                const auto index = static_cast<std::size_t>(phase * phases / outputRate + 0.5);
                const auto& weights = coefficients[index];
                Frame sample{};
                for (std::size_t tap = 0; tap < taps; ++tap) {
                    const auto& frame = history[(head + tap) % taps];
                    sample[0] += weights[tap] * frame[0];
                    sample[1] += weights[tap] * frame[1];
                }
                sink(sample);
            }
        }

    private:
        static constexpr std::size_t taps = 64, phases = 256;
        static constexpr unsigned filterDelay = taps / 2;
        std::vector<std::array<float, taps>> coefficients;
        std::array<Frame, taps> history{};
        std::size_t head = 0;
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
    std::vector<Frame> hostOutput;
    std::deque<TimedControlEvent> queuedControls;
    std::deque<TimedControlEvent> queuedPanel;
    std::array<std::uint64_t, 12> nextDigitalEdge{};
    std::uint64_t panelMotionAfter = 0;
    std::deque<StreamingBoard::MidiMessage> queuedReports;
};

} // namespace pod
