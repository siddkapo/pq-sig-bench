#define AGG_GUARD_IMPLEMENTATION
#include "agg_guard.h"
#include <pthread.h>
#include <stdalign.h>

typedef struct allocation {
    struct allocation *prev, *next;
    void *base;
    size_t size;
} allocation;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local allocation *head;
_Thread_local jmp_buf agg_guard_env;
_Thread_local int agg_guard_status;
_Thread_local long agg_guard_fault_after = -1;

void agg_guard_begin(void)
{
    pthread_mutex_lock(&lock);
    head = NULL;
    agg_guard_status = LAZER_FALCON_OK;
}

_Noreturn void agg_fail(int status)
{
    agg_guard_status = status;
    longjmp(agg_guard_env, 1);
}

void agg_guard_end(void)
{
    while (head) {
        allocation *next = head->next;
        free(head->base);
        head = next;
    }
    pthread_mutex_unlock(&lock);
}

void *agg_aligned_alloc(size_t alignment, size_t size)
{
    void *base;
    allocation *node;
    uintptr_t address;
    /* Backend containers can embed SIMD polynomials even when allocated
     * through _malloc rather than _aligned_alloc. */
    if (alignment < 64) alignment = 64;
    if ((alignment & (alignment - 1)) != 0
        || alignment > SIZE_MAX - sizeof(*node)
        || size > SIZE_MAX - alignment - sizeof(*node))
        agg_fail(LAZER_FALCON_RESOURCE_LIMIT);
    if (agg_guard_fault_after == 0) agg_fail(LAZER_FALCON_OUT_OF_MEMORY);
    if (agg_guard_fault_after > 0) agg_guard_fault_after--;
    base = malloc(size + alignment + sizeof(*node));
    if (!base) agg_fail(LAZER_FALCON_OUT_OF_MEMORY);
    address = ((uintptr_t)base + sizeof(*node) + alignment - 1)
        & ~(uintptr_t)(alignment - 1);
    node = (allocation *)address - 1;
    *node = (allocation){NULL, head, base, size};
    if (head) head->prev = node;
    head = node;
    return (void *)address;
}

void *agg_malloc(size_t size) { return agg_aligned_alloc(alignof(max_align_t), size); }

void *agg_calloc(size_t count, size_t size)
{
    if (size && count > SIZE_MAX / size) agg_fail(LAZER_FALCON_RESOURCE_LIMIT);
    void *p = agg_malloc(count * size);
    memset(p, 0, count * size);
    return p;
}

void agg_free(void *ptr)
{
    if (!ptr) return;
    allocation *node = (allocation *)ptr - 1;
    if (node->prev) node->prev->next = node->next;
    else head = node->next;
    if (node->next) node->next->prev = node->prev;
    free(node->base);
}

void *agg_realloc(void *ptr, size_t size)
{
    void *out = agg_malloc(size);
    if (ptr) {
        allocation *node = (allocation *)ptr - 1;
        memcpy(out, ptr, size < node->size ? size : node->size);
        agg_free(ptr);
    }
    return out;
}

/* Return a normal malloc-owned copy to the external caller. */
void *agg_detach(void *ptr)
{
    allocation *node = (allocation *)ptr - 1;
    void *out = malloc(node->size);
    if (!out) agg_fail(LAZER_FALCON_OUT_OF_MEMORY);
    memcpy(out, ptr, node->size);
    return out;
}
