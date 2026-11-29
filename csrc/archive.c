#include "kram.h"
#ifdef _WIN32
#include <windows.h>
#endif

/* ============================================================================
 * KRAM Pure C Archive Orchestrator (Pack, Unpack, Verify, Info)
 * ============================================================================ */

typedef struct {
    char *rel_path;
    char *full_path;
    uint64_t size;
} file_item_t;

typedef struct {
    file_item_t *items;
    size_t count;
    size_t cap;
} file_list_t;

static void flist_push(file_list_t *fl, const char *rel, const char *full, uint64_t size) {
    if (fl->count == fl->cap) {
        fl->cap = fl->cap ? fl->cap * 2 : 64;
        fl->items = (file_item_t *)realloc(fl->items, fl->cap * sizeof(file_item_t));
    }
    fl->items[fl->count].rel_path  = _strdup(rel);
    fl->items[fl->count].full_path = _strdup(full);
    fl->items[fl->count].size      = size;
    fl->count++;
}

static void flist_free(file_list_t *fl) {
    for (size_t i = 0; i < fl->count; i++) {
        free(fl->items[i].rel_path);
        free(fl->items[i].full_path);
    }
    free(fl->items);
}

/* Sort files by (ext, full_rel_path) to preserve crate/package directory locality! */
static int cmp_file_item(const void *a, const void *b) {
    const file_item_t *fa = (const file_item_t *)a;
    const file_item_t *fb = (const file_item_t *)b;
    const char *ea = kram_get_ext(fa->rel_path);
    const char *eb = kram_get_ext(fb->rel_path);
    int r = _stricmp(ea, eb);
    if (r != 0) return r;
    return strcmp(fa->rel_path, fb->rel_path);
}

typedef struct {
    kram_buf_t raw;
    uint64_t raw_size;
    uint8_t hash[32];
    kram_tx_out_t tx;
    int32_t delta_base_idx; /* >= 0 if candidate for depth-1 delta */
    bool ok;
} pack_file_work_t;

typedef struct {
    file_list_t *fl;
    pack_file_work_t *work;
    kram_prog_span_t *span;
} read_ctx_t;

static void par_read_hash(size_t i, void *arg) {
    read_ctx_t *ctx = (read_ctx_t *)arg;
    pack_file_work_t *w = &ctx->work[i];
    buf_init(&w->raw);
    w->ok = kram_read_file(ctx->fl->items[i].full_path, &w->raw);
    if (w->ok) kram_blake3(w->raw.data, w->raw.len, w->hash);
    kram_prog_span_add(ctx->span, ctx->fl->items[i].size + 4096ULL);
}

static void par_transform(size_t i, void *arg) {
    read_ctx_t *ctx = (read_ctx_t *)arg;
    pack_file_work_t *w = &ctx->work[i];
    if (!w->ok) return;
    uint64_t weight = (uint64_t)w->raw.len + 4096ULL;
    if (w->delta_base_idx >= 0) {
        pack_file_work_t *base = &ctx->work[w->delta_base_idx];
        if (tx_delta_forward((uint32_t)w->delta_base_idx, base->raw.data, base->raw.len,
                             w->raw.data, w->raw.len, &w->tx)) {
            kram_prog_span_add(ctx->span, weight);
            return;
        }
    }
    tx_forward(ctx->fl->items[i].rel_path, w->raw.data, w->raw.len, 0, &w->tx);
    kram_prog_span_add(ctx->span, weight);
}

static void pool_ingest_tx(kram_chunk_pool_t *pool, const kram_tx_out_t *src, kram_tx_node_t *dst) {
    memset(dst, 0, sizeof(*dst));
    dst->kind = src->kind;
    buf_init(&dst->meta);
    if (src->meta.len > 0) buf_append(&dst->meta, src->meta.data, src->meta.len);

    dst->n_streams = src->n_streams;
    if (src->n_streams > 0) {
        dst->streams = (kram_stream_recipe_t *)calloc(src->n_streams, sizeof(kram_stream_recipe_t));
        for (size_t i = 0; i < src->n_streams; i++) {
            pool_add_stream(pool, src->streams[i].sclass,
                            src->streams[i].data.data, src->streams[i].data.len,
                            &dst->streams[i]);
        }
    }

    dst->n_children = src->n_children;
    if (src->n_children > 0) {
        dst->children = (kram_tx_node_t *)calloc(src->n_children, sizeof(kram_tx_node_t));
        for (size_t i = 0; i < src->n_children; i++) {
            pool_ingest_tx(pool, &src->children[i], &dst->children[i]);
        }
    }
}

