// Copyright 2021-2022 The Verible Authors.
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

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol-operators.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/tools/ls/macro-navigation.h"
#include "verible/verilog/tools/ls/verilog-language-server.h"

namespace verilog {

namespace {

using verible::lsp::Location;

struct LocationLess {
  bool operator()(const Location &left, const Location &right) const {
    return std::tie(left.uri, left.range.start, left.range.end) <
           std::tie(right.uri, right.range.start, right.range.end);
  }
};

}  // namespace

std::vector<Location> VerilogLanguageServer::FindReferences(
    const verible::lsp::ReferenceParams &params) {
  const std::string &uri = params.textDocument.uri;
  auto current = ScanMacroNavigation(uri);
  if (!current.DefinitionsAt(params)) {
    return symbol_table_handler_.FindReferencesLocations(params,
                                                         parsed_buffers_);
  }

  std::set<Location, LocationLess> definitions;
  std::map<Location, std::vector<Location>, LocationLess> by_definition;
  const auto collect = [&](MacroNavigation navigation) {
    if (const auto targets = navigation.DefinitionsAt(params)) {
      definitions.insert(targets->begin(), targets->end());
    }
    for (auto &call : navigation.invocations) {
      if (call.definition) {
        by_definition[*call.definition].push_back(std::move(call.invocation));
      }
    }
  };
  collect(std::move(current));

  // A definition in an included file may be shared by several translation
  // units. Scan each independently so that its own directives select bindings.
  if (const auto *project = symbol_table_handler_.ProjectForNavigation()) {
    std::set<std::string> roots{uri};
    for (const auto &[name, file] : *project) {
      if (file->ResolvedPath().empty()) continue;
      auto root =
          verible::lsp::PathToLSPUri(std::filesystem::path(file->ResolvedPath())
                                         .lexically_normal()
                                         .string());
      if (roots.insert(root).second) collect(ScanMacroNavigation(root));
    }
  }

  std::set<Location, LocationLess> result;
  for (const auto &definition : definitions) {
    if (params.context.includeDeclaration) result.insert(definition);
    if (const auto entry = by_definition.find(definition);
        entry != by_definition.end()) {
      result.insert(entry->second.begin(), entry->second.end());
    }
  }
  return {result.begin(), result.end()};
}

}  // namespace verilog
