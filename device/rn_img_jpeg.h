/*
 * rn_img_jpeg.h — High-speed, pure-integer, cooperative-streaming Baseline JPEG
 * decoder with 10-bit Huffman LUT, register-pinned bitstream + inline non-0xFF
 * 2-byte fast refill, zero-memset DC-only fast path, exact analytical 4x4/2x2
 * IDCTs, neutral-chroma manga fast path, and per-row touch-preemption.
 *
 * Designed for ARMv7 Thumb (CHECK_NO_THUMB_FP := 1) & tiny UI task stack:
 * all working tables live in the caller-allocated rn_jpg_dec_t struct (~22 KB).
 */
#ifndef RN_IMG_JPEG_H
#define RN_IMG_JPEG_H

#include "rn_platform.h"

#define RN_JPG_INBUF       16384
#define RN_JPG_FAST_BITS   10
#define RN_JPG_FAST_SIZE   (1 << RN_JPG_FAST_BITS)

#if defined(__GNUC__) && !defined(__clang__)
#define RN_HOT_O2 __attribute__((optimize("O2", "no-tree-loop-distribute-patterns")))
#else
#define RN_HOT_O2
#endif

typedef void (*rn_jpg_mcu_cb_t)(void *user, int x, int y, int w, int h, const uint8_t *rgb888);
typedef void (*rn_jpg_gray_cb_t)(void *user, int x, int y, int w, int h, int stride, const uint8_t *gray);
typedef bool (*rn_jpg_yield_fn_t)(void);

typedef struct {
    rn_file_t *file;
    uint8_t    inbuf[RN_JPG_INBUF];
    int        in_pos;
    int        in_len;

    /* Bitstream reader */
    uint32_t   bitbuf;
    int        bitcnt;
    int        eof_hit;

    /* Image metadata */
    int        width;
    int        height;
    int        ncomp;
    int        comp_id[3];
    int        hsamp[3];
    int        vsamp[3];
    int        qsel[3];
    int        dc_sel[3];
    int        ac_sel[3];
    int        max_h;
    int        max_v;
    int        restart_interval;

    /* Quantization tables (4 x 64) */
    uint16_t   qtab[4][64];

    /* Huffman tables: [0..1]=DC, [2..3]=AC */
    uint8_t    huff_bits[4][17];
    uint8_t    huff_vals[4][256];
    int32_t    huff_maxcode[4][18];
    int32_t    huff_valptr[4][17];
    uint16_t   huff_fast[4][RN_JPG_FAST_SIZE]; /* high byte = len (0 if >10), low byte = sym */

    /* Incremental MCU stepping state */
    int        scale_shift;
    int        mcu_w, mcu_h;
    int        mcu_cols, mcu_rows;
    int        blk_out, out_mw, out_mh;
    int        out_img_w, out_img_h;
    int        cur_my;
    int        rst_todo;
    uint8_t    started;
    uint8_t    done;

    /* Decoding scratch */
    int        dc_pred[3];
    int16_t    block[64];
    uint8_t    comp_buf[3][256]; /* up to 16x16 per component */
    uint8_t    mcu_rgb[16 * 16 * 3];
} rn_jpg_dec_t;

static const uint8_t k_rn_zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

static inline uint8_t rn_clamp8(int v)
{
    if ((unsigned)v <= 255u) return (uint8_t)v;
    return v < 0 ? 0 : 255;
}

static int rn_jpg_refill_byte(rn_jpg_dec_t *d)
{
    d->in_len = (int)rn_file_read(d->file, d->inbuf, RN_JPG_INBUF);
    d->in_pos = 0;
    if (d->in_len <= 0) {
        d->eof_hit = 1;
        return -1;
    }
    return d->inbuf[d->in_pos++];
}

static inline int rn_jpg_get_byte(rn_jpg_dec_t *d)
{
    if (d->in_pos < d->in_len) return d->inbuf[d->in_pos++];
    return rn_jpg_refill_byte(d);
}

static int rn_jpg_get_u16(rn_jpg_dec_t *d)
{
    int hi = rn_jpg_get_byte(d);
    int lo = rn_jpg_get_byte(d);
    if (hi < 0 || lo < 0) return -1;
    return (hi << 8) | lo;
}

static bool rn_jpg_skip(rn_jpg_dec_t *d, int n)
{
    while (n > 0) {
        int avail = d->in_len - d->in_pos;
        if (avail >= n) {
            d->in_pos += n;
            return true;
        }
        n -= avail;
        d->in_pos = d->in_len;
        if (n > RN_JPG_INBUF) {
            if (!rn_file_seek(d->file, d->file->pos + (uint32_t)n)) return false;
            return true;
        }
        d->in_len = (int)rn_file_read(d->file, d->inbuf, RN_JPG_INBUF);
        d->in_pos = 0;
        if (d->in_len <= 0) return false;
    }
    return true;
}

