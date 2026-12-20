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

#include "verible/verilog/formatting/formatter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/die_if_null.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "verible/common/formatting/basic-format-style.h"
#include "verible/common/formatting/format-token.h"
#include "verible/common/formatting/layout-optimizer.h"
#include "verible/common/formatting/line-wrap-searcher.h"
#include "verible/common/formatting/token-partition-tree.h"
#include "verible/common/formatting/unwrapped-line.h"
#include "verible/common/formatting/verification.h"
#include "verible/common/strings/diff.h"
#include "verible/common/strings/line-column-map.h"
#include "verible/common/strings/position.h"
#include "verible/common/strings/range.h"
#include "verible/common/strings/utf8.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/line-terminator.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-utils.h"
#include "verible/common/util/expandable-tree-view.h"
#include "verible/common/util/interval-set.h"
#include "verible/common/util/interval.h"
#include "verible/common/util/logging.h"
#include "verible/common/util/spacer.h"
#include "verible/common/util/tree-operations.h"
#include "verible/common/util/vector-tree-iterators.h"
#include "verible/common/util/vector-tree.h"
#include "verible/verilog/CST/declaration.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/analysis/verilog-equivalence.h"
#include "verible/verilog/formatting/align.h"
#include "verible/verilog/formatting/comment-controls.h"
#include "verible/verilog/formatting/format-style.h"
#include "verible/verilog/formatting/token-annotator.h"
#include "verible/verilog/formatting/tree-unwrapper.h"
#include "verible/verilog/parser/verilog-lexer.h"
#include "verible/verilog/parser/verilog-token-classifications.h"
#include "verible/verilog/parser/verilog-token-enum.h"
#include "verible/verilog/preprocessor/verilog-preprocess.h"

namespace verilog {
namespace formatter {
using absl::Status;
using absl::StatusCode;

using verible::ByteOffsetSet;
using verible::ExpandableTreeView;
using verible::LineNumberSet;
using verible::PartitionPolicyEnum;
using verible::TokenPartitionTree;
using verible::TreeViewNodeInfo;
using verible::UnwrappedLine;
using verible::VectorTree;
using verible::VectorTreeLeavesIterator;

using partition_node_type = VectorTree<TreeViewNodeInfo<TokenPartitionTree>>;

// Takes a TextStructureView and FormatStyle, and formats UnwrappedLines.
class Formatter {
 public:
  Formatter(const verible::TextStructureView &text_structure,
            const FormatStyle &style)
      : text_structure_(text_structure), style_(style) {}

  // Formats the source code
  Status Format(const ExecutionControl &);

  Status Format() { return Format(ExecutionControl()); }

  void SelectLines(const LineNumberSet &lines);

  // Outputs all of the FormattedExcerpt lines to stream.
  // If "include_disabled" is false, does not contain the disabled ranges.
  // If requested, verification_input receives the original source with only
  // the explicitly permitted token spelling changes applied.
  void Emit(bool include_disabled, std::ostringstream &stream,
            std::string *verification_input = nullptr) const;

 private:
  // Contains structural information about the code to format, such as
  // TokenSequence from lexing, and ConcreteSyntaxTree from parsing
  const verible::TextStructureView &text_structure_;

  // The style configuration for the formatter
  FormatStyle style_;

  // Ranges of text where formatter is disabled (by comment directives).
  ByteOffsetSet disabled_ranges_;

  // Original token offsets at which an empty line should be emitted.
  std::set<int> blank_line_offsets_;

