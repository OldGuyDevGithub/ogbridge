// Copyright (c) 2026 OldGuyDevelopment
//
// OG Bridge case for an ESP32-C6 and an ESP32-H2 board soldered side by side
// onto a 5 x 7 cm perfboard, or for two ESP32-C6 boards (radio = "c6").
//
// The base is the same for both.  The two C6 sit side by side at the same
// height; one corner support is cut out for the last pin of the right one.
//
// Two parts: a base with room for the pins below the perfboard and four
// supports for it, and a snap-in lid with openings for the LEDs.  RST and BOOT
// of the C6 are pressed through two spring tongues ("diving boards") cut into
// the lid.  Only the USB port of the C6 (the right one, antenna pointing up) is
// open.
//
// Positions were measured in photos of the assembled board from above, below
// and the USB side; the 2.54 mm hole grid served as the ruler (about +-0.4 mm).
// Values marked MEASURE are typical ones - check them before printing.
//
// Axes: component side up, x = 0 left perfboard edge, y = 0 perfboard edge on
// the USB side, antennas towards +y.  All values in mm.

use <ogbridge_logo.scad>
use <oldguydev_logo.scad>

/* [What to show] */
part = "assembled";      // [assembled, exploded, base, lid, board]
radio = "h2";            // [h2, c6] board that does the Zigbee radio

/* [Measure on your board] */
pins_h    = 7.0;         // confirmed: room below the perfboard (pins, solder, wires)
perf_t    = 1.6;         // from the photo: perfboard thickness
gap_h     = 2.54;        // from the photo: perfboard to underside of the ESP boards
top_h     = 13.0;        // confirmed: underside of the perfboard to the top of the H2 jumper
air       = 0.5;         // between the jumper and the lid
btn_h     = 2.0;         // top of the button plunger above the C6 board (measured 2.1, leaves 0.7 mm of travel)
overhang  = 5.05;        // from the photo: how far the C6 USB port sticks out past the perfboard

/* [Perfboard] */
perf_w    = 70;
perf_d    = 50;
hole_dx   = 64.7;        // corner holes, centre to centre, long side (photo: 64.5-64.9)
hole_dy   = 43.8;        // short side (measured 44, photo 43.3)
peg_d     = 2.4;         // pegs for 3 mm holes (confirmed); 0 = no pegs, the edges still guide the board
peg_h     = 3.0;         // how far the pegs stick out above the perfboard
bar_x     = [13.5, 52.5];   // bars from the front and back wall: left edges, clear of all pins
bar_w     = 4;           // their width
bar_l     = 10;          // how far they run below the perfboard
edge_gap  = 0.3;         // perfboard to side wall
wire_gap  = 3.0;         // room for wires on the antenna side

/* [Openings] */
usb       = 28.3;        // x of the C6 USB port
usb_hole  = [14.6, 8.6]; // rounded, fits the moulded part of the plug
usb_dish  = [18, 11.2, 1.0];   // flat recess around it for thicker plugs: width, height, depth
led_c6    = [20.7, 20.5];
led_h2    = [46.45, 15.45];
led_pwr   = [56.4, 30.05];   // 3.3 V LED of the H2 board
led_d     = 5;
led_pwr_d = 3.5;

/* [Buttons] */
btn_y     = 8.75;
btn_boot  = 12.35;       // joins the network
btn_rst   = 29.25;
btn_gap   = 0.8;         // free travel before a tongue touches the button
head_d    = 12;          // the tongues look like a lollipop: round head ...
stem_w    = 6;           // ... on a narrow stem
tongue_t  = 1.2;         // thinner = softer
tongue_y1 = 26;          // root; the free end is next to the USB port
slot_w    = 0.7;

