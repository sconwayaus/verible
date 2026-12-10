// Copyright 2023 The Verible Authors.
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

#include "verible/verilog/tools/ls/hover.h"

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/strings/comment-utils.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-context-visitor.h"
#include "verible/common/text/tree-utils.h"
#include "verible/common/util/casts.h"
#include "verible/common/util/range.h"
#include "verible/verilog/CST/seq-block.h"
#include "verible/verilog/CST/type.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/symbol-table.h"
#include "verible/verilog/parser/verilog-token-enum.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"
#include "verible/verilog/tools/ls/parameter-value.h"
#include "verible/verilog/tools/ls/symbol-table-handler.h"

namespace verilog {

namespace {

using verible::Symbol;
using verible::SyntaxTreeLeaf;
using verible::SyntaxTreeNode;
using verible::TreeContextVisitor;

std::string_view HoverSymbolKind(const SymbolTableNode &symbol) {
  const auto &info = symbol.Value();
  if (info.metatype == SymbolMetaType::kEnumConstant) return "enum value";
  if (info.metatype != SymbolMetaType::kDataNetVariableInstance) {
    return SymbolMetaTypeAsString(info.metatype);
  }

  const auto owner = symbol.Parent()->Value().metatype;
  if (info.is_port_identifier || info.is_ansi_port ||
      !info.declared_type.direction.empty()) {
    if (owner == SymbolMetaType::kFunction || owner == SymbolMetaType::kTask) {
      return "parameter";
    }
    return "port";
  }
  const auto *syntax = verible::MaybeNode(info.syntax_origin);
  if (syntax && syntax->MatchesTagAnyOf({NodeEnum::kGateInstance,
                                         NodeEnum::kPrimitiveGateInstance})) {
    return "instance";
  }
  if (info.declaration_syntax &&
      info.declaration_syntax->MatchesTag(NodeEnum::kNetDeclaration)) {
    return "net";
  }
  switch (owner) {
    case SymbolMetaType::kClass:
    case SymbolMetaType::kStruct:
    case SymbolMetaType::kUnion:
      return "field";
    case SymbolMetaType::kModule:
    case SymbolMetaType::kInterface:
    case SymbolMetaType::kGenerate:
    case SymbolMetaType::kGenerateLoop:
    case SymbolMetaType::kProceduralBlock:
    case SymbolMetaType::kLoopScope:
    case SymbolMetaType::kFunction:
    case SymbolMetaType::kTask:
      return "local variable";
    default:
      return "variable";
  }
}

std::string EnumConstantType(const SymbolTableNode &constant) {
  const auto &enum_type = *constant.Parent();
  const auto &info = enum_type.Value();
  if (!info.defining_typedef.empty()) {
    const auto &owner = *enum_type.Parent();
    if (owner.Value().metatype == SymbolMetaType::kPackage) {
      return absl::StrCat(*owner.Key(), "::", info.defining_typedef);
    }
    return std::string(info.defining_typedef);
  }

  const auto header = GetAggregateTypeHeader(info.syntax_origin);
  return header.empty() ? "enum" : std::string(header);
}

std::string_view WrittenType(const SymbolInfo &info) {
  const auto &type = info.declared_type;
  if (type.syntax_origin) {
    if (info.declaration_syntax &&
        info.declaration_syntax->MatchesTag(NodeEnum::kNetDeclaration)) {
      // The parser puts the net keyword and an explicit data type in separate
      // nodes. Include both when the symbol points at the second one.
      return verible::StringSpanOfSymbol(*info.declaration_syntax->front(),
                                         *type.syntax_origin);
    }
    const auto text = verible::StringSpanOfSymbol(*type.syntax_origin);
    if (!text.empty()) return text;
  }
  for (const auto *specification : type.type_specifications) {
    if (!specification) continue;
    const auto text = verible::StringSpanOfSymbol(*specification);
    if (!text.empty()) return text;
  }
  return {};
}

const SymbolTableNode *FindAggregateType(const SymbolTableNode *declared_type) {
  std::set<const SymbolTableNode *> visited;
  for (const auto *type = declared_type; type && visited.insert(type).second;
       type = LookupDeclaredType(*type)) {
    switch (type->Value().metatype) {
      case SymbolMetaType::kStruct:
      case SymbolMetaType::kUnion:
      case SymbolMetaType::kEnumType:
        return type;
      case SymbolMetaType::kTypeAlias:
        break;
      default:
        return nullptr;
    }
  }
  return nullptr;
}

void AppendSystemVerilogBlock(std::string_view code, std::string *markdown) {
  std::string fence = "```";
  while (code.find(fence) != std::string_view::npos) fence += '`';
  absl::StrAppend(markdown, fence, "systemverilog\n", code, "\n", fence);
}

void AppendWrittenValue(const SymbolInfo &info, std::string *details) {
  if (!info.initializer) return;
  const auto value = verible::StringSpanOfSymbol(*info.initializer);
  if (value.empty()) return;
  absl::StrAppend(details, details->empty() ? "" : "\n\n", "Written value:");
  if (value.find('\n') != std::string_view::npos) {
    absl::StrAppend(details, "\n\n");
    AppendSystemVerilogBlock(value, details);
    return;
  }
  std::string delimiter = "`";
  while (value.find(delimiter) != std::string_view::npos) delimiter += '`';
  const auto padding =
      value.starts_with('`') || value.ends_with('`') ? " " : "";
  absl::StrAppend(details, " ", delimiter, padding, value, padding, delimiter);
}

std::string HoverSymbolDetails(const SymbolTableNode &symbol) {
  const auto &info = symbol.Value();
  if (info.metatype == SymbolMetaType::kEnumConstant) {
    auto details = absl::StrCat("Type: ", EnumConstantType(symbol));
    AppendWrittenValue(info, &details);
    return details;
  }

  const auto &type = info.declared_type;
  const auto *declared_type = LookupDeclaredType(symbol);
  const auto *aggregate_type = FindAggregateType(declared_type);
  const auto aggregate =
      aggregate_type && !aggregate_type->Value().defining_typedef.empty()
          ? GetAggregateTypeHeader(aggregate_type->Value().syntax_origin)
          : std::string_view{};
  const bool defines_aggregate =
      !aggregate.empty() && info.metatype == SymbolMetaType::kTypeAlias &&
      declared_type && declared_type->Value().defining_typedef == *symbol.Key();
  const auto written_type = defines_aggregate ? aggregate : WrittenType(info);
  std::string details;
  if (!type.port_kind.empty() || !written_type.empty()) {
    absl::StrAppend(&details, "Type: ", type.port_kind,
                    !type.port_kind.empty() && !written_type.empty() ? " " : "",
                    written_type);
  } else if (type.implicit || !type.direction.empty()) {
    details = "Type: (implicit)";
  }
  if (!type.direction.empty()) {
    absl::StrAppend(&details, "\n\nDirection: ", type.direction);
  }
  if (!aggregate.empty() && !defines_aggregate) {
    absl::StrAppend(&details, "\n\nDefined as: typedef ", aggregate);
  }
  if (type.unpacked_dimensions) {
    const auto dimensions =
        verible::StringSpanOfSymbol(*type.unpacked_dimensions);
    if (!dimensions.empty()) {
      absl::StrAppend(&details, details.empty() ? "" : "\n\n",
                      "Unpacked dimensions: ", dimensions);
    }
  }
  if (info.metatype == SymbolMetaType::kParameter) {
    AppendWrittenValue(info, &details);
    if (const auto resolved = ResolveParameterDefault(symbol)) {
      const auto decimal = absl::StrCat(*resolved);
      if (decimal != verible::StringSpanOfSymbol(*info.initializer)) {
        absl::StrAppend(&details, "\n\nResolved default: `", decimal, "`");
      }
    }
  }
  if (aggregate_type &&
      aggregate_type->Value().metatype == SymbolMetaType::kStruct &&
      (info.metatype == SymbolMetaType::kTypeAlias ||
       info.metatype == SymbolMetaType::kDataNetVariableInstance)) {
    const auto *structure = aggregate_type->Value().syntax_origin;
    if (structure) {
      absl::StrAppend(&details, details.empty() ? "" : "\n\n", "Members\n\n");
      AppendSystemVerilogBlock(verible::StringSpanOfSymbol(*structure),
                               &details);
    }
  }
  return details;
}

std::string HoverSubroutineSignature(const Symbol *declaration) {
  const auto *header = GetSubroutineHeader(declaration);
  if (!header) return {};
  std::string signature(verible::StringSpanOfSymbol(*header));

  // Legacy functions and tasks declare their arguments in the body.
  const auto *items =
      verible::GetSubtreeAsNode(*declaration, NodeEnum::kFunctionDeclaration, 1,
                                NodeEnum::kFunctionItemList);
  if (!items) {
    items = verible::GetSubtreeAsNode(*declaration, NodeEnum::kTaskDeclaration,
                                      1, NodeEnum::kStatementList);
  }
  if (items) {
    for (const auto &item : items->children()) {
      const auto *node = verible::MaybeNode(item.get());
      if (node && node->MatchesTag(NodeEnum::kTFPortDeclaration)) {
        absl::StrAppend(&signature, "\n  ", verible::StringSpanOfSymbol(*node));
      }
    }
  }
  return signature;
}

std::string_view StripLineComment(std::string_view comment) {
  auto text = verible::StripCommentAndSpacePadding(comment);
  if (text == "--") return {};
  if (text.starts_with("-- ")) {
    text.remove_prefix(3);
  }
  return text;
}

bool IsCommentSeparator(std::string_view comment) {
  return comment.starts_with("//") &&
         StripLineComment(comment).starts_with("----");
}

void AppendDocumentationLine(std::string_view line,
                             std::string *documentation) {
  const auto tag = line.substr(0, line.find_first_of(" \t"));
  if ((tag == "@param" || tag.starts_with("@param[") || tag == "@return" ||
       tag == "@returns") &&
      !documentation->empty() && !documentation->ends_with("\n\n")) {
    // A Markdown soft break renders adjacent tags on the same line.
    documentation->push_back('\n');
  }
  absl::StrAppend(documentation, line, "\n");
}

std::string HoverDocumentation(const SymbolInfo &info) {
  const auto *declaration =
      info.declaration_syntax ? info.declaration_syntax : info.syntax_origin;
  if (!declaration) return {};
  const auto comments = GetLeadingDeclarationComments(
      info, verible::StringSpanOfSymbol(*declaration));
  auto last = comments.end();
  if (last != comments.begin() && IsCommentSeparator(*(last - 1))) --last;
  auto first = last;
  while (first != comments.begin()) {
    if (IsCommentSeparator(*(first - 1))) break;
    --first;
  }

  std::string documentation;
  for (auto it = first; it != last; ++it) {
    if (it->starts_with("//")) {
      AppendDocumentationLine(StripLineComment(*it), &documentation);
      continue;
    }
    // Keep the text after the conventional leading asterisk on each line.
    for (auto line :
         absl::StrSplit(verible::StripCommentAndSpacePadding(*it), '\n')) {
      line = absl::StripLeadingAsciiWhitespace(line);
      if (line == "*") line = {};
      if (line.starts_with("* ")) line.remove_prefix(2);
      AppendDocumentationLine(absl::StripTrailingAsciiWhitespace(line),
                              &documentation);
    }
  }
  return std::string(absl::StripAsciiWhitespace(documentation));
}

// Finds names/labels of named blocks
class FindBeginLabel : public TreeContextVisitor {
 public:
  // Performs search of the label for end entry, based on its location in
  // string and tags
  std::string_view LabelSearch(const verible::ConcreteSyntaxTree &tree,
                               std::string_view substring, NodeEnum endtag,
                               NodeEnum begintag) {
    substring_ = substring;
    begintag_ = begintag;
    endtag_ = endtag;
    substring_found_ = false;
    finished_ = false;
    tree->Accept(this);
    return label_;
  }

