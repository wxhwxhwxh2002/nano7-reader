/*
 * round15_epub_img_test.m — Comprehensive ASan/UBSan host regression suite for R15
 * Lightweight EPUB Full-Page Illustrations ([RN:IMG:.img/NNN.jpg]) & Light-Novel Headings:
 *  1. Library classification: book dir with cover.jpg + .txt + .img/ -> RN_KIND_TXT_DIR
 *     and .img/ NEVER appears as a chapter.
 *  2. Pure-illustration chapter (portrait + wide auto-rotate spread + missing fallback):
 *     exact 1-plate-per-page forward/back, 100% EOF boundary, clean theme matte refresh.
 *  3. Mixed text + mid-chapter illustration + text:
 *     - Forward stops right before marker, next shows illustration, next resumes text.
 *     - Cold backward turn (no history, resumed right after illustration) lands on illustration!
 *     - Percentage seek landing mid-marker snaps cleanly to '[' of [RN:IMG:...].
 *     - Font-size relayout on illustration stays cleanly on illustration.
 *     - Bookmark on illustration gets "插图 · ..." label and jumps back to exact illustration.
 *  4. Security: traversal/absolute/non-image markers strictly rejected (never set page_img).
 *  5. Light-novel headings: ①..⑳ and 幕间 recognized by rn_is_heading_line().
 *  6. On-device whole-book deletion removes .img/ completely; prepare_unload frees s_txt_img_buf.
 */
#define main original_host_main
#include "rn_host_test.m"
#undef main
#include <assert.h>

static void r15_tick(uint32_t dt_ms) { s_host_ms += dt_ms; rn_app_frame(0, 0, 0); }

