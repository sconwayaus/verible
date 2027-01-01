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

#include "verible/verilog/analysis/module-instantiation.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/str_cat.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-utils.h"
#include "verible/common/util/logging.h"
#include "verible/common/util/map-tree.h"
#include "verible/verilog/CST/declaration.h"
#include "verible/verilog/CST/dimensions.h"
#include "verible/verilog/CST/expression.h"
#include "verible/verilog/CST/module.h"
#include "verible/verilog/CST/parameters.h"
#include "verible/verilog/CST/port.h"
#include "verible/verilog/CST/type.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/symbol-table.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {
namespace {
using verible::GetSubtreeAsSymbol;
using verible::StringSpanOfSymbol;
using verible::Symbol;
using verible::SyntaxTreeNode;
using verible::TokenInfo;

const SyntaxTreeNode *AsNode(const Symbol *symbol, NodeEnum tag) {
  if (!symbol || symbol->Tag() != verible::NodeTag(tag)) return nullptr;
  return &verible::SymbolCastToNode(*symbol);
}

bool IsComma(const Symbol &symbol) {
  return symbol.Tag() == verible::LeafTag(',');
}

const Symbol *GroupContents(const Symbol *group) {
  return group ? GetSubtreeAsSymbol(*group, NodeEnum::kParenGroup, 1) : nullptr;
}

bool IsUsable(const SymbolInfo &info) {
  return info.syntax_origin && info.file_origin &&
         info.file_origin->Status().ok() && !info.has_conflicting_declaration &&
         !info.is_conditionally_compiled;
}

// Only compare widths that can be established without elaboration.
std::optional<int64_t> PackedWidth(const Symbol *base, const Symbol *packed) {
  if (packed && verible::GetLeftmostLeaf(*packed)) {
    const auto *dimensions = verible::MaybeNode(packed);
    const auto *list = verible::MaybeNode(dimensions->front().get());
    if (!list || list->size() != 1) return std::nullopt;
    const auto *range = AsNode(list->front().get(), NodeEnum::kDimensionRange);
    if (!range) return std::nullopt;
    const auto *left = GetDimensionRangeLeftBound(*range);
    const auto *right = GetDimensionRangeRightBound(*range);
    int a, b;
    if (!left || !right || !ConstantIntegerValue(*left, &a) ||
        !ConstantIntegerValue(*right, &b)) {
      return std::nullopt;
    }
    return static_cast<int64_t>(std::max(a, b)) - std::min(a, b) + 1;
  }
  if (!base) return 1;  // Implicit scalar net.
  const auto *primitive = AsNode(base, NodeEnum::kDataTypePrimitive);
  if (primitive) base = primitive->front().get();
  const auto *keyword = verible::MaybeLeaf(base);
  if (!keyword) return std::nullopt;
  switch (keyword->get().token_enum()) {
    case TK_logic:
    case TK_bit:
    case TK_reg:
      return 1;
    case TK_byte:
      return 8;
    case TK_shortint:
      return 16;
    case TK_int:
    case TK_integer:
      return 32;
    case TK_longint:
      return 64;
    default:
      return std::nullopt;
  }
}

std::optional<int64_t> SignalWidth(const Symbol *type) {
  if (!type) return 1;
  if (!AsNode(type, NodeEnum::kDataType)) return std::nullopt;
  return PackedWidth(GetBaseTypeFromDataType(*type),
                     GetPackedDimensionFromDataType(*type));
}

std::optional<int64_t> ParameterWidth(const SymbolInfo &info) {
  if (!info.declaration_syntax || info.is_type_parameter) return std::nullopt;
  const auto *type = AsNode(GetParamTypeSymbol(*info.declaration_syntax),
                            NodeEnum::kParamType);
  if (!type) return std::nullopt;
  const auto *spec = AsNode((*type)[0].get(), NodeEnum::kTypeInfo);
  if (!spec || (*spec)[2]) return std::nullopt;
  const auto *packed = (*type)[1].get();
  if (!(*spec)[0] && (!packed || !verible::GetLeftmostLeaf(*packed))) {
    // An untyped parameter takes its width from the initializer.
    const auto *name = GetParameterNameToken(*info.declaration_syntax);
    if (!name ||
        name->text().data() != StringSpanOfSymbol(*info.syntax_origin).data()) {
      return std::nullopt;
    }
    const auto *value = GetParamAssignExpression(*info.declaration_syntax);
    int literal;
    if (value && ConstantIntegerValue(*value, &literal)) return 32;
    const auto *number = AsNode(value, NodeEnum::kNumber);
    if (number && number->size() == 2 && (*number)[0] &&
        ConstantIntegerValue(*(*number)[0], &literal) && literal > 0) {
      return literal;
    }
    return std::nullopt;
  }
  return PackedWidth((*spec)[0].get(), packed);
}

struct Port {
  std::string_view name;
  std::string_view direction;
  std::string interface_type;
  bool has_default = false;
  std::optional<int64_t> width;
};

struct Parameter {
  std::string_view name;
  bool has_default;
};

struct Signature {
  std::optional<std::vector<Port>> ports;
  std::optional<std::vector<Parameter>> parameters;
  absl::flat_hash_set<std::string_view> local_parameters;
};

const SymbolTableNode *ResolvedInterface(const DeclarationTypeInfo &type) {
  const auto *reference = type.user_defined_type;
  const auto *resolved =
      reference ? reference->Value().resolved_symbol : nullptr;
  if (resolved && resolved->Value().metatype == SymbolMetaType::kInterface) {
    return resolved;
  }
  return nullptr;
}

std::string ReadInterfaceType(const Symbol *data_type,
                              const SymbolTableNode *member) {
  if (AsNode(data_type, NodeEnum::kDataType)) {
    const auto *header = AsNode(GetBaseTypeFromDataType(*data_type),
                                NodeEnum::kInterfacePortHeader);
    if (header) {
      const auto name = StringSpanOfSymbol(*(*header)[0]);
      if (header->size() == 1) return std::string(name);  // interface
      // Some qualified types with :: also use kInterfacePortHeader.
      if ((*header)[1]->Tag() == verible::LeafTag('.')) {
        return absl::StrCat(name, ".", StringSpanOfSymbol(*(*header)[2]));
      }
    }
  }
  if (member) {
    // A non-ANSI body declaration such as "bus_if.master bus" can be
    // parsed as a data declaration with a hierarchical type reference.
    const auto *type = LookupDeclaredType(*member);
    if (type && type->Value().metatype == SymbolMetaType::kModport) {
      return absl::StrCat(*type->Parent()->Key(), ".", *type->Key());
    }
    if (const auto *resolved =
            ResolvedInterface(member->Value().declared_type)) {
      return std::string(*resolved->Key());
    }
  }
  return {};
}

std::optional<std::vector<Port>> ReadPorts(const SymbolTableNode &module) {
  const auto *list =
      GetModulePortDeclarationList(*module.Value().syntax_origin);
  std::vector<Port> ports;
  if (!list) return ports;

  // An ANSI declaration with no initial direction defaults to inout.
  std::string_view direction = "inout";
  std::string interface_type;
  std::optional<int64_t> width;
  bool ansi = false;
  for (const auto &child : list->children()) {
    if (!child || IsComma(*child)) continue;
    if (AsNode(child.get(), NodeEnum::kPortDeclaration)) {
      ansi = true;
      if (const auto *dir = GetDirectionFromPortDeclaration(*child)) {
        direction = dir->get().text();
      }
      const auto *name = GetIdentifierFromPortDeclaration(*child);
      if (!name) return std::nullopt;
      const auto member = module.Find(name->get().text());
      const auto *type =
          GetSubtreeAsSymbol(*child, NodeEnum::kPortDeclaration, 2);
      interface_type = ReadInterfaceType(
          type, member == module.end() ? nullptr : &member->second);
      width = SignalWidth(type);
      ports.push_back(
          {name->get().text(), direction, interface_type,
           GetSubtreeAsSymbol(*child, NodeEnum::kPortDeclaration, 5) != nullptr,
           width});
      continue;
    }

    // kPort also represents a bare continuation of an ANSI declaration.
    if (!AsNode(child.get(), NodeEnum::kPort)) return std::nullopt;
    const auto *reference = GetPortReferenceFromPort(*child);
    if (!reference || (*reference)[1]) return std::nullopt;
    const auto *name = GetIdentifierFromPortReference(*reference);
    if (!name) return std::nullopt;
    if (ansi) {
      ports.push_back(
          {name->get().text(), direction, interface_type, false, width});
    } else {
      const auto member = module.Find(name->get().text());
      if (member == module.end()) {
        ports.push_back({name->get().text(), {}, {}, false, std::nullopt});
        continue;
      }
      const auto &type = member->second.Value().declared_type;
      ports.push_back({name->get().text(), type.direction,
                       ReadInterfaceType(type.syntax_origin, &member->second),
                       false, SignalWidth(type.syntax_origin)});
    }
  }
  return ports;
}

void ReadParameter(const SyntaxTreeNode &decl, bool local,
                   Signature &signature) {
  const auto add = [&](const TokenInfo *name, bool has_default) {
    if (!name) return;
    if (local) {
      signature.local_parameters.insert(name->text());
    } else {
      signature.parameters->push_back({name->text(), has_default});
    }
  };
  if (IsParamTypeDeclaration(decl)) {
    const auto add_type = [&](const Symbol &assignment) {
      if (const auto *name = GetIdentifierLeafFromTypeAssignment(assignment)) {
        add(&name->get(),
            GetSubtreeAsSymbol(assignment, NodeEnum::kTypeAssignment, 2) !=
                nullptr);
      }
    };
    const auto *assignment = decl[2].get();
    if (const auto *list = AsNode(assignment, NodeEnum::kTypeAssignmentList)) {
      for (const auto &item : list->children()) {
        if (AsNode(item.get(), NodeEnum::kTypeAssignment)) add_type(*item);
      }
    } else if (assignment) {
      add_type(*assignment);
    }
  } else {
    add(GetParameterNameToken(decl), decl[2] != nullptr);
    for (const auto *assignment : GetAllAssignedParameterSymbols(decl)) {
      add(GetAssignedParameterNameToken(*assignment), true);
    }
  }
}

Signature ReadSignature(const SymbolTableNode &module) {
  const auto &syntax = *module.Value().syntax_origin;
  Signature signature{ReadPorts(module), std::vector<Parameter>{}, {}};
  const auto *formal = GetParamDeclarationListFromModuleDeclaration(syntax);
  if (formal) {
    const auto *list = AsNode(GroupContents((*formal)[1].get()),
                              NodeEnum::kFormalParameterList);
    if (!list) {
      signature.parameters.reset();
      return signature;
    }
    bool local = false;
    for (const auto &item : list->children()) {
      if (!item || IsComma(*item)) continue;
      const auto *decl = AsNode(item.get(), NodeEnum::kParamDeclaration);
      if (!decl) {
        // A formal list containing preprocessing directives has no fixed order.
        signature.parameters.reset();
        return signature;
      }
      if (const auto *keyword = GetParameterToken(*decl)) {
        local = keyword->token_enum() == TK_localparam;
      }
      ReadParameter(*decl, local, signature);
    }
  }
  if (const auto *body = GetModuleItemList(syntax)) {
    for (const auto &item : body->children()) {
      if (const auto *decl = AsNode(item.get(), NodeEnum::kParamDeclaration)) {
        // With a parameter port list, body parameters are implicitly local.
        ReadParameter(*decl, formal || GetParamKeyword(*decl) == TK_localparam,
                      signature);
      } else if (AsNode(item.get(),
                        NodeEnum::kPreprocessorBalancedModuleItems) &&
                 !FindAllParamDeclarations(*item).empty()) {
        signature.parameters.reset();
        break;
      }
    }
  }
  return signature;
}

struct Argument {
  std::string_view name;
  std::string_view span;
  bool empty = false;
  bool implicit = false;
  std::string_view expression = {};
};

using Arguments = std::vector<Argument>;

std::optional<Arguments> ReadPortArguments(const SyntaxTreeNode &group) {
  Arguments arguments;
  const auto *list = AsNode(GroupContents(&group), NodeEnum::kPortActualList);
  if (!list) {
    return GroupContents(&group) ? std::nullopt : std::optional(Arguments{});
  }
  bool named = false;
  bool positional = false;
  bool empty_slot = true;
  for (const auto &child : list->children()) {
    if (!child) continue;
    if (IsComma(*child)) {
      if (empty_slot) {
        arguments.push_back({{}, StringSpanOfSymbol(*child), true});
        positional = true;
      }
      empty_slot = true;
      continue;
    }

    empty_slot = false;
    if (AsNode(child.get(), NodeEnum::kActualPositionalPort)) {
      const auto span = StringSpanOfSymbol(*child);
      if (span.starts_with('`')) return std::nullopt;
      positional = true;
      arguments.push_back({{}, span, false, false, span});
    } else if (AsNode(child.get(), NodeEnum::kActualNamedPort)) {
      named = true;
      const auto *name = GetActualNamedPortName(*child);
      if (!name) {
        arguments.push_back({".*", StringSpanOfSymbol(*child)});
      } else {
        const auto *paren = GetActualNamedPortParenGroup(*child);
        const auto *expression = GroupContents(paren);
        arguments.push_back({name->get().text(), name->get().text(),
                             paren && !expression, !paren,
                             expression ? StringSpanOfSymbol(*expression)
                                        : std::string_view{}});
      }
    } else {
      return std::nullopt;  // Conditional connection list.
    }
  }
  if (named && positional) return std::nullopt;
  if (!named && empty_slot && !arguments.empty()) {
    arguments.push_back({{}, StringSpanOfSymbol(*group[2]), true});
  }
  return arguments;
}

std::optional<Arguments> ReadParameterArguments(const SymbolInfo &instance) {
  Arguments arguments;
  const auto *type = instance.declared_type.syntax_origin;
  const auto *base = type ? GetBaseTypeFromDataType(*type) : nullptr;
  const auto *actuals = base ? GetParamListFromBaseType(*base) : nullptr;
  if (!actuals) return arguments;
  const auto *group = AsNode((*actuals)[1].get(), NodeEnum::kParenGroup);
  if (!group) return std::nullopt;  // Delay syntax.
  const auto *contents = GroupContents(group);
  if (!contents) return arguments;
  const auto *list = AsNode(contents, NodeEnum::kActualParameterPositionalList);
  if (list) {
    for (const auto &child : list->children()) {
      if (child && !IsComma(*child)) {
        const auto span = StringSpanOfSymbol(*child);
        if (span.starts_with('`')) return std::nullopt;
        arguments.push_back({{}, span});
      }
    }
    return arguments;
  }
  list = AsNode(contents, NodeEnum::kActualParameterByNameList);
  if (!list) return std::nullopt;
  for (const auto &child : list->children()) {
    if (!child || IsComma(*child)) continue;
    if (!AsNode(child.get(), NodeEnum::kParamByName)) return std::nullopt;
    const auto *name = GetNamedParamFromActualParam(*child);
    if (!name) return std::nullopt;
    const auto *paren = GetParenGroupFromActualParam(*child);
    arguments.push_back({name->get().text(), name->get().text(),
                         paren && !GroupContents(paren)});
  }
  return arguments;
}

// Positional arguments index the declaration order. Named connections may
// only match members of this signature, even when the resolver can also see
// non-port and non-parameter members of the target module.
template <typename Entry>
size_t FindFormal(const std::vector<Entry> &formals, std::string_view name,
                  size_t position) {
  if (name.empty()) return position;
  return std::find_if(
             formals.begin(), formals.end(),
             [name](const Entry &entry) { return entry.name == name; }) -
         formals.begin();
}

// A missing name and an uncertain binding have different rename semantics.
// A missing wildcard can keep using the default. An uncertain binding must
// never be made explicit or silently dropped.
std::optional<const SymbolTableNode *> ImplicitSignal(
    const SymbolTableNode &instance, const Port &port, bool wildcard,
    bool require_known_width = false) {
  const auto lookup = LookupImplicitPortSymbol(*instance.Parent(), port.name,
                                               *instance.Key(), wildcard);
  if (!lookup.ok()) return std::nullopt;
  const auto *signal = *lookup;
  if (!signal) return nullptr;
  const auto &info = signal->Value();
  if (!IsUsable(info)) return std::nullopt;
  std::optional<int64_t> width;
  if (info.metatype == SymbolMetaType::kParameter) {
    if (info.is_type_parameter || port.direction != "input" ||
        !port.interface_type.empty()) {
      return std::nullopt;
    }
    width = ParameterWidth(info);
  } else if (info.metatype == SymbolMetaType::kDataNetVariableInstance) {
    // An interface instance can connect to an interface port. A module
    // instance with the same name is a hierarchical scope.
    if (AsNode(info.syntax_origin, NodeEnum::kGateInstance)) {
      return ResolvedInterface(info.declared_type) ? signal : nullptr;
    }
    width = SignalWidth(info.declared_type.syntax_origin);
  } else {
    return nullptr;
  }
  // Shorthand is an ordinary assignment. Wildcards require matching widths.
  if (wildcard && port.interface_type.empty()) {
    if (port.width && width && port.width != width) return std::nullopt;
    // A diagnostic may rely on the name alone. Rewriting .* as a normal
    // assignment could hide a width mismatch that requires elaboration.
    if (require_known_width && (!port.width || !width)) return std::nullopt;
  }
  return signal;
}

bool CheckOmission(std::string_view direction,
                   const ModuleInstantiationOptions &options) {
  return (direction == "input" && options.omitted_input) ||
         (direction == "output" && options.omitted_output) ||
         (direction == "inout" && options.omitted_inout);
}

class InstanceCheck {
 public:
  InstanceCheck(const SymbolTableNode &instance, const SymbolTableNode &module,
                std::vector<ModuleInstantiationDiagnostic> &findings)
      : instance_(instance), module_name_(*module.Key()), findings_(findings) {}

