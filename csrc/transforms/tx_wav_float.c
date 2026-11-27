#include "kram.h"
#include <math.h>

/* ============================================================================
 * KRAM Pure C WAV Audio Transform (Mid-Side + Levinson-Durbin Order-10 LPC +
 * FLAC-Style Partitioned Golomb-Rice Bitstream) & Float32/Float64 6-Mode
 * Predictor Transform
 * ============================================================================ */

static inline int32_t floor_div2(int32_t x) {
    return (x - (x & 1)) / 2;
}

typedef struct {
    kram_buf_t *buf;
    uint64_t acc;
    int bits;
} bsw_t;

static inline void bsw_init(bsw_t *w, kram_buf_t *b) { w->buf = b; w->acc = 0; w->bits = 0; }
static inline void bsw_put(bsw_t *w, uint32_t val, int n) {
    if (n <= 0) return;
    w->acc = (w->acc << n) | ((uint64_t)val & ((1ULL << n) - 1ULL));
    w->bits += n;
    while (w->bits >= 8) {
        w->bits -= 8;
        buf_push(w->buf, (uint8_t)((w->acc >> w->bits) & 0xFF));
    }
}
static inline void bsw_flush(bsw_t *w) {
    if (w->bits > 0) {
        buf_push(w->buf, (uint8_t)((w->acc << (8 - w->bits)) & 0xFF));
        w->bits = 0;
        w->acc = 0;
    }
}

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    uint64_t acc;
    int bits;
} bsr_t;

static inline void bsr_init(bsr_t *r, const uint8_t *d, size_t l) {
    r->data = d; r->len = l; r->pos = 0; r->acc = 0; r->bits = 0;
}
static inline uint32_t bsr_get(bsr_t *r, int n) {
    if (n <= 0) return 0;
    while (r->bits < n) {
        uint8_t b = (r->pos < r->len) ? r->data[r->pos++] : 0;
        r->acc = (r->acc << 8) | b;
        r->bits += 8;
    }
    r->bits -= n;
    return (uint32_t)((r->acc >> r->bits) & ((1ULL << n) - 1ULL));
}
static inline uint32_t bsr_get_unary0(bsr_t *r) {
    uint32_t q = 0;
    while (bsr_get(r, 1) == 0) {
        q++;
        if (q > 1000000) break;
    }
    return q;
}

#define WAV_BLK 4096
#define LPC_ORD 10
#define LPC_SHIFT 10

static void fit_lpc_order(const int32_t *s, size_t n, int order, int16_t *qcoef) {
    memset(qcoef, 0, sizeof(int16_t) * (size_t)order);
    if (n <= (size_t)order + 4) return;

    double r[LPC_ORD + 1] = {0};
    /* Hann-windowed autocorrelation for stability */
    for (int lag = 0; lag <= order; lag++) {
        double sum = 0.0;
        for (size_t i = (size_t)lag; i < n; i++) {
            sum += (double)s[i] * (double)s[i - lag];
        }
        r[lag] = sum;
    }
    if (r[0] < 1.0) return;
    r[0] *= 1.0001; /* tiny ridge for conditioning */

    double a[LPC_ORD + 1] = {0};
    double an[LPC_ORD + 1] = {0};
    double err = r[0];

    for (int m = 1; m <= order; m++) {
        double num = r[m];
        for (int j = 1; j < m; j++) num -= a[j] * r[m - j];
        double k = num / (err + 1e-12);
        if (k > 0.995) k = 0.995;
        if (k < -0.995) k = -0.995;
        an[m] = k;
        for (int j = 1; j < m; j++) an[j] = a[j] - k * a[m - j];
        for (int j = 1; j <= m; j++) a[j] = an[j];
        err *= (1.0 - k * k);
        if (err < 1e-9) break;
    }

    for (int j = 0; j < order; j++) {
        double v = a[j + 1] * (double)(1 << LPC_SHIFT);
        if (v > 32767.0) v = 32767.0;
        if (v < -32768.0) v = -32768.0;
        qcoef[j] = (int16_t)llround(v);
    }
}

