# OG Bridge case

Two-part snap case for the two boards of an OG Bridge, soldered side by side onto a 5 × 7 cm perfboard: an ESP32-C6 and an ESP32-H2, or two ESP32-C6. The base is the same for both, only the lid differs.
It fits a C6 board with the ESP32-C6-WROOM-1 module that is about 28 mm wide, with the pin rows ten holes apart and BOOT on the left (for example the nanoESP32-C6 by MuseLab), and for the radio an ESP32-H2-DevKitM-1 or a second C6 board of the same kind. The ESP32-C6-DevKitC-1 by Espressif has the same module but is narrower and has its buttons in other places, so it does not fit.
Outside: 74.6 × 62.6 × 23.7 mm.

![Preview](preview_c6_h2.png)

- The perfboard rests on its four corners and on four bars that reach 10 mm below it from the front and back wall, with 7 mm of room for pins and solder. Pegs reach 3 mm through its corner holes, so it does not slip off while the case is open. The closed lid holds it down.
- Only the right USB port of the main C6 is open (antennas pointing up). Depending on the board it is marked `USB` or `ESP32C6`. The rounded opening (14.6 × 8.6 mm) fits the moulded part of the plug.
- The lid has an opening for the status LED of the main C6. The lid for the H2 has two more, for the RGB LED of the H2 (not used by the current firmware) and its small 3.3 V LED.
- `RESET` and `JOIN` press the RST and BOOT buttons of the main C6 through two spring tongues in the lid, shaped like a lollipop. The plastic itself pushes them back.
- The logo and the button names are engraved 0.6 mm deep. The company logo is raised on the floor, below the perfboard.

> **Test-printed on 2026-12-25, fits one assembled unit.** The lettering on the lid was changed afterwards (larger, new name), that lid has not been printed yet. Positions were measured in photos of these boards (about ±0.4 mm), so check the measurements below if yours are soldered differently.
>
> **Two C6: not printed or tried with real boards yet** (2026-12-26). In the model nothing touches. For the last pin of the second C6, one corner support of the base got a cut-out after the test print.

## Check your board

| What | Assumed | Parameter |
|------|---------|-----------|
| Pins and solder below the perfboard | up to 7 mm (measured) | `pins_h` |
| Button plunger above the C6 board | 2.0 mm (measured 2.1) | `btn_h` |
| Perfboard to underside of the ESP boards | 2.54 mm (pin headers soldered in directly, no sockets) | `gap_h` |
| Underside of the perfboard to the top of the H2 jumper | 13 mm (measured), plus 0.5 mm of air | `top_h`, `air` |
| C6 USB port past the edge of the perfboard | 5 mm | `overhang` |
| Corner holes, centre to centre | about 64.7 × 43.8 mm, 3 mm wide; the pegs allow ±0.6 mm | `hole_dx`, `hole_dy`, `peg_d` |
| Position on the hole grid, antennas pointing up | counted from the left: pins of the main C6 in columns 2 and 12, first pin in row 3. Second C6 in columns 14 and 24, also from row 3. H2 in columns 15 and 24, first pin in row 2 ([picture](../docs/board-top.svg), [with two C6](../docs/board-top-c6.svg)) | `usb`, `led_c6`, `led_h2`, `led_pwr`, `c6r` |

`btn_h` matters most: if it is too small, the closed lid keeps a button pressed and the board does not start or keeps resetting. There is about 0.7 mm of free travel. If a tongue still touches, shorten its plunger with a file; if it does not reach the button, reduce `btn_gap`.

If a wire runs across a corner hole, push it aside before inserting the board. The bars lie between the pin rows, 13.5 to 17.5 mm and 52.5 to 56.5 mm from the left edge. Keep the first 10 mm there free of solder, or move the bars with `bar_x`.

Corner holes differ between perfboards. If the pegs do not fit, cut them off or set `peg_d = 0`; the edges still hold the board in place.

## Print

| Setting | Value |
|---------|-------|
| Files | `ogbridge_c6_h2_case_base.stl` for both, and the lid `ogbridge_c6_h2_case_lid.stl` (C6 and H2) or `ogbridge_c6_c6_case_lid.stl` (two C6), already in print position |
| Material | PETG (tougher snaps) or PLA |
| Nozzle / layer | 0.4 mm / 0.2 mm |
| Walls | 3 |
| Infill | 20 % |
| Supports | none |

For a two-coloured lid, change the filament after 0.6 mm (after the third 0.2 mm layer). The lid prints face down, so the grooves then show the second colour.

If the lid closes too tightly, increase `fit` or reduce `bump`. The company logo has lines of 0.45 mm. In Cura, use the Arachne wall generator of version 5 or turn on "Print Thin Walls" in older versions.

If the letters on the lid close up, the first layer is squeezed too flat: set "Initial Layer Horizontal Expansion" in Cura to about -0.1 mm, or enlarge the letters with `label_h` and `word_size`.

To open the case, push a fingernail or a flat screwdriver into the slots on the left and right.

## Buttons

Hold `JOIN` for 5 to 9 s to join or open the network, 10 to 30 s for a factory reset. Do not press it while plugging in the board or together with `RESET`, otherwise the ESP starts in download mode. Pressing `RESET` or unplugging fixes that.

## Change the model

Open `ogbridge_c6_h2_case.scad` in [OpenSCAD](https://openscad.org/), adjust the values at the top, choose the radio board with `radio` (`h2` or `c6`), set `part` to `base` or `lid`, render with F6 and export the STL with F7. Keep `ogbridge_logo.scad` and `oldguydev_logo.scad` in the same folder, they hold the outlines of the logos. `logo_h = 0` and `maker_w = 0` leave them out.

## Older case for a C6 alone

`ogbridge_case.scad` and its STL files fit an ESP32-C6-DevKitC-1 without pin headers and without an H2 radio. The current firmware needs a second chip, so this case is only kept for reference ([picture](preview.png)).

## License

Copyright (c) 2026 OldGuyDevelopment, [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/): print and change it for yourself, share it with the name of the author under the same license, do not sell it. The logos are not covered by this license.