/* [Lettering] */
logo_h    = 25;          // height of the logo; 0 = none
engrave   = 0.6;         // depth; change the filament at this height for a second colour
label_h   = 3.6;         // height of the button names
label_gap = 1.1;         // space between their letters
label_y   = -2.3;        // their centre, between the tongues and the USB side
label_grow = 0.06;       // widens their grooves, those below 0.8 mm close up in print
word_size = 1.22;        // size of the name below the bridge, 1 = as in the logo
grow      = 0.04;        // widens the grooves of the bridge a little, they get narrower in print
maker_w   = 67;          // width of the company logo on the floor below the perfboard; 0 = none
maker_h   = 0.6;         // it is raised by this much; smaller than 67 mm its lines get too thin

/* [Shell] */
floor_t   = 1.6;
lid_t     = 1.6;
wall      = 2.0;
corner_r  = 3.0;
chamfer   = 0.8;

/* [Snaps] */
fit       = 0.15;        // lid lip to wall; larger = looser
bump      = 0.50;        // smaller = easier to open
lip_t     = 1.5;

// ---- ESP boards, relative to the perfboard ---------------------------------
c6     = [6.95, -4.4, 28.0, 45.9];       // x, y, w, l
h2     = [40.0, -4.4, 25.4, 48.6];
com    = 13.45;                          // closed port of the C6
h2_usb = [45.9, 60.4];
c6r    = [30.58, 0];                     // second C6: offset to the main one (pins in columns 14 and 24, from row 3)
c6_pin = [33.63, 4.5];                   // last pin of the main C6, next to its 5V
two    = radio == "c6";
shell_w = 9.0;  shell_h = 3.25;  shell_d = 7.4;

// ---- derived ---------------------------------------------------------------
z_perf = floor_t + pins_h;               // underside of the perfboard
z_ptop = z_perf + perf_t;
z_esp  = z_ptop + gap_h + 1.6;           // component side of the ESP boards
z_lid  = z_perf + top_h + air;           // parting line
z_all  = z_lid + lid_t;
z_usb  = z_esp + shell_h / 2;
ix0 = -edge_gap;                 ix1 = perf_w + edge_gap;
iy0 = -overhang - 0.55;          iy1 = perf_d + wire_gap;
ox0 = ix0 - wall;  ox1 = ix1 + wall;  oy0 = iy0 - wall;  oy1 = iy1 + wall;
hx = (perf_w - hole_dx) / 2;     hy = (perf_d - hole_dy) / 2;
snaps  = [[17, 28], [34.6, 45.4]];           // y ranges of the lid lips
z_bump = z_lid - 7.0;
eps = 0.01;
$fn = 48;

module block(x0, x1, y0, y1, z0, z1)
    translate([x0, y0, z0]) cube([x1 - x0, y1 - y0, z1 - z0]);

module outline(inset = 0, r = corner_r)
    translate([ox0 + inset, oy0 + inset])
        offset(r = r) offset(delta = -r)
            square([ox1 - ox0 - 2 * inset, oy1 - oy0 - 2 * inset]);

// Slab with one chamfered outer edge (the one lying on the print bed).
module slab(z0, z1, chamfer_top) {
    zc = chamfer_top ? z1 - chamfer : z0 + chamfer;
    hull() {
        translate([0, 0, chamfer_top ? z0 : zc])
            linear_extrude(chamfer_top ? zc - z0 : z1 - zc) outline();
        translate([0, 0, chamfer_top ? z1 - eps : z0])
            linear_extrude(eps) outline(chamfer, corner_r - chamfer);
    }
}

module both_sides() {
    children();
    translate([perf_w, 0, 0]) mirror([1, 0, 0]) children();
}

// Ridge along y pointing towards -x, base plane at x.
module ridge(x, y0, y1, h)
    translate([x, y1, z_bump]) rotate([90, 0, 0])
        linear_extrude(y1 - y0) polygon([[eps, -h - eps], [eps, h + eps], [-h, 0]]);

