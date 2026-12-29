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

#include "verible/verilog/formatting/align.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/die_if_null.h"
#include "absl/strings/ascii.h"
#include "verible/common/formatting/align.h"
#include "verible/common/formatting/format-token.h"
#include "verible/common/formatting/token-partition-tree.h"
#include "verible/common/formatting/unwrapped-line.h"
#include "verible/common/strings/position.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-context-visitor.h"
#include "verible/common/text/tree-utils.h"
#include "verible/common/util/logging.h"
#include "verible/common/util/value-saver.h"
#include "verible/verilog/CST/context-functions.h"
#include "verible/verilog/CST/declaration.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/formatting/format-style.h"
#include "verible/verilog/parser/verilog-token-classifications.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {
namespace formatter {

using verible::AlignablePartitionGroup;
using verible::AlignedPartitionClassification;
using verible::AlignmentCellScannerGenerator;
using verible::AlignmentColumnProperties;
using verible::AlignmentGroupAction;
using verible::ByteOffsetSet;
using verible::ColumnSchemaScanner;
using verible::ExtractAlignmentGroupsFunction;
using verible::FormatTokenRange;
using verible::PreFormatToken;
using verible::Symbol;
using verible::SyntaxTreeLeaf;
using verible::SyntaxTreeNode;
using verible::SyntaxTreePath;
using verible::TaggedTokenPartitionRange;
using verible::TokenPartitionRange;
using verible::TokenPartitionTree;
using verible::TreePathFormatter;
using verible::ValueSaver;

static constexpr AlignmentColumnProperties FlushLeft(true);
static constexpr AlignmentColumnProperties FlushRight(false);

static const SyntaxTreePath::value_type kLeadingNonTreeTokenPathIndex = -1;
static const SyntaxTreePath::value_type kTrailingNonTreeTokenPathIndex =
    std::numeric_limits<SyntaxTreePath::value_type>::max();

// Maximum SyntaxTreePath index available for tree tokens
static const SyntaxTreePath::value_type kMaxPathIndex =
    std::numeric_limits<SyntaxTreePath::value_type>::max() - 1;

template <class T>
static bool TokensAreAllCommentsOrAttributes(const T &tokens) {
  return std::all_of(
      tokens.begin(), tokens.end(), [](const typename T::value_type &token) {
        const auto tag = static_cast<verilog_tokentype>(token.TokenEnum());
        return IsComment(verilog_tokentype(tag)) ||
               tag == verilog_tokentype::TK_ATTRIBUTE;
      });
}

template <class T>
static bool TokensHaveParenthesis(const T &tokens) {
  return std::any_of(tokens.begin(), tokens.end(),
                     [](const typename T::value_type &token) {
                       return token.TokenEnum() == '(';
                     });
}

// Returns true if the partition contains a separator comment line.
// A separator comment is an EOL comment whose body contains a run of 4 or
// more consecutive identical "divider" characters, where a divider character
// is any non-alphanumeric, non-whitespace character (e.g. '-', '=', '*',
// '#', '/').  The run may be surrounded by other text, so both a bare rule
// and a captioned one are recognised.  Examples: "// ----", "// ====",
// "/////////////////////", "// ------ section heading ------".
static bool IsSeparatorComment(const TokenPartitionTree &partition) {
  const auto &uwline = partition.Value();
  const auto token_range = uwline.TokensRange();
  if (token_range.empty()) return false;

  constexpr int kMinRunLength = 4;
  for (const auto &ftoken : token_range) {
    if (ftoken.TokenEnum() !=
        static_cast<int>(verilog_tokentype::TK_EOL_COMMENT)) {
      continue;
    }

    std::string_view text = ftoken.Text();
    // Strip leading "//"
    if (text.size() < 2 || text[0] != '/' || text[1] != '/') continue;
    const std::string_view body = text.substr(2);

    // Look for a run of kMinRunLength or more consecutive identical divider
    // characters anywhere in the comment body.
    int run = 0;
    char prev = '\0';
    for (const char ch : body) {
      const bool is_divider =
          !absl::ascii_isalnum(ch) && !absl::ascii_isspace(ch);
      if (is_divider && ch == prev) {
        if (++run >= kMinRunLength) return true;
      } else {
        run = is_divider ? 1 : 0;
        prev = ch;
      }
    }
  }
  return false;
}

static bool BlankLinesBreakGroups(AlignmentGroupBoundary b) {
  return b == AlignmentGroupBoundary::kBlankLines ||
         b == AlignmentGroupBoundary::kBlankLinesAndSeparatorComments;
}

static bool SeparatorCommentsBreakGroups(AlignmentGroupBoundary b) {
  return b == AlignmentGroupBoundary::kSeparatorComments ||
         b == AlignmentGroupBoundary::kBlankLinesAndSeparatorComments;
}

// True when non-tree tokens (e.g. // comments, line-continuation `\`) precede
// the origin, and the first origin token must start a new line. Aligning such
// partitions would glue the leading tokens onto the origin line via kInline
// cells (GitHub issue 2539). Leave them out of alignment instead.
static bool PartitionHasLeadingTokensBeforeForcedWrap(
    const TokenPartitionTree &partition) {
  const auto &uwline = partition.Value();
  const verible::Symbol *origin = uwline.Origin();
  if (origin == nullptr) return false;

  const auto ftokens = uwline.TokensRange();
  if (ftokens.empty()) return false;

  const verible::SyntaxTreeLeaf *first_leaf = verible::GetLeftmostLeaf(*origin);
  if (first_leaf == nullptr) return false;

  const verible::TokenInfo &first_tree_token = first_leaf->get();
  auto ftoken_it = ftokens.begin();
  while (ftoken_it != ftokens.end() &&
         *(ftoken_it->token) != first_tree_token) {
    ++ftoken_it;
  }
  if (ftoken_it == ftokens.begin() || ftoken_it == ftokens.end()) return false;
  return ftoken_it->before.break_decision == verible::SpacingOptions::kMustWrap;
}

static bool IgnoreCommentsAndPreprocessingDirectives(
    const TokenPartitionTree &partition) {
  const auto &uwline = partition.Value();

  // ignore partitions with only non-tree tokens (comments, comma-only lines)
  if (!uwline.Origin()) return true;

  const auto token_range = uwline.TokensRange();
  CHECK(!token_range.empty());
  // ignore lines containing only comments
  if (TokensAreAllCommentsOrAttributes(token_range)) return true;

  if (PartitionHasLeadingTokensBeforeForcedWrap(partition)) return true;

  // ignore partitions belonging to preprocessing directives
  return IsPreprocessorKeyword(
      verilog_tokentype(token_range.front().TokenEnum()));
}

static bool IgnoreWithinPortDeclarationPartitionGroup(
    const TokenPartitionTree &partition) {
  const auto &uwline = partition.Value();
  const auto token_range = uwline.TokensRange();
  CHECK(!token_range.empty());
  if (IgnoreCommentsAndPreprocessingDirectives(partition)) return true;

  // Ignore .x or .x(x) port declarations.
  // These can appear in a list_of_port_or_port_declarations.
  CHECK_NOTNULL(uwline.Origin());
  return uwline.Origin()->Kind() == verible::SymbolKind::kNode &&
         verible::SymbolCastToNode(*uwline.Origin())
             .MatchesTag(NodeEnum::kPort);
}

// A tabular row is emitted inline. Do not align across mandatory line
// breaks within a declaration (such as after a line comment).
static bool DeclarationRowHasLineBreak(const TokenPartitionTree &row) {
  const auto tokens = row.Value().TokensRange();
  if (tokens.empty()) return true;
  return std::any_of(std::next(tokens.begin()), tokens.end(),
                     [](const PreFormatToken &token) {
                       return token.before.break_decision ==
                              verible::SpacingOptions::kMustWrap;
                     }) ||
         std::any_of(tokens.begin(), tokens.end(),
                     [](const PreFormatToken &token) {
                       return token.Text().find('\n') != std::string_view::npos;
                     });
}

static bool IgnoreWithinDeclarationPortGroup(
    const TokenPartitionTree &partition) {
  if (IgnoreCommentsAndPreprocessingDirectives(partition)) return true;
  const auto *node = verible::MaybeNode(partition.Value().Origin());
  if (!node) return true;
  if (node->MatchesTag(NodeEnum::kPort)) {
    return !(*node)[0] ||
           (*node)[0]->Tag() != verible::NodeTag(NodeEnum::kPortReference);
  }
  return false;
}

static bool IgnoreWithinStructUnionMemberPartitionGroup(
    const TokenPartitionTree &partition) {
  const auto &uwline = partition.Value();
  const auto token_range = uwline.TokensRange();
  CHECK(!token_range.empty());
  // TODO(mglb): Verify whether `IgnoreCommentsAndPreprocessingDirectives` can
  // be used instead of a direct comments/preprocessor tests (like in other
  // IgnoreWithin* functions). If so, use it.

  // ignore lines containing only comments
  if (TokensAreAllCommentsOrAttributes(token_range)) {
    return true;
  }

  // ignore partitions belonging to preprocessing directives
  if (IsPreprocessorKeyword(
          verilog_tokentype(token_range.front().TokenEnum()))) {
    return true;
  }

  if (PartitionHasLeadingTokensBeforeForcedWrap(partition)) return true;

  // ignore nested structs/unions
  if (verible::FindFirstSubtree(
          partition.Value().Origin(), [](const Symbol &symbol) {
            return symbol.Tag() ==
                   verible::NodeTag(NodeEnum::kStructUnionMemberList);
          }) != nullptr) {
    return true;
  }

  return false;
}

static bool IgnoreWithinActualNamedParameterPartitionGroup(
    const TokenPartitionTree &partition) {
  if (IgnoreCommentsAndPreprocessingDirectives(partition)) return true;

  // ignore everything that isn't passing a parameter by name
  const auto &uwline = partition.Value();
  CHECK_NOTNULL(uwline.Origin());
  return !(uwline.Origin()->Kind() == verible::SymbolKind::kNode &&
           verible::SymbolCastToNode(*uwline.Origin())
               .MatchesTag(NodeEnum::kParamByName));
}

static bool IgnoreWithinActualNamedPortPartitionGroup(
    const TokenPartitionTree &partition) {
  if (IgnoreCommentsAndPreprocessingDirectives(partition)) return true;

  const auto &uwline = partition.Value();
  const auto token_range = uwline.TokensRange();

  // ignore wildcard connections .*
  if (verilog_tokentype(token_range.front().TokenEnum()) ==
      verilog_tokentype::TK_DOTSTAR) {
    return true;
  }

  CHECK_NOTNULL(uwline.Origin());
  if (uwline.Origin()->Kind() != verible::SymbolKind::kNode) return true;

  // ignore implicit connections .aaa
  if (verible::SymbolCastToNode(*uwline.Origin())
          .MatchesTag(NodeEnum::kActualNamedPort) &&
      !TokensHaveParenthesis(token_range)) {
    return true;
  }

  // ignore positional port connections
  if (verible::SymbolCastToNode(*uwline.Origin())
          .MatchesTag(NodeEnum::kActualPositionalPort)) {
    return true;
  }

  return false;
}

static bool TokenForcesLineBreak(const PreFormatToken &ftoken) {
  switch (ftoken.TokenEnum()) {
    case verilog_tokentype::TK_begin:
    case verilog_tokentype::TK_fork:
      return true;
    default:
      return false;
  }
}

static bool IgnoreMultilineCaseStatements(const TokenPartitionTree &partition) {
  if (IgnoreCommentsAndPreprocessingDirectives(partition)) return true;

  const auto &uwline = partition.Value();
  const auto token_range = uwline.TokensRange();

  // Scan for any tokens that would force a line break.
  return std::any_of(token_range.begin(), token_range.end(),
                     &TokenForcesLineBreak);
}

class VerilogColumnSchemaScanner : public ColumnSchemaScanner {
 public:
  explicit VerilogColumnSchemaScanner(const FormatStyle &style)
      : style_(style) {}

