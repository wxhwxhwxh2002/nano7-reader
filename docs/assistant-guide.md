# For a local install assistant: Folio 7

## Copy this block

> Please help me install or upgrade Folio 7 on my iPod nano 7 and get me reading my first book. Read docs/install-and-use.md and this document first. Do everything that can be done on the computer yourself (identifying, verifying, backing up, copying, reading back); hand me only button presses, screen checks and decisions that could erase data. First report the model year, your evidence for NanoApps / ABI, and the target volume. If it is stock or unknown, walk me through the upstream NanoApps instructions; if ABI 2 already works, start at app install. Keep my music, apps, reading progress and bookmarks, and finally tell me where the backup is and which steps were actually tested.

## Steps for the assistant

1. **Check the local files.** Locate the downloaded or built package and verify any published SHA-256 (`shasum -a 256 <file>` on macOS, `Get-FileHash -Algorithm SHA256` on Windows). Published checksums apply to the original Chinese release, not to an English build. Unzip into a new folder.
2. **Identify the device.** Confirm the target volume by capacity, removability, folder layout and the user. Record OS, model and NanoApps release. Verified target: 2015, 1.1.2 (39A10023), NanoApps 1.0.1 / ABI 2. Have the user confirm a bundled app launches. If there are several nanos or the evidence conflicts, ask. Detect the path or drive letter fresh, and again after reconnecting.
3. **Stock devices are separate.** Give the user the upstream instructions and confirm backups together. Permission to install the app covers only Folio 7 files; explain any system update, restore or erase and let the user decide. [Upstream instructions](https://github.com/nfzerox/NanoApps#download-and-install-nanoapps) · [Tested 1.0.1 release](https://github.com/nfzerox/NanoApps/releases/tag/build-0c2bd815217b964f364edd527ae07c72b4217b94)
4. **Back up first.** In a new folder, copy `Apps/Reader Next.nanoapp`, `Data/ReaderNext` and any same-named books you may overwrite. Note what didn't exist and verify by relative path, size and SHA-256. Check free space and write access. Don't touch other titles, music or the upstream environment.
5. **Deploy and verify.** Install only the app folder to `Apps/Reader Next.nanoapp`. You may stage the three files in a temporary folder on the volume, verify, then swap; restore the backup if the swap fails. Compare each file again. Copy the sample to `Books/first-book.txt` (rename if taken). If a write fails, check whether the volume dropped before retrying.
6. **Eject and accept.** Eject properly, then have the user open Folio 7, open the sample, add a bookmark, press Home and reopen. Upgraders also check an old book and bookmark. Separate what you verified on the computer from what the user saw on the device.
7. **Roll back if needed.** Save the latest progress first, then restore the old app. Restoring old `Data/ReaderNext` rewinds progress, so the user chooses. Report versions, volume, backup path, checks and open items.

With only web chat, guide the user step by step and say which steps they confirm.

## Demonstrating deletion

Create a disposable, uniquely named sample book or two-chapter set. Have the user delete one chapter via "Edit", check the other chapter and its bookmark, then delete the test book from the shelf if wanted. After a partial delete, check what remains and the backup before retrying or restoring.

## Optional: checking illustrations and fonts

Try one book in a new computer folder first. Check `Books/Title/.img/`, the text, the cover and any comic `.rn1/` file by file. Keep the original; if a re-exported EPUB changes text or chapters, give it a new title. Only if the user wants a custom font, use one they may convert, and copy `Fonts/*.rnf` from Studio's output to `Fonts` in the device root. List and back up existing fonts first (16 at most). Don't attach the user's fonts or books to public reports.

Have the user check "Settings → Novel font" (preview, switch, reopen), then double-tap an image page, drag, and tap to exit. Keep compatible old book copies in case of rollback.
