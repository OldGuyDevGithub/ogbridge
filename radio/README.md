# The second chip: Zigbee radio

Each OG Bridge consists of two boards:

- **Main C6** (ESP32-C6): WiFi, tunnel, Zigbee stack, web UI (firmware in the main folder)
- **Radio board**: only the Zigbee radio (firmware from this folder). Either an
  **ESP32-H2** or a **second ESP32-C6**

| | ESP32-H2 | second ESP32-C6 |
|---|---|---|
| Tested | in daily use since 2026-12-24 | builds, not yet tested on a board (2026-12-26) |
| Current while listening / sending at 20 dBm | 25 / 140 mA | 74 / 305 mA |
| Sensitivity | -102.5 dBm | -104 dBm |
| Good to know | cannot be mixed up with the main C6 | only one type of board to buy |

The figures come from the data sheets of Espressif. The main firmware is the
same for both, and a bridge with an H2 can work with a bridge with two C6.

## Why a second chip

The C6 has one 2.4 GHz radio for WiFi and Zigbee. Measured with WiFi
connected, it received 46 % of the frames that its better Zigbee neighbours
sent. Giving Zigbee a higher priority raised that to 94 %, but then 9 of 20
pings were lost on WiFi. Devices could not join behind the tunnel. With an H2
as radio it was 90 %, with no lost pings, and joining works.
Over 20 hours of normal use it was 93 % (2026-12-26, 11 neighbours at -90 dBm or
better, on one bridge). Two C6 have not been measured yet.

## Wiring

The same for both radio boards. The names are the ones printed on the boards.

| Main C6 | Radio board (H2 or C6) | Purpose |
|---|---|---|
| 10 | 5 | radio sends |
| 11 | 4 | main C6 sends |
| 5V | 5V | supply for the radio board |
| G | G | ground, any G pin |

ESP32-C6-WROOM-1 on the metal lid is only the name of the module, and boards of
different designs use it. The pictures show a board about 28 mm wide with 5V, G,
9, 18, 19 in the right pin row, from bottom to top, for example the nanoESP32-C6
by MuseLab. An ESP32-C6-DevKitC-1 by Espressif works too, but its pins are in
other places: follow the names, not the picture. Some boards say GND instead of G.

### With an ESP32-H2-DevKitM-1

![Wiring with an H2, seen from above](../docs/wiring.svg)

On a 5 x 7 cm perfboard, solder side. The wires keep clear of the places where
the board rests in the [case](../case/README.md):

![Solder side with an H2](../docs/board-bottom.svg)

Where the boards sit: [docs/board-top.svg](../docs/board-top.svg). Keep the
2-pin jumper (J5) on the H2 board.

### With a second ESP32-C6

![Wiring with two C6, seen from above](../docs/wiring-c6.svg)

Both C6 sit at the same height, side by side.

![Where the two C6 sit](../docs/board-top-c6.svg)

![Solder side with two C6](../docs/board-bottom-c6.svg)

All pictures are drawn by [docs/wiring.py](../docs/wiring.py).

### Power

- **Plug in only one USB cable at a time**, at the main C6 or at the radio
  board. The other board is supplied through the 5V wire.
- In normal use the cable is at the main C6.

## Build and flash

Needs the same ESP-IDF as the main project (5.4). With the USB cable at the
radio board:

```bash
cd radio
idf.py set-target esp32h2     # or esp32c6; deletes the old build
idf.py -p <port> flash
```

The radio board stores nothing about the Zigbee network, so any radio board
fits any main C6. The Zigbee address and the network key stay in the main C6.
They need no pairing with each other either: the wires decide which boards
belong together.

Two C6 mixed up while flashing? Nothing breaks, flash them again.

A log line of the main C6 shows that it found its radio:
`co-processor reset: RESET_POWER_ON`.
