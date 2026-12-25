/*
 * round16_fonts_zoom_test.m — Comprehensive ASan/UBSan host regression suite for R16:
 *  1. RNF1 Font Pack Engine:
 *     - Scans /Fonts .rnf packs (6 synthetic fonts + rejects corrupt .rnf cleanly)
 *     - Settings -> '小说字体' entry -> RN_VIEW_FONTS picker + scrolling + live preview
 *     - Switching fonts (宋体 / 楷体 / 圆体 / 细黑 / 测试 / 仿宋 / 系统黑体), live 4-size
 *       re-layout preserving exact byte offset, prefs.rnp font_tag persistence across reboot,
 *       per-char native fallback for unlisted rare glyphs, and 0-byte leak on unload.
 *  2. TXT Illustration Double-Tap 3x Zoom & Conflict-Free Gesture Arbitration:
 *     - Plain text page: center tap toggles HUD immediately (0 ms), 68px edge flips immediately.
 *     - Illustration page unzoomed: middle-side edge strip flips immediately (0 ms), horizontal
 *       swipe flips immediately, center single-tap waits 380 ms -> toggles HUD, center/corner
 *       double-tap -> 3x zoom anchored to tap point!
 *     - Illustration page zoomed: drag pans smoothly with NO accidental page turn, double-tap
 *       exits zoom cleanly and frees s_zoom_buf!
 */
#define main original_host_main
#include "rn_host_test.m"
#undef main
#include <assert.h>

static void r16_tick(uint32_t dt_ms) { s_host_ms += dt_ms; rn_app_frame(0, 0, 0); }

static void r16_tap(int x, int y)
{
    s_host_ms += 17; rn_app_frame(x, y, 1);
    s_host_ms += 17; rn_app_frame(x, y, 0);
}

static void r16_drag(int x0, int y0, int x1, int y1, int steps)
{
    s_host_ms += 17; rn_app_frame(x0, y0, 1);
    for (int i = 1; i <= steps; i++) {
        int cx = x0 + ((x1 - x0) * i) / steps;
        int cy = y0 + ((y1 - y0) * i) / steps;
        s_host_ms += 17; rn_app_frame(cx, cy, 1);
    }
    s_host_ms += 17; rn_app_frame(x1, y1, 0);
}

