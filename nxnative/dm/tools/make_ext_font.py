#!/usr/bin/env python3
# Generate a stand-in for the "Nintendo extension" shared font (nintendo_ext.ttf): controller-button icons at the original private-use code points (A/B/X/Y, L/R/ZL/ZR/SL/SR, +/−, D-pad, stick direction arrows).
# The host has no original system fonts; button icons in game text (e.g. Mario's GameMsg/Key.msbt: U+E0E0 = A button) render as "?" when the glyph is missing. Letters come from macOS's Arial Rounded Bold, knocked out of a solid plate.
# Also the text symbols the console's standard font has and Android's Roboto, its stand-in (hle_sdk16.c), lacks: notes, hearts, stars, shapes, arrows, lenticular brackets. A game
# looks a character up in both fonts, so the extension font can supply them. Rune Factory 4 Special's dialogue has about 1,900 notes in each language, drawn as "?" before.
# Usage: make_ext_font.py out.ttf [letter-font.ttf]; needs fontTools (pip install fonttools)
import math, sys
from fontTools.ttLib import TTFont
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.reverseContourPen import ReverseContourPen
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.recordingPen import RecordingPen

EM, ASC, DESC = 1000, 880, -120
CY, R = 350, 450          # icon centre height and circle radius: -100 to 800, sitting on the baseline

def area(c): return sum(c[i][0] * c[i - 1][1] - c[i - 1][0] * c[i][1] for i in range(len(c))) / 2
def contour(pen, pts, hole=False):
    # solid clockwise, hole counter-clockwise (TrueType convention, nonzero winding)
    if (area(pts) > 0) != hole: pts = pts[::-1]
    k = next(i for i, p in enumerate(pts) if p[2]); pts = pts[k:] + pts[:k]
    pen.moveTo(pts[0][:2]); offs = []
    for x, y, on in pts[1:]:
        if not on: offs.append((x, y)); continue
        if offs: pen.qCurveTo(*offs, (x, y)); offs = []
        else: pen.lineTo((x, y))
    if offs: pen.qCurveTo(*offs, pts[0][:2])
    pen.closePath()
def circle(cx, cy, r, n=8):
    pts = []
    for i in range(n):
        a = 2 * math.pi * i / n; b = a + math.pi / n; rr = r / math.cos(math.pi / n)
        pts += [(round(cx + r * math.cos(a)), round(cy + r * math.sin(a)), 1), (round(cx + rr * math.cos(b)), round(cy + rr * math.sin(b)), 0)]
    return pts
def rrect(x0, y0, x1, y1, rad):
    rad = min(rad, (x1 - x0) / 2, (y1 - y0) / 2)
    return [(x0 + rad, y1, 1), (x1 - rad, y1, 1), (x1, y1, 0), (x1, y1 - rad, 1), (x1, y0 + rad, 1), (x1, y0, 0), (x1 - rad, y0, 1),
            (x0 + rad, y0, 1), (x0, y0, 0), (x0, y0 + rad, 1), (x0, y1 - rad, 1), (x0, y1, 0)]
def rect(x0, y0, x1, y1): return [(x0, y1, 1), (x1, y1, 1), (x1, y0, 1), (x0, y0, 1)]
def rot(pts, cx, cy, deg):
    a = math.radians(deg); c, s = math.cos(a), math.sin(a)
    return [(round(cx + (x - cx) * c - (y - cy) * s), round(cy + (x - cx) * s + (y - cy) * c), on) for x, y, on in pts]

