# prefixsim

A small simulator for an LRU prefix cache of KV blocks, the kind an LLM
serving engine keeps so that requests sharing a prompt prefix can skip
recomputing it. Feed it a trace of requests; it tells you how many blocks hit
and how much compute that saved, either in one batch run or step by step in an
interactive shell.

## Model

- A request is a chain of block hashes from the start of the conversation.
  A block's hash covers its parent's hash, so one hash names exactly one
  position in one history, and the cached blocks form a tree.
- A hit is the longest run of cached blocks from the start of the chain.
  The first miss ends the run, even if later blocks happen to be cached.
- Eviction is LRU, but only leaves can go. Every request touches its chain
  deepest block first, so a parent is always more recent than its children
  and the LRU tail is always a leaf.
- The blocks a request matched are pinned while it makes room, so serving a
  request never evicts its own prefix.
- Compute cost: the block at position `p` (1-based) costs `p`, a stand-in for
  attention cost growing with context length. The compute saving ratio is the
  cost of the hit blocks over the cost of all blocks.

### Oversize requests

A request is oversize when its new blocks don't fit even after evicting
everything that isn't pinned. Two policies:

| policy    | flag | what gets cached from an oversize request          |
|-----------|------|-----------------------------------------------------|
| `skip`    |      | none of its new blocks (default)                    |
| `partial` | `-p` | as many new blocks as fit, in order from the front  |

The request is served and counted either way.

## Build

```sh
make            # ./prefixsim
make debug      # ./prefixsim-debug, built with AddressSanitizer + UBSan
make clean
```

Needs a C11 compiler and POSIX (`getline`, `isatty`). Tested on macOS with clang.

## Trace format

One request per line: a timestamp, then the block hashes in order, as
decimal integers separated by whitespace. Blank lines are skipped.

```
0  1001 1002 1003
1  1001 1002 1003 1004
2  1001 2001
3  1001 1002 1003 1004 1005
```

The timestamp is read and shown, but doesn't affect the simulation.
A line that doesn't start with a number stops the run with a warning.

## Batch mode

```sh
./prefixsim <trace_file> <capacity_in_blocks> [-v] [-p]
```

`-v` prints one line per request.

```
$ ./prefixsim test.trace 4 -v
req 0: 0/3 blocks hit, 0/6 cost saved
req 1: 3/4 blocks hit, 6/10 cost saved
req 2: 1/2 blocks hit, 1/3 cost saved
req 3: 3/5 blocks hit, 6/15 cost saved
capacity:             4 blocks (4 in use)
oversize policy:      skip
requests:             4
block hit ratio:      0.5000  (7 / 14)
compute saving ratio: 0.3824  (13 / 34)
evictions:            1
oversize requests:    1
```

## Interactive shell

```sh
./prefixsim                          # empty cache, 16 blocks, no trace
./prefixsim -i test.trace 4          # start with a trace loaded
./prefixsim -i -p test.trace 4       # same, with the partial policy
```

The prompt shows the trace, how far you are into it, and how full the cache is:

```
test.trace 2/4 · 4/4 blocks >
```

### Commands

| command                    | does                                               |
|----------------------------|----------------------------------------------------|
| `load <file>`              | open a trace and start from the top                |
| `step [n]`, `n`            | serve the next n requests (default 1)              |
| `run`                      | serve the rest of the trace and print totals       |
| `req <h0> <h1> ...`        | serve a request you type in, no trace needed        |
| `show [n]`                 | list blocks in LRU order (first n, plus the tail)  |
| `tree`                     | draw the cached prefix tree                        |
| `stats`                    | totals so far                                      |
| `sweep <lo> <hi> [points]` | replay the whole trace at capacities from lo to hi |
| `cap <n>`                  | set capacity (empties the cache, rewinds)          |
| `policy skip\|partial`     | set the oversize policy (empties the cache, rewinds) |
| `reset`                    | empty the cache and rewind the trace               |
| `help`, `?`                | list commands                                      |
| `quit`, `q`, `exit`, Ctrl-D | leave                                             |

Pressing Enter on an empty line repeats the last `step`, so you can tap
through a trace one request at a time. Paths with spaces go in double quotes.

### Reading a step

```
  #1     t=1       hit 3/4       saved 6/10          +1 -0     ███▒
  #2     t=2       hit 1/2       saved 1/3           +1 -1     █▒
  #3     t=3       hit 3/5       saved 6/15          +0 -0     ███░░
```

- `hit 3/4`: blocks served from the cache out of blocks in the request
- `saved 6/10`: compute saved out of compute the request would cost
- `+1 -1`: blocks this request added to the cache / evicted from it
- the strip is the request from first block to last: `█` hit, `▒` missed
  and now cached, `░` missed and not cached (an oversize request). Requests
  longer than 32 blocks are drawn to scale.

In a terminal these are green, yellow and red. Set `NO_COLOR=1` to turn
colours off; they're off automatically when output isn't a terminal.

### Looking inside the cache

```
> tree
cache 4/4 blocks
└─ 1001
   ├─ 2001
   └─ 1002 → 1003  <- next out

> show
LRU 4/4 blocks, most recent first
      1  1001                  pos 1
      2  2001                  pos 2     leaf
      3  1002                  pos 2
      4  1003                  pos 3     leaf  <- next out
```

`tree` puts a run of single-child blocks on one line and shortens long runs
(`4 → 5 → 6 → 7 → … 6 more … → 14`). `<- next out` marks the LRU tail, the
block the next eviction takes. Children are listed most recent first.
`tree` draws caches of up to 2000 blocks; use `show` for bigger ones.

### Capacity sweep

```
> sweep 1 8 8
  capacity   block hit ratio               compute saving                evictions
         1   0.2143 ████░░░░░░░░░░░░░░░░   0.0882 ██░░░░░░░░░░░░░░░░░░   0
         2   0.2857 ██████░░░░░░░░░░░░░░   0.1471 ███░░░░░░░░░░░░░░░░░   2
         ...
         8   0.5714 ███████████░░░░░░░░░   0.5000 ██████████░░░░░░░░░░   0
```

Each row is a fresh run of the whole trace with the current policy; the cache
in the shell isn't touched. Capacities are spaced evenly between `lo` and
`hi` (10 points by default).

### Tips

- No line editing is built in. For arrow keys and history, run it under
  `rlwrap`: `rlwrap ./prefixsim -i test.trace 4`.
- The shell reads commands from a pipe too, which is handy for scripted runs:
  `printf 'step 3\ntree\n' | ./prefixsim -i test.trace 4`.

## Files

| file             | what's in it                                                 |
|------------------|--------------------------------------------------------------|
| `prefix_cache.h` | data structures and the model                                |
| `prefix_cache.c` | cache, hash table, LRU list, trace reader                    |
| `shell.c`        | the interactive shell                                        |
| `main.c`         | argument parsing and batch mode                              |
| `test.trace`     | a 4-request example                                          |

## Assumptions

- Hashes really do identify a position: the same hash under two different
  parents is treated as the same block. Real traces get this from hashing
  the parent's hash into each block's hash.
- One request is served at a time, so only that request's blocks are ever
  pinned.
