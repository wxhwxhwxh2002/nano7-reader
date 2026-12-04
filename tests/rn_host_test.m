/*
 * rn_host_test.m — macOS ASan/UBSan host test harness for Reader Next.
 *
 * Compiles the exact same reader_next.c with CoreText CJK/JP font rendering
 * and exercises real user manga (yanineko 120 chaps JPG, ichicomic JP JPG,
 * ゆるゆり25小册子 3.5MB 1584x2248 PNG) + UTF-8 Chinese TXT novel.
 * Saves real 240x432 framebuffer PNGs for visual inspection!
 */
#define RN_HOST_TEST 1
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

#include "../device/reader_next.c"

static uint32_t s_host_fb[RN_SCREEN_W * RN_SCREEN_H];
static char     s_host_root[512];
static uint32_t s_host_ms = 1000;
static uint32_t s_host_stream_bytes;
static CTFontRef s_ct_fonts[RN_FONT_COUNT][2];

static void map_path(const char *vpath, char out[1024])
{
    if (vpath[0] == '/')
        snprintf(out, 1024, "%s%s", s_host_root, vpath);
    else
        snprintf(out, 1024, "%s/%s", s_host_root, vpath);
}

uint32_t *rn_fb(void) { return s_host_fb; }
void     *rn_alloc(uint32_t size) { return calloc(1, size); }
void      rn_free(void *p) { free(p); }
uint32_t  rn_heap_free(void) { return 20 * 1024 * 1024; }
uint32_t  rn_heap_largest(void) { return 10 * 1024 * 1024; }

