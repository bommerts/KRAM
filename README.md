# KRAM v6 (`.krm`) — 100% Pure C Lossless Archiver + Direct CUDA Neural Engine

**KRAM** is a 100% bit-for-bit lossless compression format & CLI written entirely in **pure C17** (zero Rust, zero Python, zero PyTorch, zero CUDA SDK headers).

## Architecture

- **Core (`csrc/`)**:
  - `util.c`, `format.c`, `dedup.c` (Gear-hash FastCDC + BLAKE3 deduplication), `detector.c`, `backend.c` (`zstd`, `liblzma`, 4-way interleaved Order-0/Order-1 rANS, GPU neural dispatch), `archive.c`, `bench.c`, `main.c`
  - **#3 Bit-Level rANS (`csrc/rans.c`)**: 4-way interleaved 32-bit rANS (Order-0 & 256-context Order-1) + bit-level magnitude-bucket + raw extra-bits signed `i64` columnar coder (`rans_encode_i64_col`)
- **Reversible Domain Transforms (`csrc/transforms/`)**:
  - `tx_deflate.c`: Official `zlib` exact-recipe unwrapper (0-byte correction on standard Deflate) for `.zip`/`.docx`/`.xlsx`/`.gz`/`.pdf` with recursive inner transforms
  - `tx_jpeg.c`: Pure C self-verifying Baseline Sequential (`SOF0`) JPEG DCT-domain rANS re-coder
  - `tx_png_bmp.c`: PNG/BMP Sub-Green + MED (LOCO-I) channel planes
  - `tx_wav_float.c`: WAV Mid-Side + Levinson-Durbin Order-10 LPC + FLAC-style Partitioned Golomb-Rice; Float32/64 6-mode adaptive predictor + byte-plane transpose
  - `tx_tabular.c`: Unified NDJSON/CSV/ServerLog columnar shredder with key-grouped delta, cross-column diff (`ask - bid`), ISO-UTC delta, 4-plane IPv4, hex-to-binary, and bit-level rANS
  - `tx_xml.c`: XML/HTML/SVG tag-template + attribute-slot + context-grouped text splitter
  - `tx_pe_x64.c` (**#2 Upgrade**): Windows PE32/PE64 section splitter (`.text` vs `.rdata`/`.data`) + bijective bitmask-flagged x86-64 normalizer for `E8`/`E9` CALL/JMP, `0F 80..8F` Jcc, `FF 15/25` IAT, and `REX+OP+ModRM` `[RIP+disp32]`
  - `tx_delta.c`: Depth-1 line-level cross-file delta coding
- **Pure C Direct CUDA Neural Engine (`csrc/neural/`)** (**#1 Upgrade**):
  - `bpe.c`: Pure C HuggingFace `tokenizer.json` byte-level BPE encoder/decoder (100% lossless round-trip)
  - `safetensors.c`: Zero-copy Win32 mmap loader for single & sharded `.safetensors` (`Qwen2.5-0.5B`, `1.5B`, `3B`)
  - `cuda_neural.c`: Dynamically loads `nvcuda.dll`, `nvrtc64_120_0.dll`, `cublas64_12.dll`, `cublasLt64_12.dll`; NVRTC-compiled CUDA kernels (fused QKV/Gate-Up, Tiled Warp-Shared Flash-GQA, deterministic Top-512 CDF, zero-sync on-GPU 64-bit rANS decode), FP8 E4M3 & BF16 Tensor Core `cublasLt` GEMMs, CUDA Graph capture/replay, and zero-overhead 32-token cross-window KV warm-start

## Build (MSVC x64)

```bat
vendor\build_vendor.bat
build.bat
```

## CLI Usage

```bat
kram pack <input> <output.krm> [--mode fast|balanced|max|neural] [--model Qwen/Qwen2.5-0.5B|1.5B|3B] [--fp8|--bf16] [--ctx 512|1024]
kram unpack <archive.krm> <output_dir>
kram verify <archive.krm>
kram info <archive.krm>
kram bench [corpus_dir] [--modes fast,balanced,max,neural] [--model ...] [--fp8|--bf16] [--ctx 512|1024]
```

## Verified Results (556 Files / 54.15 MB Corpus — 100% BLAKE3 Bit-Exact)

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
