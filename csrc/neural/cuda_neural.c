#include "neural_internal.h"
#ifdef _WIN32
#include <windows.h>
#define KRAM_CU_CALL __stdcall
typedef HMODULE kram_dl_t;
#define KRAM_DLSYM(lib, sym) ((void *)GetProcAddress((lib), (sym)))
#else
#include <dlfcn.h>
#define KRAM_CU_CALL
typedef void *kram_dl_t;
#define KRAM_DLSYM(lib, sym) dlsym((lib), (sym))
#endif
#include <math.h>

/* ============================================================================
 * KRAM v6 Pure C Direct CUDA + NVRTC + cuBLAS/cuBLASLt Neural Compression Engine
 *
 * Zero Python, Zero PyTorch, Zero CUDA Toolkit SDK headers required!
 * Dynamically loads:
 *   - nvcuda.dll          (NVIDIA Driver API + CUDA Graphs)
 *   - cuda_rt/nvrtc64_120_0.dll  (Runtime PTX JIT compiler)
 *   - cuda_rt/cublas64_12.dll    (BF16 Tensor Core GEMMs)
 *   - cuda_rt/cublasLt64_12.dll  (FP8 E4M3 Tensor Core GEMMs)
 *
 * Features (#1 Upgrade):
 *   - Supports Qwen2.5-0.5B, Qwen2.5-1.5B, and Qwen2.5-3B (single & sharded)
 *   - Fused QKV + Fused Gate/Up linear weights
 *   - Optional FP8 E4M3 Tensor Core GEMMs for Transformer blocks (BF16 LM head)
 *   - Warp-parallel Online Flash-GQA Attention (zero global attn-score buffer)
 *   - 100% deterministic Top-512 CDF quantization + ON-GPU 64-bit rANS Decode
 *     (ZERO per-step CPU-GPU sync stalls across all L=512/1024 steps!)
 *   - Single-step CUDA Graph capture & replay
 *   - Zero-overhead 32-token cross-window warm-start KV prefix
 * ============================================================================ */

/* ---- Minimal CUDA Driver / NVRTC / cuBLAS / cuBLASLt ABI definitions ---- */
typedef int CUresult;
typedef int CUdevice;
typedef void *CUcontext;
typedef void *CUmodule;
typedef void *CUfunction;
typedef void *CUstream;
typedef void *CUgraph;
typedef void *CUgraphExec;
typedef uint64_t CUdeviceptr;

typedef int nvrtcResult;
typedef void *nvrtcProgram;

typedef int cublasStatus_t;
typedef void *cublasHandle_t;
typedef void *cublasLtHandle_t;
typedef void *cublasLtMatmulDesc_t;
typedef void *cublasLtMatrixLayout_t;
typedef void *cublasLtMatmulPreference_t;

typedef struct { uint64_t data[8]; } cublasLtMatmulAlgo_t;
typedef struct {
    cublasLtMatmulAlgo_t algo;
    size_t workspaceSize;
    cublasStatus_t state;
    float wavesCount;
    int reserved[4];
} cublasLtMatmulHeuristicResult_t;

#define CUDA_R_32F      0
#define CUDA_R_16BF     14
#define CUDA_R_8F_E4M3  28
#define CUBLAS_COMPUTE_32F 68
#define CUBLAS_OP_N     0
#define CUBLAS_OP_T     1
#define CUBLAS_GEMM_DEFAULT_TENSOR_OP 99

#define CUBLASLT_MATMUL_DESC_TRANSA          3
#define CUBLASLT_MATMUL_DESC_TRANSB          4
#define CUBLASLT_MATMUL_DESC_A_SCALE_POINTER 17
#define CUBLASLT_MATMUL_DESC_B_SCALE_POINTER 18
#define CUBLASLT_MATMUL_DESC_FAST_ACCUM      25
#define CUBLASLT_MATMUL_PREF_MAX_WORKSPACE_BYTES 1
#define CUBLASLT_MATMUL_PREF_REDUCTION_SCHEME_MASK 2
#define CUBLASLT_REDUCTION_SCHEME_NONE 0

/* Function pointer types */
typedef CUresult (KRAM_CU_CALL *pfn_cuInit)(unsigned int);
typedef CUresult (KRAM_CU_CALL *pfn_cuDeviceGet)(CUdevice *, int);
typedef CUresult (KRAM_CU_CALL *pfn_cuCtxCreate_v2)(CUcontext *, unsigned int, CUdevice);
typedef CUresult (KRAM_CU_CALL *pfn_cuCtxDestroy_v2)(CUcontext);
typedef CUresult (KRAM_CU_CALL *pfn_cuCtxSetCurrent)(CUcontext);
typedef CUresult (KRAM_CU_CALL *pfn_cuMemAlloc_v2)(CUdeviceptr *, size_t);
typedef CUresult (KRAM_CU_CALL *pfn_cuMemFree_v2)(CUdeviceptr);
typedef CUresult (KRAM_CU_CALL *pfn_cuMemsetD8_v2)(CUdeviceptr, unsigned char, size_t);
typedef CUresult (KRAM_CU_CALL *pfn_cuMemcpyHtoD_v2)(CUdeviceptr, const void *, size_t);
typedef CUresult (KRAM_CU_CALL *pfn_cuMemcpyDtoH_v2)(void *, CUdeviceptr, size_t);
typedef CUresult (KRAM_CU_CALL *pfn_cuMemcpyHtoDAsync_v2)(CUdeviceptr, const void *, size_t, CUstream);
typedef CUresult (KRAM_CU_CALL *pfn_cuMemcpyDtoHAsync_v2)(void *, CUdeviceptr, size_t, CUstream);
typedef CUresult (KRAM_CU_CALL *pfn_cuStreamCreate)(CUstream *, unsigned int);
typedef CUresult (KRAM_CU_CALL *pfn_cuStreamDestroy_v2)(CUstream);
typedef CUresult (KRAM_CU_CALL *pfn_cuStreamSynchronize)(CUstream);
typedef CUresult (KRAM_CU_CALL *pfn_cuModuleLoadData)(CUmodule *, const void *);
typedef CUresult (KRAM_CU_CALL *pfn_cuModuleUnload)(CUmodule);
typedef CUresult (KRAM_CU_CALL *pfn_cuModuleGetFunction)(CUfunction *, CUmodule, const char *);
typedef CUresult (KRAM_CU_CALL *pfn_cuLaunchKernel)(CUfunction, unsigned int, unsigned int, unsigned int,
                                                 unsigned int, unsigned int, unsigned int,
                                                 unsigned int, CUstream, void **, void **);
typedef CUresult (KRAM_CU_CALL *pfn_cuStreamBeginCapture_v2)(CUstream, int);
typedef CUresult (KRAM_CU_CALL *pfn_cuStreamEndCapture)(CUstream, CUgraph *);
typedef CUresult (KRAM_CU_CALL *pfn_cuGraphInstantiateWithFlags)(CUgraphExec *, CUgraph, uint64_t);
typedef CUresult (KRAM_CU_CALL *pfn_cuGraphLaunch)(CUgraphExec, CUstream);
typedef CUresult (KRAM_CU_CALL *pfn_cuGraphDestroy)(CUgraph);
typedef CUresult (KRAM_CU_CALL *pfn_cuGraphExecDestroy)(CUgraphExec);

typedef nvrtcResult (*pfn_nvrtcCreateProgram)(nvrtcProgram *, const char *, const char *, int, const char *const *, const char *const *);
typedef nvrtcResult (*pfn_nvrtcCompileProgram)(nvrtcProgram, int, const char *const *);
typedef nvrtcResult (*pfn_nvrtcGetPTXSize)(nvrtcProgram, size_t *);
typedef nvrtcResult (*pfn_nvrtcGetPTX)(nvrtcProgram, char *);
typedef nvrtcResult (*pfn_nvrtcGetProgramLogSize)(nvrtcProgram, size_t *);
typedef nvrtcResult (*pfn_nvrtcGetProgramLog)(nvrtcProgram, char *);
typedef nvrtcResult (*pfn_nvrtcDestroyProgram)(nvrtcProgram *);

typedef cublasStatus_t (*pfn_cublasCreate_v2)(cublasHandle_t *);
typedef cublasStatus_t (*pfn_cublasDestroy_v2)(cublasHandle_t);
typedef cublasStatus_t (*pfn_cublasSetStream_v2)(cublasHandle_t, CUstream);
typedef cublasStatus_t (*pfn_cublasSetAtomicsMode)(cublasHandle_t, int);
typedef cublasStatus_t (*pfn_cublasGemmEx)(cublasHandle_t, int, int, int, int, int,
                                           const void *, const void *, int, int,
                                           const void *, int, int,
                                           const void *, void *, int, int, int, int);

typedef cublasStatus_t (*pfn_cublasLtCreate)(cublasLtHandle_t *);
typedef cublasStatus_t (*pfn_cublasLtDestroy)(cublasLtHandle_t);
typedef cublasStatus_t (*pfn_cublasLtMatmulDescCreate)(cublasLtMatmulDesc_t *, int, int);
typedef cublasStatus_t (*pfn_cublasLtMatmulDescDestroy)(cublasLtMatmulDesc_t);
typedef cublasStatus_t (*pfn_cublasLtMatmulDescSetAttribute)(cublasLtMatmulDesc_t, int, const void *, size_t);
typedef cublasStatus_t (*pfn_cublasLtMatrixLayoutCreate)(cublasLtMatrixLayout_t *, int, uint64_t, uint64_t, int64_t);
typedef cublasStatus_t (*pfn_cublasLtMatrixLayoutDestroy)(cublasLtMatrixLayout_t);
typedef cublasStatus_t (*pfn_cublasLtMatmulPreferenceCreate)(cublasLtMatmulPreference_t *);
typedef cublasStatus_t (*pfn_cublasLtMatmulPreferenceDestroy)(cublasLtMatmulPreference_t);
typedef cublasStatus_t (*pfn_cublasLtMatmulPreferenceSetAttribute)(cublasLtMatmulPreference_t, int, const void *, size_t);
typedef cublasStatus_t (*pfn_cublasLtMatmulAlgoGetHeuristic)(cublasLtHandle_t, cublasLtMatmulDesc_t,
                                                             cublasLtMatrixLayout_t, cublasLtMatrixLayout_t,
                                                             cublasLtMatrixLayout_t, cublasLtMatrixLayout_t,
                                                             cublasLtMatmulPreference_t, int,
                                                             cublasLtMatmulHeuristicResult_t *, int *);
typedef cublasStatus_t (*pfn_cublasLtMatmul)(cublasLtHandle_t, cublasLtMatmulDesc_t,
                                             const void *, const void *, cublasLtMatrixLayout_t,
                                             const void *, cublasLtMatrixLayout_t,
                                             const void *, const void *, cublasLtMatrixLayout_t,
                                             void *, cublasLtMatrixLayout_t,
                                             const cublasLtMatmulAlgo_t *, void *, size_t, CUstream);

/* ============================================================================
 * Embedded CUDA C Kernels (Compiled via NVRTC at first startup, zero SDK needed!)
 * ============================================================================ */