 protected:
  const FormatStyle &style_;
};

template <class ScannerType>
static std::function<verible::AlignmentCellScannerFunction(const FormatStyle &)>
UnstyledAlignmentCellScannerGenerator() {
  return [](const FormatStyle &vstyle) {
    return AlignmentCellScannerGenerator<ScannerType>(
        [vstyle] { return ScannerType(vstyle); });
  };
}

template <class ScannerType>
std::function<verible::AlignmentCellScannerFunction(
    const FormatStyle
        &)> static UnstyledAlignmentCellScannerGenerator(const verible::NonTreeTokensScannerFunction
                                                             &non_tree_column_scanner) {
  return [non_tree_column_scanner](const FormatStyle &vstyle) {
    return AlignmentCellScannerGenerator<ScannerType>(
        [vstyle] { return ScannerType(vstyle); }, non_tree_column_scanner);
  };
}

// This class marks up token-subranges in named parameter assignments for
// alignment. e.g. ".parameter_name(value_expression)"
class ActualNamedParameterColumnSchemaScanner
    : public VerilogColumnSchemaScanner {
 public:
  explicit ActualNamedParameterColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());
    switch (tag) {
      case NodeEnum::kParamByName: {
        // Always start first column right away
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      case NodeEnum::kParenGroup:
        // Second column starts at the open parenthesis.
        if (Context().DirectParentIs(NodeEnum::kParamByName)) {
          AlignmentColumnProperties properties(FlushLeft);
          properties.minimum_left_border = style_.NamedConnectionMinimumGap();
          ReserveNewColumn(node, properties);
        }
        break;
      default:
        break;
    }
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << __FUNCTION__ << ", leaving node: " << tag;
  }
};

// This class marks up token-subranges in named port connections for alignment.
// e.g. ".port_name(net_name)"
class ActualNamedPortColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit ActualNamedPortColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());
    switch (tag) {
      case NodeEnum::kActualNamedPort: {
        // Always start first column right away
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      case NodeEnum::kParenGroup:
        // Second column starts at the open parenthesis.
        if (Context().DirectParentIs(NodeEnum::kActualNamedPort)) {
          AlignmentColumnProperties properties(FlushLeft);
          properties.minimum_left_border = style_.NamedConnectionMinimumGap();
          ReserveNewColumn(node, properties);
        }
        break;
      default:
        break;
    }
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << __FUNCTION__ << ", leaving node: " << tag;
  }
};

// This class marks up token-subranges in port declarations for alignment.
// e.g. "input wire clk,"
class PortDeclarationColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit PortDeclarationColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());
    switch (tag) {
      case NodeEnum::kPackedDimensions: {
        // Kludge: kPackedDimensions can appear in paths
        //   [1,0,3] inside a kNetDeclaration and at
        //   [1,0,0,3] inside a kDataDeclaration,
        // but we want them to line up in the same column.  Make it so.
        // TODO(fangism): a swap-based saver would be more efficient
        // for vectors.

        SyntaxTreePath new_path;
        if (current_path_ == SyntaxTreePath{1, 0, 3}) {
          new_path = {1, 0, 0, 3};
        } else {
          new_path = Path();
        }
        const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);

        // Left border is removed from each dimension subcolumn.
        // Adding it here creates one space before first column.
        static const verible::AlignmentColumnProperties single_left_border(true,
                                                                           1);

        current_dimensions_group_ = ReserveNewColumn(node, single_left_border);
        TreeContextPathVisitor::Visit(node);
        current_dimensions_group_ = nullptr;
        return;
      }
      case NodeEnum::kUnpackedDimensions: {
        current_dimensions_group_ = ReserveNewColumn(node, FlushLeft);
        TreeContextPathVisitor::Visit(node);
        current_dimensions_group_ = nullptr;
        return;
      }
      case NodeEnum::kDimensionRange:
      case NodeEnum::kDimensionSlice: {
        CHECK_NOTNULL(current_dimensions_group_);
        CHECK_EQ(node.size(), 5);

        SyntaxTreePath dimension_path = Path();
        const bool right_align =
            Context().IsInside(NodeEnum::kPackedDimensions)
                ? style_.port_declarations_right_align_packed_dimensions
                : style_.port_declarations_right_align_unpacked_dimensions;
        if (right_align) {
          dimension_path.back() += kMaxPathIndex - Context().top().size();
        }

        const verible::AlignmentColumnProperties no_border(false, 0);
        auto *column = ABSL_DIE_IF_NULL(ReserveNewColumn(
            current_dimensions_group_, node,
            right_align ? no_border : FlushLeft, dimension_path));

        ReserveNewColumn(column, *node[0],
                         right_align ? no_border : FlushLeft);  // '['
        ReserveNewColumn(column, *node[1], FlushRight);         // value
        ReserveNewColumn(column, *node[4], FlushLeft);          // ']'
        return;
      }
      case NodeEnum::kDimensionScalar:
      case NodeEnum::kDimensionAssociativeType: {
        CHECK_NOTNULL(current_dimensions_group_);
        CHECK_EQ(node.size(), 3);

        SyntaxTreePath dimension_path = Path();
        const bool right_align =
            Context().IsInside(NodeEnum::kPackedDimensions)
                ? style_.port_declarations_right_align_packed_dimensions
                : style_.port_declarations_right_align_unpacked_dimensions;
        if (right_align) {
          dimension_path.back() += kMaxPathIndex - Context().top().size();
        }

        const verible::AlignmentColumnProperties no_border(false, 0);

        auto *column = ABSL_DIE_IF_NULL(ReserveNewColumn(
            current_dimensions_group_, node,
            right_align ? no_border : FlushLeft, dimension_path));

        const auto &column_path = column->Value().path;
        // Value can be empty - set paths explicitly
        ReserveNewColumn(column, *node[0], right_align ? no_border : FlushLeft,
                         GetSubpath(column_path, {0}));  // '['
        ReserveNewColumn(column, *node[1], FlushRight,
                         GetSubpath(column_path, {1}));  // value
        ReserveNewColumn(column, *node[2], FlushLeft,
                         GetSubpath(column_path, {2}));  // ']'
        return;
      }

      case NodeEnum::kDataType:
        // appears in path [2,0]
        ReserveNewColumn(node, FlushLeft);
        break;

      case NodeEnum::kUnqualifiedId:
        if (Context().DirectParentIs(NodeEnum::kPortDeclaration) ||
            Context().DirectParentsAre(
                {NodeEnum::kDataTypeImplicitBasicIdDimensions,
                 NodeEnum::kPortItem})) {
          ReserveNewColumn(node, FlushLeft);
        }
        break;
      case NodeEnum::kExpression:
        // optional: Early termination of tree traversal.
        // This also helps reduce noise during debugging of this visitor.
        return;
        // case NodeEnum::kConstRef: possible in CST, but should be
        // syntactically illegal in module ports context.
      default:
        break;
    }
    // recursive visitation
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << __FUNCTION__ << ", leaving node: " << tag;
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    VLOG(2) << __FUNCTION__ << ", leaf: " << leaf.get() << " at "
            << TreePathFormatter(Path());
    const int tag = leaf.get().token_enum();
    switch (tag) {
      // port directions
      case verilog_tokentype::TK_inout:
      case verilog_tokentype::TK_input:
      case verilog_tokentype::TK_output:
      case verilog_tokentype::TK_ref: {
        ReserveNewColumn(leaf, FlushLeft);
        break;
      }

      // net types
      case verilog_tokentype::TK_wire:
      case verilog_tokentype::TK_tri:
      case verilog_tokentype::TK_tri1:
      case verilog_tokentype::TK_supply0:
      case verilog_tokentype::TK_wand:
      case verilog_tokentype::TK_triand:
      case verilog_tokentype::TK_tri0:
      case verilog_tokentype::TK_supply1:
      case verilog_tokentype::TK_wor:
      case verilog_tokentype::TK_trior:
      case verilog_tokentype::TK_wone:
      case verilog_tokentype::TK_uwire: {
        // Effectively merge/re-map this into the next node slot,
        // which is kDataType of kPortDeclaration.
        // This works-around a quirk in the CST construction where net_types
        // like 'wire' appear positionally before kDataType variable types
        // like 'reg'.
        ReserveNewColumn(leaf, FlushLeft, verible::NextSiblingPath(Path()));
        break;
      }
      // TODO(b/70310743): Treat "[...:...]" as 5 columns.
      // Treat "[...]" (scalar) as 3 columns.
      // TODO(b/70310743): Treat the ... as a multi-column cell w.r.t.
      // the 5-column range format.
      default:
        break;
    }
    VLOG(2) << __FUNCTION__ << ", leaving leaf: " << leaf.get();
  }

 private:
  verible::ColumnPositionTree *current_dimensions_group_ = nullptr;
};

// This class marks up token-subranges in struct/union members for alignment.
// e.g. bit [31:0] member_name;
class StructUnionMemberColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit StructUnionMemberColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());
    switch (tag) {
      case NodeEnum::kStructUnionMember: {
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      case NodeEnum::kTrailingAssign: {
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      case NodeEnum::kVariableDeclarationAssignmentList:
      case NodeEnum::kVariableDeclarationAssignment:
      case NodeEnum::kDataTypeImplicitIdDimensions:
        break;

      default:
        return;
    }
    // recursive visitation
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << __FUNCTION__ << ", leaving node: " << tag;
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    VLOG(2) << __FUNCTION__ << ", leaf: " << leaf.get() << " at "
            << TreePathFormatter(Path());
    const int tag = leaf.get().token_enum();
    switch (tag) {
      case verilog_tokentype::SymbolIdentifier:
      case verilog_tokentype::EscapedIdentifier: {
        // Member ID in kDataTypeImplicitIdDimensions can be at [1] or [2].
        if (current_path_ == SyntaxTreePath{1, 1}) {
          SyntaxTreePath new_path{1, 2};
          const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);
          ReserveNewColumn(leaf, FlushLeft);
        } else {
          ReserveNewColumn(leaf, FlushLeft);
        }
        break;
      }
      default:
        break;
    }
    VLOG(2) << __FUNCTION__ << ", leaving leaf: " << leaf.get();
  }
};

static bool IsAlignableDeclaration(const SyntaxTreeNode &node) {
  // A data/net/variable declaration is alignable if:
  // * it is not a module instance
  // * it declares exactly one identifier
  switch (static_cast<NodeEnum>(node.Tag().tag)) {
    case NodeEnum::kDataDeclaration: {
      const SyntaxTreeNode *instances(GetInstanceListFromDataDeclaration(node));
      if (!instances) return false;
      if (FindAllRegisterVariables(*instances).size() > 1) return false;
      return FindAllGateInstances(*instances).empty();
    }
    case NodeEnum::kNetDeclaration: {
      return FindAllNetVariables(node).size() <= 1;
    }
    default:
      return false;
  }
}

// These enums classify alignable groups of token partitions by their syntax
// structure, which then map to different alignment handler routines.
// These need not have a 1:1 correspondence to verilog::NodeEnum syntax tree
// enums, a single value here could apply to a group of syntax tree node types.
enum class AlignableSyntaxSubtype {
  kDontCare = 0,
  kNamedActualParameters,
  kNamedActualPorts,
  kParameterDeclaration,      // formal parameter list (#(...))
  kBodyParameterDeclaration,  // parameter/localparam in module/generate/
                              //   package/interface body
  kPortDeclaration,
  kStructUnionMember,
  kDataDeclaration,  // net/variable declarations
  kClassMemberVariables,
  kCaseLikeItems,
  kContinuousAssignment,
  kEnumListAssignment,  // Constants aligned in enums.
  kBlockingAssignment,
  kNonBlockingAssignment,
  kDistItem,  // Distribution items.
};

