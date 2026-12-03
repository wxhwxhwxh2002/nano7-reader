/*
 * rn_img_decode.h — Unified streaming JPEG + PNG decoder into RGB565 buffers
 * with exact 4-bit separable 2D Weighted-Area downscaling (0 divisions, exact
 * 256-weight >> 8 normalization -> near-Lanczos-3 manga text sharpness!),
 * single-word pure-gray manga fast path, 1:1 direct-write zoom fast path,
 * word-aligned letterbox clearing, and cooperative touch-preemptible jobs.
 */
#ifndef RN_IMG_DECODE_H
#define RN_IMG_DECODE_H

#include "rn_img_jpeg.h"
#include "rn_img_png.h"

static inline uint16_t rn_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline uint32_t rn_rgb565_to_xrgb(uint16_t c)
{
    uint32_t r = ((c >> 11) & 31u); r = (r << 3) | (r >> 2);
    uint32_t g = ((c >>  5) & 63u); g = (g << 2) | (g >> 4);
    uint32_t b = ( c        & 31u); b = (b << 3) | (b >> 2);
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

/* Lazy-initialized 256-entry LUTs: zero __udivsi3 software divisions on ARMv7! */
static uint16_t s_rn_rcp16[256];
static uint16_t s_rn_gray565[256];
static uint8_t  s_rn_luts_ok;

static void rn_img_init_luts(void)
{
    if (s_rn_luts_ok) return;
    s_rn_luts_ok = 1;
    s_rn_rcp16[0] = 0;
    s_rn_rcp16[1] = 0xFFFFu;
    for (uint32_t c = 2; c < 256; c++)
        s_rn_rcp16[c] = (uint16_t)((65536u + (c >> 1)) / c);
    for (uint32_t v = 0; v < 256; v++)
        s_rn_gray565[v] = rn_rgb565((uint8_t)v, (uint8_t)v, (uint8_t)v);
}

/* Fast 32-bit word fill for RGB565 regions */
static void rn_fill_u16_fast(uint16_t *dst, int count, uint16_t val)
{
    if (count <= 0) return;
    if (((uintptr_t)dst & 2u) && count > 0) { *dst++ = val; count--; }
    uint32_t pair = (uint32_t)val | ((uint32_t)val << 16);
    uint32_t *w = (uint32_t *)dst;
    int pairs = count >> 1;
    while (pairs >= 4) {
        w[0] = pair; w[1] = pair; w[2] = pair; w[3] = pair;
        w += 4; pairs -= 4;
    }
    while (pairs--) *w++ = pair;
    if (count & 1) *(uint16_t *)w = val;
}

#define RN_SCALER_RING_ROWS 32

/* Precomputed exact 4-bit area-split entry per source column/row (exact sum = 16 per dst px!) */
typedef struct {
    uint16_t d;   /* destination pixel/row index (0 .. dst - 1) */
    uint8_t  w0;  /* weight (1..16) into d */
    uint8_t  w1;  /* weight (0..15) into d + 1 */
} rn_area_entry_t;

/* Precomputed center-aligned 8-bit bilinear X sample for smooth upscaling */
typedef struct {
    uint16_t i0;  /* left source column */
    uint16_t w1;  /* right weight (0..255); i1 = w1 ? i0 + 1 : i0 */
} rn_bilerp_t;

typedef struct {
    uint16_t        *out_buf;
    int              buf_w, buf_h;
    int              off_x, off_y;   /* top-left inside out_buf (in unrotated dst coords) */
    int              dst_w, dst_h;   /* scaled image size (in unrotated dst coords) */
    int              src_w, src_h;   /* source decoded dimensions */
    int              crop_x, crop_y; /* source crop origin (for cover-fill thumbnails) */
    int              crop_w, crop_h; /* source crop dimensions */
    int              rotate_cw;      /* 1 = rotate 90° CW into out_buf */

    uint32_t         x_step, y_step; /* precomputed 16.16 downscale steps */
    uint32_t         inv_x, inv_y;   /* precomputed 16.16 upscale steps */
    uint16_t        *x_map;          /* precomputed crop_x -> dst_x map (non-area mode) */
    rn_area_entry_t *area_x;         /* exact 4-bit X area-split table (crop_w entries) */
    rn_area_entry_t *area_y;         /* exact 4-bit Y area-split table (crop_h entries) */
    uint32_t        *acc_rg;         /* ring[RN_SCALER_RING_ROWS * dst_w] (used in RGB mode) */
    uint32_t        *acc_bc;         /* ring[RN_SCALER_RING_ROWS * dst_w] (also pure-gray!) */
    int              ring_base_dy;   /* oldest unflushed destination row */
    uint8_t         *up_rgb;         /* 32-row RGB888 ring for smooth 2D bilinear upscaling */
    rn_bilerp_t     *up_x;           /* precomputed dst_w bilinear X table */
    int              up_next_dy;     /* next upscaled destination row to flush */
    uint8_t          use_acc;
    uint8_t          use_area;       /* 1 = exact 4-bit 2D Weighted-Area (total weight == 256!) */
    uint8_t          use_bilerp;     /* 1 = streaming 2D bilinear upscaling (zero stair-steps!) */
    uint8_t          pure_gray;      /* 1 = single-word gray in acc_bc (auto-upgrades on RGB!) */
    uint8_t          direct_1to1;    /* 1 = ~1:1 unrotated direct write (zero ring/flush!) */
    uint8_t         *out_gray8;      /* optional 8-bit grayscale target (960x1440 4x HD!) */
    uint32_t         color_hits;     /* color pixel counter for fast gray8->RGB565 fallback */
    uint8_t          color_abort;    /* 1 = aborted gray8 decode because source is color */
} rn_scaler_t;

/* 2 KB rolling row buffer in .bss (0 stack, 0 heap) for in-place 3x3 ink unsharp mask */
static uint16_t s_rn_sharp_prev[1024];
static uint8_t  s_rn_png_luma[4096];

static RN_HOT_O2 void rn_unsharp_rgb565(uint16_t *buf, int buf_w, int off_x, int off_y, int w, int h, int strength)
{
    if (!buf || w < 3 || h < 3 || w > 1024) return;
    memcpy(s_rn_sharp_prev, buf + off_y * buf_w + off_x, (size_t)w * 2u);
    for (int y = 1; y < h - 1; y++) {
        uint16_t *row = buf + (off_y + y) * buf_w + off_x;
        const uint16_t *nxt = row + buf_w;
        uint16_t left = row[0];
        uint16_t prev_save = row[0];
        for (int x = 1; x < w - 1; x++) {
            uint16_t c  = row[x];
            uint16_t r_ = row[x + 1];
            uint16_t u  = s_rn_sharp_prev[x];
            uint16_t d  = nxt[x];
            s_rn_sharp_prev[x - 1] = prev_save;
            prev_save = c;

            int cr = (int)((c >> 11) & 31u), cg = (int)((c >> 5) & 63u), cb = (int)(c & 31u);
            int nr = (int)(((left >> 11) & 31u) + ((r_ >> 11) & 31u) + ((u >> 11) & 31u) + ((d >> 11) & 31u) + 2u) >> 2;
            int ng = (int)(((left >>  5) & 63u) + ((r_ >>  5) & 63u) + ((u >>  5) & 63u) + ((d >>  5) & 63u) + 2u) >> 2;
            int nb = (int)(( left        & 31u) + ( r_        & 31u) + ( u        & 31u) + ( d        & 31u) + 2u) >> 2;
            int or_ = cr + (((cr - nr) * strength) >> 4);
            int og  = cg + (((cg - ng) * strength) >> 4);
            int ob  = cb + (((cb - nb) * strength) >> 4);
            if (or_ < 0) or_ = 0; else if (or_ > 31) or_ = 31;
            if (og  < 0) og  = 0; else if (og  > 63) og  = 63;
            if (ob  < 0) ob  = 0; else if (ob  > 31) ob  = 31;
            row[x] = (uint16_t)((or_ << 11) | (og << 5) | ob);
            left = c;
        }
        s_rn_sharp_prev[w - 2] = prev_save;
        s_rn_sharp_prev[w - 1] = row[w - 1];
    }
}

static RN_HOT_O2 void rn_unsharp_gray8(uint8_t *buf, int buf_w, int off_x, int off_y, int w, int h, int strength)
{
    if (!buf || w < 3 || h < 3 || w > 1024) return;
    uint8_t *prev = (uint8_t *)s_rn_sharp_prev;
    memcpy(prev, buf + off_y * buf_w + off_x, (size_t)w);
    for (int y = 1; y < h - 1; y++) {
        uint8_t *row = buf + (off_y + y) * buf_w + off_x;
        const uint8_t *nxt = row + buf_w;
        uint8_t left = row[0];
        uint8_t prev_save = row[0];
        for (int x = 1; x < w - 1; x++) {
            uint8_t c = row[x];
            int nb = ((int)left + (int)row[x + 1] + (int)prev[x] + (int)nxt[x] + 2) >> 2;
            prev[x - 1] = prev_save;
            prev_save = c;
            int diff = (int)c - nb;
            int v = (diff > -4 && diff < 4) ? (int)c : ((int)c + ((diff * strength) >> 4));
            if (v < 0) v = 0; else if (v > 255) v = 255;
            row[x] = (uint8_t)v;
            left = c;
        }
        prev[w - 2] = prev_save;
        prev[w - 1] = row[w - 1];
    }
}

static inline void rn_scaler_put_dst(rn_scaler_t *sc, int dx, int dy, uint16_t px565)
{
    int x = sc->off_x + dx;
    int y = sc->off_y + dy;
    if (sc->rotate_cw) {
        int rx = sc->buf_w - 1 - y;
        int ry = x;
        if ((unsigned)rx < (unsigned)sc->buf_w && (unsigned)ry < (unsigned)sc->buf_h)
            sc->out_buf[ry * sc->buf_w + rx] = px565;
    } else {
        if ((unsigned)x < (unsigned)sc->buf_w && (unsigned)y < (unsigned)sc->buf_h)
            sc->out_buf[y * sc->buf_w + x] = px565;
    }
}

/* Lazily upgrade live ring rows from single-word pure_gray into dual-word RGB
 * if a color MCU arrives partway through a hybrid B&W+color page. */
static void rn_scaler_promote_to_rgb(rn_scaler_t *sc)
{
    if (!sc->pure_gray) return;
    uint32_t ring_elems = (uint32_t)sc->dst_w * RN_SCALER_RING_ROWS;
    if (!sc->acc_rg) {
        sc->acc_rg = (uint32_t *)rn_alloc(ring_elems * 4u);
        if (!sc->acc_rg) return;
    }
    if (sc->use_area) {
        /* Exact area mode: acc_bc already holds weighted sum (0..65280) directly! */
        for (uint32_t i = 0; i < ring_elems; i++) {
            uint32_t s = sc->acc_bc[i] & 0xFFFFu;
            sc->acc_rg[i] = (s << 16) | s;
        }
    } else {
        for (uint32_t i = 0; i < ring_elems; i++) {
            uint32_t gc = sc->acc_bc[i];
            if (!gc) { sc->acc_rg[i] = 0; continue; }
            uint32_t cnt = gc & 0xFFFu;
            uint32_t sum = gc >> 12;
            if (cnt > 250u) cnt = 250u;
            uint32_t s16 = sum & 0xFFFFu;
            sc->acc_rg[i] = (s16 << 16) | s16;
            sc->acc_bc[i] = (s16 << 16) | cnt;
        }
    }
    sc->pure_gray = 0;
}

static RN_HOT_O2 void rn_scaler_flush_row(rn_scaler_t *sc, int dy)
{
    int slot = dy & (RN_SCALER_RING_ROWS - 1);
    uint32_t *bc_row = sc->acc_bc + slot * sc->dst_w;
    int dst_w = sc->dst_w;

    /* ---- Exact 2D Weighted-Area Flush (total 2D weight == 256 -> pure >> 8!) ---- */
    if (sc->use_area) {
        if (sc->pure_gray) {
            if (sc->out_gray8 && !sc->rotate_cw && (unsigned)(sc->off_y + dy) < (unsigned)sc->buf_h) {
                uint8_t *out8 = sc->out_gray8 + (sc->off_y + dy) * sc->buf_w + sc->off_x;
                for (int dx = 0; dx < dst_w; dx++) {
                    uint32_t v = (bc_row[dx] + 128u) >> 8;
                    if (v > 255u) v = 255u;
                    out8[dx] = (uint8_t)v;
                    bc_row[dx] = 0;
                }
                return;
            }
            if (!sc->rotate_cw && (unsigned)(sc->off_y + dy) < (unsigned)sc->buf_h) {
                uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
                for (int dx = 0; dx < dst_w; dx++) {
                    uint32_t v = (bc_row[dx] + 128u) >> 8;
                    if (v > 255u) v = 255u;
                    out[dx] = s_rn_gray565[v];
                    bc_row[dx] = 0;
                }
            } else {
                for (int dx = 0; dx < dst_w; dx++) {
                    uint32_t v = (bc_row[dx] + 128u) >> 8;
                    if (v > 255u) v = 255u;
                    rn_scaler_put_dst(sc, dx, dy, s_rn_gray565[v]);
                    bc_row[dx] = 0;
                }
            }
            return;
        }

        uint32_t *rg_row = sc->acc_rg + slot * sc->dst_w;
        if (!sc->rotate_cw && (unsigned)(sc->off_y + dy) < (unsigned)sc->buf_h) {
            uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
            for (int dx = 0; dx < dst_w; dx++) {
                uint32_t rg = rg_row[dx];
                uint32_t r = ((rg >> 16) + 128u) >> 8;
                uint32_t g = ((rg & 0xFFFFu) + 128u) >> 8;
                uint32_t b = (bc_row[dx] + 128u) >> 8;
                if (r > 255u) r = 255u;
                if (g > 255u) g = 255u;
                if (b > 255u) b = 255u;
                out[dx] = rn_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b);
                rg_row[dx] = 0;
                bc_row[dx] = 0;
            }
        } else {
            for (int dx = 0; dx < dst_w; dx++) {
                uint32_t rg = rg_row[dx];
                uint32_t r = ((rg >> 16) + 128u) >> 8;
                uint32_t g = ((rg & 0xFFFFu) + 128u) >> 8;
                uint32_t b = (bc_row[dx] + 128u) >> 8;
                if (r > 255u) r = 255u;
                if (g > 255u) g = 255u;
                if (b > 255u) b = 255u;
                rn_scaler_put_dst(sc, dx, dy, rn_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b));
                rg_row[dx] = 0;
                bc_row[dx] = 0;
            }
        }
        return;
    }

    /* ---- Extreme-ratio (>= 8:1 thumbnail) box-binning flush ---- */
    if (sc->pure_gray) {
        if (!sc->rotate_cw && (unsigned)(sc->off_y + dy) < (unsigned)sc->buf_h) {
            uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
            for (int dx = 0; dx < dst_w; dx++) {
                uint32_t gc = bc_row[dx];
                if (gc) {
                    uint32_t cnt = gc & 0xFFFu;
                    uint32_t sum = gc >> 12;
                    uint32_t v = (cnt == 1u) ? sum : ((cnt < 256u) ? ((sum * s_rn_rcp16[cnt]) >> 16) : (sum / cnt));
                    if (v > 255u) v = 255u;
                    out[dx] = s_rn_gray565[v];
                    bc_row[dx] = 0;
                }
            }
        } else {
            for (int dx = 0; dx < dst_w; dx++) {
                uint32_t gc = bc_row[dx];
                if (gc) {
                    uint32_t cnt = gc & 0xFFFu;
                    uint32_t sum = gc >> 12;
                    uint32_t v = (cnt == 1u) ? sum : ((cnt < 256u) ? ((sum * s_rn_rcp16[cnt]) >> 16) : (sum / cnt));
                    if (v > 255u) v = 255u;
                    rn_scaler_put_dst(sc, dx, dy, s_rn_gray565[v]);
                    bc_row[dx] = 0;
                }
            }
        }
        return;
    }

    uint32_t *rg_row = sc->acc_rg + slot * sc->dst_w;
    if (!sc->rotate_cw && (unsigned)(sc->off_y + dy) < (unsigned)sc->buf_h) {
        uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
        for (int dx = 0; dx < dst_w; dx++) {
            uint32_t bc = bc_row[dx];
            uint32_t cnt = bc & 0xFFFFu;
            if (cnt) {
                uint32_t rg = rg_row[dx];
                uint32_t r, g, b;
                if (cnt == 1u) {
                    r = rg >> 16; g = rg & 0xFFFFu; b = bc >> 16;
                } else {
                    uint32_t rcp = (cnt < 256u) ? s_rn_rcp16[cnt] : (65536u / cnt);
                    r = ((rg >> 16) * rcp) >> 16;
                    g = ((rg & 0xFFFFu) * rcp) >> 16;
                    b = ((bc >> 16) * rcp) >> 16;
                    if (r > 255u) r = 255u;
                    if (g > 255u) g = 255u;
                    if (b > 255u) b = 255u;
                }
                out[dx] = rn_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b);
                rg_row[dx] = 0;
                bc_row[dx] = 0;
            }
        }
    } else {
        for (int dx = 0; dx < dst_w; dx++) {
            uint32_t bc = bc_row[dx];
            uint32_t cnt = bc & 0xFFFFu;
            if (cnt) {
                uint32_t rg = rg_row[dx];
                uint32_t rcp = (cnt < 256u) ? s_rn_rcp16[cnt] : (65536u / cnt);
                uint32_t r = (cnt == 1u) ? (rg >> 16) : (((rg >> 16) * rcp) >> 16);
                uint32_t g = (cnt == 1u) ? (rg & 0xFFFFu) : (((rg & 0xFFFFu) * rcp) >> 16);
                uint32_t b = (cnt == 1u) ? (bc >> 16) : (((bc >> 16) * rcp) >> 16);
                if (r > 255u) r = 255u;
                if (g > 255u) g = 255u;
                if (b > 255u) b = 255u;
                rn_scaler_put_dst(sc, dx, dy, rn_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b));
                rg_row[dx] = 0;
                bc_row[dx] = 0;
            }
        }
    }
}