  // Set of formatted lines, populated by calling Format().
  std::vector<verible::FormattedExcerpt> formatted_lines_;
};

// TODO(b/148482625): make this public/re-usable for general content comparison.
// Not declared in any header, but also used in formatter_test
extern Status VerifyFormatting(std::string_view verification_input,
                               std::string_view formatted_output,
                               std::string_view filename) {
  // Verify that the formatted output creates the same lexical
  // stream (filtered) as the original.  If any tokens were lost, fall back to
  // printing the original source unformatted.
  // Note: We cannot just Tokenize() and compare because Analyze()
  // performs additional transformations like expanding MacroArgs to
  // expression subtrees.
  const auto reanalyzer = VerilogAnalyzer::AnalyzeAutomaticMode(
      formatted_output, filename, verilog::VerilogPreprocess::Config());
  const auto relex_status = ABSL_DIE_IF_NULL(reanalyzer)->LexStatus();
  const auto reparse_status = reanalyzer->ParseStatus();

  if (!relex_status.ok() || !reparse_status.ok()) {
    const auto &token_errors = reanalyzer->TokenErrorMessages();
    // Only print the first error.
    if (!token_errors.empty()) {
      return absl::DataLossError(
          absl::StrCat("Error lex/parsing-ing formatted output.  "
                       "Please file a bug.\nFirst error: ",
                       token_errors.front()));
    }
  }

  {
    // Filter out only whitespaces and compare.
    // First difference will be printed to cerr for debugging.
    std::ostringstream errstream;
    // Compare the source strings using the lexer, including unfiltered tokens
    // such as comments. The source includes any explicitly permitted comment
    // indentation changes, so token spellings can still be compared exactly.
    // See analysis/verilog_equivalence.cc implementation.
    if (verilog::FormatEquivalent(verification_input, formatted_output,
                                  &errstream) != DiffStatus::kEquivalent) {
      return absl::DataLossError(absl::StrCat(
          "Formatted output is lexically different from the input.    "
          "Please file a bug.  Details:\n",
          errstream.str()));
    }
  }

  return absl::OkStatus();
}

static Status ReformatVerilogIncrementally(std::string_view original_text,
                                           std::string_view formatted_text,
                                           std::string_view filename,
                                           const FormatStyle &style,
                                           std::ostream &reformat_stream,
                                           const ExecutionControl &control) {
  // Differences from the first formatting.
  const verible::LineDiffs formatting_diffs(original_text, formatted_text);
  // Added lines will be re-applied to incremental re-formatting.
  LineNumberSet formatted_lines(
      verible::DiffEditsToAddedLineNumbers(formatting_diffs.edits));
  // Even if no line were changed by formatting, need to make sure that
  // reformatting does not accidentally reformat the whole file by
  // adding an out-of-range lines interval.  This effectively disables
  // re-formatting on the whole file unless line ranges are specified.
  formatted_lines.Add(formatting_diffs.after_lines.size() + 1);
  VLOG(1) << "formatted changed lines: " << formatted_lines;
  return FormatVerilog(formatted_text, filename, style, reformat_stream,
                       formatted_lines, control);
}

static Status ReformatVerilog(std::string_view original_text,
                              std::string_view formatted_text,
                              std::string_view filename,
                              const FormatStyle &style,
                              std::ostream &reformat_stream,
                              const LineNumberSet &lines,
                              const ExecutionControl &control) {
  // Disable reformat check to terminate recursion.
  ExecutionControl convergence_control(control);
  convergence_control.verify_convergence = false;

  if (lines.empty()) {
    // format whole file
    return FormatVerilog(formatted_text, filename, style, reformat_stream,
                         lines, convergence_control);
  }
  // reformat incrementally
  return ReformatVerilogIncrementally(original_text, formatted_text, filename,
                                      style, reformat_stream,
                                      convergence_control);
}

static absl::StatusOr<std::unique_ptr<VerilogAnalyzer>> ParseWithStatus(
    std::string_view text, std::string_view filename) {
  std::unique_ptr<VerilogAnalyzer> analyzer =
      VerilogAnalyzer::AnalyzeAutomaticMode(
          text, filename, verilog::VerilogPreprocess::Config());
  {
    // Lex and parse code.  Exit on failure.
    const auto lex_status = ABSL_DIE_IF_NULL(analyzer)->LexStatus();
    const auto parse_status = analyzer->ParseStatus();
    if (!lex_status.ok() || !parse_status.ok()) {
      std::ostringstream errstream;
      constexpr bool with_diagnostic_context = false;
      const std::vector<std::string> syntax_error_messages(
          analyzer->LinterTokenErrorMessages(with_diagnostic_context));
      for (const auto &message : syntax_error_messages) {
        errstream << message << std::endl;
      }
      // Don't bother printing original code
      return absl::InvalidArgumentError(errstream.str());
    }
  }
  return analyzer;
}

// Append a whitespace or comment token, trimming horizontal whitespace only
// at physical line endings. Keep the original line terminators and offsets
// for checking the formatting-disabled ranges.
static void AppendWithoutTrailingWhitespace(
    std::string_view text, const verible::TokenInfo &token,
    const ByteOffsetSet &disabled_ranges, std::string *output) {
  const size_t end = token.right(text);
  size_t start = token.left(text);
  while (start < end) {
    const auto remaining = text.substr(start, end - start);
    const size_t line_end =
        start + std::min(remaining.find_first_of("\r\n"), remaining.size());
    size_t trimmed_end = line_end;
    if (line_end == text.size() || text[line_end] == '\r' ||
        text[line_end] == '\n') {
      while (trimmed_end > start &&
             (text[trimmed_end - 1] == ' ' || text[trimmed_end - 1] == '\t')) {
        --trimmed_end;
      }
      const auto disabled = disabled_ranges.LowerBound(trimmed_end);
      // Trimming after a backslash could create a line continuation.
      if ((trimmed_end > 0 && text[trimmed_end - 1] == '\\') ||
          (disabled != disabled_ranges.end() &&
           disabled->first < static_cast<int>(line_end))) {
        trimmed_end = line_end;
      }
    }
    output->append(text.substr(start, trimmed_end - start));
    // Preserve the line terminator, if it belongs to this token.
    start = line_end;
    if (start < end) output->push_back(text[start++]);
  }
}

// Clean the original source before layout, so the formatter's usual lexical
// verification can still require exact comment spelling. Use raw lexer tokens
// to avoid touching macro arguments that analysis may expand into expressions.
// Verify separately that cleanup itself changes only the intended token text.
static absl::StatusOr<std::string> CleanTrailingWhitespace(
    const verible::TextStructureView &structure, const FormatStyle &style,
    const LineNumberSet &lines) {
  const std::string_view text = structure.Contents();
  VerilogLexer lexer(text);
  auto disabled_ranges =
      EnabledLinesToDisabledByteRanges(lines, structure.GetLineColumnMap());
  disabled_ranges.Union(DisableFormattingRanges(text, structure.TokenStream()));

  std::string cleaned;
  cleaned.reserve(text.size());
  std::vector<std::pair<int, std::string>> expected_tokens;
  size_t position = 0;
  for (auto token = lexer.DoNextToken(); !token.isEOF();
       token = lexer.DoNextToken()) {
    if (lexer.TokenIsError(token)) {
      return absl::InvalidArgumentError(
          "Lexical error during whitespace cleanup.");
    }
    const auto type = verilog_tokentype(token.token_enum());
    // Preserve any bytes the lexer skipped (e.g. protected source text).
    cleaned.append(text.substr(position, token.left(text) - position));
    const size_t begin = cleaned.size();
    if (type == TK_SPACE ||
        (IsComment(type) && !style.preserve_comment_trailing_whitespace)) {
      AppendWithoutTrailingWhitespace(text, token, disabled_ranges, &cleaned);
    } else {
      cleaned.append(token.text());
    }
    if (!IsWhitespace(type)) {
      expected_tokens.emplace_back(type, cleaned.substr(begin));
    }
    position = token.right(text);
  }
  cleaned.append(text.substr(position));
  if (cleaned == text) return cleaned;

  VerilogLexer cleaned_lexer(cleaned);
  auto expected = expected_tokens.begin();
  for (auto token = cleaned_lexer.DoNextToken(); !token.isEOF();
       token = cleaned_lexer.DoNextToken()) {
    if (cleaned_lexer.TokenIsError(token)) {
      return absl::DataLossError(
          "Trailing whitespace cleanup caused a lexical error.");
    }
    if (IsWhitespace(verilog_tokentype(token.token_enum()))) continue;
    if (expected == expected_tokens.end() ||
        token.token_enum() != expected->first ||
        token.text() != expected->second) {
      return absl::DataLossError("Trailing whitespace cleanup changed tokens.");
    }
    ++expected;
  }
  if (expected != expected_tokens.end()) {
    return absl::DataLossError("Trailing whitespace cleanup lost tokens.");
  }
  return cleaned;
}

absl::Status FormatVerilog(const verible::TextStructureView &text_structure,
                           std::string_view filename, const FormatStyle &style,
                           std::string *formatted_text,
                           const verible::LineNumberSet &lines,
                           const ExecutionControl &control) {
  if (style.remove_trailing_whitespace) {
    const auto cleaned = CleanTrailingWhitespace(text_structure, style, lines);
    if (!cleaned.ok()) return cleaned.status();
    if (*cleaned != text_structure.Contents()) {
      const auto analyzer = ParseWithStatus(*cleaned, filename);
      if (!analyzer.ok()) return analyzer.status();
      FormatStyle cleaned_style(style);
      cleaned_style.remove_trailing_whitespace = false;
      return FormatVerilog(analyzer->get()->Data(), filename, cleaned_style,
                           formatted_text, lines, control);
    }
  }

  Formatter fmt(text_structure, style);
  fmt.SelectLines(lines);

  // Format code.
  Status format_status = fmt.Format(control);
  if (!format_status.ok()) {
    if (format_status.code() != StatusCode::kResourceExhausted) {
      // Some more fatal error, halt immediately.
      return format_status;
    }
    // Else allow remainder of this function to execute, and print partially
    // formatted code, but force a non-zero exit status in the end.
  }

  // In any diagnostic mode, proceed no further.
  if (control.AnyStop()) {
    return absl::CancelledError("Halting for diagnostic operation.");
  }

  // Render formatted text to the output buffer.
  std::ostringstream output_buffer;
  std::string verification_input;
  fmt.Emit(true, output_buffer,
           style.reindent_block_comments ? &verification_input : nullptr);
  *formatted_text = output_buffer.str();

  // For now, unconditionally verify.
  if (Status verify_status = VerifyFormatting(
          style.reindent_block_comments ? std::string_view(verification_input)
                                        : text_structure.Contents(),
          *formatted_text, filename);
      !verify_status.ok()) {
    return verify_status;
  }

  return format_status;
}

Status FormatVerilog(std::string_view text, std::string_view filename,
                     const FormatStyle &style, std::ostream &formatted_stream,
                     const LineNumberSet &lines,
                     const ExecutionControl &control) {
  const auto analyzer = ParseWithStatus(text, filename);
  if (!analyzer.ok()) return analyzer.status();

  const verible::TextStructureView &text_structure = analyzer->get()->Data();
  std::string formatted_text;
  Status format_status = FormatVerilog(text_structure, filename, style,
                                       &formatted_text, lines, control);
  // Commit formatted text to the output stream independent of status.
  formatted_stream << formatted_text;
  if (!format_status.ok()) return format_status;

  // When formatting whole-file (no --lines are specified), ensure that
  // the formatting transformation is convergent after one iteration.
  //   format(format(text)) == format(text)
  if (control.verify_convergence) {
    std::ostringstream reformat_stream;
    if (auto reformat_status =
            ReformatVerilog(text, formatted_text, filename, style,
                            reformat_stream, lines, control);
        !reformat_status.ok()) {
      return reformat_status;
    }
    const std::string &reformatted_text(reformat_stream.str());
    return verible::ReformatMustMatch(text, lines, formatted_text,
                                      reformatted_text);
  }
  return format_status;
}

absl::Status FormatVerilogRange(const verible::TextStructureView &structure,
                                const FormatStyle &style,
                                std::string *formatted_text,
                                const verible::Interval<int> &line_range,
                                const ExecutionControl &control) {
  if (line_range.empty()) {
    return absl::OkStatus();
  }

  if (style.remove_trailing_whitespace) {
    const auto cleaned =
        CleanTrailingWhitespace(structure, style, {line_range});
    if (!cleaned.ok()) return cleaned.status();
    if (*cleaned != structure.Contents()) {
      const auto analyzer = ParseWithStatus(*cleaned, "<range>");
      if (!analyzer.ok()) return analyzer.status();
      FormatStyle cleaned_style(style);
      cleaned_style.remove_trailing_whitespace = false;
      return FormatVerilogRange(analyzer->get()->Data(), cleaned_style,
                                formatted_text, line_range, control);
    }
  }

  Formatter fmt(structure, style);
  fmt.SelectLines({line_range});

  // Format code.
  Status format_status = fmt.Format(control);
  if (!format_status.ok()) return format_status;

  // In any diagnostic mode, proceed no further.
  if (control.AnyStop()) {
    return absl::CancelledError("Halting for diagnostic operation.");
  }

  std::ostringstream output_buffer;
  fmt.Emit(false, output_buffer);
  *formatted_text = output_buffer.str();

  // The range-format can output a spurious newline in the beginning (#1150).
  // Whitespace handling needs some rework in the formatter, and it is not
  // trivial in the current state to fix at the source.
  // However, we can easily see the effects and mitigate it here: if we see a
  // newline at the beginning of the formatted range, but no newline at the
  // beginning of the original range, erase it in the formatted output.
  // TODO(hzeller): This can go when whitespace handling is revisited.
  //                (Emit(), FormatWhitespaceWithDisabledByteRanges())
  const auto &text_lines = structure.Lines();
  const char unformatted_begin = *text_lines[line_range.min - 1].begin();
  if (!formatted_text->empty() && (*formatted_text)[0] == '\n' &&
      unformatted_begin != '\n') {
    formatted_text->erase(0, 1);  // possibly expensive.
  }

  // We don't have verification tests here as we only have a subset of code
  // so it would be more tricky. Since this output is used in interactive
  // settings such as editors, this is less of an issue.

  return absl::OkStatus();
}

absl::Status FormatVerilogRange(std::string_view full_content,
                                std::string_view filename,
                                const FormatStyle &style,
                                std::string *formatted_text,
                                const verible::Interval<int> &line_range,
                                const ExecutionControl &control) {
  const auto analyzer = ParseWithStatus(full_content, filename);
  if (!analyzer.ok()) return analyzer.status();
  return FormatVerilogRange(analyzer->get()->Data(), style, formatted_text,
                            line_range, control);
}

static verible::Interval<int> DisableByteOffsetRange(
    std::string_view substring, std::string_view superstring) {
  CHECK(!substring.empty());
  auto range = verible::SubstringOffsets(substring, superstring);
  // +1 so that formatting can still occur on the space before the start
  // of the disabled range, for example allowing for indentation adjustments.
  return {range.first + 1, range.second};
}

// Decided at each node in UnwrappedLine partition tree whether or not
// it should be expanded or unexpanded.
static void DeterminePartitionExpansion(
    partition_node_type *node,
    std::vector<verible::PreFormatToken> *preformatted_tokens,
    std::string_view full_text, const ByteOffsetSet &disabled_ranges,
    const FormatStyle &style) {
  auto &node_view = node->Value();
  const UnwrappedLine &uwline = node_view.Value();
  VLOG(3) << "unwrapped line: " << uwline;
  const verible::FormatTokenRange ftoken_range(uwline.TokensRange());
  const auto partition_policy = uwline.PartitionPolicy();

  const auto PreserveSpaces = [&ftoken_range, &full_text,
                               preformatted_tokens]() {
    const ByteOffsetSet new_disable_range{{DisableByteOffsetRange(
        verible::make_string_view_range(ftoken_range.front().Text().begin(),
                                        ftoken_range.back().Text().end()),
        full_text)}};
    verible::PreserveSpacesOnDisabledTokenRanges(preformatted_tokens,
                                                 new_disable_range, full_text);
  };

  // Expand or not, depending on partition policy and other conditions.

  // If this is a leaf partition, there is nothing to expand.
  if (is_leaf(*node)) {
    VLOG(3) << "No children to expand.";
    node_view.Unexpand();
    if (partition_policy == PartitionPolicyEnum::kFitOnLineElseExpand &&
        !style.try_wrap_long_lines &&
        !verible::FitsOnLine(uwline, style).fits) {
      // give-up early and preserve original spacing
      VLOG(3) << "Does not fit (leaf), preserving.";
      PreserveSpaces();
    }
    return;
  }

  // If any children are expanded, then this node must be expanded,
  // regardless of the UnwrappedLine's chosen policy.
  // Thus, this function must be executed with a post-order traversal.
  const auto &children = node->Children();
  if (std::any_of(children.begin(), children.end(),
                  [](const partition_node_type &child) {
                    return child.Value().IsExpanded();
                  })) {
    VLOG(3) << "Child forces parent to expand.";
    node_view.Expand();
    return;
  }

  {
    // If any part of the range is formatting-disabled, expand this partition so
    // that whitespace between subpartitions can be handled accordingly in
    // Formatter::Emit().
    const verible::FormatTokenRange range(uwline.TokensRange());
    const verible::IntervalSet<int> partition_byte_range{
        {range.front().token->left(full_text),
         range.back().token->right(full_text)}};
    // (Same as IntervalSet::Complement without temporary copy.)
    verible::IntervalSet<int> diff(partition_byte_range);
    diff.Difference(disabled_ranges);
    if (partition_byte_range != diff) {
      // Then some sub-interval was removed.
      VLOG(3) << "Partition @bytes " << partition_byte_range
              << " is partially format-disabled, so expand.";
      node_view.Expand();
      return;
    }
  }

  VLOG(3) << "partition policy: " << partition_policy;
  switch (partition_policy) {
    case PartitionPolicyEnum::kUninitialized: {
      LOG(FATAL) << "Got an uninitialized partition policy at: " << uwline;
      break;
    }
    case PartitionPolicyEnum::kAlwaysExpand: {
      if (children.size() > 1) {
        node_view.Expand();
      }
      break;
    }
    case PartitionPolicyEnum::kTabularAlignment: {
      if (uwline.Origin()->Tag().tag ==
          static_cast<int>(NodeEnum::kArgumentList)) {
        // Check whether the whole function call fits on one line. If possible,
        // unexpand and fit into one line. Otherwise expand argument list with
        // tabular alignment.
        auto &node_view_parent = node->Parent()->Value();
        const UnwrappedLine &uwline_parent = node_view_parent.Value();
        if (verible::FitsOnLine(uwline_parent, style).fits) {
          node_view.Unexpand();
          break;
        }
      }

      if (children.size() > 1) {
        node_view.Expand();
      }
      break;
    }

    case PartitionPolicyEnum::kAlreadyFormatted: {
      // All partitions with this policy should be leafs at this point, which
      // are handled above. Just in case - unexpand.
      node_view.Unexpand();
      break;
    }

    case PartitionPolicyEnum::kInline: {
      // All partitions with this policy should be already applied and removed
      // by calls to ApplyAlreadyFormattedPartitionPropertiesToTokens on their
      // parent partitions.
      LOG(FATAL) << "Unreachable. " << partition_policy;
      break;
    }

    // Try to fit kAppendFittingSubPartitions partition into single line.
    // If it doesn't fit expand to grouped nodes.
    case PartitionPolicyEnum::kAppendFittingSubPartitions: {
      // !style.try_wrap_long_lines was already handled above
      if (verible::FitsOnLine(uwline, style).fits) {
        VLOG(3) << "Fits, un-expanding.";
        node_view.Unexpand();
      } else {
        VLOG(3) << "Does not fit, expanding.";
        node_view.Expand();
      }
      break;
    }

    case PartitionPolicyEnum::kFitOnLineElseExpand: {
      if (uwline.Origin() &&
          (uwline.Origin()->Tag().tag ==
               static_cast<int>(NodeEnum::kNetVariableAssignment) ||
           uwline.Origin()->Tag().tag ==
               static_cast<int>(NodeEnum::kBlockItemStatementList) ||
           uwline.Origin()->Tag().tag ==
               static_cast<int>(NodeEnum::kBlockingAssignmentStatement))) {
        // Align unnamed parameters in function call. Example:
        // always_comb begin
        //   value = function_name(8'hA, signal,
        //                         signal_1234);
        // end
        const auto &children_tmp = node->Children();
        auto look_for_arglist = [](const partition_node_type &child) {
          const auto &node_view_child = child.Value();
          const UnwrappedLine &uwline_child = node_view_child.Value();
          return (uwline_child.Origin() &&
                  uwline_child.Origin()->Kind() == verible::SymbolKind::kNode &&
                  verible::SymbolCastToNode(*uwline_child.Origin())
                      .MatchesTag(NodeEnum::kArgumentList));
        };

        // Check if kNetVariableAssignment or kBlockItemStatementList contains
        // kArgumentList node
        if (std::any_of(children_tmp.begin(), children_tmp.end(),
                        look_for_arglist)) {
          node_view.Unexpand();
          break;
        }
      }

      if (verible::FitsOnLine(uwline, style).fits) {
        VLOG(3) << "Fits, un-expanding.";
        node_view.Unexpand();
      } else {
        VLOG(3) << "Does not fit, expanding.";
        node_view.Expand();
      }
      break;
    }

    case PartitionPolicyEnum::kJuxtapositionOrIndentedStack:
    case PartitionPolicyEnum::kJuxtaposition:
    case PartitionPolicyEnum::kStack:
    case PartitionPolicyEnum::kWrap: {
      // The policies are handled (and replaced) in Layout Optimizer.
      LOG(FATAL) << "Unreachable. " << partition_policy;
      break;
    }
  }
}

// Produce a worklist of independently formattable UnwrappedLines.
static std::vector<UnwrappedLine> MakeUnwrappedLinesWorklist(
    const FormatStyle &style, std::string_view full_text,
    const ByteOffsetSet &disabled_ranges,
    const TokenPartitionTree &format_tokens_partitions,
    std::vector<verible::PreFormatToken> *preformatted_tokens) {
  // Initialize a tree view that treats partitions as fully-expanded.
  ExpandableTreeView<TokenPartitionTree> format_tokens_partition_view(
      format_tokens_partitions);

  // For unwrapped lines that fit, don't bother expanding their partitions.
  // Post-order traversal: if a child doesn't 'fit' and needs to be expanded,
  // so must all of its parents (and transitively, ancestors).
  format_tokens_partition_view.ApplyPostOrder(
      [&full_text, &disabled_ranges, &style,
       preformatted_tokens](partition_node_type &node) {
        DeterminePartitionExpansion(&node, preformatted_tokens, full_text,
                                    disabled_ranges, style);
      });

  // Remove trailing blank lines.
  std::vector<UnwrappedLine> unwrapped_lines(
      format_tokens_partition_view.begin(), format_tokens_partition_view.end());
  while (!unwrapped_lines.empty() && unwrapped_lines.back().IsEmpty()) {
    unwrapped_lines.pop_back();
  }
  return unwrapped_lines;
}

static void PrintLargestPartitions(
    std::ostream &stream, const TokenPartitionTree &token_partitions,
    size_t max_partitions, const verible::LineColumnMap &line_column_map,
    std::string_view base_text) {
  stream << "Showing the " << max_partitions
         << " largest (leaf) token partitions:" << std::endl;
  const auto ranked_partitions =
      FindLargestPartitions(token_partitions, max_partitions);
  const verible::Spacer hline(80, '=');
  for (const auto &partition : ranked_partitions) {
    stream << hline << "\n[" << partition->Size() << " tokens";
    if (!partition->IsEmpty()) {
      stream << ", starting at line:col "
             << line_column_map.GetLineColAtOffset(
                    base_text,
                    partition->TokensRange().front().token->left(base_text));
    }
    stream << "]: " << *partition << std::endl;
  }
  stream << hline << std::endl;
}

std::ostream &ExecutionControl::Stream() const {
  return (stream != nullptr) ? *stream : std::cout;
}

void Formatter::SelectLines(const LineNumberSet &lines) {
  disabled_ranges_ = EnabledLinesToDisabledByteRanges(
      lines, text_structure_.GetLineColumnMap());
}

// Given control flags and syntax tree, selectively disable some ranges
// of text from formatting.  This provides an easy way to preserve spacing on
// selected syntax subtrees to reduce formatter harm while allowing
// development to progress.
static void DisableSyntaxBasedRanges(ByteOffsetSet *disabled_ranges,
                                     const verible::Symbol &root,
                                     const FormatStyle &style,
                                     std::string_view full_text) {
  /**
  // Basic template:
  if (!style.controlling_flag) {
    for (const auto& match : FindAllSyntaxTreeNodeTypes(root)) {
      // Refine search into specific subtrees, if applicable.
      // Convert the spanning string_views into byte offset ranges to disable.
      const auto inst_text = verible::StringSpanOfSymbol(*match.match);
      VLOG(4) << "disabled: " << inst_text;
      disabled_ranges->Add(DisableByteOffsetRange(inst_text, full_text));
    }
  }
  **/
}

// Section boundaries are meaningful only between siblings in a declaration or
// statement list. Classify the whole item, not tokens nested inside it.
enum class SectionKind {
  kOther,
  kDesignUnit,
  kInstance,
  kProceduralBlock,
  kSubprogram,
  kTypedef,
  kModport,
  kParameterOrImport,
  kDataDeclaration,
  kContinuousAssignment,
  kClocking,
  kConstraint,
  kCovergroup,
  kStatement,
};

static SectionKind ClassifySection(const verible::Symbol &symbol,
                                   bool statement_list) {
  if (symbol.Kind() == verible::SymbolKind::kNode) {
    switch (static_cast<NodeEnum>(symbol.Tag().tag)) {
      case NodeEnum::kModuleDeclaration:
      case NodeEnum::kMacroModuleDeclaration:
      case NodeEnum::kInterfaceDeclaration:
      case NodeEnum::kProgramDeclaration:
      case NodeEnum::kPackageDeclaration:
      case NodeEnum::kClassDeclaration:
      case NodeEnum::kInterfaceClassDeclaration:
        return SectionKind::kDesignUnit;
      case NodeEnum::kDataDeclaration: {
        const auto *instances = GetInstanceListFromDataDeclaration(symbol);
        if (instances && !FindAllGateInstances(*instances).empty()) {
          return SectionKind::kInstance;
        }
        return SectionKind::kDataDeclaration;
      }
      case NodeEnum::kAlwaysStatement:
      case NodeEnum::kInitialStatement:
      case NodeEnum::kFinalStatement:
        return SectionKind::kProceduralBlock;
      case NodeEnum::kFunctionDeclaration:
      case NodeEnum::kTaskDeclaration:
      case NodeEnum::kClassConstructor:
      case NodeEnum::kForwardDeclaration:
      case NodeEnum::kInterfaceClassMethod:
        return SectionKind::kSubprogram;
      case NodeEnum::kTypeDeclaration:
        return SectionKind::kTypedef;
      case NodeEnum::kModportDeclaration:
        return SectionKind::kModport;
      case NodeEnum::kParamDeclaration:
      case NodeEnum::kPackageImportDeclaration:
      case NodeEnum::kPackageExportDeclaration:
        return SectionKind::kParameterOrImport;
      case NodeEnum::kNetDeclaration:
      case NodeEnum::kNetTypeDeclaration:
      case NodeEnum::kModulePortDeclaration:
      case NodeEnum::kTFPortDeclaration:
      case NodeEnum::kGenvarDeclaration:
      case NodeEnum::kLetDeclaration:
        return SectionKind::kDataDeclaration;
      case NodeEnum::kContinuousAssignmentStatement:
        return SectionKind::kContinuousAssignment;
      case NodeEnum::kClockingDeclaration:
        return SectionKind::kClocking;
      case NodeEnum::kConstraintDeclaration:
        return SectionKind::kConstraint;
      case NodeEnum::kCovergroupDeclaration:
        return SectionKind::kCovergroup;
      case NodeEnum::kMacroCall:
      case NodeEnum::kMacroGenericItem:
        return SectionKind::kOther;
      default:
        break;
    }
  }
  if (statement_list) {
    const auto *first = verible::GetLeftmostLeaf(symbol);
    if (first && !IsPreprocessorKeyword(static_cast<verilog_tokentype>(
                     first->get().token_enum()))) {
      return SectionKind::kStatement;
    }
  }
  return SectionKind::kOther;
}

static bool NeedsSectionBlankLine(SectionKind previous, SectionKind next,
                                  const FormatStyle &style) {
  if (previous == SectionKind::kOther || next == SectionKind::kOther) {
    return false;
  }
  if (previous != next) {
    return style.blank_line_between_declarations_and_statements &&
           previous != SectionKind::kDesignUnit &&
           next != SectionKind::kDesignUnit;
  }
  switch (next) {
    case SectionKind::kDesignUnit:
      return style.blank_line_between_design_units;
    case SectionKind::kInstance:
      return style.blank_line_between_instances;
    case SectionKind::kProceduralBlock:
      return style.blank_line_between_procedural_blocks;
    case SectionKind::kSubprogram:
      return style.blank_line_between_subprograms;
    case SectionKind::kTypedef:
      return style.blank_line_between_typedefs;
    case SectionKind::kModport:
      return style.blank_line_between_modports;
    default:
      return false;
  }
}

// Locate the line that starts the next section. Trailing comments belong to
// the preceding item; standalone comments and attributes introduce the next
// item. Existing blank lines anywhere in the boundary already separate it.
static void AddSectionBoundary(const verible::Symbol &previous,
                               const verible::Symbol &next,
                               const verible::TextStructureView &text_structure,
                               const ByteOffsetSet &disabled_ranges,
                               std::set<int> *blank_line_offsets) {
  const auto *left = verible::GetRightmostLeaf(previous);
  const auto *right = verible::GetLeftmostLeaf(next);
  if (!left || !right) return;
  const auto text = text_structure.Contents();
  const int begin = left->get().right(text);
  const int end = right->get().left(text);
  if (begin > end) return;

  // Do not modify boundaries that overlap a disabled range or selected-line
  // edge, including either of the adjacent tokens.
  const auto disabled = disabled_ranges.LowerBound(begin - 1);
  if (disabled != disabled_ranges.end() && disabled->first <= end) return;

  const auto &tokens = text_structure.TokenStream();
  auto token =
      std::lower_bound(tokens.begin(), tokens.end(), begin,
                       [text](const verible::TokenInfo &t, int offset) {
                         return t.left(text) < offset;
                       });
  int last_end = begin;
  int offset = end;
  bool leading = false;
  for (; token != tokens.end() && token->left(text) < end; ++token) {
    const auto kind = static_cast<verilog_tokentype>(token->token_enum());
    if (IsWhitespace(kind)) continue;
    // A directive or another unrepresented token is a section boundary.
    if (!IsComment(kind) && kind != TK_ATTRIBUTE) return;
    const auto gap = text.substr(last_end, token->left(text) - last_end);
    const auto newlines = std::count(gap.begin(), gap.end(), '\n');
    if (newlines >= 2) return;
    if (!leading && (newlines != 0 || kind == TK_ATTRIBUTE)) {
      offset = token->left(text);
      leading = true;
    }
    last_end = token->right(text);
  }
  const auto final_gap = text.substr(last_end, end - last_end);
  if (std::count(final_gap.begin(), final_gap.end(), '\n') >= 2) return;
  blank_line_offsets->insert(offset);
}

// Record line breaks at source offsets from the formatted excerpts, including
// wraps and preserved newlines inside an excerpt. An instance can fit in one
// excerpt and still span multiple physical lines.
static std::set<int> FormattedLineBreakOffsets(
    const std::vector<verible::FormattedExcerpt> &lines,
    std::string_view full_text, const ByteOffsetSet &disabled_ranges) {
  std::set<int> breaks;
  int previous_end = 0;
  for (const auto &line : lines) {
    if (line.Tokens().empty()) continue;
    const int offset = line.Tokens().front().token->left(full_text);
    const auto whitespace =
        full_text.substr(previous_end, offset - previous_end);
    // Emit inserts a newline between excerpts except when their intervening
    // whitespace is entirely preserved.
    const bool preserve_gap =
        whitespace.empty() ? disabled_ranges.Contains(offset)
                           : disabled_ranges.Contains({previous_end, offset});
    if (!preserve_gap || whitespace.find('\n') != std::string_view::npos) {
      breaks.insert(offset);
    }
    for (const auto &token : line.Tokens()) {
      const int token_offset = token.token->left(full_text);
      if (&token != &line.Tokens().front() &&
          (token.before.action == verible::SpacingDecision::kWrap ||
           (token.before.action == verible::SpacingDecision::kPreserve &&
            token.OriginalLeadingSpaces().find('\n') !=
                std::string_view::npos))) {
        breaks.insert(token_offset);
      }
      const auto newline = token.token->text().find('\n');
      if (newline != std::string_view::npos) {
        breaks.insert(token_offset + newline);
      }
    }
    previous_end = line.Tokens().back().token->right(full_text);
  }
  return breaks;
}

static bool IsCompactInstance(const verible::Symbol &instance,
                              std::string_view full_text,
                              const std::set<int> &line_breaks) {
  const auto *first = verible::GetLeftmostLeaf(instance);
  const auto *last = verible::GetRightmostLeaf(instance);
  if (!first || !last) return false;
  const auto next_break = line_breaks.upper_bound(first->get().left(full_text));
  return next_break == line_breaks.end() ||
         *next_break >= last->get().right(full_text);
}

static void CollectSectionBoundaries(
    const verible::Symbol &symbol, const FormatStyle &style,
    const verible::TextStructureView &text_structure,
    const ByteOffsetSet &disabled_ranges, const std::set<int> &line_breaks,
    std::set<int> *blank_line_offsets) {
  if (symbol.Kind() != verible::SymbolKind::kNode) return;
  const auto &node = verible::SymbolCastToNode(symbol);
  const auto tag = static_cast<NodeEnum>(node.Tag().tag);
  switch (tag) {
    case NodeEnum::kDescriptionList:
    case NodeEnum::kPackageItemList:
    case NodeEnum::kModuleItemList:
    case NodeEnum::kGenerateItemList:
    case NodeEnum::kClassItems:
    case NodeEnum::kInterfaceClassItemList:
    case NodeEnum::kStatementList:
    case NodeEnum::kBlockItemStatementList:
    case NodeEnum::kFunctionItemList: {
      const bool statement_list = tag == NodeEnum::kStatementList ||
                                  tag == NodeEnum::kBlockItemStatementList;
      const verible::Symbol *previous = nullptr;
      SectionKind previous_kind = SectionKind::kOther;
      for (const auto &child : node.children()) {
        if (!child) continue;
        const auto kind = ClassifySection(*child, statement_list);
        if (previous && NeedsSectionBlankLine(previous_kind, kind, style)) {
          const bool adjacent_compact_instances =
              !style.blank_line_between_compact_instances &&
              previous_kind == SectionKind::kInstance &&
              kind == SectionKind::kInstance &&
              IsCompactInstance(*previous, text_structure.Contents(),
                                line_breaks) &&
              IsCompactInstance(*child, text_structure.Contents(), line_breaks);
          if (!adjacent_compact_instances) {
            AddSectionBoundary(*previous, *child, text_structure,
                               disabled_ranges, blank_line_offsets);
          }
        }
        previous = child.get();
        previous_kind = kind;
      }
      break;
    }
    default:
      break;
  }
  for (const auto &child : node.children()) {
    if (child) {
      CollectSectionBoundaries(*child, style, text_structure, disabled_ranges,
                               line_breaks, blank_line_offsets);
    }
  }
}

// Keeps multi-line EOL comments aligned to the same column.
//
// When a line containing nothing else than a single EOL comment follows a line
// containing any tokens and an EOL comment, starting columns (from original,
// unformatted source code) of both comments are compared. If the columns differ
// no more than kMaxColumnDifference, the comment in the comment-only line is
// considered to be a continuation comment. The same check is performed on all
// following comment-only lines. The process of continuation detection ends when
// currently handled line has any tokens other than EOL comment, or when the
// comment's starting column differs too much from the first comment's column.
// All continuation comments are placed in the same column as their starting
// comment's column in formatted output.
class ContinuationCommentAligner {
  // Maximum accepted difference between continuation and starting comments'
  // starting columns
  static constexpr int kMaxColumnDifference = 1;

