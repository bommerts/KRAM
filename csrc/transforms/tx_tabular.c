#include "kram.h"
#include <intrin.h>

/* ============================================================================
 * KRAM Pure C Smart Columnar Shredder for NDJSON, CSV/TSV & Server Logs
 *
 * #3 Upgrade: Bit-Level Magnitude-Bucket rANS (`rans_encode_i64_col`) on ALL
 * numeric, decimal, timestamp, key-grouped-delta, and cross-column-diff streams!
 *
 * Supported per-column lossless encoders (every column self-verifies exact
 * string reproduction -> 100% bit-exact!):
 *   0: COL_CONST       (all rows identical -> 0 bytes payload!)
 *   1: COL_DICT_U8     (<= 256 unique strings -> 1B IDs into SMALL_IDS)
 *   2: COL_INT_RANS    (exact int64 / fixed-dec / trim-dec / suffixed int,
 *                       auto-picks Order-0, Order-1, Order-2, Key-Grouped
 *                       Order-1 delta, or Cross-Column Diff -> bit-level rANS!)
 *   3: COL_ISO_UTC     (YYYY-MM-DDTHH:MM:SSZ -> epoch seconds delta -> rANS!)
 *   4: COL_IPV4        (a.b.c.d -> 4 separate byte planes!)
 *   5: COL_HEX         (fixed even-length hex string -> packed raw binary!)
 *   6: COL_RAW_STR     (exact lengths + concatenated strings)
 * ============================================================================ */

typedef struct {
    const uint8_t *ptr;
    uint32_t len;
} str_slice_t;

typedef enum {
    COL_CONST    = 0,
    COL_DICT_U8  = 1,
    COL_INT_RANS = 2,
    COL_ISO_UTC  = 3,
    COL_IPV4     = 4,
    COL_HEX      = 5,
    COL_RAW_STR  = 6
} col_enc_t;

typedef enum {
    IPRED_RAW       = 0,
    IPRED_DELTA1    = 1,
    IPRED_DELTA2    = 2,
    IPRED_KEY_DELTA = 3,
    IPRED_COL_DIFF  = 4
} int_pred_t;

typedef struct {
    col_enc_t enc;
    /* Saved for cross-column / key-grouped predictors */
    uint8_t *dict_ids;   /* if COL_DICT_U8 */
    int dict_card;
    int64_t *int_vals;   /* if COL_INT_RANS */
    int dec_scale;       /* 0, 1, 2, 3, 4 */
    int dec_trim;        /* 0=fixed, 1=trim trailing zeros */
} col_state_t;

/* Fast exact integer / decimal parser with optional suffix (e.g. "ms") */
static bool parse_scaled_i64(const uint8_t *s, size_t n, int dec, bool trim_mode,
                             const char *suffix, size_t suflen, int64_t *out) {
    if (n <= suflen) return false;
    if (suflen > 0 && memcmp(s + n - suflen, suffix, suflen) != 0) return false;
    size_t len = n - suflen;
    if (len == 0 || len > 24) return false;

    size_t p = 0;
    bool neg = false;
    if (s[0] == '-') { neg = true; p = 1; if (p >= len) return false; }

    /* Reject leading zero like "01" (except "0" or "0.xxx") */
    if (s[p] == '0' && p + 1 < len && s[p + 1] != '.') return false;

    int64_t ipart = 0;
    int idigits = 0;
    while (p < len && s[p] >= '0' && s[p] <= '9') {
        if (ipart > 900000000000000000LL) return false;
        ipart = ipart * 10 + (s[p] - '0');
        p++; idigits++;
    }
    if (idigits == 0) return false;

    int64_t fpart = 0;
    int fdigits = 0;
    if (dec == 0) {
        if (p != len) return false;
    } else {
        if (p < len) {
            if (s[p] != '.') return false;
            p++;
            while (p < len && s[p] >= '0' && s[p] <= '9') {
                fpart = fpart * 10 + (s[p] - '0');
                p++; fdigits++;
            }
            if (p != len || fdigits == 0 || fdigits > dec) return false;
            if (!trim_mode && fdigits != dec) return false;
            if (trim_mode && fdigits > 1 && s[len - 1] == '0') return false;
            if (trim_mode && fdigits == 1 && s[len - 1] == '0') {
                /* Wait: in JSON `16.0` vs `16` — accept `16.0` ONLY if trim keeps `.0`! */
            }
        } else {
            if (!trim_mode) return false;
            /* No dot in trim_mode — reject if format always emits dot! We verify below! */
            return false;
        }
        for (int k = fdigits; k < dec; k++) fpart *= 10;
    }

    static const int64_t pow10[7] = { 1, 10, 100, 1000, 10000, 100000, 1000000 };
    if (ipart > (INT64_MAX / pow10[dec]) - 2) return false;
    int64_t v = ipart * pow10[dec] + fpart;
    if (neg && v == 0) return false; /* reject "-0" */
    *out = neg ? -v : v;
    return true;
}

static size_t format_scaled_i64(int64_t val, int dec, bool trim_mode,
                                const char *suffix, size_t suflen, char *buf) {
    static const int64_t pow10[7] = { 1, 10, 100, 1000, 10000, 100000, 1000000 };
    char *p = buf;
    uint64_t uv;
    if (val < 0) {
        *p++ = '-';
        uv = (uint64_t)(-(val + 1)) + 1ULL;
    } else {
        uv = (uint64_t)val;
    }

    uint64_t ip = (dec > 0) ? (uv / (uint64_t)pow10[dec]) : uv;
    uint64_t fp = (dec > 0) ? (uv % (uint64_t)pow10[dec]) : 0;

    char rev[24];
    int rn = 0;
    do { rev[rn++] = (char)('0' + (ip % 10)); ip /= 10; } while (ip > 0);
    while (rn > 0) *p++ = rev[--rn];

    if (dec > 0) {
        *p++ = '.';
        char fbuf[8];
        for (int k = dec - 1; k >= 0; k--) { fbuf[k] = (char)('0' + (fp % 10)); fp /= 10; }
        int flen = dec;
        if (trim_mode) {
            while (flen > 1 && fbuf[flen - 1] == '0') flen--;
        }
        memcpy(p, fbuf, (size_t)flen);
        p += flen;
    }
    if (suflen > 0) { memcpy(p, suffix, suflen); p += suflen; }
    return (size_t)(p - buf);
}

/* ISO-8601 UTC `YYYY-MM-DDTHH:MM:SSZ` <-> exact int64 Unix seconds (Howard Hinnant civil algorithm) */
static int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= (m <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? (unsigned)-3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int *oy, unsigned *om, unsigned *od) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = (int)yoe + (int)era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp + (mp < 10 ? 3 : (unsigned)-9);
    y += (m <= 2);
    *oy = y; *om = m; *od = d;
}

