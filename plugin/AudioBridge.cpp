#include "AudioBridge.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace pod {
namespace {

constexpr auto nativeRate = StreamingBoard::sampleRate;
constexpr float oddSlotGain = 16.0f; // The DSP divides this slot by 16 before blending.

std::uint32_t audioWord(float sample) {
    if (!std::isfinite(sample))
        return 0;
    const auto scaled = std::lround(0x800000 * std::clamp(sample, -1.0f, 1.0f));
    return static_cast<std::uint32_t>(std::min(scaled, 0x7fffffL)) & 0xffffff;
}

float audioFloat(std::uint32_t word) {
    const auto signedWord = static_cast<std::int32_t>(word & 0xffffff) - ((word & 0x800000) ? 0x1000000 : 0);
    return static_cast<float>(signedWord) / 0x800000;
}

} // namespace

void AudioBridge::Converter::prepare(double input, double output) {
    inputRate = input;
    outputRate = output;
    bypass = inputRate == outputRate;
    if (!bypass) {
        coefficients.resize(phases + 1);
        const auto cutoff = 0.92 * std::min(1.0, outputRate / inputRate);
        for (std::size_t i = 0; i <= phases; ++i) {
            const auto age = static_cast<double>(i) / phases;
            auto& weights = coefficients[i];
            double sum = 0;
            for (std::size_t tap = 0; tap < taps; ++tap) {
                const auto x = static_cast<double>(tap) - filterDelay - age;
                const auto angle = std::numbers::pi * cutoff * x;
                const auto sinc = angle == 0 ? 1.0 : std::sin(angle) / angle;
                const auto window = std::abs(x) >= taps / 2 ? 0.0 : 0.5 + 0.5 * std::cos(2 * std::numbers::pi * x / taps);
                weights[tap] = static_cast<float>(cutoff * sinc * window);
                sum += weights[tap];
            }
            for (auto& weight : weights)
                weight = static_cast<float>(weight / sum);
        }
    }
    reset();
}

void AudioBridge::Converter::reset() {
    history = {};
    phase = 0;
    head = 0;
}

void AudioBridge::prepare(double rate, int blockSize, float inputGain, float outputGain) {
    // Keep scheduled edges when a host reconfigures an existing audio stream.
    auto panel = std::move(queuedPanel);
    const auto rebase = [origin = nativeFrame](std::uint64_t time) { return time > origin ? time - origin : 0; };
    auto edges = nextDigitalEdge;
    for (auto& edge : edges)
        edge = rebase(edge);
    const auto motion = rebase(panelMotionAfter);
    for (auto& event : panel)
        event.arrival = rebase(event.arrival);
    hostRate = rate > 0 ? rate : nativeRate;
    maximumBlock = std::max(1, blockSize);
    smoothedInputGain.reset(hostRate, 0.01);
    smoothedOutputGain.reset(hostRate, 0.01);
    toNative.prepare(hostRate, nativeRate);
    toHost.prepare(nativeRate, hostRate);
    reserveFrames = hostRate == nativeRate ? 0 : static_cast<int>(std::ceil(hostRate / nativeRate)) + 1;
    const auto nativeBlock = static_cast<std::size_t>(std::ceil(maximumBlock * nativeRate / hostRate)) + 1;
    block.input.reserve(nativeBlock);
    block.output.reserve(nativeBlock);
    hostOutput.reserve(2 * static_cast<std::size_t>(maximumBlock) + 2 * reserveFrames);
    block.events.reserve(64);
    block.reports.reserve(64);
    reset(inputGain, outputGain);
    queuedPanel = std::move(panel);
    nextDigitalEdge = edges;
    panelMotionAfter = motion;
}

void AudioBridge::reset(float inputGain, float outputGain) {
    toNative.reset();
    toHost.reset();
    smoothedInputGain.setCurrentAndTargetValue(inputGain);
    smoothedOutputGain.setCurrentAndTargetValue(outputGain);
    hostOutput.assign(reserveFrames + extraLatency(), Frame{});
    hostFrame = nativeFrame = 0;
    queuedControls.clear();
    queuedPanel.clear();
    nextDigitalEdge.fill(0);
    panelMotionAfter = 0;
    queuedReports.clear();
}

