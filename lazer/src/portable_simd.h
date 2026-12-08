/* Instruction compatibility only: keep the Labrador/hash algorithms unchanged.
 * SIMDe 0.8.2 implements most operations. The remaining operations below use
 * the same lane ordering, wrapping arithmetic and masks as Intel intrinsics.
 */
#ifndef LAZER_PORTABLE_SIMD_H
#define LAZER_PORTABLE_SIMD_H

#ifdef LAZER_PORTABLE_SIMD
#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/x86/avx512.h>
#include <simde/x86/aes.h>

/* GCC lowers vector alignment without AVX-512. Keep backend struct layouts
 * identical to the native build; all shared data is passed by pointer. */
typedef __m512i lazer_m512i __attribute__((aligned(64)));
typedef __m512 lazer_m512 __attribute__((aligned(64)));
typedef __m512d lazer_m512d __attribute__((aligned(64)));
#define __m512i lazer_m512i
#define __m512 lazer_m512
#define __m512d lazer_m512d

static inline __m512i lazer_broadcast_i64x2(__m128i a)
{
  simde__m512i_private r;
  for (int i = 0; i < 4; ++i) r.m128i[i] = a;
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_aesenc512(__m512i a, __m512i key)
{
  simde__m512i_private r, x = simde__m512i_to_private(a);
  simde__m512i_private k = simde__m512i_to_private(key);
  for (int i = 0; i < 4; ++i)
    r.m128i[i] = simde_mm_aesenc_si128(x.m128i[i], k.m128i[i]);
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_aesenclast512(__m512i a, __m512i key)
{
  simde__m512i_private r, x = simde__m512i_to_private(a);
  simde__m512i_private k = simde__m512i_to_private(key);
  for (int i = 0; i < 4; ++i)
    r.m128i[i] = simde_mm_aesenclast_si128(x.m128i[i], k.m128i[i]);
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_alignr_epi8(__m512i a, __m512i b, int count)
{
  simde__m512i_private r, x = simde__m512i_to_private(a);
  simde__m512i_private y = simde__m512i_to_private(b);
  for (int lane = 0; lane < 4; ++lane)
    for (int j = 0; j < 16; ++j) {
      int k = j + count;
      r.u8[16*lane+j] = k > 31 ? 0 :
        (k > 15 ? x.u8[16*lane+k-16] : y.u8[16*lane+k]);
    }
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_cvtepi32_epi64(__m256i a)
{
  simde__m512i_private r;
  simde__m256i_private x = simde__m256i_to_private(a);
  for (int i = 0; i < 8; ++i) r.i64[i] = x.i32[i];
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_cvtepu32_epi64(__m256i a)
{
  simde__m512i_private r;
  simde__m256i_private x = simde__m256i_to_private(a);
  for (int i = 0; i < 8; ++i) r.u64[i] = x.u32[i];
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_cvtepu8_epi32(__m128i a)
{
  simde__m512i_private r;
  simde__m128i_private x = simde__m128i_to_private(a);
  for (int i = 0; i < 16; ++i) r.u32[i] = x.u8[i];
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_cvtepu8_epi64(__m128i a)
{
  simde__m512i_private r;
  simde__m128i_private x = simde__m128i_to_private(a);
  for (int i = 0; i < 8; ++i) r.u64[i] = x.u8[i];
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_mask_sub_epi16(__m512i src, __mmask32 mask,
                                         __m512i a, __m512i b)
{
  return simde_mm512_mask_mov_epi16(src, mask, simde_mm512_sub_epi16(a, b));
}

static inline __m512i lazer_maskz_sub_epi16(__mmask32 mask, __m512i a, __m512i b)
{
  return simde_mm512_maskz_mov_epi16(mask, simde_mm512_sub_epi16(a, b));
}

static inline __m512 lazer_moveldup_ps(__m512 a)
{
  simde__m512_private r, x = simde__m512_to_private(a);
  for (int i = 0; i < 16; ++i) r.u32[i] = x.u32[i & ~1];
  return simde__m512_from_private(r);
}

static inline __m512i lazer_mulhi_epu16(__m512i a, __m512i b)
{
  simde__m512i_private r, x = simde__m512i_to_private(a);
  simde__m512i_private y = simde__m512i_to_private(b);
  for (int i = 0; i < 32; ++i)
    r.u16[i] = ((uint32_t)x.u16[i] * y.u16[i]) >> 16;
  return simde__m512i_from_private(r);
}

static inline __m512i lazer_srai_epi64(__m512i a, unsigned int count)
{
  simde__m512i_private r, x = simde__m512i_to_private(a);
  unsigned int shift = count > 63 ? 63 : count;
  for (int i = 0; i < 8; ++i) {
    uint64_t sign = UINT64_C(0) - (x.u64[i] >> 63);
    r.u64[i] = shift ? (x.u64[i] >> shift) | (sign << (64-shift)) : x.u64[i];
  }
  return simde__m512i_from_private(r);
}

#define _mm512_broadcast_i64x2(a) lazer_broadcast_i64x2(a)
#define _mm512_aesenc_epi128(a,k) lazer_aesenc512(a,k)
#define _mm512_aesenclast_epi128(a,k) lazer_aesenclast512(a,k)
#define _mm512_alignr_epi8(a,b,n) lazer_alignr_epi8(a,b,n)
#define _mm512_cvtepi32_epi64(a) lazer_cvtepi32_epi64(a)
#define _mm512_cvtepu32_epi64(a) lazer_cvtepu32_epi64(a)
#define _mm512_cvtepu8_epi32(a) lazer_cvtepu8_epi32(a)
#define _mm512_cvtepu8_epi64(a) lazer_cvtepu8_epi64(a)
#define _mm512_mask_sub_epi16(s,k,a,b) lazer_mask_sub_epi16(s,k,a,b)
#define _mm512_maskz_sub_epi16(k,a,b) lazer_maskz_sub_epi16(k,a,b)
#define _mm512_moveldup_ps(a) lazer_moveldup_ps(a)
#define _mm512_mulhi_epu16(a,b) lazer_mulhi_epu16(a,b)
#define _mm512_srai_epi64(a,n) lazer_srai_epi64(a,n)
#define _mm256_extracti64x2_epi64(a,n) _mm256_extracti128_si256(a,n)
#define _cvtu64_mask64(a) ((__mmask64)(a))
#define _cvtu32_mask32(a) ((__mmask32)(a))
#define _cvtmask32_u32(a) ((uint32_t)(a))
#endif
#endif