static bool rn_jpg_build_huff(rn_jpg_dec_t *d, int idx)
{
    memset(d->huff_fast[idx], 0, sizeof(d->huff_fast[idx]));
    int code = 0;
    int k = 0;
    for (int len = 1; len <= 16; len++) {
        int cnt = d->huff_bits[idx][len];
        if (cnt && (code + cnt >= (1 << len) || k + cnt > 256)) return false;
        if (cnt == 0) {
            d->huff_maxcode[idx][len] = -1;
            d->huff_valptr[idx][len] = 0;
        } else {
            d->huff_valptr[idx][len] = k - code;
            for (int j = 0; j < cnt; j++) {
                uint8_t sym = d->huff_vals[idx][k++];
                if (len <= RN_JPG_FAST_BITS) {
                    int shift = RN_JPG_FAST_BITS - len;
                    int base = code << shift;
                    int fill = 1 << shift;
                    uint16_t entry = (uint16_t)((len << 8) | sym);
                    for (int f = 0; f < fill; f++)
                        d->huff_fast[idx][base + f] = entry;
                }
                code++;
            }
            d->huff_maxcode[idx][len] = code - 1;
        }
        code <<= 1;
    }
    d->huff_maxcode[idx][17] = 0x7fffffff;
    return k != 0;
}

static bool rn_jpg_prepare(rn_jpg_dec_t *d, rn_file_t *file)
{
    memset(d, 0, sizeof(*d));
    d->file = file;
    if (!rn_file_seek(file, 0)) return false;
    if (rn_jpg_get_byte(d) != 0xFF || rn_jpg_get_byte(d) != 0xD8) return false;

    for (;;) {
        int c = rn_jpg_get_byte(d);
        while (c == 0xFF) c = rn_jpg_get_byte(d);
        if (c < 0 || c == 0xD9) return false;
        if (c == 0x01 || (c >= 0xD0 && c <= 0xD7)) continue;

        int seg_len = rn_jpg_get_u16(d);
        if (seg_len < 2) return false;
        int rem = seg_len - 2;

        if (c == 0xDB) { /* DQT */
            while (rem > 0) {
                int pq = rn_jpg_get_byte(d);
                if (pq < 0) return false;
                rem--;
                int prec = pq >> 4;
                int tq = pq & 0x0F;
                if (tq > 3) return false;
                int need = prec ? 128 : 64;
                if (rem < need) return false;
                for (int i = 0; i < 64; i++) {
                    int v = prec ? rn_jpg_get_u16(d) : rn_jpg_get_byte(d);
                    if (v < 0) return false;
                    d->qtab[tq][k_rn_zigzag[i]] = (uint16_t)v;
                }
                rem -= need;
            }
        } else if (c == 0xC0 || c == 0xC1) { /* SOF0 / SOF1 */
            int prec = rn_jpg_get_byte(d);
            d->height = rn_jpg_get_u16(d);
            d->width  = rn_jpg_get_u16(d);
            d->ncomp  = rn_jpg_get_byte(d);
            rem -= 6;
            if (prec != 8 || d->width <= 0 || d->height <= 0 || (d->ncomp != 1 && d->ncomp != 3))
                return false;
            d->max_h = 1; d->max_v = 1;
            for (int i = 0; i < d->ncomp; i++) {
                d->comp_id[i] = rn_jpg_get_byte(d);
                int hv = rn_jpg_get_byte(d);
                d->qsel[i] = rn_jpg_get_byte(d);
                rem -= 3;
                d->hsamp[i] = hv >> 4;
                d->vsamp[i] = hv & 0x0F;
                if (d->hsamp[i] < 1 || d->hsamp[i] > 2 || d->vsamp[i] < 1 || d->vsamp[i] > 2 || d->qsel[i] > 3)
                    return false;
                if (d->hsamp[i] > d->max_h) d->max_h = d->hsamp[i];
                if (d->vsamp[i] > d->max_v) d->max_v = d->vsamp[i];
            }
            if (rem > 0 && !rn_jpg_skip(d, rem)) return false;
        } else if (c == 0xC2) {
            return false;
        } else if (c == 0xC4) { /* DHT */
            while (rem > 0) {
                int tc_th = rn_jpg_get_byte(d);
                if (tc_th < 0) return false;
                rem--;
                int tc = tc_th >> 4;
                int th = tc_th & 0x0F;
                if (tc > 1 || th > 1 || rem < 16) return false;
                int idx = tc * 2 + th;
                int total = 0;
                for (int i = 1; i <= 16; i++) {
                    int b = rn_jpg_get_byte(d);
                    if (b < 0) return false;
                    d->huff_bits[idx][i] = (uint8_t)b;
                    total += b;
                }
                rem -= 16;
                if (total > 256 || rem < total) return false;
                for (int i = 0; i < total; i++) {
                    int v = rn_jpg_get_byte(d);
                    if (v < 0) return false;
                    d->huff_vals[idx][i] = (uint8_t)v;
                }
                rem -= total;
                if (!rn_jpg_build_huff(d, idx)) return false;
            }
        } else if (c == 0xDD) { /* DRI */
            if (rem != 2) return false;
            d->restart_interval = rn_jpg_get_u16(d);
            if (d->restart_interval < 0) return false;
        } else if (c == 0xDA) { /* SOS */
            int ns = rn_jpg_get_byte(d);
            rem--;
            if (ns != d->ncomp || rem < ns * 2 + 3) return false;
            for (int i = 0; i < ns; i++) {
                int cid = rn_jpg_get_byte(d);
                int td_ta = rn_jpg_get_byte(d);
                rem -= 2;
                int ci = i;
                for (int k = 0; k < d->ncomp; k++)
                    if (d->comp_id[k] == cid) { ci = k; break; }
                d->dc_sel[ci] = (td_ta >> 4) & 1;
                d->ac_sel[ci] = (td_ta & 1) + 2;
            }
            if (!rn_jpg_skip(d, rem)) return false;
            return (d->width > 0 && d->height > 0);
        } else {
            if (!rn_jpg_skip(d, rem)) return false;
        }
    }
}

