# Stage 2 synchronous project snapshots

The optimized Linux probe on `lsp_project_snapshot` at `27557cfb` retained
one reader during each full rebuild. Sharing unchanged files saved 1,368 MiB
at the first replacement peak on the million-line design. This supports
sharing for synchronous analysis. The cost of the second table and project
indexes still reached 228 MiB. A reader that spans more edits can retain
more generations.

## Memory measurements

All values are MiB, except the last column. Peak is the process high-water
mark through the first replacement. Published is resident memory with both
snapshots alive. Released is resident memory after the last old reader
dropped its handle. The last two RSS samples show how the allocator reused
freed pages. The independent control loaded and parsed the entire project
again in the same process while retaining the old snapshot.

| Target lines | Active RSS | Shared peak | Published RSS | Released RSS | RSS after 6 replacements | Independent peak | Peak saved |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 10,000 | 22.04 | 24.33 | 24.33 | 24.33 | 24.34 | 38.11 | 36.2% |
| 100,000 | 166.36 | 189.15 | 189.15 | 189.15 | 189.15 | 326.02 | 42.0% |
| 500,000 | 807.55 | 921.43 | 921.43 | 921.43 | 921.44 | 1,605.77 | 42.6% |
| 1,000,000 | 1,609.39 | 1,837.11 | 1,837.11 | 1,837.11 | 1,837.12 | 3,205.58 | 42.7% |

Each retired weak pointer expired. RSS stayed high after release. On the
largest design, glibc allocated bytes fell from 2,122.30 to 1,894.58 MiB
and returned to 1,894.58 MiB after the sixth replacement. Allocation counts
include pages that may have never become resident. The adjacent CSV files
record Linux VmRSS, VmHWM and glibc mallinfo2 uordblks plus hblkhd in KiB.
Each size and mode ran once in a fresh process on generated RTL. This probe
exercises the handler without protocol traffic or instantiation checks.
Repeat with workers, cancellation and retained readers in Stage 3.

## Ownership and concurrency audit

- The handler reconciles the live project before copying the file registry,
  include configuration, tracking state and content index. The full build
  resolves a new table against that copy. The tracker adopts discoveries
  from the completed include scan. File replacement removes entries from
  the live index only. Each retained index still points to its own sources.
- Source files own path and corpus strings. Tracked disk reads copy bytes
  before parsing, so truncation cannot invalidate the old tree. Parsed
  editor files share the exact analyser used by the editor. Copying text
  into another analyser would break address-based token lookup.
- Table nodes borrow syntax, files and token views. Resolved references
  point into the same table. Member destruction runs in reverse declaration
  order, destroying the table and its integrity checks before the project.
  Keep a snapshot handle for every operation retaining such pointers across
  another lookup. The compatibility accessors return borrowed pointers.
- Sharing is confined to synchronous access. TextStructureView fills
  lazy_lines_info_ and lazy_line_token_map_ from const methods. Before
  concurrent reads, materialize both caches on the owning thread or
  synchronize initialization. Open and Parse mutate state and status.
  Finish parsing before sharing, including failed inputs. Disk verification
  and invalidation write disk_metadata_ on shared sources. Isolate that
  metadata in the tracker or synchronize access before concurrent builds.
  A const project iterator still exposes a mutable source through its smart
  pointer. Shared ownership alone provides no synchronization.
- Stage 3 must validate the revision before adopting include discoveries
  or publishing worker results. Temporary completion and signature-help
  tables currently run synchronously and can open includes on the live
  project. They need isolated inputs before moving to a worker.

## Reproduction

Use the [generated projects](../../README.md) and a disposable checkout of
the feature revision. The probe needs the private LSP Bazel targets, so
copy it into that package in the disposable checkout. Run the following
from a checkout containing this report.

```bash
report="$PWD/benchmarks/lsp/results/stage2"
work=$(mktemp -d)
git worktree add --detach "$work/source" 27557cfb
cd "$work/source"
cp "$report/snapshot-memory.cc" verible/verilog/tools/ls/
cat "$report/probe.bazel.txt" >> verible/verilog/tools/ls/BUILD
bazel build -c opt //verible/verilog/tools/ls:snapshot-memory
for size in 10000 100000 500000 1000000; do
  for mode in shared independent; do
    bazel-bin/verible/verilog/tools/ls/snapshot-memory \
      "/tmp/verible-lsp-projects/sv_$size" "$mode" > "$work/$size-$mode.csv"
  done
done
```

The probe changes a small additional editor module on every rebuild,
checks its current declaration and the generated top module, and exits
with an error if a retired snapshot survives release.
