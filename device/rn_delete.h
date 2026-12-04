/*
 * rn_delete.h — Safe, non-recursive, frame-sliced on-device book & chapter
 * deletion for Folio 7 (iPod nano 7 · RetailOS FAT32 · tiny UI stack).
 *
 * Design invariants:
 *  - ZERO recursion & ZERO heap allocations: uses a fixed 5-level static path
 *    stack and 12-entry filename batch buffer living in .bss (~3 KB total).
 *  - NEVER mutates a directory while iterating it: collects at most the
 *    remaining per-frame budget of child names, closes rn_dir_close() first,
 *    then removes files or pushes subdir.
 *  - Strict per-frame budget (<= RN_DEL_SLICE ops/frame) enforced across BOTH
 *    Phase 0 (content tree removal) AND Phase 1 (metadata/checkpoint/thumb
 *    cleanup). The budget bounds unlink/rmdir attempts, not directory scans or
 *    other reads.
 *  - Content-failure protection: Phase 1 metadata cleanup ONLY runs after Phase 0
 *    confirms zero errors AND !rn_fs_exists(root_path). On partial failure,
 *    all existing progress, bookmarks, and thumbnails remain intact.
 *  - Removes ALL hidden children (including .rn1/, ._* AppleDouble, .DS_Store)
 *    so FAT32 rmdir() succeeds cleanly on desktop-imported & macOS folders.
 *  - Hard path security guard: ONLY allows unlinking strictly inside the active
 *    library root (/Books/ or /Data/Reader/) with zero ".." traversal.
 */
#ifndef RN_DELETE_H
#define RN_DELETE_H

#include "rn_bookmarks.h"

#define RN_DEL_MAX_DEPTH   5
#define RN_DEL_SLICE       12
#define RN_DEL_BATCH_CAP   12
#define RN_DEL_NAME_CAP    128

#define RN_DEL_PHASE_CONTENT 0
#define RN_DEL_PHASE_META    1
#define RN_DEL_PHASE_DONE    2

typedef struct {
    uint8_t  active;         /* 1 = actively executing delete slices */
    uint8_t  is_work;        /* 1 = deleting whole work, 0 = single chapter */
    uint8_t  failed;         /* 1 = at least one child could not be removed */
    uint8_t  depth;          /* current directory stack depth (0..RN_DEL_MAX_DEPTH) */
    uint8_t  legacy_ok;      /* snapshot of work->legacy_ok */
    uint8_t  clear_thumb;    /* 1 = single-chapter delete also removes stale .rnt thumb */
    uint8_t  phase;          /* RN_DEL_PHASE_* */
    uint8_t  meta_sub;       /* sub-step within RN_DEL_PHASE_META */
    uint8_t  meta_passes;    /* bounded pass counter for RN_PROG_DIR cleanup */
    uint8_t  last_slice_ops; /* ops executed during the most recent rn_del_step() */
    uint32_t removed;        /* content files + directories removed so far */
    uint32_t stuck_guard;    /* anti-loop counter if a read-only entry resists removal */
    int      work_idx;
    int      chap_idx;
    uint64_t work_id;
    uint64_t legacy_hash;
    uint64_t chap_id;
    char     lib_root[32];
    char     label[RN_NAME_CAP];
    char     root_path[RN_PATH_CAP];
    char     stack[RN_DEL_MAX_DEPTH][RN_PATH_CAP];
    char     batch_names[RN_DEL_BATCH_CAP][RN_DEL_NAME_CAP];
} rn_del_job_t;

/* Hard guard: path MUST be strictly inside "/Books/" or "/Data/Reader/" with no "..". */
static inline bool rn_del_path_safe(const char *path, const char *lib_root)
{
    if (!path || !lib_root || !path[0] || !lib_root[0]) return false;
    if (strcmp(lib_root, "/Books") != 0 && strcmp(lib_root, "/Data/Reader") != 0)
        return false;
    size_t rlen = strlen(lib_root);
    if (strncmp(path, lib_root, rlen) != 0) return false;
    if (path[rlen] != '/') return false;
    /* Must have at least one real non-slash character after "<lib_root>/" */
    const char *p = path + rlen + 1;
    if (!p[0] || p[0] == '/') return false;
    /* Reject any "." or ".." path segment */
    while (*p) {
        if (p[0] == '.' && (p[1] == 0 || p[1] == '/' ||
            (p[1] == '.' && (p[2] == 0 || p[2] == '/'))))
            return false;
        while (*p && *p != '/') p++;
        while (*p == '/') p++;
    }
    return true;
}