static void encode_rice_partition(bsw_t *bw, const int32_t *res, size_t n) {
    /* Pick optimal Rice k in 0..14 (15 = raw escape) */
    uint64_t best_bits = UINT64_MAX;
    int best_k = 15;
    for (int k = 0; k <= 14; k++) {
        uint64_t bits = 0;
        bool too_big = false;
        for (size_t i = 0; i < n; i++) {
            uint32_t z = (uint32_t)zigzag_enc(res[i]);
            uint32_t q = z >> k;
            if (q > 64) { too_big = true; break; }
            bits += (uint64_t)q + 1 + (uint64_t)k;
        }
        if (!too_big && bits < best_bits) {
            best_bits = bits;
            best_k = k;
        }
    }
    bsw_put(bw, (uint32_t)best_k, 4);
    if (best_k == 15) {
        for (size_t i = 0; i < n; i++) {
            uint32_t z = (uint32_t)zigzag_enc(res[i]);
            bsw_put(bw, z, 20);
        }
    } else {
        uint32_t mask = (best_k == 0) ? 0u : ((1u << best_k) - 1u);
        for (size_t i = 0; i < n; i++) {
            uint32_t z = (uint32_t)zigzag_enc(res[i]);
            uint32_t q = z >> best_k;
            while (q > 16) { bsw_put(bw, 0, 16); q -= 16; }
            bsw_put(bw, 1u, (int)q + 1); /* q zeros followed by 1 */
            if (best_k > 0) bsw_put(bw, z & mask, best_k);
        }
    }
}

static void decode_rice_partition(bsr_t *br, int32_t *res, size_t n) {
    int k = (int)bsr_get(br, 4);
    if (k == 15) {
        for (size_t i = 0; i < n; i++) {
            uint32_t z = bsr_get(br, 20);
            res[i] = (int32_t)zigzag_dec(z);
        }
    } else {
        for (size_t i = 0; i < n; i++) {
            uint32_t q = bsr_get_unary0(br);
            uint32_t rem = (k > 0) ? bsr_get(br, k) : 0;
            uint32_t z = (q << k) | rem;
            res[i] = (int32_t)zigzag_dec(z);
        }
    }
}

static void encode_audio_channel(const int32_t *samples, size_t total, kram_buf_t *out) {
    bsw_t bw;
    bsw_init(&bw, out);
    int32_t res[WAV_BLK];
    size_t off = 0;
    while (off < total) {
        size_t n = (total - off > WAV_BLK) ? WAV_BLK : (total - off);
        const int32_t *blk = samples + off;
        int ord = (n > LPC_ORD + 8) ? LPC_ORD : 0;
        bsw_put(&bw, (uint32_t)ord, 4);
        if (ord > 0) {
            int16_t q[LPC_ORD];
            fit_lpc_order(blk, n, ord, q);
            for (int j = 0; j < ord; j++) bsw_put(&bw, (uint16_t)q[j], 16);
            /* Warmup samples verbatim (signed 18-bit -> fits Mid/Side of 16-bit PCM!) */
            for (int i = 0; i < ord; i++) bsw_put(&bw, (uint32_t)(blk[i] & 0x3FFFF), 18);
            for (size_t i = (size_t)ord; i < n; i++) {
                int64_t acc = 0;
                for (int j = 0; j < ord; j++) acc += (int64_t)q[j] * (int64_t)blk[i - 1 - j];
                int32_t pred = (int32_t)(acc >> LPC_SHIFT);
                res[i - ord] = blk[i] - pred;
            }
            size_t rlen = n - (size_t)ord;
            size_t npart = 16;
            size_t pbase = rlen / npart;
            size_t rem_p = rlen % npart;
            size_t pos = 0;
            for (size_t p = 0; p < npart; p++) {
                size_t plen = pbase + (p < rem_p ? 1 : 0);
                if (plen > 0) encode_rice_partition(&bw, res + pos, plen);
                pos += plen;
            }
        } else {
            for (size_t i = 0; i < n; i++) bsw_put(&bw, (uint32_t)(blk[i] & 0x3FFFF), 18);
        }
        off += n;
    }
    bsw_flush(&bw);
}