static const char *k_cuda_kernels_src =
"typedef unsigned char  u8;\n"
"typedef unsigned short u16;\n"
"typedef unsigned int   u32;\n"
"typedef unsigned long long u64;\n"
"\n"
"__device__ __forceinline__ float bf16_to_f32(u16 b) {\n"
"    return __uint_as_float(((u32)b) << 16);\n"
"}\n"
"__device__ __forceinline__ u16 f32_to_bf16(float f) {\n"
"    u32 u = __float_as_uint(f);\n"
"    u += 0x7FFFu + ((u >> 16) & 1u);\n"
"    return (u16)(u >> 16);\n"
"}\n"
"\n"
"/* Exact OCP FP8 E4M3 (bias=7, max=448.0, no inf) round-to-nearest-even */\n"
"__device__ __forceinline__ u8 f32_to_fp8_e4m3(float f) {\n"
"    u32 u = __float_as_uint(f);\n"
"    u8 sign = (u8)((u >> 24) & 0x80u);\n"
"    float af = fabsf(f);\n"
"    if (af >= 448.0f) return sign | 0x7Eu;\n"
"    if (af == 0.0f || isnan(af)) return sign;\n"
"    u32 au = __float_as_uint(af);\n"
"    int exp = (int)((au >> 23) & 0xFFu) - 127;\n"
"    u32 mant = au & 0x7FFFFFu;\n"
"    if (exp < -9) {\n"
"        if (af > 0.0009765625f) return sign | 1u;\n"
"        return sign;\n"
"    }\n"
"    if (exp < -6) {\n"
"        /* Subnormal E4M3: value = (m3 / 8) * 2^-6 = m3 * 2^-9 */\n"
"        int shift = -6 - exp + 20;\n"
"        u32 full = 0x800000u | mant;\n"
"        u32 half = 1u << (shift - 1);\n"
"        u32 m3 = (full + half - 1u + ((full >> shift) & 1u)) >> shift;\n"
"        if (m3 >= 8u) return sign | 0x08u;\n"
"        return sign | (u8)m3;\n"
"    }\n"
"    int e4 = exp + 7;\n"
"    u32 rem = mant & 0xFFFFFu;\n"
"    u32 m3 = mant >> 20;\n"
"    if (rem > 0x80000u || (rem == 0x80000u && (m3 & 1u))) {\n"
"        m3++;\n"
"        if (m3 >= 8u) { m3 = 0; e4++; }\n"
"    }\n"
"    if (e4 > 15 || (e4 == 15 && m3 > 6)) return sign | 0x7Eu;\n"
"    return sign | (u8)((e4 << 3) | m3);\n"
"}\n"
"\n"
"/* 1. Token Embedding Lookup: d_x[b, d] = embed[cur_toks[b], d] */\n"
"extern \"C\" __global__ void k_embed_lookup(const u16 *embed, const u32 *cur_toks, u16 *out_x, int B, int H) {\n"
"    int b = blockIdx.y;\n"
"    int d = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    if (b < B && d < H) {\n"
"        u32 tid = cur_toks[b];\n"
"        out_x[(size_t)b * H + d] = embed[(size_t)tid * H + d];\n"
"    }\n"
"}\n"
"\n"
"/* 2. RMSNorm (1 block of 256 threads per row b) */\n"
"extern \"C\" __global__ void k_rmsnorm(const u16 *x, const u16 *w, u16 *out, int B, int H, float eps) {\n"
"    int b = blockIdx.x;\n"
"    if (b >= B) return;\n"
"    const u16 *xr = x + (size_t)b * H;\n"
"    u16 *orow = out + (size_t)b * H;\n"
"    float sum = 0.0f;\n"
"    for (int i = threadIdx.x; i < H; i += blockDim.x) {\n"
"        float v = bf16_to_f32(xr[i]);\n"
"        sum += v * v;\n"
"    }\n"
"    __shared__ float s_sum[256];\n"
"    s_sum[threadIdx.x] = sum;\n"
"    __syncthreads();\n"
"    for (int s = 128; s > 0; s >>= 1) {\n"
"        if (threadIdx.x < s) s_sum[threadIdx.x] += s_sum[threadIdx.x + s];\n"
"        __syncthreads();\n"
"    }\n"
"    float inv = rsqrtf(s_sum[0] / (float)H + eps);\n"
"    for (int i = threadIdx.x; i < H; i += blockDim.x) {\n"
"        float v = bf16_to_f32(xr[i]) * inv * bf16_to_f32(w[i]);\n"
"        orow[i] = f32_to_bf16(v);\n"
"    }\n"
"}\n"
"\n"
"/* 3. Fused Residual Add + RMSNorm */\n"
"extern \"C\" __global__ void k_residual_rmsnorm(u16 *x, const u16 *delta, const u16 *w, u16 *out, int B, int H, float eps) {\n"
"    int b = blockIdx.x;\n"
"    if (b >= B) return;\n"
"    u16 *xr = x + (size_t)b * H;\n"
"    const u16 *dr = delta + (size_t)b * H;\n"
"    u16 *orow = out + (size_t)b * H;\n"
"    float sum = 0.0f;\n"
"    for (int i = threadIdx.x; i < H; i += blockDim.x) {\n"
"        float v = bf16_to_f32(xr[i]) + bf16_to_f32(dr[i]);\n"
"        u16 vb = f32_to_bf16(v);\n"
"        xr[i] = vb;\n"
"        float vf = bf16_to_f32(vb);\n"
"        sum += vf * vf;\n"
"    }\n"
"    __shared__ float s_sum[256];\n"
"    s_sum[threadIdx.x] = sum;\n"
"    __syncthreads();\n"
"    for (int s = 128; s > 0; s >>= 1) {\n"
"        if (threadIdx.x < s) s_sum[threadIdx.x] += s_sum[threadIdx.x + s];\n"
"        __syncthreads();\n"
"    }\n"
"    float inv = rsqrtf(s_sum[0] / (float)H + eps);\n"
"    for (int i = threadIdx.x; i < H; i += blockDim.x) {\n"
"        float v = bf16_to_f32(xr[i]) * inv * bf16_to_f32(w[i]);\n"
"        orow[i] = f32_to_bf16(v);\n"
"    }\n"
"}\n"
"\n"
"/* 4. Residual Add */\n"
"extern \"C\" __global__ void k_residual_add(u16 *x, const u16 *delta, int N) {\n"
"    int i = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    if (i < N) x[i] = f32_to_bf16(bf16_to_f32(x[i]) + bf16_to_f32(delta[i]));\n"
"}\n"
"\n"
"/* 5. SwiGLU on fused [Gate | Up] matrix [B, 2*I] -> [B, I] */\n"
"extern \"C\" __global__ void k_swiglu(const u16 *gu, u16 *out, int B, int I) {\n"
"    int b = blockIdx.y;\n"
"    int i = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    if (b < B && i < I) {\n"
"        const u16 *row = gu + (size_t)b * (size_t)(2 * I);\n"
"        float g = bf16_to_f32(row[i]);\n"
"        float u = bf16_to_f32(row[I + i]);\n"
"        float sg = g / (1.0f + expf(-g));\n"
"        out[(size_t)b * I + i] = f32_to_bf16(sg * u);\n"
"    }\n"
"}\n"
"\n"
"/* 6. Dynamic Per-Tensor AbsMax + BF16 -> FP8 E4M3 Quantization */\n"
"extern \"C\" __global__ void k_absmax_init(u32 *d_max_u32) { if (threadIdx.x == 0) *d_max_u32 = 0; }\n"
"extern \"C\" __global__ void k_bf16_absmax(const u16 *x, int N, u32 *d_max_u32) {\n"
"    float lm = 0.0f;\n"
"    int tid = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    int stride = gridDim.x * blockDim.x;\n"
"    for (int i = tid; i < N; i += stride) {\n"
"        float v = fabsf(bf16_to_f32(x[i]));\n"
"        if (v > lm) lm = v;\n"
"    }\n"
"    __shared__ float sm[256];\n"
"    sm[threadIdx.x] = lm;\n"
"    __syncthreads();\n"
"    for (int s = 128; s > 0; s >>= 1) {\n"
"        if (threadIdx.x < s && sm[threadIdx.x + s] > sm[threadIdx.x]) sm[threadIdx.x] = sm[threadIdx.x + s];\n"
"        __syncthreads();\n"
"    }\n"
"    if (threadIdx.x == 0) {\n"
"        u32 bits = __float_as_uint(sm[0]);\n"
"        atomicMax(d_max_u32, bits);\n"
"    }\n"
"}\n"
"extern \"C\" __global__ void k_bf16_to_fp8(const u16 *x, u8 *out_fp8, int N, const u32 *d_max_u32, float *d_scale_out) {\n"
"    float amax = __uint_as_float(*d_max_u32);\n"
"    float scale = (amax > 1e-6f) ? (amax / 448.0f) : 1.0f;\n"
"    float inv_scale = 1.0f / scale;\n"
"    int tid = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    if (tid == 0) *d_scale_out = scale;\n"
"    int stride = gridDim.x * blockDim.x;\n"
"    for (int i = tid; i < N; i += stride) {\n"
"        out_fp8[i] = f32_to_fp8_e4m3(bf16_to_f32(x[i]) * inv_scale);\n"
"    }\n"
"}\n"
"\n"
"/* 7. QKV Bias + RoPE + KV Cache Write (reads dynamic step pos from d_pos[0]) */\n"
"extern \"C\" __global__ void k_rope_kv_write(\n"
"    const u16 *qkv, const u16 *qkv_bias,\n"
"    const float *cos_tbl, const float *sin_tbl,\n"
"    u16 *q_out, u16 *k_cache, u16 *v_cache,\n"
"    const int *d_pos, int B, int Hq, int Hkv, int Dh, int max_seq)\n"
"{\n"
"    int pos = d_pos[0];\n"
"    int b = blockIdx.y;\n"
"    int h = blockIdx.x;\n"
"    int half = Dh >> 1;\n"
"    int d = threadIdx.x;\n"
"    if (b >= B || d >= half) return;\n"
"    int qdim = Hq * Dh;\n"
"    int kvdim = Hkv * Dh;\n"
"    int qkv_stride = qdim + 2 * kvdim;\n"
"    const u16 *row = qkv + (size_t)b * qkv_stride;\n"
"    float c = cos_tbl[pos * half + d];\n"
"    float s = sin_tbl[pos * half + d];\n"
"    if (h < Hq) {\n"
"        int off = h * Dh;\n"
"        float x0 = bf16_to_f32(row[off + d])        + bf16_to_f32(qkv_bias[off + d]);\n"
"        float x1 = bf16_to_f32(row[off + half + d]) + bf16_to_f32(qkv_bias[off + half + d]);\n"
"        q_out[(size_t)b * qdim + off + d]        = f32_to_bf16(x0 * c - x1 * s);\n"
"        q_out[(size_t)b * qdim + off + half + d] = f32_to_bf16(x1 * c + x0 * s);\n"
"    } else {\n"
"        int kh = h - Hq;\n"
"        if (kh >= Hkv) return;\n"
"        int koff = qdim + kh * Dh;\n"
"        int voff = qdim + kvdim + kh * Dh;\n"
"        float k0 = bf16_to_f32(row[koff + d])        + bf16_to_f32(qkv_bias[koff + d]);\n"
"        float k1 = bf16_to_f32(row[koff + half + d]) + bf16_to_f32(qkv_bias[koff + half + d]);\n"
"        float v0 = bf16_to_f32(row[voff + d])        + bf16_to_f32(qkv_bias[voff + d]);\n"
"        float v1 = bf16_to_f32(row[voff + half + d]) + bf16_to_f32(qkv_bias[voff + half + d]);\n"
"        size_t kv_base = (((size_t)b * Hkv + kh) * max_seq + pos) * Dh;\n"
"        k_cache[kv_base + d]        = f32_to_bf16(k0 * c - k1 * s);\n"
"        k_cache[kv_base + half + d] = f32_to_bf16(k1 * c + k0 * s);\n"
"        v_cache[kv_base + d]        = f32_to_bf16(v0);\n"
"        v_cache[kv_base + half + d] = f32_to_bf16(v1);\n"
"    }\n"
"}\n"
"\n"
"/* 8. Tiled Warp-Shared Online Flash-GQA Attention!\n"
" * 1 block per (b, kv_h), blockDim = (32, gqa_ratio, 1). All gqa_ratio warps\n"
" * cooperatively load TILE=16 KV vectors into shared mem (7-8x less VRAM BW!)\n"
" * and reduce Q.K purely in warp registers via __shfl_xor_sync! */\n"
"extern \"C\" __global__ void k_gqa_flash_decode(\n"
"    const u16 *q, const u16 *k_cache, const u16 *v_cache,\n"
"    u16 *out, const int *d_pos, int B, int Hq, int Hkv, int Dh, int max_seq, float scale)\n"
"{\n"
"    int pos = d_pos[0];\n"
"    int b = blockIdx.y;\n"
"    int kvh = blockIdx.x;\n"
"    int lane = threadIdx.x;\n"
"    int w = threadIdx.y;\n"
"    int gqa = blockDim.y;\n"
"    if (b >= B || kvh >= Hkv) return;\n"
"    int qh = kvh * gqa + w;\n"
"    int epl = Dh >> 5; /* 2 for Dh=64, 4 for Dh=128 */\n"
"    float qv[4];\n"
"    float acc[4] = { 0.0f, 0.0f, 0.0f, 0.0f };\n"
"    const u16 *qptr = q + ((size_t)b * Hq + qh) * Dh;\n"
"    for (int j = 0; j < epl; j++) qv[j] = bf16_to_f32(qptr[lane + (j << 5)]) * scale;\n"
"    const u16 *kb = k_cache + ((size_t)b * Hkv + kvh) * max_seq * Dh;\n"
"    const u16 *vb = v_cache + ((size_t)b * Hkv + kvh) * max_seq * Dh;\n"
"    __shared__ u16 s_K[16 * 128];\n"
"    __shared__ u16 s_V[16 * 128];\n"
"    int flat_tid = w * 32 + lane;\n"
"    int nthreads = gqa * 32;\n"
"    float m = -1e30f;\n"
"    float l = 0.0f;\n"
"    int total_t = pos + 1;\n"
"    for (int t0 = 0; t0 < total_t; t0 += 16) {\n"
"        int tlen = total_t - t0;\n"
"        if (tlen > 16) tlen = 16;\n"
"        int copy_elems = tlen * Dh;\n"
"        const u16 *kt = kb + (size_t)t0 * Dh;\n"
"        const u16 *vt = vb + (size_t)t0 * Dh;\n"
"        for (int idx = flat_tid; idx < copy_elems; idx += nthreads) {\n"
"            s_K[idx] = kt[idx];\n"
"            s_V[idx] = vt[idx];\n"
"        }\n"
"        __syncthreads();\n"
"        for (int tt = 0; tt < tlen; tt++) {\n"
"            const u16 *kr = s_K + tt * Dh;\n"
"            const u16 *vr = s_V + tt * Dh;\n"
"            float dot = 0.0f;\n"
"            for (int j = 0; j < epl; j++) dot += qv[j] * bf16_to_f32(kr[lane + (j << 5)]);\n"
"            dot += __shfl_xor_sync(0xFFFFFFFFu, dot, 16);\n"
"            dot += __shfl_xor_sync(0xFFFFFFFFu, dot, 8);\n"
"            dot += __shfl_xor_sync(0xFFFFFFFFu, dot, 4);\n"
"            dot += __shfl_xor_sync(0xFFFFFFFFu, dot, 2);\n"
"            dot += __shfl_xor_sync(0xFFFFFFFFu, dot, 1);\n"
"            float m_new = (dot > m) ? dot : m;\n"
"            float alpha = expf(m - m_new);\n"
"            float wt = expf(dot - m_new);\n"
"            l = l * alpha + wt;\n"
"            for (int j = 0; j < epl; j++) acc[j] = acc[j] * alpha + wt * bf16_to_f32(vr[lane + (j << 5)]);\n"
"            m = m_new;\n"
"        }\n"
"        __syncthreads();\n"
"    }\n"
"    u16 *optr = out + ((size_t)b * Hq + qh) * Dh;\n"
"    float inv_l = 1.0f / l;\n"
"    for (int j = 0; j < epl; j++) optr[lane + (j << 5)] = f32_to_bf16(acc[j] * inv_l);\n"
"}\n"
"\n"
"/* 9. Deterministic Top-512 CDF Quantizer + Fused Encode OR Zero-Sync On-GPU rANS Decode!\n"
" * mode=0 (WARMUP): advance cur_toks from d_all_toks[step+1], no output.\n"
" * mode=1 (ENCODE): lookup target token in sorted Top-K CDF, emit (cum,freq) + esc, advance cur_toks.\n"
" * mode=2 (DECODE): run 64-bit rANS decode step ON GPU directly in shared mem, advance cur_toks! */\n"
"extern \"C\" __global__ void k_topk_cdf_and_step(\n"
"    const u16 *logits, int B, int V, int top_k,\n"
"    int mode, int *d_step, int *d_pos,\n"
"    u32 *d_cur_toks,\n"
"    const u32 *d_target_all, /* [total_steps * B] for WARMUP/ENCODE */\n"
"    u32 *d_out_cf,           /* [L * B] packed (freq<<16)|cum for ENCODE */\n"
"    int *d_out_esc,          /* [L * B] -1 or token_id for ENCODE */\n"
"    u64 *d_rans_state,       /* [B] 64-bit rANS states for DECODE */\n"
"    const u8 *d_rans_bytes,  /* packed rANS streams for DECODE */\n"
"    u32 *d_rans_pos,         /* [B] byte read cursors for DECODE */\n"
"    const u32 *d_esc_toks,   /* packed escape token IDs for DECODE */\n"
"    u32 *d_esc_pos,          /* [B] escape read cursors for DECODE */\n"
"    u32 *d_decoded_all)      /* [L * B] output decoded tokens for DECODE */\n"
"{\n"
"    int b = blockIdx.x;\n"
"    int tid = threadIdx.x;\n"
"    int step = d_step[0];\n"
"    if (b >= B) return;\n"
"\n"
"    if (mode == 0) { /* WARMUP: just advance token */\n"
"        if (tid == 0) {\n"
"            d_cur_toks[b] = d_target_all[(size_t)step * B + b];\n"
"        }\n"
"        return;\n"
"    }\n"
"\n"
"    const u16 *row = logits + (size_t)b * V;\n"
"    const uint4 *row8 = (const uint4 *)row;\n"
"    int V8 = V >> 3;\n"
"\n"
"    /* Pass 1a: vectorized 128-bit max logit */\n"
"    float tmax = -1e30f;\n"
"    for (int i = tid; i < V8; i += 256) {\n"
"        uint4 v4 = row8[i];\n"
"        u16 vals[8];\n"
"        vals[0] = (u16)(v4.x & 0xFFFFu); vals[1] = (u16)(v4.x >> 16);\n"
"        vals[2] = (u16)(v4.y & 0xFFFFu); vals[3] = (u16)(v4.y >> 16);\n"
"        vals[4] = (u16)(v4.z & 0xFFFFu); vals[5] = (u16)(v4.z >> 16);\n"
"        vals[6] = (u16)(v4.w & 0xFFFFu); vals[7] = (u16)(v4.w >> 16);\n"
"        #pragma unroll\n"
"        for (int k = 0; k < 8; k++) {\n"
"            float fv = bf16_to_f32(vals[k]);\n"
"            if (fv > tmax) tmax = fv;\n"
"        }\n"
"    }\n"
"    __shared__ float s_red[256];\n"
"    s_red[tid] = tmax;\n"
"    __syncthreads();\n"
"    for (int s = 128; s > 0; s >>= 1) {\n"
"        if (tid < s && s_red[tid + s] > s_red[tid]) s_red[tid] = s_red[tid + s];\n"
"        __syncthreads();\n"
"    }\n"
"    float row_max = s_red[0];\n"
"    __syncthreads();\n"
"\n"
"    /* Pass 1b: vectorized sum_exp + optimistic first-pass candidate gather (delta=9.2f)! */\n"
"    __shared__ float s_val[512];\n"
"    __shared__ u32   s_id[512];\n"
"    __shared__ u32   s_cnt;\n"
"    if (tid == 0) s_cnt = 0;\n"
"    __syncthreads();\n"
"    float lsum = 0.0f;\n"
"    float thresh0 = row_max - 9.2f;\n"
"    for (int i = tid; i < V8; i += 256) {\n"
"        uint4 v4 = row8[i];\n"
"        u16 vals[8];\n"
"        vals[0] = (u16)(v4.x & 0xFFFFu); vals[1] = (u16)(v4.x >> 16);\n"
"        vals[2] = (u16)(v4.y & 0xFFFFu); vals[3] = (u16)(v4.y >> 16);\n"
"        vals[4] = (u16)(v4.z & 0xFFFFu); vals[5] = (u16)(v4.z >> 16);\n"
"        vals[6] = (u16)(v4.w & 0xFFFFu); vals[7] = (u16)(v4.w >> 16);\n"
"        int base_idx = i << 3;\n"
"        #pragma unroll\n"
"        for (int k = 0; k < 8; k++) {\n"
"            float fv = bf16_to_f32(vals[k]);\n"
"            lsum += expf(fv - row_max);\n"
"            if (fv >= thresh0) {\n"
"                u32 idx = atomicAdd(&s_cnt, 1u);\n"
"                if (idx < 512u) { s_val[idx] = fv; s_id[idx] = (u32)(base_idx + k); }\n"
"            }\n"
"        }\n"
"    }\n"
"    s_red[tid] = lsum;\n"
"    __syncthreads();\n"
"    for (int s = 128; s > 0; s >>= 1) {\n"
"        if (tid < s) s_red[tid] += s_red[tid + s];\n"
"        __syncthreads();\n"
"    }\n"
"    float inv_sum = 1.0f / s_red[0];\n"
"    u32 cnt = s_cnt;\n"
"    __syncthreads();\n"
"\n"
"    /* Rare fallback if >512 tokens exceeded row_max - 9.2f */\n"
"    const float deltas[8] = { 7.6f, 6.4f, 5.4f, 4.4f, 3.4f, 2.2f, 1.0f, 0.0f };\n"
"    for (int di = 0; di < 8 && cnt > 512u; di++) {\n"
"        if (tid == 0) s_cnt = 0;\n"
"        __syncthreads();\n"
"        float thresh = row_max - deltas[di];\n"
"        for (int i = tid; i < V8; i += 256) {\n"
"            uint4 v4 = row8[i];\n"
"            u16 vals[8];\n"
"            vals[0] = (u16)(v4.x & 0xFFFFu); vals[1] = (u16)(v4.x >> 16);\n"
"            vals[2] = (u16)(v4.y & 0xFFFFu); vals[3] = (u16)(v4.y >> 16);\n"
"            vals[4] = (u16)(v4.z & 0xFFFFu); vals[5] = (u16)(v4.z >> 16);\n"
"            vals[6] = (u16)(v4.w & 0xFFFFu); vals[7] = (u16)(v4.w >> 16);\n"
"            int base_idx = i << 3;\n"
"            #pragma unroll\n"
"            for (int k = 0; k < 8; k++) {\n"
"                float fv = bf16_to_f32(vals[k]);\n"
"                if (fv >= thresh) {\n"
"                    u32 idx = atomicAdd(&s_cnt, 1u);\n"
"                    if (idx < 512u) { s_val[idx] = fv; s_id[idx] = (u32)(base_idx + k); }\n"
"                }\n"
"            }\n"
"        }\n"
"        __syncthreads();\n"
"        cnt = s_cnt;\n"
"        __syncthreads(); /* CRITICAL: all warps MUST read s_cnt before tid==0 zeroes it on next iter! */\n"
"    }\n"
"    if (cnt > 512u) cnt = 0;\n"
"\n"
"    /* Pad to 512 with sentinels & Bitonic sort descending by (val, -id) */\n"
"    for (u32 i = tid; i < 512u; i += 256u) {\n"
"        if (i >= cnt) { s_val[i] = -1e30f; s_id[i] = 0xFFFFFFFFu; }\n"
"    }\n"
"    __syncthreads();\n"
"    for (u32 k = 2u; k <= 512u; k <<= 1) {\n"
"        for (u32 j = k >> 1; j > 0u; j >>= 1) {\n"
"            for (u32 i = tid; i < 512u; i += 256u) {\n"
"                u32 ixj = i ^ j;\n"
"                if (ixj > i) {\n"
"                    bool asc = ((i & k) != 0u);\n"
"                    float va = s_val[i], vb = s_val[ixj];\n"
"                    u32   ia = s_id[i],  ib = s_id[ixj];\n"
"                    /* We want descending val, ascending id */\n"
"                    bool a_less_b = (va < vb) || (va == vb && ia > ib);\n"
"                    bool swap = asc ? (!a_less_b) : a_less_b;\n"
"                    if (swap) { s_val[i] = vb; s_val[ixj] = va; s_id[i] = ib; s_id[ixj] = ia; }\n"
"                }\n"
"            }\n"
"            __syncthreads();\n"
"        }\n"
"    }\n"
"\n"
"    /* Build exact 16-bit CDF (sum == 65536) in thread 0 (K <= 512 takes ~1 us!) */\n"
"    __shared__ u32 s_cum[514];\n"
"    __shared__ u32 s_frq[513];\n"
"    if (tid == 0) {\n"
"        int K = (int)cnt;\n"
"        if (K > top_k) K = top_k;\n"
"        u32 sum_f = 0;\n"
"        float prob_sum = 0.0f;\n"
"        for (int i = 0; i < K; i++) {\n"
"            float p = expf(s_val[i] - row_max) * inv_sum;\n"
"            prob_sum += p;\n"
"            u32 f = (u32)(p * 65536.0f + 0.5f);\n"
"            if (f < 1u) f = 1u;\n"
"            if (f > 65000u) f = 65000u;\n"
"            s_frq[i] = f;\n"
"            sum_f += f;\n"
"        }\n"
"        float esc_p = 1.0f - prob_sum;\n"
"        if (esc_p < 0.0f) esc_p = 0.0f;\n"
"        u32 esc_f = (u32)(esc_p * 65536.0f + 0.5f);\n"
"        if (esc_f < 1u) esc_f = 1u;\n"
"        if (K == 0) { esc_f = 65536u; sum_f = 65536u; }\n"
"        else {\n"
"            sum_f += esc_f;\n"
"            /* Adjust s_frq[0] (or trim smallest tail) so sum_f == 65536 exactly */\n"
"            if (sum_f < 65536u) { s_frq[0] += (65536u - sum_f); }\n"
"            else {\n"
"                u32 excess = sum_f - 65536u;\n"
"                if (s_frq[0] > excess + 1u) { s_frq[0] -= excess; }\n"
"                else {\n"
"                    for (int i = 0; i < K && excess > 0u; i++) {\n"
"                        u32 take = (s_frq[i] > 1u) ? (s_frq[i] - 1u) : 0u;\n"
"                        if (take > excess) take = excess;\n"
"                        s_frq[i] -= take; excess -= take;\n"
"                    }\n"
"                    if (excess > 0u && esc_f > 1u) {\n"
"                        u32 take = esc_f - 1u;\n"
"                        if (take > excess) take = excess;\n"
"                        esc_f -= take; excess -= take;\n"
"                    }\n"
"                }\n"
"            }\n"
"        }\n"
"        s_frq[K] = esc_f;\n"
"        u32 acc = 0;\n"
"        for (int i = 0; i <= K; i++) { s_cum[i] = acc; acc += s_frq[i]; }\n"
"        s_cum[K + 1] = 65536u;\n"
"\n"
"        if (mode == 1) { /* ENCODE */\n"
"            u32 target = d_target_all[(size_t)step * B + b];\n"
"            int hit = K;\n"
"            for (int i = 0; i < K; i++) { if (s_id[i] == target) { hit = i; break; } }\n"
"            size_t oidx = (size_t)step * B + b;\n"
"            d_out_cf[oidx]  = ((s_frq[hit] - 1u) << 16) | (s_cum[hit] & 0xFFFFu);\n"
"            d_out_esc[oidx] = (hit < K) ? -1 : (int)target;\n"
"            d_cur_toks[b]   = target;\n"
"        } else { /* mode == 2: ZERO-SYNC ON-GPU 64-BIT rANS DECODE! */\n"
"            u64 st = d_rans_state[b];\n"
"            u32 slot = (u32)(st & 0xFFFFu);\n"
"            /* Binary search s_cum[0..K+1] */\n"
"            int lo = 0, hi = K;\n"
"            while (lo < hi) {\n"
"                int mid = (lo + hi + 1) >> 1;\n"
"                if (s_cum[mid] <= slot) lo = mid; else hi = mid - 1;\n"
"            }\n"
"            int r = lo;\n"
"            st = (u64)s_frq[r] * (st >> 16) + (u64)(slot - s_cum[r]);\n"
"            u32 rpos = d_rans_pos[b];\n"
"            int guard = 0;\n"
"            while (st < (1ULL << 31) && guard < 8) {\n"
"                st = (st << 8) | (u64)d_rans_bytes[rpos++];\n"
"                guard++;\n"
"            }\n"
"            d_rans_state[b] = st;\n"
"            d_rans_pos[b]   = rpos;\n"
"            u32 dec_tok = (r < K) ? s_id[r] : d_esc_toks[d_esc_pos[b]++];\n"
"            if (dec_tok >= (u32)V) dec_tok = 0;\n"
"            d_cur_toks[b] = dec_tok;\n"
"            d_decoded_all[(size_t)step * B + b] = dec_tok;\n"
"        }\n"
"    }\n"
"}\n"
"\n"
"/* 10. Barrier-safe step/pos increment (runs AFTER all B blocks of k_topk_cdf_and_step finish!) */\n"
"extern \"C\" __global__ void k_inc_step_pos(int *d_step, int *d_pos) {\n"
"    if (threadIdx.x == 0) { d_step[0] += 1; d_pos[0] += 1; }\n"
"}\n";

