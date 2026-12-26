# Copyright (c) 2026 OldGuyDevelopment
# Draws the wiring pictures of the building instructions as SVG, all lettering as outlines.
#   python wiring.py <archivo.woff2> <output folder> <de|en> <h2|c6>        needs fonttools and brotli
# h2 = ESP32-H2 as radio, c6 = a second ESP32-C6 as radio (one row higher than the main C6: its right pin row then sits where that of the H2 is).
# Positions come from case/ogbridge_c6_h2_case.scad (mm; x = 0 left edge, y = 0 edge at the USB side, seen from above, antennas up).
import sys
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont
from fontTools.pens.svgPathPen import SVGPathPen

FONT, OUT, LANG, RADIO = sys.argv[1:5]
DE, TWO = LANG == 'de', RADIO == 'c6'
INK, MUTED, LINE, NAVY = '#1b2940', '#55637a', '#d3dbe6', '#14233b'
WIRE = [('#e5b100', '10', '5'), ('#2f6fed', '11', '4'), ('#d93636', '5V', '5V'), ('#1b2940', 'G', 'G')]
MAIN, SECOND = (('Haupt-C6', 'Funk-C6') if DE else ('Main C6', 'Radio C6')) if TWO else ('ESP32-C6', 'ESP32-H2')
PURPOSE = [('Funk sendet', 'Haupt sendet') if DE else ('radio sends', 'main sends')] if TWO else [('H2 sendet', 'C6 sendet') if DE else ('H2 sends', 'C6 sends')]
PURPOSE = [*PURPOSE[0], *(('Strom', 'Masse') if DE else ('power', 'ground'))]

# pin names from the antenna to the USB side: nanoESP32-C6 (MuseLab) and ESP32-H2-DevKitM-1 (Espressif)
C6L = 'G 3V3 RST 4 5 6 7 0 1 8 10 11 12 13 5V'.split();    C6R = 'G 2 3 TX RX 15 23 22 21 20 19 18 9 G 5V'.split()
H2L = '3V3 RST 0 1 2 3 13/N 14/N 4 5 NC VBAT G 5V G'.split(); H2R = 'G TX RX 10 11 25 12 8 22 G 9 G 27 26 G'.split()
if TWO: H2L, H2R = C6L, C6R
USED = {'C6L': {10: 0, 11: 1}, 'C6R': {14: 2, 13: 3}, 'H2R': {}, 'H2L': {9: 0, 8: 1, 13: 2, 14: 3}}      # row -> wire; H2 stands for the radio board, whatever its chip
if TWO: USED.update(C6R={14: 2, 0: 3}, H2L={4: 0, 3: 1, 14: 2, 0: 3})

# ---- lettering ---------------------------------------------------------------
class Face:
    def __init__(s, wght, wdth=100):
        s.f = instantiateVariableFont(TTFont(FONT), {'wght': wght, 'wdth': wdth}); s.g = s.f.getGlyphSet(); s.c = s.f.getBestCmap(); s.u = s.f['head'].unitsPerEm; s.used = {}; s.id = f'f{wght}'
    def width(s, t, size): return sum(s.u if c == '→' else s.g[s.c[ord(c)]].width for c in t) * size / s.u      # the font has no arrow, it is drawn
    def put(s, x, y, t, size, fill=INK, anchor='start'):
        x -= {'start': 0, 'middle': .5, 'end': 1}[anchor] * s.width(t, size); k = size / s.u; o = ''
        for c in t:
            if c == '→':
                o += f'<path d="M{x + .1 * size:.1f} {y - .35 * size:.1f}h{.76 * size:.1f}m{-.28 * size:.1f} {-.26 * size:.1f}l{.28 * size:.1f} {.26 * size:.1f}l{-.28 * size:.1f} {.26 * size:.1f}" fill="none" stroke="{fill}" stroke-width="{size * .12:.1f}" stroke-linecap="round" stroke-linejoin="round"/>'; x += size; continue
            n = s.c[ord(c)]
            if c != ' ':
                if n not in s.used:
                    p = SVGPathPen(s.g, ntos=lambda v: f'{v:.0f}'); s.g[n].draw(p); s.used[n] = (f'{s.id}{len(s.used)}', p.getCommands())
                o += f'<use href="#{s.used[n][0]}" transform="translate({x:.1f} {y:.1f}) scale({k:.4f} {-k:.4f})"/>'
            x += s.g[n].width * k
        return f'<g fill="{fill}">{o}</g>'