static bool decode_audio_channel(const uint8_t *src, size_t slen, size_t total, int32_t *samples) {
    bsr_t br;
    bsr_init(&br, src, slen);
    int32_t res[WAV_BLK];
    size_t off = 0;
    while (off < total) {
        size_t n = (total - off > WAV_BLK) ? WAV_BLK : (total - off);
        int32_t *blk = samples + off;
        int ord = (int)bsr_get(&br, 4);
        if (ord > LPC_ORD) return false;
        if (ord > 0) {
            int16_t q[LPC_ORD];
            for (int j = 0; j < ord; j++) q[j] = (int16_t)bsr_get(&br, 16);
            for (int i = 0; i < ord; i++) {
                uint32_t u = bsr_get(&br, 18);
                blk[i] = (u & 0x20000u) ? (int32_t)(u | 0xFFFC0000u) : (int32_t)u;
            }
            size_t rlen = n - (size_t)ord;
            size_t npart = 16;
            size_t pbase = rlen / npart;
            size_t rem_p = rlen % npart;
            size_t pos = 0;
            for (size_t p = 0; p < npart; p++) {
                size_t plen = pbase + (p < rem_p ? 1 : 0);
                if (plen > 0) decode_rice_partition(&br, res + pos, plen);
                pos += plen;
            }
            for (size_t i = (size_t)ord; i < n; i++) {
                int64_t acc = 0;
                for (int j = 0; j < ord; j++) acc += (int64_t)q[j] * (int64_t)blk[i - 1 - j];
                int32_t pred = (int32_t)(acc >> LPC_SHIFT);
                blk[i] = pred + res[i - ord];
            }
        } else {
            for (size_t i = 0; i < n; i++) {
                uint32_t u = bsr_get(&br, 18);
                blk[i] = (u & 0x20000u) ? (int32_t)(u | 0xFFFC0000u) : (int32_t)u;
            }
        }
        off += n;
    }
    return true;
}

bool tx_wav_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    if (len < 44 || memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WAVE", 4) != 0) return false;

    uint16_t audio_fmt = 0, channels = 0, bps = 0;
    size_t data_off = 0, data_len = 0;
    bool have_fmt = false, have_data = false;

    size_t pos = 12;
    while (pos + 8 <= len) {
        uint32_t csz = rd_u32le(data + pos + 4);
        if ((uint64_t)pos + 8 + csz > len) break;
        if (memcmp(data + pos, "fmt ", 4) == 0 && csz >= 16) {
            audio_fmt = rd_u16le(data + pos + 8);
            channels  = rd_u16le(data + pos + 10);
            bps       = rd_u16le(data + pos + 22);
            have_fmt = true;
        } else if (memcmp(data + pos, "data", 4) == 0) {
            data_off = pos + 8;
            data_len = csz;
            have_data = true;
            break;
        }
        pos += 8 + csz + (csz & 1);
    }

    if (!have_fmt || !have_data || audio_fmt != 1 || bps != 16 || (channels != 1 && channels != 2))
        return false;
    size_t frame_sz = (size_t)channels * 2;
    if (data_len < frame_sz * 32 || (data_len % frame_sz) != 0) return false;
    size_t nframes = data_len / frame_sz;

    int32_t *ch0 = (int32_t *)malloc(nframes * sizeof(int32_t));
    int32_t *ch1 = (channels == 2) ? (int32_t *)malloc(nframes * sizeof(int32_t)) : NULL;
    if (!ch0 || (channels == 2 && !ch1)) { free(ch0); free(ch1); return false; }

    const uint8_t *pcm = data + data_off;
    if (channels == 1) {
        for (size_t i = 0; i < nframes; i++) ch0[i] = (int16_t)rd_u16le(pcm + i * 2);
    } else {
        for (size_t i = 0; i < nframes; i++) {
            int32_t L = (int16_t)rd_u16le(pcm + i * 4);
            int32_t R = (int16_t)rd_u16le(pcm + i * 4 + 2);
            ch0[i] = floor_div2(L + R); /* Mid */
            ch1[i] = L - R;             /* Side */
        }
    }

    kram_buf_t skel, bs0, bs1;
    buf_init_cap(&skel, data_off + (len - data_off - data_len) + 16);
    buf_append(&skel, data, data_off);
    if (data_off + data_len < len) buf_append(&skel, data + data_off + data_len, len - data_off - data_len);

    buf_init_cap(&bs0, data_len / 2);
    encode_audio_channel(ch0, nframes, &bs0);
    buf_init(&bs1);
    if (channels == 2) {
        buf_reserve(&bs1, data_len / 2);
        encode_audio_channel(ch1, nframes, &bs1);
    }
    free(ch0); free(ch1);

    tx_out_init(out, TX_WAV_PCM);
    buf_push(&out->meta, (uint8_t)channels);
    buf_write_uvarint(&out->meta, data_off);
    buf_write_uvarint(&out->meta, nframes);
    buf_write_uvarint(&out->meta, bs0.len);
    buf_write_uvarint(&out->meta, bs1.len);

    /* Combine both bitstreams into one SCLASS_AUDIO_RESIDUALS stream */
    if (bs1.len > 0) buf_append(&bs0, bs1.data, bs1.len);
    buf_free(&bs1);

    tx_out_add_stream(out, SCLASS_SKELETON, &skel);
    tx_out_add_stream(out, SCLASS_AUDIO_RESIDUALS, &bs0);
    return true;
}

