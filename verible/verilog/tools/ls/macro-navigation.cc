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

#include "verible/verilog/tools/ls/macro-navigation.h"

#include <optional>
#include <string>
#include <vector>

#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol-operators.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/token-stream-view.h"
#include "verible/common/util/file-util.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/parser/verilog-lexer.h"
#include "verible/verilog/preprocessor/verilog-preprocess.h"
#include "verible/verilog/tools/ls/lsp-conversion.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"
#include "verible/verilog/tools/ls/verilog-language-server.h"

namespace verilog {

using verible::lsp::Location;
using verible::lsp::TextDocumentPositionParams;

std::optional<std::vector<Location>> MacroNavigation::DefinitionsAt(
    const TextDocumentPositionParams &params) const {
  const auto contains_cursor = [&params](const Location &location) {
    return location.uri == params.textDocument.uri &&
           params.position >= location.range.start &&
           params.position < location.range.end;
  };
  std::vector<Location> definitions;
  const auto add = [&definitions](const Location &definition) {
    for (const auto &existing : definitions) {
      if (existing.uri == definition.uri &&
          existing.range.start == definition.range.start &&
          existing.range.end == definition.range.end) {
        return;
      }
    }
    definitions.push_back(definition);
  };
  bool on_macro = false;
  for (const auto &call : invocations) {
    if (!contains_cursor(call.invocation)) continue;
    on_macro = true;
    if (call.definition) add(*call.definition);
  }
  for (const auto &declaration : declarations) {
    if (!contains_cursor(declaration)) continue;
    on_macro = true;
    add(declaration);
  }
  if (!on_macro) return std::nullopt;
  return definitions;
}

namespace {

MacroNavigation ScanSource(const std::string &uri,
                           const verible::TextStructureView &text) {
  // Read the current source even when it is not yet parseable. Keep the EOF
  // token so an incomplete directive can be diagnosed by the preprocessor.
  verible::TokenSequence tokens;
  VerilogLexer lexer(text.Contents());
  do {
    tokens.push_back(lexer.DoNextToken());
  } while (!tokens.back().isEOF());
  verible::TokenStreamView stream;
  verible::InitTokenStreamView(tokens, &stream);

  VerilogPreprocess scanner(
      {.filter_branches = true, .collect_macro_bindings = true});
  const auto data = scanner.ScanStream(stream);
  const auto locate = [&uri, &text](const verible::TokenInfo &token) {
    Location location;
    location.uri = uri;
    location.range = RangeFromLineColumn(text.GetRangeForToken(token));
    return location;
  };
  MacroNavigation navigation;
  for (const auto &call : data.macro_invocations) {
    navigation.invocations.push_back(
        {locate(call.invocation),
         call.definition ? std::make_optional(locate(*call.definition))
                         : std::nullopt});
  }
  for (const auto &declaration : data.macro_declarations) {
    navigation.declarations.push_back(locate(declaration));
  }
  return navigation;
}

}  // namespace

MacroNavigation VerilogLanguageServer::ScanMacroNavigation(
    const std::string &uri) {
  if (const auto *tracker = parsed_buffers_.FindBufferTrackerOrNull(uri)) {
    if (const auto buffer = tracker->current()) {
      return ScanSource(uri, buffer->parser().Data());
    }
  }
  const std::string path = verible::lsp::LSPUriToPath(uri);
  if (path.empty() || verible::file::IsStdin(path)) return {};
  const auto contents = verible::file::GetContentAsString(path);
  if (!contents.ok()) return {};
  return ScanSource(uri, verible::TextStructureView(*contents));
}

}  // namespace verilog
