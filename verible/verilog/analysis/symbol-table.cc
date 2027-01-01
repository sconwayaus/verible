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

#include "verible/verilog/analysis/symbol-table.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stack>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/die_if_null.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "verible/common/strings/display-utils.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/tree-compare.h"
#include "verible/common/text/tree-context-visitor.h"
#include "verible/common/text/tree-utils.h"
#include "verible/common/text/visitors.h"
#include "verible/common/util/casts.h"
#include "verible/common/util/enum-flags.h"
#include "verible/common/util/logging.h"
#include "verible/common/util/range.h"
#include "verible/common/util/spacer.h"
#include "verible/common/util/tree-operations.h"
#include "verible/common/util/value-saver.h"
#include "verible/verilog/CST/class.h"
#include "verible/verilog/CST/declaration.h"
#include "verible/verilog/CST/functions.h"
#include "verible/verilog/CST/macro.h"
#include "verible/verilog/CST/module.h"
#include "verible/verilog/CST/net.h"
#include "verible/verilog/CST/package.h"
#include "verible/verilog/CST/parameters.h"
#include "verible/verilog/CST/port.h"
#include "verible/verilog/CST/seq-block.h"
#include "verible/verilog/CST/statement.h"
#include "verible/verilog/CST/tasks.h"
#include "verible/verilog/CST/type.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/parser/verilog-parser.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {

using verible::AutoTruncate;
using verible::StringSpanOfSymbol;
using verible::SyntaxTreeLeaf;
using verible::SyntaxTreeNode;
using verible::TokenInfo;
using verible::TreeContextVisitor;
using verible::ValueSaver;

static const verible::EnumNameMap<SymbolMetaType> &SymbolMetaTypeNames() {
  static const verible::EnumNameMap<SymbolMetaType> kSymbolMetaTypeNames({
      // short-hand annotation for identifier reference type
      {"<root>", SymbolMetaType::kRoot},
      {"class", SymbolMetaType::kClass},
      {"module", SymbolMetaType::kModule},
      {"package", SymbolMetaType::kPackage},
      {"generate", SymbolMetaType::kGenerate},
      {"procedural block", SymbolMetaType::kProceduralBlock},
      {"loop scope", SymbolMetaType::kLoopScope},
      {"parameter", SymbolMetaType::kParameter},
      {"typedef", SymbolMetaType::kTypeAlias},
      {"data/net/var/instance", SymbolMetaType::kDataNetVariableInstance},
      {"function", SymbolMetaType::kFunction},
      {"task", SymbolMetaType::kTask},
      {"struct", SymbolMetaType::kStruct},
      {"union", SymbolMetaType::kUnion},
      {"enum", SymbolMetaType::kEnumType},
      {"<enum constant>", SymbolMetaType::kEnumConstant},
      {"interface", SymbolMetaType::kInterface},
      {"modport", SymbolMetaType::kModport},
      {"clocking", SymbolMetaType::kClocking},
      {"property", SymbolMetaType::kProperty},
      {"sequence", SymbolMetaType::kSequence},
      {"assertion", SymbolMetaType::kAssertion},
      {"covergroup", SymbolMetaType::kCovergroup},
      {"coverage item", SymbolMetaType::kCoverageItem},
      {"coverage bin", SymbolMetaType::kCoverageBin},
      {"constraint", SymbolMetaType::kConstraint},
      {"genvar", SymbolMetaType::kGenvar},
      {"generate loop", SymbolMetaType::kGenerateLoop},
      {"<unspecified>", SymbolMetaType::kUnspecified},
      {"<callable>", SymbolMetaType::kCallable},
  });
  return kSymbolMetaTypeNames;
}

std::ostream &operator<<(std::ostream &stream, SymbolMetaType symbol_type) {
  return SymbolMetaTypeNames().Unparse(symbol_type, stream);
}

std::string_view SymbolMetaTypeAsString(SymbolMetaType type) {
  return SymbolMetaTypeNames().EnumName(type);
}

// Root SymbolTableNode has no key, but we identify it as "$root"
static constexpr std::string_view kRoot("$root");
static constexpr std::string_view kCoverageItems("%coverage-items");

std::ostream &SymbolTableNodeFullPath(std::ostream &stream,
                                      const SymbolTableNode &node) {
  if (node.Parent() != nullptr) {
    SymbolTableNodeFullPath(stream, *node.Parent()) << "::" << *node.Key();
  } else {
    stream << kRoot;
  }
  return stream;
}

static std::string ContextFullPath(const SymbolTableNode &context) {
  std::ostringstream stream;
  SymbolTableNodeFullPath(stream, context);
  return stream.str();
}

std::ostream &ReferenceNodeFullPath(std::ostream &stream,
                                    const ReferenceComponentNode &node) {
  if (node.Parent() != nullptr) {
    ReferenceNodeFullPath(stream, *node.Parent());  // recursive
  }
  return node.Value().PrintPathComponent(stream);
}

static std::string ReferenceNodeFullPathString(
    const ReferenceComponentNode &node) {
  std::ostringstream stream;
  ReferenceNodeFullPath(stream, node);
  return stream.str();
}

static std::ostream &operator<<(std::ostream &stream,
                                const ReferenceComponentNode &ref_node) {
  PrintTree(ref_node, &stream,
            [](std::ostream &s, const ReferenceComponent &ref_comp)
                -> std::ostream & { return s << ref_comp; });
  return stream;
}

// Validates iterator/pointer stability when appending new child.
// Detects unwanted reallocation.
static ReferenceComponentNode *CheckedNewChildReferenceNode(
    ReferenceComponentNode *parent, const ReferenceComponent &component) {
  auto &siblings = parent->Children();
  if (!siblings.empty()) {
    CHECK_LT(siblings.size(), siblings.capacity())
        << "\nReallocation would invalidate pointers to reference nodes at:\n"
        << *parent << "\nWhile attempting to add child:\n"
        << component << "\nFix: pre-allocate child nodes.";
  }
  // Otherwise, this first node had no prior siblings, so no need to check.
  siblings.emplace_back(component);  // copy
  return &siblings.back();
}

static absl::Status DiagnoseMemberSymbolResolutionFailure(
    std::string_view name, const SymbolTableNode &context) {
  const std::string_view context_name =
      context.Parent() == nullptr ? kRoot : *context.Key();
  return absl::NotFoundError(
      absl::StrCat("No member symbol \"", name, "\" in parent scope (",
                   SymbolMetaTypeAsString(context.Value().metatype), ") ",
                   context_name, "."));
}

static absl::StatusOr<const SymbolTableNode *> LookupSymbolUpwards(
    const SymbolTableNode &context, std::string_view symbol,
    std::string_view use = {});

static bool IsClassMemberVisible(const SymbolTableNode &member,
                                 const SymbolTableNode &context);

static std::optional<bool> ReadAutomaticLifetime(
    const verible::Symbol *symbol) {
  if (const auto *leaf = verible::MaybeLeaf(symbol)) {
    switch (leaf->get().token_enum()) {
      case TK_automatic:
        return true;
      case TK_static:
        return false;
    }
  }
  return std::nullopt;
}

static const SyntaxTreeLeaf *GetSingleIdentifier(const verible::Symbol *expr) {
  const auto *leaf = expr ? verible::GetLeftmostLeaf(*expr) : nullptr;
  if (leaf && leaf == verible::GetRightmostLeaf(*expr) &&
      leaf->get().token_enum() == SymbolIdentifier) {
    return leaf;
  }
  return nullptr;
}

// A dimension wrapper can hold a declaration dimension list or contain the
// dimensions directly when the parser reinterprets a type reference.
static const SyntaxTreeNode *GetDimensionList(
    const SyntaxTreeNode *dimensions) {
  if (dimensions == nullptr || dimensions->empty()) return dimensions;
  if (!dimensions->front()) return nullptr;
  const auto *list = verible::MaybeNode(dimensions->front().get());
  if (list && list->MatchesTag(NodeEnum::kDeclarationDimensions)) return list;
  return dimensions;
}

static size_t CountDimensions(const SyntaxTreeNode *dimensions) {
  const auto *list = GetDimensionList(dimensions);
  return list ? list->size() : 0;
}

class SymbolTable::Builder : public TreeContextVisitor {
 public:
  Builder(const VerilogSourceFile &source, SymbolTable *symbol_table,
          VerilogProject *project)
      : source_(&source),
        token_context_(MakeTokenContext()),
        symbol_table_(symbol_table),
        current_scope_(&symbol_table_->MutableRoot()) {}

  void Build(const verible::Symbol &syntax_tree) {
    auto &sources = current_scope_->Value().compilation_unit_sources;
    if (!sources
             .try_emplace(source_->GetTextStructure()->Contents().data(),
                          SymbolInfo::CompilationUnitSource{source_, {}})
             .second) {
      return;
    }
    active_include_files_.push_back(source_);
    syntax_tree.Accept(this);
    active_include_files_.pop_back();
  }

  std::vector<absl::Status> TakeDiagnostics() {
    return std::move(diagnostics_);
  }

 private:  // methods
  void Visit(const SyntaxTreeNode &node) final {
    const auto tag = static_cast<NodeEnum>(node.Tag().tag);
    VLOG(2) << __FUNCTION__ << " [node]: " << tag;
    switch (tag) {
      case NodeEnum::kModuleDeclaration:
      case NodeEnum::kProgramDeclaration:
        DeclareModule(node);
        break;
      case NodeEnum::kGenerateIfClause:
        DeclareGenerateIf(node);
        break;
      case NodeEnum::kGenerateElseClause:
        DeclareGenerateElse(node);
        break;

      // separate cases for handling different parts of generate construct
      case NodeEnum::kLoopGenerateConstruct:
        DeclareGenerateLoop(node);
        break;
      case NodeEnum::kGenerateBlock:
        DeclareGenerateBlock(node);
        break;
      case NodeEnum::kGenvarDeclaration:
        DeclareGenvarDeclaration(node);
        break;

      case NodeEnum::kPackageDeclaration:
        DeclarePackage(node);
        break;
      case NodeEnum::kPackageImportItem:
        RecordPackageImportItem(node, false);
        break;
      case NodeEnum::kPackageExportDeclaration:
        for (const auto &item : FindAllPackageImportItems(node)) {
          RecordPackageImportItem(*item.match, true);
        }
        break;
      case NodeEnum::kClassDeclaration:
        DeclareClass(node);
        break;
      case NodeEnum::kInterfaceDeclaration:
        DeclareInterface(node);
        break;
      case NodeEnum::kModportItem:
        DeclareNamedScope(node, verible::GetLeftmostLeaf(node),
                          SymbolMetaType::kModport);
        break;
      case NodeEnum::kModportSimplePort:
        DeclareModportSignal(node);
        break;
      case NodeEnum::kClockingDeclaration:
        DeclareClocking(node);
        break;
      case NodeEnum::kClockingAssign:
        DeclareClockingSignal(node);
        break;
      case NodeEnum::kConstraintPrototype:
      case NodeEnum::kConstraintDeclaration:
        if (current_scope_->Value().metatype == SymbolMetaType::kClass) {
          if (const auto *name = verible::MaybeLeaf(node[2].get()))
            EmplaceElementInCurrentScope(node, name->get().text(),
                                         SymbolMetaType::kConstraint);
        }
        Descend(node);
        break;
      case NodeEnum::kPropertyDeclaration:
        DeclareNamedScope(node, verible::MaybeLeaf(node[1].get()),
                          SymbolMetaType::kProperty);
        break;
      case NodeEnum::kSequenceDeclaration:
        DeclareNamedScope(node, verible::MaybeLeaf(node[1].get()),
                          SymbolMetaType::kSequence);
        break;
      case NodeEnum::kAssertionItem:
      case NodeEnum::kLabeledStatement:
        DeclareConcurrentAssertion(node);
        break;
      case NodeEnum::kCovergroupDeclaration: {
        const auto &header = verible::SymbolCastToNode(*node[0]);
        DeclareNamedScope(node, verible::MaybeLeaf(header[1].get()),
                          SymbolMetaType::kCovergroup);
        break;
      }
      case NodeEnum::kCoverPoint:
      case NodeEnum::kCoverCross:
        DeclareCoverageItem(node);
        break;
      case NodeEnum::kCoverageBin:
      case NodeEnum::kBinsSelection:
        if (coverage_item_) {
          const auto *name = verible::MaybeLeaf(
              node[node.MatchesTag(NodeEnum::kCoverageBin) ? 2 : 1].get());
          if (name) {
            const ValueSaver<SymbolTableNode *> scope(&current_scope_,
                                                      coverage_item_);
            EmplaceElementInCurrentScope(node, name->get().text(),
                                         SymbolMetaType::kCoverageBin);
          }
        }
        Descend(node);
        break;
      case NodeEnum::kFunctionPrototype:  // fall-through
      case NodeEnum::kFunctionDeclaration:
        DeclareFunction(node);
        break;
      case NodeEnum::kFunctionHeader:
        SetupFunctionHeader(node);
        break;
      case NodeEnum::kClassNew:
        DescendClassNew(node);
        break;
      case NodeEnum::kClassConstructor:
        DeclareConstructor(node);
        break;
      case NodeEnum::kClassConstructorPrototype:
        if (Context().DirectParentIs(NodeEnum::kClassConstructor)) {
          Descend(node);
        } else {
          DeclareConstructor(node);
        }
        break;
      case NodeEnum::kTaskPrototype:  // fall-through
      case NodeEnum::kTaskDeclaration:
        DeclareTask(node);
        break;
        // No special handling needed for kTaskHeader
      case NodeEnum::kPortList:
        DeclarePorts(node);
        break;
      case NodeEnum::kPortDeclarationList:
        DeclareAnsiPorts(node);
        break;
      case NodeEnum::kModulePortDeclaration:
      case NodeEnum::kPortItem:         // fall-through
                                        // for function/task parameters
      case NodeEnum::kPortDeclaration:  // fall-through
      case NodeEnum::kTFPortDeclaration:
      case NodeEnum::kPropertyPortItem:
      case NodeEnum::kSequencePortItem:
      case NodeEnum::kAssertionVariableDeclaration:
      case NodeEnum::kNetDeclaration:     // fall-through
      case NodeEnum::kStructUnionMember:  // fall-through
      case NodeEnum::kTypeDeclaration:    // fall-through
      case NodeEnum::kDataDeclaration:
        DeclareData(node);
        break;
      case NodeEnum::kParamDeclaration:
        DeclareParameter(node);
        break;
      case NodeEnum::kTypeInfo:  // fall-through
      case NodeEnum::kDataType:
        DescendDataType(node);
        break;
      case NodeEnum::kInterfacePortHeader:
      case NodeEnum::kInterfaceType:
        DescendInterfaceType(node);
        break;
      case NodeEnum::kAssignmentPatternExpression: {
        // An explicit pattern type must not overwrite the enclosing
        // declaration.
        const ValueSaver<DeclarationTypeInfo *> save(&declaration_type_info_,
                                                     nullptr);
        Descend(node);
        break;
      }
      case NodeEnum::kAssignmentPattern:
        DescendAssignmentPattern(node);
        break;
      case NodeEnum::kPatternExpression:
        DescendPatternEntry(node);
        break;
      case NodeEnum::kReference:
      case NodeEnum::kReferenceCallBase:
        DescendReferenceExpression(node);
        break;
      case NodeEnum::kDimensionScalar:
        if (reference_branch_point_ != nullptr &&
            Context().DirectParentIsOneOf(
                {NodeEnum::kReference, NodeEnum::kReferenceCallBase})) {
          ++reference_branch_point_->Value().selected_dimensions;
        }
        Descend(node);
        break;
      case NodeEnum::kParenGroup:
        if (Context().DirectParentIs(NodeEnum::kReferenceCallBase) &&
            reference_branch_point_ != nullptr) {
          reference_branch_point_->Value().is_call = true;
        }
        Descend(node);
        break;
      case NodeEnum::kActualParameterList:
        DescendActualParameterList(node);
        break;
      case NodeEnum::kPortActualList:
        DescendPortActualList(node);
        break;
      case NodeEnum::kArgumentList:
        DescendCallArgumentList(node);
        break;
      case NodeEnum::kGateInstanceRegisterVariableList: {
        // TODO: reserve() to guarantee pointer/iterator stability in VectorTree
        Descend(node);
        break;
      }
      case NodeEnum::kNetVariable:
      case NodeEnum::kNetDeclarationAssignment:
        DeclareNet(node);
        break;
      case NodeEnum::kRegisterVariable:
        DeclareRegister(node);
        break;
      case NodeEnum::kGateInstance:
        DeclareInstance(node);
        break;
      case NodeEnum::kPrimitiveGateInstance:
        if (const auto *name = verible::MaybeLeaf(node.front().get())) {
          EmplaceElementInCurrentScope(
              node, name->get().text(),
              SymbolMetaType::kDataNetVariableInstance);
        }
        Descend(node);
        break;
      case NodeEnum::kVariableDeclarationAssignment:
        DeclareVariable(node);
        break;
      case NodeEnum::kQualifiedId:
        HandleQualifiedId(node);
        break;
      case NodeEnum::kPreprocessorInclude:
        EnterIncludeFile(node);
        break;
      case NodeEnum::kExtendsList:
        DescendExtends(node);
        break;
      case NodeEnum::kStructType:
      case NodeEnum::kUnionType:
        DescendAggregateType(node);
        break;
      case NodeEnum::kEnumType:
        DescendEnumType(node);
        break;
      case NodeEnum::kLPValue:
        HandlePossibleImplicitDeclaration(node);
        break;
      case NodeEnum::kBindTargetInstance:
        // The directive's target and optional paths are ordinary references.
        // Only visit the bound type here. The injected instance and its
        // connections belong to the target scope.
        if (const auto *type = verible::MaybeNode(node.front().get())) {
          DescendDataType(*type);
        }
        break;
      case NodeEnum::kSeqBlock:
      case NodeEnum::kParBlock:
        DeclareProceduralBlock(node);
        break;
      // separate case for for-loops
      case NodeEnum::kForLoopStatement:
        DeclareForLoop(node);
        break;
      // separate case for for-loop initialization
      case NodeEnum::kForInitialization:
        DeclareForInitVariable(node);
        break;
      default:
        Descend(node);
        break;
    }
    VLOG(2) << "end of " << __FUNCTION__ << " [node]: " << tag;
  }

  // This overload enters 'scope' for the duration of the call.
  // New declared symbols will belong to that scope.
  void Descend(const SyntaxTreeNode &node, SymbolTableNode *scope) {
    const ValueSaver<SymbolTableNode *> save_scope(&current_scope_, scope);
    Descend(node);
  }

  void Descend(const SyntaxTreeNode &node) {
    TreeContextVisitor::Visit(node);  // maintains syntax tree Context() stack.
  }

  // RAII-class balance the Builder::references_builders_ stack.
  // The work of moving collecting references into the current scope is done in
  // the destructor.
  class CaptureDependentReference {
   public:
    explicit CaptureDependentReference(Builder *builder)
        : builder_(builder),
          saved_branch_point_(builder_->reference_branch_point_) {
      // Push stack space to capture references.
      builder_->reference_builders_.emplace(/* DependentReferences */);
      // Reset the branch point to start new named parameter/port chains
      // from the same context.
      builder_->reference_branch_point_ = nullptr;
    }

    ~CaptureDependentReference() {
      // This completes the capture of a chain of dependent references.
      // Ref() can be empty if the subtree doesn't reference any identifiers.
      // Empty refs are non-actionable and must be excluded.
      DependentReferences &ref(Ref());
      if (!ref.Empty()) {
        builder_->current_scope_->Value().local_references_to_bind.emplace_back(
            std::move(ref));
      }
      builder_->reference_builders_.pop();
      builder_->reference_branch_point_ = saved_branch_point_;  // restore
    }

    // Returns the chain of dependent references that were built.
    DependentReferences &Ref() const {
      return builder_->reference_builders_.top();
    }

   private:
    Builder *builder_;
    ReferenceComponentNode *saved_branch_point_;
  };

  void RecordPackageImportItem(const verible::Symbol &node, bool is_export) {
    const auto *package = GetImportedPackageName(node);
    const auto *item =
        verible::GetSubtreeAsLeaf(node, NodeEnum::kPackageImportItem, 1);
    if (package == nullptr || item == nullptr) return;
    const auto package_name = package->get().text();
    const auto item_name = item->get().text();
    if (is_export) {
      current_scope_->Value().package_exports.push_back(
          {package_name, item_name});
      if (package_name == "*") return;
    }

    const CaptureDependentReference capture(this);
    auto &ref = capture.Ref();
    const auto *root = ref.PushReferenceComponent({
        .identifier = package_name,
        .ref_type = is_export ? ReferenceType::kPackageExport
                              : ReferenceType::kPackageImport,
        .required_metatype = SymbolMetaType::kPackage,
        .import_source = source_,
    });
    if (item->get().token_enum() != '*') {
      ref.PushReferenceComponent({
          .identifier = item_name,
          .ref_type = is_export ? ReferenceType::kPackageExportMember
                                : ReferenceType::kDirectMember,
      });
    }
    if (!is_export) current_scope_->Value().package_imports.push_back(root);
  }

  void DescendAssignmentPattern(const SyntaxTreeNode &pattern) {
    const auto &refs = current_scope_->Value().local_references_to_bind;
    const ReferenceComponent *receiver = nullptr;
    const SymbolTableNode *declaration = nullptr;
    const auto &parents = Context();
    const SyntaxTreeNode *operand = nullptr;
    if (parents.DirectParentIs(NodeEnum::kAssignmentPatternExpression)) {
      operand = &parents.top();
    } else if (parents.DirectParentsAre({NodeEnum::kExpression,
                                         NodeEnum::kParenGroup,
                                         NodeEnum::kCast})) {
      operand = parents.rbegin()[2];
    } else if (parents.DirectParentIs(NodeEnum::kExpression) &&
               parents.size() >= 2) {
      const auto *parent = parents.rbegin()[1];
      if (parent->MatchesTagAnyOf({NodeEnum::kNetVariableAssignment,
                                   NodeEnum::kNonblockingAssignmentStatement,
                                   NodeEnum::kBlockingAssignmentStatement})) {
        operand = parent;
      } else if (parent->MatchesTag(NodeEnum::kPatternExpression)) {
        receiver = pattern_receiver_;
      } else {
        // Only an initializer directly attached to a declaration supplies
        // a type. An argument inside a call in that initializer may differ.
        if (parent->MatchesTag(NodeEnum::kTrailingAssign) &&
            parents.size() >= 3)
          parent = parents.rbegin()[2];
        const TokenInfo *id = nullptr;
        if (parent->MatchesTag(NodeEnum::kParamDeclaration)) {
          id = GetParameterNameToken(*parent);
        } else if (parent->MatchesTagAnyOf(
                       {NodeEnum::kRegisterVariable,
                        NodeEnum::kVariableDeclarationAssignment,
                        NodeEnum::kNetDeclarationAssignment,
                        NodeEnum::kParameterAssign})) {
          if (const auto *leaf = GetSingleIdentifier(parent->front().get()))
            id = &leaf->get();
        }
        if (id) {
          const auto found = current_scope_->Find(id->text());
          if (found != current_scope_->end() &&
              found->first.data() == id->text().data())
            declaration = &found->second;
        }
      }
    }
    // The type or left-hand reference has already been visited. Require
    // the reference to originate in that operand, even for malformed code.
    if (operand && operand->front() && !refs.empty()) {
      const auto &last = refs.back().LastTypeComponent()->Value();
      if (verible::IsSubRange(last.identifier,
                              StringSpanOfSymbol(*operand->front())))
        receiver = &last;
    }
    const ValueSaver<const SymbolTableNode *> save_decl(&pattern_declaration_,
                                                        declaration);
    const ValueSaver<const ReferenceComponent *> save_receiver(
        &pattern_receiver_, receiver);
    Descend(pattern);
  }

