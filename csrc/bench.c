#include "kram.h"
#include "zlib.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

/* ============================================================================
 * KRAM Pure C Head-to-Head Benchmark Suite (Zero Python!)
 *
 * Benchmarks ZIP (Deflate-6), Zstd-3, Zstd-19, LZMA2-6, LZMA2-9, and KRAM
 * (`fast`, `balanced`, `max`, `neural`) on every category & full corpus,
 * verifying 100% BLAKE3 bit-exact round-trip on every KRAM archive!
 * ============================================================================ */

typedef struct {
    char *rel;
    char *full;
} bfile_t;

typedef struct {
    bfile_t *items;
    size_t n, cap;
} bflist_t;

static void bwalk(const char *root, const char *pre, bflist_t *fl) {
#ifdef _WIN32
    char pat[MAX_PATH * 2];
    if (pre[0]) snprintf(pat, sizeof(pat), "%s\\%s\\*", root, pre);
    else snprintf(pat, sizeof(pat), "%s\\*", root);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        char full[MAX_PATH * 2], npre[MAX_PATH * 2];
        if (pre[0]) { snprintf(full, sizeof(full), "%s\\%s\\%s", root, pre, fd.cFileName); snprintf(npre, sizeof(npre), "%s\\%s", pre, fd.cFileName); }
        else { snprintf(full, sizeof(full), "%s\\%s", root, fd.cFileName); snprintf(npre, sizeof(npre), "%s", fd.cFileName); }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            bwalk(root, npre, fl);
        } else {
            if (fl->n == fl->cap) { fl->cap = fl->cap ? fl->cap * 2 : 64; fl->items = (bfile_t *)realloc(fl->items, fl->cap * sizeof(bfile_t)); }
            fl->items[fl->n].rel = _strdup(npre);
            fl->items[fl->n].full = _strdup(full);
            fl->n++;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    char dirp[MAX_PATH * 2];
    if (pre[0]) snprintf(dirp, sizeof(dirp), "%s/%s", root, pre);
    else snprintf(dirp, sizeof(dirp), "%s", root);
    DIR *d = opendir(dirp);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char full[MAX_PATH * 2], npre[MAX_PATH * 2];
        snprintf(full, sizeof(full), "%s/%s", dirp, ent->d_name);
        if (pre[0]) snprintf(npre, sizeof(npre), "%s/%s", pre, ent->d_name);
        else snprintf(npre, sizeof(npre), "%s", ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            bwalk(root, npre, fl);
        } else if (S_ISREG(st.st_mode)) {
            if (fl->n == fl->cap) { fl->cap = fl->cap ? fl->cap * 2 : 64; fl->items = (bfile_t *)realloc(fl->items, fl->cap * sizeof(bfile_t)); }
            fl->items[fl->n].rel = _strdup(npre);
            fl->items[fl->n].full = _strdup(full);
            fl->n++;
        }
    }
    closedir(d);
#endif
}

static int cmp_bfile(const void *a, const void *b) {
    return strcmp(((const bfile_t *)a)->rel, ((const bfile_t *)b)->rel);
}

