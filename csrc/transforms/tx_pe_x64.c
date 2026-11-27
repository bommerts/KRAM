#include "kram.h"

/* ============================================================================
 * KRAM Pure C x86-64 PE Section-Split + Dual-Target Bijective Normalizer (#2!)
 *
 * Improvements over classic BCJ/BCJ2:
 *   1. Parses Windows PE32 / PE64 section headers (`.text` vs `.rdata`/`.data`)
 *      and separates executable code sections (`IMAGE_SCN_CNT_CODE`) from data
 *      sections (`SCLASS_EXECUTABLE_DATA`), preventing constant tables/strings
 *      from polluting x86-64 instruction context.
 *   2. Inside code sections, applies a 100% mathematically bijective bitmask-
 *      flagged stream splitter converting BOTH:
 *      - `E8` (CALL rel32) -> `call_targets` (4-byte BE absolute RVA)
 *      - `E9` (JMP rel32) & `0F 80..8F` (Jcc rel32) -> `jmp_targets`
 *      - x86-64 RIP-relative `[RIP + disp32]`:
 *          * `FF 15 disp32` / `FF 25 disp32` (IAT CALL/JMP [RIP+disp32])
 *          * `(44|48|4C) (8D|8B|89|3B|39|03|2B|85) ModRM(mod=00,rm=101) disp32`
 *            (LEA, MOV, CMP, ADD, SUB, TEST referencing global data/strings!)
 *        -> `rip_targets` (4-byte BE absolute RVA!)
 *
 * Bijectivity Proof:
 *   - All trigger start bytes: { E8, E9, 0F, FF, 44, 48, 4C }
 *   - All non-initial trigger bytes:
 *       * after 0F: 80..8F
 *       * after FF: 15, 25
 *       * after 44/48/4C: 8D, 8B, 89, 3B, 39, 03, 2B, 85
 *       * 3rd byte ModRM: (b & 0xC7) == 0x05 -> {05,0D,15,1D,25,2D,35,3D}
 *   - Every non-initial byte is strictly DISJOINT from the trigger start set!
 *   - When flag=1, the 4 disp32 bytes are REMOVED from `main_code` and placed in
 *     the target stream, so they can NEVER false-trigger on decode.
 *   - When flag=0, the initial byte is emitted literally and `i` advances by 1;
 *     subsequent non-initial bytes are guaranteed to be emitted literally, so
 *     the decoder sees identical trigger bytes and reads the exact same flag bit!
 * ============================================================================ */

static inline bool is_rip_rex(uint8_t b) {
    return b == 0x48 || b == 0x4C || b == 0x44;
}

static inline bool is_rip_op(uint8_t b) {
    switch (b) {
        case 0x8D: case 0x8B: case 0x89: case 0x3B:
        case 0x39: case 0x03: case 0x2B: case 0x85:
            return true;
        default:
            return false;
    }
}

typedef struct {
    kram_buf_t *buf;
    uint8_t cur;
    int bits;
} bitw_t;

static inline void bitw_init(bitw_t *bw, kram_buf_t *b) { bw->buf = b; bw->cur = 0; bw->bits = 0; }
static inline void bitw_put(bitw_t *bw, int bit) {
    bw->cur |= (uint8_t)((bit & 1) << bw->bits);
    if (++bw->bits == 8) { buf_push(bw->buf, bw->cur); bw->cur = 0; bw->bits = 0; }
}
static inline void bitw_flush(bitw_t *bw) {
    if (bw->bits > 0) { buf_push(bw->buf, bw->cur); bw->cur = 0; bw->bits = 0; }
}

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    uint8_t cur;
    int bits;
} bitr_t;

static inline void bitr_init(bitr_t *br, const uint8_t *d, size_t l) {
    br->data = d; br->len = l; br->pos = 0; br->cur = 0; br->bits = 0;
}
static inline int bitr_get(bitr_t *br) {
    if (br->bits == 0) {
        if (br->pos >= br->len) return -1;
        br->cur = br->data[br->pos++];
        br->bits = 8;
    }
    int v = br->cur & 1;
    br->cur >>= 1;
    br->bits--;
    return v;
}

