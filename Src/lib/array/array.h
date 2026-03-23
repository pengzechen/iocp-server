#ifndef ARRAY_H
#define ARRAY_H

/*
 * array.h  —  generic stretchy buffer for C
 *
 * Usage:
 *   int *arr = NULL;
 *   arr_push(arr, 10);
 *   arr_push(arr, 20);
 *   printf("%zu\n", arr_len(arr));   // 2
 *   printf("%d\n",  arr[1]);         // 20
 *   arr_free(arr);                   // arr == NULL
 *
 * Layout (one malloc'd block):
 *   ┌──────────────────┬──────────────────────────────┐
 *   │ ArrHdr           │ data[0]  data[1]  ...        │
 *   │ len  | cap       │                              │
 *   └──────────────────┴──────────────────────────────┘
 *                       ↑  user pointer
 *
 * Requirements:
 *   - C99 or later; arr_foreach / arr_copy require GCC/Clang (__typeof__).
 *   - arr must be a plain lvalue (no side effects in the arr argument).
 *   - Aborts on allocation failure.
 */

#include <stddef.h>
#include <stdbool.h>
#include "../allocator.h"  /* LIB_FREE — portable allocator   */
#include "../mem.h"        /* LIB_MEMCPY, LIB_MEMMOVE         */

/* -----------------------------------------------------------------------
 * Hidden header
 * ----------------------------------------------------------------------- */

typedef struct {
    size_t len;   /* current number of elements  */
    size_t cap;   /* allocated element capacity  */
} ArrHdr;

/* -----------------------------------------------------------------------
 * Internal helpers  (arr__ prefix — do not use directly)
 * ----------------------------------------------------------------------- */

/** Access header; arr must be non-NULL. */
#define arr__hdr(arr)   ((ArrHdr *)(arr) - 1)

/**
 * Grow the array so total capacity >= min_cap.
 * Returns the (possibly new) data pointer; updates are caller's responsibility.
 * Defined in array.c.
 */
void *arr__grow(void *arr, size_t min_cap, size_t elem_size);

/**
 * Deep-copy implementation.
 * Defined in array.c.
 */
void *arr__copy_impl(const void *arr, size_t elem_size);

/**
 * Ensure capacity for at least `need` more elements (expression form).
 * `need` must be a constant or side-effect-free expression.
 */
#define arr__fit(arr, need)                                                  \
    ((arr_len(arr) + (size_t)(need) > arr_cap(arr))                          \
        ? (void)((arr) = arr__grow((arr),                                    \
                                   arr_len(arr) + (size_t)(need),            \
                                   sizeof(*(arr))))                          \
        : (void)0)

/* -----------------------------------------------------------------------
 * Query
 * ----------------------------------------------------------------------- */

/** Number of elements currently stored (0 when arr is NULL). */
#define arr_len(arr)    ((arr) ? arr__hdr(arr)->len : (size_t)0)

/** Allocated capacity in elements (0 when arr is NULL). */
#define arr_cap(arr)    ((arr) ? arr__hdr(arr)->cap : (size_t)0)

/** True when the array is NULL or has no elements. */
#define arr_empty(arr)  (arr_len(arr) == (size_t)0)

/** First element — arr must be non-NULL and non-empty. */
#define arr_first(arr)  ((arr)[0])

/** Last element — arr must be non-NULL and non-empty. */
#define arr_last(arr)   ((arr)[arr__hdr(arr)->len - 1])

/* -----------------------------------------------------------------------
 * Core mutation
 * ----------------------------------------------------------------------- */

/**
 * Append val, growing if needed.
 * !! Updates arr (pointer may change after realloc). !!
 */
#define arr_push(arr, val)                                                   \
    (arr__fit((arr), 1),                                                     \
     (arr)[arr__hdr(arr)->len++] = (val))

/**
 * Remove and return the last element.
 * arr must be non-empty.
 */
#define arr_pop(arr)    ((arr)[--arr__hdr(arr)->len])

/** Reset length to 0 while keeping the allocated buffer. */
#define arr_clear(arr)  ((arr) ? (void)(arr__hdr(arr)->len = 0) : (void)0)

/** Release the buffer and set arr to NULL. */
#define arr_free(arr)   ((arr) ? (void)(LIB_FREE(arr__hdr(arr)), (arr) = NULL) : (void)0)

/* -----------------------------------------------------------------------
 * Capacity management
 * ----------------------------------------------------------------------- */

/**
 * Ensure total capacity >= n before the first push.
 * Avoids repeated realloc when the final size is known in advance.
 * !! Updates arr (pointer may change). !!
 */
#define arr_reserve(arr, n)                                                  \
    ((size_t)(n) > arr_cap(arr)                                              \
        ? (void)((arr) = arr__grow((arr), (size_t)(n), sizeof(*(arr))))      \
        : (void)0)

/* -----------------------------------------------------------------------
 * Structural / bulk operations
 * ----------------------------------------------------------------------- */

/**
 * Remove element at index i by overwriting it with the last element — O(1).
 * Does NOT preserve element order.
 * arr must be non-empty; i must be a valid index.
 */
#define arr_remove_swap(arr, i)                                              \
    ((arr)[(size_t)(i)] = arr_last(arr),                                     \
     (void)(arr__hdr(arr)->len--))

/**
 * Insert val at index i, shifting elements [i, len) right — O(n).
 * !! Updates arr (pointer may change). !!
 */
#define arr_insert(arr, i, val)                                              \
    do {                                                                     \
        size_t __ins_i = (size_t)(i);                                        \
        arr__fit((arr), 1);                                                  \
        LIB_MEMMOVE((arr) + __ins_i + 1,                                     \
                (arr) + __ins_i,                                             \
                (arr__hdr(arr)->len - __ins_i) * sizeof(*(arr)));            \
        (arr)[__ins_i] = (val);                                              \
        arr__hdr(arr)->len++;                                                \
    } while (0)

/**
 * Append n elements from the C array pointed to by ptr — O(n).
 * !! Updates arr (pointer may change). !!
 */
#define arr_pushn(arr, ptr, n)                                               \
    do {                                                                     \
        size_t __pn = (size_t)(n);                                           \
        arr__fit((arr), __pn);                                               \
        LIB_MEMCPY((arr) + arr__hdr(arr)->len,                               \
               (ptr), __pn * sizeof(*(arr)));                                \
        arr__hdr(arr)->len += __pn;                                          \
    } while (0)

/**
 * Return a newly heap-allocated deep copy.
 * Returns NULL when arr is NULL.  Caller must call arr_free().
 * Requires GCC/Clang (__typeof__).
 */
#define arr_copy(arr)   \
    ((__typeof__(arr))arr__copy_impl((arr), sizeof(*(arr))))

/**
 * Iterate over every element by pointer.
 * `it` is declared as a pointer to the element type inside the loop.
 *
 *   arr_foreach(arr, it) {
 *       printf("%d\n", *it);
 *   }
 *
 * Requires GCC/Clang (__typeof__).
 * Safe when arr is NULL (loop body never executes).
 */
#define arr_foreach(arr, it)                                                 \
    for (__typeof__(*(arr)) *(it) = (arr);                                   \
         (arr) && (it) != (arr) + arr__hdr(arr)->len;                        \
         ++(it))

#endif /* ARRAY_H */