typedef struct {
    kram_sclass_t *classes;
    kram_buf_t *raw_bufs;
    kram_codec_t *codecs;
    kram_buf_t *comp_bufs;
    kram_mode_t mode;
    kram_prog_span_t *span;
} bkt_comp_ctx_t;

static void par_compress_bucket(size_t i, void *arg) {
    bkt_comp_ctx_t *ctx = (bkt_comp_ctx_t *)arg;
    /* In Neural mode, first compute CPU baseline (LZMA2/Zstd/rANS) for every bucket;
     * then neural GPU runs sequentially on eligible high-entropy text/code/xml buckets
     * and only replaces CPU if strictly smaller! */
    kram_mode_t cpu_m = (ctx->mode == MODE_NEURAL) ? MODE_MAX : ctx->mode;
    backend_compress_cpu_prog(ctx->classes[i], ctx->raw_bufs[i].data, ctx->raw_bufs[i].len,
                              cpu_m, &ctx->codecs[i], &ctx->comp_bufs[i], ctx->span);
}

static bool neural_eligible_class(kram_sclass_t sc) {
    return (sc == SCLASS_TEXT_PROSE || sc == SCLASS_SOURCE_CODE ||
            sc == SCLASS_XML_MARKUP || sc == SCLASS_STRUCTURED_TEXT);
}

