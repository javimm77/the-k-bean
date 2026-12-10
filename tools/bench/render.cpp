// Deterministic offline render for regression and speed checks.
//   kbean_render <firmware.mpf> [seconds=20] [jit=1] [dump.bin]
// Prints an FNV-1a hash of every output word and the wall time. A change that
// must not alter the audio keeps the hash identical; compare jit=1 and jit=0,
// and compare before/after builds.
#include "Firmware.h"
#include "StreamingBoard.h"

#include <juce_core/juce_core.h>

#include <chrono>
#include <cstdlib>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

using namespace pod;

constexpr double pi = 3.141592653589793238462643383279502884;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s firmware.mpf [seconds] [jit] [dump.bin]\n", argv[0]);
        return 2;
    }
    const double seconds = argc > 2 ? std::atof(argv[2]) : 20;
    const bool jit = argc > 3 ? std::atoi(argv[3]) != 0 : true;
    std::FILE* dump = argc > 4 ? std::fopen(argv[4], "wb") : nullptr;

    auto firmware = Firmware::read(juce::File(argv[1]));
    auto image = std::make_shared<const Firmware::Bytes>(std::move(firmware.arm));
    StreamingBoard board(image, {}, jit, true, StreamingBoard::PowerOn{});

    // KBEAN_BLOCK=<board frames> overrides the block size (125 = a 192-sample host block at 48 kHz);
    // KBEAN_PACE=1 sleeps to each block's real-time deadline, like a DAW, and reports CPU load.
    const std::size_t block = std::getenv("KBEAN_BLOCK") ? std::size_t(std::atoi(std::getenv("KBEAN_BLOCK"))) : 40;
    const bool pace = std::getenv("KBEAN_PACE") && std::getenv("KBEAN_PACE")[0] == '1';
    const auto processCpuNow = [] {
#ifdef _WIN32
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user))
            return std::uint64_t{0};
        ULARGE_INTEGER kernelTime{};
        kernelTime.LowPart = kernel.dwLowDateTime;
        kernelTime.HighPart = kernel.dwHighDateTime;
        ULARGE_INTEGER userTime{};
        userTime.LowPart = user.dwLowDateTime;
        userTime.HighPart = user.dwHighDateTime;
        return (kernelTime.QuadPart + userTime.QuadPart) * 100;
#elif defined(__APPLE__)
        return clock_gettime_nsec_np(CLOCK_PROCESS_CPUTIME_ID);
#else
        timespec value{};
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &value);
        return static_cast<std::uint64_t>(value.tv_sec) * 1'000'000'000ull +
               static_cast<std::uint64_t>(value.tv_nsec);
#endif
    };
    const auto threadCpuNow = [] {
#ifdef _WIN32
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user))
            return std::uint64_t{0};
        ULARGE_INTEGER kernelTime{};
        kernelTime.LowPart = kernel.dwLowDateTime;
        kernelTime.HighPart = kernel.dwHighDateTime;
        ULARGE_INTEGER userTime{};
        userTime.LowPart = user.dwLowDateTime;
        userTime.HighPart = user.dwHighDateTime;
        return (kernelTime.QuadPart + userTime.QuadPart) * 100;
#elif defined(__APPLE__)
        return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
#else
        timespec value{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value);
        return static_cast<std::uint64_t>(value.tv_sec) * 1'000'000'000ull +
               static_cast<std::uint64_t>(value.tv_nsec);
#endif
    };
    const auto cpuStart = processCpuNow();
    std::uint64_t renderNs = 0, renders = 0;
    const auto mainStart = threadCpuNow();
    const std::uint64_t total = static_cast<std::uint64_t>(seconds * StreamingBoard::sampleRate);
    std::vector<StreamingBoard::Stereo> input(block), output(block);
    std::vector<TimedControlEvent> events;
    std::vector<StreamingBoard::MidiMessage> reports;
    std::uint64_t hash = 1469598103934665603ull, noise = 12345;
    std::uint64_t frame = 0, nextProgram = 0;
    unsigned program = 0;
    const auto start = std::chrono::steady_clock::now();
    while (frame < total) {
        events.clear();
        // Change program twice a second and sweep controllers inside each.
        if (frame >= nextProgram) {
            events.push_back({0, ControlEventKind::ProgramChange, std::uint8_t(program++ % 36), 0,
                              StreamingBoard::localMidiChannel});
            nextProgram = frame + StreamingBoard::sampleRate / 2;
        } else if (frame % 3000 < block) {
            const auto step = frame / 3000;
            std::uint64_t arrival = 0;
            for (auto cc : {1, 4, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27})
                events.push_back({arrival++ * 2, ControlEventKind::ControlChange, std::uint8_t(cc),
                                  std::uint16_t((step * 37 + cc * 11) % 128), StreamingBoard::localMidiChannel});
        }
        for (std::size_t i = 0; i < block; ++i) {
            const double t = double(frame + i) / StreamingBoard::sampleRate;
            noise = noise * 6364136223846793005ull + 1442695040888963407ull;
            const double noiseValue = double(std::int64_t(noise >> 40) - (1 << 23)) / (1 << 23);
            const double guitar = 0.35 * std::sin(2.0 * pi * 196 * t) + 0.2 * std::sin(2.0 * pi * 392.7 * t) +
                                  0.05 * noiseValue;
            const auto word = std::uint32_t(std::lround(guitar * 0x7fffff)) & 0xffffff;
            input[i] = {word, word};
        }
        const auto renderStart = std::chrono::steady_clock::now();
        board.render(input, output, events, reports, true,
                     pace ? StreamingBoard::ProcessingMode::Realtime : StreamingBoard::ProcessingMode::Offline);
        renderNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - renderStart).count();
        ++renders;
        for (const auto& frameWords : output)
            for (auto word : frameWords) {
                hash = (hash ^ (word & 0xffffff)) * 1099511628211ull;
                if (dump) {
                    const unsigned char bytes[3] = {std::uint8_t(word), std::uint8_t(word >> 8), std::uint8_t(word >> 16)};
                    std::fwrite(bytes, 1, 3, dump);
                }
            }
        frame += block;
        if (pace && std::getenv("KBEAN_SPIN")) {
            const auto deadline = start + std::chrono::nanoseconds(frame * 1'000'000'000ull /
                                                                  StreamingBoard::sampleRate);
            while (std::chrono::steady_clock::now() < deadline) {}
        } else if (pace)
            std::this_thread::sleep_until(start + std::chrono::nanoseconds(frame * 1'000'000'000ull /
                                                                          StreamingBoard::sampleRate));
    }
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("jit=%d frames=%llu hash=%016llx wall=%.0f ms (%.1fx real time)\n", jit, (unsigned long long)total,
                (unsigned long long)hash, ms, seconds * 1000 / ms);
    if (pace) {
        const auto process = processCpuNow() - cpuStart, mainCpu = threadCpuNow() - mainStart;
        std::printf("render call: mean %.0f us per block\n", renderNs / 1e3 / renders);
        std::printf("paced: block=%zu process CPU %.1f%% of one core, worker only %.1f%%\n", block,
                    100.0 * process / 1e6 / ms, 100.0 * (process - mainCpu) / 1e6 / ms);
    }
    if (dump)
        std::fclose(dump);
}