R_, B_ = Face(520), Face(720)
def text(x, y, t, size, fill=INK, anchor='start', bold=False): return (B_ if bold else R_).put(x, y, t, size, fill, anchor)

# ---- shapes --------------------------------------------------------------------
def rect(x, y, w, h, fill, r=0, extra=''): return f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" rx="{r}" fill="{fill}" {extra}/>'
def circ(x, y, r, fill, extra=''): return f'<circle cx="{x:.1f}" cy="{y:.1f}" r="{r}" fill="{fill}" {extra}/>'
def path(d, stroke, w, extra=''): return f'<path d="{d}" fill="none" stroke="{stroke}" stroke-width="{w}" stroke-linecap="round" stroke-linejoin="round" {extra}/>'
def cable(d, col, w=10, dash=False):
    e = f'stroke-dasharray="{w * 1.6:.0f} {w * 1.5:.0f}"' if dash else ''
    return path(d, '#fff', w + 7, 'opacity=".9"' if not dash else 'opacity=".25"') + path(d, col, w, e)
def pill(x, y, t, col, size=26, anchor='middle'):
    w = B_.width(t, size) + size * 1.1; x0 = x - {'middle': w / 2, 'start': 0, 'end': w}[anchor]; dark = col == WIRE[0][0]
    return rect(x0, y - size * .82, w, size * 1.64, col, size * .82, 'stroke="#fff" stroke-width="3"') + text(x0 + w / 2, y + size * .35, t, size, NAVY if dark else '#fff', 'middle', True)
