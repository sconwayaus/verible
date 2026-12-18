# Stage 1 on native Windows

On 18 December 2026 the integrated server handled a 14,710-file edit in
1.89 ms at the median. A cached definition took 4.45 seconds. A definition
immediately after an edit took 6.72 seconds. The standalone tracking branch
took 1.58 seconds for a cached definition on Windows and 48 ms in the
[earlier Linux run](../README.md), about a 33-fold difference.

## Method

The [benchmark runner](../../../README.md) used Windows Python 3.14, native
files on C: and optimized Bazel 7.6.2 builds with MSVC 14.44.35207. The
integrated build (`my_master` at `d667096b`) ran first with the default
instantiation checks disabled. The standalone build (`lsp_project_tracking`
at `7324e833`) ran second. The source archives report version `head`.
Each JSON file includes the executable hash and raw samples.

Each design ran serially in a fresh server process with 20 repetitions
and 40 incremental edits at 50 ms intervals. All eight runs verified the
definition file and range. The integrated runs also verified signature
help, inlay hints, completion and disabled instantiation checks.
The standalone server advertises only definition among these probes.
These generated designs measure absolute Windows latencies. Measuring
the incremental overhead of tracking on Windows would require a Windows
master baseline.

## Edits and navigation

Times are milliseconds. Edit includes the outline barrier. First definition
is a single observation. Other latencies are medians unless marked p95.
Peak working set is in MiB.

| Build | Files | Edit | Edit p95 | Typing p95 | First definition | Cached | Cached p95 | After edit | Peak MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| tracking | 150 | 1.58 | 1.69 | 1.91 | 49.68 | 17.00 | 17.50 | 24.95 | 26.81 |
| tracking | 1,475 | 1.39 | 2.07 | 1.79 | 440.44 | 156.33 | 162.60 | 232.48 | 174.79 |
| tracking | 7,358 | 1.68 | 1.85 | 1.73 | 1,910.96 | 767.26 | 825.31 | 1,337.23 | 827.82 |
| tracking | 14,710 | 1.72 | 1.80 | 1.89 | 4,306.82 | 1,575.09 | 1,641.88 | 2,739.78 | 1,643.66 |
| integrated | 150 | 1.43 | 1.85 | 1.97 | 62.25 | 50.54 | 53.10 | 60.67 | 29.20 |
| integrated | 1,475 | 1.71 | 2.05 | 1.93 | 615.56 | 469.98 | 550.21 | 637.53 | 199.45 |
| integrated | 7,358 | 1.76 | 1.95 | 2.12 | 3,660.85 | 2,256.34 | 2,407.94 | 3,152.86 | 947.93 |
| integrated | 14,710 | 1.89 | 2.07 | 2.01 | 7,861.82 | 4,454.56 | 4,706.48 | 6,718.69 | 1,883.37 |

## Integrated editor requests and initialization

The last two columns show individual initialization times in fresh processes,
first after project generation and again after both matrices. The repeated
run used the same initialize request and shut down before opening a document.
Filesystem caches were left enabled. Run order makes the initial observations
unsuitable for estimating a startup difference between builds.

| Files | Signature help | Inlay hints | Incomplete completion | First initialization | Repeat initialization |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 150 | 15.52 | 15.91 | 29.72 | 634.42 | 24.58 |
| 1,475 | 153.31 | 150.04 | 321.45 | 5,694.01 | 223.80 |
| 7,358 | 777.41 | 776.95 | 1,556.82 | 28,609.20 | 1,021.44 |
| 14,710 | 1,681.22 | 1,675.49 | 3,381.48 | 58,919.37 | 2,049.56 |

Windows verifies disk contents on each reconciliation. Linux can skip
unchanged files using stat metadata. The integrated definition path can
reconcile three times through macro navigation, include links and symbol
lookup. This is consistent with the roughly threefold difference between
the Windows builds for cached definitions. These are end-to-end measurements,
so they do not isolate the time spent in each check.