 public:
  ContinuationCommentAligner(const verible::LineColumnMap &line_column_map,
                             const std::string_view base_text)
      : line_column_map_(line_column_map), base_text_(base_text) {}

  // Takes the next line that has to be formatted and a vector of already
  // formatted lines.
  //
  // Continuation comment lines are formatted and appended to
  // already_formatted_lines. In case of all other lines neither the line nor
  // already_formatted_lines are modified.
  // Return value informs whether the line has been formatted and added
  // to already_formatted_lines.
  bool HandleLine(
      const UnwrappedLine &uwline,
      std::vector<verible::FormattedExcerpt> *already_formatted_lines) {
    VLOG(4) << __FUNCTION__ << ": " << uwline;

    if (already_formatted_lines->empty()) {
      VLOG(4) << "Not a continuation comment line: first line";
      return false;
    }

    if (uwline.Size() != 1 || uwline.TokensRange().back().TokenEnum() !=
                                  verilog_tokentype::TK_EOL_COMMENT) {
      VLOG(4) << "Not a continuation comment line: "
              << "does not consist of a single EOL comment.";
      formatted_column_ = kInvalidColumn;
      original_column_ = kInvalidColumn;
      return false;
    }

    const auto &previous_line = already_formatted_lines->back();
    VLOG(4) << __FUNCTION__ << ": previous line: " << previous_line;
    if (original_column_ == kInvalidColumn) {
      if (previous_line.Tokens().size() <= 1) {
        VLOG(4) << "Not a continuation comment line: "
                << "too few tokens in previous line.";
        return false;
      }
      const auto *previous_comment = previous_line.Tokens().back().token;
      if (previous_comment->token_enum() != verilog_tokentype::TK_EOL_COMMENT) {
        VLOG(4) << "Not a continuation comment line: "
                << "no EOL comment in previous line.";
        return false;
      }
      original_column_ = GetTokenColumn(previous_comment);
    }

    const auto *comment = uwline.TokensRange().back().token;
    const int comment_column = GetTokenColumn(comment);

    VLOG(4) << "Original column: " << original_column_ << " vs. "
            << comment_column;

    if (std::abs(original_column_ - comment_column) > kMaxColumnDifference) {
      VLOG(4) << "Not a continuation comment line: "
              << "starting column difference is too big";
      original_column_ = kInvalidColumn;
      return false;
    }

    VLOG(4) << "Continuation comment line - finalizing formatting";
    if (formatted_column_ == kInvalidColumn) {
      formatted_column_ = CalculateEolCommentColumn(previous_line);
    }
    UnwrappedLine aligned_uwline(uwline);
    aligned_uwline.SetIndentationSpaces(formatted_column_);
    already_formatted_lines->emplace_back(aligned_uwline);

    return true;
  }

