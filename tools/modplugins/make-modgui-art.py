#!/usr/bin/env python3
"""Composite modgui:screenshot / modgui:thumbnail for a MOD "japanese" pedal.

    make-modgui-art.py <overlay-dir> <staged-modgui-dir> <mod-lv2-data-dir>

<overlay-dir> is a bundle directory under tools/modplugins/modgui/, holding
art.json (slug, brand, label, control values) and art.list (which stock PNGs the
stylesheet needs and which mod-lv2-data bundle to take them from). The pedal and
knob art named by art.list must already have been copied into
<staged-modgui-dir> - build-dpf.sh does that, because a bundle missing its art
renders unstyled and that failure has to be fatal, whereas a missing screenshot
only costs a placeholder in the browser.

WHY THIS EXISTS AT ALL: mod-ui shows modgui:thumbnail in the plugin browser and
modgui:screenshot when you hover it. A bundle that omits them still loads - the
handler falls back to a generic image (mod-ui's EffectImage.parse_url_path) -
but the plugin looks unfinished next to every other pedal in the list.

WHY IT IS GENERATED RATHER THAN COMMITTED: the pedal body and the knob film
strip are MOD's artwork out of the mod-lv2-data tarball, which carries no
LICENSE file, and this tree tracks no upstream artefacts anywhere. A composited
screenshot is a derived work of that artwork, so it does not go in git either.
It costs about a second to rebuild.

THE GEOMETRY IS MEASURED, NOT DERIVED. The obvious approach - read the box model
out of the japanese stylesheet and lay the elements out from it - gets the knob
row right and the two text blocks wrong, because the h1 line boxes depend on
font metrics and on a border-radius the CSS applies to the pedal div. Every
constant below was instead recovered by differencing a known-good MOD render,
plugins/mod-mda-Limiter.lv2/modgui/screenshot-mda-limiter.png, against the bare
pedal art it was built from. That bundle is the right reference: same model,
same "4-knobs" panel, same 305x529 canvas.
"""

import glob
import json
import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

# --- measured layout, canvas coordinates ------------------------------------
CANVAS = (305, 529)
PEDAL_AT = (16, 0)          # 274x530 body on a 305-wide canvas; jacks stick out
CORNER_RADIUS = 18          # border-radius:18px on .mod-pedal-japanese

KNOB_SIZE = 52              # .mod-knob-image, 52x52
KNOB_X0 = 37                # 16 (canvas) + 17 (.mod-control-group left) + 4
KNOB_PITCH = 60             # .mod-knob width
KNOB_Y = 49                 # .mod-four-knobs .mod-control-group top
TITLE_BASELINE = 110        # .mod-knob-title, 10px bold, sits under the image
TITLE_SIZE = 10

LABEL_RIGHT = 260           # .mod-plugin-name is right-aligned
LABEL_BASELINE = 259
LABEL_SIZE = 24

BRAND_CENTRE = 153          # .mod-plugin-brand is centred
BRAND_BASELINE = 420
BRAND_SIZE = 32
BRAND_COLOUR = (0x29, 0x2d, 0x31, 0xff)

# .mod-plugin-brand h1 sets colour #292d31 on a #2a2a2a footswitch - the brand
# is only legible because of its text-shadow, so the shadow is not decoration
# here, it is the whole glyph. Drawn back to front; the blurred black layers are
# what lifts the dark fill off the dark rubber and the white -1,-1 layer is the
# top-left bevel highlight.
#   text-shadow: 1px 2px 2px rgba(0,0,0,.5), 2px 4px 5px rgba(0,0,0,.5),
#                0 0 8px rgba(0,0,0,.5), -1px -1px 1px rgba(255,255,255,.2)
BRAND_SHADOWS = (
    (0, 0, 4, (0, 0, 0, 128)),
    (2, 4, 2.5, (0, 0, 0, 128)),
    (1, 2, 1, (0, 0, 0, 128)),
    (-1, -1, 0.5, (255, 255, 255, 51)),
)

