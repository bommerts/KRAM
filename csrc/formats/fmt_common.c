#include "kram.h"
#include "zlib.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <time.h>

/* ============================================================================
 * KRAM Multi-Archive Common Utilities, Huffman Builder & Unified Dispatcher
 * Supports: .kram / .krm (KRAM), .zip (ZIP/ZIP64), .rar (RAR5/RAR4), .arj (ARJ)
 * ============================================================================ */

const char *arc_fmt_name(kram_arc_fmt_t fmt) {
    switch (fmt) {
        case ARC_FMT_KRM: return "KRAM (.kram/.krm)";
        case ARC_FMT_ZIP: return "ZIP (.zip)";
        case ARC_FMT_RAR: return "RAR (.rar)";
        case ARC_FMT_ARJ: return "ARJ (.arj)";
        default:          return "AUTO";
    }
}

kram_arc_fmt_t arc_fmt_parse(const char *name) {
    if (!name || !name[0]) return ARC_FMT_AUTO;
    if (_stricmp(name, "krm") == 0 || _stricmp(name, "kram") == 0) return ARC_FMT_KRM;
    if (_stricmp(name, "zip") == 0) return ARC_FMT_ZIP;
    if (_stricmp(name, "rar") == 0 || _stricmp(name, "rar5") == 0) return ARC_FMT_RAR;
    if (_stricmp(name, "arj") == 0) return ARC_FMT_ARJ;
    return ARC_FMT_AUTO;
}

kram_arc_fmt_t arc_fmt_from_ext(const char *path) {
    const char *ext = kram_get_ext(path);
    if (_stricmp(ext, "zip") == 0 || _stricmp(ext, "docx") == 0 ||
        _stricmp(ext, "xlsx") == 0 || _stricmp(ext, "pptx") == 0 ||
        _stricmp(ext, "jar") == 0 || _stricmp(ext, "epub") == 0) return ARC_FMT_ZIP;
    if (_stricmp(ext, "rar") == 0) return ARC_FMT_RAR;
    if (_stricmp(ext, "arj") == 0) return ARC_FMT_ARJ;
    return ARC_FMT_KRM;
}

kram_arc_fmt_t arc_fmt_from_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return ARC_FMT_AUTO;
    uint8_t hdr[64];
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);

    if (n >= KRAM_MAGIC_LEN && memcmp(hdr, KRAM_MAGIC, KRAM_MAGIC_LEN) == 0) return ARC_FMT_KRM;
    if (n >= 7 && memcmp(hdr, "Rar!\x1A\x07", 6) == 0 && (hdr[6] == 0x00 || (n >= 8 && hdr[6] == 0x01 && hdr[7] == 0x00)))
        return ARC_FMT_RAR;
    if (n >= 4 && hdr[0] == 'P' && hdr[1] == 'K' &&
        ((hdr[2] == 0x03 && hdr[3] == 0x04) || (hdr[2] == 0x05 && hdr[3] == 0x06) || (hdr[2] == 0x07 && hdr[3] == 0x08)))
        return ARC_FMT_ZIP;
    if (n >= 4 && hdr[0] == 0x60 && hdr[1] == 0xEA) return ARC_FMT_ARJ;

    /* Fallback to extension if SFX/prefixed archive */
    return arc_fmt_from_ext(path);
}

uint32_t kram_crc32(const uint8_t *data, size_t len) {
    return kram_crc32_update(0, data, len);
}

uint32_t kram_crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    uLong c = (uLong)crc;
    while (len > 0) {
        uInt chunk = (len > 0x40000000u) ? 0x40000000u : (uInt)len;
        c = crc32(c, data, chunk);
        data += chunk;
        len -= chunk;
    }
    return (uint32_t)c;
}

/* ============================================================================
 * Shared Recursive Input Collector & Safe Extraction Path Builder
 * ============================================================================ */
