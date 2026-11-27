#include "kram.h"
#include "zlib.h"

/* ============================================================================
 * KRAM Pure C Exact Deflate Unwrapper + ZIP / GZIP / PDF Container Transforms
 *
 * Uses official pure C zlib (`vendor/lib/zlib.lib`) to test exact parameter
 * matches -> ZERO correction bytes for standard zlib/Python/Java/DOCX/XLSX/
 * GZIP/PDF Deflate streams!
 * ============================================================================ */

static bool raw_inflate(const uint8_t *comp, size_t comp_len, kram_buf_t *out_plain, size_t *out_consumed) {
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -15) != Z_OK) return false;

    zs.next_in = (Bytef *)comp;
    zs.avail_in = (uInt)(comp_len > 0xFFFFFFFFu ? 0xFFFFFFFFu : comp_len);
    size_t in_off = zs.avail_in;

    uint8_t tmp[65536];
    int ret = Z_OK;
    while (ret != Z_STREAM_END) {
        if (zs.avail_in == 0 && in_off < comp_len) {
            size_t rem = comp_len - in_off;
            uInt chunk = (uInt)(rem > 0xFFFFFFFFu ? 0xFFFFFFFFu : rem);
            zs.next_in = (Bytef *)(comp + in_off);
            zs.avail_in = chunk;
            in_off += chunk;
        }
        zs.next_out = tmp;
        zs.avail_out = sizeof(tmp);
        ret = inflate(&zs, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&zs);
            return false;
        }
        size_t have = sizeof(tmp) - zs.avail_out;
        if (have > 0) buf_append(out_plain, tmp, have);
        if (ret == Z_OK && zs.avail_in == 0 && in_off >= comp_len && have == 0) {
            inflateEnd(&zs);
            return false;
        }
    }
    if (out_consumed) *out_consumed = (size_t)zs.total_in;
    inflateEnd(&zs);
    return true;
}

static bool raw_deflate_with(const uint8_t *plain, size_t plain_len, int level, int mem_level, int strategy, kram_buf_t *out_comp) {
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, level, Z_DEFLATED, -15, mem_level, strategy) != Z_OK) return false;

    zs.next_in = (Bytef *)plain;
    size_t in_off = 0;

    uint8_t tmp[65536];
    int ret = Z_OK;
    while (ret != Z_STREAM_END) {
        if (zs.avail_in == 0 && in_off < plain_len) {
            size_t rem = plain_len - in_off;
            uInt chunk = (uInt)(rem > 0x7FFFFFFFu ? 0x7FFFFFFFu : rem);
            zs.next_in = (Bytef *)(plain + in_off);
            zs.avail_in = chunk;
            in_off += chunk;
        }
        zs.next_out = tmp;
        zs.avail_out = sizeof(tmp);
        int flush = (in_off >= plain_len) ? Z_FINISH : Z_NO_FLUSH;
        ret = deflate(&zs, flush);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            deflateEnd(&zs);
            return false;
        }
        size_t have = sizeof(tmp) - zs.avail_out;
        if (have > 0) buf_append(out_comp, tmp, have);
    }
    deflateEnd(&zs);
    return true;
}

typedef struct {
    int level;
    int mem_level;
    int strategy;
} deflate_recipe_t;

static const deflate_recipe_t k_recipes[] = {
    { 6, 8, Z_DEFAULT_STRATEGY },
    { 9, 8, Z_DEFAULT_STRATEGY },
    { 1, 8, Z_DEFAULT_STRATEGY },
    { 2, 8, Z_DEFAULT_STRATEGY },
    { 3, 8, Z_DEFAULT_STRATEGY },
    { 4, 8, Z_DEFAULT_STRATEGY },
    { 5, 8, Z_DEFAULT_STRATEGY },
    { 7, 8, Z_DEFAULT_STRATEGY },
    { 8, 8, Z_DEFAULT_STRATEGY },
    { 6, 9, Z_DEFAULT_STRATEGY },
    { 9, 9, Z_DEFAULT_STRATEGY },
    { 6, 8, Z_FILTERED },
    { 9, 8, Z_FILTERED },
    { 6, 8, Z_RLE },
    { 6, 8, Z_HUFFMAN_ONLY },
    { 0, 8, Z_DEFAULT_STRATEGY },
};

