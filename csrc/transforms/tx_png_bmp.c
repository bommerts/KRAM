#include "kram.h"

/* ============================================================================
 * KRAM Pure C Lossless PNG & BMP Pixel Transforms (Sub-Green + MED/LOCO-I)
 * ============================================================================ */

static inline uint8_t paeth_pred(int a, int b, int c) {
    int p = a + b - c;
    int pa = abs(p - a);
    int pb = abs(p - b);
    int pc = abs(p - c);
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    if (pb <= pc) return (uint8_t)b;
    return (uint8_t)c;
}

static inline uint8_t med_pred(int a, int b, int c) {
    int mn = a < b ? a : b;
    int mx = a > b ? a : b;
    if (c >= mx) return (uint8_t)mn;
    if (c <= mn) return (uint8_t)mx;
    return (uint8_t)(a + b - c);
}

static void med_encode_plane(const uint8_t *plane, uint32_t w, uint32_t h, kram_buf_t *out) {
    buf_reserve(out, (size_t)w * h);
    uint8_t *dst = out->data + out->len;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *row = plane + (size_t)y * w;
        const uint8_t *up  = (y > 0) ? (plane + (size_t)(y - 1) * w) : NULL;
        uint8_t *orow = dst + (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            int a = (x > 0) ? row[x - 1] : 0;
            int b = up ? up[x] : 0;
            int c = (x > 0 && up) ? up[x - 1] : 0;
            uint8_t pred = (y == 0) ? (uint8_t)a : ((x == 0) ? (uint8_t)b : med_pred(a, b, c));
            orow[x] = (uint8_t)(row[x] - pred);
        }
    }
    out->len += (size_t)w * h;
}

static void med_decode_plane(const uint8_t *res, uint32_t w, uint32_t h, uint8_t *plane) {
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *rrow = res + (size_t)y * w;
        uint8_t *row = plane + (size_t)y * w;
        const uint8_t *up = (y > 0) ? (plane + (size_t)(y - 1) * w) : NULL;
        for (uint32_t x = 0; x < w; x++) {
            int a = (x > 0) ? row[x - 1] : 0;
            int b = up ? up[x] : 0;
            int c = (x > 0 && up) ? up[x - 1] : 0;
            uint8_t pred = (y == 0) ? (uint8_t)a : ((x == 0) ? (uint8_t)b : med_pred(a, b, c));
            row[x] = (uint8_t)(rrow[x] + pred);
        }
    }
}

/* ============================================================================
 * PNG Unwrapper (Exact Deflate + Scanline Unfilter + Sub-Green + MED)
 * ============================================================================ */
