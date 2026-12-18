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

"""Measure LSP request latency against a generated benchmark project."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import queue
import re
import statistics
import subprocess
import threading
import time
from urllib.parse import unquote


def position(text, marker, offset=0):
    index = text.index(marker) + offset
    return {
        "line": text.count("\n", 0, index),
        "character": index - (text.rfind("\n", 0, index) + 1),
    }


def peak_working_set_kib(pid):
    """Read the native Windows process high-water mark before shutdown."""
    import ctypes
    from ctypes import wintypes

    class ProcessMemoryCounters(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("page_fault_count", wintypes.DWORD),
            ("peak_working_set_size", ctypes.c_size_t),
            ("remaining_counters", ctypes.c_size_t * 7),
        ]

    kernel = ctypes.windll.kernel32
    kernel.OpenProcess.restype = wintypes.HANDLE
    process_query_information = 0x0400
    process_vm_read = 0x0010
    handle = kernel.OpenProcess(process_query_information | process_vm_read, False, pid)
    if not handle:
        raise ctypes.WinError()
    try:
        counters = ProcessMemoryCounters()
        if not ctypes.windll.psapi.GetProcessMemoryInfo(
            wintypes.HANDLE(handle), ctypes.byref(counters), ctypes.sizeof(counters)
        ):
            raise ctypes.WinError()
        return counters.peak_working_set_size // 1024
    finally:
        kernel.CloseHandle(wintypes.HANDLE(handle))


def matches_uri(uri, target):
    if os.name == "nt" and isinstance(uri, str):
        # Verible percent-encodes the drive colon. pathlib leaves it literal.
        return unquote(uri).casefold() == unquote(target.as_uri()).casefold()
    return uri == target.as_uri()


class Client:
    """JSON-RPC over stdio with independently timestamped responses."""

    def __init__(self, binary, server_args, project, log, timeout, phase_timings):
        environment = dict(os.environ, VERIBLE_VLOG_DETAIL="1" if phase_timings else "0",
                           VERIBLE_LOGTHRESHOLD="0")
        self.process = subprocess.Popen(
            [str(binary), *server_args], cwd=project,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, env=environment,
        )
        self.timeout = timeout
        self.responses = queue.Queue()
        self.pending = {}
        self.next_id = 0
        self.write_lock = threading.Lock()
        self.reader = threading.Thread(target=self.read_messages, daemon=True)
        self.reader.start()

    def read_messages(self):
        try:
            stream = self.process.stdout
            while True:
                header = stream.readline()
                if not header:
                    break
                headers = {}
                while header.strip():
                    key, value = header.decode("ascii").split(":", 1)
                    headers[key.lower()] = value.strip()
                    header = stream.readline()
                    if not header:
                        raise EOFError("truncated LSP header")
                length = int(headers["content-length"])
                body = stream.read(length)
                if len(body) != length:
                    raise EOFError("truncated LSP response")
                message = json.loads(body)
                received = time.perf_counter()
                if "method" in message and "id" in message:
                    # Future LSP versions may request watcher registration or
                    # a diagnostic refresh. Accept registrations for this
                    # synthetic workload, whose disk sources stay fixed.
                    response = {"jsonrpc": "2.0", "id": message["id"]}
                    if message["method"] in (
                        "client/registerCapability",
                        "client/unregisterCapability",
                        "workspace/diagnostic/refresh",
                    ):
                        response["result"] = None
                    else:
                        response["error"] = {"code": -32601, "message": "Unsupported"}
                    self.write_message(response)
                elif "id" in message:
                    self.responses.put((received, message))
        except Exception as error:
            self.responses.put(error)
        finally:
            self.responses.put(EOFError("language server stdout closed"))

    def send(self, method, params, request_id=None):
        message = {"jsonrpc": "2.0", "method": method, "params": params}
        if request_id is not None:
            message["id"] = request_id
        self.write_message(message)

    def write_message(self, message):
        data = json.dumps(message).encode()
        with self.write_lock:
            self.process.stdin.write(
                f"Content-Length: {len(data)}\r\n\r\n".encode() + data
            )
            self.process.stdin.flush()

    def start_request(self, method, params, started=None):
        self.next_id += 1
        request_id = self.next_id
        self.pending[request_id] = {
            "start": time.perf_counter() if started is None else started,
        }
        self.send(method, params, request_id)
        return request_id

    def finish_request(self, request_id):
        deadline = time.monotonic() + self.timeout
        entry = self.pending[request_id]
        while "response" not in entry:
            try:
                item = self.responses.get(timeout=max(0, deadline - time.monotonic()))
            except queue.Empty as exc:
                raise TimeoutError(f"LSP request {request_id} timed out") from exc
            if isinstance(item, Exception):
                raise item
            received, message = item
            response_id = message["id"]
            if response_id not in self.pending:
                raise RuntimeError(f"unexpected LSP response: {message}")
            self.pending[response_id]["response"] = message
            self.pending[response_id]["received"] = received
        self.pending.pop(request_id)
        message = entry["response"]
        if "error" in message:
            raise RuntimeError(f"LSP request {request_id} failed: {message['error']}")
        return message.get("result"), (entry["received"] - entry["start"]) * 1000

    def request(self, method, params, started=None):
        return self.finish_request(self.start_request(method, params, started))

    def peak_rss_kib(self):
        try:
            for line in Path(f"/proc/{self.process.pid}/status").read_text().splitlines():
                if line.startswith("VmHWM:"):
                    return int(line.split()[1])
        except OSError:
            pass
        return None

    def close(self, graceful):
        try:
            if graceful and self.process.poll() is None:
                self.request("shutdown", None)
                try:
                    self.send("exit", None)
                    self.process.stdin.close()
                except BrokenPipeError:
                    # Some Verible builds exit after replying to shutdown.
                    pass
                self.process.wait(timeout=5)
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait()
            self.reader.join(timeout=5)
            if not self.process.stdin.closed:
                self.process.stdin.close()
            self.process.stdout.close()


def summarise(samples):
    ordered = sorted(samples)
    def percentile(fraction):
        return ordered[math.ceil(fraction * len(ordered)) - 1]
    return {
        "samples_ms": samples,
        "median_ms": statistics.median(samples),
        "p95_ms": percentile(0.95),
        "p99_ms": percentile(0.99),
        "max_ms": max(samples),
    }


# Abseil formats durations with mixed units, for example 1m2.3s or 430us.
def duration_ms(value):
    if value == "0":
        return 0.0
    units = {"h": 3600000, "m": 60000, "s": 1000, "ms": 1,
             "us": 0.001, "ns": 0.000001}
    parts = re.findall(r"(\d+(?:\.\d+)?)(ms|us|ns|h|m|s)", value)
    if "".join(number + unit for number, unit in parts) != value:
        raise ValueError(f"unrecognized duration: {value}")
    return sum(float(number) * units[unit] for number, unit in parts)


def read_phases(log_path):
    patterns = {
        "project_parse": r"VerilogSourceFile::Parse\(\) for (\d+) files: (\S+)",
        "symbol_build": r"SymbolTable::Build\(\) took (\S+)",
        "symbol_resolve": r"SymbolTable::Resolve took (\S+)",
        "instantiation_check": r"CheckModuleInstantiations took (\S+)",
    }
    samples = {name: [] for name in patterns}
    parsed_file_counts = []
    with log_path.open(encoding="utf-8", errors="replace") as log:
        for line in log:
            for name, pattern in patterns.items():
                match = re.search(pattern, line)
                if match:
                    samples[name].append(duration_ms(match.groups()[-1]))
                    if name == "project_parse":
                        parsed_file_counts.append(int(match[1]))
    return {
        "measurements": {name: summarise(values) for name, values in samples.items()
                         if values},
        "project_parse_file_counts": parsed_file_counts,
    }


def benchmark(client, project, manifest, args):
    uri = (project / manifest["probe_file"]).as_uri()
    contents = (project / manifest["probe_file"]).read_text()
    document = {"textDocument": {"uri": uri}}
    result, initialise = client.request("initialize", {
        "rootUri": project.as_uri(), "rootPath": str(project),
        "capabilities": {
            "textDocument": {
                "completion": {"completionItem": {"snippetSupport": True}},
            },
        },
    })
    capabilities = result["capabilities"]
    client.send("initialized", {})
    measurements = {"initialize": [initialise]}
    checks = {}
    version = 1

    def record(name, elapsed):
        measurements.setdefault(name, []).append(elapsed)

    def change(text):
        nonlocal version
        version += 1
        client.send("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": version},
            "contentChanges": [{"text": text}],
        })

    def barrier(started=None):
        # A local document outline request serves as an ordering barrier.
        # It does not require a resolved project symbol table.
        return client.request("textDocument/documentSymbol", document, started)[1]

    started = time.perf_counter()
    client.send("textDocument/didOpen", {
        "textDocument": {
            "uri": uri, "languageId": "systemverilog",
            "version": version, "text": contents,
        }
    })
    record("first_open_and_outline", barrier(started))

    definition = manifest["definition"]
    definition_params = {**document, "position": definition["position"]}

    target = project / definition["target_file"]
    expected_location = position(
        target.read_text(), f"module {definition['target_name']}", len("module ")
    )

    def go_to_definition(name):
        locations, elapsed = client.request("textDocument/definition", definition_params)
        expected_end = {**expected_location, "character":
                        expected_location["character"] + len(definition["target_name"])}
        if not isinstance(locations, list) or len(locations) != 1 or (
            not matches_uri(locations[0].get("uri"), target)
            or locations[0].get("range") != {"start": expected_location, "end": expected_end}
        ):
            raise RuntimeError(f"definition result did not reach {target}: {locations}")
        record(name, elapsed)

    go_to_definition("first_definition")
    checks["definition"] = "passed"
    for _ in range(args.repetitions):
        go_to_definition("cached_definition")

    for index in range(args.repetitions):
        started = time.perf_counter()
        change(contents + f"// edit {index}\n")
        record("edit_and_outline", barrier(started))
        go_to_definition("definition_after_edit")

    # Queue requests at a prescribed typing cadence without waiting for
    # previous analyses to finish. Timestamp responses in the reader thread.
    change(contents)
    barrier()
    queued = []
    suffix = "// benchmark typing "
    # Insert the comment into an existing blank line so the incremental
    # update uses a valid range even for clients without an explicit EOF line.
    line = contents[:contents.index("\n\n") + 1].count("\n")
    for index in range(args.typing_edits):
        started = time.perf_counter()
        version += 1
        if index == 0:
            inserted = suffix + "a"
            character = 0
        else:
            inserted = "a"
            character = len(suffix) + index
        cursor = {"line": line, "character": character}
        client.send("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": version},
            "contentChanges": [{
                "range": {"start": cursor, "end": cursor},
                "text": inserted,
            }],
        })
        queued.append(client.start_request("textDocument/documentSymbol", document, started))
        time.sleep(max(0, args.typing_interval - (time.perf_counter() - started)))
    for request_id in queued:
        _, elapsed = client.finish_request(request_id)
        record("typing_edit_and_outline", elapsed)
    change(contents)
    barrier()

    def feature(name, capability, method, params, validate):
        if not capabilities.get(capability):
            checks[name] = "unsupported"
            return
        failures = 0
        for _ in range(args.repetitions):
            response, elapsed = client.request(method, params)
            record(name, elapsed)
            if not validate(response):
                failures += 1
        checks[name] = "passed" if failures == 0 else f"{failures} unexpected results"

    signature = manifest["signature_help"]
    feature("signature_help", "signatureHelpProvider", "textDocument/signatureHelp",
            {**document, "position": signature["position"]},
            lambda response: bool(response and any(
                signature["expected_name"] in item["label"]
                for item in response.get("signatures", [])
            )))
    feature("inlay_hints", "inlayHintProvider", "textDocument/inlayHint", {
        **document, "range": {
            "start": {"line": 0, "character": 0},
            "end": {"line": contents.count("\n"), "character": 0},
        },
    }, lambda response: bool(response and any(
        "left_word" in item.get("label", "") for item in response
    )))

    completion = manifest["completion"]
    if capabilities.get("completionProvider"):
        checks["completion"] = "passed"
        for _ in range(args.repetitions):
            incomplete = contents.replace(completion["replace"], completion["with"], 1)
            started = time.perf_counter()
            change(incomplete)
            request_position = position(
                incomplete, completion["with"], len(completion["with"])
            )
            response, elapsed = client.request("textDocument/completion", {
                **document, "position": request_position,
            }, started)
            record("completion_after_incomplete_edit", elapsed)
            items = response.get("items", []) if isinstance(response, dict) else response or []
            if not any(item.get("label") == completion["expected_label"] for item in items):
                checks["completion"] = "unexpected result"
            change(contents)
            barrier()
    else:
        checks["completion"] = "unsupported"

    if args.expect_no_instantiation:
        finding = manifest["instantiation"]
        broken = contents.replace(finding["replace"], finding["with"], 1)
        change(broken)
        report, _ = client.request("textDocument/diagnostic", document)
        if any(item.get("source") == "verible-instantiation"
               for item in report.get("items", [])):
            raise RuntimeError("instantiation diagnostics unexpectedly enabled")
        change(contents)
        barrier()
        checks["instantiation"] = "disabled"
    elif args.expect_instantiation:
        finding = manifest["instantiation"]
        broken = contents.replace(finding["replace"], finding["with"], 1)
        def wait_for_finding(expected, port, update):
            start = time.perf_counter()
            update()
            deadline = time.monotonic() + args.timeout
            while True:
                report, _ = client.request("textDocument/diagnostic", document)
                found = any(
                    item.get("code") == finding["expected_code"]
                    and port in item.get("message", "")
                    for item in report.get("items", [])
                )
                if found == expected:
                    return (time.perf_counter() - start) * 1000
                if time.monotonic() > deadline:
                    raise TimeoutError("instantiation diagnostic did not reach expected state")
                time.sleep(0.05)
        for _ in range(args.repetitions):
            record("instantiation_warning", wait_for_finding(
                True, finding["port"], lambda: change(broken)
            ))
            record("instantiation_clear", wait_for_finding(
                False, finding["port"], lambda: change(contents)
            ))
        checks["instantiation"] = "passed"

        # Modify the declaration in an unsaved buffer, leaving the caller
        # untouched. The caller should gain and lose the cross-file warning.
        child = project / definition["target_file"]
        child_contents = child.read_text()
        child_uri = child.as_uri()
        child_version = 1
        client.send("textDocument/didOpen", {"textDocument": {
            "uri": child_uri, "languageId": "systemverilog",
            "version": child_version, "text": child_contents,
        }})
        barrier()
        added_port = "external_required_i"
        updated_child = child_contents.replace(
            "    input  logic        clk_i,",
            f"    input  logic        {added_port},\n    input  logic        clk_i,",
            1,
        )
        def change_child(text):
            nonlocal child_version
            child_version += 1
            client.send("textDocument/didChange", {
                "textDocument": {"uri": child_uri, "version": child_version},
                "contentChanges": [{"text": text}],
            })
        for _ in range(args.repetitions):
            record("cross_file_instantiation_warning", wait_for_finding(
                True, added_port, lambda: change_child(updated_child)
            ))
            record("cross_file_instantiation_clear", wait_for_finding(
                False, added_port, lambda: change_child(child_contents)
            ))
        checks["cross_file_instantiation"] = "passed"
        client.send("textDocument/didClose", {"textDocument": {"uri": child_uri}})
        barrier()
    else:
        checks["instantiation"] = "not requested"

    if os.name == "nt":
        memory = {"peak_working_set_kib_windows": peak_working_set_kib(client.process.pid)}
    else:
        memory = {"peak_rss_kib_linux": client.peak_rss_kib()}
    return {
        "server_info": result.get("serverInfo"),
        **memory,
        "checks": checks,
        "measurements": {name: summarise(samples) for name, samples in measurements.items()},
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--server-arg", action="append", default=[])
    parser.add_argument("--label", required=True)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True,
                        help="new JSON file; server stderr will be saved alongside it")
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--typing-edits", type=int, default=12)
    parser.add_argument("--typing-interval", type=float, default=0.05)
    parser.add_argument("--timeout", type=float, default=180)
    instantiation = parser.add_mutually_exclusive_group()
    instantiation.add_argument("--expect-instantiation", action="store_true")
    instantiation.add_argument("--expect-no-instantiation", action="store_true",
                               help="verify an omitted port produces no instantiation warning")
    parser.add_argument("--phase-timings", action="store_true",
                        help="enable VLOG(1) and extract internal phase durations")
    args = parser.parse_args()
    if args.repetitions < 1 or args.typing_edits < 1 or args.typing_interval < 0 or args.timeout <= 0:
        parser.error("invalid repetition, typing or timeout settings")
    project = args.project.resolve()
    binary = args.server.resolve()
    manifest = json.loads((project / "benchmark.json").read_text())
    log_path = args.output.with_suffix(".stderr.log")
    if args.output.exists() or log_path.exists():
        parser.error("output or log file already exists; choose a new path")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with log_path.open("x", encoding="utf-8") as log:
        client = Client(binary, args.server_arg, project, log, args.timeout,
                        args.phase_timings)
        completed = False
        try:
            data = benchmark(client, project, manifest, args)
            completed = True
        finally:
            client.close(graceful=completed)
    if args.phase_timings:
        data["phase_timings"] = read_phases(log_path)
        required = {"project_parse", "symbol_build", "symbol_resolve"}
        if args.expect_instantiation:
            required.add("instantiation_check")
        missing = required - data["phase_timings"]["measurements"].keys()
        if missing:
            data["checks"]["phase_timings"] = f"missing phases: {', '.join(sorted(missing))}"
        else:
            data["checks"]["phase_timings"] = "passed"
    data.update({
        "label": args.label, "server": str(binary), "server_args": args.server_arg,
        "server_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "project": str(project), "manifest": manifest, "repetitions": args.repetitions,
        "phase_timings_enabled": args.phase_timings,
        "typing_edits": args.typing_edits, "typing_interval_seconds": args.typing_interval,
    })
    with args.output.open("x", encoding="utf-8") as output:
        json.dump(data, output, indent=2)
        output.write("\n")
    for name, values in data["measurements"].items():
        print(f"{name}: median {values['median_ms']:.2f} ms, "
              f"p95 {values['p95_ms']:.2f} ms")
    print("Checks:", data["checks"])
    print("Results:", args.output)
    if any("unexpected result" in status or "missing phases" in status
           for status in data["checks"].values()):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
