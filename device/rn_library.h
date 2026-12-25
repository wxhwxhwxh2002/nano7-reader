/*
 * rn_library.h — Dynamic FAT32 library scanner, natural numeric sorter,
 * persistent preferences/progress store, and RGB565 cover thumbnail cache.
 *
 * Scans /Books (falling back to /Data/Reader) with ZERO hard 12-book / 128-chapter cap:
 *  - Up to 128 works (TXT files, TXT chapter folders, 1-level comics, 2-level manga)
 *  - Up to 512 chapters per work
 *  - Up to 1024 image pages per chapter
 *  - Filters macOS ._*, .DS_Store, __MACOSX, and non-media helper folders (gui/, __pycache__/)
 */
#ifndef RN_LIBRARY_H
#define RN_LIBRARY_H

#include "rn_platform.h"
#include "rn_img_decode.h"

#define RN_MAX_WORKS     96
#define RN_MAX_CHAPTERS  384
#define RN_MAX_IMG_PAGES 512
#define RN_NAME_CAP      64
#define RN_PATH_CAP      192

#define RN_THUMB_W       44
#define RN_THUMB_H       60
#define RN_THUMB_BYTES   (RN_THUMB_W * RN_THUMB_H * 2)

#define RN_STATE_DIR     "/Data/ReaderNext"
#define RN_PREFS_PATH    "/Data/ReaderNext/prefs.rnp"
#define RN_PROG_DIR      "/Data/ReaderNext/prog"
#define RN_THUMB_DIR     "/Data/ReaderNext/thumbs"

typedef enum {
    RN_KIND_TXT_FILE   = 0,  /* Single .txt novel */
    RN_KIND_TXT_DIR    = 1,  /* Folder of .txt chapters (e.g. EPUB export) */
    RN_KIND_COMIC_FLAT = 2,  /* Folder containing images directly */
    RN_KIND_COMIC_DIRS = 3,  /* Folder containing chapter subfolders of images */
} rn_work_kind_t;

typedef struct {
    char           name[RN_NAME_CAP];
    char           path[RN_PATH_CAP];
    char           cover_path[RN_PATH_CAP];
    uint64_t       id_hash;
    uint64_t       recent_id, disk_chapter;
    uint32_t       sequence;
    uint8_t        legacy_ok, has_legacy;
    uint8_t        kind;
    uint16_t       item_count;     /* chapters (for dirs) or KB (for txt) */
    uint8_t        last_pct;       /* cached 0..100 for bookshelf bar */
    uint16_t       last_chapter;
    uint32_t       last_pos;       /* page index or byte offset */
    uint8_t        rtl;            /* 1 = manga right-to-left */
} rn_work_t;

typedef struct {
    char           name[RN_NAME_CAP];
    char           path[RN_PATH_CAP];
    uint32_t       hash32;
    uint16_t       page_count;
    uint32_t       saved_pos, sequence;
    uint64_t       id;
    uint16_t       x, y;
    uint8_t        loaded, zoom, land;
    uint8_t        done;
    uint8_t        started;
} rn_chapter_t;

typedef struct {
    char           name[RN_NAME_CAP];
} rn_page_entry_t;

typedef struct {
    uint32_t magic;       /* 'RNP1' */
    uint32_t version;     /* 1 */
    uint8_t  theme;       /* 0=Ink, 1=WarmGold, 2=iOS6, 3=Midnight */
    uint8_t  night;       /* 0=Day, 1=Night */
    uint8_t  font_sz;     /* 0..3 */
    uint8_t  brightness;  /* 10..100 */
    uint8_t  reserved[2]; /* little-endian uint16_t font_tag (0 = built-in system font) */
    uint8_t  pad[2];
    uint32_t last_hash_lo;
    uint32_t last_hash_hi;
    uint32_t crc;
} rn_prefs_t;

static inline uint16_t rn_prefs_get_font_tag(const rn_prefs_t *p)
{
    return (uint16_t)p->reserved[0] | ((uint16_t)p->reserved[1] << 8);
}

