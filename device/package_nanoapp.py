#!/usr/bin/env python3
"""Build the Folio 7 design candidate using the NanoApps SDK."""
from pathlib import Path
import hashlib
import json
import struct
import subprocess
import os
import sys
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
SDK_ROOT = Path(os.environ["NANOAPPS_ROOT"]).resolve()
SDK_TOOLS = SDK_ROOT / "tools"
sys.path.insert(0, str(SDK_TOOLS))

sys.path.insert(0, str(SDK_TOOLS / "dependencies" / "ipodhax"))

from PIL import Image
from ipodhax.silverdb import pack_silverdb
import package_app

APP_FOLDER_ID = "reader_next"          # SBID = hb.reader_next
BUNDLE_ID     = "com.wxh.nano.reader.next"
DISPLAY_NAME  = "Folio 7"
MIN_RESIDENT  = 1794120442


def pack_icon_bin(png_path: Path, scratch: Path) -> bytes:
    icons_src = scratch / "icons_src"
    icons_src.mkdir(parents=True, exist_ok=True)
    dst = icons_src / "229441873_1888.png"
    Image.open(png_path).convert("RGBA").resize((112, 112), Image.LANCZOS).save(dst)
    icondb = scratch / "icons.bin"
    with open(icondb, "wb") as f:
        pack_silverdb(f, icons_src)
    data = icondb.read_bytes()
    ds = struct.unpack_from("<I", data, 4)[0]
    off = struct.unpack_from("<I", data, 28 + 4)[0]
    ln = struct.unpack_from("<I", data, 28 + 8)[0]
    blob = data[ds + off : ds + off + ln]
    assert len(blob) == 112 * 112 * 4 + 32, f"unexpected icon.bin size {len(blob)}"
    return blob


def main():
    hbapp = HERE / "build/reader_next.hbapp"
    if not hbapp.is_file():
        raise SystemExit("Build reader_next.hbapp first via make!")
    exe = hbapp.read_bytes()
    sbid = f"hb.{APP_FOLDER_ID}"
    app_id = 0x10000000 | (
        int.from_bytes(hashlib.sha256(BUNDLE_ID.encode()).digest()[:4], "little") & 0x0FFFFFFF
    )

    out_zip = HERE / "build/Folio-7-ABI2.zip"
    with tempfile.TemporaryDirectory(prefix="rn-pkg-") as td:
        td_path = Path(td)
        # Generate the pinned SDK's shared surface resource from its tracked YAML.
        screen = td_path / "screen.bin"
        subprocess.run([
            "cargo", "run", "--release", "--locked", "--manifest-path",
            str(SDK_TOOLS / "dependencies/silverutil/Cargo.toml"),
            "--bin", "silverutil", "--", "create", str(SDK_TOOLS / "screens"), str(screen),
        ], check=True)
        icon_png = HERE.parent / "artwork/folio7.png"
        icon_blob = pack_icon_bin(icon_png, td_path)

        appf = td_path / f"{APP_FOLDER_ID}.app"
        subprocess.run(
            [
                sys.executable,
                str(SDK_TOOLS / "mkapp.py"),
                "bundle",
                str(appf),
                "--id", hex(app_id),
                "--kind", "1",
                "--sbid", sbid,
                "--name", sbid,
                "--label-id", hex(app_id),
                "--label-tag", "0x48426170",
                "--label-text", DISPLAY_NAME,
                "--screen-id", "229474306",
                "--layout-id", "229474305",
                "--screen-tag", "0x48425344",
                "--screen", str(screen),
            ],
            check=True,
            stdout=subprocess.DEVNULL,
        )
        bundle = appf.read_bytes()
        manifest = package_app.manifest_for(bundle, exe, icon_blob, MIN_RESIDENT)

        staged = td_path / "Apps" / f"Reader Next.nanoapp"
        staged.mkdir(parents=True)
        (staged / "app.hbapp").write_bytes(exe)
        (staged / "icon.bin").write_bytes(icon_blob)
        (staged / "manifest.napp").write_bytes(manifest)
        package_app.write_package(td_path / "Apps", out_zip, MIN_RESIDENT)

    # Verify ZIP integrity & manifest fields
    with zipfile.ZipFile(out_zip) as z:
        prefix = f"Reader Next.nanoapp/"
        assert set(z.namelist()) == {prefix + x for x in ("manifest.napp", "app.hbapp", "icon.bin")}
        m = z.read(prefix + "manifest.napp")
        magic, ver, abi, fw, min_res = struct.unpack_from("<5I", m)
        assert (magic, ver, abi, fw, min_res) == (0x504E4248, 1, 2, 0x010102, MIN_RESIDENT)

    _, entry, image, span, relocs, _ = struct.unpack_from("<6I", exe)
    report = {
        "result": "package_verified",
        "package": str(out_zip),
        "zip_sha256": hashlib.sha256(out_zip.read_bytes()).hexdigest(),
        "app_sha256": hashlib.sha256(exe).hexdigest(),
        "app_bytes": len(exe),
        "image_bytes": image,
        "arena_span": span,
        "relocations": relocs,
        "entry_offset": entry,
        "sbid": sbid,
        "bundle_id": BUNDLE_ID,
        "abi": 2,
        "firmware": "1.1.2 (39A10023)",
        "min_resident": MIN_RESIDENT,
    }
    (HERE / "build/package-report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
