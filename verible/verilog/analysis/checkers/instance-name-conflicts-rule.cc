// Copyright 2027 The Verible Authors.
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

#include "verible/verilog/analysis/checkers/instance-name-conflicts-rule.h"

#include <string_view>

#include "verible/common/analysis/lint-rule-status.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/syntax-tree-context.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-utils.h"
#include "verible/verilog/CST/declaration.h"
#include "verible/verilog/CST/identifier.h"
#include "verible/verilog/CST/parameters.h"
#include "verible/verilog/CST/port.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/descriptions.h"
#include "verible/verilog/analysis/lint-rule-registry.h"

namespace verilog {
namespace analysis {

VERILOG_REGISTER_LINT_RULE(InstanceNameConflictsRule);

const LintRuleDescriptor &InstanceNameConflictsRule::GetDescriptor() {
  static const LintRuleDescriptor d{
      .name = "instance-name-conflicts",
      .topic = "module-instantiation",
      .desc =
          "Flags the later declaration when a module or interface instance "
          "shares a name with another instance, port, net, variable, or "
          "parameter in the same scope. Checks instance names even when the "
          "instantiated type is unavailable.",
  };
  return d;
}

namespace {

// A generate region is transparent. Each block or single-item generate
// branch has its own scope, even when it has no explicit label.
const verible::SyntaxTreeNode *InstanceScope(
    const verible::SyntaxTreeContext &context) {
  for (auto it = context.rbegin(); it != context.rend(); ++it) {
    const auto *parent = *it;
    switch (static_cast<NodeEnum>(parent->Tag().tag)) {
      case NodeEnum::kModuleDeclaration:
      case NodeEnum::kInterfaceDeclaration:
      case NodeEnum::kModuleBlock:
      case NodeEnum::kGenerateBlock:
      case NodeEnum::kGenerateIfBody:
      case NodeEnum::kGenerateElseBody:
      case NodeEnum::kGenerateCaseItem:
      case NodeEnum::kGenerateDefaultItem:
      case NodeEnum::kLoopGenerateConstruct:
        return parent;
      case NodeEnum::kClassDeclaration:
      case NodeEnum::kFunctionDeclaration:
      case NodeEnum::kTaskDeclaration:
      case NodeEnum::kSeqBlock:
      case NodeEnum::kParBlock:
      case NodeEnum::kStructType:
      case NodeEnum::kUnionType:
      case NodeEnum::kBindDirective:
        return nullptr;
      default:
        break;
    }
  }
  // A parse-as-module-body fragment has no enclosing module declaration.
  if (!context.empty() &&
      (*context.begin())->MatchesTag(NodeEnum::kModuleItemList)) {
    return *context.begin();
  }
  return nullptr;
}

// Inspect declarators only. Identifiers in types, dimensions, initializers
// and port connections are references and do not introduce names.
const verible::TokenInfo *DeclarationName(
    const verible::SyntaxTreeNode &node,
    const verible::SyntaxTreeContext &context) {
  const verible::SyntaxTreeLeaf *leaf = nullptr;
  const auto tag = static_cast<NodeEnum>(node.Tag().tag);
  switch (tag) {
    case NodeEnum::kGateInstance:
      return GetModuleInstanceNameTokenInfoFromGateInstance(node);
    case NodeEnum::kRegisterVariable:
      return GetInstanceNameTokenInfoFromRegisterVariable(node);
    case NodeEnum::kNetVariable:
    case NodeEnum::kNetDeclarationAssignment:
      leaf = verible::GetSubtreeAsLeaf(node, tag, 0);
      break;
    case NodeEnum::kPortDeclaration:
      leaf = GetIdentifierFromPortDeclaration(node);
      break;
    case NodeEnum::kPortReference:
      if (context.DirectParentIs(NodeEnum::kPort)) {
        leaf = GetIdentifierFromPortReference(node);
      }
      break;
    case NodeEnum::kIdentifierUnpackedDimensions:
      if (context.IsInside(NodeEnum::kModulePortDeclaration)) {
        leaf = GetSymbolIdentifierFromIdentifierUnpackedDimensions(node);
      }
      break;
    case NodeEnum::kPortIdentifier:
      leaf = GetIdentifier(node);
      break;
    case NodeEnum::kParamDeclaration:
      return GetParameterNameToken(node);
    case NodeEnum::kParameterAssign:
      return GetAssignedParameterNameToken(node);
    case NodeEnum::kTypeAssignment:
      leaf = GetIdentifierLeafFromTypeAssignment(node);
      break;
    default:
      return nullptr;
  }
  return leaf ? &leaf->get() : nullptr;
}

}  // namespace

void InstanceNameConflictsRule::HandleSymbol(
    const verible::Symbol &symbol, const verible::SyntaxTreeContext &context) {
  const auto *node = verible::MaybeNode(&symbol);
  if (!node) return;
  const auto *name = DeclarationName(*node, context);
  if (!name) return;
  const auto *scope = InstanceScope(context);
  if (!scope) return;

  // An escaped identifier and its simple spelling denote the same name.
  std::string_view identifier = name->text();
  if (identifier.starts_with('\\')) identifier.remove_prefix(1);

  const bool is_instance = node->MatchesTag(NodeEnum::kGateInstance);
  const auto [first, inserted] = declarations_[scope].try_emplace(
      identifier, Declaration{name, is_instance});
  if (inserted || (!is_instance && !first->second.is_instance)) return;

  // Keep the original declaration for subsequent conflicts.
  const auto &previous = first->second;
  const std::string_view message =
      is_instance
          ? "Instance name conflicts with a declaration in the same scope at @"
          : "Name conflicts with an instance in the same scope at @";

  violations_.insert(
      verible::LintViolation(*name, message, context, {}, {*previous.name}));
}

verible::LintRuleStatus InstanceNameConflictsRule::Report() const {
  return verible::LintRuleStatus(violations_, GetDescriptor());
}

}  // namespace analysis
}  // namespace verilog