bool deflate_try_unwrap(const uint8_t *comp, size_t comp_len, kram_buf_t *out_plain, kram_buf_t *out_corr) {
    if (comp_len == 0) return false;
    kram_buf_t plain;
    buf_init_cap(&plain, comp_len * 3);
    size_t consumed = 0;
    if (!raw_inflate(comp, comp_len, &plain, &consumed) || consumed != comp_len) {
        buf_free(&plain);
        return false;
    }

    kram_buf_t test;
    buf_init_cap(&test, comp_len + 64);
    size_t n_rec = sizeof(k_recipes) / sizeof(k_recipes[0]);
    for (size_t i = 0; i < n_rec; i++) {
        test.len = 0;
        if (raw_deflate_with(plain.data, plain.len, k_recipes[i].level, k_recipes[i].mem_level, k_recipes[i].strategy, &test)) {
            if (test.len == comp_len && memcmp(test.data, comp, comp_len) == 0) {
                /* 100% BIT-EXACT 3-BYTE RECIPE (0 bytes of correction!) */
                buf_push(out_corr, 1); /* tag 1 = exact zlib recipe */
                buf_push(out_corr, (uint8_t)k_recipes[i].level);
                buf_push(out_corr, (uint8_t)((k_recipes[i].mem_level << 4) | (k_recipes[i].strategy & 0x0F)));
                *out_plain = plain;
                buf_free(&test);
                return true;
            }
        }
    }
    buf_free(&test);
    buf_free(&plain);
    return false;
}

bool deflate_recreate(const uint8_t *plain, size_t plain_len, const uint8_t *corr, size_t corr_len, kram_buf_t *out_comp) {
    if (corr_len != 3 || corr[0] != 1) return false;
    int level = (int)corr[1];
    int mem_level = (int)((corr[2] >> 4) & 0x0F);
    int strategy = (int)(corr[2] & 0x0F);
    return raw_deflate_with(plain, plain_len, level, mem_level, strategy, out_comp);
}

/* ============================================================================
 * ZIP / DOCX / XLSX / JAR / EPUB Unwrapper (100% Bit-Exact)
 * ============================================================================ */
typedef struct {
    size_t comp_off;
    size_t comp_len;
    char *name;
    kram_buf_t plain;
    kram_buf_t corr;
    bool unwrapped;
} zip_entry_span_t;

