/*
 * rn_hud.h — Streamlined 2-Layer Reading HUD for Reader Next (Round 2)
 *
 * Layer 1 (Compact, ~27% total screen occlusion, >73% reading viewport open):
 *   - Top bar (44 px): Back, Title (centered), TOC button
 *   - Bottom bar (76 px, y = 356..432):
 *       Row A (y = 356..390): [‹] page/pct [›] micro-steppers + [More] toggle
 *       Row B (y = 390..432): Crisp AA scrubber (RTL-mirrored in manga mode!)
 *         - Dragging previews page/pct ONLY (zero disk reads or progress writes!)
 *         - Releasing commits jump; dragging upward past bar top cancels cleanly!
 *
 * Layer 2 (Expanded drawer when user taps "More", y = 300..432 — compact 132 px):
 *   - 4 quick display/reading toggles:
 *       Comic: R to L/L to R, Zoom/Fit, Wide/Tall, Setup
 *       TXT:   Text +, Day/Night, Theme, Setup
 *   - Scrubber remains anchored at the bottom for consistent muscle memory.
 */
#ifndef RN_HUD_H
#define RN_HUD_H

#include "rn_platform.h"
#include "rn_themes.h"

#define RN_HUD_L1_TOP_H     44
#define RN_HUD_L1_BOT_H     76
#define RN_HUD_L2_BOT_H     132

#define RN_HUD_SCRUB_X      18
#define RN_HUD_SCRUB_W      204
#define RN_HUD_SCRUB_Y      (RN_SCREEN_H - 24) /* 408 */
#define RN_HUD_SCRUB_HIT_Y0 (RN_SCREEN_H - 42) /* 390 */
#define RN_HUD_SCRUB_HIT_Y1 (RN_SCREEN_H - 2)  /* 430 */

typedef struct {
    uint8_t open;
    uint8_t expanded;
    uint8_t scrubber_drag;
    uint8_t scrubber_cancel;
} rn_hud_state_t;

typedef struct {
    bool                is_comic;
    const char         *title;
    int                 pct;        /* 0..100 */
    int                 cur_page;   /* 0-based (comic) */
    int                 page_count; /* comic total pages */
    bool                rtl;
    bool                zoomed;
    bool                landscape;
    bool                night;
    uint8_t             brightness; /* 5..100 */
    const rn_palette_t *pal;
    bool                bookmarked;
    bool                is_flat_comic;
} rn_hud_model_t;

typedef enum {
    RN_HUD_ACT_NONE            = 0,
    RN_HUD_ACT_DISMISS         = 1,
    RN_HUD_ACT_BACK            = 2,
    RN_HUD_ACT_TOC             = 3,
    RN_HUD_ACT_TOGGLE_EXPAND   = 4,
    RN_HUD_ACT_SCRUB_PREVIEW   = 5,
    RN_HUD_ACT_SCRUB_COMMIT    = 6,
    RN_HUD_ACT_SCRUB_CANCEL    = 7,
    RN_HUD_ACT_STEP_PREV       = 8,
    RN_HUD_ACT_STEP_NEXT       = 9,
    RN_HUD_ACT_COMIC_RTL       = 10,
    RN_HUD_ACT_COMIC_ZOOM      = 11,
    RN_HUD_ACT_COMIC_ROTATE    = 12,
    RN_HUD_ACT_TXT_FONT_STEP   = 13,
    RN_HUD_ACT_TXT_NIGHT       = 14,
    RN_HUD_ACT_TXT_THEME_STEP  = 15,
    RN_HUD_ACT_OPEN_SETTINGS   = 16,
    RN_HUD_ACT_BOOKMARK_TOGGLE = 17,
} rn_hud_action_t;

static inline int rn_hud_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline void rn_hud_fmt_uint(char *out, uint32_t v)
{
    char tmp[16];
    int n = 0;
    if (v == 0) { out[0] = '0'; out[1] = 0; return; }
    while (v > 0 && n < 15) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = 0;
}

