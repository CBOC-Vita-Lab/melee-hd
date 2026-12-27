#!/usr/bin/env python3
"""The bubble and LiveArea art of Melee HD before its first launch: original shapes and lettering drawn here, nothing derived from the game
(after the first launch title_art.cpp replaces them with pictures of the player's own title screen).  Standard library only.  usage: make_art.py <outdir>"""
import sys, zlib, struct, os, math

# ---- letters, as polygons on a grid 100 units high (outer ring first, holes after: filled even-odd)
GLYPHS = {
    'M': (96, [[(0, 0), (26, 0), (48, 42), (70, 0), (96, 0), (96, 100), (74, 100), (74, 40), (56, 74), (40, 74), (22, 40), (22, 100), (0, 100)]]),
    'E': (66, [[(0, 0), (66, 0), (66, 20), (24, 20), (24, 40), (58, 40), (58, 60), (24, 60), (24, 80), (66, 80), (66, 100), (0, 100)]]),
    'L': (62, [[(0, 0), (24, 0), (24, 79), (62, 79), (62, 100), (0, 100)]]),
    'H': (76, [[(0, 0), (24, 0), (24, 39), (52, 39), (52, 0), (76, 0), (76, 100), (52, 100), (52, 61), (24, 61), (24, 100), (0, 100)]]),
    'D': (78, [[(0, 0), (44, 0), (66, 10), (78, 32), (78, 68), (66, 90), (44, 100), (0, 100)],
               [(24, 21), (24, 79), (40, 79), (50, 73), (54, 62), (54, 38), (50, 27), (40, 21)]]),
}
GAP, SLANT = 11, 0.2

def word(text, cx, top, height):
    """the polygons of `text`, slanted, centred on cx"""
    s = height / 100.0
    width = sum(GLYPHS[c][0] for c in text) + GAP * (len(text) - 1)
    x = cx - (width + SLANT * 100) * s / 2
    polys = []
    for c in text:
        for ring in GLYPHS[c][1]:
            polys.append([(x + (px + SLANT * (100 - py)) * s, top + py * s) for px, py in ring])
        x += (GLYPHS[c][0] + GAP) * s
    return polys

def coverage(polys, w, h, sub=4):
    """anti-aliased even-odd coverage of the polygons: {pixel index: 0..1}"""
    cov = {}
    edges = [(a, b) for p in polys for a, b in zip(p, p[1:] + p[:1]) if a[1] != b[1]]
    if not edges: return cov
    lo = max(0, int(min(min(a[1], b[1]) for a, b in edges)))
    hi = min(h, int(max(max(a[1], b[1]) for a, b in edges)) + 1)
    for row in range(lo, hi):
        for k in range(sub):
            y = row + (k + 0.5) / sub
            xs = sorted(a[0] + (y - a[1]) * (b[0] - a[0]) / (b[1] - a[1]) for a, b in edges if (a[1] <= y) != (b[1] <= y))
            for i in range(0, len(xs) - 1, 2):
                x0, x1 = max(xs[i], 0.0), min(xs[i + 1], float(w))
                for x in range(int(x0), int(math.ceil(x1))):
                    part = min(x1, x + 1) - max(x0, x)
                    if part > 0: cov[row * w + x] = cov.get(row * w + x, 0.0) + part / sub
    return cov

def paint(img, w, h, polys, colour, alpha=1.0, dx=0.0, dy=0.0):
    """colour: (r,g,b) or a function of y"""
    moved = [[(x + dx, y + dy) for x, y in p] for p in polys]
    for i, c in coverage(moved, w, h).items():
        a = min(c, 1.0) * alpha
        col = colour(i // w) if callable(colour) else colour
        p = img[i]
        img[i] = (p[0] + (col[0] - p[0]) * a, p[1] + (col[1] - p[1]) * a, p[2] + (col[2] - p[2]) * a)

def ramp(top, height, a, b):
    def f(y):
        t = min(max((y - top) / height, 0.0), 1.0)
        return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))
    return f

def backdrop(w, h, gy):
    """the midnight-indigo gradient of the loading screens, with two slanted light bands"""
    img = []
    for y in range(h):
        v = y / h
        dy = (y - gy * h) / (0.6 * h)
        for x in range(w):
            dx = (x - w / 2) / (0.54 * w)
            g = max(0.0, 1.0 - math.sqrt(dx * dx + dy * dy)) ** 2
            r, gr, b = 12 - 8 * v + 34 * g, 18 - 11 * v + 58 * g, 46 - 27 * v + 116 * g
            u = (x + SLANT * 3 * y) / w
            for centre, half, amp in ((0.30, 0.10, 16.0), (1.12, 0.05, 22.0)):
                d = abs(u - centre) / half
                if d < 1:
                    k = (1 - d * d) ** 2 * amp
                    r, gr, b = r + k * 0.45, gr + k * 0.7, b + k * 1.25
            img.append((r, gr, b))
    return img

def lettering(img, w, h, polys, top, height, fill_top, fill_bottom):
    off = max(1.0, height * 0.05)
    edge = max(1.0, height * 0.028)
    paint(img, w, h, polys, (0, 2, 10), 0.6, off * 1.4, off * 1.8)          # drop shadow
    for ox, oy in ((-1, 0), (1, 0), (0, -1), (0, 1), (-.7, -.7), (.7, -.7), (-.7, .7), (.7, .7)):
        paint(img, w, h, polys, (8, 14, 40), 1.0, ox * edge, oy * edge)     # dark outline
    paint(img, w, h, polys, ramp(top, height, fill_top, fill_bottom))

