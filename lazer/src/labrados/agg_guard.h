#ifndef AGG_GUARD_H
#define AGG_GUARD_H
/* Forced include ONLY in the private native API copy of the backend. */
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <setjmp.h>
#include "agg_falcon.h"
extern _Thread_local jmp_buf agg_guard_env;
extern _Thread_local int agg_guard_status;
/* Private allocation failure injection for the native regression tests. */
extern _Thread_local long agg_guard_fault_after;
void agg_guard_begin(void);
void agg_guard_end(void);
void *agg_malloc(size_t size);
void *agg_calloc(size_t count, size_t size);
void *agg_aligned_alloc(size_t alignment, size_t size);
void *agg_realloc(void *ptr, size_t size);
void agg_free(void *ptr);
void *agg_detach(void *ptr);
_Noreturn void agg_fail(int status);
#ifndef AGG_GUARD_IMPLEMENTATION
/* Keep the backend witness checker distinct from the public verify API.
 * agg_falcon.h is included above, before this private-build-only rename. */
#define verify agg_backend_witness_verify
#define malloc agg_malloc
#define calloc agg_calloc
#define aligned_alloc agg_aligned_alloc
#define realloc agg_realloc
#define free agg_free
#define exit(code) agg_fail(LAZER_FALCON_BACKEND_ERROR)
#define abort() agg_fail(LAZER_FALCON_BACKEND_ERROR)
#endif
#endif