bool tx_wav_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 2 || mlen < 4) return false;
    size_t mpos = 0;
    uint8_t channels = meta[mpos++];
    uint64_t data_off = 0, nframes = 0, b0len = 0, b1len = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &data_off)) return false;
    if (!buf_read_uvarint(meta, mlen, &mpos, &nframes)) return false;
    if (!buf_read_uvarint(meta, mlen, &mpos, &b0len)) return false;
    if (!buf_read_uvarint(meta, mlen, &mpos, &b1len)) return false;
    if (streams[0].len < data_off || streams[1].len != b0len + b1len) return false;

    int32_t *ch0 = (int32_t *)malloc((size_t)nframes * sizeof(int32_t));
    int32_t *ch1 = (channels == 2) ? (int32_t *)malloc((size_t)nframes * sizeof(int32_t)) : NULL;
    if (!ch0 || (channels == 2 && !ch1)) { free(ch0); free(ch1); return false; }

    bool ok = decode_audio_channel(streams[1].data, (size_t)b0len, (size_t)nframes, ch0);
    if (ok && channels == 2) {
        ok = decode_audio_channel(streams[1].data + b0len, (size_t)b1len, (size_t)nframes, ch1);
    }
    if (!ok) { free(ch0); free(ch1); return false; }

    buf_append(out, streams[0].data, (size_t)data_off);
    buf_reserve(out, (size_t)nframes * channels * 2);
    if (channels == 1) {
        for (size_t i = 0; i < (size_t)nframes; i++) buf_append_u16le(out, (uint16_t)(int16_t)ch0[i]);
    } else {
        for (size_t i = 0; i < (size_t)nframes; i++) {
            int32_t M = ch0[i], S = ch1[i];
            int32_t R = M - floor_div2(S);
            int32_t L = R + S;
            buf_append_u16le(out, (uint16_t)(int16_t)L);
            buf_append_u16le(out, (uint16_t)(int16_t)R);
        }
    }
    if (streams[0].len > data_off) {
        buf_append(out, streams[0].data + data_off, streams[0].len - (size_t)data_off);
    }
    free(ch0); free(ch1);
    return true;
}

/* ============================================================================
 * Float32 / Float64 6-Mode Adaptive Predictor + Byte-Transpose Transform
 * ============================================================================ */
static inline uint64_t f32_to_sortable(uint32_t u) {
    uint32_t mask = (u & 0x80000000u) ? 0xFFFFFFFFu : 0x80000000u;
    return (uint64_t)(u ^ mask);
}
static inline uint32_t sortable_to_f32(uint32_t u) {
    uint32_t mask = (u & 0x80000000u) ? 0x80000000u : 0xFFFFFFFFu;
    return u ^ mask;
}
static inline uint64_t f64_to_sortable(uint64_t u) {
    uint64_t mask = (u & 0x8000000000000000ULL) ? 0xFFFFFFFFFFFFFFFFULL : 0x8000000000000000ULL;
    return u ^ mask;
}
static inline uint64_t sortable_to_f64(uint64_t u) {
    uint64_t mask = (u & 0x8000000000000000ULL) ? 0x8000000000000000ULL : 0xFFFFFFFFFFFFFFFFULL;
    return u ^ mask;
}

