"""Title screen for the -VR multicart menus (PiCOLECO-VR, SD-1000-VR).

usage: python mktitle.py PRODUCT "SUBTITLE" PROLOGUE.asm OUT.bas [PREVIEW.png]
"""
import re, sys
from PIL import Image

PAL = [(0, 0, 0), (0, 0, 0), (33, 200, 66), (94, 220, 120), (84, 85, 237), (125, 118, 252),
       (212, 82, 77), (66, 235, 245), (252, 85, 84), (255, 121, 120), (212, 193, 84),
       (230, 206, 128), (33, 176, 59), (201, 91, 186), (204, 204, 204), (255, 255, 255)]
BG = 1
DYN_ROW = 20            # rows 20-23 stay a plain bitmap for the menu's own text


def load_font(path):
    s = open(path).read()
    i = s.index("font_bitmaps:")
    rows = re.findall(r"db\s+((?:\$[0-9a-fA-F]{2},?){8})", s[i:i + 20000])[:96]
    font = [[int(b[1:], 16) for b in r.split(",")] for r in rows]
    if font[ord(">") - 32] == [0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08, 0x00]:
        font[ord(">") - 32] = [0x80, 0x40, 0x20, 0x10, 0x20, 0x40, 0x80, 0x00]   # lined up with "<" (as mkmenu.py does)
    return font


class Canvas:
    def __init__(self):
        self.px = [[BG] * 256 for _ in range(192)]

    def glyph(self, font, ch, x, y, scale, colour_at):
        g = font[ord(ch) - 32]
        for gy in range(8):
            for gx in range(8):
                if g[gy] & (0x80 >> gx):
                    for sy in range(scale):
                        for sx in range(scale):
                            yy, xx = y + gy * scale + sy, x + gx * scale + sx
                            if 0 <= yy < 192 and 0 <= xx < 256:
                                self.px[yy][xx] = colour_at(yy)

    def text(self, font, s, row, colour, col=None, lead=0, lead_colour=None):
        """lead: how many characters at the start get lead_colour instead"""
        if col is None:
            col = (32 - len(s)) // 2
        for i, ch in enumerate(s):
            c = lead_colour if i < lead else colour
            self.glyph(font, ch, (col + i) * 8, row * 8, 1, lambda y, c=c: c)

    def hline(self, y, x0, x1, colour):
        for x in range(x0, x1):
            self.px[y][x] = colour


def glyph_cols(font, ch):
    g = font[ord(ch) - 32]
    used = [x for x in range(8) if any(r & (0x80 >> x) for r in g)]
    return (used[0], used[-1]) if used else (0, 3)


