#undef NDEBUG
#include "agg_falcon.h"
#include "falcon.h"
#include "inner.h"

#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static void expect(int actual, int wanted)
{
    if (actual != wanted) {
        fprintf(stderr, "status %d, expected %d\n", actual, wanted);
        exit(1);
    }
}

static int uneven(const uint8_t *pk, const uint8_t *sig, size_t length,
                  const uint8_t *message, size_t message_len)
{
    uint16_t h[512], target[512];
    int16_t s1[512], s2[512];
    _Alignas(2) uint8_t tmp[1024];
    shake256_context hash;
    assert(Zf(modq_decode)(h, 9, pk+1, 896) == 896);
    assert(Zf(comp_decode)(s2, 9, sig+41, length-41) == length-41);
    shake256_init(&hash);
    shake256_inject(&hash, sig+1, 40);
    shake256_inject(&hash, message, message_len);
    shake256_flip(&hash);
    Zf(hash_to_point_vartime)((inner_shake256_context *)&hash, target, 9);
    Zf(to_ntt_monty)(h, 9);
    assert(Zf(reconstruct_s1)(s1, target, s2, h, 9, tmp));
    uint64_t a = 0, b = 0;
    for (size_t i = 0; i < 512; i++) {
        a += (int64_t)s1[i] * s1[i]; b += (int64_t)s2[i] * s2[i];
    }
    assert(a+b <= 34034726);
    return a > 17017363 || b > 17017363;
}

struct verify_job {
    lazer_falcon_mode mode;
    const lazer_falcon_bytes *proof;
    const lazer_falcon_entry *entries;
    int status;
};
static void *verify_thread(void *arg)
{
    struct verify_job *job = arg;
    job->status = verify(job->mode,
        job->entries, 2, job->proof->data, job->proof->len);
    return NULL;
}