static void rn_build_area_table(rn_area_entry_t *tbl, int src_n, int dst_n)
{
    /* Exact telescoping partition of [0, dst_n * 16] into src_n spans:
     * guarantees EVERY destination bin receives exact weight sum == 16! */
    for (int i = 0; i < src_n; i++) {
        uint32_t p0 = (uint32_t)(((uint64_t)i * (uint32_t)dst_n * 16u) / (uint32_t)src_n);
        uint32_t p1 = (uint32_t)(((uint64_t)(i + 1) * (uint32_t)dst_n * 16u) / (uint32_t)src_n);
        if (p1 <= p0) p1 = p0 + 1u;
        uint32_t d0 = p0 >> 4;
        if (d0 >= (uint32_t)dst_n) d0 = (uint32_t)(dst_n - 1);
        uint32_t d1 = (p1 - 1u) >> 4;
        if (d1 <= d0 || d0 + 1u >= (uint32_t)dst_n) {
            tbl[i].d  = (uint16_t)d0;
            tbl[i].w0 = (uint8_t)(p1 - p0);
            tbl[i].w1 = 0;
        } else {
            uint32_t split = (d0 + 1u) << 4;
            tbl[i].d  = (uint16_t)d0;
            tbl[i].w0 = (uint8_t)(split - p0);
            tbl[i].w1 = (uint8_t)(p1 - split);
        }
    }
}

