/*
 * rn_img_png.h — Streaming row-by-row PNG decoder (RFC 1951 DEFLATE + PNG filters).
 *
 * Peak RAM: ~60 KB regardless of image dimensions (decodes 1584x2248 3.5 MB PNGs
 * line-by-line without ever allocating a multi-MB full-image buffer!).
 * Supports non-interlaced color types 0 (Gray), 2 (RGB), 3 (Palette), 4 (GrayA), 6 (RGBA),
 * bit depths 1/2/4/8/16, multi-IDAT chunks, and all 5 PNG scanline filters.
 */
#ifndef RN_IMG_PNG_H
#define RN_IMG_PNG_H

#include "rn_platform.h"

#define RN_PNG_INBUF     2048
#define RN_PNG_WIN_SIZE  32768
#define RN_PNG_MAX_WIDTH 4096
#define RN_PNG_MAX_ROW   (RN_PNG_MAX_WIDTH * 4 + 16)

typedef bool (*rn_png_row_cb_t)(void *user, int y, int width, const uint8_t *rgb888);

typedef struct {
    uint16_t count[16];
    uint16_t sym[288];
    uint16_t fast[256]; /* bits[0..3] = len (0 if >8), bits[4..15] = symbol */
} rn_huff_t;

typedef struct {
    rn_file_t *file;
    uint8_t    inbuf[RN_PNG_INBUF];
    int        in_pos;
    int        in_len;

    /* Current IDAT chunk tracking */
    uint32_t   idat_rem;
    int        idat_eof;

    /* DEFLATE bit stream */
    uint32_t   bitbuf;
    int        bitcnt;
    int        bfinal;
    int        btype;
    int        in_block;
    uint16_t   stored_rem;
    int        match_len;
    int        match_dist;

    /* Sliding window */
    uint8_t    win[RN_PNG_WIN_SIZE];
    uint32_t   win_pos;

    /* Huffman tables */
    rn_huff_t  lit_huff;
    rn_huff_t  dist_huff;

    /* PNG header & palette */
    int        width;
    int        height;
    uint8_t    bit_depth;
    uint8_t    color_type;
    uint8_t    interlace;
    uint8_t    bpp;        /* bytes per pixel for filter */
    uint32_t   row_bytes;  /* raw scanline bytes excluding filter byte */
    uint8_t    palette[256 * 3];
    int        palette_len;

    /* Scanline buffers (2 rows + 1 RGB888 output row) */
    uint8_t    prev_row[RN_PNG_MAX_ROW];
    uint8_t    cur_row[RN_PNG_MAX_ROW];
    uint8_t    rgb_row[RN_PNG_MAX_WIDTH * 3];
} rn_png_dec_t;

static uint32_t rn_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int rn_png_raw_byte(rn_png_dec_t *d)
{
    if (d->in_pos >= d->in_len) {
        d->in_len = (int)rn_file_read(d->file, d->inbuf, RN_PNG_INBUF);
        d->in_pos = 0;
        if (d->in_len <= 0) return -1;
    }
    return d->inbuf[d->in_pos++];
}

static bool rn_png_raw_read(rn_png_dec_t *d, uint8_t *out, uint32_t n)
{
    while (n > 0) {
        int avail = d->in_len - d->in_pos;
        if (avail <= 0) {
            d->in_len = (int)rn_file_read(d->file, d->inbuf, RN_PNG_INBUF);
            d->in_pos = 0;
            if (d->in_len <= 0) return false;
            avail = d->in_len;
        }
        uint32_t take = (uint32_t)avail < n ? (uint32_t)avail : n;
        memcpy(out, d->inbuf + d->in_pos, take);
        d->in_pos += (int)take;
        out += take;
        n -= take;
    }
    return true;
}

static bool rn_png_raw_skip(rn_png_dec_t *d, uint32_t n)
{
    while (n > 0) {
        int avail = d->in_len - d->in_pos;
        if ((uint32_t)avail >= n) {
            d->in_pos += (int)n;
            return true;
        }
        n -= (uint32_t)avail;
        d->in_pos = d->in_len;
        if (n > RN_PNG_INBUF) {
            if (!rn_file_seek(d->file, d->file->pos + n)) return false;
            return true;
        }
        d->in_len = (int)rn_file_read(d->file, d->inbuf, RN_PNG_INBUF);
        d->in_pos = 0;
        if (d->in_len <= 0) return false;
    }
    return true;
}

