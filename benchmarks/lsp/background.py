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

"""Exercise the Stage 3 worker on one generated project (Linux)."""

import argparse
import json
from pathlib import Path
import tempfile
import time

from run import Client, matches_uri, position


def measure(client, project, log, count):
    spec = json.loads((project / "benchmark.json").read_text())
    path = project / spec["probe_file"]
    source = path.read_text()
    doc = {"textDocument": {"uri": path.as_uri()}}
    signature = spec["signature_help"]
    definition = spec["definition"]
    target = project / definition["target_file"]
    name = definition["target_name"]
    start = position(target.read_text(), "module " + name, 7)
    end = dict(start, character=start["character"] + len(name))
    version = 1
    samples = {}
    memory = {}

    def rss(label):
        status = Path(f"/proc/{client.process.pid}/status").read_text()
        memory[label] = int(status.split("VmRSS:")[1].split()[0])

    def record(label, elapsed):
        samples.setdefault(label, []).append(round(elapsed, 3))

    def wait_for(marker):
        until = time.monotonic() + client.timeout
        while time.monotonic() < until:
            line = log.readline()
            if marker in line:
                return
            if not line:
                time.sleep(.001)
        raise TimeoutError(marker)

    def change(text):
        nonlocal version
        version += 1
        client.send("textDocument/didChange", {
            "textDocument": dict(doc["textDocument"], version=version),
            "contentChanges": [{"text": text}],
        })

    def query(method, pos):
        return client.request("textDocument/" + method, dict(doc, position=pos))

    def navigate(label):
        locations, elapsed = query("definition", definition["position"])
        assert len(locations) == 1 and matches_uri(locations[0]["uri"], target)
        assert locations[0]["range"] == {"start": start, "end": end}
        record(label, elapsed)

    def help_at(label, pos):
        result, elapsed = query("signatureHelp", pos)
        assert any(signature["expected_name"] in item["label"]
                   for item in result["signatures"]), result
        record(label, elapsed)

    client.request("initialize", {"rootUri": project.as_uri()})
    client.send("textDocument/didOpen", {"textDocument": dict(
        doc["textDocument"], version=version, languageId="systemverilog", text=source)})
    help_at("cold_signature", signature["position"])
    rss("active")
    for _ in range(count):
        help_at("cached_signature", signature["position"])
        navigate("cached_definition")

    # Start a replacement immediately. Supersede it while building, then
    # verify that an unrelated local operation does not wait for the worker.
    log.seek(0, 2)
    change(source + "// superseded\n")
    client.send("textDocument/didSave", doc)
    wait_for("Parsing project files")
    time.sleep(min(.05, samples["cold_signature"][0] / 20000))
    rss("rebuilding")
    for i in range(count):
        before = time.perf_counter()
        change(source + f"// {i}\n")
        outline, elapsed = client.request("textDocument/documentSymbol", doc, before)
        assert outline
        record("edit_outline", elapsed)
    rss("after_burst")
    # The dispatch generation includes initialization and the save.
    wait_for(f"Published project revision {version + 2}\n")
    record("last_edit_to_publication", (time.perf_counter() - before) * 1000)
    time.sleep(.25)
    rss("after_publication")
    log.seek(0, 2)
    change(source)
    client.send("textDocument/didSave", doc)
    wait_for("Parsing project files")
    navigate("waiting_definition")
    partial = source.split("mix_word(")[0] + "mix_word("
    change(partial)
    help_at("incomplete_signature", position(partial, "mix_word(", 9))
    completion = spec["completion"]
    partial = source.replace(completion["replace"], completion["with"], 1)
    pos = position(partial, completion["with"], len(completion["with"]))

    def verify_completion(result):
        item = next(item for item in result if item["label"] == completion["expected_label"])
        assert item["textEdit"]["range"] == {
            "start": position(partial, completion["with"], 1), "end": pos,
        }, item

    # Pipeline three completion requests at 50 ms intervals. A reply may
    # beat the following edit, or the server may mark it obsolete.
    pending = []
    for i in range(3):
        change(partial + f"// typing {i}\n")
        pending.append(client.start_request("textDocument/completion", dict(doc, position=pos)))
        time.sleep(.05)
    for request in pending:
        try:
            result, elapsed = client.finish_request(request)
        except RuntimeError as exc:
            if request == pending[-1] or "-32801" not in str(exc):
                raise
        else:
            verify_completion(result)
            record("typing_completion", elapsed)
    rss("after_recovery")
    # Supersede pending requests during an actual build, including a
    # configuration-only change, then verify a fresh request still works.
    log.seek(0, 2)
    change(source)
    params = dict(doc, position=definition["position"])
    first = client.start_request("textDocument/definition", params)
    wait_for("Parsing project files")
    second = client.start_request("textDocument/references", dict(
        params, context={"includeDeclaration": True}))
    client.send("$/cancelRequest", {"id": second})
    client.send("workspace/didChangeConfiguration", {
        "settings": {"verible": {"instantiationChecks": {"enabled": False}}}
    })
    for request, error in [(first, -32801), (second, -32800)]:
        try:
            client.finish_request(request)
        except RuntimeError as exc:
            assert str(error) in str(exc), exc
        else:
            raise AssertionError(f"obsolete request {request} succeeded")
    navigate("after_configuration")
    memory["peak"] = client.peak_rss_kib()
    return {"lines": spec["lines"], "milliseconds": samples, "rss_kib": memory}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("project", type=Path)
    parser.add_argument("--samples", type=int, default=100)
    args = parser.parse_args()
    if args.samples < 1:
        parser.error("sample count must be positive")
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "server.log"
        with path.open("w") as output, path.open() as log:
            client = Client(args.binary.resolve(), [], args.project.resolve(), output, 120, True)
            try:
                report = measure(client, args.project.resolve(), log, args.samples)
                print(json.dumps(report, indent=2))
            finally:
                client.close(True)
