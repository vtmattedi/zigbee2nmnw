#pragma once
// The Zigbee side: this board is the coordinator, so it forms the network,
// admits devices and routes for them. The H2 is only its radio.
// `ieee` is always eight bytes, least significant first.
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// All of these run on the Zigbee task: hand the work over, do not block.
typedef struct
{
    void (*seen)(const uint8_t *ieee); // joined, or is back
    void (*left)(const uint8_t *ieee);
    // One call for each endpoint, then interviewed().
    void (*endpoint)(const uint8_t *ieee, uint8_t endpoint, uint16_t device_id, const uint16_t *clusters, uint8_t count);
    void (*interviewed)(const uint8_t *ieee, bool complete);
    // One attribute that arrived, sign-extended.
    void (*report)(const uint8_t *ieee, uint8_t endpoint, uint16_t cluster, uint16_t attribute, int64_t raw);
    // A text attribute, not terminated.
    void (*text)(const uint8_t *ieee, uint16_t cluster, uint16_t attribute, const char *text, uint8_t length);
    // The device did not acknowledge a command.
    void (*no_answer)(const uint8_t *ieee);
} zigbee_events_t;

// Starts the stack on its own task. `events` must stay valid.
bool zigbee_start(const zigbee_events_t *events);
// True once the network is formed or restored.
bool zigbee_ready(void);

// The rest is safe from any task, and false when it could not be sent.

// Lets devices join for `seconds` (0 closes the network).
bool zigbee_permit_join(uint8_t seconds);
// Asks the device for its endpoints and what each one serves.
bool zigbee_interview(const uint8_t *ieee);
// Reads one attribute; it arrives in report() or text().
bool zigbee_read(const uint8_t *ieee, uint8_t endpoint, uint16_t cluster, uint16_t attribute);
// Asks for reports of one attribute. Intervals in seconds; `change` is ignored for on/off.
bool zigbee_report(const uint8_t *ieee, uint8_t endpoint, uint16_t cluster, uint16_t attribute, uint8_t type,
                   uint16_t shortest, uint16_t longest, uint32_t change);
// Makes a door contact send its changes here.
bool zigbee_enroll(const uint8_t *ieee, uint8_t endpoint);
bool zigbee_on_off(const uint8_t *ieee, uint8_t endpoint, bool on);
// 0-254; also switches on, or off at 0.
bool zigbee_level(const uint8_t *ieee, uint8_t endpoint, uint8_t level);
// Tells the device to leave the network.
bool zigbee_remove(const uint8_t *ieee);

#ifdef __cplusplus
}
#endif