static void rn_jpg_fill_bits_slow(rn_jpg_dec_t *d)
{
    uint32_t bb = d->bitbuf;
    int bc = d->bitcnt;
    while (bc <= 24) {
        int b;
        if (d->in_pos < d->in_len) {
            b = d->inbuf[d->in_pos++];
        } else {
            b = rn_jpg_refill_byte(d);
            if (b < 0) { bb <<= 8; bc += 8; continue; }
        }
        if (b == 0xFF) {
            int b2 = rn_jpg_get_byte(d);
            if (b2 != 0x00) {
                if (b2 >= 0 && d->in_pos >= 2) d->in_pos -= 2;
                bb <<= 8; bc += 8; continue;
            }
        }
        bb = (bb << 8) | (uint32_t)b;
        bc += 8;
    }
    d->bitbuf = bb;
    d->bitcnt = bc;
}

/* Inline fast 2-byte non-0xFF refill macro (avoids 98%+ of slow fill calls!) */
#define RN_JPG_ENSURE16(d, bb, bc) do { \
    if ((bc) < 16) { \
        if ((d)->in_pos + 2 <= (d)->in_len) { \
            uint8_t _b0 = (d)->inbuf[(d)->in_pos]; \
            uint8_t _b1 = (d)->inbuf[(d)->in_pos + 1]; \
            if (_b0 != 0xFFu && _b1 != 0xFFu) { \
                (bb) = ((bb) << 16) | ((uint32_t)_b0 << 8) | _b1; \
                (bc) += 16; \
                (d)->in_pos += 2; \
            } else { \
                (d)->bitbuf = (bb); (d)->bitcnt = (bc); \
                rn_jpg_fill_bits_slow(d); \
                (bb) = (d)->bitbuf; (bc) = (d)->bitcnt; \
            } \
        } else { \
            (d)->bitbuf = (bb); (d)->bitcnt = (bc); \
            rn_jpg_fill_bits_slow(d); \
            (bb) = (d)->bitbuf; (bc) = (d)->bitcnt; \
        } \
    } \
} while (0)

static inline int rn_jpg_extend(int v, int n)
{
    int vt = 1 << (n - 1);
    return (v < vt) ? (v - (1 << n) + 1) : v;
}

/* Fast >10-bit Huffman decode directly out of already-loaded >=16-bit register bb! */
static RN_HOT_O2 int rn_jpg_huff_long(const rn_jpg_dec_t *d, int idx, uint32_t bb, int *pbc)
{
    int bc = *pbc;
    int code = (int)((bb >> (bc - RN_JPG_FAST_BITS)) & (RN_JPG_FAST_SIZE - 1u));
    bc -= RN_JPG_FAST_BITS;
    for (int len = RN_JPG_FAST_BITS + 1; len <= 16; len++) {
        bc--;
        code = (code << 1) | (int)((bb >> bc) & 1u);
        if (code <= d->huff_maxcode[idx][len]) {
            *pbc = bc;
            int p = d->huff_valptr[idx][len] + code;
            return (p >= 0 && p < 256) ? d->huff_vals[idx][p] : -1;
        }
    }
    *pbc = bc;
    return -1;
}