 private:
  int GetTokenColumn(const verible::TokenInfo *token) {
    CHECK_NOTNULL(token);
    const int column =
        line_column_map_.GetLineColAtOffset(base_text_, token->left(base_text_))
            .column;
    CHECK_GE(column, 0);
    return column;
  }

  static void AdjustColumnUsingTokenSpacing(
      const verible::FormattedToken &token, int *column) {
    switch (token.before.action) {
      case verible::SpacingDecision::kPreserve: {
        if (token.before.preserved_space_start !=
            verible::string_view_null_iterator()) {
          const std::string_view leading = token.OriginalLeadingSpaces();
          const auto last_nl = leading.find_last_of('\n');
          if (last_nl == std::string_view::npos) {
            *column += leading.length();
          } else {
            // Reset column after the last newline, same as FormattedToken
            // emit (GitHub issue 2542).
            *column = static_cast<int>(leading.length() - last_nl - 1);
          }
        } else {
          *column += token.before.spaces;
        }
        break;
      }
      case verible::SpacingDecision::kWrap:
        // Newline then only the wrap indent (same as FormattedToken emit).
        *column = token.before.spaces;
        break;
      case verible::SpacingDecision::kAlign:
      case verible::SpacingDecision::kAppend:
        *column += token.before.spaces;
        break;
    }
  }

