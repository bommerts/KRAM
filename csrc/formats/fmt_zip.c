#include "kram.h"
#include "zlib.h"
#ifdef _WIN32
#include <windows.h>
#endif

/* ============================================================================
 * Pure C ZIP / ZIP64 Archive Reader & Writer (.zip)
 * - Parallel per-file Deflate (levels 1/6/9 via vendored zlib) + Store
 * - Full ZIP64 support, Central Directory parsing, Data Descriptors, CRC32
 * ============================================================================ */

#define ZIP_SIG_LFH    0x04034B50u
#define ZIP_SIG_CDH    0x02014B50u
#define ZIP_SIG_EOCD   0x06054B50u
#define ZIP_SIG_Z64END 0x06064B50u
#define ZIP_SIG_Z64LOC 0x07064B50u

#define ZIP_METHOD_STORE   0
#define ZIP_METHOD_DEFLATE 8

/* ============================================================================
 * ZIP Writer (Parallel Compress + ZIP64-Capable Assembly)
 * ============================================================================ */
typedef struct {
    kram_buf_t comp;
    uint64_t raw_size;
    uint32_t crc;
    uint16_t method;
    bool ok;
} zip_pack_work_t;

typedef struct {
    const kram_in_list_t *list;
    zip_pack_work_t *work;
    int level;
    kram_prog_span_t *span;
} zip_pack_ctx_t;

