/*
 * reader_next.c — Reader Next (Round 2) for iPod nano 7 (NanoApps 1.0.1 ABI 2)
 *
 * Architecture & Touch-First Design:
 *  - Instant complete first frame in hb_raw_init(): lazy font loading + shallow
 *    /Books scan + cached .rnt cover preload -> zero blank white splash or
 *    half-second stall during RetailOS SpringBoard launch animation.
 *  - Touch-first frame pacing: input sampling and gesture arbitration ALWAYS run
 *    before deferred page decode, checkpoint flush, prefetch, or thumb decode;
 *    at most ONE bounded background job runs per quiet frame (!down).
 *  - 3-slot comic fit cache (prev / cur / next in .data-tracked OS heap) +
 *    per-chapter verified source stamp reuse -> 0 ms forward/back flips and
 *    live 60 FPS neighbor-reveal horizontal swipe in BOTH directions.
 *  - Rock-solid gesture arbitration:
 *      * Comic edges (54 px): immediate page turn on release (0 ms wait), rapid
 *        taps coalesce cleanly without dropping touches.
 *      * Comic center: 2nd-DOWN double-tap locking (380 ms, 38 px per axis,
 *        works even while HUD is open and tolerates slight drift into edges).
 *      * Instant 0 ms 3x preview on first raw zoom before HD decode finishes.
 *      * TXT center tap toggles HUD immediately (0 ms, no comic zoom wait).
 *      * Physical volume keys left strictly to system Music playback.
 *  - Cinema-grade pure black comic letterbox bars (day & night, raw & existing
 *    white-padded RNC1 caches), Venera/Lab-style bottom footer (chap:page +
 *    clock/battery), RTL-mirrored HUD scrubber with drag-up-to-cancel, and
 *    unified status + hairline + nav headers across Bookshelf & Chapters.
 */
#include "rn_platform.h"
#include "rn_img_decode.h"
#include "rn_font_pack.h"
#include "rn_txt_engine.h"
#include "rn_library.h"
#include "rn_comic_source.h"
#include "rn_auto_cache.h"
#include "rn_themes.h"
#include "rn_hud.h"
#include "rn_bookmarks.h"
#include "rn_delete.h"

#define RN_ZOOM_W           720
#define RN_ZOOM_H           1080
#define RN_ZOOM4_W          960
#define RN_ZOOM4_H          1440
#define RN_FIT_SLOTS        3
#define RN_THUMB_SLOTS      12

/* Touch & gesture thresholds:
 *  - TXT (no zoom): classic 68 px left/right edges + 0 ms center HUD toggle
 *  - Comic: narrow middle-side thumb strips ONLY (40 px wide, y = 120..311 ->
 *    14.8% area) for 0 ms edge flips; ALL 4 corners (top/bottom 120 px bands
 *    across full width) + 160 px center (85.2% area!) always allow effortless
 *    double-tap 3x zoom without accidental page turns! */
#define RN_TXT_EDGE_W       68
#define RN_COMIC_EDGE_W     40
#define RN_COMIC_EDGE_Y0    120
#define RN_COMIC_EDGE_Y1    312
#define RN_TAP_SLOP         14
#define RN_COMIC_TAP_SLOP   18
#define RN_SECOND_TAP_SLOP  26
#define RN_HDR_TAP_SLOP     20
#define RN_SWIPE_COMMIT_PX  20
#define RN_DOUBLE_TAP_MS    380u
#define RN_DOUBLE_TAP_DIST  54
#define RN_SAVE_DEBOUNCE_MS 220u
#define RN_BG_MCU_SLICE     10
#define RN_BG_ZOOM_SLICE    4

/* 32-bit XRGB8888 UI surface cache pool slices (lines of width 240).
 * 640 row lines = 8 shelf rows (80px) or 10 chapter rows (62px) cached in RAM
 * (~835 KB total; freed immediately when entering comic/TXT reading so the
 * real Nano 7 ~4 MB OS heap never fragments or OOMs on zoom!). */
#define RN_UI_HDR_LINES     104
#define RN_UI_FTR_LINES     28
#define RN_UI_HERO_LINES    96
#define RN_UI_ROW_LINES     640
#define RN_UI_POOL_LINES    (RN_UI_HDR_LINES + RN_UI_FTR_LINES + RN_UI_HERO_LINES + RN_UI_ROW_LINES)
#define RN_MAX_ROW_SLOTS    10

/* Unified 2-row header geometry (Status 20px + Divider 1px + Nav 37px) */
#define RN_STATUS_H         20
#define RN_SHELF_HDR_H      58
#define RN_SHELF_BOT_H      26
#define RN_SHELF_HERO_H     92
#define RN_SHELF_ROW_H      80

#define RN_CHAP_HDR_H       102
#define RN_CHAP_BOT_H       26
#define RN_CHAP_ROW_H       62

#define RN_TOC_HDR_H        48
#define RN_TOC_ROW_H        48
#define RN_BM_HDR_H         48
#define RN_BM_ROW_H         54
#define RN_FONT_HDR_H       142
#define RN_FONT_ROW_H       54

#define RN_COMIC_FOOTER_H   22
#define RN_TXT_IMG_H        (RN_SCREEN_H - 22)

typedef enum {
    RN_VIEW_SHELF      = 0,
    RN_VIEW_CHAPTERS   = 1,
    RN_VIEW_READ_COMIC = 2,
    RN_VIEW_READ_TXT   = 3,
    RN_VIEW_SETTINGS   = 4,
    RN_VIEW_TXT_TOC    = 5,
    RN_VIEW_BOOKMARKS  = 6,
    RN_VIEW_FONTS      = 7,
} rn_view_t;

/* Relaunch-persistent heap pointers in .data (NOT zeroed by hb_raw_surface .bss clear!) */
#ifdef RN_HOST_TEST
#define RN_PERSIST_DATA
#else
#define RN_PERSIST_DATA __attribute__((section(".data")))
#endif
static uint32_t           *s_ui_pool                  RN_PERSIST_DATA = 0;
static uint16_t           *s_fit_pool[RN_FIT_SLOTS]   RN_PERSIST_DATA = { 0, 0, 0 };
static uint16_t           *s_zoom_buf                 RN_PERSIST_DATA = 0;
static uint16_t           *s_opt_buf                  RN_PERSIST_DATA = 0;
static uint16_t           *s_opt_zoom_buf             RN_PERSIST_DATA = 0;
static uint8_t            *s_opt_gray_buf             RN_PERSIST_DATA = 0;
static rn_txt_toc_entry_t *s_relaunch_toc             RN_PERSIST_DATA = 0;
static rn_jpg_job_t       *s_jpg_job                  RN_PERSIST_DATA = 0;
static uint16_t           *s_txt_img_buf              RN_PERSIST_DATA = 0;

/* Active buffer pointers (mirror current & neighbor slots for drag/compat) */
static uint16_t *s_fit_buf;
static uint16_t *s_prefetch_buf;

/* UI pool slice helpers */
static inline uint32_t *rn_ui_hdr_buf(void)  { return s_ui_pool; }
static inline uint32_t *rn_ui_ftr_buf(void)  { return s_ui_pool + RN_SCREEN_W * RN_UI_HDR_LINES; }
static inline uint32_t *rn_ui_hero_buf(void) { return s_ui_pool + RN_SCREEN_W * (RN_UI_HDR_LINES + RN_UI_FTR_LINES); }
static inline uint32_t *rn_ui_rows_buf(void) { return s_ui_pool + RN_SCREEN_W * (RN_UI_HDR_LINES + RN_UI_FTR_LINES + RN_UI_HERO_LINES); }

/* Row cache metadata */
static int      s_cache_view;
static uint8_t  s_cache_hdr_ok;
static uint8_t  s_cache_ftr_ok;
static uint8_t  s_cache_hero_ok;
static int      s_row_id[RN_MAX_ROW_SLOTS];
static uint32_t s_row_age[RN_MAX_ROW_SLOTS];
static uint32_t s_row_tick;

/* Core runtime state in .bss */
static rn_prefs_t      s_prefs;
static rn_work_t       s_works[RN_MAX_WORKS];
static int             s_work_count;
static int             s_open_work;
static int             s_recent_work;

static rn_chapter_t    s_chapters[RN_MAX_CHAPTERS];
static int             s_chap_count;
static int             s_open_chap;

static rn_page_entry_t s_pages[RN_MAX_IMG_PAGES];
static int             s_page_count;
static int             s_cur_page;

static rn_txt_doc_t    s_txt;
static uint8_t         s_fit_ok;
static rn_page_stamp_t s_fit_stamp;

/* 3-slot comic fit cache metadata + per-chapter session verified stamps */
static int             s_slot_work[RN_FIT_SLOTS];
static int             s_slot_chap[RN_FIT_SLOTS];
static int             s_slot_page[RN_FIT_SLOTS];
static uint8_t         s_slot_land[RN_FIT_SLOTS];
static uint8_t         s_slot_ok[RN_FIT_SLOTS];
static uint8_t         s_slot_cached[RN_FIT_SLOTS]; /* 1 = RNC1 or .rnf persisted */
static uint16_t        s_slot_src_w[RN_FIT_SLOTS];
static uint16_t        s_slot_src_h[RN_FIT_SLOTS];
static rn_page_stamp_t s_slot_stamp[RN_FIT_SLOTS];
static rn_page_stamp_t s_chap_stamps[RN_MAX_IMG_PAGES];
static uint8_t         s_chap_rnf_known[RN_MAX_IMG_PAGES]; /* 1 = confirmed in .rnf */
static uint8_t         s_chap_rnz_known[RN_MAX_IMG_PAGES]; /* 1 = confirmed in .rnz */

/* On-device chapter optimize modal, look-ahead warmer, chapter jump, & cache stats */
static uint8_t         s_chap_opt_active;
static int             s_chap_opt_page;
static int             s_chap_opt_done;
static int             s_chap_cached_cnt;
static int             s_warm_page;
static uint8_t         s_chap_jump_open;
static uint8_t         s_chap_jump_drag;
static int             s_chap_jump_idx;
static int             s_cache_stat_files;
static uint32_t        s_cache_stat_bytes;

/* Prefetch summary mirror (compatible with existing test assertions) */
static uint8_t         s_pref_ok;
static int             s_pref_page;

/* 12-slot LRU thumbnail cache */
static int             s_thumb_work[RN_THUMB_SLOTS];
static uint32_t        s_thumb_age[RN_THUMB_SLOTS];
static uint16_t        s_thumb_pix[RN_THUMB_SLOTS][RN_THUMB_W * RN_THUMB_H];
static uint32_t        s_thumb_tick;
static int             s_thumb_pending;

/* UI navigation & deferred decode state */
static rn_view_t       s_view;
static rn_view_t       s_settings_back;
static uint8_t         s_boot_stage; /* 2 immediately after hb_raw_init! */
static uint8_t         s_pending_comic_load;
static int             s_pending_comic_page;
static uint8_t         s_pending_zoom_load;
static rn_hud_state_t  s_hud;
static int             s_preview_pct, s_boundary;
static uint8_t         s_restore_zoom;

/* Coalesced progress checkpoint queue */
#define RN_PENDING_CAP 8
static rn_checkpoint_t s_save_queue[RN_PENDING_CAP], s_last_saved;
static uint8_t         s_save_pending, s_save_failed, s_save_urgent;
static uint32_t        s_save_queued_ms, s_retry_at;

static uint8_t         s_zoomed;
static uint8_t         s_zoom_ready;
static uint8_t         s_zoom_cached; /* 1 = current s_zoom_buf persisted to .rnz or from .rn1 */
static uint8_t         s_zoom_is_g4;  /* 1 = s_zoom_buf holds packed 4-bit gray (960x1440 4x HD!) */
static int             s_zoom_w, s_zoom_h;
static int             s_zoom_tap_x, s_zoom_tap_y;
static uint8_t         s_landscape;
static int             s_pan_x, s_pan_y;
static uint8_t         s_dirty;
static uint32_t        s_frame;
static uint32_t        s_idle_frames;
static uint32_t        s_last_input_ms;
static uint32_t        s_last_status_ms;
static rn_sys_status_t s_sys;
static char            s_toast[64];
static uint32_t        s_toast_until;

/* Scroll state (sub-pixel 1/16 px iOS-grade momentum decay) */
static int             s_shelf_scroll;
static int             s_chap_scroll;
static int             s_toc_scroll;
static int             s_bm_scroll;
static int             s_font_scroll;
static int             s_scroll_vel;
static int             s_scroll_frac;
static int             s_drag_vel16;
static uint32_t        s_last_motion_frame;
static uint8_t         s_bright_drag;

/* Per-work manual bookmarks state (atomic .bm.a/.bm.b in /Data/ReaderNext/prog) */
static rn_bookmark_store_t s_bm_store;
static uint64_t            s_bm_work_id;
static rn_view_t           s_bm_back;
static uint8_t             s_toc_tab; /* 0 = chapters, 1 = bookmarks */

/* On-device book & chapter management / safe sliced deletion state */
static char                s_lib_root[32];
static uint8_t             s_shelf_manage;
static uint8_t             s_chap_manage;
static uint8_t             s_del_confirm;
static rn_del_job_t        s_del_job;

/* Touch & gesture arbitration state */
static int             s_prev_down;
static int             s_press_x, s_press_y;
static int             s_last_x, s_last_y;
static int             s_moved;
static int             s_swipe_axis;     /* 0=none, 1=horiz, -1=vert */
static int             s_comic_drag_x;
static uint8_t         s_braked;
static uint8_t         s_pending_tap;
static uint8_t         s_second_tap;
static uint32_t        s_pending_ms;
static int             s_pending_x, s_pending_y;
static uint8_t         s_preempt_valid;
static int             s_preempt_x, s_preempt_y;

/* Zero-cost diagnostic telemetry (sampled vs committed vs displayed) */
static uint32_t        s_diag_presses;
static uint32_t        s_diag_releases;
static uint32_t        s_diag_turns_committed;
static uint32_t        s_diag_zoom_toggles;
static uint32_t        s_diag_hud_toggles;
static uint32_t        s_diag_brakes;
static uint32_t        s_diag_cache_hits;
static uint32_t        s_diag_cache_misses;
static uint32_t        s_diag_auto_cache_hits;
static uint32_t        s_diag_zoom_cache_hits;

static char            s_path_tmp[RN_PATH_CAP];
static char            s_zpath_tmp[RN_PATH_CAP];
static char            s_str_tmp[96];

static inline int rn_abs(int v) { return v < 0 ? -v : v; }
static inline int rn_clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static inline const rn_palette_t *rn_pal(void)
{
    int t = s_prefs.theme < 4 ? s_prefs.theme : 0;
    int n = s_prefs.night ? 1 : 0;
    return &k_rn_palettes[t][n];
}

static void rn_cache_invalidate(void)
{
    s_cache_view = -1;
    s_cache_hdr_ok = 0;
    s_cache_ftr_ok = 0;
    s_cache_hero_ok = 0;
    for (int i = 0; i < RN_MAX_ROW_SLOTS; i++) { s_row_id[i] = -1; s_row_age[i] = 0; }
}

static void rn_jpg_job_cancel(void)
{
    if (s_jpg_job && s_jpg_job->active) rn_jpg_job_close(s_jpg_job);
}

static void rn_free_zoom(void);
static void rn_sync_fit_ptrs(void);

static void rn_free_ui_pool(void)
{
    if (s_ui_pool) { rn_free(s_ui_pool); s_ui_pool = 0; }
    rn_cache_invalidate();
}

static void rn_release_comic_pools(void)
{
    rn_free_zoom();
    if (s_jpg_job) {
        rn_jpg_job_cancel();
        rn_free(s_jpg_job);
        s_jpg_job = 0;
    }
    for (int i = 0; i < RN_FIT_SLOTS; i++) {
        if (s_fit_pool[i]) { rn_free(s_fit_pool[i]); s_fit_pool[i] = 0; }
        s_slot_work[i] = -1;
        s_slot_chap[i] = -1;
        s_slot_page[i] = -1;
        s_slot_land[i] = 0;
        s_slot_ok[i] = 0;
        s_slot_cached[i] = 0;
        s_slot_src_w[i] = 0;
        s_slot_src_h[i] = 0;
        s_slot_stamp[i] = (rn_page_stamp_t){0};
    }
    s_fit_ok = 0;
    s_fit_buf = 0;
    s_prefetch_buf = 0;
    s_pref_ok = 0;
    s_pref_page = -1;
}

/* Reclaim non-essential comic/UI RAM before any big zoom or chapter-opt allocation
 * so Nano 7's ~4 MB OS heap / 2 MiB max-contiguous-block never OOMs unnecessarily! */
static void rn_reclaim_comic_ram(bool drop_neighbor_fits)
{
    rn_free_ui_pool();
    if (s_jpg_job && !s_jpg_job->active) {
        rn_free(s_jpg_job);
        s_jpg_job = 0;
    }
    if (drop_neighbor_fits) {
        int keep = (s_view == RN_VIEW_READ_COMIC && s_fit_ok) ? (s_cur_page % RN_FIT_SLOTS) : -1;
        for (int i = 0; i < RN_FIT_SLOTS; i++) {
            if (i == keep) continue;
            if (s_fit_pool[i]) { rn_free(s_fit_pool[i]); s_fit_pool[i] = 0; }
            s_slot_ok[i] = 0;
            s_slot_cached[i] = 0;
            s_slot_page[i] = -1;
        }
        rn_sync_fit_ptrs();
    }
}

static void rn_opt_buf_free(void)
{
    if (s_jpg_job && s_jpg_job->active && (s_warm_page >= 0 || s_chap_opt_active))
        rn_jpg_job_cancel();
    if (s_opt_buf)      { rn_free(s_opt_buf);      s_opt_buf      = 0; }
    if (s_opt_zoom_buf) { rn_free(s_opt_zoom_buf); s_opt_zoom_buf = 0; }
    if (s_opt_gray_buf) { rn_free(s_opt_gray_buf); s_opt_gray_buf = 0; }
    s_warm_page = -1;
    s_chap_opt_active = 0;
}

static bool rn_ensure_opt_buf(void)
{
    if (s_opt_buf) return true;
    s_opt_buf = (uint16_t *)rn_alloc((uint32_t)(RN_SCREEN_W * RN_SCREEN_H * 2u));
    if (!s_opt_buf) {
        rn_reclaim_comic_ram(true);
        s_opt_buf = (uint16_t *)rn_alloc((uint32_t)(RN_SCREEN_W * RN_SCREEN_H * 2u));
    }
    return s_opt_buf != 0;
}

static bool rn_ensure_opt_zoom_buf(void)
{
    if (s_opt_gray_buf) { rn_free(s_opt_gray_buf); s_opt_gray_buf = 0; }
    if (s_opt_zoom_buf) return true;
    rn_free_ui_pool();
    s_opt_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
    if (!s_opt_zoom_buf) {
        rn_reclaim_comic_ram(true);
        s_opt_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
    }
    return s_opt_zoom_buf != 0;
}

static bool rn_ensure_opt_gray_buf(void)
{
    if (s_opt_zoom_buf) { rn_free(s_opt_zoom_buf); s_opt_zoom_buf = 0; }
    if (s_opt_gray_buf) return true;
    rn_free_ui_pool();
    s_opt_gray_buf = (uint8_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H));
    if (!s_opt_gray_buf) {
        rn_reclaim_comic_ram(true);
        s_opt_gray_buf = (uint8_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H));
    }
    return s_opt_gray_buf != 0;
}

static void rn_free_txt_zoom(void);

static void rn_open_settings(rn_view_t back_view)
{
    rn_opt_buf_free();
    rn_jpg_job_cancel();
    rn_free_txt_zoom();
    if (s_zoom_buf && !s_zoom_ready) rn_free_zoom();
    rn_auto_cache_stats(&s_cache_stat_files, &s_cache_stat_bytes);
    s_shelf_manage = 0;
    s_chap_manage = 0;
    s_del_confirm = 0;
    s_settings_back = back_view;
    s_view = RN_VIEW_SETTINGS;
    s_scroll_vel = 0;
    s_scroll_frac = 0;
    s_dirty = 1;
}

static bool rn_preempt_poll(void)
{
    int px = 0, py = 0;
    if (rn_touch_peek(&px, &py)) {
        s_preempt_valid = 1;
        s_preempt_x = px;
        s_preempt_y = py;
        return true;
    }
    return false;
}

static bool rn_ensure_jpg_job(void)
{
    if (s_jpg_job) return true;
    s_jpg_job = (rn_jpg_job_t *)rn_alloc((uint32_t)sizeof(rn_jpg_job_t));
    if (s_jpg_job) memset(s_jpg_job, 0, sizeof(*s_jpg_job));
    return s_jpg_job != 0;
}

static void rn_prefetch_invalidate(void)
{
    rn_opt_buf_free();
    rn_jpg_job_cancel();
    for (int i = 0; i < RN_FIT_SLOTS; i++) {
        s_slot_work[i] = -1;
        s_slot_chap[i] = -1;
        s_slot_page[i] = -1;
        s_slot_land[i] = 0;
        s_slot_ok[i] = 0;
        s_slot_cached[i] = 0;
        s_slot_src_w[i] = 0;
        s_slot_src_h[i] = 0;
        s_slot_stamp[i] = (rn_page_stamp_t){0};
    }
    s_fit_stamp = (rn_page_stamp_t){0};
    s_pref_ok = 0;
    s_pref_page = -1;
    s_fit_buf = s_fit_pool[0];
    s_prefetch_buf = s_fit_pool[1];
}

/* TXT full-page illustration & zoom cache */
static char            s_txt_img_path[RN_PATH_CAP];
static uint16_t        s_txt_img_bg;
static uint8_t         s_txt_img_ok;
static uint8_t         s_txt_img_rot;
static uint16_t        s_txt_img_src_w;
static uint16_t        s_txt_img_src_h;
static uint8_t         s_txt_zoomed;

static void rn_free_txt_zoom(void)
{
    if (s_txt_zoomed) {
        s_txt_zoomed = 0;
        rn_free_zoom();
    }
}

static void rn_free_txt_img(void)
{
    rn_free_txt_zoom();
    if (s_txt_img_buf) { rn_free(s_txt_img_buf); s_txt_img_buf = 0; }
    s_txt_img_path[0] = 0;
    s_txt_img_ok = 0;
    s_txt_img_rot = 0;
    s_txt_img_src_w = 0;
    s_txt_img_src_h = 0;
}

static inline int rn_active_font_idx(void)
{
    return rn_rnf_find_by_tag(rn_prefs_get_font_tag(&s_prefs));
}

static inline const char *rn_active_font_name(void)
{
    int idx = rn_active_font_idx();
    return (idx >= 0 && idx < s_rnf_count) ? s_rnf_list[idx].name : "System font";
}

static void rn_sync_active_font(void)
{
    int idx = rn_active_font_idx();
    if (idx >= 0) {
        if (!rn_rnf_activate(idx, (int)s_prefs.font_sz))
            rn_rnf_unload();
    } else {
        rn_rnf_unload();
    }
}

static bool rn_ensure_ui_pool(void)
{
    rn_free_txt_img();
    if (s_ui_pool) return true;
    s_ui_pool = (uint32_t *)rn_alloc((uint32_t)(RN_SCREEN_W * RN_UI_POOL_LINES * 4u));
    return s_ui_pool != 0;
}

static bool rn_ensure_fit_slot(int slot)
{
    if (slot < 0 || slot >= RN_FIT_SLOTS) return false;
    if (s_fit_pool[slot]) return true;
    s_fit_pool[slot] = (uint16_t *)rn_alloc((uint32_t)(RN_SCREEN_W * RN_SCREEN_H * 2u));
    return s_fit_pool[slot] != 0;
}

static int rn_comic_slot_for(int page)
{
    if (page < 0 || page >= s_page_count) return -1;
    int slot = page % RN_FIT_SLOTS;
    if (s_slot_ok[slot] && s_fit_pool[slot] &&
        s_slot_work[slot] == s_open_work && s_slot_chap[slot] == s_open_chap &&
        s_slot_page[slot] == page && s_slot_land[slot] == s_landscape) {
        return slot;
    }
    return -1;
}

static inline bool rn_comic_prefetched(int page)
{
    return rn_comic_slot_for(page) >= 0;
}

static void rn_sync_fit_ptrs(void)
{
    int cur_s = rn_comic_slot_for(s_cur_page);
    s_fit_buf = (cur_s >= 0) ? s_fit_pool[cur_s] : s_fit_pool[0];
    int nxt_s = rn_comic_slot_for(s_cur_page + 1);
    int prv_s = rn_comic_slot_for(s_cur_page - 1);
    if (nxt_s >= 0) {
        s_prefetch_buf = s_fit_pool[nxt_s];
        s_pref_ok = 1;
        s_pref_page = s_cur_page + 1;
    } else if (prv_s >= 0) {
        s_prefetch_buf = s_fit_pool[prv_s];
        s_pref_ok = 1;
        s_pref_page = s_cur_page - 1;
    } else {
        s_prefetch_buf = s_fit_pool[(s_cur_page + 1) % RN_FIT_SLOTS];
        s_pref_ok = 0;
        s_pref_page = -1;
    }
}

/* Exact aspect-fit rectangle inside a canvas (matches Reader Studio renderLayerRGB() byte-for-byte). */
static void rn_fit_rect_for_dims(int src_w, int src_h, int canvas_w, int canvas_h,
                                 int *ox, int *oy, int *dw, int *dh)
{
    if (src_w <= 0 || src_h <= 0) {
        *ox = 0; *oy = 0; *dw = canvas_w; *dh = canvas_h;
        return;
    }
    if ((int64_t)src_w * canvas_h >= (int64_t)src_h * canvas_w) {
        int h = (int)(((int64_t)src_h * canvas_w + src_w / 2) / src_w);
        if (h < 1) h = 1;
        if (h > canvas_h) h = canvas_h;
        *dw = canvas_w;
        *dh = h;
        *ox = 0;
        *oy = (canvas_h - h) / 2;
    } else {
        int w = (int)(((int64_t)src_w * canvas_h + src_h / 2) / src_h);
        if (w < 1) w = 1;
        if (w > canvas_w) w = canvas_w;
        *dw = w;
        *dh = canvas_h;
        *ox = (canvas_w - w) / 2;
        *oy = 0;
    }
}

/* Map screen tap (tap_x, tap_y) strictly through the real Fit image rectangle onto the
 * real Zoom image rectangle (ROUND1.md Section 2: "map the zoom anchor to the actual image rectangle").
 * Pure in-RAM math (ZERO disk I/O so RAM-hit zoom is always guaranteed 0 bytes!). */
static void rn_apply_zoom_anchor(int tap_x, int tap_y, int zw, int zh)
{
    int sw = (int)s_fit_stamp.src_w;
    int sh = (int)s_fit_stamp.src_h;
    if ((sw <= 0 || sh <= 0) && s_cur_page >= 0 && s_cur_page < s_page_count) {
        int sl = rn_comic_slot_for(s_cur_page);
        if (sl >= 0 && s_slot_src_w[sl] > 0 && s_slot_src_h[sl] > 0) {
            sw = s_slot_src_w[sl];
            sh = s_slot_src_h[sl];
        }
    }
    if (s_landscape && sw > 0 && sh > 0) { int t = sw; sw = sh; sh = t; }

    int fox, foy, fdw, fdh;
    int zox, zoy, zdw, zdh;
    rn_fit_rect_for_dims(sw, sh, RN_SCREEN_W, RN_SCREEN_H, &fox, &foy, &fdw, &fdh);
    rn_fit_rect_for_dims(sw, sh, zw, zh, &zox, &zoy, &zdw, &zdh);

    int cx = rn_clamp(tap_x - fox, 0, fdw > 1 ? fdw - 1 : 0);
    int cy = rn_clamp(tap_y - foy, 0, fdh > 1 ? fdh - 1 : 0);
    int zx = zox + (fdw > 0 ? (int)(((int64_t)cx * zdw + fdw / 2) / fdw) : 0);
    int zy = zoy + (fdh > 0 ? (int)(((int64_t)cy * zdh + fdh / 2) / fdh) : 0);

    s_pan_x = rn_clamp(zx - RN_SCREEN_W / 2, 0, zw - RN_SCREEN_W);
    s_pan_y = rn_clamp(zy - RN_SCREEN_H / 2, 0, zh - RN_SCREEN_H);
}

static void rn_cache_slot_dims_from_path(int page, const char *path)
{
    int sl = rn_comic_slot_for(page);
    if (sl < 0 || (s_slot_src_w[sl] > 0 && s_slot_src_h[sl] > 0) || s_fit_stamp.src_w > 0) return;
    int pw = 0, ph = 0;
    if (rn_probe_image_dims(path, &pw, &ph) && pw > 0 && ph > 0) {
        s_slot_src_w[sl] = (uint16_t)(pw <= 65535 ? pw : 65535);
        s_slot_src_h[sl] = (uint16_t)(ph <= 65535 ? ph : 65535);
    }
}

static inline bool rn_pixel_is_near_white(uint16_t c)
{
    return (c & 0xF800u) >= 0xF000u && (c & 0x07E0u) >= 0x0780u && (c & 0x001Fu) >= 0x001Eu;
}

/* Convert ONLY the true exterior white letterbox bars of a white-padded RNC1 .fit
 * (ROUND1.md Section 2) to pure black 0x0000 using exact source dimensions (src_w, src_h).
 * Strictly preserves every interior pixel — including manga paper margins and blank pages! */
static void rn_comic_matte_fit_bars(uint16_t *buf, int src_w, int src_h)
{
    if (!buf || src_w <= 0 || src_h <= 0) return;

    int ox, oy, dw, dh;
    rn_fit_rect_for_dims(src_w, src_h, RN_SCREEN_W, RN_SCREEN_H, &ox, &oy, &dw, &dh);

    if (oy > 0 || oy + dh < RN_SCREEN_H) {
        int off_y = oy;
        int bot_y = oy + dh;

        int top = 0;
        while (top < off_y) {
            const uint16_t *row = buf + top * RN_SCREEN_W;
            bool all_white = true;
            for (int x = 0; x < RN_SCREEN_W; x++) {
                if (!rn_pixel_is_near_white(row[x])) { all_white = false; break; }
            }
            if (!all_white) break;
            top++;
        }
        if (top > 0) memset(buf, 0, (size_t)top * RN_SCREEN_W * 2u);

        int bot = RN_SCREEN_H - 1;
        while (bot >= bot_y) {
            const uint16_t *row = buf + bot * RN_SCREEN_W;
            bool all_white = true;
            for (int x = 0; x < RN_SCREEN_W; x++) {
                if (!rn_pixel_is_near_white(row[x])) { all_white = false; break; }
            }
            if (!all_white) break;
            bot--;
        }
        int bot_rows = (RN_SCREEN_H - 1) - bot;
        if (bot_rows > 0)
            memset(buf + (bot + 1) * RN_SCREEN_W, 0, (size_t)bot_rows * RN_SCREEN_W * 2u);
    } else if (ox > 0 || ox + dw < RN_SCREEN_W) {
        int off_x = ox;
        int right_x = ox + dw;

        int left = 0;
        while (left < off_x) {
            bool all_white = true;
            for (int y = 0; y < RN_SCREEN_H; y++) {
                if (!rn_pixel_is_near_white(buf[y * RN_SCREEN_W + left])) { all_white = false; break; }
            }
            if (!all_white) break;
            left++;
        }
        int right = RN_SCREEN_W - 1;
        while (right >= right_x) {
            bool all_white = true;
            for (int y = 0; y < RN_SCREEN_H; y++) {
                if (!rn_pixel_is_near_white(buf[y * RN_SCREEN_W + right])) { all_white = false; break; }
            }
            if (!all_white) break;
            right--;
        }
        if (left > 0 || right < RN_SCREEN_W - 1) {
            int rcols = (RN_SCREEN_W - 1) - right;
            for (int y = 0; y < RN_SCREEN_H; y++) {
                uint16_t *row = buf + y * RN_SCREEN_W;
                if (left > 0) memset(row, 0, (size_t)left * 2u);
                if (rcols > 0) memset(row + right + 1, 0, (size_t)rcols * 2u);
            }
        }
    }
}