  void DescendPatternEntry(const SyntaxTreeNode &entry) {
    const auto *key = GetSingleIdentifier(entry.front().get());
    if (!key) {
      Descend(entry);
      return;
    }
    // Resolve this key before any nested pattern in its value.
    const ReferenceComponent *field;
    {
      const CaptureDependentReference capture(this);
      field = &capture.Ref()
                   .PushReferenceComponent({
                       .identifier = key->get().text(),
                       .ref_type = ReferenceType::kPatternKey,
                       .pattern_declaration = pattern_declaration_,
                       .pattern_receiver = pattern_receiver_,
                   })
                   ->Value();
    }
    const ValueSaver<const ReferenceComponent *> save(&pattern_receiver_,
                                                      field);
    const verible::SyntaxTreeContext::AutoPop context(&current_context_,
                                                      &entry);
    if (entry.back()) entry.back()->Accept(this);
  }

  void DescendReferenceExpression(const SyntaxTreeNode &reference) {
    if (Context().DirectParentIs(NodeEnum::kInstantiationType)) {
      // A type written as interface.modport in a non-ANSI declaration
      // can be parsed as a reference directly under the instantiation type.
      DescendDataType(reference);
      return;
    }
    // capture expressions referenced from the current scope
    if (!Context().DirectParentIs(NodeEnum::kReferenceCallBase)) {
      const CaptureDependentReference capture(this);
      if (Context().DirectParentIs(NodeEnum::kCrossItemList)) {
        if (const auto *name = GetSingleIdentifier(&reference)) {
          capture.Ref().PushReferenceComponent({
              .identifier = name->get().text(),
              .ref_type = ReferenceType::kUnqualified,
              .is_cover_cross_item = true,
          });
          return;
        }
      }
      // subexpressions' references will be collected before this one
      Descend(reference);  // no scope change
    } else {
      // subexpressions' references will be collected before this one
      Descend(reference);  // no scope change
    }
  }

  void DescendExtends(const SyntaxTreeNode &extends) {
    VLOG(2) << __FUNCTION__ << " from: " << CurrentScopeFullPath();
    {
      // At this point we are already inside the scope of the class declaration,
      // however, the base classes should be resolved starting from the scope
      // that *contains* this class declaration.
      const ValueSaver<SymbolTableNode *> save(&current_scope_,
                                               current_scope_->Parent());

      // capture the one base class type referenced by 'extends'
      const CaptureDependentReference capture(this);
      Descend(extends);
    }

    // Link this new type reference as the base type of the current class being
    // declared.
    const DependentReferences &recent_ref =
        current_scope_->Parent()->Value().local_references_to_bind.back();
    const ReferenceComponentNode *base_type_ref =
        recent_ref.LastTypeComponent();
    SymbolInfo &current_declared_class_info = current_scope_->Value();
    current_declared_class_info.parent_type.user_defined_type = base_type_ref;
  }

  // Traverse a subtree for a data type and collects type references
  // originating from the current context.
  // If the context is such that this type is used in a declaration,
  // then capture that type information to be used later.
  //
  // The state/stack management here is intended to accommodate type references
  // of arbitrary complexity.
  // A generalized type could look like:
  //   "A#(.B(1))::C#(.D(E#(.F(0))))::G"
  // This should produce the following reference trees:
  //   A -+- ::B
  //      |
  //      \- ::C -+- ::D
  //              |
  //              \- ::G
  //   E -+- ::F
  //
  void DescendDataType(const SyntaxTreeNode &data_type_node) {
    VLOG(2) << __FUNCTION__ << ": " << StringSpanOfSymbol(data_type_node);
    const CaptureDependentReference capture(this);

    {
      // Inform that named parameter identifiers will yield parallel children
      // from this reference branch point.  Start this out as nullptr, and set
      // it once an unqualified identifier is encountered that starts a
      // reference tree.
      const ValueSaver<ReferenceComponentNode *> set_branch(
          &reference_branch_point_, nullptr);

      Descend(data_type_node);
      // declaration_type_info_ will be restored after this closes.
    }

    if (declaration_type_info_ != nullptr) {
      // 'declaration_type_info_' holds the declared type we want to capture.
      if (verible::GetLeftmostLeaf(data_type_node) != nullptr) {
        declaration_type_info_->syntax_origin = &data_type_node;
        // Otherwise, if the type subtree contains no leaves (e.g. implicit or
        // void), then do not assign a syntax origin.
        // StringSpanOfSymbol(*declaration_type_info_->syntax_origin) <<
        // std::endl;
      }

      if (data_type_node.MatchesTag(NodeEnum::kDataType)) {
        declaration_type_info_->packed_dimensions =
            CountDimensions(GetPackedDimensionFromDataType(data_type_node));
      }

      const DependentReferences &type_ref(capture.Ref());
      if (!type_ref.Empty()) {
        // then some user-defined type was referenced
        declaration_type_info_->user_defined_type =
            type_ref.LastTypeComponent();
      }
      VLOG(3) << "declared type: " << *declaration_type_info_;
    }

    // In all cases, a type is being referenced from the current scope, so add
    // it to the list of references to resolve (done by 'capture').
    VLOG(2) << "end of " << __FUNCTION__;
  }

  void DescendInterfaceType(const SyntaxTreeNode &node) {
    const bool is_virtual = node.MatchesTag(NodeEnum::kInterfaceType);
    const auto &interface_id = node[is_virtual ? 2 : 0];
    const auto *interface =
        interface_id ? verible::GetLeftmostLeaf(*interface_id) : nullptr;
    // Generic interface ports get their type from the instance connection.
    if (interface == nullptr ||
        interface->get().token_enum() != verilog_tokentype::SymbolIdentifier) {
      return;
    }

    const CaptureDependentReference capture(this);
    reference_branch_point_ = capture.Ref().PushReferenceComponent({
        .identifier = interface->get().text(),
        .ref_type = ReferenceType::kUnqualified,
        .required_metatype = SymbolMetaType::kInterface,
    });
    const auto *parameters = is_virtual
                                 ? node[3].get()
                                 : GetParamListFromUnqualifiedId(*interface_id);
    if (parameters != nullptr) parameters->Accept(this);

    const size_t modport_index = is_virtual ? 5 : 2;
    if (modport_index < node.size()) {
      if (const auto *modport = verible::MaybeLeaf(node[modport_index].get())) {
        capture.Ref().PushReferenceComponent({
            .identifier = modport->get().text(),
            .ref_type = ReferenceType::kDirectMember,
            .required_metatype = SymbolMetaType::kModport,
        });
      }
    }
    if (declaration_type_info_ != nullptr) {
      declaration_type_info_->syntax_origin = &node;
      declaration_type_info_->user_defined_type =
          capture.Ref().LastTypeComponent();
    }
  }

  void DescendActualParameterList(const SyntaxTreeNode &node) {
    if (reference_branch_point_ != nullptr) {
      // Pre-allocate siblings to guarantee pointer/iterator stability.
      // FindAll* will also catch actual port connections inside preprocessing
      // conditionals.
      const size_t num_params = FindAllNamedParams(node).size();
      // +1 to accommodate the slot needed for a nested type reference
      // e.g. for "B" in "A#(.X(), .Y(), ...)::B"
      reference_branch_point_->Children().reserve(num_params + 1);
    }
    Descend(node);
  }

  void DescendPortActualList(const SyntaxTreeNode &node) {
    if (reference_branch_point_ != nullptr) {
      // Pre-allocate siblings to guarantee pointer/iterator stability.
      // FindAll* will also catch actual port connections inside preprocessing
      // conditionals.
      const size_t num_ports = FindAllActualNamedPort(node).size();
      reference_branch_point_->Children().reserve(num_ports);
    }
    Descend(node);
  }

  void DescendCallArgumentList(const SyntaxTreeNode &node) {
    if (reference_branch_point_ != nullptr) {
      // Pre-allocate siblings to guarantee pointer/iterator stability.
      // FindAll* will also catch call arguments inside preprocessing
      // conditionals.
      const size_t num_args = FindAllNamedParams(node).size();
      // In case of an anonymous instance that would be the same point,
      // so the reserve needs to check the capacity first to add the amount
      // instead of allocating just the number of places
      reference_branch_point_->Children().reserve(
          reference_branch_point_->Children().capacity() + num_args);
    }
    Descend(node);
  }

  void RecordDefiningTypedef(SymbolTableNode *type) {
    const auto *declaration =
        Context().NearestParentWithTag(NodeEnum::kTypeDeclaration);
    if (!declaration) return;
    const auto *data_type = verible::MaybeNode((*declaration)[1].get());
    if (!data_type || !data_type->MatchesTag(NodeEnum::kDataType) ||
        GetStructOrUnionOrEnumTypeFromDataType(*data_type) !=
            type->Value().syntax_origin) {
      return;
    }
    if (const auto *name = verible::MaybeLeaf((*declaration)[2].get())) {
      type->Value().defining_typedef = name->get().text();
    }
  }

  void DescendAggregateType(const SyntaxTreeNode &aggregate) {
    const bool is_union = aggregate.MatchesTag(NodeEnum::kUnionType);
    const auto metatype =
        is_union ? SymbolMetaType::kUnion : SymbolMetaType::kStruct;
    // A typedef supplies a name for an otherwise anonymous aggregate.
    const std::string_view anon_name =
        current_scope_->Value().CreateAnonymousScope(is_union ? "union"
                                                              : "struct");
    SymbolTableNode *scope =
        DeclareScopedElementAndDescend(aggregate, anon_name, metatype);
    RecordDefiningTypedef(scope);

    // Create a self-reference to this struct type so that it can be linked
    // for declarations that use this type.
    const ReferenceComponent anon_type_ref{
        .identifier = anon_name,
        .ref_type = ReferenceType::kImmediate,
        .required_metatype = metatype,
        // pre-resolve this symbol immediately
        .resolved_symbol = scope,
    };

    const CaptureDependentReference capture(this);
    capture.Ref().PushReferenceComponent(anon_type_ref);

    if (declaration_type_info_ != nullptr) {
      declaration_type_info_->user_defined_type = capture.Ref().LastLeaf();
    }
  }

  void DescendEnumType(const SyntaxTreeNode &enum_type) {
    CHECK(enum_type.MatchesTag(NodeEnum::kEnumType));
    const std::string_view anon_name =
        current_scope_->Value().CreateAnonymousScope("enum");
    SymbolTableNode *new_enum = DeclareScopedElementAndDescend(
        enum_type, anon_name, SymbolMetaType::kEnumType);
    RecordDefiningTypedef(new_enum);

    const ReferenceComponent anon_type_ref{
        .identifier = anon_name,
        .ref_type = ReferenceType::kImmediate,
        .required_metatype = SymbolMetaType::kEnumType,
        // pre-resolve this symbol immediately
        .resolved_symbol = new_enum,
    };

    const CaptureDependentReference capture(this);
    capture.Ref().PushReferenceComponent(anon_type_ref);

    if (declaration_type_info_ != nullptr) {
      declaration_type_info_->user_defined_type = capture.Ref().LastLeaf();
    }

    // Iterate over enumeration constants
    for (const auto &itr : *new_enum) {
      const auto enum_constant_name = itr.first;
      const auto &symbol = itr.second;
      const auto &syntax_origin =
          *ABSL_DIE_IF_NULL(symbol.Value().syntax_origin);

      const ReferenceComponent itr_ref{
          .identifier = enum_constant_name,
          .ref_type = ReferenceType::kImmediate,
          .required_metatype = SymbolMetaType::kEnumConstant,
          // pre-resolve this symbol immediately
          .resolved_symbol = &symbol,
      };

      // CaptureDependentReference class doesn't support
      // copy constructor
      const CaptureDependentReference cap(this);
      cap.Ref().PushReferenceComponent(anon_type_ref);
      cap.Ref().PushReferenceComponent(itr_ref);

      // Create default DeclarationTypeInfo
      DeclarationTypeInfo decl_type_info;
      const ValueSaver<DeclarationTypeInfo *> save_type(&declaration_type_info_,
                                                        &decl_type_info);
      declaration_type_info_->syntax_origin = &syntax_origin;
      declaration_type_info_->user_defined_type = cap.Ref().LastLeaf();

      // Constants should be visible in current scope so we create
      // variable instances with references to enum constants
      //
      // Consider using something different than kTypeAlias here
      // (which is technically an alias for a type and not for a data/variable)
      // e.g. kConstantAlias or even kGenericAlias.
      EmplaceTypedElementInCurrentScope(syntax_origin, enum_constant_name,
                                        SymbolMetaType::kTypeAlias);
    }
  }

  void HandlePossibleImplicitDeclaration(const SyntaxTreeNode &node) {
    VLOG(2) << __FUNCTION__;

    // Only left-hand side of continuous assignment statements are allowed to
    // implicitly declare nets (LRM 6.10: Implicit declarations).
    if (Context().DirectParentsAre(
            {NodeEnum::kNetVariableAssignment, NodeEnum::kAssignmentList,
             NodeEnum::kContinuousAssignmentStatement})) {
      CHECK(node.MatchesTag(NodeEnum::kLPValue));

      DeclarationTypeInfo decl_type_info;
      const ValueSaver<DeclarationTypeInfo *> save_type(&declaration_type_info_,
                                                        &decl_type_info);
      declaration_type_info_->implicit = true;
      Descend(node);
    } else {
      Descend(node);
    }
  }

  // stores the direction of the port in the current declaration type info
  void HandleDirection(const SyntaxTreeLeaf &leaf) {
    if (!declaration_type_info_) return;
    if (Context().DirectParentIs(NodeEnum::kModulePortDeclaration) ||
        Context().DirectParentIs(NodeEnum::kPortDeclaration) ||
        Context().DirectParentIs(NodeEnum::kTFPortDeclaration)) {
      declaration_type_info_->direction = leaf.get().text();
    }
  }

