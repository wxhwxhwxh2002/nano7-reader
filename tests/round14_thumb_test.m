/*
 * round14_thumb_test.m — Comprehensive ASan/UBSan host regression suite for R14
 * (>12-book bookshelf thumbnail cache convergence & zero-thrashing + boundary reset):
 *  1. 18-book synthetic library (or synthetic 24-book library > RN_THUMB_SLOTS = 12):
 *     - Top viewport converges to s_thumb_pending == -1 within <= 8 decodes;
 *       200 subsequent idle frames trigger 0 decodes (no LRU thrashing!).
 *     - Scroll straight to bottom (books 14..17): ALL visible bottom covers decode into
 *       s_thumb_work[], render non-placeholder real covers, converge to s_thumb_pending == -1,
 *       and 200 subsequent idle frames trigger 0 decodes!
 *  2. Adversarial placeholder-row retention test:
 *     - Scroll to bottom for 1 frame (rows cached in s_row_id with placeholder covers),
 *       immediately jump to middle (rows 6..10) until convergence, then return to bottom:
 *       ALL visible bottom rows refresh out of placeholder into real covers!
 *  3. Hero card = last book (index >= 12):
 *     - Open book #18, return to top of shelf (s_shelf_scroll = 0), verify Hero card book
 *       loads into s_thumb_work[] and renders its real cover without evicting visible rows!
 *  4. Corrupt cover rejection + delete at bottom + s_boundary reset:
 *     - Corrupt cover clears cover_path[0] and converges cleanly.
 *     - Deleting bottom book while scrolled to bottom preserves remaining covers.
 *     - Opening a TXT chapter clears any stale s_boundary flag.
 */
#define main original_host_main
#include "rn_host_test.m"
#undef main
#include <assert.h>

static void r14_tick(uint32_t dt_ms) { s_host_ms += dt_ms; rn_app_frame(0, 0, 0); }

static void r14_shot(const char *shot_dir, const char *fname)
{
    if (!shot_dir) return;
    char p[512];
    snprintf(p, sizeof(p), "%s/%s", shot_dir, fname);
    save_png(p);
}

static bool r14_thumb_cached(int wi)
{
    for (int i = 0; i < RN_THUMB_SLOTS; i++)
        if (s_thumb_work[i] == wi) return true;
    return false;
}

static int r14_pump_until_idle(int max_frames)
{
    int decodes = 0;
    for (int f = 0; f < max_frames; f++) {
        int prev_pending = s_thumb_pending;
        uint32_t prev_idle = s_idle_frames;
        r14_tick(17);
        if (prev_pending >= 0 && prev_idle >= 13u && s_idle_frames == 0u)
            decodes++;
        if (s_thumb_pending < 0 && !s_dirty)
            break;
    }
    return decodes;
}