#ifdef _WIN32
static uint32_t filetime_to_unix(const FILETIME *ft) {
    uint64_t t = ((uint64_t)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    if (t < 116444736000000000ULL) return 0;
    return (uint32_t)((t - 116444736000000000ULL) / 10000000ULL);
}

static uint32_t filetime_to_dos(const FILETIME *ft) {
    FILETIME lft;
    WORD fdate = 0, ftime = 0;
    if (FileTimeToLocalFileTime(ft, &lft) && FileTimeToDosDateTime(&lft, &fdate, &ftime)) {
        return ((uint32_t)fdate << 16) | (uint32_t)ftime;
    }
    return ((uint32_t)(((2026 - 1980) << 9) | (1 << 5) | 1) << 16);
}
#else
static uint32_t unix_to_dos(time_t t) {
    struct tm lt;
    if (localtime_r(&t, &lt) && lt.tm_year >= 80) {
        uint32_t yr = (uint32_t)(lt.tm_year - 80);
        uint32_t fdate = (yr << 9) | ((uint32_t)(lt.tm_mon + 1) << 5) | (uint32_t)lt.tm_mday;
        uint32_t ftime = ((uint32_t)lt.tm_hour << 11) | ((uint32_t)lt.tm_min << 5) | ((uint32_t)lt.tm_sec >> 1);
        return (fdate << 16) | ftime;
    }
    return ((uint32_t)(((2026 - 1980) << 9) | (1 << 5) | 1) << 16);
}
#endif

static void in_list_push_ts(kram_in_list_t *fl, const char *rel, const char *full,
                            uint64_t size, uint32_t mtime_unix, uint32_t dos_time) {
    if (fl->count == fl->cap) {
        fl->cap = fl->cap ? fl->cap * 2 : 64;
        fl->items = (kram_in_file_t *)realloc(fl->items, fl->cap * sizeof(kram_in_file_t));
    }
    kram_in_file_t *it = &fl->items[fl->count++];
    it->rel_path = _strdup(rel);
    it->full_path = _strdup(full);
    it->size = size;
    it->mtime_unix = mtime_unix;
    it->dos_time = dos_time;
}

#ifdef _WIN32
static void in_list_push(kram_in_list_t *fl, const char *rel, const char *full,
                         uint64_t size, const FILETIME *ft) {
    in_list_push_ts(fl, rel, full, size, filetime_to_unix(ft), filetime_to_dos(ft));
}

static void collect_walk_rec(const char *root, const char *rel_prefix, kram_in_list_t *fl) {
    char pattern[MAX_PATH * 2];
    if (rel_prefix[0]) snprintf(pattern, sizeof(pattern), "%s\\%s\\*", root, rel_prefix);
    else snprintf(pattern, sizeof(pattern), "%s\\*", root);

    WIN32_FIND_DATAA ffd;
    HANDLE h = FindFirstFileA(pattern, &ffd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(ffd.cFileName, ".") == 0 || strcmp(ffd.cFileName, "..") == 0) continue;
        char next_rel[MAX_PATH * 2];
        if (rel_prefix[0]) snprintf(next_rel, sizeof(next_rel), "%s/%s", rel_prefix, ffd.cFileName);
        else snprintf(next_rel, sizeof(next_rel), "%s", ffd.cFileName);

        char full[MAX_PATH * 2];
        if (rel_prefix[0]) snprintf(full, sizeof(full), "%s\\%s\\%s", root, rel_prefix, ffd.cFileName);
        else snprintf(full, sizeof(full), "%s\\%s", root, ffd.cFileName);

        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char win_rel[MAX_PATH * 2];
            if (rel_prefix[0]) snprintf(win_rel, sizeof(win_rel), "%s\\%s", rel_prefix, ffd.cFileName);
            else snprintf(win_rel, sizeof(win_rel), "%s", ffd.cFileName);
            collect_walk_rec(root, win_rel, fl);
        } else {
            for (char *p = next_rel; *p; p++) if (*p == '\\') *p = '/';
            uint64_t sz = ((uint64_t)ffd.nFileSizeHigh << 32) | ffd.nFileSizeLow;
            in_list_push(fl, next_rel, full, sz, &ffd.ftLastWriteTime);
        }
    } while (FindNextFileA(h, &ffd));
    FindClose(h);
}
#else
static void collect_walk_rec(const char *root, const char *rel_prefix, kram_in_list_t *fl) {
    char dir_path[MAX_PATH * 2];
    if (rel_prefix[0]) snprintf(dir_path, sizeof(dir_path), "%s/%s", root, rel_prefix);
    else snprintf(dir_path, sizeof(dir_path), "%s", root);

    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char next_rel[MAX_PATH * 2];
        if (rel_prefix[0]) snprintf(next_rel, sizeof(next_rel), "%s/%s", rel_prefix, ent->d_name);
        else snprintf(next_rel, sizeof(next_rel), "%s", ent->d_name);

        char full[MAX_PATH * 2];
        snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);

        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            collect_walk_rec(root, next_rel, fl);
        } else if (S_ISREG(st.st_mode)) {
            in_list_push_ts(fl, next_rel, full, (uint64_t)st.st_size,
                            (uint32_t)st.st_mtime, unix_to_dos(st.st_mtime));
        }
    }
    closedir(d);
}
#endif

