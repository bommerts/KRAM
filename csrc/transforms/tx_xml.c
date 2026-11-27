#include "kram.h"

/* ============================================================================
 * KRAM Pure C XML / HTML / SVG Tag-Template + Attribute-Slot + Context-Grouped
 * Text Splitter (100% Bit-Exact)
 *
 * Inside `<...>` tags, replaces every quoted attribute value `"..."` with a
 * `\x00` slot marker so `<item id="1" sku="SKU-100000" category="storage">`
 * normalizes to ONE repeated template `<item id="\x00" sku="\x00" category="\x00">`
 * and groups every attribute slot AND every element's inner text into its own
 * homogeneous context column!
 * ============================================================================ */

typedef struct {
    uint8_t *tmpl;
    size_t len;
    uint64_t hash;
    uint32_t n_slots;
    uint32_t first_slot_ctx;
    uint32_t text_ctx;
    bool is_reset;
} xml_tag_t;

static uint64_t hash_bytes_xml(const uint8_t *p, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h ? h : 1;
}

static uint32_t alloc_ctx(kram_buf_t **vals, kram_buf_t **lens, size_t *n_ctx, size_t *cap_ctx) {
    if (*n_ctx >= 512) return 0; /* cap total contexts */
    if (*n_ctx == *cap_ctx) {
        *cap_ctx *= 2;
        *vals = (kram_buf_t *)realloc(*vals, (*cap_ctx) * sizeof(kram_buf_t));
        *lens = (kram_buf_t *)realloc(*lens, (*cap_ctx) * sizeof(kram_buf_t));
    }
    uint32_t id = (uint32_t)(*n_ctx)++;
    buf_init(&(*vals)[id]);
    buf_init(&(*lens)[id]);
    return id;
}