static inline void rn_prefs_set_font_tag(rn_prefs_t *p, uint16_t tag)
{
    p->reserved[0] = (uint8_t)(tag & 0xFFu);
    p->reserved[1] = (uint8_t)((tag >> 8) & 0xFFu);
}

static inline uint64_t rn_prefs_get_last_hash(const rn_prefs_t *p)
{
    return (uint64_t)p->last_hash_lo | ((uint64_t)p->last_hash_hi << 32);
}

static inline void rn_prefs_set_last_hash(rn_prefs_t *p, uint64_t h)
{
    p->last_hash_lo = (uint32_t)(h & 0xFFFFFFFFu);
    p->last_hash_hi = (uint32_t)(h >> 32);
}

typedef struct {
    uint32_t magic;       /* 'RNB1' */
    uint32_t version;     /* 1 */
    uint8_t  rtl;
    uint8_t  last_pct;
    uint16_t last_chapter;
    uint32_t last_pos;
    uint32_t bookmark_pos;
    uint16_t bookmark_chap;
    uint16_t n_chaps;
    uint32_t crc;
} rn_work_save_hdr_t;

typedef struct {
    uint32_t chap_hash;
    uint32_t pos;         /* page index or txt byte_off */
    uint16_t total;
    uint8_t  done;
    uint8_t  started;
} rn_chap_save_t;

static inline uint32_t rn_fnv32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    while (len--) h = (h ^ *p++) * 16777619u;
    return h;
}

static inline uint64_t rn_hash_part(uint64_t h, const char *s)
{
    while (*s) {
        uint8_t c = (uint8_t)*s++;
        if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
        h = (h ^ c) * 1099511628211ull;
    }
    return h;
}

static uint64_t rn_fnv64_str(const char *s)
{
    return rn_hash_part(14695981039346656037ull, s);
}

static uint64_t rn_id(const char *prefix, const char *relative)
{
    return rn_hash_part(rn_fnv64_str(prefix), relative);
}

static void rn_hex64(uint64_t v, char out[17])
{
    static const char hx[] = "0123456789abcdef";
    for (int i = 15; i >= 0; i--) { out[i] = hx[v & 0xFu]; v >>= 4; }
    out[16] = 0;
}

static void rn_path_join(char *out, int cap, const char *a, const char *b)
{
    if (strlen(a) + 1 + strlen(b) >= (size_t)cap) { out[0] = 0; return; }
    int i = 0;
    while (a[i] && i < cap - 1) { out[i] = a[i]; i++; }
    if (i > 0 && out[i - 1] != '/' && i < cap - 1) out[i++] = '/';
    int j = 0;
    while (b[j] && i < cap - 1) { out[i++] = b[j++]; }
    out[i] = 0;
}

static void rn_copy_str(char *dst, int cap, const char *src)
{
    int i = 0;
    while (src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static bool rn_has_ext(const char *name, const char *ext)
{
    size_t nl = strlen(name), el = strlen(ext);
    if (nl <= el) return false;
    const char *p = name + (nl - el);
    for (size_t i = 0; i < el; i++) {
        char a = p[i], b = ext[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return false;
    }
    return true;
}

static inline bool rn_is_image_name(const char *name)
{
    return rn_has_ext(name, ".jpg") || rn_has_ext(name, ".jpeg") || rn_has_ext(name, ".png");
}

static inline bool rn_is_txt_name(const char *name)
{
    return rn_has_ext(name, ".txt");
}

static inline bool rn_is_cover_name(const char *name)
{
    return (rn_has_ext(name, ".jpg") || rn_has_ext(name, ".jpeg") || rn_has_ext(name, ".png")) &&
           ((name[0] == 'c' || name[0] == 'C') && (name[1] == 'o' || name[1] == 'O') &&
            (name[2] == 'v' || name[2] == 'V') && (name[3] == 'e' || name[3] == 'E') &&
            (name[4] == 'r' || name[4] == 'R') && name[5] == '.');
}

static inline bool rn_skip_entry(const char *name)
{
    if (!name || !name[0] || name[0] == '.') return true;
    if (strcmp(name, "__MACOSX") == 0 || strcmp(name, "__pycache__") == 0 ||
        strcmp(name, "gui") == 0 || strcmp(name, "node_modules") == 0)
        return true;
    return false;
}

/* Natural numeric comparison: "2mg" < "10mg" < "117mg", "01.jpg" < "2.jpg" < "10.jpg" */
static int rn_natcmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            uint64_t va = 0, vb = 0;
            int la = 0, lb = 0;
            while (*a == '0') { a++; la++; }
            while (*b == '0') { b++; lb++; }
            while (*a >= '0' && *a <= '9') { va = va * 10u + (uint64_t)(*a++ - '0'); la++; }
            while (*b >= '0' && *b <= '9') { vb = vb * 10u + (uint64_t)(*b++ - '0'); lb++; }
            if (va != vb) return va < vb ? -1 : 1;
            if (la != lb) return la < lb ? -1 : 1;
        } else {
            unsigned char ca = (unsigned char)*a++;
            unsigned char cb = (unsigned char)*b++;
            if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
            if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
            if (ca != cb) return ca < cb ? -1 : 1;
        }
    }
    return *a ? 1 : (*b ? -1 : 0);
}

