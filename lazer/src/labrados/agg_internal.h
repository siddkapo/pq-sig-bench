#ifndef AGG_INTERNAL_H
#define AGG_INTERNAL_H
#include "agg_falcon.h"
/* Private bridge; never part of the public ABI. */
typedef struct {
    int64_t h[512], target[512], s[1024];
} agg_relation;
__attribute__((visibility("hidden")))
int agg_falcon_relation(const lazer_falcon_entry *entry, const uint8_t salt[40],
                        int witness, agg_relation *relation);
__attribute__((visibility("hidden")))
void agg_statement_hash(uint8_t hash[16], const lazer_falcon_entry *entries,
                        size_t count, const uint8_t *salts);
int agg_backend(const lazer_falcon_entry *entries, size_t count,
                 const uint8_t *salts, const uint8_t *input, size_t input_len,
                 lazer_falcon_bytes *output);
#endif