bool tx_zip_forward(const uint8_t *data, size_t len, int depth, kram_tx_out_t *out) {
    if (len < 30 || memcmp(data, "PK\x03\x04", 4) != 0) return false;

    /* Find End of Central Directory (PK\x05\x06) scanning backwards */
    size_t eocd_pos = (size_t)-1;
    size_t min_eocd = len > 65557 ? len - 65557 : 0;
    for (size_t p = len - 22; ; p--) {
        if (memcmp(data + p, "PK\x05\x06", 4) == 0) {
            uint16_t comment_len = rd_u16le(data + p + 20);
            if (p + 22 + comment_len == len) {
                eocd_pos = p;
                break;
            }
        }
        if (p == min_eocd) break;
    }
    if (eocd_pos == (size_t)-1) return false;

    uint16_t cd_count = rd_u16le(data + eocd_pos + 10);
    uint32_t cd_size  = rd_u32le(data + eocd_pos + 12);
    uint32_t cd_off   = rd_u32le(data + eocd_pos + 16);
    if ((uint64_t)cd_off + cd_size > eocd_pos || cd_count == 0) return false;

    /* Parse Central Directory entries to get exact compressed offsets & sizes */
    zip_entry_span_t *spans = (zip_entry_span_t *)calloc(cd_count, sizeof(zip_entry_span_t));
    size_t n_spans = 0;
    size_t cpos = cd_off;
    for (uint16_t i = 0; i < cd_count && cpos + 46 <= cd_off + cd_size; i++) {
        if (memcmp(data + cpos, "PK\x01\x02", 4) != 0) { free(spans); return false; }
        uint16_t method  = rd_u16le(data + cpos + 10);
        uint32_t csize   = rd_u32le(data + cpos + 20);
        uint16_t nlen    = rd_u16le(data + cpos + 28);
        uint16_t elen    = rd_u16le(data + cpos + 30);
        uint16_t clen    = rd_u16le(data + cpos + 32);
        uint32_t lh_off  = rd_u32le(data + cpos + 42);
        if (cpos + 46 + nlen + elen + clen > cd_off + cd_size) { free(spans); return false; }

        if (method == 8 && csize > 0 && csize != 0xFFFFFFFFu && lh_off != 0xFFFFFFFFu &&
            (uint64_t)lh_off + 30 <= len && memcmp(data + lh_off, "PK\x03\x04", 4) == 0) {
            uint16_t lh_nlen = rd_u16le(data + lh_off + 26);
            uint16_t lh_elen = rd_u16le(data + lh_off + 28);
            size_t data_off = (size_t)lh_off + 30 + lh_nlen + lh_elen;
            if (data_off + csize <= cd_off) {
                spans[n_spans].comp_off = data_off;
                spans[n_spans].comp_len = csize;
                spans[n_spans].name = (char *)malloc(nlen + 1);
                memcpy(spans[n_spans].name, data + cpos + 46, nlen);
                spans[n_spans].name[nlen] = '\0';
                n_spans++;
            }
        }
        cpos += 46 + nlen + elen + clen;
    }

    if (n_spans == 0) { free(spans); return false; }

    /* Sort spans by comp_off and verify non-overlapping */
    for (size_t i = 1; i < n_spans; i++) {
        zip_entry_span_t key = spans[i];
        size_t j = i;
        while (j > 0 && spans[j - 1].comp_off > key.comp_off) {
            spans[j] = spans[j - 1];
            j--;
        }
        spans[j] = key;
    }

    size_t unwrapped_cnt = 0;
    size_t prev_end = 0;
    for (size_t i = 0; i < n_spans; i++) {
        if (spans[i].comp_off < prev_end) continue;
        buf_init(&spans[i].plain);
        buf_init(&spans[i].corr);
        if (deflate_try_unwrap(data + spans[i].comp_off, spans[i].comp_len, &spans[i].plain, &spans[i].corr)) {
            spans[i].unwrapped = true;
            unwrapped_cnt++;
            prev_end = spans[i].comp_off + spans[i].comp_len;
        }
    }

    if (unwrapped_cnt == 0) {
        for (size_t i = 0; i < n_spans; i++) {
            free(spans[i].name);
            buf_free(&spans[i].plain);
            buf_free(&spans[i].corr);
        }
        free(spans);
        return false;
    }

    tx_out_init(out, TX_ZIP_DEFLATE);
    kram_buf_t skel, corr_all;
    buf_init_cap(&skel, len / 4 + 256);
    buf_init_cap(&corr_all, unwrapped_cnt * 4);

    buf_write_uvarint(&out->meta, unwrapped_cnt);
    size_t cursor = 0;
    for (size_t i = 0; i < n_spans; i++) {
        if (!spans[i].unwrapped) continue;
        size_t gap = spans[i].comp_off - cursor;
        buf_write_uvarint(&out->meta, gap);
        buf_write_uvarint(&out->meta, spans[i].corr.len);
        if (gap > 0) buf_append(&skel, data + cursor, gap);
        buf_append(&corr_all, spans[i].corr.data, spans[i].corr.len);

        /* Recursively transform the inner file (e.g. XML inside DOCX/XLSX!) */
        kram_tx_out_t child;
        tx_forward(spans[i].name, spans[i].plain.data, spans[i].plain.len, depth + 1, &child);
        tx_out_add_child(out, &child);

        cursor = spans[i].comp_off + spans[i].comp_len;
    }
    size_t tail = len - cursor;
    buf_write_uvarint(&out->meta, tail);
    if (tail > 0) buf_append(&skel, data + cursor, tail);

    tx_out_add_stream(out, SCLASS_SKELETON, &skel);
    tx_out_add_stream(out, SCLASS_PREFLATE_CORR, &corr_all);

    for (size_t i = 0; i < n_spans; i++) {
        free(spans[i].name);
        buf_free(&spans[i].plain);
        buf_free(&spans[i].corr);
    }
    free(spans);
    return true;
}