static int cmp_in_file(const void *a, const void *b) {
    return strcmp(((const kram_in_file_t *)a)->rel_path, ((const kram_in_file_t *)b)->rel_path);
}

bool kram_collect_inputs(const char *input_path, kram_in_list_t *out) {
    memset(out, 0, sizeof(*out));
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(input_path, GetFileExInfoStandard, &fad)) {
        fprintf(stderr, "Error: input path not found: %s\n", input_path);
        return false;
    }
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        collect_walk_rec(input_path, "", out);
        if (out->count > 1) qsort(out->items, out->count, sizeof(kram_in_file_t), cmp_in_file);
    } else {
        uint64_t sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        in_list_push(out, kram_get_basename(input_path), input_path, sz, &fad.ftLastWriteTime);
    }
#else
    struct stat st;
    if (stat(input_path, &st) != 0) {
        fprintf(stderr, "Error: input path not found: %s\n", input_path);
        return false;
    }
    if (S_ISDIR(st.st_mode)) {
        collect_walk_rec(input_path, "", out);
        if (out->count > 1) qsort(out->items, out->count, sizeof(kram_in_file_t), cmp_in_file);
    } else {
        in_list_push_ts(out, kram_get_basename(input_path), input_path, (uint64_t)st.st_size,
                        (uint32_t)st.st_mtime, unix_to_dos(st.st_mtime));
    }
#endif
    if (out->count == 0) {
        fprintf(stderr, "Error: no files found in %s\n", input_path);
        return false;
    }
    return true;
}

bool kram_collect_inputs_multi(const char **input_paths, size_t n_paths, kram_in_list_t *out) {
    if (n_paths == 0) return false;
    if (n_paths == 1) return kram_collect_inputs(input_paths[0], out);
    memset(out, 0, sizeof(*out));
    for (size_t i = 0; i < n_paths; i++) {
        bool is_dir = false;
        uint64_t sz = 0;
        uint32_t mt = 0, dt = 0;
#ifdef _WIN32
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (!GetFileAttributesExA(input_paths[i], GetFileExInfoStandard, &fad)) continue;
        is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        mt = filetime_to_unix(&fad.ftLastWriteTime);
        dt = filetime_to_dos(&fad.ftLastWriteTime);
#else
        struct stat st;
        if (stat(input_paths[i], &st) != 0) continue;
        is_dir = S_ISDIR(st.st_mode);
        sz = (uint64_t)st.st_size;
        mt = (uint32_t)st.st_mtime;
        dt = unix_to_dos(st.st_mtime);
#endif
        if (is_dir) {
            const char *base = kram_get_basename(input_paths[i]);
            kram_in_list_t sub = {0};
            collect_walk_rec(input_paths[i], "", &sub);
            for (size_t j = 0; j < sub.count; j++) {
                char pref[MAX_PATH * 2];
                snprintf(pref, sizeof(pref), "%s/%s", base, sub.items[j].rel_path);
                in_list_push_ts(out, pref, sub.items[j].full_path, sub.items[j].size,
                                sub.items[j].mtime_unix, sub.items[j].dos_time);
            }
            kram_in_list_free(&sub);
        } else {
            in_list_push_ts(out, kram_get_basename(input_paths[i]), input_paths[i], sz, mt, dt);
        }
    }
    if (out->count > 1) qsort(out->items, out->count, sizeof(kram_in_file_t), cmp_in_file);
    return out->count > 0;
}