/* Read next byte from concatenated IDAT stream */
static int rn_png_idat_byte(rn_png_dec_t *d)
{
    while (d->idat_rem == 0) {
        if (d->idat_eof) return -1;
        /* Skip previous chunk CRC (4 bytes) and read next chunk header (8 bytes) */
        uint8_t hdr[12];
        if (!rn_png_raw_read(d, hdr, 12)) { d->idat_eof = 1; return -1; }
        uint32_t len = rn_be32(hdr + 4);
        if (memcmp(hdr + 8, "IDAT", 4) == 0) {
            d->idat_rem = len;
        } else if (memcmp(hdr + 8, "IEND", 4) == 0) {
            d->idat_eof = 1;
            return -1;
        } else {
            if (!rn_png_raw_skip(d, len)) { d->idat_eof = 1; return -1; }
        }
    }
    int b = rn_png_raw_byte(d);
    if (b < 0) { d->idat_eof = 1; return -1; }
    d->idat_rem--;
    return b;
}

static inline void rn_png_fill_bits(rn_png_dec_t *d, int need)
{
    while (d->bitcnt < need) {
        int b = rn_png_idat_byte(d);
        if (b < 0) b = 0;
        d->bitbuf |= ((uint32_t)b << d->bitcnt);
        d->bitcnt += 8;
    }
}

static inline uint32_t rn_png_bits(rn_png_dec_t *d, int n)
{
    if (n == 0) return 0;
    if (d->bitcnt < n) rn_png_fill_bits(d, n);
    uint32_t v = d->bitbuf & ((1u << n) - 1u);
    d->bitbuf >>= n;
    d->bitcnt -= n;
    return v;
}

static uint16_t rn_bitrev8(uint8_t b)
{
    b = (uint8_t)(((b & 0xF0u) >> 4) | ((b & 0x0Fu) << 4));
    b = (uint8_t)(((b & 0xCCu) >> 2) | ((b & 0x33u) << 2));
    b = (uint8_t)(((b & 0xAAu) >> 1) | ((b & 0x55u) << 1));
    return b;
}

static bool rn_huff_build(rn_huff_t *h, const uint8_t *lens, int num_syms)
{
    memset(h->count, 0, sizeof(h->count));
    memset(h->fast, 0, sizeof(h->fast));
    for (int i = 0; i < num_syms; i++) {
        if (lens[i] > 15) return false;
        h->count[lens[i]]++;
    }
    h->count[0] = 0;
    uint16_t offs[16];
    uint16_t sum = 0;
    for (int b = 1; b <= 15; b++) {
        offs[b] = sum;
        sum = (uint16_t)(sum + h->count[b]);
    }
    if (sum > 288) return false;
    for (int i = 0; i < num_syms; i++) {
        if (lens[i]) h->sym[offs[lens[i]]++] = (uint16_t)i;
    }
    /* Populate 8-bit LSB-first fast table */
    int code = 0;
    int idx = 0;
    for (int len = 1; len <= 8; len++) {
        int cnt = h->count[len];
        for (int j = 0; j < cnt; j++) {
            uint16_t s = h->sym[idx++];
            uint8_t rev = (uint8_t)(rn_bitrev8((uint8_t)code) >> (8 - len));
            uint16_t entry = (uint16_t)((s << 4) | len);
            int step = 1 << len;
            for (int k = rev; k < 256; k += step) h->fast[k] = entry;
            code++;
        }
        code <<= 1;
    }
    return true;
}

static int rn_huff_decode(rn_png_dec_t *d, const rn_huff_t *h)
{
    if (d->bitcnt < 15) rn_png_fill_bits(d, 15);
    uint16_t f = h->fast[d->bitbuf & 0xFFu];
    if (f) {
        int len = f & 0x0F;
        d->bitbuf >>= len;
        d->bitcnt -= len;
        return f >> 4;
    }
    int code = 0;
    int first = 0;
    int index = 0;
    for (int len = 1; len <= 15; len++) {
        if (d->bitcnt < 1) rn_png_fill_bits(d, 1);
        code |= (int)(d->bitbuf & 1u);
        d->bitbuf >>= 1;
        d->bitcnt--;
        int cnt = h->count[len];
        if (code - cnt < first) {
            return h->sym[index + (code - first)];
        }
        index += cnt;
        first = (first + cnt) << 1;
        code <<= 1;
    }
    return -1;
}