  void HandleIdentifier(const SyntaxTreeLeaf &leaf) {
    const std::string_view text = leaf.get().text();
    VLOG(2) << __FUNCTION__ << ": " << text;
    VLOG(2) << "current context: " << CurrentScopeFullPath();
    if (Context().DirectParentIsOneOf(
            {NodeEnum::kParamType, NodeEnum::kParameterAssign}) ||
        Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kParamType})) {
      // This identifier declares a value parameter.
      auto &info = EmplaceTypedElementInCurrentScope(leaf, text,
                                                     SymbolMetaType::kParameter)
                       .Value();
      if (info.syntax_origin == &leaf) {
        info.declaration_syntax =
            Context().NearestParentWithTag(NodeEnum::kParamDeclaration);
      }
      return;
    }
    if (Context().DirectParentIs(NodeEnum::kTypeAssignment)) {
      // This identifier declares a type parameter.
      auto &info =
          EmplaceElementInCurrentScope(leaf, text, SymbolMetaType::kParameter)
              ->Value();
      if (info.syntax_origin == &leaf) {
        info.is_type_parameter = true;
        info.declaration_syntax =
            Context().NearestParentWithTag(NodeEnum::kParamDeclaration);
        info.initializer = Context().top()[2].get();
      }
      return;
    }
    // If identifier is within ModulePortDeclaration, add port identifier to the
    // scope
    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kModulePortDeclaration}) ||
        Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kIdentifierUnpackedDimensions,
             NodeEnum::kIdentifierList, NodeEnum::kModulePortDeclaration}) ||
        Context().DirectParentsAre({NodeEnum::kIdentifierUnpackedDimensions,
                                    NodeEnum::kIdentifierList,
                                    NodeEnum::kModulePortDeclaration}) ||
        Context().DirectParentsAre({NodeEnum::kIdentifierUnpackedDimensions,
                                    NodeEnum::kIdentifierUnpackedDimensionsList,
                                    NodeEnum::kModulePortDeclaration}) ||
        Context().DirectParentsAre({NodeEnum::kPortIdentifier,
                                    NodeEnum::kPortIdentifierList,
                                    NodeEnum::kModulePortDeclaration})) {
      EmplacePortIdentifierInCurrentScope(
          leaf, text, SymbolMetaType::kDataNetVariableInstance);
      // TODO(fangism): Add attributes to distinguish public ports from
      // private internals members.
      return;
    }
    // If identifier is within PortDeclaration/Port, add a typed element
    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kPortDeclaration}) ||
        Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId,
             NodeEnum::kDataTypeImplicitBasicIdDimensions,
             NodeEnum::kPortItem}) ||
        Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kTFVariableIdentifier}) ||
        Context().DirectParentIs(NodeEnum::kTFVariableIdentifier) ||
        Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId,
             NodeEnum::kDataTypeImplicitBasicIdDimensions,
             NodeEnum::kAssertionVariableDeclaration}) ||
        Context().DirectParentsAre({NodeEnum::kDataTypeImplicitBasicId,
                                    NodeEnum::kPropertyPortItem}) ||
        Context().DirectParentsAre({NodeEnum::kDataTypeImplicitBasicId,
                                    NodeEnum::kSequencePortItem})) {
      auto &port = EmplaceTypedElementInCurrentScope(
          leaf, text, SymbolMetaType::kDataNetVariableInstance);
      port.Value().is_ansi_port =
          Context().DirectParentsAre(
              {NodeEnum::kUnqualifiedId, NodeEnum::kPortDeclaration}) ||
          Context().DirectParentsAre(
              {NodeEnum::kUnqualifiedId,
               NodeEnum::kDataTypeImplicitBasicIdDimensions,
               NodeEnum::kPortItem});
      // TODO(fangism): Add attributes to distinguish public ports from
      // private internals members.
      return;
    }

    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kFunctionHeader})) {
      // We deferred adding a declared function to the current scope until this
      // point (from DeclareFunction()).
      // Note that this excludes the out-of-line definition case,
      // which is handled in DescendThroughOutOfLineDefinition().

      const SyntaxTreeNode *decl_syntax =
          Context().NearestParentMatching([](const SyntaxTreeNode &node) {
            return node.MatchesTagAnyOf(
                {NodeEnum::kFunctionDeclaration, NodeEnum::kFunctionPrototype});
          });
      if (decl_syntax == nullptr) return;
      SymbolTableNode *declared_function = &EmplaceTypedElementInCurrentScope(
          *decl_syntax, text, SymbolMetaType::kFunction);
      if (current_scope_->Value().metatype == SymbolMetaType::kModport) {
        ForwardMember(leaf, SymbolMetaType::kFunction);
      }
      // After this point, we've registered the new function with its return
      // type, so we can switch context over to the newly declared function
      // for its port interface and definition internals.
      current_scope_ = declared_function;
      return;
    }

    if (Context().DirectParentIs(NodeEnum::kClassConstructorPrototype)) {
      // Keep the enclosing definition for an inline constructor and the
      // prototype alone for an extern constructor.
      const auto *decl_syntax =
          Context().NearestParentWithTag(NodeEnum::kClassConstructor);
      if (!decl_syntax) decl_syntax = &Context().top();
      SymbolTableNode *declared_function = &EmplaceTypedElementInCurrentScope(
          *decl_syntax, text, SymbolMetaType::kFunction);
      current_scope_ = declared_function;
      return;
    }

    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kTaskHeader})) {
      // We deferred adding a declared task to the current scope until this
      // point (from DeclareFunction()).
      // Note that this excludes the out-of-line definition case,
      // which is handled in DescendThroughOutOfLineDefinition().

      const SyntaxTreeNode *decl_syntax =
          Context().NearestParentMatching([](const SyntaxTreeNode &node) {
            return node.MatchesTagAnyOf(
                {NodeEnum::kTaskDeclaration, NodeEnum::kTaskPrototype});
          });
      if (decl_syntax == nullptr) return;
      SymbolTableNode *declared_task = EmplaceElementInCurrentScope(
          *decl_syntax, text, SymbolMetaType::kTask);
      if (current_scope_->Value().metatype == SymbolMetaType::kModport) {
        ForwardMember(leaf, SymbolMetaType::kTask);
      }
      // After this point, we've registered the new task,
      // so we can switch context over to the newly declared function
      // for its port interface and definition internals.
      current_scope_ = declared_task;
      return;
    }

    if (Context().DirectParentIs(NodeEnum::kModportTFPortsDeclaration)) {
      ForwardMember(leaf, SymbolMetaType::kCallable);
      return;
    }
    if (Context().DirectParentIs(NodeEnum::kModportClockingPortsDeclaration)) {
      ForwardMember(leaf, SymbolMetaType::kClocking);
      return;
    }
    if (Context().DirectParentIs(NodeEnum::kDefaultClockingStatement)) {
      const CaptureDependentReference capture(this);
      capture.Ref().PushReferenceComponent({
          .identifier = text,
          .ref_type = ReferenceType::kUnqualified,
          .required_metatype = SymbolMetaType::kClocking,
      });
      return;
    }

    if (Context().DirectParentsAre({NodeEnum::kDataTypeImplicitIdDimensions,
                                    NodeEnum::kStructUnionMember})) {
      // This is a struct/union member.  Add it to the enclosing scope.
      // e.g. "foo" in "struct { int foo; }"
      EmplaceTypedElementInCurrentScope(
          leaf, text, SymbolMetaType::kDataNetVariableInstance);
      return;
    }
    if (Context().DirectParentsAre(
            {NodeEnum::kVariableDeclarationAssignment,
             NodeEnum::kVariableDeclarationAssignmentList,
             NodeEnum::kStructUnionMember})) {
      // This is part of a declaration covered by kVariableDeclarationAssignment
      // already, so do not interpret this as a reference.
      // e.g. "z" in "struct { int y, z; }"
      return;
    }

    if (Context().DirectParentsAre(
            {NodeEnum::kEnumName, NodeEnum::kEnumNameList})) {
      EmplaceTypedElementInCurrentScope(leaf, text,
                                        SymbolMetaType::kEnumConstant);
      return;
    }

    // In DeclareInstance(), we already planted a self-reference that is
    // resolved to the instance being declared.
    if (Context().DirectParentIs(NodeEnum::kGateInstance)) return;

    if (Context().DirectParentIs(NodeEnum::kTypeDeclaration)) {
      const auto *forward =
          verible::GetSubtreeAsNode(Context().top(), NodeEnum::kTypeDeclaration,
                                    1, NodeEnum::kForwardTypeDeclaration);
      const auto *kind =
          forward ? verible::MaybeLeaf(forward->front().get()) : nullptr;
      if (kind && kind->get().token_enum() == TK_class) {
        // typedef class C; declares the same class, not a separate alias.
        const CaptureDependentReference capture(this);
        capture.Ref().PushReferenceComponent({
            .identifier = text,
            .ref_type = ReferenceType::kUnqualified,
            .required_metatype = SymbolMetaType::kClass,
            .is_type_reference = true,
        });
        return;
      }
      // This identifier declares a type alias (typedef).
      EmplaceTypedElementInCurrentScope(leaf, text, SymbolMetaType::kTypeAlias);
      return;
    }

    // Capture only referencing identifiers, omit declarative identifiers.
    // This is set up when traversing references, e.g. types, expressions.
    // All of the code below takes effect inside a CaptureDependentReferences
    // RAII block.

    // FIXME(jbylicki): this is the place where the handling of a and b returns
    if (reference_builders_.empty()) return;

    // Building a reference, possible part of a chain or qualified
    // reference.
    DependentReferences &ref(reference_builders_.top());

    const bool is_type = IsDeclaredTypeReference();
    // binsof(point.bin) selects a bin directly in the point's namespace.
    const bool binsof = Context().DirectParentsAre(
        {NodeEnum::kUnqualifiedId, NodeEnum::kLocalRoot, NodeEnum::kReference,
         NodeEnum::kParenGroup, NodeEnum::kSelectCondition});
    const bool bin = Context().DirectParentsAre(
        {NodeEnum::kUnqualifiedId, NodeEnum::kHierarchyExtension,
         NodeEnum::kReference, NodeEnum::kParenGroup,
         NodeEnum::kSelectCondition});
    const ReferenceComponent new_ref{
        .identifier = text,
        .ref_type = bin ? ReferenceType::kDirectMember : InferReferenceType(),
        .required_metatype = binsof ? SymbolMetaType::kCoverageItem
                             : bin  ? SymbolMetaType::kCoverageBin
                                    : InferMetaType(),
        .is_call = Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kMethodCallExtension}),
        .is_type_reference = is_type,
        .is_instantiation_type = is_type && IsInstantiationType(),
        .is_bind_reference = Context().IsInside(NodeEnum::kBindDirective),
        .is_named_port = Context().DirectParentIs(NodeEnum::kActualNamedPort),
        .is_named_parameter = Context().DirectParentsAre(
            {NodeEnum::kParamByName, NodeEnum::kActualParameterByNameList}),
        .is_cover_cross_item = binsof,
    };

    // For instances' named ports, and types' named parameters,
    // add references as siblings of the same parent.
    // (Recall that instances form self-references).
    if (Context().DirectParentIsOneOf(
            {NodeEnum::kActualNamedPort, NodeEnum::kParamByName})) {
      CheckedNewChildReferenceNode(ABSL_DIE_IF_NULL(reference_branch_point_),
                                   new_ref);
      return;
    }

    // Only the root of a reference can name an implicit net in this scope.
    // Resolve member components through the preceding component.
    if (ref.Empty() && declaration_type_info_ != nullptr &&
        declaration_type_info_->implicit) {
      const auto resolved =
          LookupSymbolUpwards(*ABSL_DIE_IF_NULL(current_scope_), text);
      if (resolved.ok() && *resolved == nullptr) {
        // No explicit declaration found, declare here
        SymbolTableNode &implicit_declaration =
            EmplaceTypedElementInCurrentScope(
                leaf, text, SymbolMetaType::kDataNetVariableInstance);

        const ReferenceComponent implicit_ref{
            .identifier = text,
            .ref_type = InferReferenceType(),
            .required_metatype = InferMetaType(),
            // pre-resolve
            .resolved_symbol = &implicit_declaration,
        };

        ref.PushReferenceComponent(implicit_ref);
        return;
      }
    }

    // For all other cases, grow the reference chain deeper.
    // For type references, which may contained named parameters,
    // when encountering the first unqualified reference, establish its
    // reference node as the point from which named parameter references
    // get added as siblings.
    // e.g. "A#(.B(...), .C(...))" would result in a reference tree:
    //   A -+- ::B
    //      |
    //      \- ::C
    reference_branch_point_ = ref.PushReferenceComponent(new_ref);
  }

  void Visit(const SyntaxTreeLeaf &leaf) final {
    const auto tag = leaf.Tag().tag;
    VLOG(2) << __FUNCTION__ << " [leaf]: " << VerboseToken(leaf.get());
    switch (tag) {
      case verilog_tokentype::TK_new:  // constructor name
      case verilog_tokentype::TK_this:
      case verilog_tokentype::TK_super:
      case verilog_tokentype::EscapedIdentifier:
      case verilog_tokentype::SymbolIdentifier:
        HandleIdentifier(leaf);
        break;

      case verilog_tokentype::TK_SCOPE_RES:  // "::"
      case '.':
        last_hierarchy_operator_ = &leaf.get();
        break;
      case verilog_tokentype::TK_input:
      case verilog_tokentype::TK_output:
      case verilog_tokentype::TK_inout:
      case verilog_tokentype::TK_ref:
        HandleDirection(leaf);
        break;

      default:
        // TODO(hzeller): use verilog::IsIdentifierLike() ?
        // Using that would result in some mis-classifications.
        break;
    }
    VLOG(2) << "end " << __FUNCTION__ << " [leaf]:" << VerboseToken(leaf.get());
  }

  // Distinguish between '.' and "::" hierarchy in reference components.
  ReferenceType InferReferenceType() const {
    CHECK(!reference_builders_.empty())
        << "Not currently in a reference context.";
    const DependentReferences &ref(reference_builders_.top());
    if (ref.Empty() || last_hierarchy_operator_ == nullptr) {
      // The root component is always treated as unqualified.

      // Out-of-line definitions' base/outer references must be resolved
      // immediately.
      if (Context().DirectParentsAre({NodeEnum::kUnqualifiedId,
                                      NodeEnum::kQualifiedId,  // out-of-line
                                      NodeEnum::kFunctionHeader})) {
        return ReferenceType::kImmediate;
      }
      if (Context().DirectParentsAre({NodeEnum::kUnqualifiedId,
                                      NodeEnum::kQualifiedId,  // out-of-line
                                      NodeEnum::kTaskHeader})) {
        return ReferenceType::kImmediate;
      }

      return ReferenceType::kUnqualified;
    }
    if (Context().DirectParentIs(NodeEnum::kParamByName)) {
      // Even though named parameters are referenced with ".PARAM",
      // they are branched off of a base reference that already points
      // to the type whose scope should be used, so no additional typeof()
      // indirection is needed.
      return ReferenceType::kDirectMember;
    }
    return ABSL_DIE_IF_NULL(last_hierarchy_operator_)->token_enum() == '.'
               ? ReferenceType::kMemberOfTypeOfParent
               : ReferenceType::kDirectMember;
  }

  bool QualifiedIdComponentInLastPosition() const {
    const SyntaxTreeNode *qualified_id =
        Context().NearestParentWithTag(NodeEnum::kQualifiedId);
    const SyntaxTreeNode *unqualified_id =
        Context().NearestParentWithTag(NodeEnum::kUnqualifiedId);
    return ABSL_DIE_IF_NULL(qualified_id)->back().get() == unqualified_id;
  }

  bool ExtendedCallIsLast() const {
    const auto *reference =
        Context().NearestParentWithTag(NodeEnum::kReference);
    const auto *extension =
        Context().NearestParentWithTag(NodeEnum::kHierarchyExtension);
    if (reference == nullptr || reference->back().get() != extension) {
      return false;
    }
    const SyntaxTreeNode *reference_call_base =
        Context().NearestParentWithTag(NodeEnum::kReferenceCallBase);
    if (reference_call_base == nullptr) return false;
    for (auto &child : reference_call_base->children()) {
      if (SymbolCastToNode(*child).MatchesTagAnyOf(
              {NodeEnum::kHierarchyExtension})) {
        return false;
      }
    }
    return true;
  }

  bool UnextendedCall() const {
    const SyntaxTreeNode *rcb =
        Context().NearestParentWithTag(NodeEnum::kReferenceCallBase);
    if (rcb == nullptr) return false;
    for (auto &reference : rcb->children()) {
      if (reference && SymbolCastToNode(*reference)
                           .MatchesTagAnyOf({NodeEnum::kReference})) {
        for (auto &child : SymbolCastToNode(*reference).children()) {
          if (SymbolCastToNode(*child).MatchesTagAnyOf(
                  {NodeEnum::kHierarchyExtension})) {
            return false;
          }
        }
      }
    }
    return true;
  }

  bool IsDeclaredTypeReference() const {
    const auto *context =
        Context().NearestParentMatching([](const SyntaxTreeNode &node) {
          return node.MatchesTagAnyOf({NodeEnum::kDataType, NodeEnum::kTypeInfo,
                                       NodeEnum::kInstantiationType,
                                       NodeEnum::kExpression});
        });
    return context && !context->MatchesTag(NodeEnum::kExpression);
  }

  bool IsInstantiationType() const {
    const auto *instance =
        Context().NearestParentWithTag(NodeEnum::kInstantiationBase);
    const auto *declarators =
        instance ? verible::MaybeNode(instance->back().get()) : nullptr;
    if (!declarators) return false;
    for (const auto &declarator : declarators->children()) {
      const auto *node = verible::MaybeNode(declarator.get());
      if (node && node->MatchesTag(NodeEnum::kGateInstance)) return true;
    }
    return false;
  }

  // Does the context necessitate that the symbol being referenced have a
  // particular metatype?
  SymbolMetaType InferMetaType() const {
    const DependentReferences &ref(reference_builders_.top());
    // Out-of-line definitions' base/outer references must be resolved
    // immediately to a class.
    // Member references (inner) is a function or task, depending on header
    // type.
    if (Context().DirectParentsAre({NodeEnum::kUnqualifiedId,
                                    NodeEnum::kQualifiedId,  // out-of-line
                                    NodeEnum::kFunctionHeader})) {
      return ref.Empty() ? SymbolMetaType::kClass : SymbolMetaType::kFunction;
    }
    if (Context().DirectParentsAre({NodeEnum::kUnqualifiedId,
                                    NodeEnum::kQualifiedId,  // out-of-line
                                    NodeEnum::kTaskHeader})) {
      return ref.Empty() ? SymbolMetaType::kClass : SymbolMetaType::kTask;
    }

    if (Context().DirectParentIs(NodeEnum::kActualNamedPort)) {
      return SymbolMetaType::kDataNetVariableInstance;
    }

    // module type or class parameters by name
    if (Context().DirectParentsAre(
            {NodeEnum::kParamByName, NodeEnum::kActualParameterByNameList})) {
      return SymbolMetaType::kParameter;
    }

    // function call arguments by name
    if (Context().DirectParentsAre(
            {NodeEnum::kParamByName, NodeEnum::kArgumentList})) {
      return SymbolMetaType::kDataNetVariableInstance;
    }

    if (Context().DirectParentsAre({NodeEnum::kUnqualifiedId,
                                    NodeEnum::kLocalRoot, NodeEnum::kReference,
                                    NodeEnum::kReferenceCallBase,
                                    NodeEnum::kFunctionCall})) {
      // bare call like "function_name(...)"
      if (UnextendedCall()) return SymbolMetaType::kCallable;
    }

    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kHierarchyExtension,
             NodeEnum::kReference, NodeEnum::kReferenceCallBase,
             NodeEnum::kFunctionCall})) {
      if (ExtendedCallIsLast()) return SymbolMetaType::kCallable;
    }

    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kMethodCallExtension,
             NodeEnum::kReferenceCallBase, NodeEnum::kFunctionCall})) {
      return SymbolMetaType::kCallable;
    }
    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kQualifiedId,
             NodeEnum::kLocalRoot, NodeEnum::kReference,
             NodeEnum::kReferenceCallBase, NodeEnum::kFunctionCall})) {
      // qualified call like "pkg_or_class::function_name(...)"
      // Only the last component needs to be callable.
      if (QualifiedIdComponentInLastPosition()) {
        return SymbolMetaType::kCallable;
      }
      // TODO(fangism): could require parents to be kPackage or kClass
    }

    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kHierarchyExtension,
             NodeEnum::kReference, NodeEnum::kReferenceCallBase})) {
      // method call like "obj.method_name(...)"
      if (ExtendedCallIsLast()) return SymbolMetaType::kCallable;
      // TODO(fangism): check that method is non-static
    }

    if (Context().DirectParentsAre(
            {NodeEnum::kUnqualifiedId, NodeEnum::kExtendsList})) {
      // e.g. "base" in "class derived extends base;"
      return SymbolMetaType::kClass;
    }
    if (Context().DirectParentsAre({NodeEnum::kUnqualifiedId,
                                    NodeEnum::kQualifiedId,
                                    NodeEnum::kExtendsList})) {
      // base class is a qualified type like "pkg_or_class::class_name"
      // Only the last component needs to be a type.
      if (QualifiedIdComponentInLastPosition()) {
        return SymbolMetaType::kClass;
      }
      // TODO(fangism): could require parents to be kPackage or kClass
    }

    // Default: no specific metatype.
    return SymbolMetaType::kUnspecified;
  }

  void SetClassMemberQualifiers(SymbolInfo &info) const {
    if (current_scope_->Value().metatype != SymbolMetaType::kClass) return;
    const auto *declaration =
        Context().NearestParentMatching([](const SyntaxTreeNode &node) {
          return node.MatchesTagAnyOf({NodeEnum::kDataDeclaration,
                                       NodeEnum::kFunctionHeader,
                                       NodeEnum::kTaskHeader});
        });
    const auto *qualifiers =
        declaration ? verible::MaybeNode(declaration->front().get()) : nullptr;
    if (qualifiers == nullptr) {
      // Extern and pure virtual declarations store qualifiers on the wrapper.
      if (const auto *forward =
              Context().NearestParentWithTag(NodeEnum::kForwardDeclaration)) {
        qualifiers = verible::MaybeNode(forward->front().get());
      }
    }
    if (!qualifiers || !qualifiers->MatchesTag(NodeEnum::kQualifierList)) {
      return;
    }
    for (const auto &qualifier : qualifiers->children()) {
      const auto *leaf = verible::MaybeLeaf(qualifier.get());
      if (!leaf) continue;
      switch (leaf->get().token_enum()) {
        case TK_local:
          info.class_visibility = ClassMemberVisibility::kLocal;
          break;
        case TK_protected:
          info.class_visibility = ClassMemberVisibility::kProtected;
          break;
        case TK_pure:
          info.is_pure_virtual_method = true;
          break;
        case TK_virtual:
          info.is_virtual_class_method = true;
          break;
        case TK_static:
          info.is_static_class_member = true;
          break;
      }
    }
  }

  // Creates a named element in the current scope.
  // Suitable for SystemVerilog language elements: functions, tasks, packages,
  // classes, modules, etc...
  SymbolTableNode *EmplaceElementInCurrentScope(const verible::Symbol &element,
                                                std::string_view name,
                                                SymbolMetaType metatype) {
    const auto [kv, did_emplace] = current_scope_->TryEmplace(
        name, SymbolInfo{metatype, source_, &element});
    if (did_emplace) {
      SetClassMemberQualifiers(kv->second.Value());
    } else {
      if (kv->second.Value().is_port_identifier) {
        kv->second.Value().supplement_definitions.push_back(name);
      } else {
        DiagnoseSymbolAlreadyExists(name, kv->second);
      }
    }
    return &kv->second;  // scope of the new (or pre-existing symbol)
  }

  // checks whether a given tag belongs to one of the listed tags
  bool IsTagMatching(int tag, std::initializer_list<int> tags) {
    return std::find(tags.begin(), tags.end(), tag) != tags.end();
  }

  // checks if the current first leaf has conflicting information with the
  // second symbol
  bool IsTypeLeafConflicting(const SyntaxTreeLeaf *first,
                             const verible::Symbol *second) {
    if (!first || !second) return false;
    if (IsTagMatching(second->Tag().tag,
                      {static_cast<int>(NodeEnum::kPackedDimensions),
                       static_cast<int>(NodeEnum::kUnpackedDimensions)})) {
      return false;
    }
    if (second->Kind() == verible::SymbolKind::kLeaf) {
      const SyntaxTreeLeaf *second_leaf =
          verible::down_cast<const SyntaxTreeLeaf *>(second);
      // conflict if there are multiple direction specifications
      const std::initializer_list<int> directiontags = {
          verilog_tokentype::TK_input, verilog_tokentype::TK_output,
          verilog_tokentype::TK_inout, verilog_tokentype::TK_ref};

      const bool is_first_direction =
          IsTagMatching(first->Tag().tag, directiontags);
      const bool is_second_direction =
          IsTagMatching(second_leaf->Tag().tag, directiontags);

      if (is_first_direction && is_second_direction) return true;

      // conflict if there are multiple sign specifications
      const std::initializer_list<int> signtags = {
          verilog_tokentype::TK_signed, verilog_tokentype::TK_unsigned};
      const bool is_first_sign = IsTagMatching(first->Tag().tag, signtags);
      const bool is_second_sign =
          IsTagMatching(second_leaf->Tag().tag, signtags);

      if (is_first_sign && is_second_sign) return true;

      // since dimensions are not handled here and
      // there are two different leaves that are not direction or sign
      // then we assume it is a different type on both sides (hence the
      // conflict)
      if (!(is_first_direction || is_second_direction || is_first_sign ||
            is_second_sign)) {
        return true;
      }
    }
    if (second->Kind() == verible::SymbolKind::kNode) {
      const SyntaxTreeNode *second_node =
          verible::down_cast<const SyntaxTreeNode *>(second);
      for (const auto &child : second_node->children()) {
        if (IsTypeLeafConflicting(first, child.get())) return true;
      }
    }
    return false;
  }

  // checks if two nodes have conflicting information
  bool DoesConflictingNodeExist(const SyntaxTreeNode *node,
                                const verible::Symbol *context) {
    if (context && context->Kind() == verible::SymbolKind::kNode) {
      const SyntaxTreeNode *second_node =
          verible::down_cast<const SyntaxTreeNode *>(context);
      if ((node->Tag().tag == second_node->Tag().tag) &&
          !verible::EqualTreesByEnumString(node, second_node)) {
        return true;
      }
      for (const auto &child : second_node->children()) {
        if (DoesConflictingNodeExist(node, child.get())) return true;
      }
    }
    return false;
  }

  // checks if two kDataTypes have conflicting information, used
  // in multiline definitions of nodes
  bool IsDataTypeNodeConflicting(const verible::Symbol *first,
                                 const verible::Symbol *second) {
    // if type was not specified for symbol (e.g. implicit) in any case, return
    // true
    if (!first || !second) return false;
    // if the left expression is a leaf, do final checks against the right
    // expression
    if (first->Kind() == verible::SymbolKind::kLeaf) {
      const SyntaxTreeLeaf *leaf =
          verible::down_cast<const SyntaxTreeLeaf *>(first);
      return IsTypeLeafConflicting(leaf, second);
    }
    // if the left expression is a node, iterate over its children and check
    // compatibility
    if (first->Kind() == verible::SymbolKind::kNode) {
      const SyntaxTreeNode *node =
          verible::down_cast<const SyntaxTreeNode *>(first);
      if (IsTagMatching(node->Tag().tag,
                        {static_cast<int>(NodeEnum::kPackedDimensions),
                         static_cast<int>(NodeEnum::kUnpackedDimensions)})) {
        if (DoesConflictingNodeExist(node, second)) return true;
        return false;
      }
      for (const auto &child : node->children()) {
        // run method recursively for each child
        if (IsDataTypeNodeConflicting(child.get(), second)) return true;
      }
    }
    return false;
  }

  // Checks potential multiline declaration of port
  // against correctness
  void CheckMultilinePortDeclarationCorrectness(
      SymbolTableNode *existing_node, const DeclarationTypeInfo &new_decl_info,
      std::string_view name) {
    DeclarationTypeInfo &old_decl_info = existing_node->Value().declared_type;
    // TODO (glatosinski): currently direction is kept separately from
    // kDataTypes, that is why it is handled separately. We may want to
    // include it in kDataType to have a full type information in one place
    // Also, according to some entries (e.g. net_variable) it is possible
    // to have both delay and strength, we may want to have separate fields
    // for them in MakeDataType (currently we have delay_or_strength)
    if (!new_decl_info.direction.empty() && !old_decl_info.direction.empty()) {
      DiagnoseSymbolAlreadyExists(name, *existing_node);
      return;
    }
    if (IsDataTypeNodeConflicting(old_decl_info.syntax_origin,
                                  new_decl_info.syntax_origin)) {
      DiagnoseSymbolAlreadyExists(name, *existing_node);
      return;
    }
    for (const auto &type_specification : old_decl_info.type_specifications) {
      if (IsDataTypeNodeConflicting(type_specification,
                                    new_decl_info.syntax_origin)) {
        DiagnoseSymbolAlreadyExists(name, *existing_node);
        return;
      }
    }
    existing_node->Value().supplement_definitions.push_back(name);
    existing_node->Value().declared_type.type_specifications.push_back(
        new_decl_info.syntax_origin);
    if (old_decl_info.direction.empty() && !new_decl_info.direction.empty()) {
      old_decl_info.direction = new_decl_info.direction;
    }
    if (old_decl_info.unpacked_dimensions == nullptr) {
      old_decl_info.unpacked_dimensions = new_decl_info.unpacked_dimensions;
    }
  }

  // Creates a named typed element in the current scope.
  // Suitable for SystemVerilog language elements: nets, parameter, variables,
  // instances, functions (using their return types).
  SymbolTableNode &EmplaceTypedElementInCurrentScope(
      const verible::Symbol &element, std::string_view name,
      SymbolMetaType metatype) {
    VLOG(2) << __FUNCTION__ << ": " << name << " in " << CurrentScopeFullPath();
    VLOG(3) << "  type info: " << *ABSL_DIE_IF_NULL(declaration_type_info_);
    VLOG(3) << "  full text: " << AutoTruncate{StringSpanOfSymbol(element), 40};
    DeclarationTypeInfo type = *ABSL_DIE_IF_NULL(declaration_type_info_);
    if (metatype == SymbolMetaType::kDataNetVariableInstance) {
      if (const auto *node = verible::MaybeNode(&element)) {
        if (node->MatchesTag(NodeEnum::kRegisterVariable)) {
          type.unpacked_dimensions =
              GetUnpackedDimensionFromRegisterVariable(*node);
        } else if (node->MatchesTag(NodeEnum::kVariableDeclarationAssignment)) {
          type.unpacked_dimensions =
              GetUnpackedDimensionFromVariableDeclarationAssign(*node);
        } else if (node->MatchesTag(NodeEnum::kNetVariable)) {
          type.unpacked_dimensions = verible::GetSubtreeAsNode(
              *node, NodeEnum::kNetVariable, 1, NodeEnum::kUnpackedDimensions);
        }
      } else if (Context().DirectParentsAre(
                     {NodeEnum::kUnqualifiedId, NodeEnum::kPortDeclaration})) {
        type.unpacked_dimensions = verible::GetSubtreeAsNode(
            *Context().NearestParentWithTag(NodeEnum::kPortDeclaration),
            NodeEnum::kPortDeclaration, 4, NodeEnum::kUnpackedDimensions);
      } else {
        if (const auto *port = Context().NearestParentWithTag(
                NodeEnum::kDataTypeImplicitBasicIdDimensions)) {
          type.unpacked_dimensions = verible::GetSubtreeAsNode(
              *port, NodeEnum::kDataTypeImplicitBasicIdDimensions, 2,
              NodeEnum::kUnpackedDimensions);
        }
      }
    } else if (metatype == SymbolMetaType::kParameter) {
      if (const auto *param =
              Context().NearestParentWithTag(NodeEnum::kParamDeclaration)) {
        if (const auto *type_node = verible::MaybeNode((*param)[1].get());
            type_node && type_node->MatchesTag(NodeEnum::kParamType)) {
          type.packed_dimensions = CountDimensions(
              verible::GetSubtreeAsNode(*type_node, NodeEnum::kParamType, 1,
                                        NodeEnum::kPackedDimensions));
          if (!Context().DirectParentIs(NodeEnum::kParameterAssign)) {
            type.unpacked_dimensions =
                verible::GetSubtreeAsNode(*type_node, NodeEnum::kParamType, 3,
                                          NodeEnum::kUnpackedDimensions);
          }
        }
      }
    } else if (metatype == SymbolMetaType::kTypeAlias &&
               Context().DirectParentIs(NodeEnum::kTypeDeclaration)) {
      type.unpacked_dimensions =
          verible::GetSubtreeAsNode(Context().top(), NodeEnum::kTypeDeclaration,
                                    3, NodeEnum::kDeclarationDimensions);
    }
    const auto [kv, passed] = current_scope_->TryEmplace(
        name, SymbolInfo{metatype, source_, &element, std::move(type)});
    if (passed) {
      auto &info = kv->second.Value();
      SetClassMemberQualifiers(info);
      switch (metatype) {
        case SymbolMetaType::kEnumConstant: {
          const auto &enumerator = Context().top();
          info.declaration_syntax = &enumerator;
          if (const auto *assignment =
                  verible::MaybeNode(enumerator.back().get());
              assignment && assignment->MatchesTag(NodeEnum::kTrailingAssign)) {
            info.initializer = (*assignment)[1].get();
          }
          break;
        }
        case SymbolMetaType::kParameter: {
          info.declaration_syntax =
              Context().NearestParentWithTag(NodeEnum::kParamDeclaration);
          if (Context().DirectParentIs(NodeEnum::kParameterAssign)) {
            info.initializer = Context().top()[2].get();
          } else if (info.declaration_syntax) {
            const auto *assignment = (*info.declaration_syntax)[2].get();
            if (const auto *trailing = verible::MaybeNode(assignment);
                trailing && trailing->MatchesTag(NodeEnum::kTrailingAssign)) {
              info.initializer = (*trailing)[1].get();
            }
          }
          break;
        }
        case SymbolMetaType::kDataNetVariableInstance:
        case SymbolMetaType::kTypeAlias:
          info.declaration_syntax =
              Context().NearestParentMatching([](const SyntaxTreeNode &node) {
                switch (static_cast<NodeEnum>(node.Tag().tag)) {
                  case NodeEnum::kDataDeclaration:
                  case NodeEnum::kNetDeclaration:
                  case NodeEnum::kPortDeclaration:
                  case NodeEnum::kModulePortDeclaration:
                  case NodeEnum::kPortItem:
                  case NodeEnum::kTFPortDeclaration:
                  case NodeEnum::kPropertyPortItem:
                  case NodeEnum::kSequencePortItem:
                  case NodeEnum::kStructUnionMember:
                  case NodeEnum::kTypeDeclaration:
                    return true;
                  default:
                    return false;
                }
              });
          break;
        default:
          break;
      }
    } else {
      if (kv->second.Value().is_port_identifier) {
        CheckMultilinePortDeclarationCorrectness(&kv->second,
                                                 *declaration_type_info_, name);
      } else {
        DiagnoseSymbolAlreadyExists(name, kv->second);
      }
    }
    VLOG(2) << "end of " << __FUNCTION__ << ": " << name;
    return kv->second;  // scope of the new (or pre-existing symbol)
  }

  // Creates a port identifier element in the current scope.
  // Suitable for SystemVerilog module port declarations, where
  // there are multiple lines defining the symbol.
  SymbolTableNode &EmplacePortIdentifierInCurrentScope(
      const verible::Symbol &element, std::string_view name,
      SymbolMetaType metatype) {
    VLOG(2) << __FUNCTION__ << ": " << name << " in " << CurrentScopeFullPath();
    VLOG(3) << "  type info: " << *ABSL_DIE_IF_NULL(declaration_type_info_);
    VLOG(3) << "  full text: " << AutoTruncate{StringSpanOfSymbol(element), 40};
    DeclarationTypeInfo type = *declaration_type_info_;
    if (const auto *identifier = Context().NearestParentWithTag(
            NodeEnum::kIdentifierUnpackedDimensions)) {
      type.unpacked_dimensions = verible::GetSubtreeAsNode(
          *identifier, NodeEnum::kIdentifierUnpackedDimensions, 1,
          NodeEnum::kUnpackedDimensions);
    }
    const auto p = current_scope_->TryEmplace(
        name, SymbolInfo{metatype, source_, &element, type});
    p.first->second.Value().is_port_identifier = true;
    if (p.second) {
      p.first->second.Value().declaration_syntax =
          Context().NearestParentWithTag(NodeEnum::kModulePortDeclaration);
    } else {
      // the symbol was already defined, add it to supplement_definitions
      CheckMultilinePortDeclarationCorrectness(&p.first->second, type, name);
    }
    VLOG(2) << "end of " << __FUNCTION__ << ": " << name;
    return p.first->second;  // scope of the new (or pre-existing symbol)
  }

  // Creates a named element in the current scope, and traverses its subtree
  // inside the new element's scope.
  // Returns the new scope.
  SymbolTableNode *DeclareScopedElementAndDescend(const SyntaxTreeNode &element,
                                                  std::string_view name,
                                                  SymbolMetaType type) {
    SymbolTableNode *enter_scope =
        EmplaceElementInCurrentScope(element, name, type);
    Descend(element, enter_scope);
    return enter_scope;
  }

  bool IsConditionallyCompiled() const {
    return Context().IsInside(
               NodeEnum::kPreprocessorBalancedDescriptionItems) ||
           Context().IsInside(NodeEnum::kPreprocessorBalancedModuleItems) ||
           Context().IsInside(NodeEnum::kPreprocessorBalancedGenerateItems);
  }

  void DeclareModule(const SyntaxTreeNode &module) {
    const SyntaxTreeLeaf *module_name = GetModuleName(module);
    if (!module_name) return;
    auto *definition = DeclareScopedElementAndDescend(
        module, module_name->get().text(), SymbolMetaType::kModule);
    definition->Value().is_conditionally_compiled |= IsConditionallyCompiled();
  }

  void DeclareGenerateIf(const SyntaxTreeNode &generate_if) {
    const SyntaxTreeNode *body(GetIfClauseGenerateBody(generate_if));
    if (body) {
      if (body->MatchesTag(NodeEnum::kGenerateBlock)) {
        Descend(generate_if);
      } else {
        DeclareScopedElementAndDescend(
            generate_if,
            current_scope_->Value().CreateAnonymousScope("generate"),
            SymbolMetaType::kGenerate);
      }
    }
  }

  void DeclareGenerateElse(const SyntaxTreeNode &generate_else) {
    const SyntaxTreeNode *body(GetElseClauseGenerateBody(generate_else));
    if (!body) return;

    if (body->MatchesTag(NodeEnum::kConditionalGenerateConstruct)) {
      // else-if chained.  Flatten the else block by not creating a new scope
      // and let the if-clause inside create a scope directly under the current
      // scope.
      Descend(*body);
    } else if (body->MatchesTag(NodeEnum::kGenerateBlock)) {
      Descend(generate_else);
    } else {
      DeclareScopedElementAndDescend(
          generate_else,
          current_scope_->Value().CreateAnonymousScope("generate"),
          SymbolMetaType::kGenerate);
    }
  }

  // A closing label denotes the block itself even when a declaration
  // inside the block shadows its name. Link it without lexical lookup.
  static void LinkBlockEnd(const SyntaxTreeNode &block,
                           SymbolTableNode *scope) {
    const TokenInfo *end = nullptr;
    if (block.MatchesTag(NodeEnum::kParBlock)) {
      if (block.back()) end = &verible::GetRightmostLeaf(*block.back())->get();
    } else if (block.back()) {
      end = GetEndLabelTokenInfo(*block.back());
    }
    if (!end) return;
    if (end->text() != *scope->Key()) {
      scope->Value().has_conflicting_declaration = true;
      return;
    }
    scope->Value().supplement_definitions.push_back(end->text());
  }

  void DeclareGenerateLoop(const SyntaxTreeNode &node) {
    const auto *body = verible::MaybeNode(node[1].get());
    const auto *begin =
        body != nullptr && body->MatchesTag(NodeEnum::kGenerateBlock)
            ? GetGenerateBlockBegin(*body)
            : nullptr;
    const auto *label =
        begin != nullptr ? GetBeginLabelTokenInfo(*begin) : nullptr;
    if (label != nullptr) {
      // The loop's genvar is visible as an implicit localparam in each
      // generated block. The label names that scope in the enclosing design.
      auto *scope = EmplaceElementInCurrentScope(*body, label->text(),
                                                 SymbolMetaType::kGenerateLoop);
      const ValueSaver<SymbolTableNode *> save_scope(&current_scope_, scope);
      LinkBlockEnd(*body, scope);
      if (node[0]) node[0]->Accept(this);
      Descend(*body);
      return;
    }
    const std::string_view scope_name =
        current_scope_->Value().CreateAnonymousScope("generate-for");
    DeclareScopedElementAndDescend(node, scope_name,
                                   SymbolMetaType::kGenerateLoop);
  }

  void DeclareGenerateBlock(const SyntaxTreeNode &node) {
    const SyntaxTreeNode *gen_block = GetGenerateBlockBegin(node);
    const TokenInfo *label =
        gen_block ? GetBeginLabelTokenInfo(*gen_block) : nullptr;
    if (label != nullptr) {
      auto *scope = DeclareScopedElementAndDescend(node, label->text(),
                                                   SymbolMetaType::kGenerate);
      LinkBlockEnd(node, scope);
    } else {
      const std::string_view scope_name =
          current_scope_->Value().CreateAnonymousScope("generate");
      DeclareScopedElementAndDescend(node, scope_name,
                                     SymbolMetaType::kGenerate);
    }
  }

  void DeclareGenvarDeclaration(const SyntaxTreeNode &node) {
    const auto *identifier_list =
        GetSubtreeAsSymbol(node, NodeEnum::kGenvarDeclaration, 1);
    if (!identifier_list) return;

    const auto *list_node =
        verible::down_cast<const SyntaxTreeNode *>(identifier_list);
    for (const auto &child : list_node->children()) {
      if (child && child->Kind() == verible::SymbolKind::kLeaf) {
        const SyntaxTreeLeaf &leaf = verible::SymbolCastToLeaf(*child);
        if (leaf.get().token_enum() == verilog_tokentype::SymbolIdentifier) {
          EmplaceElementInCurrentScope(leaf, leaf.get().text(),
                                       SymbolMetaType::kGenvar);
        }
      }
    }
  }

  // An unnamed block creates a scope only when it has a direct declaration
  // (IEEE 1800 Section 9.3.3). Preprocessor branches do not add a scope.
  static bool HasBlockItemDeclaration(const verible::Symbol *symbol) {
    const auto *node = verible::MaybeNode(symbol);
    if (node == nullptr) return false;
    switch (static_cast<NodeEnum>(node->Tag().tag)) {
      case NodeEnum::kDataDeclaration:
      case NodeEnum::kNetTypeDeclaration:
      case NodeEnum::kPackageImportDeclaration:
      case NodeEnum::kParamDeclaration:
      case NodeEnum::kTypeDeclaration:
      case NodeEnum::kLetDeclaration:
      case NodeEnum::kPreprocessorInclude:  // May introduce declarations.
        return true;
      case NodeEnum::kBlockItemStatementList:
      case NodeEnum::kPreprocessorBalancedStatements:
      case NodeEnum::kPreprocessorIfdefClause:
      case NodeEnum::kPreprocessorIfndefClause:
      case NodeEnum::kPreprocessorElsifClause:
      case NodeEnum::kPreprocessorElseClause:
        return std::any_of(node->children().begin(), node->children().end(),
                           [](const auto &child) {
                             return HasBlockItemDeclaration(child.get());
                           });
      default:
        return false;
    }
  }

  void DeclareProceduralBlock(const SyntaxTreeNode &node) {
    const bool is_fork = node.MatchesTag(NodeEnum::kParBlock);
    const verible::TokenInfo *label = nullptr;
    if (is_fork) {
      const auto *fork_label = verible::GetSubtreeAsNode(
          node, NodeEnum::kParBlock, 1, NodeEnum::kLabel);
      if (fork_label != nullptr) {
        if (const auto *name =
                verible::GetSubtreeAsLeaf(*fork_label, NodeEnum::kLabel, 1)) {
          label = &name->get();
        }
      }
    } else if (!node.empty() && node.front() != nullptr) {
      label = GetBeginLabelTokenInfo(*node.front());
    }
    const auto body_index = is_fork ? 2 : 1;
    if (label == nullptr && !HasBlockItemDeclaration(node[body_index].get())) {
      Descend(node);
      return;
    }
    const std::string_view scope_name =
        label ? label->text()
              : current_scope_->Value().CreateAnonymousScope("block");
    auto *scope = DeclareScopedElementAndDescend(
        node, scope_name, SymbolMetaType::kProceduralBlock);
    if (label) LinkBlockEnd(node, scope);
  }

  void DeclareForLoop(const SyntaxTreeNode &node) {
    // Only a for loop with declarations introduces a scope (IEEE 1800
    // Section 12.7.1). Otherwise a named block in its body can be reached
    // directly from the enclosing scope.
    const auto *header = verible::GetSubtreeAsNode(
        node, NodeEnum::kForLoopStatement, 0, NodeEnum::kLoopHeader);
    const auto *group =
        header ? verible::GetSubtreeAsNode(*header, NodeEnum::kLoopHeader, 1,
                                           NodeEnum::kParenGroup)
               : nullptr;
    const auto *spec =
        group ? verible::GetSubtreeAsNode(*group, NodeEnum::kParenGroup, 1,
                                          NodeEnum::kForSpec)
              : nullptr;
    const auto *initializers =
        spec ? verible::GetSubtreeAsNode(*spec, NodeEnum::kForSpec, 0,
                                         NodeEnum::kForInitializationList)
             : nullptr;
    if (initializers == nullptr ||
        std::none_of(initializers->children().begin(),
                     initializers->children().end(), [](const auto &item) {
                       return item && GetDataTypeFromForInitialization(*item);
                     })) {
      Descend(node);
      return;
    }
    const std::string_view scope_name =
        current_scope_->Value().CreateAnonymousScope("for");
    DeclareScopedElementAndDescend(node, scope_name,
                                   SymbolMetaType::kLoopScope);
  }

  void DeclarePackage(const SyntaxTreeNode &package) {
    const auto *token = GetPackageNameToken(package);
    if (!token) return;
    auto *scope = DeclareScopedElementAndDescend(package, token->text(),
                                                 SymbolMetaType::kPackage);
    // Closing labels refer to the package even if a member shadows its name.
    if (const auto *label = GetPackageNameEndLabel(package)) {
      if (label->get().text() == token->text()) {
        scope->Value().supplement_definitions.push_back(label->get().text());
      } else {
        scope->Value().has_conflicting_declaration = true;
      }
    }
  }

  void DeclareClass(const SyntaxTreeNode &class_node) {
    const SyntaxTreeLeaf *class_name = GetClassName(class_node);
    if (!class_name) return;
    DeclareScopedElementAndDescend(class_node, class_name->get().text(),
                                   SymbolMetaType::kClass);
  }

  void DeclareInterface(const SyntaxTreeNode &interface) {
    const auto *token = GetInterfaceNameToken(interface);
    if (!token) return;
    auto *scope = DeclareScopedElementAndDescend(interface, token->text(),
                                                 SymbolMetaType::kInterface);
    scope->Value().is_conditionally_compiled |= IsConditionallyCompiled();
    LinkClosingLabel(*scope, GetModuleEndLabel(interface));
  }

  void LinkClosingLabel(SymbolTableNode &scope, const SyntaxTreeLeaf *label) {
    if (!label) return;
    if (label->get().text() != *scope.Key()) {
      scope.Value().has_conflicting_declaration = true;
      return;
    }
    scope.Value().supplement_definitions.push_back(label->get().text());
  }

  void DeclareNamedScope(const SyntaxTreeNode &node, const SyntaxTreeLeaf *name,
                         SymbolMetaType metatype) {
    if (name != nullptr) {
      DeclareScopedElementAndDescend(node, name->get().text(), metatype);
    } else {
      Descend(node);
    }
  }

  void ForwardMember(const SyntaxTreeLeaf &name, SymbolMetaType metatype) {
    const CaptureDependentReference capture(this);
    const auto *reference = capture.Ref().PushReferenceComponent({
        .identifier = name.get().text(),
        .ref_type = ReferenceType::kEnclosingScopeMember,
        .required_metatype = metatype,
    });
    current_scope_->Value().forwarded_members.try_emplace(name.get().text(),
                                                          &reference->Value());
  }

  void DeclareSignalAlias(const SyntaxTreeLeaf &name,
                          const verible::Symbol *expression) {
    auto *alias = EmplaceElementInCurrentScope(
        name, name.get().text(), SymbolMetaType::kDataNetVariableInstance);
    if (const auto *signal = GetSingleIdentifier(expression)) {
      alias->Value().aliased_signal = signal->get().text();
    }
  }

  void DeclareModportSignal(const SyntaxTreeNode &port) {
    if (port.size() == 1) {
      if (const auto *name = verible::MaybeLeaf(port[0].get())) {
        ForwardMember(*name, SymbolMetaType::kDataNetVariableInstance);
      }
      return;
    }

    if (const auto *name = verible::MaybeLeaf(port[1].get())) {
      const auto *group = verible::MaybeNode(port[2].get());
      DeclareSignalAlias(*name, group ? (*group)[1].get() : nullptr);
    }
    // The expression is written in the interface's scope. In particular,
    // `.signal(signal)` refers to the original signal on the right.
    Descend(port, current_scope_->Parent());
  }

  void DeclareClocking(const SyntaxTreeNode &node) {
    const auto *name = verible::MaybeLeaf(node[2].get());
    const auto scope_name =
        name != nullptr
            ? name->get().text()
            : current_scope_->Value().CreateAnonymousScope("clocking");
    if (node[3]) node[3]->Accept(this);  // Clock event in the enclosing scope.
    auto *scope = EmplaceElementInCurrentScope(node, scope_name,
                                               SymbolMetaType::kClocking);
    if (name && node[7]) {
      LinkClosingLabel(
          *scope, verible::GetSubtreeAsLeaf(*node[7], NodeEnum::kLabel, 1));
    }
    if (node[5]) {
      const ValueSaver<SymbolTableNode *> save_scope(&current_scope_, scope);
      node[5]->Accept(this);
    }
  }

  void DeclareClockingSignal(const SyntaxTreeNode &node) {
    const auto *name = verible::MaybeLeaf(node[0].get());
    if (name == nullptr) return;
    if (!node[1]) {
      ForwardMember(*name, SymbolMetaType::kDataNetVariableInstance);
      return;
    }
    DeclareSignalAlias(*name, verible::GetSubtreeAsSymbol(
                                  *node[1], NodeEnum::kTrailingAssign, 1));
    Descend(node, current_scope_->Parent());
  }

  void DeclareConcurrentAssertion(const SyntaxTreeNode &node) {
    // A module assertion item and a labeled procedural assertion wrap the
    // concurrent statement differently. Both have their label in child 0.
    const auto *statement = verible::MaybeNode(node.back().get());
    if (node.front() != nullptr && statement != nullptr) {
      switch (static_cast<NodeEnum>(statement->Tag().tag)) {
        case NodeEnum::kAssertPropertyStatement:
        case NodeEnum::kAssumePropertyStatement:
        case NodeEnum::kCoverPropertyStatement:
        case NodeEnum::kCoverSequenceStatement:
        case NodeEnum::kRestrictPropertyStatement:
          DeclareNamedScope(node, verible::GetLeftmostLeaf(*node.front()),
                            SymbolMetaType::kAssertion);
          return;
        default:
          break;
      }
    }
    Descend(node);
  }

  void DeclareCoverageItem(const SyntaxTreeNode &node) {
    const auto *prefix = verible::MaybeNode(node.front().get());
    const auto *label = prefix && prefix->size() == 2 && (*prefix)[1]
                            ? verible::GetRightmostLeaf(*(*prefix)[1])
                            : nullptr;
    if (label == nullptr && node.MatchesTag(NodeEnum::kCoverPoint)) {
      // An unlabeled coverpoint takes its name from a simple sampled variable.
      const verible::Symbol *expression = node[3].get();
      while (const auto *part = verible::MaybeNode(expression)) {
        if (part->MatchesTag(NodeEnum::kUnqualifiedId)) {
          label = verible::GetSubtreeAsLeaf(*part, NodeEnum::kUnqualifiedId, 0);
          break;
        }
        if (part->size() != 1) break;
        expression = part->front().get();
      }
    }
    if (label != nullptr &&
        current_scope_->Value().metatype == SymbolMetaType::kCovergroup) {
      // An implicit coverpoint name can be the same as a sampled variable or
      // formal. Keep coverage selectors apart from lexical value lookup.
      const auto items =
          current_scope_
              ->TryEmplace(kCoverageItems,
                           SymbolInfo{SymbolMetaType::kCovergroup})
              .first;
      const ValueSaver<SymbolTableNode *> save_item(&coverage_item_, nullptr);
      {
        const ValueSaver<SymbolTableNode *> scope(&current_scope_,
                                                  &items->second);
        coverage_item_ = EmplaceElementInCurrentScope(
            node, label->get().text(), SymbolMetaType::kCoverageItem);
      }
      Descend(node);
      return;
    }
    Descend(node);
  }

  void DeclareTask(const SyntaxTreeNode &task_node) {
    const ValueSaver<SymbolTableNode *> reserve_for_task_decl(
        &current_scope_);  // no scope change yet
    Descend(task_node);
  }

  void DeclareFunction(const SyntaxTreeNode &function_node) {
    // Reserve a slot for the function's scope on the stack, but do not set it
    // until we add it in HandleIdentifier().  This deferral allows us to
    // evaluate the return type of the declared function as a reference in the
    // current context.
    const ValueSaver<SymbolTableNode *> reserve_for_function_decl(
        &current_scope_);  // no scope change yet
    Descend(function_node);
  }

  // A named constructor argument is a member of the destination's new
  // method. Use the same receiver chain as a call through a typed handle.
  void DescendClassNew(const SyntaxTreeNode &node) {
    if (FindAllNamedParams(node).empty()) {
      Descend(node);
      return;
    }
    const SyntaxTreeLeaf *handle = nullptr;
    if (const auto *assignment = Context().NearestParentWithTag(
            NodeEnum::kBlockingAssignmentStatement)) {
      handle = GetSingleIdentifier(assignment->front().get());
    } else if (const auto *variable = Context().NearestParentWithTag(
                   NodeEnum::kVariableDeclarationAssignment)) {
      handle = GetUnqualifiedIdFromVariableDeclarationAssignment(*variable);
    } else if (const auto *variable = Context().NearestParentWithTag(
                   NodeEnum::kRegisterVariable)) {
      handle = GetNameLeafOfRegisterVariable(*variable);
    }
    const CaptureDependentReference capture(this);
    if (handle) {
      capture.Ref().PushReferenceComponent({
          .identifier = handle->get().text(),
          .ref_type = ReferenceType::kUnqualified,
      });
    }
    reference_branch_point_ = capture.Ref().PushReferenceComponent({
        .identifier = verible::GetLeftmostLeaf(node)->get().text(),
        .ref_type = handle ? ReferenceType::kMemberOfTypeOfParent
                           : ReferenceType::kUnqualified,
        .required_metatype = SymbolMetaType::kFunction,
        .is_call = true,
    });
    node[1]->Accept(this);
  }

  void DeclareConstructor(const SyntaxTreeNode &constructor_node) {
    // Reserve a slot for the constructor's scope on the stack, but do not set
    // it until we add it in HandleIdentifier(). The effective return type of
    // the constructor is the class type.
    const ValueSaver<SymbolTableNode *> reserve_for_function_decl(
        &current_scope_);  // no scope change yet

    const auto &prototype =
        constructor_node.MatchesTag(NodeEnum::kClassConstructor)
            ? verible::SymbolCastToNode(*constructor_node[1])
            : constructor_node;
    const SyntaxTreeLeaf *new_keyword =
        GetConstructorPrototypeNewKeyword(prototype);
    // Create a self-reference to this class.
    const ReferenceComponent class_type_ref{
        .identifier = new_keyword->get().text(),  // "new"
        .ref_type = ReferenceType::kImmediate,
        .required_metatype = SymbolMetaType::kClass,
        // pre-resolve this symbol to the enclosing class immediately
        .resolved_symbol = current_scope_,  // the current class
    };

    // Build-up a reference to the constructor, rooted at the class node.
    const CaptureDependentReference capture(this);
    capture.Ref().PushReferenceComponent(class_type_ref);

    DeclarationTypeInfo decl_type_info{
        // There is no actual source text that references the type here.
        // We arbitrarily designate the 'new' keyword as the reference point.
        .syntax_origin = new_keyword,
        .user_defined_type = capture.Ref().LastLeaf(),
    };
    const ValueSaver<DeclarationTypeInfo *> function_return_type(
        &declaration_type_info_, &decl_type_info);

    Descend(constructor_node);
  }

  void DeclarePorts(const SyntaxTreeNode &port_list) {
    // For out-of-line function declarations, do not re-declare ports that
    // already came from the method prototype.
    // We designate the prototype as the source-of-truth because in Verilog,
    // port *names* are part of the public interface (allowing calling with
    // named parameter assignments, unlike C++ function calls).
    // LRM 8.24: "The out-of-block method declaration shall match the prototype
    // declaration exactly, with the following exceptions..."
    if (current_scope_->Value().out_of_line_definition &&
        Context().NearestParentMatching([](const SyntaxTreeNode &node) {
          return node.MatchesTagAnyOf(
              {NodeEnum::kFunctionHeader, NodeEnum::kTaskHeader});
        })) {
      for (const auto &child : port_list.children()) {
        const auto *item = verible::MaybeNode(child.get());
        if (!item || !item->MatchesTag(NodeEnum::kPortItem)) continue;
        const auto *name = GetIdentifierFromTaskFunctionPortItem(*item);
        if (!name) continue;
        const auto formal = current_scope_->Find(name->get().text());
        if (formal != current_scope_->end()) {
          formal->second.Value().supplement_definitions.push_back(
              name->get().text());
        }
      }
      return;
    }
    // In all other cases, declare ports normally at the declaration site.
    Descend(port_list);
  }

  void DeclareAnsiPorts(const SyntaxTreeNode &port_list) {
    DeclarationTypeInfo type;
    bool has_explicit_declaration = false;
    for (const auto &child : port_list.children()) {
      if (!child) continue;
      const auto *item = verible::MaybeNode(child.get());
      if (item != nullptr && item->MatchesTag(NodeEnum::kPortDeclaration)) {
        type = {};
        if (const auto *kind = verible::MaybeLeaf((*item)[1].get())) {
          type.port_kind = kind->get().text();
        }
        const ValueSaver<DeclarationTypeInfo *> save_type(
            &declaration_type_info_, &type);
        Descend(*item);
        has_explicit_declaration = true;
        continue;
      }
      if (has_explicit_declaration && item != nullptr &&
          item->MatchesTag(NodeEnum::kPort)) {
        // The grammar represents a bare name in a port list as a port
        // reference. In an ANSI list it inherits the preceding declaration.
        const auto *port_ref = GetPortReferenceFromPort(*item);
        const auto *name = port_ref != nullptr
                               ? GetIdentifierFromPortReference(*port_ref)
                               : nullptr;
        if (name != nullptr) {
          const ValueSaver<DeclarationTypeInfo *> save_type(
              &declaration_type_info_, &type);
          auto &port = EmplaceTypedElementInCurrentScope(
              *name, name->get().text(),
              SymbolMetaType::kDataNetVariableInstance);
          port.Value().is_ansi_port = true;
        }
      }
      child->Accept(this);
    }
  }

  // Capture the declared function's return type.
  void SetupFunctionHeader(const SyntaxTreeNode &function_header) {
    DeclarationTypeInfo decl_type_info;
    const ValueSaver<DeclarationTypeInfo *> function_return_type(
        &declaration_type_info_, &decl_type_info);
    Descend(function_header);
    // decl_type_info will be safely copied away in HandleIdentifier().
  }

  // TODO: functions and tasks, which could appear as out-of-line definitions.

  void DeclareParameter(const SyntaxTreeNode &param_decl_node) {
    CHECK(param_decl_node.MatchesTag(NodeEnum::kParamDeclaration));
    DeclarationTypeInfo decl_type_info;
    // Set declaration_type_info_ to capture any user-defined type used to
    // declare data/variables/instances.
    const ValueSaver<DeclarationTypeInfo *> save_type(&declaration_type_info_,
                                                      &decl_type_info);
    Descend(param_decl_node);
  }

  // Declares one or more variables/instances/nets.
  void DeclareData(const SyntaxTreeNode &data_decl_node) {
    VLOG(2) << __FUNCTION__;
    DeclarationTypeInfo decl_type_info;
    if (data_decl_node.MatchesTag(NodeEnum::kDataDeclaration)) {
      if (const auto *qualifiers =
              GetQualifiersOfDataDeclaration(data_decl_node)) {
        for (const auto &qualifier : qualifiers->children()) {
          if (!decl_type_info.has_automatic_lifetime.has_value()) {
            decl_type_info.has_automatic_lifetime =
                ReadAutomaticLifetime(qualifier.get());
          }
          const auto *leaf = verible::MaybeLeaf(qualifier.get());
          if (leaf && leaf->get().token_enum() == TK_const) {
            decl_type_info.is_const = true;
          }
        }
      }
    }
    // Set declaration_type_info_ to capture any user-defined type used to
    // declare data/variables/instances.
    const ValueSaver<DeclarationTypeInfo *> save_type(&declaration_type_info_,
                                                      &decl_type_info);
    // reset port direction
    Descend(data_decl_node);
    VLOG(2) << "end of " << __FUNCTION__;
  }

  // Declares a variable from a for-loop initialization (e.g. `int i = 0`).
  // Handles both explicit `genvar` and standard typed declarations.
  void DeclareForInitVariable(const SyntaxTreeNode &for_init) {
    const verible::SyntaxTreeLeaf *genvar_keyword =
        GetGenvarKeywordFromForInitialization(for_init);
    if (genvar_keyword) {
      const verible::SyntaxTreeLeaf *var_name =
          GetVariableNameFromForInitialization(for_init);
      if (var_name) {
        EmplaceElementInCurrentScope(*var_name, var_name->get().text(),
                                     SymbolMetaType::kGenvar);
      }
      Descend(for_init);
      return;
    }

    const verible::SyntaxTreeNode *data_type =
        GetDataTypeFromForInitialization(for_init);
    if (data_type == nullptr) {
      // A generate loop reusing a genvar has a bare identifier here.
      // Procedural assignments instead contain an LPValue reference.
      if (const auto *id = verible::MaybeLeaf(for_init[2].get())) {
        const CaptureDependentReference capture(this);
        capture.Ref().PushReferenceComponent({
            .identifier = id->get().text(),
            .ref_type = ReferenceType::kUnqualified,
            .required_metatype = SymbolMetaType::kGenvar,
        });
      }
      Descend(for_init);
      return;
    }
    const verible::SyntaxTreeLeaf *var_name =
        GetVariableNameFromForInitialization(for_init);
    if (var_name == nullptr) {
      Descend(for_init);
      return;
    }
    DeclarationTypeInfo decl_type_info;
    const ValueSaver<DeclarationTypeInfo *> save_type(&declaration_type_info_,
                                                      &decl_type_info);
    Descend(for_init);
    EmplaceTypedElementInCurrentScope(for_init, var_name->get().text(),
                                      SymbolMetaType::kDataNetVariableInstance);
  }

  // Declare one (of potentially multiple) instances in a single declaration
  // statement.
  void DeclareInstance(const SyntaxTreeNode &instance) {
    const verible::TokenInfo *instance_name_token =
        GetModuleInstanceNameTokenInfoFromGateInstance(instance);
    if (!instance_name_token) return;
    const std::string_view instance_name(instance_name_token->text());
    SymbolTableNode &new_instance(EmplaceTypedElementInCurrentScope(
        instance, instance_name, SymbolMetaType::kDataNetVariableInstance));
    new_instance.Value().is_conditionally_compiled |= IsConditionallyCompiled();

    // Also create a DependentReferences chain starting with this named instance
    // so that named port references are direct children of this reference root.
    // This is a self-reference.
    const CaptureDependentReference capture(this);
    capture.Ref().PushReferenceComponent(ReferenceComponent{
        .identifier = instance_name,
        .ref_type = ReferenceType::kUnqualified,
        .required_metatype = SymbolMetaType::kDataNetVariableInstance,
        // Start with its type already resolved to the node we just declared.
        .resolved_symbol = &new_instance,
    });

    // Inform that named port identifiers will yield parallel children from
    // this reference branch point.
    const ValueSaver<ReferenceComponentNode *> set_branch(
        &reference_branch_point_, capture.Ref().components.get());

    // No change of scope, but named ports will be resolved with respect to the
    // decl_type_info's scope later.
    Descend(instance);  // visit parameter/port connections, etc.
  }

  void DeclareNet(const SyntaxTreeNode &net_variable) {
    const SyntaxTreeLeaf *net_variable_name =
        verible::MaybeLeaf(net_variable[0].get());
    if (!net_variable_name) return;
    const std::string_view net_name(net_variable_name->get().text());
    EmplaceTypedElementInCurrentScope(net_variable, net_name,
                                      SymbolMetaType::kDataNetVariableInstance);
    Descend(net_variable);
  }

  void DeclareRegister(const SyntaxTreeNode &reg_variable) {
    const SyntaxTreeLeaf *register_variable_name =
        GetNameLeafOfRegisterVariable(reg_variable);
    if (!register_variable_name) return;
    const std::string_view net_name(register_variable_name->get().text());
    EmplaceTypedElementInCurrentScope(reg_variable, net_name,
                                      SymbolMetaType::kDataNetVariableInstance);
    Descend(reg_variable);
  }

  void DeclareVariable(const SyntaxTreeNode &variable) {
    const SyntaxTreeLeaf *unqualified_id =
        GetUnqualifiedIdFromVariableDeclarationAssignment(variable);
    if (unqualified_id) {
      const std::string_view var_name(unqualified_id->get().text());
      EmplaceTypedElementInCurrentScope(
          variable, var_name, SymbolMetaType::kDataNetVariableInstance);
    }
    Descend(variable);
  }

  void DiagnoseSymbolAlreadyExists(std::string_view name,
                                   SymbolTableNode &previous_symbol) {
    if (name.data() != previous_symbol.Key()->data()) {
      previous_symbol.Value().has_conflicting_declaration = true;
    }
    std::ostringstream here_print;
    here_print << source_->GetTextStructure()->GetRangeForText(name);

    std::ostringstream previous_print;
    previous_print << previous_symbol.Value()
                          .file_origin->GetTextStructure()
                          ->GetRangeForText(*previous_symbol.Key());

    // TODO(hzeller): output in some structured form easy to use downstream.
    diagnostics_.push_back(absl::AlreadyExistsError(absl::StrCat(
        source_->ReferencedPath(), ":", here_print.str(), " Symbol \"", name,
        "\" is already defined in the ", CurrentScopeFullPath(), " scope at ",
        previous_print.str())));
  }

  absl::StatusOr<SymbolTableNode *> LookupOrInjectOutOfLineDefinition(
      const SyntaxTreeNode &qualified_id, SymbolMetaType metatype,
      const SyntaxTreeNode *definition_syntax) {
    // e.g. "function int class_c::func(...); ... endfunction"
    // Use a DependentReference object to establish a self-reference.
    CaptureDependentReference capture(this);
    Descend(qualified_id);

    DependentReferences &ref(capture.Ref());
    // Expecting only two-level reference "outer::inner".
    CHECK_EQ(ABSL_DIE_IF_NULL(ref.components)->Children().size(), 1);

    // Must resolve base, instead of deferring to resolve phase.
    // Do not inject the outer_scope (class name) into the current scope.
    // Reject injections into non-classes.
    const auto outer_scope_or_status =
        ref.ResolveOnlyBaseLocally(current_scope_);
    if (!outer_scope_or_status.ok()) {
      return outer_scope_or_status.status();
    }
    SymbolTableNode *outer_scope = ABSL_DIE_IF_NULL(*outer_scope_or_status);

    // Lookup inner symbol in outer_scope, but also allow injection of the
    // inner symbol name into the outer_scope (with diagnostic).
    ReferenceComponent &inner_ref = ref.components->Children().front().Value();
    const std::string_view inner_key = inner_ref.identifier;

    const auto p = outer_scope->TryEmplace(
        inner_key, SymbolInfo{metatype, source_, definition_syntax});
    SymbolTableNode *inner_symbol = &p.first->second;
    if (p.second) {
      // If injection succeeded, then the outer_scope did not already contain a
      // forward declaration of the inner symbol to be defined.
      // Diagnose this non-fatally, but continue.
      diagnostics_.push_back(
          DiagnoseMemberSymbolResolutionFailure(inner_key, *outer_scope));
    } else {
      // Use pre-existing symbol table entry created from the prototype.
      // Check that out-of-line and prototype symbol metatypes match.
      const SymbolMetaType original_metatype = inner_symbol->Value().metatype;
      if (original_metatype != metatype) {
        return absl::AlreadyExistsError(
            absl::StrCat(SymbolMetaTypeAsString(original_metatype), " ",
                         ContextFullPath(*inner_symbol),
                         " cannot be redefined out-of-line as a ",
                         SymbolMetaTypeAsString(metatype)));
      }
    }
    auto &info = inner_symbol->Value();
    if (info.out_of_line_definition) info.has_conflicting_declaration = true;
    info.out_of_line_definition = definition_syntax;
    // Resolve this self-reference immediately.
    inner_ref.resolved_symbol = inner_symbol;
    return inner_symbol;  // mutable for purpose of constructing definition
  }

  void DescendThroughOutOfLineDefinition(const SyntaxTreeNode &qualified_id,
                                         SymbolMetaType type,
                                         const SyntaxTreeNode *decl_syntax) {
    const auto inner_symbol_or_status =
        LookupOrInjectOutOfLineDefinition(qualified_id, type, decl_syntax);
    // Change the current scope (which was set up on the stack by
    // kFunctionDeclaration or kTaskDeclaration) for the rest of the
    // definition.
    if (inner_symbol_or_status.ok()) {
      current_scope_ = *inner_symbol_or_status;
      Descend(qualified_id);
    } else {
      // On failure, skip the entire definition because there is no place
      // to add its local symbols.
      diagnostics_.push_back(inner_symbol_or_status.status());
    }
  }

  void HandleQualifiedId(const SyntaxTreeNode &qualified_id) {
    switch (static_cast<NodeEnum>(Context().top().Tag().tag)) {
      case NodeEnum::kFunctionHeader: {
        const SyntaxTreeNode *decl_syntax =
            Context().NearestParentMatching([](const SyntaxTreeNode &node) {
              return node.MatchesTagAnyOf({NodeEnum::kFunctionDeclaration,
                                           NodeEnum::kFunctionPrototype});
            });
        DescendThroughOutOfLineDefinition(qualified_id,
                                          SymbolMetaType::kFunction,
                                          ABSL_DIE_IF_NULL(decl_syntax));
        break;
      }
      case NodeEnum::kTaskHeader: {
        const SyntaxTreeNode *decl_syntax =
            Context().NearestParentMatching([](const SyntaxTreeNode &node) {
              return node.MatchesTagAnyOf(
                  {NodeEnum::kTaskDeclaration, NodeEnum::kTaskPrototype});
            });
        DescendThroughOutOfLineDefinition(qualified_id, SymbolMetaType::kTask,
                                          ABSL_DIE_IF_NULL(decl_syntax));
        break;
      }
      default:
        // Treat this as a reference, not an out-of-line definition.
        Descend(qualified_id);
        break;
    }
  }

  void EnterIncludeFile(const SyntaxTreeNode &preprocessor_include) {
    const SyntaxTreeLeaf *included_filename =
        GetFileFromPreprocessorInclude(preprocessor_include);
    if (included_filename == nullptr) return;

    const std::string_view filename_text = included_filename->get().text();

    // Remove the include delimiters.
    const std::string_view filename_unquoted =
        filename_text.substr(1, filename_text.size() - 2);
    VLOG(3) << "got: `include \"" << filename_unquoted << "\"";

    // Opening included file requires a VerilogProject.
    // Open this file (could be first time, or previously opened).
    VerilogProject *project = symbol_table_->project_;
    if (project == nullptr) return;  // Without project, ignore.

    const auto status_or_file = project->OpenIncludedFile(
        filename_unquoted, filename_text.front() == '<');
    if (!status_or_file.ok()) {
      diagnostics_.push_back(status_or_file.status());
      // Errors can be retrieved later.
      return;
    }

    VerilogSourceFile *const included_file = *status_or_file;
    if (included_file == nullptr) return;
    VLOG(3) << "opened include file: " << included_file->ResolvedPath();

    const auto parse_status = included_file->Parse();
    if (!parse_status.ok()) {
      diagnostics_.push_back(parse_status);
      // For now, don't bother attempting to parse a partial syntax tree.
      // This would be best handled in the future with actual preprocessing.
      return;
    }

    if (std::find(active_include_files_.begin(), active_include_files_.end(),
                  included_file) != active_include_files_.end()) {
      return;
    }

    if (current_scope_ == &symbol_table_->MutableRoot()) {
      // The syntax is shared, but each includer gives the declarations a
      // different position in its compilation unit.
      auto &sources = current_scope_->Value().compilation_unit_sources;
      const auto &text = *included_file->GetTextStructure();
      auto [source, inserted] = sources.try_emplace(
          text.Contents().data(),
          SymbolInfo::CompilationUnitSource{included_file, {}});
      const auto includer = source_->GetTextStructure()->Contents();
      source->second.include_sites.push_back(
          {includer.data(),
           static_cast<size_t>(filename_text.data() - includer.data())});
      if (!inserted) return;
    }

    active_include_files_.push_back(included_file);
    const ValueSaver<const VerilogSourceFile *> includer(&source_,
                                                         included_file);
    const ValueSaver<TokenInfo::Context> save_context_text(&token_context_,
                                                           MakeTokenContext());
    included_file->GetTextStructure()->SyntaxTree()->Accept(this);
    active_include_files_.pop_back();
  }

  std::string CurrentScopeFullPath() const {
    return ContextFullPath(*current_scope_);
  }

  verible::TokenWithContext VerboseToken(const TokenInfo &token) const {
    return verible::TokenWithContext{token, token_context_};
  }

  TokenInfo::Context MakeTokenContext() const {
    return TokenInfo::Context(
        source_->GetTextStructure()->Contents(),
        [](std::ostream &stream, int e) { stream << verilog_symbol_name(e); });
  }

 private:  // data
  // Points to the source file that is the origin of symbols.
  // This changes when opening preprocess-included files.
  // TODO(fangism): maintain a vector/stack of these for richer diagnostics
  const VerilogSourceFile *source_;
  std::vector<const VerilogSourceFile *> active_include_files_;

  // For human-readable debugging.
  // This should be constructed using MakeTokenContext(), after setting
  // 'source_'.
  TokenInfo::Context token_context_;

  // The symbol table to build, never nullptr.
  SymbolTable *const symbol_table_;

  // The remaining fields are mutable state:

  // This is the current scope where encountered definitions register their
  // symbols, never nullptr.
  // There is no need to maintain a stack because SymbolTableNodes already link
  // to their parents.
  SymbolTableNode *current_scope_;

  // Stack of references.
  // A stack is needed to support nested type references like "A#(B(#(C)))",
  // and nested expressions like "f(g(h))"
  std::stack<DependentReferences> reference_builders_;

  // Bins belong to a point or cross, while sampled expressions remain in
  // the enclosing covergroup's lexical scope.
  SymbolTableNode *coverage_item_ = nullptr;

  // When creating branched references, like with instances' named ports,
  // set this to the nearest branch point.
  // This will signal to the reference builder that parallel children
  // are to be added, as opposed to deeper descendants.
  ReferenceComponentNode *reference_branch_point_ = nullptr;

  const SymbolTableNode *pattern_declaration_ = nullptr;
  const ReferenceComponent *pattern_receiver_ = nullptr;

  // For a data/instance/variable declaration statement, this is the declared
  // type (could be primitive or named-user-defined).
  // For functions, this is the return type.
  // For constructors, this is the class type.
  // Set this type before traversing declared instances and variables to capture
  // the type of the declaration.  Unset this to prevent type capture.
  // Such declarations cannot nest, so a stack is not needed.
  DeclarationTypeInfo *declaration_type_info_ = nullptr;

  // Update to either "::" or '.'.
  const TokenInfo *last_hierarchy_operator_ = nullptr;

  // Collection of findings that might be considered compiler/tool errors in a
  // real toolchain.  For example: attempt to redefine symbol.
  std::vector<absl::Status> diagnostics_;
};