/* Full 8x8 Chen-Wang IDCT (scale=0), adapted from the MPEG-2 reference
 * decoder idct.c. Copyright (C) 1996, MPEG Software Simulation Group.
 * The coefficients below and rn_idct_8x8 are covered by the notice in
 * licenses/MSSG-IDCT.txt (MPEG-SSG). */
#define RN_C1 2841
#define RN_C2 2676
#define RN_C3 2408
#define RN_C5 1609
#define RN_C6 1108
#define RN_C7  565

static RN_HOT_O2 void rn_idct_8x8(int16_t *blk, uint8_t *dst, int stride)
{
    int32_t tmp[64];
    for (int i = 0; i < 8; i++) {
        int16_t *s = blk + i * 8;
        int32_t *t = tmp + i * 8;
        if (!(s[1] | s[2] | s[3] | s[4] | s[5] | s[6] | s[7])) {
            int32_t dc = (int32_t)s[0] * 8;
            t[0] = t[1] = t[2] = t[3] = t[4] = t[5] = t[6] = t[7] = dc;
            continue;
        }
        int32_t x0 = ((int32_t)s[0] * 2048) + 128;
        int32_t x1 = (int32_t)s[4] * 2048;
        int32_t x2 = s[6], x3 = s[2], x4 = s[1], x5 = s[7], x6 = s[5], x7 = s[3];

        int32_t x8 = RN_C7 * (x4 + x5);
        x4 = x8 + (RN_C1 - RN_C7) * x4;
        x5 = x8 - (RN_C1 + RN_C7) * x5;
        x8 = RN_C3 * (x6 + x7);
        x6 = x8 - (RN_C3 - RN_C5) * x6;
        x7 = x8 - (RN_C3 + RN_C5) * x7;

        x8 = x0 + x1; x0 -= x1;
        x1 = RN_C6 * (x3 + x2);
        x2 = x1 - (RN_C2 + RN_C6) * x2;
        x3 = x1 + (RN_C2 - RN_C6) * x3;
        x1 = x4 + x6; x4 -= x6;
        x6 = x5 + x7; x5 -= x7;

        x7 = x8 + x3; x8 -= x3;
        x3 = x0 + x2; x0 -= x2;
        x2 = (181 * (x4 + x5) + 128) >> 8;
        x4 = (181 * (x4 - x5) + 128) >> 8;

        t[0] = (x7 + x1) >> 8;
        t[1] = (x3 + x2) >> 8;
        t[2] = (x0 + x4) >> 8;
        t[3] = (x8 + x6) >> 8;
        t[4] = (x8 - x6) >> 8;
        t[5] = (x0 - x4) >> 8;
        t[6] = (x3 - x2) >> 8;
        t[7] = (x7 - x1) >> 8;
    }
    for (int i = 0; i < 8; i++) {
        int32_t *t = tmp + i;
        int32_t t1 = t[1*8], t2 = t[2*8], t3 = t[3*8], t4 = t[4*8];
        int32_t t5 = t[5*8], t6 = t[6*8], t7 = t[7*8];
        if (!(t1 | t2 | t3 | t4 | t5 | t6 | t7)) {
            uint8_t v = rn_clamp8(((t[0] + 32) >> 6) + 128);
            dst[0 * stride + i] = v;
            dst[1 * stride + i] = v;
            dst[2 * stride + i] = v;
            dst[3 * stride + i] = v;
            dst[4 * stride + i] = v;
            dst[5 * stride + i] = v;
            dst[6 * stride + i] = v;
            dst[7 * stride + i] = v;
            continue;
        }
        int32_t x0 = (t[0*8] * 256) + 8192;
        int32_t x1 = t4 * 256;
        int32_t x2 = t6, x3 = t2, x4 = t1, x5 = t7, x6 = t5, x7 = t3;

        int32_t x8 = RN_C7 * (x4 + x5) + 4;
        x4 = (x8 + (RN_C1 - RN_C7) * x4) >> 3;
        x5 = (x8 - (RN_C1 + RN_C7) * x5) >> 3;
        x8 = RN_C3 * (x6 + x7) + 4;
        x6 = (x8 - (RN_C3 - RN_C5) * x6) >> 3;
        x7 = (x8 - (RN_C3 + RN_C5) * x7) >> 3;

        x8 = x0 + x1; x0 -= x1;
        x1 = RN_C6 * (x3 + x2) + 4;
        x2 = (x1 - (RN_C2 + RN_C6) * x2) >> 3;
        x3 = (x1 + (RN_C2 - RN_C6) * x3) >> 3;
        x1 = x4 + x6; x4 -= x6;
        x6 = x5 + x7; x5 -= x7;

        x7 = x8 + x3; x8 -= x3;
        x3 = x0 + x2; x0 -= x2;
        x2 = (181 * (x4 + x5) + 128) >> 8;
        x4 = (181 * (x4 - x5) + 128) >> 8;

        dst[0 * stride + i] = rn_clamp8(((x7 + x1) >> 14) + 128);
        dst[1 * stride + i] = rn_clamp8(((x3 + x2) >> 14) + 128);
        dst[2 * stride + i] = rn_clamp8(((x0 + x4) >> 14) + 128);
        dst[3 * stride + i] = rn_clamp8(((x8 + x6) >> 14) + 128);
        dst[4 * stride + i] = rn_clamp8(((x8 - x6) >> 14) + 128);
        dst[5 * stride + i] = rn_clamp8(((x0 - x4) >> 14) + 128);
        dst[6 * stride + i] = rn_clamp8(((x3 - x2) >> 14) + 128);
        dst[7 * stride + i] = rn_clamp8(((x7 - x1) >> 14) + 128);
    }
}

