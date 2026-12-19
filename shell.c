#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "prefix_cache.h"
#include "shell.h"

#define STRIP_WIDTH 32
#define BAR_WIDTH   20
#define LIST_LIMIT  24
#define TREE_LIMIT  2000
#define RUN_MAX     6
#define RUN_HEAD    4

#define BOLD   "\033[1m"
#define DIM    "\033[2m"
#define RED    "\033[31m"
#define GREEN  "\033[32m"
#define YELLOW "\033[33m"
#define CYAN   "\033[36m"
#define RESET  "\033[0m"

typedef struct {
    prefix_cache_t cache;
    request_t      req;
    char          *path;
    FILE          *fp;
    size_t         n_total;
    size_t         pos;
    size_t         repeat;
    int            interactive;
} shell_t;

typedef struct {
    const char *name;
    const char *args;
    const char *help;
    int       (*fn)(shell_t *s, int argc, char **argv);
} command_t;

static int use_color;

static const char *ink(const char *code){
    return use_color ? code : "";
}

static const char *policy_name(oversize_policy_t p){
    return p == OVERSIZE_SKIP_INSERT ? "skip" : "partial";
}

int parse_size(const char *s, size_t *out){
    if (*s < '0' || *s > '9')
        return -1;

    char *end;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (*end != '\0' || v == 0 || errno == ERANGE)
        return -1;

    *out = (size_t)v;
    return 0;
}

static int is_space(char ch){
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

static int tokenize(char *line, char ***argv, size_t *cap){
    int argc = 0;
    char *p = line;

    for (;;) {
        while (is_space(*p))
            p++;
        if (*p == '\0')
            break;

        char *tok = p, *out = p;
        int quoted = 0;
        while (*p != '\0' && (quoted || !is_space(*p))) {
            if (*p == '"')
                quoted = !quoted;
            else
                *out++ = *p;
            p++;
        }
        if (*p != '\0')
            p++;
        *out = '\0';

        if ((size_t)argc == *cap) {
            size_t new_cap = *cap ? *cap * 2 : 16;
            char **tmp = realloc(*argv, new_cap * sizeof *tmp);
            if (tmp == NULL)
                return -1;
            *argv = tmp;
            *cap  = new_cap;
        }
        (*argv)[argc++] = tok;
    }
    return argc;
}

static void repeat_str(const char *str, size_t n){
    for (size_t i = 0; i < n; i++)
        fputs(str, stdout);
}

static int have_trace(const shell_t *s){
    if (s->fp != NULL)
        return 1;
    printf("no trace loaded: try 'load <file>', or 'req <h0> <h1> ...' to serve one by hand\n");
    return 0;
}

static int rebuild(shell_t *s, size_t capacity, oversize_policy_t policy){
    prefix_cache_t fresh;
    if (cache_init(&fresh, capacity, policy) != 0) {
        printf("not enough memory for %zu blocks\n", capacity);
        return -1;
    }
    cache_free(&s->cache);
    s->cache = fresh;
    if (s->fp != NULL)
        rewind(s->fp);
    s->pos = 0;
    s->repeat = 0;
    return 0;
}

static int load_trace(shell_t *s, const char *path){
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        printf("%s: %s\n", path, strerror(errno));
        return -1;
    }
    char *copy = strdup(path);
    if (copy == NULL) {
        printf("out of memory\n");
        fclose(fp);
        return -1;
    }

    size_t n = 0;
    int rc;
    while ((rc = request_read(&s->req, fp)) == 1)
        n++;
    rewind(fp);

    if (s->fp != NULL)
        fclose(s->fp);
    free(s->path);
    s->fp = fp;
    s->path = copy;
    s->n_total = n;
    rebuild(s, s->cache.capacity, s->cache.oversize);

    printf("loaded %s%s%s: %zu requests\n", ink(BOLD), path, ink(RESET), n);
    if (rc == -1)
        printf("%swarning:%s the line after request %zu is malformed, the trace stops there\n",
               ink(YELLOW), ink(RESET), n);
    return 0;
}

static int serve_next(shell_t *s, request_result_t *r){
    if (s->pos >= s->n_total || request_read(&s->req, s->fp) != 1)
        return 0;
    *r = cache_serve(&s->cache, &s->req);
    s->pos++;
    return 1;
}

