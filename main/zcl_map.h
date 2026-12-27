#pragma once
// Translates between Zigbee clusters and NightMare types (spec/types.yaml).
// Plain C++ with no ESP-IDF or Zigbee headers, so test/ runs it on a PC.
#include <cstdint>
#include <string>

namespace zclmap
{
enum class Kind : uint8_t
{
    Boolean,
    Integer,
    Real,
};

struct Reading
{
    const char *resource = nullptr; // "light:power"
    Kind kind = Kind::Boolean;
    double number = 0; // booleans are 0 or 1
};

// What a Zigbee endpoint is to a person; decides light:* or switch:*.
enum class Role : uint8_t
{
    Other,
    Light,
    Switch,
};

// "zb-" and the IEEE address in lower-case hex, most significant byte first
// (HOST-6). `ieee` is in wire order, least significant byte first.
std::string address(const uint8_t ieee[8]);

// From the Home Automation device id in the endpoint's simple descriptor.
Role roleFromDeviceId(uint16_t deviceId);

// An attribute report as a NightMare value. False for attributes that are not
// mapped, and for the "unknown" values Zigbee reserves. `raw` is the attribute,
// sign-extended. `contact` says an IAS zone is a door or window contact.
bool read(uint16_t cluster, uint16_t attribute, int64_t raw, Role role, bool contact, Reading &out);

// light:brightness is 0-255; a Zigbee level is 0-254.
uint8_t levelFromBrightness(int brightness);
}