bool tx_zip_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns,
                    const kram_buf_t *children, size_t nc, kram_buf_t *out) {
    if (ns != 2) return false;
    size_t mpos = 0;
    uint64_t count = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &count) || count != nc) return false;

    const uint8_t *skel = streams[0].data;
    size_t slen = streams[0].len;
    const uint8_t *corr = streams[1].data;
    size_t clen = streams[1].len;
    size_t spos = 0, cpos = 0;

    for (uint64_t i = 0; i < count; i++) {
        uint64_t gap = 0, cl = 0;
        if (!buf_read_uvarint(meta, mlen, &mpos, &gap)) return false;
        if (!buf_read_uvarint(meta, mlen, &mpos, &cl)) return false;
        if (spos + gap > slen || cpos + cl > clen) return false;
        if (gap > 0) { buf_append(out, skel + spos, (size_t)gap); spos += (size_t)gap; }
        if (!deflate_recreate(children[i].data, children[i].len, corr + cpos, (size_t)cl, out)) return false;
        cpos += (size_t)cl;
    }
    uint64_t tail = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &tail) || spos + tail > slen) return false;
    if (tail > 0) { buf_append(out, skel + spos, (size_t)tail); spos += (size_t)tail; }
    return (spos == slen && cpos == clen);
}

/* ============================================================================
 * GZIP (.gz) Unwrapper (100% Bit-Exact + Recursive Inner Transform!)
 * ============================================================================ */
bool tx_gzip_forward(const char *path, const uint8_t *data, size_t len, int depth, kram_tx_out_t *out) {
    if (len < 18 || data[0] != 0x1F || data[1] != 0x8B || data[2] != 0x08) return false;
    uint8_t flg = data[3];
    size_t pos = 10;
    if (flg & 0x04) { /* FEXTRA */
        if (pos + 2 > len) return false;
        uint16_t xlen = rd_u16le(data + pos);
        pos += 2 + xlen;
    }
    char fname_buf[256] = {0};
    if (flg & 0x08) { /* FNAME */
        size_t s = pos;
        while (pos < len && data[pos] != 0) pos++;
        if (pos >= len) return false;
        size_t fl = pos - s;
        if (fl > 0 && fl < sizeof(fname_buf)) memcpy(fname_buf, data + s, fl);
        pos++;
    }
    if (flg & 0x10) { /* FCOMMENT */
        while (pos < len && data[pos] != 0) pos++;
        if (pos >= len) return false;
        pos++;
    }
    if (flg & 0x02) pos += 2; /* FHCRC */
    if (pos + 8 >= len) return false;

    size_t comp_off = pos;
    size_t comp_len = len - 8 - comp_off;

    kram_buf_t plain, corr;
    buf_init(&plain);
    buf_init(&corr);
    if (!deflate_try_unwrap(data + comp_off, comp_len, &plain, &corr)) {
        buf_free(&plain);
        buf_free(&corr);
        return false;
    }

    /* Infer inner filename (strip .gz from path if FNAME empty) */
    char inner_name[512];
    if (fname_buf[0]) {
        snprintf(inner_name, sizeof(inner_name), "%s", fname_buf);
    } else {
        snprintf(inner_name, sizeof(inner_name), "%s", path ? path : "inner");
        size_t nl = strlen(inner_name);
        if (nl > 3 && _stricmp(inner_name + nl - 3, ".gz") == 0) inner_name[nl - 3] = '\0';
    }

    tx_out_init(out, TX_GZIP_DEFLATE);
    buf_write_uvarint(&out->meta, comp_off); /* header len */
    kram_buf_t skel;
    buf_init_cap(&skel, comp_off + 8);
    buf_append(&skel, data, comp_off);
    buf_append(&skel, data + len - 8, 8); /* 8-byte GZIP trailer */

    tx_out_add_stream(out, SCLASS_SKELETON, &skel);
    tx_out_add_stream(out, SCLASS_PREFLATE_CORR, &corr);

    kram_tx_out_t child;
    tx_forward(inner_name, plain.data, plain.len, depth + 1, &child);
    tx_out_add_child(out, &child);
    buf_free(&plain);
    return true;
}