bool kram_pack_list(const kram_in_list_t *in_list, const char *output_path, kram_mode_t mode,
                    const kram_neural_opts_t *nopts, kram_pack_stats_t *stats, bool quiet) {
    double t0 = kram_now_sec();
    if (!in_list || in_list->count == 0) {
        fprintf(stderr, "Error: no input files to pack\n");
        return false;
    }

    file_list_t fl = {0};
    uint64_t read_units = 0;
    for (size_t i = 0; i < in_list->count; i++) {
        flist_push(&fl, in_list->items[i].rel_path, in_list->items[i].full_path, in_list->items[i].size);
        read_units += in_list->items[i].size + 4096ULL;
    }

    qsort(fl.items, fl.count, sizeof(file_item_t), cmp_file_item);

    pack_file_work_t *work = (pack_file_work_t *)calloc(fl.count, sizeof(pack_file_work_t));
    for (size_t i = 0; i < fl.count; i++) work[i].delta_base_idx = -1;

    kram_prog_span_t read_span;
    kram_prog_span_init(&read_span, 0.02, 0.10, read_units, "Reading & hashing files...");
    read_ctx_t rctx = { &fl, work, &read_span };
    kram_parallel_for(fl.count, kram_cpu_count(), par_read_hash, &rctx);

    uint64_t total_raw = 0;
    uint64_t tx_units = 0;
    for (size_t i = 0; i < fl.count; i++) {
        if (!work[i].ok) {
            fprintf(stderr, "Error reading file: %s\n", fl.items[i].full_path);
            for (size_t j = 0; j < fl.count; j++) buf_free(&work[j].raw);
            free(work); flist_free(&fl); return false;
        }
        total_raw += work[i].raw.len;
        tx_units += (uint64_t)work[i].raw.len + 4096ULL;
    }

    /* Depth-1 DeltaRef detection across ANY earlier file with the same basename
     * (preserves full directory/crate locality while catching versioned backups!). */
    for (size_t i = 1; i < fl.count; i++) {
        const char *bi = kram_get_basename(fl.items[i].rel_path);
        for (size_t j = 0; j < i; j++) {
            if (work[j].delta_base_idx >= 0) continue; /* keep depth <= 1 */
            if (_stricmp(kram_get_basename(fl.items[j].rel_path), bi) == 0) {
                if (memcmp(work[i].hash, work[j].hash, 32) != 0) {
                    /* Only delta if sizes are within 3x of each other (avoids unrelated mod.rs) */
                    size_t a = work[i].raw.len, b = work[j].raw.len;
                    if (a > 0 && b > 0 && a <= b * 3 && b <= a * 3) {
                        work[i].delta_base_idx = (int32_t)j;
                    }
                }
                break;
            }
        }
    }

    /* Parallel reversible transform stage */
    kram_prog_span_t tx_span;
    kram_prog_span_init(&tx_span, 0.12, 0.13, tx_units, "Running domain transforms...");
    rctx.span = &tx_span;
    kram_parallel_for(fl.count, kram_cpu_count(), par_transform, &rctx);

    /* Free raw file bytes immediately after transforms finish! */
    for (size_t i = 0; i < fl.count; i++) {
        work[i].raw_size = work[i].raw.len;
        buf_free(&work[i].raw);
    }

    /* Deduplicate & pool streams into typed global buckets */
    kram_prog_span_t dedup_span;
    kram_prog_span_init(&dedup_span, 0.25, 0.09, tx_units + 4096ULL, "Deduplicating streams...");
    kram_chunk_pool_t *pool = pool_create(fl.count);
    kram_manifest_t man;
    memset(&man, 0, sizeof(man));
    man.version = KRAM_VERSION;
    man.mode = mode;
    man.total_raw_bytes = total_raw;
    man.n_files = fl.count;
    man.files = (kram_file_entry_t *)calloc(fl.count, sizeof(kram_file_entry_t));

    for (size_t i = 0; i < fl.count; i++) {
        man.files[i].path = _strdup(fl.items[i].rel_path);
        man.files[i].raw_size = work[i].raw_size;
        memcpy(man.files[i].blake3, work[i].hash, 32);
        pool_ingest_tx(pool, &work[i].tx, &man.files[i].root);
        tx_out_free(&work[i].tx);
        kram_prog_span_add(&dedup_span, work[i].raw_size + 4096ULL);
    }
    free(work);
    kram_sclass_t *bkt_classes = NULL;
    kram_buf_t *bkt_raw = NULL;
    size_t n_buckets = 0;
    pool_build_buckets(pool, &bkt_classes, &bkt_raw, &n_buckets,
                       &man.chunks, &man.n_chunks, &man.total_dedup_saved);
    pool_destroy(pool);
    kram_prog_span_add(&dedup_span, 4096ULL);

    kram_codec_t *bkt_codecs = n_buckets ? (kram_codec_t *)calloc(n_buckets, sizeof(kram_codec_t)) : NULL;
    kram_buf_t   *bkt_comp   = n_buckets ? (kram_buf_t *)calloc(n_buckets, sizeof(kram_buf_t)) : NULL;

    bool do_neural = (mode == MODE_NEURAL && kram_neural_available());
    kram_mode_t cpu_m = (mode == MODE_NEURAL) ? MODE_MAX : mode;
    uint64_t comp_units = 0;
    for (size_t i = 0; i < n_buckets; i++) {
        comp_units += backend_cpu_work_units(bkt_classes[i], bkt_raw[i].len, cpu_m);
    }
    double cpu_span_frac = do_neural ? 0.42 : 0.58;
    kram_prog_span_t comp_span;
    kram_prog_span_init(&comp_span, 0.34, cpu_span_frac, comp_units, "Compressing buckets...");
    bkt_comp_ctx_t bctx = { bkt_classes, bkt_raw, bkt_codecs, bkt_comp, mode, &comp_span };
    kram_parallel_for(n_buckets, kram_cpu_count(), par_compress_bucket, &bctx);

    /* Neural GPU Pass (#1 Upgrade): single-load GPU execution over eligible text/code buckets! */
    if (do_neural) {
        uint64_t n_units = 0;
        for (size_t i = 0; i < n_buckets; i++) {
            if (!neural_eligible_class(bkt_classes[i]) || bkt_raw[i].len < 2048) continue;
            double cpu_bpb = (double)bkt_comp[i].len / (double)bkt_raw[i].len;
            if (cpu_bpb < 0.08) continue;
            n_units += (uint64_t)bkt_raw[i].len;
        }
        kram_prog_span_t n_span;
        kram_prog_span_init(&n_span, 0.76, 0.16, n_units, "Running neural GPU pass...");
        for (size_t i = 0; i < n_buckets; i++) {
            if (!neural_eligible_class(bkt_classes[i])) continue;
            if (bkt_raw[i].len < 2048) continue;
            /* Smart pre-filter: if CPU LZMA2 already crushed it below 0.08 b/B (ultra-repetitive),
             * LLM cannot beat LZMA2's long-range exact matches -> skip GPU time! */
            double cpu_bpb = (double)bkt_comp[i].len / (double)bkt_raw[i].len;
            if (cpu_bpb < 0.08) continue;

            kram_buf_t ncomp;
            buf_init(&ncomp);
            if (kram_neural_compress(bkt_raw[i].data, bkt_raw[i].len, nopts, &ncomp)) {
                if (ncomp.len < bkt_comp[i].len) {
                    buf_free(&bkt_comp[i]);
                    bkt_comp[i] = ncomp;
                    bkt_codecs[i] = CODEC_NEURAL_GPU;
                } else {
                    buf_free(&ncomp);
                }
            } else {
                buf_free(&ncomp);
            }
            kram_prog_span_add(&n_span, (uint64_t)bkt_raw[i].len);
        }
    }

    kram_progress_report(0.92, "Finalizing archive...");

    /* Populate manifest bucket records & compute payload offsets */
    man.n_buckets = n_buckets;
    man.buckets = n_buckets ? (kram_bucket_rec_t *)calloc(n_buckets, sizeof(kram_bucket_rec_t)) : NULL;
    uint64_t pay_off = 0;
    for (size_t i = 0; i < n_buckets; i++) {
        man.buckets[i].id = (uint16_t)i;
        man.buckets[i].sclass = bkt_classes[i];
        man.buckets[i].codec = bkt_codecs[i];
        man.buckets[i].raw_size = bkt_raw[i].len;
        man.buckets[i].compressed_size = bkt_comp[i].len;
        man.buckets[i].payload_offset = pay_off;
        buf_init(&man.buckets[i].codec_meta);
        pay_off += bkt_comp[i].len;
        buf_free(&bkt_raw[i]);
    }
    free(bkt_raw);
    free(bkt_classes);
    free(bkt_codecs);

    /* Compress manifest itself with Zstd (or LZMA2 in max/neural) */
    kram_buf_t man_raw, man_comp;
    buf_init(&man_raw);
    buf_init(&man_comp);
    manifest_encode(&man, &man_raw);
    uint8_t man_codec = (mode == MODE_FAST) ? CODEC_ZSTD : CODEC_LZMA2;
    bool mok = (man_codec == CODEC_ZSTD) ?
               zstd_compress_buf(man_raw.data, man_raw.len, 9, false, &man_comp) :
               lzma2_compress_buf(man_raw.data, man_raw.len, 6, &man_comp);
    if (!mok || man_comp.len >= man_raw.len) {
        man_codec = CODEC_STORE;
        man_comp.len = 0;
        buf_append(&man_comp, man_raw.data, man_raw.len);
    }
    buf_free(&man_raw);

    /* Assemble final .krm archive file:
     *   [6B magic "KRAM\x02\x00"][1B man_codec][4B man_comp_len][man_comp][bucket payloads...] */
    kram_buf_t out_file;
    buf_init_cap(&out_file, 16 + man_comp.len + (size_t)pay_off);
    buf_append(&out_file, KRAM_MAGIC, KRAM_MAGIC_LEN);
    buf_push(&out_file, man_codec);
    buf_append_u32le(&out_file, (uint32_t)man_comp.len);
    buf_append(&out_file, man_comp.data, man_comp.len);
    buf_free(&man_comp);

    for (size_t i = 0; i < n_buckets; i++) {
        buf_append(&out_file, bkt_comp[i].data, bkt_comp[i].len);
        buf_free(&bkt_comp[i]);
    }
    free(bkt_comp);

    bool wrote = kram_write_file_prog(output_path, out_file.data, out_file.len, 0.95, 0.05, "Writing archive...");
    double elapsed = kram_now_sec() - t0;

    if (stats) {
        stats->file_count = fl.count;
        stats->total_raw_bytes = total_raw;
        stats->archive_bytes = out_file.len;
        stats->dedup_saved_bytes = man.total_dedup_saved;
        stats->elapsed_sec = elapsed;
    }
    if (wrote) kram_progress_report(1.0, "Done");
    if (!quiet && wrote) {
        double mb = (double)total_raw / 1048576.0;
        double ratio = total_raw ? (100.0 * (double)out_file.len / (double)total_raw) : 0.0;
        printf("Packed %zu files (%.2f MB -> %.2f MB, %.2f%%) in %.2fs (%.1f MB/s) -> %s\n",
               fl.count, mb, (double)out_file.len / 1048576.0, ratio,
               elapsed, elapsed > 0 ? mb / elapsed : 0.0, output_path);
    }

    buf_free(&out_file);
    manifest_free(&man);
    flist_free(&fl);
    return wrote;
}

