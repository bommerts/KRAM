#include "kram.h"
#include <intrin.h>

/* ============================================================================
 * KRAM Pure C 100% Bit-Exact Baseline JPEG (SOF0) DCT-Domain rANS Re-coder
 *
 * Parses JPEG markers, decodes exact Huffman-coded 8x8 quantized DCT blocks,
 * re-codes them in DCT domain using:
 *   - 2D predicted DC residuals via bit-level rANS (`rans_encode_i64_col`)
 *   - Per-component block `last_nz` (EOB position) via Order-1 rANS
 *   - Context-adaptive multi-band AC magnitude buckets (`(band, prev_nz_ctx)`)
 *     via Order-1 rANS + tightly packed sign & extra bits
 * Self-verifies 100% byte-for-byte Huffman scan reproduction during encode!
 * ============================================================================ */

typedef struct {
    bool valid;
    uint8_t bits[17];      /* count of codes of length 1..16 */
    uint8_t vals[256];
    int total_syms;
    /* Encode LUT */
    uint16_t enc_code[256];
    uint8_t  enc_len[256];
    /* Decode tables */
    int32_t maxcode[18];
    int32_t valoffset[18];
    int16_t fast_sym[256]; /* 8-bit fast peek LUT: >=0 sym, <0 slow path */
    uint8_t fast_len[256];
} jpg_huff_t;

static bool jpg_huff_build(jpg_huff_t *h) {
    memset(h->enc_len, 0, sizeof(h->enc_len));
    for (int i = 0; i < 256; i++) h->fast_sym[i] = -1;

    uint32_t code = 0;
    int idx = 0;
    for (int len = 1; len <= 16; len++) {
        if (h->bits[len] == 0) {
            h->maxcode[len] = -1;
        } else {
            h->valoffset[len] = idx - (int32_t)code;
            for (int k = 0; k < h->bits[len]; k++) {
                uint8_t sym = h->vals[idx++];
                h->enc_code[sym] = (uint16_t)code;
                h->enc_len[sym] = (uint8_t)len;
                if (len <= 8) {
                    int shift = 8 - len;
                    uint32_t base = code << shift;
                    uint32_t rep = 1u << shift;
                    for (uint32_t r = 0; r < rep; r++) {
                        h->fast_sym[base + r] = sym;
                        h->fast_len[base + r] = (uint8_t)len;
                    }
                }
                code++;
            }
            h->maxcode[len] = (int32_t)(code - 1);
        }
        code <<= 1;
    }
    h->total_syms = idx;
    h->valid = (idx > 0 && idx <= 256);
    return h->valid;
}

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    uint32_t bitbuf;
    int bitcnt;
    bool hit_marker;
    uint8_t marker_byte;
} jpg_br_t;

static void jpg_br_init(jpg_br_t *r, const uint8_t *d, size_t l, size_t start) {
    r->data = d; r->len = l; r->pos = start;
    r->bitbuf = 0; r->bitcnt = 0;
    r->hit_marker = false; r->marker_byte = 0;
}

static inline void jpg_br_fill(jpg_br_t *r) {
    while (r->bitcnt <= 24) {
        if (r->pos >= r->len) {
            r->bitbuf = (r->bitbuf << 8) | 0xFFu;
            r->bitcnt += 8;
            break;
        }
        uint8_t b = r->data[r->pos++];
        if (b == 0xFF) {
            if (r->pos < r->len && r->data[r->pos] == 0x00) {
                r->pos++; /* stuffed FF 00 -> literal 0xFF */
            } else {
                /* Hit actual JPEG marker (e.g. RSTn or EOI) — rewind before FF! */
                r->pos--;
                r->hit_marker = true;
                r->marker_byte = (r->pos + 1 < r->len) ? r->data[r->pos + 1] : 0;
                break;
            }
        }
        r->bitbuf = (r->bitbuf << 8) | b;
        r->bitcnt += 8;
    }
}

static inline int jpg_br_huff(jpg_br_t *r, const jpg_huff_t *h) {
    if (r->bitcnt < 16 && !r->hit_marker) jpg_br_fill(r);
    if (r->bitcnt >= 8) {
        uint8_t peek = (uint8_t)((r->bitbuf >> (r->bitcnt - 8)) & 0xFF);
        int16_t s = h->fast_sym[peek];
        if (s >= 0) {
            r->bitcnt -= h->fast_len[peek];
            return s;
        }
    }
    int32_t code = 0;
    for (int len = 1; len <= 16; len++) {
        if (r->bitcnt == 0) {
            if (r->hit_marker) return -1;
            jpg_br_fill(r);
            if (r->bitcnt == 0) return -1;
        }
        r->bitcnt--;
        code = (code << 1) | (int32_t)((r->bitbuf >> r->bitcnt) & 1u);
        if (code <= h->maxcode[len]) {
            int idx = code + h->valoffset[len];
            if (idx < 0 || idx >= h->total_syms) return -1;
            return h->vals[idx];
        }
    }
    return -1;
}

