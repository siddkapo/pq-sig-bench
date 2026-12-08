/* Interoperability with the same liboqs Falcon-512 used by fabric-lib-go. */
#include "agg_falcon.h"
#include <oqs/oqs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void)
{
    OQS_SIG *scheme = OQS_SIG_new(OQS_SIG_alg_falcon_512);
    REQUIRE(scheme != NULL);
    REQUIRE(scheme->length_public_key == 897 && scheme->length_signature == 752);
    uint8_t pk[3][897], signatures[3][752], messages[3][4097];
    uint8_t *sk = malloc(scheme->length_secret_key);
    REQUIRE(sk != NULL);
    lazer_falcon_entry entries[3];
    const size_t lengths[3] = {0, 3, 4097};
    for (size_t i = 0; i < 3; i++) {
        for (size_t j = 0; j < sizeof(messages[i]); j++) messages[i][j] = (uint8_t)(i+j);
        REQUIRE(OQS_SIG_keypair(scheme, pk[i], sk) == OQS_SUCCESS);
        size_t len;
        REQUIRE(OQS_SIG_sign(scheme, signatures[i], &len, messages[i], lengths[i], sk) == OQS_SUCCESS);
        REQUIRE(OQS_SIG_verify(scheme, messages[i], lengths[i], signatures[i], len, pk[i]) == OQS_SUCCESS);
        entries[i] = (lazer_falcon_entry){pk[i], 897, messages[i], lengths[i], signatures[i], len};
    }
    lazer_falcon_mode mode = LAZER_FALCON_AGG_PUB_SALT;
    lazer_falcon_bytes proof = {0};
    REQUIRE(aggregate(mode, entries, 3, &proof) == 0);
    /* Verifier receives no original signatures. */
    for (size_t i = 0; i < 3; i++) { entries[i].signature = NULL; entries[i].signature_len = 0; }
    REQUIRE(verify(mode, entries, 3, proof.data, proof.len) == 0);
    messages[2][4096] ^= 1;
    REQUIRE(verify(mode, entries, 3, proof.data, proof.len) != 0);
    printf("liboqs Falcon-512 interoperability: ok (proof including salts: %zu bytes)\n", proof.len);
    lazer_falcon_bytes_free(&proof);
    free(sk); OQS_SIG_free(scheme);
    return 0;
}
