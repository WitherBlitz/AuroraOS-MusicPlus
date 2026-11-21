"""metrics.h for the PC tests: the advances of the SDK's Figtree fonts, as
AuroraOS's tools/mkassets.py bakes them into assets.pak (small 11, regular
14, bold 14, title 20).

    python fonts.py <AuroraOS folder> <out folder>
"""
import os
import sys

aurora, out = sys.argv[1], sys.argv[2]
sys.path.insert(0, os.path.join(aurora, 'tools'))
import ttf  # noqa: E402

FONTS = [('small', 'Figtree-Regular.ttf', 11), ('regular', 'Figtree-Regular.ttf', 14),
         ('bold', 'Figtree-Bold.ttf', 14), ('title', 'Figtree-Bold.ttf', 20)]
lines = ['/* Made by fonts.py. */']
for name, fn, size in FONTS:
    f = ttf.Font(os.path.join(aurora, 'assets', 'fonts', fn))
    scale = float(size) / f.units_per_em
    adv = []
    for cp in range(0x20, 0x100):
        ch = chr(cp)
        adv.append(0 if 0x7F <= cp <= 0x9F or f.glyph_index(ch) == 0 else f.render(ch, size)[-1])
    lines.append('static const int adv_%s[224] = {%s};' % (name, ', '.join(map(str, adv))))
    lines.append('static const int line_%s = %d;' % (
        name, int(round((f.ascent - f.descent + f.line_gap) * scale))))
open(os.path.join(out, 'metrics.h'), 'w', newline='\n').write('\n'.join(lines) + '\n')
print('metrics.h written')