static inline int jpg_br_bits(jpg_br_t *r, int n) {
    if (n == 0) return 0;
    if (r->bitcnt < n && !r->hit_marker) jpg_br_fill(r);
    if (r->bitcnt < n) return -1;
    r->bitcnt -= n;
    return (int)((r->bitbuf >> r->bitcnt) & ((1u << n) - 1u));
}

static inline int jpg_extend(int v, int s) {
    int vt = 1 << (s - 1);
    if (v < vt) return v - ((1 << s) - 1);
    return v;
}

typedef struct {
    kram_buf_t *buf;
    uint32_t bitbuf;
    int bitcnt;
} jpg_bw_t;

static inline void jpg_bw_init(jpg_bw_t *w, kram_buf_t *b) { w->buf = b; w->bitbuf = 0; w->bitcnt = 0; }

static inline void jpg_bw_put(jpg_bw_t *w, uint32_t bits, int n) {
    if (n <= 0) return;
    w->bitbuf = (w->bitbuf << n) | (bits & ((1u << n) - 1u));
    w->bitcnt += n;
    while (w->bitcnt >= 8) {
        w->bitcnt -= 8;
        uint8_t byte = (uint8_t)((w->bitbuf >> w->bitcnt) & 0xFF);
        buf_push(w->buf, byte);
        if (byte == 0xFF) buf_push(w->buf, 0x00);
    }
}

static inline void jpg_bw_align(jpg_bw_t *w, uint8_t pad_bits) {
    if (w->bitcnt > 0) {
        int need = 8 - w->bitcnt;
        jpg_bw_put(w, pad_bits, need);
    }
}

static inline int jpg_val_bits(int v, uint32_t *out_bits) {
    if (v == 0) { *out_bits = 0; return 0; }
    int av = v < 0 ? -v : v;
    unsigned long msb = 0;
    _BitScanReverse(&msb, (unsigned long)av);
    int s = (int)msb + 1;
    *out_bits = (v > 0) ? (uint32_t)v : (uint32_t)(v + ((1 << s) - 1));
    return s;
}

typedef struct {
    uint8_t id;
    uint8_t hs, vs;
    uint8_t td, ta;
} jpg_comp_t;

typedef struct {
    uint16_t width, height;
    uint8_t ncomp;
    jpg_comp_t comp[4];
    uint16_t dri;
    jpg_huff_t dc_huff[4];
    jpg_huff_t ac_huff[4];
    size_t scan_start;
    size_t scan_end;
} jpg_hdr_t;

static bool jpg_parse_headers(const uint8_t *data, size_t len, jpg_hdr_t *hdr) {
    memset(hdr, 0, sizeof(*hdr));
    if (len < 64 || data[0] != 0xFF || data[1] != 0xD8) return false;
    size_t pos = 2;
    bool have_sof0 = false;

    while (pos + 2 <= len) {
        if (data[pos] != 0xFF) return false;
        while (pos < len && data[pos] == 0xFF) pos++;
        if (pos >= len) return false;
        uint8_t m = data[pos++];
        if (m == 0xD9 || m == 0x00) return false;
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;

        if (pos + 2 > len) return false;
        uint16_t seg_len = (uint16_t)((data[pos] << 8) | data[pos + 1]);
        if (seg_len < 2 || pos + seg_len > len) return false;
        const uint8_t *seg = data + pos + 2;
        size_t slen = seg_len - 2;
        pos += seg_len;

        if (m == 0xC0) { /* SOF0: Baseline DCT */
            if (slen < 6) return false;
            if (seg[0] != 8) return false; /* 8-bit only */
            hdr->height = (uint16_t)((seg[1] << 8) | seg[2]);
            hdr->width  = (uint16_t)((seg[3] << 8) | seg[4]);
            hdr->ncomp  = seg[5];
            if (hdr->ncomp != 1 && hdr->ncomp != 3) return false;
            if (slen < (size_t)6 + hdr->ncomp * 3) return false;
            for (int c = 0; c < hdr->ncomp; c++) {
                hdr->comp[c].id = seg[6 + c * 3];
                hdr->comp[c].hs = seg[6 + c * 3 + 1] >> 4;
                hdr->comp[c].vs = seg[6 + c * 3 + 1] & 0x0F;
                if (hdr->comp[c].hs == 0 || hdr->comp[c].vs == 0 ||
                    hdr->comp[c].hs > 2 || hdr->comp[c].vs > 2) return false;
            }
            have_sof0 = true;
        } else if (m == 0xC1 || m == 0xC2 || m == 0xC3) {
            return false; /* progressive / lossless / extended not baseline */
        } else if (m == 0xDD) { /* DRI */
            if (slen >= 2) hdr->dri = (uint16_t)((seg[0] << 8) | seg[1]);
        } else if (m == 0xC4) { /* DHT */
            size_t p = 0;
            while (p < slen) {
                if (p + 17 > slen) return false;
                uint8_t tc_th = seg[p++];
                int tc = tc_th >> 4;
                int th = tc_th & 0x0F;
                if (tc > 1 || th > 3) return false;
                jpg_huff_t *ht = (tc == 0) ? &hdr->dc_huff[th] : &hdr->ac_huff[th];
                memset(ht, 0, sizeof(*ht));
                int tot = 0;
                for (int i = 1; i <= 16; i++) {
                    ht->bits[i] = seg[p++];
                    tot += ht->bits[i];
                }
                if (tot > 256 || p + (size_t)tot > slen) return false;
                memcpy(ht->vals, seg + p, (size_t)tot);
                p += (size_t)tot;
                if (!jpg_huff_build(ht)) return false;
            }
        } else if (m == 0xDA) { /* SOS */
            if (!have_sof0 || slen < 1) return false;
            uint8_t ns = seg[0];
            if (ns != hdr->ncomp || slen != (size_t)(4 + ns * 2)) return false;
            for (int c = 0; c < ns; c++) {
                uint8_t cid = seg[1 + c * 2];
                uint8_t tda = seg[1 + c * 2 + 1];
                if (cid != hdr->comp[c].id) return false; /* standard component order */
                hdr->comp[c].td = tda >> 4;
                hdr->comp[c].ta = tda & 0x0F;
                if (hdr->comp[c].td > 3 || hdr->comp[c].ta > 3) return false;
                if (!hdr->dc_huff[hdr->comp[c].td].valid || !hdr->ac_huff[hdr->comp[c].ta].valid)
                    return false;
            }
            /* Baseline scan parameters: Ss=0, Se=63, Ah/Al=0 */
            if (seg[1 + ns * 2] != 0 || seg[2 + ns * 2] != 63 || seg[3 + ns * 2] != 0) return false;
            hdr->scan_start = pos;
            return true;
        }
    }
    return false;
}