  void CheckParameters(const Signature &signature) {
    if (!signature.parameters) return;
    const auto args = ReadParameterArguments(instance_.Value());
    if (!args) return;
    const auto &params = *signature.parameters;
    std::vector<const Argument *> bound(params.size(), nullptr);
    for (size_t i = 0; i < args->size(); ++i) {
      const auto &arg = (*args)[i];
      const size_t index = FindFormal(params, arg.name, i);
      if (index < params.size()) {
        if (!bound[index] || !arg.empty) bound[index] = &arg;
      } else if (signature.local_parameters.contains(arg.name)) {
        Report(arg.span, "instantiation-localparam-override",
               absl::StrCat("Cannot override localparam '", arg.name, "'"));
      } else {
        ReportExtra(arg, i, "parameter", "instantiation-extra-parameter");
      }
    }
    for (size_t i = 0; i < params.size(); ++i) {
      const auto *arg = bound[i];
      if (!params[i].has_default && (!arg || arg->empty)) {
        Report(arg ? arg->span : *instance_.Key(),
               "instantiation-missing-parameter",
               absl::StrCat("Required parameter '", params[i].name,
                            "' has no override"));
      }
    }
  }

  void CheckPorts(const Signature &signature,
                  const ModuleInstantiationOptions &options) {
    if (!signature.ports) return;
    const auto *group =
        GetParenGroupFromModuleInstantiation(*instance_.Value().syntax_origin);
    if (!group) return;
    const auto args = ReadPortArguments(*group);
    if (!args) return;
    const auto &ports = *signature.ports;
    std::vector<bool> present(ports.size(), false);
    bool wildcard = false;
    for (size_t i = 0; i < args->size(); ++i) {
      const auto &arg = (*args)[i];
      if (arg.name == ".*") {
        wildcard = true;
        continue;
      }
      const size_t index = FindFormal(ports, arg.name, i);
      if (index >= ports.size()) {
        ReportExtra(arg, i, "port", "instantiation-extra-port");
        continue;
      }
      present[index] = true;
      const auto &port = ports[index];
      if (arg.empty && !port.interface_type.empty()) {
        Report(
            arg.span, "instantiation-unconnected-interface",
            absl::StrCat("Interface port '", port.name, "' (",
                         port.interface_type, ") is explicitly unconnected"));
      } else if (arg.empty && port.direction == "input") {
        Report(arg.span, "instantiation-unconnected-input",
               absl::StrCat("Input port '", port.name,
                            "' is explicitly unconnected"));
      }
      if (arg.implicit &&
          !ImplicitSignal(instance_, port, false).value_or(nullptr)) {
        Report(arg.span, "instantiation-unresolved-shorthand",
               absl::StrCat("No visible signal for implicit port connection '",
                            arg.name, "'"));
      }
    }

    for (size_t i = 0; i < ports.size(); ++i) {
      const auto &port = ports[i];
      const bool is_interface = !port.interface_type.empty();
      const bool check_omission = is_interface
                                      ? options.omitted_input
                                      : CheckOmission(port.direction, options);
      if (present[i] || !check_omission) continue;
      if (wildcard) {
        const auto actual = ImplicitSignal(instance_, port, true);
        if (!actual) {
          Report(*instance_.Key(), "instantiation-incompatible-implicit-port",
                 absl::StrCat("Cannot bind implicit port '", port.name,
                              "' to a compatible signal"));
          continue;
        }
        if (*actual || (port.direction == "input" && port.has_default))
          continue;
      }
      Report(*instance_.Key(), "instantiation-omitted-port",
             is_interface ? absl::StrCat("Omitted interface port '", port.name,
                                         "' (", port.interface_type, ")")
                          : absl::StrCat("Omitted ", port.direction, " port '",
                                         port.name, "'"));
    }
  }

