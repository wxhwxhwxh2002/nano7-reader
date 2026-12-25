/*
 * round12_polish_test.m — ASan/UBSan host regression suite for Round 12:
 *  1. Exact image-rect zoom anchor mapping (ROUND1.md §2) across 1584x2248 .zoom4,
 *     1600x1200 wide 4:3 .zoom, and 180x432 tall strip .zoom + zero extra source reads.
 *  2. Touch-preemptible .rn1/.fit background verification (aborts within 1 32 KB chunk!).
 *  3. Hardened rn_txt_engine.h for Codex's updated EPUB exporter:
 *     - EOF trailing blank/whitespace/U+3000 lines trigger chapter boundary (no infinite loop!)
 *     - 1-line short epigraph chapter ("献给海边的旧灯塔。") & whitespace-only chapter resilience
 *     - Dense newline-free CJK paragraph prev-page accuracy after bookmark jump (hist_len==0)
 *     - Expanded CN/JP heading detection (终章, 引子, プロローグ, あとがき)
 *  4. Chapter-list bookmark ribbon badge rendering in RN_VIEW_CHAPTERS.
 */
#define main original_host_main
#include "rn_host_test.m"
#undef main
#include <assert.h>

static void r12_tick(uint32_t dt_ms) { s_host_ms += dt_ms; rn_app_frame(0, 0, 0); }

static int r12_find_work(const char *name)
{
    for (int i = 0; i < s_work_count; i++) {
        if (!strcmp(s_works[i].name, name)) return i;
    }
    assert(0 && "work not found");
    return -1;
}

static void r12_boot(void)
{
    rn_app_init(240, 432);
    for (int i = 0; i < 6; i++) r12_tick(17);
}

static int s_yield_calls = 0;
static bool r12_yield_on_second(void)
{
    s_yield_calls++;
    return s_yield_calls >= 2;
}