static bool IsDeclarationAlignmentSubtype(int subtype) {
  switch (AlignableSyntaxSubtype(subtype)) {
    case AlignableSyntaxSubtype::kPortDeclaration:
    case AlignableSyntaxSubtype::kParameterDeclaration:
    case AlignableSyntaxSubtype::kBodyParameterDeclaration:
    case AlignableSyntaxSubtype::kStructUnionMember:
    case AlignableSyntaxSubtype::kDataDeclaration:
    case AlignableSyntaxSubtype::kClassMemberVariables:
      return true;
    default:
      return false;
  }
}

static AlignedPartitionClassification AlignClassify(
    AlignmentGroupAction match,
    AlignableSyntaxSubtype subtype = AlignableSyntaxSubtype::kDontCare) {
  if (match == AlignmentGroupAction::kMatch) {
    CHECK(subtype != AlignableSyntaxSubtype::kDontCare);
  }
  return {match, static_cast<int>(subtype)};
}

static std::vector<TaggedTokenPartitionRange> GetConsecutiveModuleItemGroups(
    const TokenPartitionRange &partitions, AlignmentGroupBoundary boundary) {
  VLOG(2) << __FUNCTION__;
  return GetPartitionAlignmentSubranges(
      partitions,  //
      [boundary](const TokenPartitionTree &partition)
          -> AlignedPartitionClassification {
        const Symbol *origin = partition.Value().Origin();
        if (origin == nullptr) {
          if (SeparatorCommentsBreakGroups(boundary) &&
              IsSeparatorComment(partition)) {
            return {AlignmentGroupAction::kNoMatch};
          }
          return {AlignmentGroupAction::kIgnore};
        }
        const verible::SymbolTag symbol_tag = origin->Tag();
        if (symbol_tag.kind != verible::SymbolKind::kNode) {
          return AlignClassify(AlignmentGroupAction::kIgnore);
        }
        const SyntaxTreeNode &node = verible::SymbolCastToNode(*origin);
        // Align body-level parameter/localparam declarations.
        if (node.MatchesTag(NodeEnum::kParamDeclaration)) {
          return AlignClassify(
              AlignmentGroupAction::kMatch,
              AlignableSyntaxSubtype::kBodyParameterDeclaration);
        }

        // Align net/variable declarations.
        if (IsAlignableDeclaration(node)) {
          return AlignClassify(AlignmentGroupAction::kMatch,
                               AlignableSyntaxSubtype::kDataDeclaration);
        }
        // Align continuous assignment, like "assign foo = bar;"
        if (node.MatchesTag(NodeEnum::kContinuousAssignmentStatement)) {
          return AlignClassify(AlignmentGroupAction::kMatch,
                               AlignableSyntaxSubtype::kContinuousAssignment);
        }
        return AlignClassify(AlignmentGroupAction::kNoMatch);
      });
}

static std::vector<TaggedTokenPartitionRange> GetConsecutiveClassItemGroups(
    const TokenPartitionRange &partitions, AlignmentGroupBoundary boundary) {
  VLOG(2) << __FUNCTION__;
  return GetPartitionAlignmentSubranges(
      partitions,  //
      [boundary](const TokenPartitionTree &partition)
          -> AlignedPartitionClassification {
        const Symbol *origin = partition.Value().Origin();
        if (origin == nullptr) {
          if (SeparatorCommentsBreakGroups(boundary) &&
              IsSeparatorComment(partition)) {
            return {AlignmentGroupAction::kNoMatch};
          }
          return {AlignmentGroupAction::kIgnore};
        }
        const verible::SymbolTag symbol_tag = origin->Tag();
        if (symbol_tag.kind != verible::SymbolKind::kNode) {
          return {AlignmentGroupAction::kIgnore};
        }
        const SyntaxTreeNode &node = verible::SymbolCastToNode(*origin);
        // Align class member variables.
        return AlignClassify(IsAlignableDeclaration(node)
                                 ? AlignmentGroupAction::kMatch
                                 : AlignmentGroupAction::kNoMatch,
                             AlignableSyntaxSubtype::kClassMemberVariables);
      });
}

static std::vector<TaggedTokenPartitionRange> GetAlignableStatementGroups(
    const TokenPartitionRange &partitions, AlignmentGroupBoundary boundary) {
  VLOG(2) << __FUNCTION__;
  return GetPartitionAlignmentSubranges(
      partitions,  //
      [boundary](const TokenPartitionTree &partition)
          -> AlignedPartitionClassification {
        const Symbol *origin = partition.Value().Origin();
        if (origin == nullptr) {
          if (SeparatorCommentsBreakGroups(boundary) &&
              IsSeparatorComment(partition)) {
            return {AlignmentGroupAction::kNoMatch};
          }
          return {AlignmentGroupAction::kIgnore};
        }
        const verible::SymbolTag symbol_tag = origin->Tag();
        if (symbol_tag.kind != verible::SymbolKind::kNode) {
          return AlignClassify(AlignmentGroupAction::kIgnore);
        }
        const SyntaxTreeNode &node = verible::SymbolCastToNode(*origin);
        // Align local variable declarations.
        if (IsAlignableDeclaration(node)) {
          return AlignClassify(AlignmentGroupAction::kMatch,
                               AlignableSyntaxSubtype::kDataDeclaration);
        }
        // Align blocking assignments.
        if (node.MatchesTagAnyOf({NodeEnum::kBlockingAssignmentStatement,
                                  NodeEnum::kNetVariableAssignment})) {
          return AlignClassify(AlignmentGroupAction::kMatch,
                               AlignableSyntaxSubtype::kBlockingAssignment);
        }
        // Align nonblocking assignments.
        if (node.MatchesTag(NodeEnum::kNonblockingAssignmentStatement)) {
          return AlignClassify(AlignmentGroupAction::kMatch,
                               AlignableSyntaxSubtype::kNonBlockingAssignment);
        }
        return AlignClassify(AlignmentGroupAction::kNoMatch);
      });
}

// This class marks up token-subranges in data declarations for alignment.
// e.g. "foo_pkg::bar_t [3:0] some_values;"
// Much of the implementation of this scanner was based on
// PortDeclarationColumnSchemaScanner.
// Differences:
//   * here, there are no port directions to worry about.
//   * need to handle both kDataDeclaration and kNetDeclaration.
// TODO(fangism): refactor out common logic
class DataDeclarationColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit DataDeclarationColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());
    if (new_column_after_open_bracket_) {
      ReserveNewColumn(node, FlushRight);
      new_column_after_open_bracket_ = false;
      TreeContextPathVisitor::Visit(node);
      return;
    }
    switch (tag) {
      case NodeEnum::kDataDeclaration:
      case NodeEnum::kNetDeclaration: {
        // Don't wait for the type node, just start the first column right away.
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      case NodeEnum::kPackedDimensions: {
        // Kludge: kPackedDimensions can appear in paths:
        //   [1,0,3] inside a kNetDeclaration and at
        //   [1,0,0,3] inside a kDataDeclaration,
        // but we want them to line up in the same column.  Make it so.
        if (current_path_ == SyntaxTreePath{1, 0, 0, 3}) {
          SyntaxTreePath new_path{1, 0, 3};
          const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);
          TreeContextPathVisitor::Visit(node);
          return;
        }
        break;
      }
      case NodeEnum::kDeclarationDimensions: {
        if (current_path_ == SyntaxTreePath{1, 0, 3, 0}) {
          SyntaxTreePath new_path{1, 0, 3};
          const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);
          TreeContextPathVisitor::Visit(node);
          return;
        }
        break;
      }
      case NodeEnum::kDimensionScalar: {
        CHECK_EQ(node.size(), 3);
        auto *column = ABSL_DIE_IF_NULL(ReserveNewColumn(node, FlushLeft));

        ReserveNewColumn(column, *node[0], FlushLeft);   // '['
        ReserveNewColumn(column, *node[1], FlushRight);  // value
        ReserveNewColumn(column, *node[2], FlushLeft);   // ']'
        return;
      }
      case NodeEnum::kDimensionRange: {
        CHECK_EQ(node.size(), 5);
        auto *column = ABSL_DIE_IF_NULL(ReserveNewColumn(node, FlushRight));

        // The value returned from this call can be used to
        // center the ranges instead of right-align which
        // was the correct way according to tests
        ReserveNewColumn(column, *node[0], FlushLeft);  // '['

        ReserveNewColumn(column, *node[1], FlushRight);
        ReserveNewColumn(*node[1], FlushRight);  // LHS value
        ReserveNewColumn(*node[2], FlushLeft);   // ':'
        ReserveNewColumn(*node[3], FlushLeft);   // RHS value

        ReserveNewColumn(column, *node[4], FlushLeft);  // ']'
        return;
      }
      case NodeEnum::kDimensionSlice:
      case NodeEnum::kDimensionAssociativeType: {
        // All of these cases cover packed and unpacked dimensions
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      case NodeEnum::kRegisterVariable: {
        // at path [1,1,0] in kDataDeclaration
        // contains the declared id
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      case NodeEnum::kNetDeclarationAssignment:
      case NodeEnum::kNetVariable: {
        // at path [2,0] in kNetDeclaration
        // contains the declared id
        // make this fit with kRegisterVariable
        if (current_path_ == SyntaxTreePath{2, 0}) {
          SyntaxTreePath new_path{1, 1, 0};
          const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);
          ReserveNewColumn(node, FlushLeft);
          TreeContextPathVisitor::Visit(node);
          return;
        }
        break;
      }
      case NodeEnum::kExpression:
        // optional: Early termination of tree traversal.
        // This also helps reduce noise during debugging of this visitor.
        return;
      // case NodeEnum::kConstRef: possible in CST, but should be
      // syntactically illegal in module ports context.
      default:
        break;
    }
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << "end of " << __FUNCTION__ << ", node: " << tag;
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    VLOG(2) << __FUNCTION__ << ", leaf: " << leaf.get() << " at "
            << TreePathFormatter(Path());
    if (new_column_after_open_bracket_) {
      ReserveNewColumn(leaf, FlushRight);
      new_column_after_open_bracket_ = false;
      return;
    }
    const int tag = leaf.get().token_enum();
    switch (tag) {
      // TODO(b/70310743): Treat "[...:...]" as 5 columns.
      // Treat "[...]" (scalar) as 3 columns.
      // TODO(b/70310743): Treat the ... as a multi-column cell w.r.t.
      // the 5-column range format.
      default:
        break;
    }
    VLOG(2) << __FUNCTION__ << ", leaving leaf: " << leaf.get();
  }

 protected:
  bool ContextAtDeclarationDimensions() const {
    // Alternatively, could check that grandparent is
    // kDeclarationDimensions.
    return current_context_.DirectParentIsOneOf(
        {NodeEnum::kDimensionRange, NodeEnum::kDimensionScalar,
         NodeEnum::kDimensionSlice, NodeEnum::kDimensionAssociativeType});
  }

 private:
  // Set this to force the next syntax tree node/leaf to start a new column.
  // This is useful for aligning after punctation marks.
  bool new_column_after_open_bracket_ = false;
};

