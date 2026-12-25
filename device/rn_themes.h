/*
 * rn_themes.h — 4 curated visual themes (Day + Night = 8 looks) + crisp
 * rounded-rect, divider, progress bar, toggle, and vector icon primitives
 * for 240x432 XRGB8888 framebuffer.
 */
#ifndef RN_THEMES_H
#define RN_THEMES_H

#include "rn_platform.h"

typedef struct {
    const char *name;
    uint32_t bg;
    uint32_t paper;
    uint32_t card;
    uint32_t border;
    uint32_t ink;
    uint32_t muted;
    uint32_t accent;
    uint32_t accent_ink;
    uint32_t header_top;
    uint32_t header_bot;
    uint32_t header_ink;
    uint32_t header_muted;
    uint32_t hud_bg;
    uint32_t hud_ink;
    uint32_t hud_muted;
    uint32_t manga_bg;
    uint8_t  skeuo_header;
} rn_palette_t;

/* 4 themes x 2 modes [theme 0..3][night 0..1] */
static const rn_palette_t k_rn_palettes[4][2] = {
    /* 0: Ink (Neutral E-Ink Swiss — default, pairs with ALL Nano 7 colors) */
    {
        { "Ink", 0xF7F7F4, 0xF7F7F4, 0xFFFFFF, 0xE2E2DC, 0x141414, 0x767670,
          0xC84333, 0xFFFFFF, 0xF7F7F4, 0xF7F7F4, 0x141414, 0x767670,
          0xF4F4F0, 0x141414, 0x6E6E68, 0x101012, 0 },
        { "Ink Night", 0x0E0E10, 0x0E0E10, 0x18181B, 0x2A2A30, 0xDCDCD7, 0x808088,
          0xE05A4A, 0xFFFFFF, 0x0E0E10, 0x0E0E10, 0xDCDCD7, 0x808088,
          0x18181C, 0xE2E2DD, 0x888890, 0x060608, 0 }
    },
    /* 1: Paper Gold (Apple Books Warm Paper Gold — ideal for 2015 Gold) */
    {
        { "Paper Gold",   0xFAF6EE, 0xFAF6EE, 0xF1EAE0, 0xE4DACA, 0x1E1B18, 0x7E7568,
          0xB87333, 0xFFFFFF, 0xFAF6EE, 0xFAF6EE, 0x1E1B18, 0x7E7568,
          0xF6EFE4, 0x1E1B18, 0x786E60, 0x121110, 0 },
        { "Paper Night",   0x151311, 0x151311, 0x201D1A, 0x302B26, 0xE2DACF, 0x8E8579,
          0xD49553, 0x151311, 0x151311, 0x151311, 0xE2DACF, 0x8E8579,
          0x201D1A, 0xE6DED4, 0x948A7E, 0x080808, 0 }
    },
    /* 2: iOS 6 native (RetailOS Classic — matches Cover Flow) */
    {
        { "iOS 6",    0xF4F1EA, 0xF8F4EC, 0xFFFFFF, 0xD5CFC3, 0x1C1C1E, 0x6E6B64,
          0x2D6CDF, 0xFFFFFF, 0x3F4856, 0x22272F, 0xF5F7FA, 0xAAB4C5,
          0x262B34, 0xF5F7FA, 0xA4AEBF, 0x101216, 1 },
        { "iOS 6 Night",  0x181A1F, 0x181A1F, 0x22262E, 0x343A46, 0xE5E7EB, 0x939AA8,
          0x5A94F8, 0xFFFFFF, 0x2A303B, 0x171A20, 0xF0F3F8, 0x8C96A8,
          0x1C2028, 0xF0F3F8, 0x909AAC, 0x08090C, 1 }
    },
    /* 3: Slate (Modern Slate Manga) */
    {
        { "Slate", 0xF3F5F9, 0xF7F8FB, 0xFFFFFF, 0xDFE5F0, 0x171C26, 0x697489,
          0x4A72E8, 0xFFFFFF, 0xF3F5F9, 0xF3F5F9, 0x171C26, 0x697489,
          0xFFFFFF, 0x171C26, 0x697489, 0x090B10, 0 },
        { "Midnight",   0x111520, 0x111520, 0x1A2030, 0x283147, 0xE6ECF8, 0x8592AD,
          0x6893FF, 0x0C111C, 0x111520, 0x111520, 0xE6ECF8, 0x8592AD,
          0x181E2D, 0xE8EEF8, 0x8B98B3, 0x06080D, 0 }
    }
};

