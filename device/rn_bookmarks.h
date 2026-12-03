/*
 * rn_bookmarks.h — Atomic, checksummed per-work manual bookmark store for Reader Next.
 *
 * Persistence:
 *   /Data/ReaderNext/prog/<work_id_hex16>.bm.a / .bm.b (alternating atomic files)
 *   - Uses work_id + chapter_id (FNV-1a 64 per ROUND1.md Section 1) so reordering or
 *     inserting earlier chapters never breaks saved bookmarks.
 *   - Full-record FNV-1a 32 checksum + monotonic sequence number: a partial/corrupt
 *     write on sudden Home exit transparently falls back to the intact previous copy.
 *   - Zero heap allocations and zero large stack frames (uses static scratch buffer).
 */
#ifndef RN_BOOKMARKS_H
#define RN_BOOKMARKS_H

#include "rn_library.h"

#define RN_BOOKMARK_MAGIC  0x314D4E52u /* 'RNM1' */
#define RN_MAX_BOOKMARKS   32
#define RN_BM_LABEL_CAP    48

typedef struct {
    uint64_t chapter;
    uint32_t pos;       /* TXT UTF-8 byte offset or comic 0-based page index */
    uint16_t pages;     /* comic page count snapshot (0 for TXT) */
    uint8_t  pct;       /* 0..100 progress snapshot */
    uint8_t  kind;      /* 0 = TXT, 1 = Comic */
    char     label[RN_BM_LABEL_CAP];
} rn_bookmark_t;
_Static_assert(sizeof(rn_bookmark_t) == 64, "bookmark entry layout");

typedef struct {
    uint32_t      magic;
    uint32_t      sequence;
    uint64_t      work;
    uint16_t      count;
    uint16_t      reserved;
    uint32_t      reserved2;
    rn_bookmark_t items[RN_MAX_BOOKMARKS];
    uint32_t      check;
    uint32_t      tail_magic;
} rn_bookmark_store_t;
_Static_assert(sizeof(rn_bookmark_store_t) == 24 + RN_MAX_BOOKMARKS * 64 + 8 &&
               offsetof(rn_bookmark_store_t, items) == 24 &&
               offsetof(rn_bookmark_store_t, check) == 24 + RN_MAX_BOOKMARKS * 64,
               "bookmark store layout");

static rn_bookmark_store_t s_rn_bm_io_scratch;

static inline void rn_bm_path(char out[RN_PATH_CAP], uint64_t work, const char *suffix)
{
    char leaf[32];
    rn_hex64(work, leaf);
    strcat(leaf, suffix);
    rn_path_join(out, RN_PATH_CAP, RN_PROG_DIR, leaf);
}

static inline bool rn_bm_valid(const rn_bookmark_store_t *s, uint64_t work)
{
    if (!s || s->magic != RN_BOOKMARK_MAGIC || s->tail_magic != RN_BOOKMARK_MAGIC ||
        s->work != work || s->count > RN_MAX_BOOKMARKS ||
        s->reserved != 0u || s->reserved2 != 0u) return false;
    if (s->check != rn_fnv32(s, offsetof(rn_bookmark_store_t, check))) return false;
    for (uint16_t i = 0; i < s->count; i++) {
        if (!s->items[i].chapter || s->items[i].pct > 100u || s->items[i].kind > 1u)
            return false;
    }
    return true;
}

static inline void rn_bm_init_empty(rn_bookmark_store_t *st, uint64_t work)
{
    memset(st, 0, sizeof(*st));
    st->magic      = RN_BOOKMARK_MAGIC;
    st->tail_magic = RN_BOOKMARK_MAGIC;
    st->work       = work;
}

static inline bool rn_bm_load(rn_bookmark_store_t *st, uint64_t work)
{
    rn_bm_init_empty(st, work);
    if (!work) return false;

    static const char *const tails[2] = { ".bm.a", ".bm.b" };
    bool found = false;
    for (int i = 0; i < 2; i++) {
        char path[RN_PATH_CAP];
        rn_bm_path(path, work, tails[i]);
        if (rn_fs_read_all(path, &s_rn_bm_io_scratch, sizeof(s_rn_bm_io_scratch)) !=
            sizeof(s_rn_bm_io_scratch)) continue;
        if (!rn_bm_valid(&s_rn_bm_io_scratch, work)) continue;
        if (!found || (int32_t)(s_rn_bm_io_scratch.sequence - st->sequence) > 0) {
            *st = s_rn_bm_io_scratch;
            found = true;
        }
    }
    if (found) {
        for (uint16_t i = 0; i < st->count; i++)
            st->items[i].label[RN_BM_LABEL_CAP - 1] = 0;
    }
    return found;
}

