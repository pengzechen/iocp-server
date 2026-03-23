/*
 * test_list.c  —  unit tests for the intrusive doubly-linked list
 *
 * Build:
 *   gcc -std=c11 -Wall -Wextra -g -o test_list list.c test_list.c
 * Run:
 *   ./test_list
 */

#include "list.h"

#include <stdio.h>
#include <stddef.h>

/* -----------------------------------------------------------------------
 * Minimal test framework (same style as test_array.c)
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
 * Helper: a simple integer item with an embedded list node
 * ----------------------------------------------------------------------- */

typedef struct {
    int          value;
    list_node_t  node;
} item_t;

/** Build an item on the stack and return a pointer to its embedded node. */
static list_node_t *item_node(item_t *it, int v)
{
    it->value = v;
    list_node_init(&it->node);
    return &it->node;
}

/** Recover the item from a node pointer (NULL-safe). */
static item_t *to_item(list_node_t *n)
{
    return list_node_parent(n, item_t, node);
}

/* -----------------------------------------------------------------------
 * Test suites
 * ----------------------------------------------------------------------- */

/* --- list_init / empty state ------------------------------------------ */
static void test_init(void)
{
    SUITE_BEGIN("list_init / empty state");

    list_t list;
    list_init(&list);

    CHECK(list_is_empty(&list));
    CHECK(list_count(&list) == 0);
    CHECK(list_first(&list) == NULL);
    CHECK(list_last(&list)  == NULL);

    SUITE_END();
}

/* --- list_node_init ---------------------------------------------------- */
static void test_node_init(void)
{
    SUITE_BEGIN("list_node_init");

    list_node_t node;
    list_node_init(&node);

    CHECK(list_node_pre(&node)  == NULL);
    CHECK(list_node_next(&node) == NULL);

    SUITE_END();
}

/* --- list_insert_first ------------------------------------------------- */
static void test_insert_first(void)
{
    SUITE_BEGIN("list_insert_first");

    list_t  list;
    item_t  a, b, c;
    list_init(&list);

    list_insert_first(&list, item_node(&a, 1));
    CHECK(list_count(&list)  == 1);
    CHECK(to_item(list_first(&list))->value == 1);
    CHECK(to_item(list_last(&list))->value  == 1);
    CHECK(list_first(&list)->pre  == NULL);
    CHECK(list_first(&list)->next == NULL);

    list_insert_first(&list, item_node(&b, 2));
    CHECK(list_count(&list)  == 2);
    CHECK(to_item(list_first(&list))->value == 2);
    CHECK(to_item(list_last(&list))->value  == 1);
    CHECK(list_first(&list)->pre  == NULL);
    CHECK(list_last(&list)->next  == NULL);

    list_insert_first(&list, item_node(&c, 3));
    CHECK(list_count(&list)  == 3);
    CHECK(to_item(list_first(&list))->value == 3);
    CHECK(to_item(list_last(&list))->value  == 1);

    /* walk forward: 3 -> 2 -> 1 */
    list_node_t *n = list_first(&list);
    CHECK(to_item(n)->value == 3); n = list_node_next(n);
    CHECK(to_item(n)->value == 2); n = list_node_next(n);
    CHECK(to_item(n)->value == 1); n = list_node_next(n);
    CHECK(n == NULL);

    SUITE_END();
}

/* --- list_insert_last -------------------------------------------------- */
static void test_insert_last(void)
{
    SUITE_BEGIN("list_insert_last");

    list_t  list;
    item_t  a, b, c;
    list_init(&list);

    list_insert_last(&list, item_node(&a, 10));
    CHECK(list_count(&list)  == 1);
    CHECK(to_item(list_first(&list))->value == 10);
    CHECK(to_item(list_last(&list))->value  == 10);

    list_insert_last(&list, item_node(&b, 20));
    list_insert_last(&list, item_node(&c, 30));
    CHECK(list_count(&list)  == 3);
    CHECK(to_item(list_first(&list))->value == 10);
    CHECK(to_item(list_last(&list))->value  == 30);

    /* walk backward: 30 -> 20 -> 10 */
    list_node_t *n = list_last(&list);
    CHECK(to_item(n)->value == 30); n = list_node_pre(n);
    CHECK(to_item(n)->value == 20); n = list_node_pre(n);
    CHECK(to_item(n)->value == 10); n = list_node_pre(n);
    CHECK(n == NULL);

    SUITE_END();
}