def rule(img, w, h, cx, y, half, thick, colour):
    for yy in range(int(y), min(h, int(y) + thick)):
        for x in range(max(0, int(cx - half)), min(w, int(cx + half))):
            u = 1.0 - abs(x - cx) / half
            a = u * u * (3 - 2 * u) * 0.85
            p = img[yy * w + x]
            img[yy * w + x] = tuple(p[i] + (colour[i] - p[i]) * a for i in range(3))

WHITE, ICE = (255, 255, 255), (158, 196, 246)
GOLD, AMBER = (255, 236, 150), (240, 158, 40)

def logo(img, w, h, cx, top, big, small):
    """MELEE over a gold HD, a feathered rule between them"""
    lettering(img, w, h, word('MELEE', cx, top, big), top, big, WHITE, ICE)
    ry = top + big + big * 0.2
    rule(img, w, h, cx, ry, big * 2.4, max(1, int(big * 0.04)), (130, 178, 245))
    htop = ry + big * 0.24
    lettering(img, w, h, word('HD', cx, htop, small), htop, small, GOLD, AMBER)

def icon():
    img = backdrop(128, 128, 0.45)
    logo(img, 128, 128, 64, 34, 26, 32)
    return img

def startup():
    img = backdrop(280, 158, 0.45)
    logo(img, 280, 158, 140, 24, 54, 42)
    return img

def background():
    """the system's gate (the startup picture and Start button) covers the middle: the lettering sits above it"""
    img = backdrop(840, 500, 0.5)
    lettering(img, 840, 500, word('MELEE', 368, 22, 56), 22, 56, WHITE, ICE)
    lettering(img, 840, 500, word('HD', 560, 22, 56), 22, 56, GOLD, AMBER)
    rule(img, 840, 500, 420, 88, 300, 2, (130, 178, 245))
    return img

# ---- 8-bit palette PNG (colour type 3): LiveArea/bubble images must be palettised or promote fails (0x8010113D)
def quantise(img, w):
    """median cut to 256 colours, ordered dither"""
    bayer = (0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5)
    hist = {}
    for r, g, b in img:
        k = (int(r + 0.5) >> 1, int(g + 0.5) >> 1, int(b + 0.5) >> 1)
        hist[k] = hist.get(k, 0) + 1
    def spread(box):
        return max((max(c[i] for c, _ in box) - min(c[i] for c, _ in box), i) for i in range(3))
    boxes = [(spread(list(hist.items())), list(hist.items()))]
    while len(boxes) < 256:
        best = max(range(len(boxes)), key=lambda n: boxes[n][0][0] * math.sqrt(sum(m for _, m in boxes[n][1])))
        (size, axis), box = boxes[best]
        if size == 0: break
        box.sort(key=lambda e: e[0][axis])
        half, acc, cut = sum(m for _, m in box) / 2, 0, 1
        for cut, (_, m) in enumerate(box, 1):
            acc += m
            if acc >= half: break
        cut = min(cut, len(box) - 1)
        lo, hi = box[:cut], box[cut:]
        boxes[best] = (spread(lo), lo); boxes.append((spread(hi), hi))
    pal = []
    for _, box in boxes:
        n = sum(m for _, m in box)
        pal.append(tuple(min(255, int(sum(c[i] * 2 * m for c, m in box) / n + 0.5)) for i in range(3)))
    near, rows = {}, []
    for y in range(len(img) // w):
        row = bytearray()
        for x in range(w):
            d = (bayer[(y & 3) * 4 + (x & 3)] - 7.5) / 5.0
            k = tuple(min(255, max(0, int(v + d + 0.5))) for v in img[y * w + x])
            i = near.get(k)
            if i is None:
                i = near[k] = min(range(len(pal)), key=lambda n: 3 * (pal[n][0] - k[0]) ** 2 + 4 * (pal[n][1] - k[1]) ** 2 + 2 * (pal[n][2] - k[2]) ** 2)
            row.append(i)
        rows.append(row)
    return pal, rows

def png(path, w, h, img):
    pal, rows = quantise(img, w)
    # Always pad PLTE to 256 entries (768 bytes, unused entries black) so PS Vita SceShell accepts the indexed PNG cleanly.
    plte = bytearray(256 * 3)
    for i, c in enumerate(pal):
        plte[i * 3 : i * 3 + 3] = bytes(c)
    def chunk(t, d):
        c = struct.pack('>I', len(d)) + t + d
        return c + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    data = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 3, 0, 0, 0))
            + chunk(b'PLTE', bytes(plte)) + chunk(b'IDAT', zlib.compress(b''.join(b'\0' + bytes(r) for r in rows), 9)) + chunk(b'IEND', b''))
    with open(path, 'wb') as f:
        f.write(data)

def main(out):
    os.makedirs(out, exist_ok=True)
    png(os.path.join(out, 'icon0.png'), 128, 128, icon())
    png(os.path.join(out, 'bg0.png'), 840, 500, background())
    png(os.path.join(out, 'startup.png'), 280, 158, startup())
    with open(os.path.join(out, 'template.xml'), 'w') as f:
        f.write('''<?xml version="1.0" encoding="utf-8"?>
<livearea style="a1" format-ver="01.00" content-rev="1">
  <livearea-background>
    <image>bg0.png</image>
  </livearea-background>
  <gate>
    <startup-image>startup.png</startup-image>
  </gate>
</livearea>
''')
    print('art written to', out)

if __name__ == '__main__':
    main(sys.argv[1])