void AudioBridge::discardRender(StreamingBoard* board) {
    if (std::exchange(bufferedStart, {}).has_value() && board) {
        try {
            board->finishRender(block);
        } catch (const std::exception&) {
            // A failed board owns the abandoned buffers until the worker stops.
        }
    }
}

void AudioBridge::setBuffered(StreamingBoard* board, bool enabled) {
    if (enabled == buffered)
        return;
    if (board)
        finishBufferedRender(*board);
    if (enabled) {
        hostOutput.insert(hostOutput.begin(), maximumBlock, Frame{});
        for (auto& message : queuedReports)
            message.frame += maximumBlock;
    } else {
        const auto count = std::min<std::size_t>(hostOutput.size(), maximumBlock);
        hostOutput.erase(hostOutput.begin(), hostOutput.begin() + count);
        while (!queuedReports.empty() && queuedReports.front().frame < hostFrame + count)
            queuedReports.pop_front();
        for (auto& message : queuedReports)
            message.frame -= count;
    }
    buffered = enabled;
}

int AudioBridge::latencySamples() const {
    return reserveFrames + extraLatency() +
           static_cast<int>(std::lround(toNative.delay() + toHost.delay() * hostRate / nativeRate));
}

std::uint64_t AudioBridge::toNativeFrame(int position) const {
    return static_cast<std::uint64_t>(std::ceil((hostFrame + position + toNative.delay()) * (nativeRate / hostRate)));
}

void AudioBridge::queueMidi(const juce::MidiBuffer& input, int hostProgram) {
    using enum ControlEventKind;
    if (hostProgram >= 0)
        queuedControls.push_back({toNativeFrame(0), ProgramChange, static_cast<std::uint8_t>(hostProgram),
                                  0, StreamingBoard::localMidiChannel});
    for (const auto message : input) {
        const auto tick = toNativeFrame(std::max(0, message.samplePosition));
        const auto status = message.data[0];
        const auto channel = static_cast<std::uint8_t>(status & 15);
        if (message.numBytes == 3 && (status & 0xf0) == 0xb0)
            queuedControls.push_back({tick, ControlChange, message.data[1], message.data[2], channel});
        else if (message.numBytes == 2 && (status & 0xf0) == 0xc0)
            queuedControls.push_back({tick, ProgramChange, message.data[1], 0, channel});
        else if (message.numBytes >= 2 && status == 0xf0 && unsigned(message.numBytes) <= HeadlessArm::sysexBankSize)
            queuedControls.push_back({tick, SystemExclusive, 0, 0, 0,
                                      {message.data, message.data + message.numBytes}});
    }
}

void AudioBridge::queuePanel(std::span<const TimedControlEvent> events) {
    // Keep fast clicks visible to the firmware scanner. The board owns debounce and repeat.
    constexpr auto stableFrames = 4 * nativeRate / 100 + 1;
    for (auto event : events) {
        event.arrival = toNativeFrame(0);
        if (event.kind == ControlEventKind::PanelDigitalBit && event.number >= 4) {
            auto& next = nextDigitalEdge[event.number];
            event.arrival = std::max(event.arrival, next);
            next = event.arrival + stableFrames;
            if (event.number == 4 || event.number == 5 || event.number == 6)
                panelMotionAfter = next;
        } else {
            event.arrival = std::max(event.arrival, panelMotionAfter);
        }
        const auto place = std::ranges::upper_bound(queuedPanel, event.arrival, {}, &TimedControlEvent::arrival);
        if (event.kind == ControlEventKind::PanelAdc && place != queuedPanel.begin()) {
            auto& previous = *std::prev(place);
            if (previous.kind == event.kind && previous.number == event.number && previous.arrival == event.arrival) {
                previous.value = event.value;
                continue;
            }
        }
        queuedPanel.insert(place, std::move(event));
    }
}

