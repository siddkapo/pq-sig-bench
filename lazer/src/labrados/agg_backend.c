#include "agg_internal.h"
#include "agg_guard.h"
#include "labrados_python.h"
#include "comkey.h"
#include <limits.h>

/* Exact signature norm plus a binary encoding of the integer lifting.
 * Every accepted Falcon signature has |v_j| <= 65999. Eighteen bits encode
 * v_j + 131072, and also give a coefficientwise no-wrap guarantee. */
#define SIG_BOUND UINT64_C(34034726)
#define LIFT_BITS 18
#define LIFT_OFFSET INT64_C(131072)
_Static_assert(LOGQ == 38 && N == 256, "native Falcon backend profile");
_Static_assert(UINT64_C(2422000000) < PS_Q, "Falcon equation must not wrap");
extern size_t comkey_nonce;

static void statement_shape(statement st, size_t count)
{
    if (count > SIZE_MAX / ((4 + 2*LIFT_BITS) * sizeof(poly)))
        agg_fail(LAZER_FALCON_RESOURCE_LIMIT);
    size_t r = 2 * count;
    size_t *n = malloc(r * sizeof(*n));
    uint64_t *bounds = malloc(r * sizeof(*bounds));
    uint64_t *required = calloc(r, sizeof(*required));
    normtype *types = malloc(r * sizeof(*types));
    /* Dachshund expects binary vectors before exact-norm vectors. */
    for (size_t i = 0; i < count; i++) {
        n[i] = 2 * LIFT_BITS; bounds[i] = 512 * LIFT_BITS; types[i] = BIN;
        n[count+i] = 4; bounds[count+i] = SIG_BOUND; types[count+i] = L2EXACT;
    }
    /* This profile has only linear constraints. Parameter generation uses
     * the vector shapes/norms and requires no public coefficient matrices. */
    py_init_statement(st, r, n, bounds, required, types, 0, 0, 0);
}

static void statement_make(statement st, witness wt,
                            const lazer_falcon_entry *entries, size_t count,
                            const uint8_t *salts, int proving)
{
    rqcnstset_free(st->rqcnst);
    rqcnstset_init(st->rqcnst, count, 0);
    st->rqcnst->nsparse = 0;
    if (proving) py_init_witness(wt, st->r, st->n);
    for (size_t i = 0; i < count; i++) {
        agg_relation rel;
        int status = agg_falcon_relation(&entries[i], salts + 40*i, proving, &rel);
        if (status) agg_fail(status);
        size_t idx[2] = {count+i, i}, lengths[2] = {2, LIFT_BITS};
        int64_t phi[(2+LIFT_BITS)*512] = {0}, target[512];
        phi[0] = 1;
        memcpy(phi + 512, rel.h, sizeof(rel.h));
        for (size_t k = 0; k < LIFT_BITS; k++) phi[(2+k)*512] = INT64_C(12289) << k;
        for (size_t j = 0; j < 512; j++) target[j] = rel.target[j] + 12289 * LIFT_OFFSET;
        if (py_append_constraint(st, 2, idx, lengths, 2, phi, target, 1))
            agg_fail(LAZER_FALCON_BACKEND_ERROR);
        if (proving) {
            int64_t product[512] = {0}, bits[LIFT_BITS*512];
            for (size_t j = 0; j < 512; j++)
                for (size_t k = 0; k < 512; k++) {
                    size_t t = j + k;
                    int64_t v = rel.h[j] * rel.s[512+k];
                    product[t & 511] += t < 512 ? v : -v;
                }
            for (size_t j = 0; j < 512; j++) {
                int64_t v = rel.target[j] - rel.s[j] - product[j];
                if (v % 12289) agg_fail(LAZER_FALCON_BAD_SIGNATURE);
                v = v / 12289 + LIFT_OFFSET;
                if (v < 0 || v >= (INT64_C(1) << LIFT_BITS))
                    agg_fail(LAZER_FALCON_BAD_SIGNATURE);
                for (size_t k = 0; k < LIFT_BITS; k++) bits[k*512+j] = (v >> k) & 1;
            }
            if (py_set_witness_vector(wt, count+i, 2, 2, rel.s)
                || py_set_witness_vector(wt, i, LIFT_BITS, 2, bits))
                agg_fail(LAZER_FALCON_BACKEND_ERROR);
        }
    }
    /* Bind full bytes, framing, order and salts, not just the derived points. */
    agg_statement_hash(st->h, entries, count, salts);
}