 private:
  void Visit(const SyntaxTreeLeaf &leaf) final {
    if (verible::IsSubRange(leaf.get().text(), substring_)) {
      substring_found_ = true;
    }
  }

  void Visit(const SyntaxTreeNode &node) final {
    if (finished_) return;
    const std::unique_ptr<Symbol> *lastbegin = nullptr;
    for (const std::unique_ptr<Symbol> &child : node.children()) {
      if (!child) continue;
      if (child->Kind() == verible::SymbolKind::kLeaf &&
          node.Tag().tag == static_cast<int>(endtag_)) {
        Visit(verible::down_cast<const SyntaxTreeLeaf &>(*child));
        if (substring_found_) return;
      } else if (child->Tag().tag == static_cast<int>(begintag_)) {
        lastbegin = &child;
      } else if (child->Kind() == verible::SymbolKind::kNode) {
        Visit(verible::down_cast<const SyntaxTreeNode &>(*child));
        if (!label_.empty()) return;
        if (substring_found_) {
          if (!lastbegin) {
            finished_ = true;
            return;
          }
          const verible::TokenInfo *info = GetBeginLabelTokenInfo(**lastbegin);
          finished_ = true;
          if (!info) return;
          label_ = info->text();
          return;
        }
      }
      if (finished_) return;
    }
  }