static bool parse_iso_utc(const uint8_t *s, size_t n, int64_t *out_sec) {
    if (n != 20 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':' || s[19] != 'Z')
        return false;
    static const int idx[14] = {0,1,2,3,5,6,8,9,11,12,14,15,17,18};
    for (int i = 0; i < 14; i++) if (s[idx[i]] < '0' || s[idx[i]] > '9') return false;
    int yr = (s[0]-'0')*1000 + (s[1]-'0')*100 + (s[2]-'0')*10 + (s[3]-'0');
    unsigned mo = (unsigned)((s[5]-'0')*10 + (s[6]-'0'));
    unsigned dy = (unsigned)((s[8]-'0')*10 + (s[9]-'0'));
    unsigned hh = (unsigned)((s[11]-'0')*10 + (s[12]-'0'));
    unsigned mm = (unsigned)((s[14]-'0')*10 + (s[15]-'0'));
    unsigned ss = (unsigned)((s[17]-'0')*10 + (s[18]-'0'));
    if (mo < 1 || mo > 12 || dy < 1 || dy > 31 || hh > 23 || mm > 59 || ss > 59) return false;
    *out_sec = days_from_civil(yr, mo, dy) * 86400LL + (int64_t)hh * 3600LL + (int64_t)mm * 60LL + (int64_t)ss;
    /* Verify exact round-trip (rejects e.g. Feb 30) */
    int cy; unsigned cm, cd;
    civil_from_days(days_from_civil(yr, mo, dy), &cy, &cm, &cd);
    return (cy == yr && cm == mo && cd == dy);
}

static void format_iso_utc(int64_t sec, char out[20]) {
    int64_t days = sec >= 0 ? (sec / 86400LL) : ((sec - 86399LL) / 86400LL);
    int64_t rem = sec - days * 86400LL;
    int yr; unsigned mo, dy;
    civil_from_days(days, &yr, &mo, &dy);
    unsigned hh = (unsigned)(rem / 3600);
    unsigned mm = (unsigned)((rem % 3600) / 60);
    unsigned ss = (unsigned)(rem % 60);
    out[0] = (char)('0' + (yr / 1000) % 10); out[1] = (char)('0' + (yr / 100) % 10);
    out[2] = (char)('0' + (yr / 10) % 10);   out[3] = (char)('0' + yr % 10);
    out[4] = '-';
    out[5] = (char)('0' + mo / 10); out[6] = (char)('0' + mo % 10);
    out[7] = '-';
    out[8] = (char)('0' + dy / 10); out[9] = (char)('0' + dy % 10);
    out[10] = 'T';
    out[11] = (char)('0' + hh / 10); out[12] = (char)('0' + hh % 10);
    out[13] = ':';
    out[14] = (char)('0' + mm / 10); out[15] = (char)('0' + mm % 10);
    out[16] = ':';
    out[17] = (char)('0' + ss / 10); out[18] = (char)('0' + ss % 10);
    out[19] = 'Z';
}

static bool parse_ipv4(const uint8_t *s, size_t n, uint8_t oct[4]) {
    if (n < 7 || n > 15) return false;
    size_t p = 0;
    for (int k = 0; k < 4; k++) {
        if (p >= n || s[p] < '0' || s[p] > '9') return false;
        if (s[p] == '0' && p + 1 < n && s[p + 1] != '.') return false;
        int v = 0;
        while (p < n && s[p] >= '0' && s[p] <= '9') { v = v * 10 + (s[p++] - '0'); if (v > 255) return false; }
        oct[k] = (uint8_t)v;
        if (k < 3) { if (p >= n || s[p] != '.') return false; p++; }
    }
    return (p == n);
}

