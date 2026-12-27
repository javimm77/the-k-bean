#pragma once

#include "dsp_context.h"
#include "native/native_streaming.h"

namespace pod {


// Built on the board thread. The ARM explicitly selects each firmware image
// before asserting reset. Tuner and service always run the original programs.
class StreamingDsp final : public ControllerDsp {
    using Timeline = Mode1Timeline;
    struct Guitar {
        native::StreamingDsp dsp;
        native::StreamingContext context;
        explicit Guitar(std::span<const std::uint8_t> image, bool oversample) : dsp(oversample), context(dsp, image) {}
    };

public:
    StreamingDsp(std::span<const std::uint8_t> image, bool jit, DspEngine engine, bool oversample = false)
        : originalContext(original, false, jit, false, jit ? Dma5Mode::Batch : Dma5Mode::PerWord, true),
          guitar(engine == DspEngine::Reimplementation ? std::make_unique<Guitar>(image, oversample) : nullptr),
          useNative(guitar != nullptr) {}

    void selectImage(unsigned mode, std::uint64_t cycle, bool nextEven) {
        const bool nextNative = guitar && mode == 1;
        if (useNative == nextNative)
            return;
        if (nextNative) {
            // Park the emulator in reset while the controller uploads Mode 1.
            originalContext.send({cycle, Timeline::Operation::reset, {}, 1});
        } else if (originalEven != nextEven) {
            // The emulator counts slots, including silent ones during reset.
            // Account for an odd number of skipped slots before the new image.
            originalContext.send({cycle, Timeline::Operation::slot});
            originalEven = nextEven;
        }
        useNative = nextNative;
    }

    Timeline::Reply send(Timeline::Event event) {
        return useNative ? guitar->context.send(event) : originalContext.send(event);
    }

    void sendSlots(std::span<const Timeline::Event> events, std::span<Timeline::Reply> replies) {
        if (useNative)
            guitar->context.send(events, replies);
        else {
            originalContext.send(events, replies);
            if (events.size() % 2)
                originalEven = !originalEven;
        }
    }

    std::uint8_t transferByte(std::uint8_t byte) override { return active().transferByte(byte); }
    std::uint32_t readX(std::uint32_t address) override { return active().readX(address); }
    void verifyBoot(bool factory) override { active().verifyBoot(factory); }

private:
    ControllerDsp& active() {
        if (useNative)
            return guitar->dsp;
        return original;
    }

    HeadlessDsp original;
    DspContext originalContext;
    std::unique_ptr<Guitar> guitar;
    bool useNative, originalEven = true;
};

} // namespace pod
