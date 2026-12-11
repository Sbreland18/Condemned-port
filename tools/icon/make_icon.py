"""Draws the port's icon (original art: an SCU evidence badge) and writes every form of it.

    py -I tools/icon/make_icon.py

Design, in the CLAUDE.md §5.5/§5.6 palette: a weathered charcoal tile with a dried-rust
border, a sodium-amber "C" (Condemned, and a case-file ring) opening to the right, and a
forensic-cyan evidence marker in the opening. Larger sizes add scuffs and faint scanlines.
It is drawn from geometry here; nothing is taken from the game or its publishers.

Writes (all committed; re-run after changing the design):
  tools/icon/condemned.ico            16, 20, 24, 32, 40, 48, 64, 128 (DIB) and 256 (PNG)
  tools/icon/condemned-256.png        launcher window icon and docs
  tools/icon/condemned.svg            the clean shapes, as SVG
  launcher/web/favicon.svg           the same, the download page's favicon
  runtime/gpu/window_icon_pixels.inc  64x64 RGBA for SDL_SetWindowIcon (Linux, Vulkan)
Standard library only.
"""
import math
import os
import random
import struct
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

CHARCOAL_IN = (0x1E, 0x22, 0x25)
CHARCOAL_OUT = (0x0D, 0x0F, 0x10)
RUST = (0x8C, 0x26, 0x26)
AMBER = (0xC8, 0x8A, 0x32)
CYAN = (0x6F, 0xA3, 0xB0)

TILE_RADIUS = 0.17
BORDER_IN, BORDER_W = 0.035, 0.04
RING_OUT, RING_IN = 0.335, 0.215
GAP_DEG = 42  # half-angle of the opening, to the right
DOT = (0.735, 0.5, 0.075)


def in_rounded_square(x, y, inset, radius):
    lo, hi = inset, 1 - inset
    if x < lo or x > hi or y < lo or y > hi:
        return False
    cx = min(max(x, lo + radius), hi - radius)
    cy = min(max(y, lo + radius), hi - radius)
    return (x - cx) ** 2 + (y - cy) ** 2 <= radius * radius


def scratches(seed=11):
    """Thin scratches through the amber paint: (x0, y0, x1, y1, half-width)."""
    rng = random.Random(seed)
    out = []
    for _ in range(9):
        a = rng.uniform(0, 2 * math.pi)
        r = rng.uniform(RING_IN, RING_OUT)
        x, y = 0.5 + r * math.cos(a), 0.5 + r * math.sin(a)
        t = rng.uniform(-0.6, 0.6) + math.pi / 4
        length = rng.uniform(0.03, 0.08)
        out.append((x, y, x + length * math.cos(t), y + length * math.sin(t), rng.uniform(0.004, 0.007)))
    return out


SCRATCHES = scratches()


def near_segment(x, y, seg):
    x0, y0, x1, y1, w = seg
    dx, dy = x1 - x0, y1 - y0
    t = max(0.0, min(1.0, ((x - x0) * dx + (y - y0) * dy) / (dx * dx + dy * dy)))
    return (x - x0 - t * dx) ** 2 + (y - y0 - t * dy) ** 2 < w * w


def sample(x, y, size):
    """Colour (r, g, b, a) at a point of the unit square; y grows downwards."""
    if not in_rounded_square(x, y, 0.0, TILE_RADIUS):
        return None
    d = math.hypot(x - 0.5, y - 0.5) / 0.707
    col = tuple(CHARCOAL_IN[i] + (CHARCOAL_OUT[i] - CHARCOAL_IN[i]) * min(1.0, d) for i in range(3))
    if size >= 48 and int(y * size * 2) % 3 == 0:
        col = tuple(c * 0.88 for c in col)
    if in_rounded_square(x, y, BORDER_IN, TILE_RADIUS - BORDER_IN) and not in_rounded_square(
            x, y, BORDER_IN + BORDER_W, TILE_RADIUS - BORDER_IN - BORDER_W):
        col = RUST
    r = math.hypot(x - 0.5, y - 0.5)
    angle = math.degrees(math.atan2(y - 0.5, x - 0.5))
    if RING_IN <= r <= RING_OUT and abs(angle) > GAP_DEG:
        scratched = size >= 48 and any(near_segment(x, y, seg) for seg in SCRATCHES)
        if not scratched:
            col = AMBER
    dx, dy, dr = DOT
    dd = (x - dx) ** 2 + (y - dy) ** 2
    if dd <= dr * dr:
        # An evidence marker: cyan lens with a darker rim and, when large, a crosshair.
        col = CYAN
        if size >= 64 and dd >= (dr * 0.78) ** 2:
            col = tuple(c * 0.62 for c in CYAN)
        elif size >= 64 and (abs(x - dx) < 0.006 or abs(y - dy) < 0.006):
            col = tuple(c * 0.62 for c in CYAN)
    return col


