// zigbee2nmnw: Zigbee devices on NightMare Network, on Espressif's Thread
// border router / Zigbee gateway board (ESP32-S3 host, ESP32-H2 radio).
//
// The board joins the main gateway over ESP-NOW as a bridge. It runs the Zigbee
// network and publishes one hosted node for every paired device.
#include <Core/NightMareCommand.h>
#include <Gateway/HostedNodes.h>
#include <Gateway/NightMareGateway.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <map>
#include <nvs_flash.h>
#include <string>

#include "devices.h"
#include "store.h"
#include "zigbee_stack.h"

namespace Hosted = NightMare::HostedNodes;

static const char *TAG = "z2n";
static constexpr uint16_t BasicCluster = 0x0000, OnOffCluster = 0x0006, LevelCluster = 0x0008, ZoneCluster = 0x0500;
static constexpr uint16_t VendorAttribute = 0x0004, ModelAttribute = 0x0005, ZoneTypeAttribute = 0x0001;

struct Known
{
    devices::Device device;
    std::vector<devices::Link> links;
    int64_t heardMs = 0;
    bool reachable = true;
};
static std::map<std::string, Known> s_known; // by address; main task only

// --- From the Zigbee task to this one ------------------------------------------------

enum class What : uint8_t
{
    Seen,
    Left,
    Endpoint,
    Interviewed,
    Report,
    Text,
    Unreachable,
};
struct Event
{
    What what;
    uint8_t ieee[8];
    uint8_t endpoint = 0;
    uint8_t count = 0; // clusters or characters; for Interviewed, whether it is complete
    uint16_t cluster = 0;
    uint16_t attribute = 0; // or the device id
    int64_t raw = 0;
    union
    {
        uint16_t clusters[16];
        char text[32];
    };
};
static QueueHandle_t s_events;

static Event event(What what, const uint8_t *ieee)
{
    Event e = {};
    e.what = what;
    memcpy(e.ieee, ieee, sizeof(e.ieee));
    return e;
}
static void post(const Event &e)
{
    if (xQueueSend(s_events, &e, 0) != pdTRUE)
        ESP_LOGE(TAG, "too many Zigbee events at once: one was lost");
}

static const zigbee_events_t Callbacks = {
    .seen = [](const uint8_t *ieee) { post(event(What::Seen, ieee)); },
    .left = [](const uint8_t *ieee) { post(event(What::Left, ieee)); },
    .endpoint =
        [](const uint8_t *ieee, uint8_t endpoint, uint16_t deviceId, const uint16_t *clusters, uint8_t count) {
            Event e = event(What::Endpoint, ieee);
            e.endpoint = endpoint;
            e.attribute = deviceId;
            e.count = std::min<size_t>(count, sizeof(e.clusters) / sizeof(e.clusters[0]));
            memcpy(e.clusters, clusters, e.count * sizeof(uint16_t));
            post(e);
        },
    .interviewed =
        [](const uint8_t *ieee, bool complete) {
            Event e = event(What::Interviewed, ieee);
            e.count = complete;
            post(e);
        },
    .report =
        [](const uint8_t *ieee, uint8_t endpoint, uint16_t cluster, uint16_t attribute, int64_t raw) {
            Event e = event(What::Report, ieee);
            e.endpoint = endpoint;
            e.cluster = cluster;
            e.attribute = attribute;
            e.raw = raw;
            post(e);
        },
    .text =
        [](const uint8_t *ieee, uint16_t cluster, uint16_t attribute, const char *text, uint8_t length) {
            Event e = event(What::Text, ieee);
            e.cluster = cluster;
            e.attribute = attribute;
            e.count = std::min<size_t>(length, sizeof(e.text));
            memcpy(e.text, text, e.count);
            post(e);
        },
    .no_answer = [](const uint8_t *ieee) { post(event(What::Unreachable, ieee)); },
};

// --- Devices -----------------------------------------------------------------------

static int64_t nowMs() { return esp_timer_get_time() / 1000; }

// Publishes what the device is now. Its status follows once it is heard.
static void describe(const std::string &address, Known &known)
{
    known.links = devices::links(known.device);
    Hosted::Description d;
    d.address = address;
    d.transport = "ZIGBEE";
    d.name = known.device.name;
    d.vendor = known.device.vendor;
    d.model = known.device.model;
    d.types = devices::types(known.links);
    for (const devices::Link &link : known.links)
    {
        Hosted::Resource resource;
        resource.name = link.resource;
        resource.writable = link.writable;
        resource.type = link.kind == zclmap::Kind::Boolean   ? NetValueType::BOOLEAN
                        : link.kind == zclmap::Kind::Integer ? NetValueType::INTEGER
                                                             : NetValueType::FLOAT;
        d.resources.push_back(resource);
    }
    if (!Hosted::add(d))
        ESP_LOGE(TAG, "%s cannot be published", address.c_str());
}

