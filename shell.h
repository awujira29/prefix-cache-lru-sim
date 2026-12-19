#ifndef SHELL_H
#define SHELL_H

#include <stddef.h>
#include "prefix_cache.h"

int shell_run(const char *trace_path, size_t capacity, oversize_policy_t policy);
int parse_size(const char *s, size_t *out);

#endif