bool tx_png_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    static const uint8_t sig[8] = { 0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A };
    if (len < 33 || memcmp(data, sig, 8) != 0) return false;

    uint32_t w = 0, h = 0;
    uint8_t bit_depth = 0, color_type = 0, interlace = 0;
    bool have_ihdr = false;

    kram_buf_t idat_cat, skel;
    buf_init(&idat_cat);
    buf_init_cap(&skel, 1024);

    typedef struct { uint32_t len; } idat_rec_t;
    idat_rec_t *idats = NULL;
    size_t n_idats = 0, cap_idats = 0;

    kram_buf_t meta_chunks;
    buf_init(&meta_chunks);

    /* Walk chunks: record non-IDAT verbatim in skel, and exact IDAT chunk sizes */
    size_t pos = 8;
    buf_append(&skel, data, 8);
    size_t total_chunks = 0;
    while (pos + 12 <= len) {
        uint32_t clen = rd_u32be(data + pos);
        const uint8_t *ctype = data + pos + 4;
        if ((uint64_t)pos + 12 + clen > len) {
            buf_free(&idat_cat); buf_free(&skel); buf_free(&meta_chunks); free(idats);
            return false;
        }
        if (memcmp(ctype, "IHDR", 4) == 0 && clen == 13) {
            w = rd_u32be(data + pos + 8);
            h = rd_u32be(data + pos + 12);
            bit_depth  = data[pos + 16];
            color_type = data[pos + 17];
            interlace  = data[pos + 20];
            have_ihdr = true;
        }
        if (memcmp(ctype, "IDAT", 4) == 0) {
            buf_push(&meta_chunks, 1); /* IDAT */
            buf_write_uvarint(&meta_chunks, clen);
            buf_append(&idat_cat, data + pos + 8, clen);
            /* Save original 4-byte CRC in skel so we never even need CRC recompute if exact! */
            buf_append(&skel, data + pos + 8 + clen, 4);
            if (n_idats == cap_idats) {
                cap_idats = cap_idats ? cap_idats * 2 : 16;
                idats = (idat_rec_t *)realloc(idats, cap_idats * sizeof(idat_rec_t));
            }
            idats[n_idats++].len = clen;
        } else {
            buf_push(&meta_chunks, 0); /* verbatim chunk */
            buf_write_uvarint(&meta_chunks, (uint64_t)clen + 12);
            buf_append(&skel, data + pos, (size_t)clen + 12);
        }
        total_chunks++;
        pos += (size_t)clen + 12;
    }
    free(idats);

    if (pos != len || !have_ihdr || n_idats == 0 || idat_cat.len < 8 ||
        bit_depth != 8 || interlace != 0 || w == 0 || h == 0 || w > 65535 || h > 65535) {
        buf_free(&idat_cat); buf_free(&skel); buf_free(&meta_chunks);
        return false;
    }

    int bpp = 0;
    if (color_type == 0) bpp = 1;
    else if (color_type == 2) bpp = 3;
    else if (color_type == 4) bpp = 2;
    else if (color_type == 6) bpp = 4;
    else {
        buf_free(&idat_cat); buf_free(&skel); buf_free(&meta_chunks);
        return false;
    }

    /* Strip 2-byte zlib header & 4-byte adler32 trailer */
    uint8_t zhdr[2] = { idat_cat.data[0], idat_cat.data[1] };
    uint8_t ztrl[4];
    memcpy(ztrl, idat_cat.data + idat_cat.len - 4, 4);

    kram_buf_t raw_scan, corr;
    buf_init(&raw_scan);
    buf_init(&corr);
    if (!deflate_try_unwrap(idat_cat.data + 2, idat_cat.len - 6, &raw_scan, &corr)) {
        buf_free(&idat_cat); buf_free(&skel); buf_free(&meta_chunks);
        buf_free(&raw_scan); buf_free(&corr);
        return false;
    }
    buf_free(&idat_cat);

    size_t stride = (size_t)w * bpp;
    size_t expected_raw = (size_t)h * (stride + 1);
    if (raw_scan.len != expected_raw) {
        buf_free(&skel); buf_free(&meta_chunks); buf_free(&raw_scan); buf_free(&corr);
        return false;
    }

    /* Unfilter PNG scanlines */
    uint8_t *pixels = (uint8_t *)malloc((size_t)h * stride);
    kram_buf_t filters;
    buf_init_cap(&filters, h);
    if (!pixels) {
        buf_free(&skel); buf_free(&meta_chunks); buf_free(&raw_scan); buf_free(&corr); buf_free(&filters);
        return false;
    }

    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *srow = raw_scan.data + (size_t)y * (stride + 1);
        uint8_t ftype = srow[0];
        if (ftype > 4) {
            free(pixels); buf_free(&skel); buf_free(&meta_chunks);
            buf_free(&raw_scan); buf_free(&corr); buf_free(&filters);
            return false;
        }
        buf_push(&filters, ftype);
        const uint8_t *in = srow + 1;
        uint8_t *dst = pixels + (size_t)y * stride;
        const uint8_t *up = (y > 0) ? (pixels + (size_t)(y - 1) * stride) : NULL;
        for (size_t x = 0; x < stride; x++) {
            int a = (x >= (size_t)bpp) ? dst[x - bpp] : 0;
            int b = up ? up[x] : 0;
            int c = (x >= (size_t)bpp && up) ? up[x - bpp] : 0;
            uint8_t p = 0;
            if (ftype == 1) p = (uint8_t)a;
            else if (ftype == 2) p = (uint8_t)b;
            else if (ftype == 3) p = (uint8_t)((a + b) >> 1);
            else if (ftype == 4) p = paeth_pred(a, b, c);
            dst[x] = (uint8_t)(in[x] + p);
        }
    }
    buf_free(&raw_scan);

    /* Separate channels + Sub-Green (for RGB/RGBA) + MED per plane */
    size_t npix = (size_t)w * h;
    uint8_t *plane = (uint8_t *)malloc(npix);
    kram_buf_t res_planes;
    buf_init_cap(&res_planes, npix * bpp);

    for (int ch = 0; ch < bpp; ch++) {
        for (size_t i = 0; i < npix; i++) {
            uint8_t v = pixels[i * bpp + ch];
            if (bpp >= 3 && (ch == 0 || ch == 2)) {
                uint8_t g = pixels[i * bpp + 1];
                v = (uint8_t)(v - g);
            }
            plane[i] = v;
        }
        med_encode_plane(plane, w, h, &res_planes);
    }
    free(plane);
    free(pixels);

    tx_out_init(out, TX_PNG_PIXELS);
    buf_append_u32le(&out->meta, w);
    buf_append_u32le(&out->meta, h);
    buf_push(&out->meta, (uint8_t)bpp);
    buf_append(&out->meta, zhdr, 2);
    buf_append(&out->meta, ztrl, 4);
    buf_write_uvarint(&out->meta, total_chunks);
    buf_append(&out->meta, meta_chunks.data, meta_chunks.len);
    buf_free(&meta_chunks);

    tx_out_add_stream(out, SCLASS_SKELETON, &skel);
    tx_out_add_stream(out, SCLASS_PREFLATE_CORR, &corr);
    tx_out_add_stream(out, SCLASS_COLUMN_SMALL_IDS, &filters);
    tx_out_add_stream(out, SCLASS_PIXEL_RESIDUALS, &res_planes);
    return true;
}

