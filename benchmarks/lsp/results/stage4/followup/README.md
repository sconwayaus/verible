# Stage 4 follow-up validation

With 100 open callers in the million-line project, enabling checks increased
p95 edit-and-outline latency from 1.181 ms to 1.303 ms. The median fresh
definition took 889 ms with checks enabled, compared with 692 ms with
checks disabled. Keep instantiation checks opt-in since interactive requests
waiting for a replacement snapshot still incur the cost of checking it.

## Linux benchmarks

The [follow-up driver](../../../diagnostics_followup.py) used the optimized
integrated server at `d8e4bbb6`, after the native Windows parser correction.
The generated projects and default background-analysis settings are the
same as in [Stage 4](../README.md). Each configuration ran in a fresh process
after compilation had finished. One caller was open at every project size,
and the 1M-line case was repeated with 100 open callers. Every caller had
one omitted port. Each declaration edit was unsaved. The driver verified
definition locations and that all caller diagnostics cleared and returned
upon the appropriate project revisions, including declaration rename and
restoration.

Times are milliseconds. The edit work is measured from sending each edit
to receiving a document outline; there were 10 such edits per mode. Fresh
definition requests follow the edit and diagnostic clearance verification.
The first definition after publication is a further request made immediately
after verifying updated warnings. The last two columns report p50 and p99
over 100 subsequent cached requests, including the initial request that
may still be waiting for the retired snapshot.

| Project lines / open callers | Checks | Edit p50 / p95 | Fresh definition p50 | First definition after publication p50 | Repeated cached definition p50 / p99 |
| --- | --- | ---: | ---: | ---: | ---: |
| [10k / 1](10000.json) | Off | 0.60 / 0.67 | 6.32 | 1.29 | 0.31 / 0.65 |
| | On | 0.64 / 0.72 | 7.58 | 1.45 | 0.33 / 0.58 |
| [100k / 1](100000.json) | Off | 0.72 / 0.74 | 69.79 | 19.05 | 3.75 / 5.00 |
| | On | 0.72 / 0.82 | 88.91 | 18.80 | 3.79 / 4.95 |
| [500k / 1](500000.json) | Off | 0.78 / 0.90 | 345.19 | 99.60 | 23.17 / 25.84 |
| | On | 0.86 / 1.04 | 444.51 | 100.18 | 23.24 / 25.62 |
| [1M / 1](1000000.json) | Off | 0.86 / 1.06 | 685.59 | 195.46 | 46.09 / 51.40 |
| | On | 0.89 / 1.00 | 886.62 | 198.39 | 46.23 / 51.97 |
| [1M / 100](1000000-100-callers.json) | Off | 0.93 / 1.18 | 691.81 | 198.46 | 46.54 / 47.61 |
| | On | 1.18 / 1.30 | 888.73 | 198.12 | 46.56 / 48.12 |

The one-caller workload also verified signature help and incomplete port
completion. These are medians from 10 samples per mode and size.

| Project lines | Fresh signature off / on | Incomplete completion off / on |
| ---: | ---: | ---: |
| 10k | 6.58 / 7.46 | 5.93 / 6.91 |
| 100k | 83.39 / 102.95 | 69.61 / 89.15 |
| 500k | 421.06 / 521.42 | 344.58 / 446.02 |
| 1M | 837.64 / 1038.70 | 688.70 / 886.52 |

## Stage 5 assessment

Phase logs report a median 511 ms for construction, 129 ms for resolution
and 192 ms for instantiation checking at 1M lines with checks enabled.
Construction and resolution remain the largest recurring costs. Parsing
the changed files takes less than 1 ms at the median.

The repeated cached definition profile separates time before the
`Published project revision` log entry and time through the response. The
first sample after a replacement took 198 ms, with 169 ms before the log
entry. Subsequent requests settled near 46 ms, with medians of 18 ms before
publication and 28 ms after it. This is consistent with the shared worker
serializing retirement of the previous snapshot ahead of the next request.
The latter interval includes macro and include navigation, symbol lookup,
response serialization and transport. It is an upper bound on the time a
lookup index could save. Wall-clock log timestamps and client timestamps
are sampled independently, so the split is approximate.

The repeated cached definition p99 is close to the 50 ms provisional target.
An index may improve cached lookup latency, but would add construction
work and memory to each replacement. Fresh analysis and the first request
after a replacement account for substantially longer waits. Defer a lookup
index until its construction cost and memory footprint can be measured in
a prototype. Prioritize profiling snapshot retirement, full rebuild and
recovery, and filtering instantiation checking to open caller files.
Keep the existing full-build correctness reference.

## Native and Linux regression validation

All 651 optimized Linux test targets passed on the integrated Stage 4
revision and again after the parser fix.

Native Windows validation used MSVC 14.44.35207, Windows SDK 10.0.26100.0,
Bazel 7.6.2 and WinFlexBison 2.5.25. The initial archive build revealed a
pre-existing Windows genrule issue. Bazel flattened the multiline sed
script in `record_recovered_syntax_errors`, leaving the call that records
recovered syntax errors inside a line comment in the generated C++ parser.
Syntax errors which Bison recovered from could be treated as successful
parses. The [parser correction](https://github.com/sconwayaus/verible/commit/9296b71b)
uses a single-line substitution. The generated parser contains both
expected recording calls on Windows.

All eight native optimized targets passed after the correction, covering
the language server, symbol-table handler, project, symbol table, module
instantiation checker, parse buffer, text buffer and AUTO expansion. The
source archive build used `--workspace_status_command=` to work around a
Windows path issue in version stamping. The existing MSVC option warnings
remain tracked separately.

The original [Stage 4 edit driver](../../../diagnostics.py) also passed
on the native million-line design, using one open caller and 100 edits in
each mode. The expected instantiation warning and definition target were
verified before and after each edit burst.

| Windows edit latency (ms) | p50 | p95 | Maximum |
| --- | ---: | ---: | ---: |
| Checks off | 1.046 | 1.207 | 1.302 |
| Checks on | 0.994 | 1.103 | 1.184 |

The [raw samples](windows-1000000.json) show both configurations were within
the edit budget. Small differences can reflect measurement noise.

## Reproduction

```bash
bazel build -c opt //verible/verilog/tools/ls:verible-verilog-ls
for size in 10000 100000 500000 1000000; do
  python3 benchmarks/lsp/diagnostics_followup.py \
    bazel-bin/verible/verilog/tools/ls/verible-verilog-ls \
    "/tmp/verible-lsp-projects/sv_$size"
done
python3 benchmarks/lsp/diagnostics_followup.py \
  bazel-bin/verible/verilog/tools/ls/verible-verilog-ls \
  /tmp/verible-lsp-projects/sv_1000000 --callers 100
```
