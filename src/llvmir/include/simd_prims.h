/* simd_prims.h - Single-source auto-vectorized Spur64 data-parallel primitive kernels.
 *
 * Compiled once from src/llvmir/src/simd_prims.c into target-specific LLVM IR & object:
 *   - Native x86-64: baseline SSE2 (-march=x86-64 -mtune=generic -ffp-contract=off)
 *   - Native AArch64: baseline NEON (-march=armv8-a -ffp-contract=off)
 *   - WebAssembly: Wasm SIMD128 (-msimd128 -ffp-contract=off when WASM_SIMD128=ON)
 *
 * Every function is a pure leaf kernel:
 *   - Zero VM globals, zero VM callbacks, zero allocations, zero setjmp/longjmp.
 *   - Zero over-reads past buffer end (strict scalar tail).
 *   - Bit-exact IEEE-754 & Spur64 semantics matching Cogit & Stock StackVM.
 */
#ifndef PHARO_LLVMIR_SIMD_PRIMS_H
#define PHARO_LLVMIR_SIMD_PRIMS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Byte / String kernels (prim 105, prim 156, prim 158, MiscPrimitivePlugin) */
int64_t  llvmir_simd_first_diff_u8(const uint8_t *a, const uint8_t *b, int64_t n);
int64_t  llvmir_simd_compare_bytes_collated(const uint8_t *s1, int64_t len1,
                                            const uint8_t *s2, int64_t len2,
                                            const uint8_t *order);
int32_t  llvmir_simd_bytes_equal(const uint8_t *a, const uint8_t *b, int64_t n);
int64_t  llvmir_simd_index_of_byte(const uint8_t *p, int64_t start0, int64_t n, uint8_t needle);
int64_t  llvmir_simd_find_first_in_set(const uint8_t *s, int64_t start0, int64_t n,
                                       const uint8_t *map256);
int64_t  llvmir_simd_find_substring(const uint8_t *key, int64_t key_len,
                                    const uint8_t *body, int64_t body_len,
                                    int64_t start0, const uint8_t *table);
void     llvmir_simd_copy_bytes_fwd(uint8_t *dst, const uint8_t *src, int64_t n);

/* Float32Array kernels (FloatArrayPlugin) */
void     llvmir_simd_f32_add_array(float *dst, const float *src, int64_t n);
void     llvmir_simd_f32_sub_array(float *dst, const float *src, int64_t n);
void     llvmir_simd_f32_mul_array(float *dst, const float *src, int64_t n);
void     llvmir_simd_f32_div_array(float *dst, const float *src, int64_t n);
int32_t  llvmir_simd_f32_has_zero(const float *src, int64_t n);
void     llvmir_simd_f32_add_scalar(float *dst, double val, int64_t n);
void     llvmir_simd_f32_sub_scalar(float *dst, double val, int64_t n);
void     llvmir_simd_f32_mul_scalar(float *dst, double val, int64_t n);
int32_t  llvmir_simd_f32_equal(const float *a, const float *b, int64_t n);
uint32_t llvmir_simd_f32_hash(const uint32_t *a, int64_t n);

/* Portable shufflevector & masked-tail kernels (v16u8, v4f32, v2f64) */
void     llvmir_simd_reverse_bytes(uint8_t *dst, const uint8_t *src, int64_t n);
void     llvmir_simd_masked_copy_tail_u8(uint8_t *dst, const uint8_t *src, int64_t n);
float    llvmir_simd_f32_dot(const float *a, const float *b, int64_t n);
void     llvmir_simd_f64_add_array(double *dst, const double *src, int64_t n);
double   llvmir_simd_f64_dot(const double *a, const double *b, int64_t n);

/* Column-major @llvm.matrix.* matrix & GEMM kernels (MatrixVM) */
void     llvmir_simd_mat2x2_mul_f32(float *out, const float *a, const float *b);
void     llvmir_simd_mat2x2_mul_f64(double *out, const double *a, const double *b);
void     llvmir_simd_mat3x3_mul_f32(float *out, const float *a, const float *b);
void     llvmir_simd_mat3x3_mul_f64(double *out, const double *a, const double *b);
void     llvmir_simd_mat4x4_mul_f32(float *out, const float *a, const float *b);
void     llvmir_simd_mat4x4_mul_f64(double *out, const double *a, const double *b);
void     llvmir_simd_mat4x4_transpose_f32(float *out, const float *a);
void     llvmir_simd_mat4x4_transpose_f64(double *out, const double *a);
void     llvmir_simd_mat4x4_vec_mul_f32(float *out, const float *m, const float *v);
void     llvmir_simd_mat4x4_vec_mul_f64(double *out, const double *m, const double *v);
void     llvmir_simd_mat_transpose_f32(float *out, const float *a, int64_t rows, int64_t cols);
void     llvmir_simd_mat_transpose_f64(double *out, const double *a, int64_t rows, int64_t cols);
void     llvmir_simd_gemm_f32(float *c, const float *a, const float *b,
                              int64_t m, int64_t n, int64_t k,
                              float alpha, float beta,
                              int32_t trans_a, int32_t trans_b);
void     llvmir_simd_gemm_f64(double *c, const double *a, const double *b,
                              int64_t m, int64_t n, int64_t k,
                              double alpha, double beta,
                              int32_t trans_a, int32_t trans_b);

#ifdef __cplusplus
}
#endif

#endif /* PHARO_LLVMIR_SIMD_PRIMS_H */