static void par_zip_compress(size_t i, void *arg) {
    zip_pack_ctx_t *ctx = (zip_pack_ctx_t *)arg;
    zip_pack_work_t *w = &ctx->work[i];
    buf_init(&w->comp);

    kram_buf_t raw;
    buf_init(&raw);
    if (!kram_read_file(ctx->list->items[i].full_path, &raw)) {
        w->ok = false;
        buf_free(&raw);
        return;
    }

    w->raw_size = raw.len;
    w->crc = kram_crc32(raw.data, raw.len);
    w->method = ZIP_METHOD_STORE;

    uint64_t reported = 0;
    if (raw.len > 0 && ctx->level > 0) {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (deflateInit2(&zs, ctx->level, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
            uLong bound = deflateBound(&zs, (uLong)raw.len);
            kram_buf_t def;
            buf_init_cap(&def, (size_t)bound + 64);
            int ret = Z_OK;
            size_t offset = 0;
            while (offset < raw.len && ret == Z_OK) {
                size_t slice = raw.len - offset;
                if (slice > 262144) slice = 262144;
                zs.next_in = raw.data + offset;
                zs.avail_in = (uInt)slice;
                int flush = (offset + slice == raw.len) ? Z_FINISH : Z_NO_FLUSH;
                for (;;) {
                    buf_reserve(&def, 65536);
                    zs.next_out = def.data + def.len;
                    size_t avail = def.cap - def.len;
                    zs.avail_out = (avail > 0x40000000u) ? 0x40000000u : (uInt)avail;
                    size_t before = zs.avail_out;
                    ret = deflate(&zs, flush);
                    def.len += before - zs.avail_out;
                    if (ret != Z_OK) break;
                    if (flush == Z_NO_FLUSH && zs.avail_in == 0) break;
                }
                offset += slice;
                kram_prog_span_add(ctx->span, (uint64_t)slice);
                reported += (uint64_t)slice;
            }
            deflateEnd(&zs);
            if (ret == Z_STREAM_END && def.len < raw.len) {
                if ((uint64_t)raw.len > reported) kram_prog_span_add(ctx->span, (uint64_t)raw.len - reported);
                kram_prog_span_add(ctx->span, 4096ULL);
                w->comp = def;
                w->method = ZIP_METHOD_DEFLATE;
                buf_free(&raw);
                w->ok = true;
                return;
            }
            buf_free(&def);
        }
    }

    if ((uint64_t)raw.len > reported) kram_prog_span_add(ctx->span, (uint64_t)raw.len - reported);
    kram_prog_span_add(ctx->span, 4096ULL);
    w->comp = raw;
    w->method = ZIP_METHOD_STORE;
    w->ok = true;
}

bool zip_arc_pack_list(const kram_in_list_t *fl_in, const char *output_path, kram_mode_t mode,
                       kram_pack_stats_t *stats, bool quiet) {
    double t0 = kram_now_sec();
    if (!fl_in || fl_in->count == 0) return false;
    const kram_in_list_t fl = *fl_in;

    uint64_t total_units = 0;
    for (size_t i = 0; i < fl.count; i++) total_units += fl.items[i].size + 4096ULL;

    int level = (mode == MODE_FAST) ? 1 : (mode == MODE_BALANCED ? 6 : 9);
    zip_pack_work_t *work = (zip_pack_work_t *)calloc(fl.count, sizeof(zip_pack_work_t));
    kram_prog_span_t span;
    kram_prog_span_init(&span, 0.02, 0.90, total_units, "Compressing ZIP entries...");
    zip_pack_ctx_t ctx = { &fl, work, level, &span };
    kram_parallel_for(fl.count, kram_cpu_count(), par_zip_compress, &ctx);

    kram_progress_report(0.92, "Building ZIP directory...");

    uint64_t total_raw = 0;
    size_t est_size = 256;
    for (size_t i = 0; i < fl.count; i++) {
        if (!work[i].ok) {
            fprintf(stderr, "Error compressing file for ZIP: %s\n", fl.items[i].full_path);
            for (size_t j = 0; j < fl.count; j++) buf_free(&work[j].comp);
            free(work); return false;
        }
        total_raw += work[i].raw_size;
        est_size += 128 + strlen(fl.items[i].rel_path) * 2 + work[i].comp.len;
    }

    kram_buf_t out, cd;
    buf_init_cap(&out, est_size);
    buf_init_cap(&cd, fl.count * 96);

    bool need_zip64 = (fl.count >= 0xFFFFu);
    for (size_t i = 0; i < fl.count; i++) {
        const char *name = fl.items[i].rel_path;
        uint16_t nlen = (uint16_t)strlen(name);
        uint32_t dostime = fl.items[i].dos_time;
        uint16_t dos_t = (uint16_t)(dostime & 0xFFFFu);
        uint16_t dos_d = (uint16_t)(dostime >> 16);

        uint64_t lfh_off = out.len;
        uint64_t csz = work[i].comp.len;
        uint64_t usz = work[i].raw_size;
        bool entry_z64_sz = (csz >= 0xFFFFFFFFu || usz >= 0xFFFFFFFFu);
        bool entry_z64_off = (lfh_off >= 0xFFFFFFFFu);
        if (entry_z64_sz || entry_z64_off) need_zip64 = true;

        /* Local File Header */
        uint16_t ver_needed = (entry_z64_sz || entry_z64_off) ? 45 : 20;
        uint16_t flags = 0x0800; /* UTF-8 filename */
        uint16_t lfh_extra_len = entry_z64_sz ? 20 : 0;

        buf_append_u32le(&out, ZIP_SIG_LFH);
        buf_append_u16le(&out, ver_needed);
        buf_append_u16le(&out, flags);
        buf_append_u16le(&out, work[i].method);
        buf_append_u16le(&out, dos_t);
        buf_append_u16le(&out, dos_d);
        buf_append_u32le(&out, work[i].crc);
        buf_append_u32le(&out, entry_z64_sz ? 0xFFFFFFFFu : (uint32_t)csz);
        buf_append_u32le(&out, entry_z64_sz ? 0xFFFFFFFFu : (uint32_t)usz);
        buf_append_u16le(&out, nlen);
        buf_append_u16le(&out, lfh_extra_len);
        buf_append(&out, name, nlen);
        if (entry_z64_sz) {
            buf_append_u16le(&out, 0x0001);
            buf_append_u16le(&out, 16);
            buf_append_u64le(&out, usz);
            buf_append_u64le(&out, csz);
        }
        if (csz > 0) buf_append(&out, work[i].comp.data, (size_t)csz);
        buf_free(&work[i].comp);

        /* Central Directory Header */
        uint16_t cd_z64_body = (entry_z64_sz ? 16 : 0) + (entry_z64_off ? 8 : 0);
        uint16_t cd_extra_len = cd_z64_body ? (uint16_t)(4 + cd_z64_body) : 0;

        buf_append_u32le(&cd, ZIP_SIG_CDH);
        buf_append_u16le(&cd, (3u << 8) | ver_needed); /* Unix/portable creator */
        buf_append_u16le(&cd, ver_needed);
        buf_append_u16le(&cd, flags);
        buf_append_u16le(&cd, work[i].method);
        buf_append_u16le(&cd, dos_t);
        buf_append_u16le(&cd, dos_d);
        buf_append_u32le(&cd, work[i].crc);
        buf_append_u32le(&cd, entry_z64_sz ? 0xFFFFFFFFu : (uint32_t)csz);
        buf_append_u32le(&cd, entry_z64_sz ? 0xFFFFFFFFu : (uint32_t)usz);
        buf_append_u16le(&cd, nlen);
        buf_append_u16le(&cd, cd_extra_len);
        buf_append_u16le(&cd, 0); /* comment len */
        buf_append_u16le(&cd, 0); /* disk start */
        buf_append_u16le(&cd, 0); /* internal attr */
        buf_append_u32le(&cd, 0); /* external attr */
        buf_append_u32le(&cd, entry_z64_off ? 0xFFFFFFFFu : (uint32_t)lfh_off);
        buf_append(&cd, name, nlen);
        if (cd_z64_body > 0) {
            buf_append_u16le(&cd, 0x0001);
            buf_append_u16le(&cd, cd_z64_body);
            if (entry_z64_sz) {
                buf_append_u64le(&cd, usz);
                buf_append_u64le(&cd, csz);
            }
            if (entry_z64_off) buf_append_u64le(&cd, lfh_off);
        }
    }
    free(work);

    uint64_t cd_offset = out.len;
    uint64_t cd_size = cd.len;
    if (cd_offset >= 0xFFFFFFFFu || cd_size >= 0xFFFFFFFFu) need_zip64 = true;
    buf_append(&out, cd.data, cd.len);
    buf_free(&cd);

    if (need_zip64) {
        uint64_t z64_off = out.len;
        buf_append_u32le(&out, ZIP_SIG_Z64END);
        buf_append_u64le(&out, 44);
        buf_append_u16le(&out, 45);
        buf_append_u16le(&out, 45);
        buf_append_u32le(&out, 0);
        buf_append_u32le(&out, 0);
        buf_append_u64le(&out, fl.count);
        buf_append_u64le(&out, fl.count);
        buf_append_u64le(&out, cd_size);
        buf_append_u64le(&out, cd_offset);

        buf_append_u32le(&out, ZIP_SIG_Z64LOC);
        buf_append_u32le(&out, 0);
        buf_append_u64le(&out, z64_off);
        buf_append_u32le(&out, 1);
    }

    /* End of Central Directory */
    buf_append_u32le(&out, ZIP_SIG_EOCD);
    buf_append_u16le(&out, 0);
    buf_append_u16le(&out, 0);
    buf_append_u16le(&out, fl.count >= 0xFFFFu ? 0xFFFFu : (uint16_t)fl.count);
    buf_append_u16le(&out, fl.count >= 0xFFFFu ? 0xFFFFu : (uint16_t)fl.count);
    buf_append_u32le(&out, cd_size >= 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)cd_size);
    buf_append_u32le(&out, cd_offset >= 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)cd_offset);
    buf_append_u16le(&out, 0);

    bool wrote = kram_write_file_prog(output_path, out.data, out.len, 0.95, 0.05, "Writing ZIP archive...");
    double elapsed = kram_now_sec() - t0;

    if (stats) {
        stats->file_count = fl.count;
        stats->total_raw_bytes = total_raw;
        stats->archive_bytes = out.len;
        stats->dedup_saved_bytes = 0;
        stats->elapsed_sec = elapsed;
    }
    if (wrote) kram_progress_report(1.0, "Done");
    if (!quiet && wrote) {
        double mb = (double)total_raw / 1048576.0;
        double ratio = total_raw ? (100.0 * (double)out.len / (double)total_raw) : 0.0;
        printf("Packed ZIP %zu files (%.2f MB -> %.2f MB, %.2f%%) in %.2fs (%.1f MB/s) -> %s\n",
               fl.count, mb, (double)out.len / 1048576.0, ratio,
               elapsed, elapsed > 0 ? mb / elapsed : 0.0, output_path);
    }

    buf_free(&out);
    return wrote;
}