class Letters:
    def __init__(self, path):
        self.f = TTFont(path); self.gs = self.f.getGlyphSet(); self.cmap = self.f.getBestCmap()
    def knock(self, pen, text, cx, cy, h):
        # knock text out of the plate, centred at (cx, cy) with height h
        names = [self.cmap[ord(ch)] for ch in text]; x = 0; parts = []
        for nm in names: parts.append((nm, x)); x += self.gs[nm].width
        bp = BoundsPen(self.gs)
        for nm, dx in parts: self.gs[nm].draw(TransformPen(bp, (1, 0, 0, 1, dx, 0)))
        x0, y0, x1, y1 = bp.bounds; s = h / (y1 - y0)
        ox, oy = cx - (x0 + x1) / 2 * s, cy - (y0 + y1) / 2 * s
        # Knocked out = opposite direction to the plate. Fonts differ in outer-contour direction (TrueType clockwise, converted fonts often counter-clockwise); flip based on the largest contour's direction
        rec = RecordingPen()
        for nm, dx in parts: self.gs[nm].draw(TransformPen(rec, (s, 0, 0, s, ox + dx * s, oy)))
        rings, cur = [], []
        for op, args in rec.value:
            if op == 'moveTo': cur = [args[0]]; rings.append(cur)
            elif op in ('lineTo', 'qCurveTo', 'curveTo'): cur.extend(a for a in args if a is not None)
        big = max(rings, key=lambda c: abs(area(c)))
        rec.replay(ReverseContourPen(pen) if area(big) < 0 else pen)

def cross(cx, cy, half, arm):   # D-pad outline (one closed ring)
    a, h = arm / 2, half
    return [(cx - a, cy + h, 1), (cx + a, cy + h, 1), (cx + a, cy + a, 1), (cx + h, cy + a, 1), (cx + h, cy - a, 1), (cx + a, cy - a, 1),
            (cx + a, cy - h, 1), (cx - a, cy - h, 1), (cx - a, cy - a, 1), (cx - h, cy - a, 1), (cx - h, cy + a, 1), (cx - a, cy + a, 1)]