// This class marks up token-subranges in class member variable (data
// declarations) for alignment. e.g. "const int [3:0] member_name;" For now,
// re-use the same column scanner as data/variable/net declarations.
class ClassPropertyColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit ClassPropertyColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());
    switch (tag) {
      case NodeEnum::kDeclarationDimensions: {
        if (current_path_ == SyntaxTreePath{1, 0, 0, 3, 0}) {
          SyntaxTreePath new_path{1, 0, 0, 3};
          const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);
          TreeContextPathVisitor::Visit(node);
          return;
        }
        break;
      }
      case NodeEnum::kDataDeclaration:
      case NodeEnum::kVariableDeclarationAssignment: {
        // Don't wait for the type node, just start the first column right away.
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      case NodeEnum::kDimensionScalar: {
        CHECK_EQ(node.size(), 3);
        auto *column = ABSL_DIE_IF_NULL(ReserveNewColumn(node, FlushLeft));

        ReserveNewColumn(column, *node[0], FlushLeft);   // '['
        ReserveNewColumn(column, *node[1], FlushRight);  // value
        ReserveNewColumn(column, *node[2], FlushLeft);   // ']'
        return;
      }
      case NodeEnum::kDimensionRange: {
        CHECK_EQ(node.size(), 5);
        auto *column = ABSL_DIE_IF_NULL(ReserveNewColumn(node, FlushLeft));

        ReserveNewColumn(column, *node[0], FlushLeft);  // '['

        auto *value_subcolumn =
            ABSL_DIE_IF_NULL(ReserveNewColumn(column, *node[1], FlushRight));
        ReserveNewColumn(value_subcolumn, *node[1], FlushRight);  // LHS value
        ReserveNewColumn(value_subcolumn, *node[2], FlushLeft);   // ':'
        ReserveNewColumn(value_subcolumn, *node[3], FlushRight);  // RHS value

        ReserveNewColumn(column, *node[4], FlushLeft);  // ']'
        return;
      }
      default:
        break;
    }
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << "end of " << __FUNCTION__ << ", node: " << tag;
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    VLOG(2) << __FUNCTION__ << ", leaf: " << leaf.get() << " at "
            << TreePathFormatter(Path());
    const int tag = leaf.get().token_enum();
    switch (tag) {
      case '=':
        ReserveNewColumn(leaf, FlushLeft);
        break;
      default:
        break;
    }
    VLOG(2) << __FUNCTION__ << ", leaving leaf: " << leaf.get();
  }
};

// This class marks up token-subranges in formal and body-level parameter
// declarations for alignment.  e.g. "localparam int Width = 5;"
class ParameterDeclarationColumnSchemaScanner
    : public VerilogColumnSchemaScanner {
 public:
  explicit ParameterDeclarationColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());
    if (new_column_after_open_bracket_) {
      ReserveNewColumn(node, FlushRight);
      new_column_after_open_bracket_ = false;
      TreeContextPathVisitor::Visit(node);
      return;
    }

    switch (tag) {
      case NodeEnum::kTypeInfo: {
        SyntaxTreePath new_path{1};
        const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);
        ReserveNewColumn(node, FlushLeft);
        break;
      }

      case NodeEnum::kTrailingAssign: {
        ReserveNewColumn(node, FlushLeft);
        break;
      }

      case NodeEnum::kUnqualifiedId: {
        if (Context().DirectParentIs(NodeEnum::kParamType)) {
          ReserveNewColumn(node, FlushLeft);
        }
        break;
      }
      default:
        break;
    }

    // recursive visitation
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << __FUNCTION__ << ", leaving node: " << tag;
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    VLOG(2) << __FUNCTION__ << ", leaf: " << leaf.get() << " at "
            << TreePathFormatter(Path());

    if (new_column_after_open_bracket_) {
      ReserveNewColumn(leaf, FlushRight);
      new_column_after_open_bracket_ = false;
      return;
    }

    const int tag = leaf.get().token_enum();
    switch (tag) {
      // Align keywords 'parameter', 'localparam' and 'type' under the same
      // column.
      case verilog_tokentype::TK_parameter:
      case verilog_tokentype::TK_localparam: {
        ReserveNewColumn(leaf, FlushLeft);
        break;
      }

      case verilog_tokentype::TK_type: {
        if (Context().DirectParentIs(NodeEnum::kParamDeclaration)) {
          ReserveNewColumn(leaf, FlushLeft);
        }
        break;
      }

      // Sometimes the parameter identifier which is of token SymbolIdentifier
      // can appear at different paths depending on the parameter type. Make
      // them aligned so they fall under the same column.
      case verilog_tokentype::SymbolIdentifier: {
        if (current_path_ == SyntaxTreePath{2, 0}) {
          SyntaxTreePath new_path{1, 2};
          const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);
          ReserveNewColumn(leaf, FlushLeft);
          return;
        }

        if (Context().DirectParentIs(NodeEnum::kParamType)) {
          ReserveNewColumn(leaf, FlushLeft);
        }
        break;
      }

      // '=' is another column where things should be aligned. But type
      // declarations and localparam cause '=' to appear under two different
      // paths in CST. Align them.
      case '=': {
        if (current_path_ == SyntaxTreePath{2, 1}) {
          SyntaxTreePath new_path{2};
          const ValueSaver<SyntaxTreePath> path_saver(&current_path_, new_path);
          ReserveNewColumn(leaf, FlushLeft);
        }
        break;
      }

      // Align packed and unpacked dimensions
      case '[': {
        if (verilog::analysis::ContextIsInsideDeclarationDimensions(
                Context()) &&
            !Context().IsInside(NodeEnum::kActualParameterList)) {
          // FlushLeft vs. Right doesn't matter, this is a single character.
          ReserveNewColumn(leaf, FlushLeft);
          new_column_after_open_bracket_ = true;
        }
        break;
      }
      case ']': {
        if (verilog::analysis::ContextIsInsideDeclarationDimensions(
                Context()) &&
            !Context().IsInside(NodeEnum::kActualParameterList)) {
          // FlushLeft vs. Right doesn't matter, this is a single character.
          ReserveNewColumn(leaf, FlushLeft);
        }
        break;
      }

      default:
        break;
    }
    VLOG(2) << __FUNCTION__ << ", leaving leaf: " << leaf.get();
  }

 private:
  bool new_column_after_open_bracket_ = false;
};

// Declaration CSTs represent the same fields with different paths (for
// example, an inherited ANSI port is a kPort rather than kPortDeclaration).
// Use semantic column indices for all declaration rows in the opt-in style.
// Never descend into expressions or type internals: their tokens stay compact.
class DeclarationColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit DeclarationColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

  const SyntaxTreeLeaf *Identifier() const { return identifier_; }

  // An inline attribute is part of the text preceding the identifier. In
  // this group, measure that text as a single cell so the attribute on one
  // row and the packed dimensions on another don't add to each other's width.
  static void CompactPrefix(const TokenPartitionTree &row,
                            verible::ColumnPositionTree *columns) {
    auto &fields = columns->Children();
    const auto name =
        std::find_if(fields.begin(), fields.end(), [](const auto &field) {
          return field.Value().path == SyntaxTreePath{kIdentifier};
        });
    if (name == fields.end()) return;
    const auto &first = *row.Value().TokensRange().front().token;
    fields.erase(fields.begin(), name);
    if (fields.front().Value().starting_token != first) {
      fields.emplace(fields.begin(),
                     verible::ColumnPositionEntry{{kPrefix}, first, FlushLeft});
    }
  }

 private:
  enum Field {
    kPrefix,
    kDirection,
    kType,
    kPackedDimensions,
    kIdentifier,
    kUnpackedDimensions,
    kAssignment,
  };

  bool Enabled(Field field) const {
    switch (field) {
      case kPrefix:
        return true;
      case kDirection:
        return style_.declaration_align_direction;
      case kType:
        return style_.declaration_align_type;
      case kPackedDimensions:
        return style_.declaration_align_packed_dimensions;
      case kIdentifier:
        return style_.declaration_align_identifier;
      case kUnpackedDimensions:
        return style_.port_declarations_right_align_unpacked_dimensions;
      case kAssignment:
        return style_.declaration_align_assignment;
    }
    return false;
  }

  void Reserve(const Symbol *symbol, Field field,
               AlignmentColumnProperties properties = FlushLeft) {
    if (!symbol) return;
    const auto *leaf = verible::GetLeftmostLeaf(*symbol);
    if (!leaf) return;
    if (field == kIdentifier && !identifier_) identifier_ = leaf;
    // Ignore subsequent declarators within the same row. Their contents
    // belong to the last cell of the first declaration.
    if (field < last_field_) return;
    last_field_ = field;
    // A disabled field joins the preceding cell actually present on this
    // row, even if there are empty optional fields between the two.
    if (!Enabled(field)) {
      if (!SparseColumns().Children().empty()) return;
      // There is no preceding token (e.g. an inherited name with identifier
      // alignment disabled). Start at the declaration's leading column.
      field = style_.declaration_align_direction ? kDirection : kPrefix;
      properties = FlushLeft;
    }
    ReserveNewColumn(*symbol, properties, SyntaxTreePath{field});
  }

  void Visit(const SyntaxTreeLeaf &) final {}

  void Visit(const SyntaxTreeNode &node) final {
    switch (NodeEnum(node.Tag().tag)) {
      case NodeEnum::kPortDeclaration:
        Reserve(node[0].get(), kDirection);
        Reserve(node[1].get(), kType);
        if (node[2]) node[2]->Accept(this);
        Reserve(node[3].get(), kIdentifier);
        if (node[4]) node[4]->Accept(this);
        if (node.size() > 5 && node[5]) node[5]->Accept(this);
        return;
      case NodeEnum::kPortItem:
      case NodeEnum::kParamDeclaration:
        Reserve(node[0].get(), kDirection);
        if (node[1]) {
          if (node[1]->Kind() == verible::SymbolKind::kLeaf) {
            // A type parameter has the keyword 'type' in this slot.
            Reserve(node[1].get(), kType);
          } else {
            node[1]->Accept(this);
          }
        }
        if (node[2]) node[2]->Accept(this);
        return;
      case NodeEnum::kPort:
        // Only a simple inherited port reference has an identifier column.
        if (node[0] &&
            node[0]->Tag() == verible::NodeTag(NodeEnum::kPortReference)) {
          TreeContextPathVisitor::Visit(node);
        }
        return;
      case NodeEnum::kPortReference:
        Reserve(node[0].get(), kIdentifier);
        if (node.size() > 1 && node[1]) node[1]->Accept(this);
        return;
      case NodeEnum::kDataType:
        // The type's packed dimensions are its fourth child. A type with
        // implicit base type may contain only dimensions.
        for (size_t i = 0; i < node.size(); ++i) {
          if (!node[i]) continue;
          if (node[i]->Tag() == verible::NodeTag(NodeEnum::kPackedDimensions)) {
            node[i]->Accept(this);
          } else {
            Reserve(node[i].get(), kType);
          }
        }
        return;
      case NodeEnum::kTypeInfo:
        Reserve(&node, kType);
        return;
      case NodeEnum::kQualifierList:
        Reserve(&node, kPrefix);
        return;
      case NodeEnum::kPackedDimensions:
        Reserve(&node, kPackedDimensions,
                style_.port_declarations_right_align_packed_dimensions
                    ? FlushRight
                    : FlushLeft);
        return;
      case NodeEnum::kUnpackedDimensions:
      case NodeEnum::kDeclarationDimensions:  // inherited port reference
        if (style_.port_declarations_right_align_unpacked_dimensions) {
          Reserve(&node, kUnpackedDimensions, FlushRight);
        }
        return;
      case NodeEnum::kParamType:
        if (node[0]) node[0]->Accept(this);
        if (node[1]) node[1]->Accept(this);
        Reserve(node[2].get(), kIdentifier);
        if (node[3]) node[3]->Accept(this);
        return;
      case NodeEnum::kDataTypeImplicitBasicIdDimensions:
      case NodeEnum::kDataTypeImplicitIdDimensions:
        if (node[0]) node[0]->Accept(this);
        // The longer form has a delay or drive-strength slot before the ID.
        if (node.size() == 4) {
          Reserve(node[2].get(), kIdentifier);
          if (node[3]) node[3]->Accept(this);
        } else {
          Reserve(node[1].get(), kIdentifier);
          if (node[2]) node[2]->Accept(this);
        }
        return;
      case NodeEnum::kRegisterVariable:
      case NodeEnum::kVariableDeclarationAssignment:
      case NodeEnum::kNetVariable:
        Reserve(node[0].get(), kIdentifier);
        for (size_t i = 1; i < node.size(); ++i) {
          if (node[i]) node[i]->Accept(this);
        }
        return;
      case NodeEnum::kNetDeclarationAssignment:
      case NodeEnum::kTypeAssignment:
        Reserve(node[0].get(), kIdentifier);
        Reserve(node[1].get(), kAssignment);
        return;
      case NodeEnum::kTrailingAssign:
        Reserve(&node, kAssignment);
        return;
      case NodeEnum::kStructUnionMember:
        Reserve(node[0].get(), kPrefix);
        if (node[1]) node[1]->Accept(this);
        if (node[2]) node[2]->Accept(this);
        return;
      case NodeEnum::kDataDeclaration:
      case NodeEnum::kNetDeclaration:
      case NodeEnum::kInstantiationBase:
      case NodeEnum::kInstantiationType:
        TreeContextPathVisitor::Visit(node);
        return;
      case NodeEnum::kGateInstanceRegisterVariableList:
      case NodeEnum::kVariableDeclarationAssignmentList:
      case NodeEnum::kNetVariableDeclarationAssign:
      case NodeEnum::kTypeAssignmentList:
        // Multiple declarators on one row are formatted as a unit.
        if (!node.empty() && node[0]) node[0]->Accept(this);
        return;
      default:
        return;
    }
  }

  Field last_field_ = kPrefix;
  const SyntaxTreeLeaf *identifier_ = nullptr;
};