static size_t scale(size_t x, size_t n, size_t w){
    if (x == 0)
        return 0;
    if (x >= n)
        return w;
    size_t v = (x * w + n / 2) / n;
    if (v == 0)
        v = 1;
    if (v >= w)
        v = w - 1;
    return v;
}

static void draw_strip(const request_result_t *r){
    size_t n = r->n_blocks;
    if (n == 0)
        return;

    size_t w = n < STRIP_WIDTH ? n : STRIP_WIDTH;
    size_t a = scale(r->n_hits, n, w);
    size_t b = scale(r->n_hits + r->n_inserted, n, w);

    printf("%s", ink(GREEN));
    repeat_str("█", a);
    printf("%s", ink(YELLOW));
    repeat_str("▒", b - a);
    printf("%s", ink(RED));
    repeat_str("░", w - b);
    printf("%s", ink(RESET));
}

static void print_result(const char *label, const char *when, const request_result_t *r){
    char hit[48], saved[64], churn[48];
    snprintf(hit, sizeof hit, "%zu/%zu", r->n_hits, r->n_blocks);
    snprintf(saved, sizeof saved, "%.0f/%.0f", r->cost_saved, r->cost_total);
    snprintf(churn, sizeof churn, "+%zu -%zu", r->n_inserted, r->n_evicted);

    printf("  %s%-6s%s %s%-9s%s hit %-9s saved %-13s %-9s ",
           ink(BOLD), label, ink(RESET), ink(DIM), when, ink(RESET), hit, saved, churn);
    draw_strip(r);
    putchar('\n');
}

static void step_n(shell_t *s, size_t n){
    if (!have_trace(s))
        return;

    request_result_t r;
    for (size_t i = 0; i < n && serve_next(s, &r); i++) {
        char label[32], when[32];
        snprintf(label, sizeof label, "#%zu", s->pos - 1);
        snprintf(when, sizeof when, "t=%g", s->req.timestamp);
        print_result(label, when, &r);
    }

    if (s->pos >= s->n_total) {
        printf("  %send of trace%s\n", ink(DIM), ink(RESET));
        s->repeat = 0;
    } else
        s->repeat = n;
}

static int cmd_load(shell_t *s, int argc, char **argv){
    if (argc != 2)
        printf("usage: load <file>   (quote paths with spaces)\n");
    else
        load_trace(s, argv[1]);
    return 0;
}

static int cmd_step(shell_t *s, int argc, char **argv){
    size_t n = 1;
    if (argc > 1 && parse_size(argv[1], &n) != 0) {
        printf("usage: step [n]\n");
        return 0;
    }
    step_n(s, n);
    return 0;
}

static int cmd_run(shell_t *s, int argc, char **argv){
    (void)argc;
    (void)argv;
    if (!have_trace(s))
        return 0;

    request_result_t r;
    size_t n = 0;
    while (serve_next(s, &r))
        n++;
    printf("served %zu requests\n", n);
    cache_print_stats(&s->cache, stdout);
    return 0;
}

static int cmd_req(shell_t *s, int argc, char **argv){
    if (argc < 2) {
        printf("usage: req <h0> <h1> ...\n");
        return 0;
    }

    s->req.n_blocks = 0;
    s->req.timestamp = 0.0;
    for (int i = 1; i < argc; i++) {
        char *end;
        errno = 0;
        uint64_t h = strtoull(argv[i], &end, 10);
        if (argv[i][0] < '0' || argv[i][0] > '9' || *end != '\0' || errno == ERANGE) {
            printf("not a block hash: '%s'\n", argv[i]);
            return 0;
        }
        if (request_push(&s->req, h) != 0) {
            printf("out of memory\n");
            return 0;
        }
    }

    request_result_t r = cache_serve(&s->cache, &s->req);
    print_result("req", "", &r);
    return 0;
}

static size_t depth_of(const node_t *n){
    size_t d = 0;
    for (; n != NULL; n = n->parent)
        d++;
    return d;
}

static void print_list_row(const lru_list_t *l, size_t rank, const node_t *n){
    printf("  %s%5zu%s  %-20llu  pos %-5zu %s",
           ink(DIM), rank, ink(RESET), (unsigned long long)n->hash, depth_of(n),
           n->n_children == 0 ? "leaf" : "    ");
    if (n == l->tail)
        printf("  %s<- next out%s", ink(RED), ink(RESET));
    putchar('\n');
}

