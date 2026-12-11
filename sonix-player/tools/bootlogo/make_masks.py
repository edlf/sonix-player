#!/usr/bin/env python3
"""Builds the boot logo's masks, from which sonix_logo can draw it in any colour.

    tools/bootlogo/make_masks.py [--preview DIR]

For each player this writes, in sonix-packer/assets/<model>/etc/boot-logo/:

    accent.pgm   HIBY and the SonixOS wave: drawn in the accent colour
    text.pgm     "Powered by" and "SonixOS": drawn in the theme's text colour

Each is an 8-bit binary PGM of coverage (0 = background, 255 = solid), cropped
to what it covers. Its place on the screen is a comment in the header:

    P5
    # at X Y
    W H
    255

The screen outside both masks is the theme's background. The colours the stock
logos use are below (THEMES); --preview draws each player's logo in them, with
a few accents, as PNGs to compare.

The sources, in this folder:

    hiby.png                the HiBy wordmark (its alpha is the coverage)
    wave.svg                the SonixOS wave, traced from the first web logo
    fonts/                  Inter Medium and ExtraBold, the stock logos' text
                            (OFL, see fonts/OFL-Inter.txt)

The positions and sizes are those of the stock JPEGs, fitted to their pixels.
Needs Pillow and cairosvg.
"""

import argparse
import io
import os
import sys

import cairosvg
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.normpath(os.path.join(HERE, "..", "..", "..", "sonix-packer", "assets"))

# Width of HIBY on screen, in pixels; its height follows from hiby.png.
HIBY_WIDTH = 223.37
# Screen pixels per unit of wave.svg.
WAVE_SCALE = 0.43537
# wave.svg is rasterised at this many pixels per unit, then scaled down.
WAVE_OVERSAMPLE = 16
# The text is drawn this many times larger, then scaled down.
TEXT_OVERSAMPLE = 4

# The two lines of text: font file, size in pixels.
TEXT = {
    "powered-by": ("Powered by", "Inter_24pt-Medium.ttf", 18.4),
    "sonixos": ("SonixOS", "Inter_24pt-ExtraBold.ttf", 35.75),
}

# Top-left corner of each piece on the screen, in pixels (fractions allowed):
# of the image for HIBY and the wave, of the ink for the text.
# The R1's SonixOS row sits 8 px left of the R3 Pro II's, as in the stock JPEGs.
LAYOUT = {
    "R3PII": {
        "size": (480, 720),
        "hiby": (135.19, 268.75),
        "wave": (133.0, 414.25),
        "powered-by": (193.75, 373),
        "sonixos": (205.75, 431),
    },
    "R1": {
        "size": (480, 800),
        "hiby": (135.19, 303.68),
        "wave": (125.0, 447.25),
        "powered-by": (193.75, 408),
        "sonixos": (197.75, 464),
    },
}

# Background and text colours of the stock logos.
THEMES = {
    "dark": {"background": (0, 0, 0), "text": (239, 239, 247)},
    "light": {"background": (238, 238, 246), "text": (99, 99, 99)},
}

# The accents of the stock logos, for --preview.
PREVIEW_ACCENTS = {
    "blue": (53, 132, 227),
    "orange": (255, 121, 0),
    "green": (47, 194, 126),
    "teal": (0, 150, 160),
}


def place(src, scale_x, scale_y, x, y, size):
    """src scaled and put with its top-left corner at (x, y) of a size canvas.

    Scaled down by averaging areas (BOX): coverage stays coverage, with none of
    the ringing a sharper filter leaves around the edges."""
    # Pad, so the area read from src may reach past its edges.
    pad = int(max(size) / min(scale_x, scale_y)) + 2
    padded = Image.new("L", (src.width + 2 * pad, src.height + 2 * pad))
    padded.paste(src, (pad, pad))
    box = (pad - x / scale_x, pad - y / scale_y, pad + (size[0] - x) / scale_x, pad + (size[1] - y) / scale_y)
    return padded.resize(size, Image.BOX, box=box)


def add(canvas, layer):
    """Coverage of two layers that do not overlap."""
    return Image.frombytes("L", canvas.size, bytes(min(255, a + b) for a, b in zip(canvas.tobytes(), layer.tobytes())))


def masks(model):
    layout = LAYOUT[model]
    size = layout["size"]

    hiby = Image.open(os.path.join(HERE, "hiby.png")).getchannel("A")
    s = HIBY_WIDTH / hiby.width
    accent = place(hiby, s, s, *layout["hiby"], size)

    svg = os.path.join(HERE, "wave.svg")
    wave = Image.open(io.BytesIO(cairosvg.svg2png(url=svg, scale=WAVE_OVERSAMPLE))).getchannel("A")
    s = WAVE_SCALE / WAVE_OVERSAMPLE
    accent = add(accent, place(wave, s, s, *layout["wave"], size))

    text = Image.new("L", size)
    for name, (words, font_file, font_size) in TEXT.items():
        font = ImageFont.truetype(os.path.join(HERE, "fonts", font_file), font_size * TEXT_OVERSAMPLE)
        ink = font.getbbox(words)
        line = Image.new("L", (ink[2] - ink[0], ink[3] - ink[1]))
        ImageDraw.Draw(line).text((-ink[0], -ink[1]), words, font=font, fill=255)
        s = 1 / TEXT_OVERSAMPLE
        text = add(text, place(line, s, s, *layout[name], size))
    return accent, text


def write_pgm(path, mask):
    box = mask.getbbox()
    crop = mask.crop(box)
    with open(path, "wb") as f:
        f.write(b"P5\n# at %d %d\n%d %d\n255\n" % (box[0], box[1], crop.width, crop.height))
        f.write(crop.tobytes())
    return box


def preview(accent, text, background, text_colour, accent_colour):
    out = Image.new("RGB", accent.size, background)
    out = Image.composite(Image.new("RGB", out.size, text_colour), out, text)
    return Image.composite(Image.new("RGB", out.size, accent_colour), out, accent)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--preview", metavar="DIR", help="also draw each logo as PNGs in DIR")
    args = ap.parse_args()

    for model in LAYOUT:
        accent, text = masks(model)
        if accent.getbbox() and text.getbbox():
            a, t = (accent.point(lambda v: 255 if v else 0), text.point(lambda v: 255 if v else 0))
            if Image.frombytes("L", a.size, bytes(x & y for x, y in zip(a.tobytes(), t.tobytes()))).getbbox():
                sys.exit(f"{model}: the accent and text masks overlap")
        out = os.path.join(ASSETS, model, "etc", "boot-logo")
        for name, mask in (("accent", accent), ("text", text)):
            box = write_pgm(os.path.join(out, name + ".pgm"), mask)
            print(f"{model}/{name}.pgm: {box[2] - box[0]}x{box[3] - box[1]} at {box[0]},{box[1]}")
        if args.preview:
            os.makedirs(args.preview, exist_ok=True)
            for theme, colours in THEMES.items():
                for accent_name, accent_colour in PREVIEW_ACCENTS.items():
                    img = preview(accent, text, colours["background"], colours["text"], accent_colour)
                    img.save(os.path.join(args.preview, f"{model}-{theme}-{accent_name}.png"))


if __name__ == "__main__":
    main()
