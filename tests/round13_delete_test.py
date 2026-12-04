"""Round 13 ASan/UBSan regression driver for On-Device Book & Chapter Deletion.

Covers all 4 Codex audit scenarios + full end-to-end R13 invariants:
  1. Path guard security unit tests
  2. Exact modal hitboxes (right/left/top/bottom masks, 12px button gap, 1px boundaries, drag)
  3. Strict <= 12 ops/frame budget on outer-10 + inner-12 + 30 metadata files
  4. Long-named (70-char) unseen sibling chapter untouched when deleting sole visible chapter
  5. Multi-chapter comic (>6 chaps footer, 40-file ch01 + .rn1/._/.DS_Store, selective bookmark scrub)
  6. Partial failure (both whole-book & single-chapter) preserves ALL saves/bookmarks/thumb/last_hash
  7. Empty-shelf landing + clean retry after unlocking
  8. Optional 240x432 UI screenshot capture for visual inspection
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

from PIL import Image

HERE = Path(__file__).resolve().parent


def write_tiny_png(path: Path, color: tuple[int, int, int]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGB", (64, 96), color).save(path, compress_level=1)


def main():
    shot_dir = sys.argv[1] if len(sys.argv) > 1 else None
    if shot_dir:
        Path(shot_dir).mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        main_root = tmp_path / "main_lib"
        locked_root = tmp_path / "locked_lib"
        (main_root / "Data").mkdir(parents=True)
        (locked_root / "Data").mkdir(parents=True)

        # 1. BudgetBook: exact outer-10 + inner-12 layout to stress per-frame <= 12 budget!
        budget = main_root / "Books" / "BudgetBook"
        for i in range(1, 11):
            write_tiny_png(budget / f"o{i:02d}.png", (190, 210, 230))
        inner = budget / "inner"
        inner.mkdir(parents=True)
        for i in range(1, 13):
            (inner / f"in{i:02d}.dat").write_bytes(b"slice-test")

        # 2. FlatAlbum: flat comic with .rn1/ hidden dir
        flat = main_root / "Books" / "FlatAlbum"
        for i in range(1, 15):
            write_tiny_png(flat / f"{i:02d}.png", (180, 200, 230))
        (flat / ".rn1").mkdir(parents=True)
        (flat / ".rn1" / "01.png.fit").write_bytes(b"RNC1dummy")

        # 3. LongSiblingComic: 1 visible short chapter + 1 unseen 70-ASCII-char chapter!
        long_sib = main_root / "Books" / "LongSiblingComic"
        write_tiny_png(long_sib / "short_ch" / "01.png", (190, 220, 200))
        write_tiny_png(long_sib / "short_ch" / "02.png", (190, 220, 210))
        long_name = "very_long_chapter_directory_name_70_ascii_chars_0123456789012345678901"
        assert len(long_name) == 70
        write_tiny_png(long_sib / long_name / "01.png", (230, 190, 170))

        # 4. MangaSeven: 7 chapters (>6 footer!); ch01 has 40+ files incl. .rn1/, ._*, .DS_Store
        m7 = main_root / "Books" / "MangaSeven"
        ch01 = m7 / "ch01"
        for i in range(1, 33):
            write_tiny_png(ch01 / f"{i:02d}.png", (210, 225, 240))
        (ch01 / ".rn1").mkdir(parents=True)
        for i in range(1, 7):
            (ch01 / ".rn1" / f"{i:02d}.png.fit").write_bytes(b"RNC1dummy")
        (ch01 / "._01.png").write_bytes(b"AppleDouble")
        (ch01 / ".DS_Store").write_bytes(b"Bud1")
        for c in range(2, 8):
            ch = m7 / f"ch{c:02d}"
            write_tiny_png(ch / "01.png", (240 - c * 10, 210, 200))
            write_tiny_png(ch / "02.png", (200, 240 - c * 10, 210))
            (ch / ".rn1").mkdir(parents=True)
            (ch / ".rn1" / "01.png.fit").write_bytes(b"RNC1dummy")
            (ch / ".DS_Store").write_bytes(b"Bud1")

        # 5. NovelSolo.txt: UTF-8 Chinese TXT novel
        txt = (
            "第一章 港口\n\n"
            + ("秋夜的海雾顺着旧防波堤慢慢退去，远处的航标灯有节奏地亮着。\n" * 45)
            + "\n第二章 归航\n\n"
            + ("第二天清晨，海面恢复了平静。\n" * 20)
        )
        (main_root / "Books" / "NovelSolo.txt").write_bytes(txt.encode("utf-8"))

        # 6. Locked library: LockedBook (whole-book partial fail) + LockedChapBook (single-chapter partial fail)
        lbook = locked_root / "Books" / "LockedBook"
        write_tiny_png(lbook / "normal_01.png", (200, 200, 200))
        lsub1 = lbook / "locked_sub"
        write_tiny_png(lsub1 / "stubborn.png", (255, 80, 80))

        lcbook = locked_root / "Books" / "LockedChapBook"
        write_tiny_png(lcbook / "ch01" / "01.png", (210, 210, 230))
        lsub2 = lcbook / "ch01" / "locked_sub"
        write_tiny_png(lsub2 / "stubborn.png", (255, 90, 90))
        write_tiny_png(lcbook / "ch02" / "01.png", (190, 230, 200))

        binary = tmp_path / "round13_delete_test"
        subprocess.run([
            "clang", "-fobjc-arc", "-O1", "-fno-strict-aliasing", "-g",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-framework", "Foundation", "-framework", "CoreGraphics",
            "-framework", "CoreText", "-framework", "ImageIO",
            "-I", str(HERE.parent), str(HERE / "round13_delete_test.m"),
            "-o", str(binary),
        ], check=True)

        try:
            cmd = [str(binary), str(main_root), str(locked_root)]
            if shot_dir:
                cmd.append(shot_dir)
            subprocess.run(cmd, check=True)
        finally:
            for p in (lsub1, lsub2):
                if p.exists():
                    os.chmod(p, 0o755)


if __name__ == "__main__":
    main()
