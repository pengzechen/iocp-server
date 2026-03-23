#include "list.h"

/* -----------------------------------------------------------------------
 * list_init
 * ----------------------------------------------------------------------- */

void
list_init(list_t *list)
{
    list->first = list->last = (list_node_t *) 0;
    list->count              = 0;
}

/* -----------------------------------------------------------------------
 * list_insert_first
 *
 * Link node before the current head.
 * ----------------------------------------------------------------------- */

void
list_insert_first(list_t *list, list_node_t *node)
{
    node->next = list->first;
    node->pre  = (list_node_t *) 0;

    if (list_is_empty(list)) {
        list->last = list->first = node;
    } else {
        list->first->pre = node;
        list->first      = node;
    }

    list->count++;
}

/* -----------------------------------------------------------------------
 * list_insert_last
 *
 * Link node after the current tail.
 * ----------------------------------------------------------------------- */

void
list_insert_last(list_t *list, list_node_t *node)
{
    node->pre  = list->last;
    node->next = (list_node_t *) 0;

    if (list_is_empty(list)) {
        list->first = list->last = node;
    } else {
        list->last->next = node;
        list->last       = node;
    }

    list->count++;
}

/* -----------------------------------------------------------------------
 * list_delete_first
 *
 * Removes and returns the head node.
 * Returns NULL when the list is empty.
 * ----------------------------------------------------------------------- */

list_node_t *
list_delete_first(list_t *list)
{
    if (list_is_empty(list)) {
        return (list_node_t *) 0;
    }

    list_node_t *removed = list->first;
    list->first          = removed->next;

    if (list->first == (list_node_t *) 0) {
        /* list became empty */
        list->last = (list_node_t *) 0;
    } else {
        list->first->pre = (list_node_t *) 0;
    }

    removed->pre = removed->next = (list_node_t *) 0;
    list->count--;

    return removed;
}

/* -----------------------------------------------------------------------
 * list_delete
 *
 * Unlinks an arbitrary node from anywhere in the list.
 * Returns node so callers can chain or free immediately.
 * ----------------------------------------------------------------------- */

list_node_t *
list_delete(list_t *list, list_node_t *node)
{
    if (node == list->first) {
        list->first = node->next;
    }
    if (node == list->last) {
        list->last = node->pre;
    }

    if (node->pre) {
        node->pre->next = node->next;
    }
    if (node->next) {
        node->next->pre = node->pre;
    }

    node->pre = node->next = (list_node_t *) 0;
    list->count--;

    return node;
}