def logo(cv, font, name, y, scale):
    """name in a cool gradient, then -VR in red"""
    body = [15, 15, 15, 7, 7, 7, 5, 5, 5, 4, 4, 4]
    warm = [8]
    h = 8 * scale
    grad = lambda tab: (lambda yy: tab[min(len(tab) - 1, max(0, yy - y) * len(tab) // h)])
    def advance(ch):
        a, b = glyph_cols(font, ch)
        return (b - a + 2) * scale, a
    def draw(s, x, colour_at):
        for ch in s:
            w, a = advance(ch)
            cv.glyph(font, ch, x - a * scale, y, scale, colour_at)
            x += w
        return x
    w = sum(advance(c)[0] for c in name + "-VR")
    x = draw(name, (256 - w) // 2, grad(body))
    x = (x + 7) // 8 * 8 if x % 8 else x      # -VR starts on a fresh 8-pixel cell
    draw("-VR", x, grad(warm))


def build(product, subtitle, font):
    cv = Canvas()
    rainbow = [8, 9, 11, 3, 7, 5, 13]
    for i, c in enumerate(rainbow):
        cv.hline(14 + i, 0, 256, c)
    logo(cv, font, product, 36, 3)
    for i, c in enumerate(reversed(rainbow)):
        cv.hline(72 + i, 0, 256, c)
    cv.text(font, subtitle, 11, 15)
    cv.text(font, "by A. Ottaviani (c) 2024", 13, 11)
    cv.text(font, "-VR firmware and menu", 16, 15, lead=3, lead_colour=9)
    cv.text(font, "by visrealm (c) 2026", 17, 7)
    return cv


def convert(cv):
    """Graphics II: per third, the distinct 8x8 tiles (pattern + colours) and a name table."""
    names, thirds = [], []
    for t in range(3):
        tiles, index = [], {}
        reserved = t == 2
        for r in range(8):
            row = t * 8 + r
            for c in range(32):
                if reserved and row >= DYN_ROW:
                    names.append(r * 32 + c)       # plain bitmap: the menu draws here
                    continue
                pat, col = [], []
                for y in range(8):
                    seg = cv.px[row * 8 + y][c * 8:c * 8 + 8]
                    cs = set(seg)
                    assert len(cs) <= 2, "row %d col %d: %s" % (row * 8 + y, c, cs)
                    if len(cs) == 1:
                        k = seg[0]
                        pat.append(0); col.append(k << 4 | k)
                    else:
                        fg = max(cs - {BG}) if BG in cs else max(cs)
                        bg = (cs - {fg}).pop()
                        pat.append(sum(0x80 >> i for i, k in enumerate(seg) if k == fg))
                        col.append(fg << 4 | bg)
                key = (tuple(pat), tuple(col))
                if key not in index:
                    index[key] = len(tiles); tiles.append(key)
                names.append(index[key])
        limit = (DYN_ROW - 16) * 32 if reserved else 256
        assert len(tiles) <= limit, "third %d: %d tiles" % (t, len(tiles))
        thirds.append(tiles)
    return names, thirds


def data_lines(label, data):
    out = [label + ":"]
    for i in range(0, len(data), 16):
        out.append("\tDATA BYTE " + ",".join("$%02x" % v for v in data[i:i + 16]))
    return out


def write_bas(path, names, thirds, font, product):
    L = ["\t' Title screen of the %s-VR menu: generated by tools/mktitle.py, do not edit." % product,
         "\t' title_draw puts it on screen in MODE 1 (rows %d-23 are left to the menu);" % DYN_ROW,
         "\t' title_font is the 8x8 font (characters 32-127) for writing there.", "",
         "title_draw:\tPROCEDURE"]
    for t, tiles in enumerate(thirds):
        n = len(tiles) * 8
        L.append("\tDEFINE VRAM $%04x,%d,title_p%d" % (t * 0x800, n, t))
        L.append("\tDEFINE VRAM $%04x,%d,title_c%d" % (0x2000 + t * 0x800, n, t))
    L.append("\tDEFINE VRAM $1800,768,title_names")
    L.append("\tEND")
    L.append("")
    for t, tiles in enumerate(thirds):
        L += data_lines("title_p%d" % t, [b for p, c in tiles for b in p])
        L += data_lines("title_c%d" % t, [b for p, c in tiles for b in c])
    L += data_lines("title_names", names)
    L += data_lines("title_font", [b for g in font for b in g])
    open(path, "w", newline="\n").write("\n".join(L) + "\n")
    return sum(len(t) * 16 for t in thirds) + 768 + len(font) * 8


def preview(cv, path):
    im = Image.new("RGB", (256, 192))
    for y in range(192):
        for x in range(256):
            im.putpixel((x, y), PAL[cv.px[y][x]])
    im.resize((768, 576), Image.NEAREST).save(path)


if __name__ == "__main__":
    product, subtitle, prologue, out = sys.argv[1:5]
    font = load_font(prologue)
    cv = build(product, subtitle, font)
    names, thirds = convert(cv)
    n = write_bas(out, names, thirds, font, product)
    print(out, "tiles", [len(t) for t in thirds], "bytes", n)
    if len(sys.argv) > 5:
        preview(cv, sys.argv[5])
