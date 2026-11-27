#ifndef KRAM_NEURAL_INTERNAL_H
#define KRAM_NEURAL_INTERNAL_H

#include "kram.h"

/* ============================================================================
 * Pure C Qwen2.5 BPE Tokenizer
 * ============================================================================ */
typedef struct {
    uint8_t *bytes;
    uint16_t len;
} bpe_tok_t;

typedef struct {
    uint64_t key;    /* ((uint64_t)a << 32) | b ; 0 = empty */
    uint32_t rank;
    uint32_t merged;
} bpe_merge_slot_t;

typedef struct {
    bpe_tok_t *vocab;
    uint32_t vocab_size;
    uint32_t byte_to_id[256];
    uint32_t bos_id;
    uint32_t eos_id;

    bpe_merge_slot_t *merges;
    size_t merges_cap; /* power of 2 */
} kram_bpe_t;

bool bpe_load(const char *tokenizer_json_path, kram_bpe_t *out);
void bpe_free(kram_bpe_t *bpe);
/* Encode arbitrary raw bytes to exact lossless Qwen2.5 BPE token IDs */
bool bpe_encode(const kram_bpe_t *bpe, const uint8_t *data, size_t len, uint32_t **out_ids, size_t *out_n);
/* Decode token IDs back to exact raw bytes */
bool bpe_decode(const kram_bpe_t *bpe, const uint32_t *ids, size_t n, kram_buf_t *out);

/* ============================================================================
 * Pure C Qwen2.5 Config + Memory-Mapped Safetensors Loader (Single & Sharded)
 * ============================================================================ */
typedef struct {
    int hidden_size;
    int intermediate_size;
    int num_layers;
    int num_q_heads;
    int num_kv_heads;
    int head_dim;
    int vocab_size;
    int bos_token_id;
    int tie_word_embeddings;
    float rms_norm_eps;
    float rope_theta;
} qwen_cfg_t;

typedef struct {
    char *name;
    int shard_idx;
    uint64_t data_off;
    uint64_t nbytes;
    int ndim;
    int64_t shape[4];
    char dtype[8]; /* "BF16", "F16", "F32" */
} st_tensor_t;

typedef struct {
    void *hfile;
    void *hmap;
    const uint8_t *base;
    uint64_t file_size;
    uint64_t data_base_off;
} st_shard_t;

typedef struct {
    qwen_cfg_t cfg;
    char snapshot_dir[512];
    st_shard_t *shards;
    int n_shards;
    st_tensor_t *tensors;
    size_t n_tensors;
} qwen_weights_t;

bool qwen_resolve_snapshot(const char *model_spec, char out_dir[512]);
bool qwen_weights_open(const char *snapshot_dir, qwen_weights_t *w);
void qwen_weights_close(qwen_weights_t *w);
const uint8_t *qwen_tensor_ptr(const qwen_weights_t *w, const char *name, uint64_t *out_nbytes, int64_t out_shape[4]);

#endif /* KRAM_NEURAL_INTERNAL_H */