/* ============================================================================
 * Unpack & Verify
 * ============================================================================ */
typedef struct {
    const kram_manifest_t *man;
    const uint8_t *payload_base;
    kram_buf_t *bkt_raw;
    bool *bkt_ok;
} bkt_dec_ctx_t;

static void par_decompress_bucket(size_t i, void *arg) {
    bkt_dec_ctx_t *ctx = (bkt_dec_ctx_t *)arg;
    const kram_bucket_rec_t *b = &ctx->man->buckets[i];
    buf_init_cap(&ctx->bkt_raw[i], (size_t)b->raw_size);
    if (b->codec == CODEC_NEURAL_GPU) {
        /* Decompress GPU buckets sequentially below to avoid CUDA contention */
        ctx->bkt_ok[i] = true;
        return;
    }
    ctx->bkt_ok[i] = backend_decompress_cpu(b->codec,
                                            ctx->payload_base + b->payload_offset,
                                            (size_t)b->compressed_size,
                                            &ctx->bkt_raw[i]) &&
                     (ctx->bkt_raw[i].len == b->raw_size);
}

static bool reconstruct_node(const kram_tx_node_t *node, const kram_manifest_t *man,
                             const kram_buf_t *bkt_raw, const kram_buf_t *decoded_files,
                             kram_buf_t *out) {
    /* Gather streams from deduplicated chunk pool */
    kram_buf_t *streams = node->n_streams ? (kram_buf_t *)calloc(node->n_streams, sizeof(kram_buf_t)) : NULL;
    for (size_t s = 0; s < node->n_streams; s++) {
        const kram_stream_recipe_t *sr = &node->streams[s];
        buf_init_cap(&streams[s], (size_t)sr->raw_len);
        for (size_t c = 0; c < sr->n_chunks; c++) {
            uint32_t cid = sr->chunk_ids[c];
            if (cid >= man->n_chunks) { goto fail_s; }
            const kram_chunk_rec_t *cr = &man->chunks[cid];
            if (cr->bucket_id >= man->n_buckets ||
                cr->offset_in_bucket + cr->len > bkt_raw[cr->bucket_id].len) {
                goto fail_s;
            }
            buf_append(&streams[s], bkt_raw[cr->bucket_id].data + cr->offset_in_bucket, cr->len);
        }
    }

    if (node->kind == TX_DELTA_REF) {
        uint32_t bidx = 0;
        bool ok = tx_delta_base_idx(node->meta.data, node->meta.len, &bidx) &&
                  bidx < man->n_files &&
                  tx_delta_inverse(node->meta.data, node->meta.len, streams, node->n_streams,
                                   decoded_files[bidx].data, decoded_files[bidx].len, out);
        for (size_t s = 0; s < node->n_streams; s++) buf_free(&streams[s]);
        free(streams);
        return ok;
    }

    kram_buf_t *children = node->n_children ? (kram_buf_t *)calloc(node->n_children, sizeof(kram_buf_t)) : NULL;
    bool ok = true;
    for (size_t ch = 0; ch < node->n_children; ch++) {
        buf_init(&children[ch]);
        if (!reconstruct_node(&node->children[ch], man, bkt_raw, decoded_files, &children[ch])) {
            ok = false; break;
        }
    }
    if (ok) {
        ok = tx_inverse(node->kind, node->meta.data, node->meta.len,
                        streams, node->n_streams, children, node->n_children, out);
    }

    for (size_t ch = 0; ch < node->n_children; ch++) buf_free(&children[ch]);
    free(children);
    for (size_t s = 0; s < node->n_streams; s++) buf_free(&streams[s]);
    free(streams);
    return ok;

fail_s:
    for (size_t s = 0; s < node->n_streams; s++) buf_free(&streams[s]);
    free(streams);
    return false;
}

