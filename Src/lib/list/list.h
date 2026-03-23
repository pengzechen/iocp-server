#ifndef LIST_H
#define LIST_H

/*
 * list.h  —  intrusive doubly-linked list
 *
 * Usage:
 *   Embed a list_node_t inside your struct, then use list_node_parent()
 *   to recover the enclosing struct pointer from a node pointer.
 *
 *   typedef struct {
 *       int          value;
 *       list_node_t  node;
 *   } item_t;
 *
 *   list_t  list;
 *   item_t  a = { .value = 1 };
 *
 *   list_init(&list);
 *   list_insert_last(&list, &a.node);
 *
 *   list_node_t *n = list_first(&list);
 *   item_t *it = list_node_parent(n, item_t, node);
 */

#include <stdint.h>

/* -----------------------------------------------------------------------
 * Core types
 * ----------------------------------------------------------------------- */

typedef struct _list_node_t
{
    struct _list_node_t *pre;
    struct _list_node_t *next;
} list_node_t;

typedef struct _list_t
{
    list_node_t *first;
    list_node_t *last;
    int32_t      count;
} list_t;

/* -----------------------------------------------------------------------
 * Inline accessors
 * ----------------------------------------------------------------------- */

static inline void
list_node_init(list_node_t *node)
{
    node->pre = node->next = (list_node_t *) 0;
}

static inline list_node_t *
list_node_pre(list_node_t *node)
{
    return node->pre;
}

static inline list_node_t *
list_node_next(list_node_t *node)
{
    return node->next;
}

static inline int32_t
list_is_empty(list_t *list)
{
    return list->count == 0;
}

static inline int32_t
list_count(list_t *list)
{
    return list->count;
}

static inline list_node_t *
list_first(list_t *list)
{
    return list->first;
}

static inline list_node_t *
list_last(list_t *list)
{
    return list->last;
}

/* -----------------------------------------------------------------------
 * Parent-recovery macros
 *
 *   offset_in_parent(parent_type, node_name)
 *       Byte offset of the node_name field within parent_type.
 *
 *   parent_addr(node, parent_type, node_name)
 *       Raw address of the parent struct given a node pointer.
 *
 *   list_node_parent(node, parent_type, node_name)
 *       Cast-safe: returns (parent_type*)ptr, or NULL when node is NULL.
 * ----------------------------------------------------------------------- */

#define offset_in_parent(parent_type, node_name) \
    ((uintptr_t) &(((parent_type *) 0)->node_name))

#define parent_addr(node, parent_type, node_name) \
    ((uintptr_t)(node) - offset_in_parent(parent_type, node_name))

#define list_node_parent(node, parent_type, node_name) \
    ((parent_type *) ((node) ? parent_addr(node, parent_type, node_name) : 0))

/* -----------------------------------------------------------------------
 * Function declarations
 * ----------------------------------------------------------------------- */

/** Initialise an empty list. */
void list_init(list_t *list);

/** Insert node at the front of the list. */
void list_insert_first(list_t *list, list_node_t *node);

/** Insert node at the back of the list. */
void list_insert_last(list_t *list, list_node_t *node);

/**
 * Remove and return the first node, or NULL if the list is empty.
 * The returned node's pre/next fields are zeroed.
 */
list_node_t *list_delete_first(list_t *list);

/**
 * Remove the given node from the list.
 * The node's pre/next fields are zeroed.
 * Returns node.
 */
list_node_t *list_delete(list_t *list, list_node_t *node);

#endif /* LIST_H */
