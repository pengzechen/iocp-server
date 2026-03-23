#ifndef HASHMAP_H
#define HASHMAP_H

/*
 * hashmap.h  —  generic open-addressing hash map (Robin Hood hashing)
 *
 * Usage:
 *   hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);
 *
 *   hm_set(hm, "hello", (void *)(intptr_t)42);
 *   hm_set(hm, "world", (void *)(intptr_t)99);
 *
 *   void *v = hm_get(hm, "hello");   // (void*)(intptr_t)42
 *   hm_del(hm, "world");
 *
 *   hm_free(hm);
 *
 * Keys and values are untyped void pointers — the caller is responsible
 * for their lifetime. The map never copies or frees them.
 *
 * Built-in helpers cover the two most common key types:
 *   hm_hash_str / hm_eq_str  —  NUL-terminated C strings
 *   hm_hash_ptr / hm_eq_ptr  —  pointer identity
 *
 * For any other key type, supply your own hm_hash_fn / hm_eq_fn pair.
 *
 * Implementation notes:
 *   - Open addressing with Robin Hood insertion and backward-shift deletion.
 *   - Capacity is always a power of two; load factor target is 75 %.
 *   - Hash 0 is reserved as the "empty slot" sentinel; any key that hashes
 *     to 0 is remapped to 1.
 *   - Requires C99 or later.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "../allocator.h"
#include "../mem.h"

/* -----------------------------------------------------------------------
 * Callback types
 * ----------------------------------------------------------------------- */

/** Hash function: maps a key to a 64-bit integer.  Must be consistent with eq_fn. */
typedef uint64_t (*hm_hash_fn)(const void *key);

/** Equality predicate: returns true iff the two keys are considered equal. */
typedef bool     (*hm_eq_fn)(const void *a, const void *b);

/** Iteration callback.  Return false to stop early, true to continue. */
typedef bool     (*hm_iter_fn)(const void *key, void *value, void *udata);

/* -----------------------------------------------------------------------
 * Internal slot  (do not use directly)
 * ----------------------------------------------------------------------- */

typedef struct {
    uint64_t    hash;    /* 0  = empty slot                     */
    int32_t     psl;     /* probe-sequence length (Robin Hood)  */
    const void *key;
    void       *value;
} hm_slot_t;

/* -----------------------------------------------------------------------
 * Map type
 * ----------------------------------------------------------------------- */

typedef struct {
    hm_hash_fn  hash_fn;
    hm_eq_fn    eq_fn;
    hm_slot_t  *slots;
    size_t      cap;     /* capacity in slots (always a power of two) */
    size_t      count;   /* number of live entries                    */
} hashmap_t;

/* -----------------------------------------------------------------------
 * Lifecycle
 * ----------------------------------------------------------------------- */

/**
 * Create an empty hash map with the given hash and equality functions.
 * Aborts on allocation failure.
 */
hashmap_t *hm_new(hm_hash_fn hash_fn, hm_eq_fn eq_fn);

/**
 * Destroy the map and release all internal memory.
 * Does NOT free keys or values — the caller owns them.
 * Passing NULL is a no-op.
 */
void hm_free(hashmap_t *hm);

/* -----------------------------------------------------------------------
 * Core operations
 * ----------------------------------------------------------------------- */

/**
 * Look up a key.
 * Returns the associated value, or NULL if the key is absent.
 * Note: a stored NULL value is indistinguishable from absence here;
 * use hm_has() when NULL values must be stored.
 */
void *hm_get(const hashmap_t *hm, const void *key);

/**
 * Return true when key is present, false otherwise.
 * Unlike hm_get(), this distinguishes a stored NULL from an absent key.
 */
bool hm_has(const hashmap_t *hm, const void *key);

/**
 * Insert or update a key-value pair.
 * Returns true  when a new key was inserted.
 * Returns false when an existing key was updated.
 * Aborts on allocation failure.
 */
bool hm_set(hashmap_t *hm, const void *key, void *value);

/**
 * Remove a key from the map.
 * Returns true  if the key was found and removed.
 * Returns false if the key was absent.
 */
bool hm_del(hashmap_t *hm, const void *key);

/* -----------------------------------------------------------------------
 * Query
 * ----------------------------------------------------------------------- */

/** Number of live entries. */
static inline size_t
hm_count(const hashmap_t *hm)
{
    return hm->count;
}

/** True when the map contains no entries. */
static inline bool
hm_empty(const hashmap_t *hm)
{
    return hm->count == 0;
}

/* -----------------------------------------------------------------------
 * Iteration
 * ----------------------------------------------------------------------- */

/**
 * Invoke fn(key, value, udata) for every entry in unspecified order.
 * Stops early when fn returns false.
 * hm_get() is safe during iteration; hm_set() and hm_del() are NOT.
 */
void hm_foreach(const hashmap_t *hm, hm_iter_fn fn, void *udata);

/* -----------------------------------------------------------------------
 * Built-in hash / equality helpers
 * ----------------------------------------------------------------------- */

/** FNV-1a hash for NUL-terminated C strings. */
uint64_t hm_hash_str(const void *key);

/** Case-sensitive equality for NUL-terminated C strings. */
bool hm_eq_str(const void *a, const void *b);

/** Fibonacci/multiplicative hash for pointer-identity keys. */
uint64_t hm_hash_ptr(const void *key);

/** Pointer equality (key identity). */
bool hm_eq_ptr(const void *a, const void *b);

#endif /* HASHMAP_H */
