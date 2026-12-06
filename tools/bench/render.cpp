// Deterministic offline render for regression and speed checks.
//   kbean_render <firmware.mpf> [seconds=20] [jit=1] [dump.bin]
// Prints an FNV-1a hash of every output word and the wall time. A change that
// must not alter the audio keeps the hash identical; compare jit=1 and jit=0,
// and compare before/after builds.
#include "Firmware.h"
#include "StreamingBoard.h"

#include <juce_core/juce_core.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

using namespace pod;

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

    constexpr std::size_t block = 40; // about 64 host samples at 48 kHz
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
            const double guitar = 0.35 * std::sin(2 * M_PI * 196 * t) + 0.2 * std::sin(2 * M_PI * 392.7 * t) +
                                  0.05 * noiseValue;
            const auto word = std::uint32_t(std::lround(guitar * 0x7fffff)) & 0xffffff;
            input[i] = {word, word};
        }
        board.render(input, output, events, reports, true, StreamingBoard::ProcessingMode::Offline);
        for (const auto& frameWords : output)
            for (auto word : frameWords) {
                hash = (hash ^ (word & 0xffffff)) * 1099511628211ull;
                if (dump) {
                    const unsigned char bytes[3] = {std::uint8_t(word), std::uint8_t(word >> 8), std::uint8_t(word >> 16)};
                    std::fwrite(bytes, 1, 3, dump);
                }
            }
        frame += block;
    }
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("jit=%d frames=%llu hash=%016llx wall=%.0f ms (%.1fx real time)\n", jit, (unsigned long long)total,
                (unsigned long long)hash, ms, seconds * 1000 / ms);
    if (dump)
        std::fclose(dump);
}
