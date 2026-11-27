#include "kram.h"

/* ============================================================================
 * KRAM Pure C Binary Manifest Codec
 * ============================================================================ */

static void free_tx_node(kram_tx_node_t *n) {
    if (!n) return;
    buf_free(&n->meta);
    for (size_t i = 0; i < n->n_streams; i++) {
        free(n->streams[i].chunk_ids);
    }
    free(n->streams);
    for (size_t i = 0; i < n->n_children; i++) {
        free_tx_node(&n->children[i]);
    }
    free(n->children);
    memset(n, 0, sizeof(*n));
}

void manifest_free(kram_manifest_t *m) {
    if (!m) return;
    for (size_t i = 0; i < m->n_files; i++) {
        free(m->files[i].path);
        free_tx_node(&m->files[i].root);
    }
    free(m->files);
    free(m->chunks);
    for (size_t i = 0; i < m->n_buckets; i++) {
        buf_free(&m->buckets[i].codec_meta);
    }
    free(m->buckets);
    memset(m, 0, sizeof(*m));
}

static void encode_tx_node(const kram_tx_node_t *n, kram_buf_t *out) {
    buf_push(out, (uint8_t)n->kind);
    buf_write_uvarint(out, n->meta.len);
    if (n->meta.len > 0) buf_append(out, n->meta.data, n->meta.len);

    buf_write_uvarint(out, n->n_streams);
    for (size_t i = 0; i < n->n_streams; i++) {
        const kram_stream_recipe_t *s = &n->streams[i];
        buf_push(out, (uint8_t)s->sclass);
        buf_write_uvarint(out, s->raw_len);
        buf_write_uvarint(out, s->n_chunks);
        uint32_t prev = 0;
        for (size_t j = 0; j < s->n_chunks; j++) {
            int64_t delta = (int64_t)s->chunk_ids[j] - (int64_t)prev;
            buf_write_ivarint(out, delta);
            prev = s->chunk_ids[j];
        }
    }

    buf_write_uvarint(out, n->n_children);
    for (size_t i = 0; i < n->n_children; i++) {
        encode_tx_node(&n->children[i], out);
    }
}

static bool decode_tx_node(const uint8_t *data, size_t len, size_t *pos, kram_tx_node_t *out) {
    memset(out, 0, sizeof(*out));
    if (*pos >= len) return false;
    uint8_t k = data[(*pos)++];
    if (k >= TX_COUNT) return false;
    out->kind = (kram_tx_kind_t)k;

    uint64_t mlen = 0;
    if (!buf_read_uvarint(data, len, pos, &mlen) || *pos + mlen > len) return false;
    buf_init(&out->meta);
    if (mlen > 0) {
        buf_append(&out->meta, data + *pos, (size_t)mlen);
        *pos += (size_t)mlen;
    }

    uint64_t ns = 0;
    if (!buf_read_uvarint(data, len, pos, &ns)) return false;
    out->n_streams = (size_t)ns;
    if (ns > 0) {
        out->streams = (kram_stream_recipe_t *)calloc((size_t)ns, sizeof(kram_stream_recipe_t));
        if (!out->streams) return false;
        for (size_t i = 0; i < (size_t)ns; i++) {
            if (*pos >= len) return false;
            uint8_t sc = data[(*pos)++];
            if (sc >= SCLASS_COUNT) return false;
            out->streams[i].sclass = (kram_sclass_t)sc;
            uint64_t rlen = 0, nc = 0;
            if (!buf_read_uvarint(data, len, pos, &rlen)) return false;
            if (!buf_read_uvarint(data, len, pos, &nc)) return false;
            out->streams[i].raw_len = rlen;
            out->streams[i].n_chunks = (size_t)nc;
            if (nc > 0) {
                out->streams[i].chunk_ids = (uint32_t *)malloc((size_t)nc * sizeof(uint32_t));
                if (!out->streams[i].chunk_ids) return false;
                uint32_t prev = 0;
                for (size_t j = 0; j < (size_t)nc; j++) {
                    int64_t d = 0;
                    if (!buf_read_ivarint(data, len, pos, &d)) return false;
                    uint32_t cid = (uint32_t)((int64_t)prev + d);
                    out->streams[i].chunk_ids[j] = cid;
                    prev = cid;
                }
            }
        }
    }

    uint64_t nch = 0;
    if (!buf_read_uvarint(data, len, pos, &nch)) return false;
    out->n_children = (size_t)nch;
    if (nch > 0) {
        out->children = (kram_tx_node_t *)calloc((size_t)nch, sizeof(kram_tx_node_t));
        if (!out->children) return false;
        for (size_t i = 0; i < (size_t)nch; i++) {
            if (!decode_tx_node(data, len, pos, &out->children[i])) return false;
        }
    }
    return true;
}

