/*
 * rn_txt_engine.h — Streaming on-device UTF-8 TXT novel engine for Reader Next.
 *
 * Uses RetailOS 39A10023 native CJK/JP/EN outline fonts (via rn_text_measure /
 * rn_text_draw) with zero Mac pre-rendering, live 4-step font size switching
 * (preserving exact byte position), and automatic Chinese/English chapter TOC.
 */
#ifndef RN_TXT_ENGINE_H
#define RN_TXT_ENGINE_H

#include "rn_platform.h"

#define RN_TXT_WIN_BYTES   8192
#define RN_TXT_MAX_LINES   32
#define RN_TXT_LINE_CAP    160
#define RN_TXT_MAX_TOC     256
#define RN_TXT_HIST_CAP    256

typedef struct {
    uint32_t byte_off;
    char     title[56];
} rn_txt_toc_entry_t;

typedef struct {
    char       path[256];
    uint32_t   file_size;
    uint32_t   bom_off;

    /* Current rendered page */
    uint32_t   cur_off;
    uint32_t   next_off;
    int        line_count;
    char       lines[RN_TXT_MAX_LINES][RN_TXT_LINE_CAP];
    char       page_img[256]; /* non-empty => current page is a full-page illustration */

    /* Navigation history for exact backward page turns */
    uint32_t   hist[RN_TXT_HIST_CAP];
    int        hist_len;

    /* Auto-detected chapters */
    rn_txt_toc_entry_t *toc; /* allocated via rn_alloc when opened */
    int        toc_count;

    /* Streaming scratch buffer (kept in struct, never on stack) */
    uint8_t    win[RN_TXT_WIN_BYTES + 4];
} rn_txt_doc_t;

/* Map user font-size choice 0..3 -> rn_font_size_t + line spacing */
static inline rn_font_size_t rn_txt_font_enum(int sz_idx)
{
    static const rn_font_size_t map[4] = { RN_FONT_MD, RN_FONT_LG, RN_FONT_XL, RN_FONT_XXL };
    if (sz_idx < 0) sz_idx = 0;
    if (sz_idx > 3) sz_idx = 3;
    return map[sz_idx];
}

static inline int rn_txt_line_step(int sz_idx)
{
    static const int step[4] = { 23, 27, 31, 35 };
    if (sz_idx < 0) sz_idx = 0;
    if (sz_idx > 3) sz_idx = 3;
    return step[sz_idx];
}

/* Advance one valid UTF-8 codepoint; returns byte length (1..4) */
static inline int rn_utf8_char_len(const char *s, int rem)
{
    if (rem <= 0) return 0;
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return (rem >= 2 && ((unsigned char)s[1] & 0xC0) == 0x80) ? 2 : 1;
    if ((c & 0xF0) == 0xE0) return (rem >= 3 && ((unsigned char)s[1] & 0xC0) == 0x80 && ((unsigned char)s[2] & 0xC0) == 0x80) ? 3 : 1;
    if ((c & 0xF8) == 0xF0) return (rem >= 4 && ((unsigned char)s[1] & 0xC0) == 0x80 && ((unsigned char)s[2] & 0xC0) == 0x80 && ((unsigned char)s[3] & 0xC0) == 0x80) ? 4 : 1;
    return 1;
}