// Slot with round ends in the USB wall, from y0 to y1.
module round_slot(size, y0, y1)
    translate([usb, y1, z_usb]) rotate([90, 0, 0]) linear_extrude(y1 - y0)
        hull() for (d = [-1, 1])
            translate([d * (size[0] - size[1]) / 2, 0]) circle(d = size[1], $fn = 96);

// ---- base ------------------------------------------------------------------
// Corner supports.  Kept narrow towards the middle: the end pin of the H2 has
// a solder blob there.
module support(y, away) {                // left side; mirrored for the right one
    intersection() {
        union() {
            translate([hx, y, floor_t - eps]) cylinder(d = 5.4, h = pins_h + eps);
            block(ix0 - eps, hx, y - 3, y + 3, floor_t - eps, z_perf);
        }
        block(ix0 - 1, hx + 5, away > 0 ? y - 1.7 : y - 5, away > 0 ? y + 5 : y + 1.7, 0, z_perf);
    }
}

// Bars from the front and back wall: the perfboard rests on them, and the
// step at its edge takes the force of the plug.
module bars() for (x = bar_x) {
    block(x, x + bar_w, iy0 - eps, bar_l, floor_t - eps, z_perf);
    block(x, x + bar_w, iy0 - eps, -0.3, floor_t - eps, z_perf + 1.1);
    block(x, x + bar_w, perf_d - bar_l, iy1 + eps, floor_t - eps, z_perf);
    block(x, x + bar_w, perf_d + 0.3, iy1 + eps, floor_t - eps, z_perf + 1.1);
}

// Tall enough that the perfboard does not slip off while the lid is open.
module peg(y)
    translate([hx, y, z_perf - eps]) {
        cylinder(d = peg_d, h = perf_t + peg_h - 1.4);
        translate([0, 0, perf_t + peg_h - 1.4 - eps]) cylinder(d1 = peg_d, d2 = peg_d - 1.2, h = 1.4);
    }

module base() {
    difference() {
        union() {
            difference() {
                slab(0, z_lid, false);
                translate([0, 0, floor_t]) linear_extrude(z_lid)
                    outline(wall, corner_r - wall);
            }
            difference() {
                both_sides() for (y = [hy, perf_d - hy]) support(y, y < perf_d / 2 ? -1 : 1);
                // room for the solder blob at the last pin of the second C6
                translate([c6_pin[0] + c6r[0], c6_pin[1] + c6r[1], floor_t]) cylinder(r = 1.9, h = pins_h + 1);
            }
            if (peg_d > 0) both_sides() for (y = [hy, perf_d - hy]) peg(y);
            bars();
            // company logo on the floor, hidden below the perfboard
            if (maker_w > 0) translate([perf_w / 2, 10.8, floor_t - eps]) linear_extrude(maker_h + eps)
                offset(delta = 0.03) scale(maker_w) oldguydev_logo();
        }
        both_sides() for (s = snaps) ridge(ix0, s[0] - 0.4, s[1] + 0.4, bump - fit + 0.12);
        // USB opening
        round_slot(usb_hole, oy0 - 1, iy0 + 0.1);
        round_slot(usb_dish, oy0 - 1, oy0 + usb_dish[2]);
        // the closed ports get a little more room, also those of a second C6
        for (x = [com, com + c6r[0], usb + c6r[0]])
            block(x - 5.2, x + 5.2, iy0 - 0.4, iy0 + eps, z_esp - 0.8, z_lid + 1);
        // slots for a fingernail or screwdriver, between the snaps
        both_sides() block(ox0 - 1, ox0 + 1.0, 28.8, 33.8, z_lid - 1.0, z_lid + 1);
    }
}

// ---- lid -------------------------------------------------------------------
module led_hole(p, d) {
    translate([p[0], p[1], z_lid - 1]) cylinder(d = d, h = lid_t + 2);
    translate([p[0], p[1], z_all - 0.6]) cylinder(d1 = d, d2 = d + 1.4, h = 0.7);
}

