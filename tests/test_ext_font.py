"""The stand-in extension font (dm/tools/make_ext_font.py) has the button icons and the text symbols Android's Roboto lacks."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'))
try:
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.ttLib import TTFont
    import make_ext_font
except ImportError:
    FontBuilder = None


def letter_font(path):
    """A font whose every letter is a box: the generator only needs outlines to knock out."""
    pen = TTGlyphPen(None); pen.moveTo((50, 0)); pen.lineTo((50, 700)); pen.lineTo((450, 700)); pen.lineTo((450, 0)); pen.closePath(); box = pen.glyph()
    fb = FontBuilder(1000, isTTF=True); fb.setupGlyphOrder(['.notdef', 'box']); fb.setupCharacterMap({ord(c): 'box' for c in 'ABXYLRZS'})
    fb.setupGlyf({'.notdef': TTGlyphPen(None).glyph(), 'box': box}); fb.setupHorizontalMetrics({'.notdef': (500, 0), 'box': (500, 50)})
    fb.setupHorizontalHeader(ascent=800, descent=-200); fb.setupNameTable({'familyName': 'Box', 'styleName': 'Regular'}); fb.setupOS2(); fb.setupPost(); fb.save(path)


@unittest.skipIf(FontBuilder is None, 'needs fontTools')
class ExtFont(unittest.TestCase):
    def test_icons_and_symbols(self):
        with tempfile.TemporaryDirectory() as t:
            letter_font(Path(t) / 'l.ttf'); make_ext_font.build(str(Path(t) / 'o.ttf'), str(Path(t) / 'l.ttf'))
            f = TTFont(Path(t) / 'o.ttf'); cmap = f.getBestCmap()
            for c in '\ue0e0\ue0ef♪♥♡★☆●○■□▲△▼▽◆◇←↑→↓【】':
                self.assertIn(ord(c), cmap, hex(ord(c)))
                g = f['glyf'][cmap[ord(c)]]
                self.assertGreater(g.numberOfContours, 0, hex(ord(c)))
                self.assertGreaterEqual(g.yMin, -150); self.assertLessEqual(g.yMax, 880)   # inside the line height
            self.assertEqual(f['glyf'][cmap[0x3000]].numberOfContours, 0)


if __name__ == '__main__':
    unittest.main()