bool rn_fs_exists(const char *path)
{
    char p[1024]; map_path(path, p);
    struct stat st;
    return stat(p, &st) == 0;
}
bool rn_fs_is_dir(const char *path)
{
    char p[1024]; map_path(path, p);
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
bool rn_fs_mkdir(const char *path)
{
    char p[1024]; map_path(path, p);
    mkdir(p, 0755);
    return rn_fs_is_dir(path);
}
uint32_t rn_fs_size(const char *path)
{
    char p[1024]; map_path(path, p);
    struct stat st;
    return (stat(p, &st) == 0 && S_ISREG(st.st_mode)) ? (uint32_t)st.st_size : 0;
}
uint32_t rn_fs_read_all(const char *path, void *buf, uint32_t max_len)
{
    char p[1024]; map_path(path, p);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    size_t got = fread(buf, 1, max_len, f);
    fclose(f);
    return (uint32_t)got;
}
bool rn_fs_write_all(const char *path, const void *buf, uint32_t len)
{
    char p[1024]; map_path(path, p);
    FILE *f = fopen(p, "wb");
    if (!f) return false;
    size_t put = fwrite(buf, 1, len, f);
    fclose(f);
    return put == len;
}
bool rn_fs_write_parts(const char *path, const void *const *ptrs, const uint32_t *lens, int nparts)
{
    char p[1024]; map_path(path, p);
    FILE *f = fopen(p, "wb");
    if (!f) return false;
    bool ok = true;
    for (int i = 0; i < nparts && ok; i++)
        if (lens[i] && fwrite(ptrs[i], 1, lens[i], f) != lens[i]) ok = false;
    fclose(f);
    return ok;
}
static uint32_t s_host_del_ops = 0;

bool rn_fs_remove(const char *path)
{
    s_host_del_ops++;
    char p[1024]; map_path(path, p);
    return remove(p) == 0;
}
bool rn_fs_rmdir(const char *path)
{
    s_host_del_ops++;
    char p[1024]; map_path(path, p);
    return rmdir(p) == 0;
}

bool rn_file_open(rn_file_t *f, const char *path)
{
    memset(f, 0, sizeof(*f));
    char p[1024]; map_path(path, p);
    f->fp = fopen(p, "rb");
    if (!f->fp) return false;
    fseek(f->fp, 0, SEEK_END);
    long sz = ftell(f->fp);
    fseek(f->fp, 0, SEEK_SET);
    f->size = sz > 0 ? (uint32_t)sz : 0;
    f->pos = 0;
    return true;
}
bool rn_file_seek(rn_file_t *f, uint32_t offset)
{
    if (!f->fp) return false;
    if (fseek(f->fp, (long)offset, SEEK_SET) != 0) return false;
    f->pos = offset;
    return true;
}
uint32_t rn_file_read(rn_file_t *f, void *buf, uint32_t len)
{
    if (!f->fp || !len) return 0;
    size_t got = fread(buf, 1, len, f->fp);
    f->pos += (uint32_t)got;
    s_host_stream_bytes += (uint32_t)got;
    return (uint32_t)got;
}
void rn_file_close(rn_file_t *f)
{
    if (f->fp) { fclose(f->fp); f->fp = 0; }
}

typedef struct {
    DIR *dir;
    char base[1024];
} host_dir_t;

bool rn_dir_open(rn_dir_t *d, const char *path)
{
    host_dir_t *hd = (host_dir_t *)calloc(1, sizeof(host_dir_t));
    map_path(path, hd->base);
    hd->dir = opendir(hd->base);
    if (!hd->dir) { free(hd); d->impl = 0; return false; }
    d->impl = hd;
    return true;
}
bool rn_dir_next(rn_dir_t *d, char *out_name, int out_cap, bool *out_is_dir)
{
    host_dir_t *hd = (host_dir_t *)d->impl;
    if (!hd || !hd->dir) return false;
    struct dirent *ent;
    while ((ent = readdir(hd->dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        snprintf(out_name, (size_t)out_cap, "%s", ent->d_name);
        char full[1280];
        snprintf(full, sizeof(full), "%s/%s", hd->base, ent->d_name);
        struct stat st;
        if (out_is_dir) *out_is_dir = (stat(full, &st) == 0 && S_ISDIR(st.st_mode));
        return true;
    }
    return false;
}
void rn_dir_close(rn_dir_t *d)
{
    host_dir_t *hd = (host_dir_t *)d->impl;
    if (hd) { if (hd->dir) closedir(hd->dir); free(hd); d->impl = 0; }
}

void rn_text_init(void)
{
    static int done = 0;
    if (done) return;
    done = 1;
    static const CGFloat pts[RN_FONT_COUNT] = { 12.2, 14.2, 15.8, 17.5, 19.8, 22.5 };
    for (int i = 0; i < RN_FONT_COUNT; i++) {
        s_ct_fonts[i][0] = CTFontCreateWithName(CFSTR("PingFangSC-Regular"), pts[i], NULL);
        s_ct_fonts[i][1] = CTFontCreateWithName(CFSTR("PingFangSC-Semibold"), pts[i], NULL);
        if (!s_ct_fonts[i][0]) s_ct_fonts[i][0] = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, pts[i], NULL);
        if (!s_ct_fonts[i][1]) s_ct_fonts[i][1] = CTFontCreateUIFontForLanguage(kCTFontUIFontEmphasizedSystem, pts[i], NULL);
    }
}

void rn_text_measure(const char *utf8, rn_font_size_t sz, bool bold, int *out_w, int *out_h)
{
    rn_text_init();
    if (!utf8 || !utf8[0]) { if (out_w) *out_w = 0; if (out_h) *out_h = 14; return; }
    @autoreleasepool {
        NSString *ns = [NSString stringWithUTF8String:utf8];
        if (!ns) { if (out_w) *out_w = 0; if (out_h) *out_h = 14; return; }
        CTFontRef font = s_ct_fonts[sz][bold ? 1 : 0];
        NSDictionary *attrs = @{ (id)kCTFontAttributeName: (__bridge id)font };
        NSAttributedString *as = [[NSAttributedString alloc] initWithString:ns attributes:attrs];
        CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)as);
        CGFloat asc = 0, desc = 0, lead = 0;
        double w = CTLineGetTypographicBounds(line, &asc, &desc, &lead);
        CFRelease(line);
        if (out_w) *out_w = (int)(w + 0.99);
        if (out_h) *out_h = (int)(asc + desc + 0.99);
    }
}

