#include "kram.h"

/* ============================================================================
 * KRAM Pure C Depth-1 Line-Level Cross-File DeltaRef Transform
 * Compresses versioned snapshots (backups / releases) by referencing exact
 * matching lines in an earlier file with the same basename.
 * ============================================================================ */

typedef struct {
    size_t off;
    size_t len;
    uint64_t hash;
} line_span_t;

static uint64_t fnv1a_line(const uint8_t *p, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h ? h : 1;
}

static size_t split_lines(const uint8_t *data, size_t len, line_span_t **out) {
    size_t cap = 64, n = 0;
    line_span_t *arr = (line_span_t *)malloc(cap * sizeof(line_span_t));
    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && data[pos] != '\n') pos++;
        if (pos < len) pos++; /* include '\n' */
        if (n == cap) {
            cap *= 2;
            arr = (line_span_t *)realloc(arr, cap * sizeof(line_span_t));
        }
        arr[n].off = start;
        arr[n].len = pos - start;
        arr[n].hash = fnv1a_line(data + start, pos - start);
        n++;
    }
    *out = arr;
    return n;
}

typedef struct {
    uint64_t hash;
    uint32_t line_idx; /* first occurrence */
    int32_t next;      /* chain in bucket array */
} line_ht_node_t;

bool tx_delta_forward(uint32_t base_file_idx, const uint8_t *base, size_t blen,
                      const uint8_t *target, size_t tlen, kram_tx_out_t *out) {
    if (blen < 64 || tlen < 64) return false;
    /* Only apply to text-like files */
    size_t check = tlen < 1024 ? tlen : 1024;
    for (size_t i = 0; i < check; i++) {
        if (target[i] == 0) return false;
    }

    line_span_t *bl = NULL, *tl = NULL;
    size_t nb = split_lines(base, blen, &bl);
    size_t nt = split_lines(target, tlen, &tl);
    if (nb < 4 || nt < 4) { free(bl); free(tl); return false; }

    /* Build hash index of base lines */
    size_t hcap = 16;
    while (hcap < nb * 2) hcap <<= 1;
    int32_t *heads = (int32_t *)malloc(hcap * sizeof(int32_t));
    memset(heads, -1, hcap * sizeof(int32_t));
    line_ht_node_t *nodes = (line_ht_node_t *)malloc(nb * sizeof(line_ht_node_t));
    size_t hmask = hcap - 1;
    for (size_t i = nb; i > 0; i--) {
        size_t idx = i - 1;
        size_t b = (size_t)(bl[idx].hash & hmask);
        nodes[idx].hash = bl[idx].hash;
        nodes[idx].line_idx = (uint32_t)idx;
        nodes[idx].next = heads[b];
        heads[b] = (int32_t)idx;
    }

    kram_buf_t ops, lits;
    buf_init_cap(&ops, nt * 2 + 16);
    buf_init_cap(&lits, tlen / 4 + 64);

    size_t matched_bytes = 0;
    size_t ti = 0;
    size_t cursor_b = 0;

    while (ti < nt) {
        /* Try extending from expected cursor_b first (O(1) fast path!) */
        int64_t best_b = -1;
        size_t best_run = 0;

        if (cursor_b < nb &&
            bl[cursor_b].hash == tl[ti].hash &&
            bl[cursor_b].len == tl[ti].len &&
            memcmp(base + bl[cursor_b].off, target + tl[ti].off, tl[ti].len) == 0) {
            size_t run = 1;
            while (ti + run < nt && cursor_b + run < nb &&
                   bl[cursor_b + run].hash == tl[ti + run].hash &&
                   bl[cursor_b + run].len == tl[ti + run].len &&
                   memcmp(base + bl[cursor_b + run].off, target + tl[ti + run].off, tl[ti + run].len) == 0) {
                run++;
            }
            best_b = (int64_t)cursor_b;
            best_run = run;
        } else {
            size_t b = (size_t)(tl[ti].hash & hmask);
            int probes = 0;
            for (int32_t cur = heads[b]; cur >= 0 && probes < 16; cur = nodes[cur].next) {
                uint32_t bi = nodes[cur].line_idx;
                if (bl[bi].hash == tl[ti].hash && bl[bi].len == tl[ti].len &&
                    memcmp(base + bl[bi].off, target + tl[ti].off, tl[ti].len) == 0) {
                    probes++;
                    size_t run = 1;
                    while (ti + run < nt && bi + run < nb &&
                           bl[bi + run].hash == tl[ti + run].hash &&
                           bl[bi + run].len == tl[ti + run].len &&
                           memcmp(base + bl[bi + run].off, target + tl[ti + run].off, tl[ti + run].len) == 0) {
                        run++;
                    }
                    if (run > best_run) {
                        best_run = run;
                        best_b = (int64_t)bi;
                    }
                }
            }
        }

        if (best_run > 0) {
            /* Op 0: COPY run of lines from base */
            buf_push(&ops, 0);
            buf_write_ivarint(&ops, best_b - (int64_t)cursor_b);
            buf_write_uvarint(&ops, best_run);
            for (size_t k = 0; k < best_run; k++) matched_bytes += tl[ti + k].len;
            cursor_b = (size_t)best_b + best_run;
            ti += best_run;
        } else {
            /* Accumulate consecutive literal lines */
            size_t start_off = tl[ti].off;
            size_t lit_bytes = tl[ti].len;
            ti++;
            while (ti < nt) {
                size_t b = (size_t)(tl[ti].hash & hmask);
                bool found = false;
                for (int32_t cur = heads[b]; cur >= 0; cur = nodes[cur].next) {
                    uint32_t bi = nodes[cur].line_idx;
                    if (bl[bi].hash == tl[ti].hash && bl[bi].len == tl[ti].len &&
                        memcmp(base + bl[bi].off, target + tl[ti].off, tl[ti].len) == 0) {
                        found = true;
                        break;
                    }
                }
                if (found) break;
                lit_bytes += tl[ti].len;
                ti++;
            }
            /* Op 1: LITERAL bytes */
            buf_push(&ops, 1);
            buf_write_uvarint(&ops, lit_bytes);
            buf_append(&lits, target + start_off, lit_bytes);
        }
    }

    free(heads);
    free(nodes);
    free(bl);
    free(tl);

    /* Only accept delta if at least 35% of target bytes matched AND payload is strictly smaller */
    if (matched_bytes * 100 < tlen * 35 || ops.len + lits.len + 16 >= tlen) {
        buf_free(&ops);
        buf_free(&lits);
        return false;
    }

    tx_out_init(out, TX_DELTA_REF);
    buf_append_u32le(&out->meta, base_file_idx);
    buf_write_uvarint(&out->meta, tlen);
    tx_out_add_stream(out, SCLASS_COLUMN_SMALL_IDS, &ops);
    tx_out_add_stream(out, SCLASS_SOURCE_CODE, &lits);
    return true;
}