static bool jpg_encode_scan(const jpg_hdr_t *hdr, const int16_t *blocks, size_t nblocks_per_mcu,
                            size_t mcu_total, const uint8_t *pad_bytes, size_t n_pads,
                            kram_buf_t *out_scan) {
    jpg_bw_t bw;
    jpg_bw_init(&bw, out_scan);

    int prev_dc[4] = {0, 0, 0, 0};
    size_t blk_idx = 0;
    size_t pad_idx = 0;
    int rst_num = 0;

    for (size_t mcu = 0; mcu < mcu_total; mcu++) {
        if (hdr->dri > 0 && mcu > 0 && (mcu % hdr->dri) == 0) {
            uint8_t pad = (pad_idx < n_pads) ? pad_bytes[pad_idx++] : 0xFF;
            jpg_bw_align(&bw, pad);
            buf_push(out_scan, 0xFF);
            buf_push(out_scan, (uint8_t)(0xD0 + (rst_num & 7)));
            rst_num++;
            prev_dc[0] = prev_dc[1] = prev_dc[2] = prev_dc[3] = 0;
        }
        for (int c = 0; c < hdr->ncomp; c++) {
            const jpg_huff_t *dch = &hdr->dc_huff[hdr->comp[c].td];
            const jpg_huff_t *ach = &hdr->ac_huff[hdr->comp[c].ta];
            int nsub = hdr->comp[c].hs * hdr->comp[c].vs;
            for (int sb = 0; sb < nsub; sb++) {
                const int16_t *b = blocks + (blk_idx++) * 64;
                /* DC */
                int diff = (int)b[0] - prev_dc[c];
                prev_dc[c] = b[0];
                uint32_t dbits = 0;
                int ds = jpg_val_bits(diff, &dbits);
                if (ds > 11 || dch->enc_len[ds] == 0) return false;
                jpg_bw_put(&bw, dch->enc_code[ds], dch->enc_len[ds]);
                if (ds > 0) jpg_bw_put(&bw, dbits, ds);

                /* AC */
                int zrun = 0;
                for (int k = 1; k < 64; k++) {
                    int v = b[k];
                    if (v == 0) {
                        zrun++;
                    } else {
                        while (zrun >= 16) {
                            if (ach->enc_len[0xF0] == 0) return false;
                            jpg_bw_put(&bw, ach->enc_code[0xF0], ach->enc_len[0xF0]);
                            zrun -= 16;
                        }
                        uint32_t abits = 0;
                        int as = jpg_val_bits(v, &abits);
                        uint8_t rs = (uint8_t)((zrun << 4) | as);
                        if (as > 10 || ach->enc_len[rs] == 0) return false;
                        jpg_bw_put(&bw, ach->enc_code[rs], ach->enc_len[rs]);
                        jpg_bw_put(&bw, abits, as);
                        zrun = 0;
                    }
                }
                if (zrun > 0) {
                    if (ach->enc_len[0x00] == 0) return false;
                    jpg_bw_put(&bw, ach->enc_code[0x00], ach->enc_len[0x00]);
                }
            }
        }
    }
    (void)nblocks_per_mcu;
    uint8_t final_pad = (pad_idx < n_pads) ? pad_bytes[pad_idx++] : 0xFF;
    jpg_bw_align(&bw, final_pad);
    return true;
}