static inline bool rn_is_heading_line(const char *s, int len)
{
    while (len > 0 && (*s == ' ' || *s == '\t')) { s++; len--; }
    /* Strip UTF-8 ideographic space U+3000 (E3 80 80) */
    while (len >= 3 && (uint8_t)s[0] == 0xE3 && (uint8_t)s[1] == 0x80 && (uint8_t)s[2] == 0x80) {
        s += 3; len -= 3;
    }
    if (len < 3 || len > 78) return false;

    /* Chinese: "第" (E7 AC AC) followed by digit/Chinese numeral and 章/节/回/卷/部/话/集 */
    if ((uint8_t)s[0] == 0xE7 && (uint8_t)s[1] == 0xAC && (uint8_t)s[2] == 0xAC && len >= 6) {
        /* Require only numerals/spaces between 第 and 章/节/回/卷/话/部 */
        int i = 3;
        int num_cnt = 0;
        while (i < len && i < 24) {
            uint8_t b0 = (uint8_t)s[i];
            if ((b0 >= '0' && b0 <= '9') || b0 == ' ') { i++; num_cnt++; continue; }
            if (i + 2 < len) {
                static const uint8_t k_cn[15][3] = {
                    {0xE4,0xB8,0x80},{0xE4,0xBA,0x8C},{0xE4,0xB8,0x89},{0xE5,0x9B,0x9B},{0xE4,0xBA,0x94},
                    {0xE5,0x85,0xAD},{0xE4,0xB8,0x83},{0xE5,0x85,0xAB},{0xE4,0xB9,0x9D},{0xE5,0x8D,0x81},
                    {0xE7,0x99,0xBE},{0xE5,0x8D,0x83},{0xE9,0x9B,0xB6},{0xE3,0x80,0x87},{0xE4,0xB8,0xA4}
                };
                bool cn = false;
                for (int k = 0; k < 15; k++)
                    if (memcmp(s + i, k_cn[k], 3) == 0) { cn = true; break; }
                if (cn) { i += 3; num_cnt++; continue; }
            }
            break;
        }
        if (num_cnt > 0 && i + 2 < len) {
            uint8_t b0 = (uint8_t)s[i], b1 = (uint8_t)s[i+1], b2 = (uint8_t)s[i+2];
            if ((b0 == 0xE7 && b1 == 0xAB && b2 == 0xA0) || /* 章 */
                (b0 == 0xE8 && b1 == 0x8A && b2 == 0x82) || /* 节 */
                (b0 == 0xE5 && b1 == 0x9B && b2 == 0x9E) || /* 回 */
                (b0 == 0xE5 && b1 == 0x8D && b2 == 0xB7) || /* 卷 */
                (b0 == 0xE8 && b1 == 0xAF && b2 == 0x9D) || /* 话 */
                (b0 == 0xE8 && b1 == 0xA9 && b2 == 0xB1) || /* 話 */
                (b0 == 0xE9 && b1 == 0x83 && b2 == 0xA8))   /* 部 */
                return true;
        }
    }
    /* Chinese / Japanese short chapter keywords: 序章/序言/前言/引子/楔子/幕間/幕间/尾声/终章/終章/后记/番外 */
    if (len >= 6) {
        static const uint8_t k_kw[12][6] = {
            {0xE5,0xBA,0x8F, 0xE7,0xAB,0xA0}, /* 序章 */
            {0xE5,0xBA,0x8F, 0xE8,0xA8,0x80}, /* 序言 */
            {0xE5,0x89,0x8D, 0xE8,0xA8,0x80}, /* 前言 */
            {0xE5,0xBC,0x95, 0xE5,0xAD,0x90}, /* 引子 */
            {0xE6,0xA5,0x94, 0xE5,0xAD,0x90}, /* 楔子 */
            {0xE5,0xB9,0x95, 0xE9,0x96,0x93}, /* 幕間 */
            {0xE5,0xB9,0x95, 0xE9,0x97,0xB4}, /* 幕间 */
            {0xE5,0xB0,0xBE, 0xE5,0xA3,0xB0}, /* 尾声 */
            {0xE7,0xBB,0x88, 0xE7,0xAB,0xA0}, /* 终章 */
            {0xE7,0xB5,0x82, 0xE7,0xAB,0xA0}, /* 終章 */
            {0xE5,0x90,0x8E, 0xE8,0xAE,0xB0}, /* 后记 */
            {0xE7,0x95,0xAA, 0xE5,0xA4,0x96}, /* 番外 */
        };
        for (int k = 0; k < 12; k++)
            if (memcmp(s, k_kw[k], 6) == 0) return true;
    }
    /* Light-novel circled chapter markers: ①..⑳ (U+2460..U+2473 = E2 91 A0..B3) */
    if (len >= 6 && (uint8_t)s[0] == 0xE2 && (uint8_t)s[1] == 0x91 &&
        (uint8_t)s[2] >= 0xA0 && (uint8_t)s[2] <= 0xB3)
        return true;
    /* Japanese light novel markers: プロローグ / エピローグ / あとがき */
    if ((len >= 15 && (memcmp(s, "\xE3\x83\x97\xE3\x83\xAD\xE3\x83\xAD\xE3\x83\xBC\xE3\x82\xB0", 15) == 0 ||
                       memcmp(s, "\xE3\x82\xA8\xE3\x83\x94\xE3\x83\xAD\xE3\x83\xBC\xE3\x82\xB0", 15) == 0)) ||
        (len >= 12 && memcmp(s, "\xE3\x81\x82\xE3\x81\xA8\xE3\x81\x8C\xE3\x81\x8D", 12) == 0))
        return true;
    /* English: Chapter / CHAPTER / Part / Prologue / Epilogue */
    if ((len >= 8 && (memcmp(s, "Chapter ", 8) == 0 || memcmp(s, "CHAPTER ", 8) == 0)) ||
        (len >= 5 && (memcmp(s, "Part ", 5) == 0 || memcmp(s, "PART ", 5) == 0)) ||
        (len >= 8 && memcmp(s, "Prologue", 8) == 0) ||
        (len >= 8 && memcmp(s, "Epilogue", 8) == 0))
        return true;
    return false;
}