/* Ultra-fast clipped 32-bit XRGB8888 blit (pure memcpy, ZERO RGB565 text fringes!) */
static void rn_blit_32_clipped(uint32_t *fb, const uint32_t *src32, int dst_y, int h, int clip_top, int clip_bot)
{
    int y0 = dst_y < clip_top ? (clip_top - dst_y) : 0;
    int y1 = (dst_y + h > clip_bot) ? (clip_bot - dst_y) : h;
    if (y0 >= y1) return;
    memcpy(fb + (dst_y + y0) * RN_SCREEN_W,
           src32 + y0 * RN_SCREEN_W,
           (size_t)(y1 - y0) * RN_SCREEN_W * 4u);
}

static inline uint32_t rn_dim_comic_pixel(uint16_t pixel)
{
    if (pixel == 0) return 0xff000000u;
    uint32_t px = rn_rgb565_to_xrgb(pixel);
    uint32_t r = (((px >> 16) & 255u) * 218u) >> 8;
    uint32_t g = (((px >>  8) & 255u) * 218u) >> 8;
    uint32_t b = (( px        & 255u) * 218u) >> 8;
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

/* Fast RGB565 -> XRGB8888 blit for comic fit buffer */
static void rn_blit_565_full(uint32_t *fb, const uint16_t *src565, bool night_dim)
{
    int n = RN_SCREEN_W * RN_SCREEN_H;
    if (!night_dim) {
        for (int i = 0; i < n; i++) {
            uint32_t c = src565[i];
            if (!c) { fb[i] = 0xff000000u; continue; }
            uint32_t r = (c >> 11) & 31u; r = (r << 3) | (r >> 2);
            uint32_t g = (c >>  5) & 63u; g = (g << 2) | (g >> 4);
            uint32_t b =  c        & 31u; b = (b << 3) | (b >> 2);
            fb[i] = 0xff000000u | (r << 16) | (g << 8) | b;
        }
    } else {
        for (int i = 0; i < n; i++) fb[i] = rn_dim_comic_pixel(src565[i]);
    }
}

static void rn_toast_show(const char *msg)
{
    rn_copy_str(s_toast, sizeof(s_toast), msg);
    s_toast_until = rn_uptime_ms() + 1600u;
    s_dirty = 1;
}

static void rn_free_zoom(void)
{
    if (s_jpg_job && s_jpg_job->active && s_jpg_job->is_zoom) rn_jpg_job_cancel();
    if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
    s_zoomed = 0;
    s_zoom_ready = 0;
    s_zoom_cached = 0;
    s_zoom_is_g4 = 0;
    s_zoom_w = RN_ZOOM_W;
    s_zoom_h = RN_ZOOM_H;
    s_pending_zoom_load = 0;
    s_pan_x = 0;
    s_pan_y = 0;
}

static void rn_close_txt_safe(void)
{
    rn_free_txt_img();
    if (s_txt.toc) { rn_free(s_txt.toc); s_txt.toc = 0; }
    s_relaunch_toc = 0;
    s_txt.toc_count = 0;
    s_txt.file_size = 0;
    s_txt.page_img[0] = 0;
}

static int rn_find_recent_work(void)
{
    uint64_t h = rn_prefs_get_last_hash(&s_prefs);
    if (!h) return -1;
    for (int i = 0; i < s_work_count; i++)
        if (s_works[i].id_hash == h) return i;
    for (int i = 0; i < s_work_count; ++i)
        if (s_works[i].legacy_ok && rn_fnv64_str(s_works[i].name) == h) return i;
    return -1;
}

static bool rn_shelf_hero_visible(void)
{
    if (s_shelf_manage || s_recent_work < 0 || s_recent_work >= s_work_count) return false;
    int y = RN_SHELF_HDR_H + 6 - s_shelf_scroll;
    int view_bot = RN_SCREEN_H - RN_SHELF_BOT_H;
    return (y + RN_SHELF_HERO_H > RN_SHELF_HDR_H && y < view_bot);
}

static void rn_shelf_visible_rows(int *out_first, int *out_last)
{
    *out_first = 0;
    *out_last = -1;
    if (s_work_count <= 0) return;
    int y = RN_SHELF_HDR_H + 6 - s_shelf_scroll;
    if (!s_shelf_manage && s_recent_work >= 0 && s_recent_work < s_work_count)
        y += RN_SHELF_HERO_H + 6;
    int view_bot = RN_SCREEN_H - RN_SHELF_BOT_H;
    int first = -1, last = -1;
    for (int i = 0; i < s_work_count; i++) {
        if (y + RN_SHELF_ROW_H > RN_SHELF_HDR_H && y < view_bot) {
            if (first < 0) first = i;
            last = i;
        }
        y += RN_SHELF_ROW_H;
    }
    if (first >= 0) { *out_first = first; *out_last = last; }
}

static bool rn_thumb_is_loaded(int wi)
{
    for (int j = 0; j < RN_THUMB_SLOTS; j++)
        if (s_thumb_work[j] == wi) return true;
    return false;
}

static bool rn_thumb_is_priority_work(int wi)
{
    if (wi < 0 || wi >= s_work_count) return false;
    if (rn_shelf_hero_visible() && wi == s_recent_work) return true;
    int first, last;
    rn_shelf_visible_rows(&first, &last);
    if (last < first) return false;
    int lo = first > 0 ? first - 1 : 0;
    int hi = last + 1 < s_work_count ? last + 1 : s_work_count - 1;
    return (wi >= lo && wi <= hi);
}

static bool rn_thumb_is_strictly_visible(int wi)
{
    if (wi < 0 || wi >= s_work_count) return false;
    if (rn_shelf_hero_visible() && wi == s_recent_work) return true;
    int first, last;
    rn_shelf_visible_rows(&first, &last);
    return (last >= first && wi >= first && wi <= last);
}

/* Queue the next missing cover ONLY within the visible shelf viewport (+1 row above/below).
 * That window holds at most ~8 distinct works (< RN_THUMB_SLOTS = 12), so decoding always
 * converges to s_thumb_pending = -1 with zero LRU thrashing even with 96 books! */
static void rn_thumb_queue_visible(void)
{
    if (s_thumb_pending >= 0 && s_thumb_pending < s_work_count &&
        rn_thumb_is_strictly_visible(s_thumb_pending) &&
        s_works[s_thumb_pending].cover_path[0] && !rn_thumb_is_loaded(s_thumb_pending)) {
        return;
    }
    s_thumb_pending = -1;
    if (rn_shelf_hero_visible() && s_works[s_recent_work].cover_path[0] && !rn_thumb_is_loaded(s_recent_work)) {
        s_thumb_pending = s_recent_work;
        return;
    }
    int first, last;
    rn_shelf_visible_rows(&first, &last);
    if (last < first) return;
    for (int i = first; i <= last; i++) {
        if (s_works[i].cover_path[0] && !rn_thumb_is_loaded(i)) {
            s_thumb_pending = i;
            return;
        }
    }
    if (last + 1 < s_work_count && s_works[last + 1].cover_path[0] && !rn_thumb_is_loaded(last + 1)) {
        s_thumb_pending = last + 1;
        return;
    }
    if (first > 0 && s_works[first - 1].cover_path[0] && !rn_thumb_is_loaded(first - 1)) {
        s_thumb_pending = first - 1;
        return;
    }
}

static void rn_thumb_touch_visible_and_queue(void)
{
    if (rn_shelf_hero_visible()) {
        for (int j = 0; j < RN_THUMB_SLOTS; j++)
            if (s_thumb_work[j] == s_recent_work) { s_thumb_age[j] = ++s_thumb_tick; break; }
    }
    int first, last;
    rn_shelf_visible_rows(&first, &last);
    for (int i = first; i <= last; i++) {
        for (int j = 0; j < RN_THUMB_SLOTS; j++)
            if (s_thumb_work[j] == i) { s_thumb_age[j] = ++s_thumb_tick; break; }
    }
    rn_thumb_queue_visible();
}

static void rn_thumb_invalidate_all(void)
{
    for (int i = 0; i < RN_THUMB_SLOTS; i++) { s_thumb_work[i] = -1; s_thumb_age[i] = 0; }
    s_thumb_pending = -1;
}

static const uint16_t *rn_thumb_lookup(int work_idx)
{
    for (int i = 0; i < RN_THUMB_SLOTS; i++) {
        if (s_thumb_work[i] == work_idx) {
            s_thumb_age[i] = ++s_thumb_tick;
            return s_thumb_pix[i];
        }
    }
    if (s_works[work_idx].cover_path[0] &&
        (s_thumb_pending < 0 || !rn_thumb_is_strictly_visible(s_thumb_pending)))
        s_thumb_pending = work_idx;
    return 0;
}

static void rn_preload_one_cached_thumb(int wi, int *slot)
{
    if (*slot >= RN_THUMB_SLOTS || wi < 0 || wi >= s_work_count) return;
    if (!s_works[wi].cover_path[0] || rn_thumb_is_loaded(wi)) return;
    if (rn_load_cached_thumb_only(&s_works[wi], s_thumb_pix[*slot])) {
        s_thumb_work[*slot] = wi;
        s_thumb_age[*slot] = ++s_thumb_tick;
        (*slot)++;
    }
}

/* Preload already-cached .rnt thumbnails (<1ms each, zero JPEG decode!) for frame 0 */
static void rn_preload_cached_thumbs(void)
{
    int slot = 0;
    if (s_recent_work >= 0 && s_recent_work < s_work_count)
        rn_preload_one_cached_thumb(s_recent_work, &slot);
    int first, last;
    rn_shelf_visible_rows(&first, &last);
    if (last >= first) {
        for (int i = first; i <= last && slot < RN_THUMB_SLOTS; i++)
            rn_preload_one_cached_thumb(i, &slot);
        if (last + 1 < s_work_count) rn_preload_one_cached_thumb(last + 1, &slot);
        if (first > 0) rn_preload_one_cached_thumb(first - 1, &slot);
    }
    int lim = s_work_count < RN_THUMB_SLOTS ? s_work_count : RN_THUMB_SLOTS;
    for (int i = 0; i < lim && slot < RN_THUMB_SLOTS; i++)
        rn_preload_one_cached_thumb(i, &slot);
}

static void rn_thumb_decode_pending(void)
{
    if (s_thumb_pending < 0 || s_thumb_pending >= s_work_count) { s_thumb_pending = -1; return; }
    rn_jpg_job_cancel();
    int wi = s_thumb_pending;
    s_thumb_pending = -1;
    if (rn_thumb_is_loaded(wi)) { rn_thumb_queue_visible(); return; }

    /* Pick empty slot first, else oldest NON-priority slot so visible covers are never evicted */
    int slot = -1;
    uint32_t best_age = 0xFFFFFFFFu;
    for (int i = 0; i < RN_THUMB_SLOTS; i++) {
        if (s_thumb_work[i] < 0) { slot = i; break; }
        if (!rn_thumb_is_priority_work(s_thumb_work[i]) && s_thumb_age[i] < best_age) {
            best_age = s_thumb_age[i];
            slot = i;
        }
    }
    if (slot < 0) {
        slot = 0;
        best_age = 0xFFFFFFFFu;
        for (int i = 0; i < RN_THUMB_SLOTS; i++) {
            if (s_thumb_age[i] < best_age) { best_age = s_thumb_age[i]; slot = i; }
        }
    }
    const rn_palette_t *p = rn_pal();
    uint16_t bg565 = rn_rgb565((uint8_t)(p->card >> 16), (uint8_t)(p->card >> 8), (uint8_t)p->card);
    if (rn_load_work_thumb(&s_works[wi], s_thumb_pix[slot], bg565)) {
        s_thumb_work[slot] = wi;
        s_thumb_age[slot] = ++s_thumb_tick;
        if (wi == s_recent_work) s_cache_hero_ok = 0;
        for (int i = 0; i < RN_MAX_ROW_SLOTS; i++)
            if (s_row_id[i] == wi) s_row_id[i] = -1;
        s_dirty = 1;
    } else {
        s_works[wi].cover_path[0] = 0;
    }

    rn_thumb_queue_visible();
}

/* Flush one coalesced checkpoint to FAT32 (ONLY called on quiet frames or urgent exit/HUD). */
static bool rn_flush_progress(void)
{
    if (!s_save_pending) return true;
    const rn_checkpoint_t *r = &s_save_queue[0];
    rn_work_t *w = NULL;
    for (int i = 0; i < s_work_count; i++) {
        if (s_works[i].id_hash == r->work) { w = &s_works[i]; break; }
    }
    if (!w) return false;
    rn_chapter_t *c = NULL;
    if (s_open_work >= 0 && w == &s_works[s_open_work] && s_open_chap >= 0 &&
        s_open_chap < s_chap_count && s_chapters[s_open_chap].id == r->chapter)
        c = &s_chapters[s_open_chap];
    uint32_t sequence = 0;
    if (c && !s_save_failed) sequence = c->sequence;
    else {
        rn_checkpoint_t previous;
        if (rn_checkpoint_read(w->id_hash, r->chapter, false, &previous)) sequence = previous.sequence;
    }
    if (!rn_checkpoint_write(*r, r->chapter, &sequence)) return false;
    if (c) c->sequence = sequence;
    if (w->disk_chapter != r->chapter) {
        if (!rn_checkpoint_write(*r, 0, &w->sequence)) return false;
        w->disk_chapter = r->chapter;
    }
    if (rn_prefs_get_last_hash(&s_prefs) != w->id_hash) {
        uint64_t old = rn_prefs_get_last_hash(&s_prefs);
        rn_prefs_set_last_hash(&s_prefs, w->id_hash);
        if (!rn_prefs_save(&s_prefs)) { rn_prefs_set_last_hash(&s_prefs, old); return false; }
    }
    s_last_saved = *r;
    --s_save_pending;
    for (unsigned i = 0; i < s_save_pending; i++) s_save_queue[i] = s_save_queue[i + 1];
    s_save_failed = 0;
    if (!s_save_pending) s_save_urgent = 0;
    return true;
}

static void rn_persist_reading(void)
{
    bool comic = s_view == RN_VIEW_READ_COMIC;
    if ((!comic && s_view != RN_VIEW_READ_TXT) || (comic && !s_fit_ok) ||
        s_open_chap < 0 || s_open_chap >= s_chap_count || s_open_work < 0) return;
    rn_work_t *w = &s_works[s_open_work];
    rn_chapter_t *c = &s_chapters[s_open_chap];
    uint32_t pos = comic ? (uint32_t)s_cur_page : s_txt.cur_off;
    int pct = comic ? (s_page_count > 1 ? s_cur_page * 100 / (s_page_count - 1) : 100) :
              rn_txt_progress_pct(&s_txt);
    c->done |= pct == 100;
    c->started = 1;
    c->saved_pos = pos;
    c->zoom = comic && s_zoomed;
    c->land = comic && s_landscape;
    c->x = c->zoom ? s_pan_x : 0;
    c->y = c->zoom ? s_pan_y : 0;
    w->last_pos = pos; w->recent_id = c->id;
    w->last_chapter = s_open_chap;
    w->last_pct = (s_open_chap * 100 + pct) / s_chap_count;
    s_recent_work = s_open_work;
    rn_checkpoint_t r = { .magic = RN_CHECKPOINT_MAGIC, .work = w->id_hash, .chapter = c->id,
        .pos = pos, .x = c->x, .y = c->y, .pages = comic ? s_page_count : 0,
        .flags = RN_STARTED | (c->done ? RN_DONE : 0) | (c->zoom ? RN_ZOOM : 0) |
                 (c->land ? RN_LAND : 0) | (w->rtl ? RN_RTL : 0), .pct = w->last_pct };
    s_save_queued_ms = rn_uptime_ms();
    if (s_save_pending) {
        rn_checkpoint_t *last = &s_save_queue[s_save_pending - 1];
        if (last->work == r.work && last->chapter == r.chapter) { *last = r; return; }
    } else if (!memcmp(&r, &s_last_saved, sizeof(r))) return;
    if (s_save_pending == RN_PENDING_CAP) {
        rn_toast_show("No space: not saved");
        return;
    }
    s_save_queue[s_save_pending++] = r;
}

static void rn_toggle_comic_zoom(int tap_x, int tap_y);
static bool rn_step_zoom_comic(bool allow_preempt);

/* Finalize a completed raw/auto-cached slot (raw decoders already fill 0x0000 letterbox). */
static void rn_finish_raw_slot(int page, int slot, bool from_cache)
{
    s_slot_work[slot]   = s_open_work;
    s_slot_chap[slot]   = s_open_chap;
    s_slot_page[slot]   = page;
    s_slot_land[slot]   = s_landscape;
    s_slot_stamp[slot]  = (rn_page_stamp_t){0};
    if (!from_cache && s_jpg_job && s_jpg_job->dec.width > 0 && s_jpg_job->dec.height > 0) {
        s_slot_src_w[slot] = (uint16_t)(s_jpg_job->dec.width  <= 65535 ? s_jpg_job->dec.width  : 65535);
        s_slot_src_h[slot] = (uint16_t)(s_jpg_job->dec.height <= 65535 ? s_jpg_job->dec.height : 65535);
    } else {
        s_slot_src_w[slot] = 0;
        s_slot_src_h[slot] = 0;
    }
    s_slot_cached[slot] = from_cache ? 1 : 0;
    s_slot_ok[slot]     = 1;
}

/* Load one comic fit page into its dedicated 3-slot buffer (page % 3). */
static bool rn_decode_comic_slot(int page, bool prepared_only, bool is_bg_pref)
{
    if (page < 0 || page >= s_page_count || s_open_chap < 0 || s_open_chap >= s_chap_count) return false;
    rn_jpg_job_cancel();
    int slot = page % RN_FIT_SLOTS;
    if (!rn_ensure_fit_slot(slot)) return false;

    rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[page].name);
    if (!prepared_only && is_bg_pref && rn_has_ext(s_pages[page].name, ".png") &&
        rn_fs_size(s_path_tmp) > 512u * 1024u) {
        return false;
    }

    const rn_page_stamp_t *known = (s_chap_stamps[page].size && !s_landscape) ? &s_chap_stamps[page] : NULL;
    rn_page_stamp_t verified = {0};
    s_slot_ok[slot] = 0;

    bool ok;
    if (prepared_only) {
        ok = !s_landscape && rn_read_prepared_page_ex(s_path_tmp, s_fit_pool[slot],
                                                      RN_SCREEN_W, RN_SCREEN_H, known, &verified,
                                                      is_bg_pref ? rn_preempt_poll : NULL);
    } else {
        /* Pure black 0x0000 letterbox for raw comic decoding (day & night!) */
        ok = rn_comic_read_page(s_path_tmp, s_fit_pool[slot], RN_SCREEN_W, RN_SCREEN_H,
                                s_landscape != 0, 0x0000u, known, &verified) != RN_PAGE_ERROR;
    }
    if (!ok) return false;

    /* Convert ONLY true exterior white letterbox of desktop RNC1 .fit to pure black 0x0000;
     * raw decode already fills exact 0x0000 letterbox and never needs post-matting. */
    if (!s_landscape && verified.size && verified.src_w && verified.src_h)
        rn_comic_matte_fit_bars(s_fit_pool[slot], verified.src_w, verified.src_h);

    s_slot_work[slot]   = s_open_work;
    s_slot_chap[slot]   = s_open_chap;
    s_slot_page[slot]   = page;
    s_slot_land[slot]   = s_landscape;
    s_slot_stamp[slot]  = verified;
    s_slot_src_w[slot]  = verified.src_w;
    s_slot_src_h[slot]  = verified.src_h;
    s_slot_cached[slot] = verified.size ? 1 : 0;
    s_slot_ok[slot]     = 1;
    if (verified.size && !s_landscape) s_chap_stamps[page] = verified;
    return true;
}

static void rn_commit_comic_slot(int page, int slot)
{
    s_cur_page  = page;
    s_fit_ok    = (slot >= 0) ? 1 : 0;
    s_fit_stamp = (slot >= 0) ? s_slot_stamp[slot] : (rn_page_stamp_t){0};
    rn_sync_fit_ptrs();
    s_idle_frames = 0;

    if (s_fit_ok && s_restore_zoom) {
        rn_chapter_t *c = &s_chapters[s_open_chap];
        int x = c->x, y = c->y;
        rn_toggle_comic_zoom(RN_SCREEN_W / 2, RN_SCREEN_H / 2);
        if (s_pending_zoom_load) rn_step_zoom_comic(false);
        int zw = s_zoom_w > RN_SCREEN_W ? s_zoom_w : RN_ZOOM_W;
        int zh = s_zoom_h > RN_SCREEN_H ? s_zoom_h : RN_ZOOM_H;
        s_pan_x = rn_clamp(x, 0, zw - RN_SCREEN_W);
        s_pan_y = rn_clamp(y, 0, zh - RN_SCREEN_H);
    }
    s_restore_zoom = 0;
    if (s_fit_ok) rn_persist_reading();
    s_dirty = 1;
}

/* Foreground comic loader:
 *  1. RAM 3-slot cache HIT (0 ms)
 *  2. Promote matching cooperative background JPEG job
 *  3. .rn1/ RNC1 prepared cache (~15-25 ms)
 *  4. Transparent on-device .rnf auto-cache (~15-20 ms, zero PC needed!)
 *  5. Cooperative per-MCU-row touch-preemptible raw JPEG decode (<2 ms yield!)
 *  6. PNG / fallback decode */
static bool rn_step_foreground_comic(int page_idx)
{
    rn_free_zoom();
    if (s_page_count <= 0) { s_fit_ok = 0; s_dirty = 1; return true; }
    int target = rn_clamp(page_idx, 0, s_page_count - 1);

    int slot = rn_comic_slot_for(target);
    if (slot >= 0) {
        s_diag_cache_hits++;
        rn_commit_comic_slot(target, slot);
        return true;
    }

    slot = target % RN_FIT_SLOTS;
    /* Promote matching cooperative JPEG job (foreground resumed OR background hit!) */
    if (s_jpg_job && s_jpg_job->active && !s_jpg_job->is_zoom && s_warm_page < 0 &&
        s_jpg_job->page == target && s_jpg_job->slot == slot) {
        s_jpg_job->is_bg = 0;
        int rc = rn_jpg_job_step(s_jpg_job, 1024, rn_preempt_poll);
        if (rc == 0) return false; /* Touch preempted! Resume when finger idle. */
        if (rc == 1) {
            rn_finish_raw_slot(target, slot, false);
            rn_commit_comic_slot(target, slot);
            return true;
        }
        /* Error: fall through to synchronous fallback */
    }

    rn_opt_buf_free();
    rn_jpg_job_cancel();
    s_diag_cache_misses++;

    /* Try fast .rn1/ RNC1 prepared cache first (never needs multi-row JPEG stepping) */
    if (!s_landscape && rn_decode_comic_slot(target, true, false)) {
        rn_commit_comic_slot(target, slot);
        return true;
    }

    /* Try transparent on-device .rnf auto-cache (collision-free 51 KB fit!) */
    if (rn_ensure_fit_slot(slot)) {
        rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[target].name);
        if (rn_auto_cache_read(s_path_tmp, target, s_landscape != 0, s_fit_pool[slot])) {
            s_diag_auto_cache_hits++;
            s_chap_rnf_known[target] = 1;
            rn_finish_raw_slot(target, slot, true);
            rn_commit_comic_slot(target, slot);
            return true;
        }
        s_chap_rnf_known[target] = 0;
    }

    /* Raw JPEG: run via per-MCU-row touch-preemptible cooperative job! */
    if ((rn_has_ext(s_pages[target].name, ".jpg") || rn_has_ext(s_pages[target].name, ".jpeg")) &&
        rn_ensure_fit_slot(slot) && rn_ensure_jpg_job()) {
        s_slot_ok[slot] = 0;
        if (s_fit_buf == s_fit_pool[slot]) s_fit_ok = 0;
        rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[target].name);
        if (rn_jpg_job_start(s_jpg_job, s_path_tmp, s_fit_pool[slot], RN_SCREEN_W, RN_SCREEN_H,
                             s_landscape != 0, 0x0000u, target, slot, false, false)) {
            int rc = rn_jpg_job_step(s_jpg_job, 1024, rn_preempt_poll);
            if (rc == 0) return false; /* Touch preempted cleanly! */
            if (rc == 1) {
                rn_finish_raw_slot(target, slot, false);
                rn_commit_comic_slot(target, slot);
                return true;
            }
        }
    }

    /* Fallback (PNG or non-standard image) */
    if (rn_decode_comic_slot(target, false, false)) {
        rn_commit_comic_slot(target, slot);
    } else {
        rn_commit_comic_slot(target, -1);
    }
    return true;
}

/* Instant O(1) swap on 3-slot cache HIT; deferred load on MISS so touch stays fluid! */
static void rn_load_comic_page(int page_idx)
{
    if (s_page_count <= 0) { s_fit_ok = 0; s_dirty = 1; return; }
    int target = rn_clamp(page_idx, 0, s_page_count - 1);
    rn_opt_buf_free();

    int slot = rn_comic_slot_for(target);
    if (slot >= 0) {
        rn_free_zoom();
        /* Cancel any unrelated background job so slot isn't overwritten */
        if (s_jpg_job && s_jpg_job->active &&
            (s_jpg_job->is_zoom || (s_jpg_job->page != target + 1 && s_jpg_job->page != target - 1))) {
            rn_jpg_job_cancel();
        }
        s_cur_page = target;
        s_fit_ok = 1;
        s_fit_stamp = s_slot_stamp[slot];
        rn_sync_fit_ptrs();
        s_idle_frames = 0;
        s_pending_comic_load = 0;
        s_diag_cache_hits++;
        rn_persist_reading();
        s_dirty = 1;
        return;
    }

    /* Abort any stale decode for a different page immediately (0.01 ms!) */
    rn_free_zoom();
    if (s_jpg_job && s_jpg_job->active && (s_jpg_job->is_zoom || s_jpg_job->page != target)) {
        rn_jpg_job_cancel();
    }
    s_pending_comic_page = target;
    s_pending_comic_load = 1;
    s_dirty = 1;
}

/* Cooperative background prefetch:
 *  - Accelerated RNC1 or on-device .rnf pages finish in 1 bounded read (~15-25 ms)
 *  - Raw JPEGs step RN_BG_MCU_SLICE rows per quiet frame (~12-15 ms) and yield
 *    per MCU row (<2 ms) if a finger touches the screen -> ZERO dropped taps! */
static bool rn_comic_prefetch_step(bool prepared_only)
{
    if (s_open_chap < 0 || s_open_chap >= s_chap_count) return false;

    /* Continue an active cooperative background JPEG job (neighbor slot only!) */
    if (s_jpg_job && s_jpg_job->active && s_jpg_job->is_bg && !s_jpg_job->is_zoom && s_warm_page < 0) {
        int pg = s_jpg_job->page;
        int sl = s_jpg_job->slot;
        int rc = rn_jpg_job_step(s_jpg_job, RN_BG_MCU_SLICE, rn_preempt_poll);
        if (rc == 1) {
            rn_finish_raw_slot(pg, sl, false);
            rn_sync_fit_ptrs();
            return true;
        }
        return (rc == 0); /* Made bounded progress; resume on next quiet frame */
    }

    int cand[2] = { s_cur_page + 1, s_cur_page - 1 };
    for (int i = 0; i < 2; i++) {
        int pg = cand[i];
        if (pg < 0 || pg >= s_page_count) continue;
        if (rn_comic_slot_for(pg) >= 0) continue;

        if (prepared_only) {
            if (rn_decode_comic_slot(pg, true, true)) {
                rn_sync_fit_ptrs();
                return true;
            }
            continue;
        }

        int sl = pg % RN_FIT_SLOTS;
        if (!rn_ensure_fit_slot(sl)) return false;
        rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[pg].name);

        /* Fast .rnf on-device cache hit (~15 ms!) */
        if (rn_auto_cache_read(s_path_tmp, pg, s_landscape != 0, s_fit_pool[sl])) {
            s_diag_auto_cache_hits++;
            s_chap_rnf_known[pg] = 1;
            rn_finish_raw_slot(pg, sl, true);
            rn_sync_fit_ptrs();
            return true;
        }

        if ((rn_has_ext(s_pages[pg].name, ".jpg") || rn_has_ext(s_pages[pg].name, ".jpeg"))) {
            rn_opt_buf_free();
            if (!rn_ensure_jpg_job()) return false;
            s_slot_ok[sl] = 0;
            if (rn_jpg_job_start(s_jpg_job, s_path_tmp, s_fit_pool[sl], RN_SCREEN_W, RN_SCREEN_H,
                                 s_landscape != 0, 0x0000u, pg, sl, true, false)) {
                int rc = rn_jpg_job_step(s_jpg_job, RN_BG_MCU_SLICE, rn_preempt_poll);
                if (rc == 1) {
                    rn_finish_raw_slot(pg, sl, false);
                    rn_sync_fit_ptrs();
                }
                return true;
            }
            return false;
        }

        if (rn_decode_comic_slot(pg, false, true)) {
            rn_sync_fit_ptrs();
            return true;
        }
    }
    return false;
}

/* True when page pg should also hold a collision-free 64-slot 3x zoom .rnz cache. */
static inline bool rn_page_wants_rnz(int pg)
{
    if (s_landscape || s_fit_stamp.size || pg < 0 || pg >= s_page_count) return false;
    if (s_page_count <= (int)RN_ZOOM_CACHE_SLOTS) return true;
    int base = s_cur_page >= 0 ? s_cur_page : 0;
    return pg >= base && pg < base + (int)RN_ZOOM_CACHE_SLOTS;
}

/* Refresh cached page count (.rnf fit + .rnz 3x zoom) for the active raw chapter. */
static void rn_refresh_chap_rnf_count(void)
{
    s_chap_cached_cnt = 0;
    if (s_open_chap < 0 || s_open_chap >= s_chap_count || s_page_count <= 0) return;
    if (s_fit_stamp.size) { s_chap_cached_cnt = s_page_count; return; }
    for (int i = 0; i < s_page_count; i++) {
        bool need_z = rn_page_wants_rnz(i);
        if (!s_chap_rnf_known[i] || (need_z && !s_chap_rnz_known[i])) {
            rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[i].name);
            if (!s_chap_rnf_known[i] && rn_auto_cache_has(s_path_tmp, i, s_landscape != 0))
                s_chap_rnf_known[i] = 1;
            if (need_z && !s_chap_rnz_known[i] && rn_auto_cache_zoom_has(s_path_tmp, i, s_landscape != 0))
                s_chap_rnz_known[i] = 1;
        }
        if (s_chap_rnf_known[i] && (!need_z || s_chap_rnz_known[i])) s_chap_cached_cnt++;
    }
}

/* Persist .rnz zoom + derive 240x432 .rnf fit from a freshly decoded 720x1080 buffer
 * via 3x3 box average (~6 ms, ZERO second JPEG decode!) whenever off_x == 0.
 * Derives .rnf FIRST while s_opt_zoom_buf is RGB565, then packs .rnz IN-PLACE (0 extra RAM!). */
