"""Draws the setup wizard's pictures into installer/art/, from the same green dot
in a white ring as the app icon (tools/make_icon.py):

  wizard-<w>x<h>.png  left side of the Welcome and Finished pages (164:314),
                      a dark panel with the icon and a soft green glow
  small-<n>.png       top-right corner of every page: the icon on a dark
                      rounded tile, so the light ring shows on a white wizard

Several sizes each, matching Inno Setup's image areas at 100-250% display
scaling (Setup picks the closest).

    python -I tools/make_installer_art.py <project dir>
"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter

GREEN = (118, 185, 0, 255)
RING = (235, 235, 235, 255)
PANEL_TOP = (36, 36, 41)
PANEL_BOTTOM = (20, 20, 23)
TILE = (31, 31, 35, 255)

WIZARD_SIZES = [(202, 386), (269, 515), (336, 643), (403, 772), (534, 1022)]
SMALL_SIZES = [58, 77, 97, 116, 124, 143, 159]


def dot(size: int) -> Image.Image:
    """The app icon (same proportions as make_icon.py)."""
    s = size * 4  # draw large, scale down for smooth edges
    img = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    pad = s * 0.04
    d.ellipse([pad, pad, s - pad, s - pad], fill=RING)
    inner = s * 0.14
    d.ellipse([inner, inner, s - inner, s - inner], fill=(0, 0, 0, 0))
    core = s * 0.23
    d.ellipse([core, core, s - core, s - core], fill=GREEN)
    return img.resize((size, size), Image.LANCZOS)


def wizard(w: int, h: int) -> Image.Image:
    """Dark vertical panel, icon a third of the way down, green glow behind it."""
    img = Image.new("RGBA", (w, h))
    px = img.load()
    for y in range(h):
        t = y / (h - 1)
        c = tuple(round(PANEL_TOP[i] + (PANEL_BOTTOM[i] - PANEL_TOP[i]) * t) for i in range(3))
        for x in range(w):
            px[x, y] = (*c, 255)
    icon = round(w * 0.46)
    cx, cy = w // 2, round(h * 0.36)
    glow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    r = icon * 0.9
    ImageDraw.Draw(glow).ellipse([cx - r, cy - r, cx + r, cy + r], fill=(118, 185, 0, 70))
    glow = glow.filter(ImageFilter.GaussianBlur(icon * 0.45))
    img = Image.alpha_composite(img, glow)
    img.alpha_composite(dot(icon), (cx - icon // 2, cy - icon // 2))
    return img


def small(n: int) -> Image.Image:
    """The icon on a dark rounded tile."""
    s = n * 4
    tile = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    ImageDraw.Draw(tile).rounded_rectangle([0, 0, s - 1, s - 1], radius=s * 0.22, fill=TILE)
    tile = tile.resize((n, n), Image.LANCZOS)
    icon = round(n * 0.7)
    tile.alpha_composite(dot(icon), ((n - icon) // 2, (n - icon) // 2))
    return tile


def main(root: Path) -> None:
    out = root / "installer" / "art"
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob("*.png"):
        old.unlink()
    for w, h in WIZARD_SIZES:
        wizard(w, h).save(out / f"wizard-{w}x{h}.png", optimize=True)
    for n in SMALL_SIZES:
        small(n).save(out / f"small-{n}.png", optimize=True)
    print("wrote", len(WIZARD_SIZES) + len(SMALL_SIZES), "images to", out)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
