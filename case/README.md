# zigbridge case

Flat two-part snap case for an ESP32-C6-DevKitC-1 **without pin headers**.
Outside: 29.1 × 61.7 × 8.8 mm.

![Preview](preview.png)

- RESET and BOOT are pressed through two spring tongues in the lid (`RST`, `JOIN`). The plastic itself pushes them back.
- Only the port marked `USB` on the board is open.
- The RGB LED shines through a thin spot in the `RST` tongue.

> **Not test-printed yet.** Positions come from Espressif's [board drawing (v1.2)](https://dl.espressif.com/dl/schematics/esp32-c6-devkitc-1-dimensions_v1.2.pdf). It contains no heights, and compatible boards may differ. Check the measurements below first.

## Check your board

| What | Assumed | Parameter |
|------|---------|-----------|
| Board outline | 25.4 × 51.8 mm, antenna sticks out 6.35 mm | `pcb_w`, `pcb_l`, `ant_l` |
| Button centres | 12.8 mm from the USB edge, 7.7 mm (RESET) and 17.7 mm (BOOT) from the left edge | `btn_y`, `rst_x`, `boot_x` |
| Button plunger above the board | 2.0 mm | `btn_h` |
| Tallest part above the board | 3.2 mm | `top_h` |
| Solder joints below the board | up to 1.2 mm | `under_h` |
| Port that stays open | `USB` (right, antenna pointing up) | `usb_port` |

`btn_h` matters most: if it is too small, the closed lid keeps the buttons pressed and the board does not start.

Some boards carry a jumper on a two-pin header (`J5`, `ESP_3V3`) next to the module. It is too tall for this case. Either replace it with a soldered bridge or set `j5_opening = true`.

## Print

| Setting | Value |
|---------|-------|
| Files | `zigbridge_case_base.stl`, `zigbridge_case_lid.stl`, already in print position |
| Material | PETG (tougher tongues and snaps) or PLA |
| Nozzle / layer | 0.4 mm / 0.2 mm |
| Walls | 3 |
| Infill | 100 % |
| Supports | none |

Print the lid first and hold it against the board: this shows whether the buttons line up. If it closes too tightly, increase `fit` or reduce `bump`.

To open the case, push a fingernail or a flat screwdriver into the slot at the antenna end.

## Buttons

`JOIN` is the BOOT button (GPIO9) and needs firmware that reads it. Hold it for 5 to 9 s to join or open the network, 10 to 30 s for a factory reset. Do not press it while plugging in the board, otherwise the ESP starts in download mode. Unplugging and plugging in again fixes that.

## Change the model

Open `zigbridge_case.scad` in [OpenSCAD](https://openscad.org/), adjust the values at the top, set `part` to `base` or `lid`, render with F6 and export the STL with F7.