int main(void)
{
    uint8_t pk[2][FALCON_PUBKEY_SIZE(9)];
    uint8_t sk[2][FALCON_PRIVKEY_SIZE(9)];
    uint8_t sig[2][FALCON_SIG_COMPRESSED_MAXSIZE(9)];
    uint8_t message[1024];
    uint8_t tmp[FALCON_TMPSIZE_SIGNDYN(9)];
    uint8_t tampered[FALCON_SIG_COMPRESSED_MAXSIZE(9)];
    size_t sig_len[2], i;
    shake256_context rng;
    lazer_falcon_entry entries[2];
    lazer_falcon_mode mode;
    lazer_falcon_bytes proof = {0};
    /* Deterministic test randomness only; production uses system randomness. */
    shake256_init_prng_from_seed(&rng, "native Falcon test v3", 21);
    for (i = 0; i < sizeof(message); i++)
        message[i] = (uint8_t)i;
    for (i = 0; i < 2; i++) {
        expect(falcon_keygen_make(&rng, 9, sk[i], sizeof(sk[i]), pk[i],
                                  sizeof(pk[i]), tmp, sizeof(tmp)), 0);
        sig_len[i] = sizeof(sig[i]);
        expect(falcon_sign_dyn(&rng, sig[i], &sig_len[i], FALCON_SIG_COMPRESSED,
                               sk[i], sizeof(sk[i]), message, i ? 1024 : 0,
                               tmp, sizeof(tmp)), 0);
        if (i == 1) {
            size_t attempts = 0;
            while (!uneven(pk[i], sig[i], sig_len[i], message, 1024)) {
                assert(++attempts < 20000);
                sig_len[i] = sizeof(sig[i]);
                expect(falcon_sign_dyn(&rng, sig[i], &sig_len[i], FALCON_SIG_COMPRESSED,
                                       sk[i], sizeof(sk[i]), message, 1024, tmp, sizeof(tmp)), 0);
            }
            printf("valid signature exceeding the demo half-norm bound: %zu attempts\n", attempts);
        }
        entries[i] = (lazer_falcon_entry){pk[i], sizeof(pk[i]), message,
                                          i ? 1024 : 0, sig[i], sig_len[i]};
    }
    mode = LAZER_FALCON_DEFAULT;
    expect(aggregate(mode, entries, 2, &proof), 0);
    expect(verify(mode, entries, 2,
                               proof.data, proof.len), 0);
    entries[1].message_len--;
    expect(verify(mode, entries, 2,
                               proof.data, proof.len), LAZER_FALCON_BAD_SIGNATURE);
    entries[1].message_len++;
    entries[0].public_key = pk[1];
    expect(verify(mode, entries, 2,
                               proof.data, proof.len), LAZER_FALCON_BAD_SIGNATURE);
    entries[0].public_key = pk[0];
    proof.data[0] ^= 1;
    expect(verify(mode, entries, 2,
                               proof.data, proof.len), LAZER_FALCON_BAD_FORMAT);
    proof.data[0] ^= 1;
    expect(verify(mode, entries, 2,
                               proof.data, proof.len - 1), LAZER_FALCON_BAD_FORMAT);
    proof.data[proof.len - 1] ^= 1;
    expect(verify(mode, entries, 2,
                               proof.data, proof.len), LAZER_FALCON_BAD_SIGNATURE);
    proof.data[proof.len - 1] ^= 1;
    memcpy(tampered, sig[0], sig_len[0]);
    tampered[1] ^= 1;
    entries[0].signature = tampered;
    lazer_falcon_bytes_free(&proof);
    expect(aggregate(mode, entries, 2, &proof),
           LAZER_FALCON_BAD_SIGNATURE);
    entries[0].signature = sig[0];
    expect(aggregate((lazer_falcon_mode)257, entries, 2, &proof), LAZER_FALCON_BAD_ARGUMENT);
    expect(verify((lazer_falcon_mode)257, entries, 2, NULL, 0), LAZER_FALCON_BAD_ARGUMENT);
    expect(aggregate(LAZER_FALCON_AGG_ALL, entries, 2, &proof), LAZER_FALCON_UNSUPPORTED);
    expect(verify(LAZER_FALCON_AGG_ALL, entries, 2, NULL, 0), LAZER_FALCON_UNSUPPORTED);
    mode = LAZER_FALCON_AGG_PUB_SALT;
    expect(aggregate(mode, entries, 2, &proof),
           LAZER_FALCON_OK);
    expect(verify(mode, entries, 2, proof.data, proof.len), 0);
    expect(verify(LAZER_FALCON_NAIVE, entries, 2, proof.data, proof.len), LAZER_FALCON_BAD_FORMAT);
    /* Public salts are in the envelope, outside the Labrador proof. */
    assert(memcmp(proof.data + 16, sig[0] + 1, 40) == 0);
    assert(memcmp(proof.data + 56, sig[1] + 1, 40) == 0);
    proof.data[16] ^= 1;
    assert(verify(mode, entries, 2, proof.data, proof.len) != 0);
    proof.data[16] ^= 1;
    message[1023] ^= 1;
    assert(verify(mode, entries, 2, proof.data, proof.len) != 0);
    message[1023] ^= 1;
    lazer_falcon_entry swapped[2] = {entries[1], entries[0]};
    assert(verify(mode, swapped, 2, proof.data, proof.len) != 0);
    entries[0].public_key = pk[1];
    assert(verify(mode, entries, 2, proof.data, proof.len) != 0);
    entries[0].public_key = pk[0];
    proof.data[96] ^= 1;
    assert(verify(mode, entries, 2, proof.data, proof.len) != 0);
    proof.data[96] ^= 1;
    assert(verify(mode, entries, 2, proof.data, proof.len-1) != 0);
    uint8_t *extra = malloc(proof.len + 1);
    assert(extra != NULL);
    memcpy(extra, proof.data, proof.len); extra[proof.len] = 0;
    assert(verify(mode, entries, 2, extra, proof.len+1) != 0);
    free(extra);
    /* The verifier must not read the signatures in the input entries. */
    entries[0].signature = entries[1].signature = NULL;
    expect(verify(mode, entries, 2, proof.data, proof.len), 0);
    entries[0].signature = sig[0]; entries[1].signature = sig[1];
    struct verify_job jobs[2] = {{mode, &proof, entries, -1}, {mode, &proof, entries, -1}};
    pthread_t threads[2];
    for (i = 0; i < 2; i++) assert(pthread_create(&threads[i], NULL, verify_thread, &jobs[i]) == 0);
    for (i = 0; i < 2; i++) { assert(pthread_join(threads[i], NULL) == 0); expect(jobs[i].status, 0); }

    lazer_falcon_bytes_free(&proof);

    mode = LAZER_FALCON_NAIVE;
    expect(aggregate(mode, entries, SIZE_MAX, &proof),
           LAZER_FALCON_RESOURCE_LIMIT);

    mode = LAZER_FALCON_DEFAULT;
    {
        lazer_falcon_entry many[33];
        for (i = 0; i < 33; i++)
            many[i] = entries[i % 2];
        expect(aggregate(mode, many, 32, &proof), 0);
        expect(verify(mode, many, 32,
                                   proof.data, proof.len), 0);
        lazer_falcon_bytes_free(&proof);
        expect(aggregate(mode, many, 33, &proof),
               LAZER_FALCON_OK);
        expect(verify(mode, many, 33, proof.data, proof.len), 0);
        lazer_falcon_bytes_free(&proof);
    }

    mode = LAZER_FALCON_NAIVE;
    expect(aggregate(mode, entries, 2, &proof), 0);
    expect(verify(mode, entries, 2,
                               proof.data, proof.len), 0);
    lazer_falcon_bytes_free(&proof);

    /* Regression: no arbitrary 4096 count cap. */
    mode = LAZER_FALCON_NAIVE;
    {
        lazer_falcon_entry *many = malloc(4097 * sizeof(*many));
        assert(many != NULL);
        for (i = 0; i < 4097; i++)
            many[i] = entries[i % 2];
        expect(aggregate(mode, many, 4097, &proof), 0);
        expect(verify(mode, many, 4097,
                                   proof.data, proof.len), 0);
        lazer_falcon_bytes_free(&proof);

        mode = LAZER_FALCON_AGG_PUB_SALT;
        /* Real backend parameter limits return an error, never a fallback. */
        expect(aggregate(mode, many, 4097, &proof),
               LAZER_FALCON_RESOURCE_LIMIT);
        assert(proof.data == NULL && proof.len == 0);
        free(many);
    }
    lazer_falcon_bytes_free(&proof);

    puts("agg-falcon-test: ok");
    return 0;
}
