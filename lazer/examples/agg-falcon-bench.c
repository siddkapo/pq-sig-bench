/* Native API runner. Key generation/signing is outside the measured aggregate
 * operation; proof bytes include every public salt and the wire header. */
#define _POSIX_C_SOURCE 200809L
#include "agg_falcon.h"
#include "falcon.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) { perror("clock_gettime"); exit(1); }
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static size_t number(const char *text)
{
    char *end;
    errno = 0;
    uintmax_t value = strtoumax(text, &end, 10);
    if (errno || !text[0] || text[0] == '-' || *end || value > SIZE_MAX) {
        fprintf(stderr, "Invalid size: %s\n", text); exit(1);
    }
    return (size_t)value;
}

static void check(int status, const char *operation)
{
    if (status) {
        fprintf(stderr, "%s failed (status %d; 5=backend/size limit, 6=memory, 7=backend failure)\n",
                operation, status);
        exit(1);
    }
}

int main(int argc, char **argv)
{
    if (argc != 6) {
        fprintf(stderr, "Usage: %s naive|agg_pub_salt|default COUNT MESSAGE_BYTES ITERATIONS distinct|shared\n", argv[0]);
        return 1;
    }
    lazer_falcon_mode mode;
    if (!strcmp(argv[1], "naive")) mode = LAZER_FALCON_NAIVE;
    else if (!strcmp(argv[1], "agg_pub_salt")) mode = LAZER_FALCON_AGG_PUB_SALT;
    else if (!strcmp(argv[1], "default")) mode = LAZER_FALCON_DEFAULT;
    else { fprintf(stderr, "Unknown mode\n"); return 1; }
    size_t count = number(argv[2]), message_bytes = number(argv[3]), iterations = number(argv[4]);
    int distinct = !strcmp(argv[5], "distinct");
    if (!distinct && strcmp(argv[5], "shared")) return 1;
    if (!count || !iterations || count > SIZE_MAX / sizeof(lazer_falcon_entry)
        || count > SIZE_MAX / 897 || count > SIZE_MAX / 752
        || (message_bytes && count > SIZE_MAX / message_bytes)) return 1;
    lazer_falcon_entry *entries = calloc(count, sizeof(*entries));
    uint8_t *keys = malloc(count * 897), *signatures = malloc(count * 752);
    uint8_t *messages = malloc(message_bytes ? count * message_bytes : 1);
    if (!entries || !keys || !signatures || !messages) { fprintf(stderr, "Allocation failed\n"); return 1; }
    uint8_t sk[FALCON_PRIVKEY_SIZE(9)], tmp[FALCON_TMPSIZE_SIGNDYN(9)];
    shake256_context rng;
    check(shake256_init_prng_from_system(&rng), "randomness");
    size_t individual_signature_bytes = 0;
    double start = now();
    for (size_t i = 0; i < count; i++) {
        if (i == 0 || distinct)
            check(falcon_keygen_make(&rng, 9, sk, sizeof(sk), keys + 897*i,
                                    897, tmp, sizeof(tmp)), "key generation");
        else memcpy(keys + 897*i, keys, 897);
        uint8_t *message = messages + i*message_bytes;
        /* Distinct binary messages of exactly MESSAGE_BYTES bytes. */
        for (size_t j = 0; j < message_bytes; j++)
            message[j] = (uint8_t)(i >> (8*(j % sizeof(size_t)))) ^ (uint8_t)j;
        size_t length = 752;
        check(falcon_sign_dyn(&rng, signatures + 752*i, &length, FALCON_SIG_COMPRESSED,
                              sk, sizeof(sk), message, message_bytes, tmp, sizeof(tmp)), "signing");
        entries[i] = (lazer_falcon_entry){keys + 897*i, 897, message, message_bytes,
                                          signatures + 752*i, length};
        individual_signature_bytes += length;
    }
    printf("mode=%s count=%zu message_bytes=%zu iterations=%zu keys=%s\n",
           argv[1], count, message_bytes, iterations, argv[5]);
    printf("keygen_and_sign_ms=%.3f (excluded from aggregation)\n", (now()-start)*1000);
    printf("individual_signature_sizes_bytes=");
    for (size_t i = 0; i < count; i++)
        printf("%s%zu", i ? "," : "", entries[i].signature_len);
    putchar('\n');
    puts("iteration,aggregate_ms,verify_ms,individual_signatures_total_bytes,proof_bytes,public_salt_bytes,naive_signature_payload_bytes,serialization_overhead_bytes,aggregate_signature_bytes");
    fflush(stdout);
    double aggregate_sum = 0, verify_sum = 0;
    for (size_t i = 0; i < iterations; i++) {
        lazer_falcon_bytes proof = {0};
        start = now();
        check(aggregate(mode, entries, count, &proof), "aggregate");
        double aggregate_time = now() - start;
        start = now();
        check(verify(mode, entries, count,
                                 proof.data, proof.len), "verify");
        double verify_time = now() - start;
        /* Version 3: 16-byte envelope; naive entries also have 2-byte lengths.
         * Read the effective mode so default follows the actual result. */
        if (proof.len < 16 || proof.data[4] != 3) {
            fprintf(stderr, "Unsupported proof format for size accounting\n");
            lazer_falcon_bytes_free(&proof);
            return 1;
        }
        int naive = proof.data[5] == LAZER_FALCON_NAIVE;
        size_t salt_bytes = count*40;
        size_t overhead_bytes = 16 + (naive ? count*2 : 0);
        size_t naive_payload_bytes = naive ? individual_signature_bytes-salt_bytes : 0;
        size_t proof_bytes = naive ? 0 : proof.len-overhead_bytes-salt_bytes;
        printf("%zu,%.3f,%.3f,%zu,%zu,%zu,%zu,%zu,%zu\n", i+1, aggregate_time*1000,
               verify_time*1000, individual_signature_bytes, proof_bytes, salt_bytes,
               naive_payload_bytes, overhead_bytes, proof.len);
        fflush(stdout);
        aggregate_sum += aggregate_time; verify_sum += verify_time;
        lazer_falcon_bytes_free(&proof);
    }
    printf("mean_aggregate_ms=%.3f mean_verify_ms=%.3f\n",
           aggregate_sum*1000/iterations, verify_sum*1000/iterations);

    free(entries); free(keys); free(signatures); free(messages);
    return 0;
}
