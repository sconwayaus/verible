# Stage 1 project tracking

Measured on 18 December 2026 using the optimized Linux build of
`lsp_project_tracking` at `7324e833` and the [Stage 0 workload](../../README.md).
Each generated design ran in a fresh process with 20 individual edits and
40 queued edits at 50 ms intervals. The feature branch is based on master
and runs without instantiation checks. All four cross-file definition probes
returned the expected file and range. Raw samples are in the adjacent JSON files.

Times are in milliseconds. The added cost is the difference between the Stage 1
and Stage 0 master medians, including the outline barrier. The two fork columns
show the Stage 0 medians with checks disabled.

| Files | Master | Checker off | Integrated off | Stage 1 edit | Added | Edit p95 | Typing p95 | Cached definition median | Peak MiB |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 150 | 0.59 | 0.61 | 0.74 | 0.68 | 0.09 | 0.76 | 1.07 | 0.26 | 23.29 |
| 1,475 | 0.71 | 0.79 | 0.98 | 0.81 | 0.09 | 0.96 | 0.98 | 4.34 | 167.95 |
| 7,358 | 0.88 | 0.91 | 1.26 | 1.00 | 0.11 | 1.32 | 1.48 | 22.30 | 811.33 |
| 14,710 | 0.97 | 0.93 | 1.37 | 1.15 | 0.18 | 1.28 | 1.78 | 47.98 | 1615.01 |

All four sizes met the Stage 1 edit targets. Reconciliation runs on symbol
requests and still costs time there. At 14,710 files, the cached definition
median rose from 19.25 to 47.98 ms and p95 reached 50.14 ms. Initialization
took 1,258 ms and the median definition after an edit took 782 ms. These
measurements include synchronous project loading and analysis. The [native Windows results](windows/README.md) cover the standalone and
integrated builds at all four sizes.
