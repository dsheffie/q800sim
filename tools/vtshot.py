#!/usr/bin/env python3
"""Render the final screen of a VT100/linux-console byte stream (the serial
console output of q800sim) to a PNG. Handles what the Debian installer's
newt UI emits: cursor addressing, erase, SGR colors, the (0 line-drawing set."""
import re, sys
from PIL import Image, ImageDraw, ImageFont

ROWS, COLS = 25, 80
PAL = [(0, 0, 0), (170, 0, 0), (0, 170, 0), (170, 85, 0), (0, 0, 170), (170, 0, 170), (0, 170, 170), (170, 170, 170)]
BRIGHT = [(85, 85, 85), (255, 85, 85), (85, 255, 85), (255, 255, 85), (85, 85, 255), (255, 85, 255), (85, 255, 255), (255, 255, 255)]
LINES = {'q': '─', 'x': '│', 'l': '┌', 'k': '┐', 'm': '└', 'j': '┘', 't': '├', 'u': '┤', 'w': '┬', 'v': '┴', 'n': '┼', 'a': '▒'}


def render(data):
    scr = [[(' ', 7, 0, False)] * COLS for _ in range(ROWS)]
    r = c = 0
    fg, bg, bold, g0 = 7, 0, False, False
    tok = re.compile(rb'\x1b\[([0-9;?]*)([A-Za-z@])|\x1b[()]([0-9A-Z])|\x1b.|[\x00-\x1f]|[^\x00-\x1f\x1b]+')
    def clear(r0, c0, r1, c1):
        for y in range(r0, r1 + 1):
            for x in range(c0 if y == r0 else 0, (c1 if y == r1 else COLS - 1) + 1):
                scr[y][x] = (' ', fg, bg, bold)
    for m in tok.finditer(data):
        s = m.group(0)
        if m.group(2):
            ps = [int(p) if p.isdigit() else 0 for p in m.group(1).decode().lstrip('?').split(';')] if m.group(1) else []
            f = m.group(2)
            p0 = ps[0] if ps else 0
            if f in (b'H', b'f'):
                r = max(0, min(ROWS - 1, (ps[0] if ps and ps[0] else 1) - 1))
                c = max(0, min(COLS - 1, (ps[1] if len(ps) > 1 and ps[1] else 1) - 1))
            elif f == b'A': r = max(0, r - max(1, p0))
            elif f == b'B': r = min(ROWS - 1, r + max(1, p0))
            elif f == b'C': c = min(COLS - 1, c + max(1, p0))
            elif f == b'D': c = max(0, c - max(1, p0))
            elif f == b'd': r = max(0, min(ROWS - 1, max(1, p0) - 1))
            elif f == b'G': c = max(0, min(COLS - 1, max(1, p0) - 1))
            elif f == b'J':
                if p0 == 2: clear(0, 0, ROWS - 1, COLS - 1)
                elif p0 == 0: clear(r, c, ROWS - 1, COLS - 1)
            elif f == b'K':
                if p0 == 0: clear(r, c, r, COLS - 1)
                elif p0 == 2: clear(r, 0, r, COLS - 1)
            elif f == b'm':
                for p in ps or [0]:
                    if p == 0: fg, bg, bold = 7, 0, False
                    elif p == 1: bold = True
                    elif 30 <= p <= 37: fg = p - 30
                    elif 40 <= p <= 47: bg = p - 40
                    elif p == 39: fg = 7
                    elif p == 49: bg = 0
        elif m.group(3):
            g0 = m.group(3) == b'0'
        elif s[0] == 0x1b:
            pass
        elif len(s) == 1 and s[0] < 0x20:
            if s == b'\r': c = 0
            elif s == b'\n': r = min(ROWS - 1, r + 1)
            elif s == b'\b': c = max(0, c - 1)
            elif s == b'\x0e': g0 = True
            elif s == b'\x0f': g0 = False
        else:
            for ch in s.decode('latin-1'):
                if g0: ch = LINES.get(ch, ch)
                scr[r][c] = (ch, fg, bg, bold)
                if c < COLS - 1: c += 1
    return scr


def main():
    data = open(sys.argv[1], 'rb').read()
    out = sys.argv[2] if len(sys.argv) > 2 else 'screen.png'
    # start at the last full-screen clear so old frames don't bleed through
    i = data.rfind(b'\x1b[2J')
    scr = render(data[i:] if i >= 0 else data)
    try:
        font = ImageFont.truetype('/System/Library/Fonts/Menlo.ttc', 16)
    except OSError:
        font = ImageFont.load_default()
    cw, ch = 10, 20
    img = Image.new('RGB', (COLS * cw, ROWS * ch))
    d = ImageDraw.Draw(img)
    for y, row in enumerate(scr):
        for x, (t, fg, bg, bold) in enumerate(row):
            d.rectangle([x * cw, y * ch, x * cw + cw - 1, y * ch + ch - 1], fill=PAL[bg])
            if t != ' ':
                d.text((x * cw, y * ch + 1), t, font=font, fill=(BRIGHT if bold else PAL)[fg])
    img.save(out)


if __name__ == '__main__':
    main()