typedef struct {
    const kram_manifest_t *man;
    const kram_buf_t *bkt_raw;
    kram_buf_t *decoded;
    bool *ok_flags;
    bool pass_deltas;
    const char *out_dir;
} unpack_ctx_t;

static void par_unpack_files(size_t i, void *arg) {
    unpack_ctx_t *ctx = (unpack_ctx_t *)arg;
    const kram_file_entry_t *fe = &ctx->man->files[i];
    bool is_delta = (fe->root.kind == TX_DELTA_REF);
    if (is_delta != ctx->pass_deltas) return;

    buf_init(&ctx->decoded[i]);
    if (!reconstruct_node(&fe->root, ctx->man, ctx->bkt_raw, ctx->decoded, &ctx->decoded[i])) {
        ctx->ok_flags[i] = false;
        return;
    }
    uint8_t h[32];
    kram_blake3(ctx->decoded[i].data, ctx->decoded[i].len, h);
    if (memcmp(h, fe->blake3, 32) != 0) {
        fprintf(stderr, "BLAKE3 mismatch on file: %s (got %zu bytes)\n", fe->path, ctx->decoded[i].len);
        ctx->ok_flags[i] = false;
        return;
    }
    if (ctx->out_dir) {
        char full[MAX_PATH * 2];
        if (!kram_safe_out_path(ctx->out_dir, fe->path, full, sizeof(full)) ||
            !kram_write_file(full, ctx->decoded[i].data, ctx->decoded[i].len)) {
            ctx->ok_flags[i] = false;
            return;
        }
    }
    ctx->ok_flags[i] = true;
}

