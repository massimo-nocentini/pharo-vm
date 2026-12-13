/* simd_prims.c - Single-source auto-vectorized Spur64 data-parallel primitive kernels.
 *
 * Authored once in portable C using Clang vector_size(16) + clean auto-vectorizable
 * loops so LLVM lowers directly to:
 *   - x86-64: baseline SSE2 (pcmpeqb, pmovmskb, addps, mulps, addpd, mulpd, cmpeqps, paddd)
 *   - AArch64: baseline NEON (cmeq.16b, umaxv, fadd.4s, fmul.4s, fadd.2d, fcmeq.4s, add.4s)
 *   - WebAssembly: Wasm SIMD128 (v128.load, i8x16.eq, v128.any_true, f32x4.add, f32x4.mul,
 *                                f64x2.add, f32x4.eq, i32x4.add)
 *
 * Rules:
 *   - Pure leaf functions: NO VM headers, NO globals, NO allocations, NO setjmp/longjmp.
 *   - Zero over-reads past [ptr, ptr + n): every vector loop stops at i + VEC <= n and
 *     finishes with an exact scalar tail.
 *   - Strict IEEE-754 semantics (-ffp-contract=off, no fast-math).
 */
#include "simd_prims.h"

#if defined(__SSE2__) || defined(__ARM_NEON) || defined(__aarch64__) || defined(__wasm_simd128__)
#define LLVMIR_HAVE_SIMD128 1
#else
#define LLVMIR_HAVE_SIMD128 0
#endif

#if LLVMIR_HAVE_SIMD128
typedef uint8_t  v16u8 __attribute__((vector_size(16)));
typedef int8_t   v16i8 __attribute__((vector_size(16)));
typedef uint32_t v4u32 __attribute__((vector_size(16)));
typedef int32_t  v4i32 __attribute__((vector_size(16)));
typedef float    v4f32 __attribute__((vector_size(16)));
typedef double   v2f64 __attribute__((vector_size(16)));

static inline v16u8
load_v16u8(const uint8_t *p)
{
    v16u8 v;
    __builtin_memcpy(&v, p, 16);
    return v;
}

static inline void
store_v16u8(uint8_t *p, v16u8 v)
{
    __builtin_memcpy(p, &v, 16);
}

static inline v4f32
load_v4f32(const float *p)
{
    v4f32 v;
    __builtin_memcpy(&v, p, 16);
    return v;
}

static inline v16u8
splat_v16u8(uint8_t x)
{
    return (v16u8){ x, x, x, x, x, x, x, x, x, x, x, x, x, x, x, x };
}

/* Portable 128-bit any-nonzero test on a comparison mask (each lane is 0x00 or 0xFF).
 * Lowers to pmovmskb+test (x86-64 SSE2), umaxv (AArch64 NEON), v128.any_true (Wasm SIMD128). */
static inline int
any_mask_v16i8(v16i8 m)
{
#if defined(__clang__)
    return __builtin_reduce_or((v16u8)m) != 0;
#else
    uint64_t lo, hi;
    __builtin_memcpy(&lo, (const uint8_t *)&m, 8);
    __builtin_memcpy(&hi, (const uint8_t *)&m + 8, 8);
    return (lo | hi) != 0;
#endif
}

static inline int
any_mask_v4i32(v4i32 m)
{
#if defined(__clang__)
    return __builtin_reduce_or((v4u32)m) != 0;
#else
    uint64_t lo, hi;
    __builtin_memcpy(&lo, (const uint8_t *)&m, 8);
    __builtin_memcpy(&hi, (const uint8_t *)&m + 8, 8);
    return (lo | hi) != 0;
#endif
}
#endif /* LLVMIR_HAVE_SIMD128 */

/* =========================================================================
 * 1. First differing byte index (prim 158, MiscPrimitivePlugin>>compareString)
 * ========================================================================= */