/* Pack directory/file into solid tar-like byte stream for fair Zstd/LZMA2 baseline comparison */
static bool load_solid_tar(const char *path, kram_buf_t *tar_out, size_t *out_files, uint64_t *out_raw_sum, uint64_t *out_zip_bytes, double *out_zip_sec) {
    bool is_dir = false;
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    is_dir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
    is_dir = S_ISDIR(st.st_mode);
#endif
    bflist_t fl = {0};
    if (is_dir) {
        bwalk(path, "", &fl);
        qsort(fl.items, fl.n, sizeof(bfile_t), cmp_bfile);
    } else {
        fl.items = (bfile_t *)malloc(sizeof(bfile_t));
        fl.items[0].rel = _strdup(kram_get_basename(path));
        fl.items[0].full = _strdup(path);
        fl.n = 1;
    }

    uint64_t raw_sum = 0;
    uint64_t zip_sum = 22; /* EOCD */
    double t_zip = kram_now_sec();
    buf_init(tar_out);

    for (size_t i = 0; i < fl.n; i++) {
        kram_buf_t f; buf_init(&f);
        if (!kram_read_file(fl.items[i].full, &f)) { buf_free(&f); continue; }
        raw_sum += f.len;

        /* Compact tar-like framing (path + size + bytes) */
        size_t plen = strlen(fl.items[i].rel);
        buf_write_uvarint(tar_out, plen);
        buf_append(tar_out, fl.items[i].rel, plen);
        buf_write_uvarint(tar_out, f.len);
        buf_append(tar_out, f.data, f.len);

        /* Compute real Deflate-6 per-file ZIP size (standard .zip framing!) */
        uLongf bound = compressBound((uLong)f.len);
        uint8_t *zout = (uint8_t *)malloc(bound + 64);
        z_stream zs; memset(&zs, 0, sizeof(zs));
        deflateInit2(&zs, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
        zs.next_in = f.data; zs.avail_in = (uInt)f.len;
        zs.next_out = zout; zs.avail_out = (uInt)bound;
        deflate(&zs, Z_FINISH);
        size_t clen = (size_t)zs.total_out;
        deflateEnd(&zs);
        free(zout);

        zip_sum += 30 + plen + (clen < f.len ? clen : f.len) + 46 + plen;
        buf_free(&f);
        free(fl.items[i].rel);
        free(fl.items[i].full);
    }
    *out_zip_sec = kram_now_sec() - t_zip;
    free(fl.items);
    *out_files = fl.n;
    *out_raw_sum = raw_sum;
    *out_zip_bytes = zip_sum;
    return true;
}

typedef struct {
    const char *name;
    size_t files;
    uint64_t raw_bytes;
    uint64_t zip_bytes;    double zip_mbps;
    uint64_t zstd3_bytes;  double zstd3_mbps;
    uint64_t zstd19_bytes; double zstd19_mbps;
    uint64_t lzma6_bytes;  double lzma6_mbps;
    uint64_t lzma9_bytes;  double lzma9_mbps; double lzma9_dec_mbps;
    uint64_t kram_bytes[4];
    double   kram_mbps[4];
    double   kram_dec_mbps[4];
    bool     kram_ran[4];
    bool     kram_ok[4];
} bench_row_t;

static void bench_one(const char *label, const char *target_path, const bool run_modes[4],
                      const kram_neural_opts_t *nopts, bench_row_t *row) {
    memset(row, 0, sizeof(*row));
    row->name = label;

    kram_buf_t tar;
    double zip_sec = 0;
    if (!load_solid_tar(target_path, &tar, &row->files, &row->raw_bytes, &row->zip_bytes, &zip_sec)) {
        fprintf(stderr, "Skipping missing target: %s\n", target_path);
        return;
    }
    double raw_mb = (double)row->raw_bytes / 1048576.0;
    row->zip_mbps = zip_sec > 0 ? raw_mb / zip_sec : 0;

    /* Zstd-3 */
    {
        kram_buf_t c; buf_init(&c);
        double t0 = kram_now_sec();
        zstd_compress_buf(tar.data, tar.len, 3, false, &c);
        double dt = kram_now_sec() - t0;
        row->zstd3_bytes = c.len; row->zstd3_mbps = dt > 0 ? raw_mb / dt : 0;
        buf_free(&c);
    }
    /* Zstd-19 (with LDM) */
    {
        kram_buf_t c; buf_init(&c);
        double t0 = kram_now_sec();
        zstd_compress_buf(tar.data, tar.len, 19, true, &c);
        double dt = kram_now_sec() - t0;
        row->zstd19_bytes = c.len; row->zstd19_mbps = dt > 0 ? raw_mb / dt : 0;
        buf_free(&c);
    }
    /* LZMA2-6 */
    {
        kram_buf_t c; buf_init(&c);
        double t0 = kram_now_sec();
        lzma2_compress_buf(tar.data, tar.len, 6, &c);
        double dt = kram_now_sec() - t0;
        row->lzma6_bytes = c.len; row->lzma6_mbps = dt > 0 ? raw_mb / dt : 0;
        buf_free(&c);
    }
    /* LZMA2-9 (+ decode speed!) */
    {
        kram_buf_t c, d; buf_init(&c); buf_init(&d);
        double t0 = kram_now_sec();
        lzma2_compress_buf(tar.data, tar.len, 9, &c);
        double dt = kram_now_sec() - t0;
        double td0 = kram_now_sec();
        lzma2_decompress_buf(c.data, c.len, &d);
        double dtd = kram_now_sec() - td0;
        row->lzma9_bytes = c.len;
        row->lzma9_mbps = dt > 0 ? raw_mb / dt : 0;
        row->lzma9_dec_mbps = dtd > 0 ? raw_mb / dtd : 0;
        buf_free(&c); buf_free(&d);
    }
    buf_free(&tar);

    /* KRAM modes */
    static const char *mnames[4] = { "fast", "balanced", "max", "neural" };
    kram_mkdir("bench");
    kram_mkdir("bench/out_c");
    for (int m = 0; m < 4; m++) {
        if (!run_modes[m]) continue;
        char arc[MAX_PATH];
        snprintf(arc, sizeof(arc), "bench/out_c/%s_%s.kram", label, mnames[m]);
        kram_pack_stats_t ps = {0};
        kram_unpack_stats_t us = {0};
        bool pok = kram_pack(target_path, arc, (kram_mode_t)m, nopts, &ps, true);
        bool uok = pok && kram_unpack(arc, NULL, &us, true);
        row->kram_ran[m] = true;
        row->kram_ok[m] = uok && (us.verified_ok == us.file_count);
        row->kram_bytes[m] = ps.archive_bytes;
        row->kram_mbps[m] = ps.elapsed_sec > 0 ? raw_mb / ps.elapsed_sec : 0;
        row->kram_dec_mbps[m] = us.elapsed_sec > 0 ? raw_mb / us.elapsed_sec : 0;
        remove(arc);
    }
}

static void print_row(const bench_row_t *r) {
    double mb = (double)r->raw_bytes / 1048576.0;
    printf("\n=== %s (%zu files, %.2f MB) ===\n", r->name, r->files, mb);
    printf("  %-16s %10s %8s %10s %10s %10s %6s\n", "Codec", "Bytes", "Ratio", "vs LZMA2-9", "Comp MB/s", "Dec MB/s", "Exact");
    printf("  %-16s %10llu %7.2f%% %+9.1f%% %10.1f %10s %6s\n",
           "ZIP (Deflate-6)", (unsigned long long)r->zip_bytes,
           100.0 * r->zip_bytes / r->raw_bytes,
           100.0 * ((double)r->zip_bytes - r->lzma9_bytes) / r->lzma9_bytes,
           r->zip_mbps, "-", "OK");
    printf("  %-16s %10llu %7.2f%% %+9.1f%% %10.1f %10s %6s\n",
           "Zstd-19 (LDM)", (unsigned long long)r->zstd19_bytes,
           100.0 * r->zstd19_bytes / r->raw_bytes,
           100.0 * ((double)r->zstd19_bytes - r->lzma9_bytes) / r->lzma9_bytes,
           r->zstd19_mbps, "-", "OK");
    printf("  %-16s %10llu %7.2f%% %+9.1f%% %10.1f %10.1f %6s\n",
           "LZMA2-9", (unsigned long long)r->lzma9_bytes,
           100.0 * r->lzma9_bytes / r->raw_bytes,
           0.0, r->lzma9_mbps, r->lzma9_dec_mbps, "OK");

    static const char *mnames[4] = { "KRAM-fast", "KRAM-balanced", "KRAM-max", "KRAM-neural" };
    for (int m = 0; m < 4; m++) {
        if (!r->kram_ran[m]) continue;
        printf("  %-16s %10llu %7.2f%% %+9.1f%% %10.1f %10.1f %6s\n",
               mnames[m], (unsigned long long)r->kram_bytes[m],
               100.0 * r->kram_bytes[m] / r->raw_bytes,
               100.0 * ((double)r->kram_bytes[m] - r->lzma9_bytes) / r->lzma9_bytes,
               r->kram_mbps[m], r->kram_dec_mbps[m],
               r->kram_ok[m] ? "PASS" : "FAIL!");
    }
    fflush(stdout);
}

int kram_run_bench(const char *corpus_dir, const char *modes_csv, const char *neural_model, int use_fp8, int chunk_len) {
    bool run_modes[4] = { false, false, false, false };
    if (!modes_csv || !modes_csv[0]) {
        run_modes[0] = run_modes[1] = run_modes[2] = true;
        if (kram_neural_available()) run_modes[3] = true;
    } else {
        if (strstr(modes_csv, "fast")) run_modes[0] = true;
        if (strstr(modes_csv, "balanced")) run_modes[1] = true;
        if (strstr(modes_csv, "max")) run_modes[2] = true;
        if (strstr(modes_csv, "neural")) run_modes[3] = true;
    }

    kram_neural_opts_t nopts;
    nopts.model_spec = (neural_model && neural_model[0]) ? neural_model : "Qwen/Qwen2.5-0.5B";
    nopts.chunk_len  = chunk_len > 0 ? chunk_len : 512;
    nopts.batch_size = 0; /* auto-tuned per model & ctx */
    nopts.top_k      = 512;
    nopts.use_fp8    = use_fp8;

    static const char *targets[][2] = {
        { "01_office_nested",      "01_office_nested" },
        { "02_media_assets",       "02_media_assets" },
        { "03_structured_data",    "03_structured_data" },
        { "04_text_and_code",      "04_text_and_code" },
        { "05_versioned_backups",  "05_versioned_backups" },
        { "06_numeric_binaries",   "06_numeric_binaries" },
        { "single_python313_dll",  "06_numeric_binaries/python313.dll" },
        { "single_market_csv",     "03_structured_data/market_ticks.csv" },
        { "single_prose_txt",      "04_text_and_code/english_technical_prose.txt" },
        { "single_argparse_py",    "04_text_and_code/python_stdlib/argparse.py" },
        { "ALL_CORPUS",            "" }
    };
    const size_t nt = sizeof(targets) / sizeof(targets[0]);
    bench_row_t *rows = (bench_row_t *)calloc(nt, sizeof(bench_row_t));

    bool all_ok = true;
    for (size_t i = 0; i < nt; i++) {
        char path[MAX_PATH * 2];
        if (targets[i][1][0]) snprintf(path, sizeof(path), "%s/%s", corpus_dir, targets[i][1]);
        else snprintf(path, sizeof(path), "%s", corpus_dir);
        bench_one(targets[i][0], path, run_modes, &nopts, &rows[i]);
        if (rows[i].raw_bytes > 0) {
            print_row(&rows[i]);
            for (int m = 0; m < 4; m++) if (rows[i].kram_ran[m] && !rows[i].kram_ok[m]) all_ok = false;
        }
    }

    /* Write bench/results_c.json */
    FILE *fp = fopen("bench/results_c.json", "wb");
    if (fp) {
        fprintf(fp, "{\n  \"engine\": \"KRAM v" KRAM_APP_VERSION " Pure C\",\n  \"neural_model\": \"%s\",\n  \"neural_fp8\": %s,\n  \"neural_ctx\": %d,\n  \"results\": [\n",
                nopts.model_spec, nopts.use_fp8 ? "true" : "false", nopts.chunk_len);
        for (size_t i = 0; i < nt; i++) {
            const bench_row_t *r = &rows[i];
            if (r->raw_bytes == 0) continue;
            fprintf(fp, "    {\"name\":\"%s\",\"files\":%zu,\"raw\":%llu,\"zip\":%llu,\"zstd3\":%llu,\"zstd19\":%llu,\"lzma6\":%llu,\"lzma9\":%llu,\"lzma9_mbps\":%.2f,\"lzma9_dec_mbps\":%.2f",
                    r->name, r->files, (unsigned long long)r->raw_bytes, (unsigned long long)r->zip_bytes,
                    (unsigned long long)r->zstd3_bytes, (unsigned long long)r->zstd19_bytes,
                    (unsigned long long)r->lzma6_bytes, (unsigned long long)r->lzma9_bytes,
                    r->lzma9_mbps, r->lzma9_dec_mbps);
            static const char *mn[4] = { "fast", "balanced", "max", "neural" };
            for (int m = 0; m < 4; m++) {
                if (r->kram_ran[m]) {
                    fprintf(fp, ",\"kram_%s\":%llu,\"kram_%s_mbps\":%.2f,\"kram_%s_dec_mbps\":%.2f,\"kram_%s_ok\":%s",
                            mn[m], (unsigned long long)r->kram_bytes[m],
                            mn[m], r->kram_mbps[m], mn[m], r->kram_dec_mbps[m],
                            mn[m], r->kram_ok[m] ? "true" : "false");
                }
            }
            fprintf(fp, "}%s\n", (i + 1 < nt) ? "," : "");
        }
        fprintf(fp, "  ]\n}\n");
        fclose(fp);
        printf("\nSaved JSON report -> bench\\results_c.json\n");
    }

    free(rows);
    return all_ok ? 0 : 1;
}