static bool load_archive(const char *path, kram_buf_t *file_buf, kram_manifest_t *man, size_t *out_pay_off) {
    buf_init(file_buf);
    if (!kram_read_file(path, file_buf)) return false;
    if (file_buf->len < KRAM_MAGIC_LEN + 5 || memcmp(file_buf->data, KRAM_MAGIC, KRAM_MAGIC_LEN) != 0) {
        buf_free(file_buf); return false;
    }
    uint8_t man_codec = file_buf->data[KRAM_MAGIC_LEN];
    uint32_t man_clen = rd_u32le(file_buf->data + KRAM_MAGIC_LEN + 1);
    size_t man_off = KRAM_MAGIC_LEN + 5;
    if (man_off + man_clen > file_buf->len) { buf_free(file_buf); return false; }

    kram_buf_t man_raw;
    buf_init(&man_raw);
    if (!backend_decompress_cpu((kram_codec_t)man_codec, file_buf->data + man_off, man_clen, &man_raw)) {
        buf_free(&man_raw); buf_free(file_buf); return false;
    }
    bool ok = manifest_decode(man_raw.data, man_raw.len, man);
    buf_free(&man_raw);
    if (!ok) { buf_free(file_buf); return false; }
    *out_pay_off = man_off + man_clen;
    return true;
}

bool kram_unpack(const char *archive_path, const char *output_dir_or_null,
                 kram_unpack_stats_t *stats, bool quiet) {
    double t0 = kram_now_sec();
    kram_buf_t fbuf;
    kram_manifest_t man;
    size_t pay_off = 0;
    if (!load_archive(archive_path, &fbuf, &man, &pay_off)) {
        fprintf(stderr, "Error: invalid KRAM archive: %s\n", archive_path);
        return false;
    }

    kram_buf_t *bkt_raw = man.n_buckets ? (kram_buf_t *)calloc(man.n_buckets, sizeof(kram_buf_t)) : NULL;
    bool *bkt_ok = man.n_buckets ? (bool *)calloc(man.n_buckets, sizeof(bool)) : NULL;

    bkt_dec_ctx_t bctx = { &man, fbuf.data + pay_off, bkt_raw, bkt_ok };
    kram_parallel_for(man.n_buckets, kram_cpu_count(), par_decompress_bucket, &bctx);

    /* Decompress any Neural GPU buckets sequentially */
    for (size_t i = 0; i < man.n_buckets; i++) {
        if (man.buckets[i].codec == CODEC_NEURAL_GPU) {
            bkt_ok[i] = kram_neural_decompress(fbuf.data + pay_off + man.buckets[i].payload_offset,
                                               (size_t)man.buckets[i].compressed_size,
                                               &bkt_raw[i]) &&
                        (bkt_raw[i].len == man.buckets[i].raw_size);
        }
        if (!bkt_ok[i]) {
            fprintf(stderr, "Error decompressing bucket %zu (%s / %s)\n",
                    i, sclass_name(man.buckets[i].sclass), codec_name(man.buckets[i].codec));
            for (size_t j = 0; j < man.n_buckets; j++) buf_free(&bkt_raw[j]);
            free(bkt_raw); free(bkt_ok); manifest_free(&man); buf_free(&fbuf);
            return false;
        }
    }
    free(bkt_ok);
    buf_free(&fbuf);

    kram_buf_t *decoded = man.n_files ? (kram_buf_t *)calloc(man.n_files, sizeof(kram_buf_t)) : NULL;
    bool *ok_flags = man.n_files ? (bool *)calloc(man.n_files, sizeof(bool)) : NULL;

    /* Pass 1: Non-delta files (bases) in parallel */
    unpack_ctx_t uctx = { &man, bkt_raw, decoded, ok_flags, false, output_dir_or_null };
    kram_parallel_for(man.n_files, kram_cpu_count(), par_unpack_files, &uctx);

    /* Pass 2: Depth-1 delta files in parallel (reading reconstructed bases!) */
    uctx.pass_deltas = true;
    kram_parallel_for(man.n_files, kram_cpu_count(), par_unpack_files, &uctx);

    size_t ok_cnt = 0;
    for (size_t i = 0; i < man.n_files; i++) {
        if (ok_flags[i]) ok_cnt++;
        buf_free(&decoded[i]);
    }
    free(decoded);
    free(ok_flags);
    for (size_t i = 0; i < man.n_buckets; i++) buf_free(&bkt_raw[i]);
    free(bkt_raw);

    double elapsed = kram_now_sec() - t0;
    if (stats) {
        stats->file_count = man.n_files;
        stats->verified_ok = ok_cnt;
        stats->total_raw_bytes = man.total_raw_bytes;
        stats->elapsed_sec = elapsed;
    }
    if (!quiet) {
        double mb = (double)man.total_raw_bytes / 1048576.0;
        printf("%s %zu/%zu files (%.2f MB) in %.2fs (%.1f MB/s)\n",
               output_dir_or_null ? "Unpacked" : "Verified",
               ok_cnt, man.n_files, mb, elapsed, elapsed > 0 ? mb / elapsed : 0.0);
    }

    bool all_ok = (ok_cnt == man.n_files);
    manifest_free(&man);
    return all_ok;
}

