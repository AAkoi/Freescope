#include "protocol_uart.hpp"
#include "protocol_i2c.hpp"
#include "protocol_spi.hpp"
#include "protocol_can.hpp"
#include "protocol_lin.hpp"

#include <array>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using namespace freescope::dsp;

int main()
{
    std::string name, bus;
    double sampleRate = 0.0;
    std::size_t size = 0, channels = 0;
    while (std::cin >> name >> bus >> sampleRate >> channels >> size) {
        double rate = 0.0, point = 0.0;
        unsigned a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
        if (!(std::cin >> rate >> point >> a >> b >> c >> d >> e >> f) ||
            channels == 0 || channels > 4) return 1;
        std::array<std::vector<std::int16_t>, 4> storage;
        std::array<Span<const std::int16_t>, 4> line{};
        for (std::size_t i = 0; i < channels; ++i) {
            storage[i].resize(size);
            for (auto& sample : storage[i]) if (!(std::cin >> sample)) return 1;
            line[i] = {storage[i].data(), size};
        }
        ProtocolEvent events[128]{};
        ProtocolEventSpan output{events, 128};
        ProtocolDecodeResult result;
        ProtocolWaveform wave{line[0], sampleRate, {1300.0f, -1300.0f, false}};
        if (bus == "uart") {
            UartConfig cfg;
            cfg.baudRate = rate;
            cfg.samplePoint = point;
            cfg.dataBits = static_cast<std::uint8_t>(a);
            cfg.parity = static_cast<UartParity>(b);
            cfg.stopBits = static_cast<UartStopBits>(c);
            cfg.idleHigh = d == 0;
            cfg.bitOrder = static_cast<BitOrder>(e);
            cfg.autoBaud = f != 0;
            cfg.minimumPulseSamples = 10;
            result = UartDecoder(cfg).decode(wave, output);
        } else if (bus == "i2c") {
            result = I2cDecoder({wave.slicer, wave.slicer}).decode(line[0], line[1], output);
        } else if (bus == "spi") {
            SpiConfig cfg;
            cfg.mode = static_cast<std::uint8_t>(a);
            cfg.bitsPerWord = static_cast<std::uint8_t>(b);
            cfg.csActiveHigh = c != 0;
            cfg.bitOrder = static_cast<BitOrder>(d);
            cfg.idleTimeoutSamples = e;
            cfg.clock = cfg.mosi = cfg.miso = cfg.cs = wave.slicer;
            result = SpiDecoder(cfg).decode(line[0], line[1], line[2], line[3], output);
        } else if (bus == "can") {
            wave.slicer.inverted = a != 0;
            result = CanDecoder({rate, point, wave.slicer}).decode(wave, output, line[1]);
        } else if (bus == "lin") {
            result = LinDecoder({rate, a != 0, static_cast<LinVersion>(b),
                                 static_cast<std::uint8_t>(c)}).decode(wave, output);
        } else return 1;

        std::cout << name << ' ' << result.validInput << ' ' << result.droppedEvents << ' '
                  << result.errorFlags << ' ' << std::setprecision(12) << result.estimatedBaud
                  << ' ' << result.events.size;
        for (const auto& event : result.events) {
            std::cout << ' ' << static_cast<unsigned>(event.protocol)
                      << ' ' << static_cast<unsigned>(event.type) << ' ' << event.value
                      << ' ' << event.aux << ' ' << event.id << ' ' << static_cast<unsigned>(event.dlc)
                      << ' ' << event.errorFlags << ' ' << event.startSample << ' ' << event.endSample;
        }
        std::cout << '\n';
    }
    return std::cin.eof() ? 0 : 1;
}