static uint8_t s_long_name_skipped;

static bool rn_next_library_entry(rn_dir_t *dir, char *name, int cap, bool *is_dir)
{
    char full[RN_NAME_CAP + 1];
    while (rn_dir_next(dir, full, sizeof(full), is_dir)) {
        if (strlen(full) < (size_t)cap) { strcpy(name, full); return true; }
        s_long_name_skipped = 1;
    }
    return false;
}

/* Count direct image files inside a directory and optionally capture first image path */
static int rn_dir_peek_media(const char *dir_path, int *img_cnt, int *txt_cnt, int *sub_cnt,
                             char first_img[RN_PATH_CAP], char cover_img[RN_PATH_CAP])
{
    *img_cnt = 0; *txt_cnt = 0; *sub_cnt = 0;
    first_img[0] = 0; cover_img[0] = 0;
    char best_img[RN_NAME_CAP];
    best_img[0] = 0;

    rn_dir_t d;
    if (!rn_dir_open(&d, dir_path)) return 0;
    char name[RN_NAME_CAP];
    bool is_dir = false;
    while (rn_next_library_entry(&d, name, sizeof(name), &is_dir)) {
        if (rn_skip_entry(name)) continue;
        if (is_dir) {
            (*sub_cnt)++;
        } else if (rn_is_image_name(name)) {
            if (rn_is_cover_name(name)) {
                rn_path_join(cover_img, RN_PATH_CAP, dir_path, name);
            } else {
                (*img_cnt)++;
                if (!best_img[0] || rn_natcmp(name, best_img) < 0)
                    rn_copy_str(best_img, sizeof(best_img), name);
            }
        } else if (rn_is_txt_name(name)) {
            (*txt_cnt)++;
        }
    }
    rn_dir_close(&d);
    if (best_img[0]) rn_path_join(first_img, RN_PATH_CAP, dir_path, best_img);
    return *img_cnt + *txt_cnt + *sub_cnt;
}

static void rn_ensure_state_dirs(void)
{
    rn_fs_mkdir("/Data");
    rn_fs_mkdir(RN_STATE_DIR);
    rn_fs_mkdir(RN_PROG_DIR);
    rn_fs_mkdir(RN_THUMB_DIR);
}

static void rn_prefs_defaults(rn_prefs_t *p)
{
    memset(p, 0, sizeof(*p));
    p->magic      = 0x31504E52u; /* 'RNP1' */
    p->version    = 1;
    p->theme      = 0;  /* Neutral E-Ink Swiss default (pairs with every Nano 7 color) */
    p->night      = 0;
    p->font_sz    = 1;  /* Medium */
    p->brightness = 65;
}

static void rn_prefs_load(rn_prefs_t *p)
{
    rn_prefs_defaults(p);
    rn_prefs_t tmp;
    if (rn_fs_read_all(RN_PREFS_PATH, &tmp, sizeof(tmp)) == sizeof(tmp) &&
        tmp.magic == 0x31504E52u && tmp.version == 1 &&
        tmp.crc == rn_fnv32(&tmp, offsetof(rn_prefs_t, crc))) {
        if (tmp.theme < 4 && tmp.night <= 1 && tmp.font_sz < 4 && tmp.brightness <= 100) {
            *p = tmp;
        }
    }
}