/* ============================================================================
 * Runtime CUDA / NVRTC / cuBLAS / cuBLASLt Function Table + Persistent Engine
 * ============================================================================ */
typedef struct {
    bool probed;
    bool ok;
    kram_dl_t h_cuda, h_nvrtc, h_cublas, h_cublasLt;

    pfn_cuInit cuInit;
    pfn_cuDeviceGet cuDeviceGet;
    pfn_cuCtxCreate_v2 cuCtxCreate;
    pfn_cuCtxDestroy_v2 cuCtxDestroy;
    pfn_cuCtxSetCurrent cuCtxSetCurrent;
    pfn_cuMemAlloc_v2 cuMemAlloc;
    pfn_cuMemFree_v2 cuMemFree;
    pfn_cuMemsetD8_v2 cuMemsetD8;
    pfn_cuMemcpyHtoD_v2 cuMemcpyHtoD;
    pfn_cuMemcpyDtoH_v2 cuMemcpyDtoH;
    pfn_cuMemcpyHtoDAsync_v2 cuMemcpyHtoDAsync;
    pfn_cuMemcpyDtoHAsync_v2 cuMemcpyDtoHAsync;
    pfn_cuStreamCreate cuStreamCreate;
    pfn_cuStreamDestroy_v2 cuStreamDestroy;
    pfn_cuStreamSynchronize cuStreamSynchronize;
    pfn_cuModuleLoadData cuModuleLoadData;
    pfn_cuModuleUnload cuModuleUnload;
    pfn_cuModuleGetFunction cuModuleGetFunction;
    pfn_cuLaunchKernel cuLaunchKernel;
    pfn_cuStreamBeginCapture_v2 cuStreamBeginCapture;
    pfn_cuStreamEndCapture cuStreamEndCapture;
    pfn_cuGraphInstantiateWithFlags cuGraphInstantiateWithFlags;
    pfn_cuGraphLaunch cuGraphLaunch;
    pfn_cuGraphDestroy cuGraphDestroy;
    pfn_cuGraphExecDestroy cuGraphExecDestroy;

    pfn_nvrtcCreateProgram nvrtcCreateProgram;
    pfn_nvrtcCompileProgram nvrtcCompileProgram;
    pfn_nvrtcGetPTXSize nvrtcGetPTXSize;
    pfn_nvrtcGetPTX nvrtcGetPTX;
    pfn_nvrtcGetProgramLogSize nvrtcGetProgramLogSize;
    pfn_nvrtcGetProgramLog nvrtcGetProgramLog;
    pfn_nvrtcDestroyProgram nvrtcDestroyProgram;

    pfn_cublasCreate_v2 cublasCreate;
    pfn_cublasDestroy_v2 cublasDestroy;
    pfn_cublasSetStream_v2 cublasSetStream;
    pfn_cublasSetAtomicsMode cublasSetAtomicsMode;
    pfn_cublasGemmEx cublasGemmEx;

    pfn_cublasLtCreate cublasLtCreate;
    pfn_cublasLtDestroy cublasLtDestroy;
    pfn_cublasLtMatmulDescCreate cublasLtMatmulDescCreate;
    pfn_cublasLtMatmulDescDestroy cublasLtMatmulDescDestroy;
    pfn_cublasLtMatmulDescSetAttribute cublasLtMatmulDescSetAttribute;
    pfn_cublasLtMatrixLayoutCreate cublasLtMatrixLayoutCreate;
    pfn_cublasLtMatrixLayoutDestroy cublasLtMatrixLayoutDestroy;
    pfn_cublasLtMatmulPreferenceCreate cublasLtMatmulPreferenceCreate;
    pfn_cublasLtMatmulPreferenceDestroy cublasLtMatmulPreferenceDestroy;
    pfn_cublasLtMatmulPreferenceSetAttribute cublasLtMatmulPreferenceSetAttribute;
    pfn_cublasLtMatmulAlgoGetHeuristic cublasLtMatmulAlgoGetHeuristic;
    pfn_cublasLtMatmul cublasLtMatmul;

    CUdevice dev;
    CUcontext ctx;
    CUstream stream;
    CUmodule mod;
    cublasHandle_t cublas;
    cublasLtHandle_t cublasLt;
    CUdeviceptr d_lt_ws;
    size_t lt_ws_bytes;

    CUfunction fn_embed, fn_rmsnorm, fn_res_rmsnorm, fn_res_add, fn_swiglu;
    CUfunction fn_absmax_init, fn_bf16_absmax, fn_bf16_to_fp8;
    CUfunction fn_rope_kv, fn_gqa_flash, fn_topk_step, fn_inc_step_pos;
} cuda_api_t;

typedef struct {
    bool valid;
    int B, N, K, is_fp8;
    cublasLtMatmulDesc_t opDesc;
    cublasLtMatrixLayout_t aDesc, bDesc, cDesc;
    cublasLtMatmulAlgo_t algo;
} lt_plan_t;

typedef struct {
    CUdeviceptr in_ln;       /* BF16 [H] */
    CUdeviceptr post_ln;     /* BF16 [H] */
    CUdeviceptr qkv_w;       /* BF16 or FP8 [Qdim+2KVdim, H] */
    CUdeviceptr qkv_b;       /* BF16 [Qdim+2KVdim] */
    CUdeviceptr o_w;         /* BF16 or FP8 [H, H] */
    CUdeviceptr gu_w;        /* BF16 or FP8 [2*I, H] */
    CUdeviceptr down_w;      /* BF16 or FP8 [H, I] */
    /* Per-matrix FP8 weight scale pointers (1 float on GPU each) */
    CUdeviceptr qkv_sc, o_sc, gu_sc, down_sc;
    /* Per-layer immutable cuBLASLt descriptors (for zero-overhead CUDA Graph capture!) */
    cublasLtMatmulDesc_t op_qkv, op_o, op_gu, op_down;
} gpu_layer_t;

