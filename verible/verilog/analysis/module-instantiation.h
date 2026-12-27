// Copyright 2017-2020 The Verible Authors.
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

#ifndef VERIBLE_VERILOG_ANALYSIS_MODULE_INSTANTIATION_H_
#define VERIBLE_VERILOG_ANALYSIS_MODULE_INSTANTIATION_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "verible/common/strings/line-column-map.h"
#include "verible/verilog/analysis/symbol-table.h"

namespace verilog {

// Views and symbol identities borrow the resolved table and its sources.
// A null result means the signature or connections are ambiguous.
struct ModulePort {
  const SymbolTableNode *formal;
  std::string_view name;  // Header identifier, including for non-ANSI ports.
};

// Check that the label uniquely selects an overridable formal. Ordinary
// member lookup can also resolve localparams and repeated labels.
bool IsValidParameterOverride(const ReferenceComponentNode &label);

// Modules and interfaces share the same port list and connection syntax.
std::optional<std::vector<ModulePort>> ResolveModulePorts(
    const SymbolTableNode &module);

enum class ConnectionKind { kNamed, kPositional, kShorthand, kWildcard };

struct PortConnection {
  const SymbolTableNode *module;
  const SymbolTableNode *formal;
  ConnectionKind kind;
  // Label, positional argument or .* in the caller.
  std::string_view span;
  // Explicit expressions bind through the caller's ordinary references.
  std::string_view expression;
  // Null for an unmatched wildcard or an unresolved shorthand during a
  // port rename. Keep these labels so callers can preserve their spelling.
  const SymbolTableNode *implicit_actual;
};

// During a port rename, unrelated malformed connections on the same module
// must not hide the selected port's labels. Other callers require full binding.
std::optional<std::vector<PortConnection>> ResolvePortConnections(
    const SymbolTableNode &instance,
    const SymbolTableNode *renamed_port = nullptr);

struct ModuleInstantiationOptions {
  bool omitted_input = true;
  bool omitted_output = false;
  bool omitted_inout = false;
};

struct ModuleInstantiationDiagnostic {
  std::string path;
  verible::LineColumnRange range;
  std::string_view code;
  std::string message;

  bool operator==(const ModuleInstantiationDiagnostic &) const = default;
};

// Compare module instances against the declarations bound by
// SymbolTable::Resolve. Findings are sorted by source location and own their
// source locations.
std::vector<ModuleInstantiationDiagnostic> CheckModuleInstantiations(
    const SymbolTable &table, const ModuleInstantiationOptions &options = {});

}  // namespace verilog

#endif  // VERIBLE_VERILOG_ANALYSIS_MODULE_INSTANTIATION_H_
