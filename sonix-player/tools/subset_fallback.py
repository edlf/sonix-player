#!/usr/bin/env python3
"""Cuts the MiSans fallback faces down to the Chinese characters in common use.

MiSans has 27,781 Han characters, and they are nearly all of its 6.5 MB. This
keeps the ones in everyday Chinese and Japanese text:

  GB2312 levels 1 and 2      6,763  simplified Chinese
  Big5 level 1               5,401  traditional Chinese, common
  JIS X 0208 levels 1 and 2  6,355  Japanese kanji

10,269 together, plus every Han character the interface itself writes (the
language files and the sources), plus everything in the face that is not Han
(Latin, Greek, Cyrillic, kana, punctuation, symbols) untouched. Anything rarer
in a tag is drawn as a missing glyph.

Vertical metrics (vhea, vmtx, VORG) and the DSIG are dropped: LVGL only lays
out horizontally and nothing checks the signature.

    PYTHONPATH=<fonttools> python3 tools/subset_fallback.py MiSans-Regular.otf fallback.otf
    PYTHONPATH=<fonttools> python3 tools/subset_fallback.py MiSans-Bold.otf fallback-bold.otf

Running it on a face it already cut keeps the same characters, so the files in
assets/fonts can be fed back in (after a language file gains a character, it
is only kept if the face still has it: start from the full MiSans for that).
"""

import glob
import os
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

HERE = os.path.dirname(os.path.abspath(__file__))
LANG_DIR = os.path.join(HERE, "../../sonix-packer/assets/common/usr/resource/sonix/language")
SRC_DIR = os.path.join(HERE, "../src")


def is_han(c):
    return 0x3400 <= c <= 0x4DBF or 0x4E00 <= c <= 0x9FFF or 0xF900 <= c <= 0xFAFF or c >= 0x20000


def from_codec(encoding, leads, trails, last=None):
    found = set()
    for a in leads:
        for b in trails:
            if last is not None and (a << 8 | b) > last:
                continue
            try:
                ch = bytes([a, b]).decode(encoding)
            except UnicodeDecodeError:
                continue
            if len(ch) == 1 and is_han(ord(ch)):
                found.add(ord(ch))
    return found


def common_han():
    euc_trail = range(0xA1, 0xFF)
    big5_trail = list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF))
    return (
        from_codec("gb2312", range(0xB0, 0xF8), euc_trail)
        | from_codec("big5", range(0xA4, 0xC7), big5_trail, last=0xC67E)
        | from_codec("euc_jp", range(0xB0, 0xF5), euc_trail)
    )


def interface_han():
    found = set()
    files = glob.glob(os.path.join(LANG_DIR, "*.ini")) + glob.glob(os.path.join(SRC_DIR, "**/*.[ch]"), recursive=True)
    for path in files:
        with open(path, encoding="utf-8", errors="ignore") as f:
            found.update(ord(ch) for ch in f.read() if is_han(ord(ch)))
    return found


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    cmap = TTFont(src, lazy=True).getBestCmap()
    keep_han = common_han() | interface_han()
    keep = {c for c in cmap if not is_han(c) or c in keep_han}

    options = subset.Options()
    options.layout_features = ["*"]
    options.name_IDs = ["*"]
    options.name_languages = ["*"]
    options.notdef_outline = True
    options.glyph_names = False
    options.drop_tables += ["vhea", "vmtx", "VORG", "DSIG"]
    font = TTFont(src)
    sub = subset.Subsetter(options)
    sub.populate(unicodes=keep)
    sub.subset(font)
    font.save(dst)

    han_kept = sum(1 for c in keep if is_han(c))
    print(
        f"{os.path.basename(dst)}: {len(keep)} of {len(cmap)} characters ({han_kept} Han), "
        f"{os.path.getsize(src)} -> {os.path.getsize(dst)} bytes",
        file=sys.stderr,
    )


if __name__ == "__main__":
    main()