/* --- list_delete_first ------------------------------------------------- */
static void test_delete_first(void)
{
    SUITE_BEGIN("list_delete_first");

    list_t  list;
    item_t  a, b, c;
    list_init(&list);

    /* delete from empty list */
    CHECK(list_delete_first(&list) == NULL);

    list_insert_last(&list, item_node(&a, 1));
    list_insert_last(&list, item_node(&b, 2));
    list_insert_last(&list, item_node(&c, 3));

    list_node_t *removed = list_delete_first(&list);
    CHECK(to_item(removed)->value   == 1);
    CHECK(removed->pre  == NULL);
    CHECK(removed->next == NULL);
    CHECK(list_count(&list) == 2);
    CHECK(to_item(list_first(&list))->value == 2);
    CHECK(list_first(&list)->pre == NULL);

    list_delete_first(&list);
    CHECK(list_count(&list) == 1);
    CHECK(to_item(list_first(&list))->value == 3);
    CHECK(list_first(&list) == list_last(&list));

    list_delete_first(&list);
    CHECK(list_is_empty(&list));
    CHECK(list_first(&list) == NULL);
    CHECK(list_last(&list)  == NULL);

    /* delete from (now) empty list again */
    CHECK(list_delete_first(&list) == NULL);

    SUITE_END();
}

/* --- list_delete (arbitrary node) ------------------------------------- */
static void test_delete(void)
{
    SUITE_BEGIN("list_delete arbitrary node");

    list_t  list;
    item_t  a, b, c;
    list_init(&list);

    list_insert_last(&list, item_node(&a, 1));
    list_insert_last(&list, item_node(&b, 2));
    list_insert_last(&list, item_node(&c, 3));

    /* delete middle node */
    list_node_t *removed = list_delete(&list, &b.node);
    CHECK(to_item(removed)->value == 2);
    CHECK(removed->pre  == NULL);
    CHECK(removed->next == NULL);
    CHECK(list_count(&list) == 2);
    CHECK(to_item(list_first(&list))->value == 1);
    CHECK(to_item(list_last(&list))->value  == 3);
    CHECK(list_first(&list)->next == list_last(&list));
    CHECK(list_last(&list)->pre   == list_first(&list));

    /* delete tail */
    list_delete(&list, &c.node);
    CHECK(list_count(&list) == 1);
    CHECK(to_item(list_last(&list))->value == 1);
    CHECK(list_last(&list)->next == NULL);

    /* delete head (only node) */
    list_delete(&list, &a.node);
    CHECK(list_is_empty(&list));
    CHECK(list_first(&list) == NULL);
    CHECK(list_last(&list)  == NULL);

    SUITE_END();
}

/* --- list_node_parent macro ------------------------------------------- */
static void test_node_parent(void)
{
    SUITE_BEGIN("list_node_parent macro");

    item_t a;
    a.value = 42;
    list_node_init(&a.node);

    item_t *recovered = list_node_parent(&a.node, item_t, node);
    CHECK(recovered == &a);
    CHECK(recovered->value == 42);

    /* NULL node -> NULL parent */
    CHECK(list_node_parent((list_node_t *) 0, item_t, node) == NULL);

    SUITE_END();
}

/* --- mixed insert/delete stress --------------------------------------- */
static void test_mixed(void)
{
    SUITE_BEGIN("mixed insert / delete");

    list_t  list;
    item_t  items[5];
    list_init(&list);

    for (int i = 0; i < 5; i++) {
        list_insert_last(&list, item_node(&items[i], i));
    }
    CHECK(list_count(&list) == 5);

    /* delete all odd-valued nodes */
    list_node_t *n = list_first(&list);
    while (n) {
        list_node_t *next = list_node_next(n);
        if (to_item(n)->value % 2 != 0) {
            list_delete(&list, n);
        }
        n = next;
    }
    CHECK(list_count(&list) == 3);  /* 0, 2, 4 remain */

    /* verify order */
    n = list_first(&list);
    CHECK(to_item(n)->value == 0); n = list_node_next(n);
    CHECK(to_item(n)->value == 2); n = list_node_next(n);
    CHECK(to_item(n)->value == 4); n = list_node_next(n);
    CHECK(n == NULL);

    SUITE_END();
}

/* -----------------------------------------------------------------------
 * main
 * ----------------------------------------------------------------------- */

int main(void)
{
    test_init();
    test_node_init();
    test_insert_first();
    test_insert_last();
    test_delete_first();
    test_delete();
    test_node_parent();
    test_mixed();

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