bool zip_arc_pack(const char *input_path, const char *output_path, kram_mode_t mode,
                  kram_pack_stats_t *stats, bool quiet) {
    kram_in_list_t fl;
    if (!kram_collect_inputs(input_path, &fl)) return false;
    bool ok = zip_arc_pack_list(&fl, output_path, mode, stats, quiet);
    kram_in_list_free(&fl);
    return ok;
}

/* ============================================================================
 * ZIP Reader (Central Directory + ZIP64 + Parallel Inflate + CRC32)
 * ============================================================================ */
typedef struct {
    char *name;
    uint16_t method;
    uint16_t flags;
    uint32_t crc32;
    uint64_t comp_size;
    uint64_t uncomp_size;
    uint64_t lfh_offset;
    bool is_dir;
} zip_entry_t;

static bool zip_parse_cd(const uint8_t *data, size_t len, zip_entry_t **out_entries, size_t *out_count) {
    *out_entries = NULL;
    *out_count = 0;
    if (len < 22) return false;

    /* Locate EOCD scanning backwards up to 65535 + 22 bytes */
    size_t min_pos = (len > 65557) ? (len - 65557) : 0;
    size_t eocd_pos = (size_t)-1;
    for (size_t p = len - 22; ; p--) {
        if (rd_u32le(data + p) == ZIP_SIG_EOCD) {
            uint16_t clen = rd_u16le(data + p + 20);
            if (p + 22 + clen == len) { eocd_pos = p; break; }
        }
        if (p == min_pos) break;
    }
    if (eocd_pos == (size_t)-1) return false;

    uint64_t n_entries = rd_u16le(data + eocd_pos + 10);
    uint64_t cd_size   = rd_u32le(data + eocd_pos + 12);
    uint64_t cd_offset = rd_u32le(data + eocd_pos + 16);

    /* Check ZIP64 EOCD Locator immediately preceding EOCD */
    if (eocd_pos >= 20 && rd_u32le(data + eocd_pos - 20) == ZIP_SIG_Z64LOC) {
        uint64_t z64_off = rd_u64le(data + eocd_pos - 12);
        if (z64_off + 56 <= len && rd_u32le(data + z64_off) == ZIP_SIG_Z64END) {
            n_entries = rd_u64le(data + z64_off + 32);
            cd_size   = rd_u64le(data + z64_off + 40);
            cd_offset = rd_u64le(data + z64_off + 48);
        }
    }

    if (cd_offset + cd_size > len) return false;
    zip_entry_t *entries = n_entries ? (zip_entry_t *)calloc((size_t)n_entries, sizeof(zip_entry_t)) : NULL;
    size_t pos = (size_t)cd_offset;
    size_t parsed = 0;

    for (uint64_t i = 0; i < n_entries; i++) {
        if (pos + 46 > len || rd_u32le(data + pos) != ZIP_SIG_CDH) {
            for (size_t j = 0; j < parsed; j++) free(entries[j].name);
            free(entries); return false;
        }
        zip_entry_t *e = &entries[parsed];
        e->flags       = rd_u16le(data + pos + 8);
        e->method      = rd_u16le(data + pos + 10);
        e->crc32       = rd_u32le(data + pos + 16);
        e->comp_size   = rd_u32le(data + pos + 20);
        e->uncomp_size = rd_u32le(data + pos + 24);
        uint16_t nlen  = rd_u16le(data + pos + 28);
        uint16_t elen  = rd_u16le(data + pos + 30);
        uint16_t clen  = rd_u16le(data + pos + 32);
        e->lfh_offset  = rd_u32le(data + pos + 42);
        pos += 46;
        if (pos + nlen + elen + clen > len) {
            for (size_t j = 0; j < parsed; j++) free(entries[j].name);
            free(entries); return false;
        }

        e->name = (char *)malloc((size_t)nlen + 1);
        memcpy(e->name, data + pos, nlen);
        e->name[nlen] = '\0';
        for (uint16_t k = 0; k < nlen; k++) if (e->name[k] == '\\') e->name[k] = '/';
        e->is_dir = (nlen > 0 && e->name[nlen - 1] == '/');
        pos += nlen;

        /* Parse ZIP64 extra field if present */
        size_t ep = pos, eend = pos + elen;
        while (ep + 4 <= eend) {
            uint16_t eid = rd_u16le(data + ep);
            uint16_t esz = rd_u16le(data + ep + 2);
            ep += 4;
            if (ep + esz > eend) break;
            if (eid == 0x0001) {
                size_t zp = ep;
                if (e->uncomp_size == 0xFFFFFFFFu && zp + 8 <= ep + esz) { e->uncomp_size = rd_u64le(data + zp); zp += 8; }
                if (e->comp_size   == 0xFFFFFFFFu && zp + 8 <= ep + esz) { e->comp_size   = rd_u64le(data + zp); zp += 8; }
                if (e->lfh_offset  == 0xFFFFFFFFu && zp + 8 <= ep + esz) { e->lfh_offset  = rd_u64le(data + zp); zp += 8; }
            }
            ep += esz;
        }
        pos += elen + clen;
        parsed++;
    }

    *out_entries = entries;
    *out_count = parsed;
    return true;
}

