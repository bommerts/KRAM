#ifndef KRAM_H
#define KRAM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#include <intrin.h>
#else
#include <strings.h>
#ifndef _stricmp
#define _stricmp strcasecmp
#endif
#ifndef _strnicmp
#define _strnicmp strncasecmp
#endif
#ifndef _strdup
#define _strdup strdup
#endif
#ifndef MAX_PATH
#define MAX_PATH 1024
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define KRAM_APP_VERSION_MAJOR 1
#define KRAM_APP_VERSION_MINOR 0
#define KRAM_APP_VERSION_PATCH 5
#define KRAM_APP_VERSION       "1.0.5"
#define KRAM_GITHUB_REPO       "bommerts/KRAM"

#define KRAM_MAGIC "KRAM\x02\x00"
#define KRAM_MAGIC_LEN 6
#define KRAM_VERSION 3

static inline unsigned kram_bsr32(uint32_t v) {
#ifdef _MSC_VER
    unsigned long idx = 0;
    _BitScanReverse(&idx, (unsigned long)v);
    return (unsigned)idx;
#else
    return (unsigned)(31 - __builtin_clz(v));
#endif
}

static inline unsigned kram_bsr64(uint64_t v) {
#ifdef _MSC_VER
    unsigned long idx = 0;
    _BitScanReverse64(&idx, v);
    return (unsigned)idx;
#else
    return (unsigned)(63 - __builtin_clzll(v));
#endif
}

/* ============================================================================
 * Dynamic Byte Buffer (kram_buf_t)
 * ============================================================================ */
typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} kram_buf_t;

void buf_init(kram_buf_t *b);
void buf_init_cap(kram_buf_t *b, size_t cap);
void buf_free(kram_buf_t *b);
void buf_reserve(kram_buf_t *b, size_t extra);
void buf_push(kram_buf_t *b, uint8_t v);
void buf_append(kram_buf_t *b, const void *src, size_t n);
void buf_append_u16le(kram_buf_t *b, uint16_t v);
void buf_append_u32le(kram_buf_t *b, uint32_t v);
void buf_append_u64le(kram_buf_t *b, uint64_t v);
void buf_write_uvarint(kram_buf_t *b, uint64_t v);
void buf_write_ivarint(kram_buf_t *b, int64_t v);

bool buf_read_uvarint(const uint8_t *data, size_t len, size_t *pos, uint64_t *out);
bool buf_read_ivarint(const uint8_t *data, size_t len, size_t *pos, int64_t *out);

static inline uint16_t rd_u16le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t rd_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t rd_u64le(const uint8_t *p) {
    return (uint64_t)rd_u32le(p) | ((uint64_t)rd_u32le(p + 4) << 32);
}
static inline uint32_t rd_u32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline void wr_u32be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v & 0xFF);
}
static inline void wr_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);  p[3] = (uint8_t)(v >> 24);
}
static inline uint64_t zigzag_enc(int64_t v) {
    return ((uint64_t)v << 1) ^ (uint64_t)(v >> 63);
}
static inline int64_t zigzag_dec(uint64_t v) {
    return (int64_t)(v >> 1) ^ -(int64_t)(v & 1);
}

/* Utilities & Timing & Hashing & Threading */
double kram_now_sec(void);
void kram_blake3(const uint8_t *data, size_t len, uint8_t out[32]);
bool kram_read_file(const char *path, kram_buf_t *out);
bool kram_write_file(const char *path, const uint8_t *data, size_t len);
bool kram_mkdir(const char *path);
bool kram_mkdirs_for_file(const char *filepath);
int kram_cpu_count(void);

typedef void (*kram_par_fn)(size_t idx, void *ctx);
void kram_parallel_for(size_t count, int max_threads, kram_par_fn fn, void *ctx);

/* Thread-safe real-time progress reporting */
typedef void (*kram_progress_fn)(double fraction, const char *stage, void *ctx);
void kram_progress_set(kram_progress_fn fn, void *ctx);
bool kram_progress_active(void);
void kram_progress_report(double fraction, const char *stage);