typedef struct {
    bool loaded;
    char snapshot_dir[512];
    int use_fp8;
    qwen_cfg_t cfg;
    kram_bpe_t bpe;

    CUdeviceptr embed_w;     /* BF16 [V, H] */
    CUdeviceptr lm_head_w;   /* BF16 [V, H] (aliased to embed_w if tied) */
    bool tied_head;
    CUdeviceptr final_ln;    /* BF16 [H] */
    gpu_layer_t *layers;

    /* Precomputed RoPE tables for positions 0..MAX_ROPE-1 */
    int max_rope;
    CUdeviceptr cos_tbl;     /* FP32 [max_rope, Dh/2] */
    CUdeviceptr sin_tbl;     /* FP32 [max_rope, Dh/2] */

    /* Reusable scratch buffers sized for current (B, max_seq) */
    int alloc_B;
    int alloc_seq;
    CUdeviceptr d_x, d_norm, d_qkv, d_q, d_attn, d_o, d_gu, d_act, d_down, d_logits;
    CUdeviceptr d_fp8_act, d_act_amax_u32, d_act_scale;
    CUdeviceptr *d_k_cache, *d_v_cache;
    CUdeviceptr d_step, d_pos, d_cur_toks;

    /* Cached deterministic cuBLASLt plans for current B (0=qkv, 1=o, 2=gu, 3=down, 4=lm_head) */
    int plan_B;
    lt_plan_t plans[5];
} gpu_model_t;

static cuda_api_t  g_cu;
static gpu_model_t g_mod;

#define LOAD_SYM(lib, var, name) do { \
    g_cu.var = (pfn_##name)KRAM_DLSYM(lib, #name); \
    if (!g_cu.var) { fprintf(stderr, "[KRAM CUDA] Missing symbol: %s\n", #name); return false; } \
} while (0)

static bool cuda_init_once(void) {
    if (g_cu.probed) return g_cu.ok;
    g_cu.probed = true;

#ifdef _WIN32
    /* Add cuda_rt\ beside executable (and relative cwd) so DLL dependencies resolve */
    char exe_dir[MAX_PATH] = {0};
    GetModuleFileNameA(NULL, exe_dir, MAX_PATH);
    char *slash = strrchr(exe_dir, '\\');
    if (slash) *slash = '\0';
    char rt_dir[MAX_PATH + 32];
    snprintf(rt_dir, sizeof(rt_dir), "%s\\cuda_rt", exe_dir);
    if (GetFileAttributesA(rt_dir) != INVALID_FILE_ATTRIBUTES) {
        SetDllDirectoryA(rt_dir);
    } else {
        SetDllDirectoryA("cuda_rt");
    }

    g_cu.h_cuda = LoadLibraryA("nvcuda.dll");
    if (!g_cu.h_cuda) return false;
    g_cu.h_nvrtc = LoadLibraryA("nvrtc64_120_0.dll");
    g_cu.h_cublas = LoadLibraryA("cublas64_12.dll");
    g_cu.h_cublasLt = LoadLibraryA("cublasLt64_12.dll");
#else
    g_cu.h_cuda = dlopen("libcuda.so.1", RTLD_LAZY);
    if (!g_cu.h_cuda) return false;
    g_cu.h_nvrtc = dlopen("libnvrtc.so.12", RTLD_LAZY);
    if (!g_cu.h_nvrtc) g_cu.h_nvrtc = dlopen("libnvrtc.so", RTLD_LAZY);
    g_cu.h_cublas = dlopen("libcublas.so.12", RTLD_LAZY);
    if (!g_cu.h_cublas) g_cu.h_cublas = dlopen("libcublas.so", RTLD_LAZY);
    g_cu.h_cublasLt = dlopen("libcublasLt.so.12", RTLD_LAZY);
    if (!g_cu.h_cublasLt) g_cu.h_cublasLt = dlopen("libcublasLt.so", RTLD_LAZY);
#endif
    if (!g_cu.h_nvrtc || !g_cu.h_cublas || !g_cu.h_cublasLt) return false;

    LOAD_SYM(g_cu.h_cuda, cuInit, cuInit);
    LOAD_SYM(g_cu.h_cuda, cuDeviceGet, cuDeviceGet);
    g_cu.cuCtxCreate = (pfn_cuCtxCreate_v2)KRAM_DLSYM(g_cu.h_cuda, "cuCtxCreate_v2");
    g_cu.cuCtxDestroy = (pfn_cuCtxDestroy_v2)KRAM_DLSYM(g_cu.h_cuda, "cuCtxDestroy_v2");
    LOAD_SYM(g_cu.h_cuda, cuCtxSetCurrent, cuCtxSetCurrent);
    g_cu.cuMemAlloc = (pfn_cuMemAlloc_v2)KRAM_DLSYM(g_cu.h_cuda, "cuMemAlloc_v2");
    g_cu.cuMemFree = (pfn_cuMemFree_v2)KRAM_DLSYM(g_cu.h_cuda, "cuMemFree_v2");
    g_cu.cuMemsetD8 = (pfn_cuMemsetD8_v2)KRAM_DLSYM(g_cu.h_cuda, "cuMemsetD8_v2");
    g_cu.cuMemcpyHtoD = (pfn_cuMemcpyHtoD_v2)KRAM_DLSYM(g_cu.h_cuda, "cuMemcpyHtoD_v2");
    g_cu.cuMemcpyDtoH = (pfn_cuMemcpyDtoH_v2)KRAM_DLSYM(g_cu.h_cuda, "cuMemcpyDtoH_v2");
    g_cu.cuMemcpyHtoDAsync = (pfn_cuMemcpyHtoDAsync_v2)KRAM_DLSYM(g_cu.h_cuda, "cuMemcpyHtoDAsync_v2");
    g_cu.cuMemcpyDtoHAsync = (pfn_cuMemcpyDtoHAsync_v2)KRAM_DLSYM(g_cu.h_cuda, "cuMemcpyDtoHAsync_v2");
    LOAD_SYM(g_cu.h_cuda, cuStreamCreate, cuStreamCreate);
    g_cu.cuStreamDestroy = (pfn_cuStreamDestroy_v2)KRAM_DLSYM(g_cu.h_cuda, "cuStreamDestroy_v2");
    LOAD_SYM(g_cu.h_cuda, cuStreamSynchronize, cuStreamSynchronize);
    LOAD_SYM(g_cu.h_cuda, cuModuleLoadData, cuModuleLoadData);
    LOAD_SYM(g_cu.h_cuda, cuModuleUnload, cuModuleUnload);
    LOAD_SYM(g_cu.h_cuda, cuModuleGetFunction, cuModuleGetFunction);
    LOAD_SYM(g_cu.h_cuda, cuLaunchKernel, cuLaunchKernel);
    g_cu.cuStreamBeginCapture = (pfn_cuStreamBeginCapture_v2)KRAM_DLSYM(g_cu.h_cuda, "cuStreamBeginCapture_v2");
    LOAD_SYM(g_cu.h_cuda, cuStreamEndCapture, cuStreamEndCapture);
    g_cu.cuGraphInstantiateWithFlags = (pfn_cuGraphInstantiateWithFlags)KRAM_DLSYM(g_cu.h_cuda, "cuGraphInstantiateWithFlags");
    LOAD_SYM(g_cu.h_cuda, cuGraphLaunch, cuGraphLaunch);
    LOAD_SYM(g_cu.h_cuda, cuGraphDestroy, cuGraphDestroy);
    LOAD_SYM(g_cu.h_cuda, cuGraphExecDestroy, cuGraphExecDestroy);

    LOAD_SYM(g_cu.h_nvrtc, nvrtcCreateProgram, nvrtcCreateProgram);
    LOAD_SYM(g_cu.h_nvrtc, nvrtcCompileProgram, nvrtcCompileProgram);
    LOAD_SYM(g_cu.h_nvrtc, nvrtcGetPTXSize, nvrtcGetPTXSize);
    LOAD_SYM(g_cu.h_nvrtc, nvrtcGetPTX, nvrtcGetPTX);
    LOAD_SYM(g_cu.h_nvrtc, nvrtcGetProgramLogSize, nvrtcGetProgramLogSize);
    LOAD_SYM(g_cu.h_nvrtc, nvrtcGetProgramLog, nvrtcGetProgramLog);
    LOAD_SYM(g_cu.h_nvrtc, nvrtcDestroyProgram, nvrtcDestroyProgram);

    g_cu.cublasCreate = (pfn_cublasCreate_v2)KRAM_DLSYM(g_cu.h_cublas, "cublasCreate_v2");
    g_cu.cublasDestroy = (pfn_cublasDestroy_v2)KRAM_DLSYM(g_cu.h_cublas, "cublasDestroy_v2");
    g_cu.cublasSetStream = (pfn_cublasSetStream_v2)KRAM_DLSYM(g_cu.h_cublas, "cublasSetStream_v2");
    g_cu.cublasSetAtomicsMode = (pfn_cublasSetAtomicsMode)KRAM_DLSYM(g_cu.h_cublas, "cublasSetAtomicsMode");
    LOAD_SYM(g_cu.h_cublas, cublasGemmEx, cublasGemmEx);

    LOAD_SYM(g_cu.h_cublasLt, cublasLtCreate, cublasLtCreate);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtDestroy, cublasLtDestroy);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatmulDescCreate, cublasLtMatmulDescCreate);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatmulDescDestroy, cublasLtMatmulDescDestroy);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatmulDescSetAttribute, cublasLtMatmulDescSetAttribute);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatrixLayoutCreate, cublasLtMatrixLayoutCreate);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatrixLayoutDestroy, cublasLtMatrixLayoutDestroy);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatmulPreferenceCreate, cublasLtMatmulPreferenceCreate);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatmulPreferenceDestroy, cublasLtMatmulPreferenceDestroy);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatmulPreferenceSetAttribute, cublasLtMatmulPreferenceSetAttribute);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatmulAlgoGetHeuristic, cublasLtMatmulAlgoGetHeuristic);
    LOAD_SYM(g_cu.h_cublasLt, cublasLtMatmul, cublasLtMatmul);

    if (g_cu.cuInit(0) != 0) return false;
    if (g_cu.cuDeviceGet(&g_cu.dev, 0) != 0) return false;
    if (g_cu.cuCtxCreate(&g_cu.ctx, 0, g_cu.dev) != 0) return false;
    if (g_cu.cuStreamCreate(&g_cu.stream, 0) != 0) return false;
    if (g_cu.cublasCreate(&g_cu.cublas) != 0) return false;
    g_cu.cublasSetStream(g_cu.cublas, g_cu.stream);
    if (g_cu.cublasSetAtomicsMode) g_cu.cublasSetAtomicsMode(g_cu.cublas, 0); /* CUBLAS_ATOMICS_NOT_ALLOWED */
    if (g_cu.cublasLtCreate(&g_cu.cublasLt) != 0) return false;

    g_cu.lt_ws_bytes = 32 * 1024 * 1024;
    if (g_cu.cuMemAlloc(&g_cu.d_lt_ws, g_cu.lt_ws_bytes) != 0) return false;

    /* Compile embedded CUDA kernels via NVRTC to PTX (forward-JIT'd to sm_120 by driver) */
    nvrtcProgram prog = NULL;
    if (g_cu.nvrtcCreateProgram(&prog, k_cuda_kernels_src, "kram_kernels.cu", 0, NULL, NULL) != 0) return false;
    const char *opts[] = { "--gpu-architecture=compute_89", "--use_fast_math" };
    nvrtcResult cr = g_cu.nvrtcCompileProgram(prog, 2, opts);
    if (cr != 0) {
        size_t lsz = 0; g_cu.nvrtcGetProgramLogSize(prog, &lsz);
        char *log = (char *)malloc(lsz + 1);
        g_cu.nvrtcGetProgramLog(prog, log);
        fprintf(stderr, "[KRAM NVRTC ERROR]\n%s\n", log);
        free(log);
        g_cu.nvrtcDestroyProgram(&prog);
        return false;
    }
    size_t ptx_sz = 0;
    g_cu.nvrtcGetPTXSize(prog, &ptx_sz);
    char *ptx = (char *)malloc(ptx_sz + 1);
    g_cu.nvrtcGetPTX(prog, ptx);
    g_cu.nvrtcDestroyProgram(&prog);

    CUresult mr = g_cu.cuModuleLoadData(&g_cu.mod, ptx);
    free(ptx);
    if (mr != 0) { fprintf(stderr, "[KRAM CUDA] cuModuleLoadData failed: %d\n", mr); return false; }

    g_cu.cuModuleGetFunction(&g_cu.fn_embed, g_cu.mod, "k_embed_lookup");
    g_cu.cuModuleGetFunction(&g_cu.fn_rmsnorm, g_cu.mod, "k_rmsnorm");
    g_cu.cuModuleGetFunction(&g_cu.fn_res_rmsnorm, g_cu.mod, "k_residual_rmsnorm");
    g_cu.cuModuleGetFunction(&g_cu.fn_res_add, g_cu.mod, "k_residual_add");
    g_cu.cuModuleGetFunction(&g_cu.fn_swiglu, g_cu.mod, "k_swiglu");
    g_cu.cuModuleGetFunction(&g_cu.fn_absmax_init, g_cu.mod, "k_absmax_init");
    g_cu.cuModuleGetFunction(&g_cu.fn_bf16_absmax, g_cu.mod, "k_bf16_absmax");
    g_cu.cuModuleGetFunction(&g_cu.fn_bf16_to_fp8, g_cu.mod, "k_bf16_to_fp8");
    g_cu.cuModuleGetFunction(&g_cu.fn_rope_kv, g_cu.mod, "k_rope_kv_write");
    g_cu.cuModuleGetFunction(&g_cu.fn_gqa_flash, g_cu.mod, "k_gqa_flash_decode");
    g_cu.cuModuleGetFunction(&g_cu.fn_topk_step, g_cu.mod, "k_topk_cdf_and_step");
    g_cu.cuModuleGetFunction(&g_cu.fn_inc_step_pos, g_cu.mod, "k_inc_step_pos");

    g_cu.ok = true;
    return true;
}

bool kram_neural_available(void) {
    return cuda_init_once();
}

