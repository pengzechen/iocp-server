#include "hashmap.h"

#include <assert.h>
/* LIB_MALLOC / LIB_FREE / LIB_ABORT_OOM  from ../allocator.h
 * LIB_MEMSET                              from ../mem.h
 * both included transitively via hashmap.h */

/* -----------------------------------------------------------------------
 * Tunables
 * ----------------------------------------------------------------------- */

#define HM_INIT_CAP   16   /* initial slot count  (must be a power of two) */
#define HM_LOAD_NUM    3   /* load-factor numerator:   count / cap <= 3/4  */
#define HM_LOAD_DEN    4   /* load-factor denominator                      */

/* -----------------------------------------------------------------------
 * Internal: hash normalisation
 *
 * Reserve 0 as the "empty" sentinel.  Any real hash that is 0 is mapped
 * to 1 instead.
 * ----------------------------------------------------------------------- */

static inline uint64_t
hm__normalise(uint64_t h)
{
    return h ? h : UINT64_C(1);
}

/* -----------------------------------------------------------------------
 * Internal: ideal slot index for a hash value
 *
 * cap is always a power of two, so bitwise AND is equivalent to modulo.
 * ----------------------------------------------------------------------- */

static inline size_t
hm__ideal(uint64_t hash, size_t cap)
{
    return (size_t)(hash & (uint64_t)(cap - 1));
}

/* -----------------------------------------------------------------------
 * Internal: hm__find_slot
 *
 * Probe the slot array for key.  Returns a pointer to the matching slot,
 * or NULL when the key is absent.
 * ----------------------------------------------------------------------- */

static hm_slot_t *
hm__find_slot(const hashmap_t *hm, const void *key)
{
    uint64_t  hash = hm__normalise(hm->hash_fn(key));
    size_t    idx  = hm__ideal(hash, hm->cap);
    int32_t   psl  = 0;

    for (;;) {
        hm_slot_t *slot = &hm->slots[idx];

        /* Robin Hood early-out: if our probe distance already exceeds the
         * slot's PSL, the key cannot be further along (it would have
         * displaced this slot during its own insertion). */
        if (slot->hash == 0 || psl > slot->psl)
            return NULL;

        if (slot->hash == hash && hm->eq_fn(slot->key, key))
            return slot;

        idx = (idx + 1) & (hm->cap - 1);
        psl++;
    }
}

/* -----------------------------------------------------------------------
 * Internal: hm__raw_insert
 *
 * Insert entry into a slot array using Robin Hood open addressing.
 * Does NOT update count and does NOT resize — caller's responsibility.
 * Used during rehash where the table is guaranteed to have free space.
 * ----------------------------------------------------------------------- */

static void
hm__raw_insert(hm_slot_t *slots, size_t cap, hm_slot_t entry)
{
    size_t idx = hm__ideal(entry.hash, cap);
    entry.psl  = 0;

    for (;;) {
        hm_slot_t *slot = &slots[idx];

        if (slot->hash == 0) {
            *slot = entry;
            return;
        }

        /* Robin Hood: steal the slot from a "richer" occupant (one that
         * sits closer to its ideal position than we do). */
        if (slot->psl < entry.psl) {
            hm_slot_t tmp = *slot;
            *slot         = entry;
            entry         = tmp;
        }

        idx = (idx + 1) & (cap - 1);
        entry.psl++;
    }
}

/* -----------------------------------------------------------------------
 * Internal: hm__resize
 *
 * Replace the slot array with a new one of new_cap slots (power of two),
 * rehashing all live entries.
 * ----------------------------------------------------------------------- */

static void
hm__resize(hashmap_t *hm, size_t new_cap)
{
    assert(new_cap > hm->count);

    hm_slot_t *new_slots = (hm_slot_t *)LIB_MALLOC(new_cap * sizeof(hm_slot_t));
    if (!new_slots)
        LIB_ABORT_OOM("hashmap: out of memory");

    LIB_MEMSET(new_slots, 0, new_cap * sizeof(hm_slot_t));

    for (size_t i = 0; i < hm->cap; i++) {
        if (hm->slots[i].hash != 0) {
            hm_slot_t e = hm->slots[i];
            e.psl       = 0;   /* PSL is relative to the new table */
            hm__raw_insert(new_slots, new_cap, e);
        }
    }

    LIB_FREE(hm->slots);
    hm->slots = new_slots;
    hm->cap   = new_cap;
}

/* -----------------------------------------------------------------------
 * hm_new
 * ----------------------------------------------------------------------- */

hashmap_t *
hm_new(hm_hash_fn hash_fn, hm_eq_fn eq_fn)
{
    assert(hash_fn != NULL);
    assert(eq_fn   != NULL);

    hashmap_t *hm = (hashmap_t *)LIB_MALLOC(sizeof(hashmap_t));
    if (!hm)
        LIB_ABORT_OOM("hashmap: out of memory");

    hm->slots = (hm_slot_t *)LIB_MALLOC(HM_INIT_CAP * sizeof(hm_slot_t));
    if (!hm->slots)
        LIB_ABORT_OOM("hashmap: out of memory");

    LIB_MEMSET(hm->slots, 0, HM_INIT_CAP * sizeof(hm_slot_t));

    hm->hash_fn = hash_fn;
    hm->eq_fn   = eq_fn;
    hm->cap     = HM_INIT_CAP;
    hm->count   = 0;

    return hm;
}

/* -----------------------------------------------------------------------
 * hm_free
 * ----------------------------------------------------------------------- */

void
hm_free(hashmap_t *hm)
{
    if (!hm)
        return;

    LIB_FREE(hm->slots);
    LIB_FREE(hm);
}

