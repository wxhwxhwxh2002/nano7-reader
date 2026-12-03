#ifndef RN_CHECKPOINT_H
#define RN_CHECKPOINT_H
/* Little-endian disk record shared with host/migrate_v6.py. */
typedef struct {
    uint32_t magic, sequence;
    uint64_t work, chapter;
    uint32_t pos;
    uint16_t x, y, pages;
    uint8_t flags, pct;
    uint32_t check;
} rn_checkpoint_t;
_Static_assert(sizeof(rn_checkpoint_t) == 40 && offsetof(rn_checkpoint_t, check) == 36, "checkpoint layout");

enum { RN_STARTED=1, RN_DONE=2, RN_ZOOM=4, RN_LAND=8, RN_RTL=16 };
#define RN_CHECKPOINT_MAGIC 0x32434e52u

static void rn_checkpoint_path(char out[RN_PATH_CAP], uint64_t work, uint64_t chapter, const char *suffix)
{
    char leaf[44], hex[17];
    rn_hex64(work, leaf);
    if (chapter) {
        rn_hex64(chapter, hex);
        strcat(leaf, ".");
        strcat(leaf, hex);
    }
    strcat(leaf, suffix);
    rn_path_join(out, RN_PATH_CAP, RN_PROG_DIR, leaf);
}

static bool rn_checkpoint_read(uint64_t work, uint64_t chapter, bool seed, rn_checkpoint_t *best)
{
    static const char *const tails[] = {".a", ".b", ".v6"};
    bool found = false;
    for (unsigned i = 0; i < 3; i++) {
        if (i == 2 && (found || !seed)) break;
        rn_checkpoint_t r;
        char path[RN_PATH_CAP];
        rn_checkpoint_path(path, work, chapter, tails[i]);
        if (rn_fs_read_all(path, &r, sizeof(r)) != sizeof(r) ||
            r.magic != RN_CHECKPOINT_MAGIC || r.work != work || !r.chapter ||
            (chapter && r.chapter != chapter) || r.pct > 100 || (r.flags & ~31u) ||
            r.check != rn_fnv32(&r, offsetof(rn_checkpoint_t, check))) continue;
        if (!found || (int32_t)(r.sequence - best->sequence) > 0) { *best = r; found = true; }
    }
    return found;
}

static bool rn_checkpoint_write(rn_checkpoint_t r, uint64_t chapter, uint32_t *sequence)
{
    char path[RN_PATH_CAP];
    r.sequence = *sequence + 1u;
    rn_checkpoint_path(path, r.work, chapter, r.sequence & 1 ? ".b" : ".a");
    r.check = rn_fnv32(&r, offsetof(rn_checkpoint_t, check));
    if (!rn_fs_write_all(path, &r, sizeof(r))) return false;
    *sequence = r.sequence;
    return true;
}

static void rn_apply_chapter(rn_chapter_t *c, const rn_checkpoint_t *r)
{
    c->saved_pos = r->pos;
    c->started = !!(r->flags & RN_STARTED);
    c->done = !!(r->flags & RN_DONE);
    c->zoom = !!(r->flags & RN_ZOOM);
    c->land = !!(r->flags & RN_LAND);
    c->x = r->x; c->y = r->y;
    if (r->pages) c->page_count = r->pages;
}

static void rn_read_chapter(rn_work_t *w, rn_chapter_t *c)
{
    if (c->loaded) return;
    rn_checkpoint_t r;
    if (rn_checkpoint_read(w->id_hash, c->id, !c->started, &r)) {
        c->sequence = r.sequence;
        rn_apply_chapter(c, &r);
    }
    c->loaded = 1;
}
#endif