int64_t
llvmir_simd_first_diff_u8(const uint8_t *a, const uint8_t *b, int64_t n)
{
    int64_t i = 0;
#if LLVMIR_HAVE_SIMD128
    for (; i + 32 <= n; i += 32) {
        v16i8 d0 = (load_v16u8(a + i) != load_v16u8(b + i));
        v16i8 d1 = (load_v16u8(a + i + 16) != load_v16u8(b + i + 16));
        if (__builtin_expect(any_mask_v16i8(d0 | d1), 0)) {
            int64_t off = any_mask_v16i8(d0) ? i : (i + 16);
            for (int64_t j = 0; j < 16; j++) {
                if (a[off + j] != b[off + j]) {
                    return off + j;
                }
            }
        }
    }
    for (; i + 16 <= n; i += 16) {
        v16u8 va = load_v16u8(a + i);
        v16u8 vb = load_v16u8(b + i);
        v16i8 neq = (va != vb);
        if (__builtin_expect(any_mask_v16i8(neq), 0)) {
            for (int64_t j = 0; j < 16; j++) {
                if (a[i + j] != b[i + j]) {
                    return i + j;
                }
            }
        }
    }
#endif
    for (; i < n; i++) {
        if (a[i] != b[i]) {
            return i;
        }
    }
    return n;
}

/* =========================================================================
 * 2. ByteString compare with optional 256-byte collation table (prim 158)
 *    Returns exact signed (c1 - c2) or (len1 - len2).
 *    Even with a non-identity collation table, identical bytes map to
 *    identical collated values (x == y => order[x] == order[y]), so SIMD
 *    equality scanning skips equal chunks at full vector speed.
 * ========================================================================= */
int64_t
llvmir_simd_compare_bytes_collated(const uint8_t *s1, int64_t len1,
                                   const uint8_t *s2, int64_t len2,
                                   const uint8_t *order)
{
    int64_t min_len = (len1 < len2) ? len1 : len2;
    if (order == (const uint8_t *)0) {
        int64_t k = llvmir_simd_first_diff_u8(s1, s2, min_len);
        if (k < min_len) {
            return (int64_t)s1[k] - (int64_t)s2[k];
        }
        return len1 - len2;
    }

    int64_t pos = 0;
    int32_t false_diffs = 0;
    while (pos < min_len) {
        int64_t k = pos + llvmir_simd_first_diff_u8(s1 + pos, s2 + pos, min_len - pos);
        if (k >= min_len) {
            return len1 - len2;
        }
        int64_t c1 = (int64_t)order[s1[k]];
        int64_t c2 = (int64_t)order[s2[k]];
        if (c1 != c2) {
            return c1 - c2;
        }
        pos = k + 1;
        /* Degenerate guard: strings differing only in case (e.g. 'AAAA' vs 'aaaa')
         * switch to a tight scalar loop after 4 false diffs. */
        if (++false_diffs >= 4) {
            for (; pos < min_len; pos++) {
                c1 = (int64_t)order[s1[pos]];
                c2 = (int64_t)order[s2[pos]];
                if (c1 != c2) {
                    return c1 - c2;
                }
            }
            return len1 - len2;
        }
    }
    return len1 - len2;
}

/* =========================================================================
 * 3. Byte-array exact equality (prim 156: ByteArray>>=)
 * ========================================================================= */
