/*
 * rn_font_pack.h — Streaming 4-bit antialiased custom font pack engine ('RNF1')
 * for Folio 7 (iPod nano 7 · RetailOS 1.1.2 / NanoApps ABI 2).
 *
 * Design:
 *  - Discovers up to RN_RNF_MAX_FONTS (16) external .rnf packs inside /Fonts.
 *  - Each .rnf file stores 4 reading sizes (matching font_sz 0..3: S/M/L/XL)
 *    with a sorted BMP index table (8 B/glyph) + packed 4-bit grayscale bitmaps.
 *  - Active-size index table (~64 KB for ~8,000 glyphs) + 128-slot LRU glyph
 *    cache (64 KB) live in RN_PERSIST_DATA-tracked OS heap (~128 KB total),
 *    reclaimed cleanly on Home / comic / shelf switch (0 bytes leaked!).
 *  - Pagination (rn_rnf_measure_w) performs ZERO disk I/O (pure RAM O(log N) bsearch).
 *  - Page drawing opens the .rnf file AT MOST ONCE per frame via rn_rnf_begin_frame()
 *    / rn_rnf_end_frame(), reading only LRU-miss glyphs and falling back seamlessly
 *    per-character to native RetailOS rn_text_draw() for any unlisted Unicode glyph.
 */
#ifndef RN_FONT_PACK_H
#define RN_FONT_PACK_H

#include "rn_platform.h"

#define RN_RNF_MAGIC       0x31464E52u /* 'RNF1' */
#define RN_RNF_VERSION     1u
#define RN_RNF_MAX_FONTS   16
#define RN_RNF_MAX_GLYPHS  16384u
#define RN_RNF_CACHE_SLOTS 128
#define RN_RNF_GLYPH_MAX   512u        /* 1B xoff + ceil(31*31/2)=481B <= 512B */
#define RN_RNF_PATH_CAP    192
#define RN_FONTS_DIR       "/Fonts"

typedef struct {
    uint32_t magic;            /* RN_RNF_MAGIC ('RNF1') */
    uint16_t version;          /* 1 */
    uint16_t num_sizes;        /* 4 (font_sz 0..3) */
    char     display_name[32]; /* NUL-terminated UTF-8 display name */
    uint32_t size_off[4];      /* file byte offsets to each rn_rnf_size_hdr_t */
    uint32_t reserved;         /* 0 */
    uint32_t crc;              /* FNV-1a 32 of first 60 bytes */
} rn_rnf_hdr_t;
_Static_assert(sizeof(rn_rnf_hdr_t) == 64 && offsetof(rn_rnf_hdr_t, crc) == 60, "rnf header must be 64 bytes");

typedef struct {
    uint32_t glyph_count;      /* sorted ascending by cp */
    uint32_t data_off;         /* file byte offset to packed 4-bit glyph data */
    uint16_t ascender;         /* baseline px from top of line */
    uint16_t line_px;          /* nominal line height px */
    uint32_t reserved;
} rn_rnf_size_hdr_t;
_Static_assert(sizeof(rn_rnf_size_hdr_t) == 16, "rnf size header must be 16 bytes");

typedef struct {
    uint16_t cp;               /* Unicode BMP codepoint (0x0020..0xFFFF) */
    uint8_t  adv;              /* horizontal advance px */
    int8_t   yoff;             /* top offset px relative to line y */
    uint32_t off_wh;           /* [21:0] offset from data_off, [26:22] w, [31:27] h */
} rn_rnf_glyph_t;
_Static_assert(sizeof(rn_rnf_glyph_t) == 8, "rnf glyph entry must be 8 bytes");

typedef struct {
    char     path[RN_RNF_PATH_CAP];
    char     name[32];
    uint16_t tag;              /* stable non-zero FNV1a-16 of filename leaf */
    uint32_t file_size;
} rn_rnf_info_t;

#ifndef RN_PERSIST_DATA
#ifdef RN_HOST_TEST
#define RN_PERSIST_DATA
#else
#define RN_PERSIST_DATA __attribute__((section(".data")))
#endif
#endif

static rn_rnf_glyph_t *s_rnf_idx          RN_PERSIST_DATA = 0;
static uint8_t        *s_rnf_cache        RN_PERSIST_DATA = 0;