def build(out, letter_font):
    L = Letters(letter_font); glyphs = {}; adv = {}; cmap = {}
    def glyph(name, codes, width, draw):
        pen = TTGlyphPen(None); draw(pen, width / 2); glyphs[name] = pen.glyph(); adv[name] = width
        for c in codes: cmap[c] = name
    def round_btn(t):
        def d(pen, cx): contour(pen, circle(cx, CY, R)); L.knock(pen, t, cx, CY, 470)
        return d
    def plate(t, w, h=620, th=400):
        def d(pen, cx): contour(pen, rrect(cx - w / 2, CY - h / 2, cx + w / 2, CY + h / 2, 220)); L.knock(pen, t, cx, CY, th)
        return d
    def sign(minus):
        def d(pen, cx):
            contour(pen, circle(cx, CY, R)); t, l = 70, 250
            if minus: contour(pen, rect(cx - l, CY - t, cx + l, CY + t), hole=True)
            else: contour(pen, cross(cx, CY, l, 2 * t), hole=True)
        return d
    def dpad(arm_dir):   # None = all solid; otherwise only one arm filled
        def d(pen, cx):
            contour(pen, cross(cx, CY, R, 320))
            if arm_dir is None: return
            contour(pen, cross(cx, CY, R - 55, 320 - 110), hole=True)
            arm = rect(cx - 105, CY + 105, cx + 105, CY + R - 55)
            contour(pen, rot(arm, cx, CY, {'up': 0, 'left': 90, 'down': 180, 'right': 270}[arm_dir]))
        return d
    def arrow(deg):
        def d(pen, cx):
            p = [(-380, 105, 1), (60, 105, 1), (60, 310, 1), (420, 0, 1), (60, -310, 1), (60, -105, 1), (-380, -105, 1)]
            contour(pen, rot([(cx + x, CY + y, on) for x, y, on in p], cx, CY, deg))
        return d
    def stick(t):
        def d(pen, cx):
            contour(pen, circle(cx, CY, R)); contour(pen, circle(cx, CY, R - 70), hole=True); contour(pen, circle(cx, CY, 300))
            if t: L.knock(pen, t, cx, CY, 300)
        return d

    pen = TTGlyphPen(None); glyphs['.notdef'] = pen.glyph(); adv['.notdef'] = 500
    # Some games preload the extension font's replacement glyph.
    glyph('replacement', [0xE06B], 1000, plate('?', 900))
    for i, t in enumerate(['A', 'B', 'X', 'Y']): glyph('btn' + t, [0xE0A0 + i, 0xE0E0 + i], 1000, round_btn(t))
    for i, (t, w) in enumerate([('L', 900), ('R', 900), ('ZL', 1200), ('ZR', 1200), ('SL', 1200), ('SR', 1200)]):
        glyph('btn' + t, [0xE0A4 + i, 0xE0E4 + i], w + 100, plate(t, w))
    glyph('btnPlus', [0xE0B5, 0xE0EF], 1000, sign(False)); glyph('btnMinus', [0xE0B6, 0xE0F0], 1000, sign(True))
    glyph('dpad', [0xE0EA], 1000, dpad(None))
    for c, dr in [(0xE0AB, 'right'), (0xE0AC, 'down'), (0xE0AD, 'up'), (0xE0AE, 'left')]: glyph('dpad_' + dr, [c, c + 0x40], 1000, dpad(dr))
    for c, (nm, deg) in zip(range(0xE090, 0xE098), [('right', 0), ('left', 180), ('up', 90), ('down', 270), ('rightup', 45), ('rightdown', 315), ('leftdown', 225), ('leftup', 135)]):
        glyph('arrow_' + nm, [c], 1000, arrow(deg))
    glyph('stick', [0xE100], 1000, stick(None)); glyph('stickL', [0xE101, 0xE0C1], 1000, stick('L')); glyph('stickR', [0xE102, 0xE0C2], 1000, stick('R'))

    # ---- Text symbols (see the header) ----
    def ring(pen, outer, inner):   # inner None = filled
        contour(pen, outer)
        if inner: contour(pen, inner, hole=True)
    def poly(pts): return [(round(x), round(y), 1) for x, y in pts]
    def star(cx, r): return poly([(cx + (r if i % 2 == 0 else r * 0.4) * math.sin(i * math.pi / 5), CY + (r if i % 2 == 0 else r * 0.4) * math.cos(i * math.pi / 5)) for i in range(10)])
    def tri(cx, r, down): return poly([(cx + dx * r, CY + (-dy if down else dy) * r) for dx, dy in ((0, 1.0), (1.0, -0.75), (-1.0, -0.75))])
    def diamond(cx, r): return poly([(cx, CY + r), (cx + r, CY), (cx, CY - r), (cx - r, CY)])
    def heart(cx, k):   # two round lobes and a point below, scaled by k about the middle
        p = [(0, -360, 1), (-380, -60, 0), (-380, 130, 1), (-380, 330, 0), (-200, 330, 1), (-60, 330, 0), (0, 200, 1), (60, 330, 0), (200, 330, 1), (380, 330, 0), (380, 130, 1), (380, -60, 0)]
        return [(round(cx + x * k), round(CY + y * k), on) for x, y, on in p]
    def note(pen, cx):
        def oval(x, y): return [(round(x + px * 1.25), round(y + py * 0.9), on) for px, py, on in circle(0, 0, 130)]
        contour(pen, rot(oval(cx - 110, 70), cx - 110, 70, 20))
        contour(pen, poly([(cx - 15, 800), (cx + 45, 800), (cx + 45, 90), (cx - 15, 90)]))
        contour(pen, [(round(cx + 45), 800, 1), (round(cx + 90), 640, 0), (round(cx + 290), 560, 1), (round(cx + 330), 400, 0), (round(cx + 230), 250, 1), (round(cx + 260), 430, 0), (round(cx + 45), 520, 1)])
    def bracket(right):
        def d(pen, cx):
            m = -1 if right else 1; x = lambda v: round(cx + m * v)
            contour(pen, [(x(-60), 840, 1), (x(210), 840, 1), (x(20), 620, 0), (x(20), 350, 1), (x(20), 80, 0), (x(210), -140, 1), (x(-60), -140, 1)])
        return d
    shapes = [('note', 0x266A, 800, note),
              ('heart', 0x2665, 1000, lambda p, cx: ring(p, heart(cx, 1), None)), ('heartOpen', 0x2661, 1000, lambda p, cx: ring(p, heart(cx, 1), heart(cx, 0.78))),
              ('star', 0x2605, 1000, lambda p, cx: ring(p, star(cx, 430), None)), ('starOpen', 0x2606, 1000, lambda p, cx: ring(p, star(cx, 430), star(cx, 310))),
              ('disc', 0x25CF, 1000, lambda p, cx: ring(p, circle(cx, CY, 380), None)), ('discOpen', 0x25CB, 1000, lambda p, cx: ring(p, circle(cx, CY, 380), circle(cx, CY, 320))),
              ('square', 0x25A0, 1000, lambda p, cx: ring(p, rect(cx - 350, CY - 350, cx + 350, CY + 350), None)),
              ('squareOpen', 0x25A1, 1000, lambda p, cx: ring(p, rect(cx - 350, CY - 350, cx + 350, CY + 350), rect(cx - 290, CY - 290, cx + 290, CY + 290))),
              ('triangle', 0x25B2, 1000, lambda p, cx: ring(p, tri(cx, 400, False), None)), ('triangleOpen', 0x25B3, 1000, lambda p, cx: ring(p, tri(cx, 400, False), tri(cx, 290, False))),
              ('triangleDown', 0x25BC, 1000, lambda p, cx: ring(p, tri(cx, 400, True), None)), ('triangleDownOpen', 0x25BD, 1000, lambda p, cx: ring(p, tri(cx, 400, True), tri(cx, 290, True))),
              ('diamond', 0x25C6, 1000, lambda p, cx: ring(p, diamond(cx, 400), None)), ('diamondOpen', 0x25C7, 1000, lambda p, cx: ring(p, diamond(cx, 400), diamond(cx, 320))),
              ('bracketLeft', 0x3010, 600, bracket(False)), ('bracketRight', 0x3011, 600, bracket(True)), ('ideographicSpace', 0x3000, 1000, lambda p, cx: None)]
    for nm, code, w, d in shapes: glyph(nm, [code], w, d)
    for c, nm in ((0x2190, 'left'), (0x2191, 'up'), (0x2192, 'right'), (0x2193, 'down')): cmap[c] = 'arrow_' + nm

    order = ['.notdef'] + sorted(n for n in glyphs if n != '.notdef')
    fb = FontBuilder(EM, isTTF=True)
    fb.setupGlyphOrder(order); fb.setupCharacterMap(cmap); fb.setupGlyf(glyphs)
    glyf = fb.font['glyf']
    for n in order: glyf[n].recalcBounds(glyf)
    fb.setupHorizontalMetrics({n: (adv[n], getattr(glyf[n], 'xMin', 0)) for n in order})
    fb.setupHorizontalHeader(ascent=ASC, descent=DESC)
    fb.setupNameTable({'familyName': 'DM Nintendo Extension Stand-in', 'styleName': 'Regular'})
    fb.setupOS2(sTypoAscender=ASC, sTypoDescender=DESC, sTypoLineGap=0, usWinAscent=ASC, usWinDescent=-DESC)
    fb.setupPost(); fb.save(out)
    print('%s: %d glyphs, %d code points' % (out, len(order), len(cmap)))

if __name__ == '__main__':
    if len(sys.argv) < 2: sys.exit(__doc__ or 'usage: make_ext_font.py out.ttf [letter-font.ttf]')
    build(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else '/System/Library/Fonts/Supplemental/Arial Rounded Bold.ttf')