int32_t
llvmir_simd_bytes_equal(const uint8_t *a, const uint8_t *b, int64_t n)
{
    int64_t i = 0;
#if LLVMIR_HAVE_SIMD128
    for (; i + 32 <= n; i += 32) {
        v16i8 d0 = (load_v16u8(a + i) != load_v16u8(b + i));
        v16i8 d1 = (load_v16u8(a + i + 16) != load_v16u8(b + i + 16));
        if (__builtin_expect(any_mask_v16i8(d0 | d1), 0)) {
            return 0;
        }
    }
    for (; i + 16 <= n; i += 16) {
        v16u8 va = load_v16u8(a + i);
        v16u8 vb = load_v16u8(b + i);
        if (__builtin_expect(any_mask_v16i8(va != vb), 0)) {
            return 0;
        }
    }
#endif
    for (; i < n; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

/* =========================================================================
 * 4. Index of ASCII/byte value in byte buffer (MiscPrimitivePlugin)
 *    Returns 1-based index or 0 if not found.
 * ========================================================================= */
int64_t
llvmir_simd_index_of_byte(const uint8_t *p, int64_t start0, int64_t n, uint8_t needle)
{
    int64_t i = start0;
#if LLVMIR_HAVE_SIMD128
    v16u8 vn = splat_v16u8(needle);
#if !defined(__wasm_simd128__)
    for (; i + 32 <= n; i += 32) {
        v16i8 e0 = (load_v16u8(p + i) == vn);
        v16i8 e1 = (load_v16u8(p + i + 16) == vn);
        if (__builtin_expect(any_mask_v16i8(e0 | e1), 0)) {
            int64_t off = any_mask_v16i8(e0) ? i : (i + 16);
            for (int64_t j = 0; j < 16; j++) {
                if (p[off + j] == needle) {
                    return off + j + 1;
                }
            }
        }
    }
#endif
    for (; i + 16 <= n; i += 16) {
        v16u8 v = load_v16u8(p + i);
        v16i8 eq = (v == vn);
        if (__builtin_expect(any_mask_v16i8(eq), 0)) {
            for (int64_t j = 0; j < 16; j++) {
                if (p[i + j] == needle) {
                    return i + j + 1;
                }
            }
        }
    }
#endif
    for (; i < n; i++) {
        if (p[i] == needle) {
            return i + 1;
        }
    }
    return 0;
}

/* =========================================================================
 * 5. Find first byte in 256-byte inclusion map (MiscPrimitivePlugin)
 *    Returns 1-based index or 0 if not found.
 * ========================================================================= */
int64_t
llvmir_simd_find_first_in_set(const uint8_t *s, int64_t start0, int64_t n,
                              const uint8_t *map256)
{
    int64_t i = start0;
#if LLVMIR_HAVE_SIMD128
    if (n - start0 >= 32) {
        /* Scan the 256-byte map in 16 vector loads to extract small target sets (<= 8). */
        uint8_t targets[8];
        int32_t count = 0;
        v16u8 vzero = splat_v16u8(0);
        for (int32_t base = 0; base < 256; base += 16) {
            v16u8 mv = load_v16u8(map256 + base);
            if (any_mask_v16i8(mv != vzero)) {
                for (int32_t k = 0; k < 16; k++) {
                    if (map256[base + k] != 0) {
                        if (count == 8) {
                            count = 9;
                            break;
                        }
                        targets[count++] = (uint8_t)(base + k);
                    }
                }
                if (count > 8) {
                    break;
                }
            }
        }
        if (count == 0) {
            return 0;
        }
        if (count == 1) {
            return llvmir_simd_index_of_byte(s, start0, n, targets[0]);
        }
        if (count <= 4) {
            v16u8 t0 = splat_v16u8(targets[0]);
            v16u8 t1 = splat_v16u8(targets[1]);
            v16u8 t2 = splat_v16u8(targets[(count > 2) ? 2 : 0]);
            v16u8 t3 = splat_v16u8(targets[(count > 3) ? 3 : 0]);
            for (; i + 16 <= n; i += 16) {
                v16u8 v = load_v16u8(s + i);
                v16i8 hit = (v == t0) | (v == t1) | (v == t2) | (v == t3);
                if (__builtin_expect(any_mask_v16i8(hit), 0)) {
                    for (int64_t j = 0; j < 16; j++) {
                        if (map256[s[i + j]] != 0) {
                            return i + j + 1;
                        }
                    }
                }
            }
            for (; i < n; i++) {
                if (map256[s[i]] != 0) {
                    return i + 1;
                }
            }
            return 0;
        }
        if (count <= 8) {
            v16u8 t0 = splat_v16u8(targets[0]);
            v16u8 t1 = splat_v16u8(targets[1]);
            v16u8 t2 = splat_v16u8(targets[2]);
            v16u8 t3 = splat_v16u8(targets[3]);
            v16u8 t4 = splat_v16u8(targets[4]);
            v16u8 t5 = splat_v16u8(targets[(count > 5) ? 5 : 0]);
            v16u8 t6 = splat_v16u8(targets[(count > 6) ? 6 : 0]);
            v16u8 t7 = splat_v16u8(targets[(count > 7) ? 7 : 0]);
            for (; i + 16 <= n; i += 16) {
                v16u8 v = load_v16u8(s + i);
                v16i8 hit = ((v == t0) | (v == t1) | (v == t2) | (v == t3))
                          | ((v == t4) | (v == t5) | (v == t6) | (v == t7));
                if (__builtin_expect(any_mask_v16i8(hit), 0)) {
                    for (int64_t j = 0; j < 16; j++) {
                        if (map256[s[i + j]] != 0) {
                            return i + j + 1;
                        }
                    }
                }
            }
            for (; i < n; i++) {
                if (map256[s[i]] != 0) {
                    return i + 1;
                }
            }
            return 0;
        }
    }
#endif
    for (; i < n; i++) {
        if (map256[s[i]] != 0) {
            return i + 1;
        }
    }
    return 0;
}

/* =========================================================================
 * 6. Substring search with 256-byte matchTable (MiscPrimitivePlugin)
 *    Uses SIMD candidate filtering on the exact equivalence class of key[0]
 *    ({ b : table[b] == table[key[0]] }; size 1 for case-sensitive, 2 for
 *    case-insensitive) followed by exact matchTable verification.
 * ========================================================================= */
int64_t
llvmir_simd_find_substring(const uint8_t *key, int64_t key_len,
                           const uint8_t *body, int64_t body_len,
                           int64_t start0, const uint8_t *table)
{
    if (key_len <= 0 || start0 > body_len - key_len) {
        return 0;
    }
    int64_t end_pos = body_len - key_len + 1; /* exclusive upper bound for startIndex */
    uint8_t k0_mapped = table[key[0]];

#if LLVMIR_HAVE_SIMD128
    if (end_pos - start0 >= 16) {
        /* Find all bytes b in 0..255 with table[b] == k0_mapped (up to 4). */
        uint8_t eq_bytes[4];
        int32_t eq_count = 0;
        v16u8 vk0 = splat_v16u8(k0_mapped);
        for (int32_t base = 0; base < 256; base += 16) {
            v16u8 tv = load_v16u8(table + base);
            if (any_mask_v16i8(tv == vk0)) {
                for (int32_t m = 0; m < 16; m++) {
                    if (table[base + m] == k0_mapped) {
                        if (eq_count == 4) {
                            eq_count = 5;
                            break;
                        }
                        eq_bytes[eq_count++] = (uint8_t)(base + m);
                    }
                }
                if (eq_count > 4) {
                    break;
                }
            }
        }
        if (eq_count == 1) {
            uint8_t c0 = eq_bytes[0];
            v16u8 vc0 = splat_v16u8(c0);
            int64_t pos = start0;
            for (; pos + 16 <= end_pos; pos += 16) {
                v16u8 bv = load_v16u8(body + pos);
                if (__builtin_expect(any_mask_v16i8(bv == vc0), 0)) {
                    for (int64_t j = 0; j < 16; j++) {
                        if (body[pos + j] == c0) {
                            int64_t idx = 1;
                            while (idx < key_len
                                   && table[body[pos + j + idx]] == table[key[idx]]) {
                                idx++;
                            }
                            if (idx == key_len) {
                                return pos + j + 1;
                            }
                        }
                    }
                }
            }
            for (; pos < end_pos; pos++) {
                if (body[pos] == c0) {
                    int64_t idx = 1;
                    while (idx < key_len && table[body[pos + idx]] == table[key[idx]]) {
                        idx++;
                    }
                    if (idx == key_len) {
                        return pos + 1;
                    }
                }
            }
            return 0;
        }
        if (eq_count <= 4) {
            v16u8 vc0 = splat_v16u8(eq_bytes[0]);
            v16u8 vc1 = splat_v16u8(eq_bytes[1]);
            v16u8 vc2 = splat_v16u8(eq_bytes[(eq_count > 2) ? 2 : 0]);
            v16u8 vc3 = splat_v16u8(eq_bytes[(eq_count > 3) ? 3 : 0]);
            int64_t pos = start0;
            for (; pos + 16 <= end_pos; pos += 16) {
                v16u8 bv = load_v16u8(body + pos);
                v16i8 hit = (bv == vc0) | (bv == vc1) | (bv == vc2) | (bv == vc3);
                if (__builtin_expect(any_mask_v16i8(hit), 0)) {
                    for (int64_t j = 0; j < 16; j++) {
                        if (table[body[pos + j]] == k0_mapped) {
                            int64_t idx = 1;
                            while (idx < key_len
                                   && table[body[pos + j + idx]] == table[key[idx]]) {
                                idx++;
                            }
                            if (idx == key_len) {
                                return pos + j + 1;
                            }
                        }
                    }
                }
            }
            for (; pos < end_pos; pos++) {
                if (table[body[pos]] == k0_mapped) {
                    int64_t idx = 1;
                    while (idx < key_len && table[body[pos + idx]] == table[key[idx]]) {
                        idx++;
                    }
                    if (idx == key_len) {
                        return pos + 1;
                    }
                }
            }
            return 0;
        }
    }
#endif

    for (int64_t pos = start0; pos < end_pos; pos++) {
        if (table[body[pos]] == k0_mapped) {
            int64_t idx = 1;
            while (idx < key_len && table[body[pos + idx]] == table[key[idx]]) {
                idx++;
            }
            if (idx == key_len) {
                return pos + 1;
            }
        }
    }
    return 0;
}

/* =========================================================================
 * 7. Forward byte copy (prim 105: replaceFrom:to:with:startingAt: bits fast path)
 *    Caller guarantees either disjoint buffers OR dst <= src (repStart >= start).
 *    Note: for dst <= src with 16-byte forward loads/stores, iteration i+16 reads
 *    src[i+16..i+31] >= dst[i+16..i+31], strictly past iteration i's write [i..i+15].
 * ========================================================================= */
void
llvmir_simd_copy_bytes_fwd(uint8_t *dst, const uint8_t *src, int64_t n)
{
    if (dst == src || n <= 0) {
        return;
    }
    int64_t i = 0;
#if LLVMIR_HAVE_SIMD128
    /* Use explicit 16-byte vector load/store chunks so forward order is preserved
     * even when 0 < (src - dst) < 16 (and LLVM emits movups / ldr q / v128.load+store). */
    for (; i + 16 <= n; i += 16) {
        v16u8 v = load_v16u8(src + i);
        store_v16u8(dst + i, v);
    }
#endif
    for (; i < n; i++) {
        dst[i] = src[i];
    }
}

/* =========================================================================
 * 8. Float32Array element-wise array ops (FloatArrayPlugin)
 *    By Boldo-Melquiond / Figueroa (53 >= 2*24 + 2), binary32 op in binary64
 *    rounded back to binary32 has zero double-rounding for +, -, *, /.
 *    We split dst == src vs disjoint (restrict) so LLVM vectorizes cleanly
 *    without runtime alias-check overhead!
 * ========================================================================= */
static void
f32_add_disjoint(float * __restrict dst, const float * __restrict src, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        dst[i] = (float)((double)dst[i] + (double)src[i]);
    }
}

static void
f32_add_self(float * __restrict dst, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        double x = (double)dst[i];
        dst[i] = (float)(x + x);
    }
}

