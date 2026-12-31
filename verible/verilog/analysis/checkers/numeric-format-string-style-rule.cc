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

#include "verible/verilog/analysis/checkers/numeric-format-string-style-rule.h"

#include <cstddef>
#include <set>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "verible/common/analysis/lint-rule-status.h"
#include "verible/common/analysis/token-stream-lint-rule.h"
#include "verible/common/text/token-info.h"
#include "verible/verilog/analysis/descriptions.h"
#include "verible/verilog/analysis/lint-rule-registry.h"
#include "verible/verilog/parser/verilog-lexer.h"
#include "verible/verilog/parser/verilog-token-classifications.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {
namespace analysis {

using verible::AutoFix;
using verible::LintRuleStatus;
using verible::LintViolation;
using verible::TokenInfo;
using verible::TokenStreamLintRule;

// Register the lint rule
VERILOG_REGISTER_LINT_RULE(NumericFormatStringStyleRule);

static constexpr std::string_view kMessage =
    "Formatting string must contain proper style-compliant numeric specifiers.";

const LintRuleDescriptor &NumericFormatStringStyleRule::GetDescriptor() {
  static const LintRuleDescriptor d{
      .name = "numeric-format-string-style",
      .topic = "number-formatting",
      .desc =
          "Checks that string literals with numeric format specifiers "
          "use lowercase prefixes for hexadecimal and binary values and no "
          "prefix for decimal values. Autofix uses `'h` and `'b` by default "
          "and offers `0x` and `0b` as alternatives. It removes recognized "
          "radix prefixes before decimal specifiers.",
  };
  return d;
}

void NumericFormatStringStyleRule::CheckAndReportViolation(
    const TokenInfo &token, size_t literal_start, size_t pos, size_t len,
    char radix) {
  const std::string_view text = token.text();
  const bool has_prefix = pos - literal_start >= 2 &&
                          (text[pos - 2] == '0' || text[pos - 2] == '\'');
  const std::string_view prefix =
      has_prefix ? text.substr(pos - 2, 2) : text.substr(pos, 0);
  const char marker = has_prefix ? prefix[1] : '\0';
  const bool hex = radix == 'h' || radix == 'x';
  if ((hex && (marker == 'h' || marker == 'x')) ||
      (radix == 'b' && marker == 'b') || (radix == 'd' && !has_prefix)) {
    return;
  }

  std::vector<AutoFix> fixes;
  // The diagnostic also catches ordinary text such as "port0:%d".
  // Only edit a missing prefix or a recognized radix marker.
  const bool recognized =
      std::string_view("bdohx").find(absl::ascii_tolower(marker)) !=
      std::string_view::npos;
  if (!has_prefix || recognized) {
    if (radix == 'd') {
      fixes.emplace_back("Remove radix prefix",
                         verible::ReplacementEdit(prefix, ""));
    } else {
      fixes.emplace_back(hex ? "Use 'h prefix" : "Use 'b prefix",
                         verible::ReplacementEdit(prefix, hex ? "'h" : "'b"));
      fixes.emplace_back(hex ? "Use 0x prefix" : "Use 0b prefix",
                         verible::ReplacementEdit(prefix, hex ? "0x" : "0b"));
    }
  }

  const auto span = text.substr(pos - prefix.size(), len + prefix.size());
  violations_.emplace(TokenInfo(token.token_enum(), span), kMessage, fixes);
}

void NumericFormatStringStyleRule::HandleToken(const TokenInfo &token) {
  const auto token_enum = static_cast<verilog_tokentype>(token.token_enum());
  const std::string_view text(token.text());

  if (IsUnlexed(verilog_tokentype(token.token_enum()))) {
    // recursively lex to examine inside macro definition bodies, etc.
    RecursiveLexText(
        text, [this](const TokenInfo &subtoken) { HandleToken(subtoken); });
    return;
  }

  if (token_enum != TK_StringLiteral) return;

  // A preceding specifier can end in a radix marker, e.g. "%0h%0d".
  size_t literal_start = 0;
  for (size_t pos = 0; pos < text.size();) {
    const auto &ch = text[pos];

    // Skip ordinary characters
    if (ch != '%') {
      ++pos;
      continue;
    }

    // Examine formatting directive
    for (size_t itr = pos + 1; itr < text.size(); ++itr) {
      // Skip field with display data size
      if (absl::ascii_isdigit(text[itr])) continue;

      const char radix = absl::ascii_tolower(text[itr]);
      if (radix == 'b' || radix == 'h' || radix == 'x' || radix == 'd') {
        CheckAndReportViolation(token, literal_start, pos, itr - pos + 1,
                                radix);
      }

      // continue with the following character
      pos = itr + 1;
      literal_start = pos;
      break;
    }
  }
}

LintRuleStatus NumericFormatStringStyleRule::Report() const {
  return LintRuleStatus(violations_, GetDescriptor());
}

}  // namespace analysis
}  // namespace verilog