static inline void rn_hud_open(rn_hud_state_t *st)
{
    st->open = 1;
    st->expanded = 0;
    st->scrubber_drag = 0;
    st->scrubber_cancel = 0;
}

static inline void rn_hud_close(rn_hud_state_t *st)
{
    st->open = 0;
    st->expanded = 0;
    st->scrubber_drag = 0;
    st->scrubber_cancel = 0;
}

static inline int rn_hud_bottom_y(const rn_hud_state_t *st)
{
    return RN_SCREEN_H - (st->expanded ? RN_HUD_L2_BOT_H : RN_HUD_L1_BOT_H);
}

static inline bool rn_hud_hits_panel(const rn_hud_state_t *st, int y)
{
    return st && st->open && (y < RN_HUD_L1_TOP_H + 2 || y >= rn_hud_bottom_y(st));
}

static inline int rn_hud_scrubber_pct_dir(int x, bool rtl_mirror)
{
    int raw = rn_hud_clamp(((x - RN_HUD_SCRUB_X) * 100 + RN_HUD_SCRUB_W / 2) / RN_HUD_SCRUB_W, 0, 100);
    return rtl_mirror ? (100 - raw) : raw;
}

static inline int rn_hud_scrubber_pct(int x)
{
    return rn_hud_scrubber_pct_dir(x, false);
}

static inline bool rn_hud_hit_scrubber(const rn_hud_state_t *st, int x, int y)
{
    (void)x;
    return st->open && y >= RN_HUD_SCRUB_HIT_Y0 && y <= RN_HUD_SCRUB_HIT_Y1;
}

/* Crisp vector notched bookmark ribbon icon (zero font glyph dependency!) */
static inline void rn_gfx_bookmark_icon(uint32_t *fb, int x, int y, int w, int h,
                                        bool filled, uint32_t col)
{
    if (!fb || w < 5 || h < 7) return;
    uint32_t px = 0xFF000000u | (col & 0x00FFFFFFu);
    int mid = w / 2;
    int notch_h = (w + 1) / 2;
    if (notch_h > h - 3) notch_h = h - 3;
    int notch_y0 = h - notch_h;
    for (int dy = 0; dy < h; dy++) {
        int py = y + dy;
        if (py < 0 || py >= s_rn_clip_h) continue;
        int notch = (dy >= notch_y0) ? (dy - notch_y0) : -1;
        for (int dx = 0; dx < w; dx++) {
            int pxx = x + dx;
            if (pxx < 0 || pxx >= RN_SCREEN_W) continue;
            int dist = dx < mid ? (mid - dx) : (dx - mid);
            if (notch >= 0 && dist <= notch && dy > notch_y0) continue;
            bool on_edge = (dy == 0 || dx == 0 || dx == w - 1 ||
                            (notch >= 0 && dist == notch + 1) ||
                            (dy == h - 1 && (dx == 0 || dx == w - 1)));
            if (filled || on_edge)
                fb[py * RN_SCREEN_W + pxx] = px;
        }
    }
}