void ReferenceComponent::VerifySymbolTableRoot(
    const SymbolTableNode *root) const {
  if (resolved_symbol != nullptr) {
    CHECK_EQ(resolved_symbol->Root(), root)
        << "Resolved symbols must point to a node in the same SymbolTable.";
  }
}

absl::Status ReferenceComponent::MatchesMetatype(
    SymbolMetaType found_metatype) const {
  switch (required_metatype) {
    case SymbolMetaType::kUnspecified:
      return absl::OkStatus();
    case SymbolMetaType::kCallable:
      if (found_metatype == SymbolMetaType::kFunction ||
          found_metatype == SymbolMetaType::kTask ||
          found_metatype == SymbolMetaType::kProperty ||
          found_metatype == SymbolMetaType::kSequence) {
        return absl::OkStatus();
      }
      break;
    case SymbolMetaType::kClass:
      if (found_metatype == SymbolMetaType::kClass ||
          found_metatype == SymbolMetaType::kTypeAlias) {
        // Where a class is expected, a typedef could be accepted.
        return absl::OkStatus();
      }
      break;
    default:
      if (required_metatype == found_metatype) return absl::OkStatus();
      break;
  }
  // Otherwise, mismatched metatype.
  return absl::InvalidArgumentError(
      absl::StrCat("Expecting reference \"", identifier, "\" to resolve to a ",
                   SymbolMetaTypeAsString(required_metatype), ", but found a ",
                   SymbolMetaTypeAsString(found_metatype), "."));
}