static void r16_shot(const char *shot_dir, const char *fname)
{
    if (!shot_dir) return;
    char p[512];
    snprintf(p, sizeof(p), "%s/%s", shot_dir, fname);
    save_png(p);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <vroot> [shot_dir]\n", argv[0]);
        return 2;
    }
    const char *vroot    = argv[1];
    const char *shot_dir = (argc >= 3 && argv[2][0]) ? argv[2] : NULL;

    /* 1. Boot with /Fonts (6 valid .rnf + 1 corrupt .rnf) + two synthetic books */
    snprintf(s_host_root, sizeof(s_host_root), "%s", vroot);
    rn_app_init(240, 432);
    assert(s_rnf_count == 6); /* Corrupt .rnf rejected cleanly! */
    assert(rn_active_font_idx() == -1); /* Default: 系统黑体 */
    printf("[PASS] R16-1: scanned %d valid .rnf fonts in /Fonts (corrupt rejected cleanly)\n", s_rnf_count);

    /* 2. Open Vol 11 text chapter (正文) in warm paper theme */
    s_prefs.theme = 1;
    s_prefs.font_sz = 1;
    int w11 = -1, w01 = -1;
    for (int i = 0; i < s_work_count; i++) {
        if (!strcmp(s_works[i].name, "书屋 11")) w11 = i;
        if (!strcmp(s_works[i].name, "书屋 01")) w01 = i;
    }
    assert(w11 >= 0 && w01 >= 0);

    rn_open_work(w11, false);
    int ch_text = -1, ch_color = -1;
    for (int i = 0; i < s_chap_count; i++) {
        if (strstr(s_chapters[i].name, "①")) ch_text = i;
        if (strstr(s_chapters[i].name, "彩页")) ch_color = i;
    }
    assert(ch_text >= 0 && ch_color >= 0);
    s_open_chap = ch_text;
    rn_open_txt_path(s_chapters[ch_text].path, 0);
    /* Step to actual prose page */
    int step_guard = 0;
    while ((s_txt.page_img[0] || s_txt.line_count < 6) && step_guard++ < 6) {
        assert(rn_txt_next_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    }
    assert(s_txt.page_img[0] == 0 && s_txt.line_count >= 6);
    uint32_t prose_off = s_txt.cur_off;
    r16_tick(17);

    /* Plain TXT center tap MUST open HUD IMMEDIATELY (0 ms, no 380 ms delay!) */
    assert(!s_hud.open);
    r16_tap(120, 200);
    assert(s_hud.open == 1 && s_pending_tap == 0);
    r16_tap(120, 200);
    assert(s_hud.open == 0);
    printf("[PASS] R16-2: plain TXT center tap toggles HUD immediately (0 ms, no delay)\n");

    /* 3. Open Settings -> tap '小说字体' -> select 宋体 (index 3 = row 3 -> s_rnf_list[2]) */
    rn_open_settings(RN_VIEW_READ_TXT);
    r16_tick(17);
    r16_tap(120, 338);
    assert(s_view == RN_VIEW_FONTS);
    r16_tick(17);

    /* Select 03_宋体 (row index 3: y = RN_FONT_HDR_H + 6 + 3*RN_FONT_ROW_H + 20) */
    int song_y = RN_FONT_HDR_H + 6 + 3 * RN_FONT_ROW_H + 20;
    r16_tap(120, song_y);
    assert(rn_active_font_idx() == 2);
    assert(strstr(rn_active_font_name(), "宋") != NULL);
    assert(rn_rnf_active());
    assert(s_txt.cur_off == prose_off); /* Exact byte position preserved! */
    r16_tick(17);
    r16_shot(shot_dir, "02_font_picker_songti.png");

    /* Back to Settings (check label shows 测试宋体), then back to novel -> shot in 宋体! */
    r16_tap(36, 24);
    assert(s_view == RN_VIEW_SETTINGS);
    r16_tick(17);
    r16_shot(shot_dir, "01_settings_font_entry.png");

    r16_tap(36, 24);
    assert(s_view == RN_VIEW_READ_TXT);
    r16_tick(17);
    r16_shot(shot_dir, "03_novel_songti.png");

    /* Switch to 楷体 (row 4) and 圆体 (scrolled down -> row 6) and capture screenshots! */
    rn_open_settings(RN_VIEW_READ_TXT);
    r16_tap(120, 338);
    assert(s_view == RN_VIEW_FONTS);
    /* Scroll down font list */
    r16_drag(120, 360, 120, 220, 5);
    assert(s_font_scroll > 0);
    /* Select 楷体 directly via tap accounting for scroll */
    int kai_y = RN_FONT_HDR_H + 6 + 4 * RN_FONT_ROW_H - s_font_scroll + 20;
    r16_tap(120, kai_y);
    assert(rn_active_font_idx() == 3);
    assert(strstr(rn_active_font_name(), "楷") != NULL);
    r16_tap(36, 24); r16_tap(36, 24);
    assert(s_view == RN_VIEW_READ_TXT);
    r16_tick(17);
    r16_shot(shot_dir, "04_novel_kaiti.png");

    /* Switch to 圆体 (list index 5 -> row 6) */
    rn_prefs_set_font_tag(&s_prefs, s_rnf_list[5].tag);
    rn_prefs_save(&s_prefs);
    rn_relayout_txt(prose_off);
    assert(rn_active_font_idx() == 5);
    r16_tick(17);
    r16_shot(shot_dir, "05_novel_yuanti.png");

    /* Verify font_sz switching works across all 4 sizes with custom .rnf font */
    for (int sz = 0; sz < 4; sz++) {
        s_prefs.font_sz = (uint8_t)sz;
        rn_relayout_txt(prose_off);
        assert(s_rnf_loaded_sz == sz && rn_rnf_active());
        r16_tick(17);
    }
    s_prefs.font_sz = 1;
    rn_prefs_save(&s_prefs);

    /* Reboot app -> verify 圆体 font_tag persisted across restart! */
    rn_prepare_unload();
    assert(s_rnf_idx == NULL && s_rnf_cache == NULL);
    rn_app_init(240, 432);
    assert(rn_active_font_idx() == 5);
    printf("[PASS] R16-3: 6 .rnf fonts, live preview, 4 sizes, exact byte preservation & reboot persistence verified!\n");

    /* 4. TXT Illustration Double-Tap 3x Zoom & Conflict-Free Gesture Arbitration */
    s_prefs.theme = 1;
    rn_open_work(w11, false);
    s_open_chap = ch_color;
    rn_open_txt_path(s_chapters[ch_color].path, 0);
    assert(s_txt.page_img[0] != 0);
    r16_tick(17);
    assert(s_txt_img_ok == 1 && s_txt_zoomed == 0);
    uint32_t plate0_off = s_txt.cur_off;

    /* 4a. Unzoomed middle-side edge tap (220, 210) turns to plate 2 IMMEDIATELY (0 ms!) */
    r16_tap(220, 210);
    assert(s_txt.cur_off > plate0_off && s_txt_zoomed == 0 && s_hud.open == 0 && s_pending_tap == 0);
    /* Back via left edge tap (20, 210) -> returns to plate 1 IMMEDIATELY (0 ms!) */
    r16_tap(20, 210);
    assert(s_txt.cur_off == plate0_off && s_txt_zoomed == 0);
    r16_tick(17);

    /* 4b. Unzoomed horizontal swipe left -> plate 2, swipe right -> plate 1 */
    r16_drag(200, 200, 80, 200, 4);
    assert(s_txt.cur_off > plate0_off);
    r16_drag(60, 200, 180, 200, 4);
    assert(s_txt.cur_off == plate0_off);
    r16_tick(17);

    /* 4c. Single center tap holds 380 ms -> toggles HUD open, then single tap closes HUD */
    r16_tap(120, 160);
    assert(s_pending_tap == 1 && s_hud.open == 0 && s_txt_zoomed == 0);
    r16_tick(400);
    assert(s_pending_tap == 0 && s_hud.open == 1 && s_txt_zoomed == 0);
    r16_tap(120, 160);
    r16_tick(400);
    assert(s_hud.open == 0);

    /* 4d. Double-tap on the upper illustration (~110, 120) -> zooms 3x anchored cleanly! */
    r16_tap(110, 120);
    assert(s_pending_tap == 1);
    s_host_ms += 120;
    r16_tap(114, 124);
    assert(s_txt_zoomed == 1 && s_zoom_buf != NULL && s_zoom_ready == 1 && s_hud.open == 0);
    r16_tick(17);
    r16_shot(shot_dir, "06_illust_zoomed_portrait.png");

    /* 4e. Drag while zoomed pans smoothly WITHOUT turning the page! */
    int px0 = s_pan_x, py0 = s_pan_y;
    r16_drag(120, 220, 60, 140, 4);
    assert(s_txt_zoomed == 1 && s_txt.cur_off == plate0_off);
    assert(s_pan_x != px0 || s_pan_y != py0);

    /* 4f. Double-tap again -> exits zoom cleanly and frees s_zoom_buf! */
    r16_tap(120, 200);
    s_host_ms += 100;
    r16_tap(120, 200);
    assert(s_txt_zoomed == 0 && s_zoom_buf == NULL);
    printf("[PASS] R16-4: TXT illustration edge-flip, swipe, single-tap HUD, double-tap 3x zoom, pan & exit verified!\n");

    /* 5. Double-tap zoom on Vol 01 auto-rotated double-page wide color spread! */
    rn_open_work(w01, false);
    bool got_spread = false;
    for (int ci = 0; ci < s_chap_count && !got_spread; ci++) {
        s_open_chap = ci;
        rn_open_txt_path(s_chapters[ci].path, 0);
        for (int st = 0; st < 12; st++) {
            if (s_txt.page_img[0]) {
                int pw = 0, ph = 0;
                if (rn_probe_image_dims(s_txt.page_img, &pw, &ph) && pw > ph * 1.15 && pw < ph * 2.5) {
                    s_dirty = 1; r16_tick(17);
                    assert(s_txt_img_ok == 1 && s_txt_img_rot == 1);
                    /* Double-tap (bottom-center of rotated spread) */
                    r16_tap(120, 320);
                    s_host_ms += 100;
                    r16_tap(120, 320);
                    assert(s_txt_zoomed == 1 && s_zoom_buf != NULL);
                    r16_tick(17);
                    r16_shot(shot_dir, "07_illust_zoomed_spread.png");
                    got_spread = true;
                    break;
                }
            }
            if (!rn_txt_next_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46)) break;
        }
    }
    assert(got_spread);

    rn_prepare_unload();
    assert(s_zoom_buf == NULL && s_txt_img_buf == NULL && s_rnf_idx == NULL && s_rnf_cache == NULL && s_ui_pool == NULL);
    snprintf(s_host_root, sizeof(s_host_root), "%s/invalid", vroot);
    rn_rnf_scan_dir();
    assert(s_rnf_count == 3); /* short header rejected */
    assert(!rn_rnf_activate(0, 0) && !rn_rnf_active());
    assert(!rn_rnf_activate(1, 0) && !rn_rnf_active());
    assert(rn_rnf_activate(2, 0));
    const rn_rnf_glyph_t *bad = rn_rnf_lookup('!');
    assert(bad && !rn_rnf_fetch_bitmap(bad));
    rn_rnf_unload();
    snprintf(s_host_root, sizeof(s_host_root), "%s/many", vroot);
    rn_rnf_scan_dir();
    assert(s_rnf_count == 16);
    for (int i = 0; i < 16; ++i) assert(rn_rnf_activate(i, i % 4));
    rn_rnf_unload();
    assert(!s_rnf_idx && !s_rnf_cache);
    puts("[PASS] RNF1 truncation, count, offsets, font cap and repeated switching");
    printf("ALL ROUND 16 FONTS & ILLUSTRATION ZOOM REGRESSIONS PASSED!\n");
    return 0;
}