typedef struct {
    double           base_frac;
    double           span_frac;
    uint64_t         total_units;
    volatile int64_t done_units;
    const char      *stage;
} kram_prog_span_t;

void kram_prog_span_init(kram_prog_span_t *sp, double base_frac, double span_frac,
                         uint64_t total_units, const char *stage);
void kram_prog_span_add(kram_prog_span_t *sp, uint64_t delta_units);
bool kram_write_file_prog(const char *path, const uint8_t *data, size_t len,
                          double base_frac, double span_frac, const char *stage);

/* ============================================================================
 * Core Format Enums
 * ============================================================================ */
typedef enum {
    SCLASS_TEXT_PROSE       = 0,
    SCLASS_SOURCE_CODE      = 1,
    SCLASS_XML_MARKUP       = 2,
    SCLASS_STRUCTURED_TEXT  = 3,
    SCLASS_COLUMN_NUMERIC   = 4,
    SCLASS_COLUMN_SMALL_IDS = 5,
    SCLASS_COLUMN_BINARY    = 6,
    SCLASS_PIXEL_RESIDUALS  = 7,
    SCLASS_AUDIO_RESIDUALS  = 8,
    SCLASS_FLOAT_PLANES     = 9,
    SCLASS_EXECUTABLE_CODE  = 10,
    SCLASS_EXECUTABLE_DATA  = 11,
    SCLASS_PREFLATE_CORR    = 12,
    SCLASS_SKELETON         = 13,
    SCLASS_JPEG_CODED       = 14,
    SCLASS_RAW_BINARY       = 15,
    SCLASS_COUNT            = 16
} kram_sclass_t;

const char *sclass_name(kram_sclass_t c);

typedef enum {
    TX_RAW          = 0,
    TX_ZIP_DEFLATE  = 1,
    TX_GZIP_DEFLATE = 2,
    TX_PDF_FLATE    = 3,
    TX_PNG_PIXELS   = 4,
    TX_JPEG_DCT     = 5,
    TX_JSON_COL     = 6,
    TX_CSV_COL      = 7,
    TX_LOG_TEMPLATE = 8,
    TX_XML_SPLIT    = 9,
    TX_WAV_PCM      = 10,
    TX_BMP_PIXELS   = 11,
    TX_FLOAT_SHUF   = 12,
    TX_PE_X64       = 13,
    TX_DELTA_REF    = 14,
    TX_COUNT        = 15
} kram_tx_kind_t;

const char *tx_kind_name(kram_tx_kind_t k);

typedef enum {
    CODEC_STORE       = 0,
    CODEC_ZSTD        = 1,
    CODEC_LZMA2       = 2,
    CODEC_RANS_O0     = 3,
    CODEC_RANS_O1     = 4,
    CODEC_NEURAL_GPU  = 5
} kram_codec_t;

const char *codec_name(kram_codec_t c);

typedef enum {
    MODE_FAST     = 0,
    MODE_BALANCED = 1,
    MODE_MAX      = 2,
    MODE_NEURAL   = 3
} kram_mode_t;

/* ============================================================================
 * File Detector
 * ============================================================================ */
typedef enum {
    DTYPE_ZIP,
    DTYPE_GZIP,
    DTYPE_PDF,
    DTYPE_PNG,
    DTYPE_JPEG,
    DTYPE_WAV,
    DTYPE_BMP,
    DTYPE_NDJSON,
    DTYPE_CSV,
    DTYPE_SERVER_LOG,
    DTYPE_XML_HTML,
    DTYPE_FLOAT32,
    DTYPE_FLOAT64,
    DTYPE_PE_ELF,
    DTYPE_SOURCE_CODE,
    DTYPE_PLAIN_TEXT,
    DTYPE_RAW_BINARY
} kram_dtype_t;

kram_dtype_t kram_detect_type(const char *path, const uint8_t *data, size_t len);
const char *kram_get_ext(const char *path);
const char *kram_get_basename(const char *path);

/* ============================================================================
 * Pure C 64-bit Bit-Level rANS Entropy Coders (#3 upgrade!)
 * ============================================================================ */