static void rn_scaler_init(rn_scaler_t *sc, uint16_t *out_buf, int buf_w, int buf_h,
                           int src_w, int src_h, bool cover_fill, bool rotate_cw, uint16_t bg565)
{
    rn_img_init_luts();
    memset(sc, 0, sizeof(*sc));
    sc->out_buf   = out_buf;
    sc->buf_w     = buf_w;
    sc->buf_h     = buf_h;
    sc->src_w     = src_w;
    sc->src_h     = src_h;
    sc->rotate_cw = rotate_cw ? 1 : 0;

    int avail_w = rotate_cw ? buf_h : buf_w;
    int avail_h = rotate_cw ? buf_w : buf_h;

    if (cover_fill) {
        sc->dst_w = avail_w;
        sc->dst_h = avail_h;
        sc->off_x = 0;
        sc->off_y = 0;
        if ((int64_t)src_w * avail_h > (int64_t)src_h * avail_w) {
            sc->crop_h = src_h;
            sc->crop_w = (int)((int64_t)src_h * avail_w / avail_h);
            if (sc->crop_w < 1) sc->crop_w = 1;
            sc->crop_x = (src_w - sc->crop_w) / 2;
            sc->crop_y = 0;
        } else {
            sc->crop_w = src_w;
            sc->crop_h = (int)((int64_t)src_w * avail_h / avail_w);
            if (sc->crop_h < 1) sc->crop_h = 1;
            sc->crop_x = 0;
            sc->crop_y = (src_h - sc->crop_h) / 2;
        }
    } else {
        sc->crop_x = 0; sc->crop_y = 0;
        sc->crop_w = src_w; sc->crop_h = src_h;
        if ((int64_t)src_w * avail_h >= (int64_t)src_h * avail_w) {
            sc->dst_w = avail_w;
            sc->dst_h = (int)(((int64_t)src_h * avail_w + src_w / 2) / src_w);
            if (sc->dst_h < 1) sc->dst_h = 1;
            if (sc->dst_h > avail_h) sc->dst_h = avail_h;
        } else {
            sc->dst_h = avail_h;
            sc->dst_w = (int)(((int64_t)src_w * avail_h + src_h / 2) / src_h);
            if (sc->dst_w < 1) sc->dst_w = 1;
            if (sc->dst_w > avail_w) sc->dst_w = avail_w;
        }
        sc->off_x = (avail_w - sc->dst_w) / 2;
        sc->off_y = (avail_h - sc->dst_h) / 2;
    }

    /* Word-aligned clear of ONLY the letterbox margins */
    if (out_buf) {
        if (!rotate_cw && sc->off_x == 0 && sc->dst_w == buf_w) {
            if (sc->off_y > 0)
                rn_fill_u16_fast(out_buf, sc->off_y * buf_w, bg565);
            int bot_y = sc->off_y + sc->dst_h;
            if (bot_y < buf_h)
                rn_fill_u16_fast(out_buf + bot_y * buf_w, (buf_h - bot_y) * buf_w, bg565);
        } else {
            rn_fill_u16_fast(out_buf, buf_w * buf_h, bg565);
        }
    }

    sc->x_step = (uint32_t)((((uint64_t)sc->dst_w << 16) + (uint32_t)sc->crop_w - 1u) / (uint32_t)sc->crop_w);
    sc->y_step = (uint32_t)((((uint64_t)sc->dst_h << 16) + (uint32_t)sc->crop_h - 1u) / (uint32_t)sc->crop_h);
    sc->inv_x  = (uint32_t)(((uint64_t)sc->crop_w << 16) / (uint32_t)sc->dst_w);
    sc->inv_y  = (uint32_t)(((uint64_t)sc->crop_h << 16) / (uint32_t)sc->dst_h);

    /* When source is already within ~1.5% of 1:1 (e.g. 721x1024 -> 720x1023 on 1441x2048 3x zoom!),
     * bypass the 32-row ring accumulator and write directly (~60M insns saved!). */
    bool near_1to1 = (!rotate_cw && sc->crop_w >= sc->dst_w && sc->crop_h >= sc->dst_h &&
                      sc->crop_w * 64 <= sc->dst_w * 65 && sc->crop_h * 64 <= sc->dst_h * 65);
    if (near_1to1) {
        sc->direct_1to1 = 1;
        sc->x_map = (uint16_t *)rn_alloc((uint32_t)sc->crop_w * 2u);
        if (sc->x_map) {
            uint32_t xf = 0;
            int max_dx = sc->dst_w - 1;
            for (int i = 0; i < sc->crop_w; i++, xf += sc->x_step) {
                int dx = (int)(xf >> 16);
                if (dx > max_dx) dx = max_dx;
                sc->x_map[i] = (uint16_t)dx;
            }
        }
        return;
    }

    if (sc->crop_w >= sc->dst_w && sc->crop_h >= sc->dst_h &&
        (sc->crop_w > sc->dst_w || sc->crop_h > sc->dst_h)) {
        uint32_t ring_elems = (uint32_t)sc->dst_w * RN_SCALER_RING_ROWS;
        sc->acc_bc = (uint32_t *)rn_alloc(ring_elems * 4u);
        if (!sc->acc_bc) return;
        memset(sc->acc_bc, 0, ring_elems * 4u);

        /* Exact 4-bit 2D Weighted-Area for all reading ratios (< 8:1):
         * matches Lanczos-3 manga text clarity (MAE ~2.7/255!) with 0 divisions! */
        if (sc->crop_w < sc->dst_w * 8 && sc->crop_h < sc->dst_h * 8) {
            sc->area_x = (rn_area_entry_t *)rn_alloc((uint32_t)sc->crop_w * (uint32_t)sizeof(rn_area_entry_t));
            sc->area_y = (rn_area_entry_t *)rn_alloc((uint32_t)sc->crop_h * (uint32_t)sizeof(rn_area_entry_t));
            if (sc->area_x && sc->area_y) {
                rn_build_area_table(sc->area_x, sc->crop_w, sc->dst_w);
                rn_build_area_table(sc->area_y, sc->crop_h, sc->dst_h);
                sc->ring_base_dy = 0;
                sc->use_acc = 1;
                sc->use_area = 1;
                sc->pure_gray = 1;
                return;
            }
            if (sc->area_x) { rn_free(sc->area_x); sc->area_x = 0; }
            if (sc->area_y) { rn_free(sc->area_y); sc->area_y = 0; }
        }

        sc->x_map = (uint16_t *)rn_alloc((uint32_t)sc->crop_w * 2u);
        if (sc->x_map) {
            uint32_t xf = 0;
            int max_dx = sc->dst_w - 1;
            for (int i = 0; i < sc->crop_w; i++, xf += sc->x_step) {
                int dx = (int)(xf >> 16);
                if (dx > max_dx) dx = max_dx;
                sc->x_map[i] = (uint16_t)dx;
            }
            sc->ring_base_dy = 0;
            sc->use_acc = 1;
            sc->pure_gray = 1;
        } else {
            rn_free(sc->acc_bc);
            sc->acc_bc = 0;
        }
        return;
    }

    /* Smooth streaming 2D bilinear upscaling for low-res sources (e.g. 480x681 -> 720x1022)
     * instead of blocky nearest-neighbor stair-steps! Uses only ~24-52 KB ring RAM. */
    if (!sc->rotate_cw && sc->out_buf && sc->crop_w >= 2 && sc->crop_h >= 2 &&
        sc->crop_w <= 1024 && (sc->crop_w < sc->dst_w || sc->crop_h < sc->dst_h) && sc->buf_w >= 480) {
        uint32_t up_bytes = (uint32_t)RN_SCALER_RING_ROWS * (uint32_t)sc->crop_w * 3u;
        sc->up_rgb = (uint8_t *)rn_alloc(up_bytes);
        sc->up_x   = (rn_bilerp_t *)rn_alloc((uint32_t)sc->dst_w * (uint32_t)sizeof(rn_bilerp_t));
        if (sc->up_rgb && sc->up_x) {
            for (int dx = 0; dx < sc->dst_w; dx++) {
                int64_t pos = ((int64_t)(2 * dx + 1) * sc->crop_w * 32768LL) / sc->dst_w - 32768LL;
                if (pos <= 0) {
                    sc->up_x[dx].i0 = 0;
                    sc->up_x[dx].w1 = 0;
                } else {
                    int i0 = (int)(pos >> 16);
                    if (i0 >= sc->crop_w - 1) {
                        sc->up_x[dx].i0 = (uint16_t)(sc->crop_w - 1);
                        sc->up_x[dx].w1 = 0;
                    } else {
                        sc->up_x[dx].i0 = (uint16_t)i0;
                        sc->up_x[dx].w1 = (uint16_t)((pos >> 8) & 255u);
                    }
                }
            }
            sc->up_next_dy = 0;
            sc->use_bilerp = 1;
        } else {
            if (sc->up_rgb) { rn_free(sc->up_rgb); sc->up_rgb = 0; }
            if (sc->up_x)   { rn_free(sc->up_x);   sc->up_x   = 0; }
        }
    }
}