static inline uint32_t rn_lerp_rgb(uint32_t a, uint32_t b, int num, int den)
{
    if (den <= 0 || num <= 0) return a;
    if (num >= den) return b;
    uint32_t ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    uint32_t br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    uint32_t r = ar + (uint32_t)(((int)br - (int)ar) * num / den);
    uint32_t g = ag + (uint32_t)(((int)bg - (int)ag) * num / den);
    uint32_t bl = ab + (uint32_t)(((int)bb - (int)ab) * num / den);
    return (r << 16) | (g << 8) | bl;
}

static int s_rn_clip_h = RN_SCREEN_H;

static inline void rn_gfx_px(uint32_t *fb, int x, int y, uint32_t rgb)
{
    if ((unsigned)x < RN_SCREEN_W && (unsigned)y < (unsigned)s_rn_clip_h)
        fb[y * RN_SCREEN_W + x] = 0xff000000u | rgb;
}

static inline void rn_gfx_px_alpha(uint32_t *fb, int x, int y, uint32_t rgb, uint32_t a)
{
    if ((unsigned)x >= RN_SCREEN_W || (unsigned)y >= (unsigned)s_rn_clip_h || a == 0) return;
    if (a >= 252) { fb[y * RN_SCREEN_W + x] = 0xff000000u | rgb; return; }
    uint32_t bg = fb[y * RN_SCREEN_W + x];
    uint32_t ia = 255u - a;
    uint32_t r = (((rgb >> 16) & 255u) * a + ((bg >> 16) & 255u) * ia + 128u) >> 8;
    uint32_t g = (((rgb >>  8) & 255u) * a + ((bg >>  8) & 255u) * ia + 128u) >> 8;
    uint32_t b = (( rgb        & 255u) * a + ( bg        & 255u) * ia + 128u) >> 8;
    fb[y * RN_SCREEN_W + x] = 0xff000000u | (r << 16) | (g << 8) | b;
}

static void rn_gfx_rect(uint32_t *fb, int x, int y, int w, int h, uint32_t rgb)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > RN_SCREEN_W) w = RN_SCREEN_W - x;
    if (y + h > s_rn_clip_h) h = s_rn_clip_h - y;
    if (w <= 0 || h <= 0) return;
    uint32_t px = 0xff000000u | rgb;
    for (int yy = y; yy < y + h; yy++) {
        uint32_t *row = fb + yy * RN_SCREEN_W + x;
        for (int xx = 0; xx < w; xx++) row[xx] = px;
    }
}

static void rn_gfx_rect_alpha(uint32_t *fb, int x, int y, int w, int h, uint32_t rgb, uint32_t a)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > RN_SCREEN_W) w = RN_SCREEN_W - x;
    if (y + h > s_rn_clip_h) h = s_rn_clip_h - y;
    if (w <= 0 || h <= 0) return;
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++)
            rn_gfx_px_alpha(fb, xx, yy, rgb, a);
}

static void rn_gfx_vgrad(uint32_t *fb, int x, int y, int w, int h, uint32_t top_rgb, uint32_t bot_rgb)
{
    if (h <= 0 || w <= 0) return;
    for (int i = 0; i < h; i++) {
        uint32_t c = rn_lerp_rgb(top_rgb, bot_rgb, i, h > 1 ? h - 1 : 1);
        rn_gfx_rect(fb, x, y + i, w, 1, c);
    }
}

