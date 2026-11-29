#include "neural_internal.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* ============================================================================
 * KRAM Pure C Qwen2.5 Config + Zero-Copy Memory-Mapped Safetensors Loader
 * Supports both single `model.safetensors` (0.5B, 1.5B) and sharded
 * `model-00001-of-00002.safetensors` + `model.safetensors.index.json` (3B)!
 * ============================================================================ */

static bool path_exists_file(const char *p) {
#ifdef _WIN32
    DWORD a = GetFileAttributesA(p);
    return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY));
#else
    struct stat st;
    return (stat(p, &st) == 0 && S_ISREG(st.st_mode));
#endif
}

bool qwen_resolve_snapshot(const char *model_spec, char out_dir[512]) {
    if (!model_spec || !model_spec[0]) return false;

    /* 1. Direct directory containing config.json */
    char test_cfg[600];
    snprintf(test_cfg, sizeof(test_cfg), "%s/config.json", model_spec);
    if (path_exists_file(test_cfg)) {
        snprintf(out_dir, 512, "%s", model_spec);
        return true;
    }

    /* 2. HuggingFace Hub cache: ~/.cache/huggingface/hub/models--<org>--<name>/snapshots/<rev> */
#ifdef _WIN32
    const char *home = getenv("USERPROFILE");
#else
    const char *home = getenv("HOME");
#endif
    if (!home || !home[0]) return false;

    char repo_dir[256];
    snprintf(repo_dir, sizeof(repo_dir), "models--%s", model_spec);
    for (char *p = repo_dir; *p; p++) {
        if (*p == '/' || *p == '\\') {
            /* Replace single '/' with "--" */
            size_t tail_len = strlen(p + 1);
            memmove(p + 2, p + 1, tail_len + 1);
            p[0] = '-'; p[1] = '-';
            p++;
        }
    }

    bool found = false;
#ifdef _WIN32
    char snap_pat[600];
    snprintf(snap_pat, sizeof(snap_pat), "%s\\.cache\\huggingface\\hub\\%s\\snapshots\\*", home, repo_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(snap_pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.cFileName[0] == '.') continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            snprintf(out_dir, 512, "%s\\.cache\\huggingface\\hub\\%s\\snapshots\\%s", home, repo_dir, fd.cFileName);
            snprintf(test_cfg, sizeof(test_cfg), "%s/config.json", out_dir);
            if (path_exists_file(test_cfg)) {
                found = true;
                break;
            }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    char snap_root[600];
    snprintf(snap_root, sizeof(snap_root), "%s/.cache/huggingface/hub/%s/snapshots", home, repo_dir);
    DIR *d = opendir(snap_root);
    if (!d) return false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        snprintf(out_dir, 512, "%s/%s", snap_root, ent->d_name);
        snprintf(test_cfg, sizeof(test_cfg), "%s/config.json", out_dir);
        if (path_exists_file(test_cfg)) {
            found = true;
            break;
        }
    }
    closedir(d);
#endif
    return found;
}

static bool json_find_double(const char *s, const char *key, double *out) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(s, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p && *p != ':') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (strncmp(p, "true", 4) == 0) { *out = 1.0; return true; }
    if (strncmp(p, "false", 5) == 0) { *out = 0.0; return true; }
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p) return false;
    *out = v;
    return true;
}

static bool open_shard_mmap(const char *path, st_shard_t *sh, qwen_weights_t *w, int shard_idx) {
#ifdef _WIN32
    HANDLE hf = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < 16) { CloseHandle(hf); return false; }

    HANDLE hm = CreateFileMappingA(hf, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!hm) { CloseHandle(hf); return false; }
    const uint8_t *base = (const uint8_t *)MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0);
    if (!base) { CloseHandle(hm); CloseHandle(hf); return false; }

    uint64_t fsize = (uint64_t)fsz.QuadPart;
    uint64_t hdr_len = rd_u64le(base);
    if (8 + hdr_len > fsize) {
        UnmapViewOfFile(base); CloseHandle(hm); CloseHandle(hf); return false;
    }

    sh->hfile = hf;
    sh->hmap = hm;
    sh->base = base;
    sh->file_size = fsize;
    sh->data_base_off = 8 + hdr_len;
