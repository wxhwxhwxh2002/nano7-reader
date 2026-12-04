/*
 * rn_platform.h — Platform abstraction for Reader Next (ABI 2 NanoApps 1.0.1
 * on iPod nano 7 RetailOS 1.1.2 / 39A10023, plus macOS host test harness).
 *
 * Strictly zero KB-sized stack arrays; all large scratch buffers live in
 * static .bss or OS heap (hb_os_alloc).
 */
#ifndef RN_PLATFORM_H
#define RN_PLATFORM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifndef RN_HOST_TEST
static inline char *rn_strcat_impl(char *dst, const char *src)
{
    char *p = dst;
    while (*p) p++;
    while ((*p++ = *src++) != 0) {}
    return dst;
}
#undef strcat
#define strcat rn_strcat_impl

/* Strong 32-bit 4-word-unrolled overrides for hb_mipi.c's byte-by-byte weak
 * memcpy/memset (~10x faster Bookshelf/Chapter scroll blits & buffer clears!).
 * Disable tree-loop-distribute-patterns so GCC NEVER turns tail byte loops
 * into recursive calls to memcpy/memset! */
__attribute__((optimize("O2", "no-tree-loop-distribute-patterns")))
void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (n >= 16u && (((uintptr_t)d ^ (uintptr_t)s) & 3u) == 0u) {
        while ((uintptr_t)d & 3u) { *d++ = *s++; n--; }
        uint32_t *dw = (uint32_t *)d;
        const uint32_t *sw = (const uint32_t *)s;
        while (n >= 16u) {
            uint32_t a = sw[0], b = sw[1], c = sw[2], e = sw[3];
            dw[0] = a; dw[1] = b; dw[2] = c; dw[3] = e;
            dw += 4; sw += 4; n -= 16u;
        }
        while (n >= 4u) { *dw++ = *sw++; n -= 4u; }
        d = (uint8_t *)dw;
        s = (const uint8_t *)sw;
    }
    while (n--) *d++ = *s++;
    return dst;
}

__attribute__((optimize("O2", "no-tree-loop-distribute-patterns")))
void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    if (n >= 16u) {
        while ((uintptr_t)d & 3u) { *d++ = v; n--; }
        uint32_t w = (uint32_t)v;
        w |= w << 8;
        w |= w << 16;
        uint32_t *dw = (uint32_t *)d;
        while (n >= 16u) {
            dw[0] = w; dw[1] = w; dw[2] = w; dw[3] = w;
            dw += 4; n -= 16u;
        }
        while (n >= 4u) { *dw++ = w; n -= 4u; }
        d = (uint8_t *)dw;
    }
    while (n--) *d++ = v;
    return dst;
}
#endif

#define RN_SCREEN_W 240
#define RN_SCREEN_H 432

/* Font size presets (mapped to RetailOS 0.1pt @ 202 DPI) */
typedef enum {
    RN_FONT_XS    = 0,  /* ~10.5 px (status bar, badges) */
    RN_FONT_SM    = 1,  /* ~12.0 px (subtitles, secondary) */
    RN_FONT_MD    = 2,  /* ~13.5 px (UI labels, novel S) */
    RN_FONT_LG    = 3,  /* ~15.5 px (titles, novel M) */
    RN_FONT_XL    = 4,  /* ~17.5 px (header, novel L) */
    RN_FONT_XXL   = 5,  /* ~20.0 px (novel XL) */
    RN_FONT_COUNT = 6
} rn_font_size_t;

typedef struct {
    uint8_t hour;
    uint8_t minute;
    uint8_t battery_pct; /* 0..100 */
    uint8_t charging;
} rn_sys_status_t;

/* Streaming read-only file handle */
typedef struct rn_file_s rn_file_t;
/* Directory iterator handle */
typedef struct rn_dir_s  rn_dir_t;

/* Align visible glyphs rather than the font's line box.
 * mode: 1 = center H+V, 2 = left-align + center V, 3 = right-align + center V */
static inline void rn_place_label_mode(int *x, int *y, int box_w, int box_h, int w, int h,
                                       const uint8_t *mask, int stride, int step, int mode)
{
    int left = w, top = h, right = -1, bottom = -1;
    for (int row = 0; row < h; row++) {
        const uint8_t *p = mask + row * stride;
        for (int col = 0; col < w; col++, p += step) {
            if (!p[0] && (step == 1 || !(p[1] | p[2]))) continue;
            if (col < left) left = col;
            if (col > right) right = col;
            if (row < top) top = row;
            bottom = row;
        }
    }
    if (right >= 0) {
        if (mode == 1)      *x += (box_w - (right - left + 1)) / 2 - left;
        else if (mode == 3) *x += (box_w - (right - left + 1)) - left;
        else                *x -= left;
        *y += (box_h - (bottom - top + 1)) / 2 - top;
    }
}