/* -----------------------------------------------------------------------
 * hm_get
 * ----------------------------------------------------------------------- */

void *
hm_get(const hashmap_t *hm, const void *key)
{
    hm_slot_t *slot = hm__find_slot(hm, key);
    return slot ? slot->value : NULL;
}

/* -----------------------------------------------------------------------
 * hm_has
 * ----------------------------------------------------------------------- */

bool
hm_has(const hashmap_t *hm, const void *key)
{
    return hm__find_slot(hm, key) != NULL;
}

/* -----------------------------------------------------------------------
 * hm_set
 * ----------------------------------------------------------------------- */

bool
hm_set(hashmap_t *hm, const void *key, void *value)
{
    /* Grow before insertion so the probe sequence never fills the table. */
    if (hm->count >= hm->cap * HM_LOAD_NUM / HM_LOAD_DEN)
        hm__resize(hm, hm->cap * 2);

    uint64_t  hash = hm__normalise(hm->hash_fn(key));
    size_t    idx  = hm__ideal(hash, hm->cap);
    hm_slot_t entry;

    entry.hash  = hash;
    entry.psl   = 0;
    entry.key   = key;
    entry.value = value;

    for (;;) {
        hm_slot_t *slot = &hm->slots[idx];

        if (slot->hash == 0) {
            /* Empty slot — place the new entry here. */
            *slot = entry;
            hm->count++;
            return true;   /* inserted */
        }

        if (slot->hash == hash && hm->eq_fn(slot->key, key)) {
            /* Key already present — update the value only. */
            slot->value = value;
            return false;  /* updated */
        }

        /* Robin Hood: displace entries that are closer to their ideal
         * position than we are (they are "richer" in probe luck). */
        if (slot->psl < entry.psl) {
            hm_slot_t tmp = *slot;
            *slot         = entry;
            entry         = tmp;
        }

        idx = (idx + 1) & (hm->cap - 1);
        entry.psl++;
    }
}

/* -----------------------------------------------------------------------
 * hm_del
 *
 * Uses backward-shift deletion: after removing the target slot, pull
 * subsequent entries one step backward until we hit an empty slot or an
 * entry already sitting at its ideal position (PSL == 0).  This
 * eliminates the need for tombstones and keeps probe sequences compact.
 * ----------------------------------------------------------------------- */

bool
hm_del(hashmap_t *hm, const void *key)
{
    uint64_t hash = hm__normalise(hm->hash_fn(key));
    size_t   idx  = hm__ideal(hash, hm->cap);
    int32_t  psl  = 0;

    /* Locate the slot to remove. */
    for (;;) {
        hm_slot_t *slot = &hm->slots[idx];

        if (slot->hash == 0 || psl > slot->psl)
            return false;   /* not found */

        if (slot->hash == hash && hm->eq_fn(slot->key, key))
            break;

        idx = (idx + 1) & (hm->cap - 1);
        psl++;
    }

    /* Backward-shift: pull subsequent entries one slot toward their ideal. */
    for (;;) {
        size_t     next = (idx + 1) & (hm->cap - 1);
        hm_slot_t *nxt  = &hm->slots[next];

        if (nxt->hash == 0 || nxt->psl == 0) {
            /* Next slot is empty or already at its ideal — stop here. */
            hm->slots[idx].hash = 0;
            break;
        }

        hm->slots[idx]      = *nxt;
        hm->slots[idx].psl -= 1;
        idx                  = next;
    }

    hm->count--;
    return true;
}

/* -----------------------------------------------------------------------
 * hm_foreach
 * ----------------------------------------------------------------------- */

void
hm_foreach(const hashmap_t *hm, hm_iter_fn fn, void *udata)
{
    for (size_t i = 0; i < hm->cap; i++) {
        hm_slot_t *slot = &hm->slots[i];
        if (slot->hash != 0) {
            if (!fn(slot->key, slot->value, udata))
                return;
        }
    }
}

/* -----------------------------------------------------------------------
 * hm_hash_str  —  FNV-1a 64-bit for NUL-terminated strings
 * ----------------------------------------------------------------------- */

uint64_t
hm_hash_str(const void *key)
{
    const unsigned char *p    = (const unsigned char *)key;
    uint64_t             hash = UINT64_C(14695981039346656037); /* FNV offset basis */

    while (*p) {
        hash ^= (uint64_t)*p++;
        hash *= UINT64_C(1099511628211);                        /* FNV prime       */
    }

    return hash;
}

/* -----------------------------------------------------------------------
 * hm_eq_str  —  case-sensitive NUL-terminated string equality
 * ----------------------------------------------------------------------- */

bool
hm_eq_str(const void *a, const void *b)
{
    const char *sa = (const char *)a;
    const char *sb = (const char *)b;

    while (*sa && *sa == *sb) {
        sa++;
        sb++;
    }

    return *sa == *sb;
}

/* -----------------------------------------------------------------------
 * hm_hash_ptr  —  Fibonacci multiplicative hash for pointer keys
 * ----------------------------------------------------------------------- */

uint64_t
hm_hash_ptr(const void *key)
{
    /* Multiply by the closest 64-bit Fibonacci/golden-ratio constant to
     * scatter aligned pointer values across the full hash range. */
    return (uint64_t)((uintptr_t)key * UINT64_C(11400714819323198485));
}

/* -----------------------------------------------------------------------
 * hm_eq_ptr  —  pointer identity
 * ----------------------------------------------------------------------- */

bool
hm_eq_ptr(const void *a, const void *b)
{
    return a == b;
}