static const SyntaxTreeLeaf *DeclarationIdentifier(
    const TokenPartitionTree &row, const FormatStyle &style) {
  const auto *origin = row.Value().Origin();
  if (!origin) return nullptr;
  DeclarationColumnSchemaScanner scanner(style);
  origin->Accept(&scanner);
  return scanner.Identifier();
}

static bool IsInheritedDeclaration(const TokenPartitionTree &row,
                                   const FormatStyle &style) {
  const auto *id = DeclarationIdentifier(row, style);
  return id && id == verible::GetLeftmostLeaf(*row.Value().Origin());
}

// This class marks up token-subranges in case items for alignment.
// e.g. "value1, value2: x = f(y);"
// This is suitable for a variety of case-like items: statements, generate
// items.
class CaseItemColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit CaseItemColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

  bool ParentContextIsCaseItem() const {
    return Context().DirectParentIsOneOf(
        {NodeEnum::kCaseItem, NodeEnum::kCaseInsideItem,
         NodeEnum::kGenerateCaseItem, NodeEnum::kDefaultItem});
  }

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());

    if (previous_token_was_case_colon_) {
      if (ParentContextIsCaseItem()) {
        ReserveNewColumn(node, FlushLeft);
        previous_token_was_case_colon_ = false;
      }
    } else {
      switch (tag) {
        case NodeEnum::kCaseItem:
        case NodeEnum::kCaseInsideItem:
        case NodeEnum::kGenerateCaseItem:
        case NodeEnum::kDefaultItem: {
          // Start a new column right away.
          ReserveNewColumn(node, FlushLeft);
          break;
        }
        default:
          break;
      }
    }

    // recursive visitation
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << __FUNCTION__ << ", leaving node: " << tag;
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    VLOG(2) << __FUNCTION__ << ", leaf: " << leaf.get() << " at "
            << TreePathFormatter(Path());
    const int tag = leaf.get().token_enum();
    switch (tag) {
      case ':':
        if (ParentContextIsCaseItem()) {
          // mark the next node as the start of a new column
          previous_token_was_case_colon_ = true;
        }
        break;
      default:
        break;
    }
    VLOG(2) << __FUNCTION__ << ", leaving leaf: " << leaf.get();
  }

 private:
  bool previous_token_was_case_colon_ = false;
};

// This class marks up token-subranges in various assignment statements for
// alignment.  e.g.
// * assign foo = bar;
// * foo = bar;
// * foo <= bar;
class AssignmentColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit AssignmentColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());

    switch (tag) {
      case NodeEnum::kNetVariableAssignment:
        // Keep the first left-hand side in the same cell as assign (and
        // any drive strength or delay). The '=' column is still shared by
        // all rows, including rows with modifiers.
        if (style_.assign_keyword_single_space &&
            Context().DirectParentIs(NodeEnum::kAssignmentList) &&
            Context().IsInside(NodeEnum::kContinuousAssignmentStatement) &&
            Path().back() == 0) {
          break;
        }
        [[fallthrough]];
      case NodeEnum::kBlockingAssignmentStatement:
      case NodeEnum::kNonblockingAssignmentStatement:
      case NodeEnum::kContinuousAssignmentStatement: {
        // Start a new column right away.
        ReserveNewColumn(node, FlushLeft);
        break;
      }
      default:
        break;
    }

    // recursive visitation
    TreeContextPathVisitor::Visit(node);
    VLOG(2) << __FUNCTION__ << ", leaving node: " << tag;
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    VLOG(2) << __FUNCTION__ << ", leaf: " << leaf.get() << " at "
            << TreePathFormatter(Path());
    const int tag = leaf.get().token_enum();
    switch (tag) {
      case '=':  // align at '='
        if (Context().DirectParentIsOneOf(
                {NodeEnum::kNetVariableAssignment,
                 NodeEnum::kBlockingAssignmentStatement})) {
          ReserveNewColumn(leaf, FlushLeft);
        }
        break;
      case verilog_tokentype::TK_LE:  // '<=' for nonblocking assignments
        if (Context().DirectParentIs(
                NodeEnum::kNonblockingAssignmentStatement)) {
          ReserveNewColumn(leaf, FlushLeft);
        }
        break;
      default:
        break;
    }
    VLOG(2) << __FUNCTION__ << ", leaving leaf: " << leaf.get();
  }
};

// Aligns enums that have assignment.
// enum {       // cols:
//   foo = 42   // foo: flush left | =: left | ...: (default left)
// }
class EnumWithAssignmentsColumnSchemaScanner
    : public VerilogColumnSchemaScanner {
 public:
  explicit EnumWithAssignmentsColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    auto tag = NodeEnum(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << ", node: " << tag << " at "
            << TreePathFormatter(Path());

    switch (tag) {
      case NodeEnum::kEnumName:
        ReserveNewColumn(node, FlushLeft);
        break;

      default: {
        // TODO(hzeller): Add third column for the assignment expression and
        // make (configurably?) align right if all of them are numbers ?
        // Need to keep track in little state machine, and across rows, as the
        // right side can also be any expression. If there is any expression,
        // we'd want to keep all left aligned. (nested TODO: keep state across
        // multiple rows ?)
      }
    }

    TreeContextPathVisitor::Visit(node);  // Recurse down.
    VLOG(2) << __FUNCTION__ << ", leaving node: " << tag;
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    VLOG(2) << __FUNCTION__ << ", leaf: " << leaf.get() << " at "
            << TreePathFormatter(Path());

    // Make sure that we only catch an = at the expected point
    if (Context().DirectParentIs(NodeEnum::kTrailingAssign) &&
        leaf.get().token_enum() == '=') {
      ReserveNewColumn(leaf, FlushLeft);
    }

    VLOG(2) << __FUNCTION__ << ", leaving leaf: " << leaf.get();
  }
};

// Distribution items should align on the :/ and := operators.
class DistItemColumnSchemaScanner : public VerilogColumnSchemaScanner {
 public:
  explicit DistItemColumnSchemaScanner(const FormatStyle &style)
      : VerilogColumnSchemaScanner(style) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    const auto tag = NodeEnum(node.Tag().tag);
    switch (tag) {
      case NodeEnum::kDistributionItem:
        // Start first column right away.
        item_column_ = ReserveNewColumn(node, FlushLeft);
        break;
      case NodeEnum::kValueRange: {
        if (!Context().DirectParentIs(NodeEnum::kDistributionItem)) {
          break;
        }
        CHECK_EQ(node.size(), 5);
        CHECK_NOTNULL(item_column_);
        ReserveNewColumn(item_column_, *node[0], FlushLeft,
                         GetSubpath(Path(), {0}));  // '['
        ReserveNewColumn(item_column_, *node[1], FlushRight,
                         GetSubpath(Path(), {1}));  // LHS value
        ReserveNewColumn(item_column_, *node[2], FlushLeft,
                         GetSubpath(Path(), {2}));  // ':'
        ReserveNewColumn(item_column_, *node[3], FlushRight,
                         GetSubpath(Path(), {3}));  // RHS value
        ReserveNewColumn(item_column_, *node[4], FlushLeft,
                         GetSubpath(Path(), {4}));  // ']'
        item_column_ = nullptr;
        return;
      }
      default:
        break;
    }

    TreeContextPathVisitor::Visit(node);  // Recurse down.
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    switch (leaf.get().token_enum()) {
      case verilog_tokentype::TK_COLON_EQ:
      case verilog_tokentype::TK_COLON_DIV: {
        ReserveNewColumn(leaf, FlushLeft);
        break;
      }
      default:
        break;
    }
  }

 private:
  verible::ColumnPositionTree *item_column_ = nullptr;
};

static std::function<
    std::vector<TaggedTokenPartitionRange>(const TokenPartitionRange &)>
PartitionBetweenBlankLines(AlignableSyntaxSubtype subtype) {
  return [subtype](const TokenPartitionRange &range) {
    return verible::GetSubpartitionsBetweenBlankLinesSingleTag(
        range, static_cast<int>(subtype));
  };
}

// Declaration lists already use blank lines as boundaries. In the opt-in
// mode they also honor separator comments when requested. Defer a boundary
// until the next explicit declaration if the preceding declaration has
// inherited names on the other side of it.
static std::function<
    std::vector<TaggedTokenPartitionRange>(const TokenPartitionRange &)>
DeclarationListGroups(AlignableSyntaxSubtype subtype,
                      const FormatStyle &style) {
  if (!style.declaration_column_alignment) {
    return PartitionBetweenBlankLines(subtype);
  }
  const bool carry_inherited =
      style.declaration_align_identifier &&
      (subtype == AlignableSyntaxSubtype::kPortDeclaration ||
       subtype == AlignableSyntaxSubtype::kParameterDeclaration);
  const bool separator_comments =
      SeparatorCommentsBreakGroups(style.alignment_group_boundary);
  return [subtype, style, carry_inherited,
          separator_comments](const TokenPartitionRange &range) {
    std::vector<TaggedTokenPartitionRange> groups;
    auto start = range.begin();
    bool boundary = false;
    bool has_explicit = false;
    const auto split = [&](verible::TokenPartitionIterator row) {
      if (start != row) {
        groups.emplace_back(TokenPartitionRange(start, row),
                            static_cast<int>(subtype));
      }
      start = row;
      boundary = false;
      has_explicit = false;
    };
    for (const auto &section :
         verible::GetSubpartitionsBetweenBlankLines(range)) {
      if (section.begin() != range.begin()) boundary = true;
      for (auto row = section.begin(); row != section.end(); ++row) {
        if (separator_comments &&
            TokensAreAllCommentsOrAttributes(row->Value().TokensRange()) &&
            IsSeparatorComment(*row)) {
          boundary = true;
          continue;
        }
        if (IgnoreCommentsAndPreprocessingDirectives(*row)) continue;
        const bool inherited =
            carry_inherited && IsInheritedDeclaration(*row, style);
        if (boundary && !(has_explicit && inherited)) split(row);
        if (!inherited) {
          // A declaration containing forced line breaks cannot participate
          // in tabular alignment. Keep its inherited names with it.
          if (carry_inherited && DeclarationRowHasLineBreak(*row)) {
            split(row);
            boundary = true;
          }
          has_explicit = true;
        }
      }
    }
    if (start != range.end()) {
      groups.emplace_back(TokenPartitionRange(start, range.end()),
                          static_cast<int>(subtype));
    }
    return groups;
  };
}