static inline void rn_place_label(int *x, int *y, int box_w, int box_h, int w, int h,
                                  const uint8_t *mask, int stride, int step)
{
    rn_place_label_mode(x, y, box_w, box_h, w, h, mask, stride, step, 1);
}

#ifdef RN_HOST_TEST
/* =========================================================================
 * HOST (macOS) PLATFORM BACKEND — implemented in host/rn_host_platform.c
 * ========================================================================= */
#include <stdio.h>
#include <stdlib.h>

struct rn_file_s {
    FILE    *fp;
    uint32_t size;
    uint32_t pos;
};

struct rn_dir_s {
    void *impl;
};

uint32_t *rn_fb(void);
void     *rn_alloc(uint32_t size);
void      rn_free(void *p);
uint32_t  rn_heap_free(void);
uint32_t  rn_heap_largest(void);
static int (*s_rn_host_prepare_unload)(void) = 0;
static inline void rn_register_prepare_unload(int (*fn)(void)) { s_rn_host_prepare_unload = fn; }

bool      rn_fs_exists(const char *path);
bool      rn_fs_is_dir(const char *path);
bool      rn_fs_mkdir(const char *path);
uint32_t  rn_fs_size(const char *path);
uint32_t  rn_fs_read_all(const char *path, void *buf, uint32_t max_len);
bool      rn_fs_write_all(const char *path, const void *buf, uint32_t len);
bool      rn_fs_write_parts(const char *path, const void *const *ptrs, const uint32_t *lens, int nparts);
bool      rn_fs_remove(const char *path);
bool      rn_fs_rmdir(const char *path);

bool      rn_file_open(rn_file_t *f, const char *path);
bool      rn_file_seek(rn_file_t *f, uint32_t offset);
uint32_t  rn_file_read(rn_file_t *f, void *buf, uint32_t len);
void      rn_file_close(rn_file_t *f);

bool      rn_dir_open(rn_dir_t *d, const char *path);
bool      rn_dir_next(rn_dir_t *d, char *out_name, int out_cap, bool *out_is_dir);
void      rn_dir_close(rn_dir_t *d);

void      rn_text_init(void);
void      rn_text_measure(const char *utf8, rn_font_size_t sz, bool bold, int *out_w, int *out_h);
void      rn_text_paint(uint32_t *fb, int fb_w, int fb_h, int x, int y, int max_w, int box_h,
                       const char *utf8, rn_font_size_t sz, bool bold, uint32_t rgb, bool ellipsis);

void      rn_sys_status(rn_sys_status_t *out);
void      rn_set_brightness(int pct);
uint32_t  rn_uptime_ms(void);
static int s_rn_host_peek_down = 0, s_rn_host_peek_x = 0, s_rn_host_peek_y = 0;
static inline bool rn_touch_peek(int *out_x, int *out_y)
{
    if (!s_rn_host_peek_down) return false;
    if (out_x) *out_x = s_rn_host_peek_x;
    if (out_y) *out_y = s_rn_host_peek_y;
    return true;
}

#else
/* =========================================================================
 * DEVICE (iPod nano 7 · RetailOS 1.1.2 / 39A10023 · NanoApps 1.0.1 ABI 2)
 * ========================================================================= */
#include "hb_sdk.h"
#include "hb_raw_surface.h"
#include "hb_touch_mb.h"
#include "hb_heap.h"
#include "hb_silver_gfx.h"

#define RN_THUMB(a) ((uintptr_t)((a) | 1u))

/* Verified RetailOS 1.1.2 (39A10023) fixed firmware entrypoints.
 * All native text, FOBJ stream, and 2015 backlight calls are guarded against
 * live ROM instruction words before execution; mismatched firmware falls back
 * cleanly without dereferencing fixed RAM/ROM offsets. */
#define RN_ADDR_FOBJ_OPEN        0x084137a8u
#define RN_ADDR_FOBJ_CLOSE       0x08423be0u
#define RN_ADDR_FOBJ_READY       0x08417e18u
#define RN_ADDR_FOBJ_SEEK        0x0841448au
#define RN_ADDR_FOBJ_READ        0x0841cddcu

