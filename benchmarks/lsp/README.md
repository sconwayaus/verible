# Language server performance benchmark

These tools accompany Stage 0 of the symbol-table performance plan in
[TODO.md](../../TODO.md). They use Python 3.10 or later and the Python
standard library. Run them with binaries from any Verible branch.

## Generate the projects

From the `my_master_merge_script` checkout, run

```bash
python3 benchmarks/lsp/generate.py --output /tmp/verible-lsp-projects
```

The default sizes are approximately 10k, 100k, 500k and 1M source lines.
Select particular sizes with `--sizes 10000 100000`. Each generated directory
is a standalone design with a `verible.filelist` and `benchmark.json`. The
generator refuses to overwrite an existing project.

| Target lines | Actual lines | Source files | Instances |
| ---: | ---: | ---: | ---: |
| 10,000 | 10,018 | 150 | 475 |
| 100,000 | 100,034 | 1,475 | 4,776 |
| 500,000 | 500,066 | 7,358 | 23,895 |
| 1,000,000 | 1,000,050 | 14,710 | 47,792 |

Each module has ten ports. The design includes parameterised sequential
datapaths, repeated leaf instances, unique intermediate modules, a bounded
fanout hierarchy, a shared package and a package-qualified function call.
Every generated module is reachable from the top-level `zz_bench_probe`.
Open `zz_bench_probe.sv` in the editor to navigate the hierarchy manually.
The manifest records exact navigation targets, a completion position, a
signature-help probe and an instantiation edit.

The generated files are intentionally regular and contain no proprietary
design data. Real projects are still needed to measure complex type
resolution, includes, macros, preprocessors and uneven file sizes.

## Run the benchmark

Build each branch with the same compiler, flags and Bazel configuration.

```bash
bazel build -c opt //verible/verilog/tools/ls:verible-verilog-ls
```

Keep these benchmark scripts available in a checkout of
`my_master_merge_script` or copy them to a shared tools directory. Run the
same project and request sequence against each binary. For example, with
an upstream binary (replace the server path with its actual location):

```bash
python3 benchmarks/lsp/run.py \
  --server /path/to/master/verible-verilog-ls \
  --label master-opt \
  --project /tmp/verible-lsp-projects/sv_100000 \
  --output /tmp/verible-lsp-results/master-100k.json \
  --repetitions 20 --typing-edits 40
```

For the instantiation branch or integrated fork, explicitly enable the
checks and require the expected diagnostics:

```bash
python3 benchmarks/lsp/run.py \
  --server /path/to/check-instantiations/verible-verilog-ls \
  --server-arg=--lsp_check_instantiations=true \
  --expect-instantiation \
  --label check-instantiations-opt \
  --project /tmp/verible-lsp-projects/sv_100000 \
  --output /tmp/verible-lsp-results/instantiations-100k.json \
  --repetitions 20 --typing-edits 40
```

Repeat with `--server-arg=--lsp_check_instantiations=false` and omit
`--expect-instantiation` to measure the same branch with the feature
disabled. Upstream binaries need no instantiation flag. Repeat for
`my_master` and the remaining project sizes, using distinct output paths.
Record the exact branch commit and build configuration in the label or
alongside the JSON results.

Use `--typing-interval` to change the interval between queued incremental
edits (default 0.05 seconds), and `--timeout` to increase the request
timeout on large projects. First try the 10k project with a small number
of repetitions before progressing to the larger sizes.

## Metrics and correctness

The runner starts a fresh LSP process for each invocation. It measures
initialisation, first open, cold and cached cross-file Go to Definition,
definition after edit, individual edit processing, bursts of incremental
edits, incomplete named-port completion, signature help, inlay hints and,
when requested, both local and cross-file instantiation warning publication
and clearing. It verifies the definition's file and source position and
checks that advertised completion, signature-help and inlay-hint providers
return the expected results. Unadvertised features are marked unsupported.

Edits use an outline request as an ordering barrier, so the reported edit
latency includes the request overhead. The burst sends edits and outline
requests at the selected cadence while independently timing responses.
This captures queueing delays. Instantiation diagnostic latency uses pull
requests until the expected warning appears or clears, which may include
the polling interval. The source changes occur only in editor buffers.
The generated files remain unchanged.

Each result contains raw latency samples, median, p95, p99 and maximum,
project size, options, server-reported version, correctness checks, and
Linux peak resident memory (from `/proc/<pid>/status`). Server stderr is saved
next to the JSON for diagnosis and any build/resolve/parse timings emitted
by the binary. Internal phase timings require a build that enables the
corresponding instrumentation. For credible p99 comparisons use at least
100 samples across repeated runs, without running competing workloads.
Initialisation and first-open are single observations per invocation.

The full Stage 0 baseline still requires running the optimised branch
matrix and collecting separate internal parsing, symbol-building, resolution
and checker timings. These tools provide the reproducible project and
end-to-end workload for comparing implementations.

To check the original design with the standalone project tool, run from
the generated project's directory:

```bash
verible-verilog-project check-instantiations \
  --file_list_path=verible.filelist --output_format=json
```

The expected clean-design result is an empty JSON array.