bool tx_delta_base_idx(const uint8_t *meta, size_t mlen, uint32_t *out_idx) {
    if (mlen < 4) return false;
    *out_idx = rd_u32le(meta);
    return true;
}

bool tx_delta_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns,
                      const uint8_t *base, size_t blen, kram_buf_t *out) {
    if (ns != 2 || mlen < 4) return false;
    size_t mpos = 4;
    uint64_t expected_len = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &expected_len)) return false;

    line_span_t *bl = NULL;
    size_t nb = split_lines(base, blen, &bl);

    const uint8_t *ops = streams[0].data;
    size_t ops_len = streams[0].len;
    const uint8_t *lits = streams[1].data;
    size_t lits_len = streams[1].len;

    buf_reserve(out, (size_t)expected_len);
    size_t opos = 0, lpos = 0;
    int64_t cursor_b = 0;

    while (opos < ops_len) {
        uint8_t op = ops[opos++];
        if (op == 0) {
            int64_t delta = 0;
            uint64_t run = 0;
            if (!buf_read_ivarint(ops, ops_len, &opos, &delta) ||
                !buf_read_uvarint(ops, ops_len, &opos, &run)) {
                free(bl);
                return false;
            }
            int64_t start_b = cursor_b + delta;
            if (start_b < 0 || (size_t)start_b + (size_t)run > nb) {
                free(bl);
                return false;
            }
            for (size_t k = 0; k < (size_t)run; k++) {
                line_span_t s = bl[(size_t)start_b + k];
                buf_append(out, base + s.off, s.len);
            }
            cursor_b = start_b + (int64_t)run;
        } else if (op == 1) {
            uint64_t lbytes = 0;
            if (!buf_read_uvarint(ops, ops_len, &opos, &lbytes) || lpos + lbytes > lits_len) {
                free(bl);
                return false;
            }
            buf_append(out, lits + lpos, (size_t)lbytes);
            lpos += (size_t)lbytes;
        } else {
            free(bl);
            return false;
        }
    }

    free(bl);
    return (out->len == (size_t)expected_len && lpos == lits_len);
}
