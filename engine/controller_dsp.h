#pragma once

#include <cstdint>

namespace pod {
enum class DspEngine : std::uint8_t { Original = 0, Reimplementation = 1 };

// Boot checks and the unclocked reference transport. Timed SPI and audio
// continue to use the board clock, independently of the DSP implementation.
class ControllerDsp {
public:
    virtual ~ControllerDsp() = default;
    virtual void verifyBoot(bool factoryStartup) = 0;
    virtual std::uint32_t readX(std::uint32_t address) = 0;
    virtual std::uint8_t transferByte(std::uint8_t byte) = 0;
};

} // namespace pod