#define RN_ADDR_BRIGHT_SET_RAW   0x08083068u
#define RN_ADDR_BRIGHT_OBJ_SET   0x0809aeb6u
#define RN_ADDR_BRIGHT_OBJ_BASE  0x0890c0a8u

#define RN_ADDR_COLOR_CTOR       0x0842496cu
#define RN_ADDR_GFX_SET_FG       0x0841c0dau
#define RN_ADDR_FONT_STYLE       0x0840de0cu
#define RN_ADDR_GET_FONT         0x084139c4u
#define RN_ADDR_GFX_SET_FONT     0x08418fe8u
#define RN_ADDR_TTEXT_CTOR       0x0840b614u
#define RN_ADDR_TTEXT_MEASURE    0x083f9eccu
#define RN_ADDR_GFX_MOVETO       0x083fad18u
#define RN_ADDR_GFX_DRAWTEXT     0x083f82f4u
#define RN_ADDR_TTEXT_DTOR       0x083e3854u

typedef void  (*rn_fobj_open_t)(void *o, const char *path, int ro, int vol, uint32_t a4, uint32_t a5, void *cache);
typedef void  (*rn_fobj_close_t)(void *o);
typedef int   (*rn_fobj_ready_t)(void *o);
typedef int   (*rn_fobj_seek_t)(void *o, int64_t off, int whence);
typedef int   (*rn_fobj_read_t)(void *o, uint32_t n, void *buf, uint32_t *got);