/* Proof dimensions are derived from locally generated parameters, never
 * accepted from an untrusted serialized pointer/length structure. */
static void final_witness(witness wt, const dch_pack_params pp)
{
    const struct _dch_params *d = pp->pp_dch;
    if (pp->pp_pack->np) {
        const struct _lab_params *p = pp->pp_pack->p[pp->pp_pack->np - 1];
        lab_witness_init(wt, p);
        if (p->compressed) {
            size_t r = wt->r;
            wt->n[r] = wt->n[r-1];
            wt->s[r] = wt->s[r-1] + wt->n[r-1];
            wt->r++;
        }
    } else {
        size_t r = d->r, *n = malloc(2 * r * sizeof(*n));
        memcpy(n, d->n, r * sizeof(*n));
        for (size_t i = 0; i < d->r; i++)
            if (d->normty[i] == BIN) n[r++] = d->n[i];
        py_init_witness(wt, r, n);
    }
}

static size_t message_polys(const lab_params p)
{
    if (p->compressed) return 4 * p->kappa[2];
    if (!p->tail) return 2 * p->kappa[1] + LIFTS;
    return p->len[LAB_INCOM] + p->len[LAB_QUADG]
        + p->len[LAB_LIFT] + p->len[LAB_LING];
}

static void size_add(size_t *size, size_t count, size_t unit)
{
    if (count > (SIZE_MAX - *size) / unit) agg_fail(LAZER_FALCON_RESOURCE_LIMIT);
    *size += count * unit;
}

static size_t proof_size(const dch_pack_params pp, const witness shape)
{
    size_t size = 0;
    size_add(&size, pp->pp_dch->kappa_outer, POLZBYTES);
    for (size_t i = 0; i < pp->pp_pack->np; i++) {
        size_add(&size, message_polys(pp->pp_pack->p[i]), POLZBYTES);
        if (!pp->pp_pack->p[i]->compressed) size_add(&size, 256, 4);
    }
    for (size_t i = 0; i < shape->r; i++) size_add(&size, shape->n[i], 2*N);
    return size;
}

static void wire_polys(uint8_t **cursor, polz *polys, size_t count, int reading)
{
    _Alignas(64) uint8_t bytes[POLZBYTES], canonical[POLZBYTES];
    polz tmp;
    for (size_t i = 0; i < count; i++) {
        if (reading) {
            memcpy(bytes, *cursor, sizeof(bytes));
            polz_bitunpack(polys[i], bytes);
        }
        polzvec_copy(&tmp, &polys[i], 1);
        polz_reduce(tmp);
        polz_center(tmp);
        polz_caddq(tmp);
        polz_bitpack(canonical, tmp);
        if (reading) {
            if (memcmp(bytes, canonical, sizeof(bytes))) agg_fail(LAZER_FALCON_BAD_FORMAT);
        } else memcpy(*cursor, canonical, sizeof(canonical));
        *cursor += POLZBYTES;
    }
}