void
llvmir_simd_f32_add_array(float *dst, const float *src, int64_t n)
{
    if (dst == src) {
        f32_add_self(dst, n);
    } else {
        f32_add_disjoint(dst, src, n);
    }
}

static void
f32_sub_disjoint(float * __restrict dst, const float * __restrict src, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        dst[i] = (float)((double)dst[i] - (double)src[i]);
    }
}

static void
f32_sub_self(float * __restrict dst, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        double x = (double)dst[i];
        dst[i] = (float)(x - x);
    }
}

void
llvmir_simd_f32_sub_array(float *dst, const float *src, int64_t n)
{
    if (dst == src) {
        f32_sub_self(dst, n);
    } else {
        f32_sub_disjoint(dst, src, n);
    }
}

static void
f32_mul_disjoint(float * __restrict dst, const float * __restrict src, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        dst[i] = (float)((double)dst[i] * (double)src[i]);
    }
}

static void
f32_mul_self(float * __restrict dst, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        double x = (double)dst[i];
        dst[i] = (float)(x * x);
    }
}

void
llvmir_simd_f32_mul_array(float *dst, const float *src, int64_t n)
{
    if (dst == src) {
        f32_mul_self(dst, n);
    } else {
        f32_mul_disjoint(dst, src, n);
    }
}