/* Rectangular spans are opaque. Supersample only pixels on the rounded edges. */
static void rn_gfx_rounded_fill(uint32_t *fb, int x, int y, int w, int h, int r, uint32_t rgb)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    rn_gfx_rect(fb, x + r, y, w - 2 * r, h, rgb);
    rn_gfx_rect(fb, x, y + r, r, h - 2 * r, rgb);
    rn_gfx_rect(fb, x + w - r, y + r, r, h - 2 * r, rgb);
    const int radius_sq = (r * 8) * (r * 8);
    for (int dy = 0; dy < r; dy++) {
        for (int dx = 0; dx < r; dx++) {
            int sx = dx * 8 + 1;
            int sy = dy * 8 + 1;
            if (sx * sx + sy * sy >= radius_sq) continue;
            uint32_t alpha = 255;
            if ((sx + 6) * (sx + 6) + (sy + 6) * (sy + 6) > radius_sq) {
                unsigned hits = 0;
                for (int v = sy; v < sy + 8; v += 2)
                    for (int u = sx; u < sx + 8; u += 2)
                        hits += u * u + v * v <= radius_sq;
                alpha = hits * 16;
            }
            int left = x + r - 1 - dx, right = x + w - r + dx;
            int top = y + r - 1 - dy, bottom = y + h - r + dy;
            rn_gfx_px_alpha(fb, left, top, rgb, alpha);
            rn_gfx_px_alpha(fb, right, top, rgb, alpha);
            rn_gfx_px_alpha(fb, left, bottom, rgb, alpha);
            rn_gfx_px_alpha(fb, right, bottom, rgb, alpha);
        }
    }
}

static void rn_gfx_rrect(uint32_t *fb, int x, int y, int w, int h, int r, uint32_t fill, int has_border, uint32_t border)
{
    if (has_border) {
        if (r * 2 > w) r = w / 2;
        if (r * 2 > h) r = h / 2;
        rn_gfx_rounded_fill(fb, x, y, w, h, r, border);
        rn_gfx_rounded_fill(fb, x + 1, y + 1, w - 2, h - 2, r > 0 ? r - 1 : 0, fill);
    } else {
        rn_gfx_rounded_fill(fb, x, y, w, h, r, fill);
    }
}

/* 4x supersampled smooth anti-aliased circle (zero jagged edges!) */
static void rn_gfx_circle(uint32_t *fb, int cx, int cy, int r, uint32_t rgb)
{
    int r4 = r * 4;
    int r2 = r4 * r4;
    for (int dy = -r - 1; dy <= r + 1; dy++) {
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            int hits = 0;
            for (int sy = 0; sy < 4; sy++) {
                int oy = dy * 4 + sy - 1;
                for (int sx = 0; sx < 4; sx++) {
                    int ox = dx * 4 + sx - 1;
                    if (ox * ox + oy * oy <= r2) hits++;
                }
            }
            if (hits == 16) rn_gfx_px(fb, cx + dx, cy + dy, rgb);
            else if (hits > 0) rn_gfx_px_alpha(fb, cx + dx, cy + dy, rgb, (uint32_t)(hits * 16));
        }
    }
}

/* Crisp iOS-style anti-aliased slider knob (soft alpha shadow + border ring + pure white fill) */
static void rn_gfx_knob(uint32_t *fb, int cx, int cy, int r, uint32_t border_rgb)
{
    int sr = r + 1;
    int sr2 = sr * sr;
    for (int dy = -sr; dy <= sr; dy++) {
        for (int dx = -sr; dx <= sr; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 <= sr2) {
                uint32_t a = (d2 <= (r - 1) * (r - 1)) ? 55u : 28u;
                rn_gfx_px_alpha(fb, cx + dx, cy + dy + 1, 0x000000, a);
            }
        }
    }
    rn_gfx_circle(fb, cx, cy, r, border_rgb);
    rn_gfx_circle(fb, cx, cy, r - 1, 0xFFFFFF);
}

static void rn_gfx_progress_bar(uint32_t *fb, int x, int y, int w, int h, int pct, uint32_t track, uint32_t fill)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int rad = h / 2;
    rn_gfx_rrect(fb, x, y, w, h, rad, track, 0, 0);
    int fw = (w * pct + 50) / 100;
    if (pct > 0 && fw < h) fw = h;
    if (fw > w) fw = w;
    if (fw > 0) rn_gfx_rrect(fb, x, y, fw, h, rad, fill, 0, 0);
}

static void rn_gfx_toggle(uint32_t *fb, int x, int y, bool on, uint32_t accent, uint32_t off_track)
{
    rn_gfx_rrect(fb, x, y, 40, 22, 11, on ? accent : off_track, 0, 0);
    rn_gfx_circle(fb, on ? (x + 29) : (x + 11), y + 11, 8, 0xFFFFFF);
}

