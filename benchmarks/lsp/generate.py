#!/usr/bin/env python3
# Copyright 2026 The Verible Authors.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Generate deterministic, hierarchical SystemVerilog LSP benchmark projects."""

import argparse
import json
from pathlib import Path


PORTS = """    input  logic        clk_i,
    input  logic        rst_ni,
    input  logic        enable_i,
    input  logic [31:0] data_a_i,
    input  logic [31:0] data_b_i,
    input  logic [31:0] mask_i,
    input  logic [1:0]  mode_i,
    output logic [31:0] result_o,
    output logic        valid_o,
    output logic        parity_o"""
INPUTS = [
    "clk_i", "rst_ni", "enable_i", "data_a_i", "data_b_i", "mask_i", "mode_i"
]
PACKAGE = """package bench_pkg;
  typedef enum logic [1:0] {
    ModeXor, ModeAdd, ModeAnd, ModeOr
  } mode_t;

  function automatic logic [31:0] mix_word(
      input logic [31:0] left_word,
      input logic [31:0] right_word,
      input logic [1:0] mode
  );
    case (mode)
      ModeXor: return left_word ^ right_word;
      ModeAdd: return left_word + right_word;
      ModeAnd: return left_word & right_word;
      default: return left_word | right_word;
    endcase
  endfunction
endpackage
"""
LANE = f"""module bench_lane #(
    parameter logic [31:0] Salt = 32'h0000_0000
) (
{PORTS}
);
  logic [31:0] mixed_word;
  assign mixed_word =
      bench_pkg::mix_word(data_a_i ^ Salt, data_b_i, mode_i) & mask_i;

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      result_o <= '0;
      valid_o <= 1'b0;
    end else begin
      valid_o <= enable_i;
      if (enable_i) begin
        result_o <= mixed_word;
      end
    end
  end

  assign parity_o = ^result_o;
endmodule
"""


def instance(module, index, salt=None):
    parameter = "" if salt is None else f" #(.Salt(32'd{salt}))"
    connections = [f"    .{port}({port})" for port in INPUTS]
    connections.extend(
        f"    .{port}({signal}_{index})"
        for port, signal in (
            ("result_o", "result"), ("valid_o", "valid"), ("parity_o", "parity")
        )
    )
    return (
        f"  logic [31:0] result_{index};\n"
        f"  logic valid_{index};\n"
        f"  logic parity_{index};\n"
        f"  {module}{parameter} u_child_{index} (\n"
        + ",\n".join(connections)
        + "\n  );\n"
    )


def container(name, children, salted=False, probe=False):
    body = [f"module {name} (\n{PORTS}\n);"]
    for index, child in enumerate(children):
        body.append(instance(child, index, index + 1 if salted else None))
    result = " ^ ".join(f"result_{index}" for index in range(len(children)))
    if probe:
        body.append(
            f"  assign result_o = bench_pkg::mix_word({result}, mask_i, mode_i);"
        )
    else:
        body.append(f"  assign result_o = {result};")
    for output, signal in (("valid_o", "valid"), ("parity_o", "parity")):
        joined = " | ".join(f"{signal}_{index}" for index in range(len(children)))
        body.append(f"  assign {output} = {joined};")
    body.append("endmodule\n")
    return "\n".join(body)


def sources(tile_count):
    files = {"bench_pkg.sv": PACKAGE, "bench_lane.sv": LANE}
    children = []
    for index in range(tile_count):
        name = f"bench_tile_{index:05d}"
        files[f"{name}.sv"] = container(name, ["bench_lane"] * 3, salted=True)
        children.append(name)

    # Group modules in a tree with bounded fanout, so no source grows with
    # the overall project size. Every generated module is reachable from top.
    level = 0
    while len(children) > 1:
        parents = []
        for index in range(0, len(children), 4):
            name = f"bench_group_{level:02d}_{index // 4:05d}"
            files[f"{name}.sv"] = container(name, children[index:index + 4])
            parents.append(name)
        children = parents
        level += 1

    root = children[0]
    files["zz_bench_probe.sv"] = container(
        "zz_bench_probe", [root, "bench_lane"], probe=True
    )
    return files, root


def position(text, marker, offset=0):
    index = text.index(marker) + offset
    return {
        "line": text.count("\n", 0, index),
        "character": index - (text.rfind("\n", 0, index) + 1),
    }


def generate(project, target):
    # A tile has three instances. Account for its share of group hierarchy,
    # then adjust the tile count using the measured size of the generated RTL.
    count = max(1, target // 80)
    files, root = sources(count)
    lines = sum(source.count("\n") for source in files.values())
    count = max(1, round(count * target / lines))
    files, root = sources(count)
    lines = sum(source.count("\n") for source in files.values())

    project.mkdir(parents=True, exist_ok=False)
    for name, source in files.items():
        (project / name).write_text(source, encoding="utf-8", newline="\n")
    (project / "verible.filelist").write_text(
        "\n".join(files) + "\n", encoding="utf-8", newline="\n"
    )
    probe = files["zz_bench_probe.sv"]
    manifest = {
        "target_lines": target,
        "lines": lines,
        "source_files": len(files),
        "modules": len(files) - 1,
        "ports_per_module": 10,
        "instances": sum(source.count(" u_child_") for source in files.values()),
        "top_module": "zz_bench_probe",
        "probe_file": "zz_bench_probe.sv",
        "definition": {
            "position": position(probe, f"  {root} u_child_0", 2),
            "target_file": f"{root}.sv",
            "target_name": root,
        },
        "completion": {
            "replace": ".result_o(result_0)",
            "with": ".res",
            "expected_label": "result_o",
        },
        "signature_help": {
            "position": position(
                probe, "bench_pkg::mix_word(", len("bench_pkg::mix_word(")
            ),
            "expected_name": "mix_word",
        },
        "instantiation": {
            "replace": "    .mask_i(mask_i),\n",
            "with": "",
            "expected_code": "instantiation-omitted-port",
            "port": "mask_i",
        },
    }
    (project / "benchmark.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )
    print(f"{project}: {lines:,} lines, {len(files):,} files, "
          f"{manifest['instances']:,} instances")


def positive_int(value):
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("size must be positive")
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument(
        "--sizes", type=positive_int, nargs="+",
        default=[10000, 100000, 500000, 1000000],
    )
    args = parser.parse_args()
    projects = [args.output / f"sv_{size}" for size in args.sizes]
    if len(set(projects)) != len(projects):
        parser.error("sizes must be unique")
    if any(project.exists() for project in projects):
        parser.error("output project already exists; use a new output directory")
    for project, size in zip(projects, args.sizes):
        generate(project, size)


if __name__ == "__main__":
    main()
