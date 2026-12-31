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

#include "verible/verilog/analysis/checkers/default-nettype-rule.h"

#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "verible/common/analysis/lint-rule-status.h"
#include "verible/common/text/token-info.h"
#include "verible/verilog/analysis/descriptions.h"
#include "verible/verilog/analysis/lint-rule-registry.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {
namespace analysis {

using verible::AutoFix;
using verible::LintRuleStatus;
using verible::LintViolation;
using verible::TokenInfo;

// Register the lint rule
VERILOG_REGISTER_LINT_RULE(DefaultNetTypeRule);

static constexpr std::string_view kMessage =
    "`default_nettype none should be in effect at the first module, class or "
    "interface.";

static constexpr std::string_view kAutofixMessage = "Add `default_nettype none";

const LintRuleDescriptor &DefaultNetTypeRule::GetDescriptor() {
  static const LintRuleDescriptor d{
      .name = "default-nettype",
      .topic = "default-nettype",
      .desc =
          "Checks that the effective default net type is 'none' at the first "
          "module, class or interface. The last `default_nettype directive "
          "before it takes precedence, and `resetall restores the default.",
  };
  return d;
}

void DefaultNetTypeRule::HandleToken(const TokenInfo &token) {
  if (complete_) return;

  switch (token.token_enum()) {
    case TK_NEWLINE:
    case TK_SPACE:
    case TK_COMMENT_BLOCK:
    case TK_EOL_COMMENT:
      return;
    default:
      break;
  }

  if (first_token_ == nullptr) first_token_ = &token;

  switch (token.token_enum()) {
    case DR_default_nettype:
      expecting_value_ = true;
      return;
    case DR_resetall:
      // An inserted directive must follow the reset to take effect.
      first_token_ = nullptr;
      nettype_value_ = nullptr;
      expecting_value_ = false;
      return;
    case TK_module:
    case TK_class:
    case TK_interface:
      complete_ = true;
      break;
    default:
      if (expecting_value_) {
        nettype_value_ = &token;
        expecting_value_ = false;
      }
      return;
  }

  if (expecting_value_) {
    // A missing argument must never cause the declaration to be replaced.
    violations_.insert(LintViolation(token, kMessage));
  } else if (nettype_value_ == nullptr) {
    violations_.insert(LintViolation(
        token, kMessage,
        std::vector<AutoFix>{AutoFix(
            kAutofixMessage,
            {*first_token_,
             absl::StrCat("`default_nettype none\n", first_token_->text())})}));
  } else if (nettype_value_->text() != "none") {
    violations_.insert(LintViolation(
        *nettype_value_, kMessage,
        std::vector<AutoFix>{AutoFix("Replace default net type with none",
                                     {*nettype_value_, "none"})}));
  }
}

LintRuleStatus DefaultNetTypeRule::Report() const {
  return LintRuleStatus(violations_, GetDescriptor());
}

}  // namespace analysis
}  // namespace verilog