static void rn_txt_close(rn_txt_doc_t *doc)
{
    if (doc->toc) { rn_free(doc->toc); doc->toc = 0; }
    doc->toc_count = 0;
    doc->file_size = 0;
    doc->line_count = 0;
    doc->hist_len = 0;
    doc->page_img[0] = 0;
}

static void rn_txt_scan_toc(rn_txt_doc_t *doc)
{
    if (!doc->toc) {
        doc->toc = (rn_txt_toc_entry_t *)rn_alloc((uint32_t)(sizeof(rn_txt_toc_entry_t) * RN_TXT_MAX_TOC));
    }
    doc->toc_count = 0;
    if (!doc->toc) return;

    rn_file_t f;
    if (!rn_file_open(&f, doc->path)) return;
    rn_file_seek(&f, doc->bom_off);

    uint32_t pos = doc->bom_off;
    /* Cap scan at first 2 MB so opening huge novels stays instant (< 100 ms) */
    uint32_t scan_lim = doc->file_size < (2u * 1024u * 1024u) ? doc->file_size : (2u * 1024u * 1024u);
    char line[96];
    int llen = 0;
    uint32_t line_start = pos;

    while (pos < scan_lim && doc->toc_count < RN_TXT_MAX_TOC) {
        uint32_t chunk = scan_lim - pos;
        if (chunk > RN_TXT_WIN_BYTES) chunk = RN_TXT_WIN_BYTES;
        uint32_t got = rn_file_read(&f, doc->win, chunk);
        if (!got) break;
        for (uint32_t i = 0; i < got && doc->toc_count < RN_TXT_MAX_TOC; i++) {
            uint8_t ch = doc->win[i];
            if (ch == '\n' || ch == '\r') {
                if (llen > 0) {
                    line[llen] = 0;
                    if (rn_is_heading_line(line, llen)) {
                        const char *ts = line;
                        int tl = llen;
                        while (tl > 0 && (*ts == ' ' || *ts == '\t')) { ts++; tl--; }
                        while (tl >= 3 && (uint8_t)ts[0] == 0xE3 && (uint8_t)ts[1] == 0x80 && (uint8_t)ts[2] == 0x80) { ts += 3; tl -= 3; }
                        rn_txt_toc_entry_t *e = &doc->toc[doc->toc_count++];
                        e->byte_off = line_start;
                        int copy = tl < 52 ? tl : 52;
                        if (copy < tl) {
                            while (copy > 0 && ((unsigned char)ts[copy] & 0xC0) == 0x80) copy--;
                        }
                        memcpy(e->title, ts, (size_t)copy);
                        e->title[copy] = 0;
                    }
                    llen = 0;
                }
                line_start = pos + i + 1;
            } else {
                if (llen < (int)sizeof(line) - 2) line[llen++] = (char)ch;
            }
        }
        pos += got;
    }
    rn_file_close(&f);
}

