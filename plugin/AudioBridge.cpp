#include "AudioBridge.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <stdexcept>
#include <utility>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace pod {
namespace {

constexpr auto nativeRate = StreamingBoard::sampleRate;
constexpr float oddSlotGain = 16.0f; // The DSP divides this slot by 16 before blending.

std::uint32_t audioWord(float sample) {
    if (!std::isfinite(sample))
        return 0;
    // Round half away from zero, as lround does, without the library call. The scaling by a
    // power of two is exact. So is the sum in double precision, except for values too small
    // to reach one with the half added.
    const float scaled = 0x800000 * std::clamp(sample, -1.0f, 1.0f);
    const auto rounded = static_cast<std::int32_t>(static_cast<double>(scaled) + (scaled < 0 ? -0.5 : 0.5));
    return static_cast<std::uint32_t>(std::min(rounded, 0x7fffff)) & 0xffffff;
}

float audioFloat(std::uint32_t word) {
    const auto signedWord = static_cast<std::int32_t>(word & 0xffffff) - ((word & 0x800000) ? 0x1000000 : 0);
    return static_cast<float>(signedWord) / 0x800000;
}

// The filter kernels. Every output is a sum over its 64 taps that has to be added up in tap
// order, one rounding per tap, to keep the result bit-identical: on its own, an output is one
// long chain of additions that leaves most of the processor idle. The kernels therefore advance
// several outputs together, each along its own chain.
constexpr std::size_t filterTaps = 64;
constexpr std::size_t filterLanes = 6; // Outputs in flight: enough to fill a six-wide pipeline.

#if defined(__SSE2__) || defined(_M_X64)

// One channel. Four taps are multiplied at once and added to the sum one after the other.
void filterMono(const float* const* weights, const float* const* window, float* sums) {
    __m128 sum[filterLanes];
    for (auto& value : sum)
        value = _mm_setzero_ps();
    for (std::size_t tap = 0; tap < filterTaps; tap += 4)
        for (std::size_t lane = 0; lane < filterLanes; ++lane) {
            const auto product = _mm_mul_ps(_mm_loadu_ps(weights[lane] + tap), _mm_loadu_ps(window[lane] + tap));
            const auto bits = _mm_castps_si128(product);
            auto value = sum[lane]; // The sum is the low element.
            value = _mm_add_ss(value, product);
            value = _mm_add_ss(value, _mm_castsi128_ps(_mm_shuffle_epi32(bits, 0x55)));
            value = _mm_add_ss(value, _mm_movehl_ps(product, product));
            value = _mm_add_ss(value, _mm_castsi128_ps(_mm_shuffle_epi32(bits, 0xff)));
            sum[lane] = value;
        }
    for (std::size_t lane = 0; lane < filterLanes; ++lane)
        sums[lane] = _mm_cvtss_f32(sum[lane]);
}

// Two interleaved channels. A register holds two taps of both channels.
void filterStereo(const float* const* weights, const float* const* window, float* sums) {
    __m128 sum[filterLanes];
    for (auto& value : sum)
        value = _mm_setzero_ps();
    for (std::size_t tap = 0; tap < filterTaps; tap += 4)
        for (std::size_t lane = 0; lane < filterLanes; ++lane) {
            const auto weight = _mm_loadu_ps(weights[lane] + tap);
            const auto first = _mm_mul_ps(_mm_unpacklo_ps(weight, weight), _mm_loadu_ps(window[lane] + 2 * tap));
            const auto second = _mm_mul_ps(_mm_unpackhi_ps(weight, weight), _mm_loadu_ps(window[lane] + 2 * tap + 4));
            auto value = sum[lane]; // The sums are the low two elements. The others are not used.
            value = _mm_add_ps(value, first);
            value = _mm_add_ps(value, _mm_movehl_ps(first, first));
            value = _mm_add_ps(value, second);
            value = _mm_add_ps(value, _mm_movehl_ps(second, second));
            sum[lane] = value;
        }
    for (std::size_t lane = 0; lane < filterLanes; ++lane)
        _mm_storel_pi(reinterpret_cast<__m64*>(sums + 2 * lane), sum[lane]);
}

#else

void filterMono(const float* const* weights, const float* const* window, float* sums) {
    float sum[filterLanes]{};
    for (std::size_t tap = 0; tap < filterTaps; ++tap)
        for (std::size_t lane = 0; lane < filterLanes; ++lane)
            sum[lane] += weights[lane][tap] * window[lane][tap];
    for (std::size_t lane = 0; lane < filterLanes; ++lane)
        sums[lane] = sum[lane];
}

void filterStereo(const float* const* weights, const float* const* window, float* sums) {
    float left[filterLanes]{}, right[filterLanes]{};
    for (std::size_t tap = 0; tap < filterTaps; ++tap)
        for (std::size_t lane = 0; lane < filterLanes; ++lane) {
            left[lane] += weights[lane][tap] * window[lane][2 * tap];
            right[lane] += weights[lane][tap] * window[lane][2 * tap + 1];
        }
    for (std::size_t lane = 0; lane < filterLanes; ++lane) {
        sums[2 * lane] = left[lane];
        sums[2 * lane + 1] = right[lane];
    }
}

#endif

} // namespace