typedef struct {
    const uint8_t *file_data;
    size_t file_len;
    const zip_entry_t *entries;
    const char *out_dir;
    bool *ok_flags;
} zip_unpack_ctx_t;

static void par_zip_unpack(size_t i, void *arg) {
    zip_unpack_ctx_t *ctx = (zip_unpack_ctx_t *)arg;
    const zip_entry_t *e = &ctx->entries[i];
    if (e->is_dir) {
        if (ctx->out_dir) {
            char dst[MAX_PATH * 2];
            if (kram_safe_out_path(ctx->out_dir, e->name, dst, sizeof(dst))) {
                kram_mkdirs_for_file(dst);
                kram_mkdir(dst);
            }
        }
        ctx->ok_flags[i] = true;
        return;
    }
    if (e->flags & 1) {
        fprintf(stderr, "Error: encrypted ZIP entry unsupported: %s\n", e->name);
        ctx->ok_flags[i] = false;
        return;
    }
    if (e->lfh_offset + 30 > ctx->file_len || rd_u32le(ctx->file_data + e->lfh_offset) != ZIP_SIG_LFH) {
        ctx->ok_flags[i] = false;
        return;
    }
    uint16_t lfh_nlen = rd_u16le(ctx->file_data + e->lfh_offset + 26);
    uint16_t lfh_elen = rd_u16le(ctx->file_data + e->lfh_offset + 28);
    uint64_t data_off = e->lfh_offset + 30 + lfh_nlen + lfh_elen;
    if (data_off + e->comp_size > ctx->file_len) {
        ctx->ok_flags[i] = false;
        return;
    }

    kram_buf_t out;
    buf_init_cap(&out, (size_t)e->uncomp_size);
    const uint8_t *src = ctx->file_data + data_off;

    if (e->method == ZIP_METHOD_STORE) {
        if (e->comp_size != e->uncomp_size) { buf_free(&out); ctx->ok_flags[i] = false; return; }
        if (e->uncomp_size > 0) buf_append(&out, src, (size_t)e->uncomp_size);
    } else if (e->method == ZIP_METHOD_DEFLATE) {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, -15) != Z_OK) { buf_free(&out); ctx->ok_flags[i] = false; return; }
        size_t rem_in = (size_t)e->comp_size;
        const uint8_t *pin = src;
        int ret = Z_OK;
        while (ret == Z_OK) {
            if (zs.avail_in == 0 && rem_in > 0) {
                uInt chunk = (rem_in > 0x40000000u) ? 0x40000000u : (uInt)rem_in;
                zs.next_in = (Bytef *)pin;
                zs.avail_in = chunk;
                pin += chunk;
                rem_in -= chunk;
            }
            buf_reserve(&out, 65536);
            zs.next_out = out.data + out.len;
            size_t avail = out.cap - out.len;
            zs.avail_out = (avail > 0x40000000u) ? 0x40000000u : (uInt)avail;
            size_t before = zs.avail_out;
            ret = inflate(&zs, Z_NO_FLUSH);
            out.len += before - zs.avail_out;
            if (ret == Z_BUF_ERROR && rem_in == 0) break;
        }
        inflateEnd(&zs);
        if (ret != Z_STREAM_END || out.len != e->uncomp_size) {
            fprintf(stderr, "Error: ZIP inflate failed on %s (ret=%d, got=%zu, exp=%llu)\n",
                    e->name, ret, out.len, (unsigned long long)e->uncomp_size);
            buf_free(&out); ctx->ok_flags[i] = false; return;
        }
    } else {
        fprintf(stderr, "Error: unsupported ZIP compression method %u on %s\n", e->method, e->name);
        buf_free(&out); ctx->ok_flags[i] = false; return;
    }

    uint32_t crc = kram_crc32(out.data, out.len);
    if (crc != e->crc32) {
        fprintf(stderr, "Error: ZIP CRC32 mismatch on %s (got %08X, exp %08X)\n", e->name, crc, e->crc32);
        buf_free(&out); ctx->ok_flags[i] = false; return;
    }

    bool ok = true;
    if (ctx->out_dir) {
        char dst[MAX_PATH * 2];
        ok = kram_safe_out_path(ctx->out_dir, e->name, dst, sizeof(dst)) &&
             kram_write_file(dst, out.data, out.len);
    }
    buf_free(&out);
    ctx->ok_flags[i] = ok;
}

