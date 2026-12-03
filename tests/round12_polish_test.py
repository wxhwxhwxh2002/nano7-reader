"""Round 12 device-side polish regression driver (ASan/UBSan):
  - Exact image-rect zoom anchor mapping (4x 1584x2248, 3x 1600x1200, 3x 180x432)
  - Touch-preemptible .rn1/.fit background prefetch (aborts within 1 32 KB chunk)
  - Hardened rn_txt_engine.h (1-line epigraph, whitespace-only chapter, EOF trailing
    blank-line boundary, dense newline-free CJK prev-page, expanded CN/JP headings)
  - Chapter-list bookmark ribbon badge in RN_VIEW_CHAPTERS.
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from PIL import Image

HERE = Path(__file__).resolve().parent
PREFIX = struct.Struct("<4sBBHHHIIII")


def fnv32(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def make_rnc1(codec: int, layer: int, w: int, h: int, src: bytes, pixels: bytes) -> bytes:
    hdr = PREFIX.pack(b"RNC1", codec, layer, 0, w, h, len(src), fnv32(src), len(pixels), fnv32(pixels))
    return hdr + struct.pack("<I", fnv32(hdr)) + pixels


def main():
    shot_dir = sys.argv[1] if len(sys.argv) > 1 else None
    if shot_dir:
        Path(shot_dir).mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "Data").mkdir()

        # 1. AnchorBook (3 different aspect ratios + multi-chunk >= 120 KB PNG for preempt test)
        abook = root / "Books" / "AnchorBook"
        rn1 = abook / ".rn1"
        rn1.mkdir(parents=True)

        # Page 0: 1584x2248 noisy PNG (> 100 KB so multi-chunk yield test crosses >= 3 chunks!)
        p0 = Image.new("L", (1584, 2248), 240)
        px0 = p0.load()
        for y in range(0, 2248, 7):
            for x in range(0, 1584, 5):
                px0[x, y] = ((x * 37 + y * 91) ^ (x >> 2)) & 0xFF
        p0_path = abook / "01_manga.png"
        p0.save(p0_path, compress_level=0)  # uncompressed deflate -> > 3 MB, instant save!
        src0 = p0_path.read_bytes()
        assert len(src0) > 100_000

        # Page 1: 1600x1200 wide 4:3 PNG
        p1 = Image.new("L", (1600, 1200), 220)
        p1_path = abook / "02_wide.png"
        p1.save(p1_path, compress_level=1)
        src1 = p1_path.read_bytes()

        # Page 2: 180x432 tall strip PNG
        p2 = Image.new("L", (180, 432), 230)
        p2_path = abook / "03_tall.png"
        p2.save(p2_path, compress_level=1)
        src2 = p2_path.read_bytes()

        fit_g4 = bytes([0xFF]) * (240 * 432 // 2)
        z3_g4  = bytes([0xDD]) * (720 * 1080 // 2)
        z4_g4  = bytes([0xCC]) * (960 * 1440 // 2)

        (rn1 / "01_manga.png.fit").write_bytes(make_rnc1(1, 0, 240, 432, src0, fit_g4))
        (rn1 / "01_manga.png.zoom4").write_bytes(make_rnc1(1, 2, 960, 1440, src0, z4_g4))
        (rn1 / "02_wide.png.fit").write_bytes(make_rnc1(1, 0, 240, 432, src1, fit_g4))
        (rn1 / "02_wide.png.zoom").write_bytes(make_rnc1(1, 1, 720, 1080, src1, z3_g4))
        (rn1 / "03_tall.png.fit").write_bytes(make_rnc1(1, 0, 240, 432, src2, fit_g4))
        (rn1 / "03_tall.png.zoom").write_bytes(make_rnc1(1, 1, 720, 1080, src2, z3_g4))

        # 2. EpubEdge: 4 chapters exercising all Codex EPUB edge cases
        ebook = root / "Books" / "EpubEdge"
        ebook.mkdir(parents=True)
        # Ch 0: 1-line short epigraph (preserved by Codex's updated Studio!)
        (ebook / "01_epigraph.txt").write_bytes("献给海边的旧灯塔。".encode("utf-8"))
        # Ch 1: Whitespace-only chapter
        (ebook / "02_blank.txt").write_bytes("\n\n   \n\u3000\u3000\n".encode("utf-8"))
        # Ch 2: 1.5 screens of text followed by trailing blank/space/U+3000 lines at EOF
        ch2 = ("海风穿过防波堤，老港口的灯塔依旧亮着。\n" * 24) + "\n\n   \n\u3000\u3000\n\n"
        (ebook / "03_eof_blanks.txt").write_bytes(ch2.encode("utf-8"))
        # Ch 3: Expanded CN/JP headings + 6 KB dense newline-free CJK paragraph!
        dense = "远处的汽笛声在夜雾里缓缓散开，码头石阶上沾着微凉的海水，灯塔红光每隔四秒扫过平静的海面。" * 60
        ch3 = (
            "引子 夜雾里的港湾\n\n"
            "プロローグ\n\n"
            + dense + "\n\n"
            "终章 归航\n\n"
            "あとがき\n"
            "感谢阅读。\n"
        )
        (ebook / "04_dense_jp.txt").write_bytes(ch3.encode("utf-8"))

        binary = root / "round12_polish_test"
        subprocess.run([
            "clang", "-fobjc-arc", "-O1", "-g",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-framework", "Foundation", "-framework", "CoreGraphics",
            "-framework", "CoreText", "-framework", "ImageIO",
            "-I", str(HERE.parent), str(HERE / "round12_polish_test.m"),
            "-o", str(binary),
        ], check=True)

        cmd = [str(binary), str(root)]
        if shot_dir:
            cmd.append(shot_dir)
        subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