void manifest_encode(const kram_manifest_t *m, kram_buf_t *out) {
    buf_append_u16le(out, m->version);
    buf_push(out, (uint8_t)m->mode);
    buf_write_uvarint(out, m->total_raw_bytes);
    buf_write_uvarint(out, m->total_dedup_saved);

    buf_write_uvarint(out, m->n_buckets);
    for (size_t i = 0; i < m->n_buckets; i++) {
        const kram_bucket_rec_t *b = &m->buckets[i];
        buf_append_u16le(out, b->id);
        buf_push(out, (uint8_t)b->sclass);
        buf_push(out, (uint8_t)b->codec);
        buf_write_uvarint(out, b->raw_size);
        buf_write_uvarint(out, b->compressed_size);
        buf_write_uvarint(out, b->payload_offset);
        buf_write_uvarint(out, b->codec_meta.len);
        if (b->codec_meta.len > 0) buf_append(out, b->codec_meta.data, b->codec_meta.len);
    }

    buf_write_uvarint(out, m->n_chunks);
    /* Delta-encode chunk offsets per bucket for super-tight manifest! */
    for (size_t i = 0; i < m->n_chunks; i++) {
        buf_append_u16le(out, m->chunks[i].bucket_id);
        buf_write_uvarint(out, m->chunks[i].offset_in_bucket);
        buf_write_uvarint(out, m->chunks[i].len);
    }

    buf_write_uvarint(out, m->n_files);
    for (size_t i = 0; i < m->n_files; i++) {
        const kram_file_entry_t *f = &m->files[i];
        size_t plen = strlen(f->path);
        buf_write_uvarint(out, plen);
        buf_append(out, f->path, plen);
        buf_write_uvarint(out, f->raw_size);
        buf_append(out, f->blake3, 32);
        encode_tx_node(&f->root, out);
    }
}

bool manifest_decode(const uint8_t *data, size_t len, kram_manifest_t *out) {
    memset(out, 0, sizeof(*out));
    size_t pos = 0;
    if (pos + 3 > len) return false;
    out->version = rd_u16le(data + pos); pos += 2;
    out->mode = (kram_mode_t)data[pos++];
    if (!buf_read_uvarint(data, len, &pos, &out->total_raw_bytes)) goto fail;
    if (!buf_read_uvarint(data, len, &pos, &out->total_dedup_saved)) goto fail;

    uint64_t nb = 0;
    if (!buf_read_uvarint(data, len, &pos, &nb)) goto fail;
    out->n_buckets = (size_t)nb;
    if (nb > 0) {
        out->buckets = (kram_bucket_rec_t *)calloc((size_t)nb, sizeof(kram_bucket_rec_t));
        if (!out->buckets) goto fail;
        for (size_t i = 0; i < (size_t)nb; i++) {
            kram_bucket_rec_t *b = &out->buckets[i];
            if (pos + 4 > len) goto fail;
            b->id = rd_u16le(data + pos); pos += 2;
            b->sclass = (kram_sclass_t)data[pos++];
            b->codec  = (kram_codec_t)data[pos++];
            if (!buf_read_uvarint(data, len, &pos, &b->raw_size)) goto fail;
            if (!buf_read_uvarint(data, len, &pos, &b->compressed_size)) goto fail;
            if (!buf_read_uvarint(data, len, &pos, &b->payload_offset)) goto fail;
            uint64_t mlen = 0;
            if (!buf_read_uvarint(data, len, &pos, &mlen) || pos + mlen > len) goto fail;
            buf_init(&b->codec_meta);
            if (mlen > 0) {
                buf_append(&b->codec_meta, data + pos, (size_t)mlen);
                pos += (size_t)mlen;
            }
        }
    }

    uint64_t nc = 0;
    if (!buf_read_uvarint(data, len, &pos, &nc)) goto fail;
    out->n_chunks = (size_t)nc;
    if (nc > 0) {
        out->chunks = (kram_chunk_rec_t *)calloc((size_t)nc, sizeof(kram_chunk_rec_t));
        if (!out->chunks) goto fail;
        for (size_t i = 0; i < (size_t)nc; i++) {
            if (pos + 2 > len) goto fail;
            out->chunks[i].bucket_id = rd_u16le(data + pos); pos += 2;
            uint64_t off = 0, clen = 0;
            if (!buf_read_uvarint(data, len, &pos, &off)) goto fail;
            if (!buf_read_uvarint(data, len, &pos, &clen)) goto fail;
            out->chunks[i].offset_in_bucket = off;
            out->chunks[i].len = (uint32_t)clen;
        }
    }

    uint64_t nf = 0;
    if (!buf_read_uvarint(data, len, &pos, &nf)) goto fail;
    out->n_files = (size_t)nf;
    if (nf > 0) {
        out->files = (kram_file_entry_t *)calloc((size_t)nf, sizeof(kram_file_entry_t));
        if (!out->files) goto fail;
        for (size_t i = 0; i < (size_t)nf; i++) {
            kram_file_entry_t *f = &out->files[i];
            uint64_t plen = 0;
            if (!buf_read_uvarint(data, len, &pos, &plen) || pos + plen + 32 > len) goto fail;
            f->path = (char *)malloc((size_t)plen + 1);
            if (!f->path) goto fail;
            memcpy(f->path, data + pos, (size_t)plen);
            f->path[plen] = '\0';
            pos += (size_t)plen;
            if (!buf_read_uvarint(data, len, &pos, &f->raw_size)) goto fail;
            if (pos + 32 > len) goto fail;
            memcpy(f->blake3, data + pos, 32);
            pos += 32;
            if (!decode_tx_node(data, len, &pos, &f->root)) goto fail;
        }
    }
    return true;

fail:
    manifest_free(out);
    return false;
}