static void
f32_div_disjoint(float * __restrict dst, const float * __restrict src, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        dst[i] = (float)((double)dst[i] / (double)src[i]);
    }
}

static void
f32_div_self(float * __restrict dst, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        double x = (double)dst[i];
        dst[i] = (float)(x / x);
    }
}

void
llvmir_simd_f32_div_array(float *dst, const float *src, int64_t n)
{
    if (dst == src) {
        f32_div_self(dst, n);
    } else {
        f32_div_disjoint(dst, src, n);
    }
}

/* =========================================================================
 * 9. Float32Array zero pre-scan (FloatArrayPlugin>>primitiveDivFloatArray)
 *    Returns 1 if any element equals 0.0f (matches both +0.0f and -0.0f).
 * ========================================================================= */
int32_t
llvmir_simd_f32_has_zero(const float *src, int64_t n)
{
    int64_t i = 0;
#if LLVMIR_HAVE_SIMD128
    v4f32 vz = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (; i + 4 <= n; i += 4) {
        v4f32 v = load_v4f32(src + i);
        if (__builtin_expect(any_mask_v4i32(v == vz), 0)) {
            return 1;
        }
    }
#endif
    for (; i < n; i++) {
        if (src[i] == 0.0f) {
            return 1;
        }
    }
    return 0;
}