static bool rn_prefs_save(rn_prefs_t *p)
{
    rn_ensure_state_dirs();
    p->magic = 0x31504E52u;
    p->version = 1;
    p->crc = rn_fnv32(p, offsetof(rn_prefs_t, crc));
    return rn_fs_write_all(RN_PREFS_PATH, p, sizeof(*p));
}

static void rn_work_prog_path(uint64_t hash, char out[RN_PATH_CAP])
{
    char hx[17];
    rn_hex64(hash, hx);
    char leaf[24];
    rn_copy_str(leaf, sizeof(leaf), hx);
    strcat(leaf, ".rnb");
    rn_path_join(out, RN_PATH_CAP, RN_PROG_DIR, leaf);
}

static void rn_work_thumb_path(uint64_t hash, char out[RN_PATH_CAP])
{
    char hx[17];
    rn_hex64(hash, hx);
    char leaf[24];
    rn_copy_str(leaf, sizeof(leaf), hx);
    strcat(leaf, ".rnt");
    rn_path_join(out, RN_PATH_CAP, RN_THUMB_DIR, leaf);
}

#include "rn_checkpoint.h"

static void rn_work_load_summary(rn_work_t *w)
{
    char path[RN_PATH_CAP];
    rn_work_prog_path(rn_fnv64_str(w->name), path);
    rn_work_save_hdr_t hdr;
    w->has_legacy = w->legacy_ok &&
        rn_fs_read_all(path, &hdr, sizeof(hdr)) == sizeof(hdr) && hdr.magic == 0x31424E52u &&
        hdr.version == 1 && hdr.n_chaps <= RN_MAX_CHAPTERS &&
        rn_fs_size(path) == sizeof(hdr) + hdr.n_chaps * sizeof(rn_chap_save_t) &&
        hdr.crc == rn_fnv32(&hdr, sizeof(hdr) - 4);
    rn_checkpoint_t r;
    if (rn_checkpoint_read(w->id_hash, 0, !w->has_legacy, &r)) {
        w->sequence = r.sequence;
        w->recent_id = r.chapter;
        w->disk_chapter = r.sequence ? r.chapter : 0;
        /* The work pointer changes only on chapter switches. The chapter
         * checkpoint carries the current work percentage and direction. */
        rn_checkpoint_t latest;
        if (w->disk_chapter && rn_checkpoint_read(w->id_hash, r.chapter, false, &latest)) r = latest;
        w->last_pos = r.pos; w->rtl = !!(r.flags & RN_RTL); w->last_pct = r.pct;
    } else if (w->has_legacy) {
        w->rtl = !!hdr.rtl; w->last_pct = hdr.last_pct <= 100 ? hdr.last_pct : 0;
        w->last_pos = hdr.last_pos;
    }
}