/* Upload BF16 tensor -> GPU (either BF16 directly or on-GPU FP8 E4M3 quantized with per-tensor scale!) */
static bool upload_weight(const uint8_t *host_bf16, size_t nelems, int to_fp8,
                          CUdeviceptr *out_w, CUdeviceptr *out_scale) {
    *out_w = 0;
    if (out_scale) *out_scale = 0;

    CUdeviceptr d_tmp = 0;
    if (g_cu.cuMemAlloc(&d_tmp, nelems * 2) != 0) return false;
    if (g_cu.cuMemcpyHtoD(d_tmp, host_bf16, nelems * 2) != 0) { g_cu.cuMemFree(d_tmp); return false; }

    if (!to_fp8) {
        *out_w = d_tmp;
        return true;
    }

    CUdeviceptr d_fp8 = 0, d_sc = 0, d_am = 0;
    if (g_cu.cuMemAlloc(&d_fp8, nelems) != 0 ||
        g_cu.cuMemAlloc(&d_sc, sizeof(float)) != 0 ||
        g_cu.cuMemAlloc(&d_am, sizeof(uint32_t)) != 0) {
        g_cu.cuMemFree(d_tmp); if (d_fp8) g_cu.cuMemFree(d_fp8);
        if (d_sc) g_cu.cuMemFree(d_sc); if (d_am) g_cu.cuMemFree(d_am);
        return false;
    }

    int N = (int)nelems;
    void *a0[] = { &d_am };
    g_cu.cuLaunchKernel(g_cu.fn_absmax_init, 1, 1, 1, 1, 1, 1, 0, g_cu.stream, a0, NULL);
    unsigned int grid = (unsigned int)((nelems + 255) / 256);
    if (grid > 1024) grid = 1024;
    void *a1[] = { &d_tmp, &N, &d_am };
    g_cu.cuLaunchKernel(g_cu.fn_bf16_absmax, grid, 1, 1, 256, 1, 1, 0, g_cu.stream, a1, NULL);
    void *a2[] = { &d_tmp, &d_fp8, &N, &d_am, &d_sc };
    g_cu.cuLaunchKernel(g_cu.fn_bf16_to_fp8, grid, 1, 1, 256, 1, 1, 0, g_cu.stream, a2, NULL);
    g_cu.cuStreamSynchronize(g_cu.stream);

    g_cu.cuMemFree(d_tmp);
    g_cu.cuMemFree(d_am);
    *out_w = d_fp8;
    *out_scale = d_sc;
    return true;
}

static void free_lt_plans(gpu_model_t *m) {
    for (int i = 0; i < 5; i++) {
        if (m->plans[i].opDesc) g_cu.cublasLtMatmulDescDestroy(m->plans[i].opDesc);
        if (m->plans[i].aDesc)  g_cu.cublasLtMatrixLayoutDestroy(m->plans[i].aDesc);
        if (m->plans[i].bDesc)  g_cu.cublasLtMatrixLayoutDestroy(m->plans[i].bDesc);
        if (m->plans[i].cDesc)  g_cu.cublasLtMatrixLayoutDestroy(m->plans[i].cDesc);
        memset(&m->plans[i], 0, sizeof(m->plans[i]));
    }
    if (m->layers) {
        for (int l = 0; l < m->cfg.num_layers; l++) {
            gpu_layer_t *L = &m->layers[l];
            if (L->op_qkv)  { g_cu.cublasLtMatmulDescDestroy(L->op_qkv);  L->op_qkv = NULL; }
            if (L->op_o)    { g_cu.cublasLtMatmulDescDestroy(L->op_o);    L->op_o = NULL; }
            if (L->op_gu)   { g_cu.cublasLtMatmulDescDestroy(L->op_gu);   L->op_gu = NULL; }
            if (L->op_down) { g_cu.cublasLtMatmulDescDestroy(L->op_down); L->op_down = NULL; }
        }
    }
    m->plan_B = 0;
}

static cublasLtMatmulDesc_t make_op_desc(int is_fp8, CUdeviceptr d_W_sc, CUdeviceptr d_act_sc) {
    cublasLtMatmulDesc_t d = NULL;
    g_cu.cublasLtMatmulDescCreate(&d, CUBLAS_COMPUTE_32F, CUDA_R_32F);
    int opT = CUBLAS_OP_T, opN = CUBLAS_OP_N;
    g_cu.cublasLtMatmulDescSetAttribute(d, CUBLASLT_MATMUL_DESC_TRANSA, &opT, sizeof(opT));
    g_cu.cublasLtMatmulDescSetAttribute(d, CUBLASLT_MATMUL_DESC_TRANSB, &opN, sizeof(opN));
    if (is_fp8) {
        int8_t fast_acc = 1;
        const void *scA = (const void *)d_W_sc;
        const void *scB = (const void *)d_act_sc;
        g_cu.cublasLtMatmulDescSetAttribute(d, CUBLASLT_MATMUL_DESC_A_SCALE_POINTER, &scA, sizeof(scA));
        g_cu.cublasLtMatmulDescSetAttribute(d, CUBLASLT_MATMUL_DESC_B_SCALE_POINTER, &scB, sizeof(scB));
        g_cu.cublasLtMatmulDescSetAttribute(d, CUBLASLT_MATMUL_DESC_FAST_ACCUM, &fast_acc, sizeof(fast_acc));
    }
    return d;
}

static bool build_lt_plan(lt_plan_t *pl, int B, int N, int K, int is_fp8, CUdeviceptr sample_w_sc, CUdeviceptr act_sc) {
    memset(pl, 0, sizeof(*pl));
    pl->B = B; pl->N = N; pl->K = K; pl->is_fp8 = is_fp8;
    pl->opDesc = make_op_desc(is_fp8, sample_w_sc, act_sc);
    int in_type = is_fp8 ? CUDA_R_8F_E4M3 : CUDA_R_16BF;
    g_cu.cublasLtMatrixLayoutCreate(&pl->aDesc, in_type,     (uint64_t)K, (uint64_t)N, K);
    g_cu.cublasLtMatrixLayoutCreate(&pl->bDesc, in_type,     (uint64_t)K, (uint64_t)B, K);
    g_cu.cublasLtMatrixLayoutCreate(&pl->cDesc, CUDA_R_16BF, (uint64_t)N, (uint64_t)B, N);

    cublasLtMatmulPreference_t pref = NULL;
    g_cu.cublasLtMatmulPreferenceCreate(&pref);
    uint64_t max_ws = 0; /* 0 workspace + REDUCTION_SCHEME_NONE = 100% deterministic non-split-K Tensor Cores! */
    uint32_t red_mask = CUBLASLT_REDUCTION_SCHEME_NONE;
    g_cu.cublasLtMatmulPreferenceSetAttribute(pref, CUBLASLT_MATMUL_PREF_MAX_WORKSPACE_BYTES, &max_ws, sizeof(max_ws));
    g_cu.cublasLtMatmulPreferenceSetAttribute(pref, CUBLASLT_MATMUL_PREF_REDUCTION_SCHEME_MASK, &red_mask, sizeof(red_mask));

    cublasLtMatmulHeuristicResult_t heur;
    int returned = 0;
    cublasStatus_t st = g_cu.cublasLtMatmulAlgoGetHeuristic(
        g_cu.cublasLt, pl->opDesc, pl->aDesc, pl->bDesc, pl->cDesc, pl->cDesc, pref, 1, &heur, &returned);
    g_cu.cublasLtMatmulPreferenceDestroy(pref);
    if (st == 0 && returned > 0) {
        pl->algo = heur.algo;
        pl->valid = true;
        return true;
    }
    fprintf(stderr, "[KRAM CUDA] cublasLt heuristic failed for B=%d N=%d K=%d fp8=%d (st=%d ret=%d)\n", B, N, K, is_fp8, st, returned);
    return false;
}

static bool ensure_lt_plans(gpu_model_t *m, int B) {
    if (m->plan_B == B && m->plans[0].valid) return true;
    free_lt_plans(m);

    int H = m->cfg.hidden_size;
    int I = m->cfg.intermediate_size;
    int V = m->cfg.vocab_size;
    int qkv_dim = m->cfg.num_q_heads * m->cfg.head_dim + 2 * m->cfg.num_kv_heads * m->cfg.head_dim;

    bool ok = true;
    ok &= build_lt_plan(&m->plans[0], B, qkv_dim, H, m->use_fp8, m->layers[0].qkv_sc,  m->d_act_scale);
    ok &= build_lt_plan(&m->plans[1], B, H,       H, m->use_fp8, m->layers[0].o_sc,    m->d_act_scale);
    ok &= build_lt_plan(&m->plans[2], B, 2 * I,   H, m->use_fp8, m->layers[0].gu_sc,   m->d_act_scale);
    ok &= build_lt_plan(&m->plans[3], B, H,       I, m->use_fp8, m->layers[0].down_sc, m->d_act_scale);
    ok &= build_lt_plan(&m->plans[4], B, V, H, 0, 0, 0); /* LM head ALWAYS deterministic BF16! */
    if (!ok) { free_lt_plans(m); return false; }

    for (int l = 0; l < m->cfg.num_layers; l++) {
        gpu_layer_t *L = &m->layers[l];
        L->op_qkv  = make_op_desc(m->use_fp8, L->qkv_sc,  m->d_act_scale);
        L->op_o    = make_op_desc(m->use_fp8, L->o_sc,    m->d_act_scale);
        L->op_gu   = make_op_desc(m->use_fp8, L->gu_sc,   m->d_act_scale);
        L->op_down = make_op_desc(m->use_fp8, L->down_sc, m->d_act_scale);
    }
    m->plan_B = B;
    return true;
}

static void free_scratch(gpu_model_t *m) {
    free_lt_plans(m);
    if (m->d_x) g_cu.cuMemFree(m->d_x);
    if (m->d_norm) g_cu.cuMemFree(m->d_norm);
    if (m->d_qkv) g_cu.cuMemFree(m->d_qkv);
    if (m->d_q) g_cu.cuMemFree(m->d_q);
    if (m->d_attn) g_cu.cuMemFree(m->d_attn);
    if (m->d_o) g_cu.cuMemFree(m->d_o);
    if (m->d_gu) g_cu.cuMemFree(m->d_gu);
    if (m->d_act) g_cu.cuMemFree(m->d_act);
    if (m->d_down) g_cu.cuMemFree(m->d_down);
    if (m->d_logits) g_cu.cuMemFree(m->d_logits);
    if (m->d_fp8_act) g_cu.cuMemFree(m->d_fp8_act);
    if (m->d_act_amax_u32) g_cu.cuMemFree(m->d_act_amax_u32);
    if (m->d_act_scale) g_cu.cuMemFree(m->d_act_scale);
    if (m->d_step) g_cu.cuMemFree(m->d_step);
    if (m->d_pos) g_cu.cuMemFree(m->d_pos);
    if (m->d_cur_toks) g_cu.cuMemFree(m->d_cur_toks);
    if (m->d_k_cache) {
        for (int l = 0; l < m->cfg.num_layers; l++) if (m->d_k_cache[l]) g_cu.cuMemFree(m->d_k_cache[l]);
        free(m->d_k_cache);
    }
    if (m->d_v_cache) {
        for (int l = 0; l < m->cfg.num_layers; l++) if (m->d_v_cache[l]) g_cu.cuMemFree(m->d_v_cache[l]);
        free(m->d_v_cache);
    }
    m->d_x = m->d_norm = m->d_qkv = m->d_q = m->d_attn = m->d_o = 0;
    m->d_gu = m->d_act = m->d_down = m->d_logits = 0;
    m->d_fp8_act = m->d_act_amax_u32 = m->d_act_scale = 0;
    m->d_step = m->d_pos = m->d_cur_toks = 0;
    m->d_k_cache = m->d_v_cache = NULL;
    m->alloc_B = m->alloc_seq = 0;
}

static void unload_model(gpu_model_t *m) {
    if (!m->loaded) return;
    free_scratch(m);
    if (m->embed_w) g_cu.cuMemFree(m->embed_w);
    if (!m->tied_head && m->lm_head_w) g_cu.cuMemFree(m->lm_head_w);
    if (m->final_ln) g_cu.cuMemFree(m->final_ln);
    if (m->cos_tbl) g_cu.cuMemFree(m->cos_tbl);
    if (m->sin_tbl) g_cu.cuMemFree(m->sin_tbl);
    if (m->layers) {
        for (int l = 0; l < m->cfg.num_layers; l++) {
            gpu_layer_t *L = &m->layers[l];
            if (L->in_ln) g_cu.cuMemFree(L->in_ln);
            if (L->post_ln) g_cu.cuMemFree(L->post_ln);
            if (L->qkv_w) g_cu.cuMemFree(L->qkv_w);
            if (L->qkv_b) g_cu.cuMemFree(L->qkv_b);
            if (L->o_w) g_cu.cuMemFree(L->o_w);
            if (L->gu_w) g_cu.cuMemFree(L->gu_w);
            if (L->down_w) g_cu.cuMemFree(L->down_w);
            if (L->qkv_sc) g_cu.cuMemFree(L->qkv_sc);
            if (L->o_sc) g_cu.cuMemFree(L->o_sc);
            if (L->gu_sc) g_cu.cuMemFree(L->gu_sc);
            if (L->down_sc) g_cu.cuMemFree(L->down_sc);
        }
        free(m->layers);
    }
    bpe_free(&m->bpe);
    memset(m, 0, sizeof(*m));
}