static int cmd_show(shell_t *s, int argc, char **argv){
    size_t limit = LIST_LIMIT;
    if (argc > 1 && parse_size(argv[1], &limit) != 0) {
        printf("usage: show [n]\n");
        return 0;
    }

    const lru_list_t *l = &s->cache.lru;
    printf("LRU %zu/%zu blocks, most recent first\n", l->size, s->cache.capacity);
    if (l->size == 0) {
        printf("  %s(empty)%s\n", ink(DIM), ink(RESET));
        return 0;
    }

    size_t rank = 1;
    for (const node_t *n = l->head; n != NULL; n = n->lru_next, rank++) {
        if (rank > limit && n != l->tail) {
            printf("  %s  ... %zu more%s\n", ink(DIM), l->size - limit - 1, ink(RESET));
            print_list_row(l, l->size, l->tail);
            break;
        }
        print_list_row(l, rank, n);
    }
    return 0;
}

static node_t *child_of(node_t **all, size_t n, const node_t *p){
    for (size_t i = 0; i < n; i++)
        if (all[i]->parent == p)
            return all[i];
    return NULL;
}

static node_t *print_run(node_t **all, size_t n, node_t *start, const node_t *tail){
    size_t len = 1;
    node_t *end = start;
    while (end->n_children == 1) {
        end = child_of(all, n, end);
        len++;
    }

    size_t shown = len > RUN_MAX ? RUN_HEAD : len;
    node_t *v = start;
    for (size_t i = 0; i < shown; i++) {
        printf(i ? " → %llu" : "%llu", (unsigned long long)v->hash);
        if (i + 1 < shown)
            v = child_of(all, n, v);
    }
    if (shown < len)
        printf(" → %s… %zu more …%s → %llu",
               ink(DIM), len - shown - 1, ink(RESET), (unsigned long long)end->hash);

    if (end == tail)
        printf("  %s<- next out%s", ink(RED), ink(RESET));
    putchar('\n');
    return end;
}

static void print_branch(node_t **all, size_t n, const node_t *p, const char *prefix,
                         const node_t *tail){
    size_t k = 0, seen = 0;
    for (size_t i = 0; i < n; i++)
        if (all[i]->parent == p)
            k++;

    size_t len = strlen(prefix) + 8;
    char *next = malloc(len);
    if (next == NULL)
        return;

    for (size_t i = 0; i < n; i++) {
        if (all[i]->parent != p)
            continue;
        int last = ++seen == k;
        printf("%s%s", prefix, last ? "└─ " : "├─ ");
        node_t *end = print_run(all, n, all[i], tail);
        if (end->n_children > 0) {
            snprintf(next, len, "%s%s", prefix, last ? "   " : "│  ");
            print_branch(all, n, end, next, tail);
        }
    }
    free(next);
}

static int cmd_tree(shell_t *s, int argc, char **argv){
    (void)argc;
    (void)argv;
    const lru_list_t *l = &s->cache.lru;
    printf("cache %zu/%zu blocks\n", l->size, s->cache.capacity);
    if (l->size == 0) {
        printf("  %s(empty)%s\n", ink(DIM), ink(RESET));
        return 0;
    }
    if (l->size > TREE_LIMIT) {
        printf("  too big to draw (over %d blocks), try 'show'\n", TREE_LIMIT);
        return 0;
    }

    node_t **all = malloc(l->size * sizeof *all);
    if (all == NULL) {
        printf("out of memory\n");
        return 0;
    }
    size_t n = 0;
    for (node_t *v = l->head; v != NULL; v = v->lru_next)
        all[n++] = v;

    print_branch(all, n, NULL, "", l->tail);
    free(all);
    return 0;
}

static int cmd_stats(shell_t *s, int argc, char **argv){
    (void)argc;
    (void)argv;
    if (s->path != NULL)
        printf("trace:                %s (%zu/%zu served)\n", s->path, s->pos, s->n_total);
    cache_print_stats(&s->cache, stdout);
    return 0;
}

static int replay(const char *path, size_t n_max, prefix_cache_t *c){
    FILE *fp = fopen(path, "r");
    if (fp == NULL)
        return -1;

    request_t req;
    if (request_init(&req) != 0) {
        fclose(fp);
        return -1;
    }
    for (size_t i = 0; i < n_max && request_read(&req, fp) == 1; i++)
        cache_serve(c, &req);

    request_free(&req);
    fclose(fp);
    return 0;
}

