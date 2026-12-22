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

/* BitBltPlugin ARGB32 kernels (solid fill, Rule 3 copy, Rule 34 premultiplied alpha-blend) */
void     llvmir_simd_bitblt_fill_u32(uint32_t *dst, int64_t dst_pitch,
                                     uint32_t fill_word, int64_t w, int64_t h);
void     llvmir_simd_bitblt_copy_u32(uint32_t *dst, int64_t dst_pitch,
                                     const uint32_t *src, int64_t src_pitch,
                                     int64_t w, int64_t h,
                                     int32_t v_dir, int32_t h_dir);
void     llvmir_simd_bitblt_blend34_u32(uint32_t *dst, int64_t dst_pitch,
                                        const uint32_t *src, int64_t src_pitch,
                                        int64_t w, int64_t h);

/* Matrix2x3Plugin 2D affine point/rectangle/compose kernels */
void     llvmir_simd_m23_transform_point(double *out_xy, const float *m,
                                         double x, double y);
void     llvmir_simd_m23_transform_rect(double *out_minmax4, const float *m,
                                        double ox, double oy, double cx, double cy);
void     llvmir_simd_m23_compose(float *dst, const float *m1, const float *m2);

/* LargeIntegers 32-bit limb kernels */
int32_t  llvmir_simd_li_cmp_u32(const uint32_t *a, const uint32_t *b, int64_t n);
uint32_t llvmir_simd_li_add_u32(uint32_t *out,
                                const uint32_t *short_p, int64_t short_len,
                                const uint32_t *long_p, int64_t long_len);
uint32_t llvmir_simd_li_sub_u32(uint32_t *out,
                                const uint32_t *small_p, int64_t small_len,
                                const uint32_t *large_p, int64_t large_len);
void     llvmir_simd_li_mul_u32(uint32_t *out,
                                const uint32_t *short_p, int64_t short_len,
                                const uint32_t *long_p, int64_t long_len);
void     llvmir_simd_li_bitand_u32(uint32_t *out,
                                   const uint32_t *short_p, int64_t short_len,
                                   const uint32_t *long_p);
void     llvmir_simd_li_bitor_u32(uint32_t *out,
                                  const uint32_t *short_p, int64_t short_len,
                                  const uint32_t *long_p, int64_t long_len);
void     llvmir_simd_li_bitxor_u32(uint32_t *out,
                                   const uint32_t *short_p, int64_t short_len,
                                   const uint32_t *long_p, int64_t long_len);

/* Bulk WordArray (u32), IntegerArray (i32) & Float64Array (f64) kernels (SimdBulkVM) */
int64_t  llvmir_simd_u32_sum(const uint32_t *a, int64_t n);
uint32_t llvmir_simd_u32_min(const uint32_t *a, int64_t n);
uint32_t llvmir_simd_u32_max(const uint32_t *a, int64_t n);
void     llvmir_simd_u32_axpy(uint32_t *y, const uint32_t *x, uint32_t alpha, int64_t n);
void     llvmir_simd_u32_bitand(uint32_t *dst, const uint32_t *src, int64_t n);
void     llvmir_simd_u32_bitor(uint32_t *dst, const uint32_t *src, int64_t n);
void     llvmir_simd_u32_bitxor(uint32_t *dst, const uint32_t *src, int64_t n);
int64_t  llvmir_simd_u32_ctpop(const uint32_t *a, int64_t n);
uint32_t llvmir_simd_u32_hash(const uint32_t *a, int64_t n);

int64_t  llvmir_simd_i32_sum(const int32_t *a, int64_t n);
int32_t  llvmir_simd_i32_min(const int32_t *a, int64_t n);
int32_t  llvmir_simd_i32_max(const int32_t *a, int64_t n);
void     llvmir_simd_i32_axpy(int32_t *y, const int32_t *x, int32_t alpha, int64_t n);

double   llvmir_simd_f64_sum(const double *a, int64_t n);
double   llvmir_simd_f64_min(const double *a, int64_t n);
double   llvmir_simd_f64_max(const double *a, int64_t n);
void     llvmir_simd_f64_axpy(double *y, const double *x, double alpha, int64_t n);
uint32_t llvmir_simd_f64_hash(const uint32_t *a, int64_t n_f64);

#ifdef __cplusplus
}
#endif

#endif /* PHARO_LLVMIR_SIMD_PRIMS_H */
