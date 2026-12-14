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

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol-enums.h"
#include "verible/common/lsp/lsp-protocol-operators.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/strings/line-column-map.h"
#include "verible/common/strings/utf8.h"
#include "verible/common/text/macro-definition.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/util/file-util.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/parser/verilog-lexer.h"
#include "verible/verilog/parser/verilog-token-classifications.h"
#include "verible/verilog/parser/verilog-token-enum.h"
#include "verible/verilog/preprocessor/verilog-preprocess.h"
#include "verible/verilog/tools/ls/hover.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"
#include "verible/verilog/tools/ls/macro-navigation.h"
#include "verible/verilog/tools/ls/verilog-language-server.h"

namespace verilog {
namespace {

std::optional<verible::TokenInfo> MacroTokenAt(std::string_view text,
                                             std::size_t offset,
                                             bool include_end,
                                             bool allow_declaration = false) {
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
        return token;
      case PP_Identifier:
        if (allow_declaration) return token;
        break;
      case MacroArg:
        return MacroTokenAt(token.text(), offset - start, include_end);
      case TK_OTHER:
        // The lexer emits a bare backtick as an invalid token while typing.
        if (token.text() == "`") return token;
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

std::string MacroParameterLabel(const verible::MacroParameterInfo &formal) {
  if (formal.HasDefaultText()) {
    return absl::StrCat(formal.name.text(), " = ", formal.default_value.text());
  }
  return std::string(formal.name.text());
}

std::string MacroSignature(
    std::string_view name,
    const std::vector<verible::MacroParameterInfo> &parameters) {
  std::string label = absl::StrCat(name, "(");
  std::string_view separator;
  for (const auto &formal : parameters) {
    absl::StrAppend(&label, separator, MacroParameterLabel(formal));
    separator = ", ";
  }
  absl::StrAppend(&label, ")");
  return label;
}

void AppendMacroCallCompletion(const verible::MacroDefinition &definition,
                               bool snippets,
                               verible::lsp::CompletionItem *item) {
  if (!snippets || definition.Parameters().empty()) {
    item->textEdit.newText += "()";
    return;
  }

  item->textEdit.newText += '(';
  size_t index = 0;
  for (const auto &formal : definition.Parameters()) {
    if (index > 0) item->textEdit.newText += ", ";
    absl::StrAppend(&item->textEdit.newText, "${", ++index, ":");
    for (const char ch : formal.name.text()) {
      if (ch == '\\' || ch == '$' || ch == '}') item->textEdit.newText += '\\';
      item->textEdit.newText += ch;
    }
    item->textEdit.newText += '}';
  }
  item->textEdit.newText += ')';
  item->insertTextFormat =
      static_cast<int>(verible::lsp::InsertTextFormat::kSnippet);
  item->has_insertTextFormat = true;
}

struct MacroArguments {
  size_t open;
  size_t end;
  std::vector<size_t> commas;
  std::vector<std::string_view> actuals;
};

// Use the lexer's opaque MacroArg tokens so commas in nested calls,
// concatenations and strings stay part of the containing argument.
MacroArguments ReadMacroArguments(std::string_view source,
                                  const verible::TokenInfo &name) {
  MacroArguments arguments{.open = static_cast<size_t>(name.right(source)),
                           .end = source.size(),
                           .commas = {},
                           .actuals = {std::string_view{}}};
  VerilogLexer lexer(source.substr(name.left(source)));
  lexer.DoNextToken();  // Consume the macro name.
  for (auto token = lexer.DoNextToken(); !token.isEOF();
       token = lexer.DoNextToken()) {
    switch (token.token_enum()) {
      case '(':
        arguments.open = token.left(source);
        break;
      case ',':
        arguments.commas.push_back(token.left(source));
        arguments.actuals.emplace_back();
        break;
      case MacroArg:
        arguments.actuals.back() = token.text();
        break;
      case ')':
      case MacroCallCloseToEndLine:
        arguments.end = token.left(source);
        return arguments;
      default:
        break;
    }
  }
  return arguments;
}

const std::vector<verible::MacroParameterInfo> *MacroCallParameters(
    const VerilogPreprocessData &data,
    const VerilogPreprocessData::MacroInvocation &call) {
  if (!call.definition || call.invocation.token_enum() != MacroCallId) {
    return nullptr;
  }
  const auto it =
      data.macro_call_parameters.find(call.definition->text().data());
  return it == data.macro_call_parameters.end() ? nullptr : &it->second;
}

std::string_view MacroDeclarationText(const verible::TextStructureView &text,
                                      verible::lsp::Position name) {
  const auto source = text.Contents();
  std::size_t directive_start = 0;
  bool matching_definition = false;
  for (const auto &token : text.TokenStream()) {
    if (token.token_enum() == PP_define) {
      directive_start = token.left(source);
      matching_definition = false;
    } else if (token.token_enum() == PP_Identifier) {
      const auto position = text.GetLineColAtOffset(token.left(source));
      matching_definition |=
          position.line == name.line && position.column == name.character;
    } else if (token.token_enum() == PP_define_body && matching_definition) {
      const auto body = token.text();
      auto end = token.left(source);
      VerilogLexer body_lexer(body);
      for (auto part = body_lexer.DoNextToken(); !part.isEOF();
           part = body_lexer.DoNextToken()) {
        const auto kind = static_cast<verilog_tokentype>(part.token_enum());
        if (!IsComment(kind) && !IsWhitespace(kind)) {
          end = token.left(source) + part.right(body);
        }
      }
      return absl::StripTrailingAsciiWhitespace(
          source.substr(directive_start, end - directive_start));
    }
  }
  return {};
}

}  // namespace

std::optional<std::vector<verible::lsp::CompletionItem>>
VerilogLanguageServer::CompleteMacros(
    const verible::lsp::CompletionParams &params) {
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
  if (!cursor || !absl::StrContains(text.Lines()[params.position.line], '`')) {
    return std::nullopt;
  }
  const std::string_view source = text.Contents();
  const auto macro = MacroTokenAt(source, *cursor, /*include_end=*/true);
  if (!macro) return std::nullopt;

  const std::size_t start = macro->text().data() - source.data();
  if (*cursor <= start) return std::nullopt;
  const std::size_t name_start = start + 1;
  const auto prefix = source.substr(name_start, *cursor - name_start);
  const auto range = RangeOnLine(text, params.position.line, name_start,
                                 start + macro->text().size());

  // Use the active definition table just before the edited token. The latest
  // buffer may have parser errors or contain a redefinition after the cursor.
  const auto data =
      ScanMacros(params.textDocument.uri, source.substr(0, start));

  std::vector<verible::lsp::CompletionItem> items;
  for (const auto &[name, definition] : data.macro_definitions) {
    if (!name.starts_with(prefix)) continue;
    verible::lsp::CompletionItem item;
    item.label = name;
    item.kind = static_cast<int>(
        definition.IsCallable() ? verible::lsp::CompletionItemKind::kFunction
                                : verible::lsp::CompletionItemKind::kConstant);
    item.sortText = name;
    item.textEdit.range = range;
    item.textEdit.newText = name;
    const auto body =
        absl::StripAsciiWhitespace(definition.DefinitionText().text());
    if (definition.IsCallable()) {
      item.detail =
          MacroSignature(absl::StrCat("`", name), definition.Parameters());
      if (!body.empty()) absl::StrAppend(&item.detail, " ", body);
      if (macro->token_enum() != MacroCallId) {
        AppendMacroCallCompletion(definition, completion_capabilities_.snippets,
                                  &item);
      }
    } else {
      item.detail = body;
    }
    item.has_detail = !item.detail.empty();
    items.push_back(std::move(item));
  }
  return items;
}

std::optional<verible::lsp::SignatureHelp>
VerilogLanguageServer::GetMacroSignatureHelp(
    const verible::lsp::TextDocumentPositionParams &params) {
  const auto *tracker =
      parsed_buffers_.FindBufferTrackerOrNull(params.textDocument.uri);
  const auto buffer = tracker ? tracker->current() : nullptr;
  if (!buffer) return std::nullopt;

  const auto &text = buffer->parser().Data();
  const auto source = text.Contents();
  const auto cursor = ByteOffset(text, params.position);
  if (!cursor || !absl::StrContains(source.substr(0, *cursor), '`')) {
    return std::nullopt;
  }
  const auto data = ScanMacros(params.textDocument.uri, source);

  // Nested calls are recorded after their enclosing call.
  for (auto it = data.macro_invocations.rbegin();
       it != data.macro_invocations.rend(); ++it) {
    const auto &name = it->invocation;
    if (!text.ContainsText(name.text()) ||
        static_cast<size_t>(name.right(source)) >= *cursor) {
      continue;
    }
    const auto *formals = MacroCallParameters(data, *it);
    if (!formals) continue;
    const auto arguments = ReadMacroArguments(source, name);
    if (*cursor <= arguments.open || *cursor > arguments.end) continue;

    verible::lsp::SignatureInformation signature{
        .label = MacroSignature(name.text(), *formals)};
    for (const auto &formal : *formals) {
      signature.parameters.push_back({.label = MacroParameterLabel(formal)});
    }
    verible::lsp::SignatureHelp help{.signatures = {std::move(signature)}};
    const auto active = std::lower_bound(arguments.commas.begin(),
                                         arguments.commas.end(), *cursor);
    const auto index = static_cast<size_t>(active - arguments.commas.begin());
    if (index < formals->size()) {
      help.activeParameter = static_cast<int>(index);
      help.has_activeParameter = true;
    }
    return help;
  }
  return std::nullopt;
}

void VerilogLanguageServer::AppendMacroInlayHints(
    const verible::lsp::InlayHintParams &params,
    std::vector<verible::lsp::InlayHint> *hints) {
  const auto *tracker =
      parsed_buffers_.FindBufferTrackerOrNull(params.textDocument.uri);
  const auto buffer = tracker ? tracker->current() : nullptr;
  if (!buffer) return;

  const auto &text = buffer->parser().Data();
  const auto source = text.Contents();
  if (!absl::StrContains(source, '`')) return;
  const auto data = ScanMacros(params.textDocument.uri, source);
  for (const auto &call : data.macro_invocations) {
    const auto &name = call.invocation;
    const auto *formals = MacroCallParameters(data, call);
    if (!formals || formals->empty() || !text.ContainsText(name.text()))
      continue;
    if (text.GetRangeForToken(name).start.line > params.range.end.line)
      continue;

    const auto arguments = ReadMacroArguments(source, name);
    const auto count = std::min(formals->size(), arguments.actuals.size());
    for (size_t i = 0; i < count; ++i) {
      const auto actual = arguments.actuals[i];
      const auto formal = (*formals)[i].name.text();
      if (actual.empty()) continue;

      VerilogLexer lexer(actual);
      auto first = lexer.DoNextToken();
      const auto trivia = [](const verible::TokenInfo &token) {
        const auto kind = static_cast<verilog_tokentype>(token.token_enum());
        return IsWhitespace(kind) || IsComment(kind);
      };
      while (trivia(first)) {
        first = lexer.DoNextToken();
      }
      if (first.isEOF() || absl::StripTrailingAsciiWhitespace(
                               actual.substr(first.left(actual))) == formal) {
        continue;
      }
      const auto start = text.GetRangeForToken(first).start;
      const verible::lsp::Position position{
          .line = start.line,
          .character = static_cast<int>(verible::utf16_len(
              text.Lines()[start.line].substr(0, start.column)))};
      if (position < params.range.start || position >= params.range.end)
        continue;
      hints->push_back({.position = position,
                        .label = absl::StrCat(formal, ":"),
                        .kind = verible::lsp::InlayHintKind::kParameter,
                        .has_kind = true,
                        .paddingRight = true,
                        .has_paddingRight = true});
    }
  }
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
  if (!cursor || !absl::StrContains(text.Lines()[params.position.line], '`')) {
    return std::nullopt;
  }
  const auto macro =
      MacroTokenAt(text.Contents(), *cursor, /*include_end=*/false,
                   /*allow_declaration=*/true);
  if (!macro || macro->text() == "`") return std::nullopt;
  const std::size_t start = macro->text().data() - text.Contents().data();
  const std::size_t end = start + macro->text().size();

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
    std::string contents;
    std::string_view definition_source;
    const auto *definition_tracker =
        parsed_buffers_.FindBufferTrackerOrNull(definition.uri);
    const auto definition_buffer =
        definition_tracker ? definition_tracker->current() : nullptr;
    if (definition_buffer) {
      definition_source = definition_buffer->parser().Data().Contents();
    } else {
      auto from_disk = verible::file::GetContentAsString(
          verible::lsp::LSPUriToPath(definition.uri));
      if (!from_disk.ok()) continue;
      contents = std::move(*from_disk);
      definition_source = contents;
    }

    verible::TextStructureView definition_text(definition_source);
    VerilogLexer lexer(definition_source);
    auto &tokens = definition_text.MutableTokenStream();
    do {
      tokens.push_back(lexer.DoNextToken());
    } while (!tokens.back().isEOF());
    const auto declaration =
        MacroDeclarationText(definition_text, definition.range.start);
    if (declaration.empty()) continue;

    verible::lsp::Hover hover;
    hover.contents.value =
        absl::StrCat("```systemverilog\n", declaration, "\n```");
    const auto documentation =
        FormatLeadingHoverDocumentation(definition_text, declaration);
    if (!documentation.empty()) {
      absl::StrAppend(&hover.contents.value, "\n\n", documentation);
    }
    hover.range = RangeOnLine(text, params.position.line, start, end);
    hover.has_range = true;
    return hover;
  }
  return std::nullopt;
}

}  // namespace verilog