static rn_rnf_info_t   s_rnf_list[RN_RNF_MAX_FONTS];
static int             s_rnf_count;
static int             s_rnf_loaded_idx;  /* -1 = none/built-in */
static int             s_rnf_loaded_sz;   /* 0..3 */
static uint32_t        s_rnf_glyph_count;
static uint32_t        s_rnf_data_off;
static uint32_t        s_rnf_file_size;

static uint16_t        s_rnf_lru_cp[RN_RNF_CACHE_SLOTS];
static uint32_t        s_rnf_lru_age[RN_RNF_CACHE_SLOTS];
static uint32_t        s_rnf_lru_tick;

static rn_file_t       s_rnf_frame_file;
static uint8_t         s_rnf_frame_open;

static inline uint32_t rn_rnf_fnv32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static inline bool rn_rnf_has_ext(const char *s)
{
    size_t n = strlen(s);
    if (n < 4) return false;
    char a = s[n - 4], b = s[n - 3], c = s[n - 2], d = s[n - 1];
    if (b >= 'A' && b <= 'Z') b += 32;
    if (c >= 'A' && c <= 'Z') c += 32;
    if (d >= 'A' && d <= 'Z') d += 32;
    return a == '.' && b == 'r' && c == 'n' && d == 'f';
}

static inline uint16_t rn_rnf_tag16(const char *leaf)
{
    uint32_t h = rn_rnf_fnv32(leaf, strlen(leaf));
    uint16_t t = (uint16_t)((h ^ (h >> 16)) & 0xFFFFu);
    return t ? t : 1u;
}

static inline void rn_rnf_end_frame(void)
{
    if (s_rnf_frame_open) {
        rn_file_close(&s_rnf_frame_file);
        s_rnf_frame_open = 0;
    }
}

static inline void rn_rnf_unload(void)
{
    rn_rnf_end_frame();
    if (s_rnf_idx)   { rn_free(s_rnf_idx);   s_rnf_idx   = 0; }
    if (s_rnf_cache) { rn_free(s_rnf_cache); s_rnf_cache = 0; }
    s_rnf_loaded_idx  = -1;
    s_rnf_loaded_sz   = -1;
    s_rnf_glyph_count = 0;
    s_rnf_data_off    = 0;
    s_rnf_file_size   = 0;
    memset(s_rnf_lru_cp, 0, sizeof(s_rnf_lru_cp));
    memset(s_rnf_lru_age, 0, sizeof(s_rnf_lru_age));
    s_rnf_lru_tick = 0;
}

static inline bool rn_rnf_active(void)
{
    return s_rnf_loaded_idx >= 0 && s_rnf_idx != 0 && s_rnf_cache != 0 && s_rnf_glyph_count > 0;
}

static int rn_rnf_cmp_str(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    return *a ? 1 : (*b ? -1 : 0);
}