bool tx_png_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 4 || mlen < 16) return false;
    uint32_t w = rd_u32le(meta + 0);
    uint32_t h = rd_u32le(meta + 4);
    int bpp = meta[8];
    uint8_t zhdr[2] = { meta[9], meta[10] };
    uint8_t ztrl[4]; memcpy(ztrl, meta + 11, 4);
    size_t mpos = 15;
    uint64_t total_chunks = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &total_chunks)) return false;

    size_t npix = (size_t)w * h;
    size_t stride = (size_t)w * bpp;
    if (streams[2].len != h || streams[3].len != npix * bpp) return false;

    /* Reconstruct pixel planes via inverse MED + inverse Sub-Green */
    uint8_t *pixels = (uint8_t *)malloc(npix * bpp);
    uint8_t *plane  = (uint8_t *)malloc(npix);
    if (!pixels || !plane) { free(pixels); free(plane); return false; }

    for (int ch = 0; ch < bpp; ch++) {
        med_decode_plane(streams[3].data + (size_t)ch * npix, w, h, plane);
        for (size_t i = 0; i < npix; i++) pixels[i * bpp + ch] = plane[i];
    }
    free(plane);
    if (bpp >= 3) {
        for (size_t i = 0; i < npix; i++) {
            uint8_t g = pixels[i * bpp + 1];
            pixels[i * bpp + 0] = (uint8_t)(pixels[i * bpp + 0] + g);
            pixels[i * bpp + 2] = (uint8_t)(pixels[i * bpp + 2] + g);
        }
    }

    /* Re-apply exact original PNG scanline filters */
    kram_buf_t raw_scan;
    buf_init_cap(&raw_scan, (size_t)h * (stride + 1));
    for (uint32_t y = 0; y < h; y++) {
        uint8_t ftype = streams[2].data[y];
        buf_push(&raw_scan, ftype);
        const uint8_t *row = pixels + (size_t)y * stride;
        const uint8_t *up  = (y > 0) ? (pixels + (size_t)(y - 1) * stride) : NULL;
        for (size_t x = 0; x < stride; x++) {
            int a = (x >= (size_t)bpp) ? row[x - bpp] : 0;
            int b = up ? up[x] : 0;
            int c = (x >= (size_t)bpp && up) ? up[x - bpp] : 0;
            uint8_t p = 0;
            if (ftype == 1) p = (uint8_t)a;
            else if (ftype == 2) p = (uint8_t)b;
            else if (ftype == 3) p = (uint8_t)((a + b) >> 1);
            else if (ftype == 4) p = paeth_pred(a, b, c);
            buf_push(&raw_scan, (uint8_t)(row[x] - p));
        }
    }
    free(pixels);

    /* Recreate exact zlib IDAT stream */
    kram_buf_t idat_cat;
    buf_init_cap(&idat_cat, raw_scan.len / 2 + 64);
    buf_append(&idat_cat, zhdr, 2);
    if (!deflate_recreate(raw_scan.data, raw_scan.len, streams[1].data, streams[1].len, &idat_cat)) {
        buf_free(&raw_scan); buf_free(&idat_cat); return false;
    }
    buf_append(&idat_cat, ztrl, 4);
    buf_free(&raw_scan);

    /* Reassemble PNG chunks bit-for-bit */
    const uint8_t *skel = streams[0].data;
    size_t slen = streams[0].len;
    if (slen < 8) { buf_free(&idat_cat); return false; }
    buf_append(out, skel, 8);
    size_t spos = 8, ipos = 0;

    for (uint64_t c = 0; c < total_chunks; c++) {
        if (mpos >= mlen) { buf_free(&idat_cat); return false; }
        uint8_t is_idat = meta[mpos++];
        uint64_t clen = 0;
        if (!buf_read_uvarint(meta, mlen, &mpos, &clen)) { buf_free(&idat_cat); return false; }
        if (is_idat) {
            if (ipos + clen > idat_cat.len || spos + 4 > slen) { buf_free(&idat_cat); return false; }
            uint8_t hdr[8];
            wr_u32be(hdr, (uint32_t)clen);
            memcpy(hdr + 4, "IDAT", 4);
            buf_append(out, hdr, 8);
            buf_append(out, idat_cat.data + ipos, (size_t)clen);
            buf_append(out, skel + spos, 4);
            ipos += (size_t)clen;
            spos += 4;
        } else {
            if (spos + clen > slen) { buf_free(&idat_cat); return false; }
            buf_append(out, skel + spos, (size_t)clen);
            spos += (size_t)clen;
        }
    }
    buf_free(&idat_cat);
    return (spos == slen && ipos == idat_cat.len);
}