bool zip_arc_unpack(const char *archive_path, const char *output_dir_or_null,
                    kram_unpack_stats_t *stats, bool quiet) {
    double t0 = kram_now_sec();
    kram_buf_t fbuf;
    buf_init(&fbuf);
    if (!kram_read_file(archive_path, &fbuf)) {
        fprintf(stderr, "Error: cannot read ZIP archive: %s\n", archive_path);
        return false;
    }
    zip_entry_t *entries = NULL;
    size_t count = 0;
    if (!zip_parse_cd(fbuf.data, fbuf.len, &entries, &count)) {
        fprintf(stderr, "Error: invalid ZIP archive: %s\n", archive_path);
        buf_free(&fbuf);
        return false;
    }

    bool *ok_flags = count ? (bool *)calloc(count, sizeof(bool)) : NULL;
    zip_unpack_ctx_t ctx = { fbuf.data, fbuf.len, entries, output_dir_or_null, ok_flags };
    kram_parallel_for(count, kram_cpu_count(), par_zip_unpack, &ctx);

    size_t files_total = 0, files_ok = 0;
    uint64_t total_raw = 0;
    bool all_ok = true;
    for (size_t i = 0; i < count; i++) {
        if (!entries[i].is_dir) {
            files_total++;
            total_raw += entries[i].uncomp_size;
            if (ok_flags[i]) files_ok++;
            else all_ok = false;
        } else if (!ok_flags[i]) {
            all_ok = false;
        }
        free(entries[i].name);
    }
    free(entries);
    free(ok_flags);
    buf_free(&fbuf);

    double elapsed = kram_now_sec() - t0;
    if (stats) {
        stats->file_count = files_total;
        stats->verified_ok = files_ok;
        stats->total_raw_bytes = total_raw;
        stats->elapsed_sec = elapsed;
    }
    if (!quiet) {
        double mb = (double)total_raw / 1048576.0;
        printf("%s ZIP %zu/%zu files (%.2f MB) in %.2fs (%.1f MB/s)\n",
               output_dir_or_null ? "Unpacked" : "Verified",
               files_ok, files_total, mb, elapsed, elapsed > 0 ? mb / elapsed : 0.0);
    }
    return all_ok;
}