static void draw_bar(double ratio){
    size_t fill = (size_t)(ratio * BAR_WIDTH + 0.5);
    if (fill > BAR_WIDTH)
        fill = BAR_WIDTH;
    printf("%s", ink(GREEN));
    repeat_str("█", fill);
    printf("%s", ink(DIM));
    repeat_str("░", BAR_WIDTH - fill);
    printf("%s", ink(RESET));
}

static int cmd_sweep(shell_t *s, int argc, char **argv){
    size_t lo, hi, points = 10;
    if (argc < 3 || argc > 4
        || parse_size(argv[1], &lo) != 0 || parse_size(argv[2], &hi) != 0
        || (argc == 4 && parse_size(argv[3], &points) != 0) || lo > hi) {
        printf("usage: sweep <lo> <hi> [points]   e.g. sweep 1 64 8\n");
        return 0;
    }
    if (!have_trace(s))
        return 0;

    printf("  %s%8s   %-*s   %-*s   %s%s\n", ink(DIM),
           "capacity", BAR_WIDTH + 7, "block hit ratio", BAR_WIDTH + 7, "compute saving",
           "evictions", ink(RESET));

    size_t prev = 0;
    for (size_t i = 0; i < points; i++) {
        size_t cap = points == 1 ? hi : lo + (hi - lo) * i / (points - 1);
        if (cap == prev)
            continue;
        prev = cap;

        prefix_cache_t c;
        if (cache_init(&c, cap, s->cache.oversize) != 0) {
            printf("not enough memory for %zu blocks\n", cap);
            break;
        }
        if (replay(s->path, s->n_total, &c) != 0) {
            printf("%s: %s\n", s->path, strerror(errno));
            cache_free(&c);
            break;
        }

        const cache_stats_t *st = &c.stats;
        double hit  = st->n_blocks ? (double)st->n_hit_blocks / (double)st->n_blocks : 0.0;
        double save = st->cost_total > 0 ? st->cost_saved / st->cost_total : 0.0;

        printf("  %8zu   %.4f ", cap, hit);
        draw_bar(hit);
        printf("   %.4f ", save);
        draw_bar(save);
        printf("   %llu\n", (unsigned long long)st->n_evictions);
        fflush(stdout);

        cache_free(&c);
    }
    return 0;
}

static int cmd_cap(shell_t *s, int argc, char **argv){
    size_t cap;
    if (argc != 2 || parse_size(argv[1], &cap) != 0) {
        printf("usage: cap <blocks>\n");
        return 0;
    }
    if (rebuild(s, cap, s->cache.oversize) == 0)
        printf("capacity %zu blocks, cache emptied%s\n", cap, s->fp ? ", trace rewound" : "");
    return 0;
}

static int cmd_policy(shell_t *s, int argc, char **argv){
    oversize_policy_t p;
    if (argc == 2 && strcmp(argv[1], "skip") == 0)
        p = OVERSIZE_SKIP_INSERT;
    else if (argc == 2 && strcmp(argv[1], "partial") == 0)
        p = OVERSIZE_INSERT_PARTIAL;
    else {
        printf("usage: policy skip|partial   (now: %s)\n", policy_name(s->cache.oversize));
        return 0;
    }
    if (rebuild(s, s->cache.capacity, p) == 0)
        printf("oversize policy %s, cache emptied%s\n", policy_name(p),
               s->fp ? ", trace rewound" : "");
    return 0;
}

static int cmd_reset(shell_t *s, int argc, char **argv){
    (void)argc;
    (void)argv;
    if (rebuild(s, s->cache.capacity, s->cache.oversize) == 0)
        printf("cache emptied%s\n", s->fp ? ", trace rewound" : "");
    return 0;
}

static int cmd_quit(shell_t *s, int argc, char **argv){
    (void)s;
    (void)argc;
    (void)argv;
    return 1;
}

static int cmd_help(shell_t *s, int argc, char **argv);

