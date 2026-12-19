#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "prefix_cache.h"

#define REQUEST_INITIAL_CAP 16
static size_t next_pow2(size_t x) {
    size_t p = 1;
    while (p < x) p <<= 1;
    return p;
}

static size_t bucket_of(const hash_table_t *t, uint64_t h){
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return (size_t)h & (t->n_buckets - 1);
}

int cache_init(prefix_cache_t *c, size_t capacity, oversize_policy_t oversize){
    c -> capacity = capacity;
    c -> oversize = oversize;

    c->lru.head = NULL;
    c->lru.tail = NULL;
    c->lru.size = 0;
    
    if (ht_init(&c->table, next_pow2(c->capacity * 2)) != 0)
        return -1;
    
    memset(&c->stats, 0, sizeof(c->stats));

    return 0;
}


void  cache_free(prefix_cache_t *c){
    ht_free(&c -> table);
    
    node_t * n = c->lru.head;
    while(n != NULL){
        node_t * next = n->lru_next;
        free(n);
        n = next;
    }

    c->lru.head = NULL;
    c->lru.tail = NULL;
    c->lru.size = 0;
}


void cache_print_stats(const prefix_cache_t *c, FILE *out){
    const cache_stats_t *s = &c->stats;
    fprintf(out, "capacity:             %zu blocks (%zu in use)\n", c->capacity, c->lru.size);
    fprintf(out, "oversize policy:      %s\n",
            c->oversize == OVERSIZE_SKIP_INSERT ? "skip" : "partial");
    fprintf(out, "requests:             %llu\n", (unsigned long long)s->n_requests);
    fprintf(out, "block hit ratio:      %.4f  (%llu / %llu)\n",
            s->n_blocks ? (double)s->n_hit_blocks / (double)s->n_blocks : 0.0,
            (unsigned long long)s->n_hit_blocks, (unsigned long long)s->n_blocks);
    fprintf(out, "compute saving ratio: %.4f  (%.0f / %.0f)\n",
            s->cost_total > 0 ? s->cost_saved / s->cost_total : 0.0,
            s->cost_saved, s->cost_total);
    fprintf(out, "evictions:            %llu\n", (unsigned long long)s->n_evictions);
    fprintf(out, "oversize requests:    %llu\n", (unsigned long long)s->n_oversize);
}


static void evict(prefix_cache_t *c, node_t *v){
    lru_remove(&c->lru, v);
    ht_remove(&c->table, v);
    if (v->parent != NULL)
        v->parent->n_children--;
    free(v);
    c->stats.n_evictions++;
}


request_result_t cache_serve(prefix_cache_t *c, const request_t *req){
    request_result_t r = {0};
    r.n_blocks = req->n_blocks;
    size_t  hits = 0;

    node_t *last = NULL;
    for (size_t i = 0; i < req->n_blocks; i++) {
        node_t *n = ht_lookup(&c->table, req->hashes[i]);
        if (n == NULL)
            break;              /* first miss: stop matching, keep going below */
        last = n;
        hits++;
    }
    size_t n_pinned = 0;
    for (node_t *n = last; n != NULL; n = n->parent) {
        n->pinned = 1;
        lru_move_to_front(&c->lru, n);
        n_pinned++;
    }

    size_t new_blocks = req->n_blocks - hits;
    size_t room = c->capacity - n_pinned;

    if (new_blocks > room) {
        c->stats.n_oversize++;
        new_blocks = c->oversize == OVERSIZE_INSERT_PARTIAL ? room : 0;
    }

    while (c->lru.size + new_blocks > c->capacity) {
        node_t *v = c->lru.tail;
        if (v->pinned)
            break;
        evict(c, v);
        r.n_evicted++;
    }

    /* Phase 4: insert the new blocks */
    node_t *parent = last;                      /* first new block hangs off the deepest match */
    for (size_t i = hits; i < hits + new_blocks; i++) {
        node_t *n = calloc(1, sizeof(node_t));  /* zeroed: pointers NULL, counts 0 */
        if (n == NULL)
            break;                              /* out of memory: stop inserting */

        n->hash   = req->hashes[i];
        n->parent = parent;
        if (parent != NULL)
            parent->n_children++;

        ht_insert(&c->table, n);
        lru_push_front(&c->lru, n);
        r.n_inserted++;

        parent = n;                             /* next block hangs off this one */
    }

    /* touch the whole chain deepest first, so the root ends at the head */
    for (node_t *n = parent; n != NULL; n = n->parent) {
        lru_move_to_front(&c->lru, n);
        n->pinned = 0;
    }

    for (size_t i = 0; i < req->n_blocks; i++) {
        double cost = block_cost(i + 1);
        r.cost_total += cost;
        if (i < hits)
            r.cost_saved += cost;
    }

    r.n_hits = hits;              
    
    c->stats.n_requests++;
    c->stats.n_blocks     += r.n_blocks;
    c->stats.n_hit_blocks += r.n_hits;
    c->stats.cost_total   += r.cost_total;
    c->stats.cost_saved   += r.cost_saved;
    
    return r;
    
}