// Outline of a tongue: head around the button, stem up to the root.
module lolly(x)
    offset(r = -2) offset(delta = 2) {   // rounds the corners between head and stem
        translate([x, btn_y]) circle(d = head_d, $fn = 96);
        translate([x - stem_w / 2, btn_y]) square([stem_w, tongue_y1 - btn_y]);
    }

module tongue_slot(x) {
    translate([0, 0, z_lid - 1]) linear_extrude(lid_t + 2) difference() {
        intersection() {
            offset(r = slot_w) lolly(x);
            translate([x - 20, btn_y - 20]) square([40, tongue_y1 - btn_y + 20]);
        }
        lolly(x);
    }
    // round slot ends, so that the root does not tear
    for (d = [-1, 1])
        translate([x + d * (stem_w + slot_w) / 2, tongue_y1, z_lid - 1])
            cylinder(d = 1.3, h = lid_t + 2);
    // tongue thinned from below
    translate([0, 0, z_lid - 1]) linear_extrude(1 + lid_t - tongue_t) offset(delta = eps) lolly(x);
}

module plunger(x) {
    z0 = z_esp + btn_h + btn_gap;
    translate([x, btn_y, z0]) cylinder(d = 4, h = z_all - tongue_t + eps - z0);
    translate([x, btn_y, z_all - tongue_t - 1]) cylinder(d1 = 4, d2 = 6, h = 1 + eps);
}

// Everything engraved in the lid, as an outline.
module label(txt, x)
    translate([x, label_y]) offset(delta = label_grow)
        text(txt, size = label_h, font = "Liberation Sans:style=Bold",
             halign = "center", valign = "center", spacing = label_gap);

module lettering() {
    label("JOIN", btn_boot);
    label("RESET", btn_rst);
    if (logo_h > 0) translate([perf_w / 2, 28.6]) {
        offset(delta = grow) scale(logo_h) ogbridge_mark();
        scale(logo_h * word_size) ogbridge_word();
    }
}

module lid() {
    difference() {
        slab(z_lid, z_all, true);
        tongue_slot(btn_boot);
        tongue_slot(btn_rst);
        translate([0, 0, z_all - engrave]) linear_extrude(1) lettering();
        led_hole(led_c6, led_d);
        if (!two) {                      // the second C6 has nothing to show
            led_hole(led_h2, led_d);
            led_hole(led_pwr, led_pwr_d);
        }
    }
    plunger(btn_boot);
    plunger(btn_rst);
    // lips: snap into the side walls and hold the perfboard down at its edges
    both_sides() for (s = snaps) {
        difference() {
            block(ix0 + fit, ix0 + fit + lip_t, s[0], s[1], z_ptop + 0.2, z_lid + eps);
            // slanted lower outer edge, finds its way into the base
            translate([ix0 + fit, s[1] + 1, z_ptop + 0.2]) rotate([90, 0, 0])
                linear_extrude(s[1] - s[0] + 2) polygon([[-1, -1], [0.7, -1], [0.7, 0], [0, 1.2], [-1, 1.2]]);
        }
        ridge(ix0 + fit, s[0], s[1], bump);
        // wider root, so that the lips do not break off
        translate([ix0 + fit + lip_t - eps, s[1], z_lid + eps]) rotate([90, 0, 0])
            linear_extrude(s[1] - s[0]) polygon([[0, 0], [1.2, 0], [0, -1.2]]);
    }
    // ribs that centre the lid at the front and back
    block(5, 65, iy0 + fit, iy0 + fit + 1.2, z_lid - 1.8, z_lid + eps);
    block(8, 62, iy1 - fit - 1.2, iy1 - fit, z_lid - 1.8, z_lid + eps);
}

// ---- simplified board, for the picture and the collision check -------------
module port(x, y) color("silver")
    block(x - shell_w / 2, x + shell_w / 2, y, y + shell_d, z_esp, z_esp + shell_h);