bool rans_compress_o0(const uint8_t *src, size_t src_len, kram_buf_t *dst);
bool rans_decompress_o0(const uint8_t *src, size_t src_len, kram_buf_t *dst);

/* Order-1 context-adaptive rANS (256 contexts -> crushes small IDs, residuals, columns!) */
bool rans_compress_o1(const uint8_t *src, size_t src_len, kram_buf_t *dst);
bool rans_decompress_o1(const uint8_t *src, size_t src_len, kram_buf_t *dst);

/* Bit-level magnitude-bucket + raw extra bits integer rANS encoder for signed i64 arrays!
 * Eliminates byte-alignment waste of varints on tabular numeric columns! */
bool rans_encode_i64_col(const int64_t *vals, size_t count, kram_buf_t *dst);
bool rans_decode_i64_col(const uint8_t *src, size_t src_len, size_t count, int64_t *out_vals);

/* ============================================================================
 * Transform Pipeline Tree
 * ============================================================================ */
typedef struct kram_tx_out kram_tx_out_t;

typedef struct {
    kram_sclass_t sclass;
    kram_buf_t data;
} kram_tx_stream_t;

struct kram_tx_out {
    kram_tx_kind_t kind;
    kram_buf_t meta;
    kram_tx_stream_t *streams;
    size_t n_streams;
    kram_tx_out_t *children;
    size_t n_children;
};

void tx_out_init(kram_tx_out_t *o, kram_tx_kind_t kind);
void tx_out_add_stream(kram_tx_out_t *o, kram_sclass_t sc, kram_buf_t *move_buf);
void tx_out_add_child(kram_tx_out_t *o, kram_tx_out_t *move_child);
void tx_out_free(kram_tx_out_t *o);

void tx_forward(const char *path, const uint8_t *data, size_t len, int depth, kram_tx_out_t *out);
bool tx_inverse(kram_tx_kind_t kind, const uint8_t *meta, size_t meta_len,
                const kram_buf_t *streams, size_t n_streams,
                const kram_buf_t *children, size_t n_children,
                kram_buf_t *out);

/* Individual transforms */
bool tx_zip_forward(const uint8_t *data, size_t len, int depth, kram_tx_out_t *out);
bool tx_zip_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, const kram_buf_t *children, size_t nc, kram_buf_t *out);

bool tx_gzip_forward(const char *path, const uint8_t *data, size_t len, int depth, kram_tx_out_t *out);
bool tx_gzip_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, const kram_buf_t *children, size_t nc, kram_buf_t *out);

bool tx_pdf_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_pdf_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_png_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_png_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_jpeg_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_jpeg_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_bmp_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_bmp_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_wav_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_wav_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_float_forward(const uint8_t *data, size_t len, int elem_size, kram_tx_out_t *out);
bool tx_float_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_json_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_json_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_csv_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_csv_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_log_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_log_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_xml_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_xml_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_pe_x64_forward(const uint8_t *data, size_t len, kram_tx_out_t *out);
bool tx_pe_x64_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out);

bool tx_delta_forward(uint32_t base_file_idx, const uint8_t *base, size_t blen,
                      const uint8_t *target, size_t tlen, kram_tx_out_t *out);
bool tx_delta_base_idx(const uint8_t *meta, size_t mlen, uint32_t *out_idx);
bool tx_delta_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns,
                      const uint8_t *base, size_t blen, kram_buf_t *out);

/* Deflate exact-reproduction helper shared by ZIP / GZIP / PDF / PNG */
bool deflate_try_unwrap(const uint8_t *comp, size_t comp_len, kram_buf_t *out_plain, kram_buf_t *out_corr);
bool deflate_recreate(const uint8_t *plain, size_t plain_len, const uint8_t *corr, size_t corr_len, kram_buf_t *out_comp);

/* ============================================================================
 * Deduplication Pool + Manifest + Archive API
 * ============================================================================ */
typedef struct {
    kram_sclass_t sclass;
    uint64_t raw_len;
    uint32_t *chunk_ids;
    size_t n_chunks;
} kram_stream_recipe_t;

