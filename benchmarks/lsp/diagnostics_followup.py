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

"""Measure fresh and cached project requests and clearing many callers."""

import argparse
from datetime import datetime
import json
from pathlib import Path
import re
import tempfile
import time

from run import Client, matches_uri, position, read_phases, summarise


def measure(binary, project, enabled, callers, count, cached_count):
    spec = json.loads((project / "benchmark.json").read_text())
    path = project / spec["probe_file"]
    source = path.read_text()
    broken = source.replace("    .clk_i(clk_i),\n", "", 1)
    definition = spec["definition"]
    target = project / definition["target_file"]
    target_source = target.read_text()
    target_name = definition["target_name"]
    target_start = position(target_source, "module " + target_name, 7)
    target_end = dict(target_start, character=target_start["character"] + len(target_name))
    docs = [{"textDocument": {"uri": path.as_uri()}}]
    child = {"textDocument": {"uri": target.as_uri()}}
    samples = {}
    versions = {}

    def record(name, elapsed):
        samples.setdefault(name, []).append(round(elapsed, 3))

    with tempfile.TemporaryDirectory() as directory:
        log_path = Path(directory) / "server.log"
        with log_path.open("w") as log, log_path.open() as log_reader:
            client = Client(binary, [f"--lsp_check_instantiations={str(enabled).lower()}"],
                            project, log, 120, True)
            try:
                client.request("initialize", {"rootUri": project.as_uri()})

                def open_doc(doc, text):
                    uri = doc["textDocument"]["uri"]
                    versions[uri] = 1
                    client.send("textDocument/didOpen", {"textDocument": dict(
                        doc["textDocument"], version=1, languageId="systemverilog", text=text)})

                def change(doc, text):
                    uri = doc["textDocument"]["uri"]
                    versions[uri] += 1
                    client.send("textDocument/didChange", {
                        "textDocument": dict(doc["textDocument"], version=versions[uri]),
                        "contentChanges": [{"text": text}],
                    })

                def navigate(label, started=None, profile=False):
                    if profile:
                        log_reader.seek(0, 2)
                        wall_start = time.time()
                        started = time.perf_counter()
                    locations, elapsed = client.request(
                        "textDocument/definition", dict(docs[0], position=definition["position"]),
                        started)
                    assert len(locations) == 1 and matches_uri(locations[0]["uri"], target), locations
                    assert locations[0]["range"] == {"start": target_start, "end": target_end}
                    record(label, elapsed)
                    if profile:
                        # The worker has completed when the dispatch thread logs
                        # publication, immediately before handling the request.
                        markers = [line for line in log_reader
                                   if "Published project revision" in line]
                        assert len(markers) == 1, markers
                        match = re.match(r"I(\d{4} \d{2}:\d{2}:\d{2}\.\d+)", markers[0])
                        published = datetime.strptime(
                            str(datetime.now().year) + match[1],
                            "%Y%m%d %H:%M:%S.%f").timestamp()
                        before = (published - wall_start) * 1000
                        record("cached_before_publication", before)
                        record("cached_after_publication", elapsed - before)

                def verify(documents, expected):
                    for doc in documents:
                        report, _ = client.request("textDocument/diagnostic", doc)
                        findings = [item["code"] for item in report["items"]
                                    if item.get("source") == "verible-instantiation"]
                        assert findings == (["instantiation-omitted-port"] if expected else []), (
                            doc, findings)

                open_doc(docs[0], broken)
                for index in range(1, callers):
                    name = f"stage4_caller_{index}"
                    doc = {"textDocument": {"uri": (project / (name + ".sv")).as_uri()}}
                    docs.append(doc)
                    open_doc(doc, broken.replace(spec["top_module"], name, 1))
                open_doc(child, target_source)
                navigate("initial_definition")
                verify(docs, enabled)

                for index in range(count):
                    # An unsaved declaration edit invalidates every caller.
                    started = time.perf_counter()
                    change(child, target_source + f"// edit {index}\n")
                    outline, elapsed = client.request("textDocument/documentSymbol", child, started)
                    assert outline
                    record("edit_with_published_findings", elapsed)
                    verify(docs, False)
                    navigate("fresh_definition")
                    verify(docs, enabled)
                    navigate("cached_definition")

                # Test that an unavailable unsaved declaration clears every
                # caller, and that reopening the binding restores the warning.
                change(child, target_source.replace("module " + target_name, "module stage4_renamed", 1))
                locations, _ = client.request("textDocument/definition", dict(
                    docs[0], position=definition["position"]))
                assert not locations, locations
                verify(docs, False)
                change(child, target_source)
                navigate("restored_definition")
                verify(docs, enabled)
                for _ in range(cached_count):
                    navigate("cached_definition_profile", profile=True)

                if callers == 1:
                    # Use the original source so manifest cursor positions
                    # remain valid for signature help.
                    signature = spec["signature_help"]
                    completion = spec["completion"]
                    incomplete = source.replace(completion["replace"], completion["with"], 1)
                    for index in range(count):
                        change(docs[0], source + f"// signature {index}\n")
                        result, elapsed = client.request("textDocument/signatureHelp", dict(
                            docs[0], position=signature["position"]))
                        assert any(signature["expected_name"] in item["label"]
                                   for item in result["signatures"]), result
                        record("fresh_signature", elapsed)
                        result, elapsed = client.request("textDocument/signatureHelp", dict(
                            docs[0], position=signature["position"]))
                        assert any(signature["expected_name"] in item["label"]
                                   for item in result["signatures"]), result
                        record("cached_signature", elapsed)
                        started = time.perf_counter()
                        change(docs[0], incomplete)
                        items, elapsed = client.request("textDocument/completion", dict(
                            docs[0], position=position(incomplete, completion["with"],
                                                       len(completion["with"]))), started)
                        assert any(item["label"] == completion["expected_label"] for item in items)
                        record("incomplete_completion", elapsed)
            finally:
                client.close(True)
        return {"latency": {key: summarise(values) for key, values in samples.items()},
                "phases": read_phases(log_path)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("project", type=Path)
    parser.add_argument("--callers", type=int, default=1)
    parser.add_argument("--samples", type=int, default=10)
    parser.add_argument("--cached-samples", type=int, default=100)
    args = parser.parse_args()
    if min(args.callers, args.samples, args.cached_samples) < 1:
        parser.error("callers and sample counts must be positive")
    print(json.dumps({mode: measure(args.binary.resolve(), args.project.resolve(), enabled,
                                    args.callers, args.samples, args.cached_samples)
                      for mode, enabled in [("off", False), ("on", True)]}, indent=2))