static inline int hex_nibble(uint8_t c, bool upper) {
    if (c >= '0' && c <= '9') return c - '0';
    if (!upper && c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (upper  && c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static uint64_t score_residuals(const int64_t *res, size_t n) {
    uint64_t bits = 0;
    for (size_t i = 0; i < n; i++) {
        uint64_t z = zigzag_enc(res[i]);
        if (z == 0) { bits += 1; continue; }
        unsigned long msb = 0;
        _BitScanReverse64(&msb, z);
        bits += (uint64_t)msb + 2;
    }
    return bits;
}

/* ============================================================================
 * Unified Multi-Column Encoder / Decoder
 * Emits streams into: meta, s_small (SMALL_IDS), s_num (NUMERIC),
 *                     s_bin (BINARY), s_str (STRUCTURED_TEXT)
 * ============================================================================ */
static bool encode_columns(const str_slice_t *cells, size_t nrows, size_t ncols,
                           kram_buf_t *meta, kram_buf_t *s_small, kram_buf_t *s_num,
                           kram_buf_t *s_bin, kram_buf_t *s_str) {
    col_state_t *cstates = (col_state_t *)calloc(ncols, sizeof(col_state_t));
    int64_t *vals = (int64_t *)malloc(nrows * sizeof(int64_t));
    int64_t *cand = (int64_t *)malloc(nrows * sizeof(int64_t));
    int64_t *best_res = (int64_t *)malloc(nrows * sizeof(int64_t));

    buf_write_uvarint(meta, nrows);
    buf_write_uvarint(meta, ncols);

    for (size_t c = 0; c < ncols; c++) {
        const str_slice_t *col0 = &cells[c]; /* stride = ncols */

        /* 1. Check COL_CONST */
        bool all_const = true;
        for (size_t r = 1; r < nrows; r++) {
            const str_slice_t *cur = &cells[r * ncols + c];
            if (cur->len != col0->len || (cur->len > 0 && memcmp(cur->ptr, col0->ptr, cur->len) != 0)) {
                all_const = false; break;
            }
        }
        if (all_const) {
            cstates[c].enc = COL_CONST;
            buf_push(meta, COL_CONST);
            buf_write_uvarint(meta, col0->len);
            if (col0->len > 0) buf_append(meta, col0->ptr, col0->len);
            continue;
        }

        /* 2. Check COL_ISO_UTC */
        int64_t ts0;
        if (col0->len == 20 && parse_iso_utc(col0->ptr, col0->len, &ts0)) {
            bool ok = true;
            vals[0] = ts0;
            for (size_t r = 1; r < nrows; r++) {
                const str_slice_t *cur = &cells[r * ncols + c];
                if (!parse_iso_utc(cur->ptr, cur->len, &vals[r])) { ok = false; break; }
            }
            if (ok) {
                /* Order-1 delta + bit-level rANS */
                best_res[0] = vals[0];
                for (size_t r = 1; r < nrows; r++) best_res[r] = vals[r] - vals[r - 1];
                kram_buf_t enc; buf_init(&enc);
                rans_encode_i64_col(best_res, nrows, &enc);
                cstates[c].enc = COL_ISO_UTC;
                buf_push(meta, COL_ISO_UTC);
                buf_write_uvarint(meta, enc.len);
                buf_append(s_num, enc.data, enc.len);
                buf_free(&enc);
                continue;
            }
        }

        /* 3. Check COL_IPV4 */
        uint8_t oct0[4];
        if (parse_ipv4(col0->ptr, col0->len, oct0)) {
            bool ok = true;
            uint8_t *planes = (uint8_t *)malloc(nrows * 4);
            for (size_t r = 0; r < nrows; r++) {
                uint8_t o[4];
                const str_slice_t *cur = &cells[r * ncols + c];
                if (!parse_ipv4(cur->ptr, cur->len, o)) { ok = false; break; }
                planes[0 * nrows + r] = o[0];
                planes[1 * nrows + r] = o[1];
                planes[2 * nrows + r] = o[2];
                planes[3 * nrows + r] = o[3];
            }
            if (ok) {
                cstates[c].enc = COL_IPV4;
                buf_push(meta, COL_IPV4);
                buf_append(s_small, planes, nrows * 4);
                free(planes);
                continue;
            }
            free(planes);
        }

        /* 4. Check COL_HEX (fixed even length >= 8, all lowercase or all uppercase hex,
         * AND must contain at least one alpha hex digit a-f/A-F so decimal IDs like
         * "50000003" go to COL_INT_RANS delta coding instead!) */
        if (col0->len >= 8 && (col0->len & 1) == 0 && col0->len <= 128) {
            for (int upper = 0; upper <= 1; upper++) {
                bool ok = true;
                bool any_alpha = false;
                for (size_t r = 0; r < nrows && ok; r++) {
                    const str_slice_t *cur = &cells[r * ncols + c];
                    if (cur->len != col0->len) { ok = false; break; }
                    for (size_t k = 0; k < cur->len; k++) {
                        int nib = hex_nibble(cur->ptr[k], upper != 0);
                        if (nib < 0) { ok = false; break; }
                        if (nib >= 10) any_alpha = true;
                    }
                }
                if (ok && any_alpha) {
                    size_t blen = col0->len / 2;
                    cstates[c].enc = COL_HEX;
                    buf_push(meta, COL_HEX);
                    buf_push(meta, (uint8_t)upper);
                    buf_write_uvarint(meta, blen);
                    buf_reserve(s_bin, nrows * blen);
                    for (size_t r = 0; r < nrows; r++) {
                        const uint8_t *p = cells[r * ncols + c].ptr;
                        for (size_t k = 0; k < blen; k++) {
                            int hi = hex_nibble(p[k * 2], upper != 0);
                            int lo = hex_nibble(p[k * 2 + 1], upper != 0);
                            buf_push(s_bin, (uint8_t)((hi << 4) | lo));
                        }
                    }
                    goto col_done;
                }
            }
        }

        /* 5. Check COL_DICT_U8 (<= 64 unique values — beats numeric on status codes/enums/symbols/volumes!) */
        {
            str_slice_t dict[128];
            int ndict = 0;
            uint8_t *ids = (uint8_t *)malloc(nrows);
            bool dict_ok = true;
            /* Use dict for tiny cardinalities (<= 64) OR string-like enums up to 128 */
            bool looks_numeric = (col0->len > 0 && ((col0->ptr[0] >= '0' && col0->ptr[0] <= '9') || col0->ptr[0] == '-'));
            int max_card = looks_numeric ? 24 : 128;
            for (size_t r = 0; r < nrows; r++) {
                const str_slice_t *cur = &cells[r * ncols + c];
                int hit = -1;
                for (int d = 0; d < ndict; d++) {
                    if (dict[d].len == cur->len && (cur->len == 0 || memcmp(dict[d].ptr, cur->ptr, cur->len) == 0)) {
                        hit = d; break;
                    }
                }
                if (hit < 0) {
                    if (ndict >= max_card) { dict_ok = false; break; }
                    hit = ndict;
                    dict[ndict++] = *cur;
                }
                ids[r] = (uint8_t)hit;
            }
            if (dict_ok && ndict > 1 && (size_t)ndict * 8 < nrows) {
                cstates[c].enc = COL_DICT_U8;
                cstates[c].dict_ids = ids; /* keep for key-grouped delta on later columns! */
                cstates[c].dict_card = ndict;
                buf_push(meta, COL_DICT_U8);
                buf_push(meta, (uint8_t)ndict);
                for (int d = 0; d < ndict; d++) {
                    buf_write_uvarint(meta, dict[d].len);
                    if (dict[d].len > 0) buf_append(meta, dict[d].ptr, dict[d].len);
                }
                buf_append(s_small, ids, nrows);
                continue;
            }
            free(ids);
        }

        /* 6. Check COL_INT_RANS (integer, fixed decimal, trim decimal, or suffixed integer like "329ms") */
        {
            /* Detect optional ASCII suffix (e.g. "ms") from row 0 */
            const char *suf = "";
            size_t suflen = 0;
            if (col0->len >= 2) {
                size_t p = col0->len;
                while (p > 0 && ((col0->ptr[p - 1] >= 'a' && col0->ptr[p - 1] <= 'z') ||
                                 (col0->ptr[p - 1] >= 'A' && col0->ptr[p - 1] <= 'Z') ||
                                 col0->ptr[p - 1] == '%')) p--;
                if (p > 0 && p < col0->len && (col0->len - p) <= 8) {
                    suf = (const char *)(col0->ptr + p);
                    suflen = col0->len - p;
                }
            }

            /* Detect decimal scale across first 64 rows */
            int max_dec = 0;
            bool any_dot = false;
            bool all_same_dec = true;
            int first_dec = -1;
            size_t probe_n = nrows < 256 ? nrows : 256;
            for (size_t r = 0; r < probe_n; r++) {
                const str_slice_t *cur = &cells[r * ncols + c];
                if (cur->len <= suflen) { max_dec = 99; break; }
                size_t cl = cur->len - suflen;
                const uint8_t *dot = (const uint8_t *)memchr(cur->ptr, '.', cl);
                int fd = dot ? (int)(cl - (size_t)(dot - cur->ptr) - 1) : 0;
                if (dot) any_dot = true;
                if (fd > max_dec) max_dec = fd;
                if (first_dec < 0) first_dec = fd;
                else if (fd != first_dec) all_same_dec = false;
            }

            if (max_dec <= 6) {
                /* Try fixed mode first (if all_same_dec), then trim mode (if any_dot) */
                int modes_to_try[2];
                int n_try = 0;
                if (!any_dot) { modes_to_try[n_try++] = 0; }
                else if (all_same_dec) { modes_to_try[n_try++] = 0; modes_to_try[n_try++] = 1; }
                else { modes_to_try[n_try++] = 1; }

                for (int mt = 0; mt < n_try; mt++) {
                    bool trim_m = (modes_to_try[mt] == 1);
                    bool ok = true;
                    char fbuf[48];
                    for (size_t r = 0; r < nrows; r++) {
                        const str_slice_t *cur = &cells[r * ncols + c];
                        if (!parse_scaled_i64(cur->ptr, cur->len, max_dec, trim_m, suf, suflen, &vals[r])) {
                            ok = false; break;
                        }
                        /* Self-verify exact round-trip formatting! */
                        size_t fl = format_scaled_i64(vals[r], max_dec, trim_m, suf, suflen, fbuf);
                        if (fl != cur->len || memcmp(fbuf, cur->ptr, fl) != 0) {
                            ok = false; break;
                        }
                    }
                    if (!ok) continue;

                    /* Choose best predictor across: RAW, DELTA1, DELTA2, KEY_DELTA, COL_DIFF! */
                    int_pred_t best_pred = IPRED_RAW;
                    uint8_t best_ref = 0;
                    memcpy(best_res, vals, nrows * sizeof(int64_t));
                    uint64_t best_score = score_residuals(best_res, nrows);

                    /* Order-1 delta */
                    cand[0] = vals[0];
                    for (size_t r = 1; r < nrows; r++) cand[r] = vals[r] - vals[r - 1];
                    uint64_t sc = score_residuals(cand, nrows);
                    if (sc < best_score) { best_score = sc; best_pred = IPRED_DELTA1; memcpy(best_res, cand, nrows * sizeof(int64_t)); }

                    /* Order-2 delta */
                    if (nrows >= 2) {
                        cand[0] = vals[0];
                        cand[1] = vals[1] - vals[0];
                        for (size_t r = 2; r < nrows; r++) cand[r] = (vals[r] - vals[r - 1]) - (vals[r - 1] - vals[r - 2]);
                        sc = score_residuals(cand, nrows);
                        if (sc < best_score) { best_score = sc; best_pred = IPRED_DELTA2; memcpy(best_res, cand, nrows * sizeof(int64_t)); }
                    }

                    /* Key-grouped Order-1 delta against any earlier small-ID dict column! */
                    for (size_t kc = 0; kc < c && kc < 255; kc++) {
                        if (cstates[kc].enc != COL_DICT_U8 || cstates[kc].dict_card > 128) continue;
                        int64_t last_k[128] = {0};
                        bool seen_k[128] = {0};
                        const uint8_t *kids = cstates[kc].dict_ids;
                        for (size_t r = 0; r < nrows; r++) {
                            uint8_t k = kids[r];
                            cand[r] = seen_k[k] ? (vals[r] - last_k[k]) : vals[r];
                            last_k[k] = vals[r];
                            seen_k[k] = true;
                        }
                        sc = score_residuals(cand, nrows);
                        if (sc + nrows / 4 < best_score) {
                            best_score = sc; best_pred = IPRED_KEY_DELTA; best_ref = (uint8_t)kc;
                            memcpy(best_res, cand, nrows * sizeof(int64_t));
                        }
                    }

                    /* Cross-column diff against any earlier INT column with same scale (e.g. ask - bid!) */
                    for (size_t rc = 0; rc < c && rc < 255; rc++) {
                        if (cstates[rc].enc != COL_INT_RANS || cstates[rc].dec_scale != max_dec) continue;
                        const int64_t *rvals = cstates[rc].int_vals;
                        for (size_t r = 0; r < nrows; r++) cand[r] = vals[r] - rvals[r];
                        sc = score_residuals(cand, nrows);
                        if (sc + nrows / 4 < best_score) {
                            best_score = sc; best_pred = IPRED_COL_DIFF; best_ref = (uint8_t)rc;
                            memcpy(best_res, cand, nrows * sizeof(int64_t));
                        }
                    }

                    /* #3 UPGRADE: Bit-level magnitude-bucket + extra-bits rANS! */
                    kram_buf_t enc; buf_init(&enc);
                    rans_encode_i64_col(best_res, nrows, &enc);

                    cstates[c].enc = COL_INT_RANS;
                    cstates[c].dec_scale = max_dec;
                    cstates[c].dec_trim = trim_m ? 1 : 0;
                    cstates[c].int_vals = (int64_t *)malloc(nrows * sizeof(int64_t));
                    memcpy(cstates[c].int_vals, vals, nrows * sizeof(int64_t));

                    buf_push(meta, COL_INT_RANS);
                    buf_push(meta, (uint8_t)max_dec);
                    buf_push(meta, (uint8_t)(trim_m ? 1 : 0));
                    buf_push(meta, (uint8_t)best_pred);
                    buf_push(meta, best_ref);
                    buf_push(meta, (uint8_t)suflen);
                    if (suflen > 0) buf_append(meta, suf, suflen);
                    buf_write_uvarint(meta, enc.len);
                    buf_append(s_num, enc.data, enc.len);
                    buf_free(&enc);
                    goto col_done;
                }
            }
        }

        /* 7. Fallback: COL_RAW_STR */
        {
            cstates[c].enc = COL_RAW_STR;
            buf_push(meta, COL_RAW_STR);
            kram_buf_t lbuf, vbuf;
            buf_init(&lbuf); buf_init(&vbuf);
            for (size_t r = 0; r < nrows; r++) {
                const str_slice_t *cur = &cells[r * ncols + c];
                buf_write_uvarint(&lbuf, cur->len);
                if (cur->len > 0) buf_append(&vbuf, cur->ptr, cur->len);
            }
            buf_write_uvarint(meta, lbuf.len);
            buf_write_uvarint(meta, vbuf.len);
            buf_append(s_num, lbuf.data, lbuf.len);
            buf_append(s_str, vbuf.data, vbuf.len);
            buf_free(&lbuf); buf_free(&vbuf);
        }

col_done:;
    }

    for (size_t c = 0; c < ncols; c++) {
        free(cstates[c].dict_ids);
        free(cstates[c].int_vals);
    }
    free(cstates);
    free(vals);
    free(cand);
    free(best_res);
    return true;
}

typedef struct {
    kram_buf_t storage;
    size_t *offs;
    uint32_t *lens;
} dec_col_t;

static bool decode_columns(const uint8_t *meta, size_t mlen, size_t *mpos,
                           const kram_buf_t *s_small, const kram_buf_t *s_num,
                           const kram_buf_t *s_bin, const kram_buf_t *s_str,
                           size_t *out_nrows, size_t *out_ncols, dec_col_t **out_cols) {
    uint64_t nrows64 = 0, ncols64 = 0;
    if (!buf_read_uvarint(meta, mlen, mpos, &nrows64)) return false;
    if (!buf_read_uvarint(meta, mlen, mpos, &ncols64)) return false;
    size_t nrows = (size_t)nrows64, ncols = (size_t)ncols64;
    if (ncols == 0 || ncols > 1024) return false;

    dec_col_t *cols = (dec_col_t *)calloc(ncols, sizeof(dec_col_t));
    col_state_t *cstates = (col_state_t *)calloc(ncols, sizeof(col_state_t));
    size_t p_small = 0, p_num = 0, p_bin = 0, p_str = 0;
    bool ok = true;

    for (size_t c = 0; c < ncols && ok; c++) {
        if (*mpos >= mlen) { ok = false; break; }
        uint8_t enc = meta[(*mpos)++];
        cols[c].offs = (size_t *)malloc(nrows * sizeof(size_t));
        cols[c].lens = (uint32_t *)malloc(nrows * sizeof(uint32_t));
        buf_init(&cols[c].storage);
        cstates[c].enc = (col_enc_t)enc;

        if (enc == COL_CONST) {
            uint64_t sl = 0;
            if (!buf_read_uvarint(meta, mlen, mpos, &sl) || *mpos + sl > mlen) { ok = false; break; }
            if (sl > 0) buf_append(&cols[c].storage, meta + *mpos, (size_t)sl);
            *mpos += (size_t)sl;
            for (size_t r = 0; r < nrows; r++) { cols[c].offs[r] = 0; cols[c].lens[r] = (uint32_t)sl; }
        } else if (enc == COL_DICT_U8) {
            if (*mpos >= mlen) { ok = false; break; }
            int ndict = meta[(*mpos)++];
            size_t doff[256]; uint32_t dlen[256];
            for (int d = 0; d < ndict; d++) {
                uint64_t sl = 0;
                if (!buf_read_uvarint(meta, mlen, mpos, &sl) || *mpos + sl > mlen) { ok = false; break; }
                doff[d] = cols[c].storage.len;
                dlen[d] = (uint32_t)sl;
                if (sl > 0) buf_append(&cols[c].storage, meta + *mpos, (size_t)sl);
                *mpos += (size_t)sl;
            }
            if (!ok || p_small + nrows > s_small->len) { ok = false; break; }
            cstates[c].dict_ids = (uint8_t *)malloc(nrows);
            cstates[c].dict_card = ndict;
            memcpy(cstates[c].dict_ids, s_small->data + p_small, nrows);
            for (size_t r = 0; r < nrows; r++) {
                uint8_t id = s_small->data[p_small + r];
                if (id >= ndict) { ok = false; break; }
                cols[c].offs[r] = doff[id];
                cols[c].lens[r] = dlen[id];
            }
            p_small += nrows;
        } else if (enc == COL_INT_RANS) {
            if (*mpos + 5 > mlen) { ok = false; break; }
            int dec = meta[(*mpos)++];
            bool trim_m = (meta[(*mpos)++] != 0);
            int_pred_t pred = (int_pred_t)meta[(*mpos)++];
            uint8_t ref_c = meta[(*mpos)++];
            uint8_t suflen = meta[(*mpos)++];
            if (*mpos + suflen > mlen) { ok = false; break; }
            const char *suf = (const char *)(meta + *mpos);
            *mpos += suflen;
            uint64_t elen = 0;
            if (!buf_read_uvarint(meta, mlen, mpos, &elen) || p_num + elen > s_num->len) { ok = false; break; }

            int64_t *vals = (int64_t *)malloc(nrows * sizeof(int64_t));
            if (!rans_decode_i64_col(s_num->data + p_num, (size_t)elen, nrows, vals)) {
                free(vals); ok = false; break;
            }
            p_num += (size_t)elen;

            if (pred == IPRED_DELTA1) {
                for (size_t r = 1; r < nrows; r++) vals[r] += vals[r - 1];
            } else if (pred == IPRED_DELTA2) {
                if (nrows >= 2) {
                    int64_t prev_d = vals[1];
                    vals[1] = vals[0] + prev_d;
                    for (size_t r = 2; r < nrows; r++) {
                        prev_d += vals[r];
                        vals[r] = vals[r - 1] + prev_d;
                    }
                }
            } else if (pred == IPRED_KEY_DELTA) {
                if (ref_c >= c || !cstates[ref_c].dict_ids) { free(vals); ok = false; break; }
                int64_t last_k[256] = {0};
                bool seen_k[256] = {0};
                const uint8_t *kids = cstates[ref_c].dict_ids;
                for (size_t r = 0; r < nrows; r++) {
                    uint8_t k = kids[r];
                    if (seen_k[k]) vals[r] += last_k[k];
                    last_k[k] = vals[r];
                    seen_k[k] = true;
                }
            } else if (pred == IPRED_COL_DIFF) {
                if (ref_c >= c || !cstates[ref_c].int_vals) { free(vals); ok = false; break; }
                const int64_t *rvals = cstates[ref_c].int_vals;
                for (size_t r = 0; r < nrows; r++) vals[r] += rvals[r];
            }

            cstates[c].int_vals = vals;
            cstates[c].dec_scale = dec;
            buf_reserve(&cols[c].storage, nrows * 12);
            char fbuf[48];
            for (size_t r = 0; r < nrows; r++) {
                size_t fl = format_scaled_i64(vals[r], dec, trim_m, suf, suflen, fbuf);
                cols[c].offs[r] = cols[c].storage.len;
                cols[c].lens[r] = (uint32_t)fl;
                buf_append(&cols[c].storage, fbuf, fl);
            }
        } else if (enc == COL_ISO_UTC) {
            uint64_t elen = 0;
            if (!buf_read_uvarint(meta, mlen, mpos, &elen) || p_num + elen > s_num->len) { ok = false; break; }
            int64_t *vals = (int64_t *)malloc(nrows * sizeof(int64_t));
            if (!rans_decode_i64_col(s_num->data + p_num, (size_t)elen, nrows, vals)) {
                free(vals); ok = false; break;
            }
            p_num += (size_t)elen;
            for (size_t r = 1; r < nrows; r++) vals[r] += vals[r - 1];
            buf_reserve(&cols[c].storage, nrows * 20);
            char tbuf[20];
            for (size_t r = 0; r < nrows; r++) {
                format_iso_utc(vals[r], tbuf);
                cols[c].offs[r] = cols[c].storage.len;
                cols[c].lens[r] = 20;
                buf_append(&cols[c].storage, tbuf, 20);
            }
            free(vals);
        } else if (enc == COL_IPV4) {
            if (p_small + nrows * 4 > s_small->len) { ok = false; break; }
            const uint8_t *pl = s_small->data + p_small;
            p_small += nrows * 4;
            buf_reserve(&cols[c].storage, nrows * 16);
            char ipbuf[20];
            for (size_t r = 0; r < nrows; r++) {
                int il = snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u",
                                  pl[0 * nrows + r], pl[1 * nrows + r],
                                  pl[2 * nrows + r], pl[3 * nrows + r]);
                cols[c].offs[r] = cols[c].storage.len;
                cols[c].lens[r] = (uint32_t)il;
                buf_append(&cols[c].storage, ipbuf, (size_t)il);
            }
        } else if (enc == COL_HEX) {
            if (*mpos >= mlen) { ok = false; break; }
            uint8_t upper = meta[(*mpos)++];
            uint64_t blen = 0;
            if (!buf_read_uvarint(meta, mlen, mpos, &blen) || p_bin + nrows * blen > s_bin->len) { ok = false; break; }
            const char *hx = upper ? "0123456789ABCDEF" : "0123456789abcdef";
            buf_reserve(&cols[c].storage, nrows * (size_t)blen * 2);
            const uint8_t *bp = s_bin->data + p_bin;
            for (size_t r = 0; r < nrows; r++) {
                cols[c].offs[r] = cols[c].storage.len;
                cols[c].lens[r] = (uint32_t)(blen * 2);
                for (size_t k = 0; k < (size_t)blen; k++) {
                    uint8_t b = bp[r * (size_t)blen + k];
                    buf_push(&cols[c].storage, (uint8_t)hx[b >> 4]);
                    buf_push(&cols[c].storage, (uint8_t)hx[b & 0x0F]);
                }
            }
            p_bin += nrows * (size_t)blen;
        } else if (enc == COL_RAW_STR) {
            uint64_t ll = 0, vl = 0;
            if (!buf_read_uvarint(meta, mlen, mpos, &ll) || !buf_read_uvarint(meta, mlen, mpos, &vl)) { ok = false; break; }
            if (p_num + ll > s_num->len || p_str + vl > s_str->len) { ok = false; break; }
            size_t lp = p_num, lend = p_num + (size_t)ll;
            size_t vp = 0;
            buf_append(&cols[c].storage, s_str->data + p_str, (size_t)vl);
            for (size_t r = 0; r < nrows; r++) {
                uint64_t cl = 0;
                if (!buf_read_uvarint(s_num->data, lend, &lp, &cl) || vp + cl > vl) { ok = false; break; }
                cols[c].offs[r] = vp;
                cols[c].lens[r] = (uint32_t)cl;
                vp += (size_t)cl;
            }
            p_num += (size_t)ll;
            p_str += (size_t)vl;
        } else {
            ok = false; break;
        }
    }

    for (size_t c = 0; c < ncols; c++) {
        free(cstates[c].dict_ids);
        free(cstates[c].int_vals);
    }
    free(cstates);

    if (!ok) {
        for (size_t c = 0; c < ncols; c++) {
            buf_free(&cols[c].storage);
            free(cols[c].offs);
            free(cols[c].lens);
        }
        free(cols);
        return false;
    }
    *out_nrows = nrows;
    *out_ncols = ncols;
    *out_cols = cols;
    return true;
}

static void free_dec_cols(dec_col_t *cols, size_t ncols) {
    for (size_t c = 0; c < ncols; c++) {
        buf_free(&cols[c].storage);
        free(cols[c].offs);
        free(cols[c].lens);
    }
    free(cols);
}

/* ============================================================================
 * 1. NDJSON Columnar Shredder (TX_JSON_COL)
 * Parses flat uniform-schema JSON objects line-by-line preserving exact
 * delimiters, quotes, whitespace, and line endings (\n or \r\n)!
 * ============================================================================ */
typedef struct {
    const uint8_t *prefix; /* e.g. `{"seq":` or `,"region":"` */
    size_t prefix_len;
    bool quoted;
} json_col_skel_t;

static bool parse_json_line(const uint8_t *line, size_t llen, size_t max_cols,
                            json_col_skel_t *skel, str_slice_t *vals,
                            const uint8_t **out_tail, size_t *out_tlen,
                            size_t *out_ncols, bool check_skel) {
    size_t p = 0;
    if (llen < 2 || line[0] != '{') return false;
    size_t nc = 0;
    while (p < llen) {
        size_t pfx_start = p;
        /* Expect `{` or `,`, optional ws, `"key"`, optional ws, `:`, optional ws */
        if (nc == 0) { if (line[p] != '{') return false; p++; }
        else {
            if (line[p] == '}') {
                if (check_skel && nc != *out_ncols) return false;
                *out_tail = line + p;
                *out_tlen = llen - p;
                *out_ncols = nc;
                return true;
            }
            if (line[p] != ',') return false;
            p++;
        }
        while (p < llen && (line[p] == ' ' || line[p] == '\t')) p++;
        if (p >= llen || line[p] != '"') return false;
        p++;
        while (p < llen && line[p] != '"') { if (line[p] == '\\') p++; p++; }
        if (p >= llen) return false;
        p++;
        while (p < llen && (line[p] == ' ' || line[p] == '\t')) p++;
        if (p >= llen || line[p] != ':') return false;
        p++;
        while (p < llen && (line[p] == ' ' || line[p] == '\t')) p++;
        if (p >= llen || nc >= max_cols) return false;

        bool quoted = (line[p] == '"');
        if (quoted) p++; /* include opening quote in prefix! */
        size_t pfx_len = p - pfx_start;

        size_t vs = p;
        if (quoted) {
            while (p < llen && line[p] != '"') {
                if (line[p] == '\\') { p += 2; continue; }
                p++;
            }
            if (p >= llen) return false;
        } else {
            if (line[p] == '{' || line[p] == '[') return false; /* flat objects only */
            while (p < llen && line[p] != ',' && line[p] != '}') p++;
        }
        size_t ve = p;
        if (quoted) p++; /* closing quote becomes first char of next prefix or tail! */

        if (check_skel) {
            if (nc >= *out_ncols || skel[nc].quoted != quoted ||
                skel[nc].prefix_len != pfx_len ||
                memcmp(skel[nc].prefix, line + pfx_start, pfx_len) != 0) {
                return false;
            }
        } else {
            skel[nc].prefix = line + pfx_start;
            skel[nc].prefix_len = pfx_len;
            skel[nc].quoted = quoted;
        }
        vals[nc].ptr = line + vs;
        vals[nc].len = (uint32_t)(ve - vs);
        nc++;
    }
    return false;
}

bool tx_json_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    /* Split into lines */
    size_t lcap = 256, nlines = 0;
    const uint8_t **lptrs = (const uint8_t **)malloc(lcap * sizeof(uint8_t *));
    size_t *llens = (size_t *)malloc(lcap * sizeof(size_t));

    size_t pos = 0;
    while (pos < len) {
        size_t s = pos;
        while (pos < len && data[pos] != '\n') pos++;
        if (pos < len) pos++;
        if (nlines == lcap) {
            lcap *= 2;
            lptrs = (const uint8_t **)realloc(lptrs, lcap * sizeof(uint8_t *));
            llens = (size_t *)realloc(llens, lcap * sizeof(size_t));
        }
        lptrs[nlines] = data + s;
        llens[nlines] = pos - s;
        nlines++;
    }
    if (nlines < 16) { free(lptrs); free(llens); return false; }

    /* Note: for quoted values, the closing '"' belongs right before the next comma/brace!
     * Adjust parse_json_line by putting closing '"' as part of next prefix (since p++ happened before loop).
     * Wait: in parse_json_line above, pfx_start is `p` AFTER `if (quoted) p++`, so the closing `"` was skipped!
     * Let's keep `quoted` flag cleanly and emit `"` on reconstruction right after the value! */
    json_col_skel_t skel[128];
    str_slice_t row0[128];
    const uint8_t *tail0 = NULL;
    size_t tlen0 = 0, ncols = 0;

    if (!parse_json_line(lptrs[0], llens[0], 128, skel, row0, &tail0, &tlen0, &ncols, false) || ncols == 0) {
        free(lptrs); free(llens); return false;
    }

    str_slice_t *cells = (str_slice_t *)malloc(nlines * ncols * sizeof(str_slice_t));
    memcpy(cells, row0, ncols * sizeof(str_slice_t));

    /* Check uniform schema across all lines (allow last line to have slightly different newline tail) */
    size_t tail_diff_idx = nlines;
    for (size_t r = 1; r < nlines; r++) {
        const uint8_t *tr = NULL;
        size_t tl = 0;
        if (!parse_json_line(lptrs[r], llens[r], 128, skel, cells + r * ncols, &tr, &tl, &ncols, true)) {
            free(cells); free(lptrs); free(llens); return false;
        }
        if (tl != tlen0 || memcmp(tr, tail0, tl) != 0) {
            if (r == nlines - 1) { tail_diff_idx = r; }
            else { free(cells); free(lptrs); free(llens); return false; }
        }
    }

    const uint8_t *last_tail = tail0;
    size_t last_tlen = tlen0;
    if (tail_diff_idx == nlines - 1) {
        parse_json_line(lptrs[nlines - 1], llens[nlines - 1], 128, skel, cells + (nlines - 1) * ncols, &last_tail, &last_tlen, &ncols, true);
    }

    kram_buf_t s_skel, s_small, s_num, s_bin, s_str;
    buf_init(&s_skel); buf_init(&s_small); buf_init(&s_num); buf_init(&s_bin); buf_init(&s_str);

    /* Serialize JSON schema skeleton */
    buf_write_uvarint(&s_skel, ncols);
    for (size_t c = 0; c < ncols; c++) {
        buf_push(&s_skel, skel[c].quoted ? 1 : 0);
        buf_write_uvarint(&s_skel, skel[c].prefix_len);
        buf_append(&s_skel, skel[c].prefix, skel[c].prefix_len);
    }
    buf_write_uvarint(&s_skel, tlen0);
    buf_append(&s_skel, tail0, tlen0);
    buf_write_uvarint(&s_skel, last_tlen);
    buf_append(&s_skel, last_tail, last_tlen);

    tx_out_init(out, TX_JSON_COL);
    bool ok = encode_columns(cells, nlines, ncols, &out->meta, &s_small, &s_num, &s_bin, &s_str);
    free(cells); free(lptrs); free(llens);

    if (!ok) {
        buf_free(&s_skel); buf_free(&s_small); buf_free(&s_num); buf_free(&s_bin); buf_free(&s_str);
        tx_out_free(out);
        return false;
    }

    tx_out_add_stream(out, SCLASS_SKELETON, &s_skel);
    tx_out_add_stream(out, SCLASS_COLUMN_SMALL_IDS, &s_small);
    tx_out_add_stream(out, SCLASS_COLUMN_NUMERIC, &s_num);
    tx_out_add_stream(out, SCLASS_COLUMN_BINARY, &s_bin);
    tx_out_add_stream(out, SCLASS_STRUCTURED_TEXT, &s_str);
    return true;
}

bool tx_json_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 5) return false;
    size_t mpos = 0, nrows = 0, ncols = 0;
    dec_col_t *cols = NULL;
    if (!decode_columns(meta, mlen, &mpos, &streams[1], &streams[2], &streams[3], &streams[4],
                        &nrows, &ncols, &cols)) return false;

    const uint8_t *sk = streams[0].data; size_t slen = streams[0].len, sp = 0;
    uint64_t s_ncols = 0;
    if (!buf_read_uvarint(sk, slen, &sp, &s_ncols) || s_ncols != ncols) { free_dec_cols(cols, ncols); return false; }

    uint8_t quoted[128];
    const uint8_t *pfx[128];
    size_t pfx_len[128];
    for (size_t c = 0; c < ncols; c++) {
        if (sp >= slen) { free_dec_cols(cols, ncols); return false; }
        quoted[c] = sk[sp++];
        uint64_t pl = 0;
        if (!buf_read_uvarint(sk, slen, &sp, &pl) || sp + pl > slen) { free_dec_cols(cols, ncols); return false; }
        pfx[c] = sk + sp; pfx_len[c] = (size_t)pl; sp += (size_t)pl;
    }
    uint64_t tl0 = 0, tlast = 0;
    if (!buf_read_uvarint(sk, slen, &sp, &tl0) || sp + tl0 > slen) { free_dec_cols(cols, ncols); return false; }
    const uint8_t *tail0 = sk + sp; sp += (size_t)tl0;
    if (!buf_read_uvarint(sk, slen, &sp, &tlast) || sp + tlast > slen) { free_dec_cols(cols, ncols); return false; }
    const uint8_t *tail_last = sk + sp;

    for (size_t r = 0; r < nrows; r++) {
        for (size_t c = 0; c < ncols; c++) {
            buf_append(out, pfx[c], pfx_len[c]);
            uint32_t vl = cols[c].lens[r];
            if (vl > 0) buf_append(out, cols[c].storage.data + cols[c].offs[r], vl);
            if (quoted[c]) buf_push(out, '"');
        }
        if (r + 1 < nrows) buf_append(out, tail0, (size_t)tl0);
        else buf_append(out, tail_last, (size_t)tlast);
    }

    free_dec_cols(cols, ncols);
    return true;
}