static RN_HOT_O2 void rn_scaler_flush_bilerp(rn_scaler_t *sc, int max_ready_sy, bool final_flush)
{
    const int cw = sc->crop_w, ch = sc->crop_h, dw = sc->dst_w, dh = sc->dst_h;
    const rn_bilerp_t *bx = sc->up_x;
    const uint32_t row_stride = (uint32_t)cw * 3u;
    while (sc->up_next_dy < dh) {
        int dy = sc->up_next_dy;
        int64_t pos = ((int64_t)(2 * dy + 1) * ch * 32768LL) / dh - 32768LL;
        int sy0 = 0, sy1 = 0;
        uint32_t wy1 = 0;
        if (pos > 0) {
            sy0 = (int)(pos >> 16);
            if (sy0 >= ch - 1) {
                sy0 = ch - 1; sy1 = ch - 1; wy1 = 0;
            } else {
                sy1 = sy0 + 1;
                wy1 = (uint32_t)((pos >> 8) & 255u);
            }
        }
        if (!final_flush && sy1 > max_ready_sy) break;
        if (sy0 > max_ready_sy) sy0 = max_ready_sy;
        if (sy1 > max_ready_sy) sy1 = max_ready_sy;
        if (sy0 < 0) sy0 = 0;
        if (sy1 < 0) sy1 = 0;
        uint32_t wy0 = 256u - wy1;
        const uint8_t *r0 = sc->up_rgb + (uint32_t)(sy0 & (RN_SCALER_RING_ROWS - 1)) * row_stride;
        const uint8_t *r1 = sc->up_rgb + (uint32_t)(sy1 & (RN_SCALER_RING_ROWS - 1)) * row_stride;
        uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
        for (int dx = 0; dx < dw; dx++) {
            uint32_t off0 = (uint32_t)bx[dx].i0 * 3u;
            uint32_t wx1  = bx[dx].w1;
            if (!wx1) {
                uint32_t r = (r0[off0 + 0] * wy0 + r1[off0 + 0] * wy1 + 128u) >> 8;
                uint32_t g = (r0[off0 + 1] * wy0 + r1[off0 + 1] * wy1 + 128u) >> 8;
                uint32_t b = (r0[off0 + 2] * wy0 + r1[off0 + 2] * wy1 + 128u) >> 8;
                out[dx] = rn_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b);
            } else {
                uint32_t wx0 = 256u - wx1;
                uint32_t off1 = off0 + 3u;
                uint32_t rr0 = r0[off0 + 0] * wx0 + r0[off1 + 0] * wx1;
                uint32_t rr1 = r1[off0 + 0] * wx0 + r1[off1 + 0] * wx1;
                uint32_t gg0 = r0[off0 + 1] * wx0 + r0[off1 + 1] * wx1;
                uint32_t gg1 = r1[off0 + 1] * wx0 + r1[off1 + 1] * wx1;
                uint32_t bb0 = r0[off0 + 2] * wx0 + r0[off1 + 2] * wx1;
                uint32_t bb1 = r1[off0 + 2] * wx0 + r1[off1 + 2] * wx1;
                uint32_t r = (rr0 * wy0 + rr1 * wy1 + 32768u) >> 16;
                uint32_t g = (gg0 * wy0 + gg1 * wy1 + 32768u) >> 16;
                uint32_t b = (bb0 * wy0 + bb1 * wy1 + 32768u) >> 16;
                out[dx] = rn_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b);
            }
        }
        sc->up_next_dy++;
    }
}

static void rn_scaler_feed_gray_rect(rn_scaler_t *sc, int sx0, int sy0, int sw, int sh,
                                     int stride, const uint8_t *gray);

static RN_HOT_O2 void rn_scaler_feed_rect(rn_scaler_t *sc, int sx0, int sy0, int sw, int sh, const uint8_t *rgb)
{
    if (sc->out_gray8) {
        if (sc->color_abort) return;
        for (int ly = 0; ly < sh; ly++) {
            const uint8_t *p = rgb + ly * sw * 3;
            int lim = sw < 4096 ? sw : 4096;
            for (int lx = 0; lx < lim; lx++, p += 3) {
                int r = p[0], g = p[1], b = p[2];
                if ((lx & 3) == 0) {
                    int dr = r - g; if (dr < 0) dr = -dr;
                    int db = b - g; if (db < 0) db = -db;
                    if (dr > 16 || db > 16) {
                        if (++sc->color_hits > 1200u) { sc->color_abort = 1; return; }
                    }
                }
                s_rn_png_luma[lx] = (uint8_t)((r + (g << 1) + b + 2) >> 2);
            }
            rn_scaler_feed_gray_rect(sc, sx0, sy0 + ly, lim, 1, lim, s_rn_png_luma);
        }
        return;
    }
    if (sc->use_acc) {
        if (sc->pure_gray) rn_scaler_promote_to_rgb(sc);
        if (!sc->acc_rg) return;

        int lx_start = sc->crop_x - sx0;
        if (lx_start < 0) lx_start = 0;
        int lx_end = (sc->crop_x + sc->crop_w) - sx0;
        if (lx_end > sw) lx_end = sw;
        if (lx_start >= lx_end) return;

        if (sc->use_area) {
            const rn_area_entry_t *ax_base = sc->area_x + (sx0 - sc->crop_x);
            const rn_area_entry_t *ay_tbl  = sc->area_y;
            for (int ly = 0; ly < sh; ly++) {
                int sy = sy0 + ly - sc->crop_y;
                if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
                rn_area_entry_t ay = ay_tbl[sy];
                int dy = ay.d;
                uint32_t wy0 = ay.w0, wy1 = ay.w1;
                int max_dy = wy1 ? (dy + 1) : dy;
                while (max_dy >= sc->ring_base_dy + RN_SCALER_RING_ROWS) {
                    rn_scaler_flush_row(sc, sc->ring_base_dy);
                    sc->ring_base_dy++;
                }
                if (dy < sc->ring_base_dy) continue;
                int slot0 = dy & (RN_SCALER_RING_ROWS - 1);
                uint32_t *rg0 = sc->acc_rg + slot0 * sc->dst_w;
                uint32_t *bc0 = sc->acc_bc + slot0 * sc->dst_w;
                uint32_t *rg1 = wy1 ? (sc->acc_rg + ((dy + 1) & (RN_SCALER_RING_ROWS - 1)) * sc->dst_w) : NULL;
                uint32_t *bc1 = wy1 ? (sc->acc_bc + ((dy + 1) & (RN_SCALER_RING_ROWS - 1)) * sc->dst_w) : NULL;

                /* Chunk horizontally in <=16-px spans (only 160 B stack -> safe for 1584px PNGs!) */
                for (int c0 = lx_start; c0 < lx_end; c0 += 16) {
                    int c1 = c0 + 16;
                    if (c1 > lx_end) c1 = lx_end;
                    int d0 = ax_base[c0].d;
                    rn_area_entry_t last_ax = ax_base[c1 - 1];
                    int hlen = (last_ax.d + (last_ax.w1 ? 1 : 0)) - d0 + 1;
                    uint32_t hrg[20], hb[20];
                    for (int k = 0; k < hlen; k++) { hrg[k] = 0; hb[k] = 0; }
                    const uint8_t *p = rgb + (ly * sw + c0) * 3;
                    for (int lx = c0; lx < c1; lx++, p += 3) {
                        rn_area_entry_t ax = ax_base[lx];
                        int rel = ax.d - d0;
                        uint32_t r = p[0], g = p[1], b = p[2];
                        uint32_t w0 = ax.w0;
                        hrg[rel] += ((r * w0) << 16) | (g * w0);
                        hb[rel]  += b * w0;
                        if (ax.w1) {
                            uint32_t w1 = ax.w1;
                            hrg[rel + 1] += ((r * w1) << 16) | (g * w1);
                            hb[rel + 1]  += b * w1;
                        }
                    }
                    for (int k = 0; k < hlen; k++) {
                        uint32_t rg = hrg[k], bv = hb[k];
                        uint32_t r = rg >> 16, g = rg & 0xFFFFu;
                        rg0[d0 + k] += ((r * wy0) << 16) | (g * wy0);
                        bc0[d0 + k] += bv * wy0;
                        if (wy1) {
                            rg1[d0 + k] += ((r * wy1) << 16) | (g * wy1);
                            bc1[d0 + k] += bv * wy1;
                        }
                    }
                }
            }
            return;
        }

        const uint16_t *xm = sc->x_map + (sx0 - sc->crop_x);
        uint32_t y_step = sc->y_step;
        int max_dy = sc->dst_h - 1;

        for (int ly = 0; ly < sh; ly++) {
            int sy = sy0 + ly - sc->crop_y;
            if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
            int dy = (int)(((uint32_t)sy * y_step) >> 16);
            if (dy > max_dy) dy = max_dy;
            while (dy >= sc->ring_base_dy + RN_SCALER_RING_ROWS) {
                rn_scaler_flush_row(sc, sc->ring_base_dy);
                sc->ring_base_dy++;
            }
            if (dy < sc->ring_base_dy) continue;
            int slot = dy & (RN_SCALER_RING_ROWS - 1);
            const uint8_t *p = rgb + (ly * sw + lx_start) * 3;
            uint32_t *rg_row = sc->acc_rg + slot * sc->dst_w;
            uint32_t *bc_row = sc->acc_bc + slot * sc->dst_w;
            for (int lx = lx_start; lx < lx_end; lx++, p += 3) {
                int dx = xm[lx];
                uint32_t bc = bc_row[dx];
                if ((bc & 0xFFFFu) < 250u) {
                    rg_row[dx] += ((uint32_t)p[0] << 16) | (uint32_t)p[1];
                    bc_row[dx]  = bc + (((uint32_t)p[2] << 16) | 1u);
                }
            }
        }
    } else if (sc->direct_1to1 && sc->x_map) {
        int lx_start = sc->crop_x - sx0;
        if (lx_start < 0) lx_start = 0;
        int lx_end = (sc->crop_x + sc->crop_w) - sx0;
        if (lx_end > sw) lx_end = sw;
        if (lx_start >= lx_end) return;
        const uint16_t *xm = sc->x_map + (sx0 - sc->crop_x);
        uint32_t y_step = sc->y_step;
        int max_dy = sc->dst_h - 1;
        for (int ly = 0; ly < sh; ly++) {
            int sy = sy0 + ly - sc->crop_y;
            if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
            int dy = (int)(((uint32_t)sy * y_step) >> 16);
            if (dy > max_dy) dy = max_dy;
            uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
            const uint8_t *p = rgb + (ly * sw + lx_start) * 3;
            for (int lx = lx_start; lx < lx_end; lx++, p += 3)
                out[xm[lx]] = rn_rgb565(p[0], p[1], p[2]);
        }
    } else if (sc->use_bilerp) {
        int lx_start = sc->crop_x - sx0;
        if (lx_start < 0) lx_start = 0;
        int lx_end = (sc->crop_x + sc->crop_w) - sx0;
        if (lx_end > sw) lx_end = sw;
        if (lx_start < lx_end) {
            int dst_x0 = sx0 + lx_start - sc->crop_x;
            int copy_px = lx_end - lx_start;
            uint32_t row_stride = (uint32_t)sc->crop_w * 3u;
            for (int ly = 0; ly < sh; ly++) {
                int sy = sy0 + ly - sc->crop_y;
                if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
                uint8_t *dst = sc->up_rgb + (uint32_t)(sy & (RN_SCALER_RING_ROWS - 1)) * row_stride + (uint32_t)dst_x0 * 3u;
                memcpy(dst, rgb + ((uint32_t)ly * (uint32_t)sw + (uint32_t)lx_start) * 3u, (size_t)copy_px * 3u);
            }
        }
        if (sx0 + sw >= sc->crop_x + sc->crop_w) {
            int last_sy = sy0 + sh - 1 - sc->crop_y;
            if (last_sy >= sc->crop_h) last_sy = sc->crop_h - 1;
            if (last_sy >= 0) rn_scaler_flush_bilerp(sc, last_sy, false);
        }
    } else {
        int cy1 = sy0 + sh - sc->crop_y;
        int cx1 = sx0 + sw - sc->crop_x;
        if (cy1 <= 0 || cx1 <= 0) return;
        int cy0 = sy0 > sc->crop_y ? (sy0 - sc->crop_y) : 0;
        int cx0 = sx0 > sc->crop_x ? (sx0 - sc->crop_x) : 0;
        int dy0 = (int)(((uint32_t)cy0 * sc->y_step) >> 16) - 1;
        int dy1 = (int)(((uint32_t)cy1 * sc->y_step) >> 16) + 2;
        int dx0 = (int)(((uint32_t)cx0 * sc->x_step) >> 16) - 1;
        int dx1 = (int)(((uint32_t)cx1 * sc->x_step) >> 16) + 2;
        if (dy0 < 0) dy0 = 0;
        if (dy1 > sc->dst_h) dy1 = sc->dst_h;
        if (dx0 < 0) dx0 = 0;
        if (dx1 > sc->dst_w) dx1 = sc->dst_w;
        if (dx0 >= dx1 || dy0 >= dy1) return;

        uint32_t inv_x = sc->inv_x;
        uint32_t inv_y = sc->inv_y;

        for (int dy = dy0; dy < dy1; dy++) {
            int sy = sc->crop_y + (int)(((uint32_t)dy * inv_y) >> 16) - sy0;
            if ((unsigned)sy >= (unsigned)sh) continue;
            const uint8_t *row = rgb + sy * sw * 3;
            uint32_t sx_fp = (uint32_t)dx0 * inv_x;
            if (!sc->rotate_cw && (unsigned)(sc->off_y + dy) < (unsigned)sc->buf_h) {
                uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
                for (int dx = dx0; dx < dx1; dx++, sx_fp += inv_x) {
                    int sx = sc->crop_x + (int)(sx_fp >> 16) - sx0;
                    if ((unsigned)sx < (unsigned)sw)
                        out[dx] = rn_rgb565(row[sx*3+0], row[sx*3+1], row[sx*3+2]);
                }
            } else {
                for (int dx = dx0; dx < dx1; dx++, sx_fp += inv_x) {
                    int sx = sc->crop_x + (int)(sx_fp >> 16) - sx0;
                    if ((unsigned)sx < (unsigned)sw)
                        rn_scaler_put_dst(sc, dx, dy, rn_rgb565(row[sx*3+0], row[sx*3+1], row[sx*3+2]));
                }
            }
        }
    }
}