void kram_in_list_free(kram_in_list_t *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].rel_path);
        free(list->items[i].full_path);
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

bool kram_safe_out_path(const char *out_dir, const char *entry_name, char *dst, size_t dst_cap) {
    if (!out_dir || !entry_name || !entry_name[0]) return false;
    /* Strip leading slashes/drive prefixes & sanitize path traversal */
    const char *p = entry_name;
    while (*p == '/' || *p == '\\') p++;
    if (p[0] && p[1] == ':') p += 2;
    while (*p == '/' || *p == '\\') p++;

#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    char clean[MAX_PATH * 2];
    size_t clen = 0;
    while (*p && clen + 2 < sizeof(clean)) {
        /* Reject ".." path components */
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || p[2] == '\\' || p[2] == '\0')) {
            fprintf(stderr, "Error: unsafe path traversal in archive entry: %s\n", entry_name);
            return false;
        }
        char c = (*p == '/' || *p == '\\') ? sep : *p;
        clean[clen++] = c;
        p++;
    }
    clean[clen] = '\0';
    if (clen == 0) return false;
    int n = snprintf(dst, dst_cap, "%s%c%s", out_dir, sep, clean);
    return (n > 0 && (size_t)n < dst_cap);
}

/* ============================================================================
 * Shared Length-Limited Canonical MSB-First Huffman Builder & Fast Decoder
 * Guaranteed exact Kraft sum == 2^max_bits, lengths in [1..max_bits].
 * ============================================================================ */
typedef struct {
    uint64_t weight;
    int32_t  left;
    int32_t  right;
    int32_t  sym;
} huff_node_t;

static void compute_depths(const huff_node_t *nodes, int idx, int depth, uint8_t *lens) {
    if (nodes[idx].sym >= 0) {
        lens[nodes[idx].sym] = (uint8_t)(depth > 255 ? 255 : depth);
        return;
    }
    compute_depths(nodes, nodes[idx].left, depth + 1, lens);
    compute_depths(nodes, nodes[idx].right, depth + 1, lens);
}

void kram_huff_build_lengths(const uint32_t *freqs, size_t n, int max_bits, uint8_t *lens_out, bool force_two_syms) {
    memset(lens_out, 0, n);
    if (n == 0) return;

    size_t active[512];
    size_t k = 0;
    for (size_t i = 0; i < n && i < 512; i++) {
        if (freqs[i] > 0) active[k++] = i;
    }
    if (k == 0) {
        if (force_two_syms && n >= 2) {
            lens_out[0] = 1;
            lens_out[1] = 1;
        }
        return;
    }
    if (k == 1) {
        lens_out[active[0]] = 1;
        if (force_two_syms && n >= 2) {
            size_t other = (active[0] == 0) ? 1 : 0;
            lens_out[other] = 1;
        }
        return;
    }

    /* Build optimal Huffman tree using simple O(k^2) min-extraction (k <= 510 -> < 0.05 ms!) */
    huff_node_t nodes[1024];
    int pool[512];
    int pool_n = (int)k;
    for (size_t i = 0; i < k; i++) {
        nodes[i].weight = freqs[active[i]];
        nodes[i].left = nodes[i].right = -1;
        nodes[i].sym = (int32_t)active[i];
        pool[i] = (int)i;
    }
    int next_node = (int)k;
    while (pool_n > 1) {
        /* Find 2 smallest weight nodes in pool */
        int i1 = 0, i2 = 1;
        if (nodes[pool[i2]].weight < nodes[pool[i1]].weight) { int t = i1; i1 = i2; i2 = t; }
        for (int i = 2; i < pool_n; i++) {
            uint64_t w = nodes[pool[i]].weight;
            if (w < nodes[pool[i1]].weight) { i2 = i1; i1 = i; }
            else if (w < nodes[pool[i2]].weight) { i2 = i; }
        }
        int n1 = pool[i1], n2 = pool[i2];
        int parent = next_node++;
        nodes[parent].weight = nodes[n1].weight + nodes[n2].weight;
        nodes[parent].left = n1;
        nodes[parent].right = n2;
        nodes[parent].sym = -1;
        /* Replace i1 with parent, remove i2 */
        pool[i1] = parent;
        pool[i2] = pool[--pool_n];
    }
    compute_depths(nodes, pool[0], 0, lens_out);

    /* Enforce max_bits while maintaining exact Kraft sum == (1ULL << max_bits) */
    bool overflow = false;
    for (size_t i = 0; i < k; i++) {
        if (lens_out[active[i]] > max_bits) {
            lens_out[active[i]] = (uint8_t)max_bits;
            overflow = true;
        }
    }
    if (!overflow) return;

    uint64_t target = 1ULL << max_bits;
    uint64_t kraft = 0;
    for (size_t i = 0; i < k; i++) kraft += 1ULL << (max_bits - lens_out[active[i]]);

    /* Step B: reduce kraft <= target by incrementing deepest < max_bits (tiebreak: lowest freq) */
    while (kraft > target) {
        int best = -1;
        for (size_t i = 0; i < k; i++) {
            size_t s = active[i];
            if (lens_out[s] < max_bits) {
                if (best < 0 || lens_out[s] > lens_out[best] ||
                    (lens_out[s] == lens_out[best] && freqs[s] < freqs[best])) {
                    best = (int)s;
                }
            }
        }
        if (best < 0) break;
        lens_out[best]++;
        kraft -= 1ULL << (max_bits - lens_out[best]);
    }

    /* Step C: fill slack up to exact target by decrementing highest-freq eligible symbol */
    while (kraft < target) {
        uint64_t rem = target - kraft;
        int best = -1;
        for (size_t i = 0; i < k; i++) {
            size_t s = active[i];
            if (lens_out[s] > 1) {
                uint64_t add = 1ULL << (max_bits - lens_out[s]);
                if (add <= rem) {
                    if (best < 0 || freqs[s] > freqs[best] ||
                        (freqs[s] == freqs[best] && lens_out[s] > lens_out[best])) {
                        best = (int)s;
                    }
                }
            }
        }
        if (best < 0) break;
        kraft += 1ULL << (max_bits - lens_out[best]);
        lens_out[best]--;
    }
}