/* ============================================================================
 * 2. CSV / TSV Columnar Shredder (TX_CSV_COL)
 * ============================================================================ */
bool tx_csv_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    /* First line = header */
    const uint8_t *nl = (const uint8_t *)memchr(data, '\n', len);
    if (!nl) return false;
    size_t hdr_len = (size_t)(nl - data) + 1;
    if (hdr_len >= len) return false;

    /* Detect delimiter (',' or '\t') */
    uint8_t delim = ',';
    size_t commas = 0, tabs = 0;
    for (size_t i = 0; i < hdr_len; i++) {
        if (data[i] == ',') commas++;
        else if (data[i] == '\t') tabs++;
    }
    if (tabs > commas) delim = '\t';
    size_t ncols = (delim == ',' ? commas : tabs) + 1;
    if (ncols < 2 || ncols > 128) return false;

    /* Detect line ending style (\r\n vs \n) */
    bool crlf = (hdr_len >= 2 && data[hdr_len - 2] == '\r');

    /* Split remaining lines into exact cells */
    size_t rcap = 256, nrows = 0;
    str_slice_t *cells = (str_slice_t *)malloc(rcap * ncols * sizeof(str_slice_t));
    size_t pos = hdr_len;
    bool last_has_nl = true;

    while (pos < len) {
        size_t ls = pos;
        while (pos < len && data[pos] != '\n') pos++;
        bool has_nl = (pos < len && data[pos] == '\n');
        size_t le = pos;
        if (has_nl) pos++;

        /* Verify consistent line ending */
        if (has_nl) {
            bool this_crlf = (le > ls && data[le - 1] == '\r');
            if (this_crlf != crlf) { free(cells); return false; }
            if (crlf) le--;
        } else {
            last_has_nl = false;
        }

        if (nrows == rcap) {
            rcap *= 2;
            cells = (str_slice_t *)realloc(cells, rcap * ncols * sizeof(str_slice_t));
        }

        /* Split [ls..le) by delim (reject embedded quotes/newlines for simple fast path) */
        size_t c = 0, cs = ls;
        for (size_t p = ls; p <= le; p++) {
            if (p < le && data[p] == '"') { free(cells); return false; }
            if (p == le || data[p] == delim) {
                if (c >= ncols) { free(cells); return false; }
                cells[nrows * ncols + c].ptr = data + cs;
                cells[nrows * ncols + c].len = (uint32_t)(p - cs);
                c++;
                cs = p + 1;
            }
        }
        if (c != ncols) { free(cells); return false; }
        nrows++;
    }
    if (nrows < 16) { free(cells); return false; }

    kram_buf_t s_skel, s_small, s_num, s_bin, s_str;
    buf_init(&s_skel); buf_init(&s_small); buf_init(&s_num); buf_init(&s_bin); buf_init(&s_str);

    buf_push(&s_skel, delim);
    buf_push(&s_skel, (uint8_t)((crlf ? 1 : 0) | (last_has_nl ? 2 : 0)));
    buf_write_uvarint(&s_skel, hdr_len);
    buf_append(&s_skel, data, hdr_len);

    tx_out_init(out, TX_CSV_COL);
    bool ok = encode_columns(cells, nrows, ncols, &out->meta, &s_small, &s_num, &s_bin, &s_str);
    free(cells);
    if (!ok) {
        buf_free(&s_skel); buf_free(&s_small); buf_free(&s_num); buf_free(&s_bin); buf_free(&s_str);
        tx_out_free(out);
        return false;
    }

    tx_out_add_stream(out, SCLASS_SKELETON, &s_skel);
    tx_out_add_stream(out, SCLASS_COLUMN_SMALL_IDS, &s_small);
    tx_out_add_stream(out, SCLASS_COLUMN_NUMERIC, &s_num);
    tx_out_add_stream(out, SCLASS_COLUMN_BINARY, &s_bin);
    tx_out_add_stream(out, SCLASS_STRUCTURED_TEXT, &s_str);
    return true;
}

