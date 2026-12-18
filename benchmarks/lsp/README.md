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

The Stage 0 builds disable instantiation diagnostics by default. Repeat
with `--expect-no-instantiation` and omit the enable flag to measure and
verify that default. You can also pass
`--server-arg=--lsp_check_instantiations=false` to compare older binaries
that default to enabled. Upstream binaries need no instantiation flag.

Use the following matrix to run all generated projects with both fork
branches in their default and explicitly enabled modes. Set the three
binary variables to the paths of your optimized builds and record their
source revisions and build configuration alongside the results.

```bash
for size in 10000 100000 500000 1000000; do
  for mode in master check-off check-on integrated-off integrated-on; do
    case "$mode" in
      master) server="$MASTER_LS"; flags=() ;;
      check-off) server="$CHECK_LS"; flags=(--expect-no-instantiation) ;;
      check-on) server="$CHECK_LS"; flags=(--server-arg=--lsp_check_instantiations=true --expect-instantiation) ;;
      integrated-off) server="$INTEGRATED_LS"; flags=(--expect-no-instantiation) ;;
      integrated-on) server="$INTEGRATED_LS"; flags=(--server-arg=--lsp_check_instantiations=true --expect-instantiation) ;;
    esac
    python3 benchmarks/lsp/run.py --server "$server" --label "$mode-opt" \
      --project "/tmp/verible-lsp-projects/sv_$size" \
      --output "/tmp/verible-lsp-results/$mode-$size.json" \
      --repetitions 20 --typing-edits 40 --timeout 300 "${flags[@]}"
  done
done
```

Repeat the matrix with `--phase-timings` and a new output directory to
enable Verible's internal timing logs and include their measurements in
the JSON output. Keep these runs separate from uninstrumented end-to-end
measurements because verbose logging adds overhead.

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
project size, options, server-reported version, executable SHA-256,
correctness checks, and peak resident memory. Linux uses `VmHWM` from
`/proc/<pid>/status`. Windows uses `PeakWorkingSetSize` from
`GetProcessMemoryInfo` and reports KiB in `peak_working_set_kib_windows`. Server stderr is saved next to the JSON.

With `--phase-timings` the runner enables `VERIBLE_VLOG_DETAIL=1` and
extracts durations for parsing previously unparsed project files,
symbol-table building, symbol resolution and instantiation checking.
The parse file counts distinguish the initial project parse from later
rebuilds using already-parsed files. The build and resolve samples also
include temporary tables built by supported editor features. The checker
timing is available with the Stage 0 `check-instantiations` change.
Without this option the runner sets the verbosity to zero.
For credible p99 comparisons use at least 100 samples across repeated
runs, without running competing workloads. Initialisation and first-open
are single observations per invocation.

See the [Stage 0 baseline](results/stage0/README.md),
[Stage 1 tracking results](results/stage1/README.md) and
[Stage 2 snapshot memory probe and ownership audit](results/stage2/README.md).

To check the original design with the standalone project tool, run from
the generated project's directory:

```bash
verible-verilog-project check-instantiations \
  --file_list_path=verible.filelist --output_format=json
```

The expected clean-design result is an empty JSON array.

## Background analysis

Run the [Stage 3 benchmark](results/stage3/README.md) on Linux with the
integrated server. The driver uses the project manifest from `generate.py`,
reads publication events from VLOG and samples the server's RSS in procfs.
Use the default worker settings. For synchronous comparisons with the
original workloads, pass `--server-arg=--lsp_background_analysis=false`
to `run.py`.

```bash
bazel build -c opt //verible/verilog/tools/ls:verible-verilog-ls
for size in 10000 100000 500000 1000000; do
  python3 benchmarks/lsp/background.py \
    bazel-bin/verible/verilog/tools/ls/verible-verilog-ls \
    "/tmp/verible-lsp-projects/sv_$size" > "/tmp/stage3-$size.json"
done
```
