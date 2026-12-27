#pragma once

#include "controller_dsp.h"
#include "mode1_timeline.h"
#include "native_front_end.h"
#include "native_shi.h"
#include "native_startup.h"
#include "oversampling/processor.h"
#include <memory>

namespace pod::native {

// Mode 1 only. Use the same timestamped requests as the shipping DSP worker,
// with no trace storage, file access or fallback to emulation.
class StreamingDsp final : public pod::ControllerDsp {
public:
    NativeFrontEnd model{ReplayEnd::transition};
    explicit StreamingDsp(bool oversample = false)
        : stream(oversample ? std::make_unique<streaming::Processor>() : nullptr) {}

    std::unique_ptr<streaming::Processor> stream;
    bool uploaded = false;

    void verifyBoot(bool) override { shi::check(uploaded, "Missing Mode 1 upload"); }
    std::uint32_t readX(std::uint32_t address) override { return model.parameters.at(address); }
    std::uint8_t transferByte(std::uint8_t) override {
        throw std::runtime_error("Expected clocked SPI");
    }
};

class StreamingContext {
    using Timeline = pod::Mode1Timeline;
    struct Service {
        StreamingContext& context;
        std::uint64_t operator()(std::uint64_t due, std::uint64_t start) const {
            return context.service(due, start);
        }
    };

public:
    StreamingContext(StreamingDsp& dsp, std::span<const std::uint8_t> image)
        : dsp(dsp), image(image) {}

    // The board sends the codec slots between two controller events as one run. A slot with no
    // SPI word to retire first needs none of the general handling below.
    void send(std::span<const Timeline::Event> events, std::span<Timeline::Reply> replies) {
        for (std::size_t i = 0; i < events.size(); ++i) {
            const auto& event = events[i];
            auto& reply = replies[i];
            if (event.operation != Timeline::Operation::slot || pending) {
                reply = send(event);
                continue;
            }
            const bool carriesInput = event.due % 3200 != 0;
            if (carriesInput) {
                input = event.input;
                lastInput = event.due;
            }
            if (port)
                port->advance(event.due);
            // Written field by field, in place: copying a whole reply out of a temporary reads
            // across the two words that were just stored and has to wait for both.
            reply.pcm = carriesInput ? Timeline::Stereo{} : output;
            reply.value = !carriesInput && event.data && dsp.model.parameters[0x12e] >= 0x79999a;
            reply.hasPcm = !carriesInput;
        }
    }

    Timeline::Reply send(Timeline::Event event) {
        using enum Timeline::Operation;
        // A word can run SHI past the next ESAI boundary. Latch that slot's
        // input before retiring the word, keeping its original cycle timestamp.
        if (event.operation == slot && event.due % 3200) {
            input = event.input;
            lastInput = event.due;
        }
        if (pending) {
            for (int shift : {16, 8, 0})
                port->finishByte(pending->due, static_cast<std::uint8_t>(pending->data >> shift));
            pending.reset();
        }
        Timeline::Reply reply;
        switch (event.operation) {
        case reset:
            shi::check(!active, "Reset during SPI word");
            if (event.data && uploaded) {
                port.reset();
                dsp.model.resetForUpload();
                if (dsp.stream)
                    dsp.stream->reset();
                dsp.uploaded = false;
                uploaded = 0;
                input = output = {};
                dma = {};
            }
            held = event.data != 0;
            break;
        case ready:
            reply.value = !held && !active && (!port || port->ready(event.due));
            break;
        case start:
            shi::check(!held && !active, "Unexpected SPI start");
            active = true;
            if (port)
                reply.value = port->launch(event.due);
            break;
        case word:
            shi::check(active, "Unexpected SPI word");
            active = false;
            if (!port)
                upload(event);
            else
                pending = event;
            break;
        case slot:
            if (port)
                port->advance(event.due);
            if (!(event.due % 3200)) {
                reply.hasPcm = true;
                reply.pcm = output;
                reply.value = event.data && dsp.model.parameters[0x12e] >= 0x79999a;
            }
            break;
        case probe:
            if (port)
                port->advance(event.due);
            break;
        default:
            throw std::runtime_error("Unsupported native streaming operation");
        }
        return reply;
    }

private:
    void upload(Timeline::Event event) {
        constexpr unsigned bootstrap = 12, total = bootstrap + 1273;
        const auto offset = (uploaded < bootstrap ? 0x80021363u : 0x8002138au)
                            - 0x80009000u + 3 + 3 * (uploaded < bootstrap ? uploaded : uploaded - bootstrap);
        shi::check(offset + 2 < image.size() && event.data ==
                   (image[offset] << 16 | image[offset + 1] << 8 | image[offset + 2]), "Expected Mode 1 image");
        if (++uploaded == total) {
            initializeMode1(dsp.model.parameters, dsp.model.history);
            dsp.model.decodeCoefficients();
            const auto first = ((event.due + 1955 + 1599) / 3200) * 3200 + 1600;
            port.emplace(Service{*this}, dsp.model.parameters, first, dsp.model.coefficients);
            dsp.uploaded = true;
        }
    }

    std::uint64_t service(std::uint64_t due, std::uint64_t start) {
        if (!(due % 3200))
            return 13;
        shi::check(due == lastInput, "Native ESAI service before host input");
        dma.start = start;
        auto& model = dsp.model;
        // The port and the start-up above are all that store into X memory besides the program.
        const auto frame = model.renderDecoded(s24(input[0]), s24(model.parameters[1]), true, &dma, dsp.stream.get());
        // Keep the actual second codec word from the host converter for the next pair.
        model.parameters[1] = input[1];
        output = {frame.codec.captured[0] & wordMask, frame.codec.captured[1] & wordMask};
        return dma.serviceCycles;
    }

    StreamingDsp& dsp;
    std::span<const std::uint8_t> image;
    CabinetDma dma;
    std::optional<shi::CabinetPort<Service, false>> port;
    Timeline::Stereo input{}, output{};
    std::optional<Timeline::Event> pending;
    std::uint64_t lastInput = 0;
    unsigned uploaded = 0;
    bool held = true, active = false;
};

} // namespace pod::native
