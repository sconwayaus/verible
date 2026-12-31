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

#include <filesystem>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol-operators.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/token-stream-view.h"
#include "verible/common/util/file-util.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/parser/verilog-lexer.h"
#include "verible/verilog/preprocessor/verilog-preprocess.h"
#include "verible/verilog/tools/ls/lsp-conversion.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"
#include "verible/verilog/tools/ls/macro-source.h"
#include "verible/verilog/tools/ls/symbol-table-handler.h"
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

MacroNavigation BuildMacroNavigation(const std::string &uri,
                                     const verible::TextStructureView &text,
                                     const VerilogPreprocessData &data) {
  struct Source {
    std::string uri;
    const verible::TextStructureView *text;
  };
  std::map<const char *, Source> sources;
  sources.try_emplace(text.Contents().data(), Source{uri, &text});
  for (const auto &include : data.macro_include_sources) {
    const auto &source = include.text->Data();
    sources.try_emplace(
        source.Contents().data(),
        Source{verible::lsp::PathToLSPUri(include.path), &source});
  }

  const auto locate =
      [&sources](const verible::TokenInfo &token) -> std::optional<Location> {
    const auto after = sources.upper_bound(token.text().data());
    if (after == sources.begin()) return std::nullopt;
    const Source &source = std::prev(after)->second;
    if (!source.text->ContainsText(token.text())) return std::nullopt;
    Location location;
    location.uri = source.uri;
    location.range = RangeFromLineColumn(source.text->GetRangeForToken(token));
    return location;
  };
  MacroNavigation navigation;
  for (const auto &call : data.macro_invocations) {
    if (auto invocation = locate(call.invocation)) {
      navigation.invocations.push_back(
          {std::move(*invocation),
           call.definition ? locate(*call.definition) : std::nullopt});
    }
  }
  for (const auto &declaration : data.macro_declarations) {
    if (auto location = locate(declaration)) {
      navigation.declarations.push_back(std::move(*location));
    }
  }
  return navigation;
}

}  // namespace

VerilogPreprocessData VerilogLanguageServer::ScanMacros(
    const std::string &uri, std::string_view source) {
  const std::string path = verible::lsp::LSPUriToPath(uri);
  const auto open = MacroIncludeOpener(
      symbol_table_handler_.ProjectForNavigation(), parsed_buffers_);
  // Read the current source even when it is not yet parseable. Keep the EOF
  // token so an incomplete directive can be diagnosed by the preprocessor.
  verible::TokenSequence tokens;
  VerilogLexer lexer(source);
  do {
    tokens.push_back(lexer.DoNextToken());
  } while (!tokens.back().isEOF());
  verible::TokenStreamView stream;
  verible::InitTokenStreamView(tokens, &stream);

  VerilogPreprocess scanner(
      {.filter_branches = true, .collect_macro_bindings = true});
  return scanner.ScanMacroBindings(stream, AbsoluteMacroPath(path).string(),
                                   open);
}

MacroNavigation VerilogLanguageServer::ScanMacroNavigation(
    const std::string &uri) {
  if (const auto *tracker = parsed_buffers_.FindBufferTrackerOrNull(uri)) {
    if (const auto buffer = tracker->current()) {
      const auto &text = buffer->parser().Data();
      return BuildMacroNavigation(uri, text, ScanMacros(uri, text.Contents()));
    }
  }
  const std::string path = verible::lsp::LSPUriToPath(uri);
  if (path.empty() || verible::file::IsStdin(path)) return {};
  const auto contents = verible::file::GetContentAsString(path);
  if (!contents.ok()) return {};
  return BuildMacroNavigation(uri, verible::TextStructureView(*contents),
                              ScanMacros(uri, *contents));
}

}  // namespace verilog
