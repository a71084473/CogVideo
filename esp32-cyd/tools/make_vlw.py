#!/usr/bin/env python3
"""產生 TFT_eSPI 平滑字型（.vlw），收錄 Big5 常用字與介面用到的符號。

用法：
  python3 tools/make_vlw.py --font /usr/share/fonts/truetype/wqy/wqy-zenhei.ttc \
      --size 16 --out data/tc16.vlw

字集 = ASCII + 常用標點／符號 + Big5 符號區 + Big5 常用字（A440–C67E，5401 字）
      + 原始碼（src/、data/index.html）中出現的所有非 ASCII 字元。
"""
import argparse
import pathlib
import struct

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parent.parent


def big5_range(lo, hi):
    out = []
    for b1 in range(lo >> 8, (hi >> 8) + 1):
        for b2 in list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF)):
            code = (b1 << 8) | b2
            if code < lo or code > hi:
                continue
            try:
                out.append(bytes([b1, b2]).decode("big5"))
            except UnicodeDecodeError:
                pass
    return out


def charset():
    chars = set(chr(c) for c in range(0x20, 0x7F))
    ranges = [
        (0x00B7, 0x00B7), (0x00D7, 0x00D7), (0x2010, 0x2027), (0x2190, 0x2193),
        (0x2500, 0x257F), (0x25A0, 0x25CF), (0x2713, 0x2714), (0x3000, 0x303F),
        (0xFF01, 0xFF5E),
    ]
    for lo, hi in ranges:
        chars.update(chr(c) for c in range(lo, hi + 1))
    chars.update(big5_range(0xA140, 0xA3BF))  # 符號、注音
    chars.update(big5_range(0xA440, 0xC67E))  # 常用國字
    for path in list((ROOT / "src").glob("*")) + [ROOT / "data" / "index.html"]:
        if path.is_file():
            chars.update(ch for ch in path.read_text("utf-8") if ord(ch) > 0x7F)
    return sorted(c for c in chars if ord(c) <= 0xFFFF and c.isprintable())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--font", required=True)
    ap.add_argument("--index", type=int, default=0, help="TTC 內的字型索引")
    ap.add_argument("--size", type=int, default=16)
    ap.add_argument("--out", default=str(ROOT / "data" / "tc16.vlw"))
    args = ap.parse_args()

    font = ImageFont.truetype(args.font, args.size, index=args.index)
    asc, desc = font.getmetrics()
    glyphs, bitmaps = [], []
    for ch in charset():
        if ch == " ":
            continue  # TFT_eSPI 自行處理空白
        left, top, right, bottom = font.getbbox(ch, anchor="ls")
        w, h = max(0, right - left), max(0, bottom - top)
        if w == 0 or h == 0:
            continue
        img = Image.new("L", (w, h), 0)
        ImageDraw.Draw(img).text((-left, -top), ch, font=font, fill=255, anchor="ls")
        glyphs.append((ord(ch), h, w, round(font.getlength(ch)), -top, left))
        bitmaps.append(img.tobytes())

    max_ascent = max(g[4] for g in glyphs)
    out = bytearray(struct.pack(">6i", len(glyphs), 11, args.size, 0, max(asc, max_ascent), desc))
    for g in glyphs:
        out += struct.pack(">7i", *g, 0)
    for b in bitmaps:
        out += b
    pathlib.Path(args.out).write_bytes(out)
    print(f"{len(glyphs)} glyphs, {len(out) / 1024:.0f} KiB -> {args.out}")


if __name__ == "__main__":
    main()
