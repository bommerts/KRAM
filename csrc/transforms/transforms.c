#include "kram.h"

/* ============================================================================
 * KRAM Pure C Master Transform Dispatcher
 * ============================================================================ */

void tx_out_init(kram_tx_out_t *o, kram_tx_kind_t kind) {
    memset(o, 0, sizeof(*o));
    o->kind = kind;
    buf_init(&o->meta);
}

void tx_out_add_stream(kram_tx_out_t *o, kram_sclass_t sc, kram_buf_t *move_buf) {
    o->streams = (kram_tx_stream_t *)realloc(o->streams, (o->n_streams + 1) * sizeof(kram_tx_stream_t));
    o->streams[o->n_streams].sclass = sc;
    o->streams[o->n_streams].data = *move_buf;
    o->n_streams++;
    memset(move_buf, 0, sizeof(*move_buf));
}

void tx_out_add_child(kram_tx_out_t *o, kram_tx_out_t *move_child) {
    o->children = (kram_tx_out_t *)realloc(o->children, (o->n_children + 1) * sizeof(kram_tx_out_t));
    o->children[o->n_children] = *move_child;
    o->n_children++;
    memset(move_child, 0, sizeof(*move_child));
}

void tx_out_free(kram_tx_out_t *o) {
    if (!o) return;
    buf_free(&o->meta);
    for (size_t i = 0; i < o->n_streams; i++) buf_free(&o->streams[i].data);
    free(o->streams);
    for (size_t i = 0; i < o->n_children; i++) tx_out_free(&o->children[i]);
    free(o->children);
    memset(o, 0, sizeof(*o));
}

static void make_raw(kram_sclass_t sc, const uint8_t *data, size_t len, kram_tx_out_t *out) {
    tx_out_init(out, TX_RAW);
    kram_buf_t b;
    buf_init_cap(&b, len);
    buf_append(&b, data, len);
    tx_out_add_stream(out, sc, &b);
}

void tx_forward(const char *path, const uint8_t *data, size_t len, int depth, kram_tx_out_t *out) {
    kram_dtype_t dt = kram_detect_type(path, data, len);
    if (len == 0) {
        make_raw(SCLASS_RAW_BINARY, data, len, out);
        return;
    }

    bool ok = false;
    switch (dt) {
        case DTYPE_ZIP:
            if (depth < 2) ok = tx_zip_forward(data, len, depth, out);
            break;
        case DTYPE_GZIP:
            if (depth < 2) ok = tx_gzip_forward(path, data, len, depth, out);
            break;
        case DTYPE_PDF:
            ok = tx_pdf_forward(data, len, out);
            break;
        case DTYPE_PNG:
            ok = tx_png_forward(data, len, out);
            break;
        case DTYPE_JPEG:
            ok = tx_jpeg_forward(data, len, out);
            break;
        case DTYPE_WAV:
            ok = tx_wav_forward(data, len, out);
            break;
        case DTYPE_BMP:
            ok = tx_bmp_forward(data, len, out);
            break;
        case DTYPE_NDJSON:
            ok = tx_json_forward(data, len, out);
            break;
        case DTYPE_CSV:
            ok = tx_csv_forward(data, len, out);
            break;
        case DTYPE_SERVER_LOG:
            ok = tx_log_forward(data, len, out);
            break;
        case DTYPE_XML_HTML:
            ok = tx_xml_forward(data, len, out);
            break;
        case DTYPE_FLOAT32:
            ok = tx_float_forward(data, len, 4, out);
            break;
        case DTYPE_FLOAT64:
            ok = tx_float_forward(data, len, 8, out);
            break;
        case DTYPE_PE_ELF:
            ok = tx_pe_x64_forward(data, len, out);
            break;
        case DTYPE_SOURCE_CODE:
            make_raw(SCLASS_SOURCE_CODE, data, len, out);
            return;
        case DTYPE_PLAIN_TEXT:
            make_raw(SCLASS_TEXT_PROSE, data, len, out);
            return;
        case DTYPE_RAW_BINARY:
        default:
            make_raw(SCLASS_RAW_BINARY, data, len, out);
            return;
    }

    if (ok) return;

    /* Fallback class if specialized transform declined */
    kram_sclass_t fallback = SCLASS_RAW_BINARY;
    if (dt == DTYPE_NDJSON || dt == DTYPE_CSV || dt == DTYPE_SERVER_LOG) fallback = SCLASS_STRUCTURED_TEXT;
    else if (dt == DTYPE_XML_HTML) fallback = SCLASS_XML_MARKUP;
    else if (dt == DTYPE_PE_ELF) fallback = SCLASS_EXECUTABLE_CODE;
    make_raw(fallback, data, len, out);
}

bool tx_inverse(kram_tx_kind_t kind, const uint8_t *meta, size_t meta_len,
                const kram_buf_t *streams, size_t n_streams,
                const kram_buf_t *children, size_t n_children,
                kram_buf_t *out) {
    switch (kind) {
        case TX_RAW:
            if (n_streams != 1) return false;
            buf_append(out, streams[0].data, streams[0].len);
            return true;
        case TX_ZIP_DEFLATE:  return tx_zip_inverse(meta, meta_len, streams, n_streams, children, n_children, out);
        case TX_GZIP_DEFLATE: return tx_gzip_inverse(meta, meta_len, streams, n_streams, children, n_children, out);
        case TX_PDF_FLATE:    return tx_pdf_inverse(meta, meta_len, streams, n_streams, out);
        case TX_PNG_PIXELS:   return tx_png_inverse(meta, meta_len, streams, n_streams, out);
        case TX_JPEG_DCT:     return tx_jpeg_inverse(meta, meta_len, streams, n_streams, out);
        case TX_BMP_PIXELS:   return tx_bmp_inverse(meta, meta_len, streams, n_streams, out);
        case TX_WAV_PCM:      return tx_wav_inverse(meta, meta_len, streams, n_streams, out);
        case TX_FLOAT_SHUF:   return tx_float_inverse(meta, meta_len, streams, n_streams, out);
        case TX_JSON_COL:     return tx_json_inverse(meta, meta_len, streams, n_streams, out);
        case TX_CSV_COL:      return tx_csv_inverse(meta, meta_len, streams, n_streams, out);
        case TX_LOG_TEMPLATE: return tx_log_inverse(meta, meta_len, streams, n_streams, out);
        case TX_XML_SPLIT:    return tx_xml_inverse(meta, meta_len, streams, n_streams, out);
        case TX_PE_X64:       return tx_pe_x64_inverse(meta, meta_len, streams, n_streams, out);
        default:              return false;
    }
}
