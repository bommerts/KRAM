#include "kram.h"
#include "zstd.h"
#ifndef LZMA_API_STATIC
#define LZMA_API_STATIC
#endif
#include "lzma.h"

/* ============================================================================
 * KRAM Pure C Compression Backends: Zstd, LZMA2, Order-0/1 rANS, Neural GPU
 * ============================================================================ */

bool zstd_compress_buf(const uint8_t *src, size_t len, int level, bool ldm, kram_buf_t *dst) {
    ZSTD_CCtx *cctx = ZSTD_createCCtx();
    if (!cctx) return false;

    ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, level);
    if (ldm && len >= 65536) {
        ZSTD_CCtx_setParameter(cctx, ZSTD_c_enableLongDistanceMatching, 1);
        ZSTD_CCtx_setParameter(cctx, ZSTD_c_windowLog, 27);
    }
    if (len >= 2 * 1024 * 1024) {
        int threads = kram_cpu_count();
        if (threads > 8) threads = 8;
        if (threads > 1) ZSTD_CCtx_setParameter(cctx, ZSTD_c_nbWorkers, threads);
    }

    size_t bound = ZSTD_compressBound(len);
    buf_reserve(dst, bound);
    size_t res = ZSTD_compress2(cctx, dst->data + dst->len, bound, src, len);
    ZSTD_freeCCtx(cctx);
    if (ZSTD_isError(res)) return false;
    dst->len += res;
    return true;
}

bool zstd_decompress_buf(const uint8_t *src, size_t len, kram_buf_t *dst) {
    unsigned long long content_size = ZSTD_getFrameContentSize(src, len);
    if (content_size != ZSTD_CONTENTSIZE_UNKNOWN && content_size != ZSTD_CONTENTSIZE_ERROR) {
        buf_reserve(dst, (size_t)content_size);
        size_t res = ZSTD_decompress(dst->data + dst->len, (size_t)content_size, src, len);
        if (ZSTD_isError(res)) return false;
        dst->len += res;
        return true;
    }
    /* Streaming fallback if frame size unknown */
    ZSTD_DCtx *dctx = ZSTD_createDCtx();
    if (!dctx) return false;
    ZSTD_inBuffer in = { src, len, 0 };
    uint8_t tmp[65536];
    bool ok = true;
    while (in.pos < in.size) {
        ZSTD_outBuffer out = { tmp, sizeof(tmp), 0 };
        size_t r = ZSTD_decompressStream(dctx, &out, &in);
        if (ZSTD_isError(r)) { ok = false; break; }
        if (out.pos > 0) buf_append(dst, tmp, out.pos);
    }
    ZSTD_freeDCtx(dctx);
    return ok;
}

bool lzma2_compress_buf(const uint8_t *src, size_t len, int level, kram_buf_t *dst) {
    uint32_t preset = (uint32_t)(level < 0 ? 0 : (level > 9 ? 9 : level));
    lzma_stream strm = LZMA_STREAM_INIT;
    lzma_ret ret;

    /* Use multi-threaded XZ encoder for large streams, single-thread for smaller buckets for best ratio */
    if (len >= 8 * 1024 * 1024 && preset <= 6) {
        lzma_mt mt;
        memset(&mt, 0, sizeof(mt));
        mt.preset = preset;
        mt.check = LZMA_CHECK_NONE;
        mt.threads = (uint32_t)kram_cpu_count();
        if (mt.threads > 8) mt.threads = 8;
        if (mt.threads < 1) mt.threads = 1;
        ret = lzma_stream_encoder_mt(&strm, &mt);
    } else {
        ret = lzma_easy_encoder(&strm, preset, LZMA_CHECK_NONE);
    }
    if (ret != LZMA_OK) return false;

    strm.next_in = src;
    strm.avail_in = len;

    uint8_t outbuf[65536];
    while (1) {
        strm.next_out = outbuf;
        strm.avail_out = sizeof(outbuf);
        ret = lzma_code(&strm, LZMA_FINISH);
        size_t have = sizeof(outbuf) - strm.avail_out;
        if (have > 0) buf_append(dst, outbuf, have);
        if (ret == LZMA_STREAM_END) break;
        if (ret != LZMA_OK) {
            lzma_end(&strm);
            return false;
        }
    }
    lzma_end(&strm);
    return true;
}

bool lzma2_decompress_buf(const uint8_t *src, size_t len, kram_buf_t *dst) {
    lzma_stream strm = LZMA_STREAM_INIT;
    lzma_ret ret = lzma_stream_decoder(&strm, UINT64_MAX, 0);
    if (ret != LZMA_OK) return false;

    strm.next_in = src;
    strm.avail_in = len;

    uint8_t outbuf[65536];
    while (1) {
        strm.next_out = outbuf;
        strm.avail_out = sizeof(outbuf);
        ret = lzma_code(&strm, LZMA_FINISH);
        size_t have = sizeof(outbuf) - strm.avail_out;
        if (have > 0) buf_append(dst, outbuf, have);
        if (ret == LZMA_STREAM_END) break;
        if (ret != LZMA_OK) {
            lzma_end(&strm);
            return false;
        }
    }
    lzma_end(&strm);
    return true;
}