 private:
  void Report(std::string_view span, std::string_view code,
              std::string_view message) {
    const auto &file = *instance_.Value().file_origin;
    const auto &text = *file.GetTextStructure();
    if (!text.ContainsText(span)) return;
    findings_.push_back(
        {std::string(file.ResolvedPath()), text.GetRangeForText(span), code,
         absl::StrCat(message, " for module '", module_name_, "'")});
  }

  void ReportExtra(const Argument &arg, size_t index, std::string_view kind,
                   std::string_view code) {
    Report(
        arg.span, code,
        arg.name.empty()
            ? absl::StrCat("Extra positional ", kind, " argument #", index + 1)
            : absl::StrCat("Unknown ", kind, " '", arg.name, "'"));
  }

  const SymbolTableNode &instance_;
  const std::string_view module_name_;
  std::vector<ModuleInstantiationDiagnostic> &findings_;
};
}  // namespace

bool IsValidParameterOverride(const ReferenceComponentNode &label) {
  const auto &ref = label.Value();
  if (!ref.is_named_parameter || !ref.resolved_symbol) return false;
  const auto candidates = GetNamedAssociationCandidates(label);
  if (std::none_of(candidates.begin(), candidates.end(),
                   [&](const MemberCandidate &candidate) {
                     return candidate.declaration == ref.resolved_symbol;
                   })) {
    return false;
  }
  const auto &owner = *ref.resolved_symbol->Parent();
  if (owner.Value().metatype != SymbolMetaType::kModule) return true;
  // Body parameters are implicitly local when a parameter port list exists.
  if (!IsUsable(owner.Value())) return false;
  const auto signature = ReadSignature(owner);
  return signature.parameters &&
         FindFormal(*signature.parameters, ref.identifier, 0) <
             signature.parameters->size();
}