void kram_huff_build_codes(const uint8_t *lens, size_t n, int max_bits, uint32_t *codes_out) {
    uint32_t bl_count[18] = {0};
    for (size_t i = 0; i < n; i++) {
        codes_out[i] = 0;
        if (lens[i] > 0 && lens[i] <= max_bits) bl_count[lens[i]]++;
    }
    uint32_t next_code[18] = {0};
    uint32_t code = 0;
    for (int b = 1; b <= max_bits; b++) {
        code = (code + bl_count[b - 1]) << 1;
        next_code[b] = code;
    }
    for (size_t i = 0; i < n; i++) {
        if (lens[i] > 0 && lens[i] <= max_bits) {
            codes_out[i] = next_code[lens[i]]++;
        }
    }
}

bool kram_huff_dec_init(kram_huff_dec_t *d, const uint8_t *lens, size_t n, int max_bits) {
    memset(d, 0, sizeof(*d));
    if (n > 512 || max_bits > 16) return false;
    uint32_t bl_count[18] = {0};
    int nonzero = 0;
    uint16_t last_sym = 0;
    for (size_t i = 0; i < n; i++) {
        if (lens[i] > max_bits) return false;
        if (lens[i] > 0) {
            bl_count[lens[i]]++;
            nonzero++;
            last_sym = (uint16_t)i;
            if (lens[i] > d->max_len) d->max_len = lens[i];
        }
    }
    if (nonzero == 0) {
        d->is_single = true;
        d->single_sym = 0;
        return true;
    }
    if (nonzero == 1) {
        d->is_single = true;
        d->single_sym = last_sym;
        /* Also populate normal tables in case 1-bit code 0 is read */
    }

    uint32_t next_code[18] = {0};
    uint32_t code = 0;
    uint16_t off = 0;
    for (int b = 1; b <= max_bits; b++) {
        code = (code + bl_count[b - 1]) << 1;
        next_code[b] = code;
        d->first_code[b] = (int32_t)code;
        d->max_code[b]   = (int32_t)(code + bl_count[b]);
        d->sym_off[b]    = off;
        off = (uint16_t)(off + bl_count[b]);
        if (bl_count[b] > 0 && d->max_code[b] > (1 << b)) return false;
    }

    uint16_t cur_off[18];
    memcpy(cur_off, d->sym_off, sizeof(cur_off));
    for (size_t i = 0; i < n; i++) {
        int l = lens[i];
        if (l == 0) continue;
        uint32_t c = next_code[l]++;
        d->syms[cur_off[l]++] = (uint16_t)i;
        if (l <= 12) {
            uint32_t shift = 12 - l;
            uint32_t start = c << shift;
            uint32_t cnt = 1U << shift;
            uint16_t entry = (uint16_t)((i << 5) | l);
            for (uint32_t k = 0; k < cnt; k++) {
                d->fast[start + k] = entry;
            }
        }
    }
    return true;
}

