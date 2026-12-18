# Stage 0 optimized symbol-table baseline

Measured on 17 December 2026 in WSL2 (Linux 6.18.58.1), with an Intel Core Ultra 7 265KF, 20 logical CPUs and 15 GiB RAM. All servers were built using Bazel 7.6.0, GCC 13.3.0, and `bazel build -c opt --jobs=12`. The benchmark processes ran serially.

| Branch | Source revision |
| --- | --- |
| `master` | `18044dc8bb8f2cdfdabc10f288a39b3ffd11bd01` |
| `check-instantiations` | `f1f43ddec717db3d59292b1ff7a1a6bc5417d062` |
| `my_master` | `f89b1965a6dfaa70717387c6704013479be7ecc6` |

The latter two revisions include the Stage 0 opt-in diagnostics and checker timing change. The disabled configurations used the default flag value. Enabled configurations passed `--lsp_check_instantiations=true`. The reused Bazel cache retained the pre-change embedded version string on the upstream and check-instantiations binaries. The source revisions above identify the actual builds and the JSON files include their binary SHA-256 hashes.

The four generated projects contain 10,018, 100,034, 500,066 and 1,000,050 source lines, with 10 ports on each module. The same generated files and probes were used for every configuration. A representative real RTL project file list was unavailable in the local workspace, so this baseline covers generated projects.

## Workload

The [benchmark instructions](../../README.md) describe the protocol, generation and correctness checks. Two serial matrices were run:

- [Latency](latency/) with logging verbosity zero, 20 repetitions per repeated request, and 40 queued typing edits at 50 ms intervals.
- [Internal phases](phases/) with verbosity one, five repetitions and 12 typing edits at the same cadence.

Each JSON file contains the raw latency samples and median, p95, p99 and maximum values. The p99 of a short sample is effectively its maximum. Use larger repeated runs when assessing a p99 service target. Initialization, first-open and first-definition are single observations per process. Each run used a fresh server process and the operating system file cache was left enabled. When checks are enabled the first open builds and resolves the project, so the first definition already benefits from the resolved table.

## End-to-end latency

All times are milliseconds. The columns for repeated requests report the median unless marked p95. Peak resident memory is in MiB.

| Project lines | Configuration | Initialize | First open | First definition | Cached definition | Edit | Definition after edit | Typing p95 | Peak RSS MiB |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 10,000 | master | 1.38 | 0.68 | 15.24 | 0.14 | 0.59 | 3.40 | 1.37 | 23.7 |
| 10,000 | check-instantiations-off | 1.97 | 0.69 | 17.04 | 0.13 | 0.61 | 4.31 | 1.77 | 23.8 |
| 10,000 | check-instantiations-on | 1.87 | 20.19 | 0.48 | 0.16 | 6.37 | 0.27 | 9.55 | 24.0 |
| 10,000 | my_master-off | 2.11 | 0.76 | 19.61 | 0.20 | 0.74 | 6.47 | 1.78 | 25.9 |
| 10,000 | my_master-on | 2.32 | 20.00 | 0.43 | 0.17 | 6.45 | 0.31 | 9.94 | 26.0 |
| 100,000 | master | 6.10 | 0.70 | 155.82 | 1.37 | 0.71 | 46.83 | 1.50 | 171.0 |
| 100,000 | check-instantiations-off | 10.77 | 0.77 | 159.19 | 1.48 | 0.79 | 54.57 | 1.22 | 171.1 |
| 100,000 | check-instantiations-on | 10.90 | 182.12 | 1.92 | 1.50 | 71.70 | 2.45 | 708.77 | 172.9 |
| 100,000 | my_master-off | 11.26 | 0.80 | 188.91 | 2.52 | 0.98 | 75.87 | 1.58 | 185.6 |
| 100,000 | my_master-on | 10.70 | 202.39 | 3.04 | 2.18 | 91.75 | 3.24 | 1,596.13 | 187.4 |
| 500,000 | master | 28.02 | 0.65 | 785.53 | 10.47 | 0.88 | 284.50 | 1.48 | 826.2 |
| 500,000 | check-instantiations-off | 51.12 | 0.68 | 797.19 | 10.22 | 0.91 | 291.63 | 1.42 | 826.4 |
| 500,000 | check-instantiations-on | 51.10 | 836.72 | 10.51 | 10.37 | 355.57 | 11.51 | 11,457.35 | 836.1 |
| 500,000 | my_master-off | 51.74 | 0.72 | 902.28 | 14.59 | 1.26 | 376.03 | 2.37 | 896.4 |
| 500,000 | my_master-on | 51.39 | 954.83 | 14.72 | 13.37 | 474.93 | 15.82 | 15,437.22 | 905.9 |
| 1,000,000 | master | 59.39 | 0.69 | 1,583.65 | 19.25 | 0.97 | 573.41 | 1.53 | 1,645.1 |
| 1,000,000 | check-instantiations-off | 106.09 | 0.88 | 1,564.90 | 22.92 | 0.93 | 596.93 | 1.59 | 1,645.4 |
| 1,000,000 | check-instantiations-on | 104.70 | 1,661.73 | 25.89 | 20.39 | 727.50 | 25.35 | 25,110.32 | 1,664.1 |
| 1,000,000 | my_master-off | 105.54 | 0.89 | 1,781.92 | 26.41 | 1.37 | 761.50 | 1.99 | 1,784.8 |
| 1,000,000 | my_master-on | 104.35 | 1,950.15 | 27.70 | 28.08 | 885.55 | 27.70 | 31,289.62 | 1,804.2 |

