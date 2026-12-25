// Copyright (c) 2026 OldGuyDevelopment
//
// zigbridge case for the ESP32-C6-DevKitC-1 (no pin headers fitted)
//
// Flat two-part snap case.  RESET and BOOT are pressed through two spring
// tongues ("diving boards") cut into the lid; the plastic itself pushes them
// back.  Only one USB-C port is open.
//
// Board outline and part positions: Espressif drawing
// https://dl.espressif.com/dl/schematics/esp32-c6-devkitc-1-dimensions_v1.2.pdf
// Heights are not in that drawing - measure the ones marked MEASURE.
//
// Axes: component side up, x = 0 left board edge, y = 0 USB edge,
// antenna towards +y.  All values in mm.

/* [What to show] */
part = "assembled";      // [assembled, exploded, base, lid, board]

/* [Options] */
usb_port   = "USB";      // [USB, UART]  port that stays open
j5_opening = false;      // opening for the ESP_3V3 jumper (J5), if fitted

/* [Measure on your board] */
pcb_t    = 1.6;          // MEASURE: board thickness
btn_h    = 2.0;          // MEASURE: top of the button plunger above the board
top_h    = 3.2;          // MEASURE: tallest part above the board (USB / module)
under_h  = 1.2;          // MEASURE: room for solder joints below the board

/* [Fit] */
side_gap = 0.25;         // board to side wall
fit      = 0.15;         // lid lip to wall; larger = looser
bump     = 0.50;         // snap bump; smaller = easier to open
btn_gap  = 0.40;         // free travel before a tongue touches the button

/* [Shell] */
floor_t  = 1.2;
lid_t    = 1.2;
wall     = 1.6;
wall_usb = 1.2;          // thin, so that the plug goes in all the way
corner_r = 3.0;
chamfer  = 0.6;

/* [Spring tongues] */
tongue_w  = 7.0;
tongue_t  = 1.0;         // thinner = softer
tongue_y1 = 26.0;        // root; the free end is next to the USB ports
slot_w    = 0.7;
window_t  = 0.6;         // remaining plastic above the RGB LED

// ---- board data (Espressif drawing) --------------------------------------
pcb_w = 25.4;   pcb_l = 51.8;
ant_l = 6.35;   mod_x = [3.70, 21.70];  mod_y0 = 32.6;
btn_y = 12.8;   rst_x = 7.71;   boot_x = 17.70;
led   = [6.50, 17.98];
usb_x = 19.89;  uart_x = 5.51;  usb_w = 9.0;  usb_d = 7.4;  usb_over = 0.4;
j5    = [3.3, 27.1, 5.7, 3.3];           // x, y, w, l

// ---- derived --------------------------------------------------------------
head   = 0.4;                            // air above the tallest part
end_gap = 0.15;                          // board edge to USB wall
z_pcb  = floor_t + under_h;
z_top  = z_pcb + pcb_t;
z_lid  = z_top + top_h + head;           // parting line
z_all  = z_lid + lid_t;
cx0 = -side_gap;           cx1 = pcb_w + side_gap;
cy0 = -end_gap;            cy1 = pcb_l + ant_l + 0.6;
ox0 = cx0 - wall;          ox1 = cx1 + wall;
oy0 = cy0 - wall_usb;      oy1 = cy1 + wall;
open_x = usb_port == "USB" ? usb_x : uart_x;
shut_x = usb_port == "USB" ? uart_x : usb_x;
snaps  = [[12, 22], [34, 46]];           // y ranges of the lid lips
z_bump = z_top + 1.1;
eps = 0.01;

$fn = 48;

module block(x0, x1, y0, y1, z0, z1)
    translate([x0, y0, z0]) cube([x1 - x0, y1 - y0, z1 - z0]);

module outline(inset = 0)
    translate([ox0 + inset, oy0 + inset])
        offset(r = corner_r - inset) offset(delta = -(corner_r - inset))
            square([ox1 - ox0 - 2 * inset, oy1 - oy0 - 2 * inset]);

// Slab with one chamfered outer edge (the one lying on the print bed).
module slab(z0, z1, chamfer_top) {
    zc = chamfer_top ? z1 - chamfer : z0 + chamfer;
    hull() {
        translate([0, 0, chamfer_top ? z0 : zc])
            linear_extrude(chamfer_top ? zc - z0 : z1 - zc) outline();
        translate([0, 0, chamfer_top ? z1 - eps : z0])
            linear_extrude(eps) outline(chamfer);
    }
}

module mirrored() {                      // for both long sides
    children();
    translate([pcb_w, 0, 0]) mirror([1, 0, 0]) children();
}

// Triangular ridge along y, pointing towards -x, base plane at x.
module ridge(x, y0, y1, h)
    translate([x, y1, z_bump]) rotate([90, 0, 0])
        linear_extrude(y1 - y0) polygon([[eps, -h - eps], [eps, h + eps], [-h, 0]]);

// Room for the moulded part of the plug, cut into both halves.
module plug_recess()
    block(open_x - 6.5, open_x + 6.5, oy0 - 1, oy0 + 0.4,
          z_top + 1.6 - 3.4, z_all + 1);