/* Draw 2-layer streamlined reading HUD into 240x432 XRGB8888 framebuffer */
static inline void rn_hud_draw(uint32_t *fb, const rn_hud_state_t *st, const rn_hud_model_t *m)
{
    if (!fb || !st || !st->open || !m || !m->pal) return;
    const rn_palette_t *p = m->pal;

    uint32_t hbg   = m->is_comic ? 0x14161B : p->hud_bg;
    uint32_t hcard = m->is_comic ? 0x20242E : p->card;
    uint32_t hink  = m->is_comic ? 0xF4F4F6 : p->hud_ink;
    uint32_t hmut  = m->is_comic ? 0xA8B0C2 : p->hud_muted;
    uint32_t hbdr  = m->is_comic ? 0x333A48 : p->border;
    bool mirror    = m->is_comic && m->rtl;

    /* ---- Top Bar (44 px): Back | Title | Bookmark Toggle | TOC/Bookmarks ---- */
    rn_gfx_rect_alpha(fb, 0, 0, RN_SCREEN_W, RN_HUD_L1_TOP_H, hbg, 242);
    rn_gfx_rect(fb, 0, RN_HUD_L1_TOP_H, RN_SCREEN_W, 1, hbdr);

    rn_text_draw_centered(fb, 6, 0, 64, RN_HUD_L1_TOP_H, "‹ Back", RN_FONT_MD, false, hink);
    const char *title = (m->title && m->title[0]) ? m->title : "Reading";
    rn_text_draw_centered(fb, 70, 0, 70, RN_HUD_L1_TOP_H, title, RN_FONT_MD, true, hink);

    /* One-tap bookmark ribbon pill (x = 144..174) */
    uint32_t bm_bg = m->bookmarked ? p->accent : hcard;
    uint32_t bm_bd = m->bookmarked ? p->accent : hbdr;
    uint32_t bm_fg = m->bookmarked ? p->accent_ink : hink;
    rn_gfx_rrect(fb, 144, 8, 30, 28, 7, bm_bg, 1, bm_bd);
    rn_gfx_bookmark_icon(fb, 154, 15, 11, 14, m->bookmarked, bm_fg);

    rn_gfx_rrect(fb, 180, 8, 50, 28, 7, hcard, 1, hbdr);
    rn_text_draw_centered(fb, 180, 8, 50, 28, m->is_flat_comic ? "Marks" : "Index", RN_FONT_MD, true, hink);

    /* ---- Bottom Panel (Layer 1: 76 px, Layer 2: 132 px) ---- */
    const int bot_h = st->expanded ? RN_HUD_L2_BOT_H : RN_HUD_L1_BOT_H;
    const int bot_y = RN_SCREEN_H - bot_h;
    const int l1_y  = RN_SCREEN_H - RN_HUD_L1_BOT_H; /* 356: anchored scrubber zone */

    rn_gfx_rect_alpha(fb, 0, bot_y, RN_SCREEN_W, bot_h, hbg, 244);
    rn_gfx_rect(fb, 0, bot_y, RN_SCREEN_W, 1, hbdr);

    if (st->expanded) {
        /* Layer 2 Row (y = 308..346): 4 Display & Reading Controls */
        const int by = bot_y + 8;
        const char *btns[4];
        bool active[4] = { false, false, false, false };
        if (m->is_comic) {
            btns[0] = m->rtl ? "R to L" : "L to R";
            btns[1] = m->zoomed ? "Fit" : "Zoom";
            btns[2] = m->landscape ? "Tall" : "Wide";
            btns[3] = "Setup";
            active[0] = m->rtl;
            active[1] = m->zoomed;
            active[2] = m->landscape;
        } else {
            btns[0] = "Text +";
            btns[1] = m->night ? "Day" : "Night";
            btns[2] = "Theme";
            btns[3] = "Setup";
            active[1] = m->night;
        }
        for (int i = 0; i < 4; i++) {
            int bx = 8 + i * 57;
            uint32_t bg = active[i] ? p->accent : hcard;
            uint32_t fg = active[i] ? p->accent_ink : hink;
            uint32_t bd = active[i] ? p->accent : hbdr;
            rn_gfx_rrect(fb, bx, by, 52, 38, 9, bg, 1, bd);
            rn_text_draw_centered(fb, bx, by, 52, 38, btns[i], RN_FONT_MD, true, fg);
        }

        /* Subtle divider above anchored Layer 1 strip */
        rn_gfx_rect(fb, 14, l1_y - 2, RN_SCREEN_W - 28, 1, hbdr);
    }

    /* ---- Anchored Layer 1 Strip (y = 356..432): [‹] Page [›] + [More] + Scrubber ---- */
    int pct = rn_hud_clamp(m->pct, 0, 100);
    const int row_y = l1_y + 4;

    /* Micro-steppers [‹] (x=10..38) and [›] (x=130..158) */
    rn_gfx_rrect(fb, 10, row_y, 28, 28, 7, hcard, 1, hbdr);
    rn_text_draw_centered(fb, 10, row_y, 28, 28, "‹", RN_FONT_LG, true, hink);
    rn_gfx_rrect(fb, 130, row_y, 28, 28, 7, hcard, 1, hbdr);
    rn_text_draw_centered(fb, 130, row_y, 28, 28, "›", RN_FONT_LG, true, hink);

    char pinfo[32];
    if (st->scrubber_drag && st->scrubber_cancel) {
        strcpy(pinfo, "Let go: cancel");
    } else if (m->is_comic) {
        rn_hud_fmt_uint(pinfo, (uint32_t)(m->cur_page + 1));
        strcat(pinfo, " / ");
        rn_hud_fmt_uint(pinfo + strlen(pinfo), (uint32_t)m->page_count);
    } else {
        rn_hud_fmt_uint(pinfo, (uint32_t)pct);
        strcat(pinfo, "%");
    }
    rn_text_draw_centered(fb, 40, row_y, 88, 28, pinfo, RN_FONT_MD, true,
                          (st->scrubber_drag && st->scrubber_cancel) ? p->accent : hink);

    /* Expand / Collapse pill button ("More" / "Less") */
    rn_gfx_rrect(fb, 168, row_y, 62, 28, 7, st->expanded ? p->accent : hcard, 1,
                 st->expanded ? p->accent : hbdr);
    rn_text_draw_centered(fb, 168, row_y, 62, 28, st->expanded ? "Less" : "More",
                          RN_FONT_MD, true, st->expanded ? p->accent_ink : hink);

    /* Crisp Scrubber + 4x AA iOS Knob (RTL-mirrored in manga mode!) */
    int fill_w = (RN_HUD_SCRUB_W * pct + 50) / 100;
    if (pct > 0 && fill_w < 6) fill_w = 6;
    if (fill_w > RN_HUD_SCRUB_W) fill_w = RN_HUD_SCRUB_W;
    rn_gfx_rrect(fb, RN_HUD_SCRUB_X, RN_HUD_SCRUB_Y - 3, RN_HUD_SCRUB_W, 6, 3, hbdr, 0, 0);
    if (fill_w > 0) {
        int fx = mirror ? (RN_HUD_SCRUB_X + RN_HUD_SCRUB_W - fill_w) : RN_HUD_SCRUB_X;
        rn_gfx_rrect(fb, fx, RN_HUD_SCRUB_Y - 3, fill_w, 6, 3,
                     (st->scrubber_drag && st->scrubber_cancel) ? hmut : p->accent, 0, 0);
    }
    int knob_x = mirror
        ? (RN_HUD_SCRUB_X + RN_HUD_SCRUB_W - (RN_HUD_SCRUB_W * pct) / 100)
        : (RN_HUD_SCRUB_X + (RN_HUD_SCRUB_W * pct) / 100);
    rn_gfx_knob(fb, knob_x, RN_HUD_SCRUB_Y, 9, hbdr);
}