typedef struct kram_tx_node kram_tx_node_t;
struct kram_tx_node {
    kram_tx_kind_t kind;
    kram_buf_t meta;
    kram_stream_recipe_t *streams;
    size_t n_streams;
    kram_tx_node_t *children;
    size_t n_children;
};

typedef struct {
    char *path;
    uint64_t raw_size;
    uint8_t blake3[32];
    kram_tx_node_t root;
} kram_file_entry_t;

typedef struct {
    uint16_t bucket_id;
    uint64_t offset_in_bucket;
    uint32_t len;
} kram_chunk_rec_t;

typedef struct {
    uint16_t id;
    kram_sclass_t sclass;
    kram_codec_t codec;
    uint64_t raw_size;
    uint64_t compressed_size;
    uint64_t payload_offset;
    kram_buf_t codec_meta;
} kram_bucket_rec_t;

typedef struct {
    uint16_t version;
    kram_mode_t mode;
    uint64_t total_raw_bytes;
    uint64_t total_dedup_saved;
    kram_file_entry_t *files;
    size_t n_files;
    kram_chunk_rec_t *chunks;
    size_t n_chunks;
    kram_bucket_rec_t *buckets;
    size_t n_buckets;
} kram_manifest_t;

void manifest_free(kram_manifest_t *m);
void manifest_encode(const kram_manifest_t *m, kram_buf_t *out);
bool manifest_decode(const uint8_t *data, size_t len, kram_manifest_t *out);

typedef struct kram_chunk_pool kram_chunk_pool_t;
kram_chunk_pool_t *pool_create(size_t file_count);
void pool_destroy(kram_chunk_pool_t *p);
void pool_add_stream(kram_chunk_pool_t *p, kram_sclass_t sc, const uint8_t *data, size_t len, kram_stream_recipe_t *out_recipe);
void pool_build_buckets(kram_chunk_pool_t *p,
                        kram_sclass_t **out_classes, kram_buf_t **out_bufs, size_t *out_nbuckets,
                        kram_chunk_rec_t **out_chunks, size_t *out_nchunks,
                        uint64_t *out_saved);

/* Backends (Zstd, LZMA2, rANS, Neural) */
bool zstd_compress_buf(const uint8_t *src, size_t len, int level, bool ldm, kram_buf_t *dst);
bool zstd_decompress_buf(const uint8_t *src, size_t len, kram_buf_t *dst);
bool lzma2_compress_buf(const uint8_t *src, size_t len, int level, kram_buf_t *dst);
bool lzma2_decompress_buf(const uint8_t *src, size_t len, kram_buf_t *dst);

uint64_t backend_cpu_work_units(kram_sclass_t sc, size_t len, kram_mode_t mode);
bool backend_compress_cpu_prog(kram_sclass_t sc, const uint8_t *raw, size_t len, kram_mode_t mode,
                               kram_codec_t *out_codec, kram_buf_t *out_data,
                               kram_prog_span_t *span);
bool backend_compress_cpu(kram_sclass_t sc, const uint8_t *raw, size_t len, kram_mode_t mode,
                          kram_codec_t *out_codec, kram_buf_t *out_data);
bool backend_decompress_cpu(kram_codec_t codec, const uint8_t *comp, size_t len, kram_buf_t *out_raw);

/* Pure C Direct CUDA Neural Engine (#1 upgrade!) */
typedef struct {
    const char *model_spec; /* e.g. "Qwen/Qwen2.5-0.5B", "Qwen/Qwen2.5-1.5B", "Qwen/Qwen2.5-3B", or snapshot path */
    int chunk_len;          /* default 512 (or 1024) */
    int batch_size;         /* default 512..1024 */
    int top_k;              /* default 512 */
    int use_fp8;            /* 1 = FP8 E4M3 Tensor Cores, 0 = BF16 */
} kram_neural_opts_t;

bool kram_neural_available(void);
bool kram_neural_compress(const uint8_t *raw, size_t len, const kram_neural_opts_t *opts, kram_buf_t *out);
bool kram_neural_decompress(const uint8_t *comp, size_t len, kram_buf_t *out);
void kram_neural_shutdown(void);