bool zip_arc_info(const char *archive_path) {
    kram_buf_t fbuf;
    buf_init(&fbuf);
    if (!kram_read_file(archive_path, &fbuf)) {
        fprintf(stderr, "Error: cannot read ZIP archive: %s\n", archive_path);
        return false;
    }
    zip_entry_t *entries = NULL;
    size_t count = 0;
    if (!zip_parse_cd(fbuf.data, fbuf.len, &entries, &count)) {
        fprintf(stderr, "Error: invalid ZIP archive: %s\n", archive_path);
        buf_free(&fbuf);
        return false;
    }
    uint64_t total_raw = 0;
    size_t files = 0;
    for (size_t i = 0; i < count; i++) {
        if (!entries[i].is_dir) { files++; total_raw += entries[i].uncomp_size; }
    }
    printf("ZIP Archive: %s (%zu files, %.2f MB raw -> %.2f MB archive, %.2f%%)\n",
           archive_path, files, (double)total_raw / 1048576.0, (double)fbuf.len / 1048576.0,
           total_raw ? 100.0 * (double)fbuf.len / (double)total_raw : 0.0);
    printf("  %-8s %12s %12s %8s %8s  %s\n", "Method", "Raw Bytes", "Comp Bytes", "Ratio", "CRC32", "Name");
    for (size_t i = 0; i < count; i++) {
        const zip_entry_t *e = &entries[i];
        if (!e->is_dir) {
            const char *m = (e->method == 0) ? "Store" : (e->method == 8 ? "Deflate" : "Other");
            printf("  %-8s %12llu %12llu %7.2f%% %08X  %s\n",
                   m, (unsigned long long)e->uncomp_size, (unsigned long long)e->comp_size,
                   e->uncomp_size ? 100.0 * (double)e->comp_size / (double)e->uncomp_size : 0.0,
                   e->crc32, e->name);
        }
        free(entries[i].name);
    }
    free(entries);
    buf_free(&fbuf);
    return true;
}