/* Handle tap while HUD is open; updates st->expanded internally when toggled. */
static inline rn_hud_action_t rn_hud_handle_tap(rn_hud_state_t *st, const rn_hud_model_t *m,
                                                int x, int y, int *out_scrub_pct)
{
    if (!st || !st->open || !m) return RN_HUD_ACT_NONE;
    bool mirror = m->is_comic && m->rtl;

    /* Top bar */
    if (y < RN_HUD_L1_TOP_H + 2) {
        if (x < 74)   return RN_HUD_ACT_BACK;
        if (x >= 140 && x < 178) return RN_HUD_ACT_BOOKMARK_TOGGLE;
        if (x >= 178) return RN_HUD_ACT_TOC;
        return RN_HUD_ACT_NONE;
    }

    const int bot_y = rn_hud_bottom_y(st);
    const int l1_y  = RN_SCREEN_H - RN_HUD_L1_BOT_H;

    /* Tap outside HUD panels dismisses HUD */
    if (y < bot_y) {
        rn_hud_close(st);
        return RN_HUD_ACT_DISMISS;
    }

    /* Layer 2 controls (only active when expanded and above anchored Layer 1 strip) */
    if (st->expanded && y < l1_y) {
        int bi = rn_hud_clamp((x - 8) / 57, 0, 3);
        if (m->is_comic) {
            if (bi == 0) return RN_HUD_ACT_COMIC_RTL;
            if (bi == 1) return RN_HUD_ACT_COMIC_ZOOM;
            if (bi == 2) return RN_HUD_ACT_COMIC_ROTATE;
            return RN_HUD_ACT_OPEN_SETTINGS;
        } else {
            if (bi == 0) return RN_HUD_ACT_TXT_FONT_STEP;
            if (bi == 1) return RN_HUD_ACT_TXT_NIGHT;
            if (bi == 2) return RN_HUD_ACT_TXT_THEME_STEP;
            return RN_HUD_ACT_OPEN_SETTINGS;
        }
    }

    /* Anchored Layer 1 strip: [‹] / [›] micro-steppers & [More] toggle vs Scrubber tap */
    if (y < RN_HUD_SCRUB_HIT_Y0) {
        if (x < 44) return mirror ? RN_HUD_ACT_STEP_NEXT : RN_HUD_ACT_STEP_PREV;
        if (x >= 122 && x < 162) return mirror ? RN_HUD_ACT_STEP_PREV : RN_HUD_ACT_STEP_NEXT;
        if (x >= 162) {
            st->expanded = st->expanded ? 0 : 1;
            return RN_HUD_ACT_TOGGLE_EXPAND;
        }
        return RN_HUD_ACT_NONE;
    }

    if (out_scrub_pct) *out_scrub_pct = rn_hud_scrubber_pct_dir(x, mirror);
    return RN_HUD_ACT_SCRUB_COMMIT;
}