static void rn_chapter_opt_save_zoom_and_fit(int pg, const char *path, bool can_3x3)
{
    if (!s_chap_rnf_known[pg]) {
        int rsl = rn_comic_slot_for(pg);
        if (rsl >= 0) {
            if (rn_auto_cache_write(path, pg, s_landscape != 0, s_fit_pool[rsl])) {
                s_slot_cached[rsl] = 1;
                s_chap_rnf_known[pg] = 1;
            }
        } else if (can_3x3 && rn_ensure_opt_buf()) {
            rn_fit_from_zoom_3x3(s_opt_zoom_buf, s_opt_buf);
            if (rn_auto_cache_write(path, pg, s_landscape != 0, s_opt_buf))
                s_chap_rnf_known[pg] = 1;
        } else if (rn_ensure_opt_buf() &&
                   rn_decode_image_rgb565(path, s_opt_buf, RN_SCREEN_W, RN_SCREEN_H,
                                          false, s_landscape != 0, 0x0000u, NULL, NULL)) {
            if (rn_auto_cache_write(path, pg, s_landscape != 0, s_opt_buf))
                s_chap_rnf_known[pg] = 1;
        }
    }
    if (rn_auto_cache_zoom_write_inplace(path, pg, s_landscape != 0, s_opt_zoom_buf))
        s_chap_rnz_known[pg] = 1;
}

/* Explicit user-triggered "Speed up chapter": single-pass transcode of every missing raw page
 * into BOTH 51 KB .rnf (Fit) AND 388 KB .rnz (3x Zoom) with live progress + cancel! */
static void rn_start_chapter_opt(void)
{
    if (s_view != RN_VIEW_READ_COMIC || s_fit_stamp.size || s_landscape || s_page_count <= 0) return;
    rn_free_zoom();
    rn_opt_buf_free();
    rn_jpg_job_cancel();
    rn_hud_close(&s_hud);
    rn_refresh_chap_rnf_count();
    if (s_chap_cached_cnt >= s_page_count) {
        rn_toast_show("Chapter already sped up");
        return;
    }
    s_chap_opt_active = 1;
    s_chap_opt_page = 0;
    s_chap_opt_done = s_chap_cached_cnt;
    s_dirty = 1;
}

/* Step explicit chapter optimization by up to 1 page per frame (preemptible on touch!). */
static void rn_step_chapter_opt(void)
{
    if (!s_chap_opt_active || s_open_chap < 0 || s_open_chap >= s_chap_count) {
        rn_opt_buf_free();
        return;
    }
    /* Resume an in-progress preempted JPEG page inside chapter opt */
    if (s_jpg_job && s_jpg_job->active && (s_opt_zoom_buf || s_opt_buf)) {
        int pg = s_jpg_job->page;
        bool was_zoom = (s_jpg_job->is_zoom != 0);
        int rc = rn_jpg_job_step(s_jpg_job, 1024, rn_preempt_poll);
        if (rc == 0) return; /* Touch preempted (e.g. Cancel button)! */
        if (rc == 1) {
            rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[pg].name);
            if (was_zoom && s_opt_zoom_buf) {
                rn_chapter_opt_save_zoom_and_fit(pg, s_path_tmp, s_jpg_job->sc.off_x == 0);
            } else if (s_opt_buf) {
                if (rn_auto_cache_write(s_path_tmp, pg, s_landscape != 0, s_opt_buf))
                    s_chap_rnf_known[pg] = 1;
            }
            s_chap_opt_done++;
        }
        s_chap_opt_page = pg + 1;
        s_dirty = 1;
        if (s_chap_opt_page >= s_page_count) {
            rn_opt_buf_free();
            rn_refresh_chap_rnf_count();
            rn_toast_show("Chapter sped up");
        }
        return;
    }

    while (s_chap_opt_page < s_page_count) {
        int pg = s_chap_opt_page;
        bool want_z = rn_page_wants_rnz(pg);
        if (s_chap_rnf_known[pg] && (!want_z || s_chap_rnz_known[pg])) { s_chap_opt_page++; continue; }
        rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[pg].name);
        if (!s_chap_rnf_known[pg] && rn_auto_cache_has(s_path_tmp, pg, s_landscape != 0))
            s_chap_rnf_known[pg] = 1;
        if (want_z && !s_chap_rnz_known[pg] && rn_auto_cache_zoom_has(s_path_tmp, pg, s_landscape != 0))
            s_chap_rnz_known[pg] = 1;
        if (s_chap_rnf_known[pg] && (!want_z || s_chap_rnz_known[pg])) {
            s_chap_opt_done++;
            s_chap_opt_page++;
            continue;
        }

        /* Single-pass high-res decode -> writes .rnz AND derives 240x432 .rnf (0 extra decode!) */
        if (want_z && !s_chap_rnz_known[pg]) {
            /* High-res >=1500 px B&W PNG/JPEG (e.g. 1584x2248 booklet): 4x 960x1440 packed-gray HD!
             * Uses LESS RAM (1.32 MB decode / 691 KB cache) while doubling kanji pixel area! */
            int pw = 0, ph = 0;
            bool is_img4 = (rn_has_ext(s_pages[pg].name, ".png") ||
                            rn_has_ext(s_pages[pg].name, ".jpg") ||
                            rn_has_ext(s_pages[pg].name, ".jpeg"));
            if (!s_landscape && is_img4 &&
                rn_probe_image_dims(s_path_tmp, &pw, &ph) && pw >= 1500 && ph >= 1500 &&
                rn_ensure_opt_gray_buf()) {
                bool was_color = false;
                int off_x = 0;
                if (rn_decode_image_gray8_or_abort_color(s_path_tmp, s_opt_gray_buf,
                                                         RN_ZOOM4_W, RN_ZOOM4_H, false,
                                                         &was_color, &off_x)) {
                    if (!s_chap_rnf_known[pg]) {
                        int rsl = rn_comic_slot_for(pg);
                        if (rsl >= 0) {
                            if (rn_auto_cache_write(s_path_tmp, pg, false, s_fit_pool[rsl])) {
                                s_slot_cached[rsl] = 1;
                                s_chap_rnf_known[pg] = 1;
                            }
                        } else if (off_x == 0 && rn_ensure_opt_buf()) {
                            rn_fit_from_gray8_4x4(s_opt_gray_buf, s_opt_buf);
                            if (rn_auto_cache_write(s_path_tmp, pg, false, s_opt_buf))
                                s_chap_rnf_known[pg] = 1;
                        }
                    }
                    if (rn_auto_cache_zoom4_write_inplace(s_path_tmp, pg, false, s_opt_gray_buf))
                        s_chap_rnz_known[pg] = 1;
                    s_chap_opt_done++;
                    s_chap_opt_page = pg + 1;
                    s_dirty = 1;
                    break;
                }
                /* Color cover (aborted on row ~3 in <5 ms): fall through to 720x1080 RGB565! */
                if (s_opt_gray_buf) { rn_free(s_opt_gray_buf); s_opt_gray_buf = 0; }
            }

            if (rn_ensure_opt_zoom_buf()) {
                if ((rn_has_ext(s_pages[pg].name, ".jpg") || rn_has_ext(s_pages[pg].name, ".jpeg")) &&
                    rn_ensure_jpg_job() &&
                    rn_jpg_job_start(s_jpg_job, s_path_tmp, s_opt_zoom_buf, RN_ZOOM_W, RN_ZOOM_H,
                                     s_landscape != 0, 0x0000u, pg, 0, false, true)) {
                    int rc = rn_jpg_job_step(s_jpg_job, 1024, rn_preempt_poll);
                    if (rc == 0) return; /* Preempted cleanly! */
                    if (rc == 1) {
                        rn_chapter_opt_save_zoom_and_fit(pg, s_path_tmp, s_jpg_job->sc.off_x == 0);
                        s_chap_opt_done++;
                    }
                    s_chap_opt_page = pg + 1;
                    s_dirty = 1;
                    break;
                }
                int ow = 0, oh = 0;
                if (rn_decode_image_rgb565(s_path_tmp, s_opt_zoom_buf, RN_ZOOM_W, RN_ZOOM_H,
                                           false, s_landscape != 0, 0x0000u, &ow, &oh)) {
                    bool can_3x3 = (ow > 0 && oh > 0 && (int64_t)ow * RN_ZOOM_H >= (int64_t)oh * RN_ZOOM_W);
                    rn_chapter_opt_save_zoom_and_fit(pg, s_path_tmp, can_3x3);
                    s_chap_opt_done++;
                }
                s_chap_opt_page = pg + 1;
                s_dirty = 1;
                break;
            }
        }

        /* Fit-only path (pages outside 64-slot zoom window, or low-heap fallback) */
        int rsl = rn_comic_slot_for(pg);
        if (rsl >= 0) {
            rn_auto_cache_write(s_path_tmp, pg, s_landscape != 0, s_fit_pool[rsl]);
            s_slot_cached[rsl] = 1;
            s_chap_rnf_known[pg] = 1;
            s_chap_opt_done++;
            s_chap_opt_page++;
            s_dirty = 1;
            break;
        }
        if (!rn_ensure_opt_buf()) {
            rn_opt_buf_free();
            rn_toast_show("Low memory: paused");
            s_dirty = 1;
            return;
        }
        if ((rn_has_ext(s_pages[pg].name, ".jpg") || rn_has_ext(s_pages[pg].name, ".jpeg")) &&
            rn_ensure_jpg_job() &&
            rn_jpg_job_start(s_jpg_job, s_path_tmp, s_opt_buf, RN_SCREEN_W, RN_SCREEN_H,
                             s_landscape != 0, 0x0000u, pg, 0, false, false)) {
            int rc = rn_jpg_job_step(s_jpg_job, 1024, rn_preempt_poll);
            if (rc == 0) return; /* Preempted cleanly! */
            if (rc == 1) {
                rn_auto_cache_write(s_path_tmp, pg, s_landscape != 0, s_opt_buf);
                s_chap_rnf_known[pg] = 1;
                s_chap_opt_done++;
            }
            s_chap_opt_page = pg + 1;
            s_dirty = 1;
            break;
        }
        if (rn_decode_image_rgb565(s_path_tmp, s_opt_buf, RN_SCREEN_W, RN_SCREEN_H,
                                   false, s_landscape != 0, 0x0000u, NULL, NULL)) {
            rn_auto_cache_write(s_path_tmp, pg, s_landscape != 0, s_opt_buf);
            s_chap_rnf_known[pg] = 1;
            s_chap_opt_done++;
        }
        s_chap_opt_page = pg + 1;
        s_dirty = 1;
        break;
    }

    if (s_chap_opt_page >= s_page_count) {
        rn_opt_buf_free();
        rn_refresh_chap_rnf_count();
        rn_toast_show("Chapter sped up");
        s_dirty = 1;
    }
}

/* Silent look-ahead .rnf warming (P+2 .. P+5) while user quietly reads page P!
 * Uses RN_BG_MCU_SLICE (10 rows = ~5.5M insns) with <2 ms per-row touch yield. */
static bool rn_step_lookahead_warm(void)
{
    if (s_open_chap < 0 || s_open_chap >= s_chap_count || s_fit_stamp.size || s_landscape)
        return false;

    if (s_warm_page >= 0 && s_jpg_job && s_jpg_job->active && s_opt_buf) {
        int pg = s_warm_page;
        int rc = rn_jpg_job_step(s_jpg_job, RN_BG_MCU_SLICE, rn_preempt_poll);
        if (rc == 1) {
            rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[pg].name);
            rn_auto_cache_write(s_path_tmp, pg, false, s_opt_buf);
            s_chap_rnf_known[pg] = 1;
            rn_opt_buf_free();
            return true;
        }
        if (rc < 0) rn_opt_buf_free();
        return (rc == 0);
    }

    for (int off = 2; off <= 5; off++) {
        int pg = s_cur_page + off;
        if (pg >= s_page_count) break;
        if (s_chap_rnf_known[pg]) continue;
        if (!rn_has_ext(s_pages[pg].name, ".jpg") && !rn_has_ext(s_pages[pg].name, ".jpeg")) continue;
        rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[pg].name);
        if (rn_auto_cache_has(s_path_tmp, pg, false)) {
            s_chap_rnf_known[pg] = 1;
            continue;
        }
        if (!rn_ensure_opt_buf() || !rn_ensure_jpg_job()) return false;
        if (rn_jpg_job_start(s_jpg_job, s_path_tmp, s_opt_buf, RN_SCREEN_W, RN_SCREEN_H,
                             false, 0x0000u, pg, 0, true, false)) {
            s_warm_page = pg;
            int rc = rn_jpg_job_step(s_jpg_job, RN_BG_MCU_SLICE, rn_preempt_poll);
            if (rc == 1) {
                rn_auto_cache_write(s_path_tmp, pg, false, s_opt_buf);
                s_chap_rnf_known[pg] = 1;
                rn_opt_buf_free();
            } else if (rc < 0) {
                rn_opt_buf_free();
            }
            return true;
        }
        return false;
    }
    return false;
}

/* Cooperative touch-preemptible 3x HD zoom loader:
 *  - Pre-warmed RAM hit: 0 ms!
 *  - Accelerated .rn1/ zoom OR on-device .rnz cache: ~3.5M insns (~40 ms)!
 *  - Raw JPEG: promotes any active bg zoom pre-warm or decodes cooperatively
 *    into s_zoom_buf with <2 ms per-row touch preemption! */
static bool rn_step_zoom_comic(bool allow_preempt)
{
    if (!s_zoomed || !s_fit_ok || s_page_count <= 0) {
        s_pending_zoom_load = 0;
        return true;
    }
    if (s_zoom_buf && s_zoom_ready) {
        s_pending_zoom_load = 0;
        return true;
    }

    rn_jpg_yield_fn_t yfn = allow_preempt ? rn_preempt_poll : NULL;

    /* Promote/resume an active cooperative zoom JPEG decode (foreground OR bg pre-warm!) */
    if (s_jpg_job && s_jpg_job->active && s_jpg_job->is_zoom && s_jpg_job->page == s_cur_page && s_zoom_buf) {
        s_jpg_job->is_bg = 0;
        int rc = rn_jpg_job_step(s_jpg_job, 1024, yfn);
        if (rc == 0) return false; /* Preempted cleanly! */
        if (rc == 1) {
            s_zoom_ready = 1;
            s_zoom_cached = 0;
            rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
            s_pending_zoom_load = 0;
            s_dirty = 1;
            return true;
        }
        rn_free_zoom();
        rn_toast_show("Zoom failed");
        s_dirty = 1;
        return true;
    }

    rn_opt_buf_free();
    rn_free_ui_pool();
    rn_jpg_job_cancel();
    rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[s_cur_page].name);

    /* Unified 4-tier comic zoom resolution ladder (portrait & landscape):
     *  Tier 1: Desktop .rn1/<name>.zoom4 (960x1440 G4 -> direct 691 KB packed g4, 0 unpack)
     *  Tier 2: Desktop .rn1/<name>.zoom  (720x1080 G4 -> direct 388 KB packed g4, 0 unpack;
     *                                     or RGB565 color -> 1.48 MB RGB565)
     *  Tier 3: On-device .rnz cache      (4x 691 KB / 3x G4 388 KB / 3x Color 1.48 MB —
     *                                     active EVEN when .rn1/.fit exists!)
     *  Tier 4: Raw decode fallback       (>=1500 px B&W -> 4x 960x1440 g4; else 720x1080 RGB565) */
    if (!s_landscape) {
        /* Tier 1: .rn1/<name>.zoom4 (960x1440 packed 4-bit gray, 691,232 B) */
        if (rn_prepared_path(s_zpath_tmp, s_path_tmp, ".zoom4") &&
            rn_fs_size(s_zpath_tmp) == 32u + (uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H / 2u)) {
            if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
            s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H / 2u));
            if (!s_zoom_buf) {
                rn_reclaim_comic_ram(true);
                s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H / 2u));
            }
            rn_page_stamp_t zstamp = {0};
            if (s_zoom_buf && rn_read_prepared_zoom_g4(s_path_tmp, 2u, (uint8_t *)s_zoom_buf,
                                                       &s_fit_stamp, &zstamp)) {
                if (zstamp.size && !s_chap_stamps[s_cur_page].size) s_chap_stamps[s_cur_page] = zstamp;
                s_zoom_w = RN_ZOOM4_W;
                s_zoom_h = RN_ZOOM4_H;
                s_zoom_is_g4 = 1;
                s_zoom_ready = 1;
                s_zoom_cached = 1;
                rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
                s_pending_zoom_load = 0;
                s_dirty = 1;
                return true;
            }
            if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
        }

        /* Tier 2: .rn1/<name>.zoom (720x1080 G4 388,832 B zero-unpack OR RGB565 1,555,232 B) */
        if (rn_prepared_path(s_zpath_tmp, s_path_tmp, ".zoom")) {
            uint32_t zsz = rn_fs_size(s_zpath_tmp);
            if (zsz == 32u + (uint32_t)(RN_ZOOM_W * RN_ZOOM_H / 2u)) {
                if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
                s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H / 2u));
                if (!s_zoom_buf) {
                    rn_reclaim_comic_ram(true);
                    s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H / 2u));
                }
                rn_page_stamp_t zstamp = {0};
                if (s_zoom_buf && rn_read_prepared_zoom_g4(s_path_tmp, 1u, (uint8_t *)s_zoom_buf,
                                                           &s_fit_stamp, &zstamp)) {
                    if (zstamp.size && !s_chap_stamps[s_cur_page].size) s_chap_stamps[s_cur_page] = zstamp;
                    s_zoom_w = RN_ZOOM_W;
                    s_zoom_h = RN_ZOOM_H;
                    s_zoom_is_g4 = 1;
                    s_zoom_ready = 1;
                    s_zoom_cached = 1;
                    rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
                    s_pending_zoom_load = 0;
                    s_dirty = 1;
                    return true;
                }
                if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
            } else if (zsz == 32u + (uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u)) {
                if (!s_zoom_buf || s_zoom_is_g4) {
                    if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
                    s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
                    if (!s_zoom_buf) {
                        rn_reclaim_comic_ram(true);
                        s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
                    }
                }
                rn_page_stamp_t zstamp = {0};
                if (s_zoom_buf && rn_read_prepared_page(s_path_tmp, s_zoom_buf, RN_ZOOM_W, RN_ZOOM_H,
                                                        &s_fit_stamp, &zstamp)) {
                    if (zstamp.size && !s_chap_stamps[s_cur_page].size) s_chap_stamps[s_cur_page] = zstamp;
                    s_zoom_w = RN_ZOOM_W;
                    s_zoom_h = RN_ZOOM_H;
                    s_zoom_is_g4 = 0;
                    s_zoom_ready = 1;
                    s_zoom_cached = 1;
                    rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
                    s_pending_zoom_load = 0;
                    s_dirty = 1;
                    return true;
                }
                if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
            }
        }
    }

    /* Tier 3: On-device .rnz zoom cache (active even on fit-only .rn1/ chapters or stale .zoom!)
     *  - kind=2 (4x 960x1440 B&W): direct 691 KB packed g4 (ZERO unpack!)
     *  - kind=1 fmt=1 (3x 720x1080 B&W): direct 388 KB packed g4 (saves 1.14 MB RAM + 3x faster pan!)
     *  - kind=1 fmt=2 (3x 720x1080 Color): 1.48 MB RGB565 (with OOM neighbor-reclaim retry) */
    {
        uint8_t zfmt = 0;
        uint8_t zkind = rn_auto_cache_zoom_probe_ex(s_path_tmp, s_cur_page, s_landscape != 0, &zfmt);
        if (zkind == RN_CACHE_KIND_ZOOM4) {
            if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
            s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H / 2u));
            if (!s_zoom_buf) {
                rn_reclaim_comic_ram(true);
                s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H / 2u));
            }
            if (s_zoom_buf && rn_auto_cache_zoom4_read(s_path_tmp, s_cur_page, s_landscape != 0, (uint8_t *)s_zoom_buf)) {
                s_diag_zoom_cache_hits++;
                rn_cache_slot_dims_from_path(s_cur_page, s_path_tmp);
                s_zoom_w = RN_ZOOM4_W;
                s_zoom_h = RN_ZOOM4_H;
                s_zoom_is_g4 = 1;
                s_zoom_ready = 1;
                s_zoom_cached = 1;
                s_chap_rnz_known[s_cur_page] = 1;
                rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
                s_pending_zoom_load = 0;
                s_dirty = 1;
                return true;
            }
            if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
            s_chap_rnz_known[s_cur_page] = 0;
        } else if (zkind == RN_CACHE_KIND_ZOOM && zfmt == 1u) {
            if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
            s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H / 2u));
            if (!s_zoom_buf) {
                rn_reclaim_comic_ram(true);
                s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H / 2u));
            }
            if (s_zoom_buf && rn_auto_cache_zoom3_read_g4(s_path_tmp, s_cur_page, s_landscape != 0, (uint8_t *)s_zoom_buf)) {
                s_diag_zoom_cache_hits++;
                rn_cache_slot_dims_from_path(s_cur_page, s_path_tmp);
                s_zoom_w = RN_ZOOM_W;
                s_zoom_h = RN_ZOOM_H;
                s_zoom_is_g4 = 1;
                s_zoom_ready = 1;
                s_zoom_cached = 1;
                s_chap_rnz_known[s_cur_page] = 1;
                rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
                s_pending_zoom_load = 0;
                s_dirty = 1;
                return true;
            }
            if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
            s_chap_rnz_known[s_cur_page] = 0;
        } else if (zkind == RN_CACHE_KIND_ZOOM) {
            if (!s_zoom_buf || s_zoom_is_g4) {
                if (s_zoom_buf) rn_free(s_zoom_buf);
                s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
                if (!s_zoom_buf) {
                    rn_reclaim_comic_ram(true);
                    s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
                }
            }
            if (s_zoom_buf && rn_auto_cache_zoom_read(s_path_tmp, s_cur_page, s_landscape != 0, s_zoom_buf)) {
                s_diag_zoom_cache_hits++;
                rn_cache_slot_dims_from_path(s_cur_page, s_path_tmp);
                s_zoom_w = RN_ZOOM_W;
                s_zoom_h = RN_ZOOM_H;
                s_zoom_is_g4 = 0;
                s_zoom_ready = 1;
                s_zoom_cached = 1;
                s_chap_rnz_known[s_cur_page] = 1;
                rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
                s_pending_zoom_load = 0;
                s_dirty = 1;
                return true;
            }
            s_chap_rnz_known[s_cur_page] = 0;
        }
    }

    /* Tier 4A: High-res >=1500 px raw B&W PNG/JPEG cold zoom: 4x 960x1440 packed-gray HD!
     * Packs in-place into g8 directly (ZERO 2.01 MB double-allocation spike!). */
    if (!s_landscape &&
        (rn_has_ext(s_pages[s_cur_page].name, ".png") ||
         rn_has_ext(s_pages[s_cur_page].name, ".jpg") ||
         rn_has_ext(s_pages[s_cur_page].name, ".jpeg"))) {
        int pw = 0, ph = 0;
        if (rn_probe_image_dims(s_path_tmp, &pw, &ph) && pw >= 1500 && ph >= 1500) {
            if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
            uint8_t *g8 = (uint8_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H));
            if (!g8) {
                rn_reclaim_comic_ram(true);
                g8 = (uint8_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H));
            }
            if (g8) {
                bool was_color = false;
                if (rn_decode_image_gray8_or_abort_color(s_path_tmp, g8, RN_ZOOM4_W, RN_ZOOM4_H,
                                                         false, &was_color, NULL)) {
                    rn_cache_pack_gray8_inplace(g8, RN_ZOOM4_W * RN_ZOOM4_H);
                    s_zoom_buf = (uint16_t *)g8;
                    s_zoom_w = RN_ZOOM4_W;
                    s_zoom_h = RN_ZOOM4_H;
                    s_zoom_is_g4 = 1;
                    s_zoom_ready = 1;
                    s_zoom_cached = 0;
                    rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
                    s_pending_zoom_load = 0;
                    s_dirty = 1;
                    return true;
                }
                rn_free(g8);
            }
        }
    }

    /* Tier 4B: Raw 720x1080 RGB565 decode (cooperative JPEG job or streaming PNG) */
    if (!s_zoom_buf || s_zoom_is_g4) {
        if (s_zoom_buf) { rn_free(s_zoom_buf); s_zoom_buf = 0; }
        s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
        if (!s_zoom_buf) {
            rn_reclaim_comic_ram(true);
            s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
        }
        s_zoom_ready = 0;
        s_zoom_cached = 0;
        s_zoom_is_g4 = 0;
        s_zoom_w = RN_ZOOM_W;
        s_zoom_h = RN_ZOOM_H;
        if (!s_zoom_buf) {
            s_zoomed = 0;
            s_pending_zoom_load = 0;
            rn_toast_show("Low memory: no zoom");
            s_dirty = 1;
            return true;
        }
    }

    if ((rn_has_ext(s_pages[s_cur_page].name, ".jpg") || rn_has_ext(s_pages[s_cur_page].name, ".jpeg")) &&
        rn_ensure_jpg_job()) {
        if (rn_jpg_job_start(s_jpg_job, s_path_tmp, s_zoom_buf, RN_ZOOM_W, RN_ZOOM_H,
                             s_landscape != 0, 0x0000u, s_cur_page, 0, false, true)) {
            int rc = rn_jpg_job_step(s_jpg_job, 1024, yfn);
            if (rc == 0) return false; /* Preempted cleanly! */
            if (rc == 1) {
                s_zoom_w = RN_ZOOM_W;
                s_zoom_h = RN_ZOOM_H;
                s_zoom_is_g4 = 0;
                s_zoom_ready = 1;
                s_zoom_cached = 0;
                rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
                s_pending_zoom_load = 0;
                s_dirty = 1;
                return true;
            }
        }
    }

    if (!rn_decode_image_rgb565(s_path_tmp, s_zoom_buf, RN_ZOOM_W, RN_ZOOM_H,
                                false, s_landscape != 0, 0x0000u, NULL, NULL)) {
        rn_free_zoom();
        rn_toast_show("Zoom failed");
        s_dirty = 1;
        return true;
    }
    s_zoom_w = RN_ZOOM_W;
    s_zoom_h = RN_ZOOM_H;
    s_zoom_is_g4 = 0;
    s_zoom_ready = 1;
    s_zoom_cached = 0;
    rn_apply_zoom_anchor(s_zoom_tap_x, s_zoom_tap_y, s_zoom_w, s_zoom_h);
    s_pending_zoom_load = 0;
    s_dirty = 1;
    return true;
}

static void rn_toggle_comic_zoom(int tap_x, int tap_y)
{
    s_diag_zoom_toggles++;
    if (s_zoomed) {
        s_zoomed = 0;
        s_pending_zoom_load = 0;
        if (s_jpg_job && s_jpg_job->active && s_jpg_job->is_zoom) rn_jpg_job_cancel();
        if (s_zoom_buf && !s_zoom_ready) {
            rn_free(s_zoom_buf);
            s_zoom_buf = 0;
            s_zoom_cached = 0;
            s_zoom_is_g4 = 0;
        }
        s_dirty = 1;
        return;
    }
    if (!s_fit_ok || s_page_count <= 0) return;
    s_zoomed = 1;
    s_zoom_tap_x = tap_x;
    s_zoom_tap_y = tap_y;
    int zw = (s_zoom_buf && s_zoom_ready && s_zoom_w > RN_SCREEN_W) ? s_zoom_w : RN_ZOOM_W;
    int zh = (s_zoom_buf && s_zoom_ready && s_zoom_h > RN_SCREEN_H) ? s_zoom_h : RN_ZOOM_H;
    rn_apply_zoom_anchor(tap_x, tap_y, zw, zh);
    rn_hud_close(&s_hud);
    if (!s_zoom_buf || !s_zoom_ready) {
        bool bg_zoom_matching = (s_jpg_job && s_jpg_job->active && s_jpg_job->is_zoom &&
                                 s_jpg_job->page == s_cur_page && s_zoom_buf != 0);
        if (!bg_zoom_matching && s_open_chap >= 0 && s_open_chap < s_chap_count) {
            rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[s_cur_page].name);
            bool has_prep_zoom = (!s_landscape && rn_prepared_zoom_stat(s_path_tmp) != RN_PREP_ZOOM_NONE);
            bool has_rnz_zoom  = rn_auto_cache_zoom_has(s_path_tmp, s_cur_page, s_landscape != 0);
            if (has_prep_zoom || has_rnz_zoom) {
                /* Instant HD sidecar/cache read (~30-65 ms) with ZERO rough preview flash! */
                rn_step_zoom_comic(false);
            } else {
                /* Raw or fit-only .rn1/ page: paint instant 0 ms rough preview NOW,
                 * then finish HD decode cooperatively on the next frame! */
                s_pending_zoom_load = 1;
            }
        } else {
            s_pending_zoom_load = 1;
        }
    }
    s_dirty = 1;
}

static void rn_open_comic_chapter(int chap_idx, int start_page)
{
    if (chap_idx < 0 || chap_idx >= s_chap_count) return;
    rn_free_txt_img();
    rn_rnf_unload();
    rn_free_zoom();
    rn_opt_buf_free();
    rn_free_ui_pool();
    memset(s_chap_stamps, 0, sizeof(s_chap_stamps));
    memset(s_chap_rnf_known, 0, sizeof(s_chap_rnf_known));
    memset(s_chap_rnz_known, 0, sizeof(s_chap_rnz_known));
    s_chap_cached_cnt = 0;
    s_chap_jump_open = 0;
    s_chap_jump_drag = 0;
    s_open_chap = chap_idx;
    s_page_count = rn_scan_comic_pages(s_chapters[chap_idx].path, s_pages, RN_MAX_IMG_PAGES);
    s_chapters[chap_idx].page_count = (uint16_t)s_page_count;
    s_view = RN_VIEW_READ_COMIC;
    s_boundary = 0;
    rn_hud_close(&s_hud);
    s_fit_ok = 0;
    rn_prefetch_invalidate();
    rn_chapter_t *chapter = &s_chapters[chap_idx];
    rn_read_chapter(&s_works[s_open_work], chapter);
    chapter->page_count = s_page_count;
    s_restore_zoom = start_page < 0 && chapter->zoom;
    s_landscape = start_page < 0 ? chapter->land : s_landscape;
    if (start_page < 0) start_page = (int)chapter->saved_pos;
    if (start_page >= s_page_count && s_page_count > 0) start_page = s_page_count - 1;
    s_last_input_ms = rn_uptime_ms();
    rn_load_comic_page(start_page);
}

static void rn_relayout_txt(uint32_t offset)
{
    rn_free_txt_zoom();
    rn_sync_active_font();
    if (rn_txt_resume_offset(&s_txt, offset, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46))
        rn_persist_reading();
    s_dirty = 1;
}

static void rn_open_txt_path(const char *path, uint32_t resume_off)
{
    rn_jpg_job_cancel();
    rn_release_comic_pools();
    rn_free_ui_pool();
    rn_close_txt_safe();
    if (!rn_txt_open(&s_txt, path)) {
        rn_toast_show("Can't open text file");
        s_view = RN_VIEW_SHELF;
        rn_cache_invalidate();
        s_dirty = 1;
        return;
    }
    s_relaunch_toc = s_txt.toc;
    s_view = RN_VIEW_READ_TXT;
    s_boundary = 0;
    rn_hud_close(&s_hud);
    rn_relayout_txt(resume_off);
}

static void rn_ensure_bookmarks_loaded(void)
{
    if (s_open_work < 0 || s_open_work >= s_work_count) return;
    uint64_t wid = s_works[s_open_work].id_hash;
    if (s_bm_work_id == wid && s_bm_store.work == wid && s_bm_store.magic == RN_BOOKMARK_MAGIC)
        return;
    rn_bm_load(&s_bm_store, wid);
    s_bm_work_id = wid;
}