static bool ensure_model_loaded(const char *model_spec, int use_fp8) {
    if (!cuda_init_once()) return false;
    g_cu.cuCtxSetCurrent(g_cu.ctx);

    char snap[512];
    if (!qwen_resolve_snapshot(model_spec, snap)) {
        fprintf(stderr, "[KRAM Neural] Cannot locate model snapshot for: %s\n", model_spec);
        return false;
    }
    if (g_mod.loaded && strcmp(g_mod.snapshot_dir, snap) == 0 && g_mod.use_fp8 == use_fp8) {
        return true;
    }
    unload_model(&g_mod);

    double t0 = kram_now_sec();
    char tok_path[600];
    snprintf(tok_path, sizeof(tok_path), "%s/tokenizer.json", snap);
    if (!bpe_load(tok_path, &g_mod.bpe)) {
        fprintf(stderr, "[KRAM Neural] Failed to load tokenizer: %s\n", tok_path);
        return false;
    }

    qwen_weights_t w;
    if (!qwen_weights_open(snap, &w)) {
        fprintf(stderr, "[KRAM Neural] Failed to open safetensors in: %s\n", snap);
        bpe_free(&g_mod.bpe);
        return false;
    }

    g_mod.cfg = w.cfg;
    snprintf(g_mod.snapshot_dir, sizeof(g_mod.snapshot_dir), "%s", snap);
    g_mod.use_fp8 = use_fp8;

    int H = w.cfg.hidden_size;
    int I = w.cfg.intermediate_size;
    int V = w.cfg.vocab_size;
    int Hq = w.cfg.num_q_heads;
    int Hkv = w.cfg.num_kv_heads;
    int Dh = w.cfg.head_dim;
    int qdim = Hq * Dh;
    int kvdim = Hkv * Dh;

    const uint8_t *p = qwen_tensor_ptr(&w, "model.embed_tokens.weight", NULL, NULL);
    if (!p || !upload_weight(p, (size_t)V * H, 0, &g_mod.embed_w, NULL)) { qwen_weights_close(&w); unload_model(&g_mod); return false; }

    const uint8_t *ph = qwen_tensor_ptr(&w, "lm_head.weight", NULL, NULL);
    if (ph) {
        g_mod.tied_head = false;
        if (!upload_weight(ph, (size_t)V * H, 0, &g_mod.lm_head_w, NULL)) { qwen_weights_close(&w); unload_model(&g_mod); return false; }
    } else {
        g_mod.tied_head = true;
        g_mod.lm_head_w = g_mod.embed_w;
    }

    p = qwen_tensor_ptr(&w, "model.norm.weight", NULL, NULL);
    if (!p || !upload_weight(p, (size_t)H, 0, &g_mod.final_ln, NULL)) { qwen_weights_close(&w); unload_model(&g_mod); return false; }

    g_mod.layers = (gpu_layer_t *)calloc((size_t)w.cfg.num_layers, sizeof(gpu_layer_t));
    uint8_t *qkv_cat = (uint8_t *)malloc((size_t)(qdim + 2 * kvdim) * H * 2);
    uint8_t *qkv_bcat = (uint8_t *)malloc((size_t)(qdim + 2 * kvdim) * 2);
    uint8_t *gu_cat = (uint8_t *)malloc((size_t)(2 * I) * H * 2);

    for (int l = 0; l < w.cfg.num_layers; l++) {
        gpu_layer_t *L = &g_mod.layers[l];
        char nm[128];

        snprintf(nm, sizeof(nm), "model.layers.%d.input_layernorm.weight", l);
        p = qwen_tensor_ptr(&w, nm, NULL, NULL);
        if (!p || !upload_weight(p, (size_t)H, 0, &L->in_ln, NULL)) goto fail_load;

        snprintf(nm, sizeof(nm), "model.layers.%d.post_attention_layernorm.weight", l);
        p = qwen_tensor_ptr(&w, nm, NULL, NULL);
        if (!p || !upload_weight(p, (size_t)H, 0, &L->post_ln, NULL)) goto fail_load;

        /* Fuse Q, K, V projection weights & biases */
        snprintf(nm, sizeof(nm), "model.layers.%d.self_attn.q_proj.weight", l);
        const uint8_t *qw = qwen_tensor_ptr(&w, nm, NULL, NULL);
        snprintf(nm, sizeof(nm), "model.layers.%d.self_attn.k_proj.weight", l);
        const uint8_t *kw = qwen_tensor_ptr(&w, nm, NULL, NULL);
        snprintf(nm, sizeof(nm), "model.layers.%d.self_attn.v_proj.weight", l);
        const uint8_t *vw = qwen_tensor_ptr(&w, nm, NULL, NULL);
        if (!qw || !kw || !vw) goto fail_load;
        memcpy(qkv_cat, qw, (size_t)qdim * H * 2);
        memcpy(qkv_cat + (size_t)qdim * H * 2, kw, (size_t)kvdim * H * 2);
        memcpy(qkv_cat + (size_t)(qdim + kvdim) * H * 2, vw, (size_t)kvdim * H * 2);
        if (!upload_weight(qkv_cat, (size_t)(qdim + 2 * kvdim) * H, use_fp8, &L->qkv_w, &L->qkv_sc)) goto fail_load;

        memset(qkv_bcat, 0, (size_t)(qdim + 2 * kvdim) * 2);
        snprintf(nm, sizeof(nm), "model.layers.%d.self_attn.q_proj.bias", l);
        p = qwen_tensor_ptr(&w, nm, NULL, NULL); if (p) memcpy(qkv_bcat, p, (size_t)qdim * 2);
        snprintf(nm, sizeof(nm), "model.layers.%d.self_attn.k_proj.bias", l);
        p = qwen_tensor_ptr(&w, nm, NULL, NULL); if (p) memcpy(qkv_bcat + (size_t)qdim * 2, p, (size_t)kvdim * 2);
        snprintf(nm, sizeof(nm), "model.layers.%d.self_attn.v_proj.bias", l);
        p = qwen_tensor_ptr(&w, nm, NULL, NULL); if (p) memcpy(qkv_bcat + (size_t)(qdim + kvdim) * 2, p, (size_t)kvdim * 2);
        if (!upload_weight(qkv_bcat, (size_t)(qdim + 2 * kvdim), 0, &L->qkv_b, NULL)) goto fail_load;

        snprintf(nm, sizeof(nm), "model.layers.%d.self_attn.o_proj.weight", l);
        p = qwen_tensor_ptr(&w, nm, NULL, NULL);
        if (!p || !upload_weight(p, (size_t)H * H, use_fp8, &L->o_w, &L->o_sc)) goto fail_load;

        /* Fuse Gate & Up MLP weights */
        snprintf(nm, sizeof(nm), "model.layers.%d.mlp.gate_proj.weight", l);
        const uint8_t *gw = qwen_tensor_ptr(&w, nm, NULL, NULL);
        snprintf(nm, sizeof(nm), "model.layers.%d.mlp.up_proj.weight", l);
        const uint8_t *uw = qwen_tensor_ptr(&w, nm, NULL, NULL);
        if (!gw || !uw) goto fail_load;
        memcpy(gu_cat, gw, (size_t)I * H * 2);
        memcpy(gu_cat + (size_t)I * H * 2, uw, (size_t)I * H * 2);
        if (!upload_weight(gu_cat, (size_t)(2 * I) * H, use_fp8, &L->gu_w, &L->gu_sc)) goto fail_load;

        snprintf(nm, sizeof(nm), "model.layers.%d.mlp.down_proj.weight", l);
        p = qwen_tensor_ptr(&w, nm, NULL, NULL);
        if (!p || !upload_weight(p, (size_t)H * I, use_fp8, &L->down_w, &L->down_sc)) goto fail_load;
    }

    free(qkv_cat); free(qkv_bcat); free(gu_cat);
    qwen_weights_close(&w);

    /* Precompute RoPE cos/sin tables up to 2048 positions */
    g_mod.max_rope = 2048;
    int half = Dh / 2;
    float *hcos = (float *)malloc((size_t)g_mod.max_rope * half * sizeof(float));
    float *hsin = (float *)malloc((size_t)g_mod.max_rope * half * sizeof(float));
    for (int pos = 0; pos < g_mod.max_rope; pos++) {
        for (int i = 0; i < half; i++) {
            double inv_freq = 1.0 / pow((double)g_mod.cfg.rope_theta, (double)(2 * i) / (double)Dh);
            double ang = (double)pos * inv_freq;
            hcos[pos * half + i] = (float)cos(ang);
            hsin[pos * half + i] = (float)sin(ang);
        }
    }
    g_cu.cuMemAlloc(&g_mod.cos_tbl, (size_t)g_mod.max_rope * half * sizeof(float));
    g_cu.cuMemAlloc(&g_mod.sin_tbl, (size_t)g_mod.max_rope * half * sizeof(float));
    g_cu.cuMemcpyHtoD(g_mod.cos_tbl, hcos, (size_t)g_mod.max_rope * half * sizeof(float));
    g_cu.cuMemcpyHtoD(g_mod.sin_tbl, hsin, (size_t)g_mod.max_rope * half * sizeof(float));
    free(hcos); free(hsin);

    g_mod.loaded = true;
    fprintf(stderr, "[KRAM Neural] Loaded %s (%dL H=%d %s) in %.2fs\n",
            model_spec, g_mod.cfg.num_layers, g_mod.cfg.hidden_size,
            use_fp8 ? "FP8-E4M3" : "BF16", kram_now_sec() - t0);
    return true;

fail_load:
    free(qkv_cat); free(qkv_bcat); free(gu_cat);
    qwen_weights_close(&w);
    g_mod.loaded = true;
    unload_model(&g_mod);
    return false;
}

static bool ensure_scratch(gpu_model_t *m, int B, int max_seq) {
    if (m->alloc_B >= B && m->alloc_seq >= max_seq) return true;
    free_scratch(m);

    int H = m->cfg.hidden_size;
    int I = m->cfg.intermediate_size;
    int V = m->cfg.vocab_size;
    int Hq = m->cfg.num_q_heads;
    int Hkv = m->cfg.num_kv_heads;
    int Dh = m->cfg.head_dim;
    int qkv_dim = Hq * Dh + 2 * Hkv * Dh;
    int max_act = (I > H) ? I : H;

    bool ok = true;
    ok &= (g_cu.cuMemAlloc(&m->d_x,      (size_t)B * H * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_norm,   (size_t)B * H * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_qkv,    (size_t)B * qkv_dim * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_q,      (size_t)B * Hq * Dh * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_attn,   (size_t)B * H * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_o,      (size_t)B * H * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_gu,     (size_t)B * 2 * I * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_act,    (size_t)B * I * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_down,   (size_t)B * H * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_logits, (size_t)B * V * 2) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_fp8_act, (size_t)B * max_act) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_act_amax_u32, sizeof(uint32_t)) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_act_scale, sizeof(float)) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_step, sizeof(int)) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_pos, sizeof(int)) == 0);
    ok &= (g_cu.cuMemAlloc(&m->d_cur_toks, (size_t)B * sizeof(uint32_t)) == 0);

    size_t kv_bytes = (size_t)B * Hkv * max_seq * Dh * 2;
    m->d_k_cache = (CUdeviceptr *)calloc((size_t)m->cfg.num_layers, sizeof(CUdeviceptr));
    m->d_v_cache = (CUdeviceptr *)calloc((size_t)m->cfg.num_layers, sizeof(CUdeviceptr));
    for (int l = 0; l < m->cfg.num_layers && ok; l++) {
        ok &= (g_cu.cuMemAlloc(&m->d_k_cache[l], kv_bytes) == 0);
        ok &= (g_cu.cuMemAlloc(&m->d_v_cache[l], kv_bytes) == 0);
    }
    if (!ok) { free_scratch(m); return false; }
    m->alloc_B = B;
    m->alloc_seq = max_seq;
    return true;
}

/* Deterministic Cached Linear GEMM via cuBLASLt (REDUCTION_SCHEME_NONE, ZERO heuristic overhead!) */
static bool gpu_linear_plan(const lt_plan_t *pl, cublasLtMatmulDesc_t opDesc,
                            CUdeviceptr d_W, CUdeviceptr d_X, CUdeviceptr d_Y) {
    float alpha = 1.0f, beta = 0.0f;
    CUdeviceptr d_B_in = d_X;
    if (pl->is_fp8) {
        int total = pl->B * pl->K;
        unsigned int grid = (unsigned int)((total + 255) / 256);
        if (grid > 512) grid = 512;
        void *a0[] = { &g_mod.d_act_amax_u32 };
        g_cu.cuLaunchKernel(g_cu.fn_absmax_init, 1, 1, 1, 1, 1, 1, 0, g_cu.stream, a0, NULL);
        void *a1[] = { &d_X, &total, &g_mod.d_act_amax_u32 };
        g_cu.cuLaunchKernel(g_cu.fn_bf16_absmax, grid, 1, 1, 256, 1, 1, 0, g_cu.stream, a1, NULL);
        void *a2[] = { &d_X, &g_mod.d_fp8_act, &total, &g_mod.d_act_amax_u32, &g_mod.d_act_scale };
        g_cu.cuLaunchKernel(g_cu.fn_bf16_to_fp8, grid, 1, 1, 256, 1, 1, 0, g_cu.stream, a2, NULL);
        d_B_in = g_mod.d_fp8_act;
    }

    cublasStatus_t st = g_cu.cublasLtMatmul(
        g_cu.cublasLt, opDesc ? opDesc : pl->opDesc, &alpha,
        (const void *)d_W, pl->aDesc,
        (const void *)d_B_in, pl->bDesc,
        &beta, (const void *)d_Y, pl->cDesc, (void *)d_Y, pl->cDesc,
        &pl->algo, NULL, 0, g_cu.stream);
    return (st == 0);
}

/* Emit ONE complete autoregressive Transformer step + Top-K CDF + Encode/Decode step onto g_cu.stream */
static bool launch_one_step(int B, int max_seq, int top_k, int mode,
                            CUdeviceptr d_target_all, CUdeviceptr d_out_cf, CUdeviceptr d_out_esc,
                            CUdeviceptr d_rans_state, CUdeviceptr d_rans_bytes, CUdeviceptr d_rans_pos,
                            CUdeviceptr d_esc_toks, CUdeviceptr d_esc_pos, CUdeviceptr d_decoded_all) {
    gpu_model_t *m = &g_mod;
    int H = m->cfg.hidden_size;
    int I = m->cfg.intermediate_size;
    int V = m->cfg.vocab_size;
    int Hq = m->cfg.num_q_heads;
    int Hkv = m->cfg.num_kv_heads;
    int Dh = m->cfg.head_dim;
    int qkv_dim = Hq * Dh + 2 * Hkv * Dh;
    float eps = m->cfg.rms_norm_eps;
    float attn_scale = 1.0f / sqrtf((float)Dh);

    /* 1. Embedding lookup */
    {
        void *args[] = { &m->embed_w, &m->d_cur_toks, &m->d_x, &B, &H };
        g_cu.cuLaunchKernel(g_cu.fn_embed, (unsigned)((H + 255) / 256), (unsigned)B, 1, 256, 1, 1, 0, g_cu.stream, args, NULL);
    }

    /* 2. Transformer Layers */
    for (int l = 0; l < m->cfg.num_layers; l++) {
        gpu_layer_t *L = &m->layers[l];
        void *a_ln[] = { &m->d_x, &L->in_ln, &m->d_norm, &B, &H, &eps };
        g_cu.cuLaunchKernel(g_cu.fn_rmsnorm, (unsigned)B, 1, 1, 256, 1, 1, 0, g_cu.stream, a_ln, NULL);

        if (!gpu_linear_plan(&m->plans[0], L->op_qkv, L->qkv_w, m->d_norm, m->d_qkv)) return false;

        void *a_rope[] = { &m->d_qkv, &L->qkv_b, &m->cos_tbl, &m->sin_tbl,
                           &m->d_q, &m->d_k_cache[l], &m->d_v_cache[l],
                           &m->d_pos, &B, &Hq, &Hkv, &Dh, &max_seq };
        g_cu.cuLaunchKernel(g_cu.fn_rope_kv, (unsigned)(Hq + Hkv), (unsigned)B, 1, (unsigned)(Dh / 2), 1, 1, 0, g_cu.stream, a_rope, NULL);

        int gqa = Hq / Hkv;
        void *a_att[] = { &m->d_q, &m->d_k_cache[l], &m->d_v_cache[l], &m->d_attn,
                          &m->d_pos, &B, &Hq, &Hkv, &Dh, &max_seq, &attn_scale };
        g_cu.cuLaunchKernel(g_cu.fn_gqa_flash, (unsigned)Hkv, (unsigned)B, 1, 32, (unsigned)gqa, 1, 0, g_cu.stream, a_att, NULL);

        if (!gpu_linear_plan(&m->plans[1], L->op_o, L->o_w, m->d_attn, m->d_o)) return false;

        void *a_rln[] = { &m->d_x, &m->d_o, &L->post_ln, &m->d_norm, &B, &H, &eps };
        g_cu.cuLaunchKernel(g_cu.fn_res_rmsnorm, (unsigned)B, 1, 1, 256, 1, 1, 0, g_cu.stream, a_rln, NULL);

        if (!gpu_linear_plan(&m->plans[2], L->op_gu, L->gu_w, m->d_norm, m->d_gu)) return false;

        void *a_swi[] = { &m->d_gu, &m->d_act, &B, &I };
        g_cu.cuLaunchKernel(g_cu.fn_swiglu, (unsigned)((I + 255) / 256), (unsigned)B, 1, 256, 1, 1, 0, g_cu.stream, a_swi, NULL);

        if (!gpu_linear_plan(&m->plans[3], L->op_down, L->down_w, m->d_act, m->d_down)) return false;

        int bh = B * H;
        void *a_add[] = { &m->d_x, &m->d_down, &bh };
        g_cu.cuLaunchKernel(g_cu.fn_res_add, (unsigned)((bh + 255) / 256), 1, 1, 256, 1, 1, 0, g_cu.stream, a_add, NULL);
    }

    /* 3. Final RMSNorm + LM Head (skip on WARMUP mode == 0 to save 35% of warmup time!) */
    if (mode != 0) {
        void *a_fln[] = { &m->d_x, &m->final_ln, &m->d_norm, &B, &H, &eps };
        g_cu.cuLaunchKernel(g_cu.fn_rmsnorm, (unsigned)B, 1, 1, 256, 1, 1, 0, g_cu.stream, a_fln, NULL);

        /* LM head is ALWAYS deterministic BF16! */
        if (!gpu_linear_plan(&m->plans[4], m->plans[4].opDesc, m->lm_head_w, m->d_norm, m->d_logits)) return false;
    }

    /* 4. Deterministic Top-K CDF + Fused Encode OR Zero-Sync On-GPU rANS Decode! */
    {
        void *a_tk[] = { &m->d_logits, &B, &V, &top_k, &mode, &m->d_step, &m->d_pos,
                         &m->d_cur_toks, &d_target_all, &d_out_cf, &d_out_esc,
                         &d_rans_state, &d_rans_bytes, &d_rans_pos,
                         &d_esc_toks, &d_esc_pos, &d_decoded_all };
        g_cu.cuLaunchKernel(g_cu.fn_topk_step, (unsigned)B, 1, 1, 256, 1, 1, 0, g_cu.stream, a_tk, NULL);
        void *a_inc[] = { &m->d_step, &m->d_pos };
        g_cu.cuLaunchKernel(g_cu.fn_inc_step_pos, 1, 1, 1, 1, 1, 1, 0, g_cu.stream, a_inc, NULL);
    }
    return true;
}

