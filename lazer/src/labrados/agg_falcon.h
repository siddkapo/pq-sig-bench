#ifndef LAZER_AGG_FALCON_H
#define LAZER_AGG_FALCON_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Version 3 supports unpadded, compressed Falcon-512 signatures. */
#define LAZER_FALCON_PUBLIC_KEY_BYTES 897u
#define LAZER_FALCON_SIGNATURE_MAX_BYTES 752u
#define LAZER_FALCON_DEFAULT_THRESHOLD 243u

typedef enum {
    LAZER_FALCON_NAIVE = 1,
    LAZER_FALCON_AGG_PUB_SALT = 2,
    LAZER_FALCON_DEFAULT = 3,
    LAZER_FALCON_AGG_ALL = 4 /* Reserved; aggregate/verify return UNSUPPORTED. */
} lazer_falcon_mode;

typedef enum {
    LAZER_FALCON_OK = 0,
    LAZER_FALCON_BAD_ARGUMENT = 1,
    LAZER_FALCON_BAD_FORMAT = 2,
    LAZER_FALCON_BAD_SIGNATURE = 3,
    LAZER_FALCON_UNSUPPORTED = 4,
    LAZER_FALCON_RESOURCE_LIMIT = 5,
    LAZER_FALCON_OUT_OF_MEMORY = 6,
    LAZER_FALCON_BACKEND_ERROR = 7
} lazer_falcon_status;

typedef struct {
    const uint8_t *public_key;
    size_t public_key_len;
    const uint8_t *message;
    size_t message_len;
    /* Set for aggregate; ignored by verify. */
    const uint8_t *signature;
    size_t signature_len;
} lazer_falcon_entry;

typedef struct {
    uint8_t *data;
    size_t len;
} lazer_falcon_bytes;

/* Proofs are opaque versioned byte strings owned by the caller. Free previous
 * output contents before reuse; aggregate leaves output empty on failure.
 * Inputs must remain immutable during calls. Entries supply the public statement
 * (keys/messages) and, for aggregate only, the signature witnesses.
 * Public-salt results contain a 16-byte header, count 40-byte public salts,
 * then the Labrador proof. Parameter generation is inside aggregate/verify. */
int aggregate(lazer_falcon_mode mode,
              const lazer_falcon_entry *entries, size_t count,
              lazer_falcon_bytes *proof);
int verify(lazer_falcon_mode mode,
           const lazer_falcon_entry *entries, size_t count,
           const uint8_t *proof, size_t proof_len);
void lazer_falcon_bytes_free(lazer_falcon_bytes *bytes);

#ifdef __cplusplus
}
#endif
#endif