/* ============================================================================
 * BMP 24/32-bit Uncompressed Transform (Sub-Green + MED Channel Planes)
 * ============================================================================ */
bool tx_bmp_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    if (len < 54 || data[0] != 'B' || data[1] != 'M') return false;
    uint32_t data_off = rd_u32le(data + 10);
    uint32_t dib_size = rd_u32le(data + 14);
    if (dib_size < 40 || data_off < 54 || data_off >= len) return false;

    int32_t w_i = (int32_t)rd_u32le(data + 18);
    int32_t h_i = (int32_t)rd_u32le(data + 22);
    uint16_t planes = rd_u16le(data + 26);
    uint16_t bpp_bits = rd_u16le(data + 28);
    uint32_t comp = rd_u32le(data + 30);

    if (planes != 1 || comp != 0 || (bpp_bits != 24 && bpp_bits != 32) || w_i <= 0 || h_i == 0)
        return false;

    uint32_t w = (uint32_t)w_i;
    uint32_t h = (uint32_t)(h_i < 0 ? -h_i : h_i);
    int bpp = bpp_bits / 8;
    size_t row_bytes = (size_t)w * bpp;
    size_t row_stride = (row_bytes + 3) & ~(size_t)3;
    size_t pad_bytes = row_stride - row_bytes;
    size_t pixel_total = (size_t)h * row_stride;
    if ((uint64_t)data_off + pixel_total > len) return false;

    size_t npix = (size_t)w * h;
    uint8_t *plane = (uint8_t *)malloc(npix);
    if (!plane) return false;

    kram_buf_t skel, res_planes;
    buf_init_cap(&skel, data_off + (len - data_off - pixel_total) + h * pad_bytes + 16);
    buf_init_cap(&res_planes, npix * bpp);

    /* Save header + row padding + any trailing bytes in skeleton */
    buf_append(&skel, data, data_off);
    const uint8_t *pix = data + data_off;
    if (pad_bytes > 0) {
        for (uint32_t y = 0; y < h; y++) {
            buf_append(&skel, pix + (size_t)y * row_stride + row_bytes, pad_bytes);
        }
    }
    size_t tail_off = data_off + pixel_total;
    if (tail_off < len) buf_append(&skel, data + tail_off, len - tail_off);

    /* BMP pixel order is B, G, R (, A): Sub-Green on B (ch 0) and R (ch 2)! */
    for (int ch = 0; ch < bpp; ch++) {
        for (uint32_t y = 0; y < h; y++) {
            const uint8_t *row = pix + (size_t)y * row_stride;
            for (uint32_t x = 0; x < w; x++) {
                uint8_t v = row[(size_t)x * bpp + ch];
                if (ch == 0 || ch == 2) v = (uint8_t)(v - row[(size_t)x * bpp + 1]);
                plane[(size_t)y * w + x] = v;
            }
        }
        med_encode_plane(plane, w, h, &res_planes);
    }
    free(plane);

    tx_out_init(out, TX_BMP_PIXELS);
    buf_append_u32le(&out->meta, w);
    buf_append_u32le(&out->meta, h);
    buf_push(&out->meta, (uint8_t)bpp);
    buf_append_u32le(&out->meta, data_off);
    buf_write_uvarint(&out->meta, len - tail_off);

    tx_out_add_stream(out, SCLASS_SKELETON, &skel);
    tx_out_add_stream(out, SCLASS_PIXEL_RESIDUALS, &res_planes);
    return true;
}

