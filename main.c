/*
 * main.c - run a trace through the prefix-cache simulator
 *
 * Usage:  ./prefixsim <trace_file> <capacity_in_blocks> [-v]
 *   -v   print the result of every request
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "prefix_cache.h"

static void usage(const char *prog) {
    fprintf(stderr, "usage: %s <trace_file> <capacity_in_blocks> [-v]\n", prog);
}

int main(int argc, char **argv) {
    if (argc < 3 || argc > 4) {
        usage(argv[0]);
        return 1;
    }

    const char *path = argv[1];

    char *end;
    unsigned long long cap = strtoull(argv[2], &end, 10);
    if (*end != '\0' || cap == 0) {
        fprintf(stderr, "capacity must be a positive integer, got '%s'\n", argv[2]);
        return 1;
    }

    int verbose = (argc == 4 && strcmp(argv[3], "-v") == 0);

    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        perror(path);
        return 1;
    }

    prefix_cache_t cache;
    if (cache_init(&cache, (size_t)cap, OVERSIZE_SKIP_INSERT) != 0) {
        fprintf(stderr, "cache_init failed\n");
        fclose(fp);
        return 1;
    }

    request_t req;
    if (request_init(&req) != 0) {
        fprintf(stderr, "request_init failed\n");
        cache_free(&cache);
        fclose(fp);
        return 1;
    }

    int rc;
    while ((rc = request_read(&req, fp)) == 1) {
        request_result_t r = cache_serve(&cache, &req);
        if (verbose)
            printf("req %llu: %zu/%zu blocks hit, %.0f/%.0f cost saved\n",
                   (unsigned long long)cache.stats.n_requests - 1,
                   r.n_hits, r.n_blocks, r.cost_saved, r.cost_total);
    }
    if (rc == -1)
        fprintf(stderr, "warning: stopped at a bad line or read error\n");

    const cache_stats_t *s = &cache.stats;
    printf("capacity:            %llu blocks\n", cap);
    printf("requests:            %llu\n", (unsigned long long)s->n_requests);
    printf("block hit ratio:     %.4f  (%llu / %llu)\n",
           s->n_blocks ? (double)s->n_hit_blocks / (double)s->n_blocks : 0.0,
           (unsigned long long)s->n_hit_blocks, (unsigned long long)s->n_blocks);
    printf("compute saving ratio: %.4f  (%.0f / %.0f)\n",
           s->cost_total > 0 ? s->cost_saved / s->cost_total : 0.0,
           s->cost_saved, s->cost_total);
    printf("evictions:           %llu\n", (unsigned long long)s->n_evictions);
    printf("oversize requests:   %llu\n", (unsigned long long)s->n_oversize);

    request_free(&req);
    cache_free(&cache);
    fclose(fp);
    return rc == -1 ? 1 : 0;
}