namespace {
std::optional<std::vector<ModulePort>> ResolveModulePorts(
    const SymbolTableNode &module, const std::vector<Port> &ports) {
  std::vector<ModulePort> result;
  absl::flat_hash_set<std::string_view> seen;
  for (const auto &port : ports) {
    const auto member = module.Find(port.name);
    if (member == module.end() || !seen.insert(port.name).second ||
        !IsUsable(member->second.Value()) ||
        (!member->second.Value().is_ansi_port &&
         !member->second.Value().is_port_identifier &&
         port.interface_type.empty()))
      return std::nullopt;
    result.push_back({&member->second, port.name});
  }
  return result;
}

}  // namespace

std::optional<std::vector<ModulePort>> ResolveModulePorts(
    const SymbolTableNode &module) {
  if ((module.Value().metatype != SymbolMetaType::kModule &&
       module.Value().metatype != SymbolMetaType::kInterface) ||
      !IsUsable(module.Value()))
    return std::nullopt;
  const auto ports = ReadPorts(module);
  if (!ports) return std::nullopt;
  return ResolveModulePorts(module, *ports);
}

std::optional<std::vector<PortConnection>> ResolvePortConnections(
    const SymbolTableNode &instance, const SymbolTableNode *renamed_port) {
  const auto &info = instance.Value();
  const auto *type = info.declared_type.user_defined_type;
  if (!IsUsable(info) || !AsNode(info.syntax_origin, NodeEnum::kGateInstance) ||
      !type || !type->Value().resolved_symbol)
    return std::nullopt;
  const auto *module = type->Value().resolved_symbol;
  const bool renaming_port = renamed_port && renamed_port->Parent() == module;
  if ((module->Value().metatype != SymbolMetaType::kModule &&
       module->Value().metatype != SymbolMetaType::kInterface) ||
      !IsUsable(module->Value()))
    return std::nullopt;
  const auto signature = ReadPorts(*module);
  if (!signature) return std::nullopt;
  const auto ports = ResolveModulePorts(*module, *signature);
  const auto *group = GetParenGroupFromModuleInstantiation(*info.syntax_origin);
  if (!ports || !group) return std::nullopt;
  const auto args = ReadPortArguments(*group);
  if (!args) return std::nullopt;
  std::vector<PortConnection> result;
  std::vector<bool> present(ports->size());
  std::string_view wildcard;
  for (size_t i = 0; i < args->size(); ++i) {
    const auto &arg = (*args)[i];
    if (arg.name == ".*") {
      if (!wildcard.empty()) return std::nullopt;
      wildcard = arg.span;
      continue;
    }
    const auto index = FindFormal(*ports, arg.name, i);
    if (index >= ports->size()) {
      if (renaming_port) continue;
      return std::nullopt;
    }
    // A repeated label still identifies the same formal. Keep every span
    // for rename, including duplicates, and let diagnostics flag the wiring.
    if (present[index] && !renaming_port) return std::nullopt;
    present[index] = true;
    const auto kind = arg.implicit       ? ConnectionKind::kShorthand
                      : arg.name.empty() ? ConnectionKind::kPositional
                                         : ConnectionKind::kNamed;
    const SymbolTableNode *actual = nullptr;
    if (arg.implicit) {
      const auto binding = ImplicitSignal(instance, (*signature)[index], false);
      if (!binding || (!*binding && !renaming_port)) return std::nullopt;
      actual = *binding;
    }
    result.push_back({module, (*ports)[index].formal, kind, arg.span,
                      arg.expression, actual});
  }
  if (!wildcard.empty()) {
    for (size_t i = 0; i < ports->size(); ++i) {
      if (present[i]) continue;
      const auto &port = (*ports)[i];
      const auto binding = ImplicitSignal(instance, (*signature)[i], true,
                                          /*require_known_width=*/true);
      if (!binding) return std::nullopt;
      result.push_back({module,
                        port.formal,
                        ConnectionKind::kWildcard,
                        wildcard,
                        {},
                        *binding});
    }
  }
  return result;
}

