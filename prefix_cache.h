/*
 * prefix_cache.h - data structures for a KV-block prefix-cache simulator
 *
 * Model:
 *   - Each request is a chain of block hashes, in order from the start of the
 *     conversation. A block's hash covers its parent's hash, so one hash
 *     identifies exactly one position in one history: the blocks form a tree.
 *   - Hits must be a contiguous run from the start of the chain.
 *   - Only leaves (blocks with no cached children) may be evicted.
 *     Touching blocks deepest-first keeps the LRU tail a leaf automatically.
 *   - The blocks of the request being served are pinned while making room.
 *   - Compute model: a block at position p (1-based) in its request costs p.
 */
#ifndef PREFIX_CACHE_H
#define PREFIX_CACHE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* One cached KV block (a node in the prefix tree)                     */
/* ------------------------------------------------------------------ */
typedef struct node {
    uint64_t     hash;          /* block hash (includes parent's hash)     */
    struct node *parent;        /* previous block in the chain; NULL = root */
    int          n_children;    /* cached blocks directly after this one    */
    int          pinned;        /* 1 while the current request uses it      */

    struct node *lru_prev;      /* toward the head (more recently used)     */
    struct node *lru_next;      /* toward the tail (less recently used)     */

    struct node *ht_next;       /* next node in the same hash-table bucket  */
} node_t;

/* ------------------------------------------------------------------ */
/* Hash table: hash -> node (separate chaining, intrusive via ht_next) */
/* ------------------------------------------------------------------ */
typedef struct {
    node_t **buckets;
    size_t   n_buckets;         /* keep a power of two for cheap masking    */
    size_t   n_items;
} hash_table_t;

/* ------------------------------------------------------------------ */
/* LRU list: head = most recently used, tail = eviction candidate      */
/* ------------------------------------------------------------------ */
typedef struct {
    node_t *head;
    node_t *tail;
    size_t  size;
} lru_list_t;

/* ------------------------------------------------------------------ */
/* What to do when a request needs more blocks than the cache can free */
/* (i.e. eviction reaches a pinned block)                              */
/* ------------------------------------------------------------------ */
typedef enum {
    OVERSIZE_SKIP_INSERT,       /* serve it, but cache none of its new blocks */
    OVERSIZE_INSERT_PARTIAL     /* cache as many new blocks as fit, in order  */
} oversize_policy_t;

/* ------------------------------------------------------------------ */
/* Running statistics                                                  */
/* ------------------------------------------------------------------ */
typedef struct {
    uint64_t n_requests;
    uint64_t n_blocks;          /* total blocks requested                   */
    uint64_t n_hit_blocks;      /* blocks served from the cache             */
    uint64_t n_evictions;
    uint64_t n_oversize;        /* requests that hit a pinned block         */

    double   cost_total;        /* sum over all blocks of cost(position)    */
    double   cost_saved;        /* sum over hit blocks of cost(position)    */
} cache_stats_t;

/* ------------------------------------------------------------------ */
/* The cache                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    size_t            capacity;   /* max cached blocks                      */
    hash_table_t      table;
    lru_list_t        lru;
    oversize_policy_t oversize;
    cache_stats_t     stats;
} prefix_cache_t;

/* ------------------------------------------------------------------ */
/* One request read from a trace line: "timestamp h0 h1 h2 ..."        */
/* ------------------------------------------------------------------ */
typedef struct {
    double    timestamp;
    uint64_t *hashes;           /* hashes[0] = first block of the chain     */
    size_t    n_blocks;
    size_t    cap;              /* allocated length of hashes (for reuse)   */
    char     *line;
    size_t    line_cap;
} request_t;

/* Result of serving one request (handy for printing and testing) */
typedef struct {
    size_t n_blocks;
    size_t n_hits;              /* length of the contiguous hit run         */
    size_t n_inserted;
    size_t n_evicted;
    double cost_total;
    double cost_saved;
} request_result_t;

/* ------------------------------------------------------------------ */
/* Function prototypes (implement these in prefix_cache.c)             */
/* ------------------------------------------------------------------ */

/* Cache lifecycle */
int    cache_init(prefix_cache_t *c, size_t capacity, oversize_policy_t oversize);
void   cache_free(prefix_cache_t *c);
void   cache_print_stats(const prefix_cache_t *c, FILE *out);

/* Serve one request: match, pin + touch, make room, insert, unpin. */
request_result_t cache_serve(prefix_cache_t *c, const request_t *req);

/* Hash table */
int     ht_init(hash_table_t *t, size_t n_buckets);
void    ht_free(hash_table_t *t);
node_t *ht_lookup(const hash_table_t *t, uint64_t hash);
void    ht_insert(hash_table_t *t, node_t *n);
void    ht_remove(hash_table_t *t, node_t *n);

/* LRU list */
void    lru_push_front(lru_list_t *l, node_t *n);
void    lru_remove(lru_list_t *l, node_t *n);
void    lru_move_to_front(lru_list_t *l, node_t *n);

/* Cost model: compute cost of a block at 1-based position p */
static inline double block_cost(size_t position) { return (double)position; }

/* Trace reading */
int    request_init(request_t *r);
void   request_free(request_t *r);
int    request_push(request_t *r, uint64_t hash);
/* Reads the next line; returns 1 on success, 0 at end of file, -1 on error. */
int    request_read(request_t *r, FILE *fp);

#endif /* PREFIX_CACHE_H */