static bool rn_txt_open(rn_txt_doc_t *doc, const char *path)
{
    rn_txt_close(doc);
    memset(doc->path, 0, sizeof(doc->path));
    int n = (int)strlen(path);
    if (n >= (int)sizeof(doc->path)) n = (int)sizeof(doc->path) - 1;
    memcpy(doc->path, path, (size_t)n);

    rn_file_t f;
    if (!rn_file_open(&f, doc->path)) return false;
    doc->file_size = f.size;
    uint8_t bom[3] = {0, 0, 0};
    uint32_t got = rn_file_read(&f, bom, 3);
    rn_file_close(&f);

    doc->bom_off = (got == 3 && bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF) ? 3u : 0u;
    doc->cur_off = doc->bom_off;
    doc->next_off = doc->bom_off;
    doc->hist_len = 0;

    rn_txt_scan_toc(doc);
    return doc->file_size > doc->bom_off;
}

static inline int rn_txt_measure_str_w(const char *s, rn_font_size_t fsz)
{
#ifdef RN_FONT_PACK_H
    if (rn_rnf_active()) return rn_rnf_measure_w(s, fsz);
#endif
    int w = 0;
    rn_text_measure(s, fsz, false, &w, 0);
    return w;
}

/* Measure how many bytes of `src[0..rem)` fit into `max_w` pixels on one line.
 * Stops at '\n', '\r', or width overflow; prefers breaking after spaces for Latin. */
static int rn_txt_fit_line(const char *src, int rem, rn_font_size_t fsz, int max_w,
                           char out[RN_TXT_LINE_CAP], bool *out_hard_nl)
{
    *out_hard_nl = false;
    /* Collect UTF-8 codepoint offsets up to newline or cap */
    uint8_t cp_off[RN_TXT_LINE_CAP];
    int ncp = 0;
    int i = 0;
    while (i < rem && i < RN_TXT_LINE_CAP - 5) {
        char c = src[i];
        if (c == '\n') { *out_hard_nl = true; break; }
        if (c == '\r') { *out_hard_nl = true; break; }
        int cl = rn_utf8_char_len(src + i, rem - i);
        if (i + cl >= RN_TXT_LINE_CAP - 1) break;
        cp_off[ncp++] = (uint8_t)i;
        i += cl;
    }
    cp_off[ncp] = (uint8_t)i;

    if (ncp == 0) {
        out[0] = 0;
        if (i < rem && src[i] == '\r') i++;
        if (i < rem && src[i] == '\n') i++;
        return i;
    }

    /* Fast check: does the whole paragraph segment fit? */
    memcpy(out, src, (size_t)i);
    out[i] = 0;
    int full_w = rn_txt_measure_str_w(out, fsz);
    if (full_w <= max_w) {
        int adv = i;
        if (adv < rem && src[adv] == '\r') adv++;
        if (adv < rem && src[adv] == '\n') adv++;
        return adv;
    }

    /* Binary search largest prefix that fits max_w */
    int lo = 1, hi = ncp, best = 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        int cut = cp_off[mid];
        memcpy(out, src, (size_t)cut);
        out[cut] = 0;
        int w = rn_txt_measure_str_w(out, fsz);
        if (w <= max_w) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }

    int cut = cp_off[best];
    /* Soft word-wrap backtrack for ASCII words */
    if (best < ncp && (unsigned char)src[cut] < 0x80 && src[cut] != ' ') {
        for (int b = best - 1; b > best - 12 && b > 0; b--) {
            if (src[cp_off[b]] == ' ') { cut = cp_off[b] + 1; break; }
        }
    }
    memcpy(out, src, (size_t)cut);
    out[cut] = 0;
    /* Strip trailing ASCII space for cleaner visual right edge */
    int out_len = cut;
    while (out_len > 0 && out[out_len - 1] == ' ') out[--out_len] = 0;
    *out_hard_nl = false;
    return cut;
}

static inline bool rn_txt_str_is_blank(const char *s)
{
    if (!s) return true;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; continue; }
        if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x80) { p += 3; continue; } /* U+3000 */
        return false;
    }
    return true;
}

