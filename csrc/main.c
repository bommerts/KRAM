#include "kram.h"
#ifdef _WIN32
#include <windows.h>
#endif

/* ============================================================================
 * KRAM Pure C Command-Line Interface (.kram, .krm, .zip, .rar, .arj)
 * ============================================================================ */

static void print_usage(void) {
    printf("KRAM v" KRAM_APP_VERSION " (Lossless Multi-Format Archiver + Direct CUDA Neural Engine)\n"
           "Formats: .kram / .krm (KRAM), .zip (ZIP/ZIP64), .rar (RAR5/RAR4), .arj (ARJ)\n\n"
           "Usage:\n"
           "  kram pack <input> <output.kram|.krm|.zip|.rar|.arj> [--format kram|krm|zip|rar|arj] [--mode fast|balanced|max|neural] [--model Qwen/Qwen2.5-0.5B|1.5B|3B] [--fp8|--bf16] [--ctx 512|1024]\n"
           "  kram unpack <archive> <output_dir>\n"
           "  kram verify <archive>\n"
           "  kram info <archive>   (alias: list)\n"
           "  kram convert <in_archive> <out_archive> [--format kram|krm|zip|rar|arj] [--mode ...]\n"
#ifdef _WIN32
           "  kram gui [folder_or_archive]       (launches kramgui.exe desktop app)\n"
#endif
           "  kram bench [corpus_dir] [--modes fast,balanced,max,neural] [--model ...] [--fp8|--bf16] [--ctx 512|1024]\n"
           "  kram --version\n");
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
    kram_arc_fmt_t fmt = ARC_FMT_AUTO;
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
        } else if ((strcmp(argv[i], "--format") == 0 || strcmp(argv[i], "-f") == 0) && i + 1 < argc) {
            fmt = arc_fmt_parse(argv[++i]);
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
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0 || strcmp(cmd, "version") == 0) {
        printf("kram %s\n", KRAM_APP_VERSION);
        return 0;
    } else if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        print_usage();
        return 0;
    } else if (strcmp(cmd, "pack") == 0) {
        if (npos < 2) { print_usage(); return 1; }
        rc = kram_arc_pack(pos[0], pos[1], fmt, mode, &nopts, NULL, false) ? 0 : 1;
    } else if (strcmp(cmd, "unpack") == 0 || strcmp(cmd, "extract") == 0) {
        if (npos < 2) { print_usage(); return 1; }
        rc = kram_arc_unpack(pos[0], pos[1], NULL, false) ? 0 : 1;
    } else if (strcmp(cmd, "verify") == 0 || strcmp(cmd, "test") == 0) {
        if (npos < 1) { print_usage(); return 1; }
        rc = kram_arc_unpack(pos[0], NULL, NULL, false) ? 0 : 1;
    } else if (strcmp(cmd, "info") == 0 || strcmp(cmd, "list") == 0) {
        if (npos < 1) { print_usage(); return 1; }
        rc = kram_arc_info(pos[0]) ? 0 : 1;
    } else if (strcmp(cmd, "convert") == 0) {
        if (npos < 2) { print_usage(); return 1; }
        rc = kram_arc_convert(pos[0], pos[1], fmt, mode, &nopts) ? 0 : 1;
    } else if (strcmp(cmd, "gui") == 0) {
#ifdef _WIN32
        char exe_dir[MAX_PATH * 2] = {0}, gui_exe[MAX_PATH * 2] = {0}, args[MAX_PATH * 2] = {0};
        GetModuleFileNameA(NULL, exe_dir, sizeof(exe_dir));
        char *sl = strrchr(exe_dir, '\\');
        if (sl) sl[1] = '\0';
        snprintf(gui_exe, sizeof(gui_exe), "%skramgui.exe", exe_dir);
        if (npos >= 1) snprintf(args, sizeof(args), "\"%s\"", pos[0]);
        STARTUPINFOA si = { sizeof(si) };
        PROCESS_INFORMATION pi = {0};
        char cmdline[MAX_PATH * 4];
        snprintf(cmdline, sizeof(cmdline), "\"%s\" %s", gui_exe, args);
        if (CreateProcessA(gui_exe, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            rc = 0;
        } else {
            fprintf(stderr, "Error: could not launch %s\n", gui_exe);
            rc = 1;
        }
#else
        fprintf(stderr, "Desktop GUI is currently Windows-only; use CLI subcommands (pack, unpack, verify, info, convert).\n");
        rc = 1;
#endif
    } else if (strcmp(cmd, "bench") == 0) {
        const char *corpus = (npos >= 1) ? pos[0] : "bench/corpus";
        rc = kram_run_bench(corpus, modes_csv, nopts.model_spec, nopts.use_fp8, nopts.chunk_len);
    } else {
        print_usage();
        rc = 1;
    }

    kram_neural_shutdown();
    return rc;
}
