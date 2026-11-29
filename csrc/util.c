#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif
#include "kram.h"
#include "blake3.h"

/* ============================================================================
 * Dynamic Byte Buffer
 * ============================================================================ */
void buf_init(kram_buf_t *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_init_cap(kram_buf_t *b, size_t cap) {
    b->len = 0;
    b->cap = cap;
    b->data = cap ? (uint8_t *)malloc(cap) : NULL;
    if (cap && !b->data) { fprintf(stderr, "OOM allocating %zu bytes\n", cap); exit(1); }
}

void buf_free(kram_buf_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_reserve(kram_buf_t *b, size_t extra) {
    size_t need = b->len + extra;
    if (need <= b->cap) return;
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < need) ncap *= 2;
    uint8_t *p = (uint8_t *)realloc(b->data, ncap);
    if (!p) { fprintf(stderr, "OOM reallocating %zu bytes\n", ncap); exit(1); }
    b->data = p;
    b->cap = ncap;
}

void buf_push(kram_buf_t *b, uint8_t v) {
    if (b->len == b->cap) buf_reserve(b, 1);
    b->data[b->len++] = v;
}

void buf_append(kram_buf_t *b, const void *src, size_t n) {
    if (!n) return;
    buf_reserve(b, n);
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

void buf_append_u16le(kram_buf_t *b, uint16_t v) {
    uint8_t t[2] = { (uint8_t)(v & 0xFF), (uint8_t)(v >> 8) };
    buf_append(b, t, 2);
}

void buf_append_u32le(kram_buf_t *b, uint32_t v) {
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    buf_append(b, t, 4);
}

void buf_append_u64le(kram_buf_t *b, uint64_t v) {
    uint8_t t[8];
    for (int i = 0; i < 8; i++) t[i] = (uint8_t)(v >> (i * 8));
    buf_append(b, t, 8);
}

void buf_write_uvarint(kram_buf_t *b, uint64_t v) {
    buf_reserve(b, 10);
    while (v >= 0x80) {
        b->data[b->len++] = (uint8_t)((v & 0x7F) | 0x80);
        v >>= 7;
    }
    b->data[b->len++] = (uint8_t)v;
}

void buf_write_ivarint(kram_buf_t *b, int64_t v) {
    buf_write_uvarint(b, zigzag_enc(v));
}

bool buf_read_uvarint(const uint8_t *data, size_t len, size_t *pos, uint64_t *out) {
    uint64_t val = 0;
    unsigned shift = 0;
    while (*pos < len) {
        uint8_t byte = data[(*pos)++];
        val |= ((uint64_t)(byte & 0x7F)) << shift;
        if ((byte & 0x80) == 0) {
            *out = val;
            return true;
        }
        shift += 7;
        if (shift >= 64) return false;
    }
    return false;
}

bool buf_read_ivarint(const uint8_t *data, size_t len, size_t *pos, int64_t *out) {
    uint64_t u = 0;
    if (!buf_read_uvarint(data, len, pos, &u)) return false;
    *out = zigzag_dec(u);
    return true;
}

/* ============================================================================
 * Enum Names
 * ============================================================================ */
const char *sclass_name(kram_sclass_t c) {
    static const char *names[SCLASS_COUNT] = {
        "TextProse", "SourceCode", "XmlMarkup", "StructuredText",
        "ColumnNumeric", "ColumnSmallIds", "ColumnBinary", "PixelResiduals",
        "AudioResiduals", "FloatPlanes", "ExecutableCode", "ExecutableData",
        "PreflateCorr", "Skeleton", "JpegCoded", "RawBinary"
    };
    return ((unsigned)c < SCLASS_COUNT) ? names[c] : "Unknown";
}

const char *tx_kind_name(kram_tx_kind_t k) {
    static const char *names[TX_COUNT] = {
        "Raw", "ZipDeflate", "GzipDeflate", "PdfFlate", "PngPixels",
        "JpegDct", "JsonCol", "CsvCol", "LogTemplate", "XmlSplit",
        "WavPcm", "BmpPixels", "FloatShuf", "PeX64", "DeltaRef"
    };
    return ((unsigned)k < TX_COUNT) ? names[k] : "Unknown";
}

const char *codec_name(kram_codec_t c) {
    switch (c) {
        case CODEC_STORE:      return "Store";
        case CODEC_ZSTD:       return "Zstd";
        case CODEC_LZMA2:      return "Lzma2";
        case CODEC_RANS_O0:    return "rANS-O0";
        case CODEC_RANS_O1:    return "rANS-O1";
        case CODEC_NEURAL_GPU: return "NeuralGPU";
        default:               return "Unknown";
    }
}

/* ============================================================================
 * Timing, Hashing, File I/O
 * ============================================================================ */
double kram_now_sec(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq = {0};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

void kram_blake3(const uint8_t *data, size_t len, uint8_t out[32]) {
    blake3_hasher h;
    blake3_hasher_init(&h);
    if (len > 0) blake3_hasher_update(&h, data, len);
    blake3_hasher_finalize(&h, out, 32);
}

bool kram_read_file(const char *path, kram_buf_t *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
#ifdef _WIN32
    _fseeki64(f, 0, SEEK_END);
    int64_t sz = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
#else
    fseeko(f, 0, SEEK_END);
    int64_t sz = (int64_t)ftello(f);
    fseeko(f, 0, SEEK_SET);
#endif
    if (sz < 0) { fclose(f); return false; }
    buf_init_cap(out, (size_t)sz);
    if (sz > 0) {
        size_t rd = fread(out->data, 1, (size_t)sz, f);
        if (rd != (size_t)sz) { fclose(f); buf_free(out); return false; }
        out->len = (size_t)sz;
    }
    fclose(f);
    return true;
}

bool kram_mkdir(const char *path) {
    if (!path || !path[0]) return false;
#ifdef _WIN32
    if (CreateDirectoryA(path, NULL)) return true;
    return (GetLastError() == ERROR_ALREADY_EXISTS);
#else
    if (mkdir(path, 0755) == 0) return true;
    return (errno == EEXIST);
#endif
}

bool kram_mkdirs_for_file(const char *filepath) {
    char tmp[1024];
    size_t n = strlen(filepath);
    if (n >= sizeof(tmp)) return false;
    memcpy(tmp, filepath, n + 1);
#ifdef _WIN32
    for (size_t i = 0; i < n; i++) {
        if (tmp[i] == '/') tmp[i] = '\\';
    }
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '\\') {
            if (i == 2 && tmp[1] == ':') continue;
            tmp[i] = '\0';
            CreateDirectoryA(tmp, NULL);
            tmp[i] = '\\';
        }
    }
#else
    for (size_t i = 0; i < n; i++) {
        if (tmp[i] == '\\') tmp[i] = '/';
    }
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            mkdir(tmp, 0755);
            tmp[i] = '/';
        }
    }