absl::Status ReferenceComponent::ResolveSymbol(
    const SymbolTableNode &resolved) {
  // Verify metatype match.
  if (auto metatype_match_status = MatchesMetatype(resolved.Value().metatype);
      !metatype_match_status.ok()) {
    VLOG(2) << metatype_match_status.message();
    return metatype_match_status;
  }

  VLOG(2) << "  resolved: " << ContextFullPath(resolved);
  resolved_symbol = &resolved;
  return absl::OkStatus();
}

const ReferenceComponentNode *DependentReferences::LastLeaf() const {
  if (components == nullptr) return nullptr;
  const ReferenceComponentNode *node = components.get();
  while (!is_leaf(*node)) node = &node->Children().front();
  return node;
}

// RefType can be ReferenceComponentNode or const ReferenceComponentNode.
template <typename RefType>
static RefType *ReferenceLastTypeComponent(RefType *node) {
  // This references a type that may be nested and have name parameters.
  // From A#(.B())::C#(.D()), we want C as the desired type component.
  while (!is_leaf(*node)) {
    // There should be at most one non-parameter at each branch point,
    // so stop at the first one found.
    // In the above example, this would find "C" among {"B", "C"} inside "A".
    auto &branches(node->Children());
    const auto found = std::find_if(
        branches.begin(), branches.end(), [](const ReferenceComponentNode &n) {
          return n.Value().required_metatype != SymbolMetaType::kParameter;
        });
    // If there are only parameters referenced, then this code is the last
    // component we want.
    if (found == branches.end()) return node;
    // Otherwise, continue searching along the non-parameter branch.
    node = &*found;
  }
  return node;
}

const ReferenceComponentNode *DependentReferences::LastTypeComponent() const {
  // This references a type that may be nested and have name parameters.
  // From A#(.B())::C#(.D()), we want C as the desired type component.
  if (components == nullptr) return nullptr;
  const ReferenceComponentNode *node = components.get();
  return ReferenceLastTypeComponent(node);
}

