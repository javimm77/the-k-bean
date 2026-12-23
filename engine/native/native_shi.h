#pragma once

#include "fixed_point.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <vector>

namespace pod::native::shi {

inline void check(bool valid, const char* message) {
    if (!valid)
        throw std::runtime_error(message);
}

struct ShiAccess {
    std::uint64_t arrival, cycle;
    std::uint32_t address, value, pc;
    std::size_t reply = 0;
};

// The audio callback runs at each interrupt entry and returns the service
// time. A long even handler can leave an odd request waiting at its RTI.
template<class Service>
class ShiClock {
public:
    explicit ShiClock(Service service, std::uint64_t firstSlot = 1600) : service(service), nextSlot(firstSlot) {}

    void advance(std::uint64_t arrival) {
        while (nextSlot <= arrival) {
            cycle = std::max(cycle, nextSlot);
            arbitrate();
        }
        cycle = std::max(cycle, arrival);
    }

    std::uint64_t start(std::uint64_t arrival, std::uint32_t command) {
        advance(arrival);
        // P:$44 vector, P:$51/$53, then one to three bit tests at P:$55-$5c.
        execute({4, 3});
        const auto htx = cycle; // P:$53
        execute({3, 2, 5});
        if (command != 1)
            execute({2, 5});
        if (command == 8)
            execute({2, 5});
        return htx;
    }

    void pollUntil(std::uint64_t arrival) {
        // Each unsuccessful HCSR JCLR costs four cycles. Resume at the
        // interrupted instruction after ESAI, even if HRX filled meanwhile.
        while (cycle < arrival) {
            const auto deadline = std::min(arrival, nextSlot);
            cycle += ((deadline - cycle + 3) / 4) * 4;
            arbitrate();
        }
    }

    std::uint64_t receive(std::uint64_t arrival) {
        pollUntil(arrival);
        execute({4});
        return cycle;
    }

    void execute(std::initializer_list<unsigned> costs) {
        for (auto clocks : costs) {
            cycle += clocks;
            arbitrate();
        }
    }

    std::uint64_t now() const { return cycle; }

private:
    void arbitrate() {
        while (nextSlot <= cycle) {
            cycle += service(nextSlot, cycle);
            nextSlot += 1600;
        }
    }

    Service service;
    std::uint64_t cycle = 0, nextSlot;
};

struct SpiWord {
    std::uint64_t launch, due;
    std::uint32_t data;
};

// Service one word at a time so the ARM can decide when to launch the next
// word from HREQ and the returned bytes. Only the cabinet commands are modeled.
template<class Service, bool trace = true>
class CabinetPort {
public:
    // `decoded`, when given, receives the signed value of every word stored in x.
    CabinetPort(Service service, std::span<std::uint32_t> x, std::uint64_t firstSlot = 1600,
                std::span<Sample> decoded = {})
        : clock(service, firstSlot), x(x), decoded(decoded) {}

    void advance(std::uint64_t cycle) {
        if (phase == Phase::command)
            clock.advance(cycle);
        else
            clock.pollUntil(cycle);
    }

    bool ready(std::uint64_t cycle) const {
        // Events at an instruction boundary precede execution of the HTX store.
        return !active && (!words || cycle > htxCycle);
    }

    std::uint32_t launch(std::uint64_t cycle) {
        check(ready(cycle), "Native SPI launched before HREQ");
        active = true;
        latched = htx;
        return latched;
    }

    std::uint8_t finishByte(std::uint64_t cycle, std::uint8_t byte) {
        check(active, "Native SPI byte without a launch");
        const auto reply = static_cast<std::uint8_t>(latched >> (16 - 8 * bytes));
        incoming = (incoming << 8) | byte;
        if (++bytes == 3) {
            active = false;
            ++words;
            complete(cycle, incoming);
            bytes = incoming = 0;
        }
        return reply;
    }

    void verifyIdle() const {
        check(!active && phase == Phase::command, "Incomplete native SHI transaction");
    }

    std::vector<ShiAccess> accesses;

private:
    enum class Phase { command, count, address, data, reply };

    void complete(std::uint64_t due, std::uint32_t data) {
        htx = 0;
        if (phase == Phase::command) {
            check(data == 1 || data == 4 || data == 8, "Unexpected cabinet SHI command");
            command = data;
            store(8, command); // P:$51 stores HRX before the command bit tests.
            remaining = 1;
            htxCycle = clock.start(due, command);
            phase = command == 4 ? Phase::count : Phase::address;
            return;
        }

        const auto received = clock.receive(due);
        switch (phase) {
        case Phase::count:
        case Phase::address:
            clock.execute({1});
            htxCycle = clock.now(); // P:$7d, $61, $6d or $82
            clock.execute({3});
            if (phase == Phase::count) {
                check(data != 0, "Empty cabinet upload");
                remaining = data;
                phase = Phase::address;
            } else {
                check(data < x.size() && remaining <= x.size() - data, "Cabinet upload outside modeled X");
                address = data;
                if (command == 4)
                    clock.execute({5}); // P:$84 DO
                phase = Phase::data;
            }
            break;
        case Phase::data:
            if (command == 8) {
                check(address == 0xe5 && !data, "Unexpected cabinet gain read");
                clock.execute({1}); // P:$71
                htxCycle = clock.now();
                htx = x[address];
                if constexpr (trace)
                    accesses.push_back({due, htxCycle, address, htx, 0x72, words});
                clock.execute({2});
                phase = Phase::reply;
                break;
            }
            if constexpr (trace)
                accesses.push_back({due, received, address, data, command == 4 ? 0x88u : 0x65u});
            store(address++, data);
            clock.execute({2});
            htxCycle = clock.now(); // P:$66 or $89
            clock.execute({3});
            if (--remaining == 0) {
                clock.execute({4, 3});
                phase = Phase::command;
            }
            break;
        case Phase::reply:
            check(!data, "Unexpected fourth word of gain read");
            clock.execute({1});
            htxCycle = clock.now(); // P:$76
            clock.execute({3, 4, 3});
            phase = Phase::command;
            break;
        case Phase::command:
            break;
        }
    }

    void store(std::uint32_t at, std::uint32_t value) {
        x[at] = value;
        if (!decoded.empty())
            decoded[at] = s24(value);
    }

    ShiClock<Service> clock;
    std::span<std::uint32_t> x;
    std::span<Sample> decoded;
    Phase phase = Phase::command;
    std::uint32_t command = 0, remaining = 0, address = 0;
    std::uint64_t htxCycle = 0;
    std::uint32_t htx = 0, latched = 0, incoming = 0, bytes = 0;
    std::size_t words = 0;
    bool active = false;
};

} // namespace pod::native::shi