/* ============================================================================
 * Unified Multi-Format Dispatcher (pack, unpack, verify, info, convert)
 * ============================================================================ */
bool kram_arc_pack(const char *input_path, const char *output_path, kram_arc_fmt_t fmt,
                   kram_mode_t mode, const kram_neural_opts_t *nopts, kram_pack_stats_t *stats, bool quiet) {
    if (fmt == ARC_FMT_AUTO) fmt = arc_fmt_from_ext(output_path);
    kram_progress_report(0.0, "Scanning files...");
    switch (fmt) {
        case ARC_FMT_KRM: return kram_pack(input_path, output_path, mode, nopts, stats, quiet);
        case ARC_FMT_ZIP: return zip_arc_pack(input_path, output_path, mode, stats, quiet);
        case ARC_FMT_RAR: return rar_arc_pack(input_path, output_path, mode, stats, quiet);
        case ARC_FMT_ARJ: return arj_arc_pack(input_path, output_path, mode, stats, quiet);
        default:          return kram_pack(input_path, output_path, mode, nopts, stats, quiet);
    }
}

bool kram_arc_unpack(const char *archive_path, const char *output_dir_or_null,
                     kram_unpack_stats_t *stats, bool quiet) {
    kram_arc_fmt_t fmt = arc_fmt_from_file(archive_path);
    switch (fmt) {
        case ARC_FMT_KRM: return kram_unpack(archive_path, output_dir_or_null, stats, quiet);
        case ARC_FMT_ZIP: return zip_arc_unpack(archive_path, output_dir_or_null, stats, quiet);
        case ARC_FMT_RAR: return rar_arc_unpack(archive_path, output_dir_or_null, stats, quiet);
        case ARC_FMT_ARJ: return arj_arc_unpack(archive_path, output_dir_or_null, stats, quiet);
        default:
            fprintf(stderr, "Error: unrecognized archive format: %s\n", archive_path);
            return false;
    }
}

bool kram_arc_info(const char *archive_path) {
    kram_arc_fmt_t fmt = arc_fmt_from_file(archive_path);
    switch (fmt) {
        case ARC_FMT_KRM: return kram_info(archive_path);
        case ARC_FMT_ZIP: return zip_arc_info(archive_path);
        case ARC_FMT_RAR: return rar_arc_info(archive_path);
        case ARC_FMT_ARJ: return arj_arc_info(archive_path);
        default:
            fprintf(stderr, "Error: unrecognized archive format: %s\n", archive_path);
            return false;
    }
}

void kram_arc_listing_free(kram_arc_listing_t *lst) {
    if (!lst) return;
    for (size_t i = 0; i < lst->n_entries; i++) free(lst->entries[i].path);
    free(lst->entries);
    free(lst->buckets);
    memset(lst, 0, sizeof(*lst));
}

bool kram_arc_list(const char *archive_path, kram_arc_listing_t *out) {
    memset(out, 0, sizeof(*out));
    kram_arc_fmt_t fmt = arc_fmt_from_file(archive_path);
    switch (fmt) {
        case ARC_FMT_KRM: return kram_list_krm(archive_path, out);
        case ARC_FMT_ZIP: return zip_arc_list(archive_path, out);
        case ARC_FMT_RAR: return rar_arc_list(archive_path, out);
        case ARC_FMT_ARJ: return arj_arc_list(archive_path, out);
        default: return false;
    }
}

