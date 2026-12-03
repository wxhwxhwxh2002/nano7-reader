#ifndef RN_COMIC_SOURCE_H
#define RN_COMIC_SOURCE_H

#include "rn_library.h"

typedef enum { RN_PAGE_ERROR, RN_PAGE_RAW, RN_PAGE_CACHE } rn_page_source_t;
typedef struct { uint32_t size, hash; uint16_t src_w, src_h; } rn_page_stamp_t;

static uint8_t rn_page_io[32768];

static uint32_t rn_page_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static RN_HOT_O2 uint32_t rn_page_hash_update(uint32_t h, const uint8_t *p, uint32_t n)
{
    while (n >= 4u) {
        h = (h ^ p[0]) * 16777619u;
        h = (h ^ p[1]) * 16777619u;
        h = (h ^ p[2]) * 16777619u;
        h = (h ^ p[3]) * 16777619u;
        p += 4;
        n -= 4u;
    }
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

static bool rn_prepared_path(char out[RN_PATH_CAP], const char *source, const char *ext)
{
    if (!source || !ext) return false;
    size_t len = strlen(source), dir = len;
    while (dir && source[dir - 1] != '/') dir--;
    if (dir == len || len + 5 + strlen(ext) >= RN_PATH_CAP) return false;
    memcpy(out, source, dir);
    strcpy(out + dir, ".rn1/");
    strcat(out, source + dir);
    strcat(out, ext);
    return true;
}

#define RN_PREP_ZOOM_NONE   0u
#define RN_PREP_ZOOM3_G4    1u
#define RN_PREP_ZOOM3_RGB   2u
#define RN_PREP_ZOOM4_G4    3u

/* Zero-read presence/format check for desktop .rn1/ zoom sidecars (.zoom4 or .zoom).
 * Uses file size only (reads 0 bytes from sidecar so exact read accounting holds). */
static uint8_t rn_prepared_zoom_stat(const char *source)
{
    char cache[RN_PATH_CAP];
    if (rn_prepared_path(cache, source, ".zoom4") &&
        rn_fs_size(cache) == 32u + (uint32_t)(960 * 1440 / 2)) {
        return RN_PREP_ZOOM4_G4;
    }
    if (rn_prepared_path(cache, source, ".zoom")) {
        uint32_t sz = rn_fs_size(cache);
        if (sz == 32u + (uint32_t)(720 * 1080 / 2)) return RN_PREP_ZOOM3_G4;
        if (sz == 32u + (uint32_t)(720 * 1080 * 2)) return RN_PREP_ZOOM3_RGB;
    }
    return RN_PREP_ZOOM_NONE;
}

typedef bool (*rn_source_yield_fn_t)(void);

static bool rn_page_matches_original_dims_ex(const char *path, uint32_t size, uint32_t expected,
                                             uint16_t *out_w, uint16_t *out_h,
                                             rn_source_yield_fn_t yfn)
{
    rn_file_t file;
    if (!rn_file_open(&file, path)) return false;
    bool ok = size && file.size == size;
    uint32_t sum = 2166136261u;
    bool first = true;
    int pw = 0, ph = 0;
    while (ok && size) {
        if (yfn && yfn()) { ok = false; break; }
        uint32_t n = size > sizeof(rn_page_io) ? sizeof(rn_page_io) : size;
        if (rn_file_read(&file, rn_page_io, n) != n) { ok = false; break; }
        if (first) {
            first = false;
            if (out_w || out_h) rn_probe_image_dims_buf(rn_page_io, n, &pw, &ph);
        }
        sum = rn_page_hash_update(sum, rn_page_io, n);
        size -= n;
    }
    rn_file_close(&file);
    if (ok && sum == expected) {
        if ((out_w || out_h) && (pw <= 0 || ph <= 0)) rn_probe_image_dims(path, &pw, &ph);
        if (out_w) *out_w = (pw > 0 && pw <= 65535) ? (uint16_t)pw : 0u;
        if (out_h) *out_h = (ph > 0 && ph <= 65535) ? (uint16_t)ph : 0u;
        return true;
    }
    return false;
}

static inline bool rn_page_matches_original_dims(const char *path, uint32_t size, uint32_t expected,
                                                 uint16_t *out_w, uint16_t *out_h)
{
    return rn_page_matches_original_dims_ex(path, size, expected, out_w, out_h, NULL);
}

static inline bool rn_page_matches_original(const char *path, uint32_t size, uint32_t expected)
{
    return rn_page_matches_original_dims_ex(path, size, expected, NULL, NULL, NULL);
}

/* A stamp belongs to one displayed page. Only its zoom may reuse its verified
 * fit fingerprint, and both assets still have independent payload checksums.
 * Optional yfn enables <10 ms touch preemption during background .fit prefetch. */
static bool rn_read_prepared_page_ex(const char *source, uint16_t *out, int w, int h,
                                     const rn_page_stamp_t *fit, rn_page_stamp_t *verified,
                                     rn_source_yield_fn_t yfn)
{
    int zoom = (w == 720 && h == 1080);
    if (!zoom && !(w == 240 && h == 432)) return false;
    char cache[RN_PATH_CAP];
    const char *ext = zoom ? ".zoom" : ".fit";
    if (!rn_prepared_path(cache, source, ext)) return false;

    uint8_t hdr[32];
    rn_file_t f;
    if (!rn_file_open(&f, cache)) return false;
    uint32_t bytes = f.size;
    bool ok = rn_file_read(&f, hdr, sizeof(hdr)) == sizeof(hdr);
    rn_file_close(&f);
    if (!ok || memcmp(hdr, "RNC1", 4) || hdr[5] != zoom || hdr[6] || hdr[7] ||
        rn_page_u32(hdr + 8) != ((uint32_t)w | ((uint32_t)h << 16)) ||
        rn_fnv32(hdr, 28) != rn_page_u32(hdr + 28)) return false;
    bool gray = hdr[4] == 1;
    if (!gray && hdr[4] != 2) return false;
    uint32_t left = gray ? (uint32_t)(w * h / 2) : (uint32_t)(w * h * 2);
    if (rn_page_u32(hdr + 20) != left || bytes != left + sizeof(hdr)) return false;
    rn_page_stamp_t stamp = {rn_page_u32(hdr + 12), rn_page_u32(hdr + 16), 0u, 0u};
    /* RetailOS FOBJ has one shared stream cache. Close the sidecar before verifying its source.
     * Per ROUND1.md Section 2, a source fingerprint already verified in the same open session
     * may be reused across layers and revisits after re-checking file size + payload checksum. */
    if (fit && fit->size) {
        if (stamp.size != fit->size || stamp.hash != fit->hash ||
            rn_fs_size(source) != fit->size) return false;
        stamp.src_w = fit->src_w;
        stamp.src_h = fit->src_h;
        if (!zoom && (!stamp.src_w || !stamp.src_h)) {
            int pw = 0, ph = 0;
            if (rn_probe_image_dims(source, &pw, &ph) && pw > 0 && ph > 0) {
                stamp.src_w = (uint16_t)(pw <= 65535 ? pw : 65535);
                stamp.src_h = (uint16_t)(ph <= 65535 ? ph : 65535);
            }
        }
    } else if (!rn_page_matches_original_dims_ex(source, stamp.size, stamp.hash,
                                                 &stamp.src_w, &stamp.src_h, yfn)) {
        return false;
    }
    if (!rn_file_open(&f, cache)) return false;
    ok = rn_file_seek(&f, sizeof(hdr)) && f.size == bytes;
    uint16_t shades[16];
    for (int i = 0; i < 16; i++) shades[i] = rn_rgb565(i * 17, i * 17, i * 17);
    uint32_t sum = 2166136261u;
    while (ok && left) {
        if (yfn && yfn()) { ok = false; break; }
        uint32_t n = left > sizeof(rn_page_io) ? sizeof(rn_page_io) : left;
        if (rn_file_read(&f, rn_page_io, n) != n) { ok = false; break; }
        sum = rn_page_hash_update(sum, rn_page_io, n);
        if (gray) {
            for (uint32_t i = 0; i < n; i++) {
                *out++ = shades[rn_page_io[i] >> 4];
                *out++ = shades[rn_page_io[i] & 15];
            }
        } else {
            for (uint32_t i = 0; i < n; i += 2)
                *out++ = (uint16_t)(rn_page_io[i] | ((uint16_t)rn_page_io[i + 1] << 8));
        }
        left -= n;
    }
    rn_file_close(&f);
    if (!ok || sum != rn_page_u32(hdr + 24)) return false;
    if (verified) *verified = stamp;
    return true;
}

static inline bool rn_read_prepared_page(const char *source, uint16_t *out, int w, int h,
                                         const rn_page_stamp_t *fit, rn_page_stamp_t *verified)
{
    return rn_read_prepared_page_ex(source, out, w, h, fit, verified, NULL);
}

/* Direct zero-unpack read of RNC1 G4 zoom sidecar into packed 4-bit gray RAM:
 *  - layer == 1: .rn1/<name>.zoom  (hdr[5]==1, hdr[4]==1, 720x1080, 388,800 B payload)
 *  - layer == 2: .rn1/<name>.zoom4 (hdr[5]==2, hdr[4]==1, 960x1440, 691,200 B payload)
 * Reuses verified session `fit` stamp if provided; otherwise verifies full source FNV-32. */
static bool rn_read_prepared_zoom_g4(const char *source, uint8_t layer, uint8_t *out_g4,
                                     const rn_page_stamp_t *fit, rn_page_stamp_t *verified)
{
    if (!out_g4 || (layer != 1u && layer != 2u)) return false;
    const int w = (layer == 2u) ? 960 : 720;
    const int h = (layer == 2u) ? 1440 : 1080;
    const char *ext = (layer == 2u) ? ".zoom4" : ".zoom";
    char cache[RN_PATH_CAP];
    if (!rn_prepared_path(cache, source, ext)) return false;

    uint8_t hdr[32];
    rn_file_t f;
    if (!rn_file_open(&f, cache)) return false;
    uint32_t bytes = f.size;
    bool ok = rn_file_read(&f, hdr, sizeof(hdr)) == sizeof(hdr);
    rn_file_close(&f);
    if (!ok || memcmp(hdr, "RNC1", 4) || hdr[4] != 1u || hdr[5] != layer || hdr[6] || hdr[7] ||
        rn_page_u32(hdr + 8) != ((uint32_t)w | ((uint32_t)h << 16)) ||
        rn_fnv32(hdr, 28) != rn_page_u32(hdr + 28)) return false;
    uint32_t pay_len = (uint32_t)(w * h / 2);
    if (rn_page_u32(hdr + 20) != pay_len || bytes != pay_len + sizeof(hdr)) return false;

    rn_page_stamp_t stamp = { rn_page_u32(hdr + 12), rn_page_u32(hdr + 16), 0u, 0u };
    if (fit && fit->size) {
        if (stamp.size != fit->size || stamp.hash != fit->hash ||
            rn_fs_size(source) != fit->size) return false;
        stamp.src_w = fit->src_w;
        stamp.src_h = fit->src_h;
    } else if (!rn_page_matches_original_dims(source, stamp.size, stamp.hash, &stamp.src_w, &stamp.src_h)) {
        return false;
    }

    if (!rn_file_open(&f, cache)) return false;
    ok = rn_file_seek(&f, sizeof(hdr)) && f.size == bytes &&
         rn_file_read(&f, out_g4, pay_len) == pay_len;
    rn_file_close(&f);
    if (!ok || rn_page_hash_update(2166136261u, out_g4, pay_len) != rn_page_u32(hdr + 24))
        return false;
    if (verified) *verified = stamp;
    return true;
}

static rn_page_source_t rn_comic_read_page(const char *path, uint16_t *out, int w, int h,
                                           bool rotate_cw, uint16_t bg565,
                                           const rn_page_stamp_t *fit, rn_page_stamp_t *verified)
{
    if (verified) *verified = (rn_page_stamp_t){0};
    if (!rotate_cw && rn_read_prepared_page(path, out, w, h, fit, verified)) return RN_PAGE_CACHE;
    int sw = 0, sh = 0;
    if (!rn_decode_image_rgb565(path, out, w, h, false, rotate_cw, bg565, &sw, &sh))
        return RN_PAGE_ERROR;
    if (verified && sw > 0 && sh > 0) {
        verified->src_w = (uint16_t)(sw <= 65535 ? sw : 65535);
        verified->src_h = (uint16_t)(sh <= 65535 ? sh : 65535);
    }
    return RN_PAGE_RAW;
}
#endif
