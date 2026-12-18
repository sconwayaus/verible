# Stage 4 background instantiation diagnostics

The largest increase in p95 edit latency was 0.058 ms across four generated
projects. All 400 enabled samples finished in under 1 ms, within the 5 ms
budget for added synchronous work.

| Project lines | Off p50 / p95 (ms) | On p50 / p95 (ms) | First edit with checks (ms) |
| ---: | ---: | ---: | ---: |
| [10k](10000.json) | 0.516 / 0.736 | 0.550 / 0.676 | 0.601 |
| [100k](100000.json) | 0.523 / 0.669 | 0.501 / 0.674 | 0.674 |
| [500k](500000.json) | 0.503 / 0.620 | 0.504 / 0.678 | 0.613 |
| [1M](1000000.json) | 0.523 / 0.653 | 0.546 / 0.687 | 0.737 |

The [driver](../../diagnostics.py) ran on Linux with the optimized integrated
server, Stage 4 branch `95643e50`, default 500 ms debounce and push enabled.
It removes a clock connection in an unsaved caller and verifies the definition
target and expected pull diagnostics before and after 100 consecutive edits
in each process. Each sample measures elapsed time from sending an edit to
receiving the document outline, including local diagnostics and transport.
The first enabled edit also invalidates a published warning. Percentiles use
nearest rank. Each mode ran once per size, so small differences can reflect
measurement noise.

Keep checks opt-in. The edit target passed, but the checker still occupies
the shared worker before it answers requests waiting for a fresh snapshot.
This benchmark covers one open caller and does not establish interactive
request latency or the cost of clearing warnings in many open callers.

The [follow-up measurements and native validation](followup/README.md)
cover interactive latency, up to 100 open callers, and the Stage 5 profiling
assessment. The conclusion is to retain opt-in checking.

## Reproduction

Use the [generated projects](../../README.md) and run from the repository root.

```bash
bazel build -c opt //verible/verilog/tools/ls:verible-verilog-ls
for size in 10000 100000 500000 1000000; do
  python3 benchmarks/lsp/diagnostics.py \
    bazel-bin/verible/verilog/tools/ls/verible-verilog-ls \
    "/tmp/verible-lsp-projects/sv_$size" > "/tmp/stage4-$size.json"
done
```