  static int CalculateEolCommentColumn(const verible::FormattedExcerpt &line) {
    // Compute the starting column of the trailing EOL comment the same way
    // FormattedExcerpt::FormattedText emits spaces, including:
    //   * wrap indents (SpacingDecision::kWrap), and
    //   * preserved leading whitespace that may contain newlines (common when
    //     an original line break is kept). Counting those newlines as width
    //     made continuation comments land on the wrong column and fail to
    //     converge on re-format (GitHub issue 2542).
    if (line.Tokens().empty()) return 0;

    int column = 0;
    const auto &front = line.Tokens().front();

    if (front.before.action != verible::SpacingDecision::kPreserve) {
      column += line.IndentationSpaces();
    }
    if (front.before.action == verible::SpacingDecision::kAlign) {
      column += front.before.spaces;
    }
    column += front.token->text().length();

    const auto &tokens = line.Tokens();
    for (size_t i = 1; i < tokens.size(); ++i) {
      const auto &ftoken = tokens[i];
      AdjustColumnUsingTokenSpacing(ftoken, &column);
      // Do not add the last token's length: that is the EOL comment whose
      // starting column we want.
      if (i + 1 < tokens.size()) {
        column += ftoken.token->text().length();
      }
    }

    CHECK_GE(column, 0);
    return column;
  }