/* Scan root library directory (/Books preferred, fallback /Data/Reader) */
static int rn_library_scan(const char *root_dir, rn_work_t *works, int max_works)
{
    int count = 0;
    rn_dir_t d;
    if (!rn_dir_open(&d, root_dir)) return 0;

    char name[RN_NAME_CAP];
    bool is_dir = false;
    while (count < max_works && rn_next_library_entry(&d, name, sizeof(name), &is_dir)) {
        if (rn_skip_entry(name)) continue;
        char full[RN_PATH_CAP];
        rn_path_join(full, sizeof(full), root_dir, name);

        if (!is_dir) {
            if (!rn_is_txt_name(name)) continue;
            rn_work_t *w = &works[count++];
            memset(w, 0, sizeof(*w));
            /* Strip .txt extension for clean display title */
            rn_copy_str(w->name, sizeof(w->name), name);
            size_t nl = strlen(w->name);
            if (nl > 4) w->name[nl - 4] = 0;
            rn_copy_str(w->path, sizeof(w->path), full);
            w->kind = RN_KIND_TXT_FILE;
            uint32_t sz = rn_fs_size(full);
            w->item_count = (uint16_t)((sz + 1023u) / 1024u);
        } else {
            int imgs = 0, txts = 0, subs = 0;
            char first_img[RN_PATH_CAP], cover_img[RN_PATH_CAP];
            rn_dir_peek_media(full, &imgs, &txts, &subs, first_img, cover_img);

            if (imgs > 0) {
                rn_work_t *w = &works[count++];
                memset(w, 0, sizeof(*w));
                rn_copy_str(w->name, sizeof(w->name), name);
                rn_copy_str(w->path, sizeof(w->path), full);
                rn_copy_str(w->cover_path, sizeof(w->cover_path), cover_img[0] ? cover_img : first_img);
                w->kind = RN_KIND_COMIC_FLAT;
                w->item_count = (uint16_t)(imgs > 65535 ? 65535 : imgs);
                w->rtl = 1; /* Default manga RTL; overridden if saved */
            } else if (txts > 0 && subs == 0) {
                rn_work_t *w = &works[count++];
                memset(w, 0, sizeof(*w));
                rn_copy_str(w->name, sizeof(w->name), name);
                rn_copy_str(w->path, sizeof(w->path), full);
                if (cover_img[0]) rn_copy_str(w->cover_path, sizeof(w->cover_path), cover_img);
                w->kind = RN_KIND_TXT_DIR;
                w->item_count = (uint16_t)(txts > 65535 ? 65535 : txts);
            } else if (subs > 0) {
                /* Fast shallow boot scan: count subfolder names directly, only peek the
                 * earliest natural subfolder to verify images & grab its cover! Avoids
                 * opening 113+ subfolders on FAT32 during startup! */
                int sub_total = 0;
                char best_chap[RN_NAME_CAP]; best_chap[0] = 0;
                rn_dir_t sd;
                if (rn_dir_open(&sd, full)) {
                    char sname[RN_NAME_CAP];
                    bool sis_dir = false;
                    while (rn_next_library_entry(&sd, sname, sizeof(sname), &sis_dir)) {
                        if (!sis_dir || rn_skip_entry(sname)) continue;
                        sub_total++;
                        if (!best_chap[0] || rn_natcmp(sname, best_chap) < 0)
                            rn_copy_str(best_chap, sizeof(best_chap), sname);
                    }
                    rn_dir_close(&sd);
                }
                if (sub_total > 0 && best_chap[0]) {
                    char sfull[RN_PATH_CAP], sfirst[RN_PATH_CAP], scov[RN_PATH_CAP];
                    rn_path_join(sfull, sizeof(sfull), full, best_chap);
                    int si = 0, st = 0, ss = 0;
                    rn_dir_peek_media(sfull, &si, &st, &ss, sfirst, scov);
                    if (si > 0) {
                        rn_work_t *w = &works[count++];
                        memset(w, 0, sizeof(*w));
                        rn_copy_str(w->name, sizeof(w->name), name);
                        rn_copy_str(w->path, sizeof(w->path), full);
                        rn_copy_str(w->cover_path, sizeof(w->cover_path),
                                    cover_img[0] ? cover_img : (scov[0] ? scov : sfirst));
                        w->kind = RN_KIND_COMIC_DIRS;
                        w->item_count = (uint16_t)(sub_total > 65535 ? 65535 : sub_total);
                        w->rtl = 1;
                    }
                }
            }
        }
    }
    rn_dir_close(&d);

    for (int i = 0; i < count; ++i) {
        rn_work_t *w = &works[i];
        w->id_hash = rn_id(w->kind == RN_KIND_TXT_FILE ? "w/f/" : "w/d/", w->path + strlen(root_dir) + 1);
        w->legacy_ok = 1;
        uint64_t old = rn_fnv64_str(w->name);
        for (int j = 0; j < count; ++j)
            if (i != j && rn_fnv64_str(works[j].name) == old) w->legacy_ok = 0;
        rn_work_load_summary(w);
        if (w->kind == RN_KIND_COMIC_FLAT || w->kind == RN_KIND_COMIC_DIRS) {
            rn_checkpoint_t direction;
            if (rn_checkpoint_read(w->id_hash, rn_fnv64_str("option/rtl"), false, &direction))
                w->rtl = !!(direction.flags & RN_RTL);
        }
    }

    /* Insertion sort works naturally by name */
    for (int i = 1; i < count; i++) {
        rn_work_t key = works[i];
        int j = i - 1;
        while (j >= 0 && rn_natcmp(works[j].name, key.name) > 0) {
            works[j + 1] = works[j];
            j--;
        }
        works[j + 1] = key;
    }
    return count;
}