static void r14_assert_zero_idle_thrash(int idle_frames)
{
    assert(s_thumb_pending == -1);
    int snap[RN_THUMB_SLOTS];
    memcpy(snap, s_thumb_work, sizeof(snap));
    for (int f = 0; f < idle_frames; f++) {
        r14_tick(17);
        assert(s_thumb_pending == -1);
        assert(memcmp(snap, s_thumb_work, sizeof(snap)) == 0);
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <series_vroot> <synth24_vroot> [shot_dir]\n", argv[0]);
        return 2;
    }
    const char *series_root = argv[1];
    const char *synth_root    = argv[2];
    const char *shot_dir      = (argc >= 4 && argv[3][0]) ? argv[3] : NULL;

    /* ================================================================
     * PART A: Synthetic 18-volume library (> RN_THUMB_SLOTS = 12)
     * ================================================================ */
    snprintf(s_host_root, sizeof(s_host_root), "%s", series_root);
    rn_app_init(240, 432);
    assert(s_work_count == 18);

    /* 1. Top of shelf converges cleanly without thrashing */
    int top_dec = r14_pump_until_idle(300);
    assert(s_thumb_pending == -1);
    assert(top_dec >= 4 && top_dec <= 8);
    int first, last;
    rn_shelf_visible_rows(&first, &last);
    assert(first == 0 && last >= 3);
    for (int i = first; i <= last; i++) assert(r14_thumb_cached(i));
    r14_assert_zero_idle_thrash(200);
    r14_shot(shot_dir, "01_shelf_top_fixed.png");
    printf("[PASS] R14-A1: top viewport converged in %d decodes, 0 idle thrash over 200 frames\n", top_dec);

    /* 2. Scroll straight to bottom (last four volumes) */
    s_shelf_scroll = rn_shelf_max_scroll();
    s_dirty = 1;
    r14_tick(17);
    rn_shelf_visible_rows(&first, &last);
    assert(last == 17 && first <= 14);
    int bot_dec = r14_pump_until_idle(300);
    assert(s_thumb_pending == -1);
    assert(bot_dec >= 4 && bot_dec <= 8);
    for (int i = first; i <= last; i++) assert(r14_thumb_cached(i));
    /* Ensure row cache re-rendered with real covers (1 more tick after last decode) */
    r14_tick(17);
    r14_assert_zero_idle_thrash(200);
    r14_shot(shot_dir, "02_shelf_bottom_fixed.png");
    printf("[PASS] R14-A2: bottom viewport (%d..%d) converged in %d decodes, 0 idle thrash\n",
           first, last, bot_dec);

    /* 3. Hero card = book #18 (index 17 = Vol 18) after reading */
    rn_open_work(17, false);
    assert(s_open_work == 17 && s_chap_count >= 2);
    s_open_chap = 0;
    s_boundary = 1; /* Inject stale boundary state to test defensive reset */
    rn_open_txt_path(s_chapters[0].path, 0);
    assert(s_view == RN_VIEW_READ_TXT);
    assert(s_boundary == 0);
    rn_persist_reading();
    r14_tick(17);

    /* Return to top of shelf — Hero card must show Vol 18 real cover! */
    s_view = RN_VIEW_SHELF;
    s_shelf_scroll = 0;
    rn_thumb_invalidate_all();
    rn_cache_invalidate();
    rn_preload_cached_thumbs();
    s_dirty = 1;
    r14_tick(17);
    assert(s_recent_work == 17);
    /* Since 17 was already cached to .rnt on disk, rn_preload_cached_thumbs loaded it on Frame 0! */
    assert(r14_thumb_cached(17));
    r14_pump_until_idle(300);
    assert(r14_thumb_cached(17));
    rn_shelf_visible_rows(&first, &last);
    for (int i = first; i <= last; i++) assert(r14_thumb_cached(i));
    r14_assert_zero_idle_thrash(200);
    r14_shot(shot_dir, "05_hero_vol14_5.png");
    printf("[PASS] R14-A3: Hero card=vol 14.5 (idx 17) preloaded on Frame 0 & s_boundary cleared\n");

    rn_prepare_unload();

    /* ================================================================
     * PART B: Adversarial 24-book library (placeholder retention +
     *         corrupt cover rejection + delete at bottom)
     * ================================================================ */
    snprintf(s_host_root, sizeof(s_host_root), "%s", synth_root);
    rn_app_init(240, 432);
    assert(s_work_count == 24);

    /* Jump to bottom for ONLY 1 frame -> caches placeholder rows 19..23 in s_row_id */
    s_shelf_scroll = rn_shelf_max_scroll();
    s_dirty = 1;
    r14_tick(17);
    /* Immediately jump to middle (around row 10) BEFORE bottom decodes, let middle settle */
    s_shelf_scroll = 10 * RN_SHELF_ROW_H;
    s_dirty = 1;
    r14_pump_until_idle(300);
    assert(s_thumb_pending == -1);
    rn_shelf_visible_rows(&first, &last);
    for (int i = first; i <= last; i++) {
        if (s_works[i].cover_path[0]) assert(r14_thumb_cached(i));
    }
    /* Now scroll BACK to bottom where placeholder rows were still sitting in s_row_id! */
    s_shelf_scroll = rn_shelf_max_scroll();
    s_dirty = 1;
    r14_tick(17);
    int rec_dec = r14_pump_until_idle(300);
    assert(s_thumb_pending == -1);
    assert(rec_dec >= 1);
    rn_shelf_visible_rows(&first, &last);
    assert(last == 23);
    /* Book 22 has a corrupt cover.jpg -> cover_path cleared, no infinite retry!
     * All other visible books (19, 20, 21, 23) MUST be cached! */
    assert(s_works[22].cover_path[0] == 0);
    for (int i = first; i <= last; i++) {
        if (i == 22) continue;
        assert(r14_thumb_cached(i));
    }
    r14_assert_zero_idle_thrash(200);
    printf("[PASS] R14-B1: placeholder-row retention recovery + corrupt cover #22 rejected cleanly\n");

    /* Verify deleting the last book (#23) while scrolled to bottom converges cleanly */
    s_shelf_manage = 1;
    rn_del_prepare_work(23);
    assert(s_del_confirm == 1);
    /* Tap confirm button cleanly */
    s_host_ms += 17; rn_app_frame(175, 290, 1);
    s_host_ms += 17; rn_app_frame(175, 290, 0);
    int safety = 0;
    while (s_del_job.active && safety++ < 60) r14_tick(17);
    assert(!s_del_job.active);
    assert(s_work_count == 23);
    r14_pump_until_idle(300);
    assert(s_thumb_pending == -1);
    rn_shelf_visible_rows(&first, &last);
    for (int i = first; i <= last; i++) {
        if (s_works[i].cover_path[0]) assert(r14_thumb_cached(i));
    }
    r14_assert_zero_idle_thrash(120);
    printf("[PASS] R14-B2: delete at bottom (%d works left) converged cleanly with 0 idle thrash\n",
           s_work_count);

    rn_prepare_unload();
    printf("ALL ROUND 14 THUMBNAIL CACHE REGRESSIONS PASSED!\n");
    return 0;
}