bool tx_xml_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    if (len < 128) return false;

    size_t tag_cap = 256, n_tags = 0;
    xml_tag_t *tags = (xml_tag_t *)calloc(tag_cap, sizeof(xml_tag_t));
    size_t ht_cap = 512;
    int32_t *ht = (int32_t *)malloc(ht_cap * sizeof(int32_t));
    memset(ht, -1, ht_cap * sizeof(int32_t));

    size_t n_ctx = 1, cap_ctx = 128;
    kram_buf_t *ctx_vals = (kram_buf_t *)calloc(cap_ctx, sizeof(kram_buf_t));
    kram_buf_t *ctx_lens = (kram_buf_t *)calloc(cap_ctx, sizeof(kram_buf_t));
    buf_init(&ctx_vals[0]);
    buf_init(&ctx_lens[0]);

    kram_buf_t ops, tmpl_scratch;
    buf_init_cap(&ops, len / 8 + 64);
    buf_init_cap(&tmpl_scratch, 512);

    size_t attr_off[64], attr_len[64];
    size_t pos = 0;
    uint32_t cur_ctx = 0;
    size_t tag_hits = 0;

    while (pos < len) {
        if (data[pos] == '<') {
            size_t end = pos + 1;
            uint8_t quote = 0;
            bool has_nul = false;
            while (end < len) {
                uint8_t c = data[end];
                if (c == 0) has_nul = true;
                if (quote) {
                    if (c == quote) quote = 0;
                } else {
                    if (c == '"' || c == '\'') quote = c;
                    else if (c == '>') { end++; break; }
                }
                end++;
            }
            if (!has_nul && end > pos + 1 && data[end - 1] == '>' && (end - pos) <= 2048) {
                /* Extract attribute template: replace content inside "..." with '\0' */
                tmpl_scratch.len = 0;
                uint32_t n_slots = 0;
                size_t p = pos;
                bool is_special = (end - pos >= 2 && (data[pos + 1] == '!' || data[pos + 1] == '?'));
                while (p < end) {
                    if (!is_special && data[p] == '"' && n_slots < 64) {
                        buf_push(&tmpl_scratch, '"');
                        size_t vs = p + 1;
                        size_t ve = vs;
                        while (ve < end && data[ve] != '"') ve++;
                        if (ve < end) {
                            attr_off[n_slots] = vs;
                            attr_len[n_slots] = ve - vs;
                            n_slots++;
                            buf_push(&tmpl_scratch, 0); /* slot sentinel */
                            buf_push(&tmpl_scratch, '"');
                            p = ve + 1;
                            continue;
                        }
                    }
                    buf_push(&tmpl_scratch, data[p++]);
                }

                uint64_t h = hash_bytes_xml(tmpl_scratch.data, tmpl_scratch.len);
                if (n_tags * 10 >= ht_cap * 7) {
                    ht_cap *= 2;
                    free(ht);
                    ht = (int32_t *)malloc(ht_cap * sizeof(int32_t));
                    memset(ht, -1, ht_cap * sizeof(int32_t));
                    size_t mask = ht_cap - 1;
                    for (size_t i = 0; i < n_tags; i++) {
                        size_t slot = (size_t)(tags[i].hash & mask);
                        while (ht[slot] >= 0) slot = (slot + 1) & mask;
                        ht[slot] = (int32_t)i;
                    }
                }
                size_t mask = ht_cap - 1;
                size_t slot = (size_t)(h & mask);
                int32_t found = -1;
                while (ht[slot] >= 0) {
                    int32_t ti = ht[slot];
                    if (tags[ti].hash == h && tags[ti].len == tmpl_scratch.len &&
                        memcmp(tags[ti].tmpl, tmpl_scratch.data, tmpl_scratch.len) == 0) {
                        found = ti; break;
                    }
                    slot = (slot + 1) & mask;
                }

                uint32_t tid;
                if (found >= 0) {
                    tid = (uint32_t)found;
                } else {
                    if (n_tags >= 4096) goto emit_text;
                    if (n_tags == tag_cap) {
                        tag_cap *= 2;
                        tags = (xml_tag_t *)realloc(tags, tag_cap * sizeof(xml_tag_t));
                    }
                    tid = (uint32_t)n_tags++;
                    tags[tid].tmpl = (uint8_t *)malloc(tmpl_scratch.len);
                    memcpy(tags[tid].tmpl, tmpl_scratch.data, tmpl_scratch.len);
                    tags[tid].len = tmpl_scratch.len;
                    tags[tid].hash = h;
                    tags[tid].n_slots = n_slots;
                    tags[tid].is_reset = (tmpl_scratch.len >= 2 &&
                                          (tmpl_scratch.data[1] == '/' || tmpl_scratch.data[1] == '?' ||
                                           tmpl_scratch.data[1] == '!' || tmpl_scratch.data[tmpl_scratch.len - 2] == '/'));
                    tags[tid].text_ctx = tags[tid].is_reset ? 0 : alloc_ctx(&ctx_vals, &ctx_lens, &n_ctx, &cap_ctx);
                    if (n_slots > 0 && n_ctx + n_slots <= 512) {
                        tags[tid].first_slot_ctx = (uint32_t)n_ctx;
                        for (uint32_t s = 0; s < n_slots; s++) {
                            alloc_ctx(&ctx_vals, &ctx_lens, &n_ctx, &cap_ctx);
                        }
                    } else {
                        tags[tid].first_slot_ctx = 0; /* share ctx 0 if out of slots */
                    }
                    ht[slot] = (int32_t)tid;
                }

                buf_write_uvarint(&ops, (uint64_t)tid + 1);
                for (uint32_t s = 0; s < n_slots; s++) {
                    uint32_t sc = tags[tid].first_slot_ctx ? (tags[tid].first_slot_ctx + s) : 0;
                    buf_write_uvarint(&ctx_lens[sc], attr_len[s]);
                    if (attr_len[s] > 0) buf_append(&ctx_vals[sc], data + attr_off[s], attr_len[s]);
                }
                cur_ctx = tags[tid].text_ctx;
                tag_hits++;
                pos = end;
                continue;
            }
        }

emit_text:;
        size_t start = pos;
        pos++;
        while (pos < len && data[pos] != '<') pos++;
        size_t tlen = pos - start;
        buf_write_uvarint(&ops, 0);
        buf_write_uvarint(&ctx_lens[cur_ctx], tlen);
        buf_append(&ctx_vals[cur_ctx], data + start, tlen);
    }

    free(ht);
    buf_free(&tmpl_scratch);

    if (tag_hits < 16 || n_tags == 0) {
        for (size_t i = 0; i < n_tags; i++) free(tags[i].tmpl);
        free(tags);
        buf_free(&ops);
        for (size_t i = 0; i < n_ctx; i++) { buf_free(&ctx_vals[i]); buf_free(&ctx_lens[i]); }
        free(ctx_vals); free(ctx_lens);
        return false;
    }

    kram_buf_t dict, all_lens, all_vals;
    buf_init(&dict);
    buf_init(&all_lens);
    buf_init_cap(&all_vals, len);

    buf_write_uvarint(&dict, n_tags);
    for (size_t i = 0; i < n_tags; i++) {
        buf_write_uvarint(&dict, tags[i].len);
        buf_append(&dict, tags[i].tmpl, tags[i].len);
        buf_write_uvarint(&dict, tags[i].text_ctx);
        buf_write_uvarint(&dict, tags[i].first_slot_ctx);
        free(tags[i].tmpl);
    }
    free(tags);

    tx_out_init(out, TX_XML_SPLIT);
    buf_write_uvarint(&out->meta, n_ctx);
    for (size_t i = 0; i < n_ctx; i++) {
        buf_write_uvarint(&out->meta, ctx_lens[i].len);
        buf_write_uvarint(&out->meta, ctx_vals[i].len);
        if (ctx_lens[i].len > 0) buf_append(&all_lens, ctx_lens[i].data, ctx_lens[i].len);
        if (ctx_vals[i].len > 0) buf_append(&all_vals, ctx_vals[i].data, ctx_vals[i].len);
        buf_free(&ctx_vals[i]);
        buf_free(&ctx_lens[i]);
    }
    free(ctx_vals);
    free(ctx_lens);

    tx_out_add_stream(out, SCLASS_SKELETON, &dict);
    tx_out_add_stream(out, SCLASS_COLUMN_SMALL_IDS, &ops);
    tx_out_add_stream(out, SCLASS_COLUMN_NUMERIC, &all_lens);
    tx_out_add_stream(out, SCLASS_XML_MARKUP, &all_vals);
    return true;
}