static const command_t commands[] = {
    { "load",   "<file>",             "open a trace and start from the top",         cmd_load   },
    { "step",   "[n]",                "serve the next n requests (Enter repeats)",   cmd_step   },
    { "run",    "",                   "serve the rest of the trace",                 cmd_run    },
    { "req",    "<h0> <h1> ...",      "serve a request you type in",                 cmd_req    },
    { "show",   "[n]",                "list blocks in LRU order, most recent first", cmd_show   },
    { "tree",   "",                   "draw the cached prefix tree",                 cmd_tree   },
    { "stats",  "",                   "totals so far",                               cmd_stats  },
    { "sweep",  "<lo> <hi> [points]", "replay the trace at capacities lo..hi",       cmd_sweep  },
    { "cap",    "<n>",                "set capacity in blocks (resets)",             cmd_cap    },
    { "policy", "skip|partial",       "what to cache from oversize requests (resets)", cmd_policy },
    { "reset",  "",                   "empty the cache and rewind the trace",        cmd_reset  },
    { "help",   "",                   "this list",                                   cmd_help   },
    { "quit",   "",                   "leave",                                       cmd_quit   },
    { "n",      NULL,                 NULL,                                          cmd_step   },
    { "q",      NULL,                 NULL,                                          cmd_quit   },
    { "exit",   NULL,                 NULL,                                          cmd_quit   },
    { "?",      NULL,                 NULL,                                          cmd_help   },
};

#define N_COMMANDS (sizeof commands / sizeof commands[0])

static int cmd_help(shell_t *s, int argc, char **argv){
    (void)s;
    (void)argc;
    (void)argv;
    for (size_t i = 0; i < N_COMMANDS; i++) {
        const command_t *c = &commands[i];
        if (c->help == NULL)
            continue;
        char use[64];
        snprintf(use, sizeof use, "%s %s", c->name, c->args);
        printf("  %s%-26s%s %s\n", ink(BOLD), use, ink(RESET), c->help);
    }
    printf("\n  %s█%s hit   %s▒%s missed, now cached   %s░%s missed, not cached"
           "   +in -out = blocks cached / evicted\n",
           ink(GREEN), ink(RESET), ink(YELLOW), ink(RESET), ink(RED), ink(RESET));
    return 0;
}

static const command_t *find_command(const char *name){
    for (size_t i = 0; i < N_COMMANDS; i++)
        if (strcmp(commands[i].name, name) == 0)
            return &commands[i];
    return NULL;
}

static void prompt(const shell_t *s){
    if (!s->interactive)
        return;

    printf("%s", ink(CYAN));
    if (s->path != NULL) {
        const char *base = strrchr(s->path, '/');
        printf("%s %zu/%zu", base ? base + 1 : s->path, s->pos, s->n_total);
    } else
        printf("no trace");
    printf(" · %zu/%zu blocks%s > ", s->cache.lru.size, s->cache.capacity, ink(RESET));
    fflush(stdout);
}

int shell_run(const char *trace_path, size_t capacity, oversize_policy_t policy){
    shell_t s;
    memset(&s, 0, sizeof s);
    s.interactive = isatty(STDIN_FILENO);
    use_color = isatty(STDOUT_FILENO) && getenv("NO_COLOR") == NULL;

    if (cache_init(&s.cache, capacity, policy) != 0) {
        fprintf(stderr, "not enough memory for %zu blocks\n", capacity);
        return 1;
    }
    if (request_init(&s.req) != 0) {
        fprintf(stderr, "out of memory\n");
        cache_free(&s.cache);
        return 1;
    }

    if (s.interactive) {
        printf("%sprefixsim%s  prefix-cache LRU simulator\n", ink(BOLD), ink(RESET));
        printf("capacity %zu blocks, oversize policy %s. Type 'help' for commands.\n\n",
               capacity, policy_name(policy));
    }
    if (trace_path != NULL)
        load_trace(&s, trace_path);

    char *line = NULL;
    size_t line_cap = 0;
    char **argv = NULL;
    size_t argv_cap = 0;
    int done = 0;

    while (!done) {
        prompt(&s);
        if (getline(&line, &line_cap, stdin) == -1) {
            if (s.interactive)
                putchar('\n');
            break;
        }

        int argc = tokenize(line, &argv, &argv_cap);
        if (argc < 0) {
            printf("out of memory\n");
            continue;
        }
        if (argc == 0) {
            if (s.interactive && s.repeat > 0)
                step_n(&s, s.repeat);
            continue;
        }

        const command_t *cmd = find_command(argv[0]);
        if (cmd == NULL) {
            printf("unknown command '%s', try 'help'\n", argv[0]);
            continue;
        }
        s.repeat = 0;
        done = cmd->fn(&s, argc, argv);
    }

    free(line);
    free(argv);
    free(s.path);
    if (s.fp != NULL)
        fclose(s.fp);
    request_free(&s.req);
    cache_free(&s.cache);
    return 0;
}