static int rn_find_cur_bookmark_for(bool comic)
{
    if (s_open_work < 0 || s_open_chap < 0 || s_open_chap >= s_chap_count) return -1;
    rn_ensure_bookmarks_loaded();
    uint64_t cid = s_chapters[s_open_chap].id;
    if (comic) {
        int pg = s_pending_comic_load ? s_pending_comic_page : s_cur_page;
        if (pg < 0) return -1;
        return rn_bm_find_comic(&s_bm_store, cid, (uint32_t)pg);
    }
    return rn_bm_find_txt(&s_bm_store, cid, s_txt.cur_off, s_txt.next_off);
}

static void rn_make_cur_bookmark(rn_bookmark_t *out, bool comic)
{
    memset(out, 0, sizeof(*out));
    out->chapter = s_chapters[s_open_chap].id;
    if (comic) {
        int pg = s_pending_comic_load ? s_pending_comic_page : s_cur_page;
        if (pg < 0) pg = 0;
        out->kind  = 1;
        out->pos   = (uint32_t)pg;
        out->pages = (uint16_t)(s_page_count > 0 ? s_page_count : 0);
        out->pct   = (uint8_t)(s_page_count > 1 ? (pg * 100) / (s_page_count - 1) : 100);
        if (s_chap_count > 1 && s_chapters[s_open_chap].name[0]) {
            rn_bm_utf8_copy(out->label, sizeof(out->label), s_chapters[s_open_chap].name);
        }
        if (!out->label[0]) {
            strcpy(out->label, "Page ");
            rn_fmt_uint(out->label + strlen(out->label), (uint32_t)(pg + 1));
        }
    } else {
        out->kind  = 0;
        out->pos   = s_txt.cur_off;
        out->pages = 0;
        out->pct   = (uint8_t)rn_txt_progress_pct(&s_txt);
        if (s_txt.page_img[0]) {
            const char *base = s_txt.page_img;
            for (const char *q = s_txt.page_img; *q; q++) if (*q == '/') base = q + 1;
            char ilbl[64];
            strcpy(ilbl, "Image · ");
            rn_copy_str(ilbl + strlen(ilbl), sizeof(ilbl) - strlen(ilbl), base);
            rn_bm_utf8_copy(out->label, sizeof(out->label), ilbl);
        }
        for (int i = 0; i < s_txt.line_count && !out->label[0]; i++) {
            rn_bm_utf8_copy(out->label, sizeof(out->label), s_txt.lines[i]);
        }
        if (!out->label[0]) {
            strcpy(out->label, "At ");
            rn_fmt_uint(out->label + strlen(out->label), (uint32_t)out->pct);
            strcat(out->label, "%");
        }
    }
}

static void rn_toggle_current_bookmark(bool comic)
{
    if (s_open_work < 0 || s_open_chap < 0 || s_open_chap >= s_chap_count) return;
    rn_ensure_bookmarks_loaded();
    int idx = rn_find_cur_bookmark_for(comic);
    if (idx >= 0) {
        rn_bm_remove(&s_bm_store, idx);
        if (rn_bm_save(&s_bm_store)) {
            rn_toast_show("Bookmark removed");
        } else {
            rn_bm_load(&s_bm_store, s_works[s_open_work].id_hash);
            rn_toast_show("Bookmark not saved");
        }
    } else if (s_bm_store.count >= RN_MAX_BOOKMARKS) {
        rn_toast_show("Bookmarks full (32)");
    } else {
        rn_bookmark_t bm;
        rn_make_cur_bookmark(&bm, comic);
        rn_bm_insert(&s_bm_store, &bm, s_chapters, s_chap_count);
        if (rn_bm_save(&s_bm_store)) {
            rn_toast_show("Bookmark added");
        } else {
            rn_bm_load(&s_bm_store, s_works[s_open_work].id_hash);
            rn_toast_show("Bookmark not saved");
        }
    }
    rn_cache_invalidate();
    s_dirty = 1;
}

static int rn_bm_max_scroll(void);
static int rn_toc_max_scroll(void);

static void rn_delete_bookmark_at(int idx)
{
    if (s_open_work < 0 || idx < 0 || idx >= (int)s_bm_store.count) return;
    rn_bm_remove(&s_bm_store, idx);
    if (rn_bm_save(&s_bm_store)) {
        rn_toast_show("Bookmark deleted");
    } else {
        rn_bm_load(&s_bm_store, s_works[s_open_work].id_hash);
        rn_toast_show("Bookmark not saved");
    }
    if (s_bm_scroll > rn_bm_max_scroll()) s_bm_scroll = rn_bm_max_scroll();
    if (s_toc_scroll > rn_toc_max_scroll()) s_toc_scroll = rn_toc_max_scroll();
    rn_cache_invalidate();
    s_dirty = 1;
}

static void rn_jump_to_bookmark(int idx)
{
    if (s_open_work < 0 || idx < 0 || idx >= (int)s_bm_store.count) return;
    rn_bookmark_t bm = s_bm_store.items[idx];
    int chap_idx = -1;
    for (int i = 0; i < s_chap_count; i++) {
        if (s_chapters[i].id == bm.chapter) { chap_idx = i; break; }
    }
    if (chap_idx < 0) {
        rn_toast_show("Chapter no longer exists");
        return;
    }
    rn_hud_close(&s_hud);
    s_scroll_vel = 0;
    s_scroll_frac = 0;
    rn_work_t *w = &s_works[s_open_work];
    if (w->kind >= RN_KIND_COMIC_FLAT) {
        rn_open_comic_chapter(chap_idx, (int)bm.pos);
    } else {
        if (s_open_chap == chap_idx && s_txt.file_size > 0) {
            rn_free_ui_pool();
            s_view = RN_VIEW_READ_TXT;
            rn_relayout_txt(bm.pos);
        } else {
            s_open_chap = chap_idx;
            rn_read_chapter(w, &s_chapters[chap_idx]);
            rn_open_txt_path(s_chapters[chap_idx].path, bm.pos);
        }
    }
    s_save_urgent = 1;
    s_dirty = 1;
}

static int rn_shelf_max_scroll(void);
static int rn_chap_max_scroll(void);

static void rn_queue_purge(uint64_t work_id, uint64_t chap_id)
{
    uint8_t out = 0;
    for (uint8_t i = 0; i < s_save_pending; i++) {
        bool drop = (s_save_queue[i].work == work_id) &&
                    (chap_id == 0 || s_save_queue[i].chapter == chap_id);
        if (!drop) s_save_queue[out++] = s_save_queue[i];
    }
    s_save_pending = out;
    if (!s_save_pending) s_save_urgent = 0;
    if (s_last_saved.work == work_id && (chap_id == 0 || s_last_saved.chapter == chap_id))
        memset(&s_last_saved, 0, sizeof(s_last_saved));
}

static void rn_del_prepare_work(int work_idx)
{
    if (work_idx < 0 || work_idx >= s_work_count) return;
    const rn_work_t *w = &s_works[work_idx];
    if (!rn_del_path_safe(w->path, s_lib_root)) {
        rn_toast_show("Protected: can't delete");
        return;
    }
    memset(&s_del_job, 0, sizeof(s_del_job));
    s_del_job.is_work     = 1;
    s_del_job.work_idx    = work_idx;
    s_del_job.chap_idx    = -1;
    s_del_job.work_id     = w->id_hash;
    s_del_job.legacy_ok   = w->legacy_ok;
    s_del_job.legacy_hash = w->legacy_ok ? rn_fnv64_str(w->name) : 0;
    rn_copy_str(s_del_job.lib_root, sizeof(s_del_job.lib_root), s_lib_root);
    rn_copy_str(s_del_job.label, sizeof(s_del_job.label), w->name);
    rn_copy_str(s_del_job.root_path, sizeof(s_del_job.root_path), w->path);
    s_del_confirm = 1;
    s_scroll_vel = 0;
    s_scroll_frac = 0;
    s_dirty = 1;
}

/* Single-chapter deletion STRICTLY targets only the selected chapter path — never
 * auto-escalates to whole-work deletion so unseen/long-named sibling folders stay safe. */
static void rn_del_prepare_chap(int chap_idx)
{
    if (s_open_work < 0 || s_open_work >= s_work_count) return;
    if (chap_idx < 0 || chap_idx >= s_chap_count) return;
    const rn_work_t *w = &s_works[s_open_work];
    const rn_chapter_t *c = &s_chapters[chap_idx];
    if (!rn_del_path_safe(c->path, s_lib_root)) {
        rn_toast_show("Protected: can't delete");
        return;
    }
    memset(&s_del_job, 0, sizeof(s_del_job));
    s_del_job.is_work     = 0;
    s_del_job.work_idx    = s_open_work;
    s_del_job.chap_idx    = chap_idx;
    s_del_job.work_id     = w->id_hash;
    s_del_job.chap_id     = c->id;
    size_t clen = strlen(c->path);
    s_del_job.clear_thumb = (clen > 0 && strncmp(w->cover_path, c->path, clen) == 0 &&
                             (w->cover_path[clen] == 0 || w->cover_path[clen] == '/')) ? 1 : 0;
    rn_copy_str(s_del_job.lib_root, sizeof(s_del_job.lib_root), s_lib_root);
    rn_copy_str(s_del_job.label, sizeof(s_del_job.label), c->name);
    rn_copy_str(s_del_job.root_path, sizeof(s_del_job.root_path), c->path);
    s_del_confirm = 1;
    s_scroll_vel = 0;
    s_scroll_frac = 0;
    s_dirty = 1;
}

static void rn_del_finish(void)
{
    /* Strictly require zero errors AND confirmed removal of root_path before
     * touching any saved progress, bookmarks, or thumbnails! */
    bool fully_removed = (!s_del_job.failed) && (!rn_fs_exists(s_del_job.root_path));
    if (!fully_removed) s_del_job.failed = 1;

    if (s_del_job.is_work) {
        if (fully_removed) {
            rn_queue_purge(s_del_job.work_id, 0);
            uint64_t lh = rn_prefs_get_last_hash(&s_prefs);
            if (lh == s_del_job.work_id || (s_del_job.legacy_ok && lh == s_del_job.legacy_hash)) {
                rn_prefs_set_last_hash(&s_prefs, 0);
                rn_prefs_save(&s_prefs);
            }
            s_bm_work_id = 0;
            memset(&s_bm_store, 0, sizeof(s_bm_store));
        }
        rn_prefetch_invalidate();
        rn_thumb_invalidate_all();
        s_open_work = -1;
        s_open_chap = 0;
        s_chap_count = 0;

        s_work_count = rn_library_scan(s_lib_root, s_works, RN_MAX_WORKS);
        s_recent_work = rn_find_recent_work();
        rn_preload_cached_thumbs();
        if (s_work_count == 0) s_shelf_manage = 0;
        s_shelf_scroll = rn_clamp(s_shelf_scroll, 0, rn_shelf_max_scroll());
        rn_cache_invalidate();
        rn_toast_show(fully_removed ? "Book deleted" : "Some files remain; retry");
        s_dirty = 1;
        return;
    }

    /* Single-chapter deletion finish */
    if (fully_removed) {
        rn_queue_purge(s_del_job.work_id, s_del_job.chap_id);
    }
    rn_prefetch_invalidate();

    if (s_open_work >= 0 && s_open_work < s_work_count) {
        rn_work_t *w = &s_works[s_open_work];
        if (fully_removed) {
            rn_ensure_bookmarks_loaded();
            bool bm_changed = false;
            for (int i = (int)s_bm_store.count - 1; i >= 0; i--) {
                if (s_bm_store.items[i].chapter == s_del_job.chap_id) {
                    rn_bm_remove(&s_bm_store, i);
                    bm_changed = true;
                }
            }
            if (bm_changed) rn_bm_save(&s_bm_store);

            if (s_del_job.clear_thumb) {
                rn_thumb_invalidate_all();
                w->cover_path[0] = 0;
            }
        }

        s_chap_count = rn_scan_chapters(w, s_chapters, RN_MAX_CHAPTERS);
        w->item_count = (uint16_t)(s_chap_count > 65535 ? 65535 : s_chap_count);
        if (s_chap_count <= 0) {
            /* No readable chapters remain -> return to shelf & rescan */
            s_chap_manage = 0;
            s_open_work = -1;
            s_view = RN_VIEW_SHELF;
            s_work_count = rn_library_scan(s_lib_root, s_works, RN_MAX_WORKS);
            s_recent_work = rn_find_recent_work();
            rn_preload_cached_thumbs();
            s_shelf_scroll = rn_clamp(s_shelf_scroll, 0, rn_shelf_max_scroll());
        } else {
            int found = -1;
            for (int i = 0; i < s_chap_count; i++) {
                if (s_chapters[i].id == w->recent_id) { found = i; break; }
            }
            if (found >= 0) {
                w->last_chapter = (uint16_t)found;
            } else if (fully_removed) {
                int fallback = rn_clamp(s_del_job.chap_idx, 0, s_chap_count - 1);
                w->last_chapter = (uint16_t)fallback;
                w->recent_id = s_chapters[fallback].id;
                w->disk_chapter = 0;
            }
            if (!w->cover_path[0] && w->kind == RN_KIND_COMIC_DIRS) {
                int si = 0, st = 0, ss = 0;
                char sfirst[RN_PATH_CAP], scov[RN_PATH_CAP];
                rn_dir_peek_media(s_chapters[0].path, &si, &st, &ss, sfirst, scov);
                rn_copy_str(w->cover_path, sizeof(w->cover_path), scov[0] ? scov : sfirst);
            }
            s_chap_scroll = rn_clamp(s_chap_scroll, 0, rn_chap_max_scroll());
            int first_vis = s_chap_scroll / RN_CHAP_ROW_H;
            int last_vis  = first_vis + 7;
            if (last_vis >= s_chap_count) last_vis = s_chap_count - 1;
            for (int i = first_vis; i <= last_vis; i++) rn_read_chapter(w, &s_chapters[i]);
        }
    }
    rn_cache_invalidate();
    rn_toast_show(fully_removed ? "Chapter deleted" : "Some files remain; retry");
    s_dirty = 1;
}

static void rn_open_work(int work_idx, bool direct_resume)
{
    if (work_idx < 0 || work_idx >= s_work_count) return;
    s_shelf_manage = 0;
    s_chap_manage = 0;
    s_del_confirm = 0;
    s_open_work = work_idx;
    rn_work_t *w = &s_works[work_idx];
    rn_ensure_bookmarks_loaded();

    s_chap_count = rn_scan_chapters(w, s_chapters, RN_MAX_CHAPTERS);
    if (s_chap_count <= 0) {
        rn_toast_show("No readable chapters");
        s_open_work = -1;
        return;
    }
    w->last_chapter = 0;
    for (int i = 0; i < s_chap_count; i++)
        if (s_chapters[i].id == w->recent_id) { w->last_chapter = i; break; }
    if (w->kind == RN_KIND_TXT_FILE || w->kind == RN_KIND_COMIC_FLAT || direct_resume) {
        int ci = w->last_chapter;
        rn_read_chapter(w, &s_chapters[ci]);
        if (w->kind == RN_KIND_TXT_FILE || w->kind == RN_KIND_TXT_DIR) {
            s_open_chap = ci;
            rn_open_txt_path(s_chapters[ci].path, s_chapters[ci].saved_pos);
        } else rn_open_comic_chapter(ci, -1);
        return;
    }
    s_view = RN_VIEW_CHAPTERS;
    rn_cache_invalidate();
    int view_h = RN_SCREEN_H - RN_CHAP_HDR_H - RN_CHAP_BOT_H;
    int max_sc = s_chap_count * RN_CHAP_ROW_H > view_h ? (s_chap_count * RN_CHAP_ROW_H - view_h) : 0;
    s_chap_scroll = rn_clamp((int)w->last_chapter * RN_CHAP_ROW_H - 60, 0, max_sc);
    /* Preload visible chapter summaries upfront so scrolling never stalls on FAT32 */
    int first_vis = s_chap_scroll / RN_CHAP_ROW_H;
    int last_vis  = first_vis + 7;
    if (last_vis >= s_chap_count) last_vis = s_chap_count - 1;
    for (int i = first_vis; i <= last_vis; i++) rn_read_chapter(w, &s_chapters[i]);
    s_scroll_vel = 0;
    s_dirty = 1;
}

static void rn_comic_step_page(int dir)
{
    int base = s_pending_comic_load ? s_pending_comic_page : s_cur_page;
    int target = base + dir;
    if (target >= 0 && target < s_page_count) {
        s_diag_turns_committed++;
        rn_load_comic_page(target);
        return;
    }
    s_pending_comic_load = 0;
    s_boundary = dir;
    s_dirty = 1;
}

static void rn_txt_step_page(int dir)
{
    rn_free_txt_zoom();
    if (dir > 0) {
        if (!rn_txt_next_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46)) {
            s_boundary = dir; s_dirty = 1;
            return;
        }
    } else {
        if (!rn_txt_prev_page(&s_txt, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46)) {
            s_boundary = dir; s_dirty = 1;
            return;
        }
    }
    s_diag_turns_committed++;
    rn_persist_reading();
    s_dirty = 1;
}

/* =========================================================================
 * UNIFIED 2-ROW STATUS + NAV HEADER & 32-BIT XRGB8888 ROW-SURFACE CACHE
 * ========================================================================= */
static void rn_draw_status_row(uint32_t *dst, int dst_h, int y0, uint32_t ink, uint32_t muted, uint32_t accent)
{
    char clk[8];
    rn_fmt_2d(clk, s_sys.hour); clk[2] = ':'; rn_fmt_2d(clk + 3, s_sys.minute);
    rn_text_draw_vcenter(dst, RN_SCREEN_W, dst_h, 10, y0, 56, RN_STATUS_H, clk, RN_FONT_XS, false, muted);

    char bat[8];
    rn_fmt_uint(bat, s_sys.battery_pct);
    strcat(bat, "%");
    rn_text_draw_right_vcenter(dst, RN_SCREEN_W, dst_h, 166, y0, 42, RN_STATUS_H, bat, RN_FONT_XS, false, muted);
    rn_gfx_battery(dst, 212, y0 + (RN_STATUS_H - 9) / 2, s_sys.battery_pct, s_sys.charging, ink, accent);
}

static inline uint32_t rn_danger_fg(const rn_palette_t *p, bool on_header)
{
    bool dark = (s_prefs.night != 0) || (on_header && p->skeuo_header);
    return dark ? 0xFF6B63u : 0xC8332Bu;
}

static void rn_render_shelf_header_cache(void)
{
    if (!rn_ensure_ui_pool()) return;
    uint32_t *dst = rn_ui_hdr_buf();
    const rn_palette_t *p = rn_pal();
    const int hdr_h = RN_SHELF_HDR_H;
    s_rn_clip_h = hdr_h;
    if (p->skeuo_header) {
        rn_gfx_vgrad(dst, 0, 0, RN_SCREEN_W, hdr_h, p->header_top, p->header_bot);
        rn_gfx_rect(dst, 0, RN_STATUS_H, RN_SCREEN_W, 1, 0x262C36);
        rn_gfx_rect(dst, 0, hdr_h - 1, RN_SCREEN_W, 1, 0x101318);
    } else {
        rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, hdr_h, p->header_top);
        rn_gfx_rect(dst, 0, RN_STATUS_H, RN_SCREEN_W, 1, p->border);
        rn_gfx_rect(dst, 0, hdr_h - 1, RN_SCREEN_W, 1, p->border);
    }
    rn_draw_status_row(dst, hdr_h, 0, p->header_ink, p->header_muted, p->accent);

    /* Nav row (y = 21..57) — crisp vertical alignment */
    rn_text_draw_centered(dst, 10, RN_STATUS_H + 1, 56, hdr_h - RN_STATUS_H - 2, "Shelf", RN_FONT_XL, true, p->header_ink);

    if (s_shelf_manage) {
        rn_text_draw_centered(dst, 66, RN_STATUS_H + 2, 104, hdr_h - RN_STATUS_H - 2, "Tap Delete", RN_FONT_SM, true, rn_danger_fg(p, true));
    } else {
        char cnt_s[20]; cnt_s[0] = 0; rn_fmt_uint(cnt_s, (uint32_t)s_work_count); strcat(cnt_s, " books");
        rn_text_draw_centered(dst, 68, RN_STATUS_H + 2, 92, hdr_h - RN_STATUS_H - 2, cnt_s, RN_FONT_SM, false, p->header_muted);
    }

    rn_gfx_rrect(dst, 174, RN_STATUS_H + 5, 56, 28, 7, p->skeuo_header ? 0x4A5362 : p->card, 1,
                 p->skeuo_header ? 0x1E222A : p->border);
    rn_text_draw_centered(dst, 174, RN_STATUS_H + 5, 56, 28, "Setup", RN_FONT_MD, true, p->header_ink);
    s_rn_clip_h = RN_SCREEN_H;
    s_cache_hdr_ok = 1;
}

static void rn_render_shelf_footer_cache(void)
{
    if (!rn_ensure_ui_pool()) return;
    uint32_t *dst = rn_ui_ftr_buf();
    const rn_palette_t *p = rn_pal();
    const int bot_h = RN_SHELF_BOT_H;
    s_rn_clip_h = bot_h;
    rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, bot_h, p->bg);
    rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, 1, p->border);
    rn_text_draw(dst, RN_SCREEN_W, bot_h, 12, 5, 148, p->name, RN_FONT_XS, false, p->muted, false);
    if (s_work_count > 0) {
        uint32_t bg = s_shelf_manage ? p->accent : p->card;
        uint32_t bd = s_shelf_manage ? p->accent : p->border;
        uint32_t fg = s_shelf_manage ? p->accent_ink : p->ink;
        rn_gfx_rrect(dst, 174, 3, 56, 20, 6, bg, 1, bd);
        rn_text_draw_centered(dst, 174, 3, 56, 20, s_shelf_manage ? "Done" : "Edit", RN_FONT_XS, true, fg);
    }
    s_rn_clip_h = RN_SCREEN_H;
    s_cache_ftr_ok = 1;
}

static void rn_render_shelf_hero_cache(void)
{
    if (!rn_ensure_ui_pool()) return;
    uint32_t *dst = rn_ui_hero_buf();
    const rn_palette_t *p = rn_pal();
    const int hh = RN_SHELF_HERO_H;
    s_rn_clip_h = hh;
    rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, hh, p->bg);
    if (s_recent_work >= 0 && s_recent_work < s_work_count) {
        const rn_work_t *rw = &s_works[s_recent_work];
        rn_gfx_rrect(dst, 10, 2, 220, 88, 10, p->card, 1, p->border);
        const uint16_t *th = rn_thumb_lookup(s_recent_work);
        if (th) rn_gfx_blit_thumb(dst, 18, 16, RN_THUMB_W, RN_THUMB_H, th, p->border);
        else    rn_gfx_default_book_cover(dst, 18, 16, RN_THUMB_W, RN_THUMB_H, rw->id_hash,
                                          rw->kind <= RN_KIND_TXT_DIR);
        rn_text_draw(dst, RN_SCREEN_W, hh, 72, 10, 150,
                     rw->kind <= RN_KIND_TXT_DIR ? "Continue · Novel" : "Continue · Comic",
                     RN_FONT_XS, true, p->accent, false);
        rn_text_draw(dst, RN_SCREEN_W, hh, 72, 27, 150, rw->name, RN_FONT_MD, true, p->ink, true);
        char sub[32]; rn_fmt_uint(sub, rw->last_pct); strcat(sub, "% read");
        rn_text_draw(dst, RN_SCREEN_W, hh, 72, 49, 150, sub, RN_FONT_SM, false, p->muted, false);
        rn_gfx_progress_bar(dst, 72, 72, 146, 5, rw->last_pct, p->border, p->accent);
    }
    s_rn_clip_h = RN_SCREEN_H;
    s_cache_hero_ok = 1;
}

static const uint32_t *rn_get_cached_row(int row_idx, int row_h, int max_slots)
{
    if (!rn_ensure_ui_pool()) return 0;
    uint32_t *rows_base = rn_ui_rows_buf();
    for (int i = 0; i < max_slots; i++) {
        if (s_row_id[i] == row_idx) {
            s_row_age[i] = ++s_row_tick;
            return rows_base + i * row_h * RN_SCREEN_W;
        }
    }
    int slot = 0;
    uint32_t best = 0xFFFFFFFFu;
    for (int i = 0; i < max_slots; i++) {
        if (s_row_id[i] < 0) { slot = i; break; }
        if (s_row_age[i] < best) { best = s_row_age[i]; slot = i; }
    }

    uint32_t *dst = rows_base + slot * row_h * RN_SCREEN_W;
    const rn_palette_t *p = rn_pal();
    s_rn_clip_h = row_h;
    rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, row_h, p->bg);

    if (s_view == RN_VIEW_SHELF) {
        const rn_work_t *w = &s_works[row_idx];
        if (p->skeuo_header || s_prefs.theme != 0)
            rn_gfx_rrect(dst, 10, 3, 220, 74, 9, p->card, 1, p->border);
        else
            rn_gfx_rect(dst, 12, 78, 216, 1, p->border);

        const uint16_t *th = rn_thumb_lookup(row_idx);
        if (th) rn_gfx_blit_thumb(dst, 18, 10, RN_THUMB_W, RN_THUMB_H, th, p->border);
        else    rn_gfx_default_book_cover(dst, 18, 10, RN_THUMB_W, RN_THUMB_H, w->id_hash,
                                          w->kind <= RN_KIND_TXT_DIR);

        if (s_shelf_manage) {
            rn_text_draw(dst, RN_SCREEN_W, row_h, 72, 10, 96, w->name, RN_FONT_MD, true, p->ink, true);
            char meta[48]; meta[0] = 0;
            rn_fmt_uint(meta, w->item_count);
            if (w->kind == RN_KIND_TXT_FILE) strcat(meta, " KB");
            else if (w->kind == RN_KIND_COMIC_FLAT) strcat(meta, " pages");
            else if (w->kind == RN_KIND_TXT_DIR) strcat(meta, " chapters");
            else strcat(meta, " chapters");
            rn_text_draw(dst, RN_SCREEN_W, row_h, 72, 33, 96, meta, RN_FONT_SM, false, p->muted, true);
            rn_gfx_progress_bar(dst, 72, 58, 92, 5, w->last_pct, p->border, p->accent);
            uint32_t dfg = rn_danger_fg(p, false);
            rn_gfx_rrect(dst, 174, 26, 50, 28, 7, p->card, 1, dfg);
            rn_text_draw_centered(dst, 174, 26, 50, 28, "Delete", RN_FONT_SM, true, dfg);
        } else {
            rn_text_draw(dst, RN_SCREEN_W, row_h, 72, 10, 118, w->name, RN_FONT_MD, true, p->ink, true);
            const char *badge = (w->kind == RN_KIND_TXT_FILE) ? "TXT" :
                                (w->kind == RN_KIND_TXT_DIR)  ? "Ch"  : "Com";
            rn_gfx_rrect(dst, 193, 10, 29, 18, 5, p->bg, 1, p->border);
            rn_text_draw_centered(dst, 193, 10, 29, 18, badge, RN_FONT_XS, true, p->ink);

            char meta[48]; meta[0] = 0;
            rn_fmt_uint(meta, w->item_count);
            if (w->kind == RN_KIND_TXT_FILE) strcat(meta, " KB");
            else if (w->kind == RN_KIND_COMIC_FLAT) strcat(meta, " pages");
            else if (w->kind == RN_KIND_TXT_DIR) strcat(meta, " chapters");
            else strcat(meta, " chapters");
            rn_text_draw(dst, RN_SCREEN_W, row_h, 72, 33, 152, meta, RN_FONT_SM, false, p->muted, true);

            rn_gfx_progress_bar(dst, 72, 58, 108, 5, w->last_pct, p->border, p->accent);
            char pct[8]; rn_fmt_uint(pct, w->last_pct); strcat(pct, "%");
            rn_text_draw(dst, RN_SCREEN_W, row_h, 185, 52, 39, pct, RN_FONT_XS, false, p->muted, false);
        }
    } else if (s_view == RN_VIEW_CHAPTERS) {
        if (!s_chapters[row_idx].loaded)
            rn_read_chapter(&s_works[s_open_work], &s_chapters[row_idx]);
        const rn_chapter_t *c = &s_chapters[row_idx];
        bool is_last = (s_open_work >= 0 && row_idx == (int)s_works[s_open_work].last_chapter);
        rn_gfx_rrect(dst, 10, 3, 220, 56, 9, p->card, 1, is_last ? p->accent : p->border);
        if (is_last) rn_gfx_rect(dst, 10, 11, 3, 40, p->accent);
        rn_text_draw(dst, RN_SCREEN_W, row_h, 20, 9, s_chap_manage ? 148 : 178, c->name, RN_FONT_MD, is_last, p->ink, true);

        char st[36];
        if (c->done) strcpy(st, "Finished");
        else if (s_works[s_open_work].kind == RN_KIND_TXT_DIR) strcpy(st, c->started ? "Reading" : "Unread");
        else if (c->started && c->page_count > 0) {
            rn_fmt_uint(st, (uint32_t)c->saved_pos + 1);
            strcat(st, " / ");
            rn_fmt_uint(st + strlen(st), c->page_count);
            strcat(st, " pages");
        } else if (c->page_count > 0) {
            rn_fmt_uint(st, c->page_count);
            strcat(st, " pages · Unread");
        } else {
            strcpy(st, "Unread");
        }
        rn_text_draw(dst, RN_SCREEN_W, row_h, 20, 33, s_chap_manage ? 148 : 166, st, RN_FONT_SM, false,
                     c->done ? p->accent : p->muted, false);
        if (s_chap_manage) {
            uint32_t dfg = rn_danger_fg(p, false);
            rn_gfx_rrect(dst, 174, 17, 48, 28, 7, p->card, 1, dfg);
            rn_text_draw_centered(dst, 174, 17, 48, 28, "Delete", RN_FONT_SM, true, dfg);
        } else {
            bool has_bm = false;
            for (int bi = 0; bi < (int)s_bm_store.count; bi++) {
                if (s_bm_store.items[bi].chapter == c->id) { has_bm = true; break; }
            }
            if (has_bm) rn_gfx_bookmark_icon(dst, 193, 25, 7, 10, true, p->accent);
            rn_text_draw(dst, RN_SCREEN_W, row_h, 208, 19, 18, "›", RN_FONT_LG, false, p->muted, false);
        }
    } else if (s_view == RN_VIEW_BOOKMARKS || (s_view == RN_VIEW_TXT_TOC && s_toc_tab == 1)) {
        const rn_bookmark_t *bm = &s_bm_store.items[row_idx];
        bool cur = false;
        if (s_open_chap >= 0 && s_open_chap < s_chap_count &&
            bm->chapter == s_chapters[s_open_chap].id) {
            if (bm->kind == 1) cur = (bm->pos == (uint32_t)s_cur_page);
            else {
                uint32_t end_off = s_txt.next_off > s_txt.cur_off ? s_txt.next_off : (s_txt.cur_off + 1u);
                cur = (bm->pos >= s_txt.cur_off && bm->pos < end_off);
            }
        }
        rn_gfx_rect(dst, 12, row_h - 1, 216, 1, p->border);
        if (cur) rn_gfx_rect(dst, 4, 9, 3, 36, p->accent);
        rn_gfx_bookmark_icon(dst, 12, 13, 7, 10, true, p->accent);
        rn_text_draw(dst, RN_SCREEN_W, row_h, 24, 9, 168,
                     bm->label[0] ? bm->label : "Marks", RN_FONT_MD, cur,
                     cur ? p->accent : p->ink, true);

        char sub[64];
        sub[0] = 0;
        if (bm->kind == 1) {
            strcpy(sub, "Page ");
            rn_fmt_uint(sub + strlen(sub), bm->pos + 1u);
            if (bm->pages > 0) {
                strcat(sub, " / ");
                rn_fmt_uint(sub + strlen(sub), bm->pages);
            }
            strcat(sub, " · ");
            rn_fmt_uint(sub + strlen(sub), bm->pct);
            strcat(sub, "%");
        } else {
            const char *ctx = NULL;
            if (s_chap_count > 1) {
                for (int i = 0; i < s_chap_count; i++) {
                    if (s_chapters[i].id == bm->chapter) { ctx = s_chapters[i].name; break; }
                }
            } else if (s_txt.toc_count > 0) {
                for (int i = s_txt.toc_count - 1; i >= 0; i--) {
                    if (s_txt.toc[i].byte_off <= bm->pos) { ctx = s_txt.toc[i].title; break; }
                }
            }
            rn_fmt_uint(sub, bm->pct);
            strcat(sub, "%");
            if (ctx && ctx[0]) {
                strcat(sub, " · ");
                rn_bm_utf8_copy(sub + strlen(sub), sizeof(sub) - strlen(sub), ctx);
            }
        }
        rn_text_draw(dst, RN_SCREEN_W, row_h, 24, 32, 168, sub, RN_FONT_XS, false, p->muted, true);

        rn_gfx_rrect(dst, 198, 13, 28, 28, 7, p->card, 1, p->border);
        rn_text_draw_centered(dst, 198, 13, 28, 28, "×", RN_FONT_MD, true, p->muted);
    } else if (s_view == RN_VIEW_TXT_TOC) {
        bool cur = (s_txt.cur_off >= s_txt.toc[row_idx].byte_off &&
                    (row_idx + 1 == s_txt.toc_count || s_txt.cur_off < s_txt.toc[row_idx + 1].byte_off));
        rn_gfx_rect(dst, 12, row_h - 1, 216, 1, p->border);
        if (cur) rn_gfx_rect(dst, 4, 10, 3, 28, p->accent);
        rn_text_draw(dst, RN_SCREEN_W, row_h, 14, 13, 214,
                     s_txt.toc[row_idx].title, RN_FONT_MD, cur, cur ? p->accent : p->ink, true);
    }

    s_rn_clip_h = RN_SCREEN_H;
    s_row_id[slot] = row_idx;
    s_row_age[slot] = ++s_row_tick;
    return dst;
}