bool kram_info(const char *archive_path) {
    kram_buf_t fbuf;
    kram_manifest_t man;
    size_t pay_off = 0;
    if (!load_archive(archive_path, &fbuf, &man, &pay_off)) {
        fprintf(stderr, "Error: invalid KRAM archive: %s\n", archive_path);
        return false;
    }
    printf("KRAM Archive: %s (v%u, %zu files, %.2f MB raw -> %.2f MB archive, %.2f%%, dedup saved %.2f MB)\n",
           archive_path, man.version, man.n_files,
           (double)man.total_raw_bytes / 1048576.0, (double)fbuf.len / 1048576.0,
           man.total_raw_bytes ? 100.0 * (double)fbuf.len / (double)man.total_raw_bytes : 0.0,
           (double)man.total_dedup_saved / 1048576.0);
    printf("  %-22s %-10s %12s %12s %8s\n", "Bucket Class", "Codec", "Raw Bytes", "Comp Bytes", "Ratio");
    for (size_t i = 0; i < man.n_buckets; i++) {
        const kram_bucket_rec_t *b = &man.buckets[i];
        printf("  %-22s %-10s %12llu %12llu %7.2f%%\n",
               sclass_name(b->sclass), codec_name(b->codec),
               (unsigned long long)b->raw_size, (unsigned long long)b->compressed_size,
               b->raw_size ? 100.0 * (double)b->compressed_size / (double)b->raw_size : 0.0);
    }
    buf_free(&fbuf);
    manifest_free(&man);
    return true;
}

bool kram_pack(const char *input_path, const char *output_path, kram_mode_t mode,
               const kram_neural_opts_t *nopts, kram_pack_stats_t *stats, bool quiet) {
    kram_in_list_t fl;
    if (!kram_collect_inputs(input_path, &fl)) return false;
    bool ok = kram_pack_list(&fl, output_path, mode, nopts, stats, quiet);
    kram_in_list_free(&fl);
    return ok;
}

bool kram_list_krm(const char *archive_path, kram_arc_listing_t *out) {
    memset(out, 0, sizeof(*out));
    kram_buf_t fbuf;
    kram_manifest_t man;
    size_t pay_off = 0;
    if (!load_archive(archive_path, &fbuf, &man, &pay_off)) return false;

    out->fmt = ARC_FMT_KRM;
    snprintf(out->format_detail, sizeof(out->format_detail), "KRAM v%u", man.version);
    out->total_raw_bytes = man.total_raw_bytes;
    out->archive_bytes = fbuf.len;
    out->dedup_saved_bytes = man.total_dedup_saved;

    out->n_buckets = man.n_buckets;
    if (man.n_buckets > 0) {
        out->buckets = (kram_list_bucket_t *)calloc(man.n_buckets, sizeof(kram_list_bucket_t));
        for (size_t i = 0; i < man.n_buckets; i++) {
            snprintf(out->buckets[i].sclass, sizeof(out->buckets[i].sclass), "%s", sclass_name(man.buckets[i].sclass));
            snprintf(out->buckets[i].codec, sizeof(out->buckets[i].codec), "%s", codec_name(man.buckets[i].codec));
            out->buckets[i].raw_size = man.buckets[i].raw_size;
            out->buckets[i].comp_size = man.buckets[i].compressed_size;
        }
    }

    double overall_ratio = (man.total_raw_bytes > 0) ? ((double)fbuf.len / (double)man.total_raw_bytes) : 1.0;
    out->n_entries = man.n_files;
    if (man.n_files > 0) {
        out->entries = (kram_list_entry_t *)calloc(man.n_files, sizeof(kram_list_entry_t));
        for (size_t i = 0; i < man.n_files; i++) {
            const kram_file_entry_t *fe = &man.files[i];
            kram_list_entry_t *le = &out->entries[i];
            le->path = _strdup(fe->path);
            le->raw_size = fe->raw_size;
            /* Estimate per-file solid packed share proportionally using its bucket ratios if available */
            double est = (double)fe->raw_size * overall_ratio;
            if (fe->root.n_streams > 0) {
                double sum_est = 0.0;
                for (size_t s = 0; s < fe->root.n_streams; s++) {
                    const kram_stream_recipe_t *sr = &fe->root.streams[s];
                    double r = overall_ratio;
                    if (sr->n_chunks > 0 && sr->chunk_ids[0] < man.n_chunks) {
                        uint16_t bid = man.chunks[sr->chunk_ids[0]].bucket_id;
                        if (bid < man.n_buckets && man.buckets[bid].raw_size > 0) {
                            r = (double)man.buckets[bid].compressed_size / (double)man.buckets[bid].raw_size;
                        }
                    }
                    sum_est += (double)sr->raw_len * r;
                }
                if (sum_est > 0.0) est = sum_est;
            }
            le->packed_size = (uint64_t)(est + 0.5);
            le->checksum = rd_u32le(fe->blake3);
            snprintf(le->method, sizeof(le->method), "%s", tx_kind_name(fe->root.kind));
            le->is_dir = false;
            le->has_blake3 = true;
        }
    }

    buf_free(&fbuf);
    manifest_free(&man);
    return true;
}