static void float_apply_mode(const uint8_t *data, size_t n, int elem, int mode, uint8_t *dst) {
    /* First compute residual array, then transpose bytes (MSB plane first) */
    uint8_t *tmp = (uint8_t *)malloc(n * (size_t)elem);
    if (elem == 4) {
        uint32_t p1 = 0, p2 = 0, p3 = 0;
        float fp1 = 0.0f, fp2 = 0.0f;
        for (size_t i = 0; i < n; i++) {
            uint32_t raw = rd_u32le(data + i * 4);
            uint32_t outv = raw;
            if (mode == 1) {
                outv = raw ^ p1;
                p1 = raw;
            } else if (mode == 2 || mode == 3 || mode == 4) {
                uint32_t s = (uint32_t)f32_to_sortable(raw);
                uint32_t pred = (mode == 2) ? p1 :
                                (mode == 3) ? (2u * p1 - p2) :
                                              (3u * p1 - 3u * p2 + p3);
                outv = (i < (size_t)(mode - 1)) ? s : (s - pred);
                p3 = p2; p2 = p1; p1 = s;
            } else if (mode == 5) {
                float f; memcpy(&f, &raw, 4);
                float pf = (i >= 2) ? (2.0f * fp1 - fp2) : ((i == 1) ? fp1 : 0.0f);
                uint32_t pu; memcpy(&pu, &pf, 4);
                outv = raw ^ pu;
                fp2 = fp1; fp1 = f;
            }
            wr_u32le(tmp + i * 4, outv);
        }
    } else {
        uint64_t p1 = 0, p2 = 0, p3 = 0;
        double fp1 = 0.0, fp2 = 0.0;
        for (size_t i = 0; i < n; i++) {
            uint64_t raw = rd_u64le(data + i * 8);
            uint64_t outv = raw;
            if (mode == 1) {
                outv = raw ^ p1;
                p1 = raw;
            } else if (mode == 2 || mode == 3 || mode == 4) {
                uint64_t s = f64_to_sortable(raw);
                uint64_t pred = (mode == 2) ? p1 :
                                (mode == 3) ? (2ULL * p1 - p2) :
                                              (3ULL * p1 - 3ULL * p2 + p3);
                outv = (i < (size_t)(mode - 1)) ? s : (s - pred);
                p3 = p2; p2 = p1; p1 = s;
            } else if (mode == 5) {
                double f; memcpy(&f, &raw, 8);
                double pf = (i >= 2) ? (2.0 * fp1 - fp2) : ((i == 1) ? fp1 : 0.0);
                uint64_t pu; memcpy(&pu, &pf, 8);
                outv = raw ^ pu;
                fp2 = fp1; fp1 = f;
            }
            for (int b = 0; b < 8; b++) tmp[i * 8 + b] = (uint8_t)(outv >> (b * 8));
        }
    }
    /* Byte-plane transpose (MSB plane first for best LZ/rANS locality) */
    for (int b = 0; b < elem; b++) {
        uint8_t *plane = dst + (size_t)(elem - 1 - b) * n;
        for (size_t i = 0; i < n; i++) plane[i] = tmp[i * (size_t)elem + b];
    }
    free(tmp);
}

static double estimate_shannon_bytes(const uint8_t *buf, size_t n) {
    uint32_t cnt[256] = {0};
    for (size_t i = 0; i < n; i++) cnt[buf[i]]++;
    double h = 0.0;
    double inv = 1.0 / (double)n;
    for (int i = 0; i < 256; i++) {
        if (cnt[i] > 0) {
            double p = (double)cnt[i] * inv;
            h -= (double)cnt[i] * log2(p);
        }
    }
    return h / 8.0;
}