/* Monochrome ultra-fast path: exact 4-bit 2D Weighted-Area (single-word pure gray!)
 * or direct LUT write on 1:1 zoom! */
static RN_HOT_O2 void rn_scaler_feed_gray_rect(rn_scaler_t *sc, int sx0, int sy0, int sw, int sh,
                                               int stride, const uint8_t *gray)
{
    if (sc->use_acc) {
        int lx_start = sc->crop_x - sx0;
        if (lx_start < 0) lx_start = 0;
        int lx_end = (sc->crop_x + sc->crop_w) - sx0;
        if (lx_end > sw) lx_end = sw;
        if (lx_start >= lx_end) return;

        if (sc->use_area) {
            const rn_area_entry_t *ax_base = sc->area_x + (sx0 - sc->crop_x);
            const rn_area_entry_t *ay_tbl  = sc->area_y;
            if (sc->pure_gray) {
                for (int ly = 0; ly < sh; ly++) {
                    int sy = sy0 + ly - sc->crop_y;
                    if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
                    rn_area_entry_t ay = ay_tbl[sy];
                    int dy = ay.d;
                    uint32_t wy0 = ay.w0, wy1 = ay.w1;
                    int max_dy = wy1 ? (dy + 1) : dy;
                    while (max_dy >= sc->ring_base_dy + RN_SCALER_RING_ROWS) {
                        rn_scaler_flush_row(sc, sc->ring_base_dy);
                        sc->ring_base_dy++;
                    }
                    if (dy < sc->ring_base_dy) continue;
                    uint32_t *acc0 = sc->acc_bc + (dy & (RN_SCALER_RING_ROWS - 1)) * sc->dst_w;
                    uint32_t *acc1 = wy1 ? (sc->acc_bc + ((dy + 1) & (RN_SCALER_RING_ROWS - 1)) * sc->dst_w) : NULL;

                    for (int c0 = lx_start; c0 < lx_end; c0 += 16) {
                        int c1 = c0 + 16;
                        if (c1 > lx_end) c1 = lx_end;
                        int d0 = ax_base[c0].d;
                        rn_area_entry_t last_ax = ax_base[c1 - 1];
                        int hlen = (last_ax.d + (last_ax.w1 ? 1 : 0)) - d0 + 1;
                        uint16_t hsum[20];
                        uint32_t *hz = (uint32_t *)hsum;
                        for (int k = 0; k < ((hlen + 1) >> 1); k++) hz[k] = 0;
                        const uint8_t *p = gray + ly * stride + c0;
                        for (int lx = c0; lx < c1; lx++, p++) {
                            rn_area_entry_t ax = ax_base[lx];
                            uint32_t v = *p;
                            int rel = ax.d - d0;
                            hsum[rel] += (uint16_t)(v * ax.w0);
                            if (ax.w1) hsum[rel + 1] += (uint16_t)(v * ax.w1);
                        }
                        uint32_t *a0 = acc0 + d0;
                        if (wy1) {
                            uint32_t *a1 = acc1 + d0;
                            for (int k = 0; k < hlen; k++) {
                                uint32_t hs = hsum[k];
                                a0[k] += hs * wy0;
                                a1[k] += hs * wy1;
                            }
                        } else {
                            for (int k = 0; k < hlen; k++)
                                a0[k] += (uint32_t)hsum[k] * wy0;
                        }
                    }
                }
                return;
            }

            /* Promoted RGB mode receiving a neutral-gray MCU */
            for (int ly = 0; ly < sh; ly++) {
                int sy = sy0 + ly - sc->crop_y;
                if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
                rn_area_entry_t ay = ay_tbl[sy];
                int dy = ay.d;
                uint32_t wy0 = ay.w0, wy1 = ay.w1;
                int max_dy = wy1 ? (dy + 1) : dy;
                while (max_dy >= sc->ring_base_dy + RN_SCALER_RING_ROWS) {
                    rn_scaler_flush_row(sc, sc->ring_base_dy);
                    sc->ring_base_dy++;
                }
                if (dy < sc->ring_base_dy) continue;
                int slot0 = dy & (RN_SCALER_RING_ROWS - 1);
                uint32_t *rg0 = sc->acc_rg + slot0 * sc->dst_w;
                uint32_t *bc0 = sc->acc_bc + slot0 * sc->dst_w;
                uint32_t *rg1 = wy1 ? (sc->acc_rg + ((dy + 1) & (RN_SCALER_RING_ROWS - 1)) * sc->dst_w) : NULL;
                uint32_t *bc1 = wy1 ? (sc->acc_bc + ((dy + 1) & (RN_SCALER_RING_ROWS - 1)) * sc->dst_w) : NULL;

                for (int c0 = lx_start; c0 < lx_end; c0 += 16) {
                    int c1 = c0 + 16;
                    if (c1 > lx_end) c1 = lx_end;
                    int d0 = ax_base[c0].d;
                    rn_area_entry_t last_ax = ax_base[c1 - 1];
                    int hlen = (last_ax.d + (last_ax.w1 ? 1 : 0)) - d0 + 1;
                    uint16_t hsum[20];
                    for (int k = 0; k < hlen; k++) hsum[k] = 0;
                    const uint8_t *p = gray + ly * stride + c0;
                    for (int lx = c0; lx < c1; lx++, p++) {
                        rn_area_entry_t ax = ax_base[lx];
                        uint32_t v = *p;
                        int rel = ax.d - d0;
                        hsum[rel] += (uint16_t)(v * ax.w0);
                        if (ax.w1) hsum[rel + 1] += (uint16_t)(v * ax.w1);
                    }
                    for (int k = 0; k < hlen; k++) {
                        uint32_t s0 = (uint32_t)hsum[k] * wy0;
                        rg0[d0 + k] += (s0 << 16) | s0;
                        bc0[d0 + k] += s0;
                        if (wy1) {
                            uint32_t s1 = (uint32_t)hsum[k] * wy1;
                            rg1[d0 + k] += (s1 << 16) | s1;
                            bc1[d0 + k] += s1;
                        }
                    }
                }
            }
            return;
        }

        const uint16_t *xm = sc->x_map + (sx0 - sc->crop_x);
        uint32_t y_step = sc->y_step;
        int max_dy = sc->dst_h - 1;

        if (sc->pure_gray) {
            for (int ly = 0; ly < sh; ly++) {
                int sy = sy0 + ly - sc->crop_y;
                if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
                int dy = (int)(((uint32_t)sy * y_step) >> 16);
                if (dy > max_dy) dy = max_dy;
                while (dy >= sc->ring_base_dy + RN_SCALER_RING_ROWS) {
                    rn_scaler_flush_row(sc, sc->ring_base_dy);
                    sc->ring_base_dy++;
                }
                if (dy < sc->ring_base_dy) continue;
                int slot = dy & (RN_SCALER_RING_ROWS - 1);
                const uint8_t *p = gray + ly * stride + lx_start;
                uint32_t *acc = sc->acc_bc + slot * sc->dst_w;
                for (int lx = lx_start; lx < lx_end; lx++, p++) {
                    acc[xm[lx]] += ((uint32_t)(*p) << 12) | 1u;
                }
            }
            return;
        }

        for (int ly = 0; ly < sh; ly++) {
            int sy = sy0 + ly - sc->crop_y;
            if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
            int dy = (int)(((uint32_t)sy * y_step) >> 16);
            if (dy > max_dy) dy = max_dy;
            while (dy >= sc->ring_base_dy + RN_SCALER_RING_ROWS) {
                rn_scaler_flush_row(sc, sc->ring_base_dy);
                sc->ring_base_dy++;
            }
            if (dy < sc->ring_base_dy) continue;
            int slot = dy & (RN_SCALER_RING_ROWS - 1);
            const uint8_t *p = gray + ly * stride + lx_start;
            uint32_t *rg_row = sc->acc_rg + slot * sc->dst_w;
            uint32_t *bc_row = sc->acc_bc + slot * sc->dst_w;
            for (int lx = lx_start; lx < lx_end; lx++, p++) {
                int dx = xm[lx];
                uint32_t bc = bc_row[dx];
                if ((bc & 0xFFFFu) < 250u) {
                    uint32_t v = *p;
                    uint32_t v16 = v << 16;
                    rg_row[dx] += v16 | v;
                    bc_row[dx]  = bc + (v16 | 1u);
                }
            }
        }
    } else if (sc->direct_1to1 && sc->x_map) {
        int lx_start = sc->crop_x - sx0;
        if (lx_start < 0) lx_start = 0;
        int lx_end = (sc->crop_x + sc->crop_w) - sx0;
        if (lx_end > sw) lx_end = sw;
        if (lx_start >= lx_end) return;
        const uint16_t *xm = sc->x_map + (sx0 - sc->crop_x);
        uint32_t y_step = sc->y_step;
        int max_dy = sc->dst_h - 1;
        for (int ly = 0; ly < sh; ly++) {
            int sy = sy0 + ly - sc->crop_y;
            if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
            int dy = (int)(((uint32_t)sy * y_step) >> 16);
            if (dy > max_dy) dy = max_dy;
            uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
            const uint8_t *p = gray + ly * stride + lx_start;
            for (int lx = lx_start; lx < lx_end; lx++, p++)
                out[xm[lx]] = s_rn_gray565[*p];
        }
    } else if (sc->use_bilerp) {
        int lx_start = sc->crop_x - sx0;
        if (lx_start < 0) lx_start = 0;
        int lx_end = (sc->crop_x + sc->crop_w) - sx0;
        if (lx_end > sw) lx_end = sw;
        if (lx_start < lx_end) {
            int dst_x0 = sx0 + lx_start - sc->crop_x;
            int copy_px = lx_end - lx_start;
            uint32_t row_stride = (uint32_t)sc->crop_w * 3u;
            for (int ly = 0; ly < sh; ly++) {
                int sy = sy0 + ly - sc->crop_y;
                if ((unsigned)sy >= (unsigned)sc->crop_h) continue;
                uint8_t *dst = sc->up_rgb + (uint32_t)(sy & (RN_SCALER_RING_ROWS - 1)) * row_stride + (uint32_t)dst_x0 * 3u;
                const uint8_t *src = gray + ly * stride + lx_start;
                for (int k = 0; k < copy_px; k++) {
                    uint8_t v = src[k];
                    dst[0] = v; dst[1] = v; dst[2] = v;
                    dst += 3;
                }
            }
        }
        if (sx0 + sw >= sc->crop_x + sc->crop_w) {
            int last_sy = sy0 + sh - 1 - sc->crop_y;
            if (last_sy >= sc->crop_h) last_sy = sc->crop_h - 1;
            if (last_sy >= 0) rn_scaler_flush_bilerp(sc, last_sy, false);
        }
    } else {
        int cy1 = sy0 + sh - sc->crop_y;
        int cx1 = sx0 + sw - sc->crop_x;
        if (cy1 <= 0 || cx1 <= 0) return;
        int cy0 = sy0 > sc->crop_y ? (sy0 - sc->crop_y) : 0;
        int cx0 = sx0 > sc->crop_x ? (sx0 - sc->crop_x) : 0;
        int dy0 = (int)(((uint32_t)cy0 * sc->y_step) >> 16) - 1;
        int dy1 = (int)(((uint32_t)cy1 * sc->y_step) >> 16) + 2;
        int dx0 = (int)(((uint32_t)cx0 * sc->x_step) >> 16) - 1;
        int dx1 = (int)(((uint32_t)cx1 * sc->x_step) >> 16) + 2;
        if (dy0 < 0) dy0 = 0;
        if (dy1 > sc->dst_h) dy1 = sc->dst_h;
        if (dx0 < 0) dx0 = 0;
        if (dx1 > sc->dst_w) dx1 = sc->dst_w;
        if (dx0 >= dx1 || dy0 >= dy1) return;

        uint32_t inv_x = sc->inv_x;
        uint32_t inv_y = sc->inv_y;

        for (int dy = dy0; dy < dy1; dy++) {
            int sy = sc->crop_y + (int)(((uint32_t)dy * inv_y) >> 16) - sy0;
            if ((unsigned)sy >= (unsigned)sh) continue;
            const uint8_t *row = gray + sy * stride;
            uint32_t sx_fp = (uint32_t)dx0 * inv_x;
            if (!sc->rotate_cw && (unsigned)(sc->off_y + dy) < (unsigned)sc->buf_h) {
                uint16_t *out = sc->out_buf + (sc->off_y + dy) * sc->buf_w + sc->off_x;
                for (int dx = dx0; dx < dx1; dx++, sx_fp += inv_x) {
                    int sx = sc->crop_x + (int)(sx_fp >> 16) - sx0;
                    if ((unsigned)sx < (unsigned)sw)
                        out[dx] = s_rn_gray565[row[sx]];
                }
            } else {
                for (int dx = dx0; dx < dx1; dx++, sx_fp += inv_x) {
                    int sx = sc->crop_x + (int)(sx_fp >> 16) - sx0;
                    if ((unsigned)sx < (unsigned)sw)
                        rn_scaler_put_dst(sc, dx, dy, s_rn_gray565[row[sx]]);
                }
            }
        }
    }
}