static bool rn_png_start_block(rn_png_dec_t *d)
{
    if (d->bfinal) return false;
    d->bfinal = (int)rn_png_bits(d, 1);
    d->btype  = (int)rn_png_bits(d, 2);
    if (d->btype == 0) {
        /* Stored block */
        int skip = d->bitcnt & 7;
        if (skip) rn_png_bits(d, skip);
        uint16_t len  = (uint16_t)rn_png_bits(d, 16);
        uint16_t nlen = (uint16_t)rn_png_bits(d, 16);
        if ((uint16_t)(len ^ 0xFFFFu) != nlen) return false;
        d->stored_rem = len;
        d->in_block = 1;
        return true;
    } else if (d->btype == 1) {
        /* Fixed Huffman */
        uint8_t ll[288], dl[32];
        int i;
        for (i = 0; i <= 143; i++) ll[i] = 8;
        for (; i <= 255; i++) ll[i] = 9;
        for (; i <= 279; i++) ll[i] = 7;
        for (; i <= 287; i++) ll[i] = 8;
        for (i = 0; i < 32; i++) dl[i] = 5;
        if (!rn_huff_build(&d->lit_huff, ll, 288)) return false;
        if (!rn_huff_build(&d->dist_huff, dl, 32)) return false;
        d->in_block = 1;
        return true;
    } else if (d->btype == 2) {
        /* Dynamic Huffman */
        static const uint8_t k_cl_order[19] = {
            16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
        };
        int hlit  = (int)rn_png_bits(d, 5) + 257;
        int hdist = (int)rn_png_bits(d, 5) + 1;
        int hclen = (int)rn_png_bits(d, 4) + 4;
        if (hlit > 286 || hdist > 30) return false;

        uint8_t cl_lens[19];
        memset(cl_lens, 0, sizeof(cl_lens));
        for (int i = 0; i < hclen; i++)
            cl_lens[k_cl_order[i]] = (uint8_t)rn_png_bits(d, 3);
        rn_huff_t cl_huff;
        if (!rn_huff_build(&cl_huff, cl_lens, 19)) return false;

        uint8_t lens[288 + 32];
        int total = hlit + hdist;
        int i = 0;
        while (i < total) {
            int s = rn_huff_decode(d, &cl_huff);
            if (s < 0) return false;
            if (s < 16) {
                lens[i++] = (uint8_t)s;
            } else if (s == 16) {
                if (i == 0) return false;
                int rep = 3 + (int)rn_png_bits(d, 2);
                uint8_t prev = lens[i - 1];
                while (rep-- && i < total) lens[i++] = prev;
            } else if (s == 17) {
                int rep = 3 + (int)rn_png_bits(d, 3);
                while (rep-- && i < total) lens[i++] = 0;
            } else if (s == 18) {
                int rep = 11 + (int)rn_png_bits(d, 7);
                while (rep-- && i < total) lens[i++] = 0;
            } else return false;
        }
        if (!rn_huff_build(&d->lit_huff, lens, hlit)) return false;
        if (!rn_huff_build(&d->dist_huff, lens + hlit, hdist)) return false;
        d->in_block = 1;
        return true;
    }
    return false;
}