static int rn_shelf_max_scroll(void);
static int rn_chap_max_scroll(void);
static int rn_toc_max_scroll(void);

static void rn_draw_scrollbar(uint32_t *fb, int top_y, int view_h, int scroll, int max_scroll, uint32_t col)
{
    if (max_scroll <= 0 || view_h <= 24) return;
    int total_h = view_h + max_scroll;
    int th = (view_h * view_h) / total_h;
    if (th < 22) th = 22;
    if (th > view_h - 12) th = view_h - 12;
    int ty = top_y + 2 + ((scroll * (view_h - th - 4)) / max_scroll);
    rn_gfx_rrect(fb, RN_SCREEN_W - 5, ty, 3, th, 1, col, 0, 0);
}

static void rn_draw_shelf(uint32_t *fb)
{
    const rn_palette_t *p = rn_pal();
    const int hdr_h = RN_SHELF_HDR_H;
    const int bot_h = RN_SHELF_BOT_H;
    const int view_bot = RN_SCREEN_H - bot_h;
    if (s_cache_view != RN_VIEW_SHELF) { rn_cache_invalidate(); s_cache_view = RN_VIEW_SHELF; }
    if (!s_cache_hdr_ok) rn_render_shelf_header_cache();
    if (!s_cache_ftr_ok) rn_render_shelf_footer_cache();

    if (s_work_count == 0) {
        rn_gfx_rect(fb, 0, hdr_h, RN_SCREEN_W, view_bot - hdr_h, p->bg);
        rn_gfx_rrect(fb, 14, 108, 212, 194, 12, p->card, 1, p->border);
        rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 26, 126, 188, "No books yet", RN_FONT_LG, true, p->ink, false);
        rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 26, 160, 188, "Plug in; copy TXT novels", RN_FONT_SM, false, p->muted, false);
        rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 26, 184, 188, "or JPG/PNG comic folders", RN_FONT_SM, true, p->accent, false);
        rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 26, 208, 188, "into the /Books folder", RN_FONT_SM, false, p->muted, false);
    } else {
        int y = hdr_h + 6 - s_shelf_scroll;
        if (y > hdr_h) rn_gfx_rect(fb, 0, hdr_h, RN_SCREEN_W, (y < view_bot ? y : view_bot) - hdr_h, p->bg);
        if (!s_shelf_manage && s_recent_work >= 0 && s_recent_work < s_work_count) {
            if (!s_cache_hero_ok) rn_render_shelf_hero_cache();
            if (y + RN_SHELF_HERO_H > hdr_h && y < view_bot && s_ui_pool)
                rn_blit_32_clipped(fb, rn_ui_hero_buf(), y, RN_SHELF_HERO_H, hdr_h, view_bot);
            int gap_y = y + RN_SHELF_HERO_H;
            if (gap_y + 6 > hdr_h && gap_y < view_bot) {
                int gy0 = gap_y < hdr_h ? hdr_h : gap_y;
                int gy1 = (gap_y + 6) > view_bot ? view_bot : (gap_y + 6);
                rn_gfx_rect(fb, 0, gy0, RN_SCREEN_W, gy1 - gy0, p->bg);
            }
            y += RN_SHELF_HERO_H + 6;
        }
        for (int i = 0; i < s_work_count; i++) {
            const int row_h = RN_SHELF_ROW_H;
            if (y + row_h > hdr_h && y < view_bot) {
                const uint32_t *r32 = rn_get_cached_row(i, row_h, 8);
                if (r32) rn_blit_32_clipped(fb, r32, y, row_h, hdr_h, view_bot);
            }
            y += row_h;
        }
        if (y < view_bot) {
            int fy = y < hdr_h ? hdr_h : y;
            rn_gfx_rect(fb, 0, fy, RN_SCREEN_W, view_bot - fy, p->bg);
        }
        rn_draw_scrollbar(fb, hdr_h, view_bot - hdr_h, s_shelf_scroll, rn_shelf_max_scroll(), p->muted);
        rn_thumb_touch_visible_and_queue();
    }

    if (s_ui_pool) {
        rn_blit_32_clipped(fb, rn_ui_hdr_buf(), 0, hdr_h, 0, hdr_h);
        rn_blit_32_clipped(fb, rn_ui_ftr_buf(), view_bot, bot_h, view_bot, RN_SCREEN_H);
    }
}

static void rn_render_chap_header_cache(void)
{
    if (!rn_ensure_ui_pool()) return;
    uint32_t *dst = rn_ui_hdr_buf();
    const rn_palette_t *p = rn_pal();
    const int hdr_h = RN_CHAP_HDR_H;
    const int nav_bot = RN_SHELF_HDR_H; /* 58 */
    s_rn_clip_h = hdr_h;

    if (p->skeuo_header) {
        rn_gfx_vgrad(dst, 0, 0, RN_SCREEN_W, nav_bot, p->header_top, p->header_bot);
        rn_gfx_rect(dst, 0, RN_STATUS_H, RN_SCREEN_W, 1, 0x262C36);
        rn_gfx_rect(dst, 0, nav_bot - 1, RN_SCREEN_W, 1, 0x101318);
    } else {
        rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, nav_bot, p->header_top);
        rn_gfx_rect(dst, 0, RN_STATUS_H, RN_SCREEN_W, 1, p->border);
        rn_gfx_rect(dst, 0, nav_bot - 1, RN_SCREEN_W, 1, p->border);
    }
    rn_draw_status_row(dst, hdr_h, 0, p->header_ink, p->header_muted, p->accent);

    /* Unified Nav row (y = 21..57) */
    rn_text_draw_centered(dst, 6, RN_STATUS_H + 1, 66, nav_bot - RN_STATUS_H - 2, "‹ Shelf", RN_FONT_MD, false, p->header_ink);
    if (s_open_work >= 0)
        rn_text_draw_centered(dst, 72, RN_STATUS_H + 1, 98, nav_bot - RN_STATUS_H - 2, s_works[s_open_work].name, RN_FONT_MD, true, p->header_ink);
    rn_gfx_rrect(dst, 174, RN_STATUS_H + 5, 56, 28, 7, p->skeuo_header ? 0x4A5362 : p->card, 1,
                 p->skeuo_header ? 0x1E222A : p->border);
    rn_text_draw_centered(dst, 174, RN_STATUS_H + 5, 56, 28, "Setup", RN_FONT_MD, true, p->header_ink);

    /* Continue Reading / Manage Mode CTA strip (y = 58..102) */
    rn_gfx_rect(dst, 0, nav_bot, RN_SCREEN_W, hdr_h - nav_bot, p->bg);
    if (s_chap_manage) {
        uint32_t dfg = rn_danger_fg(p, false);
        rn_gfx_rrect(dst, 10, nav_bot + 5, 220, 34, 9, p->card, 1, dfg);
        rn_text_draw_centered(dst, 18, nav_bot + 5, 204, 34, "Tap Delete · Done here", RN_FONT_MD, true, dfg);
    } else {
        rn_gfx_rrect(dst, 10, nav_bot + 5, 220, 34, 9, p->accent, 0, 0);
        int last_c = (s_open_work >= 0 && s_chap_count > 0) ? rn_clamp((int)s_works[s_open_work].last_chapter, 0, s_chap_count - 1) : 0;
        strcpy(s_str_tmp, "Continue · ");
        if (s_chap_count > 0) rn_copy_str(s_str_tmp + strlen(s_str_tmp), 60, s_chapters[last_c].name);
        rn_text_draw_centered(dst, 18, nav_bot + 5, 204, 34, s_str_tmp, RN_FONT_MD, true, p->accent_ink);
    }
    rn_gfx_rect(dst, 0, hdr_h - 1, RN_SCREEN_W, 1, p->border);
    s_rn_clip_h = RN_SCREEN_H;
    s_cache_hdr_ok = 1;
}

static void rn_render_chap_footer_cache(void)
{
    if (!rn_ensure_ui_pool()) return;
    rn_ensure_bookmarks_loaded();
    uint32_t *dst = rn_ui_ftr_buf();
    const rn_palette_t *p = rn_pal();
    const int bot_h = RN_CHAP_BOT_H;
    s_rn_clip_h = bot_h;
    rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, bot_h, p->bg);
    rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, 1, p->border);
    char foot[40]; foot[0] = 0; rn_fmt_uint(foot, (uint32_t)s_chap_count);
    strcat(foot, s_works[s_open_work].kind == RN_KIND_TXT_DIR ? " chapters" : " chapters");
    rn_text_draw(dst, RN_SCREEN_W, bot_h, 10, 5, 58, foot, RN_FONT_XS, false, p->muted, false);

    /* Manage button: x=68..112 (when >6 chaps) or x=110..160 (when <=6 chaps) */
    int mg_x = (s_chap_count > 6) ? 68 : 110;
    int mg_w = (s_chap_count > 6) ? 44 : 50;
    uint32_t mg_bg = s_chap_manage ? p->accent : p->card;
    uint32_t mg_bd = s_chap_manage ? p->accent : p->border;
    uint32_t mg_fg = s_chap_manage ? p->accent_ink : p->ink;
    rn_gfx_rrect(dst, mg_x, 3, mg_w, 20, 6, mg_bg, 1, mg_bd);
    rn_text_draw_centered(dst, mg_x, 3, mg_w, 20, s_chap_manage ? "Done" : "Edit", RN_FONT_XS, true, mg_fg);

    char bmlbl[20];
    strcpy(bmlbl, "Marks");
    if (s_bm_store.count > 0) {
        strcat(bmlbl, " ");
        rn_fmt_uint(bmlbl + strlen(bmlbl), (uint32_t)s_bm_store.count);
    }
    int bm_x = (s_chap_count > 6) ? 116 : 166;
    int bm_w = (s_chap_count > 6) ? 56 : 64;
    bool has_bm = (s_bm_store.count > 0);
    rn_gfx_rrect(dst, bm_x, 3, bm_w, 20, 6, p->card, 1, has_bm ? p->accent : p->border);
    rn_text_draw_centered(dst, bm_x, 3, bm_w, 20, bmlbl, RN_FONT_XS, has_bm, has_bm ? p->accent : p->ink);

    if (s_chap_count > 6) {
        rn_gfx_rrect(dst, 176, 3, 54, 20, 6, p->card, 1, p->accent);
        rn_text_draw_centered(dst, 176, 3, 54, 20, "Jump", RN_FONT_XS, true, p->accent);
    }
    s_rn_clip_h = RN_SCREEN_H;
    s_cache_ftr_ok = 1;
}

static void rn_draw_chapters(uint32_t *fb)
{
    const rn_palette_t *p = rn_pal();
    const int hdr_h = RN_CHAP_HDR_H;
    const int bot_h = RN_CHAP_BOT_H;
    const int view_bot = RN_SCREEN_H - bot_h;
    const int row_h = RN_CHAP_ROW_H;
    if (s_cache_view != RN_VIEW_CHAPTERS) { rn_cache_invalidate(); s_cache_view = RN_VIEW_CHAPTERS; }
    if (!s_cache_hdr_ok) rn_render_chap_header_cache();
    if (!s_cache_ftr_ok) rn_render_chap_footer_cache();

    int y = hdr_h + 6 - s_chap_scroll;
    if (y > hdr_h) rn_gfx_rect(fb, 0, hdr_h, RN_SCREEN_W, (y < view_bot ? y : view_bot) - hdr_h, p->bg);
    for (int i = 0; i < s_chap_count; i++) {
        if (y + row_h > hdr_h && y < view_bot) {
            const uint32_t *r32 = rn_get_cached_row(i, row_h, 10);
            if (r32) rn_blit_32_clipped(fb, r32, y, row_h, hdr_h, view_bot);
        }
        y += row_h;
    }
    if (y < view_bot) {
        int fy = y < hdr_h ? hdr_h : y;
        rn_gfx_rect(fb, 0, fy, RN_SCREEN_W, view_bot - fy, p->bg);
    }
    rn_draw_scrollbar(fb, hdr_h, view_bot - hdr_h, s_chap_scroll, rn_chap_max_scroll(), p->muted);
    if (s_ui_pool) {
        rn_blit_32_clipped(fb, rn_ui_hdr_buf(), 0, hdr_h, 0, hdr_h);
        rn_blit_32_clipped(fb, rn_ui_ftr_buf(), view_bot, bot_h, view_bot, RN_SCREEN_H);
    }
}

static void rn_draw_txt_toc(uint32_t *fb)
{
    const rn_palette_t *p = rn_pal();
    const int hdr_h = RN_TOC_HDR_H;
    const int row_h = (s_toc_tab == 1) ? RN_BM_ROW_H : RN_TOC_ROW_H;
    rn_ensure_bookmarks_loaded();
    if (s_cache_view != RN_VIEW_TXT_TOC) { rn_cache_invalidate(); s_cache_view = RN_VIEW_TXT_TOC; }
    if (!s_cache_hdr_ok && rn_ensure_ui_pool()) {
        uint32_t *dst = rn_ui_hdr_buf();
        s_rn_clip_h = hdr_h;
        rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, hdr_h, p->header_top);
        rn_gfx_rect(dst, 0, hdr_h - 1, RN_SCREEN_W, 1, p->border);
        rn_text_draw_centered(dst, 6, 0, 64, hdr_h, "‹ Back", RN_FONT_MD, false, p->header_ink);

        /* Segmented tabs: [Chapters | Marks] */
        rn_gfx_rrect(dst, 76, 10, 74, 28, 7,
                     s_toc_tab == 0 ? p->accent : p->card, 1,
                     s_toc_tab == 0 ? p->accent : p->border);
        rn_text_draw_centered(dst, 76, 10, 74, 28, "Chapters", RN_FONT_MD, s_toc_tab == 0,
                              s_toc_tab == 0 ? p->accent_ink : p->ink);

        char bmlbl[20];
        strcpy(bmlbl, "Marks");
        if (s_bm_store.count > 0) {
            strcat(bmlbl, " ");
            rn_fmt_uint(bmlbl + strlen(bmlbl), (uint32_t)s_bm_store.count);
        }
        rn_gfx_rrect(dst, 154, 10, 78, 28, 7,
                     s_toc_tab == 1 ? p->accent : p->card, 1,
                     s_toc_tab == 1 ? p->accent : p->border);
        rn_text_draw_centered(dst, 154, 10, 78, 28, bmlbl, RN_FONT_MD, s_toc_tab == 1,
                              s_toc_tab == 1 ? p->accent_ink : p->ink);
        s_rn_clip_h = RN_SCREEN_H;
        s_cache_hdr_ok = 1;
    }

    int count = (s_toc_tab == 1) ? (int)s_bm_store.count : s_txt.toc_count;
    if (count == 0) {
        rn_gfx_rect(fb, 0, hdr_h, RN_SCREEN_W, RN_SCREEN_H - hdr_h, p->bg);
        if (s_toc_tab == 1) {
            rn_text_draw_centered(fb, 16, 168, 208, 26, "No bookmarks", RN_FONT_LG, true, p->ink);
            rn_text_draw_centered(fb, 16, 198, 208, 24, "Tap center, then ribbon icon", RN_FONT_XS, false, p->muted);
        } else {
            rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 30, 180, 186, "No chapter headings", RN_FONT_MD, false, p->muted, false);
        }
    } else {
        int y = hdr_h + 6 - s_toc_scroll;
        if (y > hdr_h) rn_gfx_rect(fb, 0, hdr_h, RN_SCREEN_W, (y < RN_SCREEN_H ? y : RN_SCREEN_H) - hdr_h, p->bg);
        for (int i = 0; i < count; i++) {
            if (y + row_h > hdr_h && y < RN_SCREEN_H) {
                const uint32_t *r32 = rn_get_cached_row(i, row_h, 10);
                if (r32) rn_blit_32_clipped(fb, r32, y, row_h, hdr_h, RN_SCREEN_H);
            }
            y += row_h;
        }
        if (y < RN_SCREEN_H) {
            int fy = y < hdr_h ? hdr_h : y;
            rn_gfx_rect(fb, 0, fy, RN_SCREEN_W, RN_SCREEN_H - fy, p->bg);
        }
        rn_draw_scrollbar(fb, hdr_h, RN_SCREEN_H - hdr_h, s_toc_scroll, rn_toc_max_scroll(), p->muted);
    }
    if (s_ui_pool) rn_blit_32_clipped(fb, rn_ui_hdr_buf(), 0, hdr_h, 0, hdr_h);
}

static void rn_draw_bookmarks(uint32_t *fb)
{
    const rn_palette_t *p = rn_pal();
    const int hdr_h = RN_BM_HDR_H;
    const int row_h = RN_BM_ROW_H;
    rn_ensure_bookmarks_loaded();
    if (s_cache_view != RN_VIEW_BOOKMARKS) { rn_cache_invalidate(); s_cache_view = RN_VIEW_BOOKMARKS; }
    if (!s_cache_hdr_ok && rn_ensure_ui_pool()) {
        uint32_t *dst = rn_ui_hdr_buf();
        s_rn_clip_h = hdr_h;
        rn_gfx_rect(dst, 0, 0, RN_SCREEN_W, hdr_h, p->header_top);
        rn_gfx_rect(dst, 0, hdr_h - 1, RN_SCREEN_W, 1, p->border);
        rn_text_draw_centered(dst, 6, 0, 66, hdr_h, "‹ Back", RN_FONT_MD, false, p->header_ink);

        char ttl[24];
        strcpy(ttl, "Marks");
        if (s_bm_store.count > 0) {
            strcat(ttl, " (");
            rn_fmt_uint(ttl + strlen(ttl), (uint32_t)s_bm_store.count);
            strcat(ttl, ")");
        }
        rn_text_draw_centered(dst, 72, 0, 96, hdr_h, ttl, RN_FONT_MD, true, p->header_ink);

        if (s_bm_back == RN_VIEW_READ_COMIC || s_bm_back == RN_VIEW_READ_TXT) {
            bool is_c = (s_bm_back == RN_VIEW_READ_COMIC);
            bool cur_bm = (rn_find_cur_bookmark_for(is_c) >= 0);
            rn_gfx_rrect(dst, 172, 10, 58, 28, 7,
                         cur_bm ? p->accent : p->card, 1,
                         cur_bm ? p->accent : p->border);
            rn_text_draw_centered(dst, 172, 10, 58, 28, cur_bm ? "Saved" : "+ Add",
                                  RN_FONT_SM, true, cur_bm ? p->accent_ink : p->ink);
        }
        s_rn_clip_h = RN_SCREEN_H;
        s_cache_hdr_ok = 1;
    }

    if (s_bm_store.count == 0) {
        rn_gfx_rect(fb, 0, hdr_h, RN_SCREEN_W, RN_SCREEN_H - hdr_h, p->bg);
        rn_text_draw_centered(fb, 16, 168, 208, 26, "No bookmarks", RN_FONT_LG, true, p->ink);
        rn_text_draw_centered(fb, 16, 198, 208, 24, "Add with the ribbon icon", RN_FONT_XS, false, p->muted);
    } else {
        int y = hdr_h + 6 - s_bm_scroll;
        if (y > hdr_h) rn_gfx_rect(fb, 0, hdr_h, RN_SCREEN_W, (y < RN_SCREEN_H ? y : RN_SCREEN_H) - hdr_h, p->bg);
        for (int i = 0; i < (int)s_bm_store.count; i++) {
            if (y + row_h > hdr_h && y < RN_SCREEN_H) {
                const uint32_t *r32 = rn_get_cached_row(i, row_h, 10);
                if (r32) rn_blit_32_clipped(fb, r32, y, row_h, hdr_h, RN_SCREEN_H);
            }
            y += row_h;
        }
        if (y < RN_SCREEN_H) {
            int fy = y < hdr_h ? hdr_h : y;
            rn_gfx_rect(fb, 0, fy, RN_SCREEN_W, RN_SCREEN_H - fy, p->bg);
        }
        rn_draw_scrollbar(fb, hdr_h, RN_SCREEN_H - hdr_h, s_bm_scroll, rn_bm_max_scroll(), p->muted);
    }
    if (s_ui_pool) rn_blit_32_clipped(fb, rn_ui_hdr_buf(), 0, hdr_h, 0, hdr_h);
}

static rn_hud_model_t rn_hud_model(bool comic)
{
    int shown_page = (comic && s_pending_comic_load) ? s_pending_comic_page : s_cur_page;
    int pct = comic ? (s_page_count > 1 ? shown_page * 100 / (s_page_count - 1) : 100) :
              rn_txt_progress_pct(&s_txt);
    int page = shown_page;
    if (s_hud.scrubber_drag && !s_hud.scrubber_cancel) {
        pct = s_preview_pct;
        if (comic && s_page_count) page = (pct * (s_page_count - 1) + 50) / 100;
    }
    rn_work_t *w = &s_works[s_open_work];
    return (rn_hud_model_t){.is_comic=comic, .title=w->name, .pct=pct, .cur_page=page,
        .page_count=s_page_count, .rtl=w->rtl, .zoomed=s_zoomed, .landscape=s_landscape,
        .night=s_prefs.night, .brightness=s_prefs.brightness, .pal=rn_pal(),
        .bookmarked=(rn_find_cur_bookmark_for(comic) >= 0),
        .is_flat_comic=(w->kind == RN_KIND_COMIC_FLAT)};
}

static void rn_draw_reading_hud(uint32_t *fb, bool comic)
{
    rn_hud_model_t m = rn_hud_model(comic);
    rn_hud_draw(fb, &s_hud, &m);
}

static int rn_comic_swipe_step(int dx)
{
    bool rtl = s_works[s_open_work].rtl;
    return (dx > 0) == rtl ? 1 : -1;
}

static void rn_draw_comic_drag(uint32_t *fb)
{
    int dx = s_comic_drag_x;
    int neighbor_page = s_cur_page + rn_comic_swipe_step(dx);
    int neighbor_slot = rn_comic_slot_for(neighbor_page);
    const uint16_t *nbuf = (neighbor_slot >= 0) ? s_fit_pool[neighbor_slot] : NULL;
    if (!nbuf) dx = rn_clamp(dx / 4, -32, 32);
    int seam = dx > 0 ? dx : RN_SCREEN_W + dx;
    for (int y = 0; y < RN_SCREEN_H; y++) {
        uint32_t *dst = fb + y * RN_SCREEN_W;
        const uint16_t *cur_row = s_fit_buf + y * RN_SCREEN_W;
        const uint16_t *nb_row  = nbuf ? (nbuf + y * RN_SCREEN_W) : NULL;
        for (int x = 0; x < RN_SCREEN_W; x++) {
            int col = x - dx;
            uint16_t pixel;
            if ((unsigned)col < RN_SCREEN_W) {
                pixel = cur_row[col];
            } else if (nb_row) {
                int neighbor_x = dx > 0 ? RN_SCREEN_W - seam + x : x - seam;
                pixel = nb_row[neighbor_x];
            } else {
                dst[x] = 0xff000000u; /* Pure black overscroll matte */
                continue;
            }
            dst[x] = s_prefs.night ? rn_dim_comic_pixel(pixel) : rn_rgb565_to_xrgb(pixel);
        }
    }
}

/* Instant 0 ms rough 3x zoom preview from s_fit_buf while raw HD decodes cooperatively */
static void rn_draw_comic_zoom_preview(uint32_t *fb)
{
    for (int y = 0; y < RN_SCREEN_H; y++) {
        int py = s_pan_y + y;
        int sy = (int)(((uint32_t)(py < 0 ? 0 : py) * 26215u) >> 16);
        if (sy >= RN_SCREEN_H) sy = RN_SCREEN_H - 1;
        const uint16_t *src = s_fit_buf + sy * RN_SCREEN_W;
        uint32_t *dst = fb + y * RN_SCREEN_W;
        for (int x = 0; x < RN_SCREEN_W; x++) {
            int px = s_pan_x + x;
            int sx = (int)(((uint32_t)(px < 0 ? 0 : px) * 21846u) >> 16);
            if (sx >= RN_SCREEN_W) sx = RN_SCREEN_W - 1;
            dst[x] = s_prefs.night ? rn_dim_comic_pixel(src[sx]) : rn_rgb565_to_xrgb(src[sx]);
        }
    }
    rn_gfx_rrect(fb, 152, 10, 78, 24, 7, 0x16181D, 1, 0x3A3F4B);
    rn_text_draw_centered(fb, 152, 10, 78, 24, "Loading HD…", RN_FONT_XS, true, 0xFFFFFF);
}

/* Venera / Lab-style pure-black bottom comic footer (hidden when zoomed or HUD open) */
static void rn_draw_comic_footer(uint32_t *fb)
{
    const int fy = RN_SCREEN_H - RN_COMIC_FOOTER_H;
    uint32_t fg = s_prefs.night ? 0x8F969B : 0xBCC2C6;
    uint32_t acc = s_sys.charging ? 0x66D48A : fg;
    rn_gfx_rect(fb, 0, fy, RN_SCREEN_W, RN_COMIC_FOOTER_H, 0x000000);

    int shown_page = s_pending_comic_load ? s_pending_comic_page : s_cur_page;
    char left[28];
    left[0] = 0;
    if (s_chap_count > 1) {
        rn_fmt_uint(left, (uint32_t)(s_open_chap + 1));
        strcat(left, ":");
    }
    rn_fmt_uint(left + strlen(left), (uint32_t)(shown_page + 1));
    strcat(left, "/");
    rn_fmt_uint(left + strlen(left), (uint32_t)s_page_count);
    rn_text_draw_vcenter(fb, RN_SCREEN_W, RN_SCREEN_H, 10, fy, 104, RN_COMIC_FOOTER_H, left, RN_FONT_XS, false, fg);

    char clk[8];
    rn_fmt_2d(clk, s_sys.hour); clk[2] = ':'; rn_fmt_2d(clk + 3, s_sys.minute);
    rn_text_draw_vcenter(fb, RN_SCREEN_W, RN_SCREEN_H, 122, fy, 44, RN_COMIC_FOOTER_H, clk, RN_FONT_XS, false, fg);

    char bat[8];
    rn_fmt_uint(bat, s_sys.battery_pct); strcat(bat, "%");
    rn_text_draw_right_vcenter(fb, RN_SCREEN_W, RN_SCREEN_H, 168, fy, 40, RN_COMIC_FOOTER_H, bat, RN_FONT_XS, false, fg);
    rn_gfx_battery(fb, 212, fy + (RN_COMIC_FOOTER_H - 9) / 2, s_sys.battery_pct, s_sys.charging, fg, acc);
}

static void rn_draw_read_comic(uint32_t *fb)
{
    if (s_zoomed) {
        if (s_zoom_buf && s_zoom_ready) {
            int zw = s_zoom_w > RN_SCREEN_W ? s_zoom_w : RN_ZOOM_W;
            if (s_zoom_is_g4) {
                uint32_t pal[16];
                for (int i = 0; i < 16; i++) {
                    uint32_t v = (uint32_t)(i * 17);
                    if (s_prefs.night && v) v = (v * 218u) >> 8;
                    pal[i] = 0xff000000u | (v << 16) | (v << 8) | v;
                }
                const uint8_t *g4 = (const uint8_t *)s_zoom_buf;
                int row_bytes = zw >> 1;
                for (int y = 0; y < RN_SCREEN_H; y++) {
                    const uint8_t *r = g4 + (s_pan_y + y) * row_bytes + (s_pan_x >> 1);
                    uint32_t *dst = fb + y * RN_SCREEN_W;
                    int x = 0;
                    if (s_pan_x & 1) {
                        dst[x++] = pal[(*r++) & 15u];
                    }
                    while (x + 1 < RN_SCREEN_W) {
                        uint8_t b = *r++;
                        dst[x]     = pal[b >> 4];
                        dst[x + 1] = pal[b & 15u];
                        x += 2;
                    }
                    if (x < RN_SCREEN_W) dst[x] = pal[(*r) >> 4];
                }
            } else {
                for (int y = 0; y < RN_SCREEN_H; y++) {
                    const uint16_t *src = s_zoom_buf + (s_pan_y + y) * zw + s_pan_x;
                    uint32_t *dst = fb + y * RN_SCREEN_W;
                    for (int x = 0; x < RN_SCREEN_W; x++)
                        dst[x] = s_prefs.night ? rn_dim_comic_pixel(src[x]) : rn_rgb565_to_xrgb(src[x]);
                }
            }
        } else if (s_fit_ok && s_fit_buf) {
            rn_draw_comic_zoom_preview(fb);
            return;
        }
    } else if (s_fit_ok && s_fit_buf) {
        if (s_comic_drag_x) {
            rn_draw_comic_drag(fb);
            return;
        }
        rn_blit_565_full(fb, s_fit_buf, s_prefs.night != 0);
    } else {
        rn_gfx_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, 0x000000);
        if (!s_pending_comic_load)
            rn_text_draw_centered(fb, 20, 196, 200, 40, "Unsupported image", RN_FONT_MD, false, 0xE0E0E0);
    }

    if (s_pending_comic_load && !s_fit_ok) {
        rn_gfx_rrect(fb, 50, 194, 140, 38, 10, 0x16181D, 1, 0x3A3F4B);
        rn_text_draw_centered(fb, 50, 194, 140, 38, "Loading…", RN_FONT_MD, true, 0xFFFFFF);
        return;
    }

    /* Instant 0 ms non-blocking pill when cold-decoding a raw JPEG page on flip */
    if (s_pending_comic_load && s_fit_ok && !s_fit_stamp.size && !s_hud.open) {
        rn_gfx_rrect(fb, 66, 10, 108, 24, 12, 0x16181D, 1, 0x3A3F4B);
        rn_text_draw_centered(fb, 66, 10, 108, 24, "Decoding…", RN_FONT_XS, true, 0xFFFFFF);
    }

    if (s_hud.open) {
        rn_draw_reading_hud(fb, true);
        /* One-tap on-device chapter acceleration capsule for raw (non-.rn1) manga */
        if (!s_fit_stamp.size && !s_landscape && s_page_count > 1 && !s_chap_opt_active) {
            const rn_palette_t *p = rn_pal();
            char pill[48];
            bool all_done = (s_chap_cached_cnt >= s_page_count);
            if (all_done) {
                strcpy(pill, "✓ Sped up · ");
                rn_fmt_uint(pill + strlen(pill), (uint32_t)s_page_count);
                strcat(pill, " pages");
                rn_gfx_rrect(fb, 20, 50, 200, 28, 14, 0x18221D, 1, 0x38B86B);
                rn_text_draw_centered(fb, 20, 50, 200, 28, pill, RN_FONT_XS, true, 0x7BE09B);
            } else {
                strcpy(pill, "Speed up · cached ");
                rn_fmt_uint(pill + strlen(pill), (uint32_t)s_chap_cached_cnt);
                strcat(pill, "/");
                rn_fmt_uint(pill + strlen(pill), (uint32_t)s_page_count);
                rn_gfx_rrect(fb, 20, 50, 200, 28, 14, 0x1B1F28, 1, p->accent);
                rn_text_draw_centered(fb, 20, 50, 200, 28, pill, RN_FONT_XS, true, 0xFFFFFF);
            }
        }
    } else if (!s_zoomed && s_fit_ok) {
        if (rn_find_cur_bookmark_for(true) >= 0)
            rn_gfx_bookmark_icon(fb, RN_SCREEN_W - 14, 3, 7, 10, true, rn_pal()->accent);
        rn_draw_comic_footer(fb);
    }
}

