// g++ -std=c++17 -Wall -Wextra -Imain -isystem <ArduinoJson>/src test/devices_test.cpp main/devices.cpp main/zcl_map.cpp -o /tmp/devices_test && /tmp/devices_test
#include "devices.h"
#include <cstdio>
#include <cstring>

using namespace devices;
static int failures = 0, checks = 0;
#define CHECK(c) (++checks, (c) ? (void)0 : (void)(++failures, std::printf("FAIL %d: %s\n", __LINE__, #c)))

int main()
{
    std::string resource, text;
    Device bulb;
    const uint8_t ieee[8] = {0xc4, 0xb3, 0xa2, 0x01, 0x00, 0x8d, 0x15, 0x00};
    std::memcpy(bulb.ieee, ieee, 8);
    bulb.endpoints = {{1, 0x0101, {0, 3, 6, 8}}, {242, 0x0061, {}}};
    std::vector<Link> found = links(bulb);
    CHECK(found.size() == 2 && found[0].resource == "light:power" && found[1].resource == "light:brightness");
    CHECK(found[0].writable && found[1].writable);
    CHECK(types(found) == std::vector<std::string>{"light"});
    CHECK(read(bulb, 1, 8, 0, 254, resource, text) && resource == "light:brightness" && text == "255");
    CHECK(read(bulb, 1, 6, 0, 1, resource, text) && resource == "light:power" && text == "true");
    CHECK(!read(bulb, 2, 6, 0, 1, resource, text) && !read(bulb, 1, 6, 1, 1, resource, text));

    // A wall switch with two buttons, and a device id nobody knows.
    Device wall;
    wall.endpoints = {{1, 0x0051, {0, 6}}, {2, 0xBEEF, {0, 6}}};
    found = links(wall);
    CHECK(found.size() == 2 && found[0].resource == "switch:power" && found[1].resource == "switch:power_2");
    CHECK(read(wall, 2, 6, 0, 0, resource, text) && resource == "switch:power_2" && text == "false");
    CHECK(types(found).size() == 1 && types(found)[0] == "switch");

    Device climate;
    climate.endpoints = {{1, 0x0302, {0, 1, 0x0402, 0x0405}}};
    found = links(climate);
    CHECK(found.size() == 3 && !found[0].writable);
    CHECK(types(found) == std::vector<std::string>{"sensor"});
    CHECK(read(climate, 1, 0x0402, 0, 2137, resource, text) && text == "21.37");
    CHECK(silenceLimit(found) == 3 * 3600);

    // An IAS zone is a contact only if it says so.
    Device zone;
    zone.endpoints = {{1, 0x0402, {0, 1, 0x0500}}};
    CHECK(links(zone).size() == 1);
    zone.zoneType = 0x0015;
    found = links(zone);
    CHECK(found.size() == 2 && found[0].resource == "sensor:open");
    CHECK(read(zone, 1, 0x0500, 2, 1, resource, text) && resource == "sensor:open" && text == "true");
    CHECK(silenceLimit(found) == 3 * 21600);
    CHECK(silenceLimit({}) == 0);

    bulb.name = "Hall \"lamp\"";
    bulb.vendor = "IKEA";
    Device copy;
    CHECK(decode(encode(bulb), copy) && encode(copy) == encode(bulb) && copy.name == bulb.name);
    CHECK(std::memcmp(copy.ieee, ieee, 8) == 0 && links(copy).size() == 2);
    CHECK(!decode("{}", copy) && !decode("not json", copy));
    std::printf("devices: %d checks, %d failure(s)\n", checks, failures);
    return failures != 0;
}