static inline bool rn_txt_has_img_ext(const char *s, int len)
{
    if (len >= 4) {
        char a = s[len - 4], b = s[len - 3], c = s[len - 2], d = s[len - 1];
        if (b >= 'A' && b <= 'Z') b += 32;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (d >= 'A' && d <= 'Z') d += 32;
        if (a == '.' && ((b == 'j' && c == 'p' && d == 'g') || (b == 'p' && c == 'n' && d == 'g')))
            return true;
    }
    if (len >= 5) {
        char a = s[len - 5], b = s[len - 4], c = s[len - 3], d = s[len - 2], e = s[len - 1];
        if (b >= 'A' && b <= 'Z') b += 32;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (d >= 'A' && d <= 'Z') d += 32;
        if (e >= 'A' && e <= 'Z') e += 32;
        if (a == '.' && b == 'j' && c == 'p' && d == 'e' && e == 'g') return true;
    }
    return false;
}

/* Parse a standalone full-page illustration marker line: [RN:IMG:.img/001.jpg]
 * Strictly resolves relative to doc_path's parent directory and rejects traversal / bad paths. */
static bool rn_txt_parse_img_marker(const char *s, int rem, const char *doc_path,
                                    char out_path[256], int *out_adv)
{
    int i = 0;
    while (i < rem && (s[i] == ' ' || s[i] == '\t')) i++;
    if (rem - i < 12 || memcmp(s + i, "[RN:IMG:", 8) != 0) return false;
    int rstart = i + 8;
    int rend = rstart;
    while (rend < rem && s[rend] != ']' && s[rend] != '\r' && s[rend] != '\n') rend++;
    if (rend >= rem || s[rend] != ']') return false;
    int rlen = rend - rstart;
    if (rlen <= 0 || rlen > 128) return false;

    /* Must be the ONLY content on this line */
    int j = rend + 1;
    while (j < rem && (s[j] == ' ' || s[j] == '\t')) j++;
    if (j < rem && s[j] != '\r' && s[j] != '\n') return false;
    while (j < rem && (s[j] == '\r' || s[j] == '\n')) j++;

    /* Strict relative path validation: no leading '/', no '\\', no empty / '.' / '..' segment */
    const char *rel = s + rstart;
    if (rel[0] == '/' || !rn_txt_has_img_ext(rel, rlen)) return false;
    int seg_start = 0;
    for (int k = 0; k <= rlen; k++) {
        if (k < rlen && ((uint8_t)rel[k] < 0x20u || rel[k] == '\\')) return false;
        if (k == rlen || rel[k] == '/') {
            int sl = k - seg_start;
            if (sl <= 0) return false;
            if ((sl == 1 && rel[seg_start] == '.') ||
                (sl == 2 && rel[seg_start] == '.' && rel[seg_start + 1] == '.'))
                return false;
            seg_start = k + 1;
        }
    }

    /* Join onto doc_path's parent directory */
    int dir_len = 0;
    for (int k = 0; doc_path[k]; k++)
        if (doc_path[k] == '/') dir_len = k;
    int need = (dir_len > 0 ? dir_len + 1 : 0) + rlen;
    if (need >= 256) return false;
    int pos = 0;
    if (dir_len > 0) {
        memcpy(out_path, doc_path, (size_t)dir_len);
        out_path[dir_len] = '/';
        pos = dir_len + 1;
    }
    memcpy(out_path + pos, rel, (size_t)rlen);
    out_path[pos + rlen] = 0;
    *out_adv = j;
    return true;
}

/* Internal single-page formatter from exact `start_off` (clamped to [bom_off, file_size)).
 * Sets doc->cur_off to the UTF-8 codepoint-aligned first rendered byte offset
 * (counted from byte 0 of the file, including BOM length per ROUND1.md). */
