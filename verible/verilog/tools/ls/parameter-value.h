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

#ifndef VERIBLE_VERILOG_TOOLS_LS_PARAMETER_VALUE_H_
#define VERIBLE_VERILOG_TOOLS_LS_PARAMETER_VALUE_H_

#include <cstdint>
#include <optional>

#include "verible/verilog/analysis/symbol-table.h"

namespace verilog {

// Evaluates supported integer parameter defaults in their declaration scope.
std::optional<int64_t> ResolveParameterDefault(
    const SymbolTableNode &parameter);

}  // namespace verilog

#endif  // VERILOG_TOOLS_LS_PARAMETER_VALUE_H_
