/*
 * rn_auto_cache.h — Transparent on-device fit (.rnf, 256 slots) & 3x/4x zoom
 * (.rnz, 64 slots) cache in /Data/ReaderNext/cache/ for direct-drag raw
 * JPEG/PNG manga (no PC needed!).
 *
 * Design:
 *  - Strictly separate from ROUND1.md's .rn1/ RNC1 contract (used ONLY when no
 *    .rn1/ prepared file exists; never modifies anything under /Books/).
 *  - Collision-free intra-chapter rings:
 *      * Fit   (00.rnf .. ff.rnf, 256 slots): 51 KB 4-bit gray or 207 KB RGB565
 *        for 240x432 pages (~13 MB cap).
 *      * Zoom  (z00.rnz .. z3f.rnz, 64 slots):
 *          - kind=1 (720x1080 3x): 388 KB 4-bit gray or 1.48 MB RGB565 (written
 *            zero-copy via rn_fs_write_parts — ZERO 1.5 MB copy buffer!)
 *          - kind=2 (960x1440 4x HD): 691 KB packed 4-bit gray for dense >=1500 px
 *            B&W manga/booklets (packed in-place + zero-copy write + direct 691 KB
 *            RAM load with ZERO unpack!).
 *    Header byte hdr[7] = RN_CACHE_ZOOM_VER (2) for .rnz so Round 8 ink-sharpened
 *    / 4x caches cleanly supersede older Round 7 .rnz files automatically.
 */
#ifndef RN_AUTO_CACHE_H
#define RN_AUTO_CACHE_H

#include "rn_comic_source.h"

#define RN_CACHE_DIR        "/Data/ReaderNext/cache"
#define RN_CACHE_MAGIC      0x31464E52u /* "RNF1" */
#define RN_CACHE_SLOTS      256u
#define RN_ZOOM_CACHE_SLOTS 128u
#define RN_CACHE_HDR_BYTES  36u
#define RN_CACHE_KIND_FIT   0u
#define RN_CACHE_KIND_ZOOM  1u /* 720x1080 (3x) */
#define RN_CACHE_KIND_ZOOM4 2u /* 960x1440 (4x HD packed 4-bit gray) */
#define RN_CACHE_ZOOM_VER   3u /* Round 9 bilinear-upscaled + 4x/3x packed-g4 zoom cache */
#define RN_CACHE_ZOOM_W     720
#define RN_CACHE_ZOOM_H     1080
#define RN_CACHE_ZOOM4_W    960
#define RN_CACHE_ZOOM4_H    1440

/* 1 KB LUT in .bss (zero stack!): maps each 4-bit gray byte -> 2 packed RGB565 pixels */
static uint32_t s_rn_nibble_pair[256];
static uint8_t  s_rn_nibble_pair_ok;

static void rn_cache_init_pair_lut(void)
{
    if (s_rn_nibble_pair_ok) return;
    uint16_t shades[16];
    for (int i = 0; i < 16; i++)
        shades[i] = rn_rgb565((uint8_t)(i * 17), (uint8_t)(i * 17), (uint8_t)(i * 17));
    for (int b = 0; b < 256; b++)
        s_rn_nibble_pair[b] = (uint32_t)shades[b >> 4] | ((uint32_t)shades[b & 15] << 16);
    s_rn_nibble_pair_ok = 1;
}