static void test_exact_zoom_anchor_and_preempt(void)
{
    r12_boot();
    int wi = r12_find_work("AnchorBook");
    rn_open_work(wi, true);
    assert(s_view == RN_VIEW_READ_COMIC && s_page_count == 3);

    /* Page 0: 1584x2248 manga with .fit + .zoom4 (960x1440):
     *   fit rect = (0, 45, 240, 341), zoom4 rect = (0, 39, 960, 1362)
     *   tap (120, 115) -> cy=70 -> zy = 39 + round(70*1362/341) = 319 -> pan_y = 319 - 216 = 103 */
    rn_load_comic_page(0);
    r12_tick(17);
    assert(s_fit_ok && s_fit_stamp.src_w == 1584 && s_fit_stamp.src_h == 2248);
    host_double_tap(120, 115);
    assert(s_zoomed && s_zoom_ready && s_zoom_w == 960 && s_zoom_h == 1440);
    assert(s_pan_x == 360 && s_pan_y == 103);
    /* Repeat zoom on top black bar (120, 10) -> clamps to top of artwork -> pan_y == 0, 0 bytes read! */
    host_double_tap(120, 115);
    uint32_t b0 = s_host_stream_bytes;
    host_double_tap(120, 10);
    assert(s_zoomed && s_pan_y == 0 && s_host_stream_bytes == b0);
    host_double_tap(120, 10);

    /* Page 1: 1600x1200 wide 4:3 with .fit + .zoom (720x1080):
     *   fit rect = (0, 126, 240, 180), zoom3 rect = (0, 270, 720, 540)
     *   tap (180, 150) -> cx=180, cy=24 -> zx=540, zy=342 -> pan_x=420, pan_y=126 */
    rn_load_comic_page(1);
    r12_tick(17);
    assert(s_fit_ok && s_fit_stamp.src_w == 1600 && s_fit_stamp.src_h == 1200);
    host_double_tap(180, 150);
    assert(s_zoomed && s_zoom_ready && s_zoom_w == 720 && s_zoom_h == 1080);
    assert(s_pan_x == 420 && s_pan_y == 126);
    host_double_tap(180, 150);

    /* Page 2: 180x432 extra-tall strip with .fit + .zoom (720x1080):
     *   fit rect = (30, 0, 180, 432), zoom3 rect = (135, 0, 450, 1080)
     *   tap (50, 216) -> cx=20, cy=216 -> zx=135+50=185, zy=540 -> pan_x=65, pan_y=324 */
    rn_load_comic_page(2);
    r12_tick(17);
    assert(s_fit_ok && s_fit_stamp.src_w == 180 && s_fit_stamp.src_h == 432);
    host_double_tap(50, 216);
    assert(s_zoomed && s_zoom_ready && s_zoom_w == 720 && s_zoom_h == 1080);
    assert(s_pan_x == 65 && s_pan_y == 324);
    host_double_tap(50, 216);
    printf("[PASS] R12-1: Exact image-rect zoom anchor mapping (4x manga, 4:3 wide, tall strip) verified!\n");

    /* R12-2: Touch preemption aborts multi-chunk .fit source verification after 1 chunk (<= 32 KB)! */
    char ppath[RN_PATH_CAP];
    rn_path_join(ppath, sizeof(ppath), s_chapters[s_open_chap].path, s_pages[0].name);
    uint16_t *tmp_fit = (uint16_t *)rn_alloc((uint32_t)(RN_SCREEN_W * RN_SCREEN_H * 2u));
    assert(tmp_fit != NULL);
    rn_page_stamp_t st = {0};
    s_yield_calls = 0;
    uint32_t before = s_host_stream_bytes;
    bool ok = rn_read_prepared_page_ex(ppath, tmp_fit, RN_SCREEN_W, RN_SCREEN_H,
                                       NULL, &st, r12_yield_on_second);
    uint32_t read_aborted = s_host_stream_bytes - before;
    assert(!ok && s_yield_calls == 2 && read_aborted < 40000u);
    /* Without yield callback, full foreground verify succeeds cleanly */
    ok = rn_read_prepared_page_ex(ppath, tmp_fit, RN_SCREEN_W, RN_SCREEN_H,
                                  NULL, &st, NULL);
    assert(ok && st.size > 65536u && st.src_w == 1584 && st.src_h == 2248);
    rn_free(tmp_fit);
    printf("[PASS] R12-2: Preemptible .rn1/.fit background prefetch aborted in 1 chunk (%u B vs %u B source)!\n",
           read_aborted, st.size);
}

