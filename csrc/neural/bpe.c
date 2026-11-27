#include "neural_internal.h"
#include <ctype.h>

/* ============================================================================
 * KRAM Pure C Qwen2.5 Byte-Level BPE Tokenizer
 *
 * Loads HuggingFace `tokenizer.json` directly in pure C (zero Python!).
 * Decodes GPT-2 byte-level unicode strings straight into exact raw bytes at
 * load time, guaranteeing 100% lossless byte-exact round-trip on ANY input!
 * ============================================================================ */

static int g_uni2byte[512];
static bool g_uni_init = false;

static void init_gpt2_unicode_map(void) {
    if (g_uni_init) return;
    for (int i = 0; i < 512; i++) g_uni2byte[i] = -1;
    bool direct[256] = {0};
    for (int b = 33; b <= 126; b++) direct[b] = true;
    for (int b = 161; b <= 172; b++) direct[b] = true;
    for (int b = 174; b <= 255; b++) direct[b] = true;
    int extra = 256;
    for (int b = 0; b < 256; b++) {
        if (direct[b]) g_uni2byte[b] = b;
        else g_uni2byte[extra++] = b;
    }
    g_uni_init = true;
}

/* Decode one JSON string literal (starting right after opening '"') into UTF-8 bytes */
static bool parse_json_string(const char *s, size_t len, size_t *pos, kram_buf_t *out) {
    out->len = 0;
    size_t p = *pos;
    while (p < len) {
        uint8_t c = (uint8_t)s[p++];
        if (c == '"') { *pos = p; return true; }
        if (c == '\\') {
            if (p >= len) return false;
            char esc = s[p++];
            switch (esc) {
                case '"':  buf_push(out, '"'); break;
                case '\\': buf_push(out, '\\'); break;
                case '/':  buf_push(out, '/'); break;
                case 'b':  buf_push(out, '\b'); break;
                case 'f':  buf_push(out, '\f'); break;
                case 'n':  buf_push(out, '\n'); break;
                case 'r':  buf_push(out, '\r'); break;
                case 't':  buf_push(out, '\t'); break;
                case 'u': {
                    if (p + 4 > len) return false;
                    uint32_t cp = 0;
                    for (int k = 0; k < 4; k++) {
                        char ch = s[p++];
                        cp <<= 4;
                        if (ch >= '0' && ch <= '9') cp |= (uint32_t)(ch - '0');
                        else if (ch >= 'a' && ch <= 'f') cp |= (uint32_t)(ch - 'a' + 10);
                        else if (ch >= 'A' && ch <= 'F') cp |= (uint32_t)(ch - 'A' + 10);
                        else return false;
                    }
                    /* Handle UTF-16 surrogate pair if present */
                    if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= len && s[p] == '\\' && s[p + 1] == 'u') {
                        p += 2;
                        uint32_t lo = 0;
                        for (int k = 0; k < 4; k++) {
                            char ch = s[p++];
                            lo <<= 4;
                            if (ch >= '0' && ch <= '9') lo |= (uint32_t)(ch - '0');
                            else if (ch >= 'a' && ch <= 'f') lo |= (uint32_t)(ch - 'a' + 10);
                            else if (ch >= 'A' && ch <= 'F') lo |= (uint32_t)(ch - 'A' + 10);
                        }
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                    }
                    if (cp < 0x80) {
                        buf_push(out, (uint8_t)cp);
                    } else if (cp < 0x800) {
                        buf_push(out, (uint8_t)(0xC0 | (cp >> 6)));
                        buf_push(out, (uint8_t)(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        buf_push(out, (uint8_t)(0xE0 | (cp >> 12)));
                        buf_push(out, (uint8_t)(0x80 | ((cp >> 6) & 0x3F)));
                        buf_push(out, (uint8_t)(0x80 | (cp & 0x3F)));
                    } else {
                        buf_push(out, (uint8_t)(0xF0 | (cp >> 18)));
                        buf_push(out, (uint8_t)(0x80 | ((cp >> 12) & 0x3F)));
                        buf_push(out, (uint8_t)(0x80 | ((cp >> 6) & 0x3F)));
                        buf_push(out, (uint8_t)(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: buf_push(out, (uint8_t)esc); break;
            }
        } else {
            buf_push(out, c);
        }
    }
    return false;
}

/* Convert GPT-2 ByteLevel UTF-8 string -> exact original raw bytes */
static bool gpt2_utf8_to_raw(const uint8_t *utf8, size_t len, kram_buf_t *raw) {
    raw->len = 0;
    size_t p = 0;
    while (p < len) {
        uint32_t cp = 0;
        uint8_t c = utf8[p++];
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && p < len) {
            cp = ((uint32_t)(c & 0x1F) << 6) | (utf8[p++] & 0x3F);
        } else if ((c & 0xF0) == 0xE0 && p + 1 < len) {
            cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(utf8[p] & 0x3F) << 6) | (utf8[p + 1] & 0x3F);
            p += 2;
        } else if ((c & 0xF8) == 0xF0 && p + 2 < len) {
            cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(utf8[p] & 0x3F) << 12) |
                 ((uint32_t)(utf8[p + 1] & 0x3F) << 6) | (utf8[p + 2] & 0x3F);
            p += 3;
        } else {
            return false;
        }
        if (cp >= 512 || g_uni2byte[cp] < 0) return false;
        buf_push(raw, (uint8_t)g_uni2byte[cp]);
    }
    return true;
}

/* Temporary hash table mapping raw token bytes -> token ID during merge parsing */
typedef struct {
    uint64_t hash;
    uint32_t tid;
    uint8_t used;
} str_ht_slot_t;

static uint64_t fnv_bpe(const uint8_t *p, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h ? h : 1;
}

static int32_t str_ht_find(const str_ht_slot_t *ht, size_t mask, const bpe_tok_t *vocab, const uint8_t *p, size_t n) {
    uint64_t h = fnv_bpe(p, n);
    size_t idx = (size_t)(h & mask);
    while (ht[idx].used) {
        uint32_t tid = ht[idx].tid;
        if (ht[idx].hash == h && vocab[tid].len == n && memcmp(vocab[tid].bytes, p, n) == 0) {
            return (int32_t)tid;
        }
        idx = (idx + 1) & mask;
    }
    return -1;
}

static inline uint64_t hash_pair64(uint64_t k) {
    k ^= k >> 33; k *= 0xFF51AFD7ED558CCDULL;
    k ^= k >> 33; k *= 0xC4CEB9FE1A85EC53ULL;
    return k ^ (k >> 33);
}

bool bpe_load(const char *tokenizer_json_path, kram_bpe_t *out) {
    init_gpt2_unicode_map();
    memset(out, 0, sizeof(*out));
    out->bos_id = 151643;
    out->eos_id = 151643;

    kram_buf_t f;
    buf_init(&f);
    if (!kram_read_file(tokenizer_json_path, &f)) { buf_free(&f); return false; }

    const char *s = (const char *)f.data;
    size_t len = f.len;

    /* Locate `"model"` -> `"vocab": {` */
    const char *vpos = strstr(s, "\"vocab\"");
    if (!vpos) { buf_free(&f); return false; }
    size_t p = (size_t)(vpos - s) + 7;
    while (p < len && s[p] != '{') p++;
    if (p >= len) { buf_free(&f); return false; }
    p++;

    uint32_t vcap = 160000;
    out->vocab = (bpe_tok_t *)calloc(vcap, sizeof(bpe_tok_t));
    uint32_t max_id = 0;

    kram_buf_t ustr, rstr;
    buf_init_cap(&ustr, 256);
    buf_init_cap(&rstr, 256);

    while (p < len) {
        while (p < len && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n' || s[p] == ',')) p++;
        if (p >= len || s[p] == '}') { if (p < len) p++; break; }
        if (s[p] != '"') { goto fail; }
        p++;
        if (!parse_json_string(s, len, &p, &ustr)) goto fail;
        while (p < len && s[p] != ':') p++;
        if (p >= len) goto fail;
        p++;
        while (p < len && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) p++;
        uint32_t tid = 0;
        while (p < len && s[p] >= '0' && s[p] <= '9') { tid = tid * 10 + (uint32_t)(s[p++] - '0'); }

        if (tid >= vcap) {
            uint32_t ncap = tid + 4096;
            out->vocab = (bpe_tok_t *)realloc(out->vocab, ncap * sizeof(bpe_tok_t));
            memset(out->vocab + vcap, 0, (ncap - vcap) * sizeof(bpe_tok_t));
            vcap = ncap;
        }
        if (tid >= max_id) max_id = tid + 1;

        if (gpt2_utf8_to_raw(ustr.data, ustr.len, &rstr)) {
            out->vocab[tid].bytes = (uint8_t *)malloc(rstr.len + 1);
            memcpy(out->vocab[tid].bytes, rstr.data, rstr.len);
            out->vocab[tid].len = (uint16_t)rstr.len;
            if (rstr.len == 1) out->byte_to_id[rstr.data[0]] = tid;
        }
    }
    out->vocab_size = max_id;

    /* Build raw-bytes -> token_id hash table for fast merge parsing */
    size_t sht_cap = 524288; /* > 3x 151643 */
    str_ht_slot_t *sht = (str_ht_slot_t *)calloc(sht_cap, sizeof(str_ht_slot_t));
    size_t smask = sht_cap - 1;
    for (uint32_t i = 0; i < out->vocab_size; i++) {
        if (!out->vocab[i].bytes) continue;
        uint64_t h = fnv_bpe(out->vocab[i].bytes, out->vocab[i].len);
        size_t idx = (size_t)(h & smask);
        while (sht[idx].used) idx = (idx + 1) & smask;
        sht[idx].hash = h;
        sht[idx].tid = i;
        sht[idx].used = 1;
    }

    /* Locate `"merges": [` */
    const char *mpos = strstr(s + p, "\"merges\"");
    if (!mpos) { free(sht); goto fail; }
    p = (size_t)(mpos - s) + 8;
    while (p < len && s[p] != '[') p++;
    if (p >= len) { free(sht); goto fail; }
    p++;

    out->merges_cap = 524288;
    out->merges = (bpe_merge_slot_t *)calloc(out->merges_cap, sizeof(bpe_merge_slot_t));
    size_t mmask = out->merges_cap - 1;

    kram_buf_t ra, rb, rab;
    buf_init(&ra); buf_init(&rb); buf_init(&rab);
    uint32_t rank = 0;

    while (p < len) {
        while (p < len && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n' || s[p] == ',')) p++;
        if (p >= len || s[p] == ']') break;

        /* Handle both `"A B"` string format and `["A", "B"]` array format */
        if (s[p] == '"') {
            p++;
            if (!parse_json_string(s, len, &p, &ustr)) { free(sht); buf_free(&ra); buf_free(&rb); buf_free(&rab); goto fail; }
            const uint8_t *sp = (const uint8_t *)memchr(ustr.data, ' ', ustr.len);
            if (!sp) { rank++; continue; }
            size_t alen = (size_t)(sp - ustr.data);
            size_t blen = ustr.len - alen - 1;
            if (!gpt2_utf8_to_raw(ustr.data, alen, &ra) || !gpt2_utf8_to_raw(sp + 1, blen, &rb)) { rank++; continue; }
        } else if (s[p] == '[') {
            p++;
            while (p < len && s[p] != '"') p++;
            if (p >= len) break;
            p++;
            if (!parse_json_string(s, len, &p, &ustr)) break;
            gpt2_utf8_to_raw(ustr.data, ustr.len, &ra);
            while (p < len && s[p] != '"') p++;
            if (p >= len) break;
            p++;
            if (!parse_json_string(s, len, &p, &ustr)) break;
            gpt2_utf8_to_raw(ustr.data, ustr.len, &rb);
            while (p < len && s[p] != ']') p++;
            if (p < len) p++;
        } else {
            p++; continue;
        }

        rab.len = 0;
        buf_append(&rab, ra.data, ra.len);
        buf_append(&rab, rb.data, rb.len);

        int32_t ia = str_ht_find(sht, smask, out->vocab, ra.data, ra.len);
        int32_t ib = str_ht_find(sht, smask, out->vocab, rb.data, rb.len);
        int32_t iab = str_ht_find(sht, smask, out->vocab, rab.data, rab.len);
        if (ia >= 0 && ib >= 0 && iab >= 0) {
            /* +1 so key=0 stays reserved as empty sentinel */
            uint64_t key = (((uint64_t)(uint32_t)ia + 1ULL) << 32) | ((uint64_t)(uint32_t)ib + 1ULL);
            size_t slot = (size_t)(hash_pair64(key) & mmask);
            while (out->merges[slot].key != 0 && out->merges[slot].key != key) slot = (slot + 1) & mmask;
            if (out->merges[slot].key == 0) {
                out->merges[slot].key = key;
                out->merges[slot].rank = rank;
                out->merges[slot].merged = (uint32_t)iab;
            }
        }
        rank++;
    }

    free(sht);
    buf_free(&ra); buf_free(&rb); buf_free(&rab);
    buf_free(&ustr); buf_free(&rstr);
    buf_free(&f);
    return true;

fail:
    buf_free(&ustr); buf_free(&rstr);
    buf_free(&f);
    bpe_free(out);
    return false;
}

void bpe_free(kram_bpe_t *bpe) {
    if (!bpe) return;
    if (bpe->vocab) {
        for (uint32_t i = 0; i < bpe->vocab_size; i++) free(bpe->vocab[i].bytes);
        free(bpe->vocab);
    }
    free(bpe->merges);
    memset(bpe, 0, sizeof(*bpe));
}

static inline bool bpe_lookup_merge(const kram_bpe_t *bpe, uint32_t a, uint32_t b, uint32_t *out_rank, uint32_t *out_merged) {
    uint64_t key = (((uint64_t)a + 1ULL) << 32) | ((uint64_t)b + 1ULL);
    size_t mask = bpe->merges_cap - 1;
    size_t slot = (size_t)(hash_pair64(key) & mask);
    while (bpe->merges[slot].key != 0) {
        if (bpe->merges[slot].key == key) {
            *out_rank = bpe->merges[slot].rank;
            *out_merged = bpe->merges[slot].merged;
            return true;
        }
        slot = (slot + 1) & mask;
    }
    return false;
}

static inline bool is_ascii_letter(uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0x80); }
static inline bool is_ascii_digit(uint8_t c)  { return (c >= '0' && c <= '9'); }
static inline bool is_ws_not_nl(uint8_t c)    { return (c == ' ' || c == '\t' || c == '\v' || c == '\f'); }
static inline bool is_nl(uint8_t c)           { return (c == '\r' || c == '\n'); }

/* Qwen2 pre-tokenizer chunk boundary matching `(?i:'s|'t|'re|'ve|'m|'ll|'d)|[^\r\n\p{L}\p{N}]?\p{L}+|\p{N}| ?[^\s\p{L}\p{N}]+[\r\n]*|\s*[\r\n]+|\s+(?!\S)|\s+` */
static size_t next_pretoken(const uint8_t *s, size_t len, size_t p) {
    if (p >= len) return p;
    uint8_t c = s[p];

    /* 1. Contractions ('s, 't, 're, 've, 'm, 'll, 'd) */
    if (c == '\'' && p + 1 < len) {
        uint8_t c1 = (uint8_t)tolower(s[p + 1]);
        if (c1 == 's' || c1 == 't' || c1 == 'm' || c1 == 'd') return p + 2;
        if (p + 2 < len) {
            uint8_t c2 = (uint8_t)tolower(s[p + 2]);
            if ((c1 == 'r' && c2 == 'e') || (c1 == 'v' && c2 == 'e') || (c1 == 'l' && c2 == 'l')) return p + 3;
        }
    }

    /* 2. Single digit \p{N} (Qwen2 always splits individual digits!) */
    if (is_ascii_digit(c)) return p + 1;

    /* 3. Optional non-letter/non-digit/non-newline followed by letters+ */
    if (is_ascii_letter(c)) {
        size_t q = p + 1;
        while (q < len && is_ascii_letter(s[q]) && (q - p) < 128) q++;
        return q;
    }
    if (!is_nl(c) && p + 1 < len && is_ascii_letter(s[p + 1])) {
        size_t q = p + 2;
        while (q < len && is_ascii_letter(s[q]) && (q - p) < 128) q++;
        return q;
    }

    /* 4. Optional space + non-space/non-letter/non-digit punctuation + optional newlines */
    if ((c == ' ' && p + 1 < len && !is_ws_not_nl(s[p + 1]) && !is_nl(s[p + 1]) &&
         !is_ascii_letter(s[p + 1]) && !is_ascii_digit(s[p + 1])) ||
        (!is_ws_not_nl(c) && !is_nl(c))) {
        size_t q = (c == ' ') ? p + 2 : p + 1;
        while (q < len && !is_ws_not_nl(s[q]) && !is_nl(s[q]) &&
               !is_ascii_letter(s[q]) && !is_ascii_digit(s[q]) && (q - p) < 128) q++;
        while (q < len && is_nl(s[q]) && (q - p) < 128) q++;
        return q;
    }

    /* 5. Whitespace runs & newlines */
    size_t q = p;
    while (q < len && is_ws_not_nl(s[q]) && (q - p) < 64) q++;
    if (q < len && is_nl(s[q])) {
        while (q < len && is_nl(s[q]) && (q - p) < 64) q++;
        return q;
    }
    /* \s+(?!\S): if followed by non-space and run >= 2, leave last space to attach to next token! */
    if (q - p > 1 && q < len && !is_ws_not_nl(s[q]) && !is_nl(s[q])) return q - 1;
    return (q > p) ? q : (p + 1);
}

static void bpe_encode_chunk(const kram_bpe_t *bpe, const uint8_t *s, size_t n,
                             uint32_t *work, uint32_t **out_ids, size_t *out_n, size_t *out_cap) {
    for (size_t i = 0; i < n; i++) work[i] = bpe->byte_to_id[s[i]];
    size_t cur_n = n;

    while (cur_n >= 2) {
        uint32_t best_rank = UINT32_MAX;
        uint32_t best_merged = 0;
        size_t best_idx = (size_t)-1;
        for (size_t i = 0; i + 1 < cur_n; i++) {
            uint32_t r = 0, m = 0;
            if (bpe_lookup_merge(bpe, work[i], work[i + 1], &r, &m) && r < best_rank) {
                best_rank = r;
                best_merged = m;
                best_idx = i;
            }
        }
        if (best_idx == (size_t)-1) break;
        /* Merge all non-overlapping occurrences of the winning pair (work[best_idx], work[best_idx+1]) */
        uint32_t a = work[best_idx], b = work[best_idx + 1];
        size_t w = 0;
        for (size_t i = 0; i < cur_n; ) {
            if (i + 1 < cur_n && work[i] == a && work[i + 1] == b) {
                work[w++] = best_merged;
                i += 2;
            } else {
                work[w++] = work[i++];
            }
        }
        cur_n = w;
    }

    if (*out_n + cur_n > *out_cap) {
        while (*out_n + cur_n > *out_cap) *out_cap = (*out_cap) ? (*out_cap * 2) : 4096;
        *out_ids = (uint32_t *)realloc(*out_ids, (*out_cap) * sizeof(uint32_t));
    }
    memcpy(*out_ids + *out_n, work, cur_n * sizeof(uint32_t));
    *out_n += cur_n;
}

bool bpe_encode(const kram_bpe_t *bpe, const uint8_t *data, size_t len, uint32_t **out_ids, size_t *out_n) {
    size_t cap = len / 2 + 256;
    uint32_t *ids = (uint32_t *)malloc(cap * sizeof(uint32_t));
    size_t n = 0;
    uint32_t work[256];

    size_t p = 0;
    while (p < len) {
        size_t e = next_pretoken(data, len, p);
        if (e <= p) e = p + 1;
        if (e - p > 256) e = p + 256;
        bpe_encode_chunk(bpe, data + p, e - p, work, &ids, &n, &cap);
        p = e;
    }

    *out_ids = ids;
    *out_n = n;
    return true;
}

bool bpe_decode(const kram_bpe_t *bpe, const uint32_t *ids, size_t n, kram_buf_t *out) {
    buf_reserve(out, n * 4);
    for (size_t i = 0; i < n; i++) {
        uint32_t tid = ids[i];
        if (tid >= bpe->vocab_size || !bpe->vocab[tid].bytes) return false;
        buf_append(out, bpe->vocab[tid].bytes, bpe->vocab[tid].len);
    }
    return true;
}
