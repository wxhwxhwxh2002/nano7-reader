"""Round 14 ASan/UBSan regression driver for >12-book bookshelf thumbnail cache fix.

Verifies:
  1. Synthetic 18-volume library (> RN_THUMB_SLOTS = 12): top & bottom viewport cover
     loading, zero idle LRU thrashing over 200 frames, Hero card = book #18 Frame-0 preload,
     and defensive s_boundary reset on opening a chapter.
  2. Adversarial 24-book library: placeholder-row cache recovery after scroll bounce,
     corrupt cover rejection without retry loop, and bottom-of-shelf deletion convergence.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

from PIL import Image

HERE = Path(__file__).resolve().parent


def make_synth_library(root: Path) -> None:
    books = root / "Books"
    books.mkdir(parents=True, exist_ok=True)
    for i in range(1, 25):
        d = books / f"Book {i:02d}"
        d.mkdir(parents=True, exist_ok=True)
        (d / "001_ch1.txt").write_text(f"Chapter 1 of Book {i:02d}\nHello world.\n", encoding="utf-8")
        if i == 23:
            # Index 22 (Book 23): deliberately corrupt JPEG to test clean rejection
            (d / "cover.jpg").write_bytes(b"\xff\xd8\xff\xe0CORRUPT_NOT_A_VALID_JPEG")
        else:
            r = (i * 37) % 220 + 20
            g = (i * 73) % 220 + 20
            b = (i * 113) % 220 + 20
            Image.new("RGB", (80, 110), (r, g, b)).save(d / "cover.jpg", "JPEG", quality=85)


def main():
    shot_dir = sys.argv[1] if len(sys.argv) > 1 else None
    if shot_dir:
        Path(shot_dir).mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="r14_thumb_") as td:
        td_path = Path(td)
        series_root = td_path / "series_ipod"
        series_root.mkdir()
        bdir = series_root / "Books"
        bdir.mkdir()
        for i in range(1, 19):
            d = bdir / f"Vol {i:02d}"
            d.mkdir()
            (d / "001_ch1.txt").write_text("Hello\n", encoding="utf-8")
            (d / "002_ch2.txt").write_text("World\n", encoding="utf-8")
            Image.new("RGB", (80, 110), ((i * 40) % 255, 120, 180)).save(d / "cover.jpg", "JPEG")

        synth_root = td_path / "synth24_ipod"
        make_synth_library(synth_root)

        binary = td_path / "round14_thumb_test"
        subprocess.run([
            "clang", "-fobjc-arc", "-O1", "-fno-strict-aliasing", "-g",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-framework", "Foundation", "-framework", "CoreGraphics",
            "-framework", "CoreText", "-framework", "ImageIO",
            "-I", str(HERE.parent / "device"), str(HERE / "round14_thumb_test.m"),
            "-o", str(binary),
        ], check=True)

        cmd = [str(binary), str(series_root), str(synth_root)]
        if shot_dir:
            cmd.append(shot_dir)
        subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
