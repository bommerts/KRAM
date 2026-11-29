# KRAM v6 (`.krm`) — 100% Pure C Multi-Format Archiver + Direct CUDA Neural Engine

**KRAM** is a 100% bit-for-bit lossless compression format (`.krm`) and multi-format archiver written entirely in **pure C17** (zero Rust, zero Python, zero PyTorch, zero external CLI wrappers).

## Supported Archive Formats (100% Pure C)

| Format | Extension | Pack (Write) | Unpack / Verify / Info | Details |
|---|---|---|---|---|
| **KRAM** | `.krm` | Yes | Yes | Semantic transforms + FastCDC/BLAKE3 dedup + Zstd/LZMA2/rANS/CUDA LLM |
| **ZIP** | `.zip` | Yes | Yes | Parallel Deflate (L1/L6/L9) + Store, ZIP64, Data Descriptors, CRC32 |
| **RAR** | `.rar` | Yes (RAR5) | Yes (RAR5 & RAR4) | RAR5 LZSS+Huffman (LRU `old_dist[4]`, solid, Delta/E8/E8E9/ARM filters) + RAR4 (`v29`) |
| **ARJ** | `.arj` | Yes | Yes | Method 0 (Store), Methods 1–3 (26 KB LZSS + Block Huffman), Method 4 (Fastest LZSS) |

## Architecture

- **Core (`csrc/`)**:
  - `util.c`, `format.c`, `dedup.c` (Gear-hash FastCDC + BLAKE3 deduplication), `detector.c`, `backend.c` (`zstd`, `liblzma`, 4-way interleaved Order-0/Order-1 rANS, GPU neural dispatch), `archive.c`, `bench.c`, `main.c`
  - **Bit-Level rANS (`csrc/rans.c`)**: 4-way interleaved 32-bit rANS (Order-0 & 256-context Order-1) + bit-level magnitude-bucket signed `i64` columnar coder
- **Multi-Format Archive Engines (`csrc/formats/`)**:
  - `fmt_common.c`: Auto-detection (magic bytes + extension), shared length-limited canonical Huffman builder, safe extraction path sanitization, unified `pack`/`unpack`/`verify`/`info`/`convert` dispatcher
  - `fmt_zip.c`: Parallel pure C ZIP/ZIP64 reader & writer (vendored `zlib` raw Deflate + Store)
  - `fmt_rar.c`: Pure C RAR5 compressor & RAR5/RAR4 decompressor (headers, vint, CRC32/CRC16, LZSS+Huffman, filters)
  - `fmt_arj.c`: Pure C ARJ compressor & decompressor (Methods 0, 1–3, 4, header & data CRC32)
- **Reversible Domain Transforms (`csrc/transforms/`)**:
  - `tx_deflate.c`: Exact-recipe Deflate unwrapper for `.zip`/`.docx`/`.xlsx`/`.gz`/`.pdf` with recursive inner transforms
  - `tx_jpeg.c`: Self-verifying Baseline Sequential (`SOF0`) JPEG DCT-domain rANS re-coder
  - `tx_png_bmp.c`: PNG/BMP Sub-Green + MED (LOCO-I) channel planes
  - `tx_wav_float.c`: WAV Mid-Side + Levinson-Durbin Order-10 LPC + Golomb-Rice; Float32/64 adaptive predictor + byte-plane transpose
  - `tx_tabular.c`: Unified NDJSON/CSV/ServerLog columnar shredder with key-grouped delta, cross-column diff, ISO-UTC delta, IPv4 planes, and bit-level rANS
  - `tx_xml.c`: XML/HTML/SVG tag-template + attribute-slot + context-grouped text splitter
  - `tx_pe_x64.c`: Windows PE32/PE64 section splitter + bijective bitmask-flagged x86-64 branch/IAT/RIP-relative normalizer
  - `tx_delta.c`: Depth-1 line-level cross-file delta coding
- **Direct CUDA Neural Engine (`csrc/neural/`)**:
  - `bpe.c`: Pure C HuggingFace `tokenizer.json` byte-level BPE encoder/decoder
  - `safetensors.c`: Zero-copy Win32 mmap loader for single & sharded `.safetensors` (`Qwen2.5-0.5B`, `1.5B`, `3B`)
  - `cuda_neural.c`: Dynamically loads `nvcuda.dll`, `nvrtc64_120_0.dll`, `cublas64_12.dll`, `cublasLt64_12.dll`; NVRTC CUDA kernels (Tiled Warp-Shared Flash-GQA, deterministic Top-512 CDF, zero-sync on-GPU 64-bit rANS decode), FP8 E4M3 & BF16 Tensor Core `cublasLt`, CUDA Graphs, and 32-token cross-window KV warm-start