static inline bool rn_bm_save(rn_bookmark_store_t *st)
{
    if (!st || !st->work || st->count > RN_MAX_BOOKMARKS) return false;
    rn_fs_mkdir(RN_STATE_DIR);
    rn_fs_mkdir(RN_PROG_DIR);

    s_rn_bm_io_scratch = *st;
    s_rn_bm_io_scratch.magic      = RN_BOOKMARK_MAGIC;
    s_rn_bm_io_scratch.tail_magic = RN_BOOKMARK_MAGIC;
    s_rn_bm_io_scratch.reserved   = 0u;
    s_rn_bm_io_scratch.reserved2  = 0u;
    s_rn_bm_io_scratch.sequence   = st->sequence + 1u;
    for (uint16_t i = s_rn_bm_io_scratch.count; i < RN_MAX_BOOKMARKS; i++)
        memset(&s_rn_bm_io_scratch.items[i], 0, sizeof(s_rn_bm_io_scratch.items[i]));
    for (uint16_t i = 0; i < s_rn_bm_io_scratch.count; i++)
        s_rn_bm_io_scratch.items[i].label[RN_BM_LABEL_CAP - 1] = 0;
    s_rn_bm_io_scratch.check = rn_fnv32(&s_rn_bm_io_scratch,
                                        offsetof(rn_bookmark_store_t, check));

    char path[RN_PATH_CAP];
    rn_bm_path(path, st->work, (s_rn_bm_io_scratch.sequence & 1u) ? ".bm.b" : ".bm.a");
    if (!rn_fs_write_all(path, &s_rn_bm_io_scratch, sizeof(s_rn_bm_io_scratch)))
        return false;
    st->sequence = s_rn_bm_io_scratch.sequence;
    st->check    = s_rn_bm_io_scratch.check;
    return true;
}

/* Copy UTF-8 snippet safely on codepoint boundaries, skipping leading spaces/ideographic spaces. */
static inline void rn_bm_utf8_copy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    dst[0] = 0;
    if (!src) return;
    const uint8_t *p = (const uint8_t *)src;
    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; continue; }
        if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x80) { p += 3; continue; } /* U+3000 */
        break;
    }
    size_t out = 0;
    while (*p && out + 1 < cap) {
        if (*p == '\r' || *p == '\n') break;
        uint8_t c = *p;
        size_t clen = 1;
        if ((c & 0x80u) == 0x00u)      clen = 1;
        else if ((c & 0xE0u) == 0xC0u) clen = 2;
        else if ((c & 0xF0u) == 0xE0u) clen = 3;
        else if ((c & 0xF8u) == 0xF0u) clen = 4;
        else { p++; continue; }
        /* Ensure full codepoint exists in src and fits in dst */
        bool valid = true;
        for (size_t k = 1; k < clen; k++) {
            if ((p[k] & 0xC0u) != 0x80u) { valid = false; break; }
        }
        if (!valid) { p++; continue; }
        if (out + clen >= cap) break;
        for (size_t k = 0; k < clen; k++) dst[out++] = (char)p[k];
        p += clen;
    }
    dst[out] = 0;
}

static inline int rn_bm_chap_order(uint64_t chap_id, const rn_chapter_t *chaps, int chap_count)
{
    for (int i = 0; i < chap_count; i++) {
        if (chaps[i].id == chap_id) return i;
    }
    return 0x7FFFFFFF;
}

static inline int rn_bm_find_comic(const rn_bookmark_store_t *st, uint64_t chapter, uint32_t page)
{
    if (!st) return -1;
    for (int i = 0; i < (int)st->count; i++) {
        if (st->items[i].chapter == chapter && st->items[i].pos == page) return i;
    }
    return -1;
}

static inline int rn_bm_find_txt(const rn_bookmark_store_t *st, uint64_t chapter,
                                 uint32_t start_off, uint32_t end_off)
{
    if (!st) return -1;
    if (end_off <= start_off) end_off = start_off + 1u;
    for (int i = 0; i < (int)st->count; i++) {
        if (st->items[i].chapter == chapter &&
            st->items[i].pos >= start_off && st->items[i].pos < end_off) return i;
    }
    return -1;
}

/* Insert bookmark in natural reading order (chapter index ascending, then pos ascending). */
static inline bool rn_bm_insert(rn_bookmark_store_t *st, const rn_bookmark_t *bm,
                                const rn_chapter_t *chaps, int chap_count)
{
    if (!st || !bm || !bm->chapter || st->count >= RN_MAX_BOOKMARKS) return false;
    int ord_new = rn_bm_chap_order(bm->chapter, chaps, chap_count);
    int ins = (int)st->count;
    for (int i = 0; i < (int)st->count; i++) {
        int ord_i = rn_bm_chap_order(st->items[i].chapter, chaps, chap_count);
        if (ord_new < ord_i || (ord_new == ord_i && bm->pos < st->items[i].pos)) {
            ins = i;
            break;
        }
    }
    for (int i = (int)st->count; i > ins; i--) st->items[i] = st->items[i - 1];
    st->items[ins] = *bm;
    st->items[ins].label[RN_BM_LABEL_CAP - 1] = 0;
    st->count++;
    return true;
}

static inline bool rn_bm_remove(rn_bookmark_store_t *st, int idx)
{
    if (!st || idx < 0 || idx >= (int)st->count) return false;
    for (int i = idx; i + 1 < (int)st->count; i++) st->items[i] = st->items[i + 1];
    st->count--;
    memset(&st->items[st->count], 0, sizeof(st->items[st->count]));
    return true;
}

#endif /* RN_BOOKMARKS_H */