#else
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 16) { close(fd); return false; }
    uint64_t fsize = (uint64_t)st.st_size;
    void *mapped = mmap(NULL, (size_t)fsize, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (mapped == MAP_FAILED) return false;
    const uint8_t *base = (const uint8_t *)mapped;
    uint64_t hdr_len = rd_u64le(base);
    if (8 + hdr_len > fsize) {
        munmap(mapped, (size_t)fsize);
        return false;
    }
    sh->hfile = NULL;
    sh->hmap = NULL;
    sh->base = base;
    sh->file_size = fsize;
    sh->data_base_off = 8 + hdr_len;
#endif

    /* Parse safetensors JSON header */
    const char *j = (const char *)(base + 8);
    size_t jlen = (size_t)hdr_len;
    size_t p = 0;
    while (p < jlen && j[p] != '{') p++;
    if (p < jlen) p++;

    size_t cap = w->n_tensors + 512;
    w->tensors = (st_tensor_t *)realloc(w->tensors, cap * sizeof(st_tensor_t));

    while (p < jlen) {
        while (p < jlen && (j[p] == ' ' || j[p] == '\t' || j[p] == '\r' || j[p] == '\n' || j[p] == ',')) p++;
        if (p >= jlen || j[p] == '}') break;
        if (j[p] != '"') { p++; continue; }
        p++;
        size_t ks = p;
        while (p < jlen && j[p] != '"') p++;
        size_t klen = p - ks;
        if (p < jlen) p++;
        while (p < jlen && j[p] != '{') p++;
        if (p >= jlen) break;
        size_t os = p;
        int depth = 0;
        while (p < jlen) {
            if (j[p] == '{') depth++;
            else if (j[p] == '}') { if (--depth == 0) { p++; break; } }
            p++;
        }
        size_t olen = p - os;

        if (klen == 12 && memcmp(j + ks, "__metadata__", 12) == 0) continue;

        /* Copy object substring temporarily for simple parsing */
        char obj[512];
        size_t cpy = olen < sizeof(obj) - 1 ? olen : sizeof(obj) - 1;
        memcpy(obj, j + os, cpy);
        obj[cpy] = '\0';

        if (w->n_tensors >= cap) {
            cap *= 2;
            w->tensors = (st_tensor_t *)realloc(w->tensors, cap * sizeof(st_tensor_t));
        }
        st_tensor_t *t = &w->tensors[w->n_tensors];
        memset(t, 0, sizeof(*t));
        t->name = (char *)malloc(klen + 1);
        memcpy(t->name, j + ks, klen);
        t->name[klen] = '\0';
        t->shard_idx = shard_idx;

        const char *dp = strstr(obj, "\"dtype\"");
        if (dp) {
            dp = strchr(dp + 7, '"');
            if (dp) {
                dp++;
                const char *de = strchr(dp, '"');
                if (de && (size_t)(de - dp) < sizeof(t->dtype)) {
                    memcpy(t->dtype, dp, (size_t)(de - dp));
                    t->dtype[de - dp] = '\0';
                }
            }
        }
        const char *sp = strstr(obj, "\"shape\"");
        if (sp) {
            sp = strchr(sp, '[');
            if (sp) {
                sp++;
                while (*sp && *sp != ']' && t->ndim < 4) {
                    while (*sp == ' ' || *sp == ',') sp++;
                    if (*sp == ']') break;
                    t->shape[t->ndim++] = strtoll(sp, (char **)&sp, 10);
                }
            }
        }
        const char *op = strstr(obj, "\"data_offsets\"");
        if (op) {
            op = strchr(op, '[');
            if (op) {
                op++;
                uint64_t o0 = strtoull(op, (char **)&op, 10);
                while (*op == ' ' || *op == ',') op++;
                uint64_t o1 = strtoull(op, (char **)&op, 10);
                t->data_off = o0;
                t->nbytes = o1 - o0;
            }
        }
        w->n_tensors++;
    }
    return true;
}

