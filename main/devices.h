#pragma once
// What is known about each paired Zigbee device, and the NightMare resources
// that follow from it. No ESP-IDF or Zigbee headers, so test/ runs it on a PC.
#include "zcl_map.h"
#include <cstdint>
#include <string>
#include <vector>

namespace devices
{
struct Endpoint
{
    uint8_t id = 0;
    uint16_t deviceId = 0;
    std::vector<uint16_t> clusters; // the ones the device serves
};

struct Device
{
    uint8_t ieee[8] = {}; // least significant byte first
    std::string name;     // label for people
    std::string vendor;
    std::string model;
    uint16_t zoneType = 0; // of an IAS zone; 0x0015 is a door or window contact
    std::vector<Endpoint> endpoints;
};

// One NightMare value and where it lives on the device.
struct Link
{
    std::string resource; // "switch:power"; a second one is "switch:power_2"
    zclmap::Kind kind;
    bool writable;
    uint8_t endpoint;
    uint16_t cluster;
    uint16_t attribute;
};

std::vector<Link> links(const Device &device);
std::vector<std::string> types(const std::vector<Link> &links);

// A reading as the text of a NightMare value, with the resource it belongs to.
bool read(const Device &device, uint8_t endpoint, uint16_t cluster, uint16_t attribute, int64_t raw,
          std::string &resource, std::string &text);

// How often a device must report, in seconds, and the smallest change worth one.
struct Reporting
{
    uint8_t type; // ZCL attribute type
    uint16_t shortest;
    uint16_t longest;
    uint32_t change; // 0 for types without one
};
bool reporting(uint16_t cluster, Reporting &out);
// Silence for this long means the device is gone. 0 when it never reports.
uint32_t silenceLimit(const std::vector<Link> &links);

std::string encode(const Device &device);
bool decode(const std::string &text, Device &device);
}