def num(x, y, n, col, r=20): return circ(x, y, r, col, 'stroke="#fff" stroke-width="3"') + text(x, y + r * .42, str(n), r * 1.2, NAVY if col == WIRE[0][0] else '#fff', 'middle', True)
def save(name, w, h, body, title):
    defs = ''.join(f'<path id="{i}" d="{d}"/>' for f in (R_, B_) for i, d in f.used.values()); R_.used.clear(); B_.used.clear()
    open(f'{OUT}/{name}.svg', 'w', encoding='utf-8', newline='\n').write(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="img"><title>{title}</title><!-- Copyright (c) 2026 OldGuyDevelopment --><defs>{defs}</defs>{body}</svg>\n')

# ---- the two boards ------------------------------------------------------------
P = 2.54
C6 = dict(x=6.95, w=28.0, y0=-4.4, y1=41.5, l=8.23, r=33.63, top=40.06, mod=(11.8, 29.8, 22.8, 41.4, 47.8), usb=(13.45, 28.3), btn=(12.35, 29.25), led=(20.7, 20.5), dy=0, name=MAIN)
H2 = dict(x=40.0, w=25.4, y0=-4.4, y1=44.2, l=41.25, r=64.11, top=42.6, mod=(46.5, 59.7, 32.7, 44.3, 49.6), usb=(45.9, 60.4), btn=(46.7, 59.6), led=(46.45, 15.45), dy=0, name=SECOND)
if TWO:
    dx, dy = 30.58, P; H2 = {k: v + dx if k in 'xlr' else v + dy if k in ('y0', 'y1', 'top', 'dy') else v for k, v in C6.items()}
    m = C6['mod']; H2.update(mod=(m[0] + dx, m[1] + dx, m[2] + dy, m[3] + dy, m[4] + dy), usb=tuple(u + dx for u in C6['usb']), btn=tuple(u + dx for u in C6['btn']), led=(C6['led'][0] + dx, C6['led'][1] + dy), name=SECOND)
def knobs(b, X, Y, S):
    s = ''; sub = '#97a3b4'
    bt = ('BOOT', 'RST') if b is C6 or TWO else ('RST', 'BOOT'); v = 8.75 + b['dy']
    for u, n in zip(b['btn'], bt): s += rect(X(u - 1.6), Y(v + 1.6), 3.2 * S, 3.2 * S, '#8f9aa8', 3) + circ(X(u), Y(v), .85 * S, '#20262e') + text(X(u), Y(v - 3.05), n, 1.35 * S, sub, 'middle')
    return s
def board(b, X, Y, S):
    """X, Y turn mm into picture units, S = units per mm"""
    bg, sub = ('#2b323c', '#97a3b4'); s = ''
    m = b['mod']; s += rect(X(m[0]), Y(m[4]), (m[1] - m[0]) * S, (m[4] - m[3]) * S + 4, '#3a424e')
    a = (m[1] - m[0]) / 9; z = f'M{X(m[0] + a):.1f} {Y(m[3] + .8):.1f}'
    for i in range(4): z += f'V{Y(m[4] - 1.2):.1f}H{X(m[0] + a * (2 * i + 2)):.1f}V{Y(m[3] + 1.6):.1f}H{X(m[0] + a * (2 * i + 3)):.1f}'
    s += path(z, '#c9a24a', 3)
    s += rect(X(b['x']), Y(b['y1']), b['w'] * S, (b['y1'] - b['y0']) * S, bg, 7)
    s += rect(X(m[0]), Y(m[3]), (m[1] - m[0]) * S, (m[3] - m[2]) * S, '#cfd6df', 5)
    for i, u in enumerate(b['usb']):
        s += rect(X(u - 4.5), Y(b['y0'] + 6.8), 9 * S, 7.4 * S, '#aab4c0', 8, 'stroke="#7d8896" stroke-width="2"') + text(X(u), Y(b['y0'] + 2.4), ('UART', 'USB')[i], 1.75 * S, NAVY, 'middle', True)
    s += knobs(b, X, Y, S)
    l = b['led']; s += rect(X(l[0] - 1.6), Y(l[1] + 1.6), 3.2 * S, 3.2 * S, '#f3f6fa', 3)
    if b is H2 and not TWO: s += rect(X(45.2), Y(27.6), 5.2 * S, 5.4 * S, '#11151a', 4, f'stroke="{sub}" stroke-width="2"')
    s += text(X((m[0] + m[1]) / 2), Y(m[2] + 3 if TWO else (m[2] + m[3]) / 2) - .3 * S, b['name'], 2.35 * S, NAVY, 'middle', True)
    return s
# The wires stay out of the first 10 mm at both edges: there the perfboard rests on bars of the case (bar_x, bar_w, bar_l).
WAY = [(10, 9, 9.5, 11.2), (11, 8, 10.5, 11.2)]      # both data wires: row on the C6, row on the H2, lane (in rows), x where it goes up to the lane
POWER = [(2, 14, 13), (3, 13, 14)]                       # wire, row on the C6 (right side), row on the H2
if TWO: WAY = [(10, 4, 3.5, 11.2), (11, 3, 2.5, 13.8)]; POWER = [(2, 14, 14), (3, 0, 0)]
SUF = '-c6' if TWO else ''
def poly(pts, r=11):
    """line through the points with round corners"""
    d = f'M{pts[0][0]:.1f} {pts[0][1]:.1f}'
    for (ax, ay), (bx, by), (cx, cy) in zip(pts, pts[1:], pts[2:]):
        u, v = max(abs(bx - ax), abs(by - ay)), max(abs(cx - bx), abs(cy - by)); q = min(r, u / 2, v / 2)
        d += f'L{bx - (bx - ax) / u * q:.1f} {by - (by - ay) / u * q:.1f}Q{bx:.1f} {by:.1f} {bx + (cx - bx) / v * q:.1f} {by + (cy - by) / v * q:.1f}'
    return d + f'L{pts[-1][0]:.1f} {pts[-1][1]:.1f}'
def start(k, X, c, xe):
    a, _, lane, up = WAY[k]; return poly([(X(C6['l']), c(a)), (X(up), c(a)), (X(up), c(lane)), (xe, c(lane))])
def rows(b, key, X, Y, S, left, right, col):
    """pins with their names beside the board, the four that matter as coloured labels"""
    s = ''
    for side, names in (('l', left), ('r', right)):
        out = b['x'] if side == 'l' else b['x'] + b['w']; d = -1 if side == 'l' else 1
        for i, n in enumerate(names):
            x, y = X(b[side]), Y(b['top'] - i * P); w = USED[key[:2] + side.upper()].get(i)
            if w is None: s += circ(x, y, .62 * S, '#d9b24a', 'stroke="#fff" stroke-width="1.5"') + text(X(out) + d * 10, y + 8, n, 23, MUTED, 'end' if d < 0 else 'start')
            else: s += circ(x, y, .85 * S, WIRE[w][0], 'stroke="#fff" stroke-width="4"') + pill(X(out) + d * 8, y, WIRE[w][col], WIRE[w][0], 22, 'end' if d < 0 else 'start')
    return s

# ---- 1  the plan: which pin goes where ----------------------------------------------
def plan():
    S = 15; W_, H_ = 1230, 1000; Y = lambda y: (52.2 - y) * S + 60
    Xa = lambda x: (x - C6['x']) * S + 88; Xb = lambda x: (x - H2['x']) * S + (755 if TWO else 790)
    s = board(C6, Xa, Y, S) + board(H2, Xb, Y, S)
    c = lambda r: Y(C6['top'] - r * P); h = lambda r: Y(H2['top'] - r * P); x0, x2 = Xa(C6['l']), Xb(H2['l']); e = Xa(C6['x'] + C6['w']); f = Xb(H2['x'])
    for k in range(2): s += cable(start(k, Xa, c, e), WIRE[k][0], 9, True)
    s += knobs(C6, Xa, Y, S); x1 = Xa(C6['r'])
    for k, a, b in POWER: m, n = e + 74, f - 70; q = (m + n) / 2; s += cable(f'M{x1:.1f} {c(a):.1f}H{m:.1f}C{q + 15:.1f} {c(a):.1f} {q - 15:.1f} {h(b):.1f} {n:.1f} {h(b):.1f}H{x2:.1f}', WIRE[k][0], 11)
    for k in (1, 0):
        _, b, lane, _ = WAY[k]; y = c(lane); m, n = e + 52, f - 70; q = (m + n) / 2
        s += cable(f'M{e:.1f} {y:.1f}H{m:.1f}C{q + 15:.1f} {y:.1f} {q - 15:.1f} {h(b):.1f} {n:.1f} {h(b):.1f}H{x2:.1f}', WIRE[k][0], 11)
    s += rows(C6, 'C6L', Xa, Y, S, C6L, C6R, 1) + rows(H2, 'H2L', Xb, Y, S, H2L, H2R, 2)
    t = ('Von oben gesehen, Antennen zeigen nach oben', 'gestrichelt: unter dem Board') if DE else ('Seen from above, antennas pointing up', 'dashed: below the board')
    s += text(88, 44, t[0], 29, INK, bold=True) + text(W_ - 60, 44, t[1], 25, MUTED, 'end')
    x = 60
    for k, (col, a, b) in enumerate(WIRE):
        v = f'{a} → {b}'; w = B_.width(v, 28); s += num(x, H_ - 40, k + 1, col, 20) + text(x + 32, H_ - 30, v, 28, INK, bold=True) + text(x + 32 + w + 10, H_ - 30, PURPOSE[k], 24, MUTED); x += 32 + w + 10 + R_.width(PURPOSE[k], 24) + 62
    a, b = (MAIN, SECOND) if TWO else ('C6', 'H2')
    save(('verkabelung' if DE else 'wiring') + SUF, W_, H_, s, f'Verkabelung: {a} Pin 10 an {b} Pin 5, {a} Pin 11 an {b} Pin 4, 5V an 5V, G an G' if DE else f'Wiring: {a} pin 10 to {b} pin 5, {a} pin 11 to {b} pin 4, 5V to 5V, G to G')

# ---- 2  where the boards sit on the perfboard ------------------------------------------
gx = lambda c: 5.79 + (c - 1) * P; gy = lambda r: 45.14 - (r - 1) * P                             # 24 columns, 18 rows
def perf(X, Y, S, mirror=False):
    s = rect(min(X(0), X(70)), Y(50), 70 * S, 50 * S, '#1c7a67', 8)
    for x in (2.65, 67.35):
        for y in (3.1, 46.9): s += circ(X(x), Y(y), 1.5 * S, '#fff')
    d = ''.join(f'M{min(X(gx(1)), X(gx(24))):.1f} {Y(gy(r)):.1f}h{23 * P * S + .5:.1f}' for r in range(1, 19))
    return s + ''.join(f'<path d="{d}" fill="none" stroke="{col}" stroke-width="{w * S:.1f}" stroke-linecap="round" stroke-dasharray="0 {P * S:.2f}"/>' for col, w in (('#c9b26a' if mirror else '#0f5a4b', 1.6), ('#0b3f35', .84)))
def sitz():
    S = 15; W_, H_ = 1230, 1000; X = lambda x: x * S + 90; Y = lambda y: (52.4 - y) * S + 96; o = '#c2410c'
    s = perf(X, Y, S) + board(C6, X, Y, S) + board(H2, X, Y, S)
    for b in (C6, H2):
        for sd in 'lr':
            for i in range(15): s += circ(X(b[sd]), Y(b['top'] - i * P), .62 * S, '#d9b24a', 'stroke="#fff" stroke-width="1.5"')
    mark = {2: C6['l'], 12: C6['r'], 14 if TWO else 15: H2['l'], 24: H2['r']}
    for c in range(1, 25):
        on = c in mark; s += (rect(X(gx(c)) - 21, 54, 42, 38, o, 8) if on else '') + text(X(gx(c)), 82, str(c), 26 if on else 20, '#fff' if on else MUTED, 'middle', on)
    for c, x in mark.items(): s += path(f'M{X(x):.1f} 98V{Y(H2["top"] if c > 12 else C6["top"]) - 16:.1f}', '#fff', 3, 'stroke-dasharray="4 9"')
    for x, on_, d in ((44, 3, 1), (W_ - 44, 2, -1)):
        for r in range(1, 19):
            on = r == on_; s += (rect(x - 21, Y(gy(r)) - 18, 42, 36, o, 8) if on else '') + text(x, Y(gy(r)) + 8, str(r), 26 if on else 20, '#fff' if on else MUTED, 'middle', on)
        b = C6 if d > 0 else H2; s += path(f'M{x + 32 * d} {Y(gy(on_)):.1f}H{X(b["l"] if d > 0 else b["r"]) - 16 * d:.1f}', '#fff', 3, 'stroke-dasharray="4 9"')
    t = ('Spalte', 'Reihe', 'Die USB-Buchsen ragen etwa 5 mm über den Rand') if DE else ('Column', 'Row', 'The USB ports stick out about 5 mm')
    if TWO: t = t[:2] + (f'Die USB-Buchsen des {MAIN} ragen etwa 5 mm über den Rand' if DE else f'The USB ports of the {MAIN} stick out about 5 mm',)
    s += text(X(gx(1)) - 12, 36, t[0], 26, INK, bold=True) + text(8, Y(50) + 22, t[1], 26, INK, bold=True) + text(X(35), H_ - 14, t[2], 26, INK, 'middle')
    a, b, c = (MAIN, SECOND, 14) if TWO else ('C6', 'H2', 15)
    save(('platine-oben' if DE else 'board-top') + SUF, W_, H_, s, f'Lochrasterplatine von oben: {a} mit den Stiftreihen in Spalte 2 und 12 ab Reihe 3, {b} in Spalte {c} und 24 ab Reihe 2' if DE else f'Perfboard from above: pin rows of the {a} in columns 2 and 12 from row 3, of the {b} in columns {c} and 24 from row 2')

# ---- 3  the solder side ----------------------------------------------------------------
def loeten():
    S = 15; W_, H_ = 1230, 1050; X = lambda x: (70 - x) * S + 90; Y = lambda y: (50 - y) * S + 120
    s = perf(X, Y, S, True)
    for b in (C6, H2):
        s += rect(X(b['x'] + b['w']), Y(b['y1']), b['w'] * S, (b['y1'] - b['y0']) * S, '#0b2a25', 8, 'fill-opacity=".82" stroke="#fff" stroke-width="3" stroke-dasharray="10 9"')
        for j, (v, z, col, bd) in enumerate(((b['name'], 38, '#fff', True),) + tuple((v, 23, '#cfe5df', False) for v in (('sitzt auf der', 'anderen Seite') if DE else ('sits on the', 'other side')))): s += text(X(b['x'] + b['w'] / 2), Y(21 if TWO else 33) + (0, 36, 64)[j], v, z, col, 'middle', bd)
    for b, l, r in ((C6, C6L, C6R), (H2, H2L, H2R)):
        for sd, names in (('l', l), ('r', r)):
            for i, n in enumerate(names):
                d = -1 if sd == 'l' else 1; x, y = X(b[sd]), Y(b['top'] - i * P)
                used = USED[('C6' if b is C6 else 'H2') + sd.upper()].get(i)
                s += circ(x, y, .95 * S, '#dfe4ea', 'stroke="#8793a2" stroke-width="2"')
                if used is None: s += text(x + d * 1.5 * S, y + 8, n, 23, '#e6f1ee', 'start' if d > 0 else 'end')
    c = lambda i: Y(C6['top'] - i * P); h = lambda i: Y(H2['top'] - i * P); x0, xr, x2 = X(C6['l']), X(C6['r']), X(H2['l']); g = min(50, (xr - x2) / 2)
    for x in (13.5, 52.5):
        for y in (10, 50): s += rect(X(x + 4), Y(y), 4 * S, 10 * S, '#ff7a2f', 4, 'fill-opacity=".8" stroke="#fff" stroke-width="2"')
    for k, a, b in POWER: s += cable(f'M{xr:.1f} {c(a):.1f}C{xr - g:.1f} {c(a):.1f} {x2 + g:.1f} {h(b):.1f} {x2:.1f} {h(b):.1f}', WIRE[k][0], 11)
    for k in (1, 0):
        _, b, lane, _ = WAY[k]; y, xe = c(lane), xr - (12 if TWO else 22); q = min(42, (xe - x2) / 2); s += cable(start(k, X, c, xe) + f'C{xe - q:.1f} {y:.1f} {x2 + q:.1f} {h(b):.1f} {x2:.1f} {h(b):.1f}', WIRE[k][0], 11)
    for i, w in USED['C6L'].items(): s += circ(x0, c(i), 1.05 * S, WIRE[w][0], 'stroke="#fff" stroke-width="4"') + pill(x0 + 26, c(i), WIRE[w][1], WIRE[w][0], 22, 'start')
    for i, w in USED['C6R'].items(): s += circ(xr, c(i), 1.05 * S, WIRE[w][0], 'stroke="#fff" stroke-width="4"') + pill(xr + 26, c(i), WIRE[w][1], WIRE[w][0], 22, 'start')
    for i, w in USED['H2L'].items(): s += circ(x2, h(i), 1.05 * S, WIRE[w][0], 'stroke="#fff" stroke-width="4"') + pill(x2 - 26, h(i), WIRE[w][2], WIRE[w][0], 22, 'end')
    t = ('Von unten gesehen: links und rechts sind vertauscht', 'Antennenseite', 'USB-Seite') if DE else ('Seen from below: left and right are swapped', 'antenna side', 'USB side')
    s += text(X(35), 46, t[0], 33, '#c2410c', 'middle', True) + text(X(35), 100, t[1], 25, MUTED, 'middle') + text(X(35), H_ - 72, t[2], 25, MUTED, 'middle')
    v = 'frei lassen, hier liegt die Platine im Gehäuse auf' if DE else 'keep free, the board rests on the case here'; w = R_.width(v, 26)
    s += rect(X(35) - w / 2 - 26, H_ - 42, 26, 26, '#ff7a2f', 4) + text(X(35) - w / 2 + 14, H_ - 20, v, 26, INK)
    save(('platine-unten' if DE else 'board-bottom') + SUF, W_, H_, s, 'Lötseite der Platine mit den vier Leitungen' if DE else 'Solder side of the board with the four wires')

# ---- 4  one USB cable at a time -----------------------------------------------------------
def usb(name, at, title):
    W_, H_ = 640, 560; S = 8; s = rect(0, 0, W_, H_, '#eef2f7', 14); X = lambda x: x * S + 40; Y = lambda y: 428 - y * S
    s += rect(X(0), Y(50), 70 * S, 50 * S, '#1c7a67', 7)
    for q in (C6, H2):
        m = q['mod']; s += rect(X(m[0]), Y(m[4]), (m[1] - m[0]) * S, 7 * S, '#3a424e') + rect(X(q['x']), Y(q['y1']), q['w'] * S, (q['y1'] - q['y0']) * S, '#2b323c', 7) + rect(X(m[0]), Y(m[3]), (m[1] - m[0]) * S, (m[3] - m[2]) * S, '#cfd6df', 5)
        s += text(X((m[0] + m[1]) / 2), Y((m[2] + m[3]) / 2) + 13, (('Haupt', 'Funk') if DE else ('main', 'radio'))[q is H2] if TWO else q['name'][-2:], 38, NAVY, 'middle', True)
        for j, u in enumerate(q['usb']): s += rect(X(u - 4.3), Y(q['y0'] + 6.4), 8.6 * S, 7 * S, '#aab4c0', 7, 'stroke="#7d8896" stroke-width="2"') + text(X(u), Y(q['y0'] + 3.2), ('UART', 'USB')[j], 21, NAVY, 'middle', True)
    b, o = (C6, H2) if at == 'C6' else (H2, C6); u = b['usb'][1]; v = sum(o['usb']) / 2; y = Y(-11)
    s += path(f'M{X(u):.1f} {y:.1f}V{H_ - 9}', MUTED, 18) + rect(X(u) - 34, Y(b['dy'] - 5.2), 68, 56, MUTED, 9) + rect(X(u) - 23, Y(b['dy'] - 3.6), 46, 14, '#cfd6df', 3)
    s += circ(X(u) - 72, y, 27, '#1d8a4b') + path(f'M{X(u) - 84:.1f} {y:.1f}l9 10l16 -20', '#fff', 7) + circ(X(v), y, 27, '#d93636') + path(f'M{X(v) - 10:.1f} {y - 10:.1f}l20 20m0 -20l-20 20', '#fff', 7)
    save(name, W_, H_, s, title)

plan(); sitz(); loeten()
if TWO: usb('usb-funk' if DE else 'usb-radio', 'H2', f'USB: {SECOND}'); usb('usb-haupt' if DE else 'usb-main', 'C6', f'USB: {MAIN}')
else: usb('usb-h2', 'H2', 'USB: H2'); usb('usb-c6', 'C6', 'USB: C6')