void AudioBridge::collectRender(std::uint64_t startFrame) {
    for (const auto& frame : block.output)
        toHost.push({audioFloat(frame[0]), audioFloat(frame[1])},
                    [&](Frame sample) { hostOutput.push_back(sample); });
    for (auto& message : block.reports) {
        message.frame = reserveFrames + extraLatency() + static_cast<std::size_t>(std::ceil(
            (startFrame + message.frame + toHost.delay()) * (hostRate / nativeRate)));
        queuedReports.push_back(std::move(message));
    }
}

bool AudioBridge::finishBufferedRender(StreamingBoard& board) {
    if (!bufferedStart)
        return false;
    board.finishRender(block);
    const auto start = *bufferedStart;
    bufferedStart.reset();
    collectRender(start);
    return board.panelState().inputClipped;
}

bool AudioBridge::process(StreamingBoard& board, juce::AudioBuffer<float>& audio,
                          juce::MidiBuffer& midi, std::span<const TimedControlEvent> panel, int hostProgram,
                          float inputGain, float outputGain, StreamingBoard::ProcessingMode mode) {
    smoothedInputGain.setTargetValue(inputGain);
    smoothedOutputGain.setTargetValue(outputGain);
    queueMidi(midi, hostProgram);
    queuePanel(panel);
    midi.clear();
    bool inputClipped = false;
    for (int offset = 0; offset < audio.getNumSamples();) {
        const auto count = std::min(maximumBlock, audio.getNumSamples() - offset);
        inputClipped |= finishBufferedRender(board);
        block.input.clear();
        for (int i = 0; i < count; ++i) {
            const auto guitar = audio.getSample(0, offset + i) * smoothedInputGain.getNextValue();
            toNative.push({guitar, guitar}, [&](Frame frame) {
                block.input.push_back({audioWord(frame[0]), audioWord(frame[1] * oddSlotGain)});
            });
        }

        const auto nativeEnd = nativeFrame + block.input.size();
        block.events.clear();
        while (!queuedControls.empty() || !queuedPanel.empty()) {
            const auto preferPanel = !queuedPanel.empty() &&
                (queuedControls.empty() || queuedPanel.front().arrival < queuedControls.front().arrival);
            auto& queue = preferPanel ? queuedPanel : queuedControls;
            auto& event = queue.front();
            if (event.arrival >= nativeEnd)
                break;
            event.arrival = std::max(event.arrival, nativeFrame) - nativeFrame;
            block.events.push_back(std::move(event));
            queue.pop_front();
        }
        if (!block.input.empty()) {
            block.output.resize(block.input.size());
            if (buffered) {
                board.startRender(block, true, mode);
                bufferedStart = nativeFrame;
            } else {
                board.render(block.input, block.output, block.events, block.reports, true, mode);
                inputClipped |= board.panelState().inputClipped;
                collectRender(nativeFrame);
            }
        }
        if (hostOutput.size() < static_cast<std::size_t>(count))
            throw std::runtime_error("POD rate converter produced an incomplete host block");
        auto* left = audio.getWritePointer(0, offset);
        auto* right = audio.getWritePointer(1, offset);
        for (int i = 0; i < count; ++i) {
            const auto gain = smoothedOutputGain.getNextValue();
            left[i] = hostOutput[i][0] * gain;
            right[i] = hostOutput[i][1] * gain;
        }
        hostOutput.erase(hostOutput.begin(), hostOutput.begin() + count);
        const auto hostEnd = hostFrame + count;
        while (!queuedReports.empty() && queuedReports.front().frame < hostEnd) {
            const auto& message = queuedReports.front();
            midi.addEvent(message.bytes.data(), static_cast<int>(message.bytes.size()),
                          offset + static_cast<int>(std::max<std::uint64_t>(hostFrame, message.frame) - hostFrame));
            queuedReports.pop_front();
        }
        hostFrame = hostEnd;
        nativeFrame = nativeEnd;
        offset += count;
    }
    return inputClipped;
}

} // namespace pod
