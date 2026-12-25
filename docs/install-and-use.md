# Folio 7: starting from zero

You need a 2015 iPod nano 7, a data cable, and Folio 7 (`Folio-7-ABI2.zip`: the English RC3 build from this fork, or built from source). If this is your first time tinkering with a nano, have an assistant that can access your files and verify disks and backups help you: send it the opening block of the [assistant guide](assistant-guide.md). You can also do it all yourself.

## 1. What state is your nano in?

| What you see | Next step |
|---|---|
| NanoApps 1.0.1 / ABI 2 is installed and its own apps open | Go to step 2. You only need to copy one folder. |
| Still stock software | First keep re-importable copies of your music and any device files you need, confirm your model year and version, then follow **Download and Install NanoApps** upstream. Downloads for 2012 and 2015 are separate, and disk resources must match the same release. Eject safely, open a bundled app to verify, then return. If asked to restore or erase, check your backups and the message first. |
| Second-hand, unknown year, or had an older reader | Confirm the model year and which NanoApps release was used. Version 1.1.2 in Settings, or an Apps folder, does not by itself prove ABI 2 is ready. Meanwhile you can do step 3 on the computer. |

Verified combination: **2015 model, 1.1.2 (39A10023), NanoApps 1.0.1 / ABI 2**. [NanoApps install instructions](https://github.com/nfzerox/NanoApps#download-and-install-nanoapps) · [NanoApps 1.0.1 release used](https://github.com/nfzerox/NanoApps/releases/tag/build-0c2bd815217b964f364edd527ae07c72b4217b94)

## 2. Install or upgrade the reader

1. Unzip `Folio-7-ABI2.zip` to get `Reader Next.nanoapp` (the folder name keeps old progress). If a Mac shows it as a single item, copy the whole item.
2. Pause playback, connect the nano, and open it as a disk in Finder or File Explorer. If you only see the sync screen, use Disk Mode: with the cable connected, hold Home and Power, release when the screen first goes black, then immediately hold both volume buttons until Disk Mode appears.
3. Before upgrading, copy the existing `Apps/Reader Next.nanoapp` and `Data/ReaderNext` (progress, settings, bookmarks) to a new backup folder. They may not exist on a first install. Books stay in `Books`.
4. Copy the whole `Reader Next.nanoapp` into `Apps`, replacing only that item and updating all three files. Inside you should see `manifest.napp`, `app.hbapp` and `icon.bin`.
5. After adding a first book, eject safely before unplugging. To leave Disk Mode, hold Home + Power until the Apple logo appears. Look for **Folio 7**, a disc icon with a red "7" bookmark.

Stop if there are two disks with the same name, a prompt to initialize or restore, or a write failure. Installing the reader never needs a restore.

## 3. Read one page, then import your own books

Quickest test: copy `sample/first-book.txt` into `Books` on the nano (create the folder if needed). Open Folio 7 and the shelf should show "first-book".

- **Copy novels or comics directly.** Novels are UTF-8 TXT. A single comic goes in `Books/Title/001.jpg`; a multi-chapter one in `Books/Title/Chapter 01/001.png`. Zero-pad page numbers to keep order.
- **Import on a computer.** Open `studio/reader-studio.html` in desktop Chrome or Edge, keeping the `pdfjs` folder beside it. First time, choose an empty folder as output. Use "Choose files" for EPUB, PDF, CBZ and TXT, and "Choose a title folder" for multi-chapter image folders.
- **Check the export.** Use default quality for most comics, or "Dense-text HD 4×" for small B&W text. Click "Check conflicts and list changes", review space, overwrites and cleanup, then "Write". EPUB exports as chapter text and PDF as page images; try a few pages first.
- **Move it to the device.** Copy the titles **inside** the output `Books` into the nano's `Books`, including hidden `.rn1` folders. The computer check only covers the output folder, so back up any title you'd replace. Keep title and chapter names when updating. If an EPUB changed a lot, use "Set export title" to save a new edition.

### Illustrations and fonts

**Illustrated novels.** "Keep EPUB illustrations" is on by default. Studio tries to keep the table of contents, cover and ruby text, and converts supported body images to JPEG (up to 720 × 1080 portrait, 1080 × 720 landscape). Check the output, then copy the whole title folder to the nano, including the hidden `.img` folder. Chapter TXT files hold markers pointing to the images. Complex layouts, pure vector SVG and small decorations may be lost.

On an image page, double-tap the center to zoom 3×, drag to look around and tap once to exit. Wide spreads rotate automatically. Deleting a whole book removes its `.img`; deleting one chapter may leave shared images, so keep them.

**Custom fonts.** The built-in system font works without any setup. For another font, use a TTF or OTF you have the right to use and convert.

1. In Studio choose an empty folder, add the font with "Choose files", then click "Write" and wait for verification. Large fonts take a while.
2. Copy the `.rnf` files from the output `Fonts` folder to `Fonts` on the nano, next to `Books`. Keep at most 16, with short, distinct names. Back up before replacing a font of the same name.
3. Eject safely, reopen Folio 7 and go to "Settings → Novel font" to preview and choose. The character set is limited, so switch back to "System font" if text looks wrong.

**Upgrading from RC2.** Existing TXT books and comics keep working. Old EPUB exports don't gain images; export a new copy with "Set export title" if you want them. New markers and chapter names can shift bookmarks. An older app can't read image markers, so keep original copies if you might roll back.

## 4. First steps

Tap the center for the toolbar and use the bottom slider to jump. Tap the middle of the left or right edge, or swipe, to turn comic pages. In manga direction, swipe right or tap left for the next page. Double-tap the center or a corner to zoom, drag to look around, double-tap again to shrink.

Tap the ribbon in the toolbar to save or remove a bookmark (up to 32 per title). Press Home and reopen to check that reading resumes.

## Deleting books or chapters on the nano

**There is no recycle bin.** Keep the originals on your computer, and back up `Data/ReaderNext` if you want your reading position back.

- **Whole book:** tap "Edit" at the bottom right of the shelf, then "Delete" beside the title, then the red "Delete". Folder titles are removed with everything in them, including unlisted files, along with progress and bookmarks.
- **One chapter:** in the chapter list tap "Edit", then "Delete" beside the chapter. Only that chapter is removed, even if it is the last visible one; other files may stay on disk.
- **Cancel or finish:** tap "Cancel" or outside the dialog to cancel. Tap "Done" to leave edit mode.
- **"Some files remain":** removed content must be restored from backup, and saved data is kept if deletion errors. Check what's left, clear causes such as read-only flags, and retry. macOS may leave hidden `._Title` files, which the reader ignores.

## 5. Checks and rollback

- No icon: confirm the upstream apps open and the path is exactly `Apps/Reader Next.nanoapp/app.hbapp`. Empty shelf: check for a doubled `Books/Books`. Slow first zoom: confirm the speed-up folder was copied with the images.
- To uninstall, back up progress, then remove `Apps/Reader Next.nanoapp`. Keep `Data/ReaderNext` and `Books` for later. To roll back, restore the old app, and the old data if you want the old bookmarks.
- When reporting a problem, give model year, NanoApps version, computer OS, browser, the failing step and the message shown.

**Integrity (original Chinese RC3 only; an English build will differ):** `Folio-7-ABI2.zip` SHA-256 `aa24df03dc696cb70f1c1e31f9a851d1f0cff01e024d018e8114f00d828aefcb`; its `app.hbapp` is `3355e89ec7b8ed5de6b2ccb02c99aa209b2a4050f2781d868617ec8540537ee1`.

**Tested scope (original Chinese build, 2015 model):** earlier versions covered music, resume, bookmarks and deletion; RC3 acceptance covered an 18-book shelf, novel layout, illustrations, zoom and drag, and font preview and switching. Mac Chrome tested EPUB images and TTF export. Windows browsers, text PDFs with special fonts and the 2012 model were not tested upstream.