static void rn_scaler_finish(rn_scaler_t *sc)
{
    if (sc->use_acc && !sc->color_abort) {
        int end_dy = sc->ring_base_dy + RN_SCALER_RING_ROWS;
        if (end_dy > sc->dst_h) end_dy = sc->dst_h;
        for (int dy = sc->ring_base_dy; dy < end_dy; dy++) {
            rn_scaler_flush_row(sc, dy);
        }
    } else if (sc->use_bilerp && !sc->color_abort) {
        rn_scaler_flush_bilerp(sc, sc->crop_h - 1, true);
    }
    /* Restore Lanczos-grade ink crispness after Area4 downscale or Bilinear upscale on zoom views */
    if (!sc->color_abort && !sc->rotate_cw && sc->buf_w >= 720) {
        if (sc->use_area) {
            if (sc->out_gray8)
                rn_unsharp_gray8(sc->out_gray8, sc->buf_w, sc->off_x, sc->off_y, sc->dst_w, sc->dst_h, 12);
            else if (sc->out_buf)
                rn_unsharp_rgb565(sc->out_buf, sc->buf_w, sc->off_x, sc->off_y, sc->dst_w, sc->dst_h, 12);
        } else if (sc->use_bilerp && sc->out_buf) {
            rn_unsharp_rgb565(sc->out_buf, sc->buf_w, sc->off_x, sc->off_y, sc->dst_w, sc->dst_h, 8);
        }
    }
    if (sc->acc_rg) { rn_free(sc->acc_rg); sc->acc_rg = 0; }
    if (sc->acc_bc) { rn_free(sc->acc_bc); sc->acc_bc = 0; }
    if (sc->x_map)  { rn_free(sc->x_map);  sc->x_map  = 0; }
    if (sc->area_x) { rn_free(sc->area_x); sc->area_x = 0; }
    if (sc->area_y) { rn_free(sc->area_y); sc->area_y = 0; }
    if (sc->up_rgb) { rn_free(sc->up_rgb); sc->up_rgb = 0; }
    if (sc->up_x)   { rn_free(sc->up_x);   sc->up_x   = 0; }
    sc->use_acc = 0;
    sc->use_area = 0;
    sc->use_bilerp = 0;
    sc->direct_1to1 = 0;
}

static void rn_scaler_abort(rn_scaler_t *sc)
{
    if (sc->acc_rg) { rn_free(sc->acc_rg); sc->acc_rg = 0; }
    if (sc->acc_bc) { rn_free(sc->acc_bc); sc->acc_bc = 0; }
    if (sc->x_map)  { rn_free(sc->x_map);  sc->x_map  = 0; }
    if (sc->area_x) { rn_free(sc->area_x); sc->area_x = 0; }
    if (sc->area_y) { rn_free(sc->area_y); sc->area_y = 0; }
    if (sc->up_rgb) { rn_free(sc->up_rgb); sc->up_rgb = 0; }
    if (sc->up_x)   { rn_free(sc->up_x);   sc->up_x   = 0; }
    sc->use_acc = 0;
    sc->use_area = 0;
    sc->use_bilerp = 0;
    sc->direct_1to1 = 0;
}

