# zigbridge

Extend a Zigbee network over WiFi using two ESP32-C6 boards.  
Each board joins your existing Zigbee network as a router and tunnels ZCL frames to its peer over UDP, effectively stretching the network across any WiFi-connected locations.

```
Zigbee device ──► ESP32-C6 (zigbridge A) ──UDP/WiFi──► ESP32-C6 (zigbridge B) ──► Zigbee2MQTT coordinator
```

---

## Hardware

| Item | Notes |
|------|-------|
| ESP32-C6 DevKit | Any variant with 4 MB flash |
| Momentary push button | Between GPIO1 and GND – no resistor needed (internal pull-up) |
| WS2812B RGB LED | On GPIO8 (built into most ESP32-C6 DevKit boards) |

---

## Features

- **WiFi setup portal** – on first boot the board opens an AP (`zigbridge-XXXXXX`). Connect and open `http://192.168.4.1` to enter your home WiFi credentials and the peer ESP's IP address.
- **Web UI always available** – once connected to your router the config page is reachable at the board's local IP.
- **Zigbee router** – joins an existing network (does not create its own). Forwards all received ZCL frames to the peer over UDP and injects frames received from UDP into the local Zigbee network.
- **Automatic reconnect** – rejoins stored Zigbee network on every reboot; retries WiFi up to 3 times before falling back to AP mode.
- **LED status indicators** via onboard WS2812B:

| Colour | Pattern | Meaning |
|--------|---------|---------|
| White | 300 ms flash on boot | LED self-test |
| Blue | Slow blink (1 Hz) | AP setup mode – waiting for WiFi config |
| Yellow | Fast blink (4 Hz) | Connecting to WiFi / scanning for Zigbee |
| Green | Solid | WiFi connected, Zigbee joined |
| Purple | 80 ms flash | Zigbee / UDP frame forwarded |

- **Button actions** (GPIO1):

| Hold time | Action |
|-----------|--------|
| 5 seconds | Join Zigbee network (Z2M permit-join must be open) |
| 10 seconds | Factory reset – wipes WiFi credentials and Zigbee stored network |

---

## Building & Flashing

Requires [ESP-IDF v5.4+](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c6/get-started/).

```bash
# Set target (only needed once)
idf.py set-target esp32c6

# Build, flash, and open serial monitor
idf.py build flash monitor
```

Stop the monitor: `Ctrl+]`

---

## First-time setup

1. Flash the firmware.
2. Connect your phone or PC to the `zigbridge-XXXXXX` WiFi network (open, no password).
3. Open `http://192.168.4.1` in a browser.
4. Enter your home WiFi SSID, password, and the IP address of the peer zigbridge ESP.
5. Click **Save & Restart** – the board reboots and connects to your router.
6. In Zigbee2MQTT → click **Permit join (All)**.
7. Hold the button for **5 seconds** – the board scans and joins the Zigbee network.

---

## Zigbee2MQTT integration

Install the included external converter so Z2M recognises the device:

1. Copy [`z2m_converter/zigbridge.js`](z2m_converter/zigbridge.js) to `/config/zigbee2mqtt/zigbridge.js` on Home Assistant.
2. Add to `/config/zigbee2mqtt/configuration.yaml`:
   ```yaml
   external_converters:
     - zigbridge.js
   ```
3. Restart Zigbee2MQTT.

The device will appear as **zigbridge-01** (vendor: OldGuyDev) in the Z2M device list.

---

## Project structure

```
zigbridge/
├── main/               – Application source (C)
│   ├── main.c          – Boot sequence
│   ├── wifi.c          – AP/STA WiFi with fallback
│   ├── webserver.c     – HTTP config UI + captive portal
│   ├── zigbee_driver.c – Zigbee router, frame forwarding
│   ├── udp_comm.c      – UDP tunnel to peer ESP
│   ├── led_status.c    – WS2812B status LED
│   └── button.c        – GPIO button (join / factory reset)
├── include/            – Shared headers
├── z2m_converter/      – Zigbee2MQTT external converter
├── partitions.csv      – Custom 4 MB partition table
└── sdkconfig.defaults  – Build configuration defaults
```

---

## License

MIT