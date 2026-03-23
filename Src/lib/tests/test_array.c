/*
 * test_array.c  —  one test suite per public API
 *
 * Build:
 *   gcc -std=gnu11 -Wall -Wextra -g -o test_array array.c test_array.c
 * Run:
 *   ./test_array
 */

#include "array.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

/* -----------------------------------------------------------------------
 * Minimal test framework (mirrors test_string_view.c)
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
 * Test suites
 * ----------------------------------------------------------------------- */

/* --- NULL / empty state ------------------------------------------------ */
static void test_null_state(void)
{
    SUITE_BEGIN("null state");

    int *arr = NULL;

    CHECK(arr_len(arr)  == 0);
    CHECK(arr_cap(arr)  == 0);
    CHECK(arr_empty(arr));

    arr_clear(arr);          /* no-op on NULL */
    CHECK(arr == NULL);

    arr_free(arr);           /* no-op on NULL */
    CHECK(arr == NULL);

    SUITE_END();
}

/* --- arr_push / arr_len / arr_cap / arr_empty ------------------------- */
static void test_push(void)
{
    SUITE_BEGIN("arr_push");

    int *arr = NULL;

    arr_push(arr, 10);
    arr_push(arr, 20);
    arr_push(arr, 30);

    CHECK(arr_len(arr) == 3);
    CHECK(arr[0] == 10);
    CHECK(arr[1] == 20);
    CHECK(arr[2] == 30);
    CHECK(arr_cap(arr) >= 3);
    CHECK(!arr_empty(arr));

    arr_free(arr);
    CHECK(arr == NULL);

    SUITE_END();
}

/* --- arr_pop ---------------------------------------------------------- */
static void test_pop(void)
{
    SUITE_BEGIN("arr_pop");

    int *arr = NULL;
    arr_push(arr, 1);
    arr_push(arr, 2);
    arr_push(arr, 3);

    CHECK(arr_pop(arr) == 3);
    CHECK(arr_len(arr) == 2);

    CHECK(arr_pop(arr) == 2);
    CHECK(arr_len(arr) == 1);

    CHECK(arr_pop(arr) == 1);
    CHECK(arr_empty(arr));

    arr_free(arr);
    SUITE_END();
}

/* --- arr_clear -------------------------------------------------------- */
static void test_clear(void)
{
    SUITE_BEGIN("arr_clear");

    int *arr = NULL;
    arr_push(arr, 1);
    arr_push(arr, 2);
    arr_push(arr, 3);

    size_t old_cap = arr_cap(arr);
    arr_clear(arr);

    CHECK(arr_len(arr) == 0);
    CHECK(arr_empty(arr));
    CHECK(arr_cap(arr) == old_cap);  /* capacity preserved */
    CHECK(arr != NULL);              /* buffer preserved */

    /* can push again after clear */
    arr_push(arr, 99);
    CHECK(arr_len(arr) == 1);
    CHECK(arr[0] == 99);

    arr_free(arr);
    SUITE_END();
}

/* --- arr_reserve ------------------------------------------------------ */
static void test_reserve(void)
{
    SUITE_BEGIN("arr_reserve");

    int *arr = NULL;
    arr_reserve(arr, 64);

    CHECK(arr_cap(arr) >= 64);
    CHECK(arr_len(arr) == 0);        /* reserve doesn't change len */
    CHECK(arr != NULL);

    /* subsequent reserve with smaller n is a no-op */
    int *ptr_before = arr;
    arr_reserve(arr, 10);
    CHECK(arr == ptr_before);

    /* push up to reserved capacity without reallocating */
    for (int i = 0; i < 64; i++)
        arr_push(arr, i);

    CHECK(arr_len(arr) == 64);
    CHECK(arr[63] == 63);

    arr_free(arr);
    SUITE_END();
}

/* --- arr_first / arr_last --------------------------------------------- */
static void test_first_last(void)
{
    SUITE_BEGIN("arr_first / arr_last");

    int *arr = NULL;
    arr_push(arr, 42);

    CHECK(arr_first(arr) == 42);
    CHECK(arr_last(arr)  == 42);

    arr_push(arr, 7);
    arr_push(arr, 99);

    CHECK(arr_first(arr) == 42);
    CHECK(arr_last(arr)  == 99);

    arr_free(arr);
    SUITE_END();
}

/* --- arr_remove_swap -------------------------------------------------- */
static void test_remove_swap(void)
{
    SUITE_BEGIN("arr_remove_swap");

    int *arr = NULL;
    arr_push(arr, 10);
    arr_push(arr, 20);
    arr_push(arr, 30);
    arr_push(arr, 40);

    /* remove index 1 (value 20): filled by last element (40) */
    arr_remove_swap(arr, 1);
    CHECK(arr_len(arr) == 3);
    CHECK(arr[0] == 10);
    CHECK(arr[1] == 40);
    CHECK(arr[2] == 30);

    /* remove last element */
    arr_remove_swap(arr, 2);
    CHECK(arr_len(arr) == 2);
    CHECK(arr[0] == 10);
    CHECK(arr[1] == 40);

    /* remove when single element remains */
    arr_remove_swap(arr, 0);
    arr_remove_swap(arr, 0);
    CHECK(arr_empty(arr));

    arr_free(arr);
    SUITE_END();
}

