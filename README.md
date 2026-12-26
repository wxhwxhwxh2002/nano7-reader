# ![Folio 7, a novel and comic reader for iPod nano 7](artwork/folio7-banner.png)

This is an English translation of [wxhwxhwxh2002/nano7-reader](https://github.com/wxhwxhwxh2002/nano7-reader). All credit goes to the original authors.

[**↓ Folio 7 · 1.0 RC3 (original Chinese release)**](https://github.com/wxhwxhwxh2002/nano7-reader/releases/tag/v1.0.0-rc.3)

Read novels and comics on an iPod nano 7. Copy UTF-8 text or images directly, or use the included Folio 7 Studio to turn EPUB, PDF and CBZ files into a library on your computer. Comics support double-tap zoom and right-to-left manga paging, both novels and comics support bookmarks, and the volume keys still control your music while you read.

**RC3 adds illustrated novels and custom fonts.** Import an EPUB in Studio and its images become their own pages, with wide images rotated and double-tap 3× zoom. You can also convert your own TTF or OTF into a four-size font pack. RC3 also fixes covers reloading or missing when the shelf holds more than 12 books. [How to use](docs/install-and-use.md#illustrations-and-fonts)

To free space, tap "Edit" on the shelf to delete a whole book, or "Edit" in the chapter list to delete one chapter. [Instructions and backups](docs/install-and-use.md#deleting-books-or-chapters-on-the-nano)

## First use

The published upstream release package is in Chinese; for the English `Reader Next.nanoapp` bundle, see the [fork pre-release](https://github.com/Pavel-4n/nano7-reader-English/releases) or build from source. Upstream device testing covered a **2015 iPod nano 7, 1.1.2 (39A10023), NanoApps 1.0.1 / ABI 2**; the RC2 English build was also verified on a **2012 iPod nano 7**. The RC3 English build has also been fully tested on a 2012 iPod nano 7.

- [Install it yourself, import a first book, and roll back](docs/install-and-use.md)
- [Have a local agent install it (includes a task you can copy)](docs/assistant-guide.md)

The app appears as **Folio 7** and installs to `Apps/Reader Next.nanoapp`. Upgrading in that folder keeps reading progress and manual bookmarks.

## Building from source

Run these from the repository root on macOS. You need Git, Make, the ARM GNU Toolchain (arm-none-eabi-gcc and binutils), Rust/Cargo (the SDK requires Rust 1.85 or newer) and Python 3. Verified with GCC 15.2.0, Python 3.12, Pillow 13.0.0 and pyelftools 0.33. The first build downloads dependencies.

```sh
git clone https://github.com/nfzerox/NanoApps.git ../NanoApps
git -C ../NanoApps checkout --detach 0c2bd815217b964f364edd527ae07c72b4217b94
export NANOAPPS_ROOT="$(cd ../NanoApps && pwd)"
python3 -m venv .venv
. .venv/bin/activate
python -m pip install Pillow==13.0.0 pyelftools==0.33
make -C device PYTHON="$(command -v python)"
python device/package_nanoapp.py
```

The output is `device/build/Folio-7-ABI2.zip`. The upstream tool writes the packaging time into the ZIP, so compare the three extracted files between builds. With the macOS command line tools, `python tests/round12_polish_test.py` checks zoom anchoring, touch preemption, text boundaries and the bookmark badge, and `python tests/round13_delete_test.py` checks delete buttons, chapter preservation, partial failures and per-frame deletion counts.

More macOS tests use temporary sample books and fonts, with no nano needed:

```sh
python tests/round14_thumb_test.py
python tests/round15_epub_img_test.py
python tests/round16_fonts_zoom_test.py
```

The browser write test needs Node.js, Playwright and desktop Chrome: `node tests/studio_manifest_test.cjs`.

## License and scope
Original code and icons are MIT. The full-size 8×8 IDCT in the JPEG decoder follows the MPEG-2 reference implementation; its coefficients and function are under the [MSSG notice](licenses/MSSG-IDCT.txt). NanoApps, ipodhax and silverutil notices are in the [SDK license](licenses/NanoApps-MIT.txt), and the offline PDF component's notices and build steps are in [pdfjs](studio/pdfjs/BUILD.txt). See the [install guide](docs/install-and-use.md) for what has and hasn't been tested.
The device package also links some libgcc integer routines from GCC 15.2; the license and runtime exception are in `licenses/GCC-*.txt`.

## English Guide & Supported Formats

- Full setup guide: [docs/install-and-use.md](docs/install-and-use.md) and [docs/assistant-guide.md](docs/assistant-guide.md).
- Direct `/Books`: UTF-8 `.txt` novels or sorted image folders.
- Studio (`studio/reader-studio.html`): open in Chrome or Edge with `studio/pdfjs/` beside it, stage to an empty folder first, run preflight, then copy the output (including `.rn1` cache folders) into `/Books`.
- **Hardware verified:** Fully tested on a 2012 iPod nano 7, including the new RC3 features (custom fonts and EPUB illustrations). The original Chinese build was tested by its author on a 2015 model (1.1.2).
- Note: single-file English novels may not auto-detect chapter headings like CJK titles.

## Screenshots

![Shelf view](docs/screenshots/screenshot0004.bmp)
![Chapter list](docs/screenshots/screenshot0006.bmp)
![Settings](docs/screenshots/screenshot0003.bmp)
![Delete mode](docs/screenshots/screenshot0007.bmp)
![Fonts](docs/screenshots/screenshot0008.bmp)