static bool wants_rans_compete(kram_sclass_t sc) {
    return (sc == SCLASS_COLUMN_NUMERIC || sc == SCLASS_COLUMN_SMALL_IDS ||
            sc == SCLASS_PIXEL_RESIDUALS || sc == SCLASS_FLOAT_PLANES ||
            sc == SCLASS_AUDIO_RESIDUALS || sc == SCLASS_PREFLATE_CORR);
}

bool backend_compress_cpu(kram_sclass_t sc, const uint8_t *raw, size_t len, kram_mode_t mode,
                          kram_codec_t *out_codec, kram_buf_t *out_data) {
    buf_init(out_data);
    if (len == 0) {
        *out_codec = CODEC_STORE;
        return true;
    }

    /* Already tightly entropy-coded streams: check fast Zstd vs Store only */
    if (sc == SCLASS_JPEG_CODED) {
        kram_buf_t cand;
        buf_init(&cand);
        int zl = (mode == MODE_FAST) ? 1 : 9;
        if (zstd_compress_buf(raw, len, zl, false, &cand) && cand.len + 16 < len) {
            *out_codec = CODEC_ZSTD;
            *out_data = cand;
            return true;
        }
        buf_free(&cand);
        *out_codec = CODEC_STORE;
        buf_append(out_data, raw, len);
        return true;
    }

    kram_codec_t best_codec = CODEC_STORE;
    kram_buf_t best;
    buf_init_cap(&best, len);
    buf_append(&best, raw, len);

    /* Candidate 1: Zstd */
    {
        int zlvl = (mode == MODE_FAST) ? 3 : ((mode == MODE_BALANCED) ? 15 : 19);
        bool ldm = (mode != MODE_FAST);
        kram_buf_t cand;
        buf_init(&cand);
        if (zstd_compress_buf(raw, len, zlvl, ldm, &cand) && cand.len < best.len) {
            buf_free(&best);
            best = cand;
            best_codec = CODEC_ZSTD;
        } else {
            buf_free(&cand);
        }
    }

    /* Candidate 2: LZMA2 (in Balanced, Max, Neural fallback) */
    if (mode != MODE_FAST) {
        int llvl = (mode == MODE_BALANCED) ? 6 : 9;
        /* In Balanced mode, only run LZMA2 where it shines (text, code, xml, exe, structured, columns, float, pixels) */
        bool use_lzma = (mode != MODE_BALANCED) ||
                        (sc != SCLASS_AUDIO_RESIDUALS && sc != SCLASS_RAW_BINARY);
        if (use_lzma) {
            kram_buf_t cand;
            buf_init(&cand);
            if (lzma2_compress_buf(raw, len, llvl, &cand) && cand.len < best.len) {
                buf_free(&best);
                best = cand;
                best_codec = CODEC_LZMA2;
            } else {
                buf_free(&cand);
            }
        }
    }

    /* Candidate 3: Order-0 & Order-1 rANS (#3 Upgrade competition!) */
    if (wants_rans_compete(sc)) {
        kram_buf_t cand0;
        buf_init(&cand0);
        if (rans_compress_o0(raw, len, &cand0) && cand0.len < best.len) {
            buf_free(&best);
            best = cand0;
            best_codec = CODEC_RANS_O0;
        } else {
            buf_free(&cand0);
        }
        if (mode != MODE_FAST && len >= 256) {
            kram_buf_t cand1;
            buf_init(&cand1);
            if (rans_compress_o1(raw, len, &cand1) && cand1.len < best.len) {
                buf_free(&best);
                best = cand1;
                best_codec = CODEC_RANS_O1;
            } else {
                buf_free(&cand1);
            }
        }
    }

    *out_codec = best_codec;
    *out_data = best;
    return true;
}

bool backend_decompress_cpu(kram_codec_t codec, const uint8_t *comp, size_t len, kram_buf_t *out_raw) {
    switch (codec) {
        case CODEC_STORE:
            buf_append(out_raw, comp, len);
            return true;
        case CODEC_ZSTD:
            return zstd_decompress_buf(comp, len, out_raw);
        case CODEC_LZMA2:
            return lzma2_decompress_buf(comp, len, out_raw);
        case CODEC_RANS_O0:
            return rans_decompress_o0(comp, len, out_raw);
        case CODEC_RANS_O1:
            return rans_decompress_o1(comp, len, out_raw);
        case CODEC_NEURAL_GPU:
            return kram_neural_decompress(comp, len, out_raw);
        default:
            return false;
    }
}