/* Map |ac| -> small token (0..15 exact, 16..26 exp bucket) + raw extra bits */
static inline uint8_t ac_mag_tok(int av, uint32_t *extra, int *nb) {
    if (av < 16) { *extra = 0; *nb = 0; return (uint8_t)av; }
    unsigned long msb = 0;
    _BitScanReverse(&msb, (unsigned long)av);
    *nb = (int)msb;
    *extra = (uint32_t)av & ((1u << msb) - 1u);
    return (uint8_t)(16 + (msb - 4));
}

static inline int ac_tok_to_mag(uint8_t tok, uint32_t extra, int *out_nb) {
    if (tok < 16) { *out_nb = 0; return (int)tok; }
    int msb = 4 + (int)(tok - 16);
    *out_nb = msb;
    return (1 << msb) | (int)extra;
}

/* Frequency band grouping (0..11) for tight AC context modeling */
static inline int ac_freq_band(int k) {
    if (k <= 1) return 0;
    if (k <= 2) return 1;
    if (k <= 3) return 2;
    if (k <= 5) return 3;
    if (k <= 8) return 4;
    if (k <= 12) return 5;
    if (k <= 17) return 6;
    if (k <= 24) return 7;
    if (k <= 33) return 8;
    if (k <= 44) return 9;
    if (k <= 54) return 10;
    return 11;
}

/* Bit writer/reader for sign + AC extra bits */
typedef struct { kram_buf_t *b; uint64_t acc; int bits; } jraw_w_t;
static inline void jrw_put(jraw_w_t *w, uint32_t v, int n) {
    if (n <= 0) return;
    w->acc |= ((uint64_t)v & ((1ULL << n) - 1ULL)) << w->bits;
    w->bits += n;
    while (w->bits >= 8) {
        buf_push(w->b, (uint8_t)(w->acc & 0xFF));
        w->acc >>= 8;
        w->bits -= 8;
    }
}
static inline void jrw_flush(jraw_w_t *w) {
    if (w->bits > 0) { buf_push(w->b, (uint8_t)(w->acc & 0xFF)); w->acc = 0; w->bits = 0; }
}

typedef struct { const uint8_t *d; size_t l, p; uint64_t acc; int bits; } jraw_r_t;
static inline uint32_t jrr_get(jraw_r_t *r, int n) {
    if (n <= 0) return 0;
    while (r->bits < n && r->p < r->l) {
        r->acc |= ((uint64_t)r->d[r->p++]) << r->bits;
        r->bits += 8;
    }
    uint32_t v = (uint32_t)(r->acc & ((1ULL << n) - 1ULL));
    r->acc >>= n;
    r->bits -= n;
    return v;
}