void rn_text_paint(uint32_t *fb, int fb_w, int fb_h, int x, int y, int max_w, int box_h,
                  const char *utf8, rn_font_size_t sz, bool bold, uint32_t rgb, bool ellipsis)
{
    rn_text_init();
    if (!utf8 || !utf8[0] || max_w <= 2) return;
    char fit[256];
    const char *str = utf8;
    if (ellipsis) {
        int fw = 0;
        rn_text_measure(utf8, sz, bold, &fw, NULL);
        if (fw > max_w) {
            int n = (int)strlen(utf8);
            int cut = n < 240 ? n : 240;
            while (cut > 1) {
                cut--;
                while (cut > 0 && ((unsigned char)utf8[cut] & 0xC0) == 0x80) cut--;
                memcpy(fit, utf8, (size_t)cut);
                fit[cut] = (char)0xE2; fit[cut+1] = (char)0x80; fit[cut+2] = (char)0xA6; fit[cut+3] = 0;
                rn_text_measure(fit, sz, bold, &fw, NULL);
                if (fw <= max_w) break;
            }
            str = fit;
        }
    }
    @autoreleasepool {
        NSString *ns = [NSString stringWithUTF8String:str];
        if (!ns) return;
        CTFontRef font = s_ct_fonts[sz][bold ? 1 : 0];
        int cw = max_w + 4; if (cw > RN_SCREEN_W) cw = RN_SCREEN_W;
        int ch = 32;
        uint8_t *buf = (uint8_t *)calloc((size_t)(cw * ch), 1);
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceGray();
        CGContextRef ctx = CGBitmapContextCreate(buf, (size_t)cw, (size_t)ch, 8, (size_t)cw, cs, (CGBitmapInfo)kCGImageAlphaNone);
        CGColorSpaceRelease(cs);
        CGContextSetGrayFillColor(ctx, 1.0, 1.0);
        CGFloat asc = CTFontGetAscent(font);
        CGContextSetTextPosition(ctx, 0, ch - asc - 1);
        NSDictionary *attrs = @{
            (id)kCTFontAttributeName: (__bridge id)font,
            (id)kCTForegroundColorFromContextAttributeName: @YES
        };
        NSAttributedString *as = [[NSAttributedString alloc] initWithString:ns attributes:attrs];
        CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)as);
        CTLineDraw(line, ctx);
        CFRelease(line);
        CGContextRelease(ctx);

        int draw_w = max_w < cw ? max_w : cw;
        if (box_h > 0) {
            rn_place_label_mode(&x, &y, max_w, box_h, draw_w, ch, buf, cw, 1, 1);
        } else if (box_h < 0) {
            int ah = -box_h;
            int mode = (ah >= 1000) ? 3 : 2;
            if (ah >= 1000) ah -= 1000;
            rn_place_label_mode(&x, &y, max_w, ah, draw_w, ch, buf, cw, 1, mode);
        }
        for (int yy = 0; yy < ch; yy++) {
            int dy = y + yy;
            if (dy < 0 || dy >= fb_h) continue;
            for (int xx = 0; xx < draw_w; xx++) {
                int dx = x + xx;
                if (dx < 0 || dx >= fb_w) continue;
                uint8_t a = buf[yy * cw + xx];
                if (a) rn_gfx_px_alpha(fb, dx, dy, rgb, a);
            }
        }
        free(buf);
    }
}

void rn_sys_status(rn_sys_status_t *out) { out->hour = 22; out->minute = 30; out->battery_pct = 86; out->charging = 0; }
void rn_set_brightness(int pct) { (void)pct; }
uint32_t rn_uptime_ms(void) { return s_host_ms; }

static void save_png(const char *out_path)
{
    uint8_t rgba[RN_SCREEN_W * RN_SCREEN_H * 4];
    for (int i = 0; i < RN_SCREEN_W * RN_SCREEN_H; i++) {
        uint32_t p = s_host_fb[i];
        rgba[i*4+0] = (uint8_t)((p >> 16) & 255);
        rgba[i*4+1] = (uint8_t)((p >>  8) & 255);
        rgba[i*4+2] = (uint8_t)( p        & 255);
        rgba[i*4+3] = 255;
    }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(rgba, RN_SCREEN_W, RN_SCREEN_H, 8, RN_SCREEN_W * 4, cs,
                                             (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGImageRef img = CGBitmapContextCreateImage(ctx);
    NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:out_path]];
    CGImageDestinationRef dst = CGImageDestinationCreateWithURL((__bridge CFURLRef)url, CFSTR("public.png"), 1, NULL);
    CGImageDestinationAddImage(dst, img, NULL);
    CGImageDestinationFinalize(dst);
    CFRelease(dst);
    CGImageRelease(img);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
}