/* Handle continuous scrubber drag (preview while held, commit ONLY on release,
 * drag upward above bottom panel to cancel cleanly with zero I/O!). */
static inline rn_hud_action_t rn_hud_handle_drag_dir(rn_hud_state_t *st, int x, int y, bool down,
                                                     bool prev_down, bool rtl_mirror, int *out_scrub_pct)
{
    if (!st || !st->open) return RN_HUD_ACT_NONE;
    const int cancel_y = rn_hud_bottom_y(st) - 16;
    if (down && !prev_down) {
        if (rn_hud_hit_scrubber(st, x, y)) {
            st->scrubber_drag = 1;
            st->scrubber_cancel = 0;
            if (out_scrub_pct) *out_scrub_pct = rn_hud_scrubber_pct_dir(x, rtl_mirror);
            return RN_HUD_ACT_SCRUB_PREVIEW;
        }
        return RN_HUD_ACT_NONE;
    }
    if (down && prev_down && st->scrubber_drag) {
        st->scrubber_cancel = (y < cancel_y) ? 1 : 0;
        if (out_scrub_pct) *out_scrub_pct = rn_hud_scrubber_pct_dir(x, rtl_mirror);
        return RN_HUD_ACT_SCRUB_PREVIEW;
    }
    if (!down && prev_down && st->scrubber_drag) {
        bool canceled = (y < cancel_y) || st->scrubber_cancel;
        st->scrubber_drag = 0;
        st->scrubber_cancel = 0;
        if (out_scrub_pct) *out_scrub_pct = rn_hud_scrubber_pct_dir(x, rtl_mirror);
        return canceled ? RN_HUD_ACT_SCRUB_CANCEL : RN_HUD_ACT_SCRUB_COMMIT;
    }
    return RN_HUD_ACT_NONE;
}

/* Backward-compatible wrapper (LTR default) */
static inline rn_hud_action_t rn_hud_handle_drag(rn_hud_state_t *st, int x, int y, bool down,
                                                 bool prev_down, int *out_scrub_pct)
{
    return rn_hud_handle_drag_dir(st, x, y, down, prev_down, false, out_scrub_pct);
}

#endif /* RN_HUD_H */