static inline bool rn_del_join_checked(char out[RN_PATH_CAP], const char *dir, const char *name)
{
    size_t dl = strlen(dir), nl = strlen(name);
    if (!dl || !nl || dl + 1u + nl >= (size_t)RN_PATH_CAP) {
        out[0] = 0;
        return false;
    }
    rn_path_join(out, RN_PATH_CAP, dir, name);
    return out[0] != 0;
}

static inline bool rn_del_start(rn_del_job_t *j)
{
    if (!j || !rn_del_path_safe(j->root_path, j->lib_root)) return false;
    j->active = 1;
    j->failed = 0;
    j->phase = RN_DEL_PHASE_CONTENT;
    j->meta_sub = 0;
    j->meta_passes = 0;
    j->last_slice_ops = 0;
    j->removed = 0;
    j->stuck_guard = 0;
    j->depth = 1;
    rn_copy_str(j->stack[0], RN_PATH_CAP, j->root_path);
    return true;
}

/* Execute one frame slice (<= RN_DEL_SLICE deletion attempts across
 * both content removal and metadata cleanup). Returns 1 when finished, 0 otherwise. */
static int rn_del_step(rn_del_job_t *j)
{
    if (!j || !j->active) return 1;
    int ops = 0;
    char child[RN_PATH_CAP];
    char name[RN_DEL_NAME_CAP];
    char subdir[RN_DEL_NAME_CAP];

    /* Phase 0: Non-recursive content deletion (strictly <= RN_DEL_SLICE ops/frame) */
    while (j->phase == RN_DEL_PHASE_CONTENT && j->depth > 0 && ops < RN_DEL_SLICE) {
        uint32_t before_removed = j->removed;
        const char *top = j->stack[j->depth - 1];
        if (!rn_del_path_safe(top, j->lib_root)) {
            j->failed = 1;
            j->depth--;
            ops++;
            continue;
        }
        if (!rn_fs_exists(top)) {
            j->depth--;
            j->stuck_guard = 0;
            continue;
        }
        if (!rn_fs_is_dir(top)) {
            if (rn_fs_remove(top)) j->removed++;
            else                   j->failed = 1;
            j->depth--;
            j->stuck_guard = 0;
            ops++;
            continue;
        }

        int budget = RN_DEL_SLICE - ops;
        int want = budget < RN_DEL_BATCH_CAP ? budget : RN_DEL_BATCH_CAP;

        /* Scan WITHOUT skipping hidden entries (.rn1, ._*, .DS_Store) and CLOSE
         * directory handle before any unlink/rmdir. Collect at most `want` files
         * so total ops in this frame NEVER exceed RN_DEL_SLICE. */
        rn_dir_t d;
        if (!rn_dir_open(&d, top)) {
            j->failed = 1;
            j->depth--;
            ops++;
            if (++j->stuck_guard >= 10u) { j->depth = 0; break; }
            continue;
        }
        bool found_subdir = false;
        subdir[0] = 0;
        int file_cnt = 0;
        bool is_dir = false;
        while (rn_dir_next(&d, name, (int)sizeof(name), &is_dir)) {
            if (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))
                continue;
            if (is_dir) {
                if (!found_subdir) {
                    rn_copy_str(subdir, (int)sizeof(subdir), name);
                    found_subdir = true;
                }
            } else if (file_cnt < want) {
                rn_copy_str(j->batch_names[file_cnt], RN_DEL_NAME_CAP, name);
                file_cnt++;
                if (file_cnt >= want) break;
            }
        }
        rn_dir_close(&d);

        if (file_cnt > 0) {
            int ok_now = 0;
            for (int k = 0; k < file_cnt && ops < RN_DEL_SLICE; k++) {
                if (rn_del_join_checked(child, top, j->batch_names[k]) &&
                    rn_del_path_safe(child, j->lib_root) &&
                    rn_fs_remove(child)) {
                    j->removed++;
                    ok_now++;
                } else {
                    j->failed = 1;
                }
                ops++;
            }
            if (ok_now == 0) {
                j->depth--;
            }
        } else if (found_subdir) {
            if (j->depth < RN_DEL_MAX_DEPTH && rn_del_join_checked(child, top, subdir) &&
                rn_del_path_safe(child, j->lib_root)) {
                rn_copy_str(j->stack[j->depth], RN_PATH_CAP, child);
                j->depth++;
            } else {
                /* Exceeded max depth or path cap — fail cleanly without looping */
                j->failed = 1;
                j->depth = 0;
                break;
            }
            ops++;
        } else {
            /* Empty directory: remove it and pop! */
            if (rn_fs_rmdir(top)) j->removed++;
            else                  j->failed = 1;
            j->depth--;
            ops++;
        }

        if (j->removed > before_removed) {
            j->stuck_guard = 0;
        } else {
            j->stuck_guard++;
            if (j->stuck_guard >= 10u) {
                j->failed = 1;
                j->depth = 0;
                break;
            }
        }
    }

    /* Transition from content deletion to metadata cleanup ONLY if the target
     * was 100% removed with zero errors! On partial failure, preserve all saves. */
    if (j->phase == RN_DEL_PHASE_CONTENT && j->depth == 0) {
        if (j->failed || rn_fs_exists(j->root_path)) {
            j->failed = 1;
            j->phase = RN_DEL_PHASE_DONE;
            j->active = 0;
            j->last_slice_ops = (uint8_t)ops;
            return 1;
        }
        j->phase = RN_DEL_PHASE_META;
        j->meta_sub = 0;
        j->meta_passes = 0;
    }

    /* Phase 1: Frame-sliced metadata cleanup sharing the exact <= RN_DEL_SLICE budget */
    while (j->phase == RN_DEL_PHASE_META && ops < RN_DEL_SLICE) {
        if (j->is_work) {
            if (j->meta_sub == 0u) {
                if (j->work_id) {
                    rn_work_thumb_path(j->work_id, child);
                    rn_fs_remove(child);
                    ops++;
                }
                j->meta_sub = 1u;
            } else if (j->meta_sub == 1u) {
                if (j->legacy_ok && j->legacy_hash) {
                    rn_work_prog_path(j->legacy_hash, child);
                    rn_fs_remove(child);
                    ops++;
                }
                j->meta_sub = 2u;
            } else if (j->meta_sub == 2u) {
                if (!j->work_id || j->meta_passes >= 96u) {
                    j->meta_sub = 3u;
                } else {
                    int budget = RN_DEL_SLICE - ops;
                    int want = budget < RN_DEL_BATCH_CAP ? budget : RN_DEL_BATCH_CAP;
                    char pref[20];
                    rn_hex64(j->work_id, pref);
                    pref[16] = '.';
                    pref[17] = 0;

                    rn_dir_t d;
                    if (!rn_dir_open(&d, RN_PROG_DIR)) {
                        j->meta_sub = 3u;
                    } else {
                        int cnt = 0;
                        bool is_dir = false;
                        while (cnt < want && rn_dir_next(&d, name, (int)sizeof(name), &is_dir)) {
                            if (is_dir) continue;
                            if (strncmp(name, pref, 17) == 0) {
                                rn_copy_str(j->batch_names[cnt], RN_DEL_NAME_CAP, name);
                                cnt++;
                            }
                        }
                        rn_dir_close(&d);
                        j->meta_passes++;
                        if (cnt == 0) {
                            j->meta_sub = 3u;
                        } else {
                            int removed_now = 0;
                            for (int k = 0; k < cnt && ops < RN_DEL_SLICE; k++) {
                                if (rn_del_join_checked(child, RN_PROG_DIR, j->batch_names[k]) &&
                                    rn_fs_remove(child))
                                    removed_now++;
                                ops++;
                            }
                            if (removed_now == 0 || cnt < want)
                                j->meta_sub = 3u;
                        }
                    }
                }
            }
            if (j->meta_sub >= 3u)
                j->phase = RN_DEL_PHASE_DONE;
        } else {
            static const char *const tails[3] = { ".a", ".b", ".v6" };
            if (j->meta_sub < 3u) {
                if (j->work_id && j->chap_id) {
                    rn_checkpoint_path(child, j->work_id, j->chap_id, tails[j->meta_sub]);
                    rn_fs_remove(child);
                    ops++;
                }
                j->meta_sub++;
            } else if (j->meta_sub == 3u) {
                if (j->clear_thumb && j->work_id) {
                    rn_work_thumb_path(j->work_id, child);
                    rn_fs_remove(child);
                    ops++;
                }
                j->meta_sub = 4u;
            }
            if (j->meta_sub >= 4u)
                j->phase = RN_DEL_PHASE_DONE;
        }
    }

    j->last_slice_ops = (uint8_t)ops;
    if (j->phase == RN_DEL_PHASE_DONE) {
        j->active = 0;
        return 1;
    }
    return 0;
}

#endif /* RN_DELETE_H */
