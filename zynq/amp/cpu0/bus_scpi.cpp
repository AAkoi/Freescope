#include "bus_scpi.hpp"

#include <charconv>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace freescope::amp {

bool applyBusCommand(ScopeModel& model, const char* command, char* response, std::size_t capacity)
{
    auto bus = model.busConfig();
    int consumed = 0;
    char token[16]{};
    const auto complete = [&] { return consumed > 0 && command[consumed] == '\0'; };
    const auto equals = [&](const char* value) { return std::strcmp(command, value) == 0; };
    if(equals("BUS:STATE ON") || equals("BUS:STATE OFF")) {
        bus.enabled = equals("BUS:STATE ON");
    } else if(std::sscanf(command, "BUS:TYPE %15[A-Z0-9]%n", token, &consumed) == 1 && complete()) {
        for(unsigned i = 0; i <= static_cast<unsigned>(dsp::ProtocolKind::Lin); ++i) {
            if(busProtocolName(static_cast<dsp::ProtocolKind>(i)) == token) {
                model.setBusProtocol(static_cast<dsp::ProtocolKind>(i));
                return true;
            }
        }
        return false;
    } else if(std::strncmp(command, "BUS:SRC ", 8u) == 0) {
        int channels[3]{};
        consumed = 0;
        const int read = std::sscanf(command, "BUS:SRC %1[1234]%n", token, &consumed);
        if(read != 1 || consumed == 0) return false;
        channels[0] = token[0] - '1';
        unsigned count = 1;
        while(command[consumed] == ',' && count < 3u) {
            int length = 0;
            if(std::sscanf(command + consumed, ",%1[1234]%n", token, &length) != 1 || length != 2) return false;
            channels[count++] = token[0] - '1';
            consumed += length;
        }
        if(!complete() || (bus.protocol == dsp::ProtocolKind::I2c && count != 2u) ||
           (bus.protocol == dsp::ProtocolKind::Spi && count < 2u)) return false;
        for(unsigned i = 0; i < count; ++i) bus.sources[i] = static_cast<std::uint8_t>(channels[i]);
        bus.sourceCount = static_cast<std::uint8_t>(count);
    } else if(std::sscanf(command, "BUS:BAUD %10[0-9]%n", token, &consumed) == 1 && complete()) {
        const char* end = token + std::strlen(token);
        const auto value = std::from_chars(token, end, bus.baudRate);
        if(value.ec != std::errc{} || value.ptr != end) return false;
    } else if(std::strncmp(command, "BUS:THRESH ", 11u) == 0) {
        double value = 0.0;
        if(std::sscanf(command, "BUS:THRESH %lf%n", &value, &consumed) != 1 ||
           !complete() || !(value >= -1e6 && value <= 1e6)) return false;
        bus.thresholdMv = static_cast<float>(value);
    } else if(equals("BUS:SEARCH:NEXT")) {
        return model.startBusSearch();
    } else if(equals("BUS:SEARCH ERR") || equals("BUS:SEARCH ANY") ||
              std::strncmp(command, "BUS:SEARCH VAL ", 15u) == 0) {
        if(!bus.enabled || model.busSearchActive() ||
           (!bus.demo && model.externalCapture() == nullptr)) return false;
        if(equals("BUS:SEARCH ERR")) bus.searchMode = BusSearchMode::Error;
        else if(equals("BUS:SEARCH ANY")) bus.searchMode = BusSearchMode::Any;
        else {
            const char* start = command + 15;
            if(start[0] == '0' && (start[1] == 'x' || start[1] == 'X')) start += 2;
            if(std::sscanf(start, "%8[0-9a-fA-F]%n", token, &consumed) != 1 || start[consumed] != '\0') return false;
            const auto value = std::from_chars(token, token + consumed, bus.searchValue, 16);
            if(value.ec != std::errc{}) return false;
            bus.searchMode = BusSearchMode::ValueOrId;
        }
        return model.configureBus(bus) && model.startBusSearch();
    } else if(equals("BUS:STATUS?")) {
        std::snprintf(response, capacity, "%s,%s,%lu,%s,%lu\n", bus.enabled ? "ON" : "OFF",
            busProtocolName(bus.protocol).data(), static_cast<unsigned long>(bus.baudRate),
            model.busSearchActive() ? "SEARCHING" : model.busSearchMatch() ? "FOUND" :
                model.busSearchExhausted() ? "EXHAUSTED" : "READY",
            static_cast<unsigned long>(model.busSearchPosition()));
        return true;
    } else if(equals("BUS:EVENTS?")) {
        const auto first = model.busEventPage() * kBusEventPageSize;
        const int header = std::snprintf(response, capacity, "%lu/%lu,%lu",
            static_cast<unsigned long>(model.busEventPage() + 1u),
            static_cast<unsigned long>(model.busEventPageCount()),
            static_cast<unsigned long>(model.busEventCount()));
        if(header < 0 || static_cast<std::size_t>(header) + 1u >= capacity) return false;
        std::size_t used = static_cast<std::size_t>(header);
        for(std::size_t i = first; i < first + kBusEventPageSize && i < model.busEventCount(); ++i) {
            const auto& event = model.busEvents()[i];
            const auto label = busEventLabel(event, bus.displayFormat);
            const int written = std::snprintf(response + used, capacity - used, ",%lld:%s",
                static_cast<long long>(event.startSample), label.c_str());
            if(written < 0 || static_cast<std::size_t>(written) + 1u >= capacity - used) return false;
            used += static_cast<std::size_t>(written);
        }
        std::snprintf(response + used, capacity - used, "\n");
        return true;
    } else if(equals("BUS:PAGE PREV") || equals("BUS:PAGE NEXT")) {
        const auto page = model.busEventPage();
        model.setBusEventPage(equals("BUS:PAGE NEXT") ? page + 1u : page > 0 ? page - 1u : 0u);
        return true;
    } else {
        return false;
    }
    return model.configureBus(bus);
}

} // namespace freescope::amp
