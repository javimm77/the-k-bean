#include "headless_arm.h"

#include <algorithm>

namespace pod {
namespace {

constexpr std::uint32_t handler = 0x800196fc, inputScratch = 0x40003240;
constexpr std::uint32_t appState = 0x400023ca, appCallback = 0x4000209c, appPhase = 0x400020a0;
constexpr std::uint32_t initialized = 0x40002408, testFirstInput = 0x40002409;
constexpr std::uint32_t selected = 0x40002194, tapCount = 0x40002198, running = 0x4000219c;
constexpr std::uint32_t results = 0x400021a0, testTicks = 0x400021c4;
constexpr std::uint32_t flashCursor = 0x400021c8, ramCursor = 0x400021cc, flashReadback = 0x4000240c;
constexpr std::uint32_t ledIndex = 0x400021d0, ledDwell = 0x400021d4;
constexpr std::uint32_t midiLooped = 0x4000240b, buttonsLit = 0x4000240d;
constexpr std::uint32_t midiStaging = 0x40001f94;
constexpr unsigned tap = 0x15, save = 0x14, previous = 2, next = 3, periodic = 0x16;
constexpr unsigned pressed = 5, released = 6;
constexpr unsigned failed = 2, passed = 3;
constexpr std::array<std::uint8_t, 5> sysexPrefix{0xf0, 0, 1, 0x0c, 1};

} // namespace

bool HeadlessArm::serviceActive() {
    return !normalReached && load(appState, 1) == 1;
}

bool HeadlessArm::isServiceEntry(std::span<const std::uint8_t> message) {
    constexpr std::array<std::uint8_t, 7> entry{0xf0, 0, 1, 0x0c, 1, 0x20, 0xf7};
    return std::ranges::equal(message, entry);
}

void HeadlessArm::enterService(std::span<const std::uint8_t> message) {
    if (cpu) {
        stageServiceExclusive(message);
        call(0x80018478, {inputScratch});
    } else {
        store(appState, 1, 1);
        store(appCallback, load(0x8001ce20), 4);
        store(appPhase, 0, 4);
        store(0x400023e6, 0, 1);
        const auto displayTicks = refreshNativeNormalDisplay();
        store(0x400023f1, 1, 1);
        store(0x400022df, 0, 1);
        store(0x400022e4, 1, 1);
        const auto manual = load(0x40000a7a, 1) != 0;
        advance(cycle + 337 + displayTicks + setPanelLed(7, 0) - 33 * manual);
    }
    normalReached = load(appState, 1) != 1;
}

void HeadlessArm::initializeService() {
    const bool live = load(0x400005c8) == 1;
    if (cpu) {
        if (live) {
            // The first service callback reaches the initializer before processing its input.
            advance(cycle + 9);
            call(0x80018fa4, {}, 4'000'000);
        } else {
            call(handler, {reg(ArmRegister::R0)}, 4'000'000);
        }
        clock->synchronize(cycle);
        return;
    }

    store(appState, 1, 1);
    store(appCallback, load(0x8001ce20), 4);
    store(appPhase, 1, 4);
    if (!live)
        store(0x400023cd, 1, 1);
    store(initialized, 1, 1);
    setServiceIndicators(false);
    pins[0] |= 1u << 10;
    advance(cycle + (live ? 615 : 623));
    gpioWrite(0xe0028024, 1u << 16);
    clockedDspUpload(2, 180'447);
    for (unsigned test = 0; test < 9; ++test)
        store(results + 4 * test, 0, 4);
    for (unsigned test = 0; test < 2; ++test) {
        auto result = serviceMemoryTest(test, true);
        while (!result)
            result = serviceMemoryTest(test, false);
        store(results + 4 * test, result, 4);
    }
    refreshServiceResult();
    // Both the builder and sender inspect the cursor if staging was used before.
    const auto stagingTicks = 12 * (load(midiStaging) != 0);
    serviceReply(std::array<std::uint8_t, 2>{0x22, 1});
    store(tapCount, !live, 4);
    store(running, 0, 4);
    if (!live)
        store(testTicks, 1, 4);
    // The full SRAM pass and the scratch-sector erase, program and readback
    // run inside 0x80018fa4. This uses the reference's functional NOR timing.
    advance(cycle + (live ? 427'409 + stagingTicks : 427'638));
    clock->synchronize(cycle);
}

unsigned HeadlessArm::serviceMemoryTest(unsigned test, bool first) {
    if (!test) {
        if (first)
            store(ramCursor, 0, 4);
        auto offset = load(ramCursor);
        for (unsigned i = 0; i < 8 && offset < nativeSram->size(); ++i, offset += 4) {
            const auto address = 0x40000000 + offset;
            const auto original = load(address);
            bool good = true;
            for (const auto pattern : {0xaaaaaaaau, 0x55555555u}) {
                store(address, pattern, 4);
                good &= load(address) == pattern;
            }
            store(address, original, 4);
            if (!good || load(address) != original)
                return failed;
        }
        store(ramCursor, offset, 4);
        return offset == nativeSram->size() ? passed : 0;
    }

    if (first) {
        diagnosticFlash.fill(0xff);
        store(flashCursor, 0, 4);
        store(flashReadback, 0, 1);
        return 0;
    }
    const auto offset = load(flashCursor);
    const bool reading = load(flashReadback, 1);
    if (offset == diagnosticFlash.size())
        return passed;
    for (unsigned i = offset; i < offset + 16; ++i) {
        const auto expected = static_cast<std::uint8_t>(i);
        if (reading) {
            if (diagnosticFlash[i] != expected)
                return failed;
        } else {
            diagnosticFlash[i] &= expected;
        }
    }
    const bool startReadback = !reading && offset + 16 == diagnosticFlash.size();
    if (startReadback)
        store(flashReadback, 1, 1);
    store(flashCursor, startReadback ? 0 : offset + 16, 4);
    return 0;
}

void HeadlessArm::refreshServiceResult() {
    const auto test = load(selected);
    const auto result = load(results + test * 4);
    constexpr std::array labels{' ', ' ', 'F', 'P'};
    setPanelCharacter(0, 't');
    setPanelCharacter(1, '0' + test);
    setPanelCharacter(2, labels[result]);
    setPanelLed(1, 0);
}

void HeadlessArm::setServiceIndicators(bool on) {
    for (unsigned led = 0; led < 11; ++led)
        setPanelLed(led, on);
}

void HeadlessArm::startServiceTest(unsigned test) {
    store(selected, test, 4);
    store(testTicks, 0, 4);
    store(running, test + 1, 4);
    store(results + 4 * test, 1, 4);
    refreshServiceResult();
    setPanelLed(1, 1);
    store(testFirstInput, 1, 1);
}

void HeadlessArm::finishServiceTest(unsigned result) {
    store(results + load(selected) * 4, result, 4);
    setServiceIndicators(false);
    store(running, 0, 4);
    refreshServiceResult();
}

void HeadlessArm::serviceLedTest(unsigned id, unsigned action, bool first) {
    if (first) {
        store(ledIndex, 0, 4);
        store(ledDwell, 0, 4);
    }
    if (id == tap && action == pressed) {
        finishServiceTest(failed);
        return;
    }
    if (const auto dwell = load(ledDwell)) {
        if (id == periodic)
            store(ledDwell, dwell - 1, 4);
        return;
    }
    setServiceIndicators(false);
    const auto index = load(ledIndex);
    if (index == 12) {
        finishServiceTest(passed);
        return;
    }
    const auto led = load(0x400000f0 + index, 1);
    store(ledIndex, index + 1, 4);
    store(ledDwell, led == 11 ? 500 : 100, 4);
    for (unsigned digit = 0; digit < 3; ++digit)
        setPanelCharacter(digit, led == 11 ? '8' : ' ');
    if (led == 11)
        setServiceIndicators(true);
    else
        setPanelLed(led, 1);
    if (led == 0 || led == 4 || led == 1)
        setPanelCharacter(led == 0 ? 0 : led == 4 ? 1 : 2, '8');
}

void HeadlessArm::servicePanelTest(unsigned test, unsigned id, unsigned source, unsigned action, unsigned value, bool first) {
    constexpr std::array masks{0xffffu, 0x0fu, 0xffu, 0xffffu};
    const auto maskAddress = 0x400021dc + 4 * (test - 3);
    if (first) {
        store(maskAddress, masks[test - 3], 4);
        for (unsigned digit = 0; digit < 3; ++digit)
            setPanelCharacter(digit, ' ');
        if (test == 3) {
            setServiceIndicators(false);
            store(buttonsLit, 0, 1);
        }
    }
    unsigned bit = 0;
    const auto display = [this](char firstChar, char second, char third) {
        setPanelCharacter(0, firstChar);
        setPanelCharacter(1, second);
        setPanelCharacter(2, third);
    };
    if (test == 3 && source == 2) {
        struct Button { unsigned id, bit, led; };
        constexpr std::array buttons{
            Button{next, 14, 9}, Button{0x0d, 2, 2}, Button{0x0f, 4, 3}, Button{save, 8, 6},
            Button{previous, 0, 10}, Button{0x18, 12, 8}, Button{0x12, 6, 5}, Button{tap, 10, 7},
        };
        const auto button = std::ranges::find(buttons, id, &Button::id);
        if (button != buttons.end()) {
            const auto index = button - buttons.begin();
            bit = 1u << (button->bit + (action == released));
            if (action != released) {
                const auto indicator = 1u << index;
                const auto state = load(buttonsLit, 1) ^ indicator;
                store(buttonsLit, state, 1);
                setPanelLed(button->led, bool(state & indicator));
            }
            display('B', '1' + index, action == released ? 'n' : '_');
        }
    } else if (test == 4 && source == 3) {
        const bool amp = id == 0x11;
        constexpr char hex[] = "0123456789ABCDEF";
        display(amp ? 'A' : 'E', 'E', hex[value]);
        if (value == 0 || value == 15)
            bit = 1u << (2 * !amp + (value == 0));
    } else if (test == 5 && source == 5) {
        constexpr std::array ids{6u, 7u, 0xbu, 0xcu};
        constexpr std::array labels{"dL", "dr", "gt", "HP"};
        const auto jack = std::ranges::find(ids, id);
        if (jack != ids.end()) {
            const auto index = jack - ids.begin();
            bit = 1u << (2 * index + (action != 1));
            display(labels[index][0], labels[index][1], action == 1 ? 'c' : 'd');
        }
    } else if (test == 6 && source == 1) {
        if (id == 1) {
            if (value < 32 || value >= 225) {
                bit = value < 32 ? 2 : 1;
                display('A', 'c', value < 32 ? 'A' : 'd');
            }
        } else {
            constexpr std::array ids{8u, 4u, 0x0eu, 0x17u, 5u, 0x13u, 0x19u};
            constexpr std::array bitPositions{6u, 2u, 8u, 12u, 4u, 10u, 14u};
            if (const auto pot = std::ranges::find(ids, id); pot != ids.end()) {
                const auto index = pot - ids.begin();
                if (value <= 16 || value >= 241)
                    bit = 1u << (bitPositions[index] + (value <= 16));
                display('P', '1' + index, '0' + value / 26);
            }
        }
    }
    const auto remaining = load(maskAddress) & ~bit;
    store(maskAddress, remaining, 4);
    constexpr auto previousInput = 0x40000574 + 11 * 4 + 2;
    constexpr auto nextInput = 0x40000574 + 13 * 4 + 2;
    if (load(previousInput, 1) && load(nextInput, 1))
        finishServiceTest(remaining ? failed : passed);
}

void HeadlessArm::serviceInput(unsigned id, unsigned source, unsigned action, unsigned value) {
    if (!load(initialized, 1))
        initializeService();
    const bool tick = id == periodic;
    const bool tapHeld = load(0x40000574 + 6 * 4 + 2, 1);
    const bool exiting = tick && tapHeld && load(tapCount) == 299;
    if (cpu) {
        if (exiting) {
            store(inputScratch, id, 4);
            store(inputScratch + 4, source, 4);
            store(inputScratch + 8, action, 4);
            store(inputScratch + 12, value, 4);
            call(handler, {inputScratch});
            resumeNormalStartup();
        } else {
            originalModalInput(handler, id, source, action, value);
        }
        return;
    }

    if (tick) {
        store(testTicks, load(testTicks) + 1, 4);
        store(tapCount, tapHeld ? load(tapCount) + 1 : 0, 4);
    }
    if (exiting) {
        leaveService(1288);
        return;
    }

    const auto active = load(running);
    if (!active) {
        if (action != pressed)
            return;
        const auto test = load(selected);
        if (id == save) {
            startServiceTest(test);
        } else if ((id == previous && test > 0) || (id == next && test < 8)) {
            store(selected, id == previous ? test - 1 : test + 1, 4);
            refreshServiceResult();
        } else if (id == tap) {
            store(results + 4 * test, 0, 4);
            refreshServiceResult();
        }
        return;
    }

    const auto test = active - 1;
    if (active >= 10) {
        constexpr std::array remoteTests{0u, 1u, 8u, 7u, 2u};
        startServiceTest(remoteTests[active - 10]);
        return;
    }
    const bool first = load(testFirstInput, 1);
    store(testFirstInput, 0, 1);
    const bool abort = id == tap && action == pressed;
    if (test < 2 || test >= 7) {
        if (tick && load(testTicks) % 50 == 0)
            setPanelLed(1, load(testTicks) % 100 == 0);
        if (test < 2) {
            if (const auto result = abort ? failed : serviceMemoryTest(test, first))
                finishServiceTest(result);
        } else {
            if (first && test == 7) {
                store(midiLooped, 0, 1);
                serviceReply(std::array<std::uint8_t, 1>{0x20});
            }
            if (test == 7 && load(midiLooped, 1))
                finishServiceTest(passed);
            else if (abort || load(testTicks) == 400)
                finishServiceTest(failed);
        }
    } else if (test == 2) {
        serviceLedTest(id, action, first);
    } else {
        servicePanelTest(test, id, source, action, value, first);
    }
}

void HeadlessArm::leaveService(unsigned ticks) {
    store(appState, 4, 1);
    store(initialized, 0, 1);
    setServiceIndicators(false);
    for (unsigned digit = 0; digit < 3; ++digit)
        setPanelCharacter(digit, ' ');
    advance(cycle + ticks);
    resumeNormalStartup();
}

void HeadlessArm::serviceReply(std::span<const std::uint8_t> payload) {
    if (serviceOutput)
        return; // The firmware stages one outgoing SysEx message at a time.
    MidiOutput reply{};
    std::ranges::copy(sysexPrefix, reply.bytes.begin());
    std::ranges::copy(payload, reply.bytes.begin() + sysexPrefix.size());
    reply.size = sysexPrefix.size() + payload.size() + 1;
    reply.bytes[reply.size - 1] = 0xf7;
    serviceOutput = reply;
    midiDumpFilledEmptyStaging |= !load(midiStaging);
    store(midiStaging, reply.size, 4);
    store(midiStaging + 4, reply.size, 4);
}

void HeadlessArm::stageServiceExclusive(std::span<const std::uint8_t> message) {
    store(inputScratch, 0xb, 4);
    store(inputScratch + 4, 6, 4);
    store(inputScratch + 8, 0xb, 4);
    store(inputScratch + 12, 0, 4);
    // The scheduled host supplies a complete frame at the UART buffer.
    constexpr std::uint32_t receiveBuffer = 0x40001e8c;
    store(receiveBuffer, message.size(), 4);
    store(receiveBuffer + 4, message.size(), 4);
    writeMemory(receiveBuffer + 8, message);
    samplePanelRoutine(0x8000bde0, {inputScratch});
    samplePanelRoutine(0x800132d4);
}

void HeadlessArm::serviceExclusive(std::span<const std::uint8_t> message) {
    if (message.size() < 7 || message.size() > 255 || message.back() != 0xf7 ||
        !std::ranges::equal(message.first(sysexPrefix.size()), sysexPrefix))
        return;
    const auto payload = message.subspan(sysexPrefix.size(), message.size() - sysexPrefix.size() - 1);
    if (payload[0] != 0x20 && (payload[0] != 0x21 || payload.size() < 2 ||
                              (payload[1] == 4 && payload.size() < 3)))
        return;
    const bool exiting = payload[0] == 0x21 && payload[1] == 0x0e;
    if (cpu)
        stageServiceExclusive(message);
    if (!load(initialized, 1))
        initializeService();
    if (cpu) {
        if (exiting) {
            call(handler, {inputScratch});
            serviceOutput = takeMidiStaging(true);
            resumeNormalStartup();
        } else {
            samplePanelRoutine(handler, {inputScratch});
        }
        return;
    }

    if (payload[0] == 0x20) {
        store(midiLooped, 1, 1);
        serviceReply(std::array<std::uint8_t, 2>{0x22, 1});
        return;
    }
    const auto command = payload[1];
    if (command <= 3) {
        constexpr std::array records{4u, 2u, 3u, 5u};
        const auto connected = load(0x40000574 + 4 * records[command] + 2, 1);
        serviceReply(std::array<std::uint8_t, 2>{0x22, static_cast<std::uint8_t>(connected)});
    } else if (command == 4 || (command >= 0x18 && command <= 0x1b)) {
        const auto query = command == 4 ? payload[2] : command - 0x14;
        const auto result = query == 0 ? load(results + 4 * load(selected)) : query <= 9 ? load(results + 4 * (query - 1)) : 0;
        constexpr std::array<std::uint8_t, 4> status{3, 2, 0, 1};
        serviceReply(std::array<std::uint8_t, 2>{0x22, status[result]});
    } else if (command == 0x0d) {
        std::array<std::uint8_t, 5> version;
        readMemory(0x80023521, version);
        serviceReply(version);
    } else if (exiting) {
        leaveService(1138);
    } else if (command == 6 || (command >= 9 && command <= 0x0c)) {
        constexpr std::array pendingTest{14u, 13u, 11u, 10u};
        if (load(running))
            serviceReply(std::array<std::uint8_t, 2>{0x22, 0});
        else
            store(running, command == 6 ? 12 : pendingTest[command - 9], 4);
    }
}

} // namespace pod