The integrated fork advertised completion, signature help and inlay hints. The following results are median (p95) milliseconds.

| Project lines | Configuration | Incomplete port completion | Signature help | Inlay hints |
| ---: | --- | ---: | ---: | ---: |
| 10,000 | my_master-off | 6.72 (8.45) | 0.14 (0.20) | 0.16 (0.31) |
| 10,000 | my_master-on | 6.51 (7.69) | 0.17 (0.28) | 0.16 (0.33) |
| 100,000 | my_master-off | 73.69 (80.22) | 2.85 (3.26) | 2.43 (3.18) |
| 100,000 | my_master-on | 90.25 (101.15) | 2.34 (2.74) | 2.15 (2.84) |
| 500,000 | my_master-off | 404.69 (440.39) | 13.15 (13.86) | 13.60 (15.64) |
| 500,000 | my_master-on | 458.67 (529.02) | 14.23 (15.92) | 13.54 (15.34) |
| 1,000,000 | my_master-off | 762.53 (859.63) | 26.61 (28.92) | 27.24 (29.19) |
| 1,000,000 | my_master-on | 901.06 (927.68) | 26.86 (27.66) | 26.57 (30.22) |

The enabled configurations also verified warning publication and clearing on both caller and declaration edits. The following results are median (p95) milliseconds.

| Project lines | Configuration | Local warning | Local clear | Cross-file warning | Cross-file clear |
| ---: | --- | ---: | ---: | ---: | ---: |
| 10,000 | check-instantiations-on | 4.94 (7.20) | 5.02 (7.08) | 5.75 (7.82) | 5.47 (7.69) |
| 10,000 | my_master-on | 6.31 (10.74) | 6.55 (10.16) | 6.11 (6.91) | 6.04 (6.95) |
| 100,000 | check-instantiations-on | 68.26 (73.28) | 68.29 (74.49) | 67.68 (73.52) | 67.21 (73.60) |
| 100,000 | my_master-on | 92.21 (100.24) | 93.27 (100.48) | 88.50 (93.58) | 88.76 (97.71) |
| 500,000 | check-instantiations-on | 351.54 (381.17) | 350.89 (393.31) | 350.68 (394.38) | 365.44 (419.22) |
| 500,000 | my_master-on | 462.36 (538.46) | 472.83 (510.15) | 462.92 (515.75) | 455.95 (517.99) |
| 1,000,000 | check-instantiations-on | 671.50 (766.63) | 663.95 (732.89) | 663.40 (723.82) | 670.09 (751.27) |
| 1,000,000 | my_master-on | 861.49 (1,019.29) | 859.72 (933.41) | 873.45 (914.82) | 864.18 (894.82) |