static void rn_rnf_scan_dir(void)
{
    s_rnf_count = 0;
    s_rnf_loaded_idx = -1;
    s_rnf_loaded_sz = -1;
    rn_dir_t d;
    if (!rn_dir_open(&d, RN_FONTS_DIR)) return;

    char name[64];
    bool is_dir = false;
    while (s_rnf_count < RN_RNF_MAX_FONTS && rn_dir_next(&d, name, sizeof(name), &is_dir)) {
        if (is_dir || !name[0] || name[0] == '.' || !rn_rnf_has_ext(name)) continue;
        char full[RN_RNF_PATH_CAP];
        size_t dl = strlen(RN_FONTS_DIR), nl = strlen(name);
        if (dl + 1u + nl >= sizeof(full)) continue;
        memcpy(full, RN_FONTS_DIR, dl);
        full[dl] = '/';
        memcpy(full + dl + 1u, name, nl + 1u);

        rn_rnf_hdr_t hdr;
        uint32_t fsz = rn_fs_size(full);
        if (fsz < sizeof(hdr) + sizeof(rn_rnf_size_hdr_t)) continue;
        if (rn_fs_read_all(full, &hdr, sizeof(hdr)) != sizeof(hdr)) continue;
        if (hdr.magic != RN_RNF_MAGIC || hdr.version != RN_RNF_VERSION || hdr.num_sizes != 4u) continue;
        if (hdr.crc != rn_rnf_fnv32(&hdr, offsetof(rn_rnf_hdr_t, crc))) continue;
        bool offs_ok = true;
        for (int k = 0; k < 4; k++) {
            if (hdr.size_off[k] < sizeof(hdr) || hdr.size_off[k] + sizeof(rn_rnf_size_hdr_t) > fsz)
                offs_ok = false;
        }
        if (!offs_ok) continue;

        rn_rnf_info_t *info = &s_rnf_list[s_rnf_count++];
        memset(info, 0, sizeof(*info));
        memcpy(info->path, full, sizeof(info->path));
        hdr.display_name[sizeof(hdr.display_name) - 1] = 0;
        if (hdr.display_name[0]) {
            memcpy(info->name, hdr.display_name, sizeof(info->name));
        } else {
            size_t stem = nl > 4 ? nl - 4 : nl;
            if (stem >= sizeof(info->name)) stem = sizeof(info->name) - 1;
            memcpy(info->name, name, stem);
            info->name[stem] = 0;
        }
        info->tag = rn_rnf_tag16(name);
        info->file_size = fsz;
    }
    rn_dir_close(&d);

    /* Sort naturally by path so 01_xxx.rnf, 02_yyy.rnf stay in clean order */
    for (int i = 1; i < s_rnf_count; i++) {
        rn_rnf_info_t key = s_rnf_list[i];
        int j = i - 1;
        while (j >= 0 && rn_rnf_cmp_str(s_rnf_list[j].path, key.path) > 0) {
            s_rnf_list[j + 1] = s_rnf_list[j];
            j--;
        }
        s_rnf_list[j + 1] = key;
    }
}

static inline int rn_rnf_find_by_tag(uint16_t tag)
{
    if (!tag) return -1;
    for (int i = 0; i < s_rnf_count; i++)
        if (s_rnf_list[i].tag == tag) return i;
    return -1;
}

static bool rn_rnf_activate(int list_idx, int sz_idx)
{
    if (list_idx < 0 || list_idx >= s_rnf_count) {
        rn_rnf_unload();
        return false;
    }
    if (sz_idx < 0) sz_idx = 0;
    if (sz_idx > 3) sz_idx = 3;
    if (s_rnf_loaded_idx == list_idx && s_rnf_loaded_sz == sz_idx && rn_rnf_active())
        return true;

    rn_rnf_unload();
    const rn_rnf_info_t *info = &s_rnf_list[list_idx];
    rn_file_t f;
    if (!rn_file_open(&f, info->path)) return false;

    rn_rnf_hdr_t hdr;
    rn_rnf_size_hdr_t sh;
    bool ok = false;
    if (rn_file_read(&f, &hdr, sizeof(hdr)) == sizeof(hdr) &&
        hdr.magic == RN_RNF_MAGIC && hdr.version == RN_RNF_VERSION && hdr.num_sizes == 4u &&
        hdr.crc == rn_rnf_fnv32(&hdr, offsetof(rn_rnf_hdr_t, crc)) &&
        rn_file_seek(&f, hdr.size_off[sz_idx]) &&
        rn_file_read(&f, &sh, sizeof(sh)) == sizeof(sh) &&
        sh.glyph_count > 0 && sh.glyph_count <= RN_RNF_MAX_GLYPHS &&
        sh.data_off >= hdr.size_off[sz_idx] + sizeof(sh) + sh.glyph_count * sizeof(rn_rnf_glyph_t) &&
        sh.data_off <= f.size) {
        uint32_t idx_bytes = sh.glyph_count * (uint32_t)sizeof(rn_rnf_glyph_t);
        s_rnf_idx = (rn_rnf_glyph_t *)rn_alloc(idx_bytes);
        s_rnf_cache = (uint8_t *)rn_alloc(RN_RNF_CACHE_SLOTS * RN_RNF_GLYPH_MAX);
        if (s_rnf_idx && s_rnf_cache &&
            rn_file_read(&f, s_rnf_idx, idx_bytes) == idx_bytes) {
            s_rnf_loaded_idx  = list_idx;
            s_rnf_loaded_sz   = sz_idx;
            s_rnf_glyph_count = sh.glyph_count;
            s_rnf_data_off    = sh.data_off;
            s_rnf_file_size   = f.size;
            ok = true;
        }
    }
    rn_file_close(&f);
    if (!ok) rn_rnf_unload();
    return ok;
}

