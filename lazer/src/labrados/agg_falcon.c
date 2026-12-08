#include "agg_falcon.h"
#include "agg_internal.h"
#include "Falcon-impl-20211101/falcon.h"
#include "Falcon-impl-20211101/inner.h"

#include <stdlib.h>
#include <string.h>

#define PROOF_HEADER_BYTES 16u

static void put32(uint8_t *p, uint32_t x)
{
    p[0] = (uint8_t)x;
    p[1] = (uint8_t)(x >> 8);
    p[2] = (uint8_t)(x >> 16);
    p[3] = (uint8_t)(x >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put64(uint8_t *p, uint64_t x)
{
    put32(p, (uint32_t)x);
    put32(p + 4, (uint32_t)(x >> 32));
}

static uint64_t get64(const uint8_t *p)
{
    return get32(p) | ((uint64_t)get32(p + 4) << 32);
}

static int select_mode(lazer_falcon_mode requested, size_t count, uint8_t *effective)
{
    if (requested == LAZER_FALCON_AGG_ALL) return LAZER_FALCON_UNSUPPORTED;
    if (requested < LAZER_FALCON_NAIVE || requested > LAZER_FALCON_DEFAULT)
        return LAZER_FALCON_BAD_ARGUMENT;
    *effective = requested == LAZER_FALCON_DEFAULT
        ? (count <= LAZER_FALCON_DEFAULT_THRESHOLD
            ? LAZER_FALCON_NAIVE : LAZER_FALCON_AGG_PUB_SALT)
        : requested;
    return LAZER_FALCON_OK;
}

static int valid_entry(const lazer_falcon_entry *e)
{
    return e->public_key != NULL
        && e->public_key_len == LAZER_FALCON_PUBLIC_KEY_BYTES
        && e->public_key[0] == 0x09
        && (e->message != NULL || e->message_len == 0);
}

static int check_signature(const lazer_falcon_entry *e,
                           const uint8_t *signature, size_t signature_len)
{
    uint8_t tmp[FALCON_TMPSIZE_VERIFY(9)];
    static const uint8_t empty = 0;
    int r;
    if (signature == NULL || signature_len <= 41
        || signature_len > LAZER_FALCON_SIGNATURE_MAX_BYTES
        || signature[0] != 0x39)
        return LAZER_FALCON_BAD_FORMAT;
    r = falcon_verify(signature, signature_len, FALCON_SIG_COMPRESSED,
                      e->public_key, e->public_key_len,
                      e->message_len ? e->message : &empty, e->message_len,
                      tmp, sizeof(tmp));
    return r == 0 ? LAZER_FALCON_OK : LAZER_FALCON_BAD_SIGNATURE;
}

/* Extract the relation c0 = s1 + h*s2 (mod x^512+1, 12289).
 * The nonce is signature[1..40], whereas the lifting polynomial needed by
 * Labrador is a separate witness computed from this relation. */
static int extract_witness(const lazer_falcon_entry *e, const uint8_t *signature,
                           size_t signature_len, int16_t s1[512],
                           int16_t s2[512], uint16_t h[512],
                           uint16_t c0[512])
{
    shake256_context hash;
    _Alignas(2) uint8_t scratch[1024];
    static const uint8_t empty = 0;
    if (Zf(modq_decode)(h, 9, e->public_key + 1, 896) != 896
        || Zf(comp_decode)(s2, 9, signature + 41, signature_len - 41)
           != signature_len - 41)
        return LAZER_FALCON_BAD_FORMAT;
    shake256_init(&hash);
    shake256_inject(&hash, signature + 1, 40);
    shake256_inject(&hash, e->message_len ? e->message : &empty,
                    e->message_len);
    shake256_flip(&hash);
    Zf(hash_to_point_vartime)((inner_shake256_context *)&hash, c0, 9);
    Zf(to_ntt_monty)(h, 9);
    /* reconstruct_s1 enforces Falcon's combined squared-norm acceptance. */
    return Zf(reconstruct_s1)(s1, c0, s2, h, 9, scratch)
        ? LAZER_FALCON_OK : LAZER_FALCON_BAD_SIGNATURE;
}

int agg_falcon_relation(const lazer_falcon_entry *entry, const uint8_t salt[40],
                        int witness, agg_relation *relation)
{
    uint16_t h[512], target[512];
    int16_t s1[512], s2[512];
    shake256_context hash;
    if (!valid_entry(entry)) return LAZER_FALCON_BAD_ARGUMENT;
    if (Zf(modq_decode)(h, 9, entry->public_key + 1, 896) != 896)
        return LAZER_FALCON_BAD_FORMAT;
    shake256_init(&hash);
    shake256_inject(&hash, salt, 40);
    if (entry->message_len) shake256_inject(&hash, entry->message, entry->message_len);
    shake256_flip(&hash);
    Zf(hash_to_point_vartime)((inner_shake256_context *)&hash, target, 9);
    for (size_t i = 0; i < 512; i++) {
        relation->h[i] = h[i] > 6144 ? (int64_t)h[i] - 12289 : h[i];
        relation->target[i] = target[i] > 6144 ? (int64_t)target[i] - 12289 : target[i];
    }
    if (witness) {
        int r = extract_witness(entry, entry->signature, entry->signature_len,
                                 s1, s2, h, target);
        if (r) return r;
        for (size_t i = 0; i < 512; i++) {
            relation->s[i] = s1[i];
            relation->s[512+i] = s2[i];
        }
    }
    return LAZER_FALCON_OK;
}

void agg_statement_hash(uint8_t hash[16], const lazer_falcon_entry *entries,
                        size_t count, const uint8_t *salts)
{
    shake256_context ctx;
    uint8_t length[8];
    static const char domain[] = "LaZer Falcon512 public-salt v3 exact-norm binary-lift18 logq38";
    shake256_init(&ctx);
    shake256_inject(&ctx, domain, sizeof(domain));
    put64(length, count);
    shake256_inject(&ctx, length, 8);
    for (size_t i = 0; i < count; i++) {
        shake256_inject(&ctx, entries[i].public_key, 897);
        put64(length, entries[i].message_len);
        shake256_inject(&ctx, length, 8);
        if (entries[i].message_len)
            shake256_inject(&ctx, entries[i].message, entries[i].message_len);
        shake256_inject(&ctx, salts + 40*i, 40);
    }
    shake256_flip(&ctx);
    shake256_extract(&ctx, hash, 16);
}

void lazer_falcon_bytes_free(lazer_falcon_bytes *bytes)
{
    if (bytes != NULL) {
        free(bytes->data);
        bytes->data = NULL;
        bytes->len = 0;
    }
}

int aggregate(lazer_falcon_mode mode,
              const lazer_falcon_entry *entries, size_t count,
              lazer_falcon_bytes *proof)
{
    uint8_t effective, *out;
    size_t i, len = PROOF_HEADER_BYTES, off;
    int r;
    if (proof == NULL)
        return LAZER_FALCON_BAD_ARGUMENT;
    *proof = (lazer_falcon_bytes){0};
    if (entries == NULL || count == 0)
        return LAZER_FALCON_BAD_ARGUMENT;
    if (count > UINT64_MAX || count > SIZE_MAX / sizeof(*entries))
        return LAZER_FALCON_RESOURCE_LIMIT;
    r = select_mode(mode, count, &effective);
    if (r != LAZER_FALCON_OK)
        return r;
    for (i = 0; i < count; i++) {
        int16_t s1[512], s2[512];
        uint16_t h[512], c0[512];
        if (!valid_entry(&entries[i]))
            return LAZER_FALCON_BAD_ARGUMENT;
        r = check_signature(&entries[i], entries[i].signature,
                            entries[i].signature_len);
        if (r != LAZER_FALCON_OK)
            return r;
        r = extract_witness(&entries[i], entries[i].signature,
                            entries[i].signature_len, s1, s2, h, c0);
        if (r != LAZER_FALCON_OK)
            return r;
        if (entries[i].signature_len + 2 > SIZE_MAX - len)
            return LAZER_FALCON_RESOURCE_LIMIT;
        len += 2 + entries[i].signature_len;
    }
    if (effective == LAZER_FALCON_AGG_PUB_SALT) {
        lazer_falcon_bytes body = {0};
        if (count > (SIZE_MAX - PROOF_HEADER_BYTES) / 40)
            return LAZER_FALCON_RESOURCE_LIMIT;
        uint8_t *salts = malloc(count * 40);
        if (!salts) return LAZER_FALCON_OUT_OF_MEMORY;
        for (i = 0; i < count; i++) memcpy(salts + 40*i, entries[i].signature + 1, 40);
        r = agg_backend(entries, count, salts, NULL, 0, &body);
        if (r) { free(salts); return r; }
        len = PROOF_HEADER_BYTES + 40*count;
        if (body.len > SIZE_MAX - len) {
            free(salts); free(body.data); return LAZER_FALCON_RESOURCE_LIMIT;
        }
        len += body.len;
        out = malloc(len);
        if (!out) { free(salts); free(body.data); return LAZER_FALCON_OUT_OF_MEMORY; }
        memcpy(out, "LZFP", 4);
        out[4] = 3; out[5] = effective; out[6] = out[7] = 0;
        put64(out + 8, count);
        memcpy(out + PROOF_HEADER_BYTES, salts, 40*count);
        memcpy(out + PROOF_HEADER_BYTES + 40*count, body.data, body.len);
        free(salts); free(body.data);
        *proof = (lazer_falcon_bytes){out, len};
        return LAZER_FALCON_OK;
    }
    out = malloc(len);
    if (out == NULL)
        return LAZER_FALCON_OUT_OF_MEMORY;
    memcpy(out, "LZFP", 4);
    out[4] = 3;
    out[5] = effective;
    out[6] = out[7] = 0;
    put64(out + 8, (uint64_t)count);
    off = PROOF_HEADER_BYTES;
    for (i = 0; i < count; i++) {
        size_t n = entries[i].signature_len;
        out[off++] = (uint8_t)n;
        out[off++] = (uint8_t)(n >> 8);
        memcpy(out + off, entries[i].signature, n);
        off += n;
    }
    *proof = (lazer_falcon_bytes){out, len};
    return LAZER_FALCON_OK;
}

int verify(lazer_falcon_mode mode,
           const lazer_falcon_entry *entries, size_t count,
           const uint8_t *proof, size_t proof_len)
{
    uint8_t effective;
    size_t i, off = PROOF_HEADER_BYTES;
    int r;
    if (entries == NULL || count == 0)
        return LAZER_FALCON_BAD_ARGUMENT;
    if (count > UINT64_MAX || count > SIZE_MAX / sizeof(*entries))
        return LAZER_FALCON_RESOURCE_LIMIT;
    r = select_mode(mode, count, &effective);
    if (r != LAZER_FALCON_OK)
        return r;
    if (proof == NULL || proof_len < PROOF_HEADER_BYTES
        || memcmp(proof, "LZFP", 4) != 0 || proof[4] != 3
        || proof[5] != effective || proof[6] != 0 || proof[7] != 0
        || get64(proof + 8) != count)
        return LAZER_FALCON_BAD_FORMAT;
    if (effective == LAZER_FALCON_AGG_PUB_SALT) {
        if (count > (proof_len - PROOF_HEADER_BYTES) / 40)
            return LAZER_FALCON_BAD_FORMAT;
        size_t payload = PROOF_HEADER_BYTES + 40*count;
        return agg_backend(entries, count, proof + PROOF_HEADER_BYTES,
                            proof + payload, proof_len - payload, NULL);
    }
    if (count > (proof_len - PROOF_HEADER_BYTES) / 44)
        return LAZER_FALCON_BAD_FORMAT;
    for (i = 0; i < count; i++) {
        size_t n;
        if (!valid_entry(&entries[i]))
            return LAZER_FALCON_BAD_ARGUMENT;
        if (proof_len - off < 2)
            return LAZER_FALCON_BAD_FORMAT;
        n = (size_t)proof[off] | ((size_t)proof[off + 1] << 8);
        off += 2;
        if (n <= 41 || n > LAZER_FALCON_SIGNATURE_MAX_BYTES
            || n > proof_len - off)
            return LAZER_FALCON_BAD_FORMAT;
        r = check_signature(&entries[i], proof + off, n);
        if (r != LAZER_FALCON_OK)
            return r;
        off += n;
    }
    return off == proof_len ? LAZER_FALCON_OK : LAZER_FALCON_BAD_FORMAT;
}