At 1M lines, the integrated fork makes the difference in edit processing especially clear. Checks enabled increased median edit latency to 885.55 ms, compared with 1.37 ms with the default configuration. The next definition request with checks disabled took 761.50 ms at the median as it rebuilt the project table. Cached navigation was much faster in both configurations.

The 40-edit burst with checks enabled on the integrated fork had a p95 end-to-end latency of 31,289.62 ms at 1M lines. The requests queue behind synchronous project analysis when the time per edit exceeds the typing interval.

The phase measurements show that symbol-table construction and resolution account for the majority of repeat analysis time. Moving the full project analysis off the edit-processing path is the focus of the following stages.

## Internal analysis phases

All times are milliseconds. The first project parse is recorded separately because subsequent builds normally reuse parsed files. Rebuild and resolution medians exclude the first build and resolution and include temporary tables constructed by editor features. Checker time includes collecting signatures, checking instances and sorting findings.

| Project lines | Configuration | Initial parse | Rebuild median | Resolve median | Checker median |
| ---: | --- | ---: | ---: | ---: | ---: |
| 10,000 | master | 11.30 | 3.26 | 0.29 | — |
| 10,000 | check-instantiations-off | 10.99 | 2.78 | 0.30 | — |
| 10,000 | check-instantiations-on | 12.02 | 2.89 | 0.31 | 0.87 |
| 10,000 | my_master-off | 11.54 | 4.99 | 0.77 | — |
| 10,000 | my_master-on | 13.34 | 5.10 | 0.86 | 1.61 |
| 100,000 | master | 114.01 | 40.77 | 7.06 | — |
| 100,000 | check-instantiations-off | 113.63 | 41.15 | 6.35 | — |
| 100,000 | check-instantiations-on | 111.78 | 40.90 | 6.95 | 17.92 |
| 100,000 | my_master-off | 123.11 | 52.24 | 12.56 | — |
| 100,000 | my_master-on | 124.55 | 46.99 | 12.09 | 18.85 |
| 500,000 | master | 581.76 | 187.52 | 35.38 | — |
| 500,000 | check-instantiations-off | 531.40 | 174.79 | 32.28 | — |
| 500,000 | check-instantiations-on | 530.10 | 179.94 | 32.62 | 82.84 |
| 500,000 | my_master-off | 571.44 | 221.08 | 59.26 | — |
| 500,000 | my_master-on | 586.50 | 220.07 | 59.93 | 88.94 |
| 1,000,000 | master | 1125.70 | 383.42 | 66.66 | — |
| 1,000,000 | check-instantiations-off | 1049.00 | 322.38 | 62.57 | — |
| 1,000,000 | check-instantiations-on | 1048.25 | 327.00 | 62.38 | 153.08 |
| 1,000,000 | my_master-off | 1114.17 | 430.34 | 116.02 | — |
| 1,000,000 | my_master-on | 1123.09 | 420.27 | 116.58 | 167.87 |

## Correctness and verification

All 40 benchmark runs passed the exact cross-file definition check. The fork configurations with diagnostics enabled also passed local and cross-file warning publication and clearing. The integrated build returned the expected completion, signature help and inlay hint results. Unsupported providers are recorded explicitly for the other builds.

The `verible-verilog-project check-instantiations` command returned exit status 0 and an empty JSON array for every generated project on both fork branches. See [CLI results](cli.json). Optimized language server, checker and project tool regression tests passed on both branches. The integrated JSON comparison checker passed.

The raw JSON is retained in this directory. Server stderr logs are available in the original run directories `/tmp/verible-stage0-results` (phase runs) and `/tmp/verible-stage0-latency` (latency runs).