ReferenceComponentNode *DependentReferences::LastTypeComponent() {
  if (components == nullptr) return nullptr;
  ReferenceComponentNode *node = components.get();
  return ReferenceLastTypeComponent(node);
}

ReferenceComponentNode *DependentReferences::PushReferenceComponent(
    const ReferenceComponent &component) {
  VLOG(3) << __FUNCTION__ << ", id: " << component.identifier;
  ReferenceComponentNode *new_child;
  if (Empty()) {
    components = std::make_unique<ReferenceComponentNode>(component);  // copy
    new_child = components.get();
  } else {
    // Find the last node from which references can be grown.
    // Exclude type named parameters.
    ReferenceComponentNode *node = LastTypeComponent();
    new_child = CheckedNewChildReferenceNode(node, component);
  }
  VLOG(3) << "end of " << __FUNCTION__ << ":\n" << *this;
  return new_child;
}

void DependentReferences::VerifySymbolTableRoot(
    const SymbolTableNode *root) const {
  if (components != nullptr) {
    ApplyPreOrder(*components, [=](const ReferenceComponent &component) {
      component.VerifySymbolTableRoot(root);
    });
  }
}

std::ostream &operator<<(std::ostream &stream,
                         const DependentReferences &dep_refs) {
  if (dep_refs.components == nullptr) return stream << "(empty-ref)";
  return stream << *dep_refs.components;
}

static const SymbolTableNode *LookupTypePath(const ReferenceComponentNode &type,
                                             const SymbolTableNode &context);

static bool IsAmbiguous(const SymbolTableNode &symbol) {
  for (const auto *scope = &symbol; scope; scope = scope->Parent()) {
    if (scope->Value().has_conflicting_declaration) return true;
  }
  return false;
}

// Follow type aliases through canonical type.
static const SymbolTableNode *CanonicalizeTypeForMemberLookup(
    const SymbolTableNode &context, bool require_unique = false) {
  VLOG(2) << __FUNCTION__;
  const SymbolTableNode *current_context = &context;
  std::set<const SymbolTableNode *> visited;
  while (current_context != nullptr) {
    if (require_unique && IsAmbiguous(*current_context)) return nullptr;
    if (current_context->Value().metatype != SymbolMetaType::kTypeAlias) {
      return current_context;
    }
    if (!visited.insert(current_context).second) return nullptr;
    current_context = LookupDeclaredType(*current_context);
  }
  return nullptr;
}

static const SymbolTableNode *FindEnclosingMember(const SymbolTableNode &scope,
                                                  std::string_view name) {
  const auto *enclosing_scope = ABSL_DIE_IF_NULL(scope.Parent());
  const auto member = enclosing_scope->Find(name);
  return member == enclosing_scope->end() ? nullptr : &member->second;
}

const SymbolTableNode *LookupBaseClass(const SymbolTableNode &scope) {
  const auto *type = scope.Value().parent_type.user_defined_type;
  if (type == nullptr || scope.Parent() == nullptr) return nullptr;
  // On-demand resolution can reenter inherited lookup through a malformed
  // qualified base, such as a class extending a missing member of itself.
  struct BaseLookup {
    const SymbolTableNode *scope;
    const BaseLookup *parent;
  };
  static thread_local const BaseLookup *active_lookup = nullptr;
  for (const auto *active = active_lookup; active; active = active->parent) {
    if (active->scope == &scope) return nullptr;
  }
  const BaseLookup lookup{&scope, active_lookup};
  const ValueSaver<const BaseLookup *> restore(&active_lookup, &lookup);
  const auto *base = LookupTypePath(*type, *scope.Parent());
  return base ? CanonicalizeTypeForMemberLookup(*base) : nullptr;
}

static const SymbolTableNode *EnclosingClass(const SymbolTableNode &context) {
  for (const auto *scope = &context; scope; scope = scope->Parent()) {
    if (scope->Value().metatype == SymbolMetaType::kClass) return scope;
  }
  return nullptr;
}

static const SymbolTableNode *GetCoverageItems(const SymbolTableNode &group) {
  if (group.Value().metatype != SymbolMetaType::kCovergroup) return nullptr;
  const auto items = group.Find(kCoverageItems);
  return items == group.end() ? nullptr : &items->second;
}

static const SymbolTableNode *LookupCrossCoverpoint(
    const SymbolTableNode &scope, const ReferenceComponent &ref) {
  if (!ref.is_cover_cross_item) return nullptr;
  const auto *items = GetCoverageItems(scope);
  if (items == nullptr) return nullptr;
  const auto item = items->Find(ref.identifier);
  if (item == items->end()) return nullptr;
  const auto *origin = verible::MaybeNode(item->second.Value().syntax_origin);
  return origin && origin->MatchesTag(NodeEnum::kCoverPoint) ? &item->second
                                                             : nullptr;
}

// Search the scope, its forwarded members, and any base class scopes.
static const SymbolTableNode *LookupSymbolThroughInheritedScopes(
    const SymbolTableNode &context, std::string_view symbol) {
  std::set<const SymbolTableNode *> visited;
  for (const auto *current_context = &context;
       current_context && visited.insert(current_context).second;
       current_context = LookupBaseClass(*current_context)) {
    const auto &forwarded = current_context->Value().forwarded_members;
    if (const auto entry = forwarded.find(symbol); entry != forwarded.end()) {
      const auto *member = FindEnclosingMember(*current_context, symbol);
      if (member != nullptr &&
          entry->second->MatchesMetatype(member->Value().metatype).ok()) {
        return member;
      }
    }
    // Look directly in current scope.
    const auto found = current_context->Find(symbol);
    if (found != current_context->end()) {
      return &found->second;
    }
  }
  return nullptr;  // resolution failed
}

// Resolve one name through package imports and exports. Re-export lookup
// uses the completed symbol table rather than the order references are bound.
// An offset path follows the nested include sites from the compilation unit
// to the original token. Paths in a shared unit compare in expansion order.
using CompilationUnitPosition = std::pair<const char *, std::vector<size_t>>;

static std::vector<CompilationUnitPosition> GetCompilationUnitPositions(
    const SymbolInfo &root, std::string_view token) {
  const auto &sources = root.compilation_unit_sources;
  auto source = sources.upper_bound(token.data());
  if (source == sources.begin()) return {};
  --source;
  if (!source->second.file->GetTextStructure()->ContainsText(token)) return {};

  std::vector<CompilationUnitPosition> positions;
  std::vector<size_t> offsets;
  const auto collect = [&](const auto &visit, const char *buffer,
                           size_t offset) -> void {
    offsets.push_back(offset);
    positions.emplace_back(
        buffer, std::vector<size_t>(offsets.rbegin(), offsets.rend()));
    for (const auto &site : sources.at(buffer).include_sites) {
      visit(visit, site.includer_buffer, site.offset);
    }
    offsets.pop_back();
  };
  collect(collect, source->first, token.data() - source->first);
  return positions;
}

static bool IsVisibleThroughInclude(const SymbolInfo &root,
                                    std::string_view declaration,
                                    std::string_view use,
                                    bool allow_forward_reference = false) {
  const auto declarations = GetCompilationUnitPositions(root, declaration);
  if (declarations.empty()) return false;
  const auto uses = GetCompilationUnitPositions(root, use);
  for (const auto &[unit, declaration_offsets] : declarations) {
    for (const auto &[use_unit, use_offsets] : uses) {
      if (unit == use_unit &&
          (allow_forward_reference || declaration_offsets < use_offsets)) {
        return true;
      }
    }
  }
  return false;
}

class PackageLookup {
 public:
  explicit PackageLookup(std::string_view name) : name_(name) {}

  absl::StatusOr<const SymbolTableNode *> FindMember(
      const SymbolTableNode &package) {
    const auto member = package.Find(name_);
    if (member != package.end()) return &member->second;
    if (package.Value().package_exports.empty()) return nullptr;

    // Incomplete source can contain cycles. Skip a cyclic path while still
    // looking for a declaration along other import paths.
    if (std::find(active_packages_.begin(), active_packages_.end(), &package) !=
        active_packages_.end()) {
      encountered_cycle_ = true;
      return nullptr;
    }
    const auto cached = reexports_.find(&package);
    if (cached != reexports_.end()) return cached->second;

    active_packages_.push_back(&package);
    const auto result = FindReexport(package);
    active_packages_.pop_back();
    // A lookup affected by a cycle can depend on the active path.
    if (!encountered_cycle_) reexports_.emplace(&package, result);
    return result;
  }

  absl::StatusOr<const SymbolTableNode *> FindImportedName(
      const SymbolTableNode &scope, std::string_view use = {}) {
    auto explicit_import = FindImports(scope, false, {}, use);
    if (!explicit_import.ok() || *explicit_import != nullptr) {
      return explicit_import;
    }
    return FindImports(scope, true, {}, use);
  }

  bool HasUseDependentExport(const SymbolTableNode &package,
                             const SymbolTableNode *target) {
    if (std::none_of(package.Value().package_exports.begin(),
                     package.Value().package_exports.end(),
                     [](const auto &item) { return item.name == "*"; })) {
      return false;
    }
    const auto explicit_import = FindImports(package, false);
    if (!explicit_import.ok() || *explicit_import != nullptr) return false;
    const auto exported = FindMember(package);
    return exported.ok() && *exported == target;
  }

  // IEEE 1800-2017 23.3.2.4. Only a prior unqualified use can turn a
  // wildcard candidate into an imported name for a subsequent .*.
  absl::StatusOr<const SymbolTableNode *> FindImplicitImport(
      const SymbolTableNode &scope, std::string_view use) {
    const auto named = FindImports(scope, false, {}, use);
    if (!named.ok() || *named) return named;
    if (!HasUnqualifiedUse(scope, use)) return nullptr;
    return FindImports(scope, true, {}, use);
  }

  absl::StatusOr<const SymbolTableNode *> FindNamedExport(
      const SymbolTableNode &scope, std::string_view source) {
    if (scope.Find(name_) != scope.end()) return nullptr;
    auto imported = FindImports(scope, false);
    if (!imported.ok() || *imported == nullptr) return imported;
    return FindImports(scope, false, source);
  }

 private:
  bool IsNamedImport(const ReferenceComponentNode &import,
                     const SymbolInfo &scope) const {
    if (!import.Children().empty()) {
      return import.Children().front().Value().identifier == name_;
    }
    // A named export makes an eligible wildcard import explicit.
    return std::any_of(scope.package_exports.begin(),
                       scope.package_exports.end(), [&](const auto &item) {
                         return item.name == name_ &&
                                item.package == import.Value().identifier;
                       });
  }

  absl::StatusOr<const SymbolTableNode *> FindImports(
      const SymbolTableNode &scope, bool wildcard, std::string_view source = {},
      std::string_view use = {}) {
    const auto &imports = scope.Value().package_imports;
    if (imports.empty()) return nullptr;
    const SymbolTableNode &root = *scope.Root();
    const SymbolTableNode *candidate = nullptr;
    for (const auto *import : imports) {
      if (!use.empty()) {
        const auto *file = import->Value().import_source;
        const auto *text = file ? file->GetTextStructure() : nullptr;
        if (text) {
          if (text->ContainsText(use)) {
            if (text->ContainsText(import->Value().identifier) &&
                import->Value().identifier.data() >= use.data()) {
              continue;
            }
          } else if (scope.Value().metatype == SymbolMetaType::kRoot &&
                     !IsVisibleThroughInclude(
                         scope.Value(), import->Value().identifier, use)) {
            continue;
          }
        }
      }
      const bool matches = wildcard ? import->Children().empty()
                                    : IsNamedImport(*import, scope.Value());
      if (!matches) continue;
      const auto package_name = import->Value().identifier;
      if (!source.empty() && package_name != source) continue;

      const auto package = root.Find(package_name);
      if (package == root.end() ||
          package->second.Value().metatype != SymbolMetaType::kPackage) {
        continue;
      }
      auto member = FindMember(package->second);
      if (!member.ok()) return member;
      if (*member == nullptr) continue;
      if (candidate != nullptr && candidate != *member) {
        return absl::InvalidArgumentError(
            absl::StrCat("Ambiguous imported symbol \"", name_,
                         "\" in context ", ContextFullPath(scope), "."));
      }
      candidate = *member;
    }
    return candidate;
  }

  absl::StatusOr<const SymbolTableNode *> FindReexport(
      const SymbolTableNode &package) {
    const auto &exports = package.Value().package_exports;
    bool has_wildcard_export = false;
    for (const auto &item : exports) {
      if (item.name == "*") has_wildcard_export = true;
      if (item.name != name_) continue;
      const auto named = FindNamedExport(package, item.package);
      if (!named.ok() || *named != nullptr) return named;
    }
    if (!has_wildcard_export) return nullptr;

    auto explicit_import = FindImports(package, false);
    if (!explicit_import.ok()) return explicit_import;
    const bool wildcard = *explicit_import == nullptr;
    // A wildcard export exposes only names actually imported into this
    // package. An unused wildcard candidate stays private.
    if (wildcard && !HasUnqualifiedUse(package)) return nullptr;
    auto selected = wildcard ? FindImports(package, true) : explicit_import;
    if (!selected.ok() || *selected == nullptr) return selected;
    for (const auto &item : exports) {
      if (item.name != "*") continue;
      if (item.package == "*") return selected;
      const auto imported = FindImports(package, wildcard, item.package);
      if (!imported.ok() || *imported == *selected) return imported;
    }
    return nullptr;
  }

  bool HasUnqualifiedUse(const SymbolTableNode &scope,
                         std::string_view before = {}) {
    for (const auto &ref : scope.Value().local_references_to_bind) {
      if (ref.Empty()) continue;
      const auto &component = ref.components->Value();
      if (component.ref_type != ReferenceType::kUnqualified ||
          component.identifier != name_)
        continue;
      if (before.empty()) return true;
      const auto *file = scope.Value().file_origin;
      const auto *text = file ? file->GetTextStructure() : nullptr;
      if (!text || !text->ContainsText(before) ||
          !text->ContainsText(component.identifier) ||
          component.identifier.data() >= before.data())
        continue;
      // An earlier use can precede the import or refer to an outer declaration.
      const auto prior = FindImports(scope, true, {}, component.identifier);
      if (!prior.ok() || (*prior && *prior == component.resolved_symbol)) {
        return true;
      }
    }
    for (const auto &[name, child] : scope) {
      if (LookupSymbolThroughInheritedScopes(child, name_) != nullptr) {
        continue;
      }
      const auto imported = FindImportedName(child);
      if (imported.ok() && *imported == nullptr &&
          HasUnqualifiedUse(child, before)) {
        return true;
      }
    }
    return false;
  }

  const std::string_view name_;
  std::vector<const SymbolTableNode *> active_packages_;
  std::map<const SymbolTableNode *, absl::StatusOr<const SymbolTableNode *>>
      reexports_;
  bool encountered_cycle_ = false;
};

// Use the token's source buffer for ordering. Includes and out-of-line
// definitions can contribute declarations whose source cannot be ordered by
// comparing offsets in this buffer.
static bool DeclaredBeforeUse(const SymbolTableNode &declaration,
                              const SymbolTableNode &scope,
                              std::string_view use) {
  if (use.empty()) return true;
  const auto &info = declaration.Value();
  const auto *source = info.file_origin;
  if (!source || !source->GetTextStructure()) return true;
  const bool same_file = source->GetTextStructure()->ContainsText(use);
  switch (scope.Value().metatype) {
    case SymbolMetaType::kRoot:
      // Design units and packages are indexed project-wide. Ordinary $unit
      // symbols belong to their source compilation unit.
      if (info.metatype == SymbolMetaType::kModule ||
          info.metatype == SymbolMetaType::kInterface ||
          info.metatype == SymbolMetaType::kPackage) {
        return true;
      }
      // Keep forward references in the compilation unit for callable
      // declarations and class types.
      {
        const bool allow_forward_reference =
            info.metatype == SymbolMetaType::kFunction ||
            info.metatype == SymbolMetaType::kTask ||
            info.metatype == SymbolMetaType::kClass;
        if (!same_file) {
          return IsVisibleThroughInclude(scope.Value(), *declaration.Key(), use,
                                         allow_forward_reference);
        }
        if (allow_forward_reference) return true;
      }
      break;
    case SymbolMetaType::kProceduralBlock:
    case SymbolMetaType::kLoopScope:
    case SymbolMetaType::kFunction:
    case SymbolMetaType::kTask:
      if (!same_file || &scope != declaration.Parent()) return true;
      break;
    default:
      return true;
  }
  const auto name = *declaration.Key();
  return !source->GetTextStructure()->ContainsText(name) ||
         name.data() < use.data();
}

absl::StatusOr<const SymbolTableNode *> LookupImplicitPortSymbol(
    const SymbolTableNode &context, std::string_view name,
    std::string_view use_location, bool wildcard) {
  if (!wildcard) return LookupSymbolUpwards(context, name, use_location);
  PackageLookup lookup(name);
  for (auto *scope = &context; scope; scope = scope->Parent()) {
    if (const auto *found = LookupSymbolThroughInheritedScopes(*scope, name);
        found && DeclaredBeforeUse(*found, *scope, use_location)) {
      return found;
    }
    const auto imported = lookup.FindImplicitImport(*scope, use_location);
    if (!imported.ok() || *imported) return imported;
  }
  return nullptr;
}

absl::StatusOr<const SymbolTableNode *> LookupImportedSymbol(
    const SymbolTableNode &scope, std::string_view name) {
  return PackageLookup(name).FindImportedName(scope);
}

// Search up-scope, stopping at the first visible declaration.
static absl::StatusOr<const SymbolTableNode *> LookupSymbolUpwards(
    const SymbolTableNode &context, std::string_view symbol,
    std::string_view use) {
  PackageLookup package_lookup(symbol);
  for (const auto *scope = &context; scope; scope = scope->Parent()) {
    const auto *found = LookupSymbolThroughInheritedScopes(*scope, symbol);
    if (found && DeclaredBeforeUse(*found, *scope, use)) {
      // An inaccessible declaration still hides names in enclosing scopes.
      return IsClassMemberVisible(*found, context) ? found : nullptr;
    }
    const auto imported = package_lookup.FindImportedName(*scope, use);
    if (!imported.ok() || *imported != nullptr) return imported;
  }
  return nullptr;
}

std::string_view GetPackageQualifier(const ReferenceComponent &reference,
                                     const SymbolTableNode &context) {
  const auto *target = reference.resolved_symbol;
  if (reference.ref_type != ReferenceType::kUnqualified || target == nullptr ||
      target->Key() == nullptr || *target->Key() != reference.identifier) {
    return {};
  }

  // The visible aliases of enum constants are already direct package members.
  // Class members and other nested declarations need their own qualifiers.
  const auto *package = target->Parent();
  if (package == nullptr ||
      package->Value().metatype != SymbolMetaType::kPackage) {
    return {};
  }

  for (const auto *scope = &context; scope != nullptr;
       scope = scope->Parent()) {
    if (scope == package) return {};
    if (scope->Value().metatype == SymbolMetaType::kPackage &&
        PackageLookup(reference.identifier)
            .HasUseDependentExport(*scope, target)) {
      return {};
    }
  }

  // A nearer declaration with the package's name can change the meaning of
  // the newly inserted qualifier.
  const auto visible_package = LookupSymbolUpwards(context, *package->Key());
  return visible_package.ok() && *visible_package == package
             ? *package->Key()
             : std::string_view{};
}

const SymbolTableNode *GetEnumConstantDeclaration(
    const SymbolTableNode &alias) {
  const auto &info = alias.Value();
  if (info.metatype != SymbolMetaType::kTypeAlias ||
      info.declared_type.user_defined_type == nullptr) {
    return nullptr;
  }
  const auto *target =
      info.declared_type.user_defined_type->Value().resolved_symbol;
  if (target != nullptr &&
      target->Value().metatype == SymbolMetaType::kEnumConstant &&
      target->Value().syntax_origin == info.syntax_origin) {
    return target;
  }
  return nullptr;
}

static bool IsTypeCompletionCandidate(const SymbolInfo &info) {
  switch (info.metatype) {
    case SymbolMetaType::kTypeAlias:
    case SymbolMetaType::kClass:
    case SymbolMetaType::kEnumType:
    case SymbolMetaType::kStruct:
    case SymbolMetaType::kUnion:
      return true;
    case SymbolMetaType::kParameter:
      return info.is_type_parameter;
    default:
      return false;
  }
}

static bool IsValueCompletionCandidate(const SymbolInfo &info) {
  switch (info.metatype) {
    case SymbolMetaType::kDataNetVariableInstance:
    case SymbolMetaType::kEnumConstant:
    case SymbolMetaType::kFunction:
    case SymbolMetaType::kTask:
    case SymbolMetaType::kGenvar:
    case SymbolMetaType::kProperty:
    case SymbolMetaType::kSequence:
    case SymbolMetaType::kCoverageItem:
      return true;
    case SymbolMetaType::kParameter:
      return !info.is_type_parameter;
    default:
      return false;
  }
}

static bool IsClassScopeMember(const SymbolTableNode &member) {
  const auto &info = member.Value();
  return info.is_static_class_member || IsTypeCompletionCandidate(info) ||
         info.metatype == SymbolMetaType::kParameter ||
         info.metatype == SymbolMetaType::kEnumConstant ||
         GetEnumConstantDeclaration(member) != nullptr;
}

std::vector<MemberCandidate> GetScopeCompletionCandidates(
    const SymbolTableNode &context, const ReferenceComponent &reference,
    const SymbolTableNode *qualifier, std::string_view prefix) {
  const auto *package =
      qualifier && qualifier->Value().metatype == SymbolMetaType::kPackage
          ? qualifier
          : nullptr;
  const auto *qualified_class =
      qualifier && !package
          ? CanonicalizeTypeForMemberLookup(*qualifier, /*require_unique=*/true)
          : nullptr;
  if (qualifier && !package &&
      (!qualified_class ||
       qualified_class->Value().metatype != SymbolMetaType::kClass)) {
    return {};
  }
  std::set<std::string_view> names;
  const auto add_name = [&](std::string_view name) {
    if (!name.starts_with('%') && name.starts_with(prefix)) names.insert(name);
  };
  const auto imported_package = [&](std::string_view name) {
    const auto found = context.Root()->Find(name);
    return found != context.Root()->end() &&
                   found->second.Value().metatype == SymbolMetaType::kPackage
               ? &found->second
               : nullptr;
  };
  std::set<const SymbolTableNode *> visited;
  const auto collect_package_names = [&](const auto &collect,
                                         const SymbolTableNode &scope) -> void {
    if (!visited.insert(&scope).second) return;
    for (const auto &[name, member] : scope) {
      add_name(name);
    }
    for (const auto &item : scope.Value().package_exports) {
      if (item.name != "*") {
        add_name(item.name);
        continue;
      }
      for (const auto *import : scope.Value().package_imports) {
        const auto source = import->Value().identifier;
        if (item.package != "*" && item.package != source) continue;
        if (import->Children().empty()) {
          if (const auto *imported = imported_package(source)) {
            collect(collect, *imported);
          }
        } else {
          add_name(import->Children().front().Value().identifier);
        }
      }
    }
  };
  if (package) {
    if (package->Value().metatype != SymbolMetaType::kPackage ||
        package->Value().has_conflicting_declaration) {
      return {};
    }
    collect_package_names(collect_package_names, *package);
  } else if (qualified_class) {
    for (auto *scope = qualified_class; scope && visited.insert(scope).second;
         scope = LookupBaseClass(*scope)) {
      for (const auto &[name, member] : *scope) add_name(name);
    }
  } else {
    std::set<const SymbolTableNode *> base_classes;
    for (const auto *scope = &context; scope; scope = scope->Parent()) {
      for (auto *base = scope; base && base_classes.insert(base).second;
           base = LookupBaseClass(*base)) {
        for (const auto &[name, member] : *base) add_name(name);
        if (const auto *items = GetCoverageItems(*base)) {
          for (const auto &[name, member] : *items) add_name(name);
        }
        for (const auto &[name, member] : base->Value().forwarded_members) {
          add_name(name);
        }
      }
      for (const auto *import : scope->Value().package_imports) {
        if (import->Children().empty()) {
          if (const auto *imported =
                  imported_package(import->Value().identifier)) {
            collect_package_names(collect_package_names, *imported);
          }
        } else {
          add_name(import->Children().front().Value().identifier);
        }
      }
    }
  }

  std::vector<MemberCandidate> candidates;
  for (const auto name : names) {
    // Resolve each spelling once, applying shadowing and import ambiguity
    // before filtering by syntax. A hidden name cannot reappear as a type.
    const auto resolved =
        package ? PackageLookup(name).FindMember(*package)
        : qualified_class
            ? absl::StatusOr<const SymbolTableNode *>(
                  LookupSymbolThroughInheritedScopes(*qualified_class, name))
            : LookupSymbolUpwards(context, name, reference.identifier);
    if (!resolved.ok() || !*resolved) continue;
    const auto *declaration = *resolved;
    if (declaration->Key()->data() == reference.identifier.data()) continue;
    if (const auto *constant = GetEnumConstantDeclaration(*declaration)) {
      declaration = constant;
    }
    const auto &info = declaration->Value();
    if ((*resolved)->Value().has_conflicting_declaration ||
        info.has_conflicting_declaration ||
        (*resolved)->Parent()->Value().has_conflicting_declaration ||
        !reference.MatchesMetatype(info.metatype).ok()) {
      continue;
    }
    if (qualified_class && (!IsClassMemberVisible(**resolved, context) ||
                            !IsClassScopeMember(**resolved))) {
      continue;
    }
    if (reference.is_type_reference) {
      const bool design_unit = info.metatype == SymbolMetaType::kInterface ||
                               (reference.is_instantiation_type &&
                                info.metatype == SymbolMetaType::kModule);
      if (!IsTypeCompletionCandidate(info) && !design_unit) {
        continue;
      }
    } else if (!qualifier && !IsValueCompletionCandidate(info)) {
      continue;
    }
    candidates.push_back({name, declaration});
  }
  return candidates;
}