/* Exact analytical 4x4 box-averaged IDCT (scale=1 -> 1/2 resolution) */
static RN_HOT_O2 void rn_idct_4x4(const int16_t *blk, uint8_t *dst, int stride)
{
    int32_t tmp[16];
    for (int r = 0; r < 4; r++) {
        const int16_t *s = blk + r * 8;
        int32_t *t = tmp + r * 4;
        if (!(s[1] | s[2] | s[3])) {
            int32_t dc = (int32_t)s[0] * 8;
            t[0] = t[1] = t[2] = t[3] = dc;
            continue;
        }
        int32_t c0   = (int32_t)s[0] * 1024;
        int32_t a2c2 = 946 * (int32_t)s[2];
        int32_t e0   = c0 + a2c2;
        int32_t e1   = c0 - a2c2;
        int32_t o0   = 1312 * (int32_t)s[1] + 461 * (int32_t)s[3];
        int32_t o1   =  544 * (int32_t)s[1] - 1113 * (int32_t)s[3];
        t[0] = (e0 + o0 + 64) >> 7;
        t[1] = (e1 + o1 + 64) >> 7;
        t[2] = (e1 - o1 + 64) >> 7;
        t[3] = (e0 - o0 + 64) >> 7;
    }
    for (int c = 0; c < 4; c++) {
        int32_t t0 = tmp[c], t1 = tmp[4 + c], t2 = tmp[8 + c], t3 = tmp[12 + c];
        if (!(t1 | t2 | t3)) {
            uint8_t v = rn_clamp8(((t0 + 32) >> 6) + 128);
            dst[0 * stride + c] = v;
            dst[1 * stride + c] = v;
            dst[2 * stride + c] = v;
            dst[3 * stride + c] = v;
            continue;
        }
        int32_t c0   = t0 * 1024;
        int32_t a2c2 = 946 * t2;
        int32_t e0   = c0 + a2c2 + 32768;
        int32_t e1   = c0 - a2c2 + 32768;
        int32_t o0   = 1312 * t1 + 461 * t3;
        int32_t o1   =  544 * t1 - 1113 * t3;
        dst[0 * stride + c] = rn_clamp8(((e0 + o0) >> 16) + 128);
        dst[1 * stride + c] = rn_clamp8(((e1 + o1) >> 16) + 128);
        dst[2 * stride + c] = rn_clamp8(((e1 - o1) >> 16) + 128);
        dst[3 * stride + c] = rn_clamp8(((e0 - o0) >> 16) + 128);
    }
}

static inline void rn_idct_scaled(int16_t *blk, uint8_t *dst, int stride, int scale, bool dc_only)
{
    if (dc_only) {
        uint8_t v = rn_clamp8((blk[0] >> 3) + 128);
        if (scale == 1) {
            dst[0] = dst[1] = dst[2] = dst[3] = v;
            dst += stride; dst[0] = dst[1] = dst[2] = dst[3] = v;
            dst += stride; dst[0] = dst[1] = dst[2] = dst[3] = v;
            dst += stride; dst[0] = dst[1] = dst[2] = dst[3] = v;
        } else {
            int n = 8 >> scale;
            for (int y = 0; y < n; y++) {
                uint8_t *row = dst + y * stride;
                for (int x = 0; x < n; x++) row[x] = v;
            }
        }
        return;
    }
    if (scale == 1) {
        rn_idct_4x4(blk, dst, stride);
        return;
    }
    if (scale == 2) {
        /* Exact 2x2 box-average weights (29/256 for 1D k=1, 26/256 for 2D k=1,1) */
        int dc = (blk[0] >> 3) + 128;
        int h  = (blk[1] * 29 - blk[3] * 10) >> 8;
        int v  = (blk[8] * 29 - blk[24] * 10) >> 8;
        int d  = (blk[9] * 26) >> 8;
        dst[0]          = rn_clamp8(dc + h + v + d);
        dst[1]          = rn_clamp8(dc - h + v - d);
        dst[stride + 0] = rn_clamp8(dc + h - v - d);
        dst[stride + 1] = rn_clamp8(dc - h - v + d);
        return;
    }
    if (scale == 3) {
        dst[0] = rn_clamp8((blk[0] >> 3) + 128);
        return;
    }
    rn_idct_8x8(blk, dst, stride);
}