/* Scan chapters of a work (sorted naturally) */
static int rn_scan_chapters(rn_work_t *w, rn_chapter_t *chaps, int max_chaps)
{
    int count = 0;
    if (w->kind == RN_KIND_COMIC_FLAT || w->kind == RN_KIND_TXT_FILE) {
        rn_chapter_t *c = &chaps[count++];
        memset(c, 0, sizeof(*c));
        rn_copy_str(c->name, sizeof(c->name), w->name);
        rn_copy_str(c->path, sizeof(c->path), w->path);
        c->hash32 = rn_fnv32(c->name, strlen(c->name));
        c->id = rn_fnv64_str("c/r");
        c->saved_pos = w->last_pos;
        c->started = w->has_legacy;
        c->page_count = w->kind == RN_KIND_COMIC_FLAT ? w->item_count : 0;
        return count;
    }

    rn_dir_t d;
    if (!rn_dir_open(&d, w->path)) return 0;
    char name[RN_NAME_CAP];
    bool is_dir = false;
    while (count < max_chaps && rn_next_library_entry(&d, name, sizeof(name), &is_dir)) {
        if (rn_skip_entry(name)) continue;
        if (w->kind == RN_KIND_COMIC_DIRS && is_dir) {
            rn_chapter_t *c = &chaps[count++];
            memset(c, 0, sizeof(*c));
            rn_copy_str(c->name, sizeof(c->name), name);
            rn_path_join(c->path, sizeof(c->path), w->path, name);
            c->id = rn_id(is_dir ? "c/d/" : "c/f/", name);
            c->hash32 = rn_fnv32(c->name, strlen(c->name));
            c->page_count = 0; /* populated from saved progress or on open (0 FAT32 stat cost!) */
        } else if (w->kind == RN_KIND_TXT_DIR && !is_dir && rn_is_txt_name(name)) {
            rn_chapter_t *c = &chaps[count++];
            memset(c, 0, sizeof(*c));
            rn_copy_str(c->name, sizeof(c->name), name);
            size_t nl = strlen(c->name);
            if (nl > 4) c->name[nl - 4] = 0;
            rn_path_join(c->path, sizeof(c->path), w->path, name);
            c->id = rn_id(is_dir ? "c/d/" : "c/f/", name);
            c->hash32 = rn_fnv32(c->name, strlen(c->name));
            c->page_count = 1;
        }
    }
    rn_dir_close(&d);

    /* Shell sort chapters naturally (fast even for 512 chapters!) */
    for (int gap = count / 2; gap > 0; gap /= 2) {
        for (int i = gap; i < count; i++) {
            rn_chapter_t key = chaps[i];
            int j = i;
            while (j >= gap && rn_natcmp(chaps[j - gap].name, key.name) > 0) {
                chaps[j] = chaps[j - gap];
                j -= gap;
            }
            chaps[j] = key;
        }
    }

    /* Overlay saved chapter progress if present */
    char ppath[RN_PATH_CAP];
    if (!w->has_legacy) return count;
    rn_work_prog_path(rn_fnv64_str(w->name), ppath);
    uint32_t fsz = rn_fs_size(ppath);
    if (fsz >= sizeof(rn_work_save_hdr_t) && fsz <= sizeof(rn_work_save_hdr_t) + RN_MAX_CHAPTERS * sizeof(rn_chap_save_t)) {
        uint8_t *buf = (uint8_t *)rn_alloc(fsz);
        if (buf) {
            if (rn_fs_read_all(ppath, buf, fsz) == fsz) {
                const rn_work_save_hdr_t *hdr = (const rn_work_save_hdr_t *)buf;
                if (hdr->magic == 0x31424E52u && hdr->version == 1 &&
                    hdr->crc == rn_fnv32(hdr, sizeof(*hdr) - 4)) {
                    int ns = hdr->n_chaps;
                    if (sizeof(*hdr) + (size_t)ns * sizeof(rn_chap_save_t) <= fsz) {
                        const rn_chap_save_t *cs = (const rn_chap_save_t *)(buf + sizeof(*hdr));
                        for (int i = 0; i < count; i++) {
                            for (int j = 0; j < ns; j++) {
                                if (cs[j].chap_hash == chaps[i].hash32) {
                                    int matches = 0;
                                    for (int k = 0; k < count; k++) matches += chaps[k].hash32 == cs[j].chap_hash;
                                    for (int k = 0; k < ns; k++) if (k != j && cs[k].chap_hash == cs[j].chap_hash) matches++;
                                    if (matches != 1) break;
                                    chaps[i].saved_pos = cs[j].pos;
                                    if (j == hdr->last_chapter) {
                                        if (!w->recent_id) w->recent_id = chaps[i].id;
                                        chaps[i].saved_pos = hdr->last_pos;
                                    }
                                    if (cs[j].total > 0) chaps[i].page_count = cs[j].total;
                                    chaps[i].done = cs[j].done;
                                    chaps[i].started = cs[j].started;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            rn_free(buf);
        }
    }
    return count;
}

/* Scan image page filenames inside one comic chapter directory (sorted naturally) */
static int rn_scan_comic_pages(const char *chap_dir, rn_page_entry_t *pages, int max_pages)
{
    int count = 0;
    rn_dir_t d;
    if (!rn_dir_open(&d, chap_dir)) return 0;
    char name[RN_NAME_CAP];
    bool is_dir = false;
    while (count < max_pages && rn_next_library_entry(&d, name, sizeof(name), &is_dir)) {
        if (is_dir || rn_skip_entry(name) || !rn_is_image_name(name) || rn_is_cover_name(name))
            continue;
        rn_copy_str(pages[count++].name, RN_NAME_CAP, name);
    }
    rn_dir_close(&d);

    for (int gap = count / 2; gap > 0; gap /= 2) {
        for (int i = gap; i < count; i++) {
            rn_page_entry_t key = pages[i];
            int j = i;
            while (j >= gap && rn_natcmp(pages[j - gap].name, key.name) > 0) {
                pages[j] = pages[j - gap];
                j -= gap;
            }
            pages[j] = key;
        }
    }
    return count;
}

/* Fast zero-decode cache lookup for already-saved 44x60 .rnt thumbnails (safe in hb_raw_init!) */
static bool rn_load_cached_thumb_only(const rn_work_t *w, uint16_t out[RN_THUMB_W * RN_THUMB_H])
{
    if (!w->cover_path[0]) return false;
    char tpath[RN_PATH_CAP];
    rn_work_thumb_path(w->id_hash, tpath);
    return rn_fs_read_all(tpath, out, RN_THUMB_BYTES) == RN_THUMB_BYTES;
}

/* Load or decode+cache a 44x60 RGB565 cover thumbnail.
 * Never blocks UI thread decoding giant >400 KB PNGs as tiny thumbnails! */
static bool rn_load_work_thumb(const rn_work_t *w, uint16_t out[RN_THUMB_W * RN_THUMB_H], uint16_t bg565)
{
    if (rn_load_cached_thumb_only(w, out)) return true;
    if (!w->cover_path[0]) return false;
    char tpath[RN_PATH_CAP];
    rn_work_thumb_path(w->id_hash, tpath);
    if (rn_has_ext(w->cover_path, ".png") && rn_fs_size(w->cover_path) > 400u * 1024u) {
        return false;
    }
    if (rn_decode_image_rgb565(w->cover_path, out, RN_THUMB_W, RN_THUMB_H, true, false, bg565, 0, 0)) {
        rn_ensure_state_dirs();
        rn_fs_write_all(tpath, out, RN_THUMB_BYTES);
        return true;
    }
    return false;
}

#endif /* RN_LIBRARY_H */
