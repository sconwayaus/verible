# Stage 3 background analysis

The million-line project stayed responsive to local edits while symbols
were being rebuilt. An edit followed by a document outline took 0.71 ms
at p95. Project requests still wait for fresh analysis. One definition
request made during a rebuild took 835 ms. An incomplete call took 1.55 s
to recover. These are user-visible waits even though the dispatcher remains
available.

## Measurements

The [Linux driver](../../background.py) ran against the optimized integrated
server built from `d0df60d4` with the startup include-path fix in `076c3ccd`.
See [reproduction instructions](../../README.md#background-analysis).
One process per generated project, default 500 ms debounce, checks off,
VLOG enabled. No representative real RTL file list was available.
Adjacent JSON files contain raw milliseconds and Linux memory readings in
KiB. The first two small projects ran as a sanitizer build was finishing.

Each row includes 100 edit and outline pairs, 100 cached definitions and
100 cached signatures. Percentiles use nearest rank. The cold request
includes initial analysis. Times are in milliseconds.

| Lines | Edit p50 / p95 | Cached definition p50 / p99 | Cached signature p50 / p99 | Cold signature |
| ---: | ---: | ---: | ---: | ---: |
| 10k | 0.57 / 0.69 | 0.36 / 0.52 | 0.34 / 0.48 | 24 |
| 100k | 0.56 / 0.70 | 4.82 / 5.51 | 4.84 / 5.53 | 226 |
| 500k | 0.55 / 0.64 | 24.58 / 28.90 | 24.59 / 26.05 | 1,114 |
| 1M | 0.59 / 0.71 | 47.86 / 53.37 | 47.75 / 51.05 | 2,180 |

The 1M cached definition median met the provisional 50 ms target with
little headroom. Its p95 was 50.84 ms. The worker still checks disk
metadata for missed notifications on interactive requests.

The following are individual observations in milliseconds, with a median
of successful replies for completion. We make no p99 claim for these
workloads. Three completion requests followed incomplete edits 50 ms apart.
The final request had to succeed. Earlier requests could return a verified
edit or ContentModified. Definition checks compare the URI and full source
range, completion checks the label and replacement range, and signature
help checks the function name.

| Lines | Last edit to publication | Definition during rebuild | Incomplete signature | Typing completion |
| ---: | ---: | ---: | ---: | ---: |
| 10k | 509 | 8 | 14 | 8 |
| 100k | 580 | 87 | 160 | 79 |
| 500k | 895 | 427 | 801 | 354 |
| 1M | 1,271 | 835 | 1,552 | 800 |

A save started a replacement before the edit burst. The burst superseded
that work. Time to publication includes the idle delay and log polling.
Interactive requests bypass the timer. A fixed maximum delay would start
more builds during continuous typing, but further edits would still
invalidate them. Keep idle debounce and immediate interactive scheduling
until work across revisions can be reused. Incomplete-source recovery can
still build a second table for a repaired buffer. Profiling should separate
that cost from metadata verification before choosing an optimization.

## Memory and ownership

Resident memory in MiB, sampled after the first response, during a save
rebuild, after superseding edits, 250 ms after publication, and at process
high water. Rebuild samples capture a point in time. The peak includes
temporary recovery tables. RSS includes allocator retention.

| Lines | Active | Rebuilding | After burst | After publication | Peak |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 10k | 25 | 26 | 27 | 29 | 33 |
| 100k | 181 | 189 | 189 | 217 | 253 |
| 500k | 875 | 905 | 905 | 1,053 | 1,231 |
| 1M | 1,742 | 1,774 | 1,775 | 2,098 | 2,454 |

One worker owns disk tracking, parsing and mutable include discovery. The
dispatch thread coalesces overlays by path after applying every buffer edit.
Shared editor parses have both text caches materialized before handoff.
Ordinary Bison parses share a read lock and tracing takes the exclusive
lock. Recovery uses a separate project map. Project operations on dispatch
run after the worker finishes and the dispatch generation is validated.
Configuration changes invalidate pending requests. Instantiation checking
remains opt-in and runs on dispatch after publication pending Stage 4.

All 651 optimized Linux test targets passed. The language-server and
symbol-table-handler targets passed AddressSanitizer with dependencies
instrumented and ThreadSanitizer with the LSP, thread pool, text structure,
parser wrapper and project analysis sources instrumented. The latter used
the LLVM 18 runtime because the GCC runtime failed at startup. A 10k-line
worker smoke run also passed under ThreadSanitizer. The original driver
verified opt-in cross-file diagnostics in both settings of
`--lsp_background_analysis`.
