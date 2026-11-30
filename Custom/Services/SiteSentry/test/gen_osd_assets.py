#!/usr/bin/env python3
"""SiteSentry fork: writes ss_osd_assets.h, the bitmaps the on-screen display (OSD) draws with.

The camera has no font renderer. This script turns a font and the logo into small bitmaps once,
on a computer, and the firmware only copies pixels from them (with integer scaling).

Font: Inter Bold (SIL Open Font License 1.1, see OSD-FONT-LICENCE.txt), a clean, fairly narrow
sans. Characters 32 to 126 only, each 2 bits per pixel (4 levels of coverage, so the edges are
smooth), proportional widths. The size is chosen so letters, digits and common punctuation fit
the cell; the tops and tails of '$' and '|' may lose a pixel.
Five cell heights are made, 20, 27, 30, 36 and 42 pixels; the firmware scales them by 1, 2 or
3 to match the photo's height and the label size chosen (small, medium, large). Digits are
drawn at one width (tabular, each centred in the widest digit's advance), so the time on the
live view keeps the same width as it ticks.

Logo: the Unified Security red U (Web/public/brand/unified-u.png, the same file as the portal's
public/brand/unified-u.png), 4 bits of coverage per pixel, drawn in the brand red, at the same
two heights. Its fine stripes cannot show at 23 to 31 pixels, so the gaps between them are
filled first and the U is drawn solid.

Run (needs Python 3 with Pillow):
  python3 gen_osd_assets.py /usr/share/fonts/opentype/inter/Inter-Bold.otf \
      ../../../../Web/public/brand/unified-u.png > ../ss_osd_assets.h
"""
import string
import sys
from PIL import Image, ImageDraw, ImageFilter, ImageFont

CELLS = [20, 27, 30, 36, 42]
FIRST, LAST = 32, 126
LOGO_FILL = 0.86        # logo height as a share of the cell height

FONT_NOTICE = """ * Font bitmaps rendered from Inter Bold, Copyright 2016-2023 The Inter Project Authors
 * (https://github.com/rsms/inter), under the SIL Open Font License 1.1 (full text in
 * Custom/Services/SiteSentry/OSD-FONT-LICENCE.txt). These bitmaps are a Modified Version
 * under that licence, named "SiteSentry OSD bitmap font", and are under the same licence."""


FIT = string.ascii_letters + string.digits + ",.:;-'\"?!/&()#@%*+="


def fit_font(path, cell):
    """The largest size whose letters, digits and common punctuation fit the cell height."""
    best = None
    for size in range(cell // 2, cell * 2):
        f = ImageFont.truetype(path, size)
        top, bottom = 10 ** 6, -10 ** 6
        for c in FIT:
            box = f.getbbox(c, anchor="ls")
            if box[2] > box[0]:
                top, bottom = min(top, box[1]), max(bottom, box[3])
        if bottom - top <= cell:
            best = (size, f, top, bottom)
        else:
            break
    return best


def font_bitmaps(path, cell):
    size, f, top, bottom = fit_font(path, cell)
    baseline = -top + (cell - (bottom - top)) // 2      # ink centred in the cell
    widths, offsets, data = [], [], bytearray()

    def natural(ch):
        adv = int(round(f.getlength(ch)))
        box = f.getbbox(ch, anchor="ls")
        w = max(adv, box[2]) if box[2] > box[0] else adv
        return max(w, 1)

    digit_w = max(natural(d) for d in string.digits)
    for c in range(FIRST, LAST + 1):
        ch = chr(c)
        w = natural(ch)
        x0 = 0
        if ch in string.digits:            # tabular: every digit as wide as the widest
            x0 = (digit_w - w) // 2
            w = digit_w
        img = Image.new("L", (w, cell), 0)
        ImageDraw.Draw(img).text((x0, baseline), ch, font=f, fill=255, anchor="ls")
        offsets.append(len(data))
        widths.append(w)
        stride = (w + 3) // 4
        px = img.load()
        for y in range(cell):
            row = bytearray(stride)
            for x in range(w):
                a = (px[x, y] * 3 + 127) // 255          # 0..3
                row[x // 4] |= a << (6 - 2 * (x % 4))
            data += row
    return size, baseline, widths, offsets, data


def logo_bitmap(path, cell):
    im = Image.open(path).convert("RGBA")
    h = max(1, int(round(cell * LOGO_FILL)))
    w = max(1, int(round(im.width * h / im.height)))
    # fill the gaps between the stripes (a closing: grow, then shrink back)
    solid = im.getchannel("A").filter(ImageFilter.MaxFilter(9)).filter(ImageFilter.MinFilter(9))
    a = solid.resize((w, h), Image.LANCZOS)
    px = a.load()
    stride = (w + 1) // 2
    data = bytearray()
    for y in range(h):
        row = bytearray(stride)
        for x in range(w):
            v = (px[x, y] * 15 + 127) // 255             # 0..15
            row[x // 2] |= v << (4 if x % 2 == 0 else 0)
        data += row
    return w, h, data


def c_bytes(name, data, ctype="uint8_t"):
    out = ["static const %s %s[%d] = {" % (ctype, name, len(data))]
    for i in range(0, len(data), 20):
        out.append("    " + ", ".join(str(v) for v in data[i:i + 20]) + ",")
    out.append("};")
    return "\n".join(out)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    font_path, logo_path = sys.argv[1], sys.argv[2]
    print("/**")
    print(" * @file ss_osd_assets.h")
    print(" * @brief SiteSentry fork: OSD font and logo bitmaps. Generated by test/gen_osd_assets.py;")
    print(" *        do not edit by hand. Included by ss_osd.c only.")
    print(" *")
    print(" * Glyphs: characters 32 to 126, 2 bits per pixel (coverage 0 to 3), rows packed from the")
    print(" * left, most significant bits first. Logo: 4 bits per pixel (coverage 0 to 15).")
    print(" *")
    print(FONT_NOTICE)
    print(" * Logo: Unified Security's U (Unified Security's own mark).")
    print(" */")
    print("#ifndef SS_OSD_ASSETS_H\n#define SS_OSD_ASSETS_H\n#include <stdint.h>\n")
    total = 0
    for cell in CELLS:
        size, baseline, widths, offsets, data = font_bitmaps(font_path, cell)
        print("/* cell %d px: Inter Bold at %d px, baseline %d */" % (cell, size, baseline))
        print(c_bytes("ss_osd_glyph_w_%d" % cell, widths))
        print(c_bytes("ss_osd_glyph_off_%d" % cell, offsets, "uint16_t"))
        print(c_bytes("ss_osd_glyph_bits_%d" % cell, data))
        lw, lh, ldata = logo_bitmap(logo_path, cell)
        print("#define SS_OSD_LOGO_W_%d %d\n#define SS_OSD_LOGO_H_%d %d" % (cell, lw, cell, lh))
        print(c_bytes("ss_osd_logo_%d" % cell, ldata))
        print()
        total += len(widths) + 2 * len(offsets) + len(data) + len(ldata)
    print("/* %d bytes of bitmaps in all */" % total)
    print("#endif /* SS_OSD_ASSETS_H */")


if __name__ == "__main__":
    main()
