#!/usr/bin/env python3
from __future__ import annotations
import subprocess
import sys
import tempfile
from pathlib import Path

try:
    from PIL import Image
except ImportError as exc:
    print(f"test_imgview_decode: Pillow is required for fixture generation: {exc}", file=sys.stderr)
    raise SystemExit(2)

root = Path(__file__).resolve().parent.parent
binary = root / "build" / "tests" / "imgview-decode"
with tempfile.TemporaryDirectory(prefix="ipsos-imgview-test-") as temp:
    temp_path = Path(temp)
    png_path = temp_path / "alpha.png"
    jpg_path = temp_path / "photo.jpg"
    truncated_path = temp_path / "truncated.png"

    png = Image.new("RGBA", (9, 7), (220, 80, 40, 0))
    png.putpixel((4, 3), (10, 200, 30, 255))
    png.save(png_path, format="PNG")

    jpg = Image.new("RGB", (11, 5), (90, 130, 170))
    jpg.save(jpg_path, format="JPEG", quality=90)

    truncated_path.write_bytes(png_path.read_bytes()[:-12])
    subprocess.run([str(binary), str(png_path), str(jpg_path), str(truncated_path)],
                   cwd=root, check=True)
