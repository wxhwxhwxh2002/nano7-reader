/*
 * round13_delete_test.m — Comprehensive ASan/UBSan host regression suite for R13
 * On-Device Book & Chapter Deletion (including all 4 Codex audit scenarios):
 *  1. Hard path security guard unit tests (strictly /Books/ or /Data/Reader/, no "..").
 *  2. Exact confirmation modal hitboxes:
 *     - Right mask (235, 290), left mask (5, 290), top mask (120, 40), bottom mask (120, 380)
 *       ALL cancel cleanly with 0 files touched!
 *     - Gap between buttons (120, 290), 1px outside confirm button on all 4 edges, and
 *       gap-to-confirm drag NEVER confirm!
 *     - Exact corners of [取消] and [确认删除] behave accurately.
 *  3. Strict per-frame budget (<= RN_DEL_SLICE = 12 ops/frame):
 *     - Outer-10 + Inner-12 layout + 30 metadata files in RN_PROG_DIR + .rnt thumb.
 *     - Asserts host unlink/rmdir syscall delta <= 12 on EVERY SINGLE FRAME (content + meta + finish!).
 *  4. Long-named unseen sibling chapter protection:
 *     - Deleting the only visible chapter NEVER escalates to whole-work delete and leaves
 *       70-char sibling chapter + images 100% untouched!
 *  5. Multi-chapter comic (>6 chaps footer):
 *     - 40-file ch01 delete (hidden .rn1/, ._*, .DS_Store) + cover refresh + touches ignored.
 *     - Single-chapter delete scrubs ONLY ch02 bookmarks/checkpoints, preserves ch03 intact.
 *  6. Partial failure metadata preservation (BOTH whole-book AND single-chapter):
 *     - On read-only subdir failure: surviving files, checkpoints, bookmarks, .rnt thumb,
 *       and last_hash ALL remain 100% intact with "Some files remain; retry" toast;
 *       after unlocking, retry succeeds and cleans both content & metadata cleanly!
 *  7. Empty-shelf landing & clean auto-exit of manage mode.
 */
#define main original_host_main
#include "rn_host_test.m"
#undef main
#include <assert.h>

static void r13_tick(uint32_t dt_ms) { s_host_ms += dt_ms; rn_app_frame(0, 0, 0); }

static void r13_boot(void)
{
    rn_app_init(240, 432);
    for (int i = 0; i < 6; i++) r13_tick(17);
}

static int r13_find_work(const char *name)
{
    for (int i = 0; i < s_work_count; i++) {
        if (!strcmp(s_works[i].name, name)) return i;
    }
    return -1;
}

static void r13_shot(const char *shot_dir, const char *fname)
{
    if (!shot_dir) return;
    char p[512];
    snprintf(p, sizeof(p), "%s/%s", shot_dir, fname);
    save_png(p);
}

/* Step active delete job to completion while enforcing STRICT per-frame budget <= RN_DEL_SLICE
 * on EVERY frame (both s_del_job.last_slice_ops AND actual host unlink/rmdir syscall count!). */
static int r13_pump_delete_checked(uint32_t *out_max_ops)
{
    uint32_t max_ops = 0;
    int frames = 0;
    while (s_del_job.active && frames < 120) {
        uint32_t before = s_host_del_ops;
        r13_tick(17);
        uint32_t delta = s_host_del_ops - before;
        if (delta > max_ops) max_ops = delta;
        assert(delta <= RN_DEL_SLICE);
        assert(s_del_job.last_slice_ops <= RN_DEL_SLICE);
        frames++;
    }
    assert(!s_del_job.active);
    if (out_max_ops) *out_max_ops = max_ops;
    return frames;
}

