# zigbee2nmnw

Zigbee devices on NightMare Network, on Espressif's ESP Thread Border Router / Zigbee Gateway board. The ESP32-S3 runs everything; the ESP32-H2 is its Zigbee radio. The board is the Zigbee coordinator: it forms the network, admits devices and routes for them. Mains-powered Zigbee devices extend the range.

It reaches the network through the main gateway, over ESP-NOW. It joins no Wi-Fi network and has no IP address.

**State:** compiles for the S3 with ESP-IDF v6.1.1. Never run on hardware. Plan: [improvements/08-s31-and-zigbee.md](../../improvements/08-s31-and-zigbee.md).

Every paired device becomes a node of its own, named `zb-<its Zigbee address>`:

| Zigbee | NightMare |
| --- | --- |
| Lamp | `light:power`, `light:brightness` |
| Switch or plug, also with several outlets | `switch:power`, `switch:power_2`, ... |
| Temperature, humidity | `sensor:temperature`, `sensor:humidity` |
| Door or window contact | `sensor:open` |
| Battery | `battery:level` |

Not mapped yet: buttons and remotes, colour, motion and smoke, Tuya's own cluster.

- A new state is published when the device confirms it, not when it is asked for.
- A device is offline when it does not acknowledge a command, or is silent for three times its report interval: 3 hours, or 18 for a contact.
- After a restart, battery devices keep the status they had until they report again.

## Set up

```sh
# 1. The H2's radio firmware. It is packed into the S3's, which flashes the H2 itself.
cd $IDF_PATH/examples/openthread/ot_rcp && idf.py set-target esp32h2 && idf.py build

# 2. This firmware.
cd <this folder>
git submodule update --init                    # NightMareNetwork
cp include/creds.example.h include/creds.h    # fill in
idf.py set-target esp32s3
idf.py build
```

Tests, no board needed (`ArduinoJson` is the folder of that library):

```sh
g++ -std=c++17 -Wall -Wextra -Imain test/zcl_map_test.cpp main/zcl_map.cpp -o /tmp/zcl_map_test && /tmp/zcl_map_test
g++ -std=c++17 -Wall -Wextra -Imain -isystem ArduinoJson/src test/devices_test.cpp main/devices.cpp main/zcl_map.cpp -o /tmp/devices_test && /tmp/devices_test
```

## Board

| What | S3 pin |
| --- | --- |
| UART to the H2 | TX 18, RX 17 |
| H2 reset, H2 boot | 7, 8 |
| Radio coexistence (not enabled yet) | 10-13 |

- **USB2** is the S3: flash and read logs there. USB1 is the H2 and is only a fallback.
- There is no USB-serial chip, and the library's serial console reads a UART. Send commands to its console through the gateway:
  - `ZIGBEE JOIN 180` opens the network for three minutes
  - `ZIGBEE LIST` shows every device
  - `ZIGBEE NAME <address> <label>` sets the name people see
  - `ZIGBEE REMOVE <address>` unpairs it; do it while the board is connected
- Early samples had 4 MB of flash instead of 8. `partitions.csv` needs 8: check first with `esptool flash-id`.
- Zigbee is on channel 25, clear of ESP-NOW up to Wi-Fi channel 10 or so. Changing it later means pairing everything again.

## License

Licensed under the GNU Affero General Public License, Version 3. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Third-party dependencies retain their respective licenses.