# Regions lifted wholesale from the reference render. Neither has art of its own
# in the bundle: the jack stubs are drawn by mod-ui's own pedal-input/output
# rules and the lit bypass LED by .mod-light.on, both of which live outside the
# per-plugin stylesheet. They are metal and glow respectively, so they carry no
# trace of the reference pedal's colour and transplant cleanly.
LED = (137, 197, 169, 229)  # .mod-light on, 32x32 at left:121 top:197

# One stub per port, stacked downward from .mod-pedal-input/-output's top:186.
# The reference is a 2-in/2-out plugin, so it supplies at most two of each; a
# plugin with a different count gets that many, which is why art.json carries
# the port counts. MaPitchshift is mono in, stereo out and would otherwise be
# pictured with an input it does not have.
JACK_Y0 = 188
JACK_H = 54
JACK_PITCH = 56
JACK_X = {"inputs": (4, 16), "outputs": (289, 302)}
JACK_MAX = 2

THUMBNAIL = (36, 64)

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
REFERENCE_BUNDLE = os.path.join("plugins", "mod-mda-Limiter.lv2", "modgui")


def read_art_list(overlay_dir):
    """art.list: one `<path-under-modgui> <bundle-under-mod-lv2-data>` per line.

    build-dpf.sh reads the same file to do the copying. Keeping the filenames in
    exactly one place is why they are not repeated in art.json.
    """
    paths = []
    with open(os.path.join(overlay_dir, "art.list")) as fh:
        for line in fh:
            line = line.split("#", 1)[0].split()
            if line:
                paths.append(line[0])
    return paths


def pick(paths, prefix):
    for path in paths:
        if path.startswith(prefix):
            return path
    raise SystemExit("art.list names no %s art" % prefix.rstrip("/"))


def font(family, size):
    """The real MOD webfonts, as TTF, out of the mod-ui build tree."""
    pattern = os.path.join(
        ROOT, "Buildroot", "build", "output", "build", "mod-ui-*", "html",
        "fonts", family, "*.ttf")
    hits = sorted(glob.glob(pattern))
    if not hits:
        raise SystemExit("no %s TTF under %s - build mod-ui first" % (family, pattern))
    return ImageFont.truetype(hits[0], size)


def knob_frame(strip, value, minimum, maximum):
    """Pick the film-strip frame mod-ui would show for `value`.

    From html/js/modgui.js: getAndSetSize computes
        filmSteps = round(height * w / (sw * h)) - 1
    with w/h the natural strip size and sw/height the rendered 52px box, i.e.
    simply (frames - 1); setRotation then shifts the background by
        round(steps / portSteps * filmSteps) * -size
    so the frame index is the value's position in its range, scaled to that.
    """
    scaled = strip.resize(
        (round(strip.width * KNOB_SIZE / strip.height), KNOB_SIZE), Image.LANCZOS)
    film_steps = scaled.width // KNOB_SIZE - 1
    span = maximum - minimum
    position = 0.0 if span == 0 else (value - minimum) / span
    frame = min(film_steps, max(0, round(position * film_steps)))
    x = frame * KNOB_SIZE
    return scaled.crop((x, 0, x + KNOB_SIZE, KNOB_SIZE))


def borrowed_regions(spec):
    """Boxes to transplant out of the reference render, in canvas coordinates."""
    regions = [LED]
    for side, (x0, x1) in JACK_X.items():
        count = spec[side]
        if count > JACK_MAX:
            raise SystemExit(
                "%d %s: the reference render only supplies %d jack stubs"
                % (count, side, JACK_MAX))
        for i in range(count):
            y = JACK_Y0 + i * JACK_PITCH
            regions.append((x0, y, x1, y + JACK_H))
    return regions


def rounded_alpha(regions):
    mask = Image.new("L", CANVAS, 0)
    draw = ImageDraw.Draw(mask)
    x, y = PEDAL_AT
    draw.rounded_rectangle(
        (x, y, x + 273, CANVAS[1] - 1), radius=CORNER_RADIUS, fill=255)
    for x0, y0, x1, y1 in regions:
        draw.rectangle((x0, y0, x1 - 1, y1 - 1), fill=255)
    return mask


