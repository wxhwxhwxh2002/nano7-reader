# Reader Studio and Reader Next: the 4× HD layer

Desktop/device interface agreed 2026-12-02. Each page's file name includes the original extension, e.g. `01.png` maps to `.rn1/01.png.zoom4`. Original, full-page, 3× and 4× are verified separately. The desktop writes only the title folder; the device manages its own .rnf/.rnz cache and progress.

| Offset | Little-endian field | .zoom4 value |
| --- | --- | --- |
| 0–3 | 4 bytes | ASCII RNC1 |
| 4, 5 | two u8 | 1 (G4), 2 (4× layer) |
| 6–7 | u16 | 0 |
| 8, 10 | two u16 | width 960, height 1440 |
| 12, 16 | two u32 | original size, FNV-1a 32 of all original bytes |
| 20, 24 | two u32 | 691200, FNV-1a 32 of the whole payload |
| 28–31 | u32 | FNV-1a 32 of the first 28 header bytes |

Pixels run left to right by row, high nibble first. The file is exactly 691232 bytes. The hash starts at 2166136261; for each byte, XOR then multiply by 16777619, truncated to 32 bits. Old .fit and .zoom fields, sizes and encodings follow ROUND1.md.

The device tries .zoom4, .zoom, a valid on-device .rnz, then the original. G4 HD layers stay packed in memory; RGB565 .zoom is still supported. Within one open session a verified original fingerprint may be reused, but each layer checks its own header and payload. Zoom must still work with only .fit, or with any layer damaged. Desktop HD layers load on the first zoom request. The earlier "388832 bytes / 0 bytes on re-zoom" regression applies only to samples with just a valid G4 .zoom.

Reader Studio's three layers can be selected separately, with 4× off by default. Auto color writes .zoom4 only for B&W pages; color pages can use the standard .zoom. Forced G4 exports all selected layers in grayscale, while "keep original" still keeps color originals. Readers without .zoom4 support use the other layers or the original.

For joint testing, use one page to cover: old 3× only, 4× only, both, damaged 4× with good 3×, .fit plus on-device .rnz only, and a changed source file. Record bytes read and time for first verification, first HD ready and re-zoom. Device B results are filled in by the device side.
