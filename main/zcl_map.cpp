#include "zcl_map.h"

namespace zclmap
{
std::string address(const uint8_t ieee[8])
{
    static const char digits[] = "0123456789abcdef";
    std::string text = "zb-";
    for (int i = 7; i >= 0; --i)
    {
        text += digits[ieee[i] >> 4];
        text += digits[ieee[i] & 0x0F];
    }
    return text;
}

Role roleFromDeviceId(uint16_t deviceId)
{
    switch (deviceId)
    {
    case 0x0100: // on/off light
    case 0x0101: // dimmable light
    case 0x0102: // colour dimmable light
    case 0x010C: // colour temperature light
    case 0x010D: // extended colour light
        return Role::Light;
    case 0x0002: // on/off output
    case 0x0009: // mains power outlet
    case 0x0051: // smart plug
        return Role::Switch;
    default:
        return Role::Other;
    }
}

bool read(uint16_t cluster, uint16_t attribute, int64_t raw, Role role, bool contact, Reading &out)
{
    switch (cluster)
    {
    case 0x0001: // power configuration: battery in half percents
        if (attribute != 0x0021 || raw < 0 || raw > 200)
            return false;
        out = {"battery:level", Kind::Integer, static_cast<double>(raw / 2)};
        return true;
    case 0x0006: // on/off
        if (attribute != 0x0000 || role == Role::Other)
            return false;
        out = {role == Role::Light ? "light:power" : "switch:power", Kind::Boolean, raw != 0 ? 1.0 : 0.0};
        return true;
    case 0x0008: // level
        if (attribute != 0x0000 || role != Role::Light || raw < 0 || raw > 254)
            return false;
        out = {"light:brightness", Kind::Integer, static_cast<double>((raw * 255 + 127) / 254)};
        return true;
    case 0x0402: // temperature, 0.01 C; 0x8000 is unknown
        if (attribute != 0x0000 || raw == -32768)
            return false;
        out = {"sensor:temperature", Kind::Real, static_cast<double>(raw) / 100.0};
        return true;
    case 0x0405: // relative humidity, 0.01 %; 0xFFFF is unknown
        if (attribute != 0x0000 || raw < 0 || raw > 10000)
            return false;
        out = {"sensor:humidity", Kind::Real, static_cast<double>(raw) / 100.0};
        return true;
    case 0x0500: // IAS zone status, bit 0 is alarm 1: open, for a contact
        if (attribute != 0x0002 || !contact)
            return false;
        out = {"sensor:open", Kind::Boolean, (raw & 1) != 0 ? 1.0 : 0.0};
        return true;
    default:
        return false;
    }
}

uint8_t levelFromBrightness(int brightness)
{
    if (brightness <= 0)
        return 0;
    if (brightness >= 255)
        return 254;
    const int level = (brightness * 254 + 127) / 255;
    return static_cast<uint8_t>(level > 0 ? level : 1);
}
}