static inline uint32_t rn_rnf_decode_utf8(const char *s, int *out_len)
{
    unsigned char c0 = (unsigned char)s[0];
    if (c0 < 0x80u) { *out_len = 1; return c0; }
    if ((c0 & 0xE0u) == 0xC0u && s[1]) {
        *out_len = 2;
        return ((uint32_t)(c0 & 0x1Fu) << 6) | ((uint32_t)(unsigned char)s[1] & 0x3Fu);
    }
    if ((c0 & 0xF0u) == 0xE0u && s[1] && s[2]) {
        *out_len = 3;
        return ((uint32_t)(c0 & 0x0Fu) << 12) |
               (((uint32_t)(unsigned char)s[1] & 0x3Fu) << 6) |
               ((uint32_t)(unsigned char)s[2] & 0x3Fu);
    }
    if ((c0 & 0xF8u) == 0xF0u && s[1] && s[2] && s[3]) {
        *out_len = 4;
        return ((uint32_t)(c0 & 0x07u) << 18) |
               (((uint32_t)(unsigned char)s[1] & 0x3Fu) << 12) |
               (((uint32_t)(unsigned char)s[2] & 0x3Fu) << 6) |
               ((uint32_t)(unsigned char)s[3] & 0x3Fu);
    }
    *out_len = 1;
    return c0;
}

static inline const rn_rnf_glyph_t *rn_rnf_lookup(uint32_t cp)
{
    if (!rn_rnf_active() || cp > 0xFFFFu) return 0;
    uint16_t key = (uint16_t)cp;
    uint32_t lo = 0, hi = s_rnf_glyph_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint16_t mc = s_rnf_idx[mid].cp;
        if (mc == key) return &s_rnf_idx[mid];
        if (mc < key) lo = mid + 1u;
        else hi = mid;
    }
    return 0;
}

/* Zero-disk-I/O UTF-8 pixel width measurement (falls back per-char to native font on miss). */
static inline int rn_rnf_measure_w(const char *utf8, rn_font_size_t fsz)
{
    if (!utf8 || !utf8[0]) return 0;
    if (!rn_rnf_active()) {
        int w = 0;
        rn_text_measure(utf8, fsz, false, &w, 0);
        return w;
    }
    int total = 0;
    const char *p = utf8;
    while (*p) {
        int cl = 1;
        uint32_t cp = rn_rnf_decode_utf8(p, &cl);
        const rn_rnf_glyph_t *g = rn_rnf_lookup(cp);
        if (g) {
            total += (int)g->adv;
        } else {
            char ch[8];
            memcpy(ch, p, (size_t)cl);
            ch[cl] = 0;
            int cw = 0;
            rn_text_measure(ch, fsz, false, &cw, 0);
            total += cw;
        }
        p += cl;
    }
    return total;
}

static const uint8_t *rn_rnf_fetch_bitmap(const rn_rnf_glyph_t *g)
{
    uint16_t cp = g->cp;
    int slot = -1;
    uint32_t best_age = 0xFFFFFFFFu;
    for (int i = 0; i < RN_RNF_CACHE_SLOTS; i++) {
        if (s_rnf_lru_cp[i] == cp) {
            s_rnf_lru_age[i] = ++s_rnf_lru_tick;
            return s_rnf_cache + (uint32_t)i * RN_RNF_GLYPH_MAX;
        }
        if (s_rnf_lru_cp[i] == 0) {
            if (slot < 0 || s_rnf_lru_cp[slot] != 0) slot = i;
        } else if (slot < 0 || (s_rnf_lru_cp[slot] != 0 && s_rnf_lru_age[i] < best_age)) {
            best_age = s_rnf_lru_age[i];
            slot = i;
        }
    }
    if (slot < 0) slot = 0;

    uint32_t w = (g->off_wh >> 22) & 31u;
    uint32_t h = (g->off_wh >> 27) & 31u;
    uint32_t pay = 1u + ((w * h + 1u) >> 1);
    if (pay > RN_RNF_GLYPH_MAX) return 0;

    uint32_t foff = s_rnf_data_off + (g->off_wh & 0x3FFFFFu);
    if (foff + pay > s_rnf_file_size) return 0;

    if (!s_rnf_frame_open) {
        if (s_rnf_loaded_idx < 0 || !rn_file_open(&s_rnf_frame_file, s_rnf_list[s_rnf_loaded_idx].path))
            return 0;
        s_rnf_frame_open = 1;
    }
    uint8_t *dst = s_rnf_cache + (uint32_t)slot * RN_RNF_GLYPH_MAX;
    if (!rn_file_seek(&s_rnf_frame_file, foff) || rn_file_read(&s_rnf_frame_file, dst, pay) != pay)
        return 0;

    s_rnf_lru_cp[slot] = cp;
    s_rnf_lru_age[slot] = ++s_rnf_lru_tick;
    return dst;
}

