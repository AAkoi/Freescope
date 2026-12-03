#include "amp_ipc.h"
#include "bus_scpi.hpp"
#include "ui_json.hpp"

#include <cstdio>
#include <cstring>

extern "C" int test_amp_bus(void)
{
    freescope::ScopeModel model;
    char response[128]{};
    const auto command = [&](const char* text) {
        return freescope::amp::applyBusCommand(model, text, response, sizeof(response));
    };
    const auto check = [](bool ok, const char* message) {
        if(!ok) std::fprintf(stderr, "BUS: %s\n", message);
        return ok ? 0 : 1;
    };
    int errors = 0;
    for(const char* invalid : {"BUS:STATE ON junk", "BUS:TYPE UARTX", "BUS:TYPE I2C ",
            "BUS:SRC 0", "BUS:SRC 1,2,3,4", "BUS:SRC 1,", "BUS:SRC 1,2x", "BUS:SRC -1",
            "BUS:BAUD 4294967296", "BUS:BAUD 0", "BUS:BAUD 115200x", "BUS:BAUD +1",
            "BUS:THRESH nan", "BUS:THRESH inf", "BUS:THRESH 25x", "BUS:STATUS?x",
            "BUS:EVENTS? ", "BUS:SEARCH:NEXT x", "BUS:SEARCH ERR x", "BUS:SEARCH VAL 1x"}) {
        errors += check(!command(invalid), invalid);
    }
    for(const char* valid : {"BUS:STATE ON", "BUS:TYPE UART", "BUS:TYPE CAN",
            "BUS:TYPE LIN", "BUS:TYPE SPI", "BUS:SRC 1,2,3", "BUS:TYPE I2C",
            "BUS:SRC 1,2", "BUS:BAUD 100000", "BUS:THRESH 25", "BUS:STATUS?"}) {
        errors += check(command(valid), valid);
    }
    errors += check(std::strstr(response, "ON,I2C,100000") != nullptr, "status fields");
    char emptyEvents[sizeof("1/1,0\n")]{};
    errors += check(!freescope::amp::applyBusCommand(model, "BUS:EVENTS?", emptyEvents, sizeof(emptyEvents) - 1u),
                    "event header must leave room for newline");
    errors += check(freescope::amp::applyBusCommand(model, "BUS:EVENTS?", emptyEvents, sizeof(emptyEvents)) &&
                    std::strcmp(emptyEvents, "1/1,0\n") == 0, "event header fits with newline");
    auto config = model.busConfig();
    config.demo = true;
    errors += check(model.configureBus(config), "enable demo");
    model.setTimebaseSecondsPerDivision(50e-6);
    model.tickBus();
    for(const char* invalid : {"BUS:SEARCH VAL ", "BUS:SEARCH VAL 0x", "BUS:SEARCH VAL 123456789",
                               "BUS:SEARCH VAL -1", "BUS:SEARCH VAL 50 ", "BUS:SEARCH VAL 50x"}) {
        errors += check(!command(invalid), invalid);
    }
    errors += check(command("BUS:EVENTS?") && std::strstr(response, "ID 50") != nullptr, "decoded event query");
    const auto eventLength = std::strlen(response);
    char events[sizeof(response)]{};
    errors += check(!freescope::amp::applyBusCommand(model, "BUS:EVENTS?", events, eventLength),
                    "last event must leave room for newline");
    errors += check(freescope::amp::applyBusCommand(model, "BUS:EVENTS?", events, eventLength + 1u) &&
                    std::strcmp(events, response) == 0 && events[eventLength - 1u] == '\n',
                    "events fit with newline");
    errors += check(command("BUS:PAGE NEXT") && model.busEventPage() == 1u, "next event page");
    static FreescopeAmpIpc ipc{};
    static char json[FREESCOPE_AMP_UI_JSON_BYTES];
    static char copied[FREESCOPE_AMP_UI_JSON_BYTES];
    const auto size = freescope::amp::buildUiJson(model, json, sizeof(json));
    errors += check(size != 0u && std::strstr(json, "\"bus\":{\"on\":1,\"type\":\"I2C\"") != nullptr &&
        std::strstr(json, "\"page\":2") != nullptr && std::strstr(json, "NACK") != nullptr, "bus JSON fields");
    errors += check(freescope_amp_ui_publish(&ipc, json, size) == 1, "publish UI snapshot");
    std::uint32_t generation = 0;
    errors += check(freescope_amp_ui_copy(&ipc, copied, sizeof(copied), &generation) == size &&
        generation != 0u && std::memcmp(json, copied, size) == 0, "copy UI snapshot");
    errors += check(command("BUS:SEARCH VAL 0x50"), "address search");
    model.tickBus();
    errors += check(model.busSearchMatch() && model.busSearchMatch()->id == 0x50u, "address match");
    errors += check(command("BUS:SEARCH ERR"), "error search");
    model.tickBus();
    errors += check(model.busSearchMatch() && model.busSearchMatch()->type == freescope::dsp::ProtocolEventType::Nack,
                    "error match");
    errors += check(command("BUS:SEARCH:NEXT"), "continue search");
    model.tickBus();
    errors += check(model.busSearchExhausted(), "search exhaustion");
    errors += check(command("BUS:STATE OFF") && !model.busConfig().enabled, "disable bus");
    return errors;
}