bool qwen_weights_open(const char *snapshot_dir, qwen_weights_t *w) {
    memset(w, 0, sizeof(*w));
    snprintf(w->snapshot_dir, sizeof(w->snapshot_dir), "%s", snapshot_dir);

    /* 1. Load config.json */
    char cfg_path[600];
    snprintf(cfg_path, sizeof(cfg_path), "%s/config.json", snapshot_dir);
    kram_buf_t cb; buf_init(&cb);
    if (!kram_read_file(cfg_path, &cb)) { buf_free(&cb); return false; }
    buf_push(&cb, 0);
    const char *cs = (const char *)cb.data;

    double v = 0;
    if (json_find_double(cs, "hidden_size", &v))         w->cfg.hidden_size = (int)v;
    if (json_find_double(cs, "intermediate_size", &v))   w->cfg.intermediate_size = (int)v;
    if (json_find_double(cs, "num_hidden_layers", &v))   w->cfg.num_layers = (int)v;
    if (json_find_double(cs, "num_attention_heads", &v)) w->cfg.num_q_heads = (int)v;
    if (json_find_double(cs, "num_key_value_heads", &v)) w->cfg.num_kv_heads = (int)v;
    if (json_find_double(cs, "vocab_size", &v))          w->cfg.vocab_size = (int)v;
    if (json_find_double(cs, "bos_token_id", &v))        w->cfg.bos_token_id = (int)v;
    else w->cfg.bos_token_id = 151643;
    if (json_find_double(cs, "tie_word_embeddings", &v)) w->cfg.tie_word_embeddings = (v > 0.5) ? 1 : 0;
    else w->cfg.tie_word_embeddings = 1;
    if (json_find_double(cs, "rms_norm_eps", &v))        w->cfg.rms_norm_eps = (float)v;
    else w->cfg.rms_norm_eps = 1e-6f;
    if (json_find_double(cs, "rope_theta", &v))          w->cfg.rope_theta = (float)v;
    else w->cfg.rope_theta = 1000000.0f;
    buf_free(&cb);

    if (w->cfg.hidden_size <= 0 || w->cfg.num_q_heads <= 0 || w->cfg.num_layers <= 0) return false;
    w->cfg.head_dim = w->cfg.hidden_size / w->cfg.num_q_heads;

    /* 2. Open single `model.safetensors` OR enumerate all `model-*.safetensors` shards */
    char single_path[600];
    snprintf(single_path, sizeof(single_path), "%s/model.safetensors", snapshot_dir);
    if (path_exists_file(single_path)) {
        w->shards = (st_shard_t *)calloc(1, sizeof(st_shard_t));
        w->n_shards = 1;
        if (!open_shard_mmap(single_path, &w->shards[0], w, 0)) {
            qwen_weights_close(w); return false;
        }
        return true;
    }

    /* Sharded model: scan `model-*.safetensors` */
    char shard_paths[32][600];
    int ns = 0;
#ifdef _WIN32
    char pat[600];
    snprintf(pat, sizeof(pat), "%s\\model-*.safetensors", snapshot_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (ns < 32 && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            snprintf(shard_paths[ns++], 600, "%s/%s", snapshot_dir, fd.cFileName);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(snapshot_dir);
    if (!d) return false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        size_t nl = strlen(ent->d_name);
        if (ns < 32 && nl > 18 && strncmp(ent->d_name, "model-", 6) == 0 &&
            strcmp(ent->d_name + nl - 12, ".safetensors") == 0) {
            snprintf(shard_paths[ns++], 600, "%s/%s", snapshot_dir, ent->d_name);
        }
    }
    closedir(d);
#endif
    if (ns == 0) return false;

    w->shards = (st_shard_t *)calloc((size_t)ns, sizeof(st_shard_t));
    w->n_shards = ns;
    for (int i = 0; i < ns; i++) {
        if (!open_shard_mmap(shard_paths[i], &w->shards[i], w, i)) {
            qwen_weights_close(w); return false;
        }
    }
    return true;
}

void qwen_weights_close(qwen_weights_t *w) {
    if (!w) return;
    for (size_t i = 0; i < w->n_tensors; i++) free(w->tensors[i].name);
    free(w->tensors);
    for (int i = 0; i < w->n_shards; i++) {
#ifdef _WIN32
        if (w->shards[i].base) UnmapViewOfFile(w->shards[i].base);
        if (w->shards[i].hmap) CloseHandle((HANDLE)w->shards[i].hmap);
        if (w->shards[i].hfile) CloseHandle((HANDLE)w->shards[i].hfile);
#else
        if (w->shards[i].base && w->shards[i].file_size > 0) {
            munmap((void *)w->shards[i].base, (size_t)w->shards[i].file_size);
        }
#endif
    }
    free(w->shards);
    memset(w, 0, sizeof(*w));
}

const uint8_t *qwen_tensor_ptr(const qwen_weights_t *w, const char *name, uint64_t *out_nbytes, int64_t out_shape[4]) {
    for (size_t i = 0; i < w->n_tensors; i++) {
        if (strcmp(w->tensors[i].name, name) == 0) {
            const st_tensor_t *t = &w->tensors[i];
            const st_shard_t *sh = &w->shards[t->shard_idx];
            if (out_nbytes) *out_nbytes = t->nbytes;
            if (out_shape) {
                for (int k = 0; k < 4; k++) out_shape[k] = (k < t->ndim) ? t->shape[k] : 1;
            }
            return sh->base + sh->data_base_off + t->data_off;
        }
    }
    return NULL;
}