/* Helper: run `n_steps` via CUDA Graph capture & replay when available (zero CPU launch overhead!) */
static bool run_steps_graphed(int n_steps, int B, int max_seq, int top_k, int mode,
                              CUdeviceptr d_target_all, CUdeviceptr d_out_cf, CUdeviceptr d_out_esc,
                              CUdeviceptr d_rans_state, CUdeviceptr d_rans_bytes, CUdeviceptr d_rans_pos,
                              CUdeviceptr d_esc_toks, CUdeviceptr d_esc_pos, CUdeviceptr d_decoded_all) {
    if (n_steps <= 0) return true;
    static bool printed_graph = false;

    /* Run 1 warmup/probe step cleanly if n_steps <= 2, or capture graph for n_steps >= 4! */
    if (n_steps >= 4 && g_cu.cuStreamBeginCapture && g_cu.cuGraphInstantiateWithFlags) {
        CUgraph graph = NULL;
        CUgraphExec gexec = NULL;
        CUresult br = g_cu.cuStreamBeginCapture(g_cu.stream, 0);
        if (br == 0) {
            bool ok = launch_one_step(B, max_seq, top_k, mode, d_target_all, d_out_cf, d_out_esc,
                                      d_rans_state, d_rans_bytes, d_rans_pos,
                                      d_esc_toks, d_esc_pos, d_decoded_all);
            CUresult er = g_cu.cuStreamEndCapture(g_cu.stream, &graph);
            CUresult ir = (ok && er == 0 && graph) ? g_cu.cuGraphInstantiateWithFlags(&gexec, graph, 0) : -1;
            if (ir == 0) {
                g_cu.cuGraphDestroy(graph);
                if (!printed_graph && mode != 0) { fprintf(stderr, "[KRAM CUDA] CUDA Graph ON (B=%d steps=%d)\n", B, n_steps); printed_graph = true; }
                for (int s = 0; s < n_steps; s++) {
                    if (g_cu.cuGraphLaunch(gexec, g_cu.stream) != 0) {
                        g_cu.cuGraphExecDestroy(gexec);
                        return false;
                    }
                }
                CUresult sr = g_cu.cuStreamSynchronize(g_cu.stream);
                g_cu.cuGraphExecDestroy(gexec);
                if (sr != 0) fprintf(stderr, "[KRAM CUDA ERR] cuStreamSynchronize (graph mode=%d) returned %d\n", mode, sr);
                return (sr == 0);
            }
            if (!printed_graph && mode != 0) {
                fprintf(stderr, "[KRAM CUDA] CUDA Graph FALLBACK (br=%d ok=%d er=%d ir=%d)\n", br, ok?1:0, er, ir);
                printed_graph = true;
            }
            if (graph) g_cu.cuGraphDestroy(graph);
        }
    }

    /* Fallback direct loop */
    for (int s = 0; s < n_steps; s++) {
        if (!launch_one_step(B, max_seq, top_k, mode, d_target_all, d_out_cf, d_out_esc,
                             d_rans_state, d_rans_bytes, d_rans_pos,
                             d_esc_toks, d_esc_pos, d_decoded_all)) return false;
    }
    CUresult sr = g_cu.cuStreamSynchronize(g_cu.stream);
    if (sr != 0) fprintf(stderr, "[KRAM CUDA ERR] cuStreamSynchronize (direct mode=%d) returned %d\n", mode, sr);
    return (sr == 0);
}

/* ============================================================================
 * 64-Bit rANS Backward Encoder (exact dual of GPU kernel's on-GPU rANS decode!)
 * SCALE_BITS = 16, RANS_L = (1ULL << 31), byte renormalization
 * ============================================================================ */
#define NRANS_L (1ULL << 31)

static void encode_n_streams_rans(const uint32_t *cf, int n_steps, int B,
                                  uint64_t *out_states, kram_buf_t *out_bytes, uint32_t *out_lens) {
    kram_buf_t rev;
    buf_init_cap(&rev, (size_t)n_steps * 2 + 64);
    for (int b = 0; b < B; b++) {
        rev.len = 0;
        uint64_t st = NRANS_L;
        for (int s = n_steps - 1; s >= 0; s--) {
            uint32_t packed = cf[(size_t)s * B + b];
            uint32_t cum  = packed & 0xFFFFu;
            uint32_t freq = (packed >> 16) + 1u;
            uint64_t x_max = ((NRANS_L >> 16) << 8) * (uint64_t)freq;
            while (st >= x_max) {
                buf_push(&rev, (uint8_t)(st & 0xFFu));
                st >>= 8;
            }
            st = ((st / freq) << 16) + (st % freq) + cum;
        }
        out_states[b] = st;
        out_lens[b] = (uint32_t)rev.len;
        buf_reserve(out_bytes, rev.len);
        for (size_t k = rev.len; k > 0; k--) out_bytes->data[out_bytes->len++] = rev.data[k - 1];
    }
    buf_free(&rev);
}

/* ============================================================================
 * Public Neural Compress & Decompress API
 *
 * Wire format (magic "KRN6"):
 *   [4B "KRN6"][u8 flags: bit0=use_fp8][u16 model_len][model_spec]
 *   [uvarint raw_len][uvarint n_tok][uvarint B][uvarint L][uvarint W][uvarint P][u16 top_k]
 *   [uvarint r_streams_len][r_streams_bytes (all W*B streams)]
 *   [uvarint states_meta_len][Zstd/LZMA2(states + stream_lens + esc_counts)]
 *   [uvarint esc_comp_len][LZMA2(3 byte-planes of all uint24 escape tokens!)]
 * ============================================================================ */
#define WARM_PREFIX 32

bool kram_neural_compress(const uint8_t *raw, size_t len, const kram_neural_opts_t *opts, kram_buf_t *out) {
    const char *mspec = (opts && opts->model_spec && opts->model_spec[0]) ? opts->model_spec : "Qwen/Qwen2.5-0.5B";
    int L = (opts && opts->chunk_len > 0) ? opts->chunk_len : 512;
    int max_B = (opts && opts->batch_size > 0) ? opts->batch_size : 512;
    int top_k = (opts && opts->top_k > 0 && opts->top_k <= 512) ? opts->top_k : 512;
    int use_fp8 = opts ? opts->use_fp8 : 1;

    /* Auto-size max batch to RTX 5090 VRAM: 768 for 0.5B, 512 for 1.5B, 256 for 3B (1024 ctx) / 384 (512 ctx) */
    if (!ensure_model_loaded(mspec, use_fp8)) return false;
    if (!opts || opts->batch_size <= 0) {
        if (g_mod.cfg.num_layers <= 24) max_B = (L <= 512) ? 768 : 384;
        else if (g_mod.cfg.num_layers <= 28) max_B = (L <= 512) ? 512 : 256;
        else max_B = (L <= 512) ? 384 : 256;
    } else if (g_mod.cfg.num_layers >= 32) {
        int cap = (L <= 512) ? 384 : 256;
        if (max_B > cap) max_B = cap;
    }

    double t0 = kram_now_sec();
    uint32_t *toks = NULL;
    size_t n_tok = 0;
    if (!bpe_encode(&g_mod.bpe, raw, len, &toks, &n_tok) || n_tok == 0) {
        free(toks); return false;
    }
    /* Quick BPE round-trip sanity check */
    {
        kram_buf_t chk; buf_init_cap(&chk, len);
        bool cok = bpe_decode(&g_mod.bpe, toks, n_tok, &chk);
        if (!cok || chk.len != len || memcmp(chk.data, raw, len) != 0) {
            fprintf(stderr, "[KRAM BPE ERROR] roundtrip mismatch: ok=%d got=%zu exp=%zu\n", cok?1:0, chk.len, len);
            buf_free(&chk); free(toks); return false;
        }
        buf_free(&chk);
    }

    /* Partition tokens into B parallel contiguous streams, each W windows of L tokens */
    int B = (int)((n_tok + (size_t)L - 1) / (size_t)L);
    if (B > max_B) B = max_B;
    if (B < 1) B = 1;
    /* Align B to multiple of 16 for optimal Tensor Core FP8/BF16 utilization when B >= 16! */
    int B_pad = (B >= 16) ? ((B + 15) & ~15) : B;
    if (B_pad > max_B) B_pad = max_B;
    B = B_pad;

    int stream_len = (int)((n_tok + (size_t)B - 1) / (size_t)B);
    int W = (stream_len + L - 1) / L;
    if (W == 1 && stream_len < L) L = stream_len; /* Eliminate empty padding steps! */
    int P = (W > 1) ? WARM_PREFIX : 0;
    if (P >= L) P = 0;
    int max_seq = P + L + 1;

    if (!ensure_scratch(&g_mod, B, max_seq)) { free(toks); return false; }
    if (!ensure_lt_plans(&g_mod, B)) { free(toks); return false; }

    /* Build padded stream matrix [B][W * L] */
    size_t stride = (size_t)W * (size_t)L;
    uint32_t *smat = (uint32_t *)malloc((size_t)B * stride * sizeof(uint32_t));
    uint32_t bos = (uint32_t)g_mod.cfg.bos_token_id;
    for (int b = 0; b < B; b++) {
        size_t start = (size_t)b * (size_t)stream_len;
        for (size_t i = 0; i < stride; i++) {
            size_t gi = start + i;
            smat[(size_t)b * stride + i] = (i < (size_t)stream_len && gi < n_tok) ? toks[gi] : bos;
        }
    }
    free(toks);

    /* Allocate window GPU buffers */
    CUdeviceptr d_target = 0, d_cf = 0, d_esc = 0;
    g_cu.cuMemAlloc(&d_target, (size_t)(P + L) * B * sizeof(uint32_t));
    g_cu.cuMemAlloc(&d_cf,     (size_t)L * B * sizeof(uint32_t));
    g_cu.cuMemAlloc(&d_esc,    (size_t)L * B * sizeof(int));

    uint32_t *h_init   = (uint32_t *)malloc((size_t)B * sizeof(uint32_t));
    uint32_t *h_target = (uint32_t *)malloc((size_t)(P + L) * B * sizeof(uint32_t));
    uint32_t *h_cf     = (uint32_t *)malloc((size_t)L * B * sizeof(uint32_t));
    int      *h_esc    = (int *)malloc((size_t)L * B * sizeof(int));

    kram_buf_t all_rans_bytes, meta_raw;
    buf_init_cap(&all_rans_bytes, len / 2 + 1024);
    buf_init_cap(&meta_raw, (size_t)W * B * 16 + 256);

    uint32_t *esc_list = NULL;
    size_t n_esc = 0, cap_esc = 4096;
    esc_list = (uint32_t *)malloc(cap_esc * sizeof(uint32_t));

    uint64_t *w_states = (uint64_t *)malloc((size_t)B * sizeof(uint64_t));
    uint32_t *w_lens   = (uint32_t *)malloc((size_t)B * sizeof(uint32_t));

    bool ok = true;
    for (int w = 0; w < W && ok; w++) {
        int cur_P = (w > 0) ? P : 0;
        /* Set initial token & warm-start prefix (last P tokens of previous window -> 0 bytes overhead!) */
        int zero = 0;
        g_cu.cuMemcpyHtoD(g_mod.d_pos, &zero, sizeof(int));

        if (cur_P > 0) {
            /* Feed token at (w*L - cur_P) as init, then warmup (cur_P - 1) tokens so KV cache has all cur_P prefix tokens! */
            for (int b = 0; b < B; b++) {
                size_t base = (size_t)b * stride + (size_t)w * L - (size_t)cur_P;
                h_init[b] = smat[base];
                for (int t = 0; t < cur_P - 1; t++) h_target[(size_t)t * B + b] = smat[base + 1 + t];
            }
            g_cu.cuMemcpyHtoD(g_mod.d_cur_toks, h_init, (size_t)B * sizeof(uint32_t));
            g_cu.cuMemcpyHtoD(d_target, h_target, (size_t)(cur_P - 1) * B * sizeof(uint32_t));
            g_cu.cuMemcpyHtoD(g_mod.d_step, &zero, sizeof(int));
            ok = run_steps_graphed(cur_P - 1, B, max_seq, top_k, 0, d_target, 0, 0, 0, 0, 0, 0, 0, 0);
            if (!ok) break;
        } else {
            for (int b = 0; b < B; b++) h_init[b] = bos;
            g_cu.cuMemcpyHtoD(g_mod.d_cur_toks, h_init, (size_t)B * sizeof(uint32_t));
        }

        /* Encode win_L target tokens (trim final window to exact stream_len -> ZERO fake bos escapes!) */
        int win_L = (w == W - 1) ? (stream_len - w * L) : L;
        if (win_L < 1) win_L = 1;
        for (int s = 0; s < win_L; s++) {
            for (int b = 0; b < B; b++) {
                h_target[(size_t)s * B + b] = smat[(size_t)b * stride + (size_t)w * L + (size_t)s];
            }
        }
        g_cu.cuMemcpyHtoD(d_target, h_target, (size_t)win_L * B * sizeof(uint32_t));
        g_cu.cuMemcpyHtoD(g_mod.d_step, &zero, sizeof(int));

        ok = run_steps_graphed(win_L, B, max_seq, top_k, 1, d_target, d_cf, d_esc, 0, 0, 0, 0, 0, 0);
        if (!ok) break;

        g_cu.cuMemcpyDtoH(h_cf,  d_cf,  (size_t)win_L * B * sizeof(uint32_t));
        g_cu.cuMemcpyDtoH(h_esc, d_esc, (size_t)win_L * B * sizeof(int));

        /* Backward 64-bit rANS across all B streams of this window */
        encode_n_streams_rans(h_cf, win_L, B, w_states, &all_rans_bytes, w_lens);

        /* Collect escape tokens per stream b (in decode order s = 0..win_L-1!) */
        for (int b = 0; b < B; b++) {
            buf_append_u64le(&meta_raw, w_states[b]);
            buf_write_uvarint(&meta_raw, w_lens[b]);
            uint32_t ecnt = 0;
            for (int s = 0; s < win_L; s++) {
                int ev = h_esc[(size_t)s * B + b];
                if (ev >= 0) {
                    if (n_esc == cap_esc) { cap_esc *= 2; esc_list = (uint32_t *)realloc(esc_list, cap_esc * sizeof(uint32_t)); }
                    esc_list[n_esc++] = (uint32_t)ev;
                    ecnt++;
                }
            }
            buf_write_uvarint(&meta_raw, ecnt);
        }
    }

    g_cu.cuMemFree(d_target); g_cu.cuMemFree(d_cf); g_cu.cuMemFree(d_esc);
    free(smat); free(h_init); free(h_target); free(h_cf); free(h_esc);
    free(w_states); free(w_lens);

    if (!ok) {
        free(esc_list); buf_free(&all_rans_bytes); buf_free(&meta_raw);
        return false;
    }

    /* Byte-plane split uint24 escape tokens (3 planes: hi, mid, lo) + LZMA2 */
    kram_buf_t esc_planes, esc_comp, meta_comp;
    buf_init_cap(&esc_planes, n_esc * 3);
    for (size_t i = 0; i < n_esc; i++) buf_push(&esc_planes, (uint8_t)((esc_list[i] >> 16) & 0xFF));
    for (size_t i = 0; i < n_esc; i++) buf_push(&esc_planes, (uint8_t)((esc_list[i] >> 8) & 0xFF));
    for (size_t i = 0; i < n_esc; i++) buf_push(&esc_planes, (uint8_t)(esc_list[i] & 0xFF));
    free(esc_list);

    buf_init(&esc_comp);
    if (esc_planes.len > 0) lzma2_compress_buf(esc_planes.data, esc_planes.len, 6, &esc_comp);
    buf_free(&esc_planes);

    buf_init(&meta_comp);
    zstd_compress_buf(meta_raw.data, meta_raw.len, 9, false, &meta_comp);
    buf_free(&meta_raw);

    /* Serialize final KRN6 payload */
    buf_append(out, "KRN6", 4);
    buf_push(out, (uint8_t)(use_fp8 ? 1 : 0));
    uint16_t mslen = (uint16_t)strlen(mspec);
    buf_append_u16le(out, mslen);
    buf_append(out, mspec, mslen);
    buf_write_uvarint(out, len);
    buf_write_uvarint(out, n_tok);
    buf_write_uvarint(out, (uint64_t)B);
    buf_write_uvarint(out, (uint64_t)L);
    buf_write_uvarint(out, (uint64_t)W);
    buf_write_uvarint(out, (uint64_t)P);
    buf_append_u16le(out, (uint16_t)top_k);
    buf_write_uvarint(out, n_esc);
    buf_write_uvarint(out, all_rans_bytes.len);
    buf_append(out, all_rans_bytes.data, all_rans_bytes.len);
    buf_write_uvarint(out, meta_comp.len);
    buf_append(out, meta_comp.data, meta_comp.len);
    buf_write_uvarint(out, esc_comp.len);
    buf_append(out, esc_comp.data, esc_comp.len);

    double dt = kram_now_sec() - t0;
    fprintf(stderr, "[KRAM Neural ENC] %.2f MB -> %.2f MB (%.2f%%, esc=%.2f%%) in %.2fs (%.2f MB/s)\n",
            (double)len / 1048576.0, (double)out->len / 1048576.0,
            100.0 * (double)out->len / (double)len,
            100.0 * (double)n_esc / (double)n_tok,
            dt, dt > 0 ? ((double)len / 1048576.0) / dt : 0.0);

    buf_free(&all_rans_bytes); buf_free(&meta_comp); buf_free(&esc_comp);
    return true;
}

