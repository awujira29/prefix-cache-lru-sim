/*
 * main.c - run a trace through the prefix-cache simulator
 *
 * Usage:  ./prefixsim <trace_file> <capacity_in_blocks> [-v] [-p]
 *         ./prefixsim [-i] [-p] [trace_file [capacity_in_blocks]]
 *   -v   print the result of every request
 *   -p   cache as much of an oversize request as fits
 *   -i   interactive shell (the default with no arguments)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "prefix_cache.h"
#include "shell.h"

#define DEFAULT_CAPACITY 16

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s <trace_file> <capacity_in_blocks> [-v] [-p]\n"
            "       %s [-i] [-p] [trace_file [capacity_in_blocks]]\n"
            "  -v   print the result of every request\n"
            "  -p   cache as much of an oversize request as fits (default: none of it)\n"
            "  -i   interactive shell (the default with no arguments)\n",
            prog, prog);
}

int main(int argc, char **argv) {
    const char *args[2];
    int n_args = 0;
    int verbose = 0, interactive = 0;
    oversize_policy_t policy = OVERSIZE_SKIP_INSERT;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0)
            verbose = 1;
        else if (strcmp(argv[i], "-p") == 0)
            policy = OVERSIZE_INSERT_PARTIAL;
        else if (strcmp(argv[i], "-i") == 0)
            interactive = 1;
        else if (strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (argv[i][0] == '-' || n_args == 2) {
            usage(argv[0]);
            return 1;
        } else
            args[n_args++] = argv[i];
    }

    size_t cap = DEFAULT_CAPACITY;
    if (n_args == 2 && parse_size(args[1], &cap) != 0) {
        fprintf(stderr, "capacity must be a positive integer, got '%s'\n", args[1]);
        return 1;
    }

    if (interactive || n_args == 0)
        return shell_run(n_args > 0 ? args[0] : NULL, cap, policy);

    if (n_args != 2) {
        usage(argv[0]);
        return 1;
    }

    const char *path = args[0];
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        perror(path);
        return 1;
    }

    prefix_cache_t cache;
    if (cache_init(&cache, cap, policy) != 0) {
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

    cache_print_stats(&cache, stdout);

    request_free(&req);
    cache_free(&cache);
    fclose(fp);
    return rc == -1 ? 1 : 0;
}
