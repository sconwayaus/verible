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

#include <string>
#include <string_view>
#include <vector>

#include "verible/common/strings/line-column-map.h"

namespace verilog {
class SymbolTable;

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