bool kram_extract_one_krm(const char *archive_path, const char *entry_path, kram_buf_t *out) {
    buf_init(out);
    kram_buf_t fbuf;
    kram_manifest_t man;
    size_t pay_off = 0;
    if (!load_archive(archive_path, &fbuf, &man, &pay_off)) return false;

    size_t target_idx = (size_t)-1;
    for (size_t i = 0; i < man.n_files; i++) {
        if (_stricmp(man.files[i].path, entry_path) == 0) { target_idx = i; break; }
    }
    if (target_idx == (size_t)-1) {
        buf_free(&fbuf); manifest_free(&man); return false;
    }

    kram_buf_t *bkt_raw = man.n_buckets ? (kram_buf_t *)calloc(man.n_buckets, sizeof(kram_buf_t)) : NULL;
    bool *bkt_ok = man.n_buckets ? (bool *)calloc(man.n_buckets, sizeof(bool)) : NULL;
    bkt_dec_ctx_t bctx = { &man, fbuf.data + pay_off, bkt_raw, bkt_ok };
    kram_parallel_for(man.n_buckets, kram_cpu_count(), par_decompress_bucket, &bctx);
    for (size_t i = 0; i < man.n_buckets; i++) {
        if (man.buckets[i].codec == CODEC_NEURAL_GPU) {
            bkt_ok[i] = kram_neural_decompress(fbuf.data + pay_off + man.buckets[i].payload_offset,
                                               (size_t)man.buckets[i].compressed_size, &bkt_raw[i]) &&
                        (bkt_raw[i].len == man.buckets[i].raw_size);
        }
        if (!bkt_ok[i]) {
            for (size_t j = 0; j < man.n_buckets; j++) buf_free(&bkt_raw[j]);
            free(bkt_raw); free(bkt_ok); buf_free(&fbuf); manifest_free(&man); return false;
        }
    }
    free(bkt_ok);
    buf_free(&fbuf);

    kram_buf_t *decoded = (kram_buf_t *)calloc(man.n_files, sizeof(kram_buf_t));
    bool ok = true;
    const kram_file_entry_t *fe = &man.files[target_idx];
    if (fe->root.kind == TX_DELTA_REF) {
        uint32_t bidx = 0;
        if (!tx_delta_base_idx(fe->root.meta.data, fe->root.meta.len, &bidx) || bidx >= man.n_files) ok = false;
        else ok = reconstruct_node(&man.files[bidx].root, &man, bkt_raw, decoded, &decoded[bidx]);
    }
    if (ok) {
        ok = reconstruct_node(&fe->root, &man, bkt_raw, decoded, out);
        if (ok) {
            uint8_t h[32];
            kram_blake3(out->data, out->len, h);
            if (memcmp(h, fe->blake3, 32) != 0) ok = false;
        }
    }

    for (size_t i = 0; i < man.n_files; i++) buf_free(&decoded[i]);
    free(decoded);
    for (size_t i = 0; i < man.n_buckets; i++) buf_free(&bkt_raw[i]);
    free(bkt_raw);
    manifest_free(&man);
    if (!ok) buf_free(out);
    return ok;
}