static void encode_code_slice(const uint8_t *code, size_t slen, uint32_t base_rva,
                              uint32_t image_bound, bool is_x64,
                              kram_buf_t *main_code, kram_buf_t *call_t,
                              kram_buf_t *jmp_t, kram_buf_t *rip_t, bitw_t *flags) {
    size_t i = 0;
    while (i < slen) {
        uint8_t b0 = code[i];

        /* 1. CALL rel32 (E8) / JMP rel32 (E9) */
        if ((b0 == 0xE8 || b0 == 0xE9) && i + 5 <= slen) {
            int32_t rel = (int32_t)rd_u32le(code + i + 1);
            uint32_t target = (uint32_t)((int64_t)base_rva + (int64_t)(i + 5) + (int64_t)rel);
            if (target < image_bound) {
                bitw_put(flags, 1);
                buf_push(main_code, b0);
                uint8_t be[4]; wr_u32be(be, target);
                buf_append(b0 == 0xE8 ? call_t : jmp_t, be, 4);
                i += 5;
                continue;
            } else {
                bitw_put(flags, 0);
                buf_push(main_code, b0);
                i += 1;
                continue;
            }
        }

        /* 2. Near Jcc rel32 (0F 80..8F) */
        if (b0 == 0x0F && i + 6 <= slen && (code[i + 1] & 0xF0) == 0x80) {
            int32_t rel = (int32_t)rd_u32le(code + i + 2);
            uint32_t target = (uint32_t)((int64_t)base_rva + (int64_t)(i + 6) + (int64_t)rel);
            if (target < image_bound) {
                bitw_put(flags, 1);
                buf_push(main_code, b0);
                buf_push(main_code, code[i + 1]);
                uint8_t be[4]; wr_u32be(be, target);
                buf_append(jmp_t, be, 4);
                i += 6;
                continue;
            } else {
                bitw_put(flags, 0);
                buf_push(main_code, b0);
                i += 1;
                continue;
            }
        }

        /* 3. x86-64 RIP-Relative Addressing */
        if (is_x64) {
            /* 3a. IAT CALL/JMP [RIP + disp32]: FF 15 disp32 / FF 25 disp32 */
            if (b0 == 0xFF && i + 6 <= slen && (code[i + 1] == 0x15 || code[i + 1] == 0x25)) {
                int32_t disp = (int32_t)rd_u32le(code + i + 2);
                uint32_t target = (uint32_t)((int64_t)base_rva + (int64_t)(i + 6) + (int64_t)disp);
                if (target < image_bound) {
                    bitw_put(flags, 1);
                    buf_push(main_code, b0);
                    buf_push(main_code, code[i + 1]);
                    uint8_t be[4]; wr_u32be(be, target);
                    buf_append(rip_t, be, 4);
                    i += 6;
                    continue;
                } else {
                    bitw_put(flags, 0);
                    buf_push(main_code, b0);
                    i += 1;
                    continue;
                }
            }

            /* 3b. REX + OP + ModRM(mod=00, rm=101) + disp32 */
            if (is_rip_rex(b0) && i + 7 <= slen && is_rip_op(code[i + 1]) && ((code[i + 2] & 0xC7) == 0x05)) {
                int32_t disp = (int32_t)rd_u32le(code + i + 3);
                uint32_t target = (uint32_t)((int64_t)base_rva + (int64_t)(i + 7) + (int64_t)disp);
                if (target < image_bound) {
                    bitw_put(flags, 1);
                    buf_push(main_code, b0);
                    buf_push(main_code, code[i + 1]);
                    buf_push(main_code, code[i + 2]);
                    uint8_t be[4]; wr_u32be(be, target);
                    buf_append(rip_t, be, 4);
                    i += 7;
                    continue;
                } else {
                    bitw_put(flags, 0);
                    buf_push(main_code, b0);
                    i += 1;
                    continue;
                }
            }
        }

        buf_push(main_code, b0);
        i++;
    }
}

