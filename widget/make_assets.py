"""Draws the widget package's icons: the tray icon's green dot in a white ring.

Run once (build_widget.ps1 does it when Assets/ is missing):
    python -I make_assets.py <widget dir>
"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw

GREEN = (118, 185, 0, 255)
RING = (235, 235, 235, 255)


def dot(size: int, canvas=None) -> Image.Image:
    """Ring + dot, drawn 4x larger then scaled down for smooth edges."""
    s = size * 4
    img = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    pad = s * 0.04
    d.ellipse([pad, pad, s - pad, s - pad], fill=RING)
    inner = s * 0.13
    d.ellipse([inner, inner, s - inner, s - inner], fill=(0, 0, 0, 0))
    core = s * 0.22
    d.ellipse([core, core, s - core, s - core], fill=GREEN)
    img = img.resize((size, size), Image.LANCZOS)
    if canvas:
        w, h = canvas
        out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        out.paste(img, ((w - size) // 2, (h - size) // 2), img)
        return out
    return img


def main(root: Path) -> None:
    assets = root / "Assets"
    gamebar = root / "GameBar"
    assets.mkdir(exist_ok=True)
    gamebar.mkdir(exist_ok=True)
    dot(44).save(assets / "Square44x44Logo.png")
    dot(150, None).resize((150, 150)).save(assets / "Square150x150Logo.png")
    dot(50).save(assets / "StoreLogo.png")
    dot(200, (620, 300)).save(assets / "SplashScreen.png")
    dot(64).save(gamebar / "icon.png")
    print("assets written to", assets)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