bool tx_float_forward(const uint8_t *data, size_t len, int elem_size, kram_tx_out_t *out) {
    if ((elem_size != 4 && elem_size != 8) || len < (size_t)elem_size * 16) return false;
    size_t n = len / (size_t)elem_size;
    size_t rem = len % (size_t)elem_size;

    /* Evaluate all 6 modes on sample (up to 65536 elements) via plane entropy */
    size_t sample_n = n < 65536 ? n : 65536;
    uint8_t *sample_buf = (uint8_t *)malloc(sample_n * (size_t)elem_size);
    int best_mode = 0;
    double best_score = 1e30;
    for (int m = 0; m < 6; m++) {
        float_apply_mode(data, sample_n, elem_size, m, sample_buf);
        double score = 0.0;
        for (int b = 0; b < elem_size; b++) {
            score += estimate_shannon_bytes(sample_buf + (size_t)b * sample_n, sample_n);
        }
        if (score < best_score) { best_score = score; best_mode = m; }
    }
    free(sample_buf);

    kram_buf_t planes;
    buf_init_cap(&planes, len);
    float_apply_mode(data, n, elem_size, best_mode, planes.data);
    planes.len = n * (size_t)elem_size;
    if (rem > 0) buf_append(&planes, data + n * (size_t)elem_size, rem);

    tx_out_init(out, TX_FLOAT_SHUF);
    buf_push(&out->meta, (uint8_t)elem_size);
    buf_push(&out->meta, (uint8_t)best_mode);
    buf_write_uvarint(&out->meta, n);
    buf_write_uvarint(&out->meta, rem);

    tx_out_add_stream(out, SCLASS_FLOAT_PLANES, &planes);
    return true;
}

bool tx_float_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 1 || mlen < 4) return false;
    int elem = meta[0];
    int mode = meta[1];
    size_t mpos = 2;
    uint64_t n = 0, rem = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &n)) return false;
    if (!buf_read_uvarint(meta, mlen, &mpos, &rem)) return false;
    if ((elem != 4 && elem != 8) || streams[0].len != (size_t)n * (size_t)elem + (size_t)rem) return false;

    const uint8_t *src = streams[0].data;
    buf_reserve(out, streams[0].len);

    if (elem == 4) {
        uint32_t p1 = 0, p2 = 0, p3 = 0;
        float fp1 = 0.0f, fp2 = 0.0f;
        for (size_t i = 0; i < (size_t)n; i++) {
            uint32_t v = 0;
            for (int b = 0; b < 4; b++) {
                v |= ((uint32_t)src[(size_t)(3 - b) * (size_t)n + i]) << (b * 8);
            }
            uint32_t raw = v;
            if (mode == 1) {
                raw = v ^ p1;
                p1 = raw;
            } else if (mode == 2 || mode == 3 || mode == 4) {
                uint32_t pred = (mode == 2) ? p1 :
                                (mode == 3) ? (2u * p1 - p2) :
                                              (3u * p1 - 3u * p2 + p3);
                uint32_t s = (i < (size_t)(mode - 1)) ? v : (v + pred);
                raw = sortable_to_f32(s);
                p3 = p2; p2 = p1; p1 = s;
            } else if (mode == 5) {
                float pf = (i >= 2) ? (2.0f * fp1 - fp2) : ((i == 1) ? fp1 : 0.0f);
                uint32_t pu; memcpy(&pu, &pf, 4);
                raw = v ^ pu;
                float f; memcpy(&f, &raw, 4);
                fp2 = fp1; fp1 = f;
            }
            buf_append_u32le(out, raw);
        }
    } else {
        uint64_t p1 = 0, p2 = 0, p3 = 0;
        double fp1 = 0.0, fp2 = 0.0;
        for (size_t i = 0; i < (size_t)n; i++) {
            uint64_t v = 0;
            for (int b = 0; b < 8; b++) {
                v |= ((uint64_t)src[(size_t)(7 - b) * (size_t)n + i]) << (b * 8);
            }
            uint64_t raw = v;
            if (mode == 1) {
                raw = v ^ p1;
                p1 = raw;
            } else if (mode == 2 || mode == 3 || mode == 4) {
                uint64_t pred = (mode == 2) ? p1 :
                                (mode == 3) ? (2ULL * p1 - p2) :
                                              (3ULL * p1 - 3ULL * p2 + p3);
                uint64_t s = (i < (size_t)(mode - 1)) ? v : (v + pred);
                raw = sortable_to_f64(s);
                p3 = p2; p2 = p1; p1 = s;
            } else if (mode == 5) {
                double pf = (i >= 2) ? (2.0 * fp1 - fp2) : ((i == 1) ? fp1 : 0.0);
                uint64_t pu; memcpy(&pu, &pf, 8);
                raw = v ^ pu;
                double f; memcpy(&f, &raw, 8);
                fp2 = fp1; fp1 = f;
            }
            buf_append_u64le(out, raw);
        }
    }
    if (rem > 0) buf_append(out, src + (size_t)n * (size_t)elem, (size_t)rem);
    return true;
}
