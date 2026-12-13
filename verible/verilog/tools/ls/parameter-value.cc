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
//

#include "verible/verilog/tools/ls/parameter-value.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <system_error>

#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-utils.h"
#include "verible/verilog/CST/dimensions.h"
#include "verible/verilog/CST/expression.h"
#include "verible/verilog/CST/numbers.h"
#include "verible/verilog/CST/parameters.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/symbol-table.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {
namespace {

using verible::Symbol;
using verible::SyntaxTreeNode;

struct Integer {
  int64_t value;
  // Arithmetic is supported for signed 32-bit operands.
  bool signed_int;
};

struct IntegerType {
  int width;  // Zero for an implicit type.
  bool is_signed;
};

constexpr IntegerType kSignedInt{32, true};

bool Fits(int64_t value, IntegerType type) {
  if (type.is_signed && type.width == 64) return true;
  const int value_bits = type.width - type.is_signed;
  if (value_bits >= 63) return value >= 0;
  const int64_t limit = int64_t{1} << value_bits;
  return value >= (type.is_signed ? -limit : 0) && value < limit;
}

std::optional<IntegerType> DeclaredIntegerType(const SymbolInfo &info) {
  if (info.is_type_parameter || !info.declaration_syntax) return std::nullopt;
  const auto *raw_type = GetParamTypeSymbol(*info.declaration_syntax);
  const auto *type = verible::MaybeNode(raw_type);
  if (!type || !type->MatchesTag(NodeEnum::kParamType)) return std::nullopt;
  const auto *unpacked =
      verible::GetSubtreeAsSymbol(*type, NodeEnum::kParamType, 3);
  if (unpacked && verible::GetLeftmostLeaf(*unpacked)) return std::nullopt;

  const auto *type_info = verible::GetSubtreeAsNode(*type, NodeEnum::kParamType,
                                                    0, NodeEnum::kTypeInfo);
  if (!type_info || (*type_info)[2]) return std::nullopt;
  const auto *kind = verible::MaybeLeaf((*type_info)[0].get());
  const auto *sign = verible::MaybeLeaf((*type_info)[1].get());
  const auto *packed = verible::GetSubtreeAsNode(*type, NodeEnum::kParamType, 1,
                                                 NodeEnum::kPackedDimensions);
  const bool has_range = packed && verible::GetLeftmostLeaf(*packed);
  const int token = kind ? kind->get().token_enum() : 0;
  int width;
  switch (token) {
    case TK_byte:
      width = 8;
      break;
    case TK_shortint:
      width = 16;
      break;
    case TK_int:
    case TK_integer:
      width = 32;
      break;
    case TK_longint:
      width = 64;
      break;
    case TK_logic:
    case TK_bit:
    case TK_reg:
      width = 1;
      break;
    case 0:
      width = 0;
      break;
    default:
      return std::nullopt;
  }
  if (has_range) {
    const auto *range_list = verible::MaybeNode(packed->front().get());
    if (width > 1 || !range_list || range_list->size() != 1)
      return std::nullopt;
    const auto *range = verible::MaybeNode(range_list->front().get());
    if (!range || !range->MatchesTag(NodeEnum::kDimensionRange))
      return std::nullopt;
    int left, right;
    const auto *left_bound = GetDimensionRangeLeftBound(*range);
    const auto *right_bound = GetDimensionRangeRightBound(*range);
    if (!left_bound || !right_bound ||
        !ConstantIntegerValue(*left_bound, &left) ||
        !ConstantIntegerValue(*right_bound, &right))
      return std::nullopt;
    const int64_t difference = static_cast<int64_t>(left) - right;
    if (difference <= -64 || difference >= 64) return std::nullopt;
    width = 1 + (difference < 0 ? -difference : difference);
  }
  if (width == 0 && sign) return std::nullopt;
  return IntegerType{width, sign ? sign->get().token_enum() == TK_signed
                                 : width > 1 && !has_range};
}

std::optional<Integer> ReadLiteral(const SyntaxTreeNode &number) {
  const auto *first = verible::MaybeLeaf(number.front().get());
  const auto *based = verible::MaybeNode(number.back().get());
  if (number.size() == 1 && first &&
      first->get().token_enum() == TK_DecNumber) {
    std::string digits;
    for (char ch : first->get().text()) {
      if (ch != '_') digits += ch;
    }
    int32_t value;
    const auto result =
        std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (result.ec == std::errc{} &&
        result.ptr == digits.data() + digits.size()) {
      return Integer{value, true};
    }
  }
  if (!based || !based->MatchesTag(NodeEnum::kBaseDigits)) return std::nullopt;
  int width = 32;
  if (number.size() == 2 &&
      (!first || first->get().token_enum() != TK_DecNumber ||
       !ConstantIntegerValue(*first, &width)))
    return std::nullopt;
  const auto *base = verible::MaybeLeaf(based->front().get());
  const auto *digits = verible::MaybeLeaf(based->back().get());
  if (!base || !digits || width < 1 || width > 64) return std::nullopt;
  const analysis::BasedNumber literal(base->get().text(), digits->get().text());
  if (!literal.ok) return std::nullopt;
  const int radix = literal.base == 'b'   ? 2
                    : literal.base == 'o' ? 8
                    : literal.base == 'd' ? 10
                                          : 16;
  uint64_t bits;
  const auto *end = literal.literal.data() + literal.literal.size();
  const auto result = std::from_chars(literal.literal.data(), end, bits, radix);
  if (result.ec != std::errc{} || result.ptr != end ||
      (width < 64 && bits >= (uint64_t{1} << width)))
    return std::nullopt;
  const uint64_t sign_bit = uint64_t{1} << (width - 1);
  if (literal.signedness && (bits & sign_bit)) {
    // Subtract the sign bit twice using representable signed intermediates.
    const auto magnitude = static_cast<int64_t>(bits - sign_bit);
    const auto minimum = width == 64 ? std::numeric_limits<int64_t>::min()
                                     : -static_cast<int64_t>(sign_bit);
    return Integer{minimum + magnitude, width == 32};
  }
  if (bits > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
    return std::nullopt;
  }
  return Integer{static_cast<int64_t>(bits), width == 32 && literal.signedness};
}

std::optional<int64_t> EvaluateBinary(int op, int64_t left, int64_t right) {
  switch (op) {
    case '+':
      return left + right;
    case '-':
      return left - right;
    case '*':
      return left * right;
    case '&':
      return left & right;
    case '|':
      return left | right;
    case '^':
      return left ^ right;
    case '/':
      if (right != 0) return left / right;
      break;
    case '%':
      if (right != 0) return left % right;
      break;
    case TK_LS:
      if (left >= 0 && right >= 0 && right < 32) return left << right;
      break;
    case TK_RS:
    case TK_RSS:
      if (left >= 0 && right >= 0 && right < 32) return left >> right;
      break;
  }
  return std::nullopt;
}

const SymbolTableNode *FindParameterReference(const SyntaxTreeNode &expression,
                                              const SymbolTableNode &scope) {
  if (expression.size() != 1) return nullptr;  // Index or hierarchy extension.
  const auto *root = verible::GetSubtreeAsNode(expression, NodeEnum::kReference,
                                               0, NodeEnum::kLocalRoot);
  if (!root || root->size() != 1) return nullptr;
  const auto *name = verible::GetRightmostLeaf(*root);
  if (!name || name->get().token_enum() != SymbolIdentifier) return nullptr;
  for (const auto &reference : scope.Value().local_references_to_bind) {
    const auto *last = reference.LastTypeComponent();
    if (!last || last->Value().identifier.data() != name->get().text().data()) {
      continue;
    }
    // Allow simple local references and package-qualified references. Other
    // qualified scopes can carry parameter overrides.
    const auto *first = reference.components->Value().resolved_symbol;
    if (last == reference.components.get() ||
        (first && first->Value().metatype == SymbolMetaType::kPackage &&
         last->Parent() == reference.components.get())) {
      return last->Value().resolved_symbol;
    }
  }
  return nullptr;
}

class ParameterEvaluator {
 public:
  std::optional<Integer> Resolve(const SymbolTableNode &symbol) {
    const auto &info = symbol.Value();
    if (info.metatype != SymbolMetaType::kParameter ||
        info.has_conflicting_declaration || !symbol.Parent())
      return std::nullopt;
    const auto type = DeclaredIntegerType(info);
    if (!type) return std::nullopt;
    // Signed arithmetic agrees with unsigned arithmetic while each operand
    // and intermediate result stays in the nonnegative signed-int range.
    const bool nonnegative = type->width != 0 && !type->is_signed;
    auto value = Evaluate(info.initializer, *symbol.Parent(), nonnegative);
    if (!value || type->width == 0) return value;
    if (!Fits(value->value, *type)) return std::nullopt;
    value->signed_int = type->width == 32 && type->is_signed;
    return value;
  }