bool kram_neural_decompress(const uint8_t *comp, size_t len, kram_buf_t *out) {
    if (len < 16 || memcmp(comp, "KRN6", 4) != 0) return false;
    size_t pos = 4;
    int use_fp8 = comp[pos++] & 1;
    uint16_t mslen = rd_u16le(comp + pos); pos += 2;
    if (pos + mslen > len || mslen >= 512) return false;
    char mspec[512];
    memcpy(mspec, comp + pos, mslen); mspec[mslen] = '\0'; pos += mslen;

    uint64_t raw_len = 0, n_tok = 0, B64 = 0, L64 = 0, W64 = 0, P64 = 0, n_esc = 0;
    if (!buf_read_uvarint(comp, len, &pos, &raw_len)) return false;
    if (!buf_read_uvarint(comp, len, &pos, &n_tok))   return false;
    if (!buf_read_uvarint(comp, len, &pos, &B64))     return false;
    if (!buf_read_uvarint(comp, len, &pos, &L64))     return false;
    if (!buf_read_uvarint(comp, len, &pos, &W64))     return false;
    if (!buf_read_uvarint(comp, len, &pos, &P64))     return false;
    if (pos + 2 > len) return false;
    int top_k = (int)rd_u16le(comp + pos); pos += 2;
    if (!buf_read_uvarint(comp, len, &pos, &n_esc))   return false;

    uint64_t rbytes_len = 0, meta_clen = 0, esc_clen = 0;
    if (!buf_read_uvarint(comp, len, &pos, &rbytes_len) || pos + rbytes_len > len) return false;
    const uint8_t *rbytes = comp + pos; pos += (size_t)rbytes_len;
    if (!buf_read_uvarint(comp, len, &pos, &meta_clen) || pos + meta_clen > len) return false;
    const uint8_t *meta_c = comp + pos; pos += (size_t)meta_clen;
    if (!buf_read_uvarint(comp, len, &pos, &esc_clen) || pos + esc_clen > len) return false;
    const uint8_t *esc_c = comp + pos;

    if (!ensure_model_loaded(mspec, use_fp8)) return false;
    int B = (int)B64, L = (int)L64, W = (int)W64, P = (int)P64;
    int max_seq = P + L + 1;
    if (!ensure_scratch(&g_mod, B, max_seq)) return false;
    if (!ensure_lt_plans(&g_mod, B)) return false;

    double t0 = kram_now_sec();

    kram_buf_t meta_raw, esc_planes;
    buf_init(&meta_raw); buf_init(&esc_planes);
    if (!zstd_decompress_buf(meta_c, (size_t)meta_clen, &meta_raw)) { buf_free(&meta_raw); return false; }
    if (esc_clen > 0 && !lzma2_decompress_buf(esc_c, (size_t)esc_clen, &esc_planes)) {
        buf_free(&meta_raw); buf_free(&esc_planes); return false;
    }
    if (esc_planes.len != n_esc * 3) { buf_free(&meta_raw); buf_free(&esc_planes); return false; }

    uint32_t *esc_toks = n_esc ? (uint32_t *)malloc((size_t)n_esc * sizeof(uint32_t)) : NULL;
    for (size_t i = 0; i < (size_t)n_esc; i++) {
        esc_toks[i] = ((uint32_t)esc_planes.data[i] << 16) |
                      ((uint32_t)esc_planes.data[n_esc + i] << 8) |
                      (uint32_t)esc_planes.data[2 * n_esc + i];
    }
    buf_free(&esc_planes);

    /* Upload all rANS bytes & escape tokens ONCE to GPU (zero per-step PCIe traffic!) */
    CUdeviceptr d_rbytes = 0, d_etoks = 0, d_rstate = 0, d_rpos = 0, d_epos = 0, d_dec = 0, d_warm = 0;
    /* Pad rANS buffer by 32 bytes so GPU renorm never reads past allocation */
    g_cu.cuMemAlloc(&d_rbytes, (size_t)rbytes_len + 64);
    g_cu.cuMemsetD8(d_rbytes, 0, (size_t)rbytes_len + 64);
    if (rbytes_len > 0) g_cu.cuMemcpyHtoD(d_rbytes, rbytes, (size_t)rbytes_len);

    g_cu.cuMemAlloc(&d_etoks, (size_t)(n_esc + 16) * sizeof(uint32_t));
    if (n_esc > 0) g_cu.cuMemcpyHtoD(d_etoks, esc_toks, (size_t)n_esc * sizeof(uint32_t));
    free(esc_toks);

    g_cu.cuMemAlloc(&d_rstate, (size_t)B * sizeof(uint64_t));
    g_cu.cuMemAlloc(&d_rpos,   (size_t)B * sizeof(uint32_t));
    g_cu.cuMemAlloc(&d_epos,   (size_t)B * sizeof(uint32_t));
    g_cu.cuMemAlloc(&d_dec,    (size_t)L * B * sizeof(uint32_t));
    g_cu.cuMemAlloc(&d_warm,   (size_t)(P + 1) * B * sizeof(uint32_t));

    uint64_t *h_rstate = (uint64_t *)malloc((size_t)B * sizeof(uint64_t));
    uint32_t *h_rpos   = (uint32_t *)malloc((size_t)B * sizeof(uint32_t));
    uint32_t *h_epos   = (uint32_t *)malloc((size_t)B * sizeof(uint32_t));
    uint32_t *h_init   = (uint32_t *)malloc((size_t)B * sizeof(uint32_t));
    uint32_t *h_warm   = (uint32_t *)malloc((size_t)(P + 1) * B * sizeof(uint32_t));
    uint32_t *h_dec    = (uint32_t *)malloc((size_t)L * B * sizeof(uint32_t));

    size_t stride = (size_t)W * (size_t)L;
    uint32_t *smat = (uint32_t *)malloc((size_t)B * stride * sizeof(uint32_t));
    uint32_t bos = (uint32_t)g_mod.cfg.bos_token_id;

    size_t mpos = 0;
    uint32_t r_cursor = 0, e_cursor = 0;
    bool ok = true;

    for (int w = 0; w < W && ok; w++) {
        for (int b = 0; b < B; b++) {
            if (mpos + 8 > meta_raw.len) { ok = false; break; }
            h_rstate[b] = rd_u64le(meta_raw.data + mpos); mpos += 8;
            uint64_t rl = 0, ec = 0;
            if (!buf_read_uvarint(meta_raw.data, meta_raw.len, &mpos, &rl) ||
                !buf_read_uvarint(meta_raw.data, meta_raw.len, &mpos, &ec)) { ok = false; break; }
            h_rpos[b] = r_cursor; r_cursor += (uint32_t)rl;
            h_epos[b] = e_cursor; e_cursor += (uint32_t)ec;
        }
        if (!ok) break;

        int cur_P = (w > 0) ? P : 0;
        int zero = 0;
        g_cu.cuMemcpyHtoD(g_mod.d_pos, &zero, sizeof(int));

        if (cur_P > 0) {
            for (int b = 0; b < B; b++) {
                size_t base = (size_t)b * stride + (size_t)w * L - (size_t)cur_P;
                h_init[b] = smat[base];
                for (int t = 0; t < cur_P - 1; t++) h_warm[(size_t)t * B + b] = smat[base + 1 + t];
            }
            g_cu.cuMemcpyHtoD(g_mod.d_cur_toks, h_init, (size_t)B * sizeof(uint32_t));
            g_cu.cuMemcpyHtoD(d_warm, h_warm, (size_t)(cur_P - 1) * B * sizeof(uint32_t));
            g_cu.cuMemcpyHtoD(g_mod.d_step, &zero, sizeof(int));
            ok = run_steps_graphed(cur_P - 1, B, max_seq, top_k, 0, d_warm, 0, 0, 0, 0, 0, 0, 0, 0);
            if (!ok) break;
        } else {
            for (int b = 0; b < B; b++) h_init[b] = bos;
            g_cu.cuMemcpyHtoD(g_mod.d_cur_toks, h_init, (size_t)B * sizeof(uint32_t));
        }

        g_cu.cuMemcpyHtoD(d_rstate, h_rstate, (size_t)B * sizeof(uint64_t));
        g_cu.cuMemcpyHtoD(d_rpos,   h_rpos,   (size_t)B * sizeof(uint32_t));
        g_cu.cuMemcpyHtoD(d_epos,   h_epos,   (size_t)B * sizeof(uint32_t));
        g_cu.cuMemcpyHtoD(g_mod.d_step, &zero, sizeof(int));

        int stream_len_dec = (int)((n_tok + (size_t)B - 1) / (size_t)B);
        int win_L = (w == W - 1) ? (stream_len_dec - w * L) : L;
        if (win_L < 1) win_L = 1;

        /* ZERO-SYNC ON-GPU rANS DECODE ACROSS ALL win_L STEPS! */
        ok = run_steps_graphed(win_L, B, max_seq, top_k, 2, 0, 0, 0,
                               d_rstate, d_rbytes, d_rpos, d_etoks, d_epos, d_dec);
        if (!ok) break;

        g_cu.cuMemcpyDtoH(h_dec, d_dec, (size_t)win_L * B * sizeof(uint32_t));
        for (int s = 0; s < win_L; s++) {
            for (int b = 0; b < B; b++) {
                smat[(size_t)b * stride + (size_t)w * L + (size_t)s] = h_dec[(size_t)s * B + b];
            }
        }
    }

    g_cu.cuMemFree(d_rbytes); g_cu.cuMemFree(d_etoks); g_cu.cuMemFree(d_rstate);
    g_cu.cuMemFree(d_rpos);   g_cu.cuMemFree(d_epos);  g_cu.cuMemFree(d_dec); g_cu.cuMemFree(d_warm);
    free(h_rstate); free(h_rpos); free(h_epos); free(h_init); free(h_warm); free(h_dec);
    buf_free(&meta_raw);

    if (!ok) { free(smat); return false; }

    /* Flatten streams back to original token order & BPE decode */
    uint32_t *flat = (uint32_t *)malloc((size_t)n_tok * sizeof(uint32_t));
    int stream_len = (int)((n_tok + (size_t)B - 1) / (size_t)B);
    for (int b = 0; b < B; b++) {
        size_t start = (size_t)b * (size_t)stream_len;
        for (int i = 0; i < stream_len && start + (size_t)i < (size_t)n_tok; i++) {
            flat[start + (size_t)i] = smat[(size_t)b * stride + (size_t)i];
        }
    }
    free(smat);

    bool bpe_ok = bpe_decode(&g_mod.bpe, flat, (size_t)n_tok, out);
    ok = bpe_ok && (out->len == (size_t)raw_len);
    if (!ok) {
        size_t bad_i = 0;
        for (size_t i = 0; i < (size_t)n_tok; i++) {
            if (flat[i] >= g_mod.bpe.vocab_size || !g_mod.bpe.vocab[flat[i]].bytes) { bad_i = i; break; }
        }
        fprintf(stderr, "[KRAM Neural DEC DIAG] bpe_ok=%d out_len=%zu exp=%llu bad_i=%zu bad_tid=%u vocab=%u\n",
                bpe_ok ? 1 : 0, out->len, (unsigned long long)raw_len, bad_i,
                bad_i < (size_t)n_tok ? flat[bad_i] : 0, g_mod.bpe.vocab_size);
    }
    free(flat);

    double dt = kram_now_sec() - t0;
    fprintf(stderr, "[KRAM Neural DEC] %.2f MB decoded (%s) in %.2fs (%.2f MB/s)\n",
            (double)raw_len / 1048576.0, ok ? "EXACT" : "FAIL",
            dt, dt > 0 ? ((double)raw_len / 1048576.0) / dt : 0.0);
    return ok;
}

void kram_neural_shutdown(void) {
    if (!g_cu.ok) return;
    unload_model(&g_mod);
    if (g_cu.d_lt_ws) g_cu.cuMemFree(g_cu.d_lt_ws);
    if (g_cu.mod) g_cu.cuModuleUnload(g_cu.mod);
    if (g_cu.cublasLt) g_cu.cublasLtDestroy(g_cu.cublasLt);
    if (g_cu.cublas) g_cu.cublasDestroy(g_cu.cublas);
    if (g_cu.stream) g_cu.cuStreamDestroy(g_cu.stream);
    if (g_cu.ctx) g_cu.cuCtxDestroy(g_cu.ctx);
    memset(&g_cu, 0, sizeof(g_cu));
}
