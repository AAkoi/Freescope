#include "hmcad1511.hpp"
#include "trigger_engine.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>

struct Rgb565WaveformRenderer {
    void rebuildPhosphorLut(int intensity);
    int phosphor_lut_intensity_ = -1;
    std::uint16_t phosphor_lut_[4][64]{};
};
#include "renderer_lut.inc"

using namespace freescope::dsp;

int main(int argc, char** argv)
{
    const auto directory = argc == 2 ? std::filesystem::path(argv[1]).parent_path() : ".";
    std::ofstream rx(directory / "rx_vectors.txt");
    std::ofstream trig(directory / "trigger_vectors.txt");
    std::ofstream lut(directory / "lut_reference.hex");
    std::ofstream dma(directory / "dma_reference.txt");
    std::ofstream phos(directory / "phosphor_reference.txt");
    std::mt19937 random(1511);
    unsigned mode_id = 0;
    for (const auto mode : {AdcMode::Quad, AdcMode::Dual, AdcMode::Single}) {
        constexpr unsigned count = 32;
        std::array<std::array<std::uint8_t, 256>, 4> samples{};
        std::array<const std::uint8_t*, 4> input{};
        std::array<std::uint8_t*, 4> output{};
        std::array<LvdsFrame, count+1> frames{}, wire{}, recovered{};
        std::array<LvdsLaneSkew, 8> skew{};
        std::array<LvdsLaneAlign, 8> align{};
        std::array<LvdsFrame, 24> training{}, training_wire{};
        for (auto& frame : training) frame.lane.fill(kSyncPattern);
        for (unsigned lane=0; lane<8; ++lane) {
            skew[lane] = {static_cast<std::uint8_t>(lane), (lane & 1U) != 0};
            align[lane] = {skew[lane].bitDelay, skew[lane].inverted};
        }
        Hmcad1511Model model;
        AdcConfig config;
        config.mode = mode;
        config.pattern = AdcTestPattern::Ramp;
        model.configure(config);
        for (std::size_t channel=0; channel<channelCount(mode); ++channel) {
            model.convert(channel, 248, nullptr, 1, 1.0, samples[channel].size(), samples[channel].data());
            for (std::size_t index=16; index<samples[channel].size(); ++index)
                samples[channel][index] = static_cast<std::uint8_t>(random());
            input[channel] = samples[channel].data();
            output[channel] = samples[channel].data();
        }
        packFrames(mode, input.data(), count, frames.data());
        LvdsLink link;
        link.configure(skew);
        link.transmit(training.data(), training.size(), training_wire.data());
        link.transmit(frames.data(), frames.size(), wire.data());
        LvdsReceiver receiver;
        receiver.configure(align);
        std::array<LvdsFrame, 24> training_rx{};
        receiver.receive(training_wire.data(), training_wire.size(), training_rx.data());
        receiver.receive(wire.data(), wire.size(), recovered.data());
        unpackFrames(mode, recovered.data()+1, count, output.data());
        const auto pack = [](const LvdsFrame& frame) {
            std::uint64_t word = 0;
            for (unsigned lane=0; lane<8; ++lane) word |= std::uint64_t{frame.lane[lane]} << (8*lane);
            return word;
        };
        for (const auto& frame : training_wire)
            rx << mode_id << " 1 " << std::hex << pack(frame) << " 0\n";
        rx << mode_id << " 2 " << std::hex << pack(wire[0]) << " 0\n";
        for (unsigned i=0; i<count; ++i) {
            std::uint64_t expected = 0;
            unsigned slot = 0;
            for (std::size_t ch=0; ch<channelCount(mode); ++ch)
                for (std::size_t s=0; s<samplesPerFrame(mode); ++s, ++slot)
                    expected |= std::uint64_t{samples[ch][i*samplesPerFrame(mode)+s]} << (slot*8);
            rx << mode_id << " 0 " << std::hex << pack(wire[i+1]) << ' ' << expected << '\n';
        }
        ++mode_id;
    }

    for (unsigned kind=0; kind<2; ++kind)
        for (unsigned slope=0; slope<3; ++slope)
            for (unsigned operation=0; operation<(kind ? 3U : 1U); ++operation) {
                TriggerConfig config;
                config.kind = kind ? TriggerKind::Width : TriggerKind::Edge;
                config.slope = static_cast<TriggerSlope>(slope);
                config.polarity = static_cast<TriggerPolarity>(slope);
                config.condition = static_cast<TimeCondition>(operation);
                config.levelCode = -5;
                config.hysteresisCodes = 5;
                config.timeA = config.timeB = 4;
                TriggerEngine engine;
                engine.configure(config, 1);
                std::array<std::int8_t, 125> samples{};
                for (unsigned i=0; i<samples.size(); ++i)
                    samples[i] = static_cast<std::int8_t>((i/4%2 ? 40 : -40) + int(random()%35) - 17);
                samples[1] = -128;
                samples[2] = 127;
                engine.process(0, samples.data(), samples.size());
                TriggerEvent event{};
                bool pending = engine.pop(event);
                unsigned hold_until = 0;
                trig << std::dec << kind << ' ' << slope << ' ' << operation << ' ' << samples.size() << '\n';
                for (unsigned i=0; i<samples.size(); ++i) {
                    unsigned expected=0, rising=0, position=0;
                    if (pending && event.index == i) {
                        if (i >= hold_until) {
                            expected = 1;
                            rising = event.rising;
                            const int threshold = config.levelCode + (kind ? (rising ? 3 : -2) : 0);
                            const int prior = samples[i-1];
                            const int span = samples[i]-prior;
                            position = ((i-1)<<16) + static_cast<unsigned>((threshold-prior)*65536/span);
                            hold_until = i+4;
                        }
                        pending = engine.pop(event);
                    }
                    trig << std::dec << static_cast<int>(samples[i]) << ' ' << expected << ' ' << rising << ' '
                         << std::hex << position << '\n';
                }
            }

    Rgb565WaveformRenderer renderer;
    renderer.rebuildPhosphorLut(100);
    for (const auto& channel : renderer.phosphor_lut_)
        for (const auto color : channel) lut << std::hex << color << '\n';

    constexpr std::uint32_t bank_bytes = 256;
    constexpr std::uint32_t burst_bytes = 16 * sizeof(std::uint64_t);
    for (unsigned transaction=0; transaction<4; ++transaction) {
        const auto cursor = transaction * burst_bytes;
        const auto pointer = transaction == 3 ? cursor % bank_bytes : (cursor+burst_bytes) % bank_bytes;
        dma << std::hex << 0x12000000U+cursor << ' ' << pointer << '\n';
        for (unsigned beat=0; beat<16; ++beat)
            dma << std::hex << 0xffff000000000000ULL+transaction*16+beat << ' ' << (0xffU ^ beat) << '\n';
    }

    std::array<unsigned, 256> counts{};
    for (const auto code : std::array<unsigned,3>{255,1,255}) ++counts[code];
    for (unsigned i=0; i<17; ++i) ++counts[255];
    phos << counts[255] << ' ' << counts[1] << '\n';
    for (unsigned pixel=0; pixel<8; ++pixel) {
        unsigned heat = 0;
        for (unsigned hit=0; hit<10; ++hit)
            if ((0x55U >> pixel) & 1U) heat = std::min(heat+2,15U);
        if (heat != 0) --heat;
        phos << std::dec << heat << ' '
             << std::hex << renderer.phosphor_lut_[0][heat*4+heat/4] << '\n';
    }
    return rx && trig && lut && dma && phos ? 0 : 1;
}