int ht_init(hash_table_t *t, size_t n_buckets){
    t->buckets = calloc(n_buckets, sizeof(node_t *));
    if (t->buckets == NULL)
        return -1;
    t->n_buckets = n_buckets;
    t->n_items = 0;

    return 0;
}

void ht_free(hash_table_t *t) {
    free(t->buckets);
    t->buckets   = NULL;
    t->n_buckets = 0;
    t->n_items   = 0;
}

node_t *ht_lookup(const hash_table_t *t, uint64_t hash) {
    size_t idx = bucket_of(t, hash);

    for (node_t *n = t->buckets[idx]; n != NULL; n = n->ht_next) {
        if (n->hash == hash)
            return n;
    }
    return NULL;
}

void ht_insert(hash_table_t *t, node_t *n) {
    size_t idx = bucket_of(t, n->hash);

    n->ht_next = t->buckets[idx];  
    t->buckets[idx] = n;            
    t->n_items++;
}

void ht_remove(hash_table_t *t, node_t *n) {
    size_t idx = bucket_of(t, n->hash);

    node_t *prev = NULL;
    node_t *cur  = t->buckets[idx];
    while (cur != NULL && cur != n) {
        prev = cur;
        cur  = cur->ht_next;
    }
    if (cur == NULL)
        return;                         /* not in the table */

    if (prev == NULL)
        t->buckets[idx] = cur->ht_next; /* n was first in the chain */
    else
        prev->ht_next = cur->ht_next;   /* n was in the middle or at the end */

    n->ht_next = NULL;
    t->n_items--;
}


void lru_push_front(lru_list_t *l, node_t *n){
    n->lru_prev = NULL;
    n->lru_next = l->head;

    if (l->head != NULL)
        l->head->lru_prev = n;
    else
        l->tail = n;

    l->head = n;
    l->size++;
}
void lru_remove(lru_list_t *l, node_t *n){
    node_t *prev = n->lru_prev;
    node_t *next = n->lru_next;

    if (prev != NULL)
        prev->lru_next = next;
    else
        l -> head = next;

    if (next != NULL)
        next->lru_prev = prev;
    else
        l->tail = prev;

    n->lru_next = NULL;
    n->lru_prev = NULL;
    l->size--;
}
void  lru_move_to_front(lru_list_t *l, node_t *n){
    if (l->head == n)
        return;
    lru_remove(l, n);
    lru_push_front(l, n);
}


int request_init(request_t *r) {
    r->hashes = malloc(REQUEST_INITIAL_CAP * sizeof *r->hashes);
    if (r->hashes == NULL)
        return -1;

    r->cap       = REQUEST_INITIAL_CAP;
    r->n_blocks  = 0;
    r->timestamp = 0.0;
    r->line      = NULL;
    r->line_cap  = 0;
    return 0;
}

void request_free(request_t *r) {
    free(r->hashes);
    free(r->line);
    r->line      = NULL;
    r->line_cap  = 0;
    r->hashes    = NULL;
    r->cap       = 0;
    r->n_blocks  = 0;
    r->timestamp = 0.0;
}

static int request_grow(request_t *r) {
    if (r->n_blocks < r->cap)
        return 0;

    size_t new_cap = r->cap ? r->cap * 2 : REQUEST_INITIAL_CAP;
    uint64_t *tmp = realloc(r->hashes, new_cap * sizeof *tmp);
    if (tmp == NULL)
        return -1;                 /* old array is still valid in r->hashes */

    r->hashes = tmp;
    r->cap    = new_cap;
    return 0;
}

int request_push(request_t *r, uint64_t hash){
    if (request_grow(r) != 0)
        return -1;
    r->hashes[r->n_blocks++] = hash;
    return 0;
}


int request_read(request_t *r, FILE *fp) {
    for(;;) {
        if(getline(&r->line, &r->line_cap, fp) == -1)
            return ferror(fp) ? -1:0;

        char *p = r->line, *end;
        r->timestamp = strtod(p, &end);

        if (end == p) {
            /* no number at all: skip blank lines, reject anything else */
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
                p++;
            if (*p == '\0')
                continue;                       /* blank line: read the next one */
            return -1;                          /* malformed line */
        }
        p = end;

        /* block hashes, until no more numbers on the line */
        r->n_blocks = 0;
        for (;;) {
            uint64_t h = strtoull(p, &end, 10);
            if (end == p)
                break;
            if (request_push(r, h) != 0)
                return -1;
            p = end;
        }

        return 1;
    }
}