static void rn_jpg_cb(void *user, int x, int y, int w, int h, const uint8_t *rgb)
{
    rn_scaler_feed_rect((rn_scaler_t *)user, x, y, w, h, rgb);
}

static void rn_jpg_gray_cb(void *user, int x, int y, int w, int h, int stride, const uint8_t *gray)
{
    rn_scaler_feed_gray_rect((rn_scaler_t *)user, x, y, w, h, stride, gray);
}

static bool rn_png_cb(void *user, int y, int w, const uint8_t *rgb)
{
    rn_scaler_t *sc = (rn_scaler_t *)user;
    rn_scaler_feed_rect(sc, 0, y, w, 1, rgb);
    return !sc->color_abort;
}

static int rn_jpg_pick_scale(int orig_w, int orig_h, int buf_w, int buf_h,
                             bool cover_fill, bool rotate_cw)
{
    int avail_w = rotate_cw ? buf_h : buf_w;
    int avail_h = rotate_cw ? buf_w : buf_h;
    int req_w = avail_w, req_h = avail_h;
    if (!cover_fill && orig_w > 0 && orig_h > 0) {
        if ((int64_t)orig_w * avail_h >= (int64_t)orig_h * avail_w) {
            req_w = avail_w;
            req_h = (int)(((int64_t)orig_h * avail_w + orig_w / 2) / orig_w);
        } else {
            req_h = avail_h;
            req_w = (int)(((int64_t)orig_w * avail_h + orig_h / 2) / orig_h);
        }
        if (req_w < 1) req_w = 1;
        if (req_h < 1) req_h = 1;
    }
    /* NEVER shrink JPEG below target viewport resolution!
     * - 1441x2048 @ 720x1080 zoom -> scale=1 (721x1024 >= 720x1023, blazing 1:1!)
     * - 1127x1600 @ 720x1080 zoom -> scale=0 (1127x1600 -> exact 2D Weighted-Area 720x1022!) */
    int scale = 0;
    while (scale < 3 && (orig_w >> (scale + 1)) >= req_w && (orig_h >> (scale + 1)) >= req_h) {
        scale++;
    }
    /* Fit reading: keep crisp 4x4 analytical IDCT (scale=1) instead of 1/4! */
    if (!cover_fill && scale == 2) scale = 1;
    return scale;
}

/* Cooperative heap-allocated JPEG decode job (used for non-blocking prefetch,
 * touch-preemptible foreground fit decode, AND touch-preemptible 3x HD zoom!). */
typedef struct {
    rn_file_t    file;
    rn_jpg_dec_t dec;
    rn_scaler_t  sc;
    int          page;
    int          slot;
    uint8_t      is_bg;
    uint8_t      is_zoom;
    uint8_t      active;
} rn_jpg_job_t;

static void rn_jpg_job_close(rn_jpg_job_t *job)
{
    if (!job) return;
    if (job->active) {
        rn_scaler_abort(&job->sc);
        rn_file_close(&job->file);
        job->active = 0;
    }
}

static bool rn_jpg_job_start(rn_jpg_job_t *job, const char *path, uint16_t *out_buf,
                             int buf_w, int buf_h, bool rotate_cw, uint16_t bg565,
                             int page, int slot, bool is_bg, bool is_zoom)
{
    rn_jpg_job_close(job);
    memset(job, 0, sizeof(*job));
    if (!rn_file_open(&job->file, path)) return false;
    uint8_t magic[4] = { 0, 0, 0, 0 };
    if (rn_file_read(&job->file, magic, 4) < 4 || magic[0] != 0xFF || magic[1] != 0xD8) {
        rn_file_close(&job->file);
        return false;
    }
    if (!rn_jpg_prepare(&job->dec, &job->file)) {
        rn_file_close(&job->file);
        return false;
    }
    int scale = rn_jpg_pick_scale(job->dec.width, job->dec.height, buf_w, buf_h, false, rotate_cw);
    int sw = (job->dec.width  + (1 << scale) - 1) >> scale;
    int sh = (job->dec.height + (1 << scale) - 1) >> scale;
    rn_scaler_init(&job->sc, out_buf, buf_w, buf_h, sw, sh, false, rotate_cw, bg565);
    rn_jpg_begin(&job->dec, scale);
    job->page    = page;
    job->slot    = slot;
    job->is_bg   = is_bg ? 1 : 0;
    job->is_zoom = is_zoom ? 1 : 0;
    job->active  = 1;
    return true;
}

static int rn_jpg_job_step(rn_jpg_job_t *job, int max_rows, rn_jpg_yield_fn_t should_yield)
{
    if (!job || !job->active) return -1;
    int rc = rn_jpg_step(&job->dec, max_rows, rn_jpg_cb, rn_jpg_gray_cb, &job->sc, should_yield);
    if (rc == 0) return 0;
    if (rc == 1) {
        rn_scaler_finish(&job->sc);
        rn_file_close(&job->file);
        job->active = 0;
        return 1;
    }
    rn_jpg_job_close(job);
    return -1;
}

static bool rn_decode_image_rgb565(const char *path, uint16_t *out_buf, int buf_w, int buf_h,
                                   bool cover_fill, bool rotate_cw, uint16_t bg565,
                                   int *orig_w_out, int *orig_h_out)
{
    rn_file_t f;
    if (!rn_file_open(&f, path)) return false;

    uint8_t magic[8];
    memset(magic, 0, sizeof(magic));
    if (rn_file_read(&f, magic, 8) < 4) { rn_file_close(&f); return false; }

    bool ok = false;
    if (magic[0] == 0xFF && magic[1] == 0xD8) {
        rn_jpg_dec_t *dec = (rn_jpg_dec_t *)rn_alloc((uint32_t)sizeof(rn_jpg_dec_t));
        if (dec) {
            if (rn_jpg_prepare(dec, &f)) {
                if (orig_w_out) *orig_w_out = dec->width;
                if (orig_h_out) *orig_h_out = dec->height;
                int scale = rn_jpg_pick_scale(dec->width, dec->height, buf_w, buf_h, cover_fill, rotate_cw);
                int sw = (dec->width  + (1 << scale) - 1) >> scale;
                int sh = (dec->height + (1 << scale) - 1) >> scale;
                rn_scaler_t sc;
                rn_scaler_init(&sc, out_buf, buf_w, buf_h, sw, sh, cover_fill, rotate_cw, bg565);
                ok = rn_jpg_decode_ex(dec, scale, rn_jpg_cb, rn_jpg_gray_cb, &sc);
                rn_scaler_finish(&sc);
            }
            rn_free(dec);
        }
    } else if (magic[0] == 0x89 && magic[1] == 0x50 && magic[2] == 0x4E && magic[3] == 0x47) {
        rn_png_dec_t *dec = (rn_png_dec_t *)rn_alloc((uint32_t)sizeof(rn_png_dec_t));
        if (dec) {
            if (rn_png_prepare(dec, &f)) {
                if (orig_w_out) *orig_w_out = dec->width;
                if (orig_h_out) *orig_h_out = dec->height;
                rn_scaler_t sc;
                rn_scaler_init(&sc, out_buf, buf_w, buf_h, dec->width, dec->height,
                               cover_fill, rotate_cw, bg565);
                ok = rn_png_decode(dec, rn_png_cb, &sc);
                rn_scaler_finish(&sc);
            }
            rn_free(dec);
        }
    }

    rn_file_close(&f);
    return ok;
}

/* Parse EXIF Orientation tag (0x0112) from a JPEG APP1 payload ("Exif\0\0" + TIFF header).
 * Returns true if orientation is 5..8 (90°/270° rotated so visual width & height swap). */
static inline bool rn_exif_swaps_wh(const uint8_t *p, uint32_t len)
{
    if (!p || len < 20u) return false;
    if (p[0] != 'E' || p[1] != 'x' || p[2] != 'i' || p[3] != 'f' || p[4] != 0 || p[5] != 0)
        return false;
    const uint8_t *t = p + 6;
    uint32_t tlen = len - 6u;
    bool le = (t[0] == 'I' && t[1] == 'I');
    bool be = (t[0] == 'M' && t[1] == 'M');
    if (!le && !be) return false;
    uint16_t magic = le ? (uint16_t)((uint16_t)t[2] | ((uint16_t)t[3] << 8))
                        : (uint16_t)(((uint16_t)t[2] << 8) | t[3]);
    if (magic != 42u) return false;
    uint32_t ifd0 = le ? ((uint32_t)t[4] | ((uint32_t)t[5] << 8) | ((uint32_t)t[6] << 16) | ((uint32_t)t[7] << 24))
                       : (((uint32_t)t[4] << 24) | ((uint32_t)t[5] << 16) | ((uint32_t)t[6] << 8) | t[7]);
    if (ifd0 < 8u || ifd0 + 2u > tlen) return false;
    uint16_t n = le ? (uint16_t)((uint16_t)t[ifd0] | ((uint16_t)t[ifd0 + 1u] << 8))
                    : (uint16_t)(((uint16_t)t[ifd0] << 8) | t[ifd0 + 1u]);
    if (n > 64u) n = 64u;
    for (uint16_t i = 0; i < n; i++) {
        uint32_t eo = ifd0 + 2u + (uint32_t)i * 12u;
        if (eo + 12u > tlen) break;
        const uint8_t *e = t + eo;
        uint16_t tag  = le ? (uint16_t)((uint16_t)e[0] | ((uint16_t)e[1] << 8))
                           : (uint16_t)(((uint16_t)e[0] << 8) | e[1]);
        uint16_t type = le ? (uint16_t)((uint16_t)e[2] | ((uint16_t)e[3] << 8))
                           : (uint16_t)(((uint16_t)e[2] << 8) | e[3]);
        if (tag == 0x0112u && type == 3u) {
            uint16_t ori = le ? (uint16_t)((uint16_t)e[8] | ((uint16_t)e[9] << 8))
                              : (uint16_t)(((uint16_t)e[8] << 8) | e[9]);
            return (ori >= 5u && ori <= 8u);
        }
    }
    return false;
}