static void rn_apply_txt_zoom_anchor(int tap_x, int tap_y, int zw, int zh)
{
    int sw = (int)s_txt_img_src_w;
    int sh = (int)s_txt_img_src_h;
    if (s_txt_img_rot && sw > 0 && sh > 0) { int t = sw; sw = sh; sh = t; }

    int fox, foy, fdw, fdh;
    int zox, zoy, zdw, zdh;
    rn_fit_rect_for_dims(sw, sh, RN_SCREEN_W, RN_TXT_IMG_H, &fox, &foy, &fdw, &fdh);
    rn_fit_rect_for_dims(sw, sh, zw, zh, &zox, &zoy, &zdw, &zdh);

    int cx = rn_clamp(tap_x - fox, 0, fdw > 1 ? fdw - 1 : 0);
    int cy = rn_clamp(tap_y - foy, 0, fdh > 1 ? fdh - 1 : 0);
    int zx = zox + (fdw > 0 ? (int)(((int64_t)cx * zdw + fdw / 2) / fdw) : 0);
    int zy = zoy + (fdh > 0 ? (int)(((int64_t)cy * zdh + fdh / 2) / fdh) : 0);

    s_pan_x = rn_clamp(zx - RN_SCREEN_W / 2, 0, zw - RN_SCREEN_W);
    s_pan_y = rn_clamp(zy - RN_SCREEN_H / 2, 0, zh - RN_SCREEN_H);
}

static void rn_toggle_txt_zoom(int tap_x, int tap_y)
{
    s_diag_zoom_toggles++;
    if (s_txt_zoomed) {
        rn_free_txt_zoom();
        s_dirty = 1;
        return;
    }
    if (!s_txt.page_img[0] || !s_txt_img_ok) return;
    rn_free_ui_pool();
    rn_free_zoom();
    s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
    if (!s_zoom_buf) {
        rn_toast_show("Low memory: no zoom");
        s_dirty = 1;
        return;
    }
    const rn_palette_t *p = rn_pal();
    uint16_t bg565 = rn_rgb565((uint8_t)(p->paper >> 16), (uint8_t)(p->paper >> 8), (uint8_t)p->paper);
    int sw = 0, sh = 0;
    if (!rn_decode_image_rgb565(s_txt.page_img, s_zoom_buf, RN_ZOOM_W, RN_ZOOM_H,
                                false, s_txt_img_rot != 0, bg565, &sw, &sh)) {
        rn_free_zoom();
        rn_toast_show("Image zoom failed");
        s_dirty = 1;
        return;
    }
    if (sw > 0 && sh > 0) {
        s_txt_img_src_w = (uint16_t)(sw <= 65535 ? sw : 65535);
        s_txt_img_src_h = (uint16_t)(sh <= 65535 ? sh : 65535);
    }
    s_zoom_w = RN_ZOOM_W;
    s_zoom_h = RN_ZOOM_H;
    s_zoom_is_g4 = 0;
    s_zoom_ready = 1;
    s_zoom_cached = 0;
    s_txt_zoomed = 1;
    rn_apply_txt_zoom_anchor(tap_x, tap_y, s_zoom_w, s_zoom_h);
    rn_hud_close(&s_hud);
    s_dirty = 1;
}

static bool rn_ensure_txt_img(const char *path, uint16_t bg565)
{
    if (s_txt_img_buf && s_txt_img_path[0] &&
        strcmp(s_txt_img_path, path) == 0 && s_txt_img_bg == bg565) {
        return s_txt_img_ok != 0;
    }
    rn_free_txt_zoom();
    rn_copy_str(s_txt_img_path, sizeof(s_txt_img_path), path);
    s_txt_img_bg = bg565;
    s_txt_img_ok = 0;
    s_txt_img_rot = 0;
    s_txt_img_src_w = 0;
    s_txt_img_src_h = 0;
    if (!s_txt_img_buf) {
        rn_free_ui_pool();
        s_txt_img_buf = (uint16_t *)rn_alloc((uint32_t)(RN_SCREEN_W * RN_TXT_IMG_H * 2u));
        if (!s_txt_img_buf) return false;
    }
    int pw = 0, ph = 0;
    bool rot = false;
    if (rn_probe_image_dims(path, &pw, &ph) && pw > 0 && ph > 0) {
        s_txt_img_src_w = (uint16_t)(pw <= 65535 ? pw : 65535);
        s_txt_img_src_h = (uint16_t)(ph <= 65535 ? ph : 65535);
        if (pw * 100 > ph * 115) rot = true;
    }
    s_txt_img_rot = rot ? 1 : 0;
    int sw = 0, sh = 0;
    if (rn_decode_image_rgb565(path, s_txt_img_buf, RN_SCREEN_W, RN_TXT_IMG_H,
                               false, rot, bg565, &sw, &sh)) {
        if (sw > 0 && sh > 0) {
            s_txt_img_src_w = (uint16_t)(sw <= 65535 ? sw : 65535);
            s_txt_img_src_h = (uint16_t)(sh <= 65535 ? sh : 65535);
        }
        s_txt_img_ok = 1;
        return true;
    }
    return false;
}

static void rn_draw_read_txt(uint32_t *fb)
{
    const rn_palette_t *p = rn_pal();
    rn_gfx_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->paper);

    if (s_txt.page_img[0]) {
        uint16_t bg565 = rn_rgb565((uint8_t)(p->paper >> 16), (uint8_t)(p->paper >> 8), (uint8_t)p->paper);
        uint32_t paper_xrgb = 0xff000000u | p->paper;
        bool night_dim = (s_prefs.night != 0);
        if (s_txt_zoomed && s_zoom_buf && s_zoom_ready && s_txt_img_bg == bg565) {
            int zw = s_zoom_w > RN_SCREEN_W ? s_zoom_w : RN_ZOOM_W;
            for (int y = 0; y < RN_SCREEN_H; y++) {
                const uint16_t *src = s_zoom_buf + (s_pan_y + y) * zw + s_pan_x;
                uint32_t *dst = fb + y * RN_SCREEN_W;
                for (int x = 0; x < RN_SCREEN_W; x++) {
                    uint16_t c = src[x];
                    if (c == bg565) dst[x] = paper_xrgb;
                    else dst[x] = night_dim ? rn_dim_comic_pixel(c) : rn_rgb565_to_xrgb(c);
                }
            }
            if (s_hud.open) rn_draw_reading_hud(fb, false);
            return;
        }
        if (rn_ensure_txt_img(s_txt.page_img, bg565)) {
            int n = RN_SCREEN_W * RN_TXT_IMG_H;
            for (int i = 0; i < n; i++) {
                uint16_t c = s_txt_img_buf[i];
                if (c == bg565) { fb[i] = paper_xrgb; continue; }
                fb[i] = night_dim ? rn_dim_comic_pixel(c) : rn_rgb565_to_xrgb(c);
            }
        } else {
            rn_gfx_rrect(fb, 34, 176, 172, 54, 10, p->card, 1, p->border);
            rn_text_draw_centered(fb, 34, 176, 172, 54, "Image file missing", RN_FONT_MD, false, p->muted);
        }
    } else {
        rn_font_size_t fsz = rn_txt_font_enum(s_prefs.font_sz);
        int step = rn_txt_line_step(s_prefs.font_sz);
        int y = 16;
        for (int i = 0; i < s_txt.line_count; i++) {
            if (s_txt.lines[i][0]) {
                bool is_h = rn_is_heading_line(s_txt.lines[i], (int)strlen(s_txt.lines[i]));
                rn_rnf_draw_line(fb, RN_SCREEN_W, RN_SCREEN_H, 14, y, RN_SCREEN_W - 28,
                                 s_txt.lines[i], fsz, is_h, p->ink);
            }
            y += step;
        }
        rn_rnf_end_frame();
    }

    int pct = rn_txt_progress_pct(&s_txt);
    char left[24];
    left[0] = 0;
    if (s_chap_count > 1) {
        rn_fmt_uint(left, (uint32_t)(s_open_chap + 1));
        strcat(left, " ch · ");
    }
    rn_fmt_uint(left + strlen(left), (uint32_t)pct);
    strcat(left, "%");

    char right[24];
    rn_fmt_2d(right, s_sys.hour); right[2] = ':'; rn_fmt_2d(right + 3, s_sys.minute);
    strcat(right, " · "); rn_fmt_uint(right + strlen(right), s_sys.battery_pct); strcat(right, "%");

    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 14, RN_SCREEN_H - 20, 100, left, RN_FONT_XS, false, p->muted, false);
    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 134, RN_SCREEN_H - 20, 96, right, RN_FONT_XS, false, p->muted, false);

    if (s_hud.open) {
        rn_draw_reading_hud(fb, false);
    } else if (rn_find_cur_bookmark_for(false) >= 0) {
        rn_gfx_bookmark_icon(fb, RN_SCREEN_W - 14, 3, 7, 10, true, p->accent);
    }
}

static bool rn_settings_has_comic(void)
{
    return s_open_work >= 0 && s_works[s_open_work].kind >= RN_KIND_COMIC_FLAT &&
           (s_settings_back == RN_VIEW_CHAPTERS || s_settings_back == RN_VIEW_READ_COMIC);
}

static void rn_change_direction(void)
{
    rn_work_t *w = &s_works[s_open_work];
    uint64_t key = rn_fnv64_str("option/rtl");
    rn_checkpoint_t old;
    uint32_t sequence = rn_checkpoint_read(w->id_hash, key, false, &old) ? old.sequence : 0;
    rn_checkpoint_t next = {.magic=RN_CHECKPOINT_MAGIC, .work=w->id_hash, .chapter=key,
                            .flags=w->rtl ? 0 : RN_RTL};
    if (rn_checkpoint_write(next, key, &sequence)) w->rtl ^= 1;
    else rn_toast_show("Rotation not saved");
    s_dirty = 1;
}

static void rn_draw_settings(uint32_t *fb)
{
    const rn_palette_t *p = rn_pal();
    rn_gfx_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);

    if (p->skeuo_header) rn_gfx_vgrad(fb, 0, 0, RN_SCREEN_W, 48, p->header_top, p->header_bot);
    else                 rn_gfx_rect(fb, 0, 0, RN_SCREEN_W, 48, p->header_top);
    rn_gfx_rect(fb, 0, 47, RN_SCREEN_W, 1, p->border);
    rn_text_draw_centered(fb, 6, 0, 66, 48, "‹ Back", RN_FONT_MD, false, p->header_ink);
    rn_text_draw_centered(fb, 74, 0, 92, 48, "Settings", RN_FONT_MD, true, p->header_ink);

    /* Card 1: Hardware Backlight Brightness with AA iOS Knob */
    rn_gfx_rrect(fb, 10, 56, 220, 62, 10, p->card, 1, p->border);
    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 63, 140, "Brightness", RN_FONT_MD, true, p->ink, false);
    char bstr[12]; rn_fmt_uint(bstr, s_prefs.brightness); strcat(bstr, "%");
    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 174, 64, 48, bstr, RN_FONT_SM, true, p->accent, false);
    rn_gfx_progress_bar(fb, 20, 94, 200, 8, s_prefs.brightness, p->border, p->accent);
    rn_gfx_knob(fb, 20 + (200 * s_prefs.brightness) / 100, 98, 10, p->border);

    /* Card 2: Themes & Day/Night */
    rn_gfx_rrect(fb, 10, 126, 220, 110, 10, p->card, 1, p->border);
    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 133, 150, "Theme", RN_FONT_MD, true, p->ink, false);
    static const char *k_tnames[4] = { "Ink", "Paper", "iOS6", "Dusk" };
    for (int i = 0; i < 4; i++) {
        int bx = 18 + i * 52;
        bool sel = (s_prefs.theme == i);
        rn_gfx_rrect(fb, bx, 158, 48, 32, 7, sel ? p->accent : p->bg, 1, sel ? p->accent : p->border);
        rn_text_draw_centered(fb, bx, 158, 48, 32, k_tnames[i], RN_FONT_MD, sel, sel ? p->accent_ink : p->ink);
    }
    for (int i = 0; i < 2; i++) {
        int bx = 18 + i * 104;
        bool sel = (s_prefs.night == i);
        rn_gfx_rrect(fb, bx, 196, 100, 32, 7, sel ? p->accent : p->bg, 1, sel ? p->accent : p->border);
        rn_text_draw_centered(fb, bx, 196, 100, 32, i ? "Night" : "Day", RN_FONT_MD, sel, sel ? p->accent_ink : p->ink);
    }

    /* Card 3: Native TXT Font Size */
    rn_gfx_rrect(fb, 10, 244, 220, 66, 10, p->card, 1, p->border);
    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 250, 160, "Text size", RN_FONT_MD, true, p->ink, false);
    static const char *k_fnames[4] = { "S", "M", "L", "XL" };
    for (int i = 0; i < 4; i++) {
        int bx = 18 + i * 52;
        bool sel = (s_prefs.font_sz == i);
        rn_gfx_rrect(fb, bx, 273, 48, 30, 7, sel ? p->accent : p->bg, 1, sel ? p->accent : p->border);
        rn_text_draw_centered(fb, bx, 273, 48, 30, k_fnames[i], RN_FONT_MD, sel, sel ? p->accent_ink : p->ink);
    }

    if (rn_settings_has_comic()) {
        rn_gfx_rrect(fb, 10, 318, 220, 44, 10, p->card, 1, p->border);
        rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 330, 154,
                     "Swipe right = next", RN_FONT_MD, false, p->ink, false);
        rn_gfx_toggle(fb, 180, 329, s_works[s_open_work].rtl, p->accent, p->border);
    } else {
        rn_gfx_rrect(fb, 10, 318, 220, 44, 10, p->card, 1, p->border);
        rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 330, 86,
                     "Novel font", RN_FONT_MD, true, p->ink, false);
        rn_text_draw_right_vcenter(fb, RN_SCREEN_W, RN_SCREEN_H, 106, 318, 98, 44,
                                   rn_active_font_name(), RN_FONT_SM, false, p->accent);
        rn_text_draw_centered(fb, 204, 318, 20, 44, "›", RN_FONT_LG, false, p->muted);
    }

    /* Card 5: On-Device Manga Auto-Cache Manager (y = 370..418) */
    rn_gfx_rrect(fb, 10, 370, 220, 48, 10, p->card, 1, p->border);
    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 376, 136, "Comic cache", RN_FONT_MD, true, p->ink, false);
    char csub[40];
    rn_fmt_uint(csub, (uint32_t)s_cache_stat_files);
    strcat(csub, " pages · ");
    uint32_t mb10 = (s_cache_stat_bytes * 10u + 524288u) / 1048576u;
    rn_fmt_uint(csub + strlen(csub), mb10 / 10u);
    strcat(csub, ".");
    rn_fmt_uint(csub + strlen(csub), mb10 % 10u);
    strcat(csub, " MB");
    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 398, 140, csub, RN_FONT_XS, false, p->muted, false);
    bool has_c = (s_cache_stat_files > 0);
    rn_gfx_rrect(fb, 166, 380, 54, 28, 7, has_c ? p->bg : p->card, 1, has_c ? p->accent : p->border);
    rn_text_draw_centered(fb, 166, 380, 54, 28, "Clear", RN_FONT_SM, has_c, has_c ? p->accent : p->muted);
}

#define RN_DEL_MODAL_X    12
#define RN_DEL_MODAL_Y   102
#define RN_DEL_MODAL_W   216
#define RN_DEL_MODAL_H   224
#define RN_DEL_BTN_Y     268
#define RN_DEL_BTN_H      42
#define RN_DEL_CAN_X      22
#define RN_DEL_CAN_W      92
#define RN_DEL_OK_X      126
#define RN_DEL_OK_W       92

static inline bool rn_pt_in_rect(int px, int py, int rx, int ry, int rw, int rh)
{
    return px >= rx && px < rx + rw && py >= ry && py < ry + rh;
}

static int rn_font_max_scroll(void)
{
    int total_rows = 1 + s_rnf_count;
    int content_h = 6 + total_rows * RN_FONT_ROW_H + 16;
    int view_h = RN_SCREEN_H - RN_FONT_HDR_H;
    return content_h > view_h ? (content_h - view_h) : 0;
}

static void rn_draw_fonts(uint32_t *fb)
{
    const rn_palette_t *p = rn_pal();
    rn_gfx_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);

    /* Scrollable font list body (y = RN_FONT_HDR_H .. RN_SCREEN_H) */
    int active_idx = rn_active_font_idx();
    int total_rows = 1 + s_rnf_count;
    int y = RN_FONT_HDR_H + 6 - s_font_scroll;
    for (int i = 0; i < total_rows; i++) {
        if (y + RN_FONT_ROW_H > RN_FONT_HDR_H && y < RN_SCREEN_H) {
            bool sel = (i == 0) ? (active_idx < 0) : (active_idx == i - 1);
            rn_gfx_rrect(fb, 10, y + 3, 220, RN_FONT_ROW_H - 6, 9, p->card, 1, sel ? p->accent : p->border);
            if (sel) rn_gfx_rect(fb, 10, y + 11, 3, RN_FONT_ROW_H - 22, p->accent);
            const char *title = (i == 0) ? "System font" : s_rnf_list[i - 1].name;
            rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 22, y + 9, 170, title, RN_FONT_MD, sel,
                         sel ? p->accent : p->ink, true);
            char sub[64];
            if (i == 0) {
                rn_copy_str(sub, sizeof(sub), "Built in, no files needed");
            } else {
                uint32_t mb10 = (s_rnf_list[i - 1].file_size * 10u + 524288u) / 1048576u;
                strcpy(sub, "Font file · ");
                rn_fmt_uint(sub + strlen(sub), mb10 / 10u);
                strcat(sub, ".");
                rn_fmt_uint(sub + strlen(sub), mb10 % 10u);
                strcat(sub, " MB");
            }
            rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 22, y + 31, 174, sub, RN_FONT_XS, false, p->muted, true);
            if (sel) {
                rn_text_draw_centered(fb, 196, y + 3, 28, RN_FONT_ROW_H - 6, "✓", RN_FONT_LG, true, p->accent);
            }
        }
        y += RN_FONT_ROW_H;
    }
    if (s_rnf_count == 0 && y + 48 < RN_SCREEN_H) {
        rn_gfx_rrect(fb, 10, y + 6, 220, 48, 9, p->card, 1, p->border);
        rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, y + 13, 200, "You can add more fonts", RN_FONT_SM, true, p->ink, false);
        rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, y + 32, 200, "Put .rnf files in /Fonts", RN_FONT_XS, false, p->muted, false);
    }
    rn_draw_scrollbar(fb, RN_FONT_HDR_H, RN_SCREEN_H - RN_FONT_HDR_H, s_font_scroll, rn_font_max_scroll(), p->muted);

    /* Top header + live typography preview card (opaque mask over scrolling rows) */
    rn_gfx_rect(fb, 0, 0, RN_SCREEN_W, RN_FONT_HDR_H, p->bg);
    if (p->skeuo_header) rn_gfx_vgrad(fb, 0, 0, RN_SCREEN_W, 48, p->header_top, p->header_bot);
    else                 rn_gfx_rect(fb, 0, 0, RN_SCREEN_W, 48, p->header_top);
    rn_gfx_rect(fb, 0, 47, RN_SCREEN_W, 1, p->border);
    rn_text_draw_centered(fb, 6, 0, 66, 48, "‹ Back", RN_FONT_MD, false, p->header_ink);
    rn_text_draw_centered(fb, 74, 0, 92, 48, "Novel font", RN_FONT_MD, true, p->header_ink);

    /* Live Preview Card (y = 54..136) rendered in the currently selected font! */
    rn_gfx_rrect(fb, 10, 54, 220, 82, 10, p->paper, 1, p->border);
    rn_text_draw(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 60, 120, "Preview", RN_FONT_XS, true, p->accent, false);
    rn_text_draw_right_vcenter(fb, RN_SCREEN_W, RN_SCREEN_H, 120, 56, 100, 18,
                               rn_active_font_name(), RN_FONT_XS, false, p->muted);
    rn_font_size_t fsz = rn_txt_font_enum(s_prefs.font_sz);
    int pstep = rn_txt_line_step(s_prefs.font_sz);
    if (pstep > 29) pstep = 29;
    rn_rnf_draw_line(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 76, 196,
                     "Read a page in your palm.", fsz, false, p->ink);
    rn_rnf_draw_line(fb, RN_SCREEN_W, RN_SCREEN_H, 20, 76 + pstep, 196,
                     "Folio 7 · 2026", fsz, false, p->muted);
    rn_rnf_end_frame();
    rn_gfx_rect(fb, 0, RN_FONT_HDR_H - 1, RN_SCREEN_W, 1, p->border);
}

static void rn_draw_all(void)
{
    uint32_t *fb = rn_fb();
    if (!fb) return;

    if (s_view == RN_VIEW_SHELF)           rn_draw_shelf(fb);
    else if (s_view == RN_VIEW_CHAPTERS)   rn_draw_chapters(fb);
    else if (s_view == RN_VIEW_READ_COMIC) rn_draw_read_comic(fb);
    else if (s_view == RN_VIEW_READ_TXT)   rn_draw_read_txt(fb);
    else if (s_view == RN_VIEW_SETTINGS)   rn_draw_settings(fb);
    else if (s_view == RN_VIEW_TXT_TOC)    rn_draw_txt_toc(fb);
    else if (s_view == RN_VIEW_BOOKMARKS)  rn_draw_bookmarks(fb);
    else if (s_view == RN_VIEW_FONTS)      rn_draw_fonts(fb);

    if (s_del_job.active) {
        const rn_palette_t *p = rn_pal();
        uint32_t dfg = rn_danger_fg(p, false);
        rn_gfx_rect_alpha(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, 0x000000, 150);
        rn_gfx_rrect(fb, 16, 146, 208, 138, 12, p->card, 1, p->border);
        rn_text_draw_centered(fb, 24, 158, 192, 26, "Deleting…", RN_FONT_LG, true, p->ink);
        rn_text_draw_centered(fb, 24, 188, 192, 22, s_del_job.label, RN_FONT_SM, true, p->muted);
        char cnt[44];
        if (s_del_job.phase == RN_DEL_PHASE_META) {
            strcpy(cnt, "Cleaning; stay connected");
        } else {
            strcpy(cnt, "Removed ");
            rn_fmt_uint(cnt + strlen(cnt), s_del_job.removed);
            strcat(cnt, ", stay connected");
        }
        rn_text_draw_centered(fb, 24, 214, 192, 20, cnt, RN_FONT_XS, false, dfg);
        rn_gfx_rrect(fb, 30, 246, 180, 8, 4, p->border, 0, 0);
        int phase = (int)((s_frame * 6u) % 240u);
        if (phase > 120) phase = 240 - phase;
        rn_gfx_rrect(fb, 30 + phase, 246, 60, 8, 4, 0xC8332B, 0, 0);
        return;
    }

    if (s_del_confirm) {
        const rn_palette_t *p = rn_pal();
        uint32_t dfg = rn_danger_fg(p, false);
        rn_gfx_rect_alpha(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, 0x000000, 145);
        rn_gfx_rrect(fb, RN_DEL_MODAL_X, RN_DEL_MODAL_Y, RN_DEL_MODAL_W, RN_DEL_MODAL_H, 12, p->card, 1, p->border);
        const char *title = s_del_job.is_work ? "Delete book?" : "Delete chapter?";
        rn_text_draw_centered(fb, 20, 114, 200, 26, title, RN_FONT_LG, true, p->ink);
        rn_text_draw_centered(fb, 20, 146, 200, 24, s_del_job.label, RN_FONT_MD, true, dfg);
        rn_gfx_rect(fb, 24, 178, 192, 1, p->border);
        if (s_del_job.is_work) {
            rn_text_draw_centered(fb, 20, 188, 200, 22, "Permanently removes this book", RN_FONT_XS, false, p->muted);
            rn_text_draw_centered(fb, 20, 212, 200, 22, "Also progress, marks, cover", RN_FONT_XS, false, p->muted);
        } else {
            rn_text_draw_centered(fb, 20, 188, 200, 22, "Permanently removes chapter", RN_FONT_XS, false, p->muted);
            rn_text_draw_centered(fb, 20, 212, 200, 22, "Other chapters are kept", RN_FONT_XS, false, p->muted);
        }
        rn_text_draw_centered(fb, 20, 236, 200, 20, "This cannot be undone", RN_FONT_XS, true, dfg);
        rn_gfx_rrect(fb, RN_DEL_CAN_X, RN_DEL_BTN_Y, RN_DEL_CAN_W, RN_DEL_BTN_H, 8, p->bg, 1, p->border);
        rn_text_draw_centered(fb, RN_DEL_CAN_X, RN_DEL_BTN_Y, RN_DEL_CAN_W, RN_DEL_BTN_H, "Cancel", RN_FONT_MD, false, p->ink);
        rn_gfx_rrect(fb, RN_DEL_OK_X, RN_DEL_BTN_Y, RN_DEL_OK_W, RN_DEL_BTN_H, 8, 0xC8332B, 0, 0);
        rn_text_draw_centered(fb, RN_DEL_OK_X, RN_DEL_BTN_Y, RN_DEL_OK_W, RN_DEL_BTN_H, "Delete", RN_FONT_MD, true, 0xFFFFFF);
        return;
    }

    if (s_chap_opt_active) {
        const rn_palette_t *p = rn_pal();
        rn_gfx_rect_alpha(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, 0x000000, 140);
        rn_gfx_rrect(fb, 16, 134, 208, 158, 12, p->card, 1, p->border);
        rn_text_draw_centered(fb, 24, 144, 192, 26, "Speeding up chapter", RN_FONT_LG, true, p->ink);
        char prog[36];
        strcpy(prog, "Done ");
        rn_fmt_uint(prog + strlen(prog), (uint32_t)s_chap_opt_done);
        strcat(prog, " / ");
        rn_fmt_uint(prog + strlen(prog), (uint32_t)s_page_count);
        strcat(prog, " pages");
        rn_text_draw_centered(fb, 24, 174, 192, 22, prog, RN_FONT_SM, true, p->accent);
        int pct = (s_page_count > 0) ? (s_chap_opt_done * 100) / s_page_count : 100;
        rn_gfx_progress_bar(fb, 30, 204, 180, 8, pct, p->border, p->accent);
        rn_text_draw_centered(fb, 24, 218, 192, 18, "Faster paging and zoom after", RN_FONT_XS, false, p->muted);
        rn_gfx_rrect(fb, 66, 246, 108, 34, 8, p->bg, 1, p->border);
        rn_text_draw_centered(fb, 66, 246, 108, 34, "Cancel", RN_FONT_MD, true, p->ink);
        return;
    }

    if (s_chap_jump_open && s_view == RN_VIEW_CHAPTERS && s_chap_count > 0) {
        const rn_palette_t *p = rn_pal();
        int idx = rn_clamp(s_chap_jump_idx, 0, s_chap_count - 1);
        rn_gfx_rect_alpha(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, 0x000000, 135);
        rn_gfx_rrect(fb, 12, 106, 216, 222, 12, p->card, 1, p->border);
        rn_text_draw_centered(fb, 20, 114, 200, 24, "Jump to chapter", RN_FONT_LG, true, p->ink);
        char pos_s[28];
        rn_fmt_uint(pos_s, (uint32_t)(idx + 1));
        strcat(pos_s, " / ");
        rn_fmt_uint(pos_s + strlen(pos_s), (uint32_t)s_chap_count);
        rn_text_draw_centered(fb, 20, 140, 200, 20, pos_s, RN_FONT_SM, true, p->accent);
        rn_text_draw_centered(fb, 20, 162, 200, 22, s_chapters[idx].name, RN_FONT_MD, false, p->ink);
        int pct = (s_chap_count > 1) ? (idx * 100) / (s_chap_count - 1) : 100;
        rn_gfx_progress_bar(fb, 26, 200, 188, 7, pct, p->border, p->accent);
        rn_gfx_knob(fb, 26 + (188 * pct) / 100, 203, 9, p->border);
        static const char *k_steps[4] = { "-10", "-1", "+1", "+10" };
        for (int i = 0; i < 4; i++) {
            int bx = 22 + i * 50;
            rn_gfx_rrect(fb, bx, 230, 46, 32, 7, p->bg, 1, p->border);
            rn_text_draw_centered(fb, bx, 230, 46, 32, k_steps[i], RN_FONT_SM, true, p->ink);
        }
        rn_gfx_rrect(fb, 22, 276, 92, 38, 8, p->bg, 1, p->border);
        rn_text_draw_centered(fb, 22, 276, 92, 38, "Cancel", RN_FONT_MD, false, p->ink);
        rn_gfx_rrect(fb, 126, 276, 92, 38, 8, p->accent, 0, 0);
        rn_text_draw_centered(fb, 126, 276, 92, 38, "Go", RN_FONT_MD, true, p->accent_ink);
        return;
    }

    if (s_boundary) {
        const rn_palette_t *p = rn_pal();
        int next = s_open_chap + s_boundary;
        bool available = next >= 0 && next < s_chap_count;
        rn_gfx_rrect(fb, 8, 147, 224, 136, 10, p->card, 1, p->border);
        rn_text_draw_centered(fb, 12, 157, 216, 50, s_boundary > 0 ? "End of chapter" : "Start of chapter", RN_FONT_LG, true, p->ink);
        rn_gfx_rrect(fb, 16, 217, 98, 46, 7, p->bg, 1, p->border);
        rn_text_draw_centered(fb, 16, 217, 98, 46, "Stay", RN_FONT_MD, false, p->ink);
        rn_gfx_rrect(fb, 126, 217, 98, 46, 7, p->accent, 0, 0);
        rn_text_draw_centered(fb, 126, 217, 98, 46, available ? (s_boundary > 0 ? "Next" : "Previous") : "To shelf",
                              RN_FONT_MD, true, p->accent_ink);
        return;
    }
    if (s_toast[0] && rn_uptime_ms() < s_toast_until) {
        rn_gfx_rrect(fb, 20, 194, 200, 38, 10, 0x16181D, 1, 0x3A3F4B);
        rn_text_draw_centered(fb, 24, 194, 192, 38, s_toast, RN_FONT_MD, true, 0xFFFFFF);
    }
}

/* =========================================================================
 * INPUT & TOUCH-FIRST ARBITRATION
 * ========================================================================= */
