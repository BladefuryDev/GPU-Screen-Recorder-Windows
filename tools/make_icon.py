"""Draws src/gsr-win.ico: the tray icon's green dot in a white ring, at every
size Windows asks for (taskbar, Start menu, desktop, Settings > Apps).

    python -I tools/make_icon.py <project dir>
"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw

GREEN = (118, 185, 0, 255)
RING = (235, 235, 235, 255)


def dot(size: int) -> Image.Image:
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


def main(root: Path) -> None:
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    out = root / "src" / "gsr-win.ico"
    dot(256).save(out, sizes=[(s, s) for s in sizes], append_images=[dot(s) for s in sizes[:-1]])
    print("wrote", out)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
