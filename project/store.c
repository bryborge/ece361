/**
 * @file  store.c
 * @brief The record store, implemented as a binary search tree.
 */
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "store.h"

struct node {
    record_t *records;          /* The array, oldest first */
    size_t count;               /* The number of records in use */
    size_t capacity;            /* The number of records there is room for */
    struct node *left;          /* Keys smaller than this node's key */
    struct node *right;         /* Keys larger than this node's key */
};

struct store {
    struct node *root;          /* Pointer to the root node in the store */
};

/* Helper Declarations ----------------------------------------------------- */

static size_t count_subtree(const struct node *node);

static void free_subtree(struct node *node);

static size_t height_subtree(const struct node *node);

static struct node *insert_subtree(
    struct node *node,
    const record_t *record,
    int *rc
);

static void walk_subtree(
    const struct node *node,
    void (*visit)(const record_t *record, void *context),
    void *context
);

/* Public Functions -------------------------------------------------------- */

store_t *store_create(void) {
    store_t *store = malloc(sizeof *store);
    if (store == NULL) return NULL;

    store->root = NULL;

    return store;
}

int store_insert(store_t *store, const record_t *record) {
    assert(store != NULL);
    assert(record != NULL);

    int rc;
    store->root = insert_subtree(store->root, record, &rc);

    return rc;
}

int store_find(
    const store_t *store, const record_t *key,
    const record_t **records, size_t *count
) {
    assert(store != NULL);
    assert(key != NULL);
    assert(records != NULL);
    assert(count != NULL);

    const struct node *node = store->root;

    while (node != NULL) {
        const int order = record_compare(key, &node->records[0]);

        if (order < 0) {
            node = node->left;
        } else if (order > 0) {
            node = node->right;
        } else {
            *records = node->records;
            *count = node->count;
            return 0;
        }
    }

    return 1;
}

int record_compare(const record_t *a, const record_t *b) {
    assert(a != NULL);
    assert(b != NULL);

    const float key_a = floorf(a->reading.temp_c * 2.0f);
    const float key_b = floorf(b->reading.temp_c * 2.0f);

    if (key_a < key_b) return -1;
    if (key_a > key_b) return 1;

    return 0;
}

size_t store_count(const store_t *store) {
    assert(store != NULL);

    return count_subtree(store->root);
}

size_t store_height(const store_t *store) {
    assert(store != NULL);

    return height_subtree(store->root);
}

void store_walk(
    const store_t *store,
    void (*visit)(const record_t *record, void *context),
    void *context
) {
    assert(store != NULL);
    assert(visit != NULL);

    walk_subtree(store->root, visit, context);
}

void store_destroy(store_t *store) {
    if (store == NULL) return;
    if (store->root != NULL) free_subtree(store->root);

    free(store);
}

/* Helper Functions -------------------------------------------------------- */

/**
 * Recursively count the records in the subtree, rooted at the given node.
 * An empty subtree (NULL) counts as 0.
 *
 * @param node The root node to generate a count from.
 *
 * @return The number of records in the subtree, counting every record with a
 *         duplicate key, or 0 if node is NULL.
 */
static size_t count_subtree(const struct node *node) {
    if (node == NULL) return 0;

    return node->count
         + count_subtree(node->left)
         + count_subtree(node->right);
}

/**
 * Recursively free every node in the subtree rooted at the given node, along
 * with each node's records. Asserts that node is not NULL.
 *
 * @param node The root node to free.
 */
static void free_subtree(struct node *node) {
    assert(node != NULL);

    if (node->left != NULL) free_subtree(node->left);
    if (node->right != NULL) free_subtree(node->right);

    free(node->records);
    free(node);
}

/**
 * Recursively count the nodes along the longest path down from the given node.
 * An empty subtree (NULL) has a height of 0.
 *
 * @param node The root node to count the height from.
 *
 * @return The height of the subtree from root node.
 */
static size_t height_subtree(const struct node *node) {
    if (node == NULL) return 0;

    const size_t left = height_subtree(node->left);
    const size_t right = height_subtree(node->right);

    return 1 + (left > right ? left : right);
}

/**
 * Insert a copy of record into the subtree rooted at the given node, and
 * return the subtree's root. Adds a new node if the subtree was empty. Sets
 * *rc to 0 on success, or 1 if memory could not be allocated, in which case
 * the subtree is unchanged.
 *
 * @param node   The node to insert record into.
 * @param record The record to insert.
 * @param rc     The return code.
 *
 * @return The subtree's root node.
 */
static struct node *insert_subtree(
    struct node *node, const record_t *record, int *rc
) {
    /* New node? Create it and store its record. */
    if (node == NULL) {
        struct node *new_node = malloc(sizeof *new_node);
        if (new_node == NULL) {
            *rc = 1;
            return NULL;
        }

        new_node->records = malloc(sizeof *new_node->records);
        if (new_node->records == NULL) {
            free(new_node);
            *rc = 1;
            return NULL;
        }

        new_node->records[0] = *record;
        new_node->count = 1;
        new_node->capacity = 1;
        new_node->left = NULL;
        new_node->right = NULL;

        *rc = 0;
        return new_node;
    }

    /* Not new node. Figure out if it goes left, right, or into this node. */
    const int order = record_compare(record, &node->records[0]);
    if (order < 0) {
        node->left = insert_subtree(node->left, record, rc);
        return node;
    }
    if (order > 0) {
        node->right = insert_subtree(node->right, record, rc);
        return node;
    }

    /* At capacity on this node? Double the memory allocated for it. */
    if (node->count == node->capacity) {
        if (node->capacity > SIZE_MAX / 2 / sizeof *node->records) {
            *rc = 1;
            return node;
        }

        const size_t capacity = node->capacity * 2;
        record_t *records = realloc(node->records, capacity * sizeof *records);
        if (records == NULL) {
            *rc = 1;
            return node;
        }

        node->records = records;
        node->capacity = capacity;
    }

    /* Store the record in the node. */
    node->records[node->count] = *record;
    node->count++;

    *rc = 0;
    return node;
}

/**
 * Recursively visit every record in the subtree rooted at node, in key order.
 * Records with the same key are visited in the order they were inserted.
 *
 * @param node    The root node of the tree we want to walk.
 * @param visit   Called once for each record, with the record and context.
 * @param context Passed to every call of visit. May be NULL.
 */
static void walk_subtree(
    const struct node *node,
    void (*visit)(const record_t *record, void *context),
    void *context
) {
    if (node == NULL) return;

    walk_subtree(node->left, visit, context);

    for (size_t i = 0; i < node->count; i++) {
        visit(&node->records[i], context);
    }

    walk_subtree(node->right, visit, context);
}