/* =========================================================================
 * 10. Float32Array scalar ops (strict double arithmetic matching FloatArrayPlugin)
 * ========================================================================= */
void
llvmir_simd_f32_add_scalar(float * __restrict dst, double val, int64_t n)
{
    float vf = (float)val;
    if ((double)vf == val) {
        for (int64_t i = 0; i < n; i++) {
            dst[i] = dst[i] + vf;
        }
        return;
    }
    for (int64_t i = 0; i < n; i++) {
        dst[i] = (float)((double)dst[i] + val);
    }
}

void
llvmir_simd_f32_sub_scalar(float * __restrict dst, double val, int64_t n)
{
    float vf = (float)val;
    if ((double)vf == val) {
        for (int64_t i = 0; i < n; i++) {
            dst[i] = dst[i] - vf;
        }
        return;
    }
    for (int64_t i = 0; i < n; i++) {
        dst[i] = (float)((double)dst[i] - val);
    }
}

void
llvmir_simd_f32_mul_scalar(float * __restrict dst, double val, int64_t n)
{
    float vf = (float)val;
    if ((double)vf == val) {
        for (int64_t i = 0; i < n; i++) {
            dst[i] = dst[i] * vf;
        }
        return;
    }
    for (int64_t i = 0; i < n; i++) {
        dst[i] = (float)((double)dst[i] * val);
    }
}

/* =========================================================================
 * 11. Float32Array exact IEEE-754 equality (FloatArrayPlugin>>primitiveEqual)
 *     -0.0f == +0.0f is TRUE; NaN == NaN is FALSE.
 * ========================================================================= */
int32_t
llvmir_simd_f32_equal(const float *a, const float *b, int64_t n)
{
    int64_t i = 0;
#if LLVMIR_HAVE_SIMD128
    for (; i + 8 <= n; i += 8) {
        v4i32 d0 = ~(load_v4f32(a + i) == load_v4f32(b + i));
        v4i32 d1 = ~(load_v4f32(a + i + 4) == load_v4f32(b + i + 4));
        if (__builtin_expect(any_mask_v4i32(d0 | d1), 0)) {
            return 0;
        }
    }
    for (; i + 4 <= n; i += 4) {
        v4f32 va = load_v4f32(a + i);
        v4f32 vb = load_v4f32(b + i);
        /* ~(va == vb) has nonzero bits iff any lane is unequal OR NaN. */
        v4i32 neq_or_nan = ~(va == vb);
        if (__builtin_expect(any_mask_v4i32(neq_or_nan), 0)) {
            return 0;
        }
    }
#endif
    for (; i < n; i++) {
        if (!(a[i] == b[i])) {
            return 0;
        }
    }
    return 1;
}

/* =========================================================================
 * 12. Float32Array hash (FloatArrayPlugin>>primitiveHashArray)
 *     Exact 32-bit wrapping sum masked to 29 bits (& 0x1FFFFFFF).
 * ========================================================================= */
uint32_t
llvmir_simd_f32_hash(const uint32_t * __restrict a, int64_t n)
{
    uint32_t sum = 0U;
    for (int64_t i = 0; i < n; i++) {
        sum += a[i];
    }
    return sum & 0x1FFFFFFFU;
}
