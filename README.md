<img src=".github/logo.svg" width="96" alt="">

# OG Bridge

Extend a Zigbee network over WiFi using two bridges, each made of two small boards: an ESP32-C6 and an ESP32-H2, or two ESP32-C6.  
Each bridge joins your existing Zigbee network as a router. The two bridges act as **direct radio neighbours over UDP** (a "virtual link"), which stretches the Zigbee mesh across any WiFi-connected locations. Routing and security stay with the Zigbee stack. See [VIRTUAL_LINK.md](VIRTUAL_LINK.md).

**Website with step-by-step instructions, wiring pictures and installer:** https://ogbridge.oldguydevelopment.com (German and English)

```
Zigbee device ──► radio+C6 (OG Bridge B) ══UDP/WiFi══ C6+radio (OG Bridge A) ──► Zigbee2MQTT coordinator
```

---

## Hardware

Per bridge:

| Item | Notes |
|------|-------|
| ESP32-C6 DevKit | WiFi, tunnel and Zigbee stack. Any variant with 4 MB flash |
| Radio board: ESP32-H2 DevKit or a second ESP32-C6 DevKit | Zigbee radio, connected with 4 wires. See [radio/](radio/README.md) for the differences, wiring and firmware |
| Button | The BOOT button of the C6, or a push button between GPIO1 and GND (no resistor needed) |
| WS2812B RGB LED | On GPIO8 (built into most ESP32-C6 DevKit boards) |

The C6 has only one radio. Running WiFi and Zigbee on it at once lost about half of the Zigbee frames, and devices could not join behind the tunnel. That is why each bridge has a second chip for the Zigbee radio, one chip alone is not supported.

There is a printable snap case for the two boards on a 5 × 7 cm perfboard in [case/](case/README.md).

---

## Features

