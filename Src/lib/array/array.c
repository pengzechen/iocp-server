#include "array.h"

#include <assert.h>
/* LIB_MALLOC / LIB_REALLOC / LIB_FREE / LIB_ABORT / LIB_ABORT_OOM from ../allocator.h
 * LIB_MEMCPY from ../mem.h
 * both included transitively via array.h */

/* -----------------------------------------------------------------------
 * arr__grow
 *
 * Ensures the array has a total capacity of at least min_cap elements.
 * Growth policy: double current capacity, minimum 8, then clamp up to
 * min_cap if still not enough.
 * Aborts on allocation failure.
 * ----------------------------------------------------------------------- */
void *arr__grow(void *arr, size_t min_cap, size_t elem_size)
{
    assert(elem_size > 0);

    ArrHdr *hdr     = arr ? (ArrHdr *)arr - 1 : NULL;
    size_t  old_cap = hdr ? hdr->cap : 0;

    /* at least double, never less than 8, never less than min_cap */
    size_t new_cap = (old_cap > 0) ? old_cap * 2 : 8;
    if (new_cap < min_cap)
        new_cap = min_cap;

    ArrHdr *new_hdr = (ArrHdr *)LIB_REALLOC(hdr,
                                             sizeof(ArrHdr) + new_cap * elem_size);
    if (!new_hdr) {
        LIB_ABORT_OOM("array: out of memory");
    }

    if (!hdr)
        new_hdr->len = 0;   /* first allocation: initialise length */

    new_hdr->cap = new_cap;
    return new_hdr + 1;     /* return pointer to data region */
}

/* -----------------------------------------------------------------------
 * arr__copy_impl
 *
 * Allocates a fresh copy with the same len and cap.
 * Returns NULL when arr is NULL.
 * ----------------------------------------------------------------------- */
void *arr__copy_impl(const void *arr, size_t elem_size)
{
    if (!arr)
        return NULL;

    assert(elem_size > 0);

    const ArrHdr *src     = (const ArrHdr *)arr - 1;
    size_t        cap     = src->cap;

    ArrHdr *dst = (ArrHdr *)LIB_MALLOC(sizeof(ArrHdr) + cap * elem_size);
    if (!dst) {
        LIB_ABORT_OOM("array: out of memory (arr_copy)");
    }

    dst->len = src->len;
    dst->cap = cap;
    LIB_MEMCPY(dst + 1, arr, src->len * elem_size);

    return dst + 1;
}
