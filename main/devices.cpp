#include "devices.h"
#include <ArduinoJson.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace devices
{
namespace
{
constexpr uint16_t ContactZone = 0x0015;

struct Known
{
    uint16_t cluster;
    uint16_t attribute;
    bool writable;
    Reporting reporting;
};
// IAS zones (0x0500) notify by themselves; the check below is for the battery.
constexpr Known Table[] = {
    {0x0006, 0x0000, true, {0x10, 0, 3600, 0}},
    {0x0008, 0x0000, true, {0x20, 1, 3600, 1}},
    {0x0402, 0x0000, false, {0x29, 10, 3600, 20}},  // 0.2 C
    {0x0405, 0x0000, false, {0x21, 10, 3600, 100}}, // 1 %
    {0x0500, 0x0002, false, {0, 0, 0, 0}},
    {0x0001, 0x0021, false, {0x20, 3600, 21600, 2}}, // 1 %
};

// Some switches announce an odd device id. Whoever serves on/off can be switched.
zclmap::Role roleOf(const Endpoint &endpoint)
{
    const zclmap::Role role = zclmap::roleFromDeviceId(endpoint.deviceId);
    return role == zclmap::Role::Other ? zclmap::Role::Switch : role;
}

// A raw value that `read` accepts for every cluster, to learn the resource name.
constexpr int64_t Sample = 1;
}

std::vector<Link> links(const Device &device)
{
    std::vector<Link> result;
    for (const Known &known : Table)
        for (const Endpoint &endpoint : device.endpoints)
        {
            if (std::find(endpoint.clusters.begin(), endpoint.clusters.end(), known.cluster) == endpoint.clusters.end())
                continue;
            zclmap::Reading reading;
            if (!zclmap::read(known.cluster, known.attribute, Sample, roleOf(endpoint),
                              device.zoneType == ContactZone, reading))
                continue;
            std::string name = reading.resource;
            for (const Link &link : result)
                if (link.resource == name)
                {
                    name += "_" + std::to_string(endpoint.id);
                    break;
                }
            result.push_back({name, reading.kind, known.writable, endpoint.id, known.cluster, known.attribute});
        }
    return result;
}

std::vector<std::string> types(const std::vector<Link> &links)
{
    std::vector<std::string> result;
    for (const Link &link : links)
    {
        const std::string type = link.resource.substr(0, link.resource.find(':'));
        // battery:level is on any type and makes none.
        if (type != "battery" && std::find(result.begin(), result.end(), type) == result.end())
            result.push_back(type);
    }
    return result;
}

bool read(const Device &device, uint8_t endpoint, uint16_t cluster, uint16_t attribute, int64_t raw,
          std::string &resource, std::string &text)
{
    for (const Link &link : links(device))
    {
        if (link.endpoint != endpoint || link.cluster != cluster || link.attribute != attribute)
            continue;
        zclmap::Reading reading;
        for (const Endpoint &candidate : device.endpoints)
            if (candidate.id == endpoint &&
                zclmap::read(cluster, attribute, raw, roleOf(candidate), device.zoneType == ContactZone, reading))
            {
                resource = link.resource;
                char number[24];
                std::snprintf(number, sizeof(number), "%g", reading.number);
                text = reading.kind == zclmap::Kind::Boolean ? (reading.number != 0 ? "true" : "false") : number;
                return true;
            }
    }
    return false;
}

bool reporting(uint16_t cluster, Reporting &out)
{
    for (const Known &known : Table)
        if (known.cluster == cluster && known.reporting.longest != 0)
        {
            out = known.reporting;
            return true;
        }
    return false;
}

uint32_t silenceLimit(const std::vector<Link> &links)
{
    uint32_t shortest = 0;
    for (const Link &link : links)
    {
        Reporting r;
        if (reporting(link.cluster, r) && (shortest == 0 || r.longest < shortest))
            shortest = r.longest;
    }
    return shortest * 3;
}

std::string encode(const Device &device)
{
    JsonDocument doc;
    doc["name"] = device.name;
    doc["vendor"] = device.vendor;
    doc["model"] = device.model;
    doc["zone"] = device.zoneType;
    JsonArray ieee = doc["ieee"].to<JsonArray>();
    for (const uint8_t byte : device.ieee)
        ieee.add(byte);
    JsonArray endpoints = doc["endpoints"].to<JsonArray>();
    for (const Endpoint &endpoint : device.endpoints)
    {
        JsonObject one = endpoints.add<JsonObject>();
        one["id"] = endpoint.id;
        one["device"] = endpoint.deviceId;
        JsonArray clusters = one["clusters"].to<JsonArray>();
        for (const uint16_t cluster : endpoint.clusters)
            clusters.add(cluster);
    }
    std::string text;
    serializeJson(doc, text);
    return text;
}

bool decode(const std::string &text, Device &device)
{
    JsonDocument doc;
    if (deserializeJson(doc, text) || doc["ieee"].size() != 8)
        return false;
    device = Device();
    for (int i = 0; i < 8; ++i)
        device.ieee[i] = doc["ieee"][i];
    device.name = doc["name"] | "";
    device.vendor = doc["vendor"] | "";
    device.model = doc["model"] | "";
    device.zoneType = doc["zone"] | 0;
    for (JsonObjectConst one : doc["endpoints"].as<JsonArrayConst>())
    {
        Endpoint endpoint;
        endpoint.id = one["id"] | 0;
        endpoint.deviceId = one["device"] | 0;
        for (JsonVariantConst cluster : one["clusters"].as<JsonArrayConst>())
            endpoint.clusters.push_back(cluster.as<uint16_t>());
        device.endpoints.push_back(endpoint);
    }
    return true;
}
}