std::vector<MemberCandidate> GetNamedAssociationCandidates(
    const ReferenceComponentNode &association) {
  const auto *parent = association.Parent();
  if (!parent || !parent->Value().resolved_symbol) return {};
  const bool port = association.Value().is_named_port;
  const auto *design = parent->Value().resolved_symbol;
  if (port) design = LookupDeclaredType(*design);
  if (!design || design->Value().has_conflicting_declaration) return {};
  const auto design_kind = design->Value().metatype;
  if (design_kind != SymbolMetaType::kModule &&
      design_kind != SymbolMetaType::kInterface &&
      (port || design_kind != SymbolMetaType::kClass)) {
    return {};
  }
  std::set<std::string_view> used;
  for (const auto &sibling : parent->Children()) {
    if (&sibling != &association &&
        (port ? sibling.Value().is_named_port
              : sibling.Value().is_named_parameter)) {
      used.insert(sibling.Value().identifier);
    }
  }
  std::vector<MemberCandidate> candidates;
  for (const auto &[name, member] : *design) {
    const auto &info = member.Value();
    if (info.has_conflicting_declaration || used.contains(name)) continue;
    if (port) {
      if (!info.is_port_identifier && !info.is_ansi_port) continue;
    } else {
      if (info.metatype != SymbolMetaType::kParameter ||
          !info.declaration_syntax) {
        continue;
      }
      const auto *keyword = verible::GetLeftmostLeaf(*info.declaration_syntax);
      if (keyword && keyword->get().token_enum() == TK_localparam) continue;
    }
    candidates.push_back({name, &member});
  }
  return candidates;
}

static absl::Status DiagnoseUnqualifiedSymbolResolutionFailure(
    std::string_view name, const SymbolTableNode &context) {
  return absl::NotFoundError(absl::StrCat("Unable to resolve symbol \"", name,
                                          "\" from context ",
                                          ContextFullPath(context), "."));
}

static void ResolveReferenceComponentNodeLocal(ReferenceComponentNode *node,
                                               const SymbolTableNode &context) {
  ReferenceComponent &component(node->Value());
  VLOG(2) << __FUNCTION__ << ": " << component;
  // If already resolved, skip.
  if (component.resolved_symbol != nullptr) return;  // already bound
  if (component.ref_type == ReferenceType::kPackageImport ||
      component.ref_type == ReferenceType::kPackageExport) {
    return;
  }
  const std::string_view key(component.identifier);
  CHECK(node->Parent() == nullptr);  // is root
  // root node: lookup this symbol from its context upward
  if (component.ref_type == ReferenceType::kEnclosingScopeMember ||
      component.ref_type == ReferenceType::kPatternKey)
    return;
  CHECK_EQ(component.ref_type, ReferenceType::kUnqualified);

  if (const auto *point = LookupCrossCoverpoint(context, component)) {
    component.resolved_symbol = point;
    return;
  }
  if (component.required_metatype == SymbolMetaType::kCoverageItem) return;
  // Only try to resolve using the same scope in which the reference appeared,
  // local, without upward search.
  const auto found = context.Find(key);
  if (found != context.end()) {
    component.resolved_symbol = &found->second;
  }
}

static void ResolveUnqualifiedName(ReferenceComponent *component,
                                   const SymbolTableNode &context,
                                   std::vector<absl::Status> *diagnostics) {
  VLOG(2) << __FUNCTION__ << ": " << component;
  if (const auto *point = LookupCrossCoverpoint(context, *component)) {
    component->resolved_symbol = point;
    return;
  }
  if (component->required_metatype == SymbolMetaType::kCoverageItem) {
    diagnostics->push_back(
        DiagnoseMemberSymbolResolutionFailure(component->identifier, context));
    return;
  }
  const std::string_view key(component->identifier);
  if (key == "this" || key == "super") {
    const auto *scope = EnclosingClass(context);
    if (scope != nullptr && key == "super") scope = LookupBaseClass(*scope);
    if (scope != nullptr) component->resolved_symbol = scope;
    return;
  }
  // Find the first symbol whose name matches, without regard to its metatype.
  const auto resolved = LookupSymbolUpwards(context, key, key);
  if (!resolved.ok()) {
    diagnostics->push_back(resolved.status());
    return;
  }
  if (*resolved == nullptr) {
    diagnostics->emplace_back(
        DiagnoseUnqualifiedSymbolResolutionFailure(key, context));
    return;
  }

  const auto resolve_status = component->ResolveSymbol(**resolved);
  if (!resolve_status.ok()) {
    diagnostics->push_back(resolve_status);
  }
  VLOG(2) << "end of " << __FUNCTION__;
}

// Search this scope directly for a symbol, without any upward/inheritance
// lookups.
static void ResolveImmediateMember(ReferenceComponent *component,
                                   const SymbolTableNode &context,
                                   std::vector<absl::Status> *diagnostics) {
  VLOG(2) << __FUNCTION__ << ": " << component;
  const std::string_view key(component->identifier);
  const auto found = context.Find(key);
  if (found == context.end()) {
    diagnostics->emplace_back(
        DiagnoseMemberSymbolResolutionFailure(key, context));
    return;
  }

  const SymbolTableNode &found_symbol = found->second;
  const auto resolve_status = component->ResolveSymbol(found_symbol);
  if (!resolve_status.ok()) {
    diagnostics->push_back(resolve_status);
  }
  VLOG(2) << "end of " << __FUNCTION__;
}

static absl::StatusOr<const SymbolTableNode *> LookupDirectMember(
    const SymbolTableNode &scope, std::string_view name) {
  if (scope.Value().metatype == SymbolMetaType::kPackage) {
    return PackageLookup(name).FindMember(scope);
  }
  if (scope.Value().metatype == SymbolMetaType::kCovergroup) {
    if (const auto *items = GetCoverageItems(scope)) {
      const auto item = items->Find(name);
      if (item != items->end()) return &item->second;
    }
    return nullptr;
  }
  return LookupSymbolThroughInheritedScopes(scope, name);
}

static bool IsProceduralScope(SymbolMetaType metatype) {
  return metatype == SymbolMetaType::kProceduralBlock ||
         metatype == SymbolMetaType::kTask ||
         metatype == SymbolMetaType::kFunction;
}

// IEEE 1800 Section 6.21. An explicit variable qualifier overrides the
// subroutine or design unit default. Named blocks inherit their default.
static bool HasAutomaticLifetime(const SymbolTableNode &variable) {
  if (const auto lifetime =
          variable.Value().declared_type.has_automatic_lifetime;
      lifetime.has_value()) {
    return *lifetime;
  }
  for (const auto *scope = variable.Parent(); scope; scope = scope->Parent()) {
    const auto *origin = scope->Value().syntax_origin;
    if (origin == nullptr) continue;
    const verible::Symbol *lifetime = nullptr;
    switch (scope->Value().metatype) {
      case SymbolMetaType::kTask:
        if (origin->Tag().tag == static_cast<int>(NodeEnum::kTaskDeclaration)) {
          lifetime = GetTaskLifetime(*origin);
        }
        break;
      case SymbolMetaType::kFunction:
        if (origin->Tag().tag ==
            static_cast<int>(NodeEnum::kFunctionDeclaration)) {
          lifetime = GetFunctionLifetime(*origin);
        }
        break;
      case SymbolMetaType::kModule:
      case SymbolMetaType::kInterface:
        if (const auto *header = GetModuleHeader(*origin)) {
          return ReadAutomaticLifetime((*header)[1].get()).value_or(false);
        }
        return false;
      case SymbolMetaType::kPackage:
        return ReadAutomaticLifetime(
                   verible::GetSubtreeAsSymbol(
                       *origin, NodeEnum::kPackageDeclaration, 1))
            .value_or(false);
      case SymbolMetaType::kClass:
        return true;
      default:
        break;
    }
    if (const auto automatic = ReadAutomaticLifetime(lifetime);
        automatic.has_value()) {
      return *automatic;
    }
  }
  return false;
}

bool IsHierarchicallyVisible(const SymbolTableNode &scope,
                             const SymbolTableNode &member) {
  return !IsProceduralScope(scope.Value().metatype) ||
         member.Value().metatype != SymbolMetaType::kDataNetVariableInstance ||
         !HasAutomaticLifetime(member);
}

static bool IsClassMemberVisible(const SymbolTableNode &member,
                                 const SymbolTableNode &context) {
  const auto visibility = member.Value().class_visibility;
  if (visibility == ClassMemberVisibility::kPublic) return true;
  const auto *scope = EnclosingClass(context);
  if (scope == member.Parent()) return true;
  if (visibility == ClassMemberVisibility::kLocal) return false;
  std::set<const SymbolTableNode *> visited;
  for (; scope && visited.insert(scope).second;
       scope = LookupBaseClass(*scope)) {
    if (scope == member.Parent()) return true;
  }
  return false;
}

static void ResolveDirectMember(ReferenceComponent *component,
                                const SymbolTableNode &context,
                                std::vector<absl::Status> *diagnostics,
                                const SymbolTableNode *access_context = nullptr,
                                bool class_qualification = false) {
  VLOG(2) << __FUNCTION__ << ": " << component;

  // Canonicalize context if it an alias.
  const SymbolTableNode *canonical_context =
      CanonicalizeTypeForMemberLookup(context);
  if (canonical_context == nullptr) {
    // TODO: diagnostic could be improved by following each typedef indirection.
    diagnostics->push_back(absl::InvalidArgumentError(
        absl::StrCat("Canonical type of ", ContextFullPath(context),
                     " does not have any members.")));
    return;
  }

  const std::string_view key(component->identifier);
  const auto found = LookupDirectMember(*canonical_context, key);
  if (!found.ok()) {
    diagnostics->push_back(found.status());
    return;
  }
  if (*found == nullptr) {
    diagnostics->emplace_back(
        DiagnoseMemberSymbolResolutionFailure(key, *canonical_context));
    return;
  }
  if (access_context && !IsHierarchicallyVisible(*canonical_context, **found)) {
    diagnostics->push_back(absl::InvalidArgumentError(
        absl::StrCat("Cannot reference automatic variable \"", key,
                     "\" through hierarchical scope ",
                     ContextFullPath(*canonical_context), ".")));
    return;
  }
  if (access_context && !IsClassMemberVisible(**found, *access_context)) {
    diagnostics->push_back(absl::InvalidArgumentError(
        absl::StrCat("Cannot access class member ", ContextFullPath(**found),
                     " from ", ContextFullPath(*access_context), ".")));
    return;
  }

  const auto resolve_status = component->ResolveSymbol(**found);
  if (!resolve_status.ok()) {
    diagnostics->push_back(resolve_status);
  }
  VLOG(2) << "end of " << __FUNCTION__;
}

// The interface declaration may be in a scope that has not been visited by
// the resolver yet, as with a port or instance reached through another scope.
static const SymbolTableNode *LookupInterfaceType(
    const ReferenceComponentNode &type, const SymbolTableNode &declaration) {
  const auto *base = type.Parent() != nullptr ? type.Parent() : &type;
  if (base->Parent() != nullptr ||
      base->Value().ref_type != ReferenceType::kUnqualified ||
      declaration.Parent() == nullptr) {
    return nullptr;
  }
  const auto interface =
      LookupSymbolUpwards(*declaration.Parent(), base->Value().identifier);
  if (!interface.ok() || *interface == nullptr ||
      (*interface)->Value().metatype != SymbolMetaType::kInterface) {
    return nullptr;
  }
  if (base == &type) return *interface;

  const auto member = (*interface)->Find(type.Value().identifier);
  if (member == (*interface)->end() ||
      member->second.Value().metatype != SymbolMetaType::kModport) {
    return nullptr;
  }
  return &member->second;
}

// A chain can reach a declaration before its type reference is visited. Use
// the declaration's lexical scope to resolve the type path in that case.
static const SymbolTableNode *LookupTypePath(const ReferenceComponentNode &type,
                                             const SymbolTableNode &context) {
  const auto &component = type.Value();
  if (component.resolved_symbol != nullptr) return component.resolved_symbol;

  const SymbolTableNode *target = nullptr;
  if (type.Parent() == nullptr) {
    if (component.ref_type != ReferenceType::kUnqualified) return nullptr;
    const auto found = LookupSymbolUpwards(context, component.identifier);
    if (found.ok()) target = *found;
  } else if (component.ref_type == ReferenceType::kDirectMember) {
    if (const auto *parent = LookupTypePath(*type.Parent(), context)) {
      const auto found = LookupDirectMember(*parent, component.identifier);
      if (found.ok()) target = *found;
    }
  }
  if (target && component.MatchesMetatype(target->Value().metatype).ok()) {
    return target;
  }
  return nullptr;
}

const SymbolTableNode *LookupDeclaredType(const SymbolTableNode &node) {
  const auto *ref = node.Value().declared_type.user_defined_type;
  if (ref == nullptr || node.Parent() == nullptr) return nullptr;
  if (ref->Value().resolved_symbol != nullptr)
    return ref->Value().resolved_symbol;
  if (ref->Value().ref_type == ReferenceType::kMemberOfTypeOfParent) {
    return LookupInterfaceType(*ref, node);
  }
  return LookupTypePath(*ref, *node.Parent());
}

static bool UsesFunctionResult(const ReferenceComponent &ref,
                               const SymbolTableNode &context) {
  if (ref.is_call) return true;
  if (ref.ref_type != ReferenceType::kUnqualified) return false;
  for (const auto *scope = &context; scope; scope = scope->Parent()) {
    if (scope == ref.resolved_symbol) return true;
  }
  return false;
}

static bool IsEmbeddedCovergroup(const SymbolTableNode &group) {
  return group.Parent() &&
         group.Parent()->Value().metatype == SymbolMetaType::kClass;
}

// Hierarchical scopes and primitive types are handled separately. A data
// aggregate exposes fields only when subscripts select exactly one element.
static bool SelectsAggregateMemberScope(const SymbolTableNode &receiver,
                                        size_t subscripts) {
  size_t dimensions = 0;
  std::set<const SymbolTableNode *> visited;
  for (const auto *type = &receiver; type && visited.insert(type).second;
       type = LookupDeclaredType(*type)) {
    const auto &info = type->Value().declared_type;
    dimensions +=
        info.packed_dimensions + CountDimensions(info.unpacked_dimensions);
    switch (type->Value().metatype) {
      case SymbolMetaType::kStruct:
      case SymbolMetaType::kUnion:
      case SymbolMetaType::kClass:
      case SymbolMetaType::kEnumType:
        return subscripts == dimensions;
      default:
        break;
    }
  }
  return true;
}

static const SymbolTableNode *GetMemberScope(const ReferenceComponent &ref,
                                             const SymbolTableNode &context,
                                             bool require_unique = false) {
  const SymbolTableNode &receiver = *ref.resolved_symbol;
  const SymbolTableNode *target = &receiver;
  if (!receiver.Value().aliased_signal.empty()) {
    target = FindEnclosingMember(*receiver.Parent(),
                                 receiver.Value().aliased_signal);
    if (target == nullptr) return nullptr;
  }
  if (require_unique && IsAmbiguous(*target)) return nullptr;

  switch (target->Value().metatype) {
    case SymbolMetaType::kModule:
    case SymbolMetaType::kInterface:
    case SymbolMetaType::kModport:
    case SymbolMetaType::kClocking:
    case SymbolMetaType::kGenerate:
    case SymbolMetaType::kGenerateLoop:
    case SymbolMetaType::kProceduralBlock:
      return target;
    case SymbolMetaType::kCovergroup:
      return IsEmbeddedCovergroup(*target) ? target : nullptr;
    case SymbolMetaType::kClass:
      return ref.identifier == "this" || ref.identifier == "super" ? target
                                                                   : nullptr;
    case SymbolMetaType::kFunction:
      if (!UsesFunctionResult(ref, context)) return target;
      return SelectsAggregateMemberScope(*target, ref.selected_dimensions)
                 ? LookupDeclaredType(*target)
                 : nullptr;
    case SymbolMetaType::kTask:
      return ref.is_call ? nullptr : target;
    default:
      return SelectsAggregateMemberScope(*target, ref.selected_dimensions)
                 ? LookupDeclaredType(*target)
                 : nullptr;
  }
}

enum class UnpackedArrayKind {
  kFixed,
  kDynamic,
  kQueue,
  kAssociative,
  kWildcard
};

// The parser also accepts a type name as a scalar dimension expression.
// Distinguish typedefs from constant-valued expressions such as [WIDTH].
static bool IsAssociativeIndexType(const verible::Symbol &expression,
                                   const SymbolTableNode &context) {
  const auto *name = verible::MaybeNode(&expression);
  while (name && name->size() == 1 &&
         !name->MatchesTag(NodeEnum::kUnqualifiedId)) {
    name = verible::MaybeNode(name->front().get());
  }
  if (name == nullptr) return false;

  const bool qualified = name->MatchesTag(NodeEnum::kQualifiedId);
  const auto *first =
      qualified ? verible::MaybeNode(name->front().get()) : name;
  if (first == nullptr || !first->MatchesTag(NodeEnum::kUnqualifiedId)) {
    return false;
  }
  const auto *id =
      verible::GetSubtreeAsLeaf(*first, NodeEnum::kUnqualifiedId, 0);
  if (id == nullptr) return false;
  auto symbol = LookupSymbolUpwards(context, id->get().text());
  if (qualified) {
    for (size_t i = 2; i < name->size() && symbol.ok() && *symbol; i += 2) {
      const auto *part = (*name)[i].get();
      id = part ? verible::GetSubtreeAsLeaf(*part, NodeEnum::kUnqualifiedId, 0)
                : nullptr;
      if (id == nullptr) return false;
      symbol = LookupDirectMember(**symbol, id->get().text());
    }
  }
  return symbol.ok() && *symbol &&
         ((*symbol)->Value().metatype == SymbolMetaType::kTypeAlias ||
          (*symbol)->Value().metatype == SymbolMetaType::kClass);
}

static UnpackedArrayKind GetArrayKind(const SyntaxTreeNode &dimension,
                                      const SymbolTableNode &declaration) {
  switch (static_cast<NodeEnum>(dimension.Tag().tag)) {
    case NodeEnum::kDimensionAssociativeType:
      return UnpackedArrayKind::kAssociative;
    case NodeEnum::kDimensionAssociativeIntegral:
      return UnpackedArrayKind::kWildcard;
    case NodeEnum::kDimensionScalar:
    case NodeEnum::kDimensionRange: {
      const auto *index = dimension[1].get();
      const auto *first = index ? verible::GetLeftmostLeaf(*index) : nullptr;
      if (first == nullptr) return UnpackedArrayKind::kDynamic;
      if (first->get().token_enum() == '$') return UnpackedArrayKind::kQueue;
      if (dimension.MatchesTag(NodeEnum::kDimensionScalar) &&
          first->get().token_enum() == SymbolIdentifier &&
          declaration.Parent() &&
          IsAssociativeIndexType(*index, *declaration.Parent())) {
        return UnpackedArrayKind::kAssociative;
      }
      return UnpackedArrayKind::kFixed;
    }
    default:
      return UnpackedArrayKind::kFixed;
  }
}

static std::vector<std::string_view> GetArrayMethods(UnpackedArrayKind kind,
                                                     bool writable) {
  std::vector<std::string_view> names = {
      "find", "find_first", "find_last", "max", "min", "unique",
      "sum",  "product",    "and",       "or",  "xor"};
  const auto add = [&](std::initializer_list<std::string_view> methods) {
    names.insert(names.end(), methods.begin(), methods.end());
  };
  if (kind != UnpackedArrayKind::kWildcard) {
    add({"find_index", "find_first_index", "find_last_index", "unique_index"});
  }
  if (kind == UnpackedArrayKind::kAssociative ||
      kind == UnpackedArrayKind::kWildcard) {
    add({"exists", "num", "size"});
    if (writable) add({"delete"});
    if (kind == UnpackedArrayKind::kAssociative)
      add({"first", "last", "next", "prev"});
  } else {
    if (writable) add({"reverse", "rsort", "shuffle", "sort"});
    if (kind != UnpackedArrayKind::kFixed) {
      add({"size"});
      if (writable) add({"delete"});
    }
    if (writable && kind == UnpackedArrayKind::kQueue) {
      add({"insert", "pop_back", "pop_front", "push_back", "push_front"});
    }
  }
  return names;
}

struct BuiltinMembers {
  std::vector<std::string_view> names;
  bool is_array = false;
};

