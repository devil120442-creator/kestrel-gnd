#!/usr/bin/env python3
"""Bake the original HUD face into a bounded A8 glyph atlas, spaced as the VRX Pro."""
import argparse
import math
from pathlib import Path
import shutil
import struct

from PIL import Image, ImageDraw, ImageFont


def icon_height_units():
    """The VRX Pro's detail-row icon height (ih = 14 rows) in glyph-cell units.

    hud/hud_canopy.cpp sizes the icon in rows (U, which the canopy frame
    divides by the wings' magnification) and the row text in T_ROW (which
    it does not), so in the text's 64-unit cell the icon is
    14 U * 64 / T_ROW. ui/canopy.hpp's canopy_frame on a 16:9 screen, as
    both AR9311 sizes are; the UI scale cancels out."""
    depth, overscan, tilt = 3.2, 0.02, 0.26
    fh = math.tan(0.785 / 2) * depth
    fw = fh * 16 / 9
    target = fw - overscan
    ex = target * depth / (math.cos(tilt) * depth + target * math.sin(tilt))
    mag = depth / (depth - math.sin(tilt) * ex)
    row = (fh * 2 / 620) / mag            # U at UI scale 1
    return 14 * row * 64 / 0.058          # canopy::kTextRow


def icon(code, size):
    """Original vec_icons.cpp paths, baked into spare atlas glyphs at the host.

    Stroked as the VRX Pro's Cairo strokes them (hud/vec_icons.cpp): each
    stroke centred on its path, round caps and joins, and resampled once
    from the supersampled drawing to the glyph's size."""
    supersample = 8
    width, height = size
    sx, sy = width / 96, height / 64          # the 96x64 slot the layout below is in
    image = Image.new("L", (width * supersample, height * supersample))
    draw = ImageDraw.Draw(image)
    # One slot, sized and placed as the VRX Pro's (hud/hud_canopy.cpp): the
    # drone as tall as the icon height ih, the wide icons as wide as the slot
    # iw = 1.35 ih, each keeping its own aspect and centred in the slot. The
    # slot starts at the pen (x 0: an icon has no lead-in) and is centred on
    # the text's box (y 32 of the 64-unit cell, as IY() centres it).
    tall = icon_height_units()
    wide = tall * 1.35
    cx, cy = wide / 2, 32
    if code == 0xE000:
        scale, ox, oy = tall / 27.8, cx - tall / 2, cy - tall / 2
        origin = (2.1, 2.1)
    elif code == 0xE002:
        scale, ox, oy = wide / 27.2, cx - wide / 2, cy - 14.4 * (wide / 27.2) / 2
        origin = (2.4, 8.8)
    else:
        scale, ox, oy = wide / 29.6, cx - wide / 2, cy - 13.6 * (wide / 29.6) / 2
        origin = (1.2, 9.2)
    def point(x, y):
        return ((ox + (x - origin[0]) * scale) * sx * supersample,
                (oy + (y - origin[1]) * scale) * sy * supersample)
    def px(units):
        return units * scale * sx * supersample
    def line(points, width):
        # Round caps and joins: a disc a stroke wide on every vertex.
        draw.line([point(x, y) for x, y in points], fill=255, width=round(px(width)))
        r = px(width) / 2
        for x, y in points:
            cx, cy = point(x, y)
            draw.ellipse((cx - r, cy - r, cx + r, cy + r), fill=255)
    if code == 0xE000:
        line([(10.5, 10.5), (21.5, 21.5)], 2.6)
        line([(21.5, 10.5), (10.5, 21.5)], 2.6)
        # PIL draws an outline inside its box: grow the box half a stroke
        # so the ring sits centred on its path, as Cairo strokes it.
        ring = 4.2 + 2.4 / 2
        for x, y in [(7.5, 7.5), (24.5, 7.5), (7.5, 24.5), (24.5, 24.5)]:
            draw.ellipse((*point(x - ring, y - ring), *point(x + ring, y + ring)),
                         outline=255, width=round(px(2.4)))
    elif code == 0xE002:
        line([(3.6, 10), (3.6, 22)], 2.4)
        line([(28.4, 10), (28.4, 22)], 2.4)
        line([(3.6, 16), (28.4, 16)], 2.2)
        line([(10.6, 11.6), (6.4, 16), (10.6, 20.4)], 2.2)
        line([(21.4, 11.6), (25.6, 16), (21.4, 20.4)], 2.2)
    else:
        half = 2.4 / 2
        for x in (2.4, 17.4):
            draw.rounded_rectangle((*point(x - half, 10.4 - half), *point(x + 12.2 + half, 21.6 + half)),
                                   radius=px(4 + half), outline=255, width=round(px(2.4)))
        line([(14.6, 16), (17.4, 16)], 2.4)
    return image.resize(size, Image.Resampling.LANCZOS)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("font", type=Path, help="ChakraPetch-SemiBold.ttf, as used by the GLES OSD")
    parser.add_argument("output", type=Path, help="Output canopy-font.kuf")
    parser.add_argument("--license", type=Path, help="Font license (default: OFL.txt beside the TTF)")
    parser.add_argument("--pixels", type=int, default=40, help="Native ink size (8..64 pixels)")
    parser.add_argument("--cjk-font", type=Path, help="CJK font for zh glyphs")
    parser.add_argument("--cjk-chars", type=Path, help="File of CJK chars to bake")
    args = parser.parse_args()
    if not 8 <= args.pixels <= 64:
        parser.error("pixels must be 8..64")
    pixels = args.pixels
    cell = math.ceil(pixels * 64 / 40)
    baseline = round(pixels * 48 / 40)
    license_path = args.license or args.font.parent / "OFL.txt"
    if not license_path.is_file():
        parser.error("Provide the source font's OFL license with --license")
    font = ImageFont.truetype(str(args.font), pixels)
    # Spaced as the VRX Pro sets its text (render/text_cache.cpp: cairo's toy
    # API at 40 px, metrics hinted): each glyph's advance a whole pixel at
    # 40 px, scaled to this size, and no kerning. The menus and the HUD then
    # set every string to the same width on both receivers.
    reference = ImageFont.truetype(str(args.font), 40)
    codes = list(range(32, 127)) + [0xB0, 0x2022, 0xE000, 0xE001, 0xE002]
    cjk = {}
    if args.cjk_font and args.cjk_chars:
        cjk_font = ImageFont.truetype(str(args.cjk_font), pixels)
        for char in args.cjk_chars.read_text(encoding="utf-8"):
            # Every non-ASCII char listed, not just CJK/fullwidth ranges:
            # region names (Å ô ’ ç é) and punctuation (— … ·) are < 0x2E80
            # and were silently dropped, rendering as the '?' fallback.
            if ord(char) >= 0x80:
                cjk[ord(char)] = cjk_font
        codes = sorted(set(codes) | set(cjk))
    chars = [chr(code) for code in codes]
    # An icon advances by its slot (iw), so a right-aligned one ends where
    # the VRX Pro's slot ends, as a left-aligned one starts where it starts.
    slot = icon_height_units() * 1.35
    advances = [round(slot * pixels / 40 * 64) if code in (0xE000, 0xE001, 0xE002) else round(round(reference.getlength(char)) * pixels / 40 * 64) for code, char in zip(codes, chars)]
    payload = bytearray(struct.pack("<4s5I", b"KUIF", 1, pixels, cell, baseline, len(codes)))
    for code, char, advance in zip(codes, chars, advances):
        if code in (0xE000, 0xE001, 0xE002):
            image = icon(code, (round(96 * pixels / 40), cell))
            payload.extend(struct.pack("<IIi", code, image.width, advance))
            payload.extend(image.tobytes())
            continue
        glyph_font = cjk.get(code, font)
        box = glyph_font.getbbox(char, anchor="ls")
        width = max(16, (math.ceil(2 + max(advance / 64, box[2])) + 4 + 15) & ~15)
        image = Image.new("L", (width, cell))
        ImageDraw.Draw(image).text((2, baseline), char, font=glyph_font, fill=255, anchor="ls")
        payload.extend(struct.pack("<IIi", code, width, advance))
        payload.extend(image.tobytes())
    for code, a, advance in zip(codes, chars, advances):
        for next_code, b, next_advance in zip(codes, chars, advances):
            payload.extend(struct.pack("<h", 0))   # no kerning, as cairo's toy API
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(payload)
    shutil.copyfile(license_path, args.output.with_name("canopy-font-OFL.txt"))
    print(f"{args.output}: {len(codes)} glyphs, {pixels}px ink / {cell}px cell / baseline {baseline}, {len(payload)} bytes")


if __name__ == "__main__":
    main()