static int rn_shelf_max_scroll(void)
{
    int content_h = 6 + ((!s_shelf_manage && s_recent_work >= 0) ? (RN_SHELF_HERO_H + 6) : 0) + s_work_count * RN_SHELF_ROW_H + 14;
    int view_h = RN_SCREEN_H - RN_SHELF_HDR_H - RN_SHELF_BOT_H;
    return content_h > view_h ? (content_h - view_h) : 0;
}

static int rn_chap_max_scroll(void)
{
    int content_h = 6 + s_chap_count * RN_CHAP_ROW_H + 14;
    int view_h = RN_SCREEN_H - RN_CHAP_HDR_H - RN_CHAP_BOT_H;
    return content_h > view_h ? (content_h - view_h) : 0;
}

static int rn_bm_max_scroll(void)
{
    int content_h = 6 + (int)s_bm_store.count * RN_BM_ROW_H + 14;
    int view_h = RN_SCREEN_H - RN_BM_HDR_H;
    return content_h > view_h ? (content_h - view_h) : 0;
}

static int rn_toc_max_scroll(void)
{
    int count = (s_toc_tab == 1) ? (int)s_bm_store.count : s_txt.toc_count;
    int row_h = (s_toc_tab == 1) ? RN_BM_ROW_H : RN_TOC_ROW_H;
    int content_h = 6 + count * row_h + 14;
    int view_h = RN_SCREEN_H - RN_TOC_HDR_H;
    return content_h > view_h ? (content_h - view_h) : 0;
}

static void rn_hud_dispatch(rn_hud_action_t action, int pct)
{
    bool comic = s_view == RN_VIEW_READ_COMIC;
    rn_work_t *w = &s_works[s_open_work];
    switch (action) {
    case RN_HUD_ACT_NONE: return;
    case RN_HUD_ACT_SCRUB_PREVIEW:
        s_preview_pct = pct;
        break;
    case RN_HUD_ACT_SCRUB_CANCEL:
        /* Restored cleanly without disk read or progress write! */
        break;
    case RN_HUD_ACT_SCRUB_COMMIT:
        if (comic && s_page_count) {
            int pg = (pct * (s_page_count - 1) + 50) / 100;
            if (pg != s_cur_page) {
                s_diag_turns_committed++;
                rn_load_comic_page(pg);
                s_save_urgent = 1;
            }
        } else if (!comic) {
            rn_free_txt_zoom();
            if (rn_txt_seek_pct(&s_txt, pct, s_prefs.font_sz, RN_SCREEN_W - 28, RN_SCREEN_H - 46)) {
                rn_persist_reading();
                s_save_urgent = 1;
            }
        }
        break;
    case RN_HUD_ACT_STEP_PREV:
        if (comic) rn_comic_step_page(-1);
        else       rn_txt_step_page(-1);
        break;
    case RN_HUD_ACT_STEP_NEXT:
        if (comic) rn_comic_step_page(1);
        else       rn_txt_step_page(1);
        break;
    case RN_HUD_ACT_BOOKMARK_TOGGLE:
        rn_toggle_current_bookmark(comic);
        break;
    case RN_HUD_ACT_BACK: case RN_HUD_ACT_TOC:
        if (s_save_pending) s_save_urgent = 1;
        rn_free_txt_zoom();
        rn_opt_buf_free();
        rn_release_comic_pools();
        rn_hud_close(&s_hud); rn_cache_invalidate();
        if (w->kind == RN_KIND_COMIC_DIRS || w->kind == RN_KIND_TXT_DIR) s_view = RN_VIEW_CHAPTERS;
        else if (!comic && action == RN_HUD_ACT_TOC) { s_view = RN_VIEW_TXT_TOC; s_toc_tab = 0; s_toc_scroll = 0; }
        else if (comic && w->kind == RN_KIND_COMIC_FLAT && action == RN_HUD_ACT_TOC) {
            s_bm_back = RN_VIEW_READ_COMIC; s_bm_scroll = 0; s_view = RN_VIEW_BOOKMARKS;
        } else s_view = RN_VIEW_SHELF;
        break;
    case RN_HUD_ACT_COMIC_RTL: rn_change_direction(); break;
    case RN_HUD_ACT_COMIC_ZOOM:
        rn_toggle_comic_zoom(RN_SCREEN_W / 2, RN_SCREEN_H / 2); rn_persist_reading(); s_save_urgent = 1; break;
    case RN_HUD_ACT_COMIC_ROTATE:
        s_landscape ^= 1; rn_prefetch_invalidate(); rn_load_comic_page(s_cur_page); break;
    case RN_HUD_ACT_TXT_FONT_STEP:
        s_prefs.font_sz = (s_prefs.font_sz + 1) % 4;
        rn_prefs_save(&s_prefs); rn_relayout_txt(s_txt.cur_off); break;
    case RN_HUD_ACT_TXT_NIGHT: s_prefs.night ^= 1; rn_cache_invalidate(); rn_prefs_save(&s_prefs); break;
    case RN_HUD_ACT_TXT_THEME_STEP:
        s_prefs.theme = (s_prefs.theme + 1) % 4; rn_cache_invalidate(); rn_prefs_save(&s_prefs); break;
    case RN_HUD_ACT_OPEN_SETTINGS:
        if (s_save_pending) s_save_urgent = 1;
        rn_hud_close(&s_hud); rn_open_settings(s_view); break;
    default: break;
    }
    s_dirty = 1;
}

static void rn_toggle_hud(void)
{
    s_diag_hud_toggles++;
    if (s_hud.open) {
        rn_hud_close(&s_hud);
    } else {
        rn_opt_buf_free();
        rn_hud_open(&s_hud);
        if (s_view == RN_VIEW_READ_COMIC && !s_fit_stamp.size && !s_landscape)
            rn_refresh_chap_rnf_count();
        if (s_save_pending) s_save_urgent = 1;
    }
    s_dirty = 1;
}

/* Only narrow middle-side thumb strips (14.8% area, unzoomed, HUD closed)
 * trigger immediate 0 ms comic edge page-turns; ALL 4 corners (top/bottom 120 px
 * bands across full width) + wide 160 px center ALWAYS support double-tap zoom! */
static inline bool rn_is_comic_edge_zone(int x, int y)
{
    return !s_zoomed && !s_hud.open &&
           y >= RN_COMIC_EDGE_Y0 && y < RN_COMIC_EDGE_Y1 &&
           (x < RN_COMIC_EDGE_W || x >= RN_SCREEN_W - RN_COMIC_EDGE_W);
}

static inline bool rn_is_txt_img_body(int y)
{
    return s_view == RN_VIEW_READ_TXT && s_txt.page_img[0] != 0 && s_txt_img_ok &&
           !s_boundary && !rn_hud_hits_panel(&s_hud, y);
}

static inline bool rn_is_txt_img_edge_zone(int x, int y)
{
    return !s_txt_zoomed && !s_hud.open &&
           y >= RN_COMIC_EDGE_Y0 && y < RN_COMIC_EDGE_Y1 &&
           (x < RN_COMIC_EDGE_W || x >= RN_SCREEN_W - RN_COMIC_EDGE_W);
}

static void rn_handle_tap(int x, int y)
{
    if (s_boundary) {
        if (y < 217 || y >= 263) return;
        int dir = s_boundary, next = s_open_chap + dir;
        if (x >= 16 && x < 114) s_boundary = 0;
        else if (x >= 126 && x < 224) {
            s_boundary = 0;
            if (s_save_pending) s_save_urgent = 1;
            if (next < 0 || next >= s_chap_count) {
                rn_opt_buf_free(); rn_release_comic_pools(); s_view = RN_VIEW_SHELF; rn_cache_invalidate();
            } else if (s_view == RN_VIEW_READ_COMIC) rn_open_comic_chapter(next, dir > 0 ? 0 : 9999);
            else {
                s_open_chap = next;
                rn_read_chapter(&s_works[s_open_work], &s_chapters[next]);
                rn_open_txt_path(s_chapters[next].path, dir > 0 ? 0 : UINT32_MAX);
            }
        }
        s_dirty = 1; return;
    }

    if (s_view == RN_VIEW_SETTINGS) {
        if (y < 48) {
            s_view = s_settings_back;
            rn_cache_invalidate();
            if (s_view == RN_VIEW_READ_TXT) rn_relayout_txt(s_txt.cur_off);
            s_dirty = 1;
            return;
        }
        if (y >= 78 && y <= 118) {
            s_prefs.brightness = (uint8_t)rn_clamp((x - 20) * 100 / 200, 10, 100);
            rn_set_brightness(s_prefs.brightness);
            rn_prefs_save(&s_prefs);
            s_dirty = 1;
            return;
        }
        if (y >= 153 && y <= 192) {
            s_prefs.theme = (uint8_t)rn_clamp((x - 18) / 52, 0, 3);
            rn_cache_invalidate();
            rn_prefs_save(&s_prefs);
            s_dirty = 1;
            return;
        }
        if (y >= 193 && y <= 234) {
            s_prefs.night = (x >= 120) ? 1 : 0;
            rn_cache_invalidate();
            rn_prefs_save(&s_prefs);
            s_dirty = 1;
            return;
        }
        if (y >= 268 && y <= 308) {
            s_prefs.font_sz = (uint8_t)rn_clamp((x - 18) / 52, 0, 3);
            rn_prefs_save(&s_prefs);
            s_dirty = 1;
            return;
        }
        if (y >= 318 && y < 362) {
            if (rn_settings_has_comic()) {
                rn_change_direction();
            } else {
                rn_free_txt_zoom();
                rn_sync_active_font();
                s_font_scroll = 0;
                s_scroll_vel = 0;
                s_scroll_frac = 0;
                s_view = RN_VIEW_FONTS;
            }
            s_dirty = 1;
            return;
        }
        if (y >= 370 && y <= 420 && x >= 156 && s_cache_stat_files > 0) {
            rn_auto_cache_clear();
            memset(s_chap_rnf_known, 0, sizeof(s_chap_rnf_known));
            memset(s_chap_rnz_known, 0, sizeof(s_chap_rnz_known));
            s_zoom_cached = 0;
            for (int i = 0; i < RN_FIT_SLOTS; i++) {
                if (!s_slot_stamp[i].size) s_slot_cached[i] = 0;
            }
            s_chap_cached_cnt = 0;
            rn_auto_cache_stats(&s_cache_stat_files, &s_cache_stat_bytes);
            rn_toast_show("Comic cache cleared");
            s_dirty = 1;
            return;
        }
        return;
    }

    if (s_view == RN_VIEW_FONTS) {
        if (y < 48) {
            s_view = RN_VIEW_SETTINGS;
            s_scroll_vel = 0;
            s_scroll_frac = 0;
            s_dirty = 1;
            return;
        }
        if (y >= RN_FONT_HDR_H) {
            int cy = y - RN_FONT_HDR_H + s_font_scroll - 6;
            if (cy >= 0) {
                int idx = cy / RN_FONT_ROW_H;
                if (idx >= 0 && idx < 1 + s_rnf_count) {
                    uint16_t tag = (idx == 0) ? 0u : s_rnf_list[idx - 1].tag;
                    rn_prefs_set_font_tag(&s_prefs, tag);
                    rn_prefs_save(&s_prefs);
                    rn_sync_active_font();
                    if (s_settings_back == RN_VIEW_READ_TXT && s_txt.file_size > 0) {
                        rn_txt_resume_offset(&s_txt, s_txt.cur_off, s_prefs.font_sz,
                                             RN_SCREEN_W - 28, RN_SCREEN_H - 46);
                        rn_persist_reading();
                    }
                    s_dirty = 1;
                }
            }
        }
        return;
    }

    if (s_view == RN_VIEW_SHELF) {
        if (y < RN_SHELF_HDR_H && x >= 164) {
            rn_open_settings(RN_VIEW_SHELF);
            return;
        }
        if (y >= RN_SCREEN_H - RN_SHELF_BOT_H) {
            if (s_work_count > 0 && x >= 164) {
                s_shelf_manage ^= 1;
                s_shelf_scroll = rn_clamp(s_shelf_scroll, 0, rn_shelf_max_scroll());
                s_scroll_vel = 0;
                s_scroll_frac = 0;
                rn_cache_invalidate();
                s_dirty = 1;
            }
            return;
        }
        if (y < RN_SHELF_HDR_H || s_work_count == 0) return;
        int cy = y - RN_SHELF_HDR_H + s_shelf_scroll - 6;
        if (!s_shelf_manage && s_recent_work >= 0) {
            if (cy >= 0 && cy < RN_SHELF_HERO_H) { rn_open_work(s_recent_work, true); return; }
            cy -= (RN_SHELF_HERO_H + 6);
        }
        if (cy >= 0) {
            int idx = cy / RN_SHELF_ROW_H;
            if (idx >= 0 && idx < s_work_count) {
                if (s_shelf_manage) {
                    if (x >= 164) rn_del_prepare_work(idx);
                } else {
                    rn_open_work(idx, false);
                }
            }
        }
        return;
    }

    if (s_view == RN_VIEW_CHAPTERS) {
        if (y < RN_SHELF_HDR_H) {
            if (x < 84) {
                s_view = RN_VIEW_SHELF;
                s_chap_jump_open = 0;
                s_chap_manage = 0;
                rn_cache_invalidate();
                s_dirty = 1;
            } else if (x >= 164) {
                rn_open_settings(RN_VIEW_CHAPTERS);
            }
            return;
        }
        if (y < RN_CHAP_HDR_H) {
            if (s_chap_manage) {
                s_chap_manage = 0;
                rn_cache_invalidate();
                s_dirty = 1;
            } else if (s_open_work >= 0) {
                rn_open_work(s_open_work, true);
            }
            return;
        }
        if (y >= RN_SCREEN_H - RN_CHAP_BOT_H) {
            bool hit_manage = (s_chap_count > 6) ? (x >= 64 && x < 114) : (x >= 104 && x < 163);
            if (hit_manage && s_chap_count > 0) {
                s_chap_manage ^= 1;
                s_chap_jump_open = 0;
                s_scroll_vel = 0;
                s_scroll_frac = 0;
                rn_cache_invalidate();
                s_dirty = 1;
            } else if (s_chap_count > 6 && x >= 174) {
                s_chap_manage = 0;
                s_chap_jump_open = 1;
                s_chap_jump_drag = 0;
                s_chap_jump_idx = rn_clamp(s_chap_scroll / RN_CHAP_ROW_H, 0, s_chap_count - 1);
                s_scroll_vel = 0;
                s_scroll_frac = 0;
                rn_cache_invalidate();
                s_dirty = 1;
            } else if ((s_chap_count > 6 && x >= 114 && x < 174) ||
                       (s_chap_count <= 6 && x >= 163)) {
                s_chap_manage = 0;
                rn_ensure_bookmarks_loaded();
                s_bm_back = RN_VIEW_CHAPTERS;
                s_bm_scroll = 0;
                s_scroll_vel = 0;
                s_scroll_frac = 0;
                s_view = RN_VIEW_BOOKMARKS;
                rn_cache_invalidate();
                s_dirty = 1;
            }
            return;
        }
        int cy = y - RN_CHAP_HDR_H + s_chap_scroll - 6;
        if (cy >= 0) {
            int idx = cy / RN_CHAP_ROW_H;
            if (idx >= 0 && idx < s_chap_count) {
                if (s_chap_manage) {
                    if (x >= 164) rn_del_prepare_chap(idx);
                } else if (s_open_work >= 0 && s_works[s_open_work].kind == RN_KIND_TXT_DIR) {
                    s_open_chap = idx;
                    rn_read_chapter(&s_works[s_open_work], &s_chapters[idx]);
                    rn_open_txt_path(s_chapters[idx].path, s_chapters[idx].saved_pos);
                } else {
                    rn_open_comic_chapter(idx, -1);
                }
            }
        }
        return;
    }

    if (s_view == RN_VIEW_TXT_TOC) {
        if (y < RN_TOC_HDR_H) {
            if (x < 72) {
                rn_free_ui_pool();
                s_view = RN_VIEW_READ_TXT;
                s_dirty = 1;
            } else if (x < 154) {
                if (s_toc_tab != 0) {
                    s_toc_tab = 0;
                    s_toc_scroll = 0;
                    s_scroll_vel = 0;
                    s_scroll_frac = 0;
                    rn_cache_invalidate();
                    s_dirty = 1;
                }
            } else {
                if (s_toc_tab != 1) {
                    s_toc_tab = 1;
                    s_toc_scroll = 0;
                    s_scroll_vel = 0;
                    s_scroll_frac = 0;
                    rn_cache_invalidate();
                    s_dirty = 1;
                }
            }
            return;
        }
        if (s_toc_tab == 1) {
            int idx = (y - RN_TOC_HDR_H + s_toc_scroll - 6) / RN_BM_ROW_H;
            if (idx >= 0 && idx < (int)s_bm_store.count) {
                if (x >= 194) rn_delete_bookmark_at(idx);
                else          rn_jump_to_bookmark(idx);
            }
            return;
        }
        int idx = (y - RN_TOC_HDR_H + s_toc_scroll - 6) / RN_TOC_ROW_H;
        if (idx >= 0 && idx < s_txt.toc_count) {
            rn_free_ui_pool();
            s_view = RN_VIEW_READ_TXT;
            rn_hud_close(&s_hud);
            rn_relayout_txt(s_txt.toc[idx].byte_off);
        }
        return;
    }

    if (s_view == RN_VIEW_BOOKMARKS) {
        if (y < RN_BM_HDR_H) {
            if (x < 74) {
                s_scroll_vel = 0;
                s_scroll_frac = 0;
                if (s_bm_back == RN_VIEW_READ_COMIC) {
                    rn_open_comic_chapter(s_open_chap, s_cur_page);
                } else if (s_bm_back == RN_VIEW_READ_TXT) {
                    rn_free_ui_pool();
                    s_view = RN_VIEW_READ_TXT;
                    s_dirty = 1;
                } else {
                    s_view = RN_VIEW_CHAPTERS;
                    rn_cache_invalidate();
                    s_dirty = 1;
                }
            } else if (x >= 168 && (s_bm_back == RN_VIEW_READ_COMIC || s_bm_back == RN_VIEW_READ_TXT)) {
                rn_toggle_current_bookmark(s_bm_back == RN_VIEW_READ_COMIC);
            }
            return;
        }
        int idx = (y - RN_BM_HDR_H + s_bm_scroll - 6) / RN_BM_ROW_H;
        if (idx >= 0 && idx < (int)s_bm_store.count) {
            if (x >= 194) rn_delete_bookmark_at(idx);
            else          rn_jump_to_bookmark(idx);
        }
        return;
    }

    /* Reading view taps (HUD panels + raw chapter-opt capsule handled here) */
    bool is_comic = (s_view == RN_VIEW_READ_COMIC);
    if (is_comic && s_hud.open && !s_fit_stamp.size && !s_landscape && s_page_count > 1 &&
        y >= 46 && y <= 82 && x >= 16 && x <= 224) {
        rn_start_chapter_opt();
        return;
    }
    if (s_hud.open && rn_hud_hits_panel(&s_hud, y)) {
        rn_hud_model_t m = rn_hud_model(is_comic);
        int pct = 0;
        rn_hud_action_t action = rn_hud_handle_tap(&s_hud, &m, x, y, &pct);
        rn_hud_dispatch(action, pct);
        return;
    }

    if (!is_comic) {
        if (s_txt.page_img[0] && s_txt_img_ok) {
            if (rn_is_txt_img_edge_zone(x, y)) {
                rn_txt_step_page(x < RN_SCREEN_W / 2 ? -1 : 1);
            } else {
                rn_toggle_hud();
            }
            return;
        }
        /* Plain TXT has no zoom: center toggles HUD immediately (0 ms), generous 68 px edges turn page! */
        if (x >= RN_TXT_EDGE_W && x < RN_SCREEN_W - RN_TXT_EDGE_W) {
            rn_toggle_hud();
        } else {
            if (s_hud.open) rn_hud_close(&s_hud);
            rn_txt_step_page(x < RN_TXT_EDGE_W ? -1 : 1);
        }
        return;
    }

    /* Comic tap: middle-side thumb strips turn immediately; corners & center toggle HUD / zoom */
    if (rn_is_comic_edge_zone(x, y)) {
        int rtl = (s_open_work >= 0 && s_works[s_open_work].rtl) ? 1 : 0;
        int dir = (x < RN_SCREEN_W / 2) ? (rtl ? 1 : -1) : (rtl ? -1 : 1);
        rn_comic_step_page(dir);
    } else {
        rn_toggle_hud();
    }
}

/* =========================================================================
 * PUBLIC ENTRY POINTS (hb_raw_init / hb_raw_frame / resident prepare_unload)
 * ========================================================================= */
static void rn_free_all_heap(bool flush_progress)
{
    if (flush_progress && s_work_count > 0) {
        int budget = RN_PENDING_CAP;
        while (s_save_pending && budget-- > 0) {
            if (!rn_flush_progress()) break;
        }
    }
    if (s_jpg_job) {
        rn_jpg_job_cancel();
        rn_free(s_jpg_job);
        s_jpg_job = 0;
    }
    if (s_zoom_buf)     { rn_free(s_zoom_buf);     s_zoom_buf     = 0; }
    if (s_opt_buf)      { rn_free(s_opt_buf);      s_opt_buf      = 0; }
    if (s_opt_zoom_buf) { rn_free(s_opt_zoom_buf); s_opt_zoom_buf = 0; }
    if (s_opt_gray_buf) { rn_free(s_opt_gray_buf); s_opt_gray_buf = 0; }
    for (int i = 0; i < RN_FIT_SLOTS; i++) {
        if (s_fit_pool[i]) { rn_free(s_fit_pool[i]); s_fit_pool[i] = 0; }
    }
    if (s_ui_pool)      { rn_free(s_ui_pool);      s_ui_pool      = 0; }
    if (s_txt_img_buf)  { rn_free(s_txt_img_buf);  s_txt_img_buf  = 0; }
    s_txt_img_path[0] = 0;
    s_txt_img_ok = 0;
    s_txt_img_rot = 0;
    s_txt_img_src_w = 0;
    s_txt_img_src_h = 0;
    s_txt_zoomed = 0;
    rn_rnf_unload();
    if (s_relaunch_toc) { rn_free(s_relaunch_toc); s_relaunch_toc = 0; }
    s_txt.toc = 0;
    s_fit_buf = 0;
    s_prefetch_buf = 0;
    s_fit_ok = 0;
    s_zoomed = 0;
    s_zoom_ready = 0;
    s_zoom_cached = 0;
    s_zoom_is_g4 = 0;
    s_chap_opt_active = 0;
    s_del_confirm = 0;
    s_del_job.active = 0;
    s_warm_page = -1;
}

/* Called by NanoApps ABI 2 silver_resident before unloading Reader Next's arena
 * (Home refresh or switching to Screenshot / another app): flushes pending progress
 * and frees 100% of OS heap buffers so ZERO bytes leak across app launches! */
static int rn_prepare_unload(void)
{
    rn_free_all_heap(true);
    return 1;
}

void rn_app_init(int w, int h)
{
    (void)w; (void)h;
    rn_free_all_heap(false);

    /* Complete real first frame directly in hb_raw_init() (lazy fonts + shallow
     * /Books scan + cached .rnt thumbs only -> zero white splash & instant launch!) */
    rn_text_init();
    rn_prefs_load(&s_prefs);
    rn_ensure_ui_pool();
    rn_thumb_invalidate_all();
    rn_cache_invalidate();
    rn_prefetch_invalidate();

    rn_hud_close(&s_hud);
    s_boundary = s_prev_down = s_restore_zoom = 0;
    s_moved = s_swipe_axis = s_comic_drag_x = 0;
    s_pending_tap = s_second_tap = s_pending_comic_load = s_pending_zoom_load = 0;
    s_zoomed = s_zoom_ready = s_zoom_cached = s_zoom_is_g4 = s_preempt_valid = 0;
    s_zoom_w = RN_ZOOM_W;
    s_zoom_h = RN_ZOOM_H;
    s_chap_opt_active = s_chap_jump_open = s_chap_jump_drag = 0;
    s_shelf_manage = s_chap_manage = s_del_confirm = 0;
    memset(&s_del_job, 0, sizeof(s_del_job));
    s_warm_page = -1;
    s_scroll_vel = s_scroll_frac = s_drag_vel16 = 0;
    s_bm_scroll = 0;
    s_toc_tab = 0;
    s_bm_work_id = 0;
    s_bm_back = RN_VIEW_SHELF;
    memset(&s_bm_store, 0, sizeof(s_bm_store));
    s_save_pending = s_save_failed = s_save_urgent = 0;
    memset(&s_last_saved, 0, sizeof(s_last_saved));
    memset(s_chap_stamps, 0, sizeof(s_chap_stamps));
    memset(s_chap_rnf_known, 0, sizeof(s_chap_rnf_known));
    memset(s_chap_rnz_known, 0, sizeof(s_chap_rnz_known));
    s_open_work = -1;
    s_open_chap = 0;
    s_view = RN_VIEW_SHELF;

    rn_copy_str(s_lib_root, sizeof(s_lib_root), "/Books");
    s_work_count = rn_library_scan("/Books", s_works, RN_MAX_WORKS);
    if (s_work_count == 0) {
        int alt = rn_library_scan("/Data/Reader", s_works, RN_MAX_WORKS);
        if (alt > 0) {
            rn_copy_str(s_lib_root, sizeof(s_lib_root), "/Data/Reader");
            s_work_count = alt;
        }
    }
    rn_ensure_state_dirs();
    rn_rnf_scan_dir();
    s_recent_work = rn_find_recent_work();
    rn_preload_cached_thumbs();

    rn_sys_status(&s_sys);
    s_last_status_ms = rn_uptime_ms();
    s_last_input_ms = s_last_status_ms;
    s_boot_stage = 2;

    rn_register_prepare_unload(rn_prepare_unload);
    rn_draw_all();
    s_dirty = 0;
}

static bool rn_is_list_body(int y)
{
    if (s_view == RN_VIEW_SHELF)     return y >= RN_SHELF_HDR_H && y < RN_SCREEN_H - RN_SHELF_BOT_H;
    if (s_view == RN_VIEW_CHAPTERS)  return y >= RN_CHAP_HDR_H  && y < RN_SCREEN_H - RN_CHAP_BOT_H;
    if (s_view == RN_VIEW_TXT_TOC)   return y >= RN_TOC_HDR_H;
    if (s_view == RN_VIEW_BOOKMARKS) return y >= RN_BM_HDR_H;
    if (s_view == RN_VIEW_FONTS)     return y >= RN_FONT_HDR_H;
    return false;
}

static bool rn_is_header_zone(int y)
{
    if (s_view == RN_VIEW_SHELF)     return y < RN_SHELF_HDR_H;
    if (s_view == RN_VIEW_CHAPTERS)  return y < RN_CHAP_HDR_H;
    if (s_view == RN_VIEW_TXT_TOC)   return y < RN_TOC_HDR_H;
    if (s_view == RN_VIEW_BOOKMARKS) return y < RN_BM_HDR_H;
    if (s_view == RN_VIEW_SETTINGS)  return y < 48;
    if (s_view == RN_VIEW_FONTS)     return y < 48;
    return false;
}