def compose(spec, art, modgui_dir, reference):
    pedal = Image.open(os.path.join(modgui_dir, pick(art, "pedals/"))).convert("RGBA")
    strip = Image.open(os.path.join(modgui_dir, pick(art, "knobs/"))).convert("RGBA")

    canvas = Image.new("RGBA", CANVAS, (0, 0, 0, 0))
    canvas.paste(pedal, PEDAL_AT)

    # Jacks and bypass LED, transplanted from the reference render. The
    # difference against its own bare pedal art is the alpha: it is zero
    # everywhere the reference is just pedal, so nothing of its colour leaks.
    ref = Image.open(os.path.join(reference, "screenshot-mda-limiter.png")).convert("RGBA")
    ref_bare = Image.new("RGBA", CANVAS, (0, 0, 0, 0))
    ref_bare.paste(
        Image.open(os.path.join(reference, "pedals", "japanese", "red.png")).convert("RGBA"),
        PEDAL_AT)
    regions = borrowed_regions(spec)
    delta = Image.new("L", CANVAS, 0)
    delta_px = delta.load()
    a, b = ref.load(), ref_bare.load()
    for x0, y0, x1, y1 in regions:
        for y in range(y0, y1):
            for x in range(x0, x1):
                d = max(abs(a[x, y][i] - b[x, y][i]) for i in range(3))
                delta_px[x, y] = min(255, d * 3)
    canvas.paste(ref, (0, 0), delta)

    for i, control in enumerate(spec["controls"]):
        knob = knob_frame(
            strip, control["value"], control["minimum"], control["maximum"])
        canvas.paste(knob, (KNOB_X0 + i * KNOB_PITCH, KNOB_Y), knob)

    draw = ImageDraw.Draw(canvas)
    title_font = font("nexa", TITLE_SIZE)
    for i, control in enumerate(spec["controls"]):
        centre = KNOB_X0 + i * KNOB_PITCH + KNOB_SIZE // 2
        draw.text((centre, TITLE_BASELINE), control["title"].upper(),
                  font=title_font, fill=(255, 255, 255, 255), anchor="ms")
    draw.text((LABEL_RIGHT, LABEL_BASELINE), spec["label"],
              font=font("questrial", LABEL_SIZE), fill=(255, 255, 255, 255), anchor="rs")
    brand_font = font("nexa", BRAND_SIZE)
    for dx, dy, blur, colour in BRAND_SHADOWS:
        layer = Image.new("RGBA", CANVAS, (0, 0, 0, 0))
        ImageDraw.Draw(layer).text(
            (BRAND_CENTRE + dx, BRAND_BASELINE + dy), spec["brand"].upper(),
            font=brand_font, fill=colour, anchor="ms")
        if blur:
            layer = layer.filter(ImageFilter.GaussianBlur(blur))
        canvas.alpha_composite(layer)
    draw.text((BRAND_CENTRE, BRAND_BASELINE), spec["brand"].upper(),
              font=brand_font, fill=BRAND_COLOUR, anchor="ms")

    canvas.putalpha(
        Image.composite(canvas.getchannel("A"), Image.new("L", CANVAS, 0),
                        rounded_alpha(regions)))
    return canvas


def main(argv):
    if len(argv) != 4:
        raise SystemExit(__doc__.strip())
    overlay_dir, modgui_dir, moddata = argv[1], argv[2], argv[3]

    with open(os.path.join(overlay_dir, "art.json")) as fh:
        spec = json.load(fh)
    art = read_art_list(overlay_dir)

    reference = os.path.join(moddata, REFERENCE_BUNDLE)
    if not os.path.isdir(reference):
        raise SystemExit("reference bundle missing: %s" % reference)

    canvas = compose(spec, art, modgui_dir, reference)
    slug = spec["slug"]
    canvas.save(os.path.join(modgui_dir, "screenshot-%s.png" % slug))
    canvas.resize(THUMBNAIL, Image.LANCZOS).save(
        os.path.join(modgui_dir, "thumbnail-%s.png" % slug))


if __name__ == "__main__":
    main(sys.argv)
