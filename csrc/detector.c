#include "kram.h"
#include <ctype.h>

const char *kram_get_basename(const char *path) {
    const char *p = path;
    const char *last = path;
    while (*p) {
        if (*p == '/' || *p == '\\') last = p + 1;
        p++;
    }
    return last;
}

const char *kram_get_ext(const char *path) {
    const char *base = kram_get_basename(path);
    const char *dot = strrchr(base, '.');
    return (dot && dot[1]) ? (dot + 1) : "";
}

static bool ext_eq(const char *ext, const char *target) {
    while (*ext && *target) {
        if (tolower((unsigned char)*ext) != tolower((unsigned char)*target)) return false;
        ext++; target++;
    }
    return *ext == '\0' && *target == '\0';
}

static bool is_probably_text(const uint8_t *s, size_t n) {
    if (n == 0) return false;
    size_t ctrl = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = s[i];
        if (b == 0) return false;
        if (b < 0x09 || (b > 0x0D && b < 0x20)) ctrl++;
    }
    return ctrl * 100 < n * 2;
}

static bool looks_like_ndjson(const uint8_t *s, size_t n) {
    int total = 0, objs = 0;
    size_t start = 0;
    for (size_t i = 0; i <= n && total < 10; i++) {
        if (i == n || s[i] == '\n') {
            size_t end = i;
            if (end > start && s[end - 1] == '\r') end--;
            if (end > start) {
                total++;
                if (s[start] == '{' && s[end - 1] == '}') objs++;
            }
            start = i + 1;
        }
    }
    return total >= 3 && objs == total;
}

static bool looks_like_xml(const uint8_t *s, size_t n) {
    size_t i = 0;
    while (i < n && isspace((unsigned char)s[i])) i++;
    if (i + 5 <= n && memcmp(s + i, "<?xml", 5) == 0) return true;
    if (i + 5 <= n && memcmp(s + i, "<html", 5) == 0) return true;
    if (i + 9 <= n && memcmp(s + i, "<!DOCTYPE", 9) == 0) return true;
    if (i + 4 <= n && memcmp(s + i, "<svg", 4) == 0) return true;
    if (i < n && s[i] == '<') {
        int closes = 0;
        for (size_t k = i; k + 1 < n; k++) if (s[k] == '<' && s[k + 1] == '/') closes++;
        if (closes >= 3) return true;
    }
    return false;
}

static bool looks_like_server_log(const uint8_t *s, size_t n) {
    int total = 0, matched = 0;
    size_t start = 0;
    for (size_t i = 0; i <= n && total < 8; i++) {
        if (i == n || s[i] == '\n') {
            size_t end = i;
            if (end > start && s[end - 1] == '\r') end--;
            size_t l = end - start;
            if (l > 0) {
                total++;
                const uint8_t *ln = s + start;
                if (l >= 20 && ln[4] == '-' && ln[7] == '-' && (ln[10] == 'T' || ln[10] == ' ') && ln[13] == ':' && ln[16] == ':')
                    matched++;
            }
            start = i + 1;
        }
    }
    return total >= 3 && matched >= total - 1;
}

static bool looks_like_csv(const uint8_t *s, size_t n) {
    int counts[8], nc = 0;
    size_t start = 0;
    for (size_t i = 0; i <= n && nc < 8; i++) {
        if (i == n || s[i] == '\n') {
            size_t end = i;
            if (end > start && s[end - 1] == '\r') end--;
            if (end > start) {
                int c = 0;
                for (size_t k = start; k < end; k++) if (s[k] == ',') c++;
                counts[nc++] = c;
            }
            start = i + 1;
        }
    }
    if (nc < 4 || counts[0] < 3) return false;
    for (int i = 1; i < nc; i++) if (counts[i] != counts[0]) return false;
    return true;
}

kram_dtype_t kram_detect_type(const char *path, const uint8_t *data, size_t len) {
    const char *ext = kram_get_ext(path);

    if (len >= 8 && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0) return DTYPE_PNG;
    if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return DTYPE_JPEG;
    if (len >= 4 && memcmp(data, "PK\x03\x04", 4) == 0) return DTYPE_ZIP;
    if (len >= 3 && data[0] == 0x1F && data[1] == 0x8B && data[2] == 0x08) return DTYPE_GZIP;
    if (len >= 5 && memcmp(data, "%PDF-", 5) == 0) return DTYPE_PDF;
    if (len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WAVE", 4) == 0) return DTYPE_WAV;
    if (len >= 54 && data[0] == 'B' && data[1] == 'M') {
        uint32_t fsz = rd_u32le(data + 2);
        if (fsz == len || (fsz > 54 && fsz <= len + 4)) return DTYPE_BMP;
    }
    if (len >= 64 && ((data[0] == 'M' && data[1] == 'Z' &&
         (ext_eq(ext, "exe") || ext_eq(ext, "dll") || ext_eq(ext, "sys") || ext_eq(ext, "pyd"))) ||
        memcmp(data, "\x7f""ELF", 4) == 0)) {
        return DTYPE_PE_ELF;
    }

    if (ext_eq(ext, "f32") && len >= 256 && (len % 4) == 0) return DTYPE_FLOAT32;
    if (ext_eq(ext, "f64") && len >= 256 && (len % 8) == 0) return DTYPE_FLOAT64;

    size_t sample_len = len < 4096 ? len : 4096;
    if (is_probably_text(data, sample_len)) {
        if (ext_eq(ext, "ndjson") || ext_eq(ext, "jsonl") || looks_like_ndjson(data, sample_len))
            return DTYPE_NDJSON;
        if (ext_eq(ext, "csv") || ext_eq(ext, "tsv")) return DTYPE_CSV;
        if (ext_eq(ext, "xml") || ext_eq(ext, "html") || ext_eq(ext, "htm") ||
            ext_eq(ext, "svg") || ext_eq(ext, "rels") || looks_like_xml(data, sample_len))
            return DTYPE_XML_HTML;
        if (ext_eq(ext, "log") || looks_like_server_log(data, sample_len)) return DTYPE_SERVER_LOG;
        if (ext_eq(ext, "py") || ext_eq(ext, "rs") || ext_eq(ext, "c") || ext_eq(ext, "h") ||
            ext_eq(ext, "cpp") || ext_eq(ext, "hpp") || ext_eq(ext, "js") || ext_eq(ext, "ts") ||
            ext_eq(ext, "java") || ext_eq(ext, "go") || ext_eq(ext, "cs") || ext_eq(ext, "sh") ||
            ext_eq(ext, "ps1") || ext_eq(ext, "sql") || ext_eq(ext, "css") || ext_eq(ext, "toml") ||
            ext_eq(ext, "yaml") || ext_eq(ext, "yml") || ext_eq(ext, "json"))
            return DTYPE_SOURCE_CODE;
        if (looks_like_csv(data, sample_len)) return DTYPE_CSV;
        return DTYPE_PLAIN_TEXT;
    }

    if (len >= 256 && ((data[0] == 'M' && data[1] == 'Z') || memcmp(data, "\x7f""ELF", 4) == 0))
        return DTYPE_PE_ELF;

    return DTYPE_RAW_BINARY;
}