static void wire_proof(uint8_t *bytes, dch_pack_proof proof,
                        const dch_pack_params pp, const witness shape, int reading)
{
    uint8_t *cursor = bytes;
    if (reading) {
        proof->pi_dch->com = aligned_alloc(64, pp->pp_dch->kappa_outer * sizeof(polz));
        pack_proof_init(proof->pi_pack, pp->pp_pack);
        for (size_t i = 0; i < pp->pp_pack->np; i++)
            lab_proof_init(proof->pi_pack->p[i], pp->pp_pack->p[i]);
        final_witness(proof->pi_pack->owt, pp);
    }
    wire_polys(&cursor, proof->pi_dch->com, pp->pp_dch->kappa_outer, reading);
    for (size_t i = 0; i < pp->pp_pack->np; i++) {
        struct _lab_proof *p = proof->pi_pack->p[i];
        wire_polys(&cursor, p->m[0], message_polys(pp->pp_pack->p[i]), reading);
        if (!pp->pp_pack->p[i]->compressed) {
            uint64_t norm = 0;
            for (size_t j = 0; j < 256; j++) {
                if (reading) {
                    uint32_t value = 0;
                    for (size_t k = 0; k < 4; k++) value |= (uint32_t)cursor[k] << (8*k);
                    int64_t signed_value = value <= INT32_MAX ? (int64_t)value
                        : (int64_t)value - INT64_C(4294967296);
                    p->p[j] = (int32_t)signed_value;
                } else {
                    uint32_t value = (uint32_t)p->p[j];
                    for (size_t k = 0; k < 4; k++) cursor[k] = (uint8_t)(value >> (8*k));
                }
                int64_t v = p->p[j];
                uint64_t square = (uint64_t)(v*v);
                if (square > UINT64_MAX - norm) agg_fail(LAZER_FALCON_BAD_FORMAT);
                norm += square;
                cursor += 4;
            }
            if ((long double)norm > JL_L2_MULT * (long double)pp->pp_pack->p[i]->normsq_global)
                agg_fail(LAZER_FALCON_BAD_SIGNATURE);
        }
    }
    const struct _witness *wt = proof->pi_pack->owt;
    if (wt->r != shape->r) agg_fail(LAZER_FALCON_BACKEND_ERROR);
    for (size_t i = 0; i < shape->r; i++) {
        if (wt->n[i] != shape->n[i]) agg_fail(LAZER_FALCON_BACKEND_ERROR);
        for (size_t j = 0; j < shape->n[i]; j++) {
            for (size_t k = 0; k < N; k++) {
                if (reading) {
                    uint16_t v = (uint16_t)cursor[0] | ((uint16_t)cursor[1] << 8);
                    wt->s[i][j]->c[k] = v <= INT16_MAX ? (int16_t)v
                        : (int16_t)((int32_t)v - 65536);
                } else {
                    uint16_t v = (uint16_t)wt->s[i][j]->c[k];
                    cursor[0] = (uint8_t)v; cursor[1] = (uint8_t)(v >> 8);
                }
                cursor += 2;
            }
        }
    }
}

int agg_backend(const lazer_falcon_entry *entries, size_t count,
                 const uint8_t *salts, const uint8_t *input, size_t input_len,
                 lazer_falcon_bytes *output)
{
    /* A single private backend instance has global commitment-key state.
     * Serialize calls; all API-owned memory is reclaimed even after an error. */
    agg_guard_begin();
    if (setjmp(agg_guard_env) == 0) {
        statement st = {0}; witness wt = {0}, shape = {0};
        dch_pack_params pp = {0}; dch_pack_proof proof = {0};
        size_t estimated_bits;
        int proving = output != NULL;
        statement_shape(st, count);
        if (dch_pack_params_gen(pp, &estimated_bits, st, 0))
            agg_fail(LAZER_FALCON_RESOURCE_LIMIT);
        if (pp->pp_pack->zkp) agg_fail(LAZER_FALCON_BACKEND_ERROR);
        final_witness(shape, pp);
        size_t length = proof_size(pp, shape);
        if (!proving && input_len != length) agg_fail(LAZER_FALCON_BAD_FORMAT);
        statement_make(st, wt, entries, count, salts, proving);
        if (proving) {
            if (!verify(st, wt)) agg_fail(LAZER_FALCON_BAD_SIGNATURE);
            dch_pack_prove(proof, st, wt, pp);
            uint8_t *encoded = malloc(length);
            wire_proof(encoded, proof, pp, shape, 0);
            output->data = agg_detach(encoded);
            output->len = length;
        } else {
            if (input_len != length) agg_fail(LAZER_FALCON_BAD_FORMAT);
            wire_proof((uint8_t *)input, proof, pp, shape, 1);
            if (!dch_pack_verify(st, pp, proof)) agg_fail(LAZER_FALCON_BAD_SIGNATURE);
        }
    }
    int status = agg_guard_status;
    /* The tracked allocations include the global commitment key. */
    memset(comkey, 0, sizeof(comkey));
    comkey_nonce = 0;
    agg_guard_end();
    return status;
}