void AudioBridge::Converter::prepare(double input, double output, std::size_t channelCount, std::size_t mostInput) {
    static_assert(taps == filterTaps);
    inputRate = input;
    outputRate = output;
    channels = channelCount;
    maximumInput = std::max<std::size_t>(mostInput, 1);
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
        // Room for two calls' worth of input in front of the frames under the filter.
        lineFrames = 2 * maximumInput + taps - 1;
        line.assign(lineFrames * channels, 0.0f);
        const auto mostOutput = static_cast<std::size_t>(std::ceil(maximumInput * outputRate / inputRate)) + 1;
        jobs.reserve(mostOutput);
        results.reserve(mostOutput * channels);
    }
    reset();
}

void AudioBridge::Converter::reset() {
    std::ranges::fill(line, 0.0f);
    newest = lineFrames >= taps - 1 ? lineFrames - (taps - 1) : 0;
    phase = 0;
}

std::span<const float> AudioBridge::Converter::process(std::span<const float> input) {
    if (bypass)
        return input;
    results.clear();
    while (!input.empty()) {
        const auto count = std::min(input.size() / channels, maximumInput);
        convert(input.first(count * channels));
        input = input.subspan(count * channels);
    }
    return results;
}

void AudioBridge::Converter::convert(std::span<const float> input) {
    const auto count = input.size() / channels;
    if (newest < count) {
        // Out of room at the start: the frames still under the filter move back to the end.
        // With small blocks the two ranges overlap, and the frames move towards the end.
        const auto kept = static_cast<std::ptrdiff_t>((taps - 1) * channels);
        const auto from = line.begin() + static_cast<std::ptrdiff_t>(newest * channels);
        std::copy_backward(from, from + kept, line.end());
        newest = lineFrames - (taps - 1);
    }
    jobs.clear();
    for (std::size_t frame = 0; frame < count; ++frame) {
        --newest;
        auto* const slot = line.data() + newest * channels;
        for (std::size_t channel = 0; channel < channels; ++channel)
            slot[channel] = input[frame * channels + channel];
        phase += outputRate;
        while (phase >= inputRate) {
            phase -= inputRate;
            const auto index = static_cast<std::size_t>(phase * phases / outputRate + 0.5);
            jobs.push_back({coefficients[index].data(), slot});
        }
    }

    const auto first = results.size();
    results.resize(first + jobs.size() * channels);
    auto* output = results.data() + first;
    for (std::size_t done = 0; done < jobs.size(); done += filterLanes) {
        // A last, partial group repeats its final output in the unused lanes.
        const auto valid = std::min(filterLanes, jobs.size() - done);
        const float* weights[filterLanes];
        const float* window[filterLanes];
        for (std::size_t lane = 0; lane < filterLanes; ++lane) {
            const auto& job = jobs[done + std::min(lane, valid - 1)];
            weights[lane] = job.weights;
            window[lane] = job.window;
        }
        float sums[2 * filterLanes];
        if (channels == 1)
            filterMono(weights, window, sums);
        else
            filterStereo(weights, window, sums);
        output = std::copy_n(sums, valid * channels, output);
    }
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
    reserveFrames = hostRate == nativeRate ? 0 : static_cast<int>(std::ceil(hostRate / nativeRate)) + 1;
    const auto nativeBlock = static_cast<std::size_t>(std::ceil(maximumBlock * nativeRate / hostRate)) + 1;
    // Both codec slots carry the guitar, so one channel goes to the board's rate. Two come back.
    toNative.prepare(hostRate, nativeRate, 1, static_cast<std::size_t>(maximumBlock));
    toHost.prepare(nativeRate, hostRate, 2, nativeBlock);
    hostInput.reserve(static_cast<std::size_t>(maximumBlock));
    nativeOutput.reserve(2 * nativeBlock);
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

int AudioBridge::latencySamples(DspEngine engine, bool oversample) const {
    const auto added = StreamingBoard::additionalDelayFrames(engine, oversample) * hostRate / nativeRate;
    return reserveFrames + extraLatency() + static_cast<int>(std::lround(added)) +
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
        if ((event.kind == ControlEventKind::PanelAdc || event.kind == ControlEventKind::PanelWheel ||
             event.kind == ControlEventKind::PanelTapPot) &&
            place != queuedPanel.begin()) {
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
    nativeOutput.clear();
    for (const auto& frame : block.output) {
        nativeOutput.push_back(audioFloat(frame[0]));
        nativeOutput.push_back(audioFloat(frame[1]));
    }
    const auto converted = toHost.process(nativeOutput);
    for (std::size_t sample = 0; sample < converted.size(); sample += 2)
        hostOutput.push_back({converted[sample], converted[sample + 1]});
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
        hostInput.clear();
        for (int i = 0; i < count; ++i)
            hostInput.push_back(audio.getSample(0, offset + i) * smoothedInputGain.getNextValue());
        block.input.clear();
        for (const auto guitar : toNative.process(hostInput))
            block.input.push_back({audioWord(guitar), audioWord(guitar * oddSlotGain)});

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