typedef void *(*rn_color_ctor_t)(void *clr4, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
typedef void  (*rn_gfx_setfg_t)(void *gfx, const void *clr4);
typedef void *(*rn_fstyle_ctor_t)(void *fs4, int bits);
typedef void *(*rn_get_font_t)(int face_id, uint32_t fs_val, int size_dpt);
typedef void  (*rn_gfx_setfont_t)(void *gfx, void *font);
typedef void *(*rn_ttext_ctor_t)(void *txt, const int32_t wh[2], void *font, const char *utf8);
typedef void  (*rn_ttext_meas_t)(int32_t out_wh[2], void *txt);
typedef void  (*rn_gfx_moveto_t)(void *gfx, int32_t x, int32_t y);
typedef void  (*rn_gfx_drawtxt_t)(void *gfx, void *txt);
typedef void  (*rn_void_p_t)(void *p);

/* Streaming file handle (single active stream at a time; actual OS file object
 * and 4 KB deblock cache live in .bss to match hb_fs.c FOBJ_ONESHOT_SIZE=0x400
 * and avoid any >0x60 stack overrun on real hardware). */
struct rn_file_s {
    void    *obj;
    uint32_t size;
    uint32_t pos;
    uint8_t  open;
};

struct rn_dir_s {
    hb_dir_t iter;
    uint8_t  open;
};

/* Static .bss FOBJ storage (matches SDK hb_fs.c: 0x400 object + 0x1010 cache) */
static uint8_t s_rn_fobj_obj[0x400]    __attribute__((aligned(8)));
static uint8_t s_rn_fobj_cache[0x1010] __attribute__((aligned(32)));
static uint8_t s_rn_fobj_busy;

static inline bool rn_verify_fobj_guards_39a10023(void)
{
    const volatile uint32_t *p_open = (const volatile uint32_t *)(uintptr_t)RN_ADDR_FOBJ_OPEN;
    const volatile uint32_t *p_read = (const volatile uint32_t *)(uintptr_t)RN_ADDR_FOBJ_READ;
    const volatile uint32_t *p_seek = (const volatile uint32_t *)(uintptr_t)RN_ADDR_FOBJ_SEEK;
    return (p_open[0] == 0x41f0e92du && p_open[1] == 0x4615460cu &&
            p_read[0] == 0x2400b538u && p_read[1] == 0xf44a9400u &&
            p_seek[0] == 0x41ffe92du && p_seek[1] == 0x46014604u);
}

static inline uint32_t *rn_fb(void) { return hb_raw_fb(); }
static inline void     *rn_alloc(uint32_t size) { return hb_os_alloc(size); }
static inline void      rn_free(void *p) { hb_os_free(p); }
static inline uint32_t  rn_heap_free(void) { return hb_os_heap_free(); }
static inline uint32_t  rn_heap_largest(void) { return hb_os_heap_largest(); }
static inline void      rn_register_prepare_unload(int (*fn)(void))
{
    if (hb_shared && hb_shared->magic == HB_SHARED_MAGIC &&
        hb_shared->version == HB_SHARED_VERSION) {
        hb_shared->prepare_unload = fn;
    }
}

static inline bool     rn_fs_exists(const char *path) { return hb_fs_exists(path); }
static inline bool     rn_fs_is_dir(const char *path) { return hb_fs_is_dir(path); }
static inline bool     rn_fs_mkdir(const char *path)  { return hb_fs_mkdir(path); }
static inline uint32_t rn_fs_size(const char *path)   { return hb_fs_size(path); }
static inline uint32_t rn_fs_read_all(const char *path, void *buf, uint32_t max_len)
{ return hb_fs_read(path, buf, max_len); }
static inline bool     rn_fs_write_all(const char *path, const void *buf, uint32_t len)
{ return hb_fs_write(path, buf, len); }
static inline bool     rn_fs_write_parts(const char *path, const void *const *ptrs, const uint32_t *lens, int nparts)
{ return hb_fs_write_parts(path, (void *const *)ptrs, lens, nparts); }
static inline bool     rn_fs_remove(const char *path)
{ return hb_fs_remove(path); }
static inline bool     rn_fs_rmdir(const char *path)
{ return hb_fs_rmdir(path); }

static inline bool rn_file_open(rn_file_t *f, const char *path)
{
    memset(f, 0, sizeof(*f));
    if (s_rn_fobj_busy || !rn_verify_fobj_guards_39a10023()) return false;
    uint32_t sz = hb_fs_size(path);
    if (!sz && !hb_fs_exists(path)) return false;
    memset(s_rn_fobj_obj, 0, sizeof(s_rn_fobj_obj));
    memset(s_rn_fobj_cache, 0, sizeof(s_rn_fobj_cache));
    ((rn_fobj_open_t)RN_THUMB(RN_ADDR_FOBJ_OPEN))(s_rn_fobj_obj, path, 1, 0, 0x1000, 1, s_rn_fobj_cache);
    if (!((rn_fobj_ready_t)RN_THUMB(RN_ADDR_FOBJ_READY))(s_rn_fobj_obj)) {
        ((rn_fobj_close_t)RN_THUMB(RN_ADDR_FOBJ_CLOSE))(s_rn_fobj_obj);
        return false;
    }
    s_rn_fobj_busy = 1;
    f->obj = s_rn_fobj_obj;
    f->size = sz;
    f->pos = 0;
    f->open = 1;
    return true;
}

static inline bool rn_file_seek(rn_file_t *f, uint32_t offset)
{
    if (!f->open || !f->obj) return false;
    if (((rn_fobj_seek_t)RN_THUMB(RN_ADDR_FOBJ_SEEK))(f->obj, (int64_t)offset, 0) != 0)
        return false;
    f->pos = offset;
    return true;
}

/* Aligned with SDK hb_fs.c: FOBJ_READ writes a 64-bit byte count (low 32 bits
 * hold the actual count). Loops safely on short reads and caps chunks to 256 KB. */
static inline uint32_t rn_file_read(rn_file_t *f, void *buf, uint32_t len)
{
    if (!f->open || !f->obj || !len) return 0;
    uint8_t *dst = (uint8_t *)buf;
    uint32_t total = 0;
    while (total < len) {
        uint32_t want = len - total;
        if (want > 0x40000u) want = 0x40000u;
        uint64_t got64 = 0;
        if (((rn_fobj_read_t)RN_THUMB(RN_ADDR_FOBJ_READ))(f->obj, want, dst + total, (uint32_t *)&got64) != 0)
            break;
        uint32_t got = (uint32_t)got64;
        if (got == 0) break;
        if (got > want) got = want;
        total += got;
        f->pos += got;
        if (f->pos >= f->size) break;
    }
    return total;
}

static inline void rn_file_close(rn_file_t *f)
{
    if (!f->open) return;
    if (f->obj) ((rn_fobj_close_t)RN_THUMB(RN_ADDR_FOBJ_CLOSE))(f->obj);
    f->obj = 0;
    f->open = 0;
    s_rn_fobj_busy = 0;
}

static inline bool rn_dir_open(rn_dir_t *d, const char *path)
{
    memset(d, 0, sizeof(*d));
    if (!hb_fs_dir_open(&d->iter, path, false)) return false;
    d->open = 1;
    return true;
}

static inline bool rn_dir_next(rn_dir_t *d, char *out_name, int out_cap, bool *out_is_dir)
{
    if (!d->open) return false;
    return hb_fs_dir_next(&d->iter, out_name, out_cap, out_is_dir);
}

static inline void rn_dir_close(rn_dir_t *d)
{
    if (!d->open) return;
    hb_fs_dir_close(&d->iter);
    d->open = 0;
}

/* ---- Native RetailOS 39A10023 Font Engine ---- */
typedef struct {
    uint32_t addr;
    uint32_t w0;
    uint32_t w1;
} rn_fw_guard_t;

static const rn_fw_guard_t k_rn_text_guards[] = {
    { RN_ADDR_FOBJ_SEEK,     0x41ffe92du, 0x46014604u },
    { RN_ADDR_COLOR_CTOR,    0xf8ddb508u, 0xf8cdc008u },
    { RN_ADDR_FONT_STYLE,    0x4604b510u, 0x70202000u },
    { RN_ADDR_GET_FONT,      0x47fce92du, 0x46062814u },
    { RN_ADDR_TTEXT_CTOR,    0x460eb5f0u, 0xb087492eu },
    { RN_ADDR_TTEXT_MEASURE, 0x4606b57cu, 0x460c1d08u },
    { RN_ADDR_GFX_MOVETO,    0x120be9c0u, 0x00004770u },
    { RN_ADDR_GFX_DRAWTEXT,  0x47f0e92du, 0x460d4604u },
    { RN_ADDR_TTEXT_DTOR,    0xb510490eu, 0xf5006001u },
};

static inline bool rn_verify_text_guards(void)
{
    for (unsigned i = 0; i < sizeof(k_rn_text_guards) / sizeof(k_rn_text_guards[0]); i++) {
        const volatile uint32_t *p = (const volatile uint32_t *)(uintptr_t)k_rn_text_guards[i].addr;
        if (p[0] != k_rn_text_guards[i].w0 || p[1] != k_rn_text_guards[i].w1)
            return false;
    }
    return true;
}

#define RN_TXT_SCRATCH_W 240
#define RN_TXT_SCRATCH_H 44

typedef struct {
    uint8_t  inited;
    uint8_t  ok;
    void    *gfx;
    uint32_t fs_style[2];               /* [0=regular, 1=bold] */
    void    *fonts[RN_FONT_COUNT][2];   /* lazy-loaded on first use for fast launch! */
    uint8_t  dev_storage[HB_GFX_DEVICE_BYTES]   __attribute__((aligned(8)));
    uint8_t  gfx_storage[HB_GFX_CONTEXT_BYTES]  __attribute__((aligned(8)));
    uint8_t  ttext_obj[0x160]                   __attribute__((aligned(8)));
    uint32_t scratch[RN_TXT_SCRATCH_W * RN_TXT_SCRATCH_H] __attribute__((aligned(16)));
} rn_ntext_t;

static rn_ntext_t s_rn_txt;

/* GetFont size units: 0.1pt @ 202 DPI (~0.28 px per unit)
 * Upgraded to crisp, generous Chinese sizes: ~12.5 / 14.5 / 16.2 / 18.0 / 20.2 / 23.0 px */
static const int k_rn_dpt[RN_FONT_COUNT]     = { 44, 52, 58, 64, 72, 82 };
static const int k_rn_line_px[RN_FONT_COUNT] = { 15, 17, 19, 21, 24, 27 };

static inline void rn_text_init(void)
{
    if (s_rn_txt.inited) return;
    s_rn_txt.inited = 1;
    s_rn_txt.ok = 0;
    if (!rn_verify_text_guards()) return;
    memset(s_rn_txt.dev_storage, 0, sizeof(s_rn_txt.dev_storage));
    memset(s_rn_txt.gfx_storage, 0, sizeof(s_rn_txt.gfx_storage));
    memset(s_rn_txt.fonts, 0, sizeof(s_rn_txt.fonts));
    s_rn_txt.gfx = hb_silver_gfx_argb_surface(s_rn_txt.dev_storage, s_rn_txt.gfx_storage,
                                              s_rn_txt.scratch, RN_TXT_SCRATCH_W, RN_TXT_SCRATCH_H);
    if (!s_rn_txt.gfx) return;
    s_rn_txt.fs_style[0] = 0;
    s_rn_txt.fs_style[1] = 0;
    ((rn_fstyle_ctor_t)RN_THUMB(RN_ADDR_FONT_STYLE))(&s_rn_txt.fs_style[0], 0);
    ((rn_fstyle_ctor_t)RN_THUMB(RN_ADDR_FONT_STYLE))(&s_rn_txt.fs_style[1], 1);
    s_rn_txt.fonts[RN_FONT_MD][0] = ((rn_get_font_t)RN_THUMB(RN_ADDR_GET_FONT))(0, s_rn_txt.fs_style[0], k_rn_dpt[RN_FONT_MD]);
    s_rn_txt.ok = (s_rn_txt.fonts[RN_FONT_MD][0] != 0) ? 1 : 0;
}

static inline void *rn_get_font_lazy(rn_font_size_t sz, bool bold)
{
    rn_text_init();
    if (!s_rn_txt.ok || (unsigned)sz >= RN_FONT_COUNT) return 0;
    int b = bold ? 1 : 0;
    if (!s_rn_txt.fonts[sz][b]) {
        s_rn_txt.fonts[sz][b] = ((rn_get_font_t)RN_THUMB(RN_ADDR_GET_FONT))(0, s_rn_txt.fs_style[b], k_rn_dpt[sz]);
    }
    return s_rn_txt.fonts[sz][b];
}

static inline void rn_text_measure(const char *utf8, rn_font_size_t sz, bool bold, int *out_w, int *out_h)
{
    if (out_w) *out_w = 0;
    if (out_h) *out_h = k_rn_line_px[sz];
    if (!utf8 || !utf8[0]) return;
    void *font = rn_get_font_lazy(sz, bold);
    if (!font) return;
    int32_t wh[2] = { 1024, 64 };
    int32_t meas[2] = { 0, 0 };
    ((rn_ttext_ctor_t)RN_THUMB(RN_ADDR_TTEXT_CTOR))(s_rn_txt.ttext_obj, wh, font, utf8);
    ((rn_ttext_meas_t)RN_THUMB(RN_ADDR_TTEXT_MEASURE))(meas, s_rn_txt.ttext_obj);
    ((rn_void_p_t)RN_THUMB(RN_ADDR_TTEXT_DTOR))(s_rn_txt.ttext_obj);
    if (out_w) *out_w = meas[0];
    if (out_h) *out_h = meas[1] > 0 ? meas[1] : k_rn_line_px[sz];
}

/* Safe UTF-8 boundary truncation with horizontal ellipsis U+2026 (zero trailing-char chop!) */
static inline void rn_utf8_fit_ellipsis(const char *utf8, rn_font_size_t sz, bool bold,
                                        int max_w, char out_buf[192])
{
    /* Fast upper-bound pixel estimate: avoid any TText_Measure if obviously fits! */
    int est_w = 0;
    int i_est = 0;
    int px_cjk = k_rn_line_px[sz];
    int px_asc = (px_cjk * 2) / 3;
    while (utf8[i_est] && i_est < 186) {
        unsigned char ch = (unsigned char)utf8[i_est];
        if (ch < 0x80u) { est_w += px_asc; i_est++; }
        else if ((ch & 0xC0u) != 0x80u) { est_w += px_cjk; i_est++; }
        else { i_est++; }
    }
    /* If stopped mid-UTF8 sequence only when truncated by buffer cap, step back safely */
    if (utf8[i_est] != 0) {
        while (i_est > 0 && ((unsigned char)utf8[i_est] & 0xc0u) == 0x80u) i_est--;
    }
    if (est_w <= max_w && utf8[i_est] == 0) {
        memcpy(out_buf, utf8, (size_t)i_est);
        out_buf[i_est] = 0;
        return;
    }

    int full_w = 0;
    rn_text_measure(utf8, sz, bold, &full_w, 0);
    if (full_w <= max_w) {
        memcpy(out_buf, utf8, (size_t)i_est);
        out_buf[i_est] = 0;
        return;
    }
    uint8_t cp_off[184];
    int ncp = 0;
    int len = 0;
    while (utf8[len] && len < 182) {
        if (((unsigned char)utf8[len] & 0xc0u) != 0x80u && ncp < 182)
            cp_off[ncp++] = (uint8_t)len;
        len++;
    }
    if (utf8[len] != 0) {
        while (len > 0 && ((unsigned char)utf8[len] & 0xc0u) == 0x80u) len--;
    }
    cp_off[ncp] = (uint8_t)len;

    int lo = 1, hi = ncp > 1 ? ncp - 1 : 1, best = 0;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        int cut = cp_off[mid];
        while (cut > 0 && utf8[cut - 1] == ' ') cut--;
        for (int k = 0; k < cut; k++) out_buf[k] = utf8[k];
        out_buf[cut] = (char)0xe2; out_buf[cut + 1] = (char)0x80; out_buf[cut + 2] = (char)0xa6;
        out_buf[cut + 3] = 0;
        int mw = 0;
        rn_text_measure(out_buf, sz, bold, &mw, 0);
        if (mw <= max_w) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    int cut = cp_off[best];
    while (cut > 0 && utf8[cut - 1] == ' ') cut--;
    for (int k = 0; k < cut; k++) out_buf[k] = utf8[k];
    out_buf[cut] = (char)0xe2; out_buf[cut + 1] = (char)0x80; out_buf[cut + 2] = (char)0xa6;
    out_buf[cut + 3] = 0;
}

static inline uint32_t rn_blend_px(uint32_t bg, uint32_t fg, uint32_t a)
{
    if (a == 0) return bg;
    if (a >= 252) return fg | 0xff000000u;
    uint32_t ia = 255u - a;
    uint32_t r = (((fg >> 16) & 255u) * a + ((bg >> 16) & 255u) * ia + 128u) >> 8;
    uint32_t g = (((fg >>  8) & 255u) * a + ((bg >>  8) & 255u) * ia + 128u) >> 8;
    uint32_t b = (( fg        & 255u) * a + ( bg        & 255u) * ia + 128u) >> 8;
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

static char s_rn_draw_fit[192];

static inline void rn_text_paint(uint32_t *fb, int fb_w, int fb_h, int x, int y, int max_w, int box_h,
                                 const char *utf8, rn_font_size_t sz, bool bold, uint32_t rgb, bool ellipsis)
{
    if (!utf8 || !utf8[0] || max_w <= 2) return;
    void *font = rn_get_font_lazy(sz, bold);
    if (!font) return;

    const char *str = utf8;
    if (ellipsis) {
        rn_utf8_fit_ellipsis(utf8, sz, bold, max_w, s_rn_draw_fit);
        str = s_rn_draw_fit;
    }

    int clear_h = k_rn_line_px[sz] + 10;
    if (clear_h > RN_TXT_SCRATCH_H) clear_h = RN_TXT_SCRATCH_H;
    memset(s_rn_txt.scratch, 0, (size_t)RN_TXT_SCRATCH_W * (size_t)clear_h * 4u);

    uint32_t clr4 = 0;
    ((rn_color_ctor_t)RN_THUMB(RN_ADDR_COLOR_CTOR))(&clr4, 255, 255, 255, 255);
    ((rn_gfx_setfg_t)RN_THUMB(RN_ADDR_GFX_SET_FG))(s_rn_txt.gfx, &clr4);
    ((rn_gfx_setfont_t)RN_THUMB(RN_ADDR_GFX_SET_FONT))(s_rn_txt.gfx, font);

    int32_t box_wh[2] = { 1024, clear_h };
    int32_t meas[2] = { 0, 0 };
    ((rn_ttext_ctor_t)RN_THUMB(RN_ADDR_TTEXT_CTOR))(s_rn_txt.ttext_obj, box_wh, font, str);
    ((rn_ttext_meas_t)RN_THUMB(RN_ADDR_TTEXT_MEASURE))(meas, s_rn_txt.ttext_obj);
    ((rn_gfx_moveto_t)RN_THUMB(RN_ADDR_GFX_MOVETO))(s_rn_txt.gfx, 0, 0);
    ((rn_gfx_drawtxt_t)RN_THUMB(RN_ADDR_GFX_DRAWTEXT))(s_rn_txt.gfx, s_rn_txt.ttext_obj);
    ((rn_void_p_t)RN_THUMB(RN_ADDR_TTEXT_DTOR))(s_rn_txt.ttext_obj);

    int draw_w = meas[0] + 6;
    if (draw_w > max_w) draw_w = max_w;
    if (draw_w > RN_TXT_SCRATCH_W) draw_w = RN_TXT_SCRATCH_W;
    int draw_h = meas[1] + 6;
    if (draw_h > clear_h) draw_h = clear_h;
    if (box_h > 0) {
        rn_place_label_mode(&x, &y, max_w, box_h, draw_w, draw_h, (const uint8_t *)s_rn_txt.scratch,
                            RN_TXT_SCRATCH_W * 4, 4, 1);
    } else if (box_h < 0) {
        int ah = -box_h;
        int mode = (ah >= 1000) ? 3 : 2;
        if (ah >= 1000) ah -= 1000;
        rn_place_label_mode(&x, &y, max_w, ah, draw_w, draw_h, (const uint8_t *)s_rn_txt.scratch,
                            RN_TXT_SCRATCH_W * 4, 4, mode);
    }

    for (int yy = 0; yy < draw_h; yy++) {
        int dy = y + yy;
        if (dy < 0 || dy >= fb_h) continue;
        uint32_t *dst = fb + dy * fb_w;
        const uint32_t *src = s_rn_txt.scratch + yy * RN_TXT_SCRATCH_W;
        for (int xx = 0; xx < draw_w; xx++) {
            int dx = x + xx;
            if (dx < 0 || dx >= fb_w) continue;
            uint32_t v = src[xx] & 0x00ffffffu;
            if (!v) continue;
            uint32_t a = v & 0xffu;
            uint32_t g = (v >> 8) & 0xffu;
            uint32_t r = (v >> 16) & 0xffu;
            if (g > a) a = g;
            if (r > a) a = r;
            dst[dx] = rn_blend_px(dst[dx], rgb, a);
        }
    }
}

static inline void rn_sys_status(rn_sys_status_t *out)
{
    hb_rtc_time_t t;
    memset(&t, 0, sizeof(t));
    hb_rtc_read(&t);
    out->hour = t.hours;
    out->minute = t.minutes;
    uint32_t lvl = hb_battery_level_0_to_15();
    if (lvl > 15u) lvl = 15u;
    out->battery_pct = (uint8_t)((lvl * 100u + 7u) / 15u);
    out->charging = hb_battery_is_charging() ? 1 : 0;
}

/* Firmware-guarded monotonic backlight setter for verified 2015 Nano 7
 * RetailOS 1.1.2 (39A10023) ONLY (2012 hardware is not verified here).
 * RetailOS 0x0809aeb6 computes:
 *   r1 = (*(uint16_t*)(0x0890c0a8 + 0x14) - arg) & 0xFFFF
 * then writes (r1 >> 5) to the 11-bit PMU backlight DAC (0=darkest, 0xFFFF=brightest).
 * If the ROM guard fails on another firmware build, falls back cleanly to SDK
 * hb_brightness_set_percent() without touching 0x0890c0a8. */
static inline bool rn_verify_brightness_guards_39a10023(void)
{
    const volatile uint32_t *p_raw = (const volatile uint32_t *)(uintptr_t)RN_ADDR_BRIGHT_SET_RAW;
    const volatile uint32_t *p_obj = (const volatile uint32_t *)(uintptr_t)RN_ADDR_BRIGHT_OBJ_SET;
    return (p_raw[0] == 0x2400b570u && p_raw[1] == 0xf3a44605u &&
            p_obj[0] == 0x4605b570u && p_obj[1] == 0x460c8a80u);
}

static inline void rn_set_brightness(int pct)
{
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;
    if (!rn_verify_brightness_guards_39a10023()) {
        hb_brightness_set_percent((uint32_t)pct);
        return;
    }
    uint16_t hw_max = *(volatile uint16_t *)(uintptr_t)(RN_ADDR_BRIGHT_OBJ_BASE + 0x14u);
    /* Map 5..100% smoothly to 0x1400..0xFC00 (avoids off / unsigned underflow wraparound) */
    uint32_t desired = 0x1400u + ((uint32_t)(pct - 5) * (0xFC00u - 0x1400u)) / 95u;
    uint16_t arg = (uint16_t)((hw_max - desired) & 0xFFFFu);
    hb_brightness_set(arg);
}
static inline uint32_t rn_uptime_ms(void)     { return hb_time_uptime_ms(); }
static inline bool rn_touch_peek(int *out_x, int *out_y)
{
    hb_touch_state_t t;
    if (!hb_touch_mb_read(&t) || !t.down) return false;
    if (out_x) *out_x = (int)t.x;
    if (out_y) *out_y = (int)t.y;
    return true;
}

#endif /* RN_HOST_TEST */

static inline void rn_text_draw(uint32_t *fb, int fb_w, int fb_h, int x, int y, int max_w,
                                const char *utf8, rn_font_size_t sz, bool bold, uint32_t rgb, bool ellipsis)
{
    rn_text_paint(fb, fb_w, fb_h, x, y, max_w, 0, utf8, sz, bold, rgb, ellipsis);
}

static inline void rn_text_draw_vcenter(uint32_t *fb, int fb_w, int fb_h, int x, int y, int max_w, int box_h,
                                        const char *utf8, rn_font_size_t sz, bool bold, uint32_t rgb)
{
    rn_text_paint(fb, fb_w, fb_h, x, y, max_w, -box_h, utf8, sz, bold, rgb, false);
}

static inline void rn_text_draw_right_vcenter(uint32_t *fb, int fb_w, int fb_h, int x, int y, int max_w, int box_h,
                                              const char *utf8, rn_font_size_t sz, bool bold, uint32_t rgb)
{
    rn_text_paint(fb, fb_w, fb_h, x, y, max_w, -(box_h + 1000), utf8, sz, bold, rgb, false);
}
#endif /* RN_PLATFORM_H */
