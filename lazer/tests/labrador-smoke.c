/* Reuse upstream fixture generation, but check failures with exit status. */
#define main upstream_dachshund_main
#include "../src/labrados/test_dachshund.c"
#undef main

#define REQUIRE(c) do { if (!(c)) { \
  fprintf(stderr, "Labrador smoke failure at line %d: %s\n", __LINE__, #c); \
  exit(1); } } while (0)

int main(void)
{
  setbuf(stdout, NULL);
  const size_t r = 4, len = 4;
  const uint8_t seed[16] = {1, 2, 3, 4};
  for (int binary = 0; binary < 2; ++binary) {
    for (int quadratic = 0; quadratic < 2; ++quadratic) {
      normtype norms[4];
      for (size_t i = 0; i < r; ++i) norms[i] = binary ? BIN : L2EXACT;
      size_t nonce = 0, witness_bits, proof_bits;
      polxvec linear, *products;
      witness wt;
      statement st;
      dch_pack_params pp;
      dch_pack_proof pi;
      witness_init(wt, r, r);
      dch_witness_set(wt, linear, &products, &witness_bits, len, norms, seed, &nonce);
      statement_init(st, r, r);
      dch_statement_set(st, wt, linear, products, 1, quadratic, norms, seed, &nonce);
      REQUIRE(verify(st, wt));
      printf("Setup: binary=%d quadratic=%d\n", binary, quadratic);
      REQUIRE(dch_pack_params_gen(pp, &proof_bits, st, 0) == 0);
      puts("Prove");
      dch_pack_prove(pi, st, wt, pp);
      puts("Verify");
      REQUIRE(dch_pack_verify(st, pp, pi));
      st->h[0] ^= 1;
      REQUIRE(!dch_pack_verify(st, pp, pi));
      st->h[0] ^= 1;
      dch_pack_proof_free(pi);
      dch_pack_params_free(pp);
      free(products);
      polxvec_free(linear);
      statement_free(st);
      witness_free(wt);
      comkey_free();
    }
  }
  puts("Labrador proof and changed-statement checks passed");
  return 0;
}