void rn_app_frame(int touch_x, int touch_y, int down)
{
    s_frame++;
    uint32_t now = rn_uptime_ms();
    int x = rn_clamp(touch_x, 0, RN_SCREEN_W - 1);
    int y = rn_clamp(touch_y, 0, RN_SCREEN_H - 1);

    if (s_long_name_skipped) { s_long_name_skipped = 0; rn_toast_show("Filename too long"); }
    if (s_toast[0] && now >= s_toast_until) { s_toast[0] = 0; s_dirty = 1; }

    /* =====================================================================
     * STEP 1: TOUCH-FIRST INPUT & GESTURE ARBITRATION (NEVER blocked by I/O!)
     * ===================================================================== */
    bool hud_consumed = false;
    bool step1_deferred_ui = false;
    if (s_del_job.active) {
        /* Deletion actively mutating FAT32: ignore touches cleanly so no partial abort! */
        s_preempt_valid = 0;
        hud_consumed = true;
    } else if (s_del_confirm) {
        s_preempt_valid = 0;
        if (down && !s_prev_down) {
            s_press_x = x; s_press_y = y; s_moved = 0;
            s_last_input_ms = now;
        } else if (down && s_prev_down) {
            s_last_input_ms = now;
            int ax = rn_abs(x - s_press_x), ay = rn_abs(y - s_press_y);
            if ((ax > ay ? ax : ay) > s_moved) s_moved = ax > ay ? ax : ay;
        } else if (!down && s_prev_down) {
            s_last_input_ms = now;
            if (s_moved <= RN_TAP_SLOP) {
                bool in_modal = rn_pt_in_rect(s_press_x, s_press_y,
                                              RN_DEL_MODAL_X, RN_DEL_MODAL_Y,
                                              RN_DEL_MODAL_W, RN_DEL_MODAL_H);
                bool in_ok    = rn_pt_in_rect(s_press_x, s_press_y,
                                              RN_DEL_OK_X, RN_DEL_BTN_Y,
                                              RN_DEL_OK_W, RN_DEL_BTN_H) &&
                                rn_pt_in_rect(x, y,
                                              RN_DEL_OK_X, RN_DEL_BTN_Y,
                                              RN_DEL_OK_W, RN_DEL_BTN_H);
                bool in_can   = rn_pt_in_rect(s_press_x, s_press_y,
                                              RN_DEL_CAN_X, RN_DEL_BTN_Y,
                                              RN_DEL_CAN_W, RN_DEL_BTN_H);
                if (in_ok) {
                    s_del_confirm = 0;
                    rn_release_comic_pools();
                    rn_ensure_ui_pool();
                    if (!rn_del_start(&s_del_job)) {
                        rn_toast_show("Protected: can't delete");
                    } else {
                        step1_deferred_ui = true; /* flush "Deleting…" frame immediately */
                    }
                    s_dirty = 1;
                } else if (in_can || !in_modal) {
                    /* Cancel button OR any of the 4 backdrop mask edges dismisses safely;
                     * dead space inside card (incl. gap between buttons) does nothing. */
                    s_del_confirm = 0;
                    s_dirty = 1;
                }
            }
        }
        hud_consumed = true;
    } else if (s_chap_opt_active) {
        if (s_preempt_valid) {
            int py = rn_clamp(s_preempt_y, 0, RN_SCREEN_H - 1);
            s_preempt_valid = 0;
            if (!down && !s_prev_down && py >= 232 && py <= 292) {
                rn_opt_buf_free();
                rn_refresh_chap_rnf_count();
                rn_toast_show("Speed-up cancelled");
                s_dirty = 1;
            }
        }
        if (!down && s_prev_down && s_press_y >= 232 && s_press_y <= 292) {
            rn_opt_buf_free();
            rn_refresh_chap_rnf_count();
            rn_toast_show("Speed-up cancelled");
            s_dirty = 1;
        } else if (down && !s_prev_down) {
            s_press_x = x; s_press_y = y;
            s_last_input_ms = now;
        }
        hud_consumed = true;
    } else if (s_chap_jump_open && s_view == RN_VIEW_CHAPTERS && s_chap_count > 0) {
        if (down && !s_prev_down) {
            s_press_x = x; s_press_y = y; s_moved = 0;
            s_last_input_ms = now;
            s_chap_jump_drag = (y >= 184 && y <= 222) ? 1 : 0;
            if (s_chap_jump_drag && s_chap_count > 1) {
                s_chap_jump_idx = rn_clamp(((x - 26) * (s_chap_count - 1) + 94) / 188, 0, s_chap_count - 1);
                s_dirty = 1;
            }
        } else if (down && s_prev_down) {
            s_last_input_ms = now;
            int ax = rn_abs(x - s_press_x), ay = rn_abs(y - s_press_y);
            if ((ax > ay ? ax : ay) > s_moved) s_moved = ax > ay ? ax : ay;
            if (s_chap_jump_drag && s_chap_count > 1) {
                s_chap_jump_idx = rn_clamp(((x - 26) * (s_chap_count - 1) + 94) / 188, 0, s_chap_count - 1);
                s_dirty = 1;
            }
        } else if (!down && s_prev_down) {
            s_last_input_ms = now;
            if (s_chap_jump_drag) {
                s_chap_jump_drag = 0;
            } else if (s_moved <= RN_TAP_SLOP) {
                if (s_press_y >= 226 && s_press_y <= 266) {
                    static const int k_d[4] = { -10, -1, 1, 10 };
                    int bi = rn_clamp((s_press_x - 22) / 50, 0, 3);
                    s_chap_jump_idx = rn_clamp(s_chap_jump_idx + k_d[bi], 0, s_chap_count - 1);
                    s_dirty = 1;
                } else if (s_press_y >= 272 && s_press_y <= 322) {
                    if (s_press_x >= 120) {
                        int target_sc = s_chap_jump_idx * RN_CHAP_ROW_H - 40;
                        s_chap_scroll = rn_clamp(target_sc, 0, rn_chap_max_scroll());
                    }
                    s_chap_jump_open = 0;
                    s_dirty = 1;
                } else if (s_press_y < 106 || s_press_y > 328) {
                    s_chap_jump_open = 0;
                    s_dirty = 1;
                }
            }
        }
        hud_consumed = true;
    }

    if (!hud_consumed && s_preempt_valid) {
        int px = rn_clamp(s_preempt_x, 0, RN_SCREEN_W - 1);
        int py = rn_clamp(s_preempt_y, 0, RN_SCREEN_H - 1);
        s_preempt_valid = 0;
        /* If a crisp quick tap was latched mid-decode and already lifted before
         * this frame arrived, synthesize the exact tap so ZERO taps are lost! */
        if (!down && !s_prev_down) {
            s_diag_presses++;
            s_diag_releases++;
            s_last_input_ms = now;
            if (s_view == RN_VIEW_READ_COMIC && !s_boundary && !rn_hud_hits_panel(&s_hud, py)) {
                bool opt_pill = (s_hud.open && !s_fit_stamp.size && !s_landscape && s_page_count > 1 &&
                                 py >= 46 && py <= 82 && px >= 16 && px <= 224);
                if (opt_pill) {
                    s_pending_tap = 0;
                    rn_start_chapter_opt();
                    step1_deferred_ui = true;
                } else if (s_pending_tap &&
                    rn_abs(px - s_pending_x) <= RN_DOUBLE_TAP_DIST &&
                    rn_abs(py - s_pending_y) <= RN_DOUBLE_TAP_DIST &&
                    (now - s_pending_ms) <= RN_DOUBLE_TAP_MS) {
                    s_pending_tap = 0;
                    rn_toggle_comic_zoom(px, py);
                    rn_persist_reading();
                    s_save_urgent = 1;
                    if (s_pending_zoom_load) step1_deferred_ui = true;
                } else if (rn_is_comic_edge_zone(px, py)) {
                    s_pending_tap = 0;
                    rn_handle_tap(px, py);
                    if (s_pending_comic_load) step1_deferred_ui = true;
                } else {
                    s_pending_tap = 1;
                    s_pending_ms = now;
                    s_pending_x = px;
                    s_pending_y = py;
                }
            } else {
                s_pending_tap = 0;
                rn_handle_tap(px, py);
                if (s_pending_comic_load || s_pending_zoom_load || s_chap_opt_active)
                    step1_deferred_ui = true;
            }
            hud_consumed = true;
        }
    }
    if (!hud_consumed && s_hud.open && (s_view == RN_VIEW_READ_COMIC || s_view == RN_VIEW_READ_TXT)) {
        bool rtl_mirror = (s_view == RN_VIEW_READ_COMIC && s_open_work >= 0 && s_works[s_open_work].rtl != 0);
        int pct = 0;
        rn_hud_action_t action = rn_hud_handle_drag_dir(&s_hud, x, y, down != 0, s_prev_down != 0, rtl_mirror, &pct);
        if (action != RN_HUD_ACT_NONE) {
            s_last_input_ms = now;
            s_pending_tap = s_second_tap = 0;
            rn_hud_dispatch(action, pct);
            hud_consumed = true;
        }
    }

    if (!hud_consumed) {
        if (down && !s_prev_down) {
            s_diag_presses++;
            s_last_input_ms = now;
            s_press_x = x; s_press_y = y;
            s_moved = 0;
            s_swipe_axis = 0;
            s_drag_vel16 = 0;
            s_last_motion_frame = s_frame;

            /* Inertia brake ONLY applies to scrollable body; headers NEVER get swallowed! */
            s_braked = (rn_abs(s_scroll_vel) >= 3 && rn_is_list_body(y)) ? 1 : 0;
            if (s_braked) s_diag_brakes++;
            s_scroll_vel = 0;
            s_scroll_frac = 0;

            /* Comic & TXT-Illustration 2nd-DOWN double-tap candidate locking */
            bool opt_pill = (s_hud.open && !s_fit_stamp.size && !s_landscape && s_page_count > 1 &&
                             y >= 46 && y <= 82 && x >= 16 && x <= 224);
            bool comic_body = (s_view == RN_VIEW_READ_COMIC && !s_boundary && !rn_hud_hits_panel(&s_hud, y) && !opt_pill);
            bool img_zoom_body = comic_body || rn_is_txt_img_body(y);
            s_second_tap = (img_zoom_body && s_pending_tap &&
                            rn_abs(x - s_pending_x) <= RN_DOUBLE_TAP_DIST &&
                            rn_abs(y - s_pending_y) <= RN_DOUBLE_TAP_DIST &&
                            (now - s_pending_ms) <= RN_DOUBLE_TAP_MS) ? 1 : 0;
            s_pending_tap = 0;

            s_bright_drag = (s_view == RN_VIEW_SETTINGS && y >= 78 && y <= 118) ? 1 : 0;
            if (s_bright_drag) {
                s_prefs.brightness = (uint8_t)rn_clamp((x - 20) * 100 / 200, 10, 100);
                rn_set_brightness(s_prefs.brightness);
                s_dirty = 1;
            }
        } else if (down && s_prev_down) {
            s_last_input_ms = now;
            int dx = x - s_last_x;
            int dy = y - s_last_y;
            int ax = rn_abs(x - s_press_x);
            int ay = rn_abs(y - s_press_y);
            int dist = ax > ay ? ax : ay;
            if (dist > s_moved) s_moved = dist;
            bool unzoomed_reader = ((s_view == RN_VIEW_READ_COMIC && !s_zoomed) ||
                                    (s_view == RN_VIEW_READ_TXT && !s_txt_zoomed)) &&
                                   !s_hud.open && !s_boundary;
            if (s_second_tap) {
                /* Protect a locked 2nd tap against small thumb pad roll (<=26 px) so
                 * rapid double-taps NEVER get accidentally cancelled into drags/pans! */
                if (s_moved > RN_SECOND_TAP_SLOP) {
                    s_second_tap = 0;
                    if (unzoomed_reader) {
                        if (ax >= RN_COMIC_TAP_SLOP && ax * 3 >= ay * 2) s_swipe_axis = 1;
                    } else {
                        s_swipe_axis = (ax > ay) ? 1 : -1;
                    }
                }
            } else if (unzoomed_reader) {
                /* Unzoomed reader has NO vertical scroll: tolerate up to 18 px tap
                 * wobble before starting drag preview, and never kill thumb arcs! */
                if (ax >= RN_COMIC_TAP_SLOP && ax * 3 >= ay * 2) {
                    s_swipe_axis = 1;
                    s_pending_tap = 0;
                }
            } else if (!s_swipe_axis && s_moved > RN_TAP_SLOP) {
                s_swipe_axis = (ax > ay) ? 1 : -1;
                s_pending_tap = 0;
            }
            if (s_bright_drag) {
                s_prefs.brightness = (uint8_t)rn_clamp((x - 20) * 100 / 200, 10, 100);
                rn_set_brightness(s_prefs.brightness);
                s_dirty = 1;
            } else if (s_swipe_axis) {
                if (s_view == RN_VIEW_SHELF && s_swipe_axis == -1 && rn_is_list_body(s_press_y)) {
                    s_shelf_scroll = rn_clamp(s_shelf_scroll - dy, 0, rn_shelf_max_scroll());
                    if (dy) {
                        int v16 = (-dy) * 16;
                        s_drag_vel16 = s_drag_vel16 ? ((s_drag_vel16 + v16) >> 1) : v16;
                        s_last_motion_frame = s_frame;
                    }
                    s_dirty = 1;
                } else if (s_view == RN_VIEW_CHAPTERS && s_swipe_axis == -1 && rn_is_list_body(s_press_y)) {
                    s_chap_scroll = rn_clamp(s_chap_scroll - dy, 0, rn_chap_max_scroll());
                    if (dy) {
                        int v16 = (-dy) * 16;
                        s_drag_vel16 = s_drag_vel16 ? ((s_drag_vel16 + v16) >> 1) : v16;
                        s_last_motion_frame = s_frame;
                    }
                    s_dirty = 1;
                } else if (s_view == RN_VIEW_TXT_TOC && s_swipe_axis == -1 && rn_is_list_body(s_press_y)) {
                    s_toc_scroll = rn_clamp(s_toc_scroll - dy, 0, rn_toc_max_scroll());
                    if (dy) {
                        int v16 = (-dy) * 16;
                        s_drag_vel16 = s_drag_vel16 ? ((s_drag_vel16 + v16) >> 1) : v16;
                        s_last_motion_frame = s_frame;
                    }
                    s_dirty = 1;
                } else if (s_view == RN_VIEW_BOOKMARKS && s_swipe_axis == -1 && rn_is_list_body(s_press_y)) {
                    s_bm_scroll = rn_clamp(s_bm_scroll - dy, 0, rn_bm_max_scroll());
                    if (dy) {
                        int v16 = (-dy) * 16;
                        s_drag_vel16 = s_drag_vel16 ? ((s_drag_vel16 + v16) >> 1) : v16;
                        s_last_motion_frame = s_frame;
                    }
                    s_dirty = 1;
                } else if (s_view == RN_VIEW_FONTS && s_swipe_axis == -1 && rn_is_list_body(s_press_y)) {
                    s_font_scroll = rn_clamp(s_font_scroll - dy, 0, rn_font_max_scroll());
                    if (dy) {
                        int v16 = (-dy) * 16;
                        s_drag_vel16 = s_drag_vel16 ? ((s_drag_vel16 + v16) >> 1) : v16;
                        s_last_motion_frame = s_frame;
                    }
                    s_dirty = 1;
                } else if (((s_view == RN_VIEW_READ_COMIC && s_zoomed) ||
                            (s_view == RN_VIEW_READ_TXT && s_txt_zoomed)) && !s_hud.open && !s_boundary) {
                    int zw = s_zoom_w > RN_SCREEN_W ? s_zoom_w : RN_ZOOM_W;
                    int zh = s_zoom_h > RN_SCREEN_H ? s_zoom_h : RN_ZOOM_H;
                    s_pan_x = rn_clamp(s_pan_x - dx, 0, zw - RN_SCREEN_W);
                    s_pan_y = rn_clamp(s_pan_y - dy, 0, zh - RN_SCREEN_H);
                    s_dirty = 1;
                } else if (s_view == RN_VIEW_READ_COMIC && s_fit_ok && !s_zoomed && !s_hud.open &&
                           !s_boundary && s_swipe_axis == 1) {
                    int offset = x - s_press_x;
                    if (offset != s_comic_drag_x) {
                        s_comic_drag_x = offset;
                        s_dirty = 1;
                    }
                }
            }
        } else if (!down && s_prev_down) {
            s_diag_releases++;
            s_last_input_ms = now;
            int hdx = x - s_press_x;
            int hdy = y - s_press_y;
            int rax = rn_abs(hdx), ray = rn_abs(hdy);
            int rdist = rax > ray ? rax : ray;
            if (rdist > s_moved) s_moved = rdist;
            if (s_comic_drag_x) {
                s_comic_drag_x = 0;
                s_dirty = 1;
            }
            int tap_limit = rn_is_header_zone(s_press_y) ? RN_HDR_TAP_SLOP : RN_TAP_SLOP;
            if ((s_view == RN_VIEW_READ_COMIC && !s_boundary && !rn_hud_hits_panel(&s_hud, s_press_y)) ||
                rn_is_txt_img_body(s_press_y)) {
                bool is_z = (s_view == RN_VIEW_READ_COMIC) ? (s_zoomed != 0) : (s_txt_zoomed != 0);
                if (s_second_tap)    tap_limit = RN_SECOND_TAP_SLOP;
                else if (!is_z)      tap_limit = RN_COMIC_TAP_SLOP;
            }
            if (s_bright_drag) {
                s_bright_drag = 0;
                rn_prefs_save(&s_prefs);
            } else if (s_moved <= tap_limit && !s_braked) {
                bool opt_pill = (s_hud.open && !s_fit_stamp.size && !s_landscape && s_page_count > 1 &&
                                 s_press_y >= 46 && s_press_y <= 82 && s_press_x >= 16 && s_press_x <= 224);
                if (s_view == RN_VIEW_READ_COMIC && !s_boundary && !rn_hud_hits_panel(&s_hud, s_press_y) && !opt_pill) {
                    if (s_second_tap) {
                        rn_toggle_comic_zoom(s_press_x, s_press_y);
                        rn_persist_reading();
                        s_save_urgent = 1;
                    } else if (rn_is_comic_edge_zone(s_press_x, s_press_y)) {
                        rn_handle_tap(s_press_x, s_press_y);
                    } else {
                        /* Comic corners & center (85.2% of screen): hold 380 ms for double-tap zoom */
                        s_pending_tap = 1;
                        s_pending_ms = now;
                        s_pending_x = s_press_x;
                        s_pending_y = s_press_y;
                    }
                } else if (rn_is_txt_img_body(s_press_y)) {
                    if (s_second_tap) {
                        rn_toggle_txt_zoom(s_press_x, s_press_y);
                    } else if (rn_is_txt_img_edge_zone(s_press_x, s_press_y)) {
                        rn_handle_tap(s_press_x, s_press_y);
                    } else {
                        /* Illustration corners & center (85.2%): hold 380 ms for double-tap zoom */
                        s_pending_tap = 1;
                        s_pending_ms = now;
                        s_pending_x = s_press_x;
                        s_pending_y = s_press_y;
                    }
                } else {
                    rn_handle_tap(s_press_x, s_press_y);
                }
            } else if (s_swipe_axis == -1 && rn_is_list_body(s_press_y)) {
                /* Launch silky iOS-grade sub-pixel inertia if finger moved recently */
                if ((s_frame - s_last_motion_frame) <= 3u && rn_abs(s_drag_vel16) >= 48) {
                    int v16 = rn_clamp(s_drag_vel16, -48 * 16, 48 * 16);
                    s_scroll_vel = v16 / 16;
                    s_scroll_frac = v16 - s_scroll_vel * 16;
                }
            } else if (s_swipe_axis && s_zoomed && !s_hud.open && !s_boundary && s_view == RN_VIEW_READ_COMIC) {
                rn_persist_reading();
                s_save_urgent = 1;
            } else if (!s_boundary && !s_hud.open && !s_zoomed && !s_txt_zoomed &&
                       (s_view == RN_VIEW_READ_COMIC || s_view == RN_VIEW_READ_TXT) &&
                       rax >= RN_SWIPE_COMMIT_PX && rax * 3 >= ray * 2) {
                if (s_view == RN_VIEW_READ_COMIC) rn_comic_step_page(rn_comic_swipe_step(hdx));
                else                              rn_txt_step_page(hdx < 0 ? 1 : -1);
            }
            s_second_tap = 0;
        }
    }

    /* Resolve pending single center tap on comic once 380 ms double-tap window expires */
    if (s_pending_tap && !down && (now - s_pending_ms) > RN_DOUBLE_TAP_MS) {
        s_pending_tap = 0;
        rn_toggle_hud();
    }

    /* Silky iOS-grade sub-pixel list inertia (29/32 = ~0.906 decay -> smooth 3-4 row glide!) */
    if (!down && (s_scroll_vel != 0 || s_scroll_frac != 0)) {
        int v16 = s_scroll_vel * 16 + s_scroll_frac;
        int step = (v16 >= 0) ? ((v16 + 8) >> 4) : -((-v16 + 8) >> 4);
        int prev_off = 0, new_off = 0;
        if (s_view == RN_VIEW_SHELF) {
            prev_off = s_shelf_scroll;
            s_shelf_scroll = rn_clamp(s_shelf_scroll + step, 0, rn_shelf_max_scroll());
            new_off = s_shelf_scroll;
        } else if (s_view == RN_VIEW_CHAPTERS) {
            prev_off = s_chap_scroll;
            s_chap_scroll = rn_clamp(s_chap_scroll + step, 0, rn_chap_max_scroll());
            new_off = s_chap_scroll;
        } else if (s_view == RN_VIEW_TXT_TOC) {
            prev_off = s_toc_scroll;
            s_toc_scroll = rn_clamp(s_toc_scroll + step, 0, rn_toc_max_scroll());
            new_off = s_toc_scroll;
        } else if (s_view == RN_VIEW_BOOKMARKS) {
            prev_off = s_bm_scroll;
            s_bm_scroll = rn_clamp(s_bm_scroll + step, 0, rn_bm_max_scroll());
            new_off = s_bm_scroll;
        } else if (s_view == RN_VIEW_FONTS) {
            prev_off = s_font_scroll;
            s_font_scroll = rn_clamp(s_font_scroll + step, 0, rn_font_max_scroll());
            new_off = s_font_scroll;
        } else {
            s_scroll_vel = 0; s_scroll_frac = 0;
        }
        if (new_off == prev_off && step != 0) {
            s_scroll_vel = 0; s_scroll_frac = 0;
        } else {
            v16 = (v16 * 29) / 32;
            if (rn_abs(v16) < 12) { s_scroll_vel = 0; s_scroll_frac = 0; }
            else { s_scroll_vel = v16 / 16; s_scroll_frac = v16 - s_scroll_vel * 16; }
        }
        s_dirty = 1;
    }

    /* =====================================================================
     * STEP 2: PAINT IMMEDIATE VISUAL FEEDBACK FIRST (0-frame lag!)
     * ===================================================================== */
    if (s_dirty) {
        rn_draw_all();
        s_dirty = 0;
    }

    /* =====================================================================
     * STEP 3: AT MOST ONE BOUNDED DEFERRED / IDLE TASK (NEVER while finger down!)
     * Skip on frames where Step 1 synthesized a deferred UI transition so RetailOS
     * flushes the 0 ms preview / loading pill to MIPI LCD immediately first!
     * ===================================================================== */
    bool finger_idle = !down && !s_prev_down && !step1_deferred_ui;
    if (s_del_job.active && !step1_deferred_ui) {
        if (rn_del_step(&s_del_job)) {
            rn_del_finish();
        }
        s_dirty = 1;
        rn_draw_all();
        s_dirty = 0;
    } else if (finger_idle && s_chap_opt_active) {
        rn_step_chapter_opt();
        if (s_dirty) { rn_draw_all(); s_dirty = 0; }
    } else if (finger_idle && s_pending_comic_load) {
        if (rn_step_foreground_comic(s_pending_comic_page)) {
            s_pending_comic_load = 0;
        }
        if (s_dirty) { rn_draw_all(); s_dirty = 0; }
    } else if (finger_idle && s_pending_zoom_load) {
        rn_step_zoom_comic(true);
        if (s_dirty) { rn_draw_all(); s_dirty = 0; }
    } else if (finger_idle && s_scroll_vel == 0 && s_scroll_frac == 0 && !s_pending_tap && !s_second_tap && !s_chap_jump_open) {
        s_idle_frames++;
        bool did_work = false;

        /* Priority 1: Debounced checkpoint flush (0 writes during rapid page bursts!) */
        if (s_save_pending &&
            (s_save_urgent || (now - s_last_input_ms) >= RN_SAVE_DEBOUNCE_MS) &&
            (!s_save_failed || (int32_t)(now - s_retry_at) >= 0)) {
            if (!rn_flush_progress()) {
                if (!s_save_failed) rn_toast_show("Save failed; retrying");
                s_save_failed = 1;
                s_retry_at = now + 1000u;
            }
            did_work = true;
        }

        /* Priority 2: Cooperative 3-slot comic neighbor prefetch (next, then prev).
         * Active raw JPEG background jobs continue RN_BG_MCU_SLICE rows/frame (~12-15 ms)
         * and yield per MCU row (<2 ms) on touch. New raw prefetch waits 120 ms so rapid
         * page-turn bursts never even start background work! */
        if (!did_work && s_view == RN_VIEW_READ_COMIC && s_fit_ok && !s_zoomed &&
            !s_hud.open && !s_boundary && s_warm_page < 0 &&
            !(s_jpg_job && s_jpg_job->active && s_jpg_job->is_zoom)) {
            bool bg_active = (s_jpg_job && s_jpg_job->active && s_jpg_job->is_bg && !s_jpg_job->is_zoom);
            uint32_t need_idle = s_fit_stamp.size ? 1u : 4u;
            uint32_t need_ms   = s_fit_stamp.size ? 30u : 120u;
            if (bg_active || (s_idle_frames >= need_idle && (now - s_last_input_ms) >= need_ms)) {
                if (rn_comic_prefetch_step(s_fit_stamp.size != 0)) {
                    if (!(s_jpg_job && s_jpg_job->active)) s_idle_frames = 0;
                    did_work = true;
                }
            }
        }

        /* Priority 2.2: Instant 3x/4x zoom readiness (.rnz persist & pre-warm)!
         *  - Stage Z1 (>= 450 ms idle): persist ready uncached s_zoom_buf -> .rnz
         *    (works on BOTH raw chapters AND fit-only .rn1/ chapters after raw zoom fallback!)
         *  - Stage Z2 (>= 350 ms idle): if .rnz exists on disk and no desktop .rn1/ zoom
         *    sidecar takes precedence, pre-load into s_zoom_buf for 0 ms RAM-hit zoom! */
        if (!did_work && s_view == RN_VIEW_READ_COMIC && s_fit_ok && !s_hud.open &&
            !s_boundary && s_open_chap >= 0 && s_open_chap < s_chap_count) {
            if (s_zoom_buf && s_zoom_ready && !s_zoom_cached &&
                s_idle_frames >= 22u && (now - s_last_input_ms) >= 450u) {
                rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[s_cur_page].name);
                bool w_ok = s_zoom_is_g4
                    ? rn_auto_cache_zoom4_write_g4(s_path_tmp, s_cur_page, s_landscape != 0, (const uint8_t *)s_zoom_buf)
                    : rn_auto_cache_zoom_write(s_path_tmp, s_cur_page, s_landscape != 0, s_zoom_buf);
                if (w_ok) s_chap_rnz_known[s_cur_page] = 1;
                s_zoom_cached = 1;
                did_work = true;
            } else if (!s_zoomed && !s_zoom_buf && s_warm_page < 0 &&
                       !(s_jpg_job && s_jpg_job->active) &&
                       s_idle_frames >= 16u && (now - s_last_input_ms) >= 350u) {
                rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[s_cur_page].name);
                if (s_landscape || rn_prepared_zoom_stat(s_path_tmp) == RN_PREP_ZOOM_NONE) {
                uint8_t zfmt = 0;
                uint8_t zkind = rn_auto_cache_zoom_probe_ex(s_path_tmp, s_cur_page, s_landscape != 0, &zfmt);
                uint32_t hfree = rn_heap_free();
                uint32_t hbig  = rn_heap_largest();
                if (zkind == RN_CACHE_KIND_ZOOM4 && hfree > 1400u * 1024u && hbig > 1000u * 1024u) {
                    s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM4_W * RN_ZOOM4_H / 2u));
                    if (s_zoom_buf) {
                        if (rn_auto_cache_zoom4_read(s_path_tmp, s_cur_page, s_landscape != 0, (uint8_t *)s_zoom_buf)) {
                            rn_cache_slot_dims_from_path(s_cur_page, s_path_tmp);
                            s_zoom_w = RN_ZOOM4_W;
                            s_zoom_h = RN_ZOOM4_H;
                            s_zoom_is_g4 = 1;
                            s_zoom_ready = 1;
                            s_zoom_cached = 1;
                            s_chap_rnz_known[s_cur_page] = 1;
                        } else {
                            rn_free(s_zoom_buf);
                            s_zoom_buf = 0;
                            s_chap_rnz_known[s_cur_page] = 0;
                        }
                    }
                    did_work = true;
                } else if (zkind == RN_CACHE_KIND_ZOOM && zfmt == 1u &&
                           hfree > 1100u * 1024u && hbig > 700u * 1024u) {
                    s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H / 2u));
                    if (s_zoom_buf) {
                        if (rn_auto_cache_zoom3_read_g4(s_path_tmp, s_cur_page, s_landscape != 0, (uint8_t *)s_zoom_buf)) {
                            rn_cache_slot_dims_from_path(s_cur_page, s_path_tmp);
                            s_zoom_w = RN_ZOOM_W;
                            s_zoom_h = RN_ZOOM_H;
                            s_zoom_is_g4 = 1;
                            s_zoom_ready = 1;
                            s_zoom_cached = 1;
                            s_chap_rnz_known[s_cur_page] = 1;
                        } else {
                            rn_free(s_zoom_buf);
                            s_zoom_buf = 0;
                            s_chap_rnz_known[s_cur_page] = 0;
                        }
                    }
                    did_work = true;
                } else if (zkind == RN_CACHE_KIND_ZOOM && zfmt == 2u &&
                           hfree > 2400u * 1024u && hbig > 1800u * 1024u) {
                    s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
                    if (s_zoom_buf) {
                        if (rn_auto_cache_zoom_read(s_path_tmp, s_cur_page, s_landscape != 0, s_zoom_buf)) {
                            rn_cache_slot_dims_from_path(s_cur_page, s_path_tmp);
                            s_zoom_w = RN_ZOOM_W;
                            s_zoom_h = RN_ZOOM_H;
                            s_zoom_is_g4 = 0;
                            s_zoom_ready = 1;
                            s_zoom_cached = 1;
                            s_chap_rnz_known[s_cur_page] = 1;
                        } else {
                            rn_free(s_zoom_buf);
                            s_zoom_buf = 0;
                            s_chap_rnz_known[s_cur_page] = 0;
                        }
                    }
                    did_work = true;
                }
                }
            }
        }

        /* Priority 2.5: Transparent on-device .rnf/.rnz auto-cache + cooperative zoom pre-warm + look-ahead!
         *  - Stage A (>= 600 ms idle): persist RAM fit slots [cur, cur+1, cur-1] to .rnf
         *  - Stage B (>= 850 ms idle): silently pre-decode current page 3x zoom into s_zoom_buf
         *    in 4-row preemptible slices (<2 ms touch yield -> 0 ms instant zoom even unaccelerated!)
         *  - Stage C (>= 1200 ms idle): silently pre-warm P+2 .. P+5 into .rnf */
        if (!did_work && s_view == RN_VIEW_READ_COMIC && s_fit_ok && !s_zoomed &&
            !s_hud.open && !s_boundary && !s_fit_stamp.size &&
            s_open_chap >= 0 && s_open_chap < s_chap_count) {
            if (s_jpg_job && s_jpg_job->active && s_jpg_job->is_bg && s_jpg_job->is_zoom &&
                s_jpg_job->page == s_cur_page && s_zoom_buf) {
                int rc = rn_jpg_job_step(s_jpg_job, RN_BG_ZOOM_SLICE, rn_preempt_poll);
                if (rc == 1) {
                    s_zoom_ready = 1;
                    s_zoom_cached = 0;
                } else if (rc < 0) {
                    rn_free_zoom();
                }
                did_work = true;
            } else if (s_warm_page >= 0) {
                did_work = rn_step_lookahead_warm();
            } else if (!(s_jpg_job && s_jpg_job->active) &&
                       s_idle_frames >= 25u && (now - s_last_input_ms) >= 600u) {
                int cand[3] = { s_cur_page, s_cur_page + 1, s_cur_page - 1 };
                for (int i = 0; i < 3; i++) {
                    int sl = rn_comic_slot_for(cand[i]);
                    if (sl >= 0 && !s_slot_cached[sl]) {
                        rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[cand[i]].name);
                        rn_auto_cache_write(s_path_tmp, cand[i], s_landscape != 0, s_fit_pool[sl]);
                        s_slot_cached[sl] = 1;
                        s_chap_rnf_known[cand[i]] = 1;
                        did_work = true;
                        break;
                    }
                }
                if (!did_work && !s_zoom_buf && !s_landscape &&
                    s_idle_frames >= 35u && (now - s_last_input_ms) >= 850u &&
                    rn_heap_free() > 2600u * 1024u && rn_heap_largest() > 1800u * 1024u &&
                    (rn_has_ext(s_pages[s_cur_page].name, ".jpg") || rn_has_ext(s_pages[s_cur_page].name, ".jpeg"))) {
                    rn_path_join(s_path_tmp, sizeof(s_path_tmp), s_chapters[s_open_chap].path, s_pages[s_cur_page].name);
                    s_zoom_buf = (uint16_t *)rn_alloc((uint32_t)(RN_ZOOM_W * RN_ZOOM_H * 2u));
                    s_zoom_w = RN_ZOOM_W;
                    s_zoom_h = RN_ZOOM_H;
                    s_zoom_is_g4 = 0;
                    if (s_zoom_buf && rn_ensure_jpg_job() &&
                        rn_jpg_job_start(s_jpg_job, s_path_tmp, s_zoom_buf, RN_ZOOM_W, RN_ZOOM_H,
                                         false, 0x0000u, s_cur_page, 0, true, true)) {
                        int rc = rn_jpg_job_step(s_jpg_job, RN_BG_ZOOM_SLICE, rn_preempt_poll);
                        if (rc == 1) {
                            s_zoom_ready = 1;
                            s_zoom_cached = 0;
                        } else if (rc < 0) {
                            rn_free_zoom();
                        }
                        did_work = true;
                    } else if (s_zoom_buf) {
                        rn_free(s_zoom_buf);
                        s_zoom_buf = 0;
                    }
                }
                if (!did_work && !s_landscape && s_idle_frames >= 40u && (now - s_last_input_ms) >= 1200u) {
                    did_work = rn_step_lookahead_warm();
                }
            }
        }

        /* Priority 3: Lazy uncached cover thumbnail decode on Bookshelf */
        if (!did_work && s_view == RN_VIEW_SHELF && s_thumb_pending >= 0 && s_idle_frames >= 14u) {
            rn_thumb_decode_pending();
            s_idle_frames = 0;
            did_work = true;
        }

        /* Priority 4: 5-second clock/battery status refresh */
        if (!did_work && (now - s_last_status_ms) >= 5000u) {
            s_last_status_ms = now;
            rn_sys_status(&s_sys);
            if (s_view == RN_VIEW_SHELF || s_view == RN_VIEW_CHAPTERS) { s_cache_hdr_ok = 0; s_dirty = 1; }
            else if (s_view == RN_VIEW_READ_TXT || s_view == RN_VIEW_READ_COMIC || s_hud.open) s_dirty = 1;
        }

        if (s_dirty) { rn_draw_all(); s_dirty = 0; }
    } else {
        s_idle_frames = 0;
    }

    s_prev_down = down;
    s_last_x = x;
    s_last_y = y;
}

#ifndef RN_HOST_TEST
void hb_raw_init(int w, int h) { rn_app_init(w, h); }
void hb_raw_frame(const hb_spoint_t *touch) { rn_app_frame(touch->x, touch->y, touch->down); }
#endif
