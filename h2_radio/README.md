# ESP32-H2 as Zigbee radio

Each OG Bridge consists of two boards:

- **ESP32-C6**: WiFi, tunnel, Zigbee stack, web UI (firmware in the main folder)
- **ESP32-H2**: only the Zigbee radio (firmware from this folder)

## Why a second chip

The C6 has one 2.4 GHz radio for WiFi and Zigbee. Measured with WiFi
connected, it received 46 % of the frames that its better Zigbee neighbours
sent. Giving Zigbee a higher priority raised that to 94 %, but then 9 of 20
pings were lost on WiFi. Devices could not join behind the tunnel. With the H2
as radio it was 90 %, with no lost pings, and joining works.

## Wiring

Same for both pairs. The names are the ones printed on the boards.

| ESP32-C6 | ESP32-H2-DevKitM-1 | Purpose |
|---|---|---|
| 10 | 5 | H2 sends |
| 11 | 4 | C6 sends |
| 5V | 5V | supply for the second board |
| G | G | ground, any G pin |

![Wiring, seen from above](../docs/wiring.svg)

ESP32-C6-WROOM-1 on the metal lid is only the name of the module, and boards of
different designs use it. The pictures show a board about 28 mm wide with 5V, G,
9, 18, 19 in the right pin row, from bottom to top, for example the nanoESP32-C6
by MuseLab. An ESP32-C6-DevKitC-1 by Espressif works too, but its pins are in
other places: follow the names, not the picture. Some boards say GND instead of G.

On a 5 x 7 cm perfboard, solder side. The wires keep clear of the places where
the board rests in the [case](../case/README.md):

![Solder side](../docs/board-bottom.svg)

Where the boards sit: [docs/board-top.svg](../docs/board-top.svg). All pictures
are drawn by [docs/wiring.py](../docs/wiring.py).

- **Plug in only one USB cable at a time**, at the C6 or at the H2. The other
  board is supplied through the 5V wire.
- In normal use the cable is at the C6.
- Keep the 2-pin jumper (J5) on the H2 board.

## Build and flash

Needs the same ESP-IDF as the main project (5.4). With the USB cable at the H2:

```bash
cd h2_radio
idf.py set-target esp32h2     # only once
idf.py -p <port> flash
```

The H2 stores nothing about the Zigbee network, so any H2 fits any C6. The
Zigbee address and the network key stay in the C6. The H2 needs no pairing
with the C6 either: the wires decide which boards belong together.

A log line of the C6 shows that it found its H2:
`co-processor reset: RESET_POWER_ON`.
