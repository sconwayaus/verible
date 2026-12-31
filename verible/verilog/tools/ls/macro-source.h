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

#ifndef VERIBLE_VERILOG_TOOLS_LS_MACRO_SOURCE_H_
#define VERIBLE_VERILOG_TOOLS_LS_MACRO_SOURCE_H_

#include <filesystem>
#include <string_view>

#include "verible/verilog/preprocessor/verilog-preprocess.h"

namespace verilog {

class BufferTrackerContainer;
class VerilogProject;

std::filesystem::path AbsoluteMacroPath(const std::filesystem::path &path);
VerilogPreprocess::MacroIncludeOpener MacroIncludeOpener(
    const VerilogProject *project, const BufferTrackerContainer &buffers);

}  // namespace verilog

#endif  // VERIBLE_VERILOG_TOOLS_LS_MACRO_SOURCE_H_