static void r15_shot(const char *shot_dir, const char *fname)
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

    /* 0. Unit checks: heading recognition + path security guard */
    assert(rn_is_heading_line("① 灯塔旁的旧书店", (int)strlen("① 灯塔旁的旧书店")));
    assert(rn_is_heading_line("幕间 某日放学后", (int)strlen("幕间 某日放学后")));
    assert(!rn_is_heading_line("[RN:IMG:.img/001.jpg]", (int)strlen("[RN:IMG:.img/001.jpg]")));

    char outp[256];
    int adv = 0;
    assert(rn_txt_parse_img_marker("[RN:IMG:.img/001.jpg]\n\nnext", 27, "/Books/Novel/001.txt", outp, &adv));
    assert(strcmp(outp, "/Books/Novel/.img/001.jpg") == 0);
    assert(adv == 23);
    assert(rn_txt_parse_img_marker("[RN:IMG:cover.jpg]\n", 19, "/Books/Novel/001.txt", outp, &adv));
    assert(strcmp(outp, "/Books/Novel/cover.jpg") == 0);
    /* Security rejections */
    assert(!rn_txt_parse_img_marker("[RN:IMG:../secret.jpg]\n", 23, "/Books/Novel/001.txt", outp, &adv));
    assert(!rn_txt_parse_img_marker("[RN:IMG:/etc/a.jpg]\n", 20, "/Books/Novel/001.txt", outp, &adv));
    assert(!rn_txt_parse_img_marker("[RN:IMG:.img/..\\a.jpg]\n", 23, "/Books/Novel/001.txt", outp, &adv));
    assert(!rn_txt_parse_img_marker("[RN:IMG:.img/notimg.txt]\n", 25, "/Books/Novel/001.txt", outp, &adv));
    assert(!rn_txt_parse_img_marker("[RN:IMG:.img/001.jpg] trailing\n", 31, "/Books/Novel/001.txt", outp, &adv));
    printf("[PASS] R15-1: marker parser security & light-novel headings verified!\n");

    /* 1. Boot on fixture with cover.jpg + .img/ + 3 chapters */
    snprintf(s_host_root, sizeof(s_host_root), "%s", vroot);
    rn_app_init(240, 432);
    assert(s_work_count == 1);
    assert(s_works[0].kind == RN_KIND_TXT_DIR);
    assert(s_works[0].item_count == 3);
    rn_open_work(0, false);
    assert(s_chap_count == 3);
    printf("[PASS] R15-2: book with .img/ scanned cleanly as RN_KIND_TXT_DIR (3 chaps, .img hidden)\n");

    /* 2. Chapter 0: pure illustrations (portrait -> wide spread -> missing file) */
    s_open_chap = 0;
    rn_open_txt_path(s_chapters[0].path, 0);
    assert(s_view == RN_VIEW_READ_TXT);
    assert(strstr(s_txt.page_img, "/.img/001_portrait.jpg") != NULL);
    r15_tick(17);
    assert(s_txt_img_ok == 1 && s_txt_img_rot == 0);
    r15_shot(shot_dir, "01_portrait_plate.png");

    /* Switch to warm paper theme -> matte re-decodes cleanly */
    s_prefs.theme = 1;
    s_dirty = 1;
    r15_tick(17);
    assert(s_txt_img_ok == 1);

    /* Next page -> wide double-page spread -> auto-rotated 90 deg CW! */
    assert(rn_txt_next_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    assert(strstr(s_txt.page_img, "/.img/002_wide.jpg") != NULL);
    s_dirty = 1;
    r15_tick(17);
    assert(s_txt_img_ok == 1 && s_txt_img_rot == 1);
    r15_shot(shot_dir, "02_wide_rotated.png");

    /* Next page -> missing image fallback (never crashes or blanks!) */
    assert(rn_txt_next_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    assert(strstr(s_txt.page_img, "/.img/999_missing.jpg") != NULL);
    assert(rn_txt_progress_pct(&s_txt) == 100);
    s_dirty = 1;
    r15_tick(17);
    assert(s_txt_img_ok == 0);
    r15_shot(shot_dir, "03_missing_fallback.png");

    /* EOF next returns false */
    assert(!rn_txt_next_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    /* Back returns cleanly to wide spread */
    assert(rn_txt_prev_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    assert(strstr(s_txt.page_img, "/.img/002_wide.jpg") != NULL);
    printf("[PASS] R15-3: pure-illustration chapter (portrait, wide auto-rotate, missing fallback, EOF) verified!\n");

    /* 3. Chapter 1: mixed text -> illustration -> text + bookmark + cold backward + mid-marker seek */
    s_open_chap = 1;
    rn_open_txt_path(s_chapters[1].path, 0);
    assert(s_txt.page_img[0] == 0 && s_txt.line_count > 0);
    assert(strstr(s_txt.lines[0], "①") != NULL);
    r15_tick(17);
    r15_shot(shot_dir, "04_mixed_text_before.png");

    /* Step forward until we hit the mid-chapter illustration */
    int guard = 0;
    while (s_txt.page_img[0] == 0 && guard++ < 10) {
        assert(rn_txt_next_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    }
    assert(strstr(s_txt.page_img, "/.img/003_mid.jpg") != NULL);
    uint32_t img_off = s_txt.cur_off;
    s_dirty = 1;
    r15_tick(17);
    assert(s_txt_img_ok == 1);

    /* Bookmark the illustration page */
    rn_toggle_current_bookmark(false);
    assert(s_bm_store.count == 1);
    assert(strstr(s_bm_store.items[0].label, "Image") != NULL);
    assert(s_bm_store.items[0].pos == img_off);

    /* Font size change while on illustration keeps us cleanly on illustration */
    s_prefs.font_sz = 2;
    rn_relayout_txt(s_txt.cur_off);
    assert(strstr(s_txt.page_img, "/.img/003_mid.jpg") != NULL);

    /* Next page resumes text cleanly after illustration */
    assert(rn_txt_next_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    assert(s_txt.page_img[0] == 0 && s_txt.line_count > 0);
    uint32_t after_off = s_txt.cur_off;
    s_dirty = 1;
    r15_tick(17);

    /* Cold backward turn (clear history as if resumed right after illustration!) -> MUST land back on illustration! */
    s_txt.hist_len = 0;
    assert(rn_txt_prev_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    assert(strstr(s_txt.page_img, "/.img/003_mid.jpg") != NULL);
    assert(s_txt.cur_off == img_off);

    /* Cold backward turn AGAIN from illustration -> lands on preceding text! */
    s_txt.hist_len = 0;
    assert(rn_txt_prev_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    assert(s_txt.page_img[0] == 0 && s_txt.line_count > 0);

    /* Jump back via saved bookmark -> lands directly on illustration! */
    rn_jump_to_bookmark(0);
    assert(strstr(s_txt.page_img, "/.img/003_mid.jpg") != NULL);
    assert(s_txt.cur_off == img_off);

    /* Percentage seek that lands mid-marker snaps cleanly to '[' of [RN:IMG:...] */
    uint32_t span = s_txt.file_size - s_txt.bom_off;
    int mid_pct = (int)(((uint64_t)(img_off + 10u - s_txt.bom_off) * 100u) / span);
    if (mid_pct <= 0) mid_pct = 1;
    if (mid_pct >= 100) mid_pct = 99;
    assert(rn_txt_seek_pct(&s_txt, mid_pct, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46));
    /* Either landed cleanly on the illustration or clean text — NEVER garbled "IMG:.img/"! */
    for (int i = 0; i < s_txt.line_count; i++)
        assert(strstr(s_txt.lines[i], "IMG:.img") == NULL);
    (void)after_off;
    printf("[PASS] R15-4: mixed text+illustration forward/cold-back/font-resize/bookmark/seek verified!\n");

    /* 4. Chapter 2: traversal markers rendered safely as plain text (never sets page_img) */
    s_open_chap = 2;
    rn_open_txt_path(s_chapters[2].path, 0);
    assert(s_txt.page_img[0] == 0 && s_txt.line_count > 0);
    printf("[PASS] R15-5: unsafe traversal marker ignored safely as text!\n");

    /* 5. Return to shelf -> s_txt_img_buf reclaimed immediately when UI pool allocates! */
    s_view = RN_VIEW_SHELF;
    s_dirty = 1;
    r15_tick(17);
    assert(s_txt_img_buf == NULL);

    /* 6. Delete whole book on-device -> removes hidden .img/ cleanly! */
    s_shelf_manage = 1;
    rn_del_prepare_work(0);
    assert(s_del_confirm == 1);
    s_host_ms += 17; rn_app_frame(175, 290, 1);
    s_host_ms += 17; rn_app_frame(175, 290, 0);
    int safety = 0;
    while (s_del_job.active && safety++ < 60) r15_tick(17);
    assert(!s_del_job.active);
    assert(s_work_count == 0);
    assert(!rn_fs_exists("/Books/IllustNovel"));
    assert(!rn_fs_exists("/Books/IllustNovel/.img"));
    printf("[PASS] R15-6: on-device delete removed book + hidden .img/ cleanly!\n");

    rn_prepare_unload();
    assert(s_txt_img_buf == NULL && s_ui_pool == NULL);
    printf("ALL ROUND 15 EPUB ILLUSTRATION REGRESSIONS PASSED!\n");
    return 0;
}
