"""Round 16 ASan/UBSan regression driver for RNF1 custom fonts & TXT illustration double-tap zoom.

All samples are generated locally.
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent


def fnv1a32(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def write_synth_rnf(out_path: Path, display_name: str, seed: int) -> None:
    """Build a minimal 100% valid RNF1 binary (no external TTF needed)."""
    chars = sorted(set(
        list(range(0x20, 0x7F)) +
        [ord(c) for c in "春风十里，不如掌心读一页好书。七海边的信灯塔旁的小书店收到了海上的来信。信封里有一张地图，标着星星和岛屿。①·「」"]
    ))
    sizes = [16, 18, 20, 23]
    name_b = display_name.encode("utf-8")[:31]
    name_padded = name_b + b"\x00" * (32 - len(name_b))
    size_offs = []
    chunks = []
    cur = 64
    for px in sizes:
        size_offs.append(cur)
        idx_buf = bytearray()
        blob = bytearray()
        for cp in chars:
            adv = (px // 2 + 1) if cp < 0x80 else px
            if cp == 0x20:
                off = len(blob)
                blob.append(0)
                w, h = 0, 0
            else:
                w = min(20, max(6, adv - 2))
                h = min(20, max(8, px - 2))
                off = len(blob)
                blob.append(1)  # xoff = 1
                nbytes = (w * h + 1) // 2
                pat = ((seed * 3 + (cp & 7)) % 10) + 5
                blob.extend(bytes([(pat << 4) | pat]) * nbytes)
            off_wh = (off & 0x3FFFFF) | ((w & 31) << 22) | ((h & 31) << 27)
            idx_buf += struct.pack("<HBbI", cp, adv, 2, off_wh)
        data_off = cur + 16 + len(idx_buf)
        sh = struct.pack("<IIHHI", len(chars), data_off, int(px * 0.85), px, 0)
        chunk = sh + bytes(idx_buf) + bytes(blob)
        chunk += b"\x00" * ((-len(chunk)) & 3)
        chunks.append(chunk)
        cur += len(chunk)
    hdr_body = struct.pack("<IHH32s4II", 0x31464E52, 1, 4, name_padded, *size_offs, 0)
    hdr = hdr_body + struct.pack("<I", fnv1a32(hdr_body))
    out_path.write_bytes(hdr + b"".join(chunks))


def write_synth_jpg(path: Path, size: tuple[int, int], bg: tuple[int, int, int], accent: tuple[int, int, int]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    im = Image.new("RGB", size, bg)
    dr = ImageDraw.Draw(im)
    w, h = size
    dr.rectangle([20, 20, w - 21, h - 21], outline=accent, width=10)
    dr.ellipse([w // 3, h // 4, 2 * w // 3, h // 2], fill=accent)
    im.save(path, "JPEG", quality=86)


def populate_synthetic(vroot: Path) -> None:
    fonts = [
        ("01_细黑.rnf", "测试细黑"),
        ("02_测试黑体.rnf", "测试黑体"),
        ("03_宋体.rnf", "测试宋体"),
        ("04_楷体.rnf", "楷体示例"),
        ("05_仿宋.rnf", "测试仿宋"),
        ("06_圆体.rnf", "圆体示例"),
    ]
    for i, (fn, name) in enumerate(fonts):
        write_synth_rnf(vroot / "Fonts" / fn, name, i + 1)

    b01 = vroot / "Books" / "书屋 01"
    write_synth_jpg(b01 / "cover.jpg", (480, 720), (240, 232, 220), (190, 70, 50))
    write_synth_jpg(b01 / ".img" / "001.jpg", (1080, 620), (235, 245, 250), (60, 120, 190))
    (b01 / "001_彩页.txt").write_text("[RN:IMG:.img/001.jpg]\n", encoding="utf-8")

    b11 = vroot / "Books" / "书屋 11"
    write_synth_jpg(b11 / "cover.jpg", (480, 720), (245, 235, 230), (200, 90, 70))
    write_synth_jpg(b11 / ".img" / "001.jpg", (720, 1080), (245, 230, 235), (210, 70, 90))
    write_synth_jpg(b11 / ".img" / "002.jpg", (720, 1080), (230, 245, 235), (60, 150, 90))
    (b11 / "001_彩页.txt").write_text(
        "[RN:IMG:.img/001.jpg]\n\n[RN:IMG:.img/002.jpg]\n", encoding="utf-8"
    )
    prose = ("① 海边的信\n\n" + "灯塔旁的小书店收到了海上的来信。信封里有一张地图，标着星星和岛屿。\n\n" * 14)
    (b11 / "002_① 海边的信.txt").write_text(prose, encoding="utf-8")


def main():
    args = [a for a in sys.argv[1:] if a != "--synthetic"]
    shot_dir = args[0] if args else None
    if shot_dir:
        Path(shot_dir).mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="r16_fz_") as td:
        td_path = Path(td)
        vroot = td_path / "ipod"
        (vroot / "Books").mkdir(parents=True)
        (vroot / "Fonts").mkdir(parents=True)

        populate_synthetic(vroot)

        # Always plant 1 corrupt .rnf to verify header/CRC rejection
        (vroot / "Fonts" / "99_corrupt.rnf").write_bytes(b"RNF1" + b"\x00" * 100)

        # Separate virtual disks keep the six-font picker assertions deterministic.
        raw = (vroot / "Fonts" / "01_细黑.rnf").read_bytes()
        bad = vroot / "invalid" / "Fonts"
        bad.mkdir(parents=True)
        (bad / "00_short.rnf").write_bytes(raw[:63])
        for leaf, offset, value in [
            ("01_count", 64, 16385),
            ("02_data", 68, len(raw) + 1),
            ("03_glyph", 64 + 16 + 8 + 4, 0xffffffff),
        ]:
            buf = bytearray(raw)
            struct.pack_into("<I", buf, offset, value)
            (bad / (leaf + ".rnf")).write_bytes(buf)
        many = vroot / "many" / "Fonts"
        many.mkdir(parents=True)
        for i in range(18):
            (many / f"{i:02d}.rnf").write_bytes(raw)

        binary = td_path / "round16_fonts_zoom_test"
        subprocess.run([
            "clang", "-fobjc-arc", "-O1", "-fno-strict-aliasing", "-g",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-framework", "Foundation", "-framework", "CoreGraphics",
            "-framework", "CoreText", "-framework", "ImageIO",
            "-I", str(HERE.parent / "device"), str(HERE / "round16_fonts_zoom_test.m"),
            "-o", str(binary),
        ], check=True)

        cmd = [str(binary), str(vroot)]
        if shot_dir:
            cmd.append(shot_dir)
        subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