bool tx_xml_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 4) return false;
    size_t mpos = 0;
    uint64_t n_ctx = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &n_ctx) || n_ctx == 0 || n_ctx > 4096) return false;

    const uint8_t *dict = streams[0].data;
    size_t dlen = streams[0].len, dpos = 0;
    uint64_t n_tags = 0;
    if (!buf_read_uvarint(dict, dlen, &dpos, &n_tags) || n_tags > 8192) return false;

    const uint8_t **tptrs = (const uint8_t **)malloc((size_t)n_tags * sizeof(uint8_t *));
    size_t *tlens = (size_t *)malloc((size_t)n_tags * sizeof(size_t));
    uint32_t *t_tctx = (uint32_t *)malloc((size_t)n_tags * sizeof(uint32_t));
    uint32_t *t_sctx = (uint32_t *)malloc((size_t)n_tags * sizeof(uint32_t));

    for (uint64_t i = 0; i < n_tags; i++) {
        uint64_t tl = 0, tc = 0, sc = 0;
        if (!buf_read_uvarint(dict, dlen, &dpos, &tl) || dpos + tl > dlen) {
            free(tptrs); free(tlens); free(t_tctx); free(t_sctx); return false;
        }
        tptrs[i] = dict + dpos; tlens[i] = (size_t)tl; dpos += (size_t)tl;
        if (!buf_read_uvarint(dict, dlen, &dpos, &tc) || !buf_read_uvarint(dict, dlen, &dpos, &sc)) {
            free(tptrs); free(tlens); free(t_tctx); free(t_sctx); return false;
        }
        t_tctx[i] = (uint32_t)tc;
        t_sctx[i] = (uint32_t)sc;
    }

    size_t *l_off = (size_t *)malloc((size_t)n_ctx * sizeof(size_t));
    size_t *l_end = (size_t *)malloc((size_t)n_ctx * sizeof(size_t));
    size_t *v_off = (size_t *)malloc((size_t)n_ctx * sizeof(size_t));
    size_t *v_end = (size_t *)malloc((size_t)n_ctx * sizeof(size_t));

    size_t lo = 0, vo = 0;
    bool ok = true;
    for (uint64_t i = 0; i < n_ctx; i++) {
        uint64_t ll = 0, vl = 0;
        if (!buf_read_uvarint(meta, mlen, &mpos, &ll) || !buf_read_uvarint(meta, mlen, &mpos, &vl)) {
            ok = false; break;
        }
        l_off[i] = lo; lo += (size_t)ll; l_end[i] = lo;
        v_off[i] = vo; vo += (size_t)vl; v_end[i] = vo;
    }
    if (!ok || lo != streams[2].len || vo != streams[3].len) {
        free(tptrs); free(tlens); free(t_tctx); free(t_sctx);
        free(l_off); free(l_end); free(v_off); free(v_end);
        return false;
    }

    const uint8_t *ops = streams[1].data; size_t olen = streams[1].len, opos = 0;
    const uint8_t *lens_d = streams[2].data;
    const uint8_t *vals_d = streams[3].data;

    uint32_t cur_ctx = 0;
    while (opos < olen) {
        uint64_t op = 0;
        if (!buf_read_uvarint(ops, olen, &opos, &op)) { ok = false; break; }
        if (op == 0) {
            uint64_t tlen = 0;
            if (cur_ctx >= n_ctx ||
                !buf_read_uvarint(lens_d, l_end[cur_ctx], &l_off[cur_ctx], &tlen) ||
                v_off[cur_ctx] + tlen > v_end[cur_ctx]) { ok = false; break; }
            buf_append(out, vals_d + v_off[cur_ctx], (size_t)tlen);
            v_off[cur_ctx] += (size_t)tlen;
        } else {
            uint64_t tid = op - 1;
            if (tid >= n_tags) { ok = false; break; }
            const uint8_t *tp = tptrs[tid];
            size_t tl = tlens[tid];
            uint32_t slot_idx = 0;
            for (size_t k = 0; k < tl; k++) {
                if (tp[k] == 0) {
                    uint32_t sc = t_sctx[tid] ? (t_sctx[tid] + slot_idx) : 0;
                    slot_idx++;
                    uint64_t al = 0;
                    if (sc >= n_ctx ||
                        !buf_read_uvarint(lens_d, l_end[sc], &l_off[sc], &al) ||
                        v_off[sc] + al > v_end[sc]) { ok = false; break; }
                    if (al > 0) {
                        buf_append(out, vals_d + v_off[sc], (size_t)al);
                        v_off[sc] += (size_t)al;
                    }
                } else {
                    buf_push(out, tp[k]);
                }
            }
            if (!ok) break;
            cur_ctx = t_tctx[tid];
        }
    }

    free(tptrs); free(tlens); free(t_tctx); free(t_sctx);
    free(l_off); free(l_end); free(v_off); free(v_end);
    return ok;
}
