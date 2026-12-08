/* These checks also compile on the native path for comparison on AVX-512 hosts. */
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { \
  fprintf(stderr, "SIMD check failed at line %d: %s\n", __LINE__, #c); \
  exit(1); } } while (0)

static void check_bytes(void)
{
  uint8_t a[64], b[64], out[64];
  for (int i = 0; i < 64; ++i) { a[i] = (uint8_t)(128+i); b[i] = (uint8_t)i; }
  __m512i x = _mm512_loadu_si512(a), y = _mm512_loadu_si512(b);
#define ALIGN(n) do { \
  _mm512_storeu_si512(out, _mm512_alignr_epi8(x, y, n)); \
  for (int i = 0; i < 64; ++i) { \
    int j = i%16 + (n), base = i/16*16; \
    CHECK(out[i] == (j >= 32 ? 0 : j >= 16 ? a[base+j-16] : b[base+j])); \
  } } while (0)
  ALIGN(0); ALIGN(1); ALIGN(2); ALIGN(15); ALIGN(16); ALIGN(17); ALIGN(31); ALIGN(32); ALIGN(255);
#undef ALIGN
  _mm512_storeu_si512(out, _mm512_broadcast_i64x2(_mm_loadu_si128((const __m128i *)a)));
  for (int i = 0; i < 64; ++i) CHECK(out[i] == a[i%16]);
  uint32_t words[16], dup[16];
  memcpy(words, a, sizeof(words));
  _mm512_storeu_si512(dup, _mm512_castps_si512(_mm512_moveldup_ps(_mm512_castsi512_ps(x))));
  for (int i = 0; i < 16; ++i) CHECK(dup[i] == words[i & ~1]);
}

static void check_integer_ops(void)
{
  uint16_t a[32], b[32], out[32];
  const uint16_t edges[] = {0, 1, 32767, 32768, 65534, 65535};
  const uint32_t masks[] = {0, UINT32_MAX, 0xaaaaaaaa, 0x80000001};
  for (int pass = 0; pass < 6; ++pass) {
    for (int i = 0; i < 32; ++i) { a[i] = edges[i%6]; b[i] = edges[(i+pass)%6]; }
    __m512i x = _mm512_loadu_si512(a), y = _mm512_loadu_si512(b);
    _mm512_storeu_si512(out, _mm512_mulhi_epu16(x, y));
    for (int i = 0; i < 32; ++i) CHECK(out[i] == ((uint32_t)a[i]*b[i] >> 16));
    for (size_t k = 0; k < sizeof(masks)/sizeof(*masks); ++k) {
      _mm512_storeu_si512(out, _mm512_mask_sub_epi16(y, masks[k], x, y));
      for (int i = 0; i < 32; ++i)
        CHECK(out[i] == ((masks[k] >> i & 1) ? (uint16_t)(a[i]-b[i]) : b[i]));
      _mm512_storeu_si512(out, _mm512_maskz_sub_epi16(masks[k], x, y));
      for (int i = 0; i < 32; ++i)
        CHECK(out[i] == ((masks[k] >> i & 1) ? (uint16_t)(a[i]-b[i]) : 0));
    }
  }
  int64_t s[8] = {INT64_MIN, INT64_MIN+1, -4294967296LL, -1, 0, 1, 4294967296LL, INT64_MAX};
  int64_t shifted[8];
  __m512i v = _mm512_loadu_si512(s);
#define SHIFT(n) do { \
  _mm512_storeu_si512(shifted, _mm512_srai_epi64(v, n)); \
  for (int i = 0; i < 8; ++i) CHECK(shifted[i] == (s[i] >> ((n) > 63 ? 63 : (n)))); \
  } while (0)
  SHIFT(0); SHIFT(1); SHIFT(32); SHIFT(63); SHIFT(64); SHIFT(255);
#undef SHIFT
  uint32_t u[8] = {0, 1, 0x7fffffff, 0x80000000, 0xffffffff, 42, 0xabcdef01, 0x12345678};
  uint64_t extended[8];
  __m256i lo = _mm256_loadu_si256((const __m256i *)u);
  _mm512_storeu_si512(extended, _mm512_cvtepu32_epi64(lo));
  for (int i = 0; i < 8; ++i) CHECK(extended[i] == u[i]);
  _mm512_storeu_si512(shifted, _mm512_cvtepi32_epi64(lo));
  for (int i = 0; i < 8; ++i) CHECK(shifted[i] == (int32_t)u[i]);
  uint8_t bytes[16] = {0, 1, 127, 128, 254, 255, 42, 99, 3, 4, 5, 6, 7, 8, 9, 10};
  uint32_t widened[16];
  __m128i small = _mm_loadu_si128((const __m128i *)bytes);
  _mm512_storeu_si512(widened, _mm512_cvtepu8_epi32(small));
  for (int i = 0; i < 16; ++i) CHECK(widened[i] == bytes[i]);
  _mm512_storeu_si512(extended, _mm512_cvtepu8_epi64(small));
  for (int i = 0; i < 8; ++i) CHECK(extended[i] == bytes[i]);
  CHECK(_cvtmask32_u32(_cvtu32_mask32(0xabcdef01)) == 0xabcdef01);
  CHECK((uint64_t)_cvtu64_mask64(UINT64_MAX) == UINT64_MAX);
}

static void check_aes_lanes(void)
{
  uint8_t input[64], key[64], out[64], reference[64];
  for (int i = 0; i < 64; ++i) { input[i] = (uint8_t)(i*7); key[i] = (uint8_t)(255-i); }
  __m512i a = _mm512_loadu_si512(input), k = _mm512_loadu_si512(key);
  for (int last = 0; last < 2; ++last) {
    _mm512_storeu_si512(out, last ? _mm512_aesenclast_epi128(a,k) : _mm512_aesenc_epi128(a,k));
    for (int i = 0; i < 4; ++i) {
      __m128i x = _mm_loadu_si128((const __m128i *)(input+16*i));
      __m128i y = _mm_loadu_si128((const __m128i *)(key+16*i));
      _mm_storeu_si128((__m128i *)(reference+16*i), last ? _mm_aesenclast_si128(x,y) : _mm_aesenc_si128(x,y));
    }
    CHECK(memcmp(out, reference, sizeof(out)) == 0);
  }
}

int main(void)
{
  CHECK(sizeof(__m512i) == 64);
  CHECK(_Alignof(__m512i) == 64);
  check_bytes(); check_integer_ops(); check_aes_lanes();
  puts("SIMD instruction checks passed");
  return 0;
}
