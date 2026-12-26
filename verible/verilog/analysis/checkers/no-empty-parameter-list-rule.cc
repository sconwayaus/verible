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

#include "verible/verilog/analysis/checkers/no-empty-parameter-list-rule.h"

#include <algorithm>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "verible/common/analysis/lint-rule-status.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/config-utils.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/syntax-tree-context.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-utils.h"
#include "verible/verilog/CST/declaration.h"
#include "verible/verilog/CST/module.h"
#include "verible/verilog/CST/type.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/descriptions.h"
#include "verible/verilog/analysis/lint-rule-registry.h"

namespace verilog {
namespace analysis {

VERILOG_REGISTER_LINT_RULE(NoEmptyParameterListRule);

const LintRuleDescriptor &NoEmptyParameterListRule::GetDescriptor() {
  static const LintRuleDescriptor descriptor{
      .name = "no-empty-parameter-list",
      .topic = "module-instantiation",
      .desc =
          "Checks for empty parameter lists such as `#()` in module and "
          "interface headers and instantiations. Lists containing only "
          "comments or whitespace are empty. The autofix removes the "
          "list and preserves comments.",
      .param = {
          {"instantiations", "true",
           "Check module and interface instantiations."},
          {"module_headers", "true", "Check module headers."},
          {"interface_headers", "true", "Check interface headers."},
      }};
  return descriptor;
}

absl::Status NoEmptyParameterListRule::Configure(
    std::string_view configuration) {
  using verible::config::SetBool;
  return verible::ParseNameValues(
      configuration, {{"instantiations", SetBool(&instantiations_)},
                      {"module_headers", SetBool(&module_headers_)},
                      {"interface_headers", SetBool(&interface_headers_)}});
}

namespace {

// A parameterized type can also declare a variable. Require instance syntax
// and check the shared parameter list only once per declaration.
const verible::SyntaxTreeNode *InstanceParameters(
    const verible::SyntaxTreeNode &node) {
  const bool is_bind = node.MatchesTag(NodeEnum::kBindTargetInstance);
  const auto *instances = is_bind ? verible::GetSubtreeAsNode(
                                        node, NodeEnum::kBindTargetInstance, 1)
                                  : GetInstanceListFromDataDeclaration(node);
  if (!instances) return nullptr;
  const auto &children = instances->children();
  if (!std::any_of(children.begin(), children.end(), [](const auto &child) {
        const auto *instance = verible::MaybeNode(child.get());
        return instance && instance->MatchesTag(NodeEnum::kGateInstance);
      })) {
    return nullptr;
  }
  if (!is_bind) return GetParamListFromDataDeclaration(node);
  const auto *type =
      verible::GetSubtreeAsSymbol(node, NodeEnum::kBindTargetInstance, 0);
  return type ? GetParamListFromBaseType(*type) : nullptr;
}

verible::AutoFix RemoveList(std::string_view declaration, std::string_view list,
                            std::string_view opening) {
  constexpr std::string_view kDescription = "Remove empty parameter list";
  // Comments are absent from the tree. Use the actual opening token so
  // parentheses inside comments cannot be mistaken for delimiters.
  if (list.find('/') != std::string_view::npos) {
    return verible::AutoFix(kDescription, {{list.substr(0, 1), ""},
                                           {opening, ""},
                                           {list.substr(list.size() - 1), ""}});
  }

  const auto offset = list.data() - declaration.data();
  const auto end = offset + list.size();
  const char before = offset > 0 ? declaration[offset - 1] : ' ';
  const char after = end < declaration.size() ? declaration[end] : ' ';
  // An escaped identifier needs a whitespace terminator even before a
  // semicolon or a port list.
  const bool punctuation = after == ';' || after == '(';
  const bool escaped =
      declaration.substr(0, offset).find('\\') != std::string_view::npos;
  if (offset > 0 && before == ' ' &&
      (after == ' ' || (punctuation && !escaped))) {
    list = declaration.substr(offset - 1, list.size() + 1);
  }
  // Removing the list from type#()instance must keep the identifiers separate.
  const bool needs_space = !absl::ascii_isspace(before) &&
                           !absl::ascii_isspace(after) && !punctuation;
  return verible::AutoFix(kDescription, {list, needs_space ? " " : ""});
}

}  // namespace

void NoEmptyParameterListRule::HandleSymbol(
    const verible::Symbol &symbol, const verible::SyntaxTreeContext &context) {
  const auto *node = verible::MaybeNode(&symbol);
  if (!node) return;

  const verible::SyntaxTreeNode *parameters = nullptr;
  if (module_headers_ && node->MatchesTag(NodeEnum::kModuleDeclaration)) {
    parameters = GetParamDeclarationListFromModuleDeclaration(symbol);
  } else if (interface_headers_ &&
             node->MatchesTag(NodeEnum::kInterfaceDeclaration)) {
    parameters = GetParamDeclarationListFromInterfaceDeclaration(symbol);
  } else if (instantiations_ &&
             node->MatchesTagAnyOf(
                 {NodeEnum::kDataDeclaration, NodeEnum::kBindTargetInstance})) {
    parameters = InstanceParameters(*node);
  }
  if (!parameters || parameters->size() != 2) return;

  const auto *group = verible::MaybeNode((*parameters)[1].get());
  if (!group || !group->MatchesTag(NodeEnum::kParenGroup) ||
      group->size() != 3) {
    return;
  }
  // Empty actual lists have a null child. Empty formal lists have a node
  // with zero children.
  const auto *contents = (*group)[1].get();
  if (contents && verible::GetLeftmostLeaf(*contents)) return;
  const auto *opening = verible::MaybeLeaf((*group)[0].get());
  const auto *closing = verible::MaybeLeaf((*group)[2].get());
  if (!opening || !closing) return;

  const auto list = verible::StringSpanOfSymbol(*parameters);
  const auto *header = GetModuleHeader(symbol);
  const auto declaration =
      verible::StringSpanOfSymbol(header ? *header : symbol);
  violations_.insert(verible::LintViolation(
      verible::TokenInfo('#', list), "Remove the empty parameter list", context,
      {RemoveList(declaration, list, opening->get().text())}));
}

verible::LintRuleStatus NoEmptyParameterListRule::Report() const {
  return verible::LintRuleStatus(violations_, GetDescriptor());
}

}  // namespace analysis
}  // namespace verilog