bool tx_jpeg_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    jpg_hdr_t hdr;
    if (!jpg_parse_headers(data, len, &hdr)) return false;

    int max_h = 1, max_v = 1;
    size_t blks_per_mcu = 0;
    for (int c = 0; c < hdr.ncomp; c++) {
        if (hdr.comp[c].hs > max_h) max_h = hdr.comp[c].hs;
        if (hdr.comp[c].vs > max_v) max_v = hdr.comp[c].vs;
        blks_per_mcu += (size_t)hdr.comp[c].hs * hdr.comp[c].vs;
    }
    size_t mcu_cols = ((size_t)hdr.width + (size_t)max_h * 8 - 1) / ((size_t)max_h * 8);
    size_t mcu_rows = ((size_t)hdr.height + (size_t)max_v * 8 - 1) / ((size_t)max_v * 8);
    size_t mcu_total = mcu_cols * mcu_rows;
    size_t total_blocks = mcu_total * blks_per_mcu;
    if (total_blocks == 0 || total_blocks > 4000000) return false;

    int16_t *blocks = (int16_t *)calloc(total_blocks * 64, sizeof(int16_t));
    if (!blocks) return false;

    kram_buf_t pads;
    buf_init(&pads);

    jpg_br_t br;
    jpg_br_init(&br, data, len, hdr.scan_start);

    int prev_dc[4] = {0, 0, 0, 0};
    size_t blk_idx = 0;
    bool decode_ok = true;

    for (size_t mcu = 0; mcu < mcu_total && decode_ok; mcu++) {
        if (hdr.dri > 0 && mcu > 0 && (mcu % hdr.dri) == 0) {
            /* Record remaining pad bits before RST marker */
            uint8_t rem_bits = (uint8_t)(br.bitcnt > 0 ? (br.bitbuf & ((1u << br.bitcnt) - 1u)) : 0xFF);
            buf_push(&pads, rem_bits);
            /* Advance to next RST marker (0xFF 0xD0..0xD7) */
            while (!br.hit_marker && br.pos < len) {
                if (data[br.pos] == 0xFF && br.pos + 1 < len && data[br.pos + 1] != 0x00) {
                    br.hit_marker = true;
                    break;
                }
                br.pos++;
            }
            if (br.pos + 2 > len || data[br.pos] != 0xFF || (data[br.pos + 1] & 0xF8) != 0xD0) {
                decode_ok = false; break;
            }
            br.pos += 2;
            br.bitbuf = 0; br.bitcnt = 0; br.hit_marker = false;
            prev_dc[0] = prev_dc[1] = prev_dc[2] = prev_dc[3] = 0;
        }

        for (int c = 0; c < hdr.ncomp && decode_ok; c++) {
            const jpg_huff_t *dch = &hdr.dc_huff[hdr.comp[c].td];
            const jpg_huff_t *ach = &hdr.ac_huff[hdr.comp[c].ta];
            int nsub = hdr.comp[c].hs * hdr.comp[c].vs;
            for (int sb = 0; sb < nsub; sb++) {
                int16_t *b = blocks + (blk_idx++) * 64;
                int ds = jpg_br_huff(&br, dch);
                if (ds < 0 || ds > 11) { decode_ok = false; break; }
                int diff = 0;
                if (ds > 0) {
                    int db = jpg_br_bits(&br, ds);
                    if (db < 0) { decode_ok = false; break; }
                    diff = jpg_extend(db, ds);
                }
                prev_dc[c] += diff;
                b[0] = (int16_t)prev_dc[c];

                for (int k = 1; k < 64; ) {
                    int rs = jpg_br_huff(&br, ach);
                    if (rs < 0) { decode_ok = false; break; }
                    int r = rs >> 4;
                    int s = rs & 0x0F;
                    if (s == 0) {
                        if (r == 0) break;       /* EOB */
                        if (r == 15) { k += 16; continue; } /* ZRL */
                        decode_ok = false; break;
                    }
                    k += r;
                    if (k >= 64) { decode_ok = false; break; }
                    int ab = jpg_br_bits(&br, s);
                    if (ab < 0) { decode_ok = false; break; }
                    b[k++] = (int16_t)jpg_extend(ab, s);
                }
            }
        }
    }

    if (!decode_ok) { free(blocks); buf_free(&pads); return false; }

    /* Compute exact scan_end and trailing pad bits */
    int extra_bytes = br.bitcnt / 8;
    size_t scan_end = br.pos - (size_t)extra_bytes;
    int rem_bit_cnt = br.bitcnt % 8;
    uint8_t final_pad = (rem_bit_cnt > 0) ? (uint8_t)((br.bitbuf >> (extra_bytes * 8)) & ((1u << rem_bit_cnt) - 1u)) : 0xFF;
    buf_push(&pads, final_pad);

    /* Ensure scan_end points cleanly at EOI/next marker (skip any 0xFF stuffing bytes accounted by extra_bytes) */
    while (scan_end < len && !(data[scan_end] == 0xFF && scan_end + 1 < len && data[scan_end + 1] != 0x00)) {
        scan_end++;
    }
    if (scan_end <= hdr.scan_start || scan_end > len) { free(blocks); buf_free(&pads); return false; }

    /* SELF-VERIFICATION: verify exact byte-for-byte Huffman reproduction! */
    kram_buf_t verify_scan;
    buf_init_cap(&verify_scan, scan_end - hdr.scan_start + 32);
    bool exact = jpg_encode_scan(&hdr, blocks, blks_per_mcu, mcu_total, pads.data, pads.len, &verify_scan) &&
                 verify_scan.len == (scan_end - hdr.scan_start) &&
                 memcmp(verify_scan.data, data + hdr.scan_start, verify_scan.len) == 0;
    buf_free(&verify_scan);
    if (!exact) { free(blocks); buf_free(&pads); return false; }

    /* ========================================================================
     * Encode DCT blocks with 2D DC prediction + EOB Order-1 rANS +
     * 12-band frequency-segregated Order-1 rANS AC magnitude coder!
     * ======================================================================== */
    kram_buf_t payload;
    buf_init_cap(&payload, (scan_end - hdr.scan_start));

    /* Per-component block grids for 2D DC prediction & clean luma/chroma separation */
    kram_buf_t ac_bands[2][12]; /* [0=luma, 1=chroma][band 0..11] */
    for (int g = 0; g < 2; g++) for (int b = 0; b < 12; b++) buf_init(&ac_bands[g][b]);

    kram_buf_t eob_all[2];
    buf_init(&eob_all[0]); buf_init(&eob_all[1]);

    kram_buf_t raw_bits;
    buf_init_cap(&raw_bits, (scan_end - hdr.scan_start) / 2);
    jraw_w_t rw = { &raw_bits, 0, 0 };

    /* Separate DC residuals per component using 2D left/top prediction */
    int64_t *dc_res = (int64_t *)malloc(total_blocks * sizeof(int64_t));
    size_t dc_out_pos = 0;

    for (int c = 0; c < hdr.ncomp; c++) {
        size_t bw_c = mcu_cols * hdr.comp[c].hs;
        size_t bh_c = mcu_rows * hdr.comp[c].vs;
        size_t n_c = bw_c * bh_c;
        int16_t *dc_grid = (int16_t *)malloc(n_c * sizeof(int16_t));
        int grp = (c == 0) ? 0 : 1;

        /* Compute component's block offset inside each MCU */
        size_t comp_off = 0;
        for (int pc = 0; pc < c; pc++) comp_off += (size_t)hdr.comp[pc].hs * hdr.comp[pc].vs;

        for (size_t mr = 0; mr < mcu_rows; mr++) {
            for (size_t mc = 0; mc < mcu_cols; mc++) {
                size_t mcu_base = (mr * mcu_cols + mc) * blks_per_mcu + comp_off;
                for (int sv = 0; sv < hdr.comp[c].vs; sv++) {
                    for (int sh = 0; sh < hdr.comp[c].hs; sh++) {
                        size_t by = mr * hdr.comp[c].vs + sv;
                        size_t bx = mc * hdr.comp[c].hs + sh;
                        const int16_t *b = blocks + (mcu_base + (size_t)sv * hdr.comp[c].hs + sh) * 64;
                        dc_grid[by * bw_c + bx] = b[0];

                        /* Find last non-zero AC index */
                        int lnz = 0;
                        for (int k = 63; k >= 1; k--) {
                            if (b[k] != 0) { lnz = k; break; }
                        }
                        buf_push(&eob_all[grp], (uint8_t)lnz);

                        for (int k = 1; k <= lnz; k++) {
                            int v = b[k];
                            int av = v < 0 ? -v : v;
                            uint32_t ex = 0; int nb = 0;
                            uint8_t tok = ac_mag_tok(av, &ex, &nb);
                            buf_push(&ac_bands[grp][ac_freq_band(k)], tok);
                            if (v != 0) {
                                jrw_put(&rw, (v < 0) ? 1u : 0u, 1);
                                if (nb > 0) jrw_put(&rw, ex, nb);
                            }
                        }
                    }
                }
            }
        }

        /* 2D DC prediction */
        for (size_t by = 0; by < bh_c; by++) {
            for (size_t bx = 0; bx < bw_c; bx++) {
                int16_t v = dc_grid[by * bw_c + bx];
                int pred = 0;
                if (by == 0 && bx > 0) pred = dc_grid[bx - 1];
                else if (bx == 0 && by > 0) pred = dc_grid[(by - 1) * bw_c];
                else if (bx > 0 && by > 0) {
                    int L = dc_grid[by * bw_c + bx - 1];
                    int T = dc_grid[(by - 1) * bw_c + bx];
                    int TL = dc_grid[(by - 1) * bw_c + bx - 1];
                    /* Planar / gradient prediction clipped to [min(L,T), max(L,T)] */
                    int mn = L < T ? L : T, mx = L > T ? L : T;
                    int p = L + T - TL;
                    pred = (p < mn) ? mn : ((p > mx) ? mx : p);
                }
                dc_res[dc_out_pos++] = (int64_t)v - (int64_t)pred;
            }
        }
        free(dc_grid);
    }
    jrw_flush(&rw);
    free(blocks);

    /* Pack coded DCT payload: DC (bit-level rANS) + EOBs (Order-1 rANS) + 24 AC bands (Order-1 rANS) + raw sign/extra bits */
    kram_buf_t tmp;
    buf_init(&tmp);

    /* 1. DC */
    rans_encode_i64_col(dc_res, dc_out_pos, &tmp);
    free(dc_res);
    buf_write_uvarint(&payload, tmp.len);
    buf_append(&payload, tmp.data, tmp.len);

    /* 2. EOBs (luma + chroma) */
    for (int g = 0; g < 2; g++) {
        tmp.len = 0;
        if (eob_all[g].len > 0) rans_compress_o1(eob_all[g].data, eob_all[g].len, &tmp);
        buf_write_uvarint(&payload, tmp.len);
        if (tmp.len > 0) buf_append(&payload, tmp.data, tmp.len);
        buf_free(&eob_all[g]);
    }

    /* 3. AC bands (2 groups x 12 frequency bands) */
    for (int g = 0; g < 2; g++) {
        for (int b = 0; b < 12; b++) {
            tmp.len = 0;
            if (ac_bands[g][b].len > 0) {
                /* Pick smaller of Order-1 vs Order-0 rANS for each frequency band! */
                kram_buf_t o0, o1;
                buf_init(&o0); buf_init(&o1);
                rans_compress_o0(ac_bands[g][b].data, ac_bands[g][b].len, &o0);
                rans_compress_o1(ac_bands[g][b].data, ac_bands[g][b].len, &o1);
                if (o1.len < o0.len) {
                    buf_push(&tmp, 1);
                    buf_append(&tmp, o1.data, o1.len);
                } else {
                    buf_push(&tmp, 0);
                    buf_append(&tmp, o0.data, o0.len);
                }
                buf_free(&o0); buf_free(&o1);
            }
            buf_write_uvarint(&payload, tmp.len);
            if (tmp.len > 0) buf_append(&payload, tmp.data, tmp.len);
            buf_free(&ac_bands[g][b]);
        }
    }
    buf_free(&tmp);

    /* 4. Raw sign + extra bits */
    buf_write_uvarint(&payload, raw_bits.len);
    buf_append(&payload, raw_bits.data, raw_bits.len);
    buf_free(&raw_bits);

    /* Only accept if DCT re-coding actually shrinks the scan! */
    if (payload.len + 32 >= (scan_end - hdr.scan_start)) {
        buf_free(&payload);
        buf_free(&pads);
        return false;
    }

    kram_buf_t skel;
    buf_init_cap(&skel, hdr.scan_start + (len - scan_end) + pads.len + 16);
    buf_append(&skel, data, hdr.scan_start);
    buf_append(&skel, data + scan_end, len - scan_end);

    tx_out_init(out, TX_JPEG_DCT);
    buf_write_uvarint(&out->meta, hdr.scan_start);
    buf_write_uvarint(&out->meta, len - scan_end);
    buf_write_uvarint(&out->meta, pads.len);
    buf_append(&out->meta, pads.data, pads.len);
    buf_free(&pads);

    tx_out_add_stream(out, SCLASS_SKELETON, &skel);
    tx_out_add_stream(out, SCLASS_JPEG_CODED, &payload);
    return true;
}