/* High-level Archive API */
typedef struct {
    size_t file_count;
    uint64_t total_raw_bytes;
    uint64_t archive_bytes;
    uint64_t dedup_saved_bytes;
    double elapsed_sec;
} kram_pack_stats_t;

typedef struct {
    size_t file_count;
    size_t verified_ok;
    uint64_t total_raw_bytes;
    double elapsed_sec;
} kram_unpack_stats_t;

bool kram_pack(const char *input_path, const char *output_path, kram_mode_t mode,
               const kram_neural_opts_t *nopts, kram_pack_stats_t *stats, bool quiet);
bool kram_unpack(const char *archive_path, const char *output_dir_or_null,
                 kram_unpack_stats_t *stats, bool quiet);
bool kram_info(const char *archive_path);
int  kram_run_bench(const char *corpus_dir, const char *modes_csv, const char *neural_model, int use_fp8, int chunk_len);

/* ============================================================================
 * Pure C Multi-Archive Support (.krm, .zip, .rar, .arj)
 * ============================================================================ */
typedef enum {
    ARC_FMT_AUTO = 0,
    ARC_FMT_KRM  = 1,
    ARC_FMT_ZIP  = 2,
    ARC_FMT_RAR  = 3,
    ARC_FMT_ARJ  = 4
} kram_arc_fmt_t;

const char *arc_fmt_name(kram_arc_fmt_t fmt);
kram_arc_fmt_t arc_fmt_parse(const char *name);
kram_arc_fmt_t arc_fmt_from_ext(const char *path);
kram_arc_fmt_t arc_fmt_from_file(const char *path);

/* Shared recursive input file list & helpers */
typedef struct {
    char *rel_path;   /* forward-slash relative path */
    char *full_path;  /* native filesystem path */
    uint64_t size;
    uint32_t mtime_unix;
    uint32_t dos_time;
} kram_in_file_t;

typedef struct {
    kram_in_file_t *items;
    size_t count;
    size_t cap;
} kram_in_list_t;

bool kram_collect_inputs(const char *input_path, kram_in_list_t *out);
bool kram_collect_inputs_multi(const char **input_paths, size_t n_paths, kram_in_list_t *out);
void kram_in_list_free(kram_in_list_t *list);
bool kram_safe_out_path(const char *out_dir, const char *entry_name, char *dst, size_t dst_cap);
uint32_t kram_crc32(const uint8_t *data, size_t len);
uint32_t kram_crc32_update(uint32_t crc, const uint8_t *data, size_t len);

/* Structured archive listing (for GUI explorer, inspector & quick preview) */
typedef struct {
    char *path;
    uint64_t raw_size;
    uint64_t packed_size;
    uint32_t checksum;
    char method[24];
    bool is_dir;
    bool has_blake3;
} kram_list_entry_t;

typedef struct {
    char sclass[24];
    char codec[16];
    uint64_t raw_size;
    uint64_t comp_size;
} kram_list_bucket_t;

typedef struct {
    kram_arc_fmt_t fmt;
    char format_detail[32];
    uint64_t total_raw_bytes;
    uint64_t archive_bytes;
    uint64_t dedup_saved_bytes;
    kram_list_entry_t *entries;
    size_t n_entries;
    kram_list_bucket_t *buckets;
    size_t n_buckets;
} kram_arc_listing_t;

void kram_arc_listing_free(kram_arc_listing_t *lst);
bool kram_arc_list(const char *archive_path, kram_arc_listing_t *out);
bool kram_arc_extract_one(const char *archive_path, const char *entry_path, kram_buf_t *out);
bool kram_arc_pack_multi(const char **input_paths, size_t n_paths, const char *output_path,
                         kram_arc_fmt_t fmt, kram_mode_t mode, const kram_neural_opts_t *nopts,
                         kram_pack_stats_t *stats, bool quiet);

