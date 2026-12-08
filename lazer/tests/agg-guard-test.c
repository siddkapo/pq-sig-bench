#define AGG_GUARD_IMPLEMENTATION
#include "agg_guard.h"
#include "falcon.h"
#include <stdio.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void)
{
    uint8_t pk[897], sk[FALCON_PRIVKEY_SIZE(9)], sig[752], tmp[FALCON_TMPSIZE_SIGNDYN(9)];
    shake256_context rng;
    REQUIRE(shake256_init_prng_from_system(&rng) == 0);
    REQUIRE(falcon_keygen_make(&rng, 9, sk, sizeof(sk), pk, sizeof(pk), tmp, sizeof(tmp)) == 0);
    size_t len = sizeof(sig);
    REQUIRE(falcon_sign_dyn(&rng, sig, &len, FALCON_SIG_COMPRESSED,
                           sk, sizeof(sk), "guard", 5, tmp, sizeof(tmp)) == 0);
    lazer_falcon_entry entry = {pk, sizeof(pk), (const uint8_t *)"guard", 5, sig, len};
    lazer_falcon_mode mode = LAZER_FALCON_AGG_PUB_SALT;
    lazer_falcon_bytes proof = {0};
    const long faults[] = {0, 1, 4, 16, 64, 256};
    for (size_t i = 0; i < sizeof(faults)/sizeof(faults[0]); i++) {
        agg_guard_fault_after = faults[i];
        REQUIRE(aggregate(mode, &entry, 1, &proof) == LAZER_FALCON_OUT_OF_MEMORY);
        REQUIRE(proof.data == NULL && proof.len == 0);
    }
    agg_guard_fault_after = -1;
    REQUIRE(aggregate(mode, &entry, 1, &proof) == 0);
    agg_guard_fault_after = 64;
    REQUIRE(verify(mode, &entry, 1, proof.data, proof.len) == LAZER_FALCON_OUT_OF_MEMORY);
    agg_guard_fault_after = -1;
    REQUIRE(verify(mode, &entry, 1, proof.data, proof.len) == 0);
    /* Explicit backend fatal errors use this same boundary. */
    agg_guard_begin();
    if (setjmp(agg_guard_env) == 0) {
        (void)agg_malloc(1024);
        agg_fail(LAZER_FALCON_BACKEND_ERROR);
    }
    REQUIRE(agg_guard_status == LAZER_FALCON_BACKEND_ERROR);
    agg_guard_end();
    lazer_falcon_bytes_free(&proof);
    puts("in-process allocation/fatal-error recovery: ok");
    return 0;
}