bool tx_bmp_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 2 || mlen < 13) return false;
    uint32_t w = rd_u32le(meta + 0);
    uint32_t h = rd_u32le(meta + 4);
    int bpp = meta[8];
    uint32_t data_off = rd_u32le(meta + 9);
    size_t mpos = 13;
    uint64_t tail_len = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &tail_len)) return false;

    size_t npix = (size_t)w * h;
    size_t row_bytes = (size_t)w * bpp;
    size_t row_stride = (row_bytes + 3) & ~(size_t)3;
    size_t pad_bytes = row_stride - row_bytes;
    if (streams[1].len != npix * bpp) return false;
    if (streams[0].len != (size_t)data_off + (size_t)h * pad_bytes + (size_t)tail_len) return false;

    uint8_t *ch_planes[4] = {0};
    for (int ch = 0; ch < bpp; ch++) {
        ch_planes[ch] = (uint8_t *)malloc(npix);
        med_decode_plane(streams[1].data + (size_t)ch * npix, w, h, ch_planes[ch]);
    }

    const uint8_t *skel = streams[0].data;
    buf_append(out, skel, data_off);
    size_t pad_pos = data_off;

    for (uint32_t y = 0; y < h; y++) {
        size_t base = (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            uint8_t g = ch_planes[1][base + x];
            uint8_t b = (uint8_t)(ch_planes[0][base + x] + g);
            uint8_t r = (uint8_t)(ch_planes[2][base + x] + g);
            buf_push(out, b);
            buf_push(out, g);
            buf_push(out, r);
            if (bpp == 4) buf_push(out, ch_planes[3][base + x]);
        }
        if (pad_bytes > 0) {
            buf_append(out, skel + pad_pos, pad_bytes);
            pad_pos += pad_bytes;
        }
    }
    if (tail_len > 0) buf_append(out, skel + pad_pos, (size_t)tail_len);

    for (int ch = 0; ch < bpp; ch++) free(ch_planes[ch]);
    return true;
}