  std::string_view substring_;
  NodeEnum endtag_;
  NodeEnum begintag_;
  std::string_view label_;
  bool substring_found_;
  bool finished_;
};

// Constructs a Hover message for the given location
class HoverBuilder {
 public:
  HoverBuilder(SymbolTableHandler *symbol_table_handler,
               const BufferTrackerContainer &tracker_container,
               const verible::lsp::HoverParams &params)
      : symbol_table_handler_(symbol_table_handler),
        tracker_container_(tracker_container),
        params_(params) {}

  verible::lsp::Hover Build() {
    std::optional<verible::TokenInfo> token =
        symbol_table_handler_->GetTokenAtTextDocumentPosition(
            params_, tracker_container_);
    if (!token) return {};
    verible::lsp::Hover response;
    switch (token->token_enum()) {
      case verilog_tokentype::TK_end:
        HoverInfoEndToken(&response, *token);
        break;
      default:
        HoverInfoIdentifier(&response, *token);
    }
    return response;
  }

 private:
  void HoverInfoEndToken(verible::lsp::Hover *response,
                         const verible::TokenInfo &token) {
    const verilog::BufferTracker *tracker =
        tracker_container_.FindBufferTrackerOrNull(params_.textDocument.uri);
    if (!tracker) return;
    std::shared_ptr<const ParsedBuffer> parsedbuffer = tracker->current();
    if (!parsedbuffer) return;
    const verible::ConcreteSyntaxTree &tree =
        parsedbuffer->parser().SyntaxTree();
    if (!tree) return;
    FindBeginLabel search;
    std::string_view label = search.LabelSearch(
        tree, token.text(), NodeEnum::kEnd, NodeEnum::kBegin);
    if (label.empty()) return;
    response->contents.value = "### End of block\n\n";
    absl::StrAppend(&response->contents.value, "---\n\nName: ", label,
                    "\n\n---");
  }