// ---- base -----------------------------------------------------------------
module base() {
    difference() {
        union() {
            difference() {
                slab(0, z_lid, false);
                block(cx0, cx1, cy0, cy1, floor_t, z_lid + 1);
            }
            // side ledges below the (empty) header holes
            mirrored() block(cx0 - eps, 1.0, 10, 50, floor_t - eps, z_pcb);
            // support between the USB ports, takes the plug forces
            block(11.2, 14.2, cy0 - eps, 5, floor_t - eps, z_pcb);
            // end stops left and right of the antenna
            mirrored() block(cx0 - eps, 3.2, pcb_l + 0.2, cy1 + eps,
                             floor_t - eps, z_lid);
        }
        mirrored() for (s = snaps)
            ridge(cx0, s[0] - 0.4, s[1] + 0.4, bump - fit + 0.12);
        // open USB port, closed at the top by the lid
        block(open_x - usb_w / 2 - 0.4, open_x + usb_w / 2 + 0.4,
              oy0 - 1, cy0 + eps, z_top - 0.3, z_lid + 1);
        plug_recess();
        // the other port only needs room for its 0.4 mm overhang
        block(shut_x - usb_w / 2 - 0.4, shut_x + usb_w / 2 + 0.4,
              -usb_over - 0.2, cy0 + eps, z_top - 0.3, z_lid + 1);
        // slot for a screwdriver or fingernail
        block(pcb_w / 2 - 5, pcb_w / 2 + 5, oy1 - 0.9, oy1 + 1,
              z_lid - 0.9, z_lid + 1);
    }
}

// ---- lid ------------------------------------------------------------------
module tongue_slot(x) {
    y0 = btn_y - tongue_w / 2;
    difference() {
        block(x - tongue_w / 2 - slot_w, x + tongue_w / 2 + slot_w,
              y0 - slot_w, tongue_y1, z_lid - 1, z_all + 1);
        block(x - tongue_w / 2, x + tongue_w / 2, y0, tongue_y1 + 1,
              z_lid - 2, z_all + 2);
    }
    // round slot ends, so that the root does not tear
    for (d = [-1, 1])
        translate([x + d * (tongue_w + slot_w) / 2, tongue_y1, z_lid - 1])
            cylinder(d = 1.3, h = lid_t + 2);
    // tongue thinned from below
    block(x - tongue_w / 2 - eps, x + tongue_w / 2 + eps, y0 - eps, tongue_y1,
          z_lid - 1, z_all - tongue_t);
}

module label(txt, x)
    translate([x, j5_opening ? 34.5 : 30.5, z_all - 0.4]) linear_extrude(1)
        text(txt, size = 3.2, font = "Liberation Sans:style=Bold",
             halign = "center", valign = "center");

module lid() {
    difference() {
        slab(z_lid, z_all, true);
        tongue_slot(rst_x);
        tongue_slot(boot_x);
        // finger marks
        for (x = [rst_x, boot_x]) translate([x, btn_y, z_all - 0.3])
            difference() { cylinder(d = 5.4, h = 1); cylinder(d = 4.0, h = 3, center = true); }
        // light window
        translate([led[0], led[1], z_lid - 1]) cylinder(d = 3.4, h = 1 + lid_t - window_t);
        label("RST", rst_x);
        label("JOIN", boot_x);
        if (j5_opening) block(j5[0], j5[0] + j5[2], j5[1], j5[1] + j5[3], z_lid - 1, z_all + 1);
        plug_recess();
    }
    // plungers
    for (x = [rst_x, boot_x]) translate([x, btn_y, z_top + btn_h + btn_gap])
        cylinder(d = 3, h = z_all - tongue_t + eps - (z_top + btn_h + btn_gap));
    // lips with snap bumps; they also hold the board down
    mirrored() for (s = snaps) {
        block(cx0 + fit, 0.9, s[0], s[1], z_top + 0.1, z_lid + eps);
        ridge(cx0 + fit, s[0], s[1], bump);
    }
    // hold-down between the USB ports
    block(11.3, 14.1, 0.1, 2.3, z_top + 0.1, z_lid + eps);
}

// ---- simplified board, for the picture and the collision check ------------
module board() {
    color("darkgreen") block(0, pcb_w, 0, pcb_l, z_pcb, z_top);
    color("silver") block(mod_x[0], mod_x[1], mod_y0, pcb_l + ant_l, z_top, z_top + 3.1);
    color("silver") for (x = [usb_x, uart_x])
        block(x - usb_w / 2, x + usb_w / 2, -usb_over, usb_d - usb_over, z_top, z_top + 3.2);
    for (x = [rst_x, boot_x]) {
        color("dimgray") block(x - 2.1, x + 2.1, btn_y - 1.65, btn_y + 1.65, z_top, z_top + btn_h - 0.5);
        color("black") translate([x, btn_y, z_top]) cylinder(d = 2.2, h = btn_h);
    }
    color("white") block(led[0] - 1.8, led[0] + 1.8, led[1] - 2, led[1] + 2, z_top, z_top + 1.6);
    color("black") block(11.9, 20.6, 25.4, 32.1, z_top, z_top + 1.8);
}

if (part == "base") base();
else if (part == "lid") translate([0, 0, z_all]) rotate([180, 0, 0]) lid();   // print position
else if (part == "board") board();
else if (part == "exploded") {
    color("orange") base();
    translate([0, 0, 9]) board();
    translate([0, 0, 20]) color("orange") lid();
}
else { color("orange") base(); color("gold") lid(); }

echo(str("Outside: ", ox1 - ox0, " x ", oy1 - oy0, " x ", z_all, " mm"));
