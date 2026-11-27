#include "kram.h"

/* ============================================================================
 * KRAM Pure C Command-Line Interface
 * ============================================================================ */

static void print_usage(void) {
    printf("KRAM v6 (100%% Pure C Lossless Archiver + Direct CUDA Neural Engine)\n\n"
           "Usage:\n"
           "  kram pack <input> <output.krm> [--mode fast|balanced|max|neural] [--model Qwen/Qwen2.5-0.5B|1.5B|3B] [--fp8|--bf16] [--ctx 512|1024]\n"
           "  kram unpack <archive.krm> <output_dir>\n"
           "  kram verify <archive.krm>\n"
           "  kram info <archive.krm>\n"
           "  kram bench [corpus_dir] [--modes fast,balanced,max,neural] [--model ...] [--fp8|--bf16] [--ctx 512|1024]\n");
}

static kram_mode_t parse_mode(const char *s) {
    if (_stricmp(s, "fast") == 0)     return MODE_FAST;
    if (_stricmp(s, "balanced") == 0) return MODE_BALANCED;
    if (_stricmp(s, "max") == 0)      return MODE_MAX;
    if (_stricmp(s, "neural") == 0)   return MODE_NEURAL;
    return MODE_BALANCED;
}

int main(int argc, char **argv) {
    if (argc < 2) { print_usage(); return 1; }

    const char *cmd = argv[1];
    kram_mode_t mode = MODE_BALANCED;
    kram_neural_opts_t nopts;
    nopts.model_spec = "Qwen/Qwen2.5-0.5B";
    nopts.chunk_len  = 512;
    nopts.batch_size = 0; /* auto-tuned per model & ctx */
    nopts.top_k      = 512;
    nopts.use_fp8    = 1;

    const char *modes_csv = NULL;
    const char *pos[4] = {0};
    int npos = 0;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            mode = parse_mode(argv[++i]);
        } else if (strcmp(argv[i], "--modes") == 0 && i + 1 < argc) {
            modes_csv = argv[++i];
        } else if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) {
            nopts.model_spec = argv[++i];
        } else if (strcmp(argv[i], "--ctx") == 0 && i + 1 < argc) {
            nopts.chunk_len = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--batch") == 0 && i + 1 < argc) {
            nopts.batch_size = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fp8") == 0) {
            nopts.use_fp8 = 1;
        } else if (strcmp(argv[i], "--bf16") == 0) {
            nopts.use_fp8 = 0;
        } else if (argv[i][0] != '-' && npos < 4) {
            pos[npos++] = argv[i];
        }
    }

    int rc = 0;
    if (strcmp(cmd, "pack") == 0) {
        if (npos < 2) { print_usage(); return 1; }
        rc = kram_pack(pos[0], pos[1], mode, &nopts, NULL, false) ? 0 : 1;
    } else if (strcmp(cmd, "unpack") == 0) {
        if (npos < 2) { print_usage(); return 1; }
        rc = kram_unpack(pos[0], pos[1], NULL, false) ? 0 : 1;
    } else if (strcmp(cmd, "verify") == 0) {
        if (npos < 1) { print_usage(); return 1; }
        rc = kram_unpack(pos[0], NULL, NULL, false) ? 0 : 1;
    } else if (strcmp(cmd, "info") == 0) {
        if (npos < 1) { print_usage(); return 1; }
        rc = kram_info(pos[0]) ? 0 : 1;
    } else if (strcmp(cmd, "bench") == 0) {
        const char *corpus = (npos >= 1) ? pos[0] : "bench\\corpus";
        rc = kram_run_bench(corpus, modes_csv, nopts.model_spec, nopts.use_fp8, nopts.chunk_len);
    } else {
        print_usage();
        rc = 1;
    }

    kram_neural_shutdown();
    return rc;
}
