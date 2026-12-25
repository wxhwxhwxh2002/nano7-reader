"""Round 15 ASan/UBSan regression driver for EPUB full-page illustrations & light-novel headings."""
from pathlib import Path
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent


def make_test_img(path: Path, size: tuple[int, int], bg: tuple[int, int, int], accent: tuple[int, int, int]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    im = Image.new("RGB", size, bg)
    dr = ImageDraw.Draw(im)
    w, h = size
    dr.rectangle([16, 16, w - 17, h - 17], outline=accent, width=8)
    dr.line([16, 16, w - 17, h - 17], fill=accent, width=4)
    im.save(path, "JPEG", quality=88)


def main():
    shot_dir = sys.argv[1] if len(sys.argv) > 1 else None
    if shot_dir:
        Path(shot_dir).mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="r15_img_") as td:
        td_path = Path(td)
        vroot = td_path / "ipod"
        book = vroot / "Books" / "IllustNovel"
        img_dir = book / ".img"
        img_dir.mkdir(parents=True, exist_ok=True)

        make_test_img(book / "cover.jpg", (400, 600), (240, 232, 215), (180, 60, 45))
        make_test_img(img_dir / "001_portrait.jpg", (480, 760), (225, 240, 250), (40, 120, 190))
        make_test_img(img_dir / "002_wide.jpg", (820, 440), (250, 235, 220), (200, 90, 40))
        make_test_img(img_dir / "003_mid.jpg", (480, 720), (235, 245, 230), (50, 140, 80))

        (book / "001_彩插.txt").write_text(
            "[RN:IMG:.img/001_portrait.jpg]\n\n"
            "[RN:IMG:.img/002_wide.jpg]\n\n"
            "[RN:IMG:.img/999_missing.jpg]\n",
            encoding="utf-8",
        )
        (book / "002_正文插图.txt").write_text(
            "① 灯塔旁的旧书店\n\n"
            "第一段正文内容，用来测试在正文翻页遇到插图标记之前会自然停在插图前一行。\n\n"
            "第二段继续补充一些中文内容，确保这一页文字排满后再切到下一屏的整页插图。\n\n"
            "[RN:IMG:.img/003_mid.jpg]\n\n"
            "插图之后的正文继续，验证向后翻页、无历史向前翻页、字号切换与书签跳转都精准无误。\n",
            encoding="utf-8",
        )
        (book / "003_安全检查.txt").write_text(
            "[RN:IMG:../escape.jpg]\n\n"
            "[RN:IMG:/etc/passwd.jpg]\n\n"
            "正常收尾文字。\n",
            encoding="utf-8",
        )

        binary = td_path / "round15_epub_img_test"
        subprocess.run([
            "clang", "-fobjc-arc", "-O1", "-fno-strict-aliasing", "-g",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-framework", "Foundation", "-framework", "CoreGraphics",
            "-framework", "CoreText", "-framework", "ImageIO",
            "-I", str(HERE.parent / "device"), str(HERE / "round15_epub_img_test.m"),
            "-o", str(binary),
        ], check=True)

        cmd = [str(binary), str(vroot)]
        if shot_dir:
            cmd.append(shot_dir)
        subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