// Each alignment group subtype maps to a set of functions.
struct AlignmentGroupHandlers {
  std::function<verible::AlignmentCellScannerFunction(
      const FormatStyle &vstyle)>
      column_scanner_func;
  std::function<verible::AlignmentPolicy(const FormatStyle &vstyle)>
      policy_func;
};

// Convert a pointer-to-member to a function/lambda that accesses that member.
// Returns the referenced member by value.
// TODO(fangism): move this to an STL-style util/functional library
template <typename MemberType, typename StructType>
static std::function<MemberType(const StructType &)>
function_from_pointer_to_member(MemberType StructType::*member) {
  return [member](const StructType &obj) { return obj.*member; };
}

using AlignmentHandlerMapType =
    std::map<AlignableSyntaxSubtype, AlignmentGroupHandlers>;

static void non_tree_column_scanner(
    verible::FormatTokenRange leading_tokens,
    verible::FormatTokenRange trailing_tokens,
    verible::ColumnPositionTree *column_entries) {
  static const SyntaxTreePath kLeadingTokensPath = {
      kLeadingNonTreeTokenPathIndex};
  static const SyntaxTreePath kTrailingCommaPath = {
      kTrailingNonTreeTokenPathIndex, 0};
  static const SyntaxTreePath kTrailingCommentPath = {
      kTrailingNonTreeTokenPathIndex, 1};

  VLOG(4) << __FUNCTION__ << "\nleading tokens: "
          << verible::StringSpanOfTokenRange(leading_tokens)
          << "\ntrailing tokens: "
          << verible::StringSpanOfTokenRange(trailing_tokens);

  if (!leading_tokens.empty()) {
    column_entries->Children().emplace_back(verible::ColumnPositionEntry{
        kLeadingTokensPath, *leading_tokens.front().token, FlushLeft});
  }

  if (trailing_tokens.empty()) return;

  const auto separator_it =
      std::find_if(trailing_tokens.begin(), trailing_tokens.end(),
                   [](const PreFormatToken &tok) {
                     return tok.TokenEnum() == ',' || tok.TokenEnum() == ':';
                   });

  auto comment_it = trailing_tokens.begin();

  if (separator_it != trailing_tokens.end()) {
    AlignmentColumnProperties prop;
    prop.contains_delimiter = true;
    const verible::ColumnPositionEntry column{kTrailingCommaPath,
                                              *separator_it->token, prop};
    column_entries->Children().emplace_back(column);

    comment_it = separator_it + 1;
  }
  if (comment_it != trailing_tokens.end() &&
      (comment_it->token->token_enum() == TK_COMMENT_BLOCK ||
       comment_it->token->token_enum() == TK_EOL_COMMENT)) {
    const verible::ColumnPositionEntry column{kTrailingCommentPath,
                                              *comment_it->token, FlushLeft};
    column_entries->Children().emplace_back(column);
  }
}

// Global registry of all known alignment handlers for Verilog.
// This organization lets the same handlers be re-used in multiple
// syntactic contexts, e.g. data declarations can be module items and
// generate items and block statement items.
static const AlignmentHandlerMapType &AlignmentHandlerLibrary() {
  static const auto *handler_map = new AlignmentHandlerMapType{
      {AlignableSyntaxSubtype::kDataDeclaration,
       {UnstyledAlignmentCellScannerGenerator<
            DataDeclarationColumnSchemaScanner>(),
        function_from_pointer_to_member(
            &FormatStyle::module_net_variable_alignment)}},
      {AlignableSyntaxSubtype::kNamedActualParameters,
       {UnstyledAlignmentCellScannerGenerator<
            ActualNamedParameterColumnSchemaScanner>(non_tree_column_scanner),
        function_from_pointer_to_member(
            &FormatStyle::named_parameter_alignment)}},
      {AlignableSyntaxSubtype::kNamedActualPorts,
       {UnstyledAlignmentCellScannerGenerator<
            ActualNamedPortColumnSchemaScanner>(non_tree_column_scanner),
        function_from_pointer_to_member(&FormatStyle::named_port_alignment)}},
      {AlignableSyntaxSubtype::kParameterDeclaration,
       {UnstyledAlignmentCellScannerGenerator<
            ParameterDeclarationColumnSchemaScanner>(non_tree_column_scanner),
        function_from_pointer_to_member(
            &FormatStyle::formal_parameters_alignment)}},
      {AlignableSyntaxSubtype::kBodyParameterDeclaration,
       {UnstyledAlignmentCellScannerGenerator<
            ParameterDeclarationColumnSchemaScanner>(non_tree_column_scanner),
        function_from_pointer_to_member(
            &FormatStyle::parameter_declaration_alignment)}},
      {AlignableSyntaxSubtype::kPortDeclaration,
       {UnstyledAlignmentCellScannerGenerator<
            PortDeclarationColumnSchemaScanner>(non_tree_column_scanner),
        function_from_pointer_to_member(
            &FormatStyle::port_declarations_alignment)}},
      {AlignableSyntaxSubtype::kStructUnionMember,
       {UnstyledAlignmentCellScannerGenerator<
            StructUnionMemberColumnSchemaScanner>(non_tree_column_scanner),
        function_from_pointer_to_member(
            &FormatStyle::struct_union_members_alignment)}},
      {AlignableSyntaxSubtype::kClassMemberVariables,
       {UnstyledAlignmentCellScannerGenerator<
            ClassPropertyColumnSchemaScanner>(),
        function_from_pointer_to_member(
            &FormatStyle::class_member_variable_alignment)}},
      {AlignableSyntaxSubtype::kCaseLikeItems,
       {UnstyledAlignmentCellScannerGenerator<CaseItemColumnSchemaScanner>(),
        [](const FormatStyle &style) {
          if (style.case_item_body_single_space &&
              style.case_items_alignment !=
                  verible::AlignmentPolicy::kPreserve) {
            // The case-item body column would pad after the colon. Use
            // ordinary token spacing to keep that gap to one space.
            return verible::AlignmentPolicy::kFlushLeft;
          }
          return style.case_items_alignment;
        }}},
      {AlignableSyntaxSubtype::kContinuousAssignment,
       {UnstyledAlignmentCellScannerGenerator<AssignmentColumnSchemaScanner>(),
        function_from_pointer_to_member(
            &FormatStyle::assignment_statement_alignment)}},
      {AlignableSyntaxSubtype::kBlockingAssignment,
       {UnstyledAlignmentCellScannerGenerator<AssignmentColumnSchemaScanner>(),
        function_from_pointer_to_member(
            &FormatStyle::assignment_statement_alignment)}},
      {AlignableSyntaxSubtype::kNonBlockingAssignment,
       {UnstyledAlignmentCellScannerGenerator<AssignmentColumnSchemaScanner>(),
        function_from_pointer_to_member(
            &FormatStyle::assignment_statement_alignment)}},
      {AlignableSyntaxSubtype::kEnumListAssignment,
       {UnstyledAlignmentCellScannerGenerator<
            EnumWithAssignmentsColumnSchemaScanner>(non_tree_column_scanner),
        function_from_pointer_to_member(
            &FormatStyle::enum_assignment_statement_alignment)}},
      {AlignableSyntaxSubtype::kDistItem,
       {UnstyledAlignmentCellScannerGenerator<DistItemColumnSchemaScanner>(),
        function_from_pointer_to_member(
            &FormatStyle::distribution_items_alignment)}},
  };
  return *handler_map;
}

static verible::AlignmentCellScannerFunction AlignmentColumnScannerSelector(
    const FormatStyle &vstyle, int subtype) {
  if (vstyle.declaration_column_alignment) {
    switch (AlignableSyntaxSubtype(subtype)) {
      case AlignableSyntaxSubtype::kPortDeclaration:
      case AlignableSyntaxSubtype::kParameterDeclaration:
      case AlignableSyntaxSubtype::kBodyParameterDeclaration:
      case AlignableSyntaxSubtype::kStructUnionMember:
        return UnstyledAlignmentCellScannerGenerator<
            DeclarationColumnSchemaScanner>(non_tree_column_scanner)(vstyle);
      case AlignableSyntaxSubtype::kDataDeclaration:
      case AlignableSyntaxSubtype::kClassMemberVariables:
        return UnstyledAlignmentCellScannerGenerator<
            DeclarationColumnSchemaScanner>()(vstyle);
      default:
        break;
    }
  }
  static const auto &handler_map = AlignmentHandlerLibrary();
  const auto iter = handler_map.find(AlignableSyntaxSubtype(subtype));
  CHECK(iter != handler_map.end()) << "subtype: " << subtype;
  return iter->second.column_scanner_func(vstyle);
}

static verible::AlignmentPolicy AlignmentPolicySelector(
    const FormatStyle &vstyle, int subtype) {
  static const auto &handler_map = AlignmentHandlerLibrary();
  const auto iter = handler_map.find(AlignableSyntaxSubtype(subtype));
  CHECK(iter != handler_map.end()) << "subtype: " << subtype;
  return iter->second.policy_func(vstyle);
}

static std::vector<AlignablePartitionGroup> ExtractAlignablePartitionGroups(
    const std::function<std::vector<TaggedTokenPartitionRange>(
        const TokenPartitionRange &)> &group_extractor,
    const verible::IgnoreAlignmentRowPredicate &ignore_group_predicate,
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  const std::vector<TaggedTokenPartitionRange> ranges(
      group_extractor(full_range));
  std::vector<AlignablePartitionGroup> groups;
  groups.reserve(ranges.size());
  for (const auto &range : ranges) {
    // Use the alignment scanner and policy that correspond to the
    // match_subtype.  This supports aligning a heterogenous collection of
    // alignable partition groups from the same parent partition (full_range).
    const bool declaration_columns =
        vstyle.declaration_column_alignment &&
        IsDeclarationAlignmentSubtype(range.match_subtype);
    const auto ignore_row = [&](const TokenPartitionTree &row) {
      if (ignore_group_predicate(row)) return true;
      if (!declaration_columns) return false;
      return DeclarationRowHasLineBreak(row);
    };
    verible::AlignmentCellScannerFunction inference_scanner;
    if (vstyle.assign_keyword_single_space &&
        AlignableSyntaxSubtype(range.match_subtype) ==
            AlignableSyntaxSubtype::kContinuousAssignment) {
      // Preserve the existing inference heuristics before applying the new
      // column layout to groups that choose alignment.
      FormatStyle inference_style = vstyle;
      inference_style.assign_keyword_single_space = false;
      inference_scanner =
          AlignmentColumnScannerSelector(inference_style, range.match_subtype);
    }
    const auto rows = FilterAlignablePartitions(range.range, ignore_row);
    auto scanner = AlignmentColumnScannerSelector(vstyle, range.match_subtype);
    if (declaration_columns && vstyle.declaration_align_identifier &&
        std::any_of(rows.begin(), rows.end(), [](const auto &row) {
          return row->Value().TokensRange().front().TokenEnum() == TK_ATTRIBUTE;
        })) {
      scanner = [scan = std::move(scanner)](const TokenPartitionTree &row) {
        auto columns = scan(row);
        DeclarationColumnSchemaScanner::CompactPrefix(row, &columns);
        return columns;
      };
    }
    groups.emplace_back(rows, scanner,
                        AlignmentPolicySelector(vstyle, range.match_subtype),
                        inference_scanner);
    if (groups.back().IsEmpty()) groups.pop_back();
  }
  return groups;
}

using AlignSyntaxGroupsFunction =
    std::function<std::vector<AlignablePartitionGroup>(
        const TokenPartitionRange &range, const FormatStyle &style)>;

