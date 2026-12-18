// Copyright 2026 The Verible Authors.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//

// Linux/glibc memory probe for synchronous LSP project replacement.
#include <malloc.h>

#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"
#include "verible/verilog/tools/ls/symbol-table-handler.h"

static void Sample(int generation, const char *phase) {
  const auto heap = mallinfo2();
  std::ifstream status("/proc/self/status");
  long rss = 0, peak = 0;
  for (std::string key; status >> key; status.ignore(10000, '\n')) {
    if (key == "VmRSS:") status >> rss;
    if (key == "VmHWM:") status >> peak;
  }
  std::cout << generation << ',' << phase << ',' << rss << ',' << peak << ','
            << (heap.uordblks + heap.hblkhd) / 1024 << std::endl;
}

int main(int argc, char **argv) {
  if (argc != 3) return 1;
  const std::string root(argv[1]);
  const bool independent = std::string(argv[2]) == "independent";
  verilog::SymbolTableHandler handler;
  std::shared_ptr<const verilog::ProjectSnapshot> reader;
  std::cout << "generation,phase,rss_kib,peak_kib,allocated_kib\n";
  for (int i = 0; i <= (independent ? 1 : 6); ++i) {
    if (!i || independent) {
      handler.SetProject(std::make_shared<verilog::VerilogProject>(
          root, std::vector<std::string>{}));
    }
    const auto name = "memory_probe_" + std::to_string(i);
    const auto path = root + "/memory_probe.sv";
    verilog::ParsedBuffer edit(i, path, "module " + name + "; endmodule\n");
    handler.UpdateFileContent(path, edit.shared_parser());
    auto next = handler.GetSnapshot();
    const auto &tree = next->table().Root();
    if (tree.Find(name) == tree.Children().end() ||
        tree.Find("zz_bench_probe") == tree.Children().end())
      return 2;
    std::weak_ptr<const verilog::ProjectSnapshot> retired = reader;
    if (reader) Sample(i, "published");
    reader = std::move(next);
    if (!retired.expired()) return 3;
    Sample(i, i ? "released" : "active");
  }
}