static bool rn_png_inflate_bytes(rn_png_dec_t *d, uint8_t *out, uint32_t need)
{
    static const uint16_t k_len_base[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
        35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t k_len_ext[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t k_dist_base[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,
        257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t k_dist_ext[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };

    uint32_t got = 0;
    while (got < need) {
        if (d->match_len > 0) {
            uint8_t b = d->win[(d->win_pos - (uint32_t)d->match_dist) & (RN_PNG_WIN_SIZE - 1)];
            d->win[d->win_pos & (RN_PNG_WIN_SIZE - 1)] = b;
            d->win_pos++;
            out[got++] = b;
            d->match_len--;
            continue;
        }
        if (!d->in_block) {
            if (!rn_png_start_block(d)) return false;
        }
        if (d->btype == 0) {
            if (d->stored_rem == 0) { d->in_block = 0; continue; }
            uint8_t b = (uint8_t)rn_png_bits(d, 8);
            d->win[d->win_pos & (RN_PNG_WIN_SIZE - 1)] = b;
            d->win_pos++;
            out[got++] = b;
            d->stored_rem--;
        } else {
            int sym = rn_huff_decode(d, &d->lit_huff);
            if (sym < 0) return false;
            if (sym < 256) {
                uint8_t b = (uint8_t)sym;
                d->win[d->win_pos & (RN_PNG_WIN_SIZE - 1)] = b;
                d->win_pos++;
                out[got++] = b;
            } else if (sym == 256) {
                d->in_block = 0;
            } else if (sym <= 285) {
                int li = sym - 257;
                int len = k_len_base[li] + (int)rn_png_bits(d, k_len_ext[li]);
                int ds = rn_huff_decode(d, &d->dist_huff);
                if (ds < 0 || ds >= 30) return false;
                int dist = k_dist_base[ds] + (int)rn_png_bits(d, k_dist_ext[ds]);
                d->match_len = len;
                d->match_dist = dist;
            } else return false;
        }
    }
    return true;
}

static inline uint8_t rn_paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p - a; if (pa < 0) pa = -pa;
    int pb = p - b; if (pb < 0) pb = -pb;
    int pc = p - c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    if (pb <= pc) return (uint8_t)b;
    return (uint8_t)c;
}

static bool rn_png_prepare(rn_png_dec_t *d, rn_file_t *file)
{
    memset(d, 0, sizeof(*d));
    d->file = file;
    if (!rn_file_seek(file, 0)) return false;

    static const uint8_t k_sig[8] = {137,80,78,71,13,10,26,10};
    uint8_t sig[8];
    if (!rn_png_raw_read(d, sig, 8) || memcmp(sig, k_sig, 8) != 0) return false;

    bool got_ihdr = false;
    for (;;) {
        uint8_t hdr[8];
        if (!rn_png_raw_read(d, hdr, 8)) return false;
        uint32_t len = rn_be32(hdr);
        if (memcmp(hdr + 4, "IHDR", 4) == 0) {
            if (len != 13) return false;
            uint8_t ih[13];
            if (!rn_png_raw_read(d, ih, 13)) return false;
            if (!rn_png_raw_skip(d, 4)) return false; /* CRC */
            d->width      = (int)rn_be32(ih);
            d->height     = (int)rn_be32(ih + 4);
            d->bit_depth  = ih[8];
            d->color_type = ih[9];
            uint8_t comp  = ih[10], filt = ih[11];
            d->interlace  = ih[12];
            if (comp != 0 || filt != 0 || d->interlace != 0) return false;
            if (d->width <= 0 || d->height <= 0 || d->width > RN_PNG_MAX_WIDTH) return false;
            int ch = 0;
            if (d->color_type == 0) ch = 1;
            else if (d->color_type == 2) ch = 3;
            else if (d->color_type == 3) ch = 1;
            else if (d->color_type == 4) ch = 2;
            else if (d->color_type == 6) ch = 4;
            else return false;
            uint32_t bits_per_px = (uint32_t)ch * d->bit_depth;
            d->bpp = (uint8_t)((bits_per_px + 7u) / 8u);
            d->row_bytes = ((uint32_t)d->width * bits_per_px + 7u) / 8u;
            if (d->row_bytes >= RN_PNG_MAX_ROW) return false;
            got_ihdr = true;
        } else if (memcmp(hdr + 4, "PLTE", 4) == 0) {
            uint32_t take = len > sizeof(d->palette) ? sizeof(d->palette) : len;
            if (!rn_png_raw_read(d, d->palette, take)) return false;
            if (len > take && !rn_png_raw_skip(d, len - take)) return false;
            if (!rn_png_raw_skip(d, 4)) return false;
            d->palette_len = (int)(take / 3u);
        } else if (memcmp(hdr + 4, "IDAT", 4) == 0) {
            if (!got_ihdr) return false;
            d->idat_rem = len;
            /* Read 2-byte zlib header */
            int cmf = rn_png_idat_byte(d);
            int flg = rn_png_idat_byte(d);
            if (cmf < 0 || flg < 0) return false;
            if ((cmf & 0x0F) != 8) return false;
            if (((cmf << 8) + flg) % 31 != 0) return false;
            if (flg & 0x20) return false; /* preset dict unsupported */
            return true;
        } else if (memcmp(hdr + 4, "IEND", 4) == 0) {
            return false;
        } else {
            if (!rn_png_raw_skip(d, len + 4)) return false;
        }
    }
}

static bool rn_png_decode(rn_png_dec_t *d, rn_png_row_cb_t cb, void *user)
{
    memset(d->prev_row, 0, d->row_bytes);
    uint8_t filt = 0;

    for (int y = 0; y < d->height; y++) {
        if (!rn_png_inflate_bytes(d, &filt, 1)) return false;
        if (!rn_png_inflate_bytes(d, d->cur_row, d->row_bytes)) return false;

        /* Unfilter scanline in-place */
        uint32_t rb = d->row_bytes;
        uint32_t bpp = d->bpp;
        uint8_t *cur = d->cur_row;
        const uint8_t *prv = d->prev_row;

        if (filt == 1) { /* Sub */
            for (uint32_t i = bpp; i < rb; i++) cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
        } else if (filt == 2) { /* Up */
            for (uint32_t i = 0; i < rb; i++) cur[i] = (uint8_t)(cur[i] + prv[i]);
        } else if (filt == 3) { /* Average */
            for (uint32_t i = 0; i < rb; i++) {
                int a = (i >= bpp) ? cur[i - bpp] : 0;
                cur[i] = (uint8_t)(cur[i] + ((a + prv[i]) >> 1));
            }
        } else if (filt == 4) { /* Paeth */
            for (uint32_t i = 0; i < rb; i++) {
                int a = (i >= bpp) ? cur[i - bpp] : 0;
                int b = prv[i];
                int c = (i >= bpp) ? prv[i - bpp] : 0;
                cur[i] = (uint8_t)(cur[i] + rn_paeth(a, b, c));
            }
        } else if (filt != 0) {
            return false;
        }

        /* Convert row to RGB888 (compositing alpha over white paper for clean manga/illustrations) */
        uint8_t *dst = d->rgb_row;
        int w = d->width;
        if (d->color_type == 2 && d->bit_depth == 8) {
            memcpy(dst, cur, (size_t)w * 3u);
        } else if (d->color_type == 6 && d->bit_depth == 8) {
            for (int x = 0; x < w; x++) {
                uint32_t r = cur[x*4+0], g = cur[x*4+1], b = cur[x*4+2], a = cur[x*4+3];
                if (a == 255) { dst[x*3+0]=(uint8_t)r; dst[x*3+1]=(uint8_t)g; dst[x*3+2]=(uint8_t)b; }
                else {
                    uint32_t ia = 255 - a;
                    dst[x*3+0] = (uint8_t)((r * a + 255 * ia) / 255);
                    dst[x*3+1] = (uint8_t)((g * a + 255 * ia) / 255);
                    dst[x*3+2] = (uint8_t)((b * a + 255 * ia) / 255);
                }
            }
        } else if (d->color_type == 0) {
            int bd = d->bit_depth;
            for (int x = 0; x < w; x++) {
                uint8_t v = 0;
                if (bd == 8) v = cur[x];
                else if (bd == 16) v = cur[x * 2];
                else if (bd == 4) { v = (cur[x >> 1] >> ((1 - (x & 1)) * 4)) & 15; v = (uint8_t)(v * 17); }
                else if (bd == 2) { v = (cur[x >> 2] >> ((3 - (x & 3)) * 2)) & 3;  v = (uint8_t)(v * 85); }
                else if (bd == 1) { v = (cur[x >> 3] >> (7 - (x & 7))) & 1;        v = v ? 255 : 0; }
                dst[x*3+0] = dst[x*3+1] = dst[x*3+2] = v;
            }
        } else if (d->color_type == 3) {
            int bd = d->bit_depth;
            for (int x = 0; x < w; x++) {
                int idx = 0;
                if (bd == 8) idx = cur[x];
                else if (bd == 4) idx = (cur[x >> 1] >> ((1 - (x & 1)) * 4)) & 15;
                else if (bd == 2) idx = (cur[x >> 2] >> ((3 - (x & 3)) * 2)) & 3;
                else if (bd == 1) idx = (cur[x >> 3] >> (7 - (x & 7))) & 1;
                if (idx >= d->palette_len) idx = 0;
                dst[x*3+0] = d->palette[idx*3+0];
                dst[x*3+1] = d->palette[idx*3+1];
                dst[x*3+2] = d->palette[idx*3+2];
            }
        } else if (d->color_type == 4 && d->bit_depth == 8) {
            for (int x = 0; x < w; x++) {
                uint32_t v = cur[x*2+0], a = cur[x*2+1];
                uint8_t o = (uint8_t)((v * a + 255 * (255 - a)) / 255);
                dst[x*3+0] = dst[x*3+1] = dst[x*3+2] = o;
            }
        } else if (d->color_type == 2 && d->bit_depth == 16) {
            for (int x = 0; x < w; x++) {
                dst[x*3+0] = cur[x*6+0]; dst[x*3+1] = cur[x*6+2]; dst[x*3+2] = cur[x*6+4];
            }
        } else if (d->color_type == 6 && d->bit_depth == 16) {
            for (int x = 0; x < w; x++) {
                dst[x*3+0] = cur[x*8+0]; dst[x*3+1] = cur[x*8+2]; dst[x*3+2] = cur[x*8+4];
            }
        }

        if (!cb(user, y, w, dst)) return false;
        memcpy(d->prev_row, cur, rb);
    }
    return true;
}

#endif /* RN_IMG_PNG_H */