static bool decode_code_slice(size_t expected_len, uint32_t base_rva, bool is_x64,
                              const uint8_t *main_code, size_t mlen, size_t *mpos,
                              const uint8_t *call_t, size_t clen, size_t *cpos,
                              const uint8_t *jmp_t,  size_t jlen, size_t *jpos,
                              const uint8_t *rip_t,  size_t rlen, size_t *rpos,
                              bitr_t *flags, kram_buf_t *out) {
    size_t start_out = out->len;
    buf_reserve(out, expected_len);
    size_t out_i = 0;

    while (out_i < expected_len) {
        if (*mpos >= mlen) return false;
        uint8_t b0 = main_code[*mpos];

        /* 1. CALL / JMP */
        if ((b0 == 0xE8 || b0 == 0xE9) && out_i + 5 <= expected_len) {
            int f = bitr_get(flags);
            if (f < 0) return false;
            (*mpos)++;
            buf_push(out, b0);
            if (f == 1) {
                uint32_t target;
                if (b0 == 0xE8) {
                    if (*cpos + 4 > clen) return false;
                    target = rd_u32be(call_t + *cpos); *cpos += 4;
                } else {
                    if (*jpos + 4 > jlen) return false;
                    target = rd_u32be(jmp_t + *jpos); *jpos += 4;
                }
                uint32_t rel = (uint32_t)((int64_t)target - (int64_t)base_rva - (int64_t)(out_i + 5));
                buf_append_u32le(out, rel);
                out_i += 5;
                continue;
            } else {
                out_i += 1;
                continue;
            }
        }

        /* 2. Near Jcc (0F 80..8F) */
        if (b0 == 0x0F && out_i + 6 <= expected_len && (*mpos + 1 < mlen) && ((main_code[*mpos + 1] & 0xF0) == 0x80)) {
            int f = bitr_get(flags);
            if (f < 0) return false;
            if (f == 1) {
                if (*jpos + 4 > jlen) return false;
                uint8_t b1 = main_code[*mpos + 1];
                *mpos += 2;
                uint32_t target = rd_u32be(jmp_t + *jpos); *jpos += 4;
                uint32_t rel = (uint32_t)((int64_t)target - (int64_t)base_rva - (int64_t)(out_i + 6));
                buf_push(out, b0);
                buf_push(out, b1);
                buf_append_u32le(out, rel);
                out_i += 6;
                continue;
            } else {
                (*mpos)++;
                buf_push(out, b0);
                out_i += 1;
                continue;
            }
        }

        /* 3. x86-64 RIP-Relative */
        if (is_x64) {
            if (b0 == 0xFF && out_i + 6 <= expected_len && (*mpos + 1 < mlen) &&
                (main_code[*mpos + 1] == 0x15 || main_code[*mpos + 1] == 0x25)) {
                int f = bitr_get(flags);
                if (f < 0) return false;
                if (f == 1) {
                    if (*rpos + 4 > rlen) return false;
                    uint8_t b1 = main_code[*mpos + 1];
                    *mpos += 2;
                    uint32_t target = rd_u32be(rip_t + *rpos); *rpos += 4;
                    uint32_t disp = (uint32_t)((int64_t)target - (int64_t)base_rva - (int64_t)(out_i + 6));
                    buf_push(out, b0);
                    buf_push(out, b1);
                    buf_append_u32le(out, disp);
                    out_i += 6;
                    continue;
                } else {
                    (*mpos)++;
                    buf_push(out, b0);
                    out_i += 1;
                    continue;
                }
            }

            if (is_rip_rex(b0) && out_i + 7 <= expected_len && (*mpos + 2 < mlen) &&
                is_rip_op(main_code[*mpos + 1]) && ((main_code[*mpos + 2] & 0xC7) == 0x05)) {
                int f = bitr_get(flags);
                if (f < 0) return false;
                if (f == 1) {
                    if (*rpos + 4 > rlen) return false;
                    uint8_t b1 = main_code[*mpos + 1];
                    uint8_t b2 = main_code[*mpos + 2];
                    *mpos += 3;
                    uint32_t target = rd_u32be(rip_t + *rpos); *rpos += 4;
                    uint32_t disp = (uint32_t)((int64_t)target - (int64_t)base_rva - (int64_t)(out_i + 7));
                    buf_push(out, b0);
                    buf_push(out, b1);
                    buf_push(out, b2);
                    buf_append_u32le(out, disp);
                    out_i += 7;
                    continue;
                } else {
                    (*mpos)++;
                    buf_push(out, b0);
                    out_i += 1;
                    continue;
                }
            }
        }

        (*mpos)++;
        buf_push(out, b0);
        out_i++;
    }
    return (out->len - start_out == expected_len);
}