/* Zero-I/O dimension probe from an already-read file prefix (PNG IHDR or JPEG EXIF+SOF). */
static inline bool rn_probe_image_dims_buf(const uint8_t *buf, uint32_t len, int *out_w, int *out_h)
{
    if (!buf || len < 4u) return false;
    if (len >= 24u && buf[0] == 0x89 && buf[1] == 0x50 && buf[2] == 0x4E && buf[3] == 0x47 &&
        buf[12] == 'I' && buf[13] == 'H' && buf[14] == 'D' && buf[15] == 'R') {
        int w = (int)(((uint32_t)buf[16] << 24) | ((uint32_t)buf[17] << 16) | ((uint32_t)buf[18] << 8) | buf[19]);
        int h = (int)(((uint32_t)buf[20] << 24) | ((uint32_t)buf[21] << 16) | ((uint32_t)buf[22] << 8) | buf[23]);
        if (w > 0 && h > 0) {
            if (out_w) *out_w = w;
            if (out_h) *out_h = h;
            return true;
        }
        return false;
    }
    if (buf[0] == 0xFF && buf[1] == 0xD8) {
        uint32_t pos = 2u;
        bool swap_wh = false;
        for (int iter = 0; iter < 64 && pos + 2u <= len; iter++) {
            while (pos < len && buf[pos] != 0xFF) pos++;
            while (pos < len && buf[pos] == 0xFF) pos++;
            if (pos >= len) break;
            uint8_t b = buf[pos++];
            if (b == 0 || b == 0xD9 || b == 0xDA) break;
            if (b == 0x01 || (b >= 0xD0 && b <= 0xD8)) continue;
            if (pos + 2u > len) break;
            uint32_t seg = ((uint32_t)buf[pos] << 8) | buf[pos + 1u];
            if (seg < 2u || pos + seg > len) break;
            if (b == 0xE1 && !swap_wh && seg >= 22u) {
                swap_wh = rn_exif_swaps_wh(buf + pos + 2u, seg - 2u);
            } else if (b == 0xC0 || b == 0xC1 || b == 0xC2) {
                if (seg >= 7u) {
                    int h = ((int)buf[pos + 3u] << 8) | buf[pos + 4u];
                    int w = ((int)buf[pos + 5u] << 8) | buf[pos + 6u];
                    if (swap_wh) { int t = w; w = h; h = t; }
                    if (w > 0 && h > 0) {
                        if (out_w) *out_w = w;
                        if (out_h) *out_h = h;
                        return true;
                    }
                }
                break;
            }
            pos += seg;
        }
    }
    return false;
}

/* Fast header-only dimension probe for BOTH PNG (IHDR) and JPEG (EXIF + SOF0/1/2); zero heap! */
static inline bool rn_probe_image_dims(const char *path, int *out_w, int *out_h)
{
    rn_file_t f;
    if (!rn_file_open(&f, path)) return false;
    uint8_t hdr[24];
    memset(hdr, 0, sizeof(hdr));
    uint32_t got = rn_file_read(&f, hdr, sizeof(hdr));
    bool ok = false;
    if (got >= 24 && hdr[0] == 0x89 && hdr[1] == 0x50 && hdr[2] == 0x4E && hdr[3] == 0x47 &&
        hdr[12] == 'I' && hdr[13] == 'H' && hdr[14] == 'D' && hdr[15] == 'R') {
        int w = (int)(((uint32_t)hdr[16] << 24) | ((uint32_t)hdr[17] << 16) | ((uint32_t)hdr[18] << 8) | hdr[19]);
        int h = (int)(((uint32_t)hdr[20] << 24) | ((uint32_t)hdr[21] << 16) | ((uint32_t)hdr[22] << 8) | hdr[23]);
        if (w > 0 && h > 0) {
            if (out_w) *out_w = w;
            if (out_h) *out_h = h;
            ok = true;
        }
    } else if (got >= 4 && hdr[0] == 0xFF && hdr[1] == 0xD8 && rn_file_seek(&f, 2)) {
        bool swap_wh = false;
        for (int iter = 0; iter < 64; iter++) {
            uint8_t b = 0;
            if (rn_file_read(&f, &b, 1) != 1) break;
            if (b != 0xFF) continue;
            while (b == 0xFF) {
                if (rn_file_read(&f, &b, 1) != 1) { b = 0; break; }
            }
            if (b == 0 || b == 0xD9 || b == 0xDA) break;
            if (b == 0x01 || (b >= 0xD0 && b <= 0xD8)) continue;
            uint8_t lbuf[2];
            if (rn_file_read(&f, lbuf, 2) != 2) break;
            uint32_t seg = ((uint32_t)lbuf[0] << 8) | lbuf[1];
            if (seg < 2u) break;
            uint32_t next_pos = f.pos + seg - 2u;
            if (b == 0xE1 && !swap_wh && seg >= 22u) {
                uint8_t exif[256];
                uint32_t rn = seg - 2u;
                if (rn > sizeof(exif)) rn = sizeof(exif);
                if (rn_file_read(&f, exif, rn) == rn)
                    swap_wh = rn_exif_swaps_wh(exif, rn);
            } else if (b == 0xC0 || b == 0xC1 || b == 0xC2) {
                uint8_t sof[5];
                if (seg >= 7u && rn_file_read(&f, sof, 5) == 5) {
                    int h = ((int)sof[1] << 8) | sof[2];
                    int w = ((int)sof[3] << 8) | sof[4];
                    if (swap_wh) { int t = w; w = h; h = t; }
                    if (w > 0 && h > 0) {
                        if (out_w) *out_w = w;
                        if (out_h) *out_h = h;
                        ok = true;
                    }
                }
                break;
            }
            if (!rn_file_seek(&f, next_pos)) break;
        }
    }
    rn_file_close(&f);
    return ok;
}

/* Streaming high-res (e.g. 960x1440 4x HD) 8-bit grayscale decode for dense B&W PNG & JPEG.
 * Uses only 1.32 MB target RAM + 122 KB pure-gray ring (ZERO acc_rg!), applies
 * in-place 3x3 ink unsharp mask, and aborts early (< 5 ms) with *out_was_color=true
 * if the image is actually color so caller falls back cleanly to 720x1080 RGB565! */
static inline bool rn_decode_image_gray8_or_abort_color(const char *path, uint8_t *out_gray8,
                                                        int buf_w, int buf_h, bool rotate_cw,
                                                        bool *out_was_color, int *out_off_x)
{
    if (out_was_color) *out_was_color = false;
    if (out_off_x) *out_off_x = 0;
    if (!out_gray8) return false;

    rn_file_t f;
    if (!rn_file_open(&f, path)) return false;
    uint8_t magic[8];
    memset(magic, 0, sizeof(magic));
    if (rn_file_read(&f, magic, 8) < 4) {
        rn_file_close(&f);
        return false;
    }

    bool ok = false;
    if (magic[0] == 0x89 && magic[1] == 0x50 && magic[2] == 0x4E && magic[3] == 0x47) {
        rn_png_dec_t *dec = (rn_png_dec_t *)rn_alloc((uint32_t)sizeof(rn_png_dec_t));
        if (dec) {
            if (rn_png_prepare(dec, &f) && dec->width > buf_w && dec->height > buf_h) {
                rn_scaler_t sc;
                rn_scaler_init(&sc, NULL, buf_w, buf_h, dec->width, dec->height,
                               false, rotate_cw, 0x0000u);
                sc.out_gray8 = out_gray8;
                if (sc.use_acc && sc.use_area) {
                    memset(out_gray8, 0, (size_t)buf_w * (size_t)buf_h);
                    ok = rn_png_decode(dec, rn_png_cb, &sc) && !sc.color_abort;
                    if (out_was_color) *out_was_color = (sc.color_abort != 0);
                    if (out_off_x) *out_off_x = sc.off_x;
                    if (ok) rn_scaler_finish(&sc);
                    else    rn_scaler_abort(&sc);
                } else {
                    rn_scaler_abort(&sc);
                }
            }
            rn_free(dec);
        }
    } else if (magic[0] == 0xFF && magic[1] == 0xD8) {
        rn_jpg_dec_t *dec = (rn_jpg_dec_t *)rn_alloc((uint32_t)sizeof(rn_jpg_dec_t));
        if (dec) {
            if (rn_jpg_prepare(dec, &f) && dec->width > buf_w && dec->height > buf_h) {
                rn_scaler_t sc;
                rn_scaler_init(&sc, NULL, buf_w, buf_h, dec->width, dec->height,
                               false, rotate_cw, 0x0000u);
                sc.out_gray8 = out_gray8;
                if (sc.use_acc && sc.use_area) {
                    memset(out_gray8, 0, (size_t)buf_w * (size_t)buf_h);
                    rn_jpg_begin(dec, 0);
                    int rc = 0;
                    while (rc == 0 && !sc.color_abort) {
                        rc = rn_jpg_step(dec, 2, rn_jpg_cb, rn_jpg_gray_cb, &sc, NULL);
                    }
                    ok = (rc == 1 && !sc.color_abort);
                    if (out_was_color) *out_was_color = (sc.color_abort != 0);
                    if (out_off_x) *out_off_x = sc.off_x;
                    if (ok) rn_scaler_finish(&sc);
                    else    rn_scaler_abort(&sc);
                } else {
                    rn_scaler_abort(&sc);
                }
            }
            rn_free(dec);
        }
    }
    rn_file_close(&f);
    return ok;
}

#endif /* RN_IMG_DECODE_H */
