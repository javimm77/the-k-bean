#include "Firmware.h"

#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cstring>
#include <numeric>
#include <stdexcept>
#include <string_view>

namespace pod {
namespace {

using Byte = std::uint8_t;
using Bytes = Firmware::Bytes;
using View = std::span<const Byte>;

constexpr std::size_t mpfSize = 82'150, armSize = 109'216;
constexpr auto mpfHash = "b5b2fd40a79fdc53cdf417617f2afecf0f8f91adb4fdbe4614728d4bc166f0df";

void check(bool valid, const char* message) {
    if (!valid)
        throw std::runtime_error(message);
}

bool startsWith(View bytes, std::string_view tag) {
    return bytes.size() >= tag.size() && std::memcmp(bytes.data(), tag.data(), tag.size()) == 0;
}

std::uint32_t bigWord(View bytes) {
    std::uint32_t value = 0;
    for (auto byte : bytes)
        value = (value << 8) | byte;
    return value;
}

std::uint32_t littleWord(const Byte* data) {
    return std::uint32_t(data[0]) | (std::uint32_t(data[1]) << 8) |
           (std::uint32_t(data[2]) << 16) | (std::uint32_t(data[3]) << 24);
}

Bytes decodeContainer(View bytes) {
    check(startsWith(bytes, "FORM") && startsWith(bytes.subspan(8), "L6FF") &&
          bigWord(bytes.subspan(4, 4)) == bytes.size() - 8, "Invalid FORM L6FF header");
    constexpr std::array<std::string_view, 3> tags{"HEAD", "dinf", "data"};
    std::array<View, tags.size()> chunks{};
    for (auto remaining = bytes.subspan(12); !remaining.empty();) {
        check(remaining.size() >= 8, "Truncated L6FF chunk header");
        const auto size = bigWord(remaining.subspan(4, 4));
        const auto padded = std::size_t(size) + size % 2;
        const auto tag = std::ranges::find_if(tags, [&](auto candidate) { return startsWith(remaining, candidate); });
        check(size && padded <= remaining.size() - 8 && tag != tags.end(), "Invalid L6FF chunk");
        auto& chunk = chunks[static_cast<std::size_t>(tag - tags.begin())];
        check(chunk.empty(), "Duplicate L6FF chunk");
        chunk = remaining.subspan(8, size);
        remaining = remaining.subspan(8 + padded);
    }
    const auto [head, info, data] = chunks;
    check(head.size() == 0x34 && info.size() == 0x10 && !data.empty(), "Missing L6FF metadata");
    check(bigWord(head.subspan(4, 2)) == 0x0254 && bigWord(info.subspan(4, 2)) == 0x0254,
          "Expected Moto POD firmware version 2.54");
    const auto count = bigWord(head.subspan(16, 4));
    check(count && count <= 200'000 && count == bigWord(info.subspan(12, 4)), "Invalid L6FF payload size");
    juce::MemoryInputStream compressed(data.data(), data.size(), false);
    juce::GZIPDecompressorInputStream decoded(&compressed, false, juce::GZIPDecompressorInputStream::zlibFormat);
    Bytes payload(count);
    check(decoded.read(payload.data(), static_cast<int>(count)) == static_cast<int>(count),
          "Truncated L6FF payload");
    Byte excess{};
    check(decoded.read(&excess, 1) == 0, "L6FF payload exceeds its declared size");
    const auto md5 = juce::MD5(payload.data(), payload.size()).getRawChecksumData();
    check(std::memcmp(head.data() + 20, md5.getData(), md5.getSize()) == 0, "L6FF payload checksum mismatch");
    return payload;
}

Bytes decodeTransport(View sysex) {
    constexpr std::array<Byte, 5> prefix{0xf0, 0, 1, 0x0c, 1};
    constexpr unsigned messageCount = 857;
    Bytes image;
    image.reserve(armSize + 8);
    for (unsigned index = 0; index < messageCount; ++index) {
        const auto end = std::ranges::find(sysex, Byte{0xf7});
        check(end != sysex.end(), "Incomplete SysEx transport");
        const auto frame = sysex.first(static_cast<std::size_t>(end - sysex.begin()));
        sysex = sysex.subspan(frame.size() + 1);
        check(frame.size() >= 7 && std::ranges::equal(frame.first(prefix.size()), prefix) &&
              std::ranges::all_of(frame.subspan(1), [](Byte byte) { return byte < 128; }),
              "Invalid firmware SysEx framing");
        const auto body = frame.subspan(prefix.size());
        const auto sequence = index % 128;
        check(body[1] == sequence, "Invalid firmware SysEx sequence");
        if (index == 0 || index >= messageCount - 2) {
            const auto command = index == 0 ? 0x5a : index == messageCount - 2 ? 0x5c : 0x5d;
            check(body.size() == 2 && body[0] == command, "Invalid firmware SysEx boundary command");
            continue;
        }
        check(body.size() >= 5 && body[0] == 0x5b, "Invalid firmware SysEx data command");
        const auto count = std::size_t(body[2]) + 1;
        const auto packed = body.subspan(3, body.size() - 4);
        check((index == messageCount - 3 || count == 128) && packed.size() == count + (count + 6) / 7,
              "Invalid firmware SysEx packed size");
        check((std::accumulate(packed.begin(), packed.end(), unsigned(body[2])) & 127) == body.back(),
              "Firmware SysEx checksum mismatch");
        for (std::size_t offset = 0; offset < packed.size(); offset += 8) {
            const auto lows = packed.subspan(offset + 1, std::min<std::size_t>(7, packed.size() - offset - 1));
            const auto mask = packed[offset];
            check(!(mask & ((1u << (7 - lows.size())) - 1)), "Invalid firmware SysEx padding");
            for (std::size_t i = 0; i < lows.size(); ++i)
                image.push_back(static_cast<Byte>(lows[i] | (((mask >> (6 - i)) & 1) << 7)));
        }
    }
    check(sysex.empty() && image.size() == armSize + 8, "Invalid firmware image length");
    return image;
}

} // namespace

Firmware Firmware::read(const juce::File& file) {
    check(file.existsAsFile(), "The firmware file was not found");
    check(file.getSize() == static_cast<juce::int64>(mpfSize), "Expected a Moto POD 2.54 MPF of 82,150 bytes");
    juce::MemoryBlock mpf;
    check(file.loadFileAsData(mpf) && mpf.getSize() == mpfSize, "Could not read the firmware file");
    check(juce::SHA256(mpf).toHexString() == mpfHash, "The file does not match Moto POD firmware 2.54");

    Firmware firmware;
    firmware.sysex = decodeContainer({static_cast<const Byte*>(mpf.getData()), mpf.getSize()});
    firmware.image = decodeTransport(firmware.sysex);
    const auto body = View(firmware.image).subspan(8);
    check(littleWord(firmware.image.data() + 4) == body.size() && !(body.size() % 4), "Invalid ARM image header");
    std::uint32_t checksum = 0;
    for (std::size_t offset = 0; offset < body.size(); offset += 4)
        checksum += littleWord(body.data() + offset);
    check(checksum == littleWord(firmware.image.data()), "ARM image checksum mismatch");
    firmware.arm.assign(body.begin(), body.end());

    constexpr unsigned armBase = 0x80009000;
    constexpr std::array offsets{0x80021363u, 0x8002138au, 0x80022278u, 0x800226c2u, 0x80022bc6u};
    for (std::size_t i = 0; i < firmware.dsp.size(); ++i) {
        const auto stream = body.subspan(offsets[i] - armBase, offsets[i + 1] - offsets[i]);
        const auto count = bigWord(stream.first(3));
        check(count >= 2 && (count + 1) * 3 == stream.size() &&
              bigWord(stream.subspan(3, 3)) == count - 2 && !bigWord(stream.subspan(6, 3)),
              "Invalid embedded DSP upload header");
        firmware.dsp[i].assign(stream.begin() + 9, stream.end());
    }
    return firmware;
}

} // namespace pod