static bool rn_txt_layout_page_exact(rn_txt_doc_t *doc, uint32_t start_off, int sz_idx, int max_w, int max_h)
{
    doc->page_img[0] = 0;
    if (doc->file_size <= doc->bom_off) return false;
    if (start_off < doc->bom_off) start_off = doc->bom_off;
    if (start_off >= doc->file_size) return false;

    rn_file_t f;
    if (!rn_file_open(&f, doc->path)) return false;
    if (!rn_file_seek(&f, start_off)) { rn_file_close(&f); return false; }
    uint32_t got = rn_file_read(&f, doc->win, RN_TXT_WIN_BYTES);
    rn_file_close(&f);
    if (!got) return false;
    doc->win[got] = 0;

    /* If start_off landed mid-UTF-8 continuation byte, step forward to leading byte */
    uint32_t skip = 0;
    while (skip < got && ((uint8_t)doc->win[skip] & 0xC0u) == 0x80u) skip++;
    start_off += skip;
    if (start_off >= doc->file_size) return false;
    const char *p = (const char *)(doc->win + skip);
    int rem = (int)(got - skip);

    rn_font_size_t fsz = rn_txt_font_enum(sz_idx);
    int step = rn_txt_line_step(sz_idx);
    int max_lines = max_h / step;
    if (max_lines < 1) max_lines = 1;
    if (max_lines > RN_TXT_MAX_LINES) max_lines = RN_TXT_MAX_LINES;

    doc->cur_off = start_off;
    doc->line_count = 0;
    int consumed = 0;

    while (doc->line_count < max_lines && consumed < rem) {
        char img_cand[256];
        int img_adv = 0;
        if (rn_txt_parse_img_marker(p + consumed, rem - consumed, doc->path, img_cand, &img_adv)) {
            if (doc->line_count > 0) {
                /* End text page right before the standalone full-page illustration */
                break;
            }
            memcpy(doc->page_img, img_cand, sizeof(doc->page_img));
            consumed += img_adv;
            break;
        }
        bool hard_nl = false;
        int adv = rn_txt_fit_line(p + consumed, rem - consumed, fsz, max_w,
                                  doc->lines[doc->line_count], &hard_nl);
        if (adv <= 0) break;
        /* Avoid blank / whitespace-only lines at the very top of a page */
        if (doc->line_count == 0 && rn_txt_str_is_blank(doc->lines[0])) {
            consumed += adv;
            continue;
        }
        doc->line_count++;
        consumed += adv;
        /* Add crisp half-line paragraph breathing gap if consecutive blank lines exist */
        if (hard_nl && consumed < rem && doc->lines[doc->line_count - 1][0] != 0) {
            int blanks = 0;
            while (consumed < rem && (p[consumed] == '\r' || p[consumed] == '\n')) {
                if (p[consumed] == '\n') blanks++;
                consumed++;
            }
            if (blanks > 0 && doc->line_count < max_lines) {
                doc->lines[doc->line_count][0] = 0;
                doc->line_count++;
            }
        }
    }

    doc->next_off = start_off + (uint32_t)consumed;
    if (doc->next_off > doc->file_size) doc->next_off = doc->file_size;
    return doc->line_count > 0 || doc->page_img[0] != 0;
}

/* Land cleanly on the true final screen page of the TXT file (never wraps to 0!). */
static bool rn_txt_layout_tail(rn_txt_doc_t *doc, int sz_idx, int max_w, int max_h)
{
    if (doc->file_size <= doc->bom_off) return false;
    uint32_t span = doc->file_size - doc->bom_off;
    uint32_t anchor = (span > 2048u) ? (doc->file_size - 2048u) : doc->bom_off;

    if (anchor > doc->bom_off) {
        rn_file_t f;
        if (rn_file_open(&f, doc->path) && rn_file_seek(&f, anchor)) {
            uint8_t tmp[512];
            uint32_t got = rn_file_read(&f, tmp, sizeof(tmp));
            rn_file_close(&f);
            bool snapped = false;
            for (uint32_t i = 0; i < got; i++) {
                if (tmp[i] == '\n' && anchor + i + 1u < doc->file_size) {
                    anchor += i + 1u;
                    snapped = true;
                    break;
                }
            }
            if (!snapped) {
                uint32_t s = 0;
                while (s < got && ((tmp[s] & 0xC0u) == 0x80u)) s++;
                anchor += s;
            }
        }
    }
    if (anchor >= doc->file_size) anchor = doc->bom_off;

    doc->hist_len = 0;
    uint32_t last_good = anchor;
    bool hit_trailing_blank = false;
    for (int guard = 0; guard < 32; guard++) {
        if (!rn_txt_layout_page_exact(doc, anchor, sz_idx, max_w, max_h)) {
            hit_trailing_blank = true;
            break;
        }
        last_good = doc->cur_off;
        if (doc->next_off >= doc->file_size || doc->next_off <= anchor)
            return true;
        if (doc->hist_len < RN_TXT_HIST_CAP) doc->hist[doc->hist_len++] = doc->cur_off;
        anchor = doc->next_off;
    }
    if (hit_trailing_blank && doc->hist_len > 0 && doc->hist[doc->hist_len - 1] == last_good)
        doc->hist_len--;
    bool ok = rn_txt_layout_page_exact(doc, last_good, sz_idx, max_w, max_h);
    if (ok && hit_trailing_blank) doc->next_off = doc->file_size;
    if (!ok) {
        /* Whitespace-only chapter fallback: render a clean placeholder instead of stuck empty screen */
        doc->cur_off = doc->bom_off;
        doc->next_off = doc->file_size;
        doc->line_count = 1;
        strcpy(doc->lines[0], "(Empty chapter)");
        return true;
    }
    return ok;
}