static BuiltinMembers GetBuiltinMembers(const ReferenceComponent &ref,
                                        const SymbolTableNode &context) {
  const auto *receiver = ref.resolved_symbol;
  if (receiver == nullptr) return {};
  if (!receiver->Value().aliased_signal.empty()) {
    receiver = FindEnclosingMember(*receiver->Parent(),
                                   receiver->Value().aliased_signal);
    if (receiver == nullptr) return {};
  }
  if (receiver->Value().metatype == SymbolMetaType::kConstraint)
    return {{"constraint_mode"}};
  if (receiver->Value().metatype == SymbolMetaType::kCoverageItem)
    return {{"get_coverage", "get_inst_coverage"}};
  if (receiver->Value().metatype == SymbolMetaType::kFunction &&
      !UsesFunctionResult(ref, context))
    return {};
  if (receiver->Value().metatype == SymbolMetaType::kCovergroup &&
      !IsEmbeddedCovergroup(*receiver))
    return {};

  size_t subscripts = ref.selected_dimensions;
  size_t packed_dimensions = 0;
  std::set<const SymbolTableNode *> visited;
  for (const auto *type = receiver; type && visited.insert(type).second;) {
    if (IsAmbiguous(*type)) return {};
    const auto &info = type->Value().declared_type;
    if (const auto *dimensions = GetDimensionList(info.unpacked_dimensions)) {
      if (subscripts < dimensions->size()) {
        if (const auto *dimension =
                verible::MaybeNode((*dimensions)[subscripts].get())) {
          return {GetArrayMethods(
                      GetArrayKind(*dimension, *type),
                      receiver->Value().metatype != SymbolMetaType::kParameter),
                  true};
        }
        return {};
      }
      subscripts -= dimensions->size();
    }

    packed_dimensions += info.packed_dimensions;
    if (const auto *target = LookupDeclaredType(*type)) {
      type = target;
      continue;
    }
    if (subscripts != packed_dimensions) return {};
    switch (type->Value().metatype) {
      case SymbolMetaType::kCovergroup:
        return {{"get_coverage", "get_inst_coverage", "sample", "set_inst_name",
                 "start", "stop"}};
      case SymbolMetaType::kEnumType:
        return {{"first", "last", "name", "next", "num", "prev"}};
      default:
        break;
    }
    const auto *first = info.syntax_origin
                            ? verible::GetLeftmostLeaf(*info.syntax_origin)
                            : nullptr;
    if (first && first->get().token_enum() == TK_string) {
      return {{"atobin", "atohex", "atoi", "atooct", "atoreal", "bintoa",
               "compare", "getc", "hextoa", "icompare", "itoa", "len", "octtoa",
               "putc", "realtoa", "substr", "tolower", "toupper"}};
    }
    break;
  }
  return {};
}

std::vector<MemberCandidate> GetMemberCandidates(
    const ReferenceComponentNode &ref, const SymbolTableNode &context) {
  // A reference can be bound to the first declaration even when its name
  // conflicts. Check the entire receiver chain before suggesting members.
  const SymbolTableNode *type = nullptr;
  const ReferenceComponentNode *child = nullptr;
  for (const auto *part = &ref; part; child = part, part = part->Parent()) {
    const auto *symbol = part->Value().resolved_symbol;
    if (!symbol || IsAmbiguous(*symbol)) return {};
    if (child &&
        child->Value().ref_type != ReferenceType::kMemberOfTypeOfParent) {
      continue;
    }
    const auto *scope = GetMemberScope(part->Value(), context,
                                       /*require_unique=*/true);
    if (!scope) {
      if (part == &ref) continue;  // A primitive receiver can have built-ins.
      return {};
    }
    scope = CanonicalizeTypeForMemberLookup(*scope, /*require_unique=*/true);
    if (!scope && part != &ref) return {};
    if (part == &ref) type = scope;
  }
  const auto builtins = GetBuiltinMembers(ref.Value(), context);
  std::map<std::string_view, MemberCandidate> candidates;
  const auto complete_candidates = [&]() {
    for (const auto name : builtins.names) {
      candidates.try_emplace(name, MemberCandidate{name});
    }
    std::vector<MemberCandidate> result;
    result.reserve(candidates.size());
    for (const auto &entry : candidates) result.push_back(entry.second);
    return result;
  };
  if (type == nullptr || builtins.is_array) return complete_candidates();
  switch (type->Value().metatype) {
    case SymbolMetaType::kModule:
    case SymbolMetaType::kInterface:
    case SymbolMetaType::kModport:
    case SymbolMetaType::kStruct:
    case SymbolMetaType::kUnion:
    case SymbolMetaType::kClass:
    case SymbolMetaType::kCovergroup:
    case SymbolMetaType::kClocking:
    case SymbolMetaType::kGenerate:
    case SymbolMetaType::kGenerateLoop:
    case SymbolMetaType::kProceduralBlock:
    case SymbolMetaType::kFunction:
    case SymbolMetaType::kTask:
      break;
    default:
      return complete_candidates();
  }

  if (type->Value().metatype == SymbolMetaType::kCovergroup) {
    if (const auto *items = GetCoverageItems(*type))
      type = items;
    else
      return complete_candidates();
  }
  std::set<std::string_view> seen;
  std::set<const SymbolTableNode *> visited;
  for (const auto *scope = type; scope && visited.insert(scope).second;
       scope = LookupBaseClass(*scope)) {
    if (IsAmbiguous(*scope)) break;
    for (const auto &[name, member] : scope->Children()) {
      if (!seen.insert(name).second) continue;
      switch (member.Value().metatype) {
        case SymbolMetaType::kDataNetVariableInstance:
        case SymbolMetaType::kParameter:
        case SymbolMetaType::kFunction:
        case SymbolMetaType::kTask:
        case SymbolMetaType::kClocking:
        case SymbolMetaType::kModport:
        case SymbolMetaType::kGenerate:
        case SymbolMetaType::kGenerateLoop:
        case SymbolMetaType::kProceduralBlock:
        case SymbolMetaType::kProperty:
        case SymbolMetaType::kSequence:
        case SymbolMetaType::kAssertion:
        case SymbolMetaType::kCovergroup:
        case SymbolMetaType::kConstraint:
        case SymbolMetaType::kCoverageItem:
          if (!name.starts_with('%') && name != "new" &&
              !member.Value().has_conflicting_declaration &&
              IsHierarchicallyVisible(*scope, member) &&
              IsClassMemberVisible(member, context))
            candidates.try_emplace(name, MemberCandidate{name, &member});
          break;
        default:
          break;
      }
    }
  }
  for (const auto &[name, reference] : type->Value().forwarded_members) {
    if (reference->resolved_symbol &&
        !reference->resolved_symbol->Value().has_conflicting_declaration) {
      candidates.try_emplace(
          name, MemberCandidate{name, reference->resolved_symbol, true});
    }
  }
  return complete_candidates();
}

// This is the primary function that resolves references.
// Dependent (parent) nodes must already be resolved before attempting to
// resolve children references (guaranteed by calling this in a pre-order
// traversal).
static void ResolveReferenceComponentNode(
    ReferenceComponentNode *node, const SymbolTableNode &context,
    std::vector<absl::Status> *diagnostics) {
  ReferenceComponent &component(node->Value());
  VLOG(2) << __FUNCTION__ << ": " << component;
  if (component.resolved_symbol != nullptr) return;  // already bound

  switch (component.ref_type) {
    case ReferenceType::kUnqualified: {
      // root node: lookup this symbol from its context upward
      if (node->Parent() != nullptr) {
        // TODO(hzeller): Is this a situation that should never happen thus
        // be dealt with further up-stream ? (changed from a CHECK()).
        LOG(WARNING) << *node << ": Parent exists " << *node->Parent() << "\n";
        return;
      }
      ResolveUnqualifiedName(&component, context, diagnostics);
      break;
    }
    case ReferenceType::kImmediate: {
      ResolveImmediateMember(&component, context, diagnostics);
      break;
    }
    case ReferenceType::kPackageImport:
    case ReferenceType::kPackageExport: {
      ResolveImmediateMember(&component, *context.Root(), diagnostics);
      break;
    }
    case ReferenceType::kPackageExportMember: {
      const auto &parent = node->Parent()->Value();
      if (parent.resolved_symbol == nullptr) return;
      const auto found = PackageLookup(component.identifier)
                             .FindNamedExport(context, parent.identifier);
      if (!found.ok()) {
        diagnostics->push_back(found.status());
      } else if (*found == nullptr) {
        diagnostics->push_back(absl::NotFoundError(absl::StrCat(
            "Cannot export \"", parent.identifier, "::", component.identifier,
            "\" without a matching import in ", ContextFullPath(context),
            ".")));
      } else {
        const auto status = component.ResolveSymbol(**found);
        if (!status.ok()) diagnostics->push_back(status);
      }
      break;
    }
    case ReferenceType::kPatternKey: {
      const auto *receiver = component.pattern_receiver;
      const auto *decl = component.pattern_declaration;
      if (!decl && receiver) decl = receiver->resolved_symbol;
      if (!decl || IsAmbiguous(*decl)) return;
      // A named array index is a lexical expression. Only a proven
      // aggregate receiver can introduce a field name.
      const ReferenceComponent destination{
          .identifier = *decl->Key(),
          .ref_type = ReferenceType::kImmediate,
          .resolved_symbol = decl,
          .selected_dimensions = receiver ? receiver->selected_dimensions : 0,
      };
      if (GetBuiltinMembers(destination, context).is_array) {
        ResolveUnqualifiedName(&component, context, diagnostics);
        return;
      }
      const auto *type = decl;
      if (decl->Value().metatype == SymbolMetaType::kDataNetVariableInstance ||
          decl->Value().metatype == SymbolMetaType::kParameter) {
        if (!SelectsAggregateMemberScope(*decl,
                                         destination.selected_dimensions))
          return;
        type = LookupDeclaredType(*decl);
      }
      if (!type) return;
      type = CanonicalizeTypeForMemberLookup(*type, true);
      if (type && (type->Value().metatype == SymbolMetaType::kStruct ||
                   type->Value().metatype == SymbolMetaType::kUnion)) {
        ResolveDirectMember(&component, *type, diagnostics);
      }
      break;
    }
    case ReferenceType::kEnclosingScopeMember: {
      const auto *member = FindEnclosingMember(context, component.identifier);
      if (member == nullptr) {
        // A prototype can declare a modport-local method whose implementation
        // resides in a connected module.
        const auto local = context.Find(component.identifier);
        if (local != context.end()) member = &local->second;
      }
      if (member == nullptr) {
        diagnostics->push_back(DiagnoseMemberSymbolResolutionFailure(
            component.identifier, *context.Parent()));
        break;
      }
      const auto status = component.ResolveSymbol(*member);
      if (!status.ok()) diagnostics->push_back(status);
      break;
    }
    case ReferenceType::kDirectMember: {
      // Use parent's scope (if resolved successfully) to resolve this node.
      const ReferenceComponent &parent_component(node->Parent()->Value());

      const SymbolTableNode *parent_scope = parent_component.resolved_symbol;
      if (parent_scope == nullptr) return;  // leave this subtree unresolved

      ResolveDirectMember(&component, *parent_scope, diagnostics);
      break;
    }
    case ReferenceType::kMemberOfTypeOfParent: {
      // Use parent's type's scope (if resolved successfully) to resolve this
      // node. Get the type of the object from the parent component.
      const ReferenceComponent &parent_component(node->Parent()->Value());
      const SymbolTableNode *parent_scope = parent_component.resolved_symbol;
      if (parent_scope == nullptr) return;  // leave this subtree unresolved

      if (component.is_call) {
        const auto builtins = GetBuiltinMembers(parent_component, context);
        if (std::find(builtins.names.begin(), builtins.names.end(),
                      component.identifier) != builtins.names.end())
          return;
      }
      if (const auto *type = GetMemberScope(parent_component, context)) {
        ResolveDirectMember(&component, *type, diagnostics, &context);
        return;
      }

      const DeclarationTypeInfo &type_info =
          parent_scope->Value().declared_type;
      // Primitive types do not have members.
      if (type_info.user_defined_type == nullptr) {
        if (type_info.syntax_origin == nullptr) {
          diagnostics->push_back(absl::InvalidArgumentError(
              absl::StrCat("Type of parent reference ",
                           ReferenceNodeFullPathString(*node->Parent()),
                           " does not have syntax origin.")));
        }
        diagnostics->push_back(absl::InvalidArgumentError(absl::StrCat(
            "Type of parent reference ",
            ReferenceNodeFullPathString(*node->Parent()), " (",
            type_info.syntax_origin
                ? verible::StringSpanOfSymbol(*type_info.syntax_origin)
                : "nullptr",
            ") does not have any members.")));
        return;
      }

      break;
    }
  }
  VLOG(2) << "end of " << __FUNCTION__;
}

ReferenceComponentMap ReferenceComponentNodeMapView(
    const ReferenceComponentNode &node) {
  ReferenceComponentMap map_view;
  for (const auto &child : node.Children()) {
    map_view.emplace(std::make_pair(child.Value().identifier, &child));
  }
  return map_view;
}

void DependentReferences::Resolve(
    const SymbolTableNode &context,
    std::vector<absl::Status> *diagnostics) const {
  VLOG(2) << __FUNCTION__;
  if (components == nullptr) return;
  // References are arranged in dependency trees.
  // Parent node references must be resolved before children nodes,
  // hence a pre-order traversal.
  ApplyPreOrder(*components,
                [&context, diagnostics](ReferenceComponentNode &node) {
                  ResolveReferenceComponentNode(&node, context, diagnostics);
                  // TODO: minor optimization, when resolution for a node fails,
                  // skip checking that node's subtree; early terminate.
                });
  VLOG(2) << "end of " << __FUNCTION__;
}

void DependentReferences::ResolveLocally(const SymbolTableNode &context) const {
  if (components == nullptr) return;
  // Only attempt to resolve the reference root, and none of its subtrees.
  ResolveReferenceComponentNodeLocal(components.get(), context);
}

absl::StatusOr<SymbolTableNode *> DependentReferences::ResolveOnlyBaseLocally(
    SymbolTableNode *context) {
  // Similar lookup to ResolveReferenceComponentNodeLocal() but allows
  // mutability of 'context' for injecting out-of-line definitions.

  ReferenceComponent &base(ABSL_DIE_IF_NULL(components)->Value());
  CHECK(base.ref_type == ReferenceType::kUnqualified ||
        base.ref_type == ReferenceType::kImmediate)
      << "Inconsistent reference type: " << base.ref_type;
  const std::string_view key(base.identifier);
  const auto found = context->Find(key);
  if (found == context->end()) {
    return DiagnoseMemberSymbolResolutionFailure(key, *context);
  }
  SymbolTableNode &resolved = found->second;

  // If metatype doesn't match what is expected, then fail.
  if (absl::Status status = base.ResolveSymbol(resolved); !status.ok()) {
    return status;
  }
  return &resolved;
}

std::ostream &operator<<(std::ostream &stream, ReferenceType ref_type) {
  if (ref_type == ReferenceType::kPackageExportMember) return stream << "::";
  static const verible::EnumNameMap<ReferenceType> kReferenceTypeNames({
      // short-hand annotation for identifier reference type
      {"@", ReferenceType::kUnqualified},
      {"!", ReferenceType::kImmediate},
      {"import ", ReferenceType::kPackageImport},
      {"export ", ReferenceType::kPackageExport},
      {"::", ReferenceType::kDirectMember},
      {"(enclosing scope)", ReferenceType::kEnclosingScopeMember},
      {".", ReferenceType::kMemberOfTypeOfParent},
      {"(pattern key)", ReferenceType::kPatternKey},
  });
  return kReferenceTypeNames.Unparse(ref_type, stream);
}

std::ostream &ReferenceComponent::PrintPathComponent(
    std::ostream &stream) const {
  stream << ref_type << identifier;
  if (required_metatype != SymbolMetaType::kUnspecified) {
    stream << '[' << required_metatype << ']';
  }
  return stream;
}

std::ostream &ReferenceComponent::PrintVerbose(std::ostream &stream) const {
  PrintPathComponent(stream) << " -> ";
  if (resolved_symbol == nullptr) {
    return stream << "<unresolved>";
  }
  return stream << ContextFullPath(*resolved_symbol);
}

std::ostream &operator<<(std::ostream &stream,
                         const ReferenceComponent &component) {
  return component.PrintVerbose(stream);
}

void DeclarationTypeInfo::VerifySymbolTableRoot(
    const SymbolTableNode *root) const {
  if (user_defined_type != nullptr) {
    ApplyPreOrder(*user_defined_type, [=](const ReferenceComponent &component) {
      component.VerifySymbolTableRoot(root);
    });
  }
}

std::string_view SymbolInfo::CreateAnonymousScope(std::string_view base) {
  const size_t n = anonymous_scope_names.size();
  anonymous_scope_names.emplace_back(std::make_unique<const std::string>(
      // Starting with a non-alpha character guarantees it cannot collide with
      // any user-given identifier.
      absl::StrCat("%", "anon-", base, "-", n)));
  return *anonymous_scope_names.back();
}

std::ostream &operator<<(std::ostream &stream,
                         const DeclarationTypeInfo &decl_type_info) {
  stream << "type-info { ";

  stream << "source: ";
  if (decl_type_info.syntax_origin != nullptr) {
    stream << "\""
           << AutoTruncate{.text = StringSpanOfSymbol(
                               *decl_type_info.syntax_origin),
                           .max_chars = 25}
           << "\"";
  } else {
    stream << "(unknown)";
  }

  stream << ", type ref: ";
  if (decl_type_info.user_defined_type != nullptr) {
    stream << *decl_type_info.user_defined_type;
  } else {
    stream << "(primitive)";
  }

  if (decl_type_info.implicit) {
    stream << ", implicit";
  }

  return stream << " }";
}

void SymbolInfo::VerifySymbolTableRoot(const SymbolTableNode *root) const {
  declared_type.VerifySymbolTableRoot(root);
  for (const auto &local_ref : local_references_to_bind) {
    local_ref.VerifySymbolTableRoot(root);
  }
}

void SymbolInfo::Resolve(const SymbolTableNode &context,
                         std::vector<absl::Status> *diagnostics) {
  for (auto &local_ref : local_references_to_bind) {
    local_ref.Resolve(context, diagnostics);
  }
}

void SymbolInfo::ResolveLocally(const SymbolTableNode &context) {
  for (auto &local_ref : local_references_to_bind) {
    local_ref.ResolveLocally(context);
  }
}

std::ostream &SymbolInfo::PrintDefinition(std::ostream &stream,
                                          size_t indent) const {
  // print everything except local_references_to_bind
  const verible::Spacer wrap(indent);
  stream << wrap << "metatype: " << metatype << std::endl;
  if (file_origin != nullptr) {
    stream << wrap << "file: " << file_origin->ResolvedPath() << std::endl;
  }
  // declared_type only makes sense for elements with potentially user-defined
  // types, and not for language element declarations like modules and classes.
  if (metatype == SymbolMetaType::kDataNetVariableInstance) {
    stream << wrap << declared_type << std::endl;
  }
  return stream;
}

std::ostream &SymbolInfo::PrintReferences(std::ostream &stream,
                                          size_t indent) const {
  // only print local_references_to_bind
  // TODO: support indentation
  std::string newline_wrap(indent + 1, ' ');
  newline_wrap.front() = '\n';
  stream << "refs:";
  // When there's at most 1 reference, print more compactly.
  if (local_references_to_bind.size() > 1) {
    stream << newline_wrap;
  } else {
    stream << ' ';
  }
  stream << absl::StrJoin(local_references_to_bind, newline_wrap,
                          absl::StreamFormatter());
  if (local_references_to_bind.size() > 1) stream << newline_wrap;
  return stream;
}

SymbolInfo::references_map_view_type
SymbolInfo::LocalReferencesMapViewForTesting() const {
  references_map_view_type map_view;
  for (const auto &local_ref : local_references_to_bind) {
    CHECK(!local_ref.Empty()) << "Never add empty DependentReferences.";
    map_view[local_ref.components->Value().identifier].emplace(&local_ref);
  }
  return map_view;
}

void SymbolTable::CheckIntegrity() const {
  const SymbolTableNode *root = &symbol_table_root_;
  symbol_table_root_.ApplyPreOrder(
      [=](const SymbolInfo &s) { s.VerifySymbolTableRoot(root); });
}

void SymbolTable::Resolve(std::vector<absl::Status> *diagnostics,
                          const std::function<bool()> &cancel) {
  const absl::Time start = absl::Now();
  symbol_table_root_.ApplyPreOrder([=](SymbolTableNode &node) {
    if (!cancel || !cancel()) node.Value().Resolve(node, diagnostics);
  });
  VLOG(1) << "SymbolTable::Resolve took " << (absl::Now() - start);
}

void SymbolTable::ResolveLocallyOnly() {
  symbol_table_root_.ApplyPreOrder(
      [=](SymbolTableNode &node) { node.Value().ResolveLocally(node); });
}

std::ostream &SymbolTable::PrintSymbolDefinitions(std::ostream &stream) const {
  return symbol_table_root_.PrintTree(
      stream,
      [](std::ostream &s, const SymbolInfo &sym,
         size_t indent) -> std::ostream & {
        return sym.PrintDefinition(s << std::endl, indent + 4 /* wrap */)
               << verible::Spacer(indent);
      });
}

std::ostream &SymbolTable::PrintSymbolReferences(std::ostream &stream) const {
  return symbol_table_root_.PrintTree(stream,
                                      [](std::ostream &s, const SymbolInfo &sym,
                                         size_t indent) -> std::ostream & {
                                        return sym.PrintReferences(
                                            s, indent + 4 /* wrap */);
                                      });
}

static void ParseFileAndBuildSymbolTable(
    VerilogSourceFile *source, SymbolTable *symbol_table,
    VerilogProject *project, std::vector<absl::Status> *diagnostics) {
  const auto parse_status = source->Parse();
  if (!parse_status.ok()) diagnostics->push_back(parse_status);
  // Continue, in case syntax-error recovery left a partial syntax tree.

  // Amend symbol table by analyzing this translation unit.
  const std::vector<absl::Status> statuses =
      BuildSymbolTable(*source, symbol_table, project);
  // Forward diagnostics.
  diagnostics->insert(diagnostics->end(), statuses.begin(), statuses.end());
}

void SymbolTable::Build(std::vector<absl::Status> *diagnostics,
                        VerilogSourceFile *replacement,
                        const std::function<bool()> &cancel) {
  const absl::Time start = absl::Now();
  for (auto &translation_unit : *project_) {
    if (cancel && cancel()) return;
    if (project_->IsIncludeOnly(translation_unit.first)) continue;
    auto *source = translation_unit.second.get();
    if (replacement && source->ResolvedPath() == replacement->ResolvedPath()) {
      source = replacement;
    }
    ParseFileAndBuildSymbolTable(source, this, project_, diagnostics);
  }
  VLOG(1) << "SymbolTable::Build() took " << (absl::Now() - start);
}

void SymbolTable::BuildSingleTranslationUnit(
    std::string_view referenced_file_name,
    std::vector<absl::Status> *diagnostics) {
  const auto translation_unit_or_status =
      project_->OpenTranslationUnit(referenced_file_name);
  if (!translation_unit_or_status.ok()) {
    diagnostics->push_back(translation_unit_or_status.status());
    return;
  }
  VerilogSourceFile *translation_unit = *translation_unit_or_status;

  ParseFileAndBuildSymbolTable(translation_unit, this, project_, diagnostics);
}

std::vector<absl::Status> BuildSymbolTable(const VerilogSourceFile &source,
                                           SymbolTable *symbol_table,
                                           VerilogProject *project) {
  VLOG(2) << __FUNCTION__ << " " << source.ResolvedPath();
  const auto *text_structure = source.GetTextStructure();
  if (text_structure == nullptr) return std::vector<absl::Status>();
  const auto &syntax_tree = text_structure->SyntaxTree();
  if (syntax_tree == nullptr) return std::vector<absl::Status>();

  SymbolTable::Builder builder(source, symbol_table, project);
  builder.Build(*syntax_tree);
  return builder.TakeDiagnostics();  // move
}

bool IsNameAvailable(const SymbolTableNode &context, std::string_view name,
                     std::string_view use_location) {
  const auto found = LookupSymbolUpwards(context, name, use_location);
  return found.ok() && *found == nullptr;
}

const SymbolTableNode *LookupVisibleSymbol(const SymbolTableNode &context,
                                           std::string_view name,
                                           std::string_view use_location) {
  const absl::StatusOr<const SymbolTableNode *> found =
      LookupSymbolUpwards(context, name, use_location);
  return found.value_or(nullptr);
}

}  // namespace verilog