bool tx_jpeg_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 2) return false;
    size_t mpos = 0;
    uint64_t hdr_len = 0, tail_len = 0, pad_len = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &hdr_len)) return false;
    if (!buf_read_uvarint(meta, mlen, &mpos, &tail_len)) return false;
    if (!buf_read_uvarint(meta, mlen, &mpos, &pad_len)) return false;
    if (mpos + pad_len > mlen || streams[0].len != hdr_len + tail_len) return false;

    const uint8_t *pads = meta + mpos;
    const uint8_t *skel = streams[0].data;

    jpg_hdr_t hdr;
    if (!jpg_parse_headers(skel, (size_t)hdr_len, &hdr) || hdr.scan_start != hdr_len) return false;

    int max_h = 1, max_v = 1;
    size_t blks_per_mcu = 0;
    for (int c = 0; c < hdr.ncomp; c++) {
        if (hdr.comp[c].hs > max_h) max_h = hdr.comp[c].hs;
        if (hdr.comp[c].vs > max_v) max_v = hdr.comp[c].vs;
        blks_per_mcu += (size_t)hdr.comp[c].hs * hdr.comp[c].vs;
    }
    size_t mcu_cols = ((size_t)hdr.width + (size_t)max_h * 8 - 1) / ((size_t)max_h * 8);
    size_t mcu_rows = ((size_t)hdr.height + (size_t)max_v * 8 - 1) / ((size_t)max_v * 8);
    size_t mcu_total = mcu_cols * mcu_rows;
    size_t total_blocks = mcu_total * blks_per_mcu;

    const uint8_t *pay = streams[1].data;
    size_t plen = streams[1].len;
    size_t ppos = 0;

    /* 1. Decode DC */
    uint64_t dc_clen = 0;
    if (!buf_read_uvarint(pay, plen, &ppos, &dc_clen) || ppos + dc_clen > plen) return false;
    int64_t *dc_res = (int64_t *)malloc(total_blocks * sizeof(int64_t));
    if (!dc_res || !rans_decode_i64_col(pay + ppos, (size_t)dc_clen, total_blocks, dc_res)) {
        free(dc_res); return false;
    }
    ppos += (size_t)dc_clen;

    /* 2. Decode EOBs */
    kram_buf_t eob_all[2];
    for (int g = 0; g < 2; g++) {
        buf_init(&eob_all[g]);
        uint64_t cl = 0;
        if (!buf_read_uvarint(pay, plen, &ppos, &cl) || ppos + cl > plen) {
            free(dc_res); if (g == 1) buf_free(&eob_all[0]); return false;
        }
        if (cl > 0 && !rans_decompress_o1(pay + ppos, (size_t)cl, &eob_all[g])) {
            free(dc_res); buf_free(&eob_all[0]); buf_free(&eob_all[1]); return false;
        }
        ppos += (size_t)cl;
    }

    /* 3. Decode AC bands */
    kram_buf_t ac_bands[2][12];
    size_t ac_pos[2][12];
    memset(ac_pos, 0, sizeof(ac_pos));
    for (int g = 0; g < 2; g++) for (int b = 0; b < 12; b++) buf_init(&ac_bands[g][b]);

    bool ok = true;
    for (int g = 0; g < 2 && ok; g++) {
        for (int b = 0; b < 12 && ok; b++) {
            uint64_t cl = 0;
            if (!buf_read_uvarint(pay, plen, &ppos, &cl) || ppos + cl > plen) { ok = false; break; }
            if (cl > 0) {
                uint8_t mode = pay[ppos];
                if (mode == 0) ok = rans_decompress_o0(pay + ppos + 1, (size_t)cl - 1, &ac_bands[g][b]);
                else if (mode == 1) ok = rans_decompress_o1(pay + ppos + 1, (size_t)cl - 1, &ac_bands[g][b]);
                else ok = false;
            }
            ppos += (size_t)cl;
        }
    }

    uint64_t rbits_len = 0;
    if (ok && (!buf_read_uvarint(pay, plen, &ppos, &rbits_len) || ppos + rbits_len > plen)) ok = false;
    if (!ok) {
        free(dc_res);
        for (int g = 0; g < 2; g++) {
            buf_free(&eob_all[g]);
            for (int b = 0; b < 12; b++) buf_free(&ac_bands[g][b]);
        }
        return false;
    }

    jraw_r_t rr = { pay + ppos, (size_t)rbits_len, 0, 0, 0 };
    int16_t *blocks = (int16_t *)calloc(total_blocks * 64, sizeof(int16_t));
    size_t dc_in_pos = 0;
    size_t eob_pos[2] = {0, 0};

    for (int c = 0; c < hdr.ncomp && ok; c++) {
        size_t bw_c = mcu_cols * hdr.comp[c].hs;
        size_t bh_c = mcu_rows * hdr.comp[c].vs;
        size_t n_c = bw_c * bh_c;
        int16_t *dc_grid = (int16_t *)malloc(n_c * sizeof(int16_t));
        int grp = (c == 0) ? 0 : 1;

        /* Reconstruct DC via inverse 2D prediction */
        for (size_t by = 0; by < bh_c; by++) {
            for (size_t bx = 0; bx < bw_c; bx++) {
                int pred = 0;
                if (by == 0 && bx > 0) pred = dc_grid[bx - 1];
                else if (bx == 0 && by > 0) pred = dc_grid[(by - 1) * bw_c];
                else if (bx > 0 && by > 0) {
                    int L = dc_grid[by * bw_c + bx - 1];
                    int T = dc_grid[(by - 1) * bw_c + bx];
                    int TL = dc_grid[(by - 1) * bw_c + bx - 1];
                    int mn = L < T ? L : T, mx = L > T ? L : T;
                    int p = L + T - TL;
                    pred = (p < mn) ? mn : ((p > mx) ? mx : p);
                }
                dc_grid[by * bw_c + bx] = (int16_t)(pred + (int)dc_res[dc_in_pos++]);
            }
        }

        size_t comp_off = 0;
        for (int pc = 0; pc < c; pc++) comp_off += (size_t)hdr.comp[pc].hs * hdr.comp[pc].vs;

        for (size_t mr = 0; mr < mcu_rows && ok; mr++) {
            for (size_t mc = 0; mc < mcu_cols && ok; mc++) {
                size_t mcu_base = (mr * mcu_cols + mc) * blks_per_mcu + comp_off;
                for (int sv = 0; sv < hdr.comp[c].vs && ok; sv++) {
                    for (int sh = 0; sh < hdr.comp[c].hs && ok; sh++) {
                        size_t by = mr * hdr.comp[c].vs + sv;
                        size_t bx = mc * hdr.comp[c].hs + sh;
                        int16_t *b = blocks + (mcu_base + (size_t)sv * hdr.comp[c].hs + sh) * 64;
                        b[0] = dc_grid[by * bw_c + bx];

                        if (eob_pos[grp] >= eob_all[grp].len) { ok = false; break; }
                        int lnz = eob_all[grp].data[eob_pos[grp]++];
                        if (lnz >= 64) { ok = false; break; }
                        for (int k = 1; k <= lnz; k++) {
                            int fb = ac_freq_band(k);
                            if (ac_pos[grp][fb] >= ac_bands[grp][fb].len) { ok = false; break; }
                            uint8_t tok = ac_bands[grp][fb].data[ac_pos[grp][fb]++];
                            if (tok == 0) {
                                b[k] = 0;
                            } else {
                                uint32_t sgn = jrr_get(&rr, 1);
                                int nb = (tok >= 16) ? (4 + (int)(tok - 16)) : 0;
                                uint32_t ex = (nb > 0) ? jrr_get(&rr, nb) : 0;
                                int dummy = 0;
                                int mag = ac_tok_to_mag(tok, ex, &dummy);
                                b[k] = (int16_t)(sgn ? -mag : mag);
                            }
                        }
                    }
                }
            }
        }
        free(dc_grid);
    }

    free(dc_res);
    for (int g = 0; g < 2; g++) {
        buf_free(&eob_all[g]);
        for (int b = 0; b < 12; b++) buf_free(&ac_bands[g][b]);
    }

    if (!ok) { free(blocks); return false; }

    buf_append(out, skel, (size_t)hdr_len);
    ok = jpg_encode_scan(&hdr, blocks, blks_per_mcu, mcu_total, pads, (size_t)pad_len, out);
    free(blocks);
    if (!ok) return false;
    buf_append(out, skel + hdr_len, (size_t)tail_len);
    return true;
}