#endif
    return true;
}

bool kram_write_file(const char *path, const uint8_t *data, size_t len) {
    kram_mkdirs_for_file(path);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (len > 0 && fwrite(data, 1, len, f) != len) { fclose(f); return false; }
    fclose(f);
    return true;
}

int kram_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors;
    return n > 0 ? n : 4;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 4;
#endif
}

/* ============================================================================
 * Cross-Platform Lightweight Work-Stealing Parallel-For
 * ============================================================================ */
#ifdef _WIN32
typedef struct {
    volatile LONG next_idx;
    size_t count;
    kram_par_fn fn;
    void *ctx;
} par_job_t;

static DWORD WINAPI par_worker(LPVOID arg) {
    par_job_t *j = (par_job_t *)arg;
    for (;;) {
        LONG idx = InterlockedIncrement(&j->next_idx) - 1;
        if ((size_t)idx >= j->count) break;
        j->fn((size_t)idx, j->ctx);
    }
    return 0;
}
#else
typedef struct {
    size_t next_idx;
    size_t count;
    kram_par_fn fn;
    void *ctx;
} par_job_t;

static void *par_worker(void *arg) {
    par_job_t *j = (par_job_t *)arg;
    for (;;) {
        size_t idx = __atomic_fetch_add(&j->next_idx, 1, __ATOMIC_RELAXED);
        if (idx >= j->count) break;
        j->fn(idx, j->ctx);
    }
    return NULL;
}
#endif

