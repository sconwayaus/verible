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

"""Compare edit latency with background instantiation checks off and on."""

import argparse
import json
from pathlib import Path
import tempfile
import time

from run import Client, matches_uri


def measure(binary, project, enabled):
    spec = json.loads((project / "benchmark.json").read_text())
    path = project / spec["probe_file"]
    doc = {"textDocument": {"uri": path.as_uri()}}
    source = path.read_text().replace("    .clk_i(clk_i),\n", "", 1)
    definition = spec["definition"]
    target = project / definition["target_file"]
    samples = []
    with tempfile.TemporaryFile() as log:
        client = Client(binary, [f"--lsp_check_instantiations={str(enabled).lower()}"],
                        project, log, 120, False)
        try:
            client.request("initialize", {"rootUri": project.as_uri()})
            client.send("textDocument/didOpen", {"textDocument": dict(
                doc["textDocument"], version=1, languageId="systemverilog", text=source)})

            def verify():
                locations, _ = client.request("textDocument/definition", dict(
                    doc, position=definition["position"]))
                assert len(locations) == 1 and matches_uri(locations[0]["uri"], target)
                report, _ = client.request("textDocument/diagnostic", doc)
                findings = [item["code"] for item in report["items"]
                            if item.get("source") == "verible-instantiation"]
                assert findings == (["instantiation-omitted-port"] if enabled else []), findings

            verify()
            for version in range(2, 102):
                start = time.perf_counter()
                client.send("textDocument/didChange", {
                    "textDocument": dict(doc["textDocument"], version=version),
                    "contentChanges": [{"text": source + f"// {version}\n"}],
                })
                outline, elapsed = client.request("textDocument/documentSymbol", doc, start)
                assert outline
                samples.append(round(elapsed, 3))
            verify()
        finally:
            client.close(True)
    return samples


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("project", type=Path)
    args = parser.parse_args()
    print(json.dumps({mode: measure(args.binary.resolve(), args.project.resolve(), enabled)
                      for mode, enabled in [("off", False), ("on", True)]}, indent=2))
