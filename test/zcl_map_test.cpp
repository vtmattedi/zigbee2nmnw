// g++ -std=c++17 -Wall -Wextra -Imain test/zcl_map_test.cpp main/zcl_map.cpp -o /tmp/zcl_map_test && /tmp/zcl_map_test
#include "zcl_map.h"
#include <cmath>
#include <cstdio>

using namespace zclmap;
static int failures = 0, checks = 0;
#define CHECK(c) (++checks, (c) ? (void)0 : (void)(++failures, std::printf("FAIL %d: %s\n", __LINE__, #c)))

static bool is(const Reading &r, const char *name, Kind kind, double value)
{
    return std::string(r.resource) == name && r.kind == kind && std::fabs(r.number - value) < 1e-9;
}

int main()
{
    const uint8_t ieee[8] = {0xc4, 0xb3, 0xa2, 0x01, 0x00, 0x8d, 0x15, 0x00};
    CHECK(address(ieee) == "zb-00158d0001a2b3c4"); // the example in spec identity
    CHECK((address(ieee) + "/resource/sensor:temperature/state").size() <= 63); // ESP-NOW topic limit

    Reading r;
    CHECK(read(0x0006, 0, 1, Role::Light, false, r) && is(r, "light:power", Kind::Boolean, 1));
    CHECK(read(0x0006, 0, 0, Role::Switch, false, r) && is(r, "switch:power", Kind::Boolean, 0));
    CHECK(!read(0x0006, 0, 1, Role::Other, false, r));
    CHECK(read(0x0402, 0, -550, Role::Other, false, r) && is(r, "sensor:temperature", Kind::Real, -5.5));
    CHECK(!read(0x0402, 0, -32768, Role::Other, false, r));
    CHECK(read(0x0405, 0, 4925, Role::Other, false, r) && is(r, "sensor:humidity", Kind::Real, 49.25));
    CHECK(!read(0x0405, 0, 0xFFFF, Role::Other, false, r));
    CHECK(read(0x0001, 0x21, 200, Role::Other, false, r) && is(r, "battery:level", Kind::Integer, 100));
    CHECK(!read(0x0001, 0x21, 0xFF, Role::Other, false, r));
    CHECK(read(0x0500, 2, 0x21, Role::Other, true, r) && is(r, "sensor:open", Kind::Boolean, 1));
    CHECK(!read(0x0500, 2, 1, Role::Other, false, r)); // a motion or smoke zone is not "open"
    CHECK(!read(0xEF00, 0, 1, Role::Other, false, r)); // Tuya's own cluster is not mapped yet

    CHECK(levelFromBrightness(0) == 0 && levelFromBrightness(255) == 254);
    CHECK(levelFromBrightness(1) == 1); // the dimmest setting must not switch off
    for (int level = 0; level <= 254; ++level) // a level survives the round trip
        CHECK(read(0x0008, 0, level, Role::Light, false, r) && levelFromBrightness(static_cast<int>(r.number)) == level);
    CHECK(roleFromDeviceId(0x010C) == Role::Light && roleFromDeviceId(0x0051) == Role::Switch);
    std::printf("%d checks, %d failure(s)\n", checks, failures);
    return failures != 0;
}
