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

#include "verible/verilog/analysis/checkers/one-variable-per-declaration-rule.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "verible/common/analysis/lint-rule-status.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-utils.h"
#include "verible/verilog/CST/declaration.h"
#include "verible/verilog/CST/port.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/descriptions.h"
#include "verible/verilog/analysis/lint-rule-registry.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog::analysis {

VERILOG_REGISTER_LINT_RULE(OneVariablePerDeclarationRule);

namespace {

using verible::AutoFix;
using verible::GetLeftmostLeaf;
using verible::GetRightmostLeaf;
using verible::LintViolation;
using verible::ReplacementEdit;
using verible::Symbol;
using verible::SyntaxTreeLeaf;
using verible::SyntaxTreeNode;
using verible::TokenInfo;

constexpr std::string_view kSeparateDeclaration =
    "Give each declarator its own declaration on a separate line.";
constexpr std::string_view kInlineDeclaration =
    "Give each declarator its own explicit declaration.";

const Symbol *Child(const SyntaxTreeNode &node, size_t index) {
  return index < node.size() ? node[index].get() : nullptr;
}

const SyntaxTreeNode *AsNode(const Symbol *symbol) {
  return symbol && symbol->Kind() == verible::SymbolKind::kNode
             ? &verible::SymbolCastToNode(*symbol)
             : nullptr;
}

const TokenInfo *FirstToken(const Symbol *symbol) {
  const auto *leaf = symbol ? GetLeftmostLeaf(*symbol) : nullptr;
  return leaf ? &leaf->get() : nullptr;
}

NodeEnum Tag(const SyntaxTreeNode &node) {
  return static_cast<NodeEnum>(node.Tag().tag);
}

std::string_view DeclarationPrefix(const TokenInfo &start,
                                   const TokenInfo &id) {
  const std::string_view prefix(start.text().data(),
                                id.text().data() - start.text().data());
  return prefix.substr(0, prefix.find_last_not_of(" \t\r\n") + 1);
}

bool CanRepeatPrefix(std::string_view prefix) {
  // Repeating an anonymous aggregate can create a distinct type or redeclare
  // enumerators. Do not copy comments or expand source-dependent macros.
  return !prefix.empty() && prefix.find_first_of("{`") == prefix.npos &&
         prefix.find("/*") == prefix.npos && prefix.find("//") == prefix.npos;
}

bool ContainsConditionalDirective(std::string_view source) {
  return source.find("`ifdef") != source.npos ||
         source.find("`ifndef") != source.npos ||
         source.find("`elsif") != source.npos ||
         source.find("`else") != source.npos ||
         source.find("`endif") != source.npos;
}

struct DeclarationEnd {
  const TokenInfo *token = nullptr;
  std::string indent;
};

class DeclarationChecker {
 public:
  DeclarationChecker(const verible::TextStructureView &text,
                     std::set<LintViolation> &violations)
      : text_(text), violations_(violations) {}

  void Visit(const SyntaxTreeNode &node);

 private:
  size_t Offset(std::string_view span) const {
    return span.data() - text_.Contents().data();
  }
  int Line(const TokenInfo &token) const {
    return text_.GetLineColAtOffset(Offset(token.text())).line;
  }
  const TokenInfo &AttributedStart(const TokenInfo &token) const;
  std::string_view RemainderOfLine(const TokenInfo &token) const;
  std::string Indent(const TokenInfo &token) const;
  ReplacementEdit InsertBefore(const TokenInfo &token, std::string_view prefix,
                               const std::string &indent, bool new_line) const;
  void ContinueDeclaration(const TokenInfo &id, const TokenInfo &previous,
                           std::string_view prefix, const std::string &indent,
                           bool separate_line,
                           const TokenInfo *comma_to_replace,
                           std::string_view trailing_comment = {});
  DeclarationEnd CheckStatement(const SyntaxTreeNode &node);
  void CheckPortList(const SyntaxTreeNode &list);
  void CheckArguments(const SyntaxTreeNode &list);
  void CheckForInitializers(const SyntaxTreeNode &list);