- **Native Pure C Win32 Desktop GUI & Explorer Integration (`csrc/gui/`)**:
  - `kramgui.exe`: WinRAR-inspired modern archive manager with **System / Light / Dark** theming on every window & modal dialog, 3-pane explorer (Places/Drives sidebar, custom-drawn ListView with inline color-coded compression ratio bars, Live Inspector & Zero-Extract Quick Preview), drag-and-drop, and non-blocking threaded progress windows
  - `shell_ext.c` (`KramShellExt.dll`) + `shell_pkg/AppxManifest.xml`: Pure C17 COM `IExplorerCommand` + Windows 11 Sparse Package for **top-level Windows 11 right-click menus** (above *"Show more options"*) showing dynamic selected file/folder names (`Add to "<name>.krm"`, `.zip`, `.rar`, `.arj`, `Extract to "<name>\"`, `Shrink to "<name>.krm"`) plus classic `HKCU` fallback & `.krm` file association (no admin required)

## Build (MSVC x64)

```bat
vendor\build_vendor.bat
build.bat
```

Produces **`kram.exe`** (CLI), **`kramgui.exe`** (Desktop GUI), and **`KramShellExt.dll`** (Windows 11 Explorer Shell Extension). *(For optional GPU `--mode neural`, place CUDA 12 runtime DLLs in `cuda_rt/` locally.)*

## Desktop GUI & Explorer Right-Click Menus

```bat
kramgui.exe                           # Open KRAM Explorer GUI
kramgui.exe archive.krm               # Open straight inside an archive (.krm/.zip/.rar/.arj)
kramgui.exe --register-shell          # Install Windows Explorer right-click menus (HKCU, no admin)
kramgui.exe --unregister-shell        # Remove Windows Explorer right-click menus
```

*(You can also install/remove Explorer right-click menus and switch between **System / Light / Dark** themes directly from the toolbar or `Tools -> Appearance & Explorer Right-Click Menus...` inside `kramgui.exe`.)*

## CLI Usage

```bat
kram pack <input> <output.krm|.zip|.rar|.arj> [--format krm|zip|rar|arj] [--mode fast|balanced|max|neural] [--model Qwen/Qwen2.5-0.5B|1.5B|3B] [--fp8|--bf16] [--ctx 512|1024]
kram unpack <archive> <output_dir>
kram verify <archive>
kram info <archive>
kram convert <in_archive> <out_archive> [--format krm|zip|rar|arj] [--mode fast|balanced|max|neural]
kram bench [corpus_dir] [--modes fast,balanced,max,neural] [--model ...] [--fp8|--bf16] [--ctx 512|1024]
```

## Verified KRAM (`.krm`) Results (556 Files / 54.15 MB Corpus — 100% BLAKE3 Bit-Exact)

| Workload | Raw | LZMA2-9 | Pure C KRAM v6 Best | vs LZMA2-9 | Mode |
|---|---:|---:|---:|---:|---|
| `01_office_nested` (20 DOCX/XLSX/GZ/PDF) | 1.21 MB | 1,217,988 B | **480,886 B** (486,481 B CPU) | **-60.5%** | Neural / Max |
| `02_media_assets` (14 JPG/PNG/WAV/BMP) | 10.58 MB | 7,791,548 B | **5,684,501 B** | **-27.0%** | Max (158 MB/s dec) |
| `03_structured_data` (4 NDJSON/CSV/LOG/XML) | 16.19 MB | 1,848,344 B | **859,858 B** | **-53.5%** | Balanced (74 MB/s / 411 MB/s dec) |
| `04_text_and_code` (340 Python/Rust/Prose) | 7.89 MB | 1,326,116 B | **441,349 B** | **-66.7%** | Neural 3B BF16 ctx=1024 |
| `05_versioned_backups` (175 files) | 4.79 MB | 209,456 B | **67,691 B** | **-67.7%** | Neural 3B BF16 ctx=1024 |
| `06_numeric_binaries` (F32/F64/DLL) | 13.49 MB | 6,754,132 B | **5,888,518 B** | **-12.8%** | Max (153 MB/s dec) |
| `python313.dll` (x86-64 PE64) | 5.86 MB | 1,957,768 B | **1,679,071 B** | **-14.2%** | Max (100 MB/s dec) |
| `market_ticks.csv` | 4.55 MB | 616,628 B | **195,447 B** | **-68.3%** | Max (49 MB/s / 195 MB/s dec) |
| `english_technical_prose.txt` | 1.03 MB | 262,448 B | **86,417 B** | **-67.1%** | Neural 3B BF16 ctx=1024 |
| `argparse.py` | 0.10 MB | 19,856 B | **5,581 B** | **-71.9%** | Neural 3B BF16 ctx=1024 |
| **ALL_CORPUS (556 files)** | **54.15 MB** | **18.95 MB** | **13.35 MB** (14.27 MB CPU) | **-29.6%** (-24.7% CPU) | 3B Neural / Max (468 MB/s dec) |