  void HoverInfoIdentifier(verible::lsp::Hover *response,
                           const verible::TokenInfo &token) {
    std::string_view symbol = token.text();
    const SymbolTableNode *node =
        symbol_table_handler_->FindDefinitionNode(symbol);
    if (!node) return;
    if (const auto *constant = GetEnumConstantDeclaration(*node)) {
      node = constant;
    }
    response->contents.value =
        absl::StrCat("### ", HoverSymbolKind(*node), " ", symbol, "\n\n");
    const auto signature =
        HoverSubroutineSignature(node->Value().syntax_origin);
    if (!signature.empty()) {
      AppendSystemVerilogBlock(signature, &response->contents.value);
      absl::StrAppend(&response->contents.value, "\n\n");
    }
    const auto details = HoverSymbolDetails(*node);
    if (!details.empty()) {
      absl::StrAppend(&response->contents.value, "---\n\n", details, "\n\n---");
    }
    const auto documentation = HoverDocumentation(node->Value());
    if (!documentation.empty()) {
      absl::StrAppend(&response->contents.value, details.empty() ? "" : "\n\n",
                      documentation);
    }
  }

  SymbolTableHandler *symbol_table_handler_;
  const BufferTrackerContainer &tracker_container_;
  const verible::lsp::HoverParams &params_;
};

}  // namespace

verible::lsp::Hover CreateHoverInformation(
    SymbolTableHandler *symbol_table_handler,
    const BufferTrackerContainer &tracker, const verible::lsp::HoverParams &p) {
  HoverBuilder builder(symbol_table_handler, tracker, p);
  return builder.Build();
}

}  // namespace verilog