void kram_parallel_for(size_t count, int max_threads, kram_par_fn fn, void *ctx) {
    if (count == 0) return;
    if (count == 1 || max_threads <= 1) {
        for (size_t i = 0; i < count; i++) fn(i, ctx);
        return;
    }
    int nthreads = kram_cpu_count();
    if (max_threads > 0 && max_threads < nthreads) nthreads = max_threads;
    if ((size_t)nthreads > count) nthreads = (int)count;
    if (nthreads > 32) nthreads = 32;

    par_job_t job;
    job.next_idx = 0;
    job.count = count;
    job.fn = fn;
    job.ctx = ctx;

#ifdef _WIN32
    HANDLE handles[32];
    int spawned = 0;
    for (int t = 0; t < nthreads - 1; t++) {
        HANDLE h = CreateThread(NULL, 0, par_worker, &job, 0, NULL);
        if (h) handles[spawned++] = h;
    }
    /* Main thread participates */
    par_worker(&job);
    if (spawned > 0) {
        WaitForMultipleObjects((DWORD)spawned, handles, TRUE, INFINITE);
        for (int t = 0; t < spawned; t++) CloseHandle(handles[t]);
    }
#else
    pthread_t threads[32];
    int spawned = 0;
    for (int t = 0; t < nthreads - 1; t++) {
        if (pthread_create(&threads[spawned], NULL, par_worker, &job) == 0) {
            spawned++;
        }
    }
    /* Main thread participates */
    par_worker(&job);
    for (int t = 0; t < spawned; t++) {
        pthread_join(threads[t], NULL);
    }
#endif
}

/* ============================================================================
 * Thread-Safe Real-Time Progress Reporting
 * ============================================================================ */
static kram_progress_fn s_prog_fn  = NULL;
static void            *s_prog_ctx = NULL;

void kram_progress_set(kram_progress_fn fn, void *ctx) {
    s_prog_ctx = ctx;
    s_prog_fn  = fn;
}

bool kram_progress_active(void) {
    return s_prog_fn != NULL;
}

void kram_progress_report(double fraction, const char *stage) {
    kram_progress_fn fn = s_prog_fn;
    void *ctx = s_prog_ctx;
    if (!fn) return;
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    fn(fraction, stage, ctx);
}

void kram_prog_span_init(kram_prog_span_t *sp, double base_frac, double span_frac,
                         uint64_t total_units, const char *stage) {
    if (!sp) return;
    sp->base_frac   = base_frac;
    sp->span_frac   = span_frac;
    sp->total_units = total_units;
    sp->done_units  = 0;
    sp->stage       = stage;
    kram_progress_report(base_frac, stage);
}

void kram_prog_span_add(kram_prog_span_t *sp, uint64_t delta_units) {
    if (!sp || !s_prog_fn || delta_units == 0) return;
#ifdef _WIN32
    int64_t done = (int64_t)InterlockedExchangeAdd64((volatile LONG64 *)&sp->done_units, (LONG64)delta_units)
                   + (int64_t)delta_units;
#else
    int64_t done = __atomic_add_fetch(&sp->done_units, (int64_t)delta_units, __ATOMIC_RELAXED);
#endif
    double sub = (sp->total_units > 0) ? ((double)done / (double)sp->total_units) : 1.0;
    if (sub < 0.0) sub = 0.0;
    if (sub > 1.0) sub = 1.0;
    kram_progress_report(sp->base_frac + sp->span_frac * sub, sp->stage);
}

bool kram_write_file_prog(const char *path, const uint8_t *data, size_t len,
                          double base_frac, double span_frac, const char *stage) {
    if (!s_prog_fn || len < 512 * 1024) {
        kram_progress_report(base_frac, stage);
        bool ok = kram_write_file(path, data, len);
        if (ok) kram_progress_report(base_frac + span_frac, stage);
        return ok;
    }
    kram_mkdirs_for_file(path);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    kram_progress_report(base_frac, stage);
    const size_t chunk = 4 * 1024 * 1024;
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > chunk) n = chunk;
        if (fwrite(data + off, 1, n, f) != n) {
            fclose(f);
            return false;
        }
        off += n;
        kram_progress_report(base_frac + span_frac * ((double)off / (double)len), stage);
    }
    fclose(f);
    return true;
}