typedef struct {
    size_t raw_off;
    size_t raw_len;
    uint32_t rva;
    bool is_code;
} pe_slice_t;

bool tx_pe_x64_forward(const uint8_t *data, size_t len, kram_tx_out_t *out) {
    if (len < 1024) return false;

    bool is_pe = (data[0] == 'M' && data[1] == 'Z');
    bool is_x64 = false;
    uint32_t image_bound = (uint32_t)(len < 0x10000000u ? len * 4 : 0x40000000u);

    pe_slice_t *code_secs = NULL;
    size_t n_code = 0;

    if (is_pe) {
        uint32_t pe_off = rd_u32le(data + 0x3C);
        if (pe_off + 24 <= len && memcmp(data + pe_off, "PE\0\0", 4) == 0) {
            uint16_t machine = rd_u16le(data + pe_off + 4);
            uint16_t nsec    = rd_u16le(data + pe_off + 6);
            uint16_t opt_sz  = rd_u16le(data + pe_off + 20);
            is_x64 = (machine == 0x8664);

            if (opt_sz >= 60 && pe_off + 24 + opt_sz <= len) {
                uint32_t size_of_image = rd_u32le(data + pe_off + 24 + 56);
                if (size_of_image > 0 && size_of_image < 0x40000000u) {
                    image_bound = size_of_image;
                }
            }

            size_t sec_tbl = (size_t)pe_off + 24 + opt_sz;
            if (nsec > 0 && nsec <= 128 && sec_tbl + (size_t)nsec * 40 <= len) {
                code_secs = (pe_slice_t *)calloc(nsec, sizeof(pe_slice_t));
                for (uint16_t s = 0; s < nsec; s++) {
                    const uint8_t *sh = data + sec_tbl + (size_t)s * 40;
                    uint32_t va  = rd_u32le(sh + 12);
                    uint32_t rsz = rd_u32le(sh + 16);
                    uint32_t rpt = rd_u32le(sh + 20);
                    uint32_t chr = rd_u32le(sh + 36);
                    bool exec = ((chr & 0x00000020u) != 0) || ((chr & 0x20000000u) != 0);
                    if (exec && rsz >= 256 && (uint64_t)rpt + rsz <= len) {
                        code_secs[n_code].raw_off = rpt;
                        code_secs[n_code].raw_len = rsz;
                        code_secs[n_code].rva = va;
                        code_secs[n_code].is_code = true;
                        n_code++;
                    }
                }
                /* Sort code sections by file offset */
                for (size_t i = 1; i < n_code; i++) {
                    pe_slice_t k = code_secs[i];
                    size_t j = i;
                    while (j > 0 && code_secs[j - 1].raw_off > k.raw_off) {
                        code_secs[j] = code_secs[j - 1];
                        j--;
                    }
                    code_secs[j] = k;
                }
            }
        }
    } else if (len >= 64 && memcmp(data, "\x7F" "ELF", 4) == 0) {
        is_x64 = (data[4] == 2);
    }

    /* Build full disjoint partition of [0..len) into code & data slices */
    pe_slice_t *slices = (pe_slice_t *)calloc(n_code * 2 + 2, sizeof(pe_slice_t));
    size_t n_slices = 0;
    if (n_code > 0) {
        size_t cur = 0;
        for (size_t i = 0; i < n_code; i++) {
            if (code_secs[i].raw_off < cur) continue; /* skip overlapping */
            if (code_secs[i].raw_off > cur) {
                slices[n_slices].raw_off = cur;
                slices[n_slices].raw_len = code_secs[i].raw_off - cur;
                slices[n_slices].rva = 0;
                slices[n_slices].is_code = false;
                n_slices++;
            }
            slices[n_slices++] = code_secs[i];
            cur = code_secs[i].raw_off + code_secs[i].raw_len;
        }
        if (cur < len) {
            slices[n_slices].raw_off = cur;
            slices[n_slices].raw_len = len - cur;
            slices[n_slices].rva = 0;
            slices[n_slices].is_code = false;
            n_slices++;
        }
    } else {
        /* Fallback: treat whole file as code slice */
        slices[0].raw_off = 0;
        slices[0].raw_len = len;
        slices[0].rva = 0;
        slices[0].is_code = true;
        n_slices = 1;
    }
    free(code_secs);

    kram_buf_t main_code, call_t, jmp_t, rip_t, flag_bytes, data_sec;
    buf_init_cap(&main_code, len / 2 + 64);
    buf_init_cap(&call_t, len / 16 + 64);
    buf_init_cap(&jmp_t, len / 16 + 64);
    buf_init_cap(&rip_t, len / 16 + 64);
    buf_init_cap(&flag_bytes, len / 64 + 64);
    buf_init_cap(&data_sec, len / 2 + 64);

    bitw_t bw;
    bitw_init(&bw, &flag_bytes);

    tx_out_init(out, TX_PE_X64);
    buf_push(&out->meta, is_x64 ? 1 : 0);
    buf_write_uvarint(&out->meta, n_slices);

    for (size_t i = 0; i < n_slices; i++) {
        buf_push(&out->meta, slices[i].is_code ? 1 : 0);
        buf_write_uvarint(&out->meta, slices[i].raw_len);
        buf_append_u32le(&out->meta, slices[i].rva);
        if (slices[i].is_code) {
            encode_code_slice(data + slices[i].raw_off, slices[i].raw_len,
                              slices[i].rva, image_bound, is_x64,
                              &main_code, &call_t, &jmp_t, &rip_t, &bw);
        } else {
            buf_append(&data_sec, data + slices[i].raw_off, slices[i].raw_len);
        }
    }
    bitw_flush(&bw);
    free(slices);

    /* Keep streams cleanly segregated by statistical class! */
    tx_out_add_stream(out, SCLASS_EXECUTABLE_CODE, &main_code);
    tx_out_add_stream(out, SCLASS_EXECUTABLE_CODE, &call_t);
    tx_out_add_stream(out, SCLASS_EXECUTABLE_CODE, &jmp_t);
    tx_out_add_stream(out, SCLASS_EXECUTABLE_CODE, &rip_t);
    tx_out_add_stream(out, SCLASS_COLUMN_SMALL_IDS, &flag_bytes);
    tx_out_add_stream(out, SCLASS_EXECUTABLE_DATA, &data_sec);
    return true;
}