  const verible::TextStructureView &text_;
  std::set<LintViolation> &violations_;
  DeclarationEnd previous_statement_;
};

const TokenInfo &DeclarationChecker::AttributedStart(
    const TokenInfo &token) const {
  // The parser filters out attributes, but they apply to the declaration as
  // a whole and must follow each declarator when it is split.
  const auto &tokens = text_.TokenStream();
  auto preceding =
      std::lower_bound(tokens.begin(), tokens.end(), token.text().data(),
                       [](const TokenInfo &entry, const char *position) {
                         return entry.text().data() < position;
                       });
  const TokenInfo *start = &token;
  while (preceding != tokens.begin()) {
    --preceding;
    switch (preceding->token_enum()) {
      case TK_ATTRIBUTE:
        start = &*preceding;
        break;
      case TK_SPACE:
      case TK_NEWLINE:
      case TK_COMMENT_BLOCK:
      case TK_EOL_COMMENT:
        break;
      default:
        return *start;
    }
  }
  return *start;
}

std::string_view DeclarationChecker::RemainderOfLine(
    const TokenInfo &token) const {
  const auto after =
      text_.Contents().substr(Offset(token.text()) + token.text().size());
  return after.substr(0, after.find_first_of("\r\n"));
}

std::string DeclarationChecker::Indent(const TokenInfo &token) const {
  const auto before = text_.Contents().substr(0, Offset(token.text()));
  const auto line = before.substr(before.find_last_of('\n') + 1);
  const auto first = line.find_first_not_of(" \t");
  std::string indent(line.substr(0, first));
  if (first != line.npos) indent += "  ";
  return indent;
}

ReplacementEdit DeclarationChecker::InsertBefore(const TokenInfo &token,
                                                 std::string_view prefix,
                                                 const std::string &indent,
                                                 bool new_line) const {
  const auto before = text_.Contents().substr(0, Offset(token.text()));
  if (!new_line) {
    std::string insertion;
    if (!before.empty() && before.back() == ',') insertion += ' ';
    insertion += prefix;
    if (!prefix.empty()) insertion += ' ';
    return {token.text().substr(0, 0), insertion};
  }
  const auto whitespace = before.substr(before.find_last_not_of(" \t") + 1);
  const size_t first_newline = text_.Contents().find('\n');
  const bool crlf = first_newline != std::string_view::npos &&
                    first_newline > 0 &&
                    text_.Contents()[first_newline - 1] == '\r';
  std::string insertion(crlf ? "\r\n" : "\n");
  insertion += indent;
  if (!prefix.empty()) {
    insertion += prefix;
    insertion += ' ';
  }
  return {whitespace, insertion};
}

void DeclarationChecker::ContinueDeclaration(
    const TokenInfo &id, const TokenInfo &previous, std::string_view prefix,
    const std::string &indent, bool separate_line,
    const TokenInfo *comma_to_replace, std::string_view trailing_comment) {
  std::vector<AutoFix> fixes;
  if (CanRepeatPrefix(prefix) &&
      (separate_line || prefix.find('\n') == prefix.npos)) {
    const bool insert_newline = separate_line && Line(id) == Line(previous);
    auto declaration = InsertBefore(id, prefix, indent, insert_newline);
    std::string separator = ";";
    if (!trailing_comment.empty()) {
      // Reuse the end of the first declaration's line. If that line already
      // contains a comment after the comma, leave both comments in place.
      if (insert_newline) {
        declaration.replacement.insert(0, trailing_comment);
      } else if (RemainderOfLine(previous).find_first_not_of(" \t") ==
                 std::string_view::npos) {
        separator += trailing_comment;
      } else {
        trailing_comment = {};
      }
    }
    AutoFix fix("Repeat the declaration prefix", declaration);
    if (comma_to_replace) {
      fix.AddEdits({ReplacementEdit(*comma_to_replace, separator)});
    }
    if (!trailing_comment.empty()) {
      fix.AddEdits({ReplacementEdit(trailing_comment, "")});
    }
    fixes.push_back(fix);
  }
  violations_.emplace(
      id, separate_line ? kSeparateDeclaration : kInlineDeclaration, fixes);
}

DeclarationEnd DeclarationChecker::CheckStatement(const SyntaxTreeNode &node) {
  const SyntaxTreeNode *list = nullptr;
  const TokenInfo *first_id = nullptr;
  const TokenInfo *first_comma = nullptr;
  bool separate_line = true;

  switch (Tag(node)) {
    case NodeEnum::kDataDeclaration:
      list = GetInstanceListFromDataDeclaration(node);
      if (!list) return {};
      for (const auto &entry : list->children()) {
        const auto *item = AsNode(entry.get());
        if (item && (Tag(*item) == NodeEnum::kRegisterVariable ||
                     Tag(*item) == NodeEnum::kVariableDeclarationAssignment)) {
          continue;
        }
        const auto *token = FirstToken(entry.get());
        if (!token || token->token_enum() != ',') return {};
      }
      break;
    case NodeEnum::kNetDeclaration:
    case NodeEnum::kModulePortDeclaration:
    case NodeEnum::kTFPortDeclaration:
      // These nodes have different numbers of prefix children, but the
      // declarator list is always immediately before the semicolon.
      list = node.size() >= 2 ? AsNode(Child(node, node.size() - 2)) : nullptr;
      separate_line = Tag(node) != NodeEnum::kTFPortDeclaration;
      break;
    case NodeEnum::kStructUnionMember: {
      const auto *tuple = AsNode(Child(node, 1));
      first_id = tuple ? FirstToken(Child(*tuple, 2)) : nullptr;
      first_comma = FirstToken(Child(node, 3));
      list = AsNode(Child(node, 4));
      break;
    }
    default:
      return {};
  }

  const bool first_outside_list = first_id != nullptr;
  if (!first_id && list) first_id = FirstToken(Child(*list, 0));
  const auto *start = FirstToken(&node);
  const auto *end = GetRightmostLeaf(node);
  if (!first_id || !start || !end || end->get().token_enum() != ';') {
    return {};
  }

  start = &AttributedStart(*start);
  std::string indent = separate_line ? Indent(*start) : "";
  if (separate_line && previous_statement_.token &&
      Line(*previous_statement_.token) == Line(*start)) {
    indent = previous_statement_.indent;
    violations_.emplace(
        *first_id, kSeparateDeclaration,
        std::vector<AutoFix>{AutoFix("Start a new declaration line",
                                     InsertBefore(*start, "", indent, true))});
  }

  if (list) {
    const auto prefix =
        ContainsConditionalDirective(verible::StringSpanOfSymbol(node))
            ? std::string_view()
            : DeclarationPrefix(*start, *first_id);
    std::string_view trailing_comment;
    if (separate_line) {
      const auto remainder = RemainderOfLine(end->get());
      const auto nonspace = remainder.find_first_not_of(" \t");
      if (nonspace != remainder.npos &&
          remainder.substr(nonspace).starts_with("//")) {
        trailing_comment = remainder;
      }
    }
    const TokenInfo *comma = first_outside_list ? first_comma : nullptr;
    for (size_t index = first_outside_list ? 0 : 1; index < list->size();
         ++index) {
      const auto *token = FirstToken(Child(*list, index));
      if (!token) continue;
      if (token->token_enum() == ',') {
        comma = token;
      } else if (comma) {
        ContinueDeclaration(*token, *comma, prefix, indent, separate_line,
                            comma, trailing_comment);
        trailing_comment = {};
        comma = nullptr;
      }
    }
  }

  return separate_line ? DeclarationEnd{&end->get(), indent} : DeclarationEnd{};
}

void DeclarationChecker::CheckPortList(const SyntaxTreeNode &list) {
  const bool conditional =
      ContainsConditionalDirective(verible::StringSpanOfSymbol(list));
  std::string_view prefix;
  DeclarationEnd previous;
  for (const auto &child : list.children()) {
    const auto *item = AsNode(child.get());
    if (!item) continue;
    const auto *start = FirstToken(item);
    const auto *end = GetRightmostLeaf(*item);
    if (!start || !end) continue;

    if (Tag(*item) == NodeEnum::kPortDeclaration) {
      const auto *id = GetIdentifierFromPortDeclaration(*item);
      if (!id) {
        prefix = {};
        previous = {};
        continue;
      }
      start = &AttributedStart(*start);
      std::string indent = Indent(*start);
      if (previous.token && Line(*previous.token) == Line(*start)) {
        indent = previous.indent;
        violations_.emplace(id->get(), kSeparateDeclaration,
                            std::vector<AutoFix>{AutoFix(
                                "Start a new port declaration line",
                                InsertBefore(*start, "", indent, true))});
      }
      prefix = conditional ? std::string_view()
                           : DeclarationPrefix(*start, id->get());
      previous = {&end->get(), indent};
    } else if (Tag(*item) == NodeEnum::kPort &&
               GetPortReferenceFromPort(*item)) {
      // A bare reference is legacy syntax until an ANSI declaration supplies
      // the direction and type for subsequent names.
      if (!previous.token) continue;
      ContinueDeclaration(*start, *previous.token, prefix, previous.indent,
                          true, nullptr);
      if (Line(*start) != Line(*previous.token))
        previous.indent = Indent(*start);
      previous.token = &end->get();
    } else {
      // A preprocessor branch or a non-reference port may change inheritance.
      prefix = {};
      previous = {};
    }
  }
}

void DeclarationChecker::CheckArguments(const SyntaxTreeNode &list) {
  const bool conditional =
      ContainsConditionalDirective(verible::StringSpanOfSymbol(list));
  const TokenInfo *previous = nullptr;
  std::string_view prefix;
  for (const auto &child : list.children()) {
    if (!child) continue;
    const auto *item = AsNode(child.get());
    if (!item || Tag(*item) != NodeEnum::kPortItem) {
      const auto *token = FirstToken(child.get());
      if (!token || token->token_enum() != ',') previous = nullptr;
      continue;
    }
    const auto *id = GetIdentifierFromTaskFunctionPortItem(*item);
    const auto *start = FirstToken(item);
    if (!id || !start) continue;
    if (start != &id->get()) {
      prefix = DeclarationPrefix(*start, id->get());
    } else if (previous) {
      ContinueDeclaration(id->get(), *previous,
                          conditional ? std::string_view() : prefix, "", false,
                          nullptr);
    } else {
      prefix = "input";
    }
    previous = &id->get();
  }
}

void DeclarationChecker::CheckForInitializers(const SyntaxTreeNode &list) {
  const bool conditional =
      ContainsConditionalDirective(verible::StringSpanOfSymbol(list));
  const TokenInfo *typed = nullptr;
  std::string_view prefix;
  for (const auto &child : list.children()) {
    const auto *item = AsNode(child.get());
    if (!item || Tag(*item) != NodeEnum::kForInitialization) continue;
    const auto *id = FirstToken(Child(*item, 2));
    if (!id) continue;
    if (Child(*item, 1)) {
      typed = FirstToken(item);
      if (typed) prefix = DeclarationPrefix(*typed, *id);
    } else if (typed &&
               (id->token_enum() == SymbolIdentifier ||
                id->token_enum() == EscapedIdentifier) &&
               id == &GetRightmostLeaf(*Child(*item, 2))->get()) {
      // In a declaration initializer list, following bare names are
      // declarators. A list that starts with an assignment remains untouched.
      ContinueDeclaration(*id, *typed,
                          conditional ? std::string_view() : prefix, "", false,
                          nullptr);
    }
  }
}

void DeclarationChecker::Visit(const SyntaxTreeNode &node) {
  const DeclarationEnd statement = CheckStatement(node);
  switch (Tag(node)) {
    case NodeEnum::kPortDeclarationList:
      CheckPortList(node);
      break;
    case NodeEnum::kPortList:
      CheckArguments(node);
      break;
    case NodeEnum::kForInitializationList:
      CheckForInitializers(node);
      break;
    default:
      break;
  }
  for (const auto &child : node.children()) {
    if (const auto *node_child = AsNode(child.get())) Visit(*node_child);
  }
  if (statement.token) previous_statement_ = statement;
}

}  // namespace

const LintRuleDescriptor &OneVariablePerDeclarationRule::GetDescriptor() {
  static const LintRuleDescriptor descriptor{
      .name = "one-variable-per-declaration",
      .topic = "declarations",
      .desc =
          "Requires each variable, net, port, and struct or union member to "
          "have its own declaration on a separate line. Requires each "
          "subroutine argument and for-loop initializer variable to have its "
          "own explicit declaration while preserving their line layout.",
  };
  return descriptor;
}

void OneVariablePerDeclarationRule::Lint(const verible::TextStructureView &text,
                                         std::string_view /*filename*/) {
  if (const auto *root = AsNode(text.SyntaxTree().get())) {
    DeclarationChecker(text, violations_).Visit(*root);
  }
}

verible::LintRuleStatus OneVariablePerDeclarationRule::Report() const {
  return {violations_, GetDescriptor()};
}

}  // namespace verilog::analysis