def render(size, ss=4):
    rows = []
    for py in range(size):
        row = bytearray()
        for px in range(size):
            acc = [0.0, 0.0, 0.0]
            n = 0
            for sy in range(ss):
                for sx in range(ss):
                    c = sample((px + (sx + 0.5) / ss) / size, (py + (sy + 0.5) / ss) / size, size)
                    if c is not None:
                        for i in range(3):
                            acc[i] += c[i]
                        n += 1
            if n:
                row += bytes(int(round(acc[i] / n)) for i in range(3)) + bytes([round(255 * n / (ss * ss))])
            else:
                row += b'\0\0\0\0'
        rows.append(bytes(row))
    return rows


def png(rows, size):
    raw = b''.join(b'\0' + r for r in rows)

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xFFFFFFFF)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def dib(rows, size):
    """A classic icon entry (32-bit BGRA DIB plus AND mask), which every Windows API reads."""
    header = struct.pack('<IiiHHIIiiII', 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    xor = b''.join(bytes(b for i in range(0, len(r), 4) for b in (r[i + 2], r[i + 1], r[i], r[i + 3])) for r in reversed(rows))
    stride = ((size + 31) // 32) * 4
    mask = b''
    for r in reversed(rows):
        bits = bytearray(stride)
        for x in range(size):
            if r[x * 4 + 3] == 0:
                bits[x // 8] |= 0x80 >> (x % 8)
        mask += bytes(bits)
    return header + xor + mask


def ico(images):
    header = struct.pack('<HHH', 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries, data = b'', b''
    for size, blob in images:
        dim = 0 if size >= 256 else size
        entries += struct.pack('<BBBBHHII', dim, dim, 0, 0, 1, 32, len(blob), offset + len(data))
        data += blob
    return header + entries + data


def svg():
    def arc_point(r, deg):
        a = math.radians(deg)
        return 50 + 100 * r * math.cos(a), 50 + 100 * r * math.sin(a)
    o1, o2 = arc_point(RING_OUT, GAP_DEG), arc_point(RING_OUT, -GAP_DEG)
    i1, i2 = arc_point(RING_IN, -GAP_DEG), arc_point(RING_IN, GAP_DEG)
    ring = (f"M{o1[0]:.2f} {o1[1]:.2f} A{100*RING_OUT:.2f} {100*RING_OUT:.2f} 0 1 1 {o2[0]:.2f} {o2[1]:.2f} "
            f"L{i1[0]:.2f} {i1[1]:.2f} A{100*RING_IN:.2f} {100*RING_IN:.2f} 0 1 0 {i2[0]:.2f} {i2[1]:.2f} Z")
    hexc = lambda c: '#%02X%02X%02X' % c
    b = 100 * (BORDER_IN + BORDER_W / 2)
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
  <!-- Condemned native PC port icon: original SCU evidence badge (tools/icon/make_icon.py) -->
  <defs><radialGradient id="g"><stop offset="0" stop-color="{hexc(CHARCOAL_IN)}"/><stop offset="1" stop-color="{hexc(CHARCOAL_OUT)}"/></radialGradient></defs>
  <rect width="100" height="100" rx="{100*TILE_RADIUS:.1f}" fill="url(#g)"/>
  <rect x="{b:.2f}" y="{b:.2f}" width="{100-2*b:.2f}" height="{100-2*b:.2f}" rx="{100*(TILE_RADIUS-BORDER_IN-BORDER_W/2):.2f}" fill="none" stroke="{hexc(RUST)}" stroke-width="{100*BORDER_W:.1f}"/>
  <path d="{ring}" fill="{hexc(AMBER)}"/>
  <circle cx="{100*DOT[0]:.1f}" cy="{100*DOT[1]:.1f}" r="{100*DOT[2]:.1f}" fill="{hexc(CYAN)}"/>
</svg>
'''


def main():
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    rendered = {s: render(s) for s in sizes}
    pngs = [(s, png(rendered[s], s)) for s in sizes]
    # PNG only for 256 (as Windows' own icons do); DIB below, for older readers such as GDI+.
    entries = [(s, blob if s >= 256 else dib(rendered[s], s)) for s, blob in pngs]
    with open(os.path.join(HERE, 'condemned.ico'), 'wb') as f:
        f.write(ico(entries))
    with open(os.path.join(HERE, 'condemned-256.png'), 'wb') as f:
        f.write(dict(pngs)[256])
    for path in (os.path.join(HERE, 'condemned.svg'), os.path.join(REPO, 'launcher', 'web', 'favicon.svg')):
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(svg())
    pixels = b''.join(rendered[64])
    lines = ['// Generated by tools/icon/make_icon.py: the window icon, 64x64 RGBA (row-major, top first).',
             '// Original art (an SCU evidence badge); regenerate rather than edit.',
             'static constexpr int kWindowIconSize = 64;',
             'static constexpr unsigned char kWindowIconPixels[64 * 64 * 4] = {']
    for i in range(0, len(pixels), 24):
        lines.append('    ' + ','.join(str(b) for b in pixels[i:i + 24]) + ',')
    lines.append('};')
    with open(os.path.join(REPO, 'runtime', 'gpu', 'window_icon_pixels.inc'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    print('wrote', ', '.join(f'{s}px' for s in sizes))


if __name__ == '__main__':
    main()