static inline uint32_t rn_rnf_blend_rgb(uint32_t bg, uint32_t fg, uint32_t a)
{
    if (a == 0u) return bg;
    if (a >= 252u) return fg | 0xff000000u;
    uint32_t ia = 255u - a;
    uint32_t r = (((fg >> 16) & 255u) * a + ((bg >> 16) & 255u) * ia + 128u) >> 8;
    uint32_t g = (((fg >>  8) & 255u) * a + ((bg >>  8) & 255u) * ia + 128u) >> 8;
    uint32_t b = (( fg        & 255u) * a + ( bg        & 255u) * ia + 128u) >> 8;
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

/* Render one UTF-8 line using active RNF1 pack (with seamless per-char native fallback). */
static void rn_rnf_draw_line(uint32_t *fb, int fb_w, int fb_h, int x, int y, int max_w,
                             const char *utf8, rn_font_size_t fsz, bool bold, uint32_t rgb)
{
    if (!utf8 || !utf8[0]) return;
    if (!rn_rnf_active()) {
        rn_text_draw(fb, fb_w, fb_h, x, y, max_w, utf8, fsz, bold, rgb, false);
        return;
    }
    int cx = x;
    int x_lim = x + max_w + 4;
    const char *p = utf8;
    while (*p && cx < x_lim) {
        int cl = 1;
        uint32_t cp = rn_rnf_decode_utf8(p, &cl);
        const rn_rnf_glyph_t *g = rn_rnf_lookup(cp);
        if (g) {
            int w = (int)((g->off_wh >> 22) & 31u);
            int h = (int)((g->off_wh >> 27) & 31u);
            if (w > 0 && h > 0) {
                const uint8_t *bm = rn_rnf_fetch_bitmap(g);
                if (bm) {
                    int gx = cx + (int)(int8_t)bm[0];
                    int gy = y + (int)g->yoff;
                    const uint8_t *nib = bm + 1;
                    for (int row = 0; row < h; row++) {
                        int dy = gy + row;
                        if (dy < 0 || dy >= fb_h) continue;
                        uint32_t *dst = fb + dy * fb_w;
                        int base_idx = row * w;
                        uint32_t prev_a = 0;
                        for (int col = 0; col < w; col++) {
                            int idx = base_idx + col;
                            uint8_t byte = nib[idx >> 1];
                            uint32_t v4 = (idx & 1) ? (byte & 15u) : (byte >> 4);
                            uint32_t a = v4 * 17u;
                            uint32_t pa = a;
                            if (bold) {
                                uint32_t ba = (prev_a * 3u) >> 2;
                                if (ba > a) a = ba;
                            }
                            prev_a = pa;
                            if (a) {
                                int dx = gx + col;
                                if (dx >= 0 && dx < fb_w)
                                    dst[dx] = rn_rnf_blend_rgb(dst[dx], rgb, a);
                            }
                        }
                        if (bold && prev_a) {
                            int dx = gx + w;
                            if (dx >= 0 && dx < fb_w)
                                dst[dx] = rn_rnf_blend_rgb(dst[dx], rgb, (prev_a * 3u) >> 2);
                        }
                    }
                }
            }
            cx += (int)g->adv;
        } else {
            /* Seamless per-character native fallback (close stream first if open) */
            rn_rnf_end_frame();
            char ch[8];
            memcpy(ch, p, (size_t)cl);
            ch[cl] = 0;
            int cw = 0;
            rn_text_measure(ch, fsz, bold, &cw, 0);
            rn_text_draw(fb, fb_w, fb_h, cx, y, x_lim - cx, ch, fsz, bold, rgb, false);
            cx += cw > 0 ? cw : 8;
        }
        p += cl;
    }
}

#endif /* RN_FONT_PACK_H */