// Asks for reports, and for the values now.
static void configure(const Known &known)
{
    const uint8_t *ieee = known.device.ieee;
    for (const devices::Endpoint &endpoint : known.device.endpoints)
        if (std::find(endpoint.clusters.begin(), endpoint.clusters.end(), ZoneCluster) != endpoint.clusters.end())
        {
            zigbee_enroll(ieee, endpoint.id);
            zigbee_read(ieee, endpoint.id, ZoneCluster, ZoneTypeAttribute);
        }
    for (const devices::Link &link : known.links)
    {
        devices::Reporting r;
        if (devices::reporting(link.cluster, r) &&
            !zigbee_report(ieee, link.endpoint, link.cluster, link.attribute, r.type, r.shortest, r.longest, r.change))
            ESP_LOGW(TAG, "no reports of %s", link.resource.c_str());
        zigbee_read(ieee, link.endpoint, link.cluster, link.attribute);
    }
}

static void onInterviewed(const std::string &address, Known &known, bool complete)
{
    if (!complete || known.device.endpoints.empty())
    {
        ESP_LOGW(TAG, "%s did not answer every question; it is asked again when it returns", address.c_str());
        known.device.endpoints.clear();
        return;
    }
    describe(address, known);
    store::save(known.device);
    ESP_LOGW(TAG, "%s offers %u values", address.c_str(), (unsigned)known.links.size());
    configure(known);
    const uint8_t first = known.device.endpoints.front().id;
    zigbee_read(known.device.ieee, first, BasicCluster, VendorAttribute);
    zigbee_read(known.device.ieee, first, BasicCluster, ModelAttribute);
}

// Something about the device itself, learnt after the interview.
static void learnt(const std::string &address, Known &known)
{
    const size_t before = known.links.size();
    describe(address, known);
    store::save(known.device);
    if (known.links.size() != before)
        configure(known);
}

static void handle(const Event &e)
{
    const std::string address = zclmap::address(e.ieee);
    auto found = s_known.find(address);
    if (e.what == What::Seen)
    {
        const bool isNew = found == s_known.end();
        Known &known = s_known[address];
        memcpy(known.device.ieee, e.ieee, sizeof(e.ieee));
        ESP_LOGW(TAG, "%s %s", address.c_str(), isNew ? "joined" : "is back");
        if (known.device.endpoints.empty())
            zigbee_interview(e.ieee);
        else
            configure(known); // it may have been reset
        found = s_known.find(address);
    }
    if (found == s_known.end())
    {
        // Paired, but its description was lost: ask again.
        if (e.what == What::Report)
        {
            memcpy(s_known[address].device.ieee, e.ieee, sizeof(e.ieee));
            zigbee_interview(e.ieee);
        }
        return;
    }
    Known &known = found->second;
    if (e.what == What::Left || e.what == What::Unreachable)
    {
        known.reachable = false;
        Hosted::lost(address);
        return;
    }
    known.heardMs = nowMs();
    known.reachable = true;
    Hosted::heard(address);

    std::string resource, text;
    switch (e.what)
    {
    case What::Endpoint:
    {
        auto &list = known.device.endpoints;
        list.erase(std::remove_if(list.begin(), list.end(), [&](const devices::Endpoint &o) { return o.id == e.endpoint; }),
                   list.end());
        list.push_back({e.endpoint, e.attribute, {e.clusters, e.clusters + e.count}});
        std::sort(list.begin(), list.end(), [](const devices::Endpoint &a, const devices::Endpoint &b) { return a.id < b.id; });
        break;
    }
    case What::Interviewed:
        onInterviewed(address, known, e.count != 0);
        break;
    case What::Text:
    {
        const std::string value(e.text, e.count);
        std::string &field = e.attribute == VendorAttribute ? known.device.vendor : known.device.model;
        if (e.cluster == BasicCluster && (e.attribute == VendorAttribute || e.attribute == ModelAttribute) && field != value)
        {
            field = value;
            learnt(address, known);
        }
        break;
    }
    case What::Report:
        if (e.cluster == ZoneCluster && e.attribute == ZoneTypeAttribute)
        {
            if (known.device.zoneType != e.raw)
            {
                known.device.zoneType = static_cast<uint16_t>(e.raw);
                learnt(address, known);
            }
        }
        else if (devices::read(known.device, e.endpoint, e.cluster, e.attribute, e.raw, resource, text))
            Hosted::setValue(address, resource, text);
        else
            ESP_LOGI(TAG, "%s/%u cluster 0x%04x attribute 0x%04x = %lld: not mapped", address.c_str(), e.endpoint,
                     e.cluster, e.attribute, static_cast<long long>(e.raw));
        break;
    default:
        break;
    }
}

// A request for a device, already checked by the library. The new state is
// published when the device reports it, not before.
static void onSet(const std::string &address, const std::string &resource, const std::string &text)
{
    const auto found = s_known.find(address);
    if (found == s_known.end())
        return;
    const uint8_t *ieee = found->second.device.ieee;
    for (const devices::Link &link : found->second.links)
    {
        if (link.resource != resource)
            continue;
        bool sent = false;
        if (link.cluster == OnOffCluster)
            sent = zigbee_on_off(ieee, link.endpoint, text == "true");
        else if (link.cluster == LevelCluster)
        {
            const long long brightness = std::atoll(text.c_str());
            if (brightness < 0 || brightness > 255)
                return;
            sent = zigbee_level(ieee, link.endpoint, zclmap::levelFromBrightness(static_cast<int>(brightness)));
        }
        if (!sent)
        {
            ESP_LOGW(TAG, "%s: %s was not sent", address.c_str(), resource.c_str());
            return;
        }
        // Not every device reports a change it was told to make.
        for (const devices::Link &same : found->second.links)
            if (same.endpoint == link.endpoint && same.writable)
                zigbee_read(ieee, same.endpoint, same.cluster, same.attribute);
        return;
    }
}