static RN_HOT_O2 uint32_t rn_cache_fnv_o2(uint32_t h, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static RN_HOT_O2 void rn_cache_unpack_gray4(uint16_t *dst, const uint8_t *src, uint32_t nbytes)
{
    const uint32_t *lut = s_rn_nibble_pair;
    if (((uintptr_t)dst & 3u) == 0u) {
        uint32_t *d32 = (uint32_t *)dst;
        for (uint32_t i = 0; i < nbytes; i++)
            d32[i] = lut[src[i]];
    } else {
        for (uint32_t i = 0; i < nbytes; i++) {
            uint32_t pair = lut[src[i]];
            *dst++ = (uint16_t)pair;
            *dst++ = (uint16_t)(pair >> 16);
        }
    }
}

static RN_HOT_O2 void rn_cache_pack_gray4(uint8_t *dst, const uint16_t *src, int npx)
{
    for (int i = 0; i < npx; i += 2) {
        uint32_t g0 = (((src[i]     >> 5) & 63u) * 15u + 32u) >> 6;
        uint32_t g1 = (((src[i + 1] >> 5) & 63u) * 15u + 32u) >> 6;
        dst[i >> 1] = (uint8_t)((g0 << 4) | g1);
    }
}

/* Pack 8-bit grayscale -> 4-bit grayscale IN-PLACE (safe because i>>1 <= i!). */
static RN_HOT_O2 void rn_cache_pack_gray8_inplace(uint8_t *buf, int npx)
{
    for (int i = 0; i < npx; i += 2) {
        uint32_t g0 = ((uint32_t)buf[i]     * 15u + 128u) >> 8;
        uint32_t g1 = ((uint32_t)buf[i + 1] * 15u + 128u) >> 8;
        if (g0 > 15u) g0 = 15u;
        if (g1 > 15u) g1 = 15u;
        buf[i >> 1] = (uint8_t)((g0 << 4) | g1);
    }
}

/* Exact zero-division 3x3 box downsample from 720x1080 zoom -> 240x360 artwork
 * centered inside 240x432 fit (36 px pure-black letterbox top & bottom). */
static RN_HOT_O2 void rn_fit_from_zoom_3x3(const uint16_t *zoom, uint16_t *fit)
{
    const int top_pad = (RN_SCREEN_H - 360) / 2; /* 36 */
    memset(fit, 0, (size_t)(top_pad * RN_SCREEN_W * 2));
    memset(fit + (top_pad + 360) * RN_SCREEN_W, 0, (size_t)((RN_SCREEN_H - top_pad - 360) * RN_SCREEN_W * 2));

    for (int dy = 0; dy < 360; dy++) {
        const uint16_t *r0 = zoom + (dy * 3 + 0) * RN_CACHE_ZOOM_W;
        const uint16_t *r1 = r0 + RN_CACHE_ZOOM_W;
        const uint16_t *r2 = r1 + RN_CACHE_ZOOM_W;
        uint16_t *out = fit + (top_pad + dy) * RN_SCREEN_W;
        for (int dx = 0; dx < RN_SCREEN_W; dx++) {
            uint32_t c0 = r0[0], c1 = r0[1], c2 = r0[2];
            uint32_t c3 = r1[0], c4 = r1[1], c5 = r1[2];
            uint32_t c6 = r2[0], c7 = r2[1], c8 = r2[2];
            r0 += 3; r1 += 3; r2 += 3;
            uint32_t rs = ((c0 >> 11) & 31u) + ((c1 >> 11) & 31u) + ((c2 >> 11) & 31u)
                        + ((c3 >> 11) & 31u) + ((c4 >> 11) & 31u) + ((c5 >> 11) & 31u)
                        + ((c6 >> 11) & 31u) + ((c7 >> 11) & 31u) + ((c8 >> 11) & 31u);
            uint32_t gs = ((c0 >>  5) & 63u) + ((c1 >>  5) & 63u) + ((c2 >>  5) & 63u)
                        + ((c3 >>  5) & 63u) + ((c4 >>  5) & 63u) + ((c5 >>  5) & 63u)
                        + ((c6 >>  5) & 63u) + ((c7 >>  5) & 63u) + ((c8 >>  5) & 63u);
            uint32_t bs = ( c0        & 31u) + ( c1        & 31u) + ( c2        & 31u)
                        + ( c3        & 31u) + ( c4        & 31u) + ( c5        & 31u)
                        + ( c6        & 31u) + ( c7        & 31u) + ( c8        & 31u);
            uint32_t r = (rs * 7282u + 32768u) >> 16;
            uint32_t g = (gs * 7282u + 32768u) >> 16;
            uint32_t b = (bs * 7282u + 32768u) >> 16;
            out[dx] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

/* Exact pure-shift 4x4 box downsample from 960x1440 gray8 -> 240x360 artwork
 * centered inside 240x432 fit (~1.5M insns, ZERO divisions, ZERO multiplications!). */
static RN_HOT_O2 void rn_fit_from_gray8_4x4(const uint8_t *gray8, uint16_t *fit)
{
    rn_img_init_luts();
    const int top_pad = (RN_SCREEN_H - 360) / 2; /* 36 */
    memset(fit, 0, (size_t)(top_pad * RN_SCREEN_W * 2));
    memset(fit + (top_pad + 360) * RN_SCREEN_W, 0, (size_t)((RN_SCREEN_H - top_pad - 360) * RN_SCREEN_W * 2));

    for (int dy = 0; dy < 360; dy++) {
        const uint8_t *r0 = gray8 + (dy * 4 + 0) * RN_CACHE_ZOOM4_W;
        const uint8_t *r1 = r0 + RN_CACHE_ZOOM4_W;
        const uint8_t *r2 = r1 + RN_CACHE_ZOOM4_W;
        const uint8_t *r3 = r2 + RN_CACHE_ZOOM4_W;
        uint16_t *out = fit + (top_pad + dy) * RN_SCREEN_W;
        for (int dx = 0; dx < RN_SCREEN_W; dx++) {
            uint32_t sum = (uint32_t)r0[0] + r0[1] + r0[2] + r0[3]
                         + (uint32_t)r1[0] + r1[1] + r1[2] + r1[3]
                         + (uint32_t)r2[0] + r2[1] + r2[2] + r2[3]
                         + (uint32_t)r3[0] + r3[1] + r3[2] + r3[3];
            r0 += 4; r1 += 4; r2 += 4; r3 += 4;
            out[dx] = s_rn_gray565[(sum + 8u) >> 4];
        }
    }
}

static unsigned rn_cache_slot_for_n(const char *source, int page_idx, unsigned slots)
{
    if (page_idx >= 0 && source && source[0]) {
        const char *slash = NULL;
        for (const char *p = source; *p; p++) if (*p == '/') slash = p;
        if (slash && slash > source) {
            uint64_t h = 14695981039346656037ULL;
            for (const char *p = source; p < slash; p++) {
                h ^= (uint8_t)*p;
                h *= 1099511628211ULL;
            }
            return (unsigned)(((uint32_t)h + (uint32_t)page_idx) & (slots - 1u));
        }
    }
    return (unsigned)(rn_fnv64_str(source) & (slots - 1u));
}

static void rn_cache_slot_path_ex(char out[RN_PATH_CAP], const char *source, int page_idx, bool is_zoom)
{
    static const char k_hex[17] = "0123456789abcdef";
    unsigned slots = is_zoom ? RN_ZOOM_CACHE_SLOTS : RN_CACHE_SLOTS;
    unsigned slot = rn_cache_slot_for_n(source, page_idx, slots);
    strcpy(out, is_zoom ? (RN_CACHE_DIR "/z") : (RN_CACHE_DIR "/"));
    size_t n = strlen(out);
    out[n + 0] = k_hex[(slot >> 4) & 15u];
    out[n + 1] = k_hex[slot & 15u];
    strcpy(out + n + 2, is_zoom ? ".rnz" : ".rnf");
}

static inline void rn_cache_slot_path(char out[RN_PATH_CAP], const char *source, int page_idx)
{
    rn_cache_slot_path_ex(out, source, page_idx, false);
}

static bool rn_cache_source_head_hash(const char *source, uint32_t *out_size, uint32_t *out_hash)
{
    rn_file_t f;
    if (!rn_file_open(&f, source)) return false;
    uint32_t sz = f.size;
    uint32_t want = sz < 4096u ? sz : 4096u;
    uint32_t got = want ? rn_file_read(&f, rn_page_io, want) : 0;
    rn_file_close(&f);
    if (got != want || sz == 0) return false;
    *out_size = sz;
    *out_hash = rn_cache_fnv_o2(2166136261u, rn_page_io, got);
    return true;
}

static inline void rn_cache_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static inline void rn_cache_put64(uint8_t *p, uint64_t v)
{
    rn_cache_put32(p, (uint32_t)v);
    rn_cache_put32(p + 4, (uint32_t)(v >> 32));
}

static inline uint64_t rn_cache_u64(const uint8_t *p)
{
    return (uint64_t)rn_page_u32(p) | ((uint64_t)rn_page_u32(p + 4) << 32);
}

/* Probe .rnz zoom cache header: returns 0 (miss), 1 (720x1080 3x), or 2 (960x1440 4x g4).
 * Optionally outputs fmt (1 = 4-bit packed gray, 2 = RGB565 color). */
static uint8_t rn_auto_cache_zoom_probe_ex(const char *source, int page_idx, bool landscape, uint8_t *out_fmt)
{
    if (out_fmt) *out_fmt = 0;
    if (!source || !source[0]) return 0;
    uint64_t key = rn_fnv64_str(source);
    char cpath[RN_PATH_CAP];
    rn_cache_slot_path_ex(cpath, source, page_idx, true);

    uint8_t hdr[RN_CACHE_HDR_BYTES];
    rn_file_t f;
    if (!rn_file_open(&f, cpath)) return 0;
    uint32_t total_sz = f.size;
    bool ok = rn_file_read(&f, hdr, sizeof(hdr)) == sizeof(hdr);
    rn_file_close(&f);
    if (!ok || rn_page_u32(hdr) != RN_CACHE_MAGIC) return 0;
    if (rn_fnv32(hdr, RN_CACHE_HDR_BYTES - 4u) != rn_page_u32(hdr + RN_CACHE_HDR_BYTES - 4u)) return 0;
    if (rn_cache_u64(hdr + 8) != key) return 0;

    uint8_t fmt = hdr[4], land = hdr[5], kind = hdr[6], ver = hdr[7];
    if (land != (landscape ? 1u : 0u) || ver != RN_CACHE_ZOOM_VER) return 0;
    uint32_t payload_len = 0;
    if (kind == RN_CACHE_KIND_ZOOM) {
        if (fmt != 1u && fmt != 2u) return 0;
        uint32_t npx = (uint32_t)(RN_CACHE_ZOOM_W * RN_CACHE_ZOOM_H);
        payload_len = (fmt == 1u) ? (npx / 2u) : (npx * 2u);
    } else if (kind == RN_CACHE_KIND_ZOOM4) {
        if (fmt != 1u) return 0;
        payload_len = (uint32_t)(RN_CACHE_ZOOM4_W * RN_CACHE_ZOOM4_H / 2);
    } else {
        return 0;
    }
    if (total_sz != RN_CACHE_HDR_BYTES + payload_len || rn_fs_size(source) != rn_page_u32(hdr + 16))
        return 0;
    if (out_fmt) *out_fmt = fmt;
    return kind;
}

static inline uint8_t rn_auto_cache_zoom_probe(const char *source, int page_idx, bool landscape)
{
    return rn_auto_cache_zoom_probe_ex(source, page_idx, landscape, NULL);
}

static bool rn_auto_cache_has(const char *source, int page_idx, bool landscape)
{
    if (!source || !source[0]) return false;
    uint64_t key = rn_fnv64_str(source);
    char cpath[RN_PATH_CAP];
    rn_cache_slot_path_ex(cpath, source, page_idx, false);

    uint8_t hdr[RN_CACHE_HDR_BYTES];
    rn_file_t f;
    if (!rn_file_open(&f, cpath)) return false;
    uint32_t total_sz = f.size;
    bool ok = rn_file_read(&f, hdr, sizeof(hdr)) == sizeof(hdr);
    rn_file_close(&f);
    if (!ok || rn_page_u32(hdr) != RN_CACHE_MAGIC) return false;
    if (rn_fnv32(hdr, RN_CACHE_HDR_BYTES - 4u) != rn_page_u32(hdr + RN_CACHE_HDR_BYTES - 4u)) return false;
    if (rn_cache_u64(hdr + 8) != key) return false;

    uint8_t fmt = hdr[4], land = hdr[5], kind = hdr[6];
    if ((fmt != 1u && fmt != 2u) || land != (landscape ? 1u : 0u) || kind != RN_CACHE_KIND_FIT) return false;
    uint32_t npx = (uint32_t)(RN_SCREEN_W * RN_SCREEN_H);
    uint32_t payload_len = (fmt == 1u) ? (npx / 2u) : (npx * 2u);
    return total_sz == RN_CACHE_HDR_BYTES + payload_len && rn_fs_size(source) == rn_page_u32(hdr + 16);
}

static bool rn_auto_cache_zoom_has(const char *source, int page_idx, bool landscape)
{
    return rn_auto_cache_zoom_probe(source, page_idx, landscape) != 0;
}

static bool rn_auto_cache_read_ex(const char *source, int page_idx, bool landscape, bool is_zoom, uint16_t *out)
{
    if (!source || !source[0] || !out) return false;
    uint64_t key = rn_fnv64_str(source);
    char cpath[RN_PATH_CAP];
    rn_cache_slot_path_ex(cpath, source, page_idx, is_zoom);

    uint8_t hdr[RN_CACHE_HDR_BYTES];
    rn_file_t f;
    if (!rn_file_open(&f, cpath)) return false;
    uint32_t total_sz = f.size;
    bool ok = rn_file_read(&f, hdr, sizeof(hdr)) == sizeof(hdr);
    rn_file_close(&f);
    if (!ok || rn_page_u32(hdr) != RN_CACHE_MAGIC) return false;
    if (rn_fnv32(hdr, RN_CACHE_HDR_BYTES - 4u) != rn_page_u32(hdr + RN_CACHE_HDR_BYTES - 4u)) return false;
    if (rn_cache_u64(hdr + 8) != key) return false;

    uint8_t fmt  = hdr[4];
    uint8_t land = hdr[5];
    uint8_t kind = hdr[6];
    uint8_t ver  = hdr[7];
    uint8_t want_kind = is_zoom ? RN_CACHE_KIND_ZOOM : RN_CACHE_KIND_FIT;
    if ((fmt != 1u && fmt != 2u) || land != (landscape ? 1u : 0u) || kind != want_kind) return false;
    if (is_zoom && ver != RN_CACHE_ZOOM_VER) return false;
    uint32_t npx = is_zoom ? (uint32_t)(RN_CACHE_ZOOM_W * RN_CACHE_ZOOM_H)
                           : (uint32_t)(RN_SCREEN_W * RN_SCREEN_H);
    uint32_t payload_len = (fmt == 1u) ? (npx / 2u) : (npx * 2u);
    if (total_sz != RN_CACHE_HDR_BYTES + payload_len) return false;

    uint32_t src_sz = 0, src_head = 0;
    if (!rn_cache_source_head_hash(source, &src_sz, &src_head)) return false;
    if (src_sz != rn_page_u32(hdr + 16) || src_head != rn_page_u32(hdr + 20)) return false;

    if (!rn_file_open(&f, cpath)) return false;
    ok = rn_file_seek(&f, RN_CACHE_HDR_BYTES) && f.size == total_sz;
    if (fmt == 1u) rn_cache_init_pair_lut();

    uint32_t left = payload_len;
    uint32_t sum = 2166136261u;
    uint16_t *dst = out;
    while (ok && left) {
        uint32_t n = left > sizeof(rn_page_io) ? sizeof(rn_page_io) : left;
        if (rn_file_read(&f, rn_page_io, n) != n) { ok = false; break; }
        sum = rn_cache_fnv_o2(sum, rn_page_io, n);
        if (fmt == 1u) {
            rn_cache_unpack_gray4(dst, rn_page_io, n);
            dst += n * 2u;
        } else {
            memcpy(dst, rn_page_io, n);
            dst += n / 2u;
        }
        left -= n;
    }
    rn_file_close(&f);
    if (!ok || sum != rn_page_u32(hdr + 24)) {
        rn_fs_remove(cpath);
        return false;
    }
    return true;
}

/* Direct read of packed 4-bit gray .rnz (kind=1: 388 KB 3x OR kind=2: 691 KB 4x)
 * with ZERO unpack! Cuts B&W zoom RAM by 4x (388 KB vs 1.48 MB) and speeds pan 3x! */
static bool rn_auto_cache_zoom_read_g4_kind(const char *source, int page_idx, bool landscape,
                                            uint8_t want_kind, uint8_t *out_g4)
{
    if (!source || !source[0] || !out_g4) return false;
    uint64_t key = rn_fnv64_str(source);
    char cpath[RN_PATH_CAP];
    rn_cache_slot_path_ex(cpath, source, page_idx, true);

    uint8_t hdr[RN_CACHE_HDR_BYTES];
    rn_file_t f;
    if (!rn_file_open(&f, cpath)) return false;
    uint32_t total_sz = f.size;
    bool ok = rn_file_read(&f, hdr, sizeof(hdr)) == sizeof(hdr);
    rn_file_close(&f);
    if (!ok || rn_page_u32(hdr) != RN_CACHE_MAGIC) return false;
    if (rn_fnv32(hdr, RN_CACHE_HDR_BYTES - 4u) != rn_page_u32(hdr + RN_CACHE_HDR_BYTES - 4u)) return false;
    if (rn_cache_u64(hdr + 8) != key) return false;

    const uint32_t payload_len = (want_kind == RN_CACHE_KIND_ZOOM4)
        ? (uint32_t)(RN_CACHE_ZOOM4_W * RN_CACHE_ZOOM4_H / 2)
        : (uint32_t)(RN_CACHE_ZOOM_W * RN_CACHE_ZOOM_H / 2);
    if (hdr[4] != 1u || hdr[5] != (landscape ? 1u : 0u) ||
        hdr[6] != want_kind || hdr[7] != RN_CACHE_ZOOM_VER ||
        total_sz != RN_CACHE_HDR_BYTES + payload_len) return false;

    uint32_t src_sz = 0, src_head = 0;
    if (!rn_cache_source_head_hash(source, &src_sz, &src_head)) return false;
    if (src_sz != rn_page_u32(hdr + 16) || src_head != rn_page_u32(hdr + 20)) return false;

    if (!rn_file_open(&f, cpath)) return false;
    ok = rn_file_seek(&f, RN_CACHE_HDR_BYTES) && f.size == total_sz &&
         rn_file_read(&f, out_g4, payload_len) == payload_len;
    rn_file_close(&f);
    if (!ok || rn_cache_fnv_o2(2166136261u, out_g4, payload_len) != rn_page_u32(hdr + 24)) {
        rn_fs_remove(cpath);
        return false;
    }
    return true;
}

static inline bool rn_auto_cache_zoom3_read_g4(const char *source, int page_idx, bool landscape, uint8_t *out_g4)
{
    return rn_auto_cache_zoom_read_g4_kind(source, page_idx, landscape, RN_CACHE_KIND_ZOOM, out_g4);
}

static inline bool rn_auto_cache_zoom4_read(const char *source, int page_idx, bool landscape, uint8_t *out_g4)
{
    return rn_auto_cache_zoom_read_g4_kind(source, page_idx, landscape, RN_CACHE_KIND_ZOOM4, out_g4);
}

static bool rn_auto_cache_write_ex(const char *source, int page_idx, bool landscape, bool is_zoom,
                                   uint16_t *pixels, bool inplace)
{
    if (!source || !source[0] || !pixels) return false;
    uint32_t src_sz = 0, src_head = 0;
    if (!rn_cache_source_head_hash(source, &src_sz, &src_head)) return false;

    const int npx = is_zoom ? (RN_CACHE_ZOOM_W * RN_CACHE_ZOOM_H) : (RN_SCREEN_W * RN_SCREEN_H);
    const int step = is_zoom ? 8 : 4;
    const int max_color_hits = is_zoom ? 480 : 128; /* ~0.5% tolerance for scanlation watermarks */
    int color_hits = 0;
    for (int i = 0; i < npx; i += step) {
        uint16_t c = pixels[i];
        int r = (c >> 11) & 31;
        int g = ((c >> 5) & 63) >> 1;
        int b = c & 31;
        int dr = r - g; if (dr < 0) dr = -dr;
        int db = b - g; if (db < 0) db = -db;
        if (dr > 1 || db > 1) {
            if (++color_hits > max_color_hits) break;
        }
    }
    bool is_gray = (color_hits <= max_color_hits);

    uint8_t fmt = is_gray ? 1u : 2u;
    uint32_t payload_len = is_gray ? (uint32_t)(npx / 2) : (uint32_t)(npx * 2);
    uint64_t key = rn_fnv64_str(source);
    uint8_t hdr[RN_CACHE_HDR_BYTES];
    memset(hdr, 0, sizeof(hdr));
    rn_cache_put32(hdr + 0, RN_CACHE_MAGIC);
    hdr[4] = fmt;
    hdr[5] = landscape ? 1u : 0u;
    hdr[6] = is_zoom ? RN_CACHE_KIND_ZOOM : RN_CACHE_KIND_FIT;
    hdr[7] = is_zoom ? RN_CACHE_ZOOM_VER : 0u;
    rn_cache_put64(hdr + 8, key);
    rn_cache_put32(hdr + 16, src_sz);
    rn_cache_put32(hdr + 20, src_head);

    if (!rn_fs_is_dir(RN_CACHE_DIR)) rn_fs_mkdir(RN_CACHE_DIR);
    char cpath[RN_PATH_CAP];
    rn_cache_slot_path_ex(cpath, source, page_idx, is_zoom);

    if (!is_gray) {
        /* Zero-copy write: writes [36 B header, RGB565 pixels] with ZERO heap allocation! */
        uint32_t pay_hash = rn_cache_fnv_o2(2166136261u, (const uint8_t *)pixels, payload_len);
        rn_cache_put32(hdr + 24, pay_hash);
        rn_cache_put32(hdr + 32, rn_fnv32(hdr, RN_CACHE_HDR_BYTES - 4u));
        const void *ptrs[2] = { hdr, pixels };
        const uint32_t lens[2] = { RN_CACHE_HDR_BYTES, payload_len };
        return rn_fs_write_parts(cpath, ptrs, lens, 2);
    }

    if (inplace) {
        /* Safe in-place pack: byte offset (i >> 1) is always strictly <= 2*i! ZERO heap alloc! */
        uint8_t *pay = (uint8_t *)pixels;
        rn_cache_pack_gray4(pay, pixels, npx);
        uint32_t pay_hash = rn_cache_fnv_o2(2166136261u, pay, payload_len);
        rn_cache_put32(hdr + 24, pay_hash);
        rn_cache_put32(hdr + 32, rn_fnv32(hdr, RN_CACHE_HDR_BYTES - 4u));
        const void *ptrs[2] = { hdr, pay };
        const uint32_t lens[2] = { RN_CACHE_HDR_BYTES, payload_len };
        return rn_fs_write_parts(cpath, ptrs, lens, 2);
    }

    uint8_t *pay = (uint8_t *)rn_alloc(payload_len);
    if (!pay) return false;
    rn_cache_pack_gray4(pay, pixels, npx);
    uint32_t pay_hash = rn_cache_fnv_o2(2166136261u, pay, payload_len);
    rn_cache_put32(hdr + 24, pay_hash);
    rn_cache_put32(hdr + 32, rn_fnv32(hdr, RN_CACHE_HDR_BYTES - 4u));
    const void *ptrs[2] = { hdr, pay };
    const uint32_t lens[2] = { RN_CACHE_HDR_BYTES, payload_len };
    bool ok = rn_fs_write_parts(cpath, ptrs, lens, 2);
    rn_free(pay);
    return ok;
}

/* Write an already-packed 691 KB 960x1440 4-bit gray buffer zero-copy to .rnz! */
static bool rn_auto_cache_zoom4_write_g4(const char *source, int page_idx, bool landscape, const uint8_t *g4)
{
    if (!source || !source[0] || !g4) return false;
    uint32_t src_sz = 0, src_head = 0;
    if (!rn_cache_source_head_hash(source, &src_sz, &src_head)) return false;

    const uint32_t payload_len = (uint32_t)(RN_CACHE_ZOOM4_W * RN_CACHE_ZOOM4_H / 2);
    uint8_t hdr[RN_CACHE_HDR_BYTES];
    memset(hdr, 0, sizeof(hdr));
    rn_cache_put32(hdr + 0, RN_CACHE_MAGIC);
    hdr[4] = 1u;
    hdr[5] = landscape ? 1u : 0u;
    hdr[6] = RN_CACHE_KIND_ZOOM4;
    hdr[7] = RN_CACHE_ZOOM_VER;
    rn_cache_put64(hdr + 8, rn_fnv64_str(source));
    rn_cache_put32(hdr + 16, src_sz);
    rn_cache_put32(hdr + 20, src_head);
    rn_cache_put32(hdr + 24, rn_cache_fnv_o2(2166136261u, g4, payload_len));
    rn_cache_put32(hdr + 32, rn_fnv32(hdr, RN_CACHE_HDR_BYTES - 4u));

    if (!rn_fs_is_dir(RN_CACHE_DIR)) rn_fs_mkdir(RN_CACHE_DIR);
    char cpath[RN_PATH_CAP];
    rn_cache_slot_path_ex(cpath, source, page_idx, true);
    const void *ptrs[2] = { hdr, g4 };
    const uint32_t lens[2] = { RN_CACHE_HDR_BYTES, payload_len };
    return rn_fs_write_parts(cpath, ptrs, lens, 2);
}

/* Pack 960x1440 gray8 buffer IN-PLACE into 691 KB 4-bit gray and write zero-copy .rnz! */
static bool rn_auto_cache_zoom4_write_inplace(const char *source, int page_idx, bool landscape, uint8_t *gray8)
{
    if (!gray8) return false;
    rn_cache_pack_gray8_inplace(gray8, RN_CACHE_ZOOM4_W * RN_CACHE_ZOOM4_H);
    return rn_auto_cache_zoom4_write_g4(source, page_idx, landscape, gray8);
}

static bool rn_auto_cache_read(const char *source, int page_idx, bool landscape, uint16_t *out)
{
    return rn_auto_cache_read_ex(source, page_idx, landscape, false, out);
}

static bool rn_auto_cache_write(const char *source, int page_idx, bool landscape, const uint16_t *pixels)
{
    return rn_auto_cache_write_ex(source, page_idx, landscape, false, (uint16_t *)pixels, false);
}

static bool rn_auto_cache_zoom_read(const char *source, int page_idx, bool landscape, uint16_t *out)
{
    return rn_auto_cache_read_ex(source, page_idx, landscape, true, out);
}

static bool rn_auto_cache_zoom_write(const char *source, int page_idx, bool landscape, const uint16_t *pixels)
{
    return rn_auto_cache_write_ex(source, page_idx, landscape, true, (uint16_t *)pixels, false);
}

static bool rn_auto_cache_zoom_write_inplace(const char *source, int page_idx, bool landscape, uint16_t *pixels)
{
    return rn_auto_cache_write_ex(source, page_idx, landscape, true, pixels, true);
}

/* Inspect /Data/ReaderNext/cache/ usage (.rnf + .rnz) for Settings cache manager. */
static void rn_auto_cache_stats(int *out_files, uint32_t *out_bytes)
{
    int fit_cnt = 0, zoom_cnt = 0;
    uint32_t total = 0;
    rn_dir_t d;
    if (rn_dir_open(&d, RN_CACHE_DIR)) {
        char name[64];
        bool is_dir = false;
        char full[RN_PATH_CAP];
        while (rn_dir_next(&d, name, sizeof(name), &is_dir)) {
            if (is_dir || name[0] == '.') continue;
            bool is_f = rn_has_ext(name, ".rnf");
            bool is_z = rn_has_ext(name, ".rnz");
            if (!is_f && !is_z) continue;
            rn_path_join(full, sizeof(full), RN_CACHE_DIR, name);
            uint32_t sz = rn_fs_size(full);
            if (sz > 0) {
                if (is_f) fit_cnt++;
                else      zoom_cnt++;
                total += sz;
            }
        }
        rn_dir_close(&d);
    }
    if (out_files) *out_files = fit_cnt > 0 ? fit_cnt : zoom_cnt;
    if (out_bytes) *out_bytes = total;
}

/* Safely clear ONLY .rnf / .rnz cache files inside RN_CACHE_DIR (never touches /Books or progress!). */
static int rn_auto_cache_clear(void)
{
    int removed = 0;
    char names[16][16];
    for (int pass = 0; pass < 24; pass++) {
        int batch = 0;
        rn_dir_t d;
        if (!rn_dir_open(&d, RN_CACHE_DIR)) break;
        char name[64];
        bool is_dir = false;
        while (batch < 16 && rn_dir_next(&d, name, sizeof(name), &is_dir)) {
            if (is_dir || name[0] == '.') continue;
            if (!rn_has_ext(name, ".rnf") && !rn_has_ext(name, ".rnz")) continue;
            rn_copy_str(names[batch], sizeof(names[batch]), name);
            batch++;
        }
        rn_dir_close(&d);
        if (batch == 0) break;
        char full[RN_PATH_CAP];
        for (int i = 0; i < batch; i++) {
            rn_path_join(full, sizeof(full), RN_CACHE_DIR, names[i]);
            if (rn_fs_remove(full)) removed++;
        }
        if (batch < 16) break;
    }
    return removed;
}

#endif /* RN_AUTO_CACHE_H */