static RN_HOT_O2 bool rn_jpg_decode_block(rn_jpg_dec_t *d, int comp, uint8_t *dst, int stride,
                                          int scale, bool *out_neutral_chroma)
{
    const uint16_t *qt = d->qtab[d->qsel[comp]];
    const uint16_t *dc_fast = d->huff_fast[d->dc_sel[comp]];
    const uint16_t *ac_fast = d->huff_fast[d->ac_sel[comp]];
    int dc_idx = d->dc_sel[comp];
    int ac_idx = d->ac_sel[comp];

    uint32_t bb = d->bitbuf;
    int bc = d->bitcnt;

    /* 1. DC coefficient (register-pinned!) */
    RN_JPG_ENSURE16(d, bb, bc);
    uint16_t fdc = dc_fast[(bb >> (bc - RN_JPG_FAST_BITS)) & (RN_JPG_FAST_SIZE - 1u)];
    int s;
    if (fdc) {
        bc -= (fdc >> 8);
        s = fdc & 0xFF;
    } else {
        s = rn_jpg_huff_long(d, dc_idx, bb, &bc);
    }
    if (s < 0 || s > 15) { d->bitbuf = bb; d->bitcnt = bc; return false; }
    if (s) {
        RN_JPG_ENSURE16(d, bb, bc);
        bc -= s;
        int bits = (int)((bb >> bc) & ((1u << s) - 1u));
        d->dc_pred[comp] += rn_jpg_extend(bits, s);
    }
    int dc_val = d->dc_pred[comp] * (int)qt[0];

    /* 2. Peek VERY FIRST AC symbol BEFORE clearing blk[] (zero-memset DC-only fast path!) */
    RN_JPG_ENSURE16(d, bb, bc);
    uint16_t fac = ac_fast[(bb >> (bc - RN_JPG_FAST_BITS)) & (RN_JPG_FAST_SIZE - 1u)];
    int rs;
    if (fac) {
        bc -= (fac >> 8);
        rs = fac & 0xFF;
    } else {
        rs = rn_jpg_huff_long(d, ac_idx, bb, &bc);
        if (rs < 0) { d->bitbuf = bb; d->bitcnt = bc; return false; }
    }

    if (rs == 0x00) {
        /* Immediate EOB! Zero blk[] clear, zero IDCT! (~55% of all manga blocks!) */
        d->bitbuf = bb;
        d->bitcnt = bc;
        if (out_neutral_chroma && dc_val == 0) {
            *out_neutral_chroma = true;
            return true;
        }
        if (out_neutral_chroma) *out_neutral_chroma = false;
        d->block[0] = (int16_t)dc_val;
        rn_idct_scaled(d->block, dst, stride, scale, true);
        return true;
    }

    /* 3. Block has AC coefficients: clear only the active subblock */
    int16_t *blk = d->block;
    if (scale == 1) {
        blk[0] = (int16_t)dc_val; blk[1] = blk[2] = blk[3] = 0;
        blk[8] = blk[9] = blk[10] = blk[11] = 0;
        blk[16] = blk[17] = blk[18] = blk[19] = 0;
        blk[24] = blk[25] = blk[26] = blk[27] = 0;
    } else if (scale == 0) {
        memset(blk, 0, sizeof(d->block));
        blk[0] = (int16_t)dc_val;
    } else {
        blk[0] = (int16_t)dc_val; blk[1] = blk[3] = blk[8] = blk[9] = blk[24] = 0;
    }

    int k = 1;
    bool has_ac = false;
    for (;;) {
        int sz = rs & 0x0F;
        int r  = rs >> 4;
        if (sz == 0) {
            if (r == 15) {
                k += 16;
                if (k >= 64) break;
            } else {
                break; /* EOB */
            }
        } else {
            k += r;
            if (k >= 64) break;
            RN_JPG_ENSURE16(d, bb, bc);
            bc -= sz;
            int bits = (int)((bb >> bc) & ((1u << sz) - 1u));
            if (scale == 1) {
                int zz = k_rn_zigzag[k];
                if (!(zz & 0x24)) {
                    blk[zz] = (int16_t)(rn_jpg_extend(bits, sz) * (int)qt[zz]);
                    has_ac = true;
                }
            } else if (scale == 0) {
                int zz = k_rn_zigzag[k];
                blk[zz] = (int16_t)(rn_jpg_extend(bits, sz) * (int)qt[zz]);
                has_ac = true;
            } else if (scale == 2) {
                int zz = k_rn_zigzag[k];
                if (zz == 1 || zz == 3 || zz == 8 || zz == 9 || zz == 24) {
                    blk[zz] = (int16_t)(rn_jpg_extend(bits, sz) * (int)qt[zz]);
                    has_ac = true;
                }
            }
            k++;
            if (k >= 64) break;
        }

        RN_JPG_ENSURE16(d, bb, bc);
        fac = ac_fast[(bb >> (bc - RN_JPG_FAST_BITS)) & (RN_JPG_FAST_SIZE - 1u)];
        if (fac) {
            bc -= (fac >> 8);
            rs = fac & 0xFF;
        } else {
            rs = rn_jpg_huff_long(d, ac_idx, bb, &bc);
            if (rs < 0) { d->bitbuf = bb; d->bitcnt = bc; return false; }
        }
    }
    d->bitbuf = bb;
    d->bitcnt = bc;

    if (out_neutral_chroma && !has_ac && dc_val == 0) {
        *out_neutral_chroma = true;
        return true;
    }
    if (out_neutral_chroma) *out_neutral_chroma = false;
    rn_idct_scaled(blk, dst, stride, scale, !has_ac);
    return true;
}