bool tx_csv_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 5) return false;
    size_t mpos = 0, nrows = 0, ncols = 0;
    dec_col_t *cols = NULL;
    if (!decode_columns(meta, mlen, &mpos, &streams[1], &streams[2], &streams[3], &streams[4],
                        &nrows, &ncols, &cols)) return false;

    const uint8_t *sk = streams[0].data; size_t slen = streams[0].len;
    if (slen < 3) { free_dec_cols(cols, ncols); return false; }
    uint8_t delim = sk[0];
    bool crlf = (sk[1] & 1) != 0;
    bool last_has_nl = (sk[1] & 2) != 0;
    size_t sp = 2;
    uint64_t hdr_len = 0;
    if (!buf_read_uvarint(sk, slen, &sp, &hdr_len) || sp + hdr_len > slen) {
        free_dec_cols(cols, ncols); return false;
    }
    buf_append(out, sk + sp, (size_t)hdr_len);

    for (size_t r = 0; r < nrows; r++) {
        for (size_t c = 0; c < ncols; c++) {
            if (c > 0) buf_push(out, delim);
            uint32_t vl = cols[c].lens[r];
            if (vl > 0) buf_append(out, cols[c].storage.data + cols[c].offs[r], vl);
        }
        if (r + 1 < nrows || last_has_nl) {
            if (crlf) buf_push(out, '\r');
            buf_push(out, '\n');
        }
    }
    free_dec_cols(cols, ncols);
    return true;
}