std::vector<ModuleInstantiationDiagnostic> CheckModuleInstantiations(
    const SymbolTable &table, const ModuleInstantiationOptions &options) {
  const absl::Time start = absl::Now();
  absl::flat_hash_map<const SymbolTableNode *, Signature> signatures;
  std::vector<ModuleInstantiationDiagnostic> findings;
  table.Root().ApplyPreOrder([&](const SymbolTableNode &instance) {
    const auto &info = instance.Value();
    if (!IsUsable(info) || !AsNode(info.syntax_origin, NodeEnum::kGateInstance))
      return;
    const auto *type = info.declared_type.user_defined_type;
    if (!type) return;
    const auto *module = type->Value().resolved_symbol;
    if (!module || module->Value().metatype != SymbolMetaType::kModule ||
        !IsUsable(module->Value()))
      return;

    auto [it, inserted] = signatures.try_emplace(module);
    if (inserted) it->second = ReadSignature(*module);
    InstanceCheck check(instance, *module, findings);
    check.CheckParameters(it->second);
    check.CheckPorts(it->second, options);
  });

  // The same explicit parameter list can be shared by several instances.
  const auto key = [](const ModuleInstantiationDiagnostic &d) {
    return std::tie(d.path, d.range.start, d.range.end, d.code, d.message);
  };
  std::sort(findings.begin(), findings.end(),
            [&](const auto &a, const auto &b) { return key(a) < key(b); });
  findings.erase(std::unique(findings.begin(), findings.end(),
                             [&](const auto &a, const auto &b) {
                               return key(a) == key(b);
                             }),
                 findings.end());
  VLOG(1) << "CheckModuleInstantiations took " << (absl::Now() - start);
  return findings;
}

}  // namespace verilog
