/* Exercise the two vectorized helpers against scalar identities. */
#include "../src/lattice-hash/src/hash.c"
#include <stdlib.h>

#define REQUIRE(c) do { if (!(c)) { \
  fprintf(stderr, "Hash SIMD check failed at line %d\n", __LINE__); exit(1); \
} } while (0)

int main(void)
{
  poly512 input, low, bits[8];
  signed_poly512 high;
  const uint64_t edges[] = {0, 1, 255, 256, PRIME/2, PRIME/2+1, PRIME-2, PRIME-1};
  for (size_t i = 0; i < DEGREE; ++i)
    input[i] = i < sizeof(edges)/sizeof(*edges) ? edges[i] : (i*UINT64_C(1000003)) % PRIME;
  center_lift_split_8bit_avx512(low, high, input);
  for (size_t i = 0; i < DEGREE; ++i) {
    int64_t centered = input[i] > PRIME/2 ? (int64_t)input[i] - (int64_t)PRIME : (int64_t)input[i];
    REQUIRE(low[i] < 256);
    REQUIRE(high[i]*256 + (int64_t)low[i] == centered);
  }
  decompose_bits_8_avx512(bits, low);
  for (size_t i = 0; i < DEGREE; ++i) {
    uint64_t reconstructed = 0;
    for (int j = 0; j < 8; ++j) {
      REQUIRE(bits[j][i] <= 1);
      reconstructed += bits[j][i] << j;
    }
    REQUIRE(reconstructed == low[i]);
  }
  puts("Lattice-hash SIMD checks passed");
  return 0;
}