/* ============================================================================
 * 3. Server Log Columnar Shredder (TX_LOG_TEMPLATE)
 * Tokenizes fixed-column space-delimited logs (like NGINX/Apache/app logs)
 * with exact whitespace preservation -> feeds directly into Smart Column Engine!
 * ============================================================================ */
static size_t split_log_line(const uint8_t *line, size_t llen, str_slice_t *toks, size_t max_toks) {
    size_t n = 0, p = 0;
    while (p < llen) {
        if (n >= max_toks) return 0;
        size_t s = p;
        while (p < llen && line[p] != ' ') p++;
        toks[n].ptr = line + s;
        toks[n].len = (uint32_t)(p - s);
        n++;
        if (p < llen) {
            if (line[p] != ' ') return 0;
            p++; /* single space separator */
        }
    }
    return n;
}

bool tx_log_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    const uint8_t *nl0 = (const uint8_t *)memchr(data, '\n', len);
    if (!nl0) return false;
    size_t l0_end = (size_t)(nl0 - data);
    bool crlf = (l0_end > 0 && data[l0_end - 1] == '\r');
    if (crlf) l0_end--;

    str_slice_t t0[64];
    size_t ncols = split_log_line(data, l0_end, t0, 64);
    if (ncols < 3) return false;

    size_t rcap = 256, nrows = 0;
    str_slice_t *cells = (str_slice_t *)malloc(rcap * ncols * sizeof(str_slice_t));
    size_t pos = 0;
    bool last_has_nl = true;

    while (pos < len) {
        size_t ls = pos;
        while (pos < len && data[pos] != '\n') pos++;
        bool has_nl = (pos < len && data[pos] == '\n');
        size_t le = pos;
        if (has_nl) pos++;
        if (has_nl) {
            bool this_crlf = (le > ls && data[le - 1] == '\r');
            if (this_crlf != crlf) { free(cells); return false; }
            if (crlf) le--;
        } else {
            last_has_nl = false;
        }
        if (nrows == rcap) {
            rcap *= 2;
            cells = (str_slice_t *)realloc(cells, rcap * ncols * sizeof(str_slice_t));
        }
        size_t c = split_log_line(data + ls, le - ls, cells + nrows * ncols, ncols);
        if (c != ncols) { free(cells); return false; }
        /* Ensure no trailing space was swallowed silently */
        if (le > ls && data[le - 1] == ' ') { free(cells); return false; }
        nrows++;
    }
    if (nrows < 16) { free(cells); return false; }

    kram_buf_t s_skel, s_small, s_num, s_bin, s_str;
    buf_init(&s_skel); buf_init(&s_small); buf_init(&s_num); buf_init(&s_bin); buf_init(&s_str);
    buf_push(&s_skel, (uint8_t)((crlf ? 1 : 0) | (last_has_nl ? 2 : 0)));

    tx_out_init(out, TX_LOG_TEMPLATE);
    bool ok = encode_columns(cells, nrows, ncols, &out->meta, &s_small, &s_num, &s_bin, &s_str);
    free(cells);
    if (!ok) {
        buf_free(&s_skel); buf_free(&s_small); buf_free(&s_num); buf_free(&s_bin); buf_free(&s_str);
        tx_out_free(out);
        return false;
    }

    tx_out_add_stream(out, SCLASS_SKELETON, &s_skel);
    tx_out_add_stream(out, SCLASS_COLUMN_SMALL_IDS, &s_small);
    tx_out_add_stream(out, SCLASS_COLUMN_NUMERIC, &s_num);
    tx_out_add_stream(out, SCLASS_COLUMN_BINARY, &s_bin);
    tx_out_add_stream(out, SCLASS_STRUCTURED_TEXT, &s_str);
    return true;
}

bool tx_log_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 5 || streams[0].len < 1) return false;
    size_t mpos = 0, nrows = 0, ncols = 0;
    dec_col_t *cols = NULL;
    if (!decode_columns(meta, mlen, &mpos, &streams[1], &streams[2], &streams[3], &streams[4],
                        &nrows, &ncols, &cols)) return false;

    bool crlf = (streams[0].data[0] & 1) != 0;
    bool last_has_nl = (streams[0].data[0] & 2) != 0;

    for (size_t r = 0; r < nrows; r++) {
        for (size_t c = 0; c < ncols; c++) {
            if (c > 0) buf_push(out, ' ');
            uint32_t vl = cols[c].lens[r];
            if (vl > 0) buf_append(out, cols[c].storage.data + cols[c].offs[r], vl);
        }
        if (r + 1 < nrows || last_has_nl) {
            if (crlf) buf_push(out, '\r');
            buf_push(out, '\n');
        }
    }
    free_dec_cols(cols, ncols);
    return true;
}