// A modport row's origin is its simple port, with an optional direction
// attached by the tree unwrapper. Use the public name (or the leading dot
// of an explicit port mapping) as the second column.
static const SyntaxTreeLeaf *ModportPortName(const TokenPartitionTree &row) {
  const auto *origin = verible::MaybeNode(row.Value().Origin());
  if (!origin || !origin->MatchesTag(NodeEnum::kModportSimplePort)) {
    return nullptr;
  }
  return verible::GetLeftmostLeaf(*origin);
}

static verible::ColumnPositionTree ScanModportRow(const TokenPartitionTree &row,
                                                  const FormatStyle &style) {
  verible::ColumnPositionTree columns({{}, verible::TokenInfo::EOFToken(), {}});
  const auto tokens = row.Value().TokensRange();
  const auto *name = ModportPortName(row);
  CHECK_NOTNULL(name);
  if (*tokens.front().token != name->get()) {
    columns.Children().emplace_back(verible::ColumnPositionEntry{
        {style.declaration_align_direction ? 1 : 0},
        *tokens.front().token,
        FlushLeft});
  }
  columns.Children().emplace_back(
      verible::ColumnPositionEntry{{2}, name->get(), FlushLeft});
  return columns;
}

static std::vector<AlignablePartitionGroup> AlignModportPorts(
    const TokenPartitionRange &full_range, const FormatStyle &style) {
  std::vector<AlignablePartitionGroup> groups;
  if (!style.declaration_align_identifier) return groups;
  const auto scanner = [style](const TokenPartitionTree &row) {
    return ScanModportRow(row, style);
  };
  std::vector<verible::TokenPartitionIterator> rows;
  bool boundary = false;
  const auto finish_group = [&] {
    if (!rows.empty()) {
      groups.emplace_back(rows, scanner, verible::AlignmentPolicy::kAlign);
      rows.clear();
    }
    boundary = false;
  };
  for (const auto &range :
       verible::GetSubpartitionsBetweenBlankLines(full_range)) {
    if (range.begin() != full_range.begin()) boundary = true;
    for (auto row = range.begin(); row != range.end(); ++row) {
      if (IgnoreCommentsAndPreprocessingDirectives(*row)) {
        if (SeparatorCommentsBreakGroups(style.alignment_group_boundary) &&
            IsSeparatorComment(*row))
          boundary = true;
        continue;
      }
      const auto *name = ModportPortName(*row);
      if (!name || DeclarationRowHasLineBreak(*row)) {
        finish_group();
        continue;
      }
      // Keep inherited names with their direction across blank lines and
      // separator comments until the next explicit direction.
      if (boundary &&
          *row->Value().TokensRange().front().token != name->get()) {
        finish_group();
      }
      rows.push_back(row);
    }
  }
  finish_group();
  return groups;
}

static std::vector<AlignablePartitionGroup> AlignPortDeclarations(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  return ExtractAlignablePartitionGroups(
      DeclarationListGroups(AlignableSyntaxSubtype::kPortDeclaration, vstyle),
      vstyle.declaration_column_alignment
          ? &IgnoreWithinDeclarationPortGroup
          : &IgnoreWithinPortDeclarationPartitionGroup,
      full_range, vstyle);
}

static std::vector<AlignablePartitionGroup> AlignStructUnionMembers(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  return ExtractAlignablePartitionGroups(
      DeclarationListGroups(AlignableSyntaxSubtype::kStructUnionMember, vstyle),
      &IgnoreWithinStructUnionMemberPartitionGroup, full_range, vstyle);
}

static std::vector<AlignablePartitionGroup> AlignActualNamedParameters(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  return ExtractAlignablePartitionGroups(
      PartitionBetweenBlankLines(
          AlignableSyntaxSubtype::kNamedActualParameters),
      &IgnoreWithinActualNamedParameterPartitionGroup, full_range, vstyle);
}

static std::vector<AlignablePartitionGroup> AlignActualNamedPorts(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  return ExtractAlignablePartitionGroups(
      PartitionBetweenBlankLines(AlignableSyntaxSubtype::kNamedActualPorts),
      &IgnoreWithinActualNamedPortPartitionGroup, full_range, vstyle);
}

// Extracts alignable partition groups, optionally pre-splitting the range at
// blank lines when the alignment_group_boundary style setting requires it.
static std::vector<AlignablePartitionGroup>
ExtractAlignablePartitionGroupsWithBoundary(
    const std::function<std::vector<TaggedTokenPartitionRange>(
        const TokenPartitionRange &)> &group_extractor,
    const verible::IgnoreAlignmentRowPredicate &ignore_group_predicate,
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  if (!BlankLinesBreakGroups(vstyle.alignment_group_boundary)) {
    return ExtractAlignablePartitionGroups(
        group_extractor, ignore_group_predicate, full_range, vstyle);
  }
  // Pre-split at blank lines, then apply grouping to each sub-range.
  std::vector<AlignablePartitionGroup> all_groups;
  const auto sub_ranges =
      verible::GetSubpartitionsBetweenBlankLines(full_range);
  for (const auto &sub_range : sub_ranges) {
    auto groups = ExtractAlignablePartitionGroups(
        group_extractor, ignore_group_predicate, sub_range, vstyle);
    for (const auto &group : groups) {
      all_groups.push_back(group);
    }
  }
  return all_groups;
}

static std::vector<AlignablePartitionGroup> AlignModuleItems(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  // Applies to module/interface, generate, and package item lists.
  // Handles data/net/variable declarations, parameter/localparam
  // declarations, and continuous assignment statements.
  auto group_extractor = [&vstyle](const TokenPartitionRange &range) {
    return GetConsecutiveModuleItemGroups(range,
                                          vstyle.alignment_group_boundary);
  };
  return ExtractAlignablePartitionGroupsWithBoundary(
      group_extractor, &IgnoreCommentsAndPreprocessingDirectives, full_range,
      vstyle);
}

static std::vector<AlignablePartitionGroup> AlignClassItems(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  // TODO(fangism): align other class items besides member variables.
  auto group_extractor = [&vstyle](const TokenPartitionRange &range) {
    return GetConsecutiveClassItemGroups(range,
                                         vstyle.alignment_group_boundary);
  };
  return ExtractAlignablePartitionGroupsWithBoundary(
      group_extractor, &IgnoreCommentsAndPreprocessingDirectives, full_range,
      vstyle);
}

static std::vector<AlignablePartitionGroup> AlignCaseItems(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  return ExtractAlignablePartitionGroups(
      PartitionBetweenBlankLines(AlignableSyntaxSubtype::kCaseLikeItems),
      &IgnoreMultilineCaseStatements, full_range, vstyle);
}

static std::vector<AlignablePartitionGroup> AlignEnumItems(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  return ExtractAlignablePartitionGroups(
      PartitionBetweenBlankLines(AlignableSyntaxSubtype::kEnumListAssignment),
      &IgnoreCommentsAndPreprocessingDirectives, full_range, vstyle);
}

// Aligns formal parameters in #(...) headers (module/interface/class port
// parameter lists).  Body-level parameter/localparam declarations are
// handled by AlignModuleItems which dispatches through
// GetConsecutiveModuleItemGroups.
static std::vector<AlignablePartitionGroup> AlignParameterDeclarations(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  return ExtractAlignablePartitionGroups(
      DeclarationListGroups(AlignableSyntaxSubtype::kParameterDeclaration,
                            vstyle),
      &IgnoreWithinPortDeclarationPartitionGroup, full_range, vstyle);
}

static std::vector<AlignablePartitionGroup> AlignStatements(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  auto group_extractor = [&vstyle](const TokenPartitionRange &range) {
    return GetAlignableStatementGroups(range, vstyle.alignment_group_boundary);
  };
  return ExtractAlignablePartitionGroupsWithBoundary(
      group_extractor, &IgnoreCommentsAndPreprocessingDirectives, full_range,
      vstyle);
}

static std::vector<AlignablePartitionGroup> AlignDistItems(
    const TokenPartitionRange &full_range, const FormatStyle &vstyle) {
  return ExtractAlignablePartitionGroups(
      PartitionBetweenBlankLines(AlignableSyntaxSubtype::kDistItem),
      &IgnoreCommentsAndPreprocessingDirectives, full_range, vstyle);
}

// Return the opening parenthesis of an explicit named connection. Implicit
// connections and wildcards do not have a parenthesis column.
static const verible::TokenInfo *NamedConnectionParen(
    const Symbol &connection) {
  const auto tag = NodeEnum(connection.Tag().tag);
  if (connection.Kind() != verible::SymbolKind::kNode ||
      (tag != NodeEnum::kParamByName && tag != NodeEnum::kActualNamedPort)) {
    return nullptr;
  }
  const auto *paren_group = verible::GetSubtreeAsSymbol(connection, tag, 2);
  if (paren_group == nullptr) return nullptr;
  const auto *leaf = verible::GetLeftmostLeaf(*paren_group);
  return leaf != nullptr && leaf->get().token_enum() == '(' ? &leaf->get()
                                                            : nullptr;
}

static bool CanAlignNamedConnections(verible::AlignmentPolicy policy) {
  return policy == verible::AlignmentPolicy::kAlign ||
         policy == verible::AlignmentPolicy::kInferUserIntent;
}

// A list consisting of one explicit connection can be hoisted by the tree
// unwrapper. Discover these lists in the CST even when no alignment partition
// survives. Singleton groups inside larger lists are found during alignment.
class SingletonNamedConnectionScanner : public verible::TreeContextVisitor {
 public:
  SingletonNamedConnectionScanner(const FormatStyle &style,
                                  std::string_view full_text,
                                  const ByteOffsetSet &disabled_ranges,
                                  SingletonNamedConnections *connections)
      : style_(style),
        full_text_(full_text),
        disabled_ranges_(disabled_ranges),
        connections_(connections) {}

 protected:
  void Visit(const SyntaxTreeNode &node) final {
    const auto tag = NodeEnum(node.Tag().tag);
    if ((tag == NodeEnum::kActualParameterByNameList &&
         CanAlignNamedConnections(style_.named_parameter_alignment)) ||
        (tag == NodeEnum::kPortActualList &&
         CanAlignNamedConnections(style_.named_port_alignment) &&
         (Context().IsInside(NodeEnum::kDataDeclaration) ||
          Context().IsInside(NodeEnum::kBindDirective)))) {
      if (!Context().IsInside(tag)) Collect(node);
    }
    TreeContextVisitor::Visit(node);
  }

 private:
  void Collect(const SyntaxTreeNode &node) {
    const verible::TokenInfo *paren = nullptr;
    for (const auto &child : node.children()) {
      if (!child || child->Kind() == verible::SymbolKind::kLeaf) continue;
      // Leave lists with preprocessor clauses to the partition-based grouping.
      const auto tag = NodeEnum(child->Tag().tag);
      if (tag != NodeEnum::kParamByName && tag != NodeEnum::kActualNamedPort) {
        return;
      }
      if (const auto *candidate = NamedConnectionParen(*child)) {
        if (paren != nullptr) return;
        paren = candidate;
      }
    }
    if (paren == nullptr) return;
    const auto span = verible::StringSpanOfSymbol(node);
    const auto disabled =
        disabled_ranges_.LowerBound(span.data() - full_text_.data());
    if (disabled != disabled_ranges_.end() &&
        disabled->first < span.end() - full_text_.begin()) {
      return;
    }
    connections_->insert(paren->left(full_text_));
  }

  const FormatStyle &style_;
  const std::string_view full_text_;
  const ByteOffsetSet &disabled_ranges_;
  SingletonNamedConnections *const connections_;
};