- **WiFi setup portal** – on first boot the board opens an AP (`ogbridge-XXXXXX`). Connect and open `http://192.168.4.1`, choose your WiFi from the list with signal strength and enter the password. If the connection fails, the page says why: wrong password, network not found or signal too weak.
- **Web UI always available** – once connected to your router the config page is reachable at the board's local IP.
- **Zigbee router** – joins an existing network (does not create its own); esp-zigbee-lib 2.x (no ZBOSS).
- **Virtual link** – MAC frames for the peer go over UDP, broadcasts go over the air and UDP. Only the configured peer IP is accepted.
- **Confirmed delivery** – the peer confirms every tunnelled frame. Without confirmation it is repeated for up to 10 seconds.
- **Automatic reconnect** – resumes the stored Zigbee network on every reboot; retries WiFi up to 10 times before falling back to AP mode, and tries again every 5 minutes.
- **Update over WiFi** – with automatic return to the previous version if the new one does not work.
- **Status** – the web UI shows the Zigbee address, link state and frame counters (`GET /status`). `GET /link` shows the tunnel in detail, `GET /ping` asks the coordinator for an answer through the mesh.
- **Log for bug reports** – the web UI shows the log live. It survives a crash and restarts, and **Save as file** collects state and log without passwords and WiFi names.
- **State in Zigbee2MQTT and ZHA** – tunnel active or not, lost messages, WiFi signal and more, right after joining, see [Zigbee2MQTT and ZHA](#zigbee2mqtt-and-zha).
- **LED status indicators** via onboard WS2812B:

| Colour | Pattern | Meaning |
|--------|---------|---------|
| White | 300 ms flash on boot | LED self-test |
| White | Fast blink (4 Hz) for some seconds | **Identify** pressed in Home Assistant or Zigbee2MQTT: this is the box |
| Blue | Slow blink (1 Hz) | AP setup mode – waiting for WiFi config |
| Yellow | Fast blink (4 Hz) | Connecting to WiFi |
| Red | Slow blink (1 Hz) | In the WiFi, but not in a Zigbee network |
| Red | Fast blink (4 Hz) | The radio board does not answer. The page of the bridge tells what to check |
| Cyan | Fast blink (4 Hz) | Searching for a Zigbee network |
| Green | Solid | WiFi connected, Zigbee joined |
| Purple | 80 ms flash | Zigbee / UDP frame forwarded |

- **Button actions** (BOOT or GPIO1, on release):

| Hold time | Action |
|-----------|--------|
| 5 seconds | Not joined: join the Zigbee network (Z2M permit-join must be open). Joined: open the network for joining for 180 s |
| 10 seconds | Factory reset – wipes WiFi credentials and Zigbee stored network |
| 30 seconds or more | Ignored, in case the button is jammed |

---

## Building & Flashing

Requires [ESP-IDF v5.4+](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c6/get-started/) (tested with 5.4; esp-zigbee-lib 2.1.1 targets 5.5.x).

**Without a build environment:** the [website](https://ogbridge.oldguydevelopment.com/en/firmware.html) installs both boards from the browser. It always offers the [latest release](https://github.com/OldGuyDevGithub/ogbridge/releases/latest).

**New version:** put the number in `version.txt`, commit, push the tag `v<number>`. GitHub builds all boards and creates a pre-release. Test it, then mark it as the latest release, and the website takes it over within three hours.

First build the radio firmware and flash it to the radio board, see [radio/](radio/README.md). The main firmware contains it, for later updates over WiFi. Then connect the USB cable to the main C6:

> Upgrading from v1 firmware: the partition table changed (`zb_nvs` replaces `zb_storage`), so flash the complete image and join the Zigbee network again.

```bash
# Set target (only needed once)
idf.py set-target esp32c6

# Build, flash, and open serial monitor
idf.py build flash monitor
```

Stop the monitor: `Ctrl+]`

If the build stops with "The external radio (second chip) is required", delete the old `sdkconfig` and set the target again.

### Update over WiFi

In the web UI, tab **Firmware**: choose `build/ogbridge.bin` and upload it. Or:

```bash
curl -H "X-OGBridge: ota" --data-binary @build/ogbridge.bin http://<board-ip>/ota
```

- Settings and the Zigbee network are kept. The tunnel is down for about 15 seconds.
- The new firmware is on probation for a minute: it must reach WiFi and the radio board. If it crashes or fails for 5 minutes, the previous version returns. `GET /ota` shows the version and `on probation` or `confirmed`.
- Firmware from before 2026-12-25 has a different partition table. Update it once over USB with `idf.py flash`; settings and the Zigbee network are kept.
- The radio board is updated too: after the restart the main C6 sends it the firmware that is part of the file, in about 10 seconds. The radio board keeps its old firmware until the new one has worked for a minute. Tab **Firmware** shows what it runs.
- A radio board with firmware older than 0.10.4 needs the USB cable once. Until then it works on as before.
- There is no password. Anyone in your network can open the web UI and update the board.

---

## First-time setup

1. Flash the radio board and the main C6.
2. Connect your phone or PC to the `ogbridge-XXXXXX` WiFi network (open, no password).
3. Open `http://192.168.4.1` in a browser.
4. Choose your WiFi from the list and enter the password. Below about -75 dBm the connection does not last, put the board closer to the router or a repeater. For a hidden network tick **Advanced settings** and enter the name by hand.
5. Click **Save & Restart** – the board reboots and connects to your router. If the LED blinks blue again after a minute, open the page again, the reason is at the top.
   Once both boards are in your WiFi, open each one at its own IP address and enter the IP address of the other one.
6. In Zigbee2MQTT → click **Permit join (All)**.
7. Hold the button for **5 seconds** – the board scans and joins the Zigbee network.
8. Do steps 6–7 for **both** boards near the coordinator, then move the remote board to its location (see [VIRTUAL_LINK.md](VIRTUAL_LINK.md#commissioning)).
9. Pair the remote devices right there: **Permit join (All)**, then start pairing next to the remote bridge. Permit join through one bridge only can fail shortly after it was moved.

---

## Zigbee2MQTT and ZHA

Each bridge reports its own state. Zigbee2MQTT and ZHA create these entities by themselves when the bridge joins, nothing has to be installed:

| Entity | Meaning |
|---|---|
| Tunnel | on: the other bridge is heard. Off after 30 s without a sign of it |
| Tunnel problem | on when the tunnel is down, or one of the bridges lost a frame in the last minute |
| Missed messages | messages to the coordinator this bridge took from a device but could not pass on. A device that repeats its message counts again |
| WiFi signal dBm | signal of the access point, good from about -65 dBm |
| Lost packets | tunnel frames given up after 10 s |
| Tunnel delay | mean time until the other bridge confirms a frame, in ms |
| Uptime | hours since the last start |
| IP address ends with | last number of the bridge's address in your WiFi, for example 108 for 192.168.1.108. 0 without WiFi. Only numbers can appear by themselves; the whole address needs one of the two files below |

Tunnel and Tunnel problem are reported at once, all values every 5 minutes; the first ones arrive about a minute after joining. The counters start at 0 after a restart.

**Which box is which?** Press **Identify** on the page of the bridge, its LED blinks white for some seconds. Or compare the IP address with the one in your router.

**After an update from an older firmware** click **Interview** in Zigbee2MQTT, or **Reconfigure** in ZHA, once per bridge. The bridges do not have to join again.

**Alarm when the tunnel fails:** use Tunnel of the bridge **near the coordinator**. The remote bridge is cut off then and keeps its last value. To notice that the near bridge itself is off, enable [availability](https://www.zigbee2mqtt.io/guide/configuration/device-availability.html) in Zigbee2MQTT; the timeout can be set for each device.

### Optional: device picture and German names in Zigbee2MQTT

Without help Zigbee2MQTT shows a generic picture and calls the properties `binary_input_1`, `analog_input_1` and so on. The included converter adds the OG Bridge picture, German names and the properties `tunnel` (`aktiv` / `inaktiv`), `tunnel_problem`, `missed_messages`, `wifi_signal`, `lost_packets`, `tunnel_delay`, `uptime` and `ip_address`:

In Zigbee2MQTT (not in Home Assistant) open **Settings → Dev console → External converters**; in a narrow window only symbols are shown, the dev console is the bug. Create a converter named `ogbridge.mjs` and paste the content of [`z2m_converter/ogbridge.mjs`](z2m_converter/ogbridge.mjs). Or copy the file to the folder `external_converters` next to the `configuration.yaml` of Zigbee2MQTT and restart it. If external converters are turned off, set `enable_external_js: true` under `advanced`.

It is needed once and applies to every bridge, also to those that join later. Names can be changed in `VALUES` in the file.

### Optional: fitting icons in ZHA

Without help ZHA shows most values with an eye, the icon for "unknown", and a tick for Tunnel problem = on. The included description tells ZHA what the values are: Tunnel becomes connected / disconnected, Tunnel problem becomes OK / problem, the WiFi signal gets its unit and icon, the times get a clock, and the IP address is shown as a whole. Missed messages, Lost packets and IP address keep the eye. The bridges do not have to join again, the entities stay the same.

1. In the configuration folder of Home Assistant, next to `configuration.yaml`, create the folder `custom_zha_quirks` and copy [`zha_quirk/ogbridge.py`](zha_quirk/ogbridge.py) into it.
2. Add to `configuration.yaml`:

   ```yaml
   zha:
     custom_quirks_path: /config/custom_zha_quirks/
   ```

   If there is a line `zha:` already, only add the second line below it.
3. Restart Home Assistant.

Tested with ZHA 2.5.2 (Home Assistant 2026.12) on a simulated bridge, see `tools/test_zha_quirk.py`.

---

## Project structure

```
ogbridge/
├── main/               – Application source (C)
│   ├── main.c          – Boot sequence
│   ├── wifi.c          – AP/STA WiFi with fallback
│   ├── wifi_setup.c    – Network list and failure reason for the setup page (test: tools/test_wifi_setup.c)
│   ├── webserver.c     – HTTP config UI + captive portal
│   ├── zigbee_driver.c – Zigbee router (esp-zigbee-lib 2.x)
│   ├── zb_vlink.c      – virtual link: radio TX wrap + RX injection
│   ├── udp_comm.c      – UDP transport with confirmed delivery + HELLO to the peer ESP
│   ├── bridge_status.c – state of the bridge as Zigbee entities
│   ├── ota.c           – update over WiFi, return to the previous version
│   ├── radio_board.c   – waits for the radio board and updates it
│   ├── radio_line.c    – what both boards say to each other for that (test: tools/test_radio_line.c)
│   ├── rcp_src_match.c – waiting-data table of the external radio
│   ├── rcp_rx_channel.c – channel of received frames, dropped by ESP-IDF for the external radio
│   ├── radio_diag.c    – reception statistics and trace (`GET /radio`)
│   ├── crash_note.c    – logs the last crash after the restart
│   ├── led_status.c    – WS2812B status LED
│   └── button.c        – GPIO button (join / factory reset)
├── include/            – Shared headers
├── radio/              – Zigbee radio firmware for the second chip (ESP32-H2 or ESP32-C6)
├── case/               – 3D-printed case
├── docs/               – wiring pictures and the script that draws them
├── tools/release.py    – collects the files of a release, runs on GitHub for every version tag
├── tools/case_files.py – puts the case files on the website
├── version.txt         – version of both firmwares
├── z2m_converter/      – picture and German names for Zigbee2MQTT (optional)
├── zha_quirk/          – icons and units for ZHA (optional, test: tools/test_zha_quirk.py)
├── partitions.csv      – Custom 4 MB partition table
└── sdkconfig.defaults  – Build configuration defaults
```

---

## Support

If OG Bridge helps you, you can buy me a coffee: [Ko-fi](https://ko-fi.com/oldguydevelopment) or [Buy Me a Coffee](https://www.buymeacoffee.com/oldguydevelopment). It is voluntary, building your own stays free.

---

## License

Copyright (c) 2026 OldGuyDevelopment

- **Firmware, converter and documentation:** [PolyForm Noncommercial 1.0.0](LICENSE.md). Private use, building it yourself and changing it are free.
- **Case files** in [`case/`](case/README.md): [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/).
- **Not allowed without written permission:** selling this software or devices with it, or any other commercial use.
- **Name and logos** of OG Bridge and OldGuyDevelopment are not covered by these licenses.

Third-party components keep their own licenses, among them ESP-IDF, esp-zigbee-lib and led_strip by Espressif (Apache 2.0) and OpenThread (BSD 3-Clause) in the radio firmware.