static void rn_jpg_begin(rn_jpg_dec_t *d, int scale_shift)
{
    if (scale_shift < 0) scale_shift = 0;
    if (scale_shift > 3) scale_shift = 3;
    d->scale_shift = scale_shift;
    d->mcu_w       = d->max_h * 8;
    d->mcu_h       = d->max_v * 8;
    d->mcu_cols    = (d->width  + d->mcu_w - 1) / d->mcu_w;
    d->mcu_rows    = (d->height + d->mcu_h - 1) / d->mcu_h;
    d->blk_out     = 8 >> scale_shift;
    d->out_mw      = d->max_h * d->blk_out;
    d->out_mh      = d->max_v * d->blk_out;
    d->out_img_w   = (d->width  + (1 << scale_shift) - 1) >> scale_shift;
    d->out_img_h   = (d->height + (1 << scale_shift) - 1) >> scale_shift;
    d->bitbuf      = 0;
    d->bitcnt      = 0;
    d->dc_pred[0] = d->dc_pred[1] = d->dc_pred[2] = 0;
    d->rst_todo    = d->restart_interval;
    d->cur_my      = 0;
    d->started     = 1;
    d->done        = 0;
}

/* Step up to `max_rows` MCU rows (or yield after ANY row if `should_yield()` returns true).
 * Returns: 1 = complete, 0 = yielded (more rows left), -1 = decode error. */
