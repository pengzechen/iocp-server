/*
 * test_hashmap.c  —  unit tests for the Robin Hood hash map
 *
 * Build:
 *   gcc -std=c11 -Wall -Wextra -g -o test_hashmap hashmap.c test_hashmap.c
 * Run:
 *   ./test_hashmap
 */

#include "hashmap.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>

/* -----------------------------------------------------------------------
 * Minimal test framework (same style as test_array.c / test_list.c)
 * ----------------------------------------------------------------------- */

static int g_pass  = 0;
static int g_fail  = 0;
static int g_suite = 0;

#define SUITE_BEGIN(name)                                        \
    do {                                                         \
        g_suite = g_fail;                                        \
        printf("%-42s", "[" name "]");                           \
    } while (0)

#define SUITE_END()                                              \
    do {                                                         \
        if (g_fail == g_suite) printf("OK\n");                   \
        else                   printf("\n");                     \
    } while (0)

#define CHECK(expr)                                              \
    do {                                                         \
        if (expr) {                                              \
            g_pass++;                                            \
        } else {                                                 \
            g_fail++;                                            \
            printf("\n  FAIL  line %-4d  %s", __LINE__, #expr); \
        }                                                        \
    } while (0)

/* -----------------------------------------------------------------------
 * Helpers
 * ----------------------------------------------------------------------- */

/** Cast an integer to a void pointer (avoids casts at every call site). */
static inline void *int_val(intptr_t v) { return (void *)v; }

/** Recover the integer stored as a void pointer. */
static inline intptr_t val_int(void *v) { return (intptr_t)v; }

/* -----------------------------------------------------------------------
 * Iteration-helper state
 * ----------------------------------------------------------------------- */

typedef struct {
    int  count;
    long sum;
} iter_state_t;

static bool iter_sum(const void *key, void *value, void *udata)
{
    (void)key;
    iter_state_t *s = (iter_state_t *)udata;
    s->count++;
    s->sum += val_int(value);
    return true;
}

static bool iter_stop_at_3(const void *key, void *value, void *udata)
{
    (void)key;
    (void)value;
    int *cnt = (int *)udata;
    (*cnt)++;
    return (*cnt < 3);   /* stop after visiting 3 entries */
}

/* -----------------------------------------------------------------------
 * test_empty_state
 * ----------------------------------------------------------------------- */

static void test_empty_state(void)
{
    SUITE_BEGIN("empty state");

    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    CHECK(hm_empty(hm));
    CHECK(hm_count(hm) == 0);
    CHECK(hm_get(hm, "anything") == NULL);
    CHECK(!hm_has(hm, "anything"));
    CHECK(!hm_del(hm, "anything"));

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_set_get
 * ----------------------------------------------------------------------- */

static void test_set_get(void)
{
    SUITE_BEGIN("hm_set / hm_get");

    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    CHECK(hm_set(hm, "a", int_val(1)));   /* true = inserted */
    CHECK(hm_set(hm, "b", int_val(2)));
    CHECK(hm_set(hm, "c", int_val(3)));

    CHECK(hm_count(hm) == 3);
    CHECK(!hm_empty(hm));

    CHECK(val_int(hm_get(hm, "a")) == 1);
    CHECK(val_int(hm_get(hm, "b")) == 2);
    CHECK(val_int(hm_get(hm, "c")) == 3);
    CHECK(hm_get(hm, "z")          == NULL);

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_update
 * ----------------------------------------------------------------------- */

static void test_update(void)
{
    SUITE_BEGIN("hm_set update (existing key)");

    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    hm_set(hm, "x", int_val(10));

    bool inserted = hm_set(hm, "x", int_val(99));  /* update */
    CHECK(!inserted);                               /* false = updated */
    CHECK(hm_count(hm) == 1);                      /* count unchanged */
    CHECK(val_int(hm_get(hm, "x")) == 99);

    /* second key is still a fresh insert */
    CHECK(hm_set(hm, "y", int_val(5)));
    CHECK(hm_count(hm) == 2);

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_has
 * ----------------------------------------------------------------------- */

static void test_has(void)
{
    SUITE_BEGIN("hm_has");

    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    hm_set(hm, "present", NULL);   /* NULL value — hm_get can't distinguish */

    CHECK( hm_has(hm, "present"));
    CHECK(!hm_has(hm, "absent"));

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_del
 * ----------------------------------------------------------------------- */

static void test_del(void)
{
    SUITE_BEGIN("hm_del");

    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    hm_set(hm, "a", int_val(1));
    hm_set(hm, "b", int_val(2));
    hm_set(hm, "c", int_val(3));

    CHECK( hm_del(hm, "b"));               /* present → removed      */
    CHECK(!hm_del(hm, "b"));               /* absent  → no-op        */
    CHECK(hm_count(hm) == 2);
    CHECK(hm_get(hm, "b") == NULL);
    CHECK(val_int(hm_get(hm, "a")) == 1);  /* neighbours unaffected  */
    CHECK(val_int(hm_get(hm, "c")) == 3);

    /* delete remaining entries */
    CHECK(hm_del(hm, "a"));
    CHECK(hm_del(hm, "c"));
    CHECK(hm_empty(hm));

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_reinsert
 *
 * Delete a key; inserting it again must succeed.
 * ----------------------------------------------------------------------- */

static void test_reinsert(void)
{
    SUITE_BEGIN("delete then reinsert");

    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    hm_set(hm, "k", int_val(1));
    hm_del(hm, "k");

    CHECK(!hm_has(hm, "k"));
    CHECK(hm_set(hm, "k", int_val(2)));          /* fresh insert */
    CHECK(val_int(hm_get(hm, "k")) == 2);
    CHECK(hm_count(hm) == 1);

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_resize
 *
 * Insert enough entries to trigger at least one internal resize and
 * verify that all entries are still accessible afterwards.
 * ----------------------------------------------------------------------- */

static void test_resize(void)
{
    SUITE_BEGIN("resize / rehash");

#define N 200
    /* Use numeric string keys stored as string literals won't work for
     * large N, so generate them on the heap. */
    char keys[N][16];
    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    for (int i = 0; i < N; i++) {
        /* snprintf is fine in test code (tests/ are exempt from the
         * no-stdlib policy). */
        snprintf(keys[i], sizeof(keys[i]), "key_%d", i);
        hm_set(hm, keys[i], int_val(i));
    }

    CHECK(hm_count(hm) == N);

    int ok = 1;
    for (int i = 0; i < N; i++) {
        if (val_int(hm_get(hm, keys[i])) != i) {
            ok = 0;
            break;
        }
    }
    CHECK(ok);

    hm_free(hm);
#undef N
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_foreach
 * ----------------------------------------------------------------------- */

static void test_foreach(void)
{
    SUITE_BEGIN("hm_foreach");

    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    hm_set(hm, "one",   int_val(1));
    hm_set(hm, "two",   int_val(2));
    hm_set(hm, "three", int_val(3));
    hm_set(hm, "four",  int_val(4));
    hm_set(hm, "five",  int_val(5));

    iter_state_t state = { 0, 0 };
    hm_foreach(hm, iter_sum, &state);

    CHECK(state.count == 5);
    CHECK(state.sum   == 15);   /* 1+2+3+4+5 */

    /* early-exit: callback returns false after 3 visits */
    int cnt = 0;
    hm_foreach(hm, iter_stop_at_3, &cnt);
    CHECK(cnt == 3);

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_ptr_keys
 * ----------------------------------------------------------------------- */

static void test_ptr_keys(void)
{
    SUITE_BEGIN("pointer keys (hm_hash_ptr / hm_eq_ptr)");

    int a = 1, b = 2, c = 3;

    hashmap_t *hm = hm_new(hm_hash_ptr, hm_eq_ptr);

    hm_set(hm, &a, int_val(10));
    hm_set(hm, &b, int_val(20));
    hm_set(hm, &c, int_val(30));

    CHECK(val_int(hm_get(hm, &a)) == 10);
    CHECK(val_int(hm_get(hm, &b)) == 20);
    CHECK(val_int(hm_get(hm, &c)) == 30);

    /* A different int with same value as a is a different key. */
    int a2 = 1;
    CHECK(hm_get(hm, &a2) == NULL);

    hm_del(hm, &b);
    CHECK(hm_get(hm, &b) == NULL);
    CHECK(hm_count(hm) == 2);

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_hash_str_collision
 *
 * Construct keys that share a hash bucket (same ideal slot) to exercise
 * the Robin Hood probe path.
 *
 * Strategy: insert many short strings into a map whose capacity starts at
 * 16 so that wrap-around and multi-entry chains are exercised.
 * ----------------------------------------------------------------------- */

static void test_collisions(void)
{
    SUITE_BEGIN("collision / probe chain");

    /* All these short keys collide regularly with a 16-slot table. */
    const char *keys[] = {
        "aa", "ab", "ac", "ad", "ae", "af", "ag", "ah",
        "ba", "bb", "bc", "bd", "be", "bf", "bg", "bh",
        "ca", "cb", "cc", "cd"
    };
    const int n = (int)(sizeof(keys) / sizeof(keys[0]));

    hashmap_t *hm = hm_new(hm_hash_str, hm_eq_str);

    for (int i = 0; i < n; i++)
        hm_set(hm, keys[i], int_val(i));

    CHECK(hm_count(hm) == (size_t)n);

    int ok = 1;
    for (int i = 0; i < n; i++) {
        if (val_int(hm_get(hm, keys[i])) != i) {
            ok = 0;
            break;
        }
    }
    CHECK(ok);

    /* Delete every other key and verify the survivors are intact. */
    for (int i = 0; i < n; i += 2)
        hm_del(hm, keys[i]);

    CHECK(hm_count(hm) == (size_t)(n / 2));

    for (int i = 1; i < n; i += 2)
        CHECK(val_int(hm_get(hm, keys[i])) == i);

    for (int i = 0; i < n; i += 2)
        CHECK(hm_get(hm, keys[i]) == NULL);

    hm_free(hm);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * test_free_null
 * ----------------------------------------------------------------------- */

static void test_free_null(void)
{
    SUITE_BEGIN("hm_free(NULL) is safe");
    hm_free(NULL);   /* must not crash */
    CHECK(1);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * main
 * ----------------------------------------------------------------------- */

int main(void)
{
    test_empty_state();
    test_set_get();
    test_update();
    test_has();
    test_del();
    test_reinsert();
    test_resize();
    test_foreach();
    test_ptr_keys();
    test_collisions();
    test_free_null();

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
