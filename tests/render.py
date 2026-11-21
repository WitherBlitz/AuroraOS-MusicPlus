"""Draws the screenshots test_ui records (<shots>/<name>-top.ops and
-bottom.ops) as <name>.png: the top screen over the bottom one, at 2x, with
the Figtree fonts at the console's sizes. PIL's drawing, so not pixel-exact
with the console's, but every rectangle, colour and line of text is where
Music+ put it.

    python render.py <shots folder> <AuroraOS folder>
"""
import glob
import os
import sys

from PIL import Image, ImageDraw, ImageFont

shots, aurora = sys.argv[1], sys.argv[2]
FONTS = os.path.join(aurora, 'assets', 'fonts')
fonts = {
    1: ImageFont.truetype(os.path.join(FONTS, 'Figtree-Regular.ttf'), 11),
    2: ImageFont.truetype(os.path.join(FONTS, 'Figtree-Regular.ttf'), 14),
    3: ImageFont.truetype(os.path.join(FONTS, 'Figtree-Bold.ttf'), 14),
    4: ImageFont.truetype(os.path.join(FONTS, 'Figtree-Bold.ttf'), 20),
}


def rgb(h):
    v = int(h, 16)
    return (v >> 16 & 255, v >> 8 & 255, v & 255)


def screen(path, w):
    im = Image.new('RGB', (w, 240), (0, 0, 0))
    for line in open(path, encoding='utf-8', errors='replace'):
        p = line.rstrip('\n').split(' ')
        k = p[0]
        d = ImageDraw.Draw(im)
        if k == 'rect':
            x, y, ww, hh = map(int, p[1:5])
            d.rectangle([x, y, x + ww - 1, y + hh - 1], fill=rgb(p[5]))
        elif k == 'blend':
            x, y, ww, hh = map(int, p[1:5])
            over = Image.new('RGB', im.size, rgb(p[5]))
            mask = Image.new('L', im.size, 0)
            ImageDraw.Draw(mask).rectangle([x, y, x + ww - 1, y + hh - 1], fill=int(p[6]))
            im = Image.composite(over, im, mask)
        elif k == 'outline':
            x, y, ww, hh, t = map(int, p[1:6])
            for i in range(t):
                d.rectangle([x + i, y + i, x + ww - 1 - i, y + hh - 1 - i], outline=rgb(p[6]))
        elif k == 'round':
            x, y, ww, hh, r = map(int, p[1:6])
            d.rounded_rectangle([x, y, x + ww - 1, y + hh - 1], r, fill=rgb(p[6]))
        elif k == 'circle':
            cx, cy, r = map(int, p[1:4])
            d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=rgb(p[4]))
        elif k == 'text':
            x, y, f, s = map(int, p[1:5])
            text = ' '.join(p[6:]).replace('\x1f', '\n')
            if f:
                d.text((x, y), text, font=fonts[f], fill=rgb(p[5]), anchor='la')
            else:
                mono = ImageFont.load_default(size=8 * s)
                d.text((x, y), text, font=mono, fill=rgb(p[5]))
    return im


for top in sorted(glob.glob(os.path.join(shots, '*-top.ops'))):
    name = os.path.basename(top)[:-8]
    if name.startswith('live'):
        continue
    t = screen(top, 400)
    b = screen(top[:-8] + '-bottom.ops', 320)
    out = Image.new('RGB', (400, 488), (40, 40, 40))
    out.paste(t, (0, 0))
    out.paste(b, (40, 248))
    out.resize((800, 976), Image.NEAREST).save(os.path.join(shots, name + '.png'))
    print(name)