/* Format one full screen page starting at byte offset `start_off`.
 * Offsets at/past EOF (e.g. scrubber at 100%) land cleanly on the last page, NEVER byte 0! */
static bool rn_txt_layout_page(rn_txt_doc_t *doc, uint32_t start_off, int sz_idx, int max_w, int max_h)
{
    if (doc->file_size <= doc->bom_off) return false;
    if (start_off < doc->bom_off) start_off = doc->bom_off;
    if (start_off >= doc->file_size)
        return rn_txt_layout_tail(doc, sz_idx, max_w, max_h);
    if (rn_txt_layout_page_exact(doc, start_off, sz_idx, max_w, max_h))
        return true;
    /* Trailing whitespace/newlines near EOF produced 0 visible lines -> show true final page */
    return rn_txt_layout_tail(doc, sz_idx, max_w, max_h);
}

/* Unified resume entry point for Continue Reading, Chapter List re-entry, and Home reload. */
static inline bool rn_txt_resume_offset(rn_txt_doc_t *doc, uint32_t saved_off, int sz_idx, int max_w, int max_h)
{
    doc->hist_len = 0;
    return rn_txt_layout_page(doc, saved_off, sz_idx, max_w, max_h);
}

/* Safe percentage seek (0..100%) for reading scrubber — 100% lands on true final page! */
static inline bool rn_txt_seek_pct(rn_txt_doc_t *doc, int pct, int sz_idx, int max_w, int max_h)
{
    if (doc->file_size <= doc->bom_off) return false;
    doc->hist_len = 0;
    if (pct <= 0) return rn_txt_layout_page(doc, doc->bom_off, sz_idx, max_w, max_h);
    if (pct >= 100) return rn_txt_layout_tail(doc, sz_idx, max_w, max_h);
    uint32_t span = doc->file_size - doc->bom_off;
    uint32_t off = doc->bom_off + (uint32_t)(((uint64_t)span * (uint32_t)pct) / 100u);
    /* If percentage seek landed mid-line inside a [RN:IMG:...] marker, snap back to its '[' */
    if (off > doc->bom_off) {
        uint32_t back = (off - doc->bom_off > 160u) ? 160u : (off - doc->bom_off);
        uint32_t probe_off = off - back;
        rn_file_t f;
        if (rn_file_open(&f, doc->path)) {
            char tmp[320];
            uint32_t got = rn_file_seek(&f, probe_off) ? rn_file_read(&f, tmp, sizeof(tmp) - 1u) : 0u;
            rn_file_close(&f);
            if (got > back) {
                uint32_t ls = 0;
                for (uint32_t i = back; i > 0; i--) {
                    if (tmp[i - 1] == '\n') { ls = i; break; }
                }
                char dummy[256];
                int dadv = 0;
                if (rn_txt_parse_img_marker(tmp + ls, (int)(got - ls), doc->path, dummy, &dadv))
                    off = probe_off + ls;
            }
        }
    }
    return rn_txt_layout_page(doc, off, sz_idx, max_w, max_h);
}