 private:
  std::optional<Integer> Evaluate(const Symbol *expression,
                                  const SymbolTableNode &scope,
                                  bool nonnegative) {
    // Bound hover work for deeply nested expressions and repeated or cyclic
    // references.
    if (!expression || remaining_-- <= 0) return std::nullopt;
    const auto *node = verible::MaybeNode(expression);
    if (!node) return std::nullopt;
    switch (static_cast<NodeEnum>(node->Tag().tag)) {
      case NodeEnum::kExpression:
        return Evaluate(node->front().get(), scope, nonnegative);
      case NodeEnum::kParenGroup:
        return Evaluate((*node)[1].get(), scope, nonnegative);
      case NodeEnum::kNumber:
        return ReadLiteral(*node);
      case NodeEnum::kFunctionCall:
        // The CST also uses this wrapper for a plain or qualified reference.
        if (verible::GetSubtreeAsSymbol(*node, NodeEnum::kFunctionCall, 1))
          return std::nullopt;
        return Evaluate(node->front().get(), scope, nonnegative);
      case NodeEnum::kReference: {
        const auto *target = FindParameterReference(*node, scope);
        return target ? Resolve(*target) : std::nullopt;
      }
      case NodeEnum::kUnaryPrefixExpression: {
        const auto *op = verible::MaybeLeaf(node->front().get());
        auto value = Evaluate(node->back().get(), scope, nonnegative);
        if (!op || !value || !value->signed_int) return std::nullopt;
        if (op->get().token_enum() == '+') return value;
        if (!nonnegative && op->get().token_enum() == '-' &&
            value->value != std::numeric_limits<int32_t>::min())
          return Integer{-value->value, true};
        return std::nullopt;
      }
      case NodeEnum::kBinaryExpression: {
        auto left = Evaluate(node->front().get(), scope, nonnegative);
        if (!left || !left->signed_int || (nonnegative && left->value < 0)) {
          return std::nullopt;
        }
        for (size_t i = 1; i + 1 < node->size(); i += 2) {
          const auto *op = verible::MaybeLeaf((*node)[i].get());
          auto right = Evaluate((*node)[i + 1].get(), scope, nonnegative);
          if (!op || !right || !right->signed_int ||
              (nonnegative && right->value < 0)) {
            return std::nullopt;
          }
          const auto result =
              EvaluateBinary(op->get().token_enum(), left->value, right->value);
          if (!result || !Fits(*result, kSignedInt) ||
              (nonnegative && *result < 0)) {
            return std::nullopt;
          }
          left->value = *result;
        }
        return left;
      }
      default:
        return std::nullopt;
    }
  }
  int remaining_ = 128;
};

}  // namespace

std::optional<int64_t> ResolveParameterDefault(
    const SymbolTableNode &parameter) {
  const auto value = ParameterEvaluator().Resolve(parameter);
  return value ? std::optional<int64_t>(value->value) : std::nullopt;
}

}  // namespace verilog