/* Per-format list / extract-one / pack-list hooks */
bool kram_list_krm(const char *archive_path, kram_arc_listing_t *out);
bool kram_extract_one_krm(const char *archive_path, const char *entry_path, kram_buf_t *out);
bool kram_pack_list(const kram_in_list_t *fl, const char *output_path, kram_mode_t mode,
                    const kram_neural_opts_t *nopts, kram_pack_stats_t *stats, bool quiet);

bool zip_arc_pack_list(const kram_in_list_t *fl, const char *output_path, kram_mode_t mode, kram_pack_stats_t *stats, bool quiet);
bool zip_arc_list(const char *archive_path, kram_arc_listing_t *out);
bool zip_arc_extract_one(const char *archive_path, const char *entry_path, kram_buf_t *out);

bool rar_arc_pack_list(const kram_in_list_t *fl, const char *output_path, kram_mode_t mode, kram_pack_stats_t *stats, bool quiet);
bool rar_arc_list(const char *archive_path, kram_arc_listing_t *out);
bool rar_arc_extract_one(const char *archive_path, const char *entry_path, kram_buf_t *out);

bool arj_arc_pack_list(const kram_in_list_t *fl, const char *output_path, kram_mode_t mode, kram_pack_stats_t *stats, bool quiet);
bool arj_arc_list(const char *archive_path, kram_arc_listing_t *out);
bool arj_arc_extract_one(const char *archive_path, const char *entry_path, kram_buf_t *out);

/* Shared length-limited canonical MSB-first Huffman helpers (ARJ & RAR5) */
void kram_huff_build_lengths(const uint32_t *freqs, size_t n, int max_bits, uint8_t *lens_out, bool force_two_syms);
void kram_huff_build_codes(const uint8_t *lens, size_t n, int max_bits, uint32_t *codes_out);

typedef struct {
    uint16_t fast[4096];     /* (sym << 5) | len, 0 if >12 bits or unused */
    int32_t  first_code[18]; /* first canonical code of length b */
    int32_t  max_code[18];   /* exclusive upper bound of canonical codes of length b */
    uint16_t sym_off[18];    /* starting index in syms[] for length b */
    uint16_t syms[512];      /* symbols ordered by (len, sym) */
    int      max_len;
    uint16_t single_sym;
    bool     is_single;
} kram_huff_dec_t;

bool kram_huff_dec_init(kram_huff_dec_t *d, const uint8_t *lens, size_t n, int max_bits);

/* Unified Multi-Format Archive Operations */
bool kram_arc_pack(const char *input_path, const char *output_path, kram_arc_fmt_t fmt,
                   kram_mode_t mode, const kram_neural_opts_t *nopts, kram_pack_stats_t *stats, bool quiet);
bool kram_arc_unpack(const char *archive_path, const char *output_dir_or_null,
                     kram_unpack_stats_t *stats, bool quiet);
bool kram_arc_info(const char *archive_path);
bool kram_arc_convert(const char *in_archive, const char *out_archive, kram_arc_fmt_t out_fmt,
                      kram_mode_t mode, const kram_neural_opts_t *nopts);

/* Format-specific implementations (csrc/formats/) */
bool zip_arc_pack(const char *input_path, const char *output_path, kram_mode_t mode, kram_pack_stats_t *stats, bool quiet);
bool zip_arc_unpack(const char *archive_path, const char *output_dir_or_null, kram_unpack_stats_t *stats, bool quiet);
bool zip_arc_info(const char *archive_path);

bool rar_arc_pack(const char *input_path, const char *output_path, kram_mode_t mode, kram_pack_stats_t *stats, bool quiet);
bool rar_arc_unpack(const char *archive_path, const char *output_dir_or_null, kram_unpack_stats_t *stats, bool quiet);
bool rar_arc_info(const char *archive_path);

bool arj_arc_pack(const char *input_path, const char *output_path, kram_mode_t mode, kram_pack_stats_t *stats, bool quiet);
bool arj_arc_unpack(const char *archive_path, const char *output_dir_or_null, kram_unpack_stats_t *stats, bool quiet);
bool arj_arc_info(const char *archive_path);

#ifdef __cplusplus
}
#endif

#endif /* KRAM_H */
