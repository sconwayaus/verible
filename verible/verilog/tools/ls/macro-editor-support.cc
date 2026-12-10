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

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "verible/common/lsp/lsp-protocol-enums.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/strings/line-column-map.h"
#include "verible/common/strings/utf8.h"
#include "verible/common/text/macro-definition.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/token-stream-view.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/parser/verilog-lexer.h"
#include "verible/verilog/parser/verilog-token-enum.h"
#include "verible/verilog/preprocessor/verilog-preprocess.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"
#include "verible/verilog/tools/ls/macro-navigation.h"
#include "verible/verilog/tools/ls/verilog-language-server.h"

namespace verilog {
namespace {

std::optional<std::string_view> MacroTokenAt(std::string_view text,
                                             std::size_t offset,
                                             bool include_end) {
  VerilogLexer lexer(text);
  for (auto token = lexer.DoNextToken(); !token.isEOF();
       token = lexer.DoNextToken()) {
    const auto start = static_cast<std::size_t>(token.left(text));
    if (offset < start) break;
    const auto end = static_cast<std::size_t>(token.right(text));
    if (offset > end || (!include_end && offset == end)) continue;
    switch (token.token_enum()) {
      case MacroIdentifier:
      case MacroIdItem:
      case MacroCallId:
      case MacroNumericWidth:
        return token.text();
      case MacroArg:
        return MacroTokenAt(token.text(), offset - start, include_end);
      case TK_OTHER:
        // The lexer emits a bare backtick as an invalid token while typing.
        if (token.text() == "`") return token.text();
        break;
      default:
        break;
    }
  }
  return std::nullopt;
}

std::optional<std::size_t> ByteOffset(const verible::TextStructureView &text,
                                      verible::lsp::Position position) {
  if (position.line < 0 || position.character < 0 ||
      static_cast<std::size_t>(position.line) >= text.Lines().size()) {
    return std::nullopt;
  }
  const auto line = text.Lines()[position.line];
  if (line.find('`') == std::string_view::npos) return std::nullopt;
  const auto column = verible::utf16_column_to_byte(line, position.character);
  if (!column) return std::nullopt;
  return text.GetLineColumnMap().OffsetAtLine(position.line) + *column;
}

verible::lsp::Range RangeOnLine(const verible::TextStructureView &text,
                                int line, std::size_t start, std::size_t end) {
  const auto source = text.Contents();
  const std::size_t line_start = text.GetLineColumnMap().OffsetAtLine(line);
  return {
      .start = {.line = line,
                .character = verible::utf16_len(
                    source.substr(line_start, start - line_start))},
      .end = {.line = line,
              .character = verible::utf16_len(
                  source.substr(line_start, end - line_start))},
  };
}

std::string_view MacroDeclarationText(const verible::TextStructureView &text,
                                      verible::lsp::Position name) {
  const auto source = text.Contents();
  VerilogLexer lexer(source);
  std::size_t directive_start = 0;
  bool matching_definition = false;
  for (auto token = lexer.DoNextToken(); !token.isEOF();
       token = lexer.DoNextToken()) {
    if (token.token_enum() == PP_define) {
      directive_start = token.left(source);
      matching_definition = false;
    } else if (token.token_enum() == PP_Identifier) {
      const auto position = text.GetLineColAtOffset(token.left(source));
      matching_definition |=
          position.line == name.line && position.column == name.character;
    } else if (token.token_enum() == PP_define_body && matching_definition) {
      return absl::StripTrailingAsciiWhitespace(source.substr(
          directive_start, token.right(source) - directive_start));
    }
  }
  return {};
}

}  // namespace

std::optional<std::vector<verible::lsp::CompletionItem>>
VerilogLanguageServer::CompleteMacros(
    const verible::lsp::CompletionParams &params) const {
  if (completion_error_ && completion_error_->load() != 0) {
    return std::vector<verible::lsp::CompletionItem>{};
  }
  const auto *tracker =
      parsed_buffers_.FindBufferTrackerOrNull(params.textDocument.uri);
  if (!tracker) return std::nullopt;
  const auto buffer = tracker->current();
  if (!buffer) return std::nullopt;

  const auto &text = buffer->parser().Data();
  const auto cursor = ByteOffset(text, params.position);
  if (!cursor) return std::nullopt;
  const std::string_view source = text.Contents();
  const auto macro = MacroTokenAt(source, *cursor, /*include_end=*/true);
  if (!macro) return std::nullopt;

  const std::size_t start = macro->data() - source.data();
  if (*cursor <= start) return std::nullopt;
  const std::size_t name_start = start + 1;
  const auto prefix = source.substr(name_start, *cursor - name_start);
  const auto range = RangeOnLine(text, params.position.line, name_start,
                                 start + macro->size());

  // Use the active definition table just before the edited token. The latest
  // buffer may have parser errors or contain a redefinition after the cursor.
  VerilogLexer lexer(source.substr(0, start));
  verible::TokenSequence tokens;
  do {
    tokens.push_back(lexer.DoNextToken());
  } while (!tokens.back().isEOF());
  verible::TokenStreamView stream;
  verible::InitTokenStreamView(tokens, &stream);
  VerilogPreprocess scanner(
      {.filter_branches = true, .collect_macro_bindings = true});
  const auto data = scanner.ScanStream(stream);

  std::vector<verible::lsp::CompletionItem> items;
  for (const auto &[name, definition] : data.macro_definitions) {
    if (!name.starts_with(prefix)) continue;
    verible::lsp::CompletionItem item;
    item.label = name;
    item.kind = static_cast<int>(verible::lsp::CompletionItemKind::kConstant);
    item.sortText = name;
    item.textEdit.range = range;
    item.textEdit.newText = name;
    item.detail =
        absl::StripAsciiWhitespace(definition.DefinitionText().text());
    item.has_detail = !item.detail.empty();
    items.push_back(std::move(item));
  }
  return items;
}

std::optional<verible::lsp::Hover> VerilogLanguageServer::HoverOnMacro(
    const verible::lsp::HoverParams &params) {
  const auto *tracker =
      parsed_buffers_.FindBufferTrackerOrNull(params.textDocument.uri);
  if (!tracker) return std::nullopt;
  const auto buffer = tracker->current();
  if (!buffer) return std::nullopt;

  const auto &text = buffer->parser().Data();
  const auto cursor = ByteOffset(text, params.position);
  if (!cursor) return std::nullopt;
  const auto macro =
      MacroTokenAt(text.Contents(), *cursor, /*include_end=*/false);
  if (!macro || macro->size() == 1) return std::nullopt;
  const std::size_t start = macro->data() - text.Contents().data();
  const std::size_t end = start + macro->size();

  // The navigation index uses Verible's source columns, while LSP positions
  // are measured in UTF-16 code units.
  const auto position = text.GetLineColAtOffset(*cursor);
  const verible::lsp::TextDocumentPositionParams lookup{
      .textDocument = params.textDocument,
      .position = {.line = position.line, .character = position.column},
  };
  const auto definitions =
      ScanMacroNavigation(params.textDocument.uri).DefinitionsAt(lookup);
  if (!definitions) return std::nullopt;
  for (const auto &definition : *definitions) {
    if (definition.uri != params.textDocument.uri) continue;
    const auto declaration = MacroDeclarationText(text, definition.range.start);
    if (declaration.empty()) continue;

    verible::lsp::Hover hover;
    hover.contents.value =
        absl::StrCat("```systemverilog\n", declaration, "\n```");
    hover.range = RangeOnLine(text, params.position.line, start, end);
    hover.has_range = true;
    return hover;
  }
  return std::nullopt;
}

}  // namespace verilog