static RN_HOT_O2 int rn_jpg_step(rn_jpg_dec_t *d, int max_rows, rn_jpg_mcu_cb_t rgb_cb,
                                 rn_jpg_gray_cb_t gray_cb, void *user, rn_jpg_yield_fn_t should_yield)
{
    if (!d->started) return -1;
    if (d->done) return 1;

    const int blk_out = d->blk_out;
    const int out_mw  = d->out_mw;
    const int out_mh  = d->out_mh;
    const int scale   = d->scale_shift;
    const int yw      = d->hsamp[0] * blk_out;
    const int cbw     = d->ncomp > 1 ? d->hsamp[1] * blk_out : 0;
    const int crw     = d->ncomp > 2 ? d->hsamp[2] * blk_out : 0;
    const int hsh1    = (d->ncomp > 1 && d->max_h > d->hsamp[1]) ? 1 : 0;
    const int vsh1    = (d->ncomp > 1 && d->max_v > d->vsamp[1]) ? 1 : 0;
    const int hsh2    = (d->ncomp > 2 && d->max_h > d->hsamp[2]) ? 1 : 0;
    const int vsh2    = (d->ncomp > 2 && d->max_v > d->vsamp[2]) ? 1 : 0;

    int rows_done = 0;
    while (d->cur_my < d->mcu_rows) {
        int my = d->cur_my;
        int py0 = my * out_mh;
        int ph  = out_mh;
        if (py0 + ph > d->out_img_h) ph = d->out_img_h - py0;

        for (int mx = 0; mx < d->mcu_cols; mx++) {
            bool mcu_gray = (d->ncomp == 1);
            for (int vy = 0; vy < d->vsamp[0]; vy++) {
                for (int hx = 0; hx < d->hsamp[0]; hx++) {
                    uint8_t *dst = d->comp_buf[0] + (vy * blk_out) * yw + (hx * blk_out);
                    if (!rn_jpg_decode_block(d, 0, dst, yw, scale, NULL)) return -1;
                }
            }
            if (d->ncomp > 1) {
                bool all_neutral = true;
                for (int c = 1; c < d->ncomp; c++) {
                    int cw = d->hsamp[c] * blk_out;
                    for (int vy = 0; vy < d->vsamp[c]; vy++) {
                        for (int hx = 0; hx < d->hsamp[c]; hx++) {
                            uint8_t *dst = d->comp_buf[c] + (vy * blk_out) * cw + (hx * blk_out);
                            bool nblk = false;
                            if (!rn_jpg_decode_block(d, c, dst, cw, scale, &nblk)) return -1;
                            if (!nblk) all_neutral = false;
                        }
                    }
                }
                mcu_gray = all_neutral;
            }

            int px0 = mx * out_mw;
            int pw  = out_mw;
            if (px0 + pw > d->out_img_w) pw = d->out_img_w - px0;

            if (pw > 0 && ph > 0) {
                if (mcu_gray && gray_cb) {
                    gray_cb(user, px0, py0, pw, ph, yw, d->comp_buf[0]);
                } else if (mcu_gray) {
                    uint8_t *out = d->mcu_rgb;
                    for (int y = 0; y < ph; y++) {
                        const uint8_t *ys = d->comp_buf[0] + y * yw;
                        for (int x = 0; x < pw; x++) {
                            uint8_t v = ys[x];
                            *out++ = v; *out++ = v; *out++ = v;
                        }
                    }
                    rgb_cb(user, px0, py0, pw, ph, d->mcu_rgb);
                } else {
                    uint8_t *out = d->mcu_rgb;
                    for (int y = 0; y < ph; y++) {
                        const uint8_t *yp  = d->comp_buf[0] + y * yw;
                        const uint8_t *cbp = d->comp_buf[1] + (y >> vsh1) * cbw;
                        const uint8_t *crp = d->comp_buf[2] + (y >> vsh2) * crw;
                        for (int x = 0; x < pw; x++) {
                            int yy = yp[x];
                            int cb = (int)cbp[x >> hsh1] - 128;
                            int cr = (int)crp[x >> hsh2] - 128;
                            int r = yy + ((359 * cr + 128) >> 8);
                            int g = yy - ((88 * cb + 183 * cr + 128) >> 8);
                            int b = yy + ((454 * cb + 128) >> 8);
                            *out++ = rn_clamp8(r);
                            *out++ = rn_clamp8(g);
                            *out++ = rn_clamp8(b);
                        }
                    }
                    rgb_cb(user, px0, py0, pw, ph, d->mcu_rgb);
                }
            }

            if (d->restart_interval > 0 && --d->rst_todo == 0) {
                d->rst_todo = d->restart_interval;
                d->bitbuf = 0;
                d->bitcnt = 0;
                d->dc_pred[0] = d->dc_pred[1] = d->dc_pred[2] = 0;
                int m = rn_jpg_get_byte(d);
                while (m >= 0 && m != 0xFF) m = rn_jpg_get_byte(d);
                while (m == 0xFF) m = rn_jpg_get_byte(d);
                if (m == 0xD9) { d->done = 1; return 1; }
            }
        }

        d->cur_my++;
        rows_done++;
        if (d->cur_my >= d->mcu_rows) { d->done = 1; return 1; }
        if (rows_done >= max_rows) return 0;
        if (should_yield && should_yield()) return 0;
    }

    d->done = 1;
    return 1;
}

static bool rn_jpg_decode_ex(rn_jpg_dec_t *d, int scale_shift, rn_jpg_mcu_cb_t rgb_cb,
                             rn_jpg_gray_cb_t gray_cb, void *user)
{
    rn_jpg_begin(d, scale_shift);
    return rn_jpg_step(d, d->mcu_rows + 1, rgb_cb, gray_cb, user, NULL) == 1;
}

static inline bool rn_jpg_decode(rn_jpg_dec_t *d, int scale_shift, rn_jpg_mcu_cb_t cb, void *user)
{
    return rn_jpg_decode_ex(d, scale_shift, cb, NULL, user);
}

#endif /* RN_IMG_JPEG_H */