/* Consistent 0..100% reading progress indicator */
static inline int rn_txt_progress_pct(const rn_txt_doc_t *doc)
{
    if (doc->file_size <= doc->bom_off) return 100;
    if (doc->next_off >= doc->file_size) return 100;
    if (doc->cur_off <= doc->bom_off) return 0;
    uint32_t span = doc->file_size - doc->bom_off;
    uint32_t pos = doc->next_off > doc->bom_off ? (doc->next_off - doc->bom_off) : 0;
    int pct = (int)(((uint64_t)pos * 100u) / span);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

static bool rn_txt_next_page(rn_txt_doc_t *doc, int sz_idx, int max_w, int max_h)
{
    if (doc->next_off >= doc->file_size) return false;
    uint32_t prev_cur = doc->cur_off;
    uint32_t target_next = doc->next_off;
    /* Probe exact layout from next_off first: if only trailing blank/whitespace remains
     * before EOF, stay cleanly on the final page and return false so chapter-end boundary opens! */
    if (!rn_txt_layout_page_exact(doc, target_next, sz_idx, max_w, max_h)) {
        if (!rn_txt_layout_page_exact(doc, prev_cur, sz_idx, max_w, max_h))
            rn_txt_layout_tail(doc, sz_idx, max_w, max_h);
        doc->next_off = doc->file_size;
        return false;
    }
    if (doc->hist_len < RN_TXT_HIST_CAP) {
        doc->hist[doc->hist_len++] = prev_cur;
    } else {
        memmove(doc->hist, doc->hist + 1, sizeof(doc->hist[0]) * (RN_TXT_HIST_CAP - 1));
        doc->hist[RN_TXT_HIST_CAP - 1] = prev_cur;
    }
    return true;
}

static bool rn_txt_prev_page(rn_txt_doc_t *doc, int sz_idx, int max_w, int max_h)
{
    if (doc->cur_off <= doc->bom_off) return false;
    if (doc->hist_len > 0) {
        uint32_t prev = doc->hist[--doc->hist_len];
        return rn_txt_layout_page(doc, prev, sz_idx, max_w, max_h);
    }
    /* No history (e.g. resumed mid-book or jumped via manual bookmark):
     * step back 2048 B (enough runway for >=2 full pages even at RN_FONT_MD on dense CJK)
     * and resync forward to cur_off! */
    uint32_t target = doc->cur_off;
    uint32_t anchor = (target > doc->bom_off + 2048u) ? (target - 2048u) : doc->bom_off;
    if (anchor > doc->bom_off) {
        rn_file_t f;
        if (rn_file_open(&f, doc->path) && rn_file_seek(&f, anchor)) {
            uint8_t tmp[256];
            uint32_t got = rn_file_read(&f, tmp, sizeof(tmp));
            rn_file_close(&f);
            bool snapped = false;
            for (uint32_t i = 0; i < got; i++) {
                if (tmp[i] == '\n' && anchor + i + 1u < target) {
                    anchor += i + 1u;
                    snapped = true;
                    break;
                }
            }
            if (!snapped) {
                uint32_t s = 0;
                while (s < got && ((tmp[s] & 0xC0u) == 0x80u)) s++;
                anchor += s;
            }
        }
    }
    if (anchor >= target) anchor = doc->bom_off;
    uint32_t best = anchor;
    uint32_t last_page_bytes = 0;
    for (int guard = 0; guard < 24; guard++) {
        if (!rn_txt_layout_page_exact(doc, anchor, sz_idx, max_w, max_h)) break;
        last_page_bytes = (doc->next_off > doc->cur_off) ? (doc->next_off - doc->cur_off) : 0u;
        if (doc->next_off >= target || doc->next_off <= anchor) {
            best = anchor;
            break;
        }
        best = anchor;
        anchor = doc->next_off;
    }
    /* Avoid tiny <50% stub jumps when anchor fell right before target inside a long paragraph:
     * back off ~7/8 of a full page so the user always sees a full prior screen with 0 skipped text! */
    if (!doc->page_img[0] && last_page_bytes > 64u && target > best && (target - best) < (last_page_bytes / 2u)) {
        uint32_t back = (last_page_bytes * 7u) / 8u;
        uint32_t est = (target > doc->bom_off + back) ? (target - back) : doc->bom_off;
        if (est < best && rn_txt_layout_page_exact(doc, est, sz_idx, max_w, max_h)) {
            if (doc->next_off >= target) return true;
        }
    }
    return rn_txt_layout_page(doc, best, sz_idx, max_w, max_h);
}

#endif /* RN_TXT_ENGINE_H */