/* --- arr_insert ------------------------------------------------------- */
static void test_insert(void)
{
    SUITE_BEGIN("arr_insert");

    int *arr = NULL;
    arr_push(arr, 1);
    arr_push(arr, 3);

    arr_insert(arr, 1, 2);    /* [1, 2, 3] */
    CHECK(arr_len(arr) == 3);
    CHECK(arr[0] == 1);
    CHECK(arr[1] == 2);
    CHECK(arr[2] == 3);

    arr_insert(arr, 0, 0);    /* [0, 1, 2, 3] */
    CHECK(arr_len(arr) == 4);
    CHECK(arr[0] == 0);
    CHECK(arr[1] == 1);

    arr_insert(arr, 4, 4);    /* [0, 1, 2, 3, 4] — append at end */
    CHECK(arr_len(arr) == 5);
    CHECK(arr[4] == 4);

    arr_free(arr);
    SUITE_END();
}

/* --- arr_pushn -------------------------------------------------------- */
static void test_pushn(void)
{
    SUITE_BEGIN("arr_pushn");

    int src[] = {10, 20, 30, 40, 50};
    int *arr  = NULL;

    arr_push(arr, 0);
    arr_pushn(arr, src, 5);

    CHECK(arr_len(arr) == 6);
    CHECK(arr[0] == 0);
    CHECK(arr[1] == 10);
    CHECK(arr[3] == 30);
    CHECK(arr[5] == 50);

    /* push zero elements is a no-op */
    size_t len_before = arr_len(arr);
    arr_pushn(arr, src, 0);
    CHECK(arr_len(arr) == len_before);

    arr_free(arr);
    SUITE_END();
}

/* --- arr_copy --------------------------------------------------------- */
static void test_copy(void)
{
    SUITE_BEGIN("arr_copy");

    int *arr = NULL;
    arr_push(arr, 1);
    arr_push(arr, 2);
    arr_push(arr, 3);

    int *cp = arr_copy(arr);

    CHECK(cp != arr);              /* distinct buffer */
    CHECK(arr_len(cp) == 3);
    CHECK(cp[0] == 1);
    CHECK(cp[1] == 2);
    CHECK(cp[2] == 3);

    /* mutation of original must not affect copy */
    arr[0] = 99;
    CHECK(cp[0] == 1);

    /* mutation of copy must not affect original */
    cp[2] = 77;
    CHECK(arr[2] == 3);

    arr_free(arr);
    arr_free(cp);

    /* arr_copy of NULL returns NULL */
    int *null_cp = arr_copy(arr);   /* arr is NULL here */
    CHECK(null_cp == NULL);

    SUITE_END();
}

/* --- arr_foreach ------------------------------------------------------ */
static void test_foreach(void)
{
    SUITE_BEGIN("arr_foreach");

    int *arr = NULL;
    arr_push(arr, 1);
    arr_push(arr, 2);
    arr_push(arr, 3);
    arr_push(arr, 4);

    int sum   = 0;
    int count = 0;
    arr_foreach(arr, it) {
        sum += *it;
        count++;
    }
    CHECK(sum   == 10);
    CHECK(count == 4);

    /* modify through iterator */
    arr_foreach(arr, it) { *it *= 2; }
    CHECK(arr[0] == 2);
    CHECK(arr[3] == 8);

    /* NULL array — loop must not execute */
    int *empty = NULL;
    int null_count = 0;
    arr_foreach(empty, it) {
        null_count++;
        (void)it;
    }
    CHECK(null_count == 0);

    arr_free(arr);
    SUITE_END();
}

/* --- works with non-int types ----------------------------------------- */
static void test_types(void)
{
    SUITE_BEGIN("non-int element types");

    /* double */
    double *da = NULL;
    arr_push(da, 1.5);
    arr_push(da, 2.5);
    CHECK(arr_len(da) == 2);
    CHECK(da[0] == 1.5);
    CHECK(da[1] == 2.5);
    arr_free(da);

    /* pointers */
    const char **sa = NULL;
    arr_push(sa, "hello");
    arr_push(sa, "world");
    CHECK(arr_len(sa) == 2);
    CHECK(strcmp(sa[0], "hello") == 0);
    CHECK(strcmp(sa[1], "world") == 0);
    arr_free(sa);

    /* struct */
    typedef struct { int x, y; } Point;
    Point *pts = NULL;
    arr_push(pts, ((Point){1, 2}));
    arr_push(pts, ((Point){3, 4}));
    CHECK(arr_len(pts) == 2);
    CHECK(pts[0].x == 1 && pts[0].y == 2);
    CHECK(pts[1].x == 3 && pts[1].y == 4);
    arr_free(pts);

    SUITE_END();
}

/* --- stress: many pushes force multiple reallocations ----------------- */
static void test_stress(void)
{
    SUITE_BEGIN("stress (10000 pushes)");

    int *arr = NULL;
    for (int i = 0; i < 10000; i++)
        arr_push(arr, i);

    CHECK(arr_len(arr) == 10000);

    bool ok = true;
    for (int i = 0; i < 10000; i++)
        if (arr[i] != i) { ok = false; break; }
    CHECK(ok);

    arr_free(arr);
    SUITE_END();
}

/* -----------------------------------------------------------------------
 * main
 * ----------------------------------------------------------------------- */
int main(void)
{
    printf("=== array tests ===\n\n");

    test_null_state();
    test_push();
    test_pop();
    test_clear();
    test_reserve();
    test_first_last();
    test_remove_swap();
    test_insert();
    test_pushn();
    test_copy();
    test_foreach();
    test_types();
    test_stress();

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