static void checkSilence()
{
    for (auto &entry : s_known)
    {
        Known &known = entry.second;
        const int64_t limitMs = static_cast<int64_t>(devices::silenceLimit(known.links)) * 1000;
        if (known.reachable && limitMs != 0 && nowMs() - known.heardMs > limitMs)
        {
            known.reachable = false;
            Hosted::lost(entry.first);
        }
    }
}

// --- Console -----------------------------------------------------------------------

// ZIGBEE JOIN <seconds>            let devices join (0 closes the network, 254 at most)
// ZIGBEE LIST                      every paired device
// ZIGBEE NAME <address> <label>    the label people see
// ZIGBEE REMOVE <address>          unpair it and clear what was published for it
static NightMareResults resolveAppCommand(const NightMareMessage &message)
{
    NightMareResults result;
    result.result = false;
    if (message.command != "ZIGBEE")
    {
        result.response = "Unknown command: " + message.command + " (app: ZIGBEE JOIN|LIST|NAME|REMOVE)";
        return result;
    }
    const std::string &action = message.args[0];
    const auto found = s_known.find(message.args[1]);
    if (action == "JOIN")
    {
        const int seconds = message.args[1].empty() ? -1 : std::atoi(message.args[1].c_str());
        result.result = seconds >= 0 && seconds <= 254 && zigbee_permit_join(static_cast<uint8_t>(seconds));
        result.response = seconds < 0 || seconds > 254 ? "Usage: ZIGBEE JOIN <0-254 seconds>"
                          : !result.result             ? "The Zigbee network is not up yet"
                          : seconds == 0               ? "Closed to new devices"
                                                       : "Open to new devices for " + std::to_string(seconds) + " s";
    }
    else if (action == "LIST")
    {
        result.result = true;
        for (const auto &entry : s_known)
        {
            const devices::Device &d = entry.second.device;
            result.response += entry.first + "  " + (entry.second.reachable ? "" : "(not answering) ") + d.name + "  " +
                               d.vendor + " " + d.model + "\n";
        }
        if (s_known.empty())
            result.response = "No devices";
    }
    else if ((action == "NAME" || action == "REMOVE") && found == s_known.end())
        result.response = "No such device";
    else if (action == "NAME" && !message.args[2].empty())
    {
        found->second.device.name = message.args[2];
        describe(found->first, found->second);
        result.result = store::save(found->second.device);
        result.response = result.result ? "OK" : "Named, but not saved";
    }
    else if (action == "REMOVE")
    {
        const bool told = zigbee_remove(found->second.device.ieee);
        Hosted::remove(found->first);
        store::erase(found->second.device);
        s_known.erase(found);
        result.result = true;
        result.response = told ? "Removed" : "Removed here; the device did not hear it, so reset it too";
    }
    else
        result.response = "Usage: ZIGBEE JOIN <seconds> | LIST | NAME <address> <label> | REMOVE <address>";
    return result;
}

extern "C" void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);

    s_events = xQueueCreate(64, sizeof(Event));
    ESP_ERROR_CHECK(s_events == nullptr ? ESP_ERR_NO_MEM : ESP_OK);
    setCommandResolver(resolveAppCommand);
    if (!NightMareGateway_init(NightMareGatewayConfig()))
        ESP_LOGE(TAG, "Gateway did not start: check its configuration");
    Hosted::onSet(onSet);
    for (const devices::Device &device : store::load())
    {
        const std::string address = zclmap::address(device.ieee);
        Known &known = s_known[address];
        known.device = device;
        known.heardMs = nowMs();
        describe(address, known);
    }
    if (!zigbee_start(&Callbacks))
        ESP_LOGE(TAG, "Zigbee did not start");

    // Mains-powered devices answer at once and are shown at once. Battery ones
    // keep the status they had until their next report.
    bool asked = false;
    int64_t nextCheckMs = 0;
    while (true)
    {
        Event e;
        if (xQueueReceive(s_events, &e, pdMS_TO_TICKS(20)) == pdTRUE)
            do
                handle(e);
            while (xQueueReceive(s_events, &e, 0) == pdTRUE);
        NightMareGateway_tick();
        if (!asked && zigbee_ready())
        {
            asked = true;
            for (const auto &entry : s_known)
                for (const devices::Link &link : entry.second.links)
                    zigbee_read(entry.second.device.ieee, link.endpoint, link.cluster, link.attribute);
        }
        if (nowMs() >= nextCheckMs)
        {
            nextCheckMs = nowMs() + 60000;
            checkSilence();
        }
    }
}