static int r13_count_prog_files(uint64_t work_id)
{
    char pref[20];
    rn_hex64(work_id, pref);
    pref[16] = '.';
    pref[17] = 0;
    rn_dir_t d;
    if (!rn_dir_open(&d, RN_PROG_DIR)) return 0;
    char nm[128];
    bool isd = false;
    int cnt = 0;
    while (rn_dir_next(&d, nm, sizeof(nm), &isd)) {
        if (!isd && strncmp(nm, pref, 17) == 0) cnt++;
    }
    rn_dir_close(&d);
    return cnt;
}

static void test_path_guard(void)
{
    assert(rn_del_path_safe("/Books/foo.txt", "/Books"));
    assert(rn_del_path_safe("/Books/manga/ch01", "/Books"));
    assert(rn_del_path_safe("/Books/manga/ch01/.rn1", "/Books"));
    assert(rn_del_path_safe("/Books/manga/ch01/._01.png", "/Books"));
    assert(rn_del_path_safe("/Books/manga/ch01/.DS_Store", "/Books"));
    assert(rn_del_path_safe("/Data/Reader/bar.txt", "/Data/Reader"));

    assert(!rn_del_path_safe("", "/Books"));
    assert(!rn_del_path_safe("/", "/Books"));
    assert(!rn_del_path_safe("/Books", "/Books"));
    assert(!rn_del_path_safe("/Books/", "/Books"));
    assert(!rn_del_path_safe("/Books//x", "/Books"));
    assert(!rn_del_path_safe("/Data/Reader", "/Data/Reader"));
    assert(!rn_del_path_safe("/Data/Reader/", "/Data/Reader"));
    assert(!rn_del_path_safe("/Books/foo.txt", "/Data/Reader"));
    assert(!rn_del_path_safe("/Apps/Reader Next.nanoapp", "/Books"));
    assert(!rn_del_path_safe("/Data/ReaderNext/prefs.rnp", "/Books"));
    assert(!rn_del_path_safe("/Books/../Apps/x", "/Books"));
    assert(!rn_del_path_safe("/Books/.", "/Books"));
    assert(!rn_del_path_safe("/Books/..", "/Books"));
    assert(!rn_del_path_safe("/Books/a/../b", "/Books"));
    assert(!rn_del_path_safe("/Books/a/.", "/Books"));
    assert(!rn_del_path_safe("/Books/a/..", "/Books"));
    assert(!rn_del_path_safe("/Books/x", "/"));
    assert(!rn_del_path_safe("/Books/x", "/Apps"));
    assert(!rn_del_path_safe("/Data/ReaderNext/x", "/Data/ReaderNext"));
    printf("[PASS] R13-1: Path security guard rejected all unsafe/traversal/root paths!\n");
}

