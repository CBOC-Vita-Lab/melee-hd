#!/usr/bin/env python3
"""Makes a tiny SYNTHETIC Dolphin-style HD texture pack for testing vgx_hdtex.cpp: solid-colour PNGs (2x the original size) named after textures
the game asked for. Contains no game data: only the names (hashes) from a GXV_HDTEX_NAMES=1 log and flat colours.

  python3 hdtex_synth_pack.py <log with "hdtex: want tex1_..." lines> <out folder> <spec> [<spec> ...]
spec: <line number in the want-list, 0-based>:<colour>[:<scale>]   colours: red green blue magenta yellow white; "bad" writes a truncated PNG;
      scale defaults to 2 (the replacement is scale x the original size).  `list` as the first spec prints the want-list instead.
"""
import re, struct, sys, zlib, os

COL = {'red': (255, 0, 0), 'green': (0, 200, 0), 'blue': (0, 0, 255), 'magenta': (255, 0, 255), 'yellow': (255, 255, 0), 'white': (255, 255, 255)}

def chunk(t, d):
    return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)

def png(w, h, rgb, alpha=255):
    row = b'\x00' + bytes([rgb[0], rgb[1], rgb[2], alpha]) * w
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(row * h, 6)) + chunk(b'IEND', b''))

def main():
    wants = []
    for line in open(sys.argv[1], errors='replace'):
        m = re.search(r'hdtex: want (tex1_(\d+)x(\d+)(?:_m)?_[0-9a-f]{16}(?:_[0-9a-f]{16})?_(\d+))\.png', line)
        if m:
            wants.append((m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4))))
    if sys.argv[3] == 'list':
        for i, w in enumerate(wants):
            print(i, w[0], 'fmt', w[3])
        return
    os.makedirs(sys.argv[2], exist_ok=True)
    for spec in sys.argv[3:]:
        p = spec.split(':')
        n, color = int(p[0]), p[1]
        scale = int(p[2]) if len(p) > 2 else 2
        name, w, h, fmt = wants[n]
        W, H = max(8, w * scale), max(8, h * scale)
        data = png(W, H, COL.get(color, (255, 255, 255)), 255)
        if color == 'bad':
            data = png(W, H, (1, 2, 3))[:-40]
        open(os.path.join(sys.argv[2], name + '.png'), 'wb').write(data)
        print('wrote', name, W, 'x', H, color)

main()