bool tx_gzip_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns,
                     const kram_buf_t *children, size_t nc, kram_buf_t *out) {
    if (ns != 2 || nc != 1) return false;
    size_t mpos = 0;
    uint64_t hdr_len = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &hdr_len)) return false;
    if (streams[0].len != hdr_len + 8) return false;

    buf_append(out, streams[0].data, (size_t)hdr_len);
    if (!deflate_recreate(children[0].data, children[0].len, streams[1].data, streams[1].len, out)) return false;
    buf_append(out, streams[0].data + hdr_len, 8);
    return true;
}

/* ============================================================================
 * PDF /FlateDecode Unwrapper (100% Bit-Exact)
 * ============================================================================ */
typedef struct {
    size_t comp_off;
    size_t comp_len;
    kram_buf_t plain;
    kram_buf_t corr;
} pdf_span_t;

bool tx_pdf_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    if (len < 32 || memcmp(data, "%PDF-", 5) != 0) return false;

    pdf_span_t *spans = NULL;
    size_t n_spans = 0, cap_spans = 0;

    size_t pos = 0;
    while (pos + 16 < len) {
        /* Find "stream" keyword */
        const uint8_t *hit = (const uint8_t *)memchr(data + pos, 's', len - pos - 15);
        if (!hit) break;
        size_t p = (size_t)(hit - data);
        if (memcmp(data + p, "stream", 6) != 0) { pos = p + 1; continue; }
        /* Avoid matching "endstream" */
        if (p >= 3 && memcmp(data + p - 3, "end", 3) == 0) { pos = p + 6; continue; }

        size_t sdata = p + 6;
        if (sdata < len && data[sdata] == '\r' && sdata + 1 < len && data[sdata + 1] == '\n') sdata += 2;
        else if (sdata < len && data[sdata] == '\n') sdata += 1;
        else { pos = p + 6; continue; }

        /* Find matching "endstream" */
        size_t epos = sdata;
        bool found_end = false;
        while (epos + 9 <= len) {
            const uint8_t *eh = (const uint8_t *)memchr(data + epos, 'e', len - epos - 8);
            if (!eh) break;
            size_t ep = (size_t)(eh - data);
            if (memcmp(data + ep, "endstream", 9) == 0) {
                epos = ep;
                found_end = true;
                break;
            }
            epos = ep + 1;
        }
        if (!found_end) break;

        /* Trim optional trailing \r\n or \n before endstream */
        size_t send = epos;
        if (send > sdata && data[send - 1] == '\n') {
            send--;
            if (send > sdata && data[send - 1] == '\r') send--;
        }

        /* Check zlib 2-byte header (RFC 1950: CM=8, CINFO<=7, (cmf*256+flg)%31 == 0, FDICT==0) */
        if (send >= sdata + 8) {
            uint8_t cmf = data[sdata];
            uint8_t flg = data[sdata + 1];
            if ((cmf & 0x0F) == 8 && (cmf >> 4) <= 7 && (flg & 0x20) == 0 &&
                (((uint32_t)cmf * 256u + flg) % 31u) == 0) {
                size_t raw_off = sdata + 2;
                size_t raw_len = send - sdata - 6; /* exclude 2-byte zlib hdr + 4-byte adler32 */
                kram_buf_t plain, corr;
                buf_init(&plain);
                buf_init(&corr);
                if (deflate_try_unwrap(data + raw_off, raw_len, &plain, &corr)) {
                    if (n_spans == cap_spans) {
                        cap_spans = cap_spans ? cap_spans * 2 : 16;
                        spans = (pdf_span_t *)realloc(spans, cap_spans * sizeof(pdf_span_t));
                    }
                    spans[n_spans].comp_off = raw_off;
                    spans[n_spans].comp_len = raw_len;
                    spans[n_spans].plain = plain;
                    spans[n_spans].corr = corr;
                    n_spans++;
                } else {
                    buf_free(&plain);
                    buf_free(&corr);
                }
            }
        }
        pos = epos + 9;
    }

    if (n_spans == 0) { free(spans); return false; }

    tx_out_init(out, TX_PDF_FLATE);
    kram_buf_t skel, plain_all, corr_all;
    buf_init_cap(&skel, len / 2 + 256);
    buf_init_cap(&plain_all, len);
    buf_init_cap(&corr_all, n_spans * 4);

    buf_write_uvarint(&out->meta, n_spans);
    size_t cursor = 0;
    for (size_t i = 0; i < n_spans; i++) {
        size_t gap = spans[i].comp_off - cursor;
        buf_write_uvarint(&out->meta, gap);
        buf_write_uvarint(&out->meta, spans[i].plain.len);
        buf_write_uvarint(&out->meta, spans[i].corr.len);
        if (gap > 0) buf_append(&skel, data + cursor, gap);
        buf_append(&plain_all, spans[i].plain.data, spans[i].plain.len);
        buf_append(&corr_all, spans[i].corr.data, spans[i].corr.len);
        cursor = spans[i].comp_off + spans[i].comp_len;
        buf_free(&spans[i].plain);
        buf_free(&spans[i].corr);
    }
    free(spans);

    size_t tail = len - cursor;
    buf_write_uvarint(&out->meta, tail);
    if (tail > 0) buf_append(&skel, data + cursor, tail);

    tx_out_add_stream(out, SCLASS_SKELETON, &skel);
    tx_out_add_stream(out, SCLASS_TEXT_PROSE, &plain_all);
    tx_out_add_stream(out, SCLASS_PREFLATE_CORR, &corr_all);
    return true;
}

