"""Convert the role artwork into framed 248 × 456 DXT1 menu portraits."""

from pathlib import Path

from PIL import Image, ImageChops


ROOT = Path(__file__).resolve().parents[1]
SIZE = (248, 456)
# Zoom and crop anchors are measured on the full-height 248 × 456 reference.
FRAMES = {
    "alien": ("ALIEN", 1.52, 124, 7),
    "taylor": ("TAYLOR", 1.78, 118, 6),
    "sam": ("SAMUELS", 1.73, 124, 20),
    "joe": ("WORKING_JOE", 1.67, 124, -1),
}


def portrait(source, zoom, center, top):
    source = source.convert("RGB")
    width, height = SIZE
    scale = height / source.height
    scaled = source.resize(
        (round(source.width * scale * zoom), round(height * zoom)),
        Image.Resampling.LANCZOS,
    )
    center = round((center - (width - source.width * scale) / 2) * zoom)
    left = center - width // 2
    y = round(top * zoom)
    framed = scaled.crop((left, y, left + width, y + height))
    # Match the lower falloff of the stock cards, leaving the face untouched.
    fade = Image.new("L", (1, height))
    fade.putdata([round(255 * (1 - 0.62 * max(0, (i - 224) / (height - 225)) ** 1.5))
                  for i in range(height)])
    return ImageChops.multiply(framed, fade.resize(SIZE).convert("RGB"))


if __name__ == "__main__":
    for key, (name, zoom, center, top) in FRAMES.items():
        with Image.open(ROOT / "portrets" / f"{key}.jpeg") as source:
            output = portrait(source, zoom, center, top)
        output.save(ROOT / "data" / "UI" / "DLC" / f"MP_CONCEPT_{name}.DDS", pixel_format="DXT1")
