# hashmap

A generic open-addressing hash map for C (C99+), using **Robin Hood hashing**
with **backward-shift deletion** — no tombstones, compact probe chains,
predictable worst-case performance.

## Quick start

```c
#include "hashmap/hashmap.h"

hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

hm_set(hm, "apples",  (void *)(intptr_t)3);
hm_set(hm, "bananas", (void *)(intptr_t)5);

void *v = hm_get(hm, "apples");   // (void*)(intptr_t)3
hm_del(hm, "bananas");

hm_free(hm);
```

Keys and values are **untyped `void *`** — the map never copies or frees them.
Lifetime management is the caller's responsibility.

## API

### Lifecycle

| Function | Description |
|----------|-------------|
| `hm_new(hash_fn, eq_fn)` | Create an empty map. Aborts on OOM. |
| `hm_free(hm)` | Destroy the map and release internal memory. `NULL`-safe. |

### Core operations

| Function | Returns | Description |
|----------|---------|-------------|
| `hm_set(hm, key, value)` | `true` if inserted, `false` if updated | Insert or update a key-value pair. |
| `hm_get(hm, key)` | Associated value, or `NULL` if absent | Look up a key. |
| `hm_has(hm, key)` | `true` / `false` | Check presence without ambiguity about `NULL` values. |
| `hm_del(hm, key)` | `true` if removed, `false` if absent | Remove a key. |

### Query

| Function | Description |
|----------|-------------|
| `hm_count(hm)` | Number of live entries (`size_t`). |
| `hm_empty(hm)` | True when count is zero. |

### Iteration

```c
bool my_cb(const void *key, void *value, void *udata) {
    printf("%s → %ld\n", (const char *)key, (intptr_t)value);
    return true;   // return false to stop early
}

hm_foreach(hm, my_cb, NULL);
```

`hm_get()` is safe during iteration.  `hm_set()` and `hm_del()` are **not**.

### Built-in hash / equality pairs

| Hash function | Equality function | Key type |
|---------------|-------------------|----------|
| `hm_hash_str` | `hm_eq_str` | NUL-terminated C string |
| `hm_hash_ptr` | `hm_eq_ptr` | Pointer identity |

For any other key type, supply your own `hm_hash_fn` / `hm_eq_fn` pair:

```c
// Example: uint64_t keys stored as (void*)(uintptr_t)k
static uint64_t hash_u64(const void *k) {
    uint64_t v = (uint64_t)(uintptr_t)k;
    v ^= v >> 33;
    v *= UINT64_C(0xff51afd7ed558ccd);
    v ^= v >> 33;
    return v;
}
static bool eq_u64(const void *a, const void *b) { return a == b; }

hashmap_t *hm = hm_new(hash_u64, eq_u64);
```

## Implementation notes

| Property | Value |
|----------|-------|
| Collision strategy | Open addressing — Robin Hood insertion |
| Deletion strategy | Backward-shift (no tombstones) |
| Initial capacity | 16 slots |
| Load-factor target | 75 % — doubles capacity when exceeded |
| Slot capacity | Always a power of two (fast modulo via `&`) |
| Hash sentinel | `0` reserved for "empty"; any key hashing to 0 maps to 1 |
| String hash | FNV-1a 64-bit |
| Pointer hash | Fibonacci multiplicative (Knuth) |

### Robin Hood hashing

During insertion, if the incoming entry has travelled further from its ideal
slot than the current occupant, the two are swapped ("steal from the rich").
This keeps the maximum probe sequence length low and allows **early exit**
during lookup: if the probe distance exceeds the PSL stored in a slot, the
key cannot be further along.

### Backward-shift deletion

When a key is removed, the slot is not marked as deleted.  Instead, following
entries are shifted one position backward until an entry at its ideal slot (or
an empty slot) is reached.  This preserves the Robin Hood invariant without any
tombstone bookkeeping.

## Build

From the `hashmap/` directory:

```sh
make        # build test binary
make run    # build and run tests
make clean  # remove test binary
```

From the workspace root:

```sh
make test   # build and run all tests, including hashmap
```