static void host_tap(int x, int y)
{
    s_host_ms += 20; rn_app_frame(x, y, 1);
    s_host_ms += 20; rn_app_frame(x, y, 0);
    s_host_ms += 400; rn_app_frame(x, y, 0); /* flush double-tap timer */
}

static void host_double_tap(int x, int y)
{
    s_host_ms += 20; rn_app_frame(x, y, 1);
    s_host_ms += 20; rn_app_frame(x, y, 0);
    s_host_ms += 80; rn_app_frame(x, y, 1);
    s_host_ms += 20; rn_app_frame(x, y, 0);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <virtual_ipod_root> <out_png_dir>\n", argv[0]);
        return 1;
    }
    snprintf(s_host_root, sizeof(s_host_root), "%s", argv[1]);
    const char *out_dir = argv[2];
    mkdir(out_dir, 0755);

    rn_app_init(RN_SCREEN_W, RN_SCREEN_H);
    /* Frame 0 MUST already be the complete bookshelf! Save frame-0 screenshot before any ticks. */
    char out[512];
    snprintf(out, sizeof(out), "%s/00_frame0_launch.png", out_dir); save_png(out);
    if (s_boot_stage != 2) {
        fprintf(stderr, "FAIL: Expected complete first frame (s_boot_stage==2) in rn_app_init, got %u\n", s_boot_stage);
        return 1;
    }
    /* Pump idle frames to finish lazy cover thumbnails */
    for (int i = 0; i < 80; i++) { s_host_ms += 16; rn_app_frame(0, 0, 0); }

    printf("Scanned %d works:\n", s_work_count);
    for (int i = 0; i < s_work_count; i++) {
        printf("  [%d] %-24s kind=%d items=%u cover=%s\n",
               i, s_works[i].name, s_works[i].kind, s_works[i].item_count, s_works[i].cover_path);
    }

    /* 1. Shelf in default Theme 0 (E-Ink Swiss) */
    snprintf(out, sizeof(out), "%s/01_shelf_ink.png", out_dir); save_png(out);

    /* 2. Open Settings -> switch to Theme 1 (Warm Gold) -> screenshot Settings & Shelf */
    host_tap(205, 36);
    snprintf(out, sizeof(out), "%s/02_settings_ink.png", out_dir); save_png(out);
    host_tap(90, 172); /* Warm Gold theme */
    host_tap(30, 22);  /* Back to shelf */
    snprintf(out, sizeof(out), "%s/03_shelf_warmgold.png", out_dir); save_png(out);

    /* 3. Switch to Theme 2 (iOS 6 Classic) -> screenshot Shelf */
    host_tap(205, 36); host_tap(140, 172); host_tap(30, 22);
    snprintf(out, sizeof(out), "%s/04_shelf_ios6.png", out_dir); save_png(out);

    /* 4. Switch to Theme 3 (Midnight Slate Night) -> screenshot Shelf */
    host_tap(205, 36); host_tap(195, 172); host_tap(170, 212); host_tap(30, 22);
    snprintf(out, sizeof(out), "%s/05_shelf_midnight_night.png", out_dir); save_png(out);

    /* Switch back to Warm Gold Day for reading previews */
    host_tap(205, 36); host_tap(90, 172); host_tap(60, 212); host_tap(30, 22);

    /* 5. Open first multi-chapter comic (R1 漫画加速 or yanineko) for chapters, full page, zoom & HUD */
    int comic_idx = -1;
    for (int i = 0; i < s_work_count; i++) {
        if (s_works[i].kind == RN_KIND_COMIC_DIRS &&
            (strstr(s_works[i].name, "加速") || strstr(s_works[i].name, "yanineko"))) {
            comic_idx = i; break;
        }
    }
    if (comic_idx < 0) {
        for (int i = 0; i < s_work_count; i++)
            if (s_works[i].kind == RN_KIND_COMIC_DIRS) { comic_idx = i; break; }
    }
    if (comic_idx >= 0) {
        rn_open_work(comic_idx, false);
        rn_draw_all();
        printf("Comic '%s' chapters: %d (first=%s)\n",
               s_works[comic_idx].name, s_chap_count, s_chap_count > 0 ? s_chapters[0].name : "-");
        snprintf(out, sizeof(out), "%s/06_chapters_comic.png", out_dir); save_png(out);
        rn_open_comic_chapter(0, 0);
        s_host_ms += 16; rn_app_frame(0, 0, 0);
        s_host_ms += 16; rn_app_frame(0, 0, 0);
        snprintf(out, sizeof(out), "%s/07_manga_fullpage.png", out_dir); save_png(out);
        /* Double-tap for 3x HD zoom! (Pump 1 frame if raw deferred zoom preview was shown) */
        host_double_tap(110, 185);
        if (s_pending_zoom_load) {
            snprintf(out, sizeof(out), "%s/08a_manga_zoom_preview.png", out_dir); save_png(out);
            s_host_ms += 16; rn_app_frame(0, 0, 0);
        }
        snprintf(out, sizeof(out), "%s/08_manga_zoom3x.png", out_dir); save_png(out);
        host_double_tap(110, 185); /* zoom out */
        /* Idle frames trigger background 3-slot prefetch */
        for (int f = 0; f < 16; f++) { s_host_ms += 20; rn_app_frame(0, 0, 0); }
        printf("Prefetch ready: ok=%u page=%d\n", s_pref_ok, s_pref_page);
        /* Tap center to open HUD Layer 1, then "更多" for Layer 2 */
        host_tap(120, 216);
        snprintf(out, sizeof(out), "%s/09_manga_hud_l1.png", out_dir); save_png(out);
        host_tap(195, 372);
        snprintf(out, sizeof(out), "%s/09b_manga_hud_l2.png", out_dir); save_png(out);
        /* Back to shelf */
        host_tap(30, 22);
        host_tap(30, 36);
    }

    /* 6. Also render raw comic (R1 漫画原图 or PNG booklet) if present */
    for (int i = 0; i < s_work_count; i++) {
        if (strstr(s_works[i].name, "原图") || strstr(s_works[i].name, "小册子")) {
            rn_open_work(i, false);
            if (s_view == RN_VIEW_CHAPTERS) rn_open_comic_chapter(0, 0);
            s_host_ms += 16; rn_app_frame(0, 0, 0);
            s_host_ms += 16; rn_app_frame(0, 0, 0);
            printf("Raw comic '%s' pages: %d (first=%s)\n", s_works[i].name, s_page_count, s_pages[0].name);
            snprintf(out, sizeof(out), "%s/10_manga_raw_page1.png", out_dir); save_png(out);
            /* Raw double-tap: capture 0ms preview AND final HD zoom */
            host_double_tap(110, 185);
            snprintf(out, sizeof(out), "%s/10b_manga_raw_zoom_preview.png", out_dir); save_png(out);
            s_host_ms += 16; rn_app_frame(0, 0, 0);
            snprintf(out, sizeof(out), "%s/10c_manga_raw_zoom_hd.png", out_dir); save_png(out);
            host_double_tap(110, 185);
            /* Next page (RTL left edge tap) */
            host_tap(30, 216);
            s_host_ms += 16; rn_app_frame(0, 0, 0);
            snprintf(out, sizeof(out), "%s/11_manga_raw_page2.png", out_dir); save_png(out);
            /* Round 5 previews: Raw HUD with "加速本章" capsule + live Chapter Opt modal + Settings Cache Manager */
            host_tap(120, 216);
            snprintf(out, sizeof(out), "%s/17_manga_hud_raw_opt_pill.png", out_dir); save_png(out);
            host_tap(120, 64); /* tap "加速本章" capsule! */
            s_host_ms += 20; rn_app_frame(0, 0, 0);
            s_host_ms += 20; rn_app_frame(0, 0, 0);
            s_host_ms += 20; rn_app_frame(0, 0, 0);
            snprintf(out, sizeof(out), "%s/18_manga_chap_opt_modal.png", out_dir); save_png(out);
            for (int k = 0; k < 25 && s_chap_opt_active; k++) { s_host_ms += 20; rn_app_frame(0, 0, 0); }
            rn_open_settings(RN_VIEW_READ_COMIC);
            rn_draw_all();
            snprintf(out, sizeof(out), "%s/19_settings_cache_manager.png", out_dir); save_png(out);
            host_tap(30, 22);
            /* Back to shelf */
            host_tap(120, 216); host_tap(30, 20);
            if (s_view == RN_VIEW_CHAPTERS) host_tap(30, 36);
            break;
        }
    }

    /* 7. Open TXT work (either RN_KIND_TXT_FILE or RN_KIND_TXT_DIR such as R1 灯塔) */
    for (int i = 0; i < s_work_count; i++) {
        if (s_works[i].kind == RN_KIND_TXT_FILE || s_works[i].kind == RN_KIND_TXT_DIR) {
            rn_open_work(i, false);
            if (s_view == RN_VIEW_CHAPTERS) {
                rn_draw_all();
                snprintf(out, sizeof(out), "%s/11b_chapters_txt.png", out_dir); save_png(out);
                host_tap(100, 120);
                s_host_ms += 16; rn_app_frame(0, 0, 0);
            }
            rn_draw_all();
            printf("TXT novel '%s': size=%u toc_chapters=%d lines_on_p1=%d\n",
                   s_works[i].name, s_txt.file_size, s_txt.toc_count, s_txt.line_count);
            snprintf(out, sizeof(out), "%s/12_novel_txt_clean.png", out_dir); save_png(out);
            /* Tap center for HUD (instant 0ms!) */
            host_tap(120, 216);
            snprintf(out, sizeof(out), "%s/13_novel_txt_hud.png", out_dir); save_png(out);
            /* Expand Layer 2 -> Night mode -> dismiss HUD */
            host_tap(195, 372);
            host_tap(91, 325);
            host_tap(120, 120);
            snprintf(out, sizeof(out), "%s/14_novel_txt_night.png", out_dir); save_png(out);
            /* Turn page forward & back */
            host_tap(210, 216);
            uint32_t off2 = s_txt.cur_off;
            host_tap(30, 216);
            printf("TXT page turn roundtrip: p1_off=%u p2_off=%u back_off=%u\n",
                   s_txt.bom_off, off2, s_txt.cur_off);
            /* Open TOC / Chapters via HUD top-right */
            host_tap(120, 216); host_tap(205, 20);
            snprintf(out, sizeof(out), "%s/15_novel_toc.png", out_dir); save_png(out);
            /* Back to shelf */
            host_tap(30, 36);
            if (s_view == RN_VIEW_READ_TXT) { host_tap(120, 216); host_tap(30, 20); }
            if (s_view == RN_VIEW_CHAPTERS) host_tap(30, 36);
            break;
        }
    }

    /* Switch back to Day Warm Gold and capture Shelf with Recent Hero Card */
    host_tap(205, 36); host_tap(60, 212); host_tap(30, 22);
    for (int i = 0; i < 10; i++) { s_host_ms += 16; rn_app_frame(0, 0, 0); }
    snprintf(out, sizeof(out), "%s/16_shelf_with_recent.png", out_dir); save_png(out);

    /* Simulate full relaunch (hb_raw_init again) — ASan checks zero leaks / zero crashes! */
    rn_app_init(RN_SCREEN_W, RN_SCREEN_H);
    for (int i = 0; i < 6; i++) { s_host_ms += 16; rn_app_frame(0, 0, 0); }
    printf("Relaunch OK! recent_work=%d (%s) pct=%u%%\n",
           s_recent_work, s_recent_work >= 0 ? s_works[s_recent_work].name : "none",
           s_recent_work >= 0 ? s_works[s_recent_work].last_pct : 0);
    rn_free_zoom();
    rn_opt_buf_free();
    rn_jpg_job_cancel();
    if (s_jpg_job) { rn_free(s_jpg_job); s_jpg_job = 0; }
    for (int i = 0; i < RN_FIT_SLOTS; i++) {
        if (s_fit_pool[i]) { rn_free(s_fit_pool[i]); s_fit_pool[i] = 0; }
    }
    s_fit_buf = 0;
    s_prefetch_buf = 0;
    if (s_ui_pool)      { rn_free(s_ui_pool);      s_ui_pool = 0; }
    rn_close_txt_safe();
    printf("ALL HOST TESTS PASSED!\n");
    return 0;
}