bool kram_arc_extract_one(const char *archive_path, const char *entry_path, kram_buf_t *out) {
    buf_init(out);
    kram_arc_fmt_t fmt = arc_fmt_from_file(archive_path);
    switch (fmt) {
        case ARC_FMT_KRM: return kram_extract_one_krm(archive_path, entry_path, out);
        case ARC_FMT_ZIP: return zip_arc_extract_one(archive_path, entry_path, out);
        case ARC_FMT_RAR: return rar_arc_extract_one(archive_path, entry_path, out);
        case ARC_FMT_ARJ: return arj_arc_extract_one(archive_path, entry_path, out);
        default: return false;
    }
}

bool kram_arc_pack_multi(const char **input_paths, size_t n_paths, const char *output_path,
                         kram_arc_fmt_t fmt, kram_mode_t mode, const kram_neural_opts_t *nopts,
                         kram_pack_stats_t *stats, bool quiet) {
    if (fmt == ARC_FMT_AUTO) fmt = arc_fmt_from_ext(output_path);
    kram_progress_report(0.0, "Scanning files...");
    kram_in_list_t fl;
    if (!kram_collect_inputs_multi(input_paths, n_paths, &fl)) return false;
    bool ok = false;
    switch (fmt) {
        case ARC_FMT_KRM: ok = kram_pack_list(&fl, output_path, mode, nopts, stats, quiet); break;
        case ARC_FMT_ZIP: ok = zip_arc_pack_list(&fl, output_path, mode, stats, quiet); break;
        case ARC_FMT_RAR: ok = rar_arc_pack_list(&fl, output_path, mode, stats, quiet); break;
        case ARC_FMT_ARJ: ok = arj_arc_pack_list(&fl, output_path, mode, stats, quiet); break;
        default:          ok = kram_pack_list(&fl, output_path, mode, nopts, stats, quiet); break;
    }
    kram_in_list_free(&fl);
    return ok;
}

static void remove_dir_rec(const char *dir) {
#ifdef _WIN32
    char pat[MAX_PATH * 2];
    snprintf(pat, sizeof(pat), "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
            char sub[MAX_PATH * 2];
            snprintf(sub, sizeof(sub), "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_dir_rec(sub);
            else DeleteFileA(sub);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
#else
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            char sub[MAX_PATH * 2];
            snprintf(sub, sizeof(sub), "%s/%s", dir, ent->d_name);
            struct stat st;
            if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode)) remove_dir_rec(sub);
            else unlink(sub);
        }
        closedir(d);
    }
    rmdir(dir);
#endif
}

bool kram_arc_convert(const char *in_archive, const char *out_archive, kram_arc_fmt_t out_fmt,
                      kram_mode_t mode, const kram_neural_opts_t *nopts) {
    char tmp_dir[MAX_PATH * 2];
#ifdef _WIN32
    char tmp_base[MAX_PATH];
    if (!GetTempPathA(sizeof(tmp_base), tmp_base)) strcpy(tmp_base, ".");
    snprintf(tmp_dir, sizeof(tmp_dir), "%skram_conv_%lu_%llu",
             tmp_base, (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
#else
    const char *tmp_base = getenv("TMPDIR");
    if (!tmp_base || !tmp_base[0]) tmp_base = "/tmp";
    snprintf(tmp_dir, sizeof(tmp_dir), "%s/kram_conv_%lu_%llu",
             tmp_base, (unsigned long)getpid(), (unsigned long long)(kram_now_sec() * 1000000.0));
#endif
    if (!kram_mkdir(tmp_dir)) {
        fprintf(stderr, "Error: failed to create temp directory: %s\n", tmp_dir);
        return false;
    }

    kram_arc_fmt_t in_fmt = arc_fmt_from_file(in_archive);
    if (out_fmt == ARC_FMT_AUTO) out_fmt = arc_fmt_from_ext(out_archive);
    printf("Converting %s [%s] -> %s [%s]...\n",
           in_archive, arc_fmt_name(in_fmt), out_archive, arc_fmt_name(out_fmt));

    bool ok = kram_arc_unpack(in_archive, tmp_dir, NULL, false);
    if (ok) {
        ok = kram_arc_pack(tmp_dir, out_archive, out_fmt, mode, nopts, NULL, false);
    }
    remove_dir_rec(tmp_dir);
    return ok;
}