static void test_txt_hardening_and_chapter_badge(const char *shot_dir)
{
    r12_boot();
    int wi = r12_find_work("EpubEdge");
    rn_open_work(wi, false);
    assert(s_view == RN_VIEW_CHAPTERS && s_chap_count == 4);

    /* Chapter 0: 1-line short epigraph ("献给海边的旧灯塔。") */
    s_open_chap = 0;
    rn_open_txt_path(s_chapters[0].path, 0);
    assert(s_view == RN_VIEW_READ_TXT && s_txt.line_count == 1);
    assert(rn_txt_progress_pct(&s_txt) == 100);
    rn_txt_step_page(1);
    assert(s_boundary == 1); /* Cleanly triggers chapter-end boundary immediately! */
    s_boundary = 0;

    /* Chapter 1: Whitespace-only chapter ("\n\n   \n　　\n") -> clean placeholder, never blank stuck! */
    s_open_chap = 1;
    rn_open_txt_path(s_chapters[1].path, 0);
    assert(s_view == RN_VIEW_READ_TXT && s_txt.line_count == 1);
    assert(strcmp(s_txt.lines[0], "(Empty chapter)") == 0);
    assert(rn_txt_progress_pct(&s_txt) == 100);
    rn_txt_step_page(1);
    assert(s_boundary == 1);
    s_boundary = 0;

    /* Chapter 2: Trailing blank + space + U+3000 lines after 1+ screens -> MUST NOT infinite-loop! */
    s_open_chap = 2;
    rn_open_txt_path(s_chapters[2].path, 0);
    int steps = 0;
    while (!s_boundary && steps < 10) {
        rn_txt_step_page(1);
        steps++;
    }
    assert(s_boundary == 1 && steps >= 1 && steps < 6);
    assert(s_txt.line_count > 0 && s_txt.next_off == s_txt.file_size);
    s_boundary = 0;

    /* Bookmark Chapter 2 (to test chapter-list bookmark ribbon badge too!) */
    host_tap(120, 216);
    host_tap(159, 22);
    assert(s_bm_store.count == 1);

    /* Chapter 3: Dense newline-free CJK paragraph + CN/JP headings + prev-page after bookmark jump! */
    s_open_chap = 3;
    s_prefs.font_sz = 0; /* RN_FONT_MD: densest page (~700-900 B/page) */
    rn_open_txt_path(s_chapters[3].path, 0);
    /* Verify expanded CN/JP headings detected in TOC */
    assert(s_txt.toc_count >= 4);

    /* Step forward 6 pages into the dense newline-free paragraph, record cur_off, clear history
     * (simulating direct bookmark jump / cold resume), then step BACK one page! */
    for (int i = 0; i < 6; i++) rn_txt_step_page(1);
    uint32_t resumed_off = s_txt.cur_off;
    assert(resumed_off > 3000u);
    rn_relayout_txt(resumed_off); /* Clears hist_len == 0! */
    assert(s_txt.hist_len == 0 && s_txt.cur_off == resumed_off);
    assert(rn_txt_prev_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    assert(s_txt.cur_off < resumed_off && s_txt.next_off >= resumed_off);
    /* Stepping forward once from that previous page lands back on or right across resumed_off! */
    assert((resumed_off - s_txt.cur_off) >= 350u);
    printf("[PASS] R12-3: TXT short epigraph, whitespace chapter, EOF-blank boundary, dense prev-page, & CN/JP TOC verified!\n");

    /* R12-4: Return to RN_VIEW_CHAPTERS and verify bookmark ribbon icon rendered on Chapter 2 row! */
    host_tap(120, 216);
    host_tap(205, 20);
    assert(s_view == RN_VIEW_CHAPTERS);
    s_chap_scroll = 0;
    s_dirty = 1;
    r12_tick(17);

    /* Chapter 2 row sits at y = RN_CHAP_HDR_H + 6 + 2 * RN_CHAP_ROW_H = 108 + 124 = 232;
     * ribbon icon is drawn at x=193..199, y=232+25..232+34 in p->accent! */
    uint32_t accent_px = 0xFF000000u | (rn_pal()->accent & 0x00FFFFFFu);
    int ch1_y = RN_CHAP_HDR_H + 6 + 1 * RN_CHAP_ROW_H + 27;
    int ch2_y = RN_CHAP_HDR_H + 6 + 2 * RN_CHAP_ROW_H + 27;
    const uint32_t *fb = rn_fb();
    assert(fb[ch1_y * RN_SCREEN_W + 196] != accent_px);
    assert(fb[ch2_y * RN_SCREEN_W + 196] == accent_px);

    if (shot_dir) {
        char p[512];
        snprintf(p, sizeof(p), "%s/chapters_bm_ribbon.png", shot_dir);
        save_png(p);
    }
    printf("[PASS] R12-4: Chapter-list bookmark ribbon indicator verified in framebuffer!\n");
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    snprintf(s_host_root, sizeof(s_host_root), "%s", argv[1]);
    const char *shot_dir = (argc >= 3) ? argv[2] : NULL;

    test_exact_zoom_anchor_and_preempt();
    test_txt_hardening_and_chapter_badge(shot_dir);

    assert(s_rn_host_prepare_unload != NULL);
    assert(s_rn_host_prepare_unload() == 1);
    printf("[PASS] ALL Round 12 ASan/UBSan polish regressions PASSED!\n");
    return 0;
}