/* Draw RGB565 thumbnail with subtle 1px border & drop shadow */
static void rn_gfx_blit_thumb(uint32_t *fb, int x, int y, int w, int h,
                              const uint16_t *rgb565, uint32_t border_rgb)
{
    /* Subtle 1px drop shadow on right & bottom */
    rn_gfx_rect_alpha(fb, x + 2, y + h, w, 2, 0x000000, 36);
    rn_gfx_rect_alpha(fb, x + w, y + 2, 2, h, 0x000000, 36);
    for (int yy = 0; yy < h; yy++) {
        int dy = y + yy;
        if (dy < 0 || dy >= s_rn_clip_h) continue;
        uint32_t *dst = fb + dy * RN_SCREEN_W;
        const uint16_t *src = rgb565 + yy * w;
        for (int xx = 0; xx < w; xx++) {
            int dx = x + xx;
            if (dx < 0 || dx >= RN_SCREEN_W) continue;
            if (xx == 0 || xx == w - 1 || yy == 0 || yy == h - 1)
                dst[dx] = 0xff000000u | border_rgb;
            else
                dst[dx] = rn_rgb565_to_xrgb(src[xx]);
        }
    }
}

/* Stylized default miniature book cover when TXT novel has no cover image */
static void rn_gfx_default_book_cover(uint32_t *fb, int x, int y, int w, int h,
                                      uint64_t hash, bool is_txt)
{
    static const uint32_t k_top[5] = { 0x2F4858, 0x5C3D46, 0x364F45, 0x3F4668, 0x614A35 };
    static const uint32_t k_bot[5] = { 0x1A2933, 0x382228, 0x1E2E28, 0x252A40, 0x3D2C1D };
    int idx = (int)(hash % 5u);
    rn_gfx_rect_alpha(fb, x + 2, y + h, w, 2, 0x000000, 40);
    rn_gfx_vgrad(fb, x, y, w, h, k_top[idx], k_bot[idx]);
    /* Book spine highlight line */
    rn_gfx_rect_alpha(fb, x + 5, y + 2, 1, h - 4, 0xFFFFFF, 55);
    /* Minimalist gold/cream band */
    rn_gfx_rect(fb, x + 9, y + 14, w - 14, 2, 0xE6D5B8);
    rn_gfx_rect_alpha(fb, x + 9, y + 20, w - 20, 2, 0xE6D5B8, 160);
    rn_text_draw(fb, RN_SCREEN_W, s_rn_clip_h, x + 9, y + h - 18, w - 12,
                 is_txt ? "TXT" : "IMG", RN_FONT_XS, true, 0xF0E6D6, false);
}

/* Crisp mini battery icon */
static void rn_gfx_battery(uint32_t *fb, int x, int y, uint8_t pct, uint8_t charging, uint32_t rgb, uint32_t accent)
{
    rn_gfx_rrect(fb, x, y, 18, 9, 2, rgb, 0, 0);
    rn_gfx_rect(fb, x + 1, y + 1, 16, 7, 0x000000); /* carved inner */
    rn_gfx_rect(fb, x + 18, y + 2, 2, 5, rgb);
    int fill_w = (14 * (int)pct + 50) / 100;
    if (fill_w < 2 && pct > 0) fill_w = 2;
    if (fill_w > 14) fill_w = 14;
    uint32_t col = charging ? 0x38B86B : (pct <= 15 ? accent : rgb);
    rn_gfx_rect(fb, x + 2, y + 2, fill_w, 5, col);
}

static void rn_text_draw_centered(uint32_t *fb, int x, int y, int box_w, int box_h,
                                  const char *utf8, rn_font_size_t sz, bool bold, uint32_t rgb)
{
    rn_text_paint(fb, RN_SCREEN_W, s_rn_clip_h, x, y, box_w, box_h, utf8, sz, bold, rgb, true);
}

/* Simple integer formatting helpers (no printf/snprintf bloat) */
static void rn_fmt_uint(char *out, uint32_t v)
{
    char rev[12]; int n = 0;
    do { rev[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && n < 11);
    int k = 0;
    while (n) out[k++] = rev[--n];
    out[k] = 0;
}

static void rn_fmt_2d(char *out, uint32_t v)
{
    out[0] = (char)('0' + ((v / 10u) % 10u));
    out[1] = (char)('0' + (v % 10u));
    out[2] = 0;
}

#endif /* RN_THEMES_H */