module pins(x, y, n) color("goldenrod")
    for (i = [0 : n - 1])
        block(x - 0.32, x + 0.32, y - i * 2.54 - 0.32, y - i * 2.54 + 0.32,
              z_ptop + gap_h - 8.54, z_esp + 1);

module board() {
    color("teal") difference() {
        block(0, perf_w, 0, perf_d, z_perf, z_ptop);
        both_sides() for (y = [hy, perf_d - hy])
            translate([hx, y, 0]) cylinder(d = 3, h = 50);
    }
    // solder blob of the H2 end pin and the wire around the USB side
    if (!two) color("silver") block(62.8, 67.9, 5.8, 8, z_perf - 2, z_perf);
    color("orange") {
        block(3, 40, -4.5, -2.5, z_ptop + 0.8, z_ptop + 2.4);
        block(4.2, 5.9, -3, 13.5, z_ptop + 0.1, z_ptop + 1.8);   // pushed aside, next to the peg
    }
    c6_board();
    if (two) translate([c6r[0], c6r[1], 0]) c6_board(); else h2_board();
    color("silver") for (p = two ? [[8.23, 4.5], [64.21, 4.5], [8.23, 40.06], [64.21, 40.06]]
                                      : [[8.23, 4.5], [64.11, 6.96], [8.23, 40.06], [64.11, 42.6]]) translate([p[0], p[1], z_perf - 1.2]) cylinder(d = 2.4, h = 1.2);
}

module c6_board() {
    for (x = [btn_boot, btn_rst]) {
        color("silver") block(x - 1.5, x + 1.5, btn_y - 2, btn_y + 2, z_esp, z_esp + btn_h - 0.5);
        color("black") translate([x, btn_y, z_esp]) cylinder(d = 1.6, h = btn_h);
    }
    color("#222") block(c6[0], c6[0] + c6[2], c6[1], c6[1] + c6[3], z_ptop + gap_h, z_esp);
    for (x = [8.23, 33.63]) pins(x, 40.06, 15);          // rows 2-16 of the grid
    port(usb, -overhang);  port(com, -overhang);
    color("silver") block(11.8, 29.8, 22.8, 41.5, z_esp, z_esp + 3.1);
    color("#333")   block(11.8, 29.8, 41.4, 47.8, z_esp, z_esp + 0.8);
    color("white")  block(led_c6[0] - 1.75, led_c6[0] + 1.75, led_c6[1] - 1.75, led_c6[1] + 1.75, z_esp, z_esp + 1.6);
}

module h2_board() {
    color("#222") block(h2[0], h2[0] + h2[2], h2[1], h2[1] + h2[3], z_ptop + gap_h, z_esp);
    for (x = [41.25, 64.11]) pins(x, 42.6, 15);          // rows 1-15
    for (x = h2_usb) port(x, -4.6);
    color("silver") block(46.5, 59.7, 32.7, 44.3, z_esp, z_esp + 2.4);
    color("#333")   block(46.5, 59.7, 44.2, 49.6, z_esp, z_esp + 0.8);
    color("#333")   block(45, 50.5, 19.5, 28, z_esp, z_perf + top_h);   // jumper
    color("white") {
        block(led_h2[0] - 1.75, led_h2[0] + 1.75, led_h2[1] - 1.75, led_h2[1] + 1.75, z_esp, z_esp + 1.6);
        block(led_pwr[0] - 1, led_pwr[0] + 1, led_pwr[1] - 0.6, led_pwr[1] + 0.6, z_esp, z_esp + 0.7);
    }
}

if (part == "base") base();
else if (part == "lid") translate([0, 0, z_all]) rotate([180, 0, 0]) lid();   // print position
else if (part == "board") board();
else if (part == "exploded") {
    color("orange") base();
    translate([0, 0, 22]) board();
    translate([0, 0, 46]) color("orange") lid();
}
else { color("orange") base(); color("gold") lid(); }

echo(str("Outside: ", ox1 - ox0, " x ", oy1 - oy0, " x ", z_all, " mm"));