bool tx_pe_x64_inverse(const uint8_t *meta, size_t mlen, const kram_buf_t *streams, size_t ns, kram_buf_t *out) {
    if (ns != 6 || mlen < 2) return false;
    size_t mpos = 0;
    bool is_x64 = (meta[mpos++] != 0);
    uint64_t n_slices = 0;
    if (!buf_read_uvarint(meta, mlen, &mpos, &n_slices)) return false;

    size_t mc_pos = 0, ct_pos = 0, jt_pos = 0, rt_pos = 0, ds_pos = 0;
    bitr_t br;
    bitr_init(&br, streams[4].data, streams[4].len);

    for (uint64_t i = 0; i < n_slices; i++) {
        if (mpos >= mlen) return false;
        bool is_code = (meta[mpos++] != 0);
        uint64_t slen = 0;
        if (!buf_read_uvarint(meta, mlen, &mpos, &slen)) return false;
        if (mpos + 4 > mlen) return false;
        uint32_t rva = rd_u32le(meta + mpos); mpos += 4;

        if (is_code) {
            if (!decode_code_slice((size_t)slen, rva, is_x64,
                                   streams[0].data, streams[0].len, &mc_pos,
                                   streams[1].data, streams[1].len, &ct_pos,
                                   streams[2].data, streams[2].len, &jt_pos,
                                   streams[3].data, streams[3].len, &rt_pos,
                                   &br, out)) {
                return false;
            }
        } else {
            if (ds_pos + slen > streams[5].len) return false;
            buf_append(out, streams[5].data + ds_pos, (size_t)slen);
            ds_pos += (size_t)slen;
        }
    }

    return (mc_pos == streams[0].len && ct_pos == streams[1].len &&
            jt_pos == streams[2].len && rt_pos == streams[3].len &&
            ds_pos == streams[5].len);
}