static void test_main_library_flows(const char *shot_dir)
{
    r13_boot();
    assert(s_view == RN_VIEW_SHELF && s_work_count == 5);

    /* Open NovelSolo.txt, advance a page, add a bookmark so it becomes recent hero & has .bm + checkpoint */
    int ni = r13_find_work("NovelSolo");
    assert(ni >= 0);
    rn_open_work(ni, true);
    assert(s_view == RN_VIEW_READ_TXT);
    rn_txt_step_page(1);
    host_tap(120, 216); /* open HUD */
    host_tap(159, 22);  /* toggle bookmark ribbon */
    assert(s_bm_store.count == 1);
    host_tap(30, 22);   /* back to Shelf */
    assert(s_view == RN_VIEW_SHELF && s_recent_work >= 0);
    uint64_t novel_id = s_works[r13_find_work("NovelSolo")].id_hash;
    assert(rn_prefs_get_last_hash(&s_prefs) == novel_id);

    /* Enter Shelf Manage Mode via footer [管理] */
    host_tap(200, 420);
    assert(s_view == RN_VIEW_SHELF && s_shelf_manage == 1);
    r13_tick(17);
    r13_shot(shot_dir, "01_shelf_manage.png");

    /* Anti-misclick: tapping left/title area of row 0 in manage mode does NOTHING */
    host_tap(90, 100);
    assert(s_view == RN_VIEW_SHELF && s_shelf_manage == 1 && s_del_confirm == 0);

    /* P1 FIX VERIFICATION — Confirmation modal exact hitboxes:
     * Modal=(12..228, 102..326), Cancel=(22..114, 268..310), Confirm=(126..218, 268..310) */
    ni = r13_find_work("NovelSolo");
    s_shelf_scroll = rn_shelf_max_scroll();
    s_dirty = 1;
    r13_tick(17);
    int novel_y = RN_SHELF_HDR_H + 6 + ni * RN_SHELF_ROW_H - s_shelf_scroll + 40;
    assert(novel_y >= RN_SHELF_HDR_H && novel_y < RN_SCREEN_H - RN_SHELF_BOT_H);
    host_tap(198, novel_y);
    assert(s_del_confirm == 1 && s_del_job.is_work == 1);
    r13_tick(17);
    r13_shot(shot_dir, "03_modal_delete_book.png");

    /* 1) Right mask (235, 290) — Codex's exact P1 reproducer -> MUST cancel, NEVER delete! */
    host_tap(235, 290);
    assert(s_del_confirm == 0 && !s_del_job.active && rn_fs_exists("/Books/NovelSolo.txt"));

    /* 2) Left mask (5, 290), top mask (120, 40), bottom mask (120, 380) -> ALL cancel cleanly! */
    host_tap(198, novel_y); assert(s_del_confirm == 1);
    host_tap(5, 290);
    assert(s_del_confirm == 0 && !s_del_job.active && rn_fs_exists("/Books/NovelSolo.txt"));

    host_tap(198, novel_y); assert(s_del_confirm == 1);
    host_tap(120, 40);
    assert(s_del_confirm == 0 && !s_del_job.active && rn_fs_exists("/Books/NovelSolo.txt"));

    host_tap(198, novel_y); assert(s_del_confirm == 1);
    host_tap(120, 380);
    assert(s_del_confirm == 0 && !s_del_job.active && rn_fs_exists("/Books/NovelSolo.txt"));

    /* 3) Dead space inside card: 12px gap (120, 290), 1px outside confirm button on all 4 edges,
     *    and gap-to-confirm slight drag -> MUST stay in modal & NEVER confirm! */
    host_tap(198, novel_y); assert(s_del_confirm == 1);
    const int dead_pts[6][2] = {
        {120, 290}, /* 12px gap between [取消] and [确认删除] */
        {125, 290}, /* 1px left of confirm button */
        {218, 290}, /* 1px right of confirm button (still inside modal x<228) */
        {172, 267}, /* 1px above confirm button */
        {172, 310}, /* 1px below confirm button */
        {225, 290}, /* right inner margin inside modal */
    };
    for (int i = 0; i < 6; i++) {
        host_tap(dead_pts[i][0], dead_pts[i][1]);
        assert(s_del_confirm == 1 && !s_del_job.active && rn_fs_exists("/Books/NovelSolo.txt"));
    }
    /* Press in gap (120, 290), release inside confirm (127, 290) -> still rejected! */
    s_host_ms += 20; rn_app_frame(120, 290, 1);
    s_host_ms += 20; rn_app_frame(127, 290, 0);
    assert(s_del_confirm == 1 && !s_del_job.active && rn_fs_exists("/Books/NovelSolo.txt"));

    /* 4) Exact corner of [取消] (22, 268) -> cancels cleanly */
    host_tap(22, 268);
    assert(s_del_confirm == 0 && !s_del_job.active && rn_fs_exists("/Books/NovelSolo.txt"));
    printf("[PASS] R13-2: Modal 4-side mask (incl. right 235,290), button gap & exact boundaries verified!\n");

    /* 5) Exact corner of [确认删除] (217, 309) -> confirms and deletes TXT + all metadata! */
    host_tap(198, novel_y);
    assert(s_del_confirm == 1);
    s_host_ms += 20; rn_app_frame(217, 309, 1);
    s_host_ms += 20; rn_app_frame(217, 309, 0);
    assert(s_del_confirm == 0 && s_del_job.active == 1);
    uint32_t max_ops = 0;
    r13_pump_delete_checked(&max_ops);
    assert(!s_del_job.failed && !rn_fs_exists("/Books/NovelSolo.txt"));
    assert(r13_find_work("NovelSolo") < 0 && s_work_count == 4);
    assert(rn_prefs_get_last_hash(&s_prefs) == 0 && s_recent_work < 0);
    assert(r13_count_prog_files(novel_id) == 0);
    printf("[PASS] R13-3: Deleted TXT book via exact confirm corner + cleared last_hash & .bm.* (max_ops=%u)!\n", max_ops);

    /* P2 FIX VERIFICATION — Outer-10 + Inner-12 layout + 30 metadata files in RN_PROG_DIR!
     * Assert EVERY single frame (content + subdir transition + meta + finish) <= 12 ops! */
    int bi = r13_find_work("BudgetBook");
    assert(bi >= 0);
    uint64_t budget_id = s_works[bi].id_hash;
    /* Seed 30 synthetic "<budget_id>.chapNN.b" files + .rnt thumb to test multi-frame meta slicing! */
    {
        char mp[RN_PATH_CAP], hx[17];
        rn_hex64(budget_id, hx);
        uint8_t dummy[8] = {1, 2, 3, 4};
        for (int i = 0; i < 30; i++) {
            snprintf(mp, sizeof(mp), "%s/%s.meta%02d.b", RN_PROG_DIR, hx, i);
            assert(rn_fs_write_all(mp, dummy, sizeof(dummy)));
        }
        rn_work_thumb_path(budget_id, mp);
        assert(rn_fs_write_all(mp, dummy, sizeof(dummy)));
        assert(r13_count_prog_files(budget_id) == 30);
    }
    s_shelf_scroll = 0;
    s_dirty = 1;
    r13_tick(17);
    int budget_y = RN_SHELF_HDR_H + 6 + bi * RN_SHELF_ROW_H + 40;
    host_tap(198, budget_y);
    assert(s_del_confirm == 1 && s_del_job.is_work == 1);
    s_host_ms += 20; rn_app_frame(172, 290, 1);
    s_host_ms += 20; rn_app_frame(172, 290, 0);
    assert(s_del_job.active == 1);
    max_ops = 0;
    int budget_frames = r13_pump_delete_checked(&max_ops);
    assert(!s_del_job.failed);
    assert(max_ops <= RN_DEL_SLICE);
    assert(budget_frames >= 5); /* 24 content ops + 31 meta ops -> at least 5 bounded slices! */
    assert(!rn_fs_exists("/Books/BudgetBook"));
    assert(r13_count_prog_files(budget_id) == 0);
    {
        char tp[RN_PATH_CAP];
        rn_work_thumb_path(budget_id, tp);
        assert(!rn_fs_exists(tp));
    }
    printf("[PASS] R13-4: Outer-10 + Inner-12 + 30 meta files strictly bounded (%d frames, max_ops=%u <= 12)!\n",
           budget_frames, max_ops);

    /* P1 FIX VERIFICATION — LongSiblingComic (1 visible short chapter + 1 unseen 70-char chapter):
     * Deleting visible chapter MUST NOT delete unseen 70-char sibling chapter or work dir! */
    host_tap(200, 420); /* exit Shelf manage mode */
    assert(s_shelf_manage == 0);
    int li = r13_find_work("LongSiblingComic");
    assert(li >= 0);
    rn_open_work(li, false);
    assert(s_view == RN_VIEW_CHAPTERS && s_chap_count == 1);
    host_tap(135, 420); /* <=6 chaps footer [管理] */
    assert(s_chap_manage == 1);
    host_tap(198, RN_CHAP_HDR_H + 6 + 30);
    assert(s_del_confirm == 1 && s_del_job.is_work == 0);
    assert(strcmp(s_del_job.root_path, "/Books/LongSiblingComic/short_ch") == 0);
    r13_tick(17);
    r13_shot(shot_dir, "04_modal_delete_chap.png");

    s_host_ms += 20; rn_app_frame(172, 290, 1);
    s_host_ms += 20; rn_app_frame(172, 290, 0);
    assert(s_del_job.active == 1);
    r13_pump_delete_checked(&max_ops);
    assert(!s_del_job.failed);
    assert(!rn_fs_exists("/Books/LongSiblingComic/short_ch"));
    /* Unseen 70-char sibling chapter and its image MUST still exist untouched! */
    assert(rn_fs_exists("/Books/LongSiblingComic"));
    assert(rn_fs_exists("/Books/LongSiblingComic/very_long_chapter_directory_name_70_ascii_chars_0123456789012345678901/01.png"));
    assert(s_view == RN_VIEW_SHELF && s_chap_manage == 0);
    printf("[PASS] R13-5: Deleting sole visible chapter kept unseen 70-char sibling chapter & image 100%% intact!\n");

    /* Multi-chapter comic MangaSeven (>6 chaps footer, 40-file ch01, cover refresh, selective bookmarks) */
    int mi = r13_find_work("MangaSeven");
    assert(mi >= 0);
    rn_open_work(mi, false);
    assert(s_view == RN_VIEW_CHAPTERS && s_chap_count == 7);
    assert(strstr(s_works[s_open_work].cover_path, "/ch01/") != NULL);
    {
        char tpath[RN_PATH_CAP];
        rn_work_thumb_path(s_works[s_open_work].id_hash, tpath);
        uint8_t dummy[16] = {1};
        rn_fs_write_all(tpath, dummy, sizeof(dummy));
        assert(rn_fs_exists(tpath));
    }

    uint64_t ch02_id = s_chapters[1].id;
    uint64_t ch03_id = s_chapters[2].id;
    rn_open_comic_chapter(1, 0); r13_tick(17);
    host_tap(120, 216); host_tap(159, 22); host_tap(30, 22);
    rn_open_comic_chapter(2, 0); r13_tick(17);
    host_tap(120, 216); host_tap(159, 22); host_tap(30, 22);
    assert(s_view == RN_VIEW_CHAPTERS && s_bm_store.count == 2);

    host_tap(90, 420); /* >6 footer [管理] */
    assert(s_chap_manage == 1);
    r13_tick(17);
    r13_shot(shot_dir, "02_chapters_manage_7.png");

    /* Delete 40-file ch01 (cover source + hidden .rn1/, ._*, .DS_Store) */
    s_chap_scroll = 0;
    host_tap(198, RN_CHAP_HDR_H + 6 + 30);
    assert(s_del_confirm == 1 && s_del_job.is_work == 0 && strcmp(s_del_job.label, "ch01") == 0);
    s_host_ms += 20; rn_app_frame(172, 290, 1);
    s_host_ms += 20; rn_app_frame(172, 290, 0);
    assert(s_del_job.active == 1 && s_del_job.removed == 0);

    uint32_t b0 = s_host_del_ops;
    r13_tick(17);
    assert((s_host_del_ops - b0) <= RN_DEL_SLICE);
    assert(s_del_job.active == 1 && s_del_job.removed > 0 && s_del_job.removed <= RN_DEL_SLICE);
    r13_shot(shot_dir, "05_modal_deleting_progress.png");

    /* Touches during active delete are safely ignored */
    b0 = s_host_del_ops;
    s_host_ms += 20; rn_app_frame(30, 22, 1);
    assert((s_host_del_ops - b0) <= RN_DEL_SLICE);
    b0 = s_host_del_ops;
    s_host_ms += 20; rn_app_frame(30, 22, 0);
    assert((s_host_del_ops - b0) <= RN_DEL_SLICE);
    assert(s_view == RN_VIEW_CHAPTERS);

    int extra_frames = r13_pump_delete_checked(&max_ops);
    assert(!s_del_job.failed && (3 + extra_frames) >= 4);
    assert(!rn_fs_exists("/Books/MangaSeven/ch01"));
    assert(s_chap_count == 6 && s_works[s_open_work].item_count == 6);
    assert(strstr(s_works[s_open_work].cover_path, "/ch02/") != NULL);
    {
        char tpath[RN_PATH_CAP];
        rn_work_thumb_path(s_works[s_open_work].id_hash, tpath);
        assert(!rn_fs_exists(tpath));
    }

    /* Delete ch02 -> scrubs ONLY ch02 bookmarks & checkpoints, preserves ch03! */
    host_tap(198, RN_CHAP_HDR_H + 6 + 30);
    assert(s_del_confirm == 1 && s_del_job.chap_id == ch02_id);
    s_host_ms += 20; rn_app_frame(172, 290, 1);
    s_host_ms += 20; rn_app_frame(172, 290, 0);
    r13_pump_delete_checked(&max_ops);
    assert(!s_del_job.failed && !rn_fs_exists("/Books/MangaSeven/ch02"));
    assert(rn_fs_exists("/Books/MangaSeven/ch03/01.png") && s_chap_count == 5);
    assert(s_bm_store.count == 1 && s_bm_store.items[0].chapter == ch03_id);
    rn_bookmark_store_t disk_bm;
    assert(rn_bm_load(&disk_bm, s_works[s_open_work].id_hash));
    assert(disk_bm.count == 1 && disk_bm.items[0].chapter == ch03_id);
    {
        char p_del[RN_PATH_CAP], p_keep[RN_PATH_CAP];
        rn_checkpoint_path(p_del, s_works[s_open_work].id_hash, ch02_id, ".b");
        rn_checkpoint_path(p_keep, s_works[s_open_work].id_hash, ch03_id, ".b");
        assert(!rn_fs_exists(p_del) && rn_fs_exists(p_keep));
    }
    printf("[PASS] R13-6: Multi-chapter delete (40-file ch01 + cover refresh + selective ch02 scrub) verified!\n");

    /* Delete remaining visible works (FlatAlbum + MangaSeven) -> empty shelf & auto-exit manage mode */
    host_tap(30, 22);
    assert(s_view == RN_VIEW_SHELF && s_chap_manage == 0);
    host_tap(200, 420);
    assert(s_shelf_manage == 1);
    while (s_work_count > 0) {
        host_tap(198, RN_SHELF_HDR_H + 6 + 40);
        assert(s_del_confirm == 1);
        s_host_ms += 20; rn_app_frame(172, 290, 1);
        s_host_ms += 20; rn_app_frame(172, 290, 0);
        r13_pump_delete_checked(&max_ops);
        assert(!s_del_job.failed);
    }
    assert(s_work_count == 0 && s_shelf_manage == 0);
    r13_tick(17);
    host_tap(200, 420);
    assert(s_shelf_manage == 0);
    printf("[PASS] R13-7: Deleting final remaining books landed on clean empty shelf & exited manage mode!\n");
}

