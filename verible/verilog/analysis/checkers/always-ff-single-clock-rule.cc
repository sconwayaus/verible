// Copyright 2017-2023 The Verible Authors.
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

#include "verible/verilog/analysis/checkers/always-ff-single-clock-rule.h"

#include <algorithm>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "verible/common/analysis/lint-rule-status.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/syntax-tree-context.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-compare.h"
#include "verible/common/text/tree-utils.h"
#include "verible/verilog/CST/expression.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/descriptions.h"
#include "verible/verilog/analysis/lint-rule-registry.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {
namespace analysis {

VERILOG_REGISTER_LINT_RULE(AlwaysFFSingleClockRule);

namespace {

using verible::Symbol;
using verible::SyntaxTreeNode;

const Symbol *GetEventReference(const SyntaxTreeNode &event) {
  // An edge operator, when present, precedes the event expression. An iff
  // guard follows it and does not identify the signal being monitored.
  const Symbol *symbol =
      event[verible::MaybeLeaf(event.front().get()) ? 1 : 0].get();
  while (const auto *node = verible::MaybeNode(symbol)) {
    switch (static_cast<NodeEnum>(node->Tag().tag)) {
      case NodeEnum::kExpression:
      case NodeEnum::kFunctionCall:
        symbol = node->front().get();
        break;
      case NodeEnum::kParenGroup:
        symbol = (*node)[1].get();
        break;
      case NodeEnum::kReference:
        return symbol;
      default:
        return nullptr;
    }
  }
  return nullptr;
}

const Symbol *GetControlCondition(const SyntaxTreeNode &node) {
  switch (static_cast<NodeEnum>(node.Tag().tag)) {
    case NodeEnum::kConditionExpression:
      return GetConditionExpressionPredicate(node);
    case NodeEnum::kIfHeader:
    case NodeEnum::kCaseStatement:
    case NodeEnum::kWhileLoopStatement:
      return node[2].get();
    case NodeEnum::kDoWhileLoopStatement:
      return node[4].get();
    case NodeEnum::kWaitHeader:
      return node[1].get();
    case NodeEnum::kRepeatLoopStatement:
      return node.front().get();
    case NodeEnum::kForCondition:
    case NodeEnum::kCaseItem:
    case NodeEnum::kCaseInsideItem:
      return node.front().get();
    case NodeEnum::kCasePatternItem:
      return node.size() == 5 ? node[2].get() : nullptr;
    default:
      return nullptr;
  }
}

void RemoveConditionReferences(const Symbol *symbol,
                               std::vector<const Symbol *> &candidates) {
  const auto *node = verible::MaybeNode(symbol);
  if (!node || candidates.empty()) return;
  if (node->MatchesTag(NodeEnum::kReference)) {
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                    [node](const Symbol *candidate) {
                                      return verible::EqualTreesByEnumString(
                                          candidate, node);
                                    }),
                     candidates.end());
  }

  // For a call, child zero names the callee. Search the arguments and
  // extensions for signal reads.
  const auto children = node->children();
  const auto first = children.begin() +
                     (node->MatchesTag(NodeEnum::kReferenceCallBase) ? 1 : 0);
  for (auto it = first; it != children.end(); ++it) {
    RemoveConditionReferences(it->get(), candidates);
  }
}

void ScanControlConditions(const Symbol *symbol,
                           std::vector<const Symbol *> &candidates) {
  const auto *node = verible::MaybeNode(symbol);
  if (!node || candidates.empty()) return;
  const Symbol *condition = GetControlCondition(*node);
  RemoveConditionReferences(condition, candidates);
  for (const auto &child : node->children()) {
    if (child.get() != condition) {
      ScanControlConditions(child.get(), candidates);
    }
  }
}

}  // namespace

const LintRuleDescriptor &AlwaysFFSingleClockRule::GetDescriptor() {
  static const LintRuleDescriptor descriptor{
      .name = "always-ff-single-clock",
      .topic = "always-ff",
      .desc =
          "Checks multi-entry always_ff sensitivity lists for exactly one "
          "distinct signal that is absent from the body's control conditions, "
          "including ternary predicates. Skips lists containing event "
          "expressions other than direct signal references."};
  return descriptor;
}

void AlwaysFFSingleClockRule::HandleNode(
    const SyntaxTreeNode &node, const verible::SyntaxTreeContext &context) {
  if (!node.MatchesTag(NodeEnum::kAlwaysStatement)) return;
  const auto *keyword =
      verible::GetSubtreeAsLeaf(node, NodeEnum::kAlwaysStatement, 0);
  if (!keyword || keyword->get().token_enum() != TK_always_ff) return;

  const auto *timing =
      verible::GetSubtreeAsNode(node, NodeEnum::kAlwaysStatement, 1);
  if (!timing ||
      !timing->MatchesTag(NodeEnum::kProceduralTimingControlStatement))
    return;
  const auto *event_control = verible::GetSubtreeAsNode(
      *timing, NodeEnum::kProceduralTimingControlStatement, 0);
  if (!event_control || !event_control->MatchesTag(NodeEnum::kEventControl))
    return;
  const auto *group =
      verible::GetSubtreeAsNode(*event_control, NodeEnum::kEventControl, 1);
  if (!group || !group->MatchesTag(NodeEnum::kParenGroup)) return;
  const auto *events =
      verible::GetSubtreeAsNode(*group, NodeEnum::kParenGroup, 1);
  if (!events || !events->MatchesTag(NodeEnum::kEventExpressionList) ||
      events->size() <= 1)
    return;

  std::vector<const Symbol *> candidates;
  for (const auto &child : events->children()) {
    const auto *event = verible::MaybeNode(child.get());
    if (!event) continue;  // List separator.
    const Symbol *reference = GetEventReference(*event);
    if (!reference) return;  // The list cannot be classified syntactically.
    if (std::none_of(candidates.begin(), candidates.end(),
                     [reference](const Symbol *candidate) {
                       return verible::EqualTreesByEnumString(candidate,
                                                              reference);
                     })) {
      candidates.push_back(reference);
    }
  }

  ScanControlConditions((*timing)[1].get(), candidates);
  if (candidates.size() == 1) return;

  std::vector<std::string_view> names;
  for (const Symbol *candidate : candidates) {
    names.push_back(verible::StringSpanOfSymbol(*candidate));
  }
  violations_.insert(verible::LintViolation(
      verible::TokenInfo('@', verible::StringSpanOfSymbol(*event_control)),
      absl::StrCat("Expected one clock candidate in the always_ff sensitivity "
                   "list, found ",
                   names.size(), names.empty() ? "" : " (",
                   absl::StrJoin(names, ", "), names.empty() ? "." : ")."),
      context));
}

verible::LintRuleStatus AlwaysFFSingleClockRule::Report() const {
  return verible::LintRuleStatus(violations_, GetDescriptor());
}

}  // namespace analysis
}  // namespace verilog
