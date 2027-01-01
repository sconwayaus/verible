// Copyright 2017-2020 The Verible Authors.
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

#include "verible/verilog/analysis/checkers/explicit-function-task-parameter-type-rule.h"

#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "verible/common/analysis/lint-rule-status.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/config-utils.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/syntax-tree-context.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-utils.h"
#include "verible/verilog/CST/port.h"
#include "verible/verilog/CST/type.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/descriptions.h"
#include "verible/verilog/analysis/lint-rule-registry.h"

namespace verilog {
namespace analysis {

using verible::LintRuleStatus;
using verible::LintViolation;
using verible::SyntaxTreeContext;
using verible::SyntaxTreeNode;

// Register ExplicitFunctionTaskParameterTypeRule
VERILOG_REGISTER_LINT_RULE(ExplicitFunctionTaskParameterTypeRule);

static constexpr std::string_view kMissingDirection =
    "Specify an explicit direction for this parameter.";
static constexpr std::string_view kMissingType =
    "Specify an explicit storage type for this parameter.";
static constexpr std::string_view kMissingBoth =
    "Specify an explicit direction and storage type for this parameter.";

const LintRuleDescriptor &
ExplicitFunctionTaskParameterTypeRule::GetDescriptor() {
  static const LintRuleDescriptor d{
      .name = "explicit-function-task-parameter-type",
      .topic = "function-task-argument-types",
      .desc =
          "Requires an explicit storage type for each function and task "
          "parameter. Applies to other argument lists using the same syntax, "
          "including covergroups. Autofixes use the inherited or default "
          "type and direction when known.",
      .param = {{"require_direction", "false",
                 "Require each parameter to specify its own direction "
                 "(`input`, `output`, `inout`, `ref`, or `const ref`)."}},
  };
  return d;
}

absl::Status ExplicitFunctionTaskParameterTypeRule::Configure(
    std::string_view configuration) {
  return verible::ParseNameValues(
      configuration,
      {{"require_direction", verible::config::SetBool(&require_direction_)}});
}

namespace {

// Avoid duplicating comments or introducing a distinct anonymous type.
std::string CopyableType(const verible::Symbol &type) {
  const auto spelling = verible::StringSpanOfSymbol(type);
  if (spelling.find("/*") != std::string_view::npos ||
      spelling.find("//") != std::string_view::npos ||
      GetStructOrUnionOrEnumTypeFromDataType(type)) {
    return {};
  }
  return std::string(spelling);
}

}  // namespace

void ExplicitFunctionTaskParameterTypeRule::HandleNode(
    const SyntaxTreeNode &list, const SyntaxTreeContext &context) {
  if (!list.MatchesTag(NodeEnum::kPortList)) return;

  // A conditional directive can change the preceding argument even when
  // preprocessing has removed it from the tree.
  const auto &arguments =
      context.DirectParentIs(NodeEnum::kParenGroup) ? context.top() : list;
  const bool can_fix = verible::StringSpanOfSymbol(arguments).find('`') ==
                       std::string_view::npos;
  SyntaxTreeContext item_context = context;
  const SyntaxTreeContext::AutoPop parent(&item_context, &list);
  std::string_view direction = "input";
  std::string inherited_type = "logic";
  for (const auto &item : list.children()) {
    if (!item || item->Tag() != verible::NodeTag(NodeEnum::kPortItem)) continue;

    const auto *id = GetIdentifierFromTaskFunctionPortItem(*item);
    const auto *type = GetTypeOfTaskFunctionPortItem(*item);
    if (!id || !type) {
      direction = {};
      inherited_type.clear();
      continue;
    }

    // IEEE 1800 §13.3.1. A written direction resets the default type.
    const auto *declared_direction =
        GetDirectionFromTaskFunctionPortItem(*item);
    if (declared_direction) {
      direction =
          declared_direction->Tag() == verible::NodeTag(NodeEnum::kConstRef)
              ? "const ref"
              : verible::StringSpanOfSymbol(*declared_direction);
      inherited_type = "logic";
    }
    const bool missing_direction = require_direction_ && !declared_direction;
    const bool missing_type = !IsStorageTypeOfDataTypeSpecified(*type);
    const auto *type_start = verible::GetLeftmostLeaf(*type);
    if (type_start) {
      inherited_type = CopyableType(*type);
      // Signing or packed dimensions specify an implicit logic type.
      if (missing_type && !inherited_type.empty()) {
        inherited_type.insert(0, "logic ");
      }
    }

    if (!missing_direction && !missing_type) continue;
    std::string_view message = missing_type ? kMissingType : kMissingDirection;
    if (missing_type && missing_direction) message = kMissingBoth;

    std::vector<verible::AutoFix> fixes;
    const std::string_view type_prefix =
        type_start ? std::string_view("logic") : inherited_type;
    if (can_fix && (!missing_direction || !direction.empty()) &&
        (!missing_type || !type_prefix.empty())) {
      std::string prefix;
      if (missing_direction) {
        prefix += direction;
        prefix += ' ';
      }
      if (missing_type) {
        prefix += type_prefix;
        prefix += ' ';
      }
      const auto *start = type_start ? type_start : id;
      fixes.emplace_back(
          "Make the parameter declaration explicit",
          verible::ReplacementEdit(start->get().text().substr(0, 0), prefix));
    }
    violations_.insert(LintViolation(*id, message, item_context, fixes));
  }
}

LintRuleStatus ExplicitFunctionTaskParameterTypeRule::Report() const {
  return LintRuleStatus(violations_, GetDescriptor());
}

}  // namespace analysis
}  // namespace verilog