/* P1 FIX VERIFICATION — Partial failure MUST preserve surviving files, progress, bookmarks,
 * thumbnails, AND last_hash for BOTH whole-book AND single-chapter deletion; retry cleans all! */
static void test_partial_failure_preserves_saves(const char *locked_root)
{
    snprintf(s_host_root, sizeof(s_host_root), "%s", locked_root);
    r13_boot();
    assert(s_view == RN_VIEW_SHELF && s_work_count == 2);

    /* --- 6A: Whole-book partial failure (LockedBook) --- */
    int lbi = r13_find_work("LockedBook");
    assert(lbi >= 0);
    uint64_t lb_id = s_works[lbi].id_hash;
    /* Open LockedBook, add a bookmark + checkpoint + .rnt thumb + set last_hash BEFORE locking! */
    rn_open_work(lbi, true);
    assert(s_view == RN_VIEW_READ_COMIC);
    r13_tick(17);
    host_tap(120, 216); /* HUD */
    host_tap(159, 22);  /* bookmark */
    host_tap(30, 22);   /* back to Shelf */
    assert(s_view == RN_VIEW_SHELF);
    assert(rn_prefs_get_last_hash(&s_prefs) == lb_id);
    int lb_prog_before = r13_count_prog_files(lb_id);
    assert(lb_prog_before >= 2); /* checkpoint + .bm */
    char lb_thumb[RN_PATH_CAP];
    rn_work_thumb_path(lb_id, lb_thumb);
    {
        uint8_t d[8] = {9};
        assert(rn_fs_write_all(lb_thumb, d, sizeof(d)));
    }

    /* Lock subdir on host OS so unlink fails with EACCES */
    char lb_sub_host[1024];
    snprintf(lb_sub_host, sizeof(lb_sub_host), "%s/Books/LockedBook/locked_sub", locked_root);
    assert(chmod(lb_sub_host, 0555) == 0);

    host_tap(200, 420); /* Shelf manage mode */
    lbi = r13_find_work("LockedBook");
    host_tap(198, RN_SHELF_HDR_H + 6 + lbi * RN_SHELF_ROW_H + 40);
    assert(s_del_confirm == 1);
    s_host_ms += 20; rn_app_frame(172, 290, 1);
    s_host_ms += 20; rn_app_frame(172, 290, 0);
    uint32_t max_ops = 0;
    r13_pump_delete_checked(&max_ops);

    /* MUST fail cleanly AND preserve ALL metadata/progress/bookmarks/thumb/last_hash! */
    assert(s_del_job.failed == 1);
    assert(rn_fs_exists("/Books/LockedBook/locked_sub/stubborn.png"));
    assert(r13_count_prog_files(lb_id) == lb_prog_before);
    assert(rn_fs_exists(lb_thumb));
    assert(rn_prefs_get_last_hash(&s_prefs) == lb_id);
    {
        rn_bookmark_store_t bms;
        assert(rn_bm_load(&bms, lb_id) && bms.count == 1);
    }
    assert(strcmp(s_toast, "Some files remain; retry") == 0);

    /* Unlock & retry -> now deletes cleanly AND purges all metadata! */
    assert(chmod(lb_sub_host, 0755) == 0);
    /* Write a dummy image back so LockedBook is still scannable on shelf for retry if needed */
    {
        char retry_img[1024];
        snprintf(retry_img, sizeof(retry_img), "%s/Books/LockedBook/locked_sub/stubborn.png", locked_root);
        assert(access(retry_img, F_OK) == 0);
    }
    /* Note: LockedBook still has subdir locked_sub containing stubborn.png -> scanned as comic_dirs! */
    lbi = r13_find_work("LockedBook");
    assert(lbi >= 0);
    host_tap(198, RN_SHELF_HDR_H + 6 + lbi * RN_SHELF_ROW_H + 40);
    assert(s_del_confirm == 1);
    s_host_ms += 20; rn_app_frame(172, 290, 1);
    s_host_ms += 20; rn_app_frame(172, 290, 0);
    r13_pump_delete_checked(&max_ops);
    assert(!s_del_job.failed && !rn_fs_exists("/Books/LockedBook"));
    assert(r13_count_prog_files(lb_id) == 0 && !rn_fs_exists(lb_thumb));
    assert(rn_prefs_get_last_hash(&s_prefs) == 0);
    printf("[PASS] R13-8a: Whole-book partial failure preserved ALL saves/bookmarks/thumb/last_hash; retry cleaned all!\n");

    /* --- 6B: Single-chapter partial failure (LockedChapBook/ch01) --- */
    host_tap(200, 420); /* exit Shelf manage */
    int lci = r13_find_work("LockedChapBook");
    assert(lci >= 0);
    uint64_t lc_id = s_works[lci].id_hash;
    rn_open_work(lci, false);
    assert(s_view == RN_VIEW_CHAPTERS && s_chap_count == 2);
    uint64_t c0_id = s_chapters[0].id;
    /* Open ch01, create real checkpoint + bookmark + thumb BEFORE locking */
    rn_open_comic_chapter(0, 0); r13_tick(17);
    host_tap(120, 216); host_tap(159, 22); host_tap(30, 22);
    assert(s_view == RN_VIEW_CHAPTERS && s_bm_store.count == 1);
    char c0_chk[RN_PATH_CAP], lc_thumb[RN_PATH_CAP];
    rn_checkpoint_path(c0_chk, lc_id, c0_id, ".b");
    assert(rn_fs_exists(c0_chk));
    rn_work_thumb_path(lc_id, lc_thumb);
    {
        uint8_t d[8] = {7};
        assert(rn_fs_write_all(lc_thumb, d, sizeof(d)));
    }

    char lc_sub_host[1024];
    snprintf(lc_sub_host, sizeof(lc_sub_host), "%s/Books/LockedChapBook/ch01/locked_sub", locked_root);
    assert(chmod(lc_sub_host, 0555) == 0);

    host_tap(135, 420); /* <=6 chaps footer [管理] */
    assert(s_chap_manage == 1);
    host_tap(198, RN_CHAP_HDR_H + 6 + 30);
    assert(s_del_confirm == 1 && s_del_job.is_work == 0);
    s_host_ms += 20; rn_app_frame(172, 290, 1);
    s_host_ms += 20; rn_app_frame(172, 290, 0);
    r13_pump_delete_checked(&max_ops);

    /* Partial chapter failure MUST preserve ch01's checkpoint, bookmark, AND thumb! */
    assert(s_del_job.failed == 1);
    assert(rn_fs_exists("/Books/LockedChapBook/ch01/locked_sub/stubborn.png"));
    assert(rn_fs_exists(c0_chk));
    assert(rn_fs_exists(lc_thumb));
    assert(s_bm_store.count == 1 && s_bm_store.items[0].chapter == c0_id);
    {
        rn_bookmark_store_t bms;
        assert(rn_bm_load(&bms, lc_id) && bms.count == 1);
    }
    assert(strcmp(s_toast, "Some files remain; retry") == 0);

    /* Unlock & retry chapter delete -> succeeds and cleans ch01 checkpoint + bookmark + thumb! */
    assert(chmod(lc_sub_host, 0755) == 0);
    host_tap(198, RN_CHAP_HDR_H + 6 + 30);
    assert(s_del_confirm == 1 && s_del_job.is_work == 0);
    s_host_ms += 20; rn_app_frame(172, 290, 1);
    s_host_ms += 20; rn_app_frame(172, 290, 0);
    r13_pump_delete_checked(&max_ops);
    assert(!s_del_job.failed && !rn_fs_exists("/Books/LockedChapBook/ch01"));
    assert(!rn_fs_exists(c0_chk) && !rn_fs_exists(lc_thumb));
    assert(s_bm_store.count == 0 && s_chap_count == 1);
    printf("[PASS] R13-8b: Single-chapter partial failure preserved checkpoint/bookmark/thumb; retry cleaned all!\n");
}

int main(int argc, char **argv)
{
    assert(argc >= 3);
    const char *main_root   = argv[1];
    const char *locked_root = argv[2];
    const char *shot_dir    = (argc >= 4) ? argv[3] : NULL;

    test_path_guard();

    snprintf(s_host_root, sizeof(s_host_root), "%s", main_root);
    test_main_library_flows(shot_dir);

    test_partial_failure_preserves_saves(locked_root);

    assert(s_rn_host_prepare_unload != NULL);
    assert(s_rn_host_prepare_unload() == 1);
    printf("[PASS] ALL Round 13 ASan/UBSan on-device deletion regressions PASSED!\n");
    return 0;
}