bool tx_pdf_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 3) return false;
    size_t mpos = 0;
    uint64_t count = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &count)) return false;

    const uint8_t *skel  = streams[0].data; size_t slen = streams[0].len;
    const uint8_t *plain = streams[1].data; size_t plen = streams[1].len;
    const uint8_t *corr  = streams[2].data; size_t clen = streams[2].len;
    size_t spos = 0, ppos = 0, cpos = 0;

    for (uint64_t i = 0; i < count; i++) {
        uint64_t gap = 0, pl = 0, cl = 0;
        if (!buf_read_uvarint(meta, mlen, &mpos, &gap)) return false;
        if (!buf_read_uvarint(meta, mlen, &mpos, &pl))  return false;
        if (!buf_read_uvarint(meta, mlen, &mpos, &cl))  return false;
        if (spos + gap > slen || ppos + pl > plen || cpos + cl > clen) return false;
        if (gap > 0) { buf_append(out, skel + spos, (size_t)gap); spos += (size_t)gap; }
        if (!deflate_recreate(plain + ppos, (size_t)pl, corr + cpos, (size_t)cl, out)) return false;
        ppos += (size_t)pl;
        cpos += (size_t)cl;
    }
    uint64_t tail = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &tail) || spos + tail > slen) return false;
    if (tail > 0) { buf_append(out, skel + spos, (size_t)tail); spos += (size_t)tail; }
    return (spos == slen && ppos == plen && cpos == clen);
}