  const verible::LineColumnMap &line_column_map_;
  const std::string_view base_text_;

  // Used when the most recenly handled line can't have a continuation comment.
  static constexpr int kInvalidColumn = -1;

  // Starting column of current comment group in original source code.
  int original_column_ = kInvalidColumn;
  // Starting column of current comment group in formatted source code.
  int formatted_column_ = kInvalidColumn;
};

Status Formatter::Format(const ExecutionControl &control) {
  const std::string_view full_text(text_structure_.Contents());
  const auto &token_stream(text_structure_.TokenStream());

  // Initialize auxiliary data needed for TreeUnwrapper.
  UnwrapperData unwrapper_data(token_stream);

  // Partition input token stream into hierarchical set of UnwrappedLines.
  TreeUnwrapper tree_unwrapper(text_structure_, style_,
                               unwrapper_data.preformatted_tokens);

  const TokenPartitionTree *format_tokens_partitions = nullptr;
  // TODO(fangism): The following block could be parallelized because
  // full-partitioning does not depend on format annotations.
  {
    // Annotate inter-token information between all adjacent PreFormatTokens.
    // This must be done before any decisions about ExpandableTreeView
    // can be made because they depend on minimum-spacing, and must-break.
    AnnotateFormattingInformation(style_, text_structure_,
                                  &unwrapper_data.preformatted_tokens);

    // Determine ranges of disabling the formatter, based on comment controls.
    disabled_ranges_.Union(DisableFormattingRanges(full_text, token_stream));

    // Find disabled formatting ranges for specific syntax tree node types.
    // These are typically temporary workarounds for sections that users
    // habitually prefer to format themselves.
    if (const auto &root = text_structure_.SyntaxTree()) {
      DisableSyntaxBasedRanges(&disabled_ranges_, *root, style_, full_text);
    }

    // Disable formatting ranges.
    verible::PreserveSpacesOnDisabledTokenRanges(
        &unwrapper_data.preformatted_tokens, disabled_ranges_, full_text);

    // Partition PreFormatTokens into candidate unwrapped lines.
    format_tokens_partitions = tree_unwrapper.Unwrap();
  }

  {
    // For debugging only: identify largest leaf partitions, and stop.
    if (control.show_token_partition_tree) {
      control.Stream() << "Full token partition tree:\n"
                       << verible::TokenPartitionTreePrinter(
                              *format_tokens_partitions,
                              control.show_inter_token_info)
                       << std::endl;
    }
    if (control.show_largest_token_partitions != 0) {
      PrintLargestPartitions(control.Stream(), *format_tokens_partitions,
                             control.show_largest_token_partitions,
                             text_structure_.GetLineColumnMap(), full_text);
    }
    if (control.AnyStop()) {
      return absl::OkStatus();
    }
  }

  SingletonNamedConnections singleton_named_connections;
  if (const auto &root = text_structure_.SyntaxTree()) {
    singleton_named_connections = FindSingletonNamedConnections(
        style_, *root, full_text, disabled_ranges_);
  }

  {  // In this pass, perform additional modifications to the partitions and
     // spacings.
    tree_unwrapper.ApplyPreOrder([&](TokenPartitionTree &node) {
      const auto &uwline = node.Value();
      const auto partition_policy = uwline.PartitionPolicy();

      switch (partition_policy) {
        case PartitionPolicyEnum::kAppendFittingSubPartitions:
          if (style_.declaration_column_alignment &&
              !verible::FitsOnLine(uwline, style_).fits) {
            // Keep a wrapped subprogram's declaration rows together for
            // alignment, rather than combining some with the header line.
            auto port_list = std::find_if(
                node.Children().begin(), node.Children().end(),
                [](const TokenPartitionTree &child) {
                  const auto *origin = child.Value().Origin();
                  return origin &&
                         origin->Tag() == verible::NodeTag(NodeEnum::kPortList);
                });
            if (port_list != node.Children().end()) {
              node.Value().SetPartitionPolicy(
                  PartitionPolicyEnum::kAlwaysExpand);
              port_list->Value().SetPartitionPolicy(
                  PartitionPolicyEnum::kTabularAlignment);
              break;
            }
          }
          // Reshape partition tree with kAppendFittingSubPartitions policy
          verible::ReshapeFittingSubpartitions(style_, &node);
          break;
        case PartitionPolicyEnum::kJuxtaposition:
        case PartitionPolicyEnum::kStack:
        case PartitionPolicyEnum::kWrap:
        case PartitionPolicyEnum::kJuxtapositionOrIndentedStack:
          verible::OptimizeTokenPartitionTree(style_, &node);
          break;
        case PartitionPolicyEnum::kTabularAlignment:
          // TODO(b/145170750): Adjust inter-token spacing to achieve alignment,
          // but leave partitioning intact.
          // This relies on inter-token spacing having already been annotated.
          TabularAlignTokenPartitions(style_, full_text, disabled_ranges_,
                                      &node, &singleton_named_connections);
          break;
        default:
          break;
      }
    });
  }

  // Apply token spacing from partitions to tokens. This is permanent, so it
  // must be done after all reshaping is done.
  {
    auto *root = tree_unwrapper.CurrentTokenPartition();
    auto node_iter = VectorTreeLeavesIterator(&LeftmostDescendant(*root));
    const auto end = ++VectorTreeLeavesIterator(&RightmostDescendant(*root));

    // Iterate over leaves. kAlreadyFormatted partitions are either leaves
    // themselves or parents of leaf partitions with kInline policy.
    for (; node_iter != end; ++node_iter) {
      const auto partition_policy = node_iter->Value().PartitionPolicy();

      if (partition_policy == PartitionPolicyEnum::kAlreadyFormatted) {
        verible::ApplyAlreadyFormattedPartitionPropertiesToTokens(
            &(*node_iter), &unwrapper_data.preformatted_tokens);
      } else if (partition_policy == PartitionPolicyEnum::kInline) {
        auto *parent = node_iter->Parent();
        CHECK_NOTNULL(parent);
        CHECK_EQ(parent->Value().PartitionPolicy(),
                 PartitionPolicyEnum::kAlreadyFormatted);
        // This removes the node pointed to by node_iter (and all other
        // siblings)
        verible::ApplyAlreadyFormattedPartitionPropertiesToTokens(
            parent, &unwrapper_data.preformatted_tokens);
        // Move to the parent which is now a leaf
        node_iter = verible::VectorTreeLeavesIterator(parent);
      }
    }
  }

  // Produce sequence of independently operable UnwrappedLines.
  const auto unwrapped_lines = MakeUnwrappedLinesWorklist(
      style_, full_text, disabled_ranges_, *format_tokens_partitions,
      &unwrapper_data.preformatted_tokens);

  // For each UnwrappedLine: minimize total penalty of wrap/break decisions.
  // TODO(fangism): This could be parallelized if results are written
  // to their own 'slots'.
  std::vector<const UnwrappedLine *> partially_formatted_lines;
  formatted_lines_.reserve(unwrapped_lines.size());
  ContinuationCommentAligner continuation_comment_aligner(
      text_structure_.GetLineColumnMap(), text_structure_.Contents());
  const bool section_spacing_enabled =
      style_.blank_line_between_design_units ||
      style_.blank_line_between_instances ||
      style_.blank_line_between_procedural_blocks ||
      style_.blank_line_between_subprograms ||
      style_.blank_line_between_typedefs ||
      style_.blank_line_between_modports ||
      style_.blank_line_between_declarations_and_statements;
  std::set<int> continuation_comment_offsets;
  for (const auto &uwline : unwrapped_lines) {
    // TODO(fangism): Use different formatting strategies depending on
    // uwline.PartitionPolicy().
    if (continuation_comment_aligner.HandleLine(uwline, &formatted_lines_)) {
      if (section_spacing_enabled) {
        continuation_comment_offsets.insert(
            uwline.TokensRange().front().token->left(full_text));
      }
      continue;
    }
    if (uwline.PartitionPolicy() == PartitionPolicyEnum::kAlreadyFormatted) {
      // For partitions that were successfully aligned, do not search
      // line-wrapping, but instead accept the adjusted padded spacing.
      formatted_lines_.emplace_back(uwline);
    } else {
      // In other case, default to searching for optimal line wrapping.
      const auto optimal_solutions =
          verible::SearchLineWraps(uwline, style_, control.max_search_states);
      if (control.show_equally_optimal_wrappings &&
          optimal_solutions.size() > 1) {
        verible::DisplayEquallyOptimalWrappings(control.Stream(), uwline,
                                                optimal_solutions);
      }
      // Arbitrarily choose the first solution, if there are multiple.
      formatted_lines_.push_back(optimal_solutions.front());
      if (!formatted_lines_.back().CompletedFormatting()) {
        // Copy over any lines that did not finish wrap searching.
        partially_formatted_lines.push_back(&uwline);
      }
    }
    PadSingletonNamedConnections(style_, full_text, singleton_named_connections,
                                 &formatted_lines_.back());
  }

  // Decide section spacing after line wrapping so compactness reflects the
  // final layout, including any instance layout options.
  if (section_spacing_enabled && text_structure_.SyntaxTree()) {
    std::set<int> line_breaks;
    if (style_.blank_line_between_instances &&
        !style_.blank_line_between_compact_instances) {
      line_breaks = FormattedLineBreakOffsets(formatted_lines_, full_text,
                                              disabled_ranges_);
    }
    CollectSectionBoundaries(*text_structure_.SyntaxTree(), style_,
                             text_structure_, disabled_ranges_, line_breaks,
                             &blank_line_offsets_);
    // Keep a trailing comment's continuation with the preceding section.
    bool pending_blank_line = false;
    for (const auto &line : formatted_lines_) {
      if (line.Tokens().empty()) continue;
      const int offset = line.Tokens().front().token->left(full_text);
      if (continuation_comment_offsets.contains(offset)) {
        pending_blank_line |= blank_line_offsets_.erase(offset) != 0;
      } else if (pending_blank_line) {
        blank_line_offsets_.insert(offset);
        pending_blank_line = false;
      }
    }
  }

  // Report any unwrapped lines that failed to complete wrap searching.
  if (!partially_formatted_lines.empty()) {
    std::ostringstream err_stream;
    err_stream << "*** Some token partitions failed to complete within the "
                  "search limit:"
               << std::endl;
    for (const auto *line : partially_formatted_lines) {
      err_stream << *line << std::endl;
    }
    err_stream << "*** end of partially formatted partition list" << std::endl;
    // Treat search state limit like a limited resource.
    return absl::ResourceExhaustedError(err_stream.str());
  }

  return absl::OkStatus();
}

// From options, extract the line terminator style. If 'auto' was chosen,
// attempt to determine from text.
static verible::LineTerminatorStyle DetermineOutputLineTerminator(
    verible::LineTerminatorOptionStyle from_options, std::string_view text) {
  static constexpr int32_t kCountAtMost = 100;  // sufficient stats
  switch (from_options) {
    case verible::LineTerminatorOptionStyle::kCRLF:
      return verible::LineTerminatorStyle::kCRLF;
    case verible::LineTerminatorOptionStyle::kLF:
      return verible::LineTerminatorStyle::kLF;
    case verible::LineTerminatorOptionStyle::kAuto:
      return verible::GuessLineTerminator(text, kCountAtMost);
  }
  return verible::LineTerminatorStyle::kLF;
}

// Measure a physical line in character columns, expanding tabs to stops.
static int ColumnWithTabs(std::string_view line, int tab_width) {
  int column = 0;
  for (auto tab = line.find('\t'); tab != std::string_view::npos;
       tab = line.find('\t')) {
    column += verible::utf8_len(line.substr(0, tab));
    column += tab_width - column % tab_width;
    line.remove_prefix(tab + 1);
  }
  return column + verible::utf8_len(line);
}

// Shift a block comment by the change in the column of its opener. Only the
// leading whitespace of continuation lines may change; keep all other bytes.
static std::string ReindentBlockComment(std::string_view comment,
                                        std::string_view original_prefix,
                                        std::string_view formatted_prefix,
                                        int tab_width) {
  original_prefix.remove_prefix(original_prefix.find_last_of('\n') + 1);
  formatted_prefix.remove_prefix(formatted_prefix.find_last_of('\n') + 1);
  const int delta = ColumnWithTabs(formatted_prefix, tab_width) -
                    ColumnWithTabs(original_prefix, tab_width);
  if (delta == 0) return std::string(comment);

  const auto first_newline = comment.find('\n');
  std::string result(comment.substr(0, first_newline + 1));
  auto remaining = comment.substr(first_newline + 1);
  while (!remaining.empty()) {
    const auto newline = remaining.find('\n');
    const auto line = remaining.substr(0, newline);
    const auto content = line.find_first_not_of(" \t");
    if (content == std::string_view::npos || line.substr(content) == "\r") {
      result.append(line);
    } else {
      const int indentation =
          ColumnWithTabs(line.substr(0, content), tab_width);
      // A uniform shift is impossible when a line would cross the left margin.
      if (indentation + delta < 0) return std::string(comment);
      result.append(indentation + delta, ' ');
      result.append(line.substr(content));
    }
    if (newline == std::string_view::npos) break;
    result.push_back('\n');
    remaining.remove_prefix(newline + 1);
  }
  return result;
}

// Remove continuation markers for an additional lexical check of the text
// that can result from line splicing during macro expansion.
static std::string SpliceMacroLines(std::string_view body) {
  std::string result;
  while (!body.empty()) {
    const size_t newline = body.find('\n');
    if (newline == std::string_view::npos) {
      result.append(body);
      break;
    }
    size_t end = newline;
    if (end > 0 && body[end - 1] == '\r') --end;
    if (end > 0 && body[end - 1] == '\\') {
      result.append(body.substr(0, end - 1));
    } else {
      result.append(body.substr(0, newline + 1));
    }
    body.remove_prefix(newline + 1);
  }
  return result;
}

// Unlike FormatEquivalent, compare opaque tokens such as MacroArg verbatim.
// Whitespace next to a token concatenation or within macro call arguments
// can affect expansion, so keep it in the comparison as well.
static bool LexMacroBody(std::string_view body,
                         std::vector<verible::TokenInfo> *filtered) {
  VerilogLexer lexer(body);
  std::vector<verible::TokenInfo> tokens;
  for (const auto *token = &lexer.DoNextToken(); !token->isEOF();
       token = &lexer.DoNextToken()) {
    if (lexer.TokenIsError(*token)) return false;
    tokens.push_back(*token);
  }
  bool in_macro_call = false;
  for (size_t i = 0; i < tokens.size();) {
    const auto &token = tokens[i];
    if (!IsWhitespace(verilog_tokentype(token.token_enum()))) {
      if (token.token_enum() == MacroCallId) in_macro_call = true;
      if (token.token_enum() == ')' ||
          token.token_enum() == MacroCallCloseToEndLine) {
        in_macro_call = false;
      }
      filtered->push_back(token);
      ++i;
      continue;
    }
    const auto begin = i;
    while (i < tokens.size() &&
           IsWhitespace(verilog_tokentype(tokens[i].token_enum()))) {
      ++i;
    }
    if (in_macro_call ||
        (begin > 0 && tokens[begin - 1].token_enum() == PP_TOKEN_CONCAT) ||
        (i < tokens.size() && tokens[i].token_enum() == PP_TOKEN_CONCAT)) {
      filtered->insert(filtered->end(), tokens.begin() + begin,
                       tokens.begin() + i);
    }
  }
  return true;
}

static bool MacroBodyTokensMatch(std::string_view before,
                                 std::string_view after) {
  std::vector<verible::TokenInfo> original, modified;
  return LexMacroBody(before, &original) && LexMacroBody(after, &modified) &&
         std::equal(
             original.begin(), original.end(), modified.begin(), modified.end(),
             [](const verible::TokenInfo &a, const verible::TokenInfo &b) {
               return a.EquivalentWithoutLocation(b);
             });
}

static bool MacroIndentationIsSafe(std::string_view before,
                                   std::string_view after) {
  return MacroBodyTokensMatch(before, after) &&
         MacroBodyTokensMatch(SpliceMacroLines(before),
                              SpliceMacroLines(after));
}

struct MacroLineIndentation {
  size_t start;
  size_t length;
  size_t columns;
};

static std::string ShiftMacroLines(
    std::string_view body, const std::vector<MacroLineIndentation> &lines,
    size_t min_indent, size_t indent) {
  std::string result;
  size_t position = 0;
  for (const auto &[start, length, columns] : lines) {
    result.append(body.substr(position, start - position));
    result.append(indent + columns - min_indent, ' ');
    position = start + length;
  }
  result.append(body.substr(position));
  return result;
}

// A definition body is a single opaque token. Only adjust indentation
// after continuation newlines; retain all other bytes, including backslashes
// and the original line terminators. Keep relative indentation of safe lines.
static std::string ReindentMacroBody(std::string_view body, size_t indent,
                                     size_t tab_width) {
  const size_t first_newline = body.find('\n');
  if (first_newline == std::string_view::npos) return std::string(body);

  std::vector<MacroLineIndentation> lines;
  for (size_t start = first_newline + 1; start < body.size();) {
    const size_t newline = body.find('\n', start);
    const auto line = body.substr(start, newline - start);
    const size_t first = line.find_first_not_of(" \t");
    if (first != std::string_view::npos) {
      const auto content = line.substr(first);
      // Leave empty continuation lines untouched. Nonprinting whitespace
      // other than tabs has no defined indentation width.
      if (content != "\\" && content != "\\\r" && content != "\r") {
        if (line[first] == '\f' || line[first] == '\b')
          return std::string(body);
        size_t column = 0;
        for (const char c : line.substr(0, first)) {
          if (c == '\t') {
            if (tab_width == 0) return std::string(body);
            column += tab_width - column % tab_width;
          } else {
            ++column;
          }
        }
        lines.push_back({start, first, column});
      }
    }
    if (newline == std::string_view::npos) break;
    start = newline + 1;
  }
  if (lines.empty()) return std::string(body);

  const size_t min_indent = std::min_element(lines.begin(), lines.end(),
                                             [](const auto &a, const auto &b) {
                                               return a.columns < b.columns;
                                             })
                                ->columns;

  // The common case is a body whose continuation lines can all move together.
  std::string result = ShiftMacroLines(body, lines, min_indent, indent);
  if (result == body || MacroIndentationIsSafe(body, result)) return result;

  // Check each indentation change independently. A sensitive line might be
  // embedded in a string, comment, macro argument, or token concatenation.
  // If the anchor cannot move, preserve the entire body to maintain a stable
  // indentation reference on subsequent formatting passes.
  std::vector<MacroLineIndentation> safe_lines;
  for (const auto &line : lines) {
    std::string candidate(body);
    candidate.replace(line.start, line.length,
                      indent + line.columns - min_indent, ' ');
    if (MacroIndentationIsSafe(body, candidate)) {
      safe_lines.push_back(line);
    } else if (line.columns == min_indent) {
      return std::string(body);
    }
  }
  result = ShiftMacroLines(body, safe_lines, min_indent, indent);
  return MacroIndentationIsSafe(body, result) ? result : std::string(body);
}

void Formatter::Emit(bool include_disabled, std::ostringstream &stream,
                     std::string *verification_input) const {
  const std::string_view full_text(text_structure_.Contents());

  // Only reindent actual block-comment tokens in the raw lexer stream. The
  // analyzer can expose comments inside otherwise opaque macro arguments.
  // Keep those macro tokens intact.
  ByteOffsetSet block_comments;
  if (style_.reindent_block_comments) {
    VerilogLexer lexer(full_text);
    for (auto token = lexer.DoNextToken(); !token.isEOF();
         token = lexer.DoNextToken()) {
      if (token.token_enum() == TK_COMMENT_BLOCK) {
        block_comments.Add({token.left(full_text), token.right(full_text)});
      }
    }
  }

  int verification_position = 0;
  const verible::TokenInfo *last_token = nullptr;
  std::string replacement;
  const auto token_text =
      [&](const verible::TokenInfo &token) -> std::string_view {
    const auto text = token.text();
    if (!style_.reindent_block_comments ||
        token.token_enum() != TK_COMMENT_BLOCK ||
        text.find('\n') == std::string_view::npos) {
      return text;
    }
    const int start = token.left(full_text);
    const int end = token.right(full_text);
    if (!block_comments.Contains({start, end})) return text;
    // The wrapping optimizer uses the current width of the last line of a
    // multiline token. Shifting that line could change its wrapping choices
    // for following tokens on a second formatting pass. Preserve these
    // comments, including when the original closing line contains more tokens.
    const auto closing_line_suffix =
        full_text.substr(end, full_text.find('\n', end) - end);
    const bool has_closing_line_suffix = closing_line_suffix.find_first_not_of(
                                             " \t\r") != std::string_view::npos;
    if (&token != last_token || has_closing_line_suffix) {
      return text;
    }
    const auto disabled = disabled_ranges_.LowerBound(start);
    if (disabled != disabled_ranges_.end() && disabled->first < end) {
      return text;
    }

    const auto original_prefix = full_text.substr(0, start);
    replacement = ReindentBlockComment(text, original_prefix, stream.view(),
                                       std::max(1, style_.indentation_spaces));
    if (replacement == text) return text;

    if (verification_input != nullptr) {
      verification_input->append(full_text.substr(
          verification_position, start - verification_position));
      verification_input->append(replacement);
      verification_position = end;
    }
    return replacement;
  };

  std::function<bool(const verible::TokenInfo &)> include_token_p;
  if (include_disabled) {
    include_token_p = [](const verible::TokenInfo &) { return true; };
  } else {
    include_token_p = [this, &full_text](const verible::TokenInfo &tok) {
      return !disabled_ranges_.Contains(tok.left(full_text));
    };
  }

  const verible::LineTerminatorStyle out_terminator =
      DetermineOutputLineTerminator(style_.line_terminator, full_text);
  int position = 0;  // tracks with the position in the original full_text
  const verible::TokenInfo *macro_directive = nullptr;
  size_t macro_directive_column = 0;
  for (const verible::FormattedExcerpt &line : formatted_lines_) {
    // TODO(fangism): The handling of preserved spaces before tokens is messy:
    // some of it is handled here, some of it is inside FormattedToken.
    // TODO(mglb): Test empty line handling when this method becomes testable.
    const auto front_offset =
        line.Tokens().empty() ? position
                              : line.Tokens().front().token->left(full_text);
    const std::string_view leading_whitespace(
        full_text.substr(position, front_offset - position));
    if (!line.Tokens().empty() && blank_line_offsets_.contains(front_offset) &&
        std::count(leading_whitespace.begin(), leading_whitespace.end(), '\n') <
            2) {
      verible::EmitLineTerminator(out_terminator, stream);
    }
    FormatWhitespaceWithDisabledByteRanges(full_text, leading_whitespace,
                                           disabled_ranges_, include_disabled,
                                           stream, out_terminator);

    // When front of first token is format-disabled, the previous call will
    // already cover the space up to the front token, in which case,
    // the left-indentation for this line should be suppressed to avoid
    // being printed twice.
    if (!line.Tokens().empty()) {
      last_token = line.Tokens().back().token;
      const bool indent = !disabled_ranges_.Contains(front_offset);
      if (style_.macro_continuation_indent < 0) {
        line.FormattedText(stream, indent, include_token_p, token_text);
      } else {
        const verible::TokenInfo *macro_body = nullptr;
        for (const auto &ftoken : line.Tokens()) {
          const auto &token = *ftoken.token;
          if (token.token_enum() == PP_define) {
            macro_directive = &token;
            // Render the prefix through the directive, since a long macro
            // header may span multiple formatted excerpts.
            std::ostringstream prefix;
            line.FormattedText(
                prefix, indent, [&](const verible::TokenInfo &t) {
                  return include_token_p(t) &&
                         t.left(full_text) <= token.left(full_text);
                });
            const std::string text = prefix.str();
            if (text.ends_with(token.text())) {
              macro_directive_column = verible::AdvancingTextNewColumnPosition(
                  0, std::string_view(text).substr(
                         0, text.size() - token.text().size()));
            } else {
              macro_directive = nullptr;
            }
          } else if (token.token_enum() == PP_define_body) {
            macro_body = &token;
          }
        }
        bool reindent_body = false;
        if (macro_body != nullptr && macro_directive != nullptr &&
            include_token_p(*macro_body) &&
            macro_body->text().find('\n') != std::string_view::npos) {
          const auto disabled =
              disabled_ranges_.LowerBound(macro_directive->left(full_text));
          reindent_body = disabled == disabled_ranges_.end() ||
                          disabled->first >= macro_body->right(full_text);
        }
        if (reindent_body) {
          std::ostringstream buffer;
          line.FormattedText(buffer, indent, include_token_p);
          std::string rendered = buffer.str();
          const std::string_view body = macro_body->text();
          if (rendered.ends_with(body)) {
            const size_t target =
                macro_directive_column +
                static_cast<size_t>(style_.macro_continuation_indent) *
                    style_.indentation_spaces;
            rendered.replace(
                rendered.size() - body.size(), body.size(),
                ReindentMacroBody(body, target, style_.indentation_spaces));
            stream << rendered;
          } else {
            line.FormattedText(stream, indent, include_token_p, token_text);
          }
        } else {
          line.FormattedText(stream, indent, include_token_p, token_text);
        }
        if (macro_body != nullptr) macro_directive = nullptr;
      }
      position = line.Tokens().back().token->right(full_text);
    }
  }

  // Handle trailing spaces after last token.
  const std::string_view trailing_whitespace(full_text.substr(position));
  FormatWhitespaceWithDisabledByteRanges(full_text, trailing_whitespace,
                                         disabled_ranges_, include_disabled,
                                         stream, out_terminator);
  if (verification_input != nullptr) {
    verification_input->append(full_text.substr(verification_position));
  }
}

}  // namespace formatter
}  // namespace verilog