SingletonNamedConnections FindSingletonNamedConnections(
    const FormatStyle &style, const Symbol &root, std::string_view full_text,
    const ByteOffsetSet &disabled_ranges) {
  SingletonNamedConnections connections;
  if (style.NamedConnectionSpacingEnabled()) {
    SingletonNamedConnectionScanner scanner(style, full_text, disabled_ranges,
                                            &connections);
    root.Accept(&scanner);
  }
  return connections;
}

void PadSingletonNamedConnections(const FormatStyle &style,
                                  std::string_view full_text,
                                  const SingletonNamedConnections &connections,
                                  verible::FormattedExcerpt *line) {
  if (connections.empty()) return;
  const int gap = style.NamedConnectionMinimumGap();
  const int tab_width =
      style.alignment_column_mode == AlignmentColumnMode::kTabStop
          ? style.indentation_spaces
          : 0;
  using verible::SpacingDecision;
  auto &tokens = line->MutableTokens();
  if (tokens.empty() ||
      tokens.front().before.action == SpacingDecision::kPreserve) {
    return;
  }
  auto first = connections.lower_bound(tokens.front().token->left(full_text));
  if (first == connections.end() ||
      *first > tokens.back().token->left(full_text))
    return;
  int column = line->IndentationSpaces();
  std::vector<std::pair<verible::FormattedToken *, int>> padding;
  // Defer changes until the entire physical line (including comments) fits.
  const auto finish_line = [&] {
    if (column <= style.column_limit) {
      for (const auto &[token, spaces] : padding) {
        token->before.spaces = spaces;
        if (style.AlignWithTabs())
          token->before.action = SpacingDecision::kAlign;
      }
    }
    padding.clear();
    column = 0;
  };
  const auto append_text = [&](std::string_view text) {
    for (;;) {
      const auto newline = text.find('\n');
      column = verible::AdvancingTextNewColumnPosition(
          column, text.substr(0, newline), style.TabWidth());
      if (newline == std::string_view::npos) break;
      finish_line();
      text.remove_prefix(newline + 1);
    }
  };
  for (auto &token : tokens) {
    if (&token == &tokens.front()) {
      if (token.before.action == SpacingDecision::kAlign)
        column += token.before.spaces;
    } else if (token.before.action == SpacingDecision::kWrap) {
      finish_line();
      column = token.before.spaces;
    } else if (token.before.action == SpacingDecision::kPreserve) {
      if (token.before.preserved_space_start !=
          verible::string_view_null_iterator()) {
        append_text(token.OriginalLeadingSpaces());
      } else {
        column += token.before.spaces;
      }
    } else {
      int spaces = token.before.spaces;
      if (token.before.action == SpacingDecision::kAppend &&
          connections.count(token.token->left(full_text))) {
        spaces = std::max(spaces, gap);
        if (tab_width > 1) {
          spaces += (tab_width - (column + spaces) % tab_width) % tab_width;
        }
        if (spaces != token.before.spaces || style.AlignWithTabs()) {
          padding.emplace_back(&token, spaces);
        }
      }
      column += spaces;
    }
    append_text(token.token->text());
  }
  finish_line();
}

// Measure a declaration's identifier using ordinary token spacing. When
// a mandatory break separates the identifier into its own partition, use
// that partition's indentation.
static int CompactIdentifierColumn(const TokenPartitionTree &row,
                                   const SyntaxTreeLeaf &identifier,
                                   int column_limit) {
  if (DeclarationRowHasLineBreak(row)) {
    for (const auto &child : row.Children()) {
      const int column =
          CompactIdentifierColumn(child, identifier, column_limit);
      if (column >= 0) return column;
    }
    return -1;
  }
  int column = row.Value().IndentationSpaces();
  int identifier_column = -1;
  const auto tokens = row.Value().TokensRange();
  for (auto token = tokens.begin(); token != tokens.end(); ++token) {
    if (token != tokens.begin()) column += token->before.spaces_required;
    if (*token->token == identifier.get()) identifier_column = column;
    column += token->Text().size();
  }
  return column <= column_limit ? identifier_column : -1;
}

// When inference selects compact spacing or alignment falls back to it,
// indent inherited names under the preceding declaration's identifier.
// Other fields retain their spacing. A successfully aligned declaration
// already has its continuations in the same identifier column.
static void IndentInheritedDeclarationRows(
    const FormatStyle &style, std::string_view full_text,
    const ByteOffsetSet &disabled_byte_ranges, TokenPartitionTree *list) {
  using verible::PartitionPolicyEnum;
  const bool modport = list->Value().Origin()->Tag() ==
                       verible::NodeTag(NodeEnum::kModportPortList);
  int identifier_column = -1;
  for (auto it = list->Children().begin(); it != list->Children().end(); ++it) {
    auto &row = *it;
    const auto tokens = row.Value().TokensRange();
    if (TokensAreAllCommentsOrAttributes(tokens) ||
        (!tokens.empty() &&
         IsPreprocessorKeyword(
             static_cast<verilog_tokentype>(tokens.front().TokenEnum())))) {
      continue;
    }
    const auto *identifier =
        modport ? ModportPortName(row) : DeclarationIdentifier(row, style);
    if (!identifier || verible::AnyPartitionSubRangeIsDisabled(
                           TokenPartitionRange(it, std::next(it)), full_text,
                           disabled_byte_ranges)) {
      identifier_column = -1;
      continue;
    }
    const bool inherits =
        modport ? *tokens.front().token == identifier->get()
                : identifier == verible::GetLeftmostLeaf(*row.Value().Origin());
    const bool already_formatted =
        row.Value().PartitionPolicy() == PartitionPolicyEnum::kAlreadyFormatted;
    if (!inherits) {
      identifier_column =
          already_formatted
              ? -1
              : CompactIdentifierColumn(row, *identifier, style.column_limit);
      continue;
    }
    if (identifier_column < 0 || DeclarationRowHasLineBreak(row) ||
        tokens.empty() || *tokens.front().token != identifier->get()) {
      continue;
    }
    int width = 0;
    if (already_formatted) {
      // Inherited-only aligned groups can align their initializers. Inline
      // cell indentations are relative to the parent row's indentation.
      for (const auto &cell : row.Children()) {
        width += cell.Value().IndentationSpaces();
        const auto cell_tokens = cell.Value().TokensRange();
        for (auto token = cell_tokens.begin(); token != cell_tokens.end();
             ++token) {
          if (token != cell_tokens.begin())
            width += token->before.spaces_required;
          width += token->Text().size();
        }
      }
      if (width == 0) continue;
    } else {
      for (auto token = tokens.begin(); token != tokens.end(); ++token) {
        if (token != tokens.begin()) width += token->before.spaces_required;
        width += token->Text().size();
      }
    }
    if (identifier_column + width <= style.column_limit) {
      if (already_formatted) {
        row.Value().SetIndentationSpaces(identifier_column);
      } else {
        verible::AdjustIndentationAbsolute(&row, identifier_column);
      }
    }
  }
}

void TabularAlignTokenPartitions(const FormatStyle &style,
                                 std::string_view full_text,
                                 const ByteOffsetSet &disabled_byte_ranges,
                                 TokenPartitionTree *partition_ptr,
                                 SingletonNamedConnections *singletons) {
  VLOG(1) << __FUNCTION__;
  auto &partition = *partition_ptr;
  auto &uwline = partition.Value();
  const auto *origin = uwline.Origin();
  VLOG(2) << "origin is nullptr? " << (origin == nullptr);
  if (origin == nullptr) return;
  const SyntaxTreeNode *node = verible::MaybeNode(origin);
  VLOG(2) << "origin is node? " << (node != nullptr);
  if (node == nullptr) return;
  // Dispatch aligning function based on syntax tree node type.

  static const auto *const kAlignHandlers =
      new std::map<NodeEnum, AlignSyntaxGroupsFunction>{
          {NodeEnum::kModportPortList, &AlignModportPorts},
          {NodeEnum::kPortDeclarationList, &AlignPortDeclarations},
          {NodeEnum::kPortList, &AlignPortDeclarations},
          {NodeEnum::kStructUnionMemberList, &AlignStructUnionMembers},
          {NodeEnum::kActualParameterByNameList, &AlignActualNamedParameters},
          {NodeEnum::kPortActualList, &AlignActualNamedPorts},
          // module/interface bodies
          {NodeEnum::kModuleItemList, &AlignModuleItems},
          {NodeEnum::kGenerateItemList, &AlignModuleItems},
          // package bodies
          {NodeEnum::kPackageItemList, &AlignModuleItems},
          {NodeEnum::kFormalParameterList, &AlignParameterDeclarations},
          {NodeEnum::kClassItems, &AlignClassItems},
          // various case-like constructs:
          {NodeEnum::kCaseItemList, &AlignCaseItems},
          {NodeEnum::kCaseInsideItemList, &AlignCaseItems},
          {NodeEnum::kGenerateCaseItemList, &AlignCaseItems},
          {NodeEnum::kEnumNameList, &AlignEnumItems},
          // align various statements, like assignments
          {NodeEnum::kStatementList, &AlignStatements},
          {NodeEnum::kBlockItemStatementList, &AlignStatements},
          {NodeEnum::kFunctionItemList, &AlignStatements},
          {NodeEnum::kDistributionItemList, &AlignDistItems},
      };
  const auto handler_iter = kAlignHandlers->find(NodeEnum(node->Tag().tag));
  if (handler_iter == kAlignHandlers->end()) return;

  const AlignSyntaxGroupsFunction &alignment_partitioner = handler_iter->second;
  const ExtractAlignmentGroupsFunction extract_alignment_groups =
      [&](const TokenPartitionRange &range) {
        auto groups = alignment_partitioner(range, style);
        const auto tag = NodeEnum(node->Tag().tag);
        const bool named =
            (tag == NodeEnum::kActualParameterByNameList &&
             CanAlignNamedConnections(style.named_parameter_alignment)) ||
            (tag == NodeEnum::kPortActualList &&
             CanAlignNamedConnections(style.named_port_alignment));
        if (named && style.NamedConnectionSpacingEnabled()) {
          for (const auto &group : groups) {
            const auto rows = group.Range();
            const bool eligible =
                rows.size() == 1 && !verible::AnyPartitionSubRangeIsDisabled(
                                        rows, full_text, disabled_byte_ranges);
            for (const auto &row : rows) {
              if (const auto *row_origin = row.Value().Origin()) {
                if (const auto *paren = NamedConnectionParen(*row_origin)) {
                  const int offset = paren->left(full_text);
                  if (eligible)
                    singletons->insert(offset);
                  else
                    singletons->erase(offset);
                }
              }
            }
          }
        }
        return groups;
      };

  verible::TabularAlignTokens(
      style.column_limit, full_text, disabled_byte_ranges,
      extract_alignment_groups, &partition,
      style.alignment_column_mode == AlignmentColumnMode::kTabStop
          ? style.indentation_spaces
          : 0,
      style.alignment_tab_stop_subcolumns, style.TabWidth());

  const auto tag = NodeEnum(node->Tag().tag);
  const auto aligns = [](verible::AlignmentPolicy policy) {
    return policy == verible::AlignmentPolicy::kAlign ||
           policy == verible::AlignmentPolicy::kInferUserIntent;
  };
  if (tag == NodeEnum::kModportPortList && style.declaration_align_identifier) {
    IndentInheritedDeclarationRows(style, full_text, disabled_byte_ranges,
                                   &partition);
  } else if (style.declaration_column_alignment &&
             style.declaration_align_identifier &&
             (((tag == NodeEnum::kPortDeclarationList ||
                tag == NodeEnum::kPortList) &&
               aligns(style.port_declarations_alignment)) ||
              (tag == NodeEnum::kFormalParameterList &&
               aligns(style.formal_parameters_alignment)))) {
    IndentInheritedDeclarationRows(style, full_text, disabled_byte_ranges,
                                   &partition);
  }

  VLOG(1) << "end of " << __FUNCTION__;
}

}  // namespace formatter
}  // namespace verilog