bool zip_arc_list(const char *archive_path, kram_arc_listing_t *out) {
    memset(out, 0, sizeof(*out));
    kram_buf_t fbuf;
    buf_init(&fbuf);
    if (!kram_read_file(archive_path, &fbuf)) return false;
    zip_entry_t *entries = NULL;
    size_t count = 0;
    if (!zip_parse_cd(fbuf.data, fbuf.len, &entries, &count)) { buf_free(&fbuf); return false; }

    out->fmt = ARC_FMT_ZIP;
    snprintf(out->format_detail, sizeof(out->format_detail), "ZIP/ZIP64");
    out->archive_bytes = fbuf.len;
    out->n_entries = count;
    if (count > 0) {
        out->entries = (kram_list_entry_t *)calloc(count, sizeof(kram_list_entry_t));
        for (size_t i = 0; i < count; i++) {
            out->entries[i].path = entries[i].name; /* transfer ownership */
            out->entries[i].raw_size = entries[i].uncomp_size;
            out->entries[i].packed_size = entries[i].comp_size;
            out->entries[i].checksum = entries[i].crc32;
            out->entries[i].is_dir = entries[i].is_dir;
            snprintf(out->entries[i].method, sizeof(out->entries[i].method), "%s",
                     entries[i].method == 0 ? "Store" : (entries[i].method == 8 ? "Deflate" : "Other"));
            if (!entries[i].is_dir) out->total_raw_bytes += entries[i].uncomp_size;
        }
    }
    free(entries);
    buf_free(&fbuf);
    return true;
}

bool zip_arc_extract_one(const char *archive_path, const char *entry_path, kram_buf_t *out) {
    buf_init(out);
    kram_buf_t fbuf;
    buf_init(&fbuf);
    if (!kram_read_file(archive_path, &fbuf)) return false;
    zip_entry_t *entries = NULL;
    size_t count = 0;
    if (!zip_parse_cd(fbuf.data, fbuf.len, &entries, &count)) { buf_free(&fbuf); return false; }

    bool ok = false;
    for (size_t i = 0; i < count; i++) {
        if (!entries[i].is_dir && _stricmp(entries[i].name, entry_path) == 0) {
            const zip_entry_t *e = &entries[i];
            if (!(e->flags & 1) && e->lfh_offset + 30 <= fbuf.len && rd_u32le(fbuf.data + e->lfh_offset) == ZIP_SIG_LFH) {
                uint16_t nlen = rd_u16le(fbuf.data + e->lfh_offset + 26);
                uint16_t elen = rd_u16le(fbuf.data + e->lfh_offset + 28);
                uint64_t off = e->lfh_offset + 30 + nlen + elen;
                if (off + e->comp_size <= fbuf.len) {
                    buf_reserve(out, (size_t)e->uncomp_size);
                    if (e->method == ZIP_METHOD_STORE && e->comp_size == e->uncomp_size) {
                        if (e->uncomp_size > 0) buf_append(out, fbuf.data + off, (size_t)e->uncomp_size);
                        ok = true;
                    } else if (e->method == ZIP_METHOD_DEFLATE) {
                        z_stream zs; memset(&zs, 0, sizeof(zs));
                        if (inflateInit2(&zs, -15) == Z_OK) {
                            zs.next_in = (Bytef *)(fbuf.data + off);
                            zs.avail_in = (uInt)e->comp_size;
                            int ret = Z_OK;
                            while (ret == Z_OK) {
                                buf_reserve(out, 65536);
                                zs.next_out = out->data + out->len;
                                size_t av = out->cap - out->len;
                                zs.avail_out = (av > 0x40000000u) ? 0x40000000u : (uInt)av;
                                size_t bef = zs.avail_out;
                                ret = inflate(&zs, Z_NO_FLUSH);
                                out->len += bef - zs.avail_out;
                                if (ret == Z_BUF_ERROR) break;
                            }
                            inflateEnd(&zs);
                            ok = (ret == Z_STREAM_END && out->len == e->uncomp_size);
                        }
                    }
                    if (ok && kram_crc32(out->data, out->len) != e->crc32) ok = false;
                }
            }
            break;
        }
    }
    for (size_t i = 0; i < count; i++) free(entries[i].name);
    free(entries);
    buf_free(&fbuf);
    if (!ok) buf_free(out);
    return ok;
}
