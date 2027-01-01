// Copyright 2021 The Verible Authors.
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

#include "verible/verilog/tools/ls/symbol-table-handler.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/flags/flag.h"
#include "absl/log/log.h"
#include "absl/log/vlog_is_on.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "nlohmann/json.hpp"
#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol-enums.h"
#include "verible/common/lsp/lsp-protocol-operators.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/strings/comment-utils.h"
#include "verible/common/strings/line-column-map.h"
#include "verible/common/strings/utf8.h"
#include "verible/common/text/concrete-syntax-leaf.h"
#include "verible/common/text/concrete-syntax-tree.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/text/token-stream-view.h"
#include "verible/common/text/tree-compare.h"
#include "verible/common/text/tree-utils.h"
#include "verible/common/util/file-util.h"
#include "verible/common/util/iterator-adaptors.h"
#include "verible/common/util/logging.h"
#include "verible/common/util/range.h"
#include "verible/common/util/tree-operations.h"
#include "verible/verilog/CST/class.h"
#include "verible/verilog/CST/declaration.h"
#include "verible/verilog/CST/functions.h"
#include "verible/verilog/CST/macro.h"
#include "verible/verilog/CST/module.h"
#include "verible/verilog/CST/port.h"
#include "verible/verilog/CST/tasks.h"
#include "verible/verilog/CST/type.h"
#include "verible/verilog/CST/verilog-nonterminals.h"
#include "verible/verilog/analysis/module-instantiation.h"
#include "verible/verilog/analysis/symbol-table.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/analysis/verilog-filelist.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/parser/verilog-lexer.h"
#include "verible/verilog/parser/verilog-token-classifications.h"
#include "verible/verilog/parser/verilog-token-enum.h"
#include "verible/verilog/tools/ls/lsp-conversion.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"

ABSL_FLAG(std::string, file_list_path, "verible.filelist",
          "Name of the file with Verible FileList for the project");

using verible::lsp::LSPUriToPath;
using verible::lsp::PathToLSPUri;

namespace verilog {

// If vlog(2), output all non-ok messages, with vlog(1) just the first few,
// else: none
static void LogFullIfVLog(const std::vector<absl::Status> &statuses) {
  if (!VLOG_IS_ON(1)) return;

  constexpr int kMaxEmitNoisyMessagesDirectly = 5;
  int report_count = 0;
  absl::flat_hash_map<std::string, int> status_counts;
  for (const auto &s : statuses) {
    if (s.ok()) continue;
    if (++report_count <= kMaxEmitNoisyMessagesDirectly || VLOG_IS_ON(2)) {
      LOG(INFO) << s;
    } else {
      const std::string partial_msg(s.ToString().substr(0, 25));
      ++status_counts[partial_msg];
    }
  }

  if (!status_counts.empty()) {
    LOG(WARNING) << "skipped remaining; switch VLOG(2) on for all "
                 << statuses.size() << " statuses.";
    LOG(INFO) << "Here a summary";
    std::map<int, std::string_view> sort_by_count;
    for (const auto &stat : status_counts) {
      sort_by_count.emplace(stat.second, stat.first);
    }
    for (const auto &stat : verible::reversed_view(sort_by_count)) {
      LOG(INFO) << absl::StrFormat("%6d x %s...", stat.first, stat.second);
    }
  }
}

std::string FindFileList(std::string_view current_dir) {
  // search for FileList file up the directory hierarchy
  std::string projectpath;
  if (auto status = verible::file::UpwardFileSearch(
          current_dir, absl::GetFlag(FLAGS_file_list_path), &projectpath);
      !status.ok()) {
    VLOG(1) << "Could not find " << absl::GetFlag(FLAGS_file_list_path)
            << " file in the project root (" << current_dir << "):  " << status;
    return "";
  }
  VLOG(1) << "Found file list under " << projectpath;
  return projectpath;
}

void SymbolTableHandler::SetProject(
    const std::shared_ptr<VerilogProject> &project) {
  if (deferred_) {
    changes_ = {};
    if (project) {
      // Startup reports the configured search order before the first job.
      // Keep the worker's original command-line paths separate from the
      // preview so reloads never accumulate file-list entries.
      changes_.project = project->CreateSnapshot();
      curr_project_ = project;
      base_include_paths_ = project->IncludePaths();
      LoadProjectFileList(project->TranslationUnitRoot());
      curr_project_.reset();
    }
    Invalidate();
    return;
  }
  snapshot_.reset();
  curr_project_ = project;
  filelist_path_.clear();
  filelist_content_.reset();
  filelist_needs_recheck_ = false;
  filelist_has_missing_entries_ = false;
  compilation_order_.clear();
  preprocessing_ = {};
  listed_files_.clear();
  open_files_.clear();
  base_include_paths_.clear();
  Invalidate();
  if (curr_project_) {
    curr_project_->EnableFileTracking();
    base_include_paths_ = curr_project_->IncludePaths();
    ReconcileProject();
  }
}

void SymbolTableHandler::ParseProjectFiles(VerilogProject *project) {
  // Parse all files separate from SymbolTable::Build() to report parse duration
  VLOG(1) << "Parsing project files...";
  const absl::Time start = absl::Now();
  std::vector<absl::Status> results;
  for (auto &unit : *project) {
    if (cancel_ && cancel_()) return;
    VerilogSourceFile *const verilog_file = unit.second.get();
    if (verilog_file->is_parsed()) continue;
    results.emplace_back(verilog_file->Parse());
  }
  LogFullIfVLog(results);

  VLOG(1) << "VerilogSourceFile::Parse() for " << results.size()
          << " files: " << (absl::Now() - start);
}

std::vector<absl::Status> SymbolTableHandler::BuildProjectSymbolTable() {
  if (!curr_project_) {
    return {absl::UnavailableError("VerilogProject is not set")};
  }
  ReconcileProject();
  return RebuildSymbolTable();
}

std::vector<absl::Status> SymbolTableHandler::RebuildSymbolTable() {
  auto next =
      std::make_shared<ProjectSnapshot>(*curr_project_, project_revision_);
  next->missing_files_ = filelist_has_missing_entries_;
  next->compilation_order_ = compilation_order_;
  next->preprocessing_ = preprocessing_;
  next->filelist_path_ = filelist_path_;
  next->filelist_content_ = filelist_content_;
  next->complete_filelist_ =
      filelist_content_.has_value() && !filelist_has_missing_entries_;
  next->project_->BeginIncludeScan();
  ParseProjectFiles(next->project_.get());

  std::vector<absl::Status> buildstatus;
  next->table_.Build(&buildstatus, nullptr, cancel_);
  if (cancel_ && cancel_()) return {};
  next->project_->FinishIncludeScan();
  next->table_.Resolve(&buildstatus, cancel_);
  if (cancel_ && cancel_()) return {};
  curr_project_->AdoptIncludeScan(next->project());
  snapshot_ = std::move(next);
  LogFullIfVLog(buildstatus);

  files_dirty_ = false;
  return buildstatus;
}

bool SymbolTableHandler::LoadProjectFileList(std::string_view current_dir) {
  if (!curr_project_) return false;
  const std::string projectpath = FindFileList(current_dir);
  std::optional<std::string> content;
  if (!projectpath.empty()) {
    auto read = verible::file::GetContentAsString(projectpath);
    if (read.ok()) content = std::move(*read);
  }

  const bool filelist_changed =
      projectpath != filelist_path_ || content != filelist_content_;
  if (!filelist_changed && !filelist_needs_recheck_) {
    return content.has_value();
  }
  FileList filelist;
  if (content) {
    auto status = AppendFileListFromContent(projectpath, *content, &filelist);
    if (!status.ok()) {
      LOG(WARNING) << status;
      return false;
    }
  }
  std::vector<std::string> include_paths = base_include_paths_;
  auto configured = base_include_paths_;
  const auto dir = std::filesystem::path(projectpath).parent_path().string();
  if (content) {
    include_paths.emplace_back(dir);
    include_paths.emplace_back(".");
    for (const auto &incdir : filelist.preprocessing.include_dirs) {
      if (incdir == ".") continue;
      include_paths.push_back(incdir);
      configured.push_back(incdir);
    }
    // Fall back to paths relative to the file list after configured paths.
    for (const auto &incdir : filelist.preprocessing.include_dirs) {
      if (incdir == "." || std::filesystem::path(incdir).is_absolute())
        continue;
      const auto path = verible::file::JoinPath(dir, incdir);
      configured.push_back(path);
      if (std::find(include_paths.begin(), include_paths.end(), path) ==
          include_paths.end())
        include_paths.push_back(path);
    }
    // The server's working directory may differ from the editor workspace.
    if (dir != current_dir) {
      for (const auto &incdir : filelist.preprocessing.include_dirs) {
        if (incdir == "." || std::filesystem::path(incdir).is_absolute())
          continue;
        const auto path = verible::file::JoinPath(current_dir, incdir);
        configured.push_back(path);
        if (std::find(include_paths.begin(), include_paths.end(), path) ==
            include_paths.end())
          include_paths.push_back(path);
      }
    }
  }

  if (deferred_) {
    curr_project_->SetIncludePaths(include_paths, configured);
    return content.has_value();
  }
  if (filelist_changed) {
    Invalidate();
    curr_project_->SetIncludePaths(include_paths, configured);
    filelist_path_ = projectpath;
    filelist_content_ = std::move(content);
  }

  const bool was_missing = filelist_has_missing_entries_;
  const auto available = [&](const std::string &path, const std::string &key) {
    std::error_code error;
    return open_files_.count(key) ||
           std::filesystem::is_regular_file(path, error);
  };
  filelist_needs_recheck_ = false;
  filelist_has_missing_entries_ = false;
  std::set<std::string> listed;
  compilation_order_.clear();
  preprocessing_ = filelist.preprocessing;
  for (const auto &entry : filelist.file_paths) {
    auto path = verible::file::JoinPath(dir, entry);
    auto key = curr_project_->GetRelativePathToSource(path);
    bool found = available(path, key);
    if (!found) {
      // Editors can put the list in .vscode but write workspace-relative
      // entries. Keep checking for a higher-priority file beside the list.
      filelist_needs_recheck_ = true;
      if (dir != current_dir && std::filesystem::path(entry).is_relative()) {
        auto root_path = verible::file::JoinPath(current_dir, entry);
        auto root_key = curr_project_->GetRelativePathToSource(root_path);
        if (available(root_path, root_key)) {
          found = true;
          path = std::move(root_path);
          key = std::move(root_key);
        }
      }
    }
    if (!found) {
      filelist_has_missing_entries_ = true;
      const auto include =
          curr_project_->ResolveIncludePath(entry, false).value_or("");
      if (!include.empty()) {
        path = include;
        key = curr_project_->GetRelativePathToSource(path);
      }
    }
    compilation_order_.push_back(key);
    if (listed.insert(key).second && !listed_files_.count(key)) {
      (void)curr_project_->OpenTranslationUnit(path);
    }
  }
  for (const auto &key : listed_files_) {
    if (!listed.count(key) && !open_files_.count(key)) {
      curr_project_->RemoveRegisteredFile(key);
    }
  }
  if (listed != listed_files_ || was_missing != filelist_has_missing_entries_)
    Invalidate();
  listed_files_ = std::move(listed);
  return filelist_content_.has_value();
}

static const SymbolTableNode *ScanSymbolTreeForDefinitionReferenceComponents(
    const ReferenceComponentNode *ref, std::string_view symbol) {
  if (verible::IsSubRange(symbol, ref->Value().identifier)) {
    return ref->Value().resolved_symbol;
  }
  for (const auto &childref : ref->Children()) {
    const SymbolTableNode *resolved =
        ScanSymbolTreeForDefinitionReferenceComponents(&childref, symbol);
    if (resolved) return resolved;
  }
  return nullptr;
}

static const SymbolTableNode *ScanSymbolTreeForDefinition(
    const SymbolTableNode *context, std::string_view symbol) {
  if (!context) {
    return nullptr;
  }
  // TODO (glatosinski): reduce searched scope by utilizing information from
  // syntax tree?
  if (context->Key() && verible::IsSubRange(*context->Key(), symbol)) {
    return context;
  }
  for (const auto &sdef : context->Value().supplement_definitions) {
    if (verible::IsSubRange(sdef, symbol)) {
      return context;
    }
  }
  for (const auto &ref : context->Value().local_references_to_bind) {
    if (ref.Empty()) continue;
    const SymbolTableNode *resolved =
        ScanSymbolTreeForDefinitionReferenceComponents(ref.components.get(),
                                                       symbol);
    if (resolved) return resolved;
  }
  for (const auto &child : context->Children()) {
    const SymbolTableNode *res =
        ScanSymbolTreeForDefinition(&child.second, symbol);
    if (res) {
      return res;
    }
  }
  return nullptr;
}

const verible::SyntaxTreeNode *GetSubroutineHeader(
    const verible::Symbol *declaration) {
  const auto *node = verible::MaybeNode(declaration);
  if (!node) return nullptr;
  switch (static_cast<NodeEnum>(node->Tag().tag)) {
    case NodeEnum::kFunctionDeclaration:
      return GetFunctionHeader(*node);
    case NodeEnum::kFunctionPrototype:
      return GetFunctionPrototypeHeader(*node);
    case NodeEnum::kTaskDeclaration:
      return GetTaskHeader(*node);
    case NodeEnum::kTaskPrototype:
      return GetTaskPrototypeHeader(*node);
    case NodeEnum::kClassConstructorPrototype:
      return node;
    default:
      return nullptr;
  }
}

namespace {

struct SubroutineCall {
  const verible::SyntaxTreeLeaf &callee;
  const verible::SyntaxTreeNode &parentheses;
};

template <typename Callback>
void ForEachSubroutineCall(const verible::SyntaxTreeNode &node,
                           const Callback &callback) {
  if (node.MatchesTag(NodeEnum::kReferenceCallBase)) {
    const auto *callee = verible::GetRightmostLeaf(*node[0]);
    if (callee)
      callback(SubroutineCall{*callee, verible::SymbolCastToNode(*node[1])});
  } else if (node.MatchesTag(NodeEnum::kMethodCallExtension)) {
    const auto *callee = verible::GetRightmostLeaf(*node[1]);
    const auto *parentheses = GetParenGroupFromCallExtension(node);
    if (callee && parentheses) callback(SubroutineCall{*callee, *parentheses});
  }
  for (const auto &child : node.children()) {
    if (const auto *subtree = verible::MaybeNode(child.get())) {
      ForEachSubroutineCall(*subtree, callback);
    }
  }
}

struct FormalParameter {
  std::string_view name;
  std::string_view label;
};

struct SubroutineSignature {
  std::string_view label;
  std::vector<FormalParameter> parameters;
};

bool IsArgumentSeparator(const verible::Symbol &symbol) {
  const auto *leaf = verible::MaybeLeaf(&symbol);
  return leaf && leaf->get().token_enum() == ',';
}

std::optional<SubroutineSignature> GetSubroutineSignature(
    const SymbolTableNode *definition) {
  if (!definition) return std::nullopt;
  const auto &info = definition->Value();
  const auto *declaration = verible::MaybeNode(info.syntax_origin);
  if (!declaration) return std::nullopt;

  const auto *header = GetSubroutineHeader(declaration);
  if (!header) return std::nullopt;
  const verible::Symbol *group = nullptr;
  if (declaration->MatchesTag(NodeEnum::kFunctionDeclaration)) {
    group = GetFunctionHeaderFormalPortsGroup(*header);
  } else if (declaration->MatchesTag(NodeEnum::kTaskDeclaration)) {
    group = verible::GetSubtreeAsSymbol(*header, NodeEnum::kTaskHeader, 4);
  }
  if (!group) return std::nullopt;

  SubroutineSignature signature{
      .label = verible::StringSpanOfSymbol(*header, *group), .parameters = {}};
  const auto *list =
      verible::GetSubtreeAsNode(*group, NodeEnum::kParenGroup, 1);
  if (!list) return signature;
  for (const auto &child : list->children()) {
    if (!child || IsArgumentSeparator(*child)) continue;
    // Conditional branches can change the declaration order.
    const auto *item = verible::MaybeNode(child.get());
    if (!item || !item->MatchesTag(NodeEnum::kPortItem)) return std::nullopt;
    const auto *name = GetIdentifierFromTaskFunctionPortItem(*item);
    if (!name) return std::nullopt;
    signature.parameters.push_back(
        {name->get().text(), verible::StringSpanOfSymbol(*item)});
  }
  return signature;
}

std::string EscapeSnippetText(std::string_view text) {
  std::string escaped;
  for (const char ch : text) {
    if (ch == '\\' || ch == '$' || ch == '}') escaped += '\\';
    escaped += ch;
  }
  return escaped;
}

void AppendCallCompletion(const SymbolTableNode *definition, bool snippets,
                          verible::lsp::CompletionItem &item) {
  const auto signature =
      snippets ? GetSubroutineSignature(definition) : std::nullopt;
  if (!signature || signature->parameters.empty()) {
    item.textEdit.newText += "()";
    return;
  }

  std::string snippet = EscapeSnippetText(item.textEdit.newText) + '(';
  for (size_t i = 0; i < signature->parameters.size(); ++i) {
    if (i > 0) snippet += ", ";
    const auto name = signature->parameters[i].name;
    absl::StrAppend(&snippet, "${", i + 1, ":", EscapeSnippetText(name));
    if (name.starts_with('\\')) snippet += ' ';
    snippet += '}';
  }
  item.textEdit.newText = snippet + ")$0";
  item.insertTextFormat =
      static_cast<int>(verible::lsp::InsertTextFormat::kSnippet);
  item.has_insertTextFormat = true;
}

struct CallArgument {
  size_t slot = 0;
  const verible::TokenInfo *separator = nullptr;
  const verible::Symbol *expression = nullptr;
};

const verible::SyntaxTreeLeaf *GetNamedArgument(const CallArgument &argument) {
  const auto *expression = verible::MaybeNode(argument.expression);
  if (!expression || !expression->MatchesTag(NodeEnum::kParamByName))
    return nullptr;
  return verible::GetSubtreeAsLeaf(*expression, NodeEnum::kParamByName, 1);
}

std::optional<size_t> MatchFormalParameter(const SubroutineSignature &signature,
                                           const CallArgument &argument) {
  if (const auto *name = GetNamedArgument(argument)) {
    for (size_t i = 0; i < signature.parameters.size(); ++i) {
      if (signature.parameters[i].name == name->get().text()) return i;
    }
    return std::nullopt;
  }
  if (argument.slot >= signature.parameters.size()) return std::nullopt;
  return argument.slot;
}

std::optional<std::vector<CallArgument>> GetCallArguments(
    const verible::SyntaxTreeNode &parentheses) {
  std::vector<CallArgument> arguments(1);
  const auto *list =
      verible::GetSubtreeAsNode(parentheses, NodeEnum::kParenGroup, 1);
  if (!list) return arguments;
  for (const auto &child : list->children()) {
    if (!child) continue;
    if (IsArgumentSeparator(*child)) {
      arguments.push_back(
          {.slot = arguments.size(),
           .separator = &verible::SymbolCastToLeaf(*child).get()});
    } else {
      const auto *first = verible::GetLeftmostLeaf(*child);
      if (first && IsPreprocessorKeyword(static_cast<verilog_tokentype>(
                       first->get().token_enum()))) {
        return std::nullopt;
      }
      arguments.back().expression = child.get();
    }
  }
  return arguments;
}

const CallArgument &FindCallArgument(const std::vector<CallArgument> &arguments,
                                     const verible::TextStructureView &text,
                                     verible::LineColumn cursor) {
  for (size_t i = 1; i < arguments.size(); ++i) {
    if (cursor < text.GetRangeForToken(*arguments[i].separator).end) {
      return arguments[i - 1];
    }
  }
  return arguments.back();
}

std::optional<SubroutineCall> FindSubroutineCall(
    const verible::TextStructureView &text, verible::LineColumn cursor) {
  const auto *root = verible::MaybeNode(text.SyntaxTree().get());
  if (!root) return std::nullopt;

  std::optional<SubroutineCall> innermost;
  verible::LineColumn innermost_start{};
  ForEachSubroutineCall(*root, [&](SubroutineCall call) {
    const auto range =
        text.GetRangeForText(verible::StringSpanOfSymbol(call.parentheses));
    if (range.start < cursor && cursor < range.end &&
        (!innermost || innermost_start < range.start)) {
      innermost.emplace(call);
      innermost_start = range.start;
    }
  });
  return innermost;
}

std::optional<verible::lsp::SignatureHelp> MakeSignatureHelp(
    const SymbolTableNode *definition, const SubroutineCall &call,
    const verible::TextStructureView &text, verible::LineColumn cursor) {
  const auto signature = GetSubroutineSignature(definition);
  if (!signature) return std::nullopt;

  verible::lsp::SignatureInformation information{
      .label = std::string(signature->label)};
  for (const auto &formal : signature->parameters) {
    information.parameters.push_back({.label = std::string(formal.label)});
  }
  verible::lsp::SignatureHelp help{.signatures = {std::move(information)}};
  if (!signature->parameters.empty()) {
    const auto arguments = GetCallArguments(call.parentheses);
    if (!arguments) return std::nullopt;
    const auto active = MatchFormalParameter(
        *signature, FindCallArgument(*arguments, text, cursor));
    if (!active) return std::nullopt;
    help.activeParameter = static_cast<int>(*active);
    help.has_activeParameter = true;
  }
  return help;
}

}  // namespace

std::vector<verible::lsp::InlayHint> SymbolTableHandler::GetInlayHints(
    const verible::lsp::InlayHintParams &params,
    const BufferTrackerContainer &parsed_buffers) {
  const auto *tracker =
      parsed_buffers.FindBufferTrackerOrNull(params.textDocument.uri);
  if (!curr_project_ || !tracker || !tracker->current()) return {};
  const auto buffer = tracker->current();
  const auto &text = buffer->parser().Data();
  const auto *root = verible::MaybeNode(text.SyntaxTree().get());
  if (!root) return {};

  const verible::LineColumnRange requested{
      {params.range.start.line, params.range.start.character},
      {params.range.end.line, params.range.end.character}};
  std::vector<verible::lsp::InlayHint> hints;
  std::shared_ptr<const ProjectSnapshot> snapshot;
  ForEachSubroutineCall(*root, [&](SubroutineCall call) {
    const auto span =
        text.GetRangeForText(verible::StringSpanOfSymbol(call.parentheses));
    if (span.end < requested.start || span.start >= requested.end) return;
    const auto arguments = GetCallArguments(call.parentheses);
    if (!arguments) return;

    std::optional<SubroutineSignature> signature;
    for (const auto &argument : *arguments) {
      if (!argument.expression || GetNamedArgument(argument)) continue;
      const auto actual = verible::StringSpanOfSymbol(*argument.expression);
      const auto anchor = text.GetRangeForText(actual).start;
      if (!requested.PositionInRange(anchor)) continue;
      if (!signature) {
        if (!snapshot) snapshot = GetSnapshot();
        signature = GetSubroutineSignature(
            snapshot->FindDefinitionNode(call.callee.get().text()));
        if (!signature) return;
      }
      const auto formal = MatchFormalParameter(*signature, argument);
      if (!formal) continue;
      const auto name = signature->parameters[*formal].name;
      if (actual == name) continue;
      hints.push_back(
          {.position = {.line = anchor.line, .character = anchor.column},
           .label = std::string(name) + ":",
           .kind = verible::lsp::InlayHintKind::kParameter,
           .has_kind = true,
           .paddingRight = true,
           .has_paddingRight = true});
    }
  });
  std::stable_sort(hints.begin(), hints.end(),
                   [](const auto &left, const auto &right) {
                     return verible::LineColumn{left.position.line,
                                                left.position.character} <
                            verible::LineColumn{right.position.line,
                                                right.position.character};
                   });
  return hints;
}

static const ReferenceComponentNode *FindCompletionReference(
    const ReferenceComponentNode &ref, std::string_view token,
    ReferenceType type) {
  const auto &component = ref.Value();
  if ((component.ref_type == type ||
       (type == ReferenceType::kMemberOfTypeOfParent &&
        component.is_named_parameter)) &&
      component.identifier.data() == token.data() &&
      ref.Value().identifier.size() == token.size()) {
    return &ref;
  }
  for (const auto &child : ref.Children()) {
    if (const auto *match = FindCompletionReference(child, token, type)) {
      return match;
    }
  }
  return nullptr;
}

struct CompletionReference {
  const ReferenceComponentNode &component;
  const SymbolTableNode &context;
};

static std::optional<CompletionReference> FindCompletionReference(
    const SymbolTableNode &root, std::string_view token, ReferenceType type) {
  for (const auto &ref : root.Value().local_references_to_bind) {
    if (const auto *match =
            FindCompletionReference(*ref.components, token, type)) {
      return CompletionReference{*match, root};
    }
  }
  for (const auto &[name, child] : root.Children()) {
    if (const auto match = FindCompletionReference(child, token, type)) {
      return match;
    }
  }
  return std::nullopt;
}

static bool StartsWithAssign(const verible::TokenRange &statement_prefix) {
  for (const auto &token : verible::const_reversed_view(statement_prefix)) {
    const auto kind = static_cast<verilog_tokentype>(token.token_enum());
    if (kind == TK_assign) return true;
    if (kind == ';' || kind == TK_begin || IsEndKeyword(kind)) break;
  }
  return false;
}

// Supply a false arm for each unmatched '?' at the cursor's nesting level.
static std::string MissingConditionalArms(
    const verible::TokenRange &statement_prefix) {
  std::string suffix;
  int depth = 0;
  int colons = 0;
  for (const auto &token : verible::const_reversed_view(statement_prefix)) {
    const auto kind = static_cast<verilog_tokentype>(token.token_enum());
    if (kind == ')' || kind == ']' || kind == '}') {
      ++depth;
    } else if (kind == '(' || kind == '[' || kind == '{') {
      if (depth == 0) break;
      --depth;
    } else if (kind == ';' || kind == TK_begin || IsEndKeyword(kind)) {
      break;
    } else if (depth == 0) {
      if (kind == ':') {
        ++colons;
      } else if (kind == '?') {
        if (colons > 0) {
          --colons;
        } else {
          suffix.append(" : 0");
        }
      }
    }
  }
  return suffix;
}

static bool IsCompletionNameToken(const verible::TokenInfo &token) {
  switch (token.token_enum()) {
    case SymbolIdentifier:
    case EscapedIdentifier:
    case TK_find:
    case TK_find_index:
    case TK_find_first:
    case TK_find_first_index:
    case TK_find_last:
    case TK_find_last_index:
    case TK_unique:
    case TK_unique_index:
    case TK_min:
    case TK_max:
    case TK_sort:
    case TK_rsort:
    case TK_reverse:
    case TK_shuffle:
    case TK_sum:
    case TK_product:
    case TK_and:
    case TK_or:
    case TK_xor:
      return true;
    default:
      return false;
  }
}

static bool IsPackageImportPosition(const verible::TokenRange &prefix,
                                    std::string_view contents, size_t start) {
  const auto reversed = verible::const_reversed_view(prefix);
  auto it = reversed.begin();
  const auto take_token = [&]() -> const verible::TokenInfo * {
    while (it != reversed.end()) {
      const auto &token = *it++;
      const auto kind = static_cast<verilog_tokentype>(token.token_enum());
      if (!IsWhitespace(kind) && !IsComment(kind)) return &token;
    }
    return nullptr;
  };
  const auto is_identifier = [](const verible::TokenInfo *token) {
    return token && IsIdentifierLike(
                        static_cast<verilog_tokentype>(token->token_enum()));
  };

  auto *token = take_token();
  while (token && token->token_enum() == ',') {
    // Walk backwards over a preceding package::name or package::* item.
    const auto *member = take_token();
    const auto *scope = take_token();
    if ((!is_identifier(member) && (!member || member->token_enum() != '*')) ||
        !scope || scope->token_enum() != TK_SCOPE_RES ||
        !is_identifier(take_token())) {
      return false;
    }
    token = take_token();
  }
  return token && token->token_enum() == TK_import &&
         static_cast<size_t>(token->right(contents)) < start;
}

template <typename Collect>
static void CollectImportablePackages(
    const SymbolTableNode &root, const verible::TextStructureView &text,
    const verible::TokenRange &statement_prefix, std::string_view name_prefix,
    VerilogProject *project, std::string_view path, Collect add_package) {
  const auto collect = [&](const SymbolTableNode &scope) {
    for (const auto &[name, symbol] : scope) {
      if (symbol.Value().metatype == SymbolMetaType::kPackage &&
          name.starts_with(name_prefix)) {
        add_package(name, symbol);
      }
    }
  };
  collect(root);
  if (text.SyntaxTree()) return;

  // An unfinished import at EOF can prevent the parser from returning a tree.
  // Index the complete package declarations earlier in the current buffer.
  for (const auto &token : verible::const_reversed_view(statement_prefix)) {
    if (token.token_enum() != TK_endpackage) continue;
    const auto contents = text.Contents();
    const std::shared_ptr<const VerilogAnalyzer> parsed =
        VerilogAnalyzer::AnalyzeAutomaticPreprocessFallback(
            contents.substr(0, token.right(contents)), path);
    const auto relative = project->GetRelativePathToSource(path);
    ParsedVerilogSourceFile local_source(relative, path, parsed);
    auto isolated = project->CreateSnapshot();
    SymbolTable local_table(isolated.get());
    BuildSymbolTable(local_source, &local_table, isolated.get());
    collect(local_table.Root());
    break;
  }
}

// Close lexical scopes left open when the user is typing at EOF.
static void CloseCompletionScopes(const verible::TokenRange &prefix,
                                  std::string *source) {
  std::vector<std::string_view> closers;
  bool prototype = false;
  for (const auto &token : prefix) {
    switch (token.token_enum()) {
      case TK_module:
      case TK_macromodule:
        closers.push_back("endmodule");
        break;
      case TK_interface:
        // Also used in port and virtual interface types.
        if (closers.empty()) closers.push_back("endinterface");
        break;
      case TK_program:
        closers.push_back("endprogram");
        break;
      case TK_package:
        closers.push_back("endpackage");
        break;
      case TK_class:
        if (!prototype) closers.push_back("endclass");
        break;
      case TK_extern:
      case TK_pure:
      case TK_import:
      case TK_export:
      case TK_modport:
      case TK_typedef:
        prototype = true;
        break;
      case ';':
        prototype = false;
        break;
      case TK_function:
        if (!prototype) closers.push_back("endfunction");
        break;
      case TK_task:
        if (!prototype) closers.push_back("endtask");
        break;
      case TK_generate:
        closers.push_back("endgenerate");
        break;
      case TK_begin:
        closers.push_back("end");
        break;
      case TK_case:
      case TK_casex:
      case TK_casez:
      case TK_randcase:
        closers.push_back("endcase");
        break;
      default:
        if (!closers.empty() && token.text() == closers.back() &&
            token.token_enum() != SymbolIdentifier) {
          closers.pop_back();
        }
        break;
    }
  }
  for (const auto closer : verible::reversed_view(closers)) {
    source->append("\n");
    source->append(closer);
  }
}

using verible::lsp::CompletionItemKind;

static bool IsEventDeclaration(const SymbolTableNode &declaration) {
  std::set<const SymbolTableNode *> aliases;
  for (const auto *node = &declaration; node && aliases.insert(node).second;
       node = LookupDeclaredType(*node)) {
    const auto *syntax = node->Value().declared_type.syntax_origin;
    const auto *leaf = syntax ? verible::GetLeftmostLeaf(*syntax) : nullptr;
    if (leaf && leaf->get().token_enum() == TK_event) return true;
  }
  return false;
}

static CompletionItemKind DataCompletionKind(const MemberCandidate &member,
                                             SymbolMetaType owner) {
  const auto &declaration = *member.declaration;
  const auto &info = declaration.Value();
  const auto *syntax = verible::MaybeNode(info.syntax_origin);
  if (syntax && syntax->MatchesTag(NodeEnum::kPrimitiveGateInstance)) {
    return CompletionItemKind::kModule;
  }
  if (syntax && syntax->MatchesTag(NodeEnum::kGateInstance)) {
    const auto *type = LookupDeclaredType(declaration);
    if (type == nullptr) return CompletionItemKind::kText;
    if (type->Value().metatype == SymbolMetaType::kInterface) {
      return CompletionItemKind::kInterface;
    }
    return CompletionItemKind::kModule;
  }
  if (member.is_forwarded || owner == SymbolMetaType::kModport ||
      owner == SymbolMetaType::kClocking) {
    return CompletionItemKind::kField;
  }
  if (info.is_port_identifier || info.is_ansi_port) {
    return CompletionItemKind::kProperty;
  }
  if (info.declared_type.is_const) return CompletionItemKind::kConstant;
  if (IsEventDeclaration(declaration)) return CompletionItemKind::kEvent;
  if (owner == SymbolMetaType::kClass || owner == SymbolMetaType::kStruct ||
      owner == SymbolMetaType::kUnion) {
    return CompletionItemKind::kField;
  }
  return CompletionItemKind::kVariable;
}

static CompletionItemKind TypeAliasCompletionKind(
    const SymbolTableNode &declaration) {
  std::set<const SymbolTableNode *> seen;
  for (const auto *type = &declaration; type && seen.insert(type).second;
       type = LookupDeclaredType(*type)) {
    switch (type->Value().metatype) {
      case SymbolMetaType::kEnumType:
        return CompletionItemKind::kEnum;
      case SymbolMetaType::kStruct:
      case SymbolMetaType::kUnion:
        return CompletionItemKind::kStruct;
      case SymbolMetaType::kClass:
        return CompletionItemKind::kClass;
      case SymbolMetaType::kInterface:
        return CompletionItemKind::kInterface;
      case SymbolMetaType::kTypeAlias:
        break;
      default:
        return CompletionItemKind::kReference;
    }
  }
  return CompletionItemKind::kReference;
}

static CompletionItemKind GetCompletionKind(const MemberCandidate &member) {
  if (!member.declaration) return CompletionItemKind::kMethod;
  const auto &declaration = *member.declaration;
  const auto &info = declaration.Value();
  const auto owner = declaration.Parent()->Value().metatype;
  switch (info.metatype) {
    case SymbolMetaType::kEnumConstant:
      return CompletionItemKind::kEnumMember;
    case SymbolMetaType::kTypeAlias:
      return TypeAliasCompletionKind(declaration);
    case SymbolMetaType::kDataNetVariableInstance:
      return DataCompletionKind(member, owner);
    case SymbolMetaType::kGenvar:
      return CompletionItemKind::kVariable;
    case SymbolMetaType::kParameter:
      return info.is_type_parameter ? CompletionItemKind::kTypeParameter
                                    : CompletionItemKind::kConstant;
    case SymbolMetaType::kFunction:
      return CompletionItemKind::kFunction;
    case SymbolMetaType::kTask:
      return owner == SymbolMetaType::kPackage ? CompletionItemKind::kFunction
                                               : CompletionItemKind::kMethod;
    case SymbolMetaType::kEnumType:
      return CompletionItemKind::kEnum;
    case SymbolMetaType::kStruct:
    case SymbolMetaType::kUnion:
      return CompletionItemKind::kStruct;
    case SymbolMetaType::kClass:
      return CompletionItemKind::kClass;
    case SymbolMetaType::kModule:
    case SymbolMetaType::kPackage:
    case SymbolMetaType::kClocking:
    case SymbolMetaType::kGenerate:
    case SymbolMetaType::kGenerateLoop:
    case SymbolMetaType::kProceduralBlock:
      return CompletionItemKind::kModule;
    case SymbolMetaType::kInterface:
    case SymbolMetaType::kModport:
      return CompletionItemKind::kInterface;
    case SymbolMetaType::kProperty:
    case SymbolMetaType::kConstraint:
    case SymbolMetaType::kCoverageBin:
    case SymbolMetaType::kCoverageItem:
      return CompletionItemKind::kProperty;
    case SymbolMetaType::kSequence:
    case SymbolMetaType::kAssertion:
      return CompletionItemKind::kReference;
    case SymbolMetaType::kCovergroup:
      return owner == SymbolMetaType::kClass ? CompletionItemKind::kField
                                             : CompletionItemKind::kClass;
    default:
      return CompletionItemKind::kText;
  }
}

static std::string_view CompletionSourceText(const verible::Symbol *syntax) {
  return syntax ? verible::StringSpanOfSymbol(*syntax) : std::string_view{};
}

static std::string_view AggregateTypePrefix(const SymbolTableNode *type) {
  return type ? GetAggregateTypeHeader(type->Value().syntax_origin)
              : std::string_view{};
}

std::vector<std::string_view> GetLeadingDeclarationComments(
    const SymbolInfo &info, std::string_view declaration) {
  const auto *text =
      info.file_origin ? info.file_origin->GetTextStructure() : nullptr;
  return text ? GetLeadingDeclarationComments(*text, declaration)
              : std::vector<std::string_view>{};
}

std::vector<std::string_view> GetLeadingDeclarationComments(
    const verible::TextStructureView &text, std::string_view declaration) {
  if (declaration.empty() || !text.ContainsText(declaration)) return {};
  const auto contents = text.Contents();
  const auto start = declaration.data() - contents.data();
  const auto before = text.TokenRangeSpanningOffsets(0, start);
  std::vector<std::string_view> leading;
  size_t next = start;
  for (const auto &token : verible::const_reversed_view(before)) {
    const auto kind = static_cast<verilog_tokentype>(token.token_enum());
    if (IsWhitespace(kind)) continue;
    if (!IsComment(kind)) break;
    const auto left = token.left(contents);
    const auto right = token.right(contents);
    if (static_cast<size_t>(right) > next) break;
    const auto gap = contents.substr(right, next - right);
    if (!absl::StripAsciiWhitespace(gap).empty() ||
        std::count(gap.begin(), gap.end(), '\n') > 1) {
      break;
    }
    const auto line_start = contents.rfind('\n', left == 0 ? 0 : left - 1);
    const auto indent_start =
        line_start == std::string_view::npos ? 0 : line_start + 1;
    if (indent_start > static_cast<size_t>(left) ||
        !absl::StripAsciiWhitespace(
             contents.substr(indent_start, left - indent_start))
             .empty()) {
      break;
    }
    leading.push_back(token.text());
    next = left;
  }
  std::reverse(leading.begin(), leading.end());
  return leading;
}

static void AppendCompletionComments(const SymbolInfo &info,
                                     std::string_view declaration,
                                     std::string *documentation) {
  const auto *text =
      info.file_origin ? info.file_origin->GetTextStructure() : nullptr;
  if (!text || !text->ContainsText(declaration)) return;
  for (const auto comment : GetLeadingDeclarationComments(info, declaration)) {
    absl::StrAppend(documentation, "\n\n",
                    verible::StripCommentAndSpacePadding(comment));
  }
  const auto contents = text->Contents();
  const auto end = declaration.data() - contents.data() + declaration.size();
  const auto following = text->TokenRangeSpanningOffsets(end, contents.size());
  bool allow_enum_separator = info.metatype == SymbolMetaType::kEnumConstant;
  for (const auto &token : following) {
    const auto gap = contents.substr(end, token.left(contents) - end);
    if (absl::StrContains(gap, '\n')) break;
    const auto kind = static_cast<verilog_tokentype>(token.token_enum());
    if (IsWhitespace(kind)) continue;
    if (allow_enum_separator && kind == ',') {
      allow_enum_separator = false;
      continue;
    }
    if (IsComment(kind)) {
      absl::StrAppend(documentation, "\n\n",
                      verible::StripCommentAndSpacePadding(token.text()));
    }
    break;
  }
}

static void AddCompletionMetadata(
    const SymbolTableNode &symbol,
    SymbolTableHandler::CompletionCapabilities capabilities,
    verible::lsp::CompletionItem *item, bool type_as_detail = false) {
  const auto &info = symbol.Value();
  const auto *owner = symbol.Parent();
  const auto &owner_info = owner->Value();
  std::string_view description = owner_info.defining_typedef;
  if (description.empty() && owner->Key() && !owner->Key()->starts_with('%')) {
    description = *owner->Key();
  }
  const verible::Symbol *syntax =
      info.declaration_syntax ? info.declaration_syntax : info.syntax_origin;
  std::string_view declaration;
  std::string label_detail;
  const auto &type = info.declared_type;
  switch (info.metatype) {
    case SymbolMetaType::kGenvar:
      label_detail = "genvar";
      break;
    case SymbolMetaType::kEnumConstant:
      // Enum constants are nested under the anonymous enum symbol.
      description = owner_info.defining_typedef;
      break;
    case SymbolMetaType::kParameter:
      description = "parameter";
      if (info.declaration_syntax) {
        const auto keyword =
            CompletionSourceText(info.declaration_syntax->front().get());
        if (!keyword.empty()) description = keyword;
      }
      break;
    case SymbolMetaType::kDataNetVariableInstance: {
      auto written_type = CompletionSourceText(type.syntax_origin);
      if (written_type.empty()) {
        for (const auto *specification : type.type_specifications) {
          written_type = CompletionSourceText(specification);
          if (!written_type.empty()) break;
        }
      }
      const auto *declared_type = LookupDeclaredType(symbol);
      if (declared_type && declared_type->Key()->starts_with('%')) {
        const auto prefix = AggregateTypePrefix(declared_type);
        if (!prefix.empty()) written_type = prefix;
      }
      label_detail = written_type;
      if (const auto dimensions =
              CompletionSourceText(type.unpacked_dimensions);
          !dimensions.empty()) {
        absl::StrAppend(&label_detail, label_detail.empty() ? "" : " ",
                        dimensions);
      }
      if (!type.direction.empty()) {
        description = type.direction;
      } else if (info.is_ansi_port || info.is_port_identifier) {
        description = "port";
      } else if (owner_info.metatype == SymbolMetaType::kModule &&
                 item->kind ==
                     static_cast<int>(CompletionItemKind::kVariable)) {
        description = "local";
      }
      break;
    }
    case SymbolMetaType::kTypeAlias: {
      const auto *declared_type = LookupDeclaredType(symbol);
      label_detail = declared_type && declared_type->Value().defining_typedef ==
                                          *symbol.Key()
                         ? AggregateTypePrefix(declared_type)
                         : CompletionSourceText(type.syntax_origin);
      break;
    }
    case SymbolMetaType::kFunction:
    case SymbolMetaType::kTask: {
      const verible::Symbol *ports = nullptr;
      const auto *node = verible::MaybeNode(syntax);
      if (node && node->MatchesTagAnyOf({NodeEnum::kFunctionDeclaration,
                                         NodeEnum::kFunctionPrototype})) {
        syntax = node->front().get();
        if (syntax) ports = GetFunctionHeaderFormalPortsGroup(*syntax);
      } else if (node && node->MatchesTagAnyOf({NodeEnum::kTaskDeclaration,
                                                NodeEnum::kTaskPrototype})) {
        syntax = node->front().get();
        if (syntax) {
          ports =
              verible::GetSubtreeAsSymbol(*syntax, NodeEnum::kTaskHeader, 4);
        }
      }
      label_detail = CompletionSourceText(ports);
      if (!ports && symbol.begin() == symbol.end()) label_detail = "()";
      if (info.metatype == SymbolMetaType::kTask &&
          owner_info.metatype != SymbolMetaType::kPackage &&
          owner_info.metatype != SymbolMetaType::kClass) {
        description = "task";
      } else if (description.empty()) {
        description = SymbolMetaTypeAsString(info.metatype);
      }
      break;
    }
    case SymbolMetaType::kModule:
    case SymbolMetaType::kInterface:
    case SymbolMetaType::kClass:
      if (const auto *node = verible::MaybeNode(syntax)) {
        syntax = node->front().get();
      }
      if (description.empty()) {
        description = SymbolMetaTypeAsString(info.metatype);
      }
      break;
    case SymbolMetaType::kPackage:
      if (const auto *node = verible::MaybeNode(syntax)) {
        declaration = verible::StringSpanOfSymbol(*node->front(), *(*node)[3]);
      }
      description = "package";
      break;
    default:
      break;
  }
  if (info.initializer) {
    label_detail = absl::StrCat("= ", CompletionSourceText(info.initializer));
  }
  // VS Code renders the label detail directly after the label.
  if (!label_detail.empty() && label_detail.front() != '(') {
    label_detail.insert(0, 1, ' ');
  }
  std::replace(label_detail.begin(), label_detail.end(), '\n', ' ');
  std::replace(label_detail.begin(), label_detail.end(), '\r', ' ');
  if (capabilities.label_details &&
      (!label_detail.empty() || !description.empty())) {
    item->has_labelDetails = true;
    item->labelDetails.detail = label_detail;
    item->labelDetails.has_detail = !label_detail.empty();
    item->labelDetails.description = description;
    item->labelDetails.has_description = !description.empty();
  }

  if (declaration.empty()) declaration = CompletionSourceText(syntax);
  if (declaration.empty()) return;
  item->detail = type_as_detail && label_detail.starts_with(' ')
                     ? label_detail.substr(1)
                     : std::string(declaration);
  item->has_detail = true;
  std::string documentation(declaration);
  if (capabilities.markdown) {
    std::string fence = "```";
    while (absl::StrContains(declaration, fence)) fence += '`';
    documentation =
        absl::StrCat(fence, "systemverilog\n", declaration, "\n", fence);
  }
  AppendCompletionComments(info, declaration, &documentation);
  if (info.metatype == SymbolMetaType::kEnumConstant && !description.empty()) {
    absl::StrAppend(&documentation, "\n\nEnum typedef ", description);
  }
  item->documentation =
      capabilities.markdown
          ? nlohmann::json{{"kind", "markdown"},
                           {"value", std::move(documentation)}}
          : nlohmann::json(std::move(documentation));
  item->has_documentation = true;
}

// Repair punctuation in a private copy of the statement around the cursor.
// The callee and argument text before the cursor retain their original offsets.
static std::optional<std::string> RepairSubroutineCall(
    const verible::TextStructureView &text, verible::LineColumn cursor) {
  if (cursor.line < 0 || cursor.column < 0 ||
      static_cast<size_t>(cursor.line) >= text.Lines().size()) {
    return std::nullopt;
  }
  const auto line = text.Lines()[cursor.line];
  if (cursor.column > verible::utf8_len(line)) return std::nullopt;
  const auto contents = text.Contents();
  const size_t line_end =
      text.GetLineColumnMap().OffsetAtLine(cursor.line) + line.size();
  const size_t offset =
      line_end - verible::utf8_substr(line, cursor.column).size();
  size_t insertion = offset;
  std::string closers;
  const auto balance = [&closers](int kind) {
    switch (kind) {
      case '(':
        closers.push_back(')');
        break;
      case '[':
        closers.push_back(']');
        break;
      case '{':
        closers.push_back('}');
        break;
      case ')':
      case ']':
      case '}':
        if (!closers.empty() && closers.back() == kind) closers.pop_back();
        break;
      case ';':
      case TK_begin:
      case TK_end:
        closers.clear();
        break;
    }
  };
  const auto prefix = text.TokenRangeSpanningOffsets(0, offset);
  for (const auto &token : prefix) {
    if (const size_t end = token.right(contents); end > offset) {
      if (end > line_end ||
          IsComment(static_cast<verilog_tokentype>(token.token_enum()))) {
        return std::nullopt;
      }
      insertion = end;
    }
    balance(token.token_enum());
  }
  if (closers.find(')') == std::string::npos) return std::nullopt;

  auto boundary = yyToken_EOF;
  for (const auto &token :
       text.TokenRangeSpanningOffsets(insertion, contents.size())) {
    const auto kind = static_cast<verilog_tokentype>(token.token_enum());
    if (IsWhitespace(kind) || IsComment(kind)) continue;
    if (kind == ';' || IsEndKeyword(kind) || kind == yyToken_EOF ||
        static_cast<size_t>(token.left(contents)) >= line_end) {
      boundary = kind;
      break;
    }
    balance(kind);
    insertion = token.right(contents);
  }

  std::string suffix(closers.rbegin(), closers.rend());
  if (boundary != ';') suffix.push_back(';');
  if (suffix.empty()) return std::nullopt;
  std::string source(contents);
  source.insert(insertion, suffix);
  if (boundary == yyToken_EOF) CloseCompletionScopes(prefix, &source);
  return source;
}

std::optional<verible::lsp::SignatureHelp> SymbolTableHandler::GetSignatureHelp(
    const verible::lsp::TextDocumentPositionParams &params,
    const BufferTrackerContainer &parsed_buffers) {
  const auto *tracker =
      parsed_buffers.FindBufferTrackerOrNull(params.textDocument.uri);
  if (!curr_project_ || !tracker || !tracker->current()) return std::nullopt;
  const auto buffer = tracker->current();
  const auto &text = buffer->parser().Data();
  const verible::LineColumn cursor{params.position.line,
                                   params.position.character};
  if (const auto call = FindSubroutineCall(text, cursor)) {
    return MakeSignatureHelp(FindDefinitionNode(call->callee.get().text()),
                             *call, text, cursor);
  }
  if (buffer->parsed_successfully()) return std::nullopt;
  const auto source = RepairSubroutineCall(text, cursor);
  if (!source) return std::nullopt;

  const auto path = LSPUriToPath(params.textDocument.uri);
  const std::shared_ptr<const VerilogAnalyzer> recovered =
      VerilogAnalyzer::AnalyzeAutomaticPreprocessFallback(*source, path);
  const auto &recovered_text = recovered->Data();
  const auto call = FindSubroutineCall(recovered_text, cursor);
  if (!call) return std::nullopt;

  ReconcileProject();
  const auto relative = curr_project_->GetRelativePathToSource(path);
  ParsedVerilogSourceFile replacement(relative, path, recovered);
  auto isolated = curr_project_->CreateSnapshot();
  SymbolTable temporary_table(isolated.get());
  std::vector<absl::Status> diagnostics;
  temporary_table.Build(&diagnostics, &replacement, cancel_);
  temporary_table.Resolve(&diagnostics, cancel_);
  if (cancel_ && cancel_()) return std::nullopt;
  return MakeSignatureHelp(
      ScanSymbolTreeForDefinition(&temporary_table.Root(),
                                  call->callee.get().text()),
      *call, recovered_text, cursor);
}

verible::lsp::Position SymbolTableHandler::PositionAtOffset(
    const verible::TextStructureView &text, size_t offset) {
  const auto &line_map = text.GetLineColumnMap();
  const int line = line_map.LineAtOffset(offset);
  const size_t line_start = line_map.OffsetAtLine(line);
  const auto prefix = text.Contents().substr(line_start, offset - line_start);

  return {.line = line, .character = verible::utf16_len(prefix)};
}

static std::optional<verible::LineColumn> FromLspPosition(
    const verible::TextStructureView &text, verible::lsp::Position position) {
  if (position.line < 0 || position.character < 0 ||
      static_cast<size_t>(position.line) >= text.Lines().size()) {
    return std::nullopt;
  }
  const auto line = text.Lines()[position.line];
  const auto byte = verible::utf16_column_to_byte(line, position.character);
  if (!byte) return std::nullopt;
  return verible::LineColumn{position.line,
                             verible::utf8_len(line.substr(0, *byte))};
}

std::vector<verible::lsp::CompletionItem> SymbolTableHandler::Complete(
    const verible::lsp::CompletionParams &params,
    const BufferTrackerContainer &parsed_buffers,
    CompletionCapabilities capabilities,
    const std::function<bool()> &obsolete) {
  if (obsolete()) return {};
  const auto *tracker =
      parsed_buffers.FindBufferTrackerOrNull(params.textDocument.uri);
  if (!curr_project_ || !tracker) return {};
  const auto buffer = tracker->current();
  if (!buffer) return {};

  const auto &text = buffer->parser().Data();
  const auto position = FromLspPosition(text, params.position);
  if (!position) return {};
  const auto cursor = *position;
  const auto line = text.Lines()[cursor.line];

  const auto is_name = [](const verible::TokenInfo &token) {
    return IsCompletionNameToken(token) ||
           IsIdentifierLike(static_cast<verilog_tokentype>(token.token_enum()));
  };
  auto token = text.FindTokenAt(cursor);
  if ((IsComment(static_cast<verilog_tokentype>(token.token_enum())) &&
       text.GetRangeForToken(token).start < cursor) ||
      token.token_enum() == TK_StringLiteral) {
    return {};
  }
  if (!is_name(token) && cursor.column > 0) {
    token = text.FindTokenAt({cursor.line, cursor.column - 1});
  }
  const bool has_name = is_name(token);
  const bool has_member = IsCompletionNameToken(token);
  const auto range = has_name ? text.GetRangeForToken(token)
                              : verible::LineColumnRange{cursor, cursor};
  if (range.start.line != cursor.line || range.end.line != cursor.line ||
      cursor < range.start || range.end < cursor) {
    return {};
  }
  const auto offset = [&](const verible::LineColumn &position) {
    return text.GetLineColumnMap().OffsetAtLine(position.line) + line.size() -
           verible::utf8_substr(line, position.column).size();
  };
  const auto contents = text.Contents();
  const auto start = offset(range.start);
  const auto statement_prefix = text.TokenRangeSpanningOffsets(0, start);
  auto preceding_kind = yyToken_EOF;
  auto preceding_offset = start;
  for (const auto &previous : verible::const_reversed_view(statement_prefix)) {
    const auto kind = static_cast<verilog_tokentype>(previous.token_enum());
    if (IsWhitespace(kind)) continue;
    if (static_cast<size_t>(previous.right(contents)) > start) return {};
    if (IsComment(kind)) continue;
    preceding_kind = kind;
    preceding_offset = previous.left(contents);
    break;
  }
  const bool after_dot = preceding_kind == '.';
  const bool after_scope = preceding_kind == TK_SCOPE_RES;
  const bool package_import =
      (preceding_kind == TK_import || preceding_kind == ',') &&
      IsPackageImportPosition(statement_prefix, contents, start);
  const bool package_trigger = params.has_context &&
                               params.context.has_triggerCharacter &&
                               (params.context.triggerCharacter == " " ||
                                params.context.triggerCharacter == ",");
  if (!package_import &&
      (package_trigger || (has_name && !has_member) ||
       (!after_dot && !after_scope && !has_member && preceding_kind != '=' &&
        preceding_kind != '(' && preceding_kind != ',' &&
        preceding_kind != TK_return))) {
    return {};
  }
  const auto reference_type = after_dot ? ReferenceType::kMemberOfTypeOfParent
                              : after_scope ? ReferenceType::kDirectMember
                                            : ReferenceType::kUnqualified;

  bool named_association = false;
  if (after_dot) {
    const auto receiver_prefix =
        text.TokenRangeSpanningOffsets(0, preceding_offset);
    for (const auto &previous : verible::const_reversed_view(receiver_prefix)) {
      const auto kind = static_cast<verilog_tokentype>(previous.token_enum());
      if (IsWhitespace(kind) || IsComment(kind)) continue;
      named_association = kind == '(' || kind == ',';
      break;
    }
  }
  const auto original_member_end = offset(range.end);
  const auto length = original_member_end - start;
  const verible::lsp::Range edit_range{
      .start = PositionAtOffset(text, start),
      .end = PositionAtOffset(text, original_member_end),
  };
  const bool needs_escape_terminator =
      original_member_end == contents.size() ||
      !IsWhitespace(static_cast<verilog_tokentype>(
          text.FindTokenAt(range.end).token_enum()));
  const auto prefix = contents.substr(start, offset(cursor) - start);
  const auto line_start = offset({cursor.line, 0});
  const auto following_tokens =
      text.TokenRangeSpanningOffsets(original_member_end, contents.size());
  auto next_kind = yyToken_EOF;
  bool next_on_later_line = false;
  for (const auto &next : following_tokens) {
    auto kind = static_cast<verilog_tokentype>(next.token_enum());
    if (IsWhitespace(kind) || IsComment(kind)) continue;
    // After a dot, the lexer treats keywords as identifiers. Re-lex this
    // token on its own to detect a block terminator after a missing semicolon.
    if (kind == SymbolIdentifier) {
      VerilogLexer lexer(next.text());
      kind = static_cast<verilog_tokentype>(lexer.DoNextToken().token_enum());
    }
    next_kind = kind;
    next_on_later_line =
        static_cast<size_t>(next.left(contents)) >= line_start + line.size();
    break;
  }
  if (package_import) {
    if (next_kind == TK_StringLiteral) return {};  // DPI import
    const auto snapshot = GetSnapshot();
    if (obsolete()) return {};
    std::map<std::string, verible::lsp::CompletionItem> packages;
    CollectImportablePackages(
        snapshot->table().Root(), text, statement_prefix, prefix,
        curr_project_.get(), LSPUriToPath(params.textDocument.uri),
        [&](std::string_view name, const SymbolTableNode &symbol) {
          auto [entry, inserted] = packages.try_emplace(std::string(name));
          if (!inserted) return;
          auto &item = entry->second;
          item.label = name;
          item.kind = static_cast<int>(CompletionItemKind::kModule);
          item.sortText = name;
          item.textEdit = {.range = edit_range, .newText = std::string(name)};
          if (name.starts_with('\\') && needs_escape_terminator) {
            item.textEdit.newText.push_back(' ');
          }
          AddCompletionMetadata(symbol, capabilities, &item);
        });
    std::vector<verible::lsp::CompletionItem> items;
    items.reserve(packages.size());
    for (auto &entry : packages) items.push_back(std::move(entry.second));
    return items;
  }
  if (!after_dot && !after_scope &&
      (next_kind == '.' || next_kind == TK_SCOPE_RES)) {
    return {};
  }
  const auto make_items = [&](const CompletionReference &reference)
      -> std::optional<std::vector<verible::lsp::CompletionItem>> {
    std::vector<verible::lsp::CompletionItem> items;
    if (obsolete()) return items;
    const auto *receiver = reference.component.Parent();
    const auto *qualifier =
        receiver ? receiver->Value().resolved_symbol : nullptr;
    if ((after_dot && !receiver) || (after_scope && !qualifier)) return items;
    const auto &component = reference.component.Value();
    if (named_association && !component.is_named_port &&
        !component.is_named_parameter) {
      return items;
    }
    const auto candidates =
        named_association ? GetNamedAssociationCandidates(reference.component)
        : after_dot       ? GetMemberCandidates(*receiver, reference.context)
                    : GetScopeCompletionCandidates(reference.context, component,
                                                   qualifier, prefix);
    // A routine name can also appear in an import, a type, or a path into
    // the routine's scope. Keep those references and existing calls intact.
    const bool call_position =
        !named_association && !component.is_type_reference &&
        !(receiver &&
          receiver->Value().ref_type == ReferenceType::kPackageImport) &&
        next_kind != '(' && next_kind != '.' && next_kind != TK_SCOPE_RES &&
        next_kind != '[' && next_kind != '=';
    for (const auto &candidate : candidates) {
      const auto name = candidate.name;
      if (!name.starts_with(prefix)) continue;
      const auto kind = GetCompletionKind(candidate);
      // Inside its body, an unqualified function name can refer to the
      // implicit return variable.
      const bool function_result =
          kind == CompletionItemKind::kFunction && !after_dot && !after_scope &&
          (&reference.context == candidate.declaration ||
           reference.context.HasAncestor(candidate.declaration));
      const bool append_call = call_position && !function_result &&
                               (kind == CompletionItemKind::kFunction ||
                                kind == CompletionItemKind::kMethod);
      const bool indexed_scope =
          candidate.declaration && candidate.declaration->Value().metatype ==
                                       SymbolMetaType::kGenerateLoop;
      const bool append_index = indexed_scope && next_kind != '[';
      verible::lsp::CompletionItem item{
          .label = std::string(name),
          .kind = static_cast<int>(kind),
          .sortText = "0" + std::string(name),
          .textEdit = {.range = edit_range, .newText = std::string(name)},
      };
      if (candidate.declaration) {
        const auto &info = candidate.declaration->Value();
        const bool plain_data =
            !after_dot && !after_scope &&
            info.metatype == SymbolMetaType::kDataNetVariableInstance;
        if (plain_data &&
            item.kind == static_cast<int>(CompletionItemKind::kProperty)) {
          const auto owner = candidate.declaration->Parent()->Value().metatype;
          item.kind = static_cast<int>(owner == SymbolMetaType::kFunction ||
                                               owner == SymbolMetaType::kTask
                                           ? CompletionItemKind::kVariable
                                           : CompletionItemKind::kField);
        }
        AddCompletionMetadata(*candidate.declaration, capabilities, &item,
                              plain_data);
      }
      if (name.starts_with('\\') &&
          (needs_escape_terminator || append_call || append_index)) {
        item.textEdit.newText += ' ';
      }
      if (append_call) {
        AppendCallCompletion(candidate.declaration, capabilities.snippets,
                             item);
      }
      if (indexed_scope) {
        item.label += "[]";
        item.filterText = name;
        item.has_filterText = true;
        if (append_index) {
          if (capabilities.snippets) {
            item.textEdit.newText =
                EscapeSnippetText(item.textEdit.newText) + "[$1]$0";
            item.insertTextFormat =
                static_cast<int>(verible::lsp::InsertTextFormat::kSnippet);
            item.has_insertTextFormat = true;
          } else {
            item.textEdit.newText += "[]";
          }
        }
      }
      items.push_back(std::move(item));
    }
    if (!after_dot && !after_scope && component.is_type_reference) {
      constexpr std::string_view keywords[] = {
          "bit",      "byte",      "chandle", "enum",   "event",    "int",
          "integer",  "logic",     "longint", "real",   "realtime", "reg",
          "shortint", "shortreal", "string",  "struct", "time",     "union",
      };
      for (const auto keyword : keywords) {
        if (!keyword.starts_with(prefix)) continue;
        items.push_back({
            .label = std::string(keyword),
            .kind = static_cast<int>(CompletionItemKind::kKeyword),
            .sortText = absl::StrCat("1", keyword),
            .textEdit = {.range = edit_range, .newText = std::string(keyword)},
        });
      }
      // A name on its own line can be parsed as the type of a variable on
      // the next line. Without a matching type, retry with a statement
      // terminator after the name.
      if (items.empty() && next_on_later_line &&
          (next_kind == SymbolIdentifier || next_kind == EscapedIdentifier)) {
        return std::nullopt;
      }
    }
    return items;
  };

  bool retry_as_statement = false;
  if (has_member && text.SyntaxTree()) {
    const auto snapshot = GetSnapshot();
    if (obsolete()) return {};
    if (const auto ref = FindCompletionReference(snapshot->table().Root(),
                                                 contents.substr(start, length),
                                                 reference_type)) {
      if (auto items = make_items(*ref)) return std::move(*items);
      retry_as_statement = true;
    }
  } else {
    ReconcileProject();
  }

  // Fill in the member in a temporary copy so the CST supplies the receiver,
  // including any dimensions and the enclosing lexical scope.
  constexpr std::string_view kPlaceholder = "verible_completion_member";
  std::string source(contents);
  source.replace(start, length, kPlaceholder);
  const auto member_end = start + kPlaceholder.size();
  const auto path = LSPUriToPath(params.textDocument.uri);
  const auto relative = curr_project_->GetRelativePathToSource(path);
  const auto resolve_member = [&](size_t member_start)
      -> std::optional<std::vector<verible::lsp::CompletionItem>> {
    if (obsolete()) return std::vector<verible::lsp::CompletionItem>{};
    const std::shared_ptr<const VerilogAnalyzer> recovered =
        VerilogAnalyzer::AnalyzeAutomaticPreprocessFallback(source, path);
    if (!recovered->Data().SyntaxTree()) return std::nullopt;
    if (obsolete()) return std::vector<verible::lsp::CompletionItem>{};

    ParsedVerilogSourceFile replacement(relative, path, recovered);
    auto isolated = curr_project_->CreateSnapshot();
    SymbolTable completion_table(isolated.get());
    std::vector<absl::Status> diagnostics;
    completion_table.Build(&diagnostics, &replacement, cancel_);
    completion_table.Resolve(&diagnostics, cancel_);
    if (obsolete()) return std::vector<verible::lsp::CompletionItem>{};
    const auto member =
        recovered->Data().Contents().substr(member_start, kPlaceholder.size());
    if (const auto ref = FindCompletionReference(completion_table.Root(),
                                                 member, reference_type)) {
      return make_items(*ref);
    }
    return std::nullopt;
  };

  if (!retry_as_statement) {
    if (auto items = resolve_member(start)) return std::move(*items);
  }

  if (named_association && (next_kind == ')' || next_kind == ',')) {
    // A parameter association needs parentheses even if its value is empty.
    source.insert(member_end, "()");
    if (auto items = resolve_member(start)) return std::move(*items);
    source.erase(member_end, 2);
  }

  // If the user is still inside a call, close its delimiters first. This keeps
  // the completion marker in the caller's expression scope.
  if ((!after_dot && !after_scope) || named_association) {
    if (const auto repaired = RepairSubroutineCall(text, cursor)) {
      auto original = std::move(source);
      source = *repaired;
      source.replace(start, length, kPlaceholder);
      if (auto items = resolve_member(start)) return std::move(*items);
      if (named_association) {
        source.insert(member_end, "()");
        if (auto items = resolve_member(start)) return std::move(*items);
      }
      source = std::move(original);
    }
  }
  if (named_association) return {};

  // A call used as a statement may already have closing parentheses while
  // the user is still typing its semicolon. Terminate it after the call,
  // keeping the placeholder inside the argument list.
  if (next_kind == ')') {
    const verible::TokenInfo *last_close = nullptr;
    const verible::TokenInfo *after_close = nullptr;
    for (const auto &next : following_tokens) {
      const auto kind = static_cast<verilog_tokentype>(next.token_enum());
      if (IsWhitespace(kind) || IsComment(kind)) continue;
      if (kind != ')') {
        after_close = &next;
        break;
      }
      last_close = &next;
    }
    const bool call_at_eof = !after_close || after_close->isEOF();
    if (last_close && (call_at_eof ||
                       IsEndKeyword(static_cast<verilog_tokentype>(
                           after_close->token_enum())) ||
                       (after_close->token_enum() != ';' &&
                        text.GetRangeForToken(*after_close).start.line >
                            text.GetRangeForToken(*last_close).end.line))) {
      source.insert(
          member_end + (last_close->right(contents) - original_member_end),
          ";");
      if (call_at_eof) CloseCompletionScopes(statement_prefix, &source);
      if (auto items = resolve_member(start)) return std::move(*items);
    }
    return {};
  }

  const bool at_eof = next_kind == yyToken_EOF;
  if (at_eof) CloseCompletionScopes(statement_prefix, &source);
  constexpr std::string_view kTerminator = "; ";
  const bool added_terminator =
      next_kind != ';' && next_kind != ',' && next_kind != '=' &&
      (at_eof || IsEndKeyword(next_kind) || next_on_later_line);
  if (added_terminator) {
    source.insert(member_end, kTerminator);
  }
  if (added_terminator || next_kind == ';') {
    const auto suffix = MissingConditionalArms(statement_prefix);
    if (!suffix.empty()) {
      source.insert(member_end, suffix);
      if (auto items = resolve_member(start)) return std::move(*items);
      source.erase(member_end, suffix.size());
    }
  }
  if (added_terminator) {
    if (auto items = resolve_member(start)) return std::move(*items);
  }

  // A continuous assignment with only an lvalue still needs an RHS.
  if (next_kind != '=' && StartsWithAssign(statement_prefix)) {
    source.insert(member_end,
                  added_terminator || next_kind == ';' || next_kind == ','
                      ? " = 0"
                      : " = 0; ");
    return resolve_member(start).value_or(
        std::vector<verible::lsp::CompletionItem>{});
  }

  // A bare member expression is not a module item or a statement. Put it in
  // a condition so the parser retains the receiver in its original scope.
  if ((!added_terminator && next_kind != ';') ||
      preceding_offset <= line_start) {
    return {};
  }
  const verible::TokenInfo *first = nullptr;
  for (const auto &part :
       text.TokenRangeSpanningOffsets(line_start, preceding_offset)) {
    const auto kind = static_cast<verilog_tokentype>(part.token_enum());
    if (kind == ';' || kind == TK_begin) {
      first = nullptr;
    } else if (!first && !IsWhitespace(kind) && !IsComment(kind)) {
      first = &part;
    }
  }
  if (!first ||
      !(IsCompletionNameToken(*first) || first->token_enum() == TK_this ||
        first->token_enum() == TK_super)) {
    return {};
  }
  constexpr std::string_view kCondition = "if (";
  source.replace(member_end, added_terminator ? kTerminator.size() : 0,
                 ") begin end ");
  source.insert(first->left(contents), kCondition);
  return resolve_member(start + kCondition.size())
      .value_or(std::vector<verible::lsp::CompletionItem>{});
}

std::vector<verible::lsp::TextEdit>
SymbolTableHandler::GetPackageQualificationEdits(
    const verible::TextStructureView &text, const verible::lsp::Range &range) {
  if (!curr_project_ || range.end < range.start) return {};
  const auto snapshot = GetSnapshot();

  const auto &tokens = text.GetTokenStreamView();
  const std::string_view contents = text.Contents();

  // The same source token can be indexed in more than one context via
  // includes. Edit it only if all its bindings agree on the qualifier.
  std::map<verible::lsp::Position, std::string_view> qualifiers;
  snapshot->table().Root().ApplyPreOrder([&](const SymbolTableNode &scope) {
    for (const auto &reference : scope.Value().local_references_to_bind) {
      if (reference.Empty()) continue;
      const auto &component = reference.components->Value();
      const std::string_view identifier = component.identifier;
      if (identifier.empty() || !text.ContainsText(identifier)) continue;
      const size_t offset = identifier.data() - contents.data();
      const verible::lsp::Range token_range = {
          .start = PositionAtOffset(text, offset),
          .end = PositionAtOffset(text, offset + identifier.size()),
      };
      if (!verible::lsp::rangeOverlap(range, token_range)) continue;

      // Check the source spelling as well. The symbol table can record a
      // reference as a root even after a special qualifier such as $unit::.
      const auto token = std::lower_bound(tokens.begin(), tokens.end(), offset,
                                          [&](auto candidate, size_t pos) {
                                            return std::cmp_less(
                                                candidate->left(contents), pos);
                                          });
      if (token == tokens.end() ||
          (*token)->text().data() != identifier.data() ||
          (*token)->text().size() != identifier.size()) {
        continue;
      }
      if (token != tokens.begin()) {
        const int preceding = (*std::prev(token))->token_enum();
        if (preceding == TK_SCOPE_RES || preceding == '.') continue;
      }

      const std::string_view package = GetPackageQualifier(component, scope);
      const auto [it, inserted] =
          qualifiers.try_emplace(token_range.start, package);
      if (!inserted && it->second != package) it->second = {};
    }
  });

  std::vector<verible::lsp::TextEdit> edits;
  for (const auto &[position, package] : qualifiers) {
    if (package.empty()) continue;
    // A SystemVerilog escaped identifier needs a whitespace terminator.
    edits.push_back({
        .range = {.start = position, .end = position},
        .newText = std::string(package).append(
            package.starts_with('\\') ? " ::" : "::"),
    });
  }
  return edits;
}

void SymbolTableHandler::Publish(
    std::shared_ptr<const ProjectSnapshot> snapshot) {
  snapshot_ = std::move(snapshot);
  curr_project_ = snapshot_ ? std::shared_ptr<VerilogProject>(
                                  snapshot_, snapshot_->project_.get())
                            : nullptr;
  files_dirty_ = false;
}

std::shared_ptr<const ProjectSnapshot> SymbolTableHandler::Analyze(
    const Changes &changes, const std::function<bool()> &cancel) {
  prepared_ = false;
  cancel_ = cancel;
  if (changes.project) SetProject(changes.project);
  for (const auto &path : changes.disk) ReloadDiskFile(path);
  for (const auto &[path, parser] : changes.overlays)
    UpdateFileContent(path, parser);
  const auto result = GetSnapshot();
  prepared_ = true;
  cancel_ = {};
  return cancel() ? nullptr : result;
}

void SymbolTableHandler::ReconcileProject() {
  if (deferred_ || prepared_) return;
  if (!curr_project_) return;
  if (curr_project_->RefreshDiskFiles()) {
    Invalidate();
    filelist_needs_recheck_ = true;
  }
  LoadProjectFileList(curr_project_->TranslationUnitRoot());
}

std::optional<verible::TokenInfo>
SymbolTableHandler::GetTokenAtTextDocumentPosition(
    const verible::lsp::TextDocumentPositionParams &params,
    const verilog::BufferTrackerContainer &parsed_buffers) const {
  const verilog::BufferTracker *tracker =
      parsed_buffers.FindBufferTrackerOrNull(params.textDocument.uri);
  if (!tracker) {
    VLOG(1) << "Could not find buffer with URI " << params.textDocument.uri;
    return {};
  }
  std::shared_ptr<const ParsedBuffer> parsedbuffer = tracker->current();
  if (!parsedbuffer) {
    VLOG(1) << "Buffer not found among opened buffers:  "
            << params.textDocument.uri;
    return {};
  }
  const verible::TextStructureView &text = parsedbuffer->parser().Data();
  const auto cursor = FromLspPosition(text, params.position);
  if (!cursor) return {};
  return text.FindTokenAt(*cursor);
}

std::optional<verible::lsp::Location>
SymbolTableHandler::GetLocationFromSymbolName(
    std::string_view symbol_name, const VerilogSourceFile *file_origin) {
  // TODO (glatosinski) add iterating over multiple definitions
  if (!file_origin && snapshot_) {
    file_origin = snapshot_->project().LookupFileOrigin(symbol_name);
  }
  if (!file_origin) return std::nullopt;

  verible::lsp::Location location;
  location.uri = PathToLSPUri(file_origin->ResolvedPath());
  const verible::TextStructureView *text_view = file_origin->GetTextStructure();
  if (!text_view->ContainsText(symbol_name)) return std::nullopt;
  const size_t offset = symbol_name.data() - text_view->Contents().data();
  location.range = {
      .start = PositionAtOffset(*text_view, offset),
      .end = PositionAtOffset(*text_view, offset + symbol_name.size())};

  return location;
}

std::vector<verible::lsp::DocumentLink> SymbolTableHandler::FindIncludeLinks(
    std::string_view uri, const BufferTrackerContainer &parsed_buffers) {
  std::vector<verible::lsp::DocumentLink> links;
  if (!curr_project_) return links;
  const auto *tracker =
      parsed_buffers.FindBufferTrackerOrNull(std::string(uri));
  if (!tracker) return links;
  const auto buffer = tracker->current();
  if (!buffer) return links;
  const auto &text = buffer->parser().Data();
  if (!text.SyntaxTree()) return links;
  ReconcileProject();
  for (const auto &include : FindAllPreprocessorInclude(*text.SyntaxTree())) {
    const auto *leaf = GetFileFromPreprocessorInclude(*include.match);
    if (!leaf) continue;
    const auto spelling = leaf->get().text();
    const auto filename = spelling.substr(1, spelling.size() - 2);
    const auto path =
        curr_project_->ResolveIncludePath(filename, spelling.front() == '<');
    if (!path.ok()) continue;
    std::error_code error;
    const auto absolute = std::filesystem::absolute(*path, error);
    if (error) continue;
    links.push_back({RangeFromLineColumn(text.GetRangeForText(filename)),
                     PathToLSPUri(absolute.string()), true});
  }
  return links;
}

std::vector<verible::lsp::Location> SymbolTableHandler::FindDefinitionLocation(
    const verible::lsp::TextDocumentPositionParams &params,
    const verilog::BufferTrackerContainer &parsed_buffers) {
  if (!curr_project_) return {};
  for (const auto &link :
       FindIncludeLinks(params.textDocument.uri, parsed_buffers)) {
    const auto &start = link.range.start;
    const auto &end = link.range.end;
    if (params.position.line == start.line &&
        params.position.character >= start.character &&
        params.position.character < end.character) {
      return {{link.target, {{0, 0}, {0, 0}}}};
    }
  }
  // TODO add iterating over multiple definitions
  const auto snapshot = GetSnapshot();
  if (!snapshot) return {};
  const std::string filepath = LSPUriToPath(params.textDocument.uri);
  std::string relativepath =
      snapshot->project().GetRelativePathToSource(filepath);
  std::optional<verible::TokenInfo> token =
      GetTokenAtTextDocumentPosition(params, parsed_buffers);
  if (!token) return {};
  std::string_view symbol = token->text();

  VLOG(1) << "Looking for symbol:  " << symbol;
  const VerilogSourceFile *reffile =
      snapshot->project().LookupRegisteredFile(relativepath);
  if (!reffile) {
    VLOG(1) << "Unable to lookup " << params.textDocument.uri;
    return {};
  }

  const SymbolTableNode &root = snapshot->table().Root();

  const SymbolTableNode *node = ScanSymbolTreeForDefinition(&root, symbol);
  // Symbol not found
  if (!node) return {};
  std::vector<verible::lsp::Location> locations;
  const std::optional<verible::lsp::Location> location =
      GetLocationFromSymbolName(*node->Key(), node->Value().file_origin);
  if (!location) return {};
  locations.push_back(*location);
  for (const auto &sdef : node->Value().supplement_definitions) {
    const auto loc = GetLocationFromSymbolName(
        sdef, snapshot->project().LookupFileOrigin(sdef));
    if (loc) locations.push_back(*loc);
  }
  return locations;
}

const SymbolTableNode *ProjectSnapshot::FindDefinitionNode(
    std::string_view symbol) const {
  return ScanSymbolTreeForDefinition(&table_.Root(), symbol);
}

const SymbolTableNode *SymbolTableHandler::FindDefinitionNode(
    std::string_view symbol) {
  const auto snapshot = GetSnapshot();
  return snapshot ? snapshot->FindDefinitionNode(symbol) : nullptr;
}

const verible::Symbol *SymbolTableHandler::FindDefinitionSymbol(
    std::string_view symbol) {
  const SymbolTableNode *symbol_table_node = FindDefinitionNode(symbol);
  if (symbol_table_node) return symbol_table_node->Value().syntax_origin;
  return nullptr;
}

// An enum constant has a scope-visible alias and a declaration in the
// anonymous enum scope. Both represent the same source declaration.
static const SymbolTableNode *CanonicalReferenceTarget(
    const SymbolTableNode *symbol) {
  if (symbol != nullptr) {
    if (const auto *target = GetEnumConstantDeclaration(*symbol)) return target;
  }
  return symbol;
}

std::vector<verible::lsp::Location> SymbolTableHandler::FindReferencesLocations(
    const verible::lsp::ReferenceParams &params,
    const verilog::BufferTrackerContainer &parsed_buffers) {
  const auto snapshot = GetSnapshot();
  if (!snapshot) return {};
  std::optional<verible::TokenInfo> token =
      GetTokenAtTextDocumentPosition(params, parsed_buffers);
  if (!token) return {};
  const std::string_view symbol = token->text();
  const SymbolTableNode &root = snapshot->table().Root();
  const SymbolTableNode *node = ScanSymbolTreeForDefinition(&root, symbol);
  if (!node) {
    return {};
  }
  std::vector<verible::lsp::Location> locations;
  CollectReferences(&root, CanonicalReferenceTarget(node), &locations);
  return locations;
}

namespace {

bool SimpleIdentifier(std::string_view name) {
  if (name.empty()) return false;
  VerilogLexer lexer(name);
  const auto &token = lexer.DoNextToken();
  return token.token_enum() == SymbolIdentifier && token.text() == name;
}

// Only a declaration introduces a local. Instances and formal arguments can
// have the same metatype as variables.
bool ProceduralVariable(const SymbolTableNode &target) {
  const auto &info = target.Value();
  const auto *syntax = verible::MaybeNode(info.syntax_origin);
  if (info.metatype != SymbolMetaType::kDataNetVariableInstance || !syntax ||
      !syntax->MatchesTagAnyOf({NodeEnum::kRegisterVariable,
                                NodeEnum::kVariableDeclarationAssignment,
                                NodeEnum::kForInitialization})) {
    return false;
  }
  switch (target.Parent()->Value().metatype) {
    case SymbolMetaType::kProceduralBlock:
    case SymbolMetaType::kLoopScope:
    case SymbolMetaType::kFunction:
    case SymbolMetaType::kTask:
      return true;
    default:
      return false;
  }
}

// Would unqualified lookup reach owner before finding a nearer declaration?
bool ReachesScope(const SymbolTableNode &scope, const SymbolTableNode &owner,
                  std::string_view name) {
  for (auto *current = &scope; current; current = current->Parent()) {
    if (current == &owner) return true;
    if (current->Find(name) != current->end()) return false;
  }
  return false;
}

bool HasInterfaceSyntax(const SymbolInfo &info) {
  const auto *type = verible::MaybeNode(info.declared_type.syntax_origin);
  if (type && type->MatchesTag(NodeEnum::kDataType))
    type = verible::MaybeNode(GetBaseTypeFromDataType(*type));
  if (!type) return false;
  if (type->MatchesTag(NodeEnum::kInterfaceType)) return true;
  // The parser also uses this node for some scope-qualified types.
  return type->MatchesTag(NodeEnum::kInterfacePortHeader) &&
         (type->size() == 1 || (*type)[1]->Tag() == verible::LeafTag('.'));
}

// A typed port or virtual handle can be declared outside the interface.
bool IsInterfaceRename(const SymbolTableNode &target) {
  for (const auto *scope = &target; scope; scope = scope->Parent()) {
    const auto kind = scope->Value().metatype;
    if (kind == SymbolMetaType::kInterface ||
        kind == SymbolMetaType::kClocking || kind == SymbolMetaType::kModport)
      return true;
  }
  const auto *type = LookupDeclaredType(target);
  if (type && (type->Value().metatype == SymbolMetaType::kInterface ||
               type->Value().metatype == SymbolMetaType::kModport))
    return true;
  return HasInterfaceSyntax(target.Value());
}

// Explicit actuals are ordinary references, audited separately. Only an
// implicit connection can use a caller signal without a distinct reference.
bool MayAffectConnections(const SymbolTableNode &instance,
                          const SymbolTableNode &target, std::string_view name,
                          bool is_port) {
  const auto &scope = *instance.Parent();
  const auto &owner = *target.Parent();
  const auto &syntax = *instance.Value().syntax_origin;
  if (is_port) {
    // A potential caller of the selected module needs verified bindings.
    // For another module, the port can only participate as a caller signal.
    const auto *type = instance.Value().declared_type.user_defined_type;
    if (!type || type->Value().resolved_symbol == &owner ||
        type->Value().identifier == *owner.Key())
      return true;
    if (!type->Value().resolved_symbol &&
        !FindAllActualNamedPort(syntax).empty())
      return true;
  }
  const auto old = *target.Key();
  const bool before = ReachesScope(scope, owner, old);
  const bool after = ReachesScope(scope, owner, name);
  if (!before && !after) return false;
  for (const auto &port : FindAllActualNamedPort(syntax)) {
    if (GetActualNamedPortParenGroup(*port.match)) continue;
    const auto *label = GetActualNamedPortName(*port.match);
    if (!label || (before && label->get().text() == old) ||
        (after && label->get().text() == name))
      return true;
  }
  return false;
}

// A shorthand label has two identities. Plan its replacement once, before
// collecting ordinary references (which only see the formal).
struct ConnectionEdit {
  std::string_view span;
  const VerilogSourceFile *file;
  std::string text;
};

absl::StatusOr<std::vector<ConnectionEdit>> PlanConnections(
    const ProjectSnapshot &snapshot, const SymbolTableNode &target,
    std::string_view selected, std::string_view name, bool hierarchy) {
  const auto &owner = *target.Parent();
  const auto old = *target.Key();
  if (owner.Key() && owner.Value().has_conflicting_declaration)
    return absl::FailedPreconditionError(absl::StrCat(
        "Conflicting declarations of ", *owner.Key(),
        ". Check the project file list for duplicate definitions."));
  if (target.Value().is_conditionally_compiled)
    return absl::FailedPreconditionError(
        "Ambiguous module or port declaration");

  bool is_port = false;
  std::vector<ConnectionEdit> edits;
  if (owner.Value().metatype == SymbolMetaType::kModule ||
      owner.Value().metatype == SymbolMetaType::kInterface) {
    const auto ports = ResolveModulePorts(owner);
    if (!ports)
      return absl::FailedPreconditionError(
          "Ambiguous module or port declaration");
    for (const auto &port : *ports) {
      if (port.formal != &target) continue;
      is_port = true;
      if (port.name.data() != old.data())
        edits.push_back(
            {port.name, owner.Value().file_origin, std::string(name)});
    }
  }

  // An included instance may have different implicit actuals in each
  // inclusion context. Even "no change" must agree across contexts.
  std::map<const verible::Symbol *, std::string> expansions;
  absl::Status status;
  snapshot.table().Root().ApplyPreOrder([&](const SymbolTableNode &instance) {
    if (!status.ok()) return;
    const auto &info = instance.Value();
    const auto *syntax = verible::MaybeNode(info.syntax_origin);
    if (!syntax || !syntax->MatchesTag(NodeEnum::kGateInstance)) return;
    const bool module_port =
        is_port && owner.Value().metatype == SymbolMetaType::kModule;
    auto connections =
        ResolvePortConnections(instance, module_port ? &target : nullptr);
    if (!connections && owner.Value().metatype == SymbolMetaType::kModule &&
        !MayAffectConnections(instance, target, name, is_port)) {
      // Record an empty expansion too, so shared headers must still agree.
      connections.emplace();
    }
    if (!connections) {
      status = absl::FailedPreconditionError(
          absl::StrCat("Unresolved or ambiguous instance: ", *instance.Key()));
      return;
    }
    std::string expansion;
    for (const auto &connection : *connections) {
      const bool wildcard = connection.kind == ConnectionKind::kWildcard;
      if (!wildcard && connection.kind != ConnectionKind::kShorthand) continue;
      if (connection.span.data() == selected.data()) {
        status = absl::InvalidArgumentError(
            "Select the port or signal outside the shorthand connection");
        return;
      }
      const auto formal = *connection.formal->Key();
      const auto *actual = connection.implicit_actual;
      const bool change_port = connection.formal == &target;
      const bool change_signal = actual == &target;
      const auto &scope = *instance.Parent();
      // The new spelling must not capture a formerly absent or different
      // actual. Explicit labels have already been excluded from .*.
      if (name != old && formal == name && ReachesScope(scope, owner, name)) {
        status = absl::FailedPreconditionError(
            "New name would change an implicit connection");
        return;
      }
      if (!actual && formal == old && ReachesScope(scope, owner, old)) {
        status = absl::FailedPreconditionError("Uncertain wildcard binding");
        return;
      }
      if (!change_port && !change_signal) continue;
      if (module_port && change_port && wildcard && !actual) {
        // An unmatched wildcard has no explicit label to edit. Leave it
        // unmatched unless the new spelling would introduce a connection.
        const auto next =
            LookupImplicitPortSymbol(scope, name, *instance.Key());
        if (!next.ok() || *next) {
          status = absl::FailedPreconditionError(
              "New name would connect an omitted port");
          return;
        }
        continue;
      }
      // Expanding a wildcard introduces an ordinary reference. Verify that
      // ordinary lookup sees this same actual at the instance site.
      if (wildcard && actual && !change_signal &&
          LookupVisibleSymbol(scope, formal, *instance.Key()) != actual) {
        status = absl::FailedPreconditionError(
            "Explicit connection would bind a different symbol");
        return;
      }
      if ((!actual && !module_port) ||
          (change_signal && !ReachesScope(scope, owner, name))) {
        status = absl::FailedPreconditionError(
            "Cannot preserve the implicit connection");
        return;
      }
      const auto label = change_port ? name : formal;
      // A shorthand still names the formal even if the caller has not
      // declared the actual yet. Preserve that unresolved expression.
      const auto signal = change_signal ? name : formal;
      const auto text = absl::StrCat(label, "(", signal, ")");
      expansion = wildcard ? absl::StrCat(".", text, ", .*") : text;
      edits.push_back({connection.span, info.file_origin, expansion});
    }
    const auto [it, inserted] = expansions.emplace(syntax, expansion);
    if (!inserted && it->second != expansion)
      status = absl::FailedPreconditionError("Conflicting shared connections");
  });
  if (!status.ok()) return status;
  // The symbol table can omit a duplicate instance entirely. A wildcard
  // there has no identifier for the ordinary reference audit to catch.
  for (const auto &[path, file] : snapshot.project()) {
    if (!file->Status().ok() || !file->GetTextStructure())
      return absl::FailedPreconditionError("Incomplete project source");
    const auto &tree = file->GetTextStructure()->SyntaxTree();
    if (!tree) continue;
    for (const auto &gate : FindAllGateInstances(*tree)) {
      if (expansions.count(gate.match)) continue;
      // A bind directive can contain an unindexed instance. For a hierarchy
      // rename, its explicit actuals are covered by the reference audit.
      if (hierarchy) {
        const auto ports = FindAllActualNamedPort(*gate.match);
        if (std::all_of(ports.begin(), ports.end(), [](const auto &port) {
              return GetActualNamedPortParenGroup(*port.match) != nullptr;
            }))
          continue;
      }
      return absl::FailedPreconditionError("Unresolved caller");
    }
  }
  return edits;
}

bool IsSubroutine(const SymbolTableNode &node) {
  return node.Value().metatype == SymbolMetaType::kFunction ||
         node.Value().metatype == SymbolMetaType::kTask;
}

bool IsAssertionDeclaration(const SymbolTableNode &node) {
  return node.Value().metatype == SymbolMetaType::kProperty ||
         node.Value().metatype == SymbolMetaType::kSequence;
}

bool IsFormal(const SymbolTableNode &node) {
  const auto *decl = node.Value().declaration_syntax;
  if (node.Value().metatype != SymbolMetaType::kDataNetVariableInstance ||
      !decl || !node.Parent())
    return false;
  if (IsAssertionDeclaration(*node.Parent()))
    return decl->MatchesTagAnyOf(
        {NodeEnum::kPropertyPortItem, NodeEnum::kSequencePortItem});
  return IsSubroutine(*node.Parent()) &&
         decl->MatchesTagAnyOf(
             {NodeEnum::kPortItem, NodeEnum::kTFPortDeclaration});
}

// A modport prototype has its own declaration tree. Its forwarding reference
// identifies the interface implementation that calls through the view use.
const SymbolTableNode *RenameTarget(const SymbolTableNode *node) {
  if (!node) return nullptr;
  const bool formal = IsFormal(*node);
  const auto *routine = formal ? node->Parent() : node;
  const auto *view = routine->Parent();
  if (!IsSubroutine(*routine) || !view ||
      view->Value().metatype != SymbolMetaType::kModport)
    return CanonicalReferenceTarget(node);
  const auto &members = view->Value().forwarded_members;
  const auto entry = members.find(*routine->Key());
  if (entry == members.end()) return nullptr;
  const auto *impl = entry->second->resolved_symbol;
  if (!impl || impl->Value().metatype != routine->Value().metatype)
    return nullptr;
  if (!formal) return impl;
  const auto arg = impl->Find(*node->Key());
  return arg != impl->end() && IsFormal(arg->second) ? &arg->second : nullptr;
}

// A prototype can repeat a name at a different argument position. Compare
// declaration order, including non-ANSI formals declared in the body.
std::vector<std::string_view> FormalNames(const SymbolTableNode &routine) {
  std::vector<std::string_view> names;
  for (const auto &[name, child] : routine) {
    if (IsFormal(child)) names.push_back(name);
  }
  std::sort(names.begin(), names.end(), [](auto a, auto b) {
    return std::less<const char *>()(a.data(), b.data());
  });
  return names;
}

std::string_view EndLabel(const SymbolTableNode &node) {
  const auto &info = node.Value();
  const auto *decl = verible::MaybeNode(info.syntax_origin);
  if (!decl) return {};
  if (decl && decl->MatchesTag(NodeEnum::kModuleDeclaration)) {
    const auto *label = GetModuleEndLabel(*decl);
    return label ? label->get().text() : std::string_view{};
  }
  if (info.metatype == SymbolMetaType::kClass) {
    const auto *label = GetClassEndLabel(*decl);
    return label ? label->get().text() : std::string_view{};
  }
  if (info.out_of_line_definition) decl = info.out_of_line_definition;
  if (!decl->back()) return {};
  if (!decl->MatchesTagAnyOf(
          {NodeEnum::kFunctionDeclaration, NodeEnum::kTaskDeclaration}) &&
      !decl->MatchesTagAnyOf({NodeEnum::kPropertyDeclaration,
                              NodeEnum::kSequenceDeclaration,
                              NodeEnum::kCovergroupDeclaration}))
    return {};
  const auto *label = verible::GetRightmostLeaf(*decl->back());
  return label ? label->get().text() : std::string_view{};
}

bool IsImplicitCoverpoint(const SymbolTableNode &node) {
  if (node.Value().metatype != SymbolMetaType::kCoverageItem) return false;
  const auto *decl = verible::MaybeNode(node.Value().syntax_origin);
  return decl && decl->MatchesTag(NodeEnum::kCoverPoint) && !(*decl)[1];
}

bool IsVerificationName(const SymbolTableNode &node) {
  switch (node.Value().metatype) {
    case SymbolMetaType::kProperty:
    case SymbolMetaType::kSequence:
    case SymbolMetaType::kAssertion:
    case SymbolMetaType::kCovergroup:
    case SymbolMetaType::kCoverageItem:
    case SymbolMetaType::kCoverageBin:
    case SymbolMetaType::kConstraint:
      return true;
    default:
      return IsFormal(node) && IsAssertionDeclaration(*node.Parent());
  }
}

// A derived constraint with the same name replaces the inherited constraint.
// Include every override, even when the selected occurrence belongs to a leaf.
absl::Status CheckVerificationHierarchy(
    const SymbolTableNode &root, const SymbolTableNode &target,
    std::string_view name, std::set<const SymbolTableNode *> *targets) {
  const auto old = *target.Key();
  const bool constraint =
      target.Value().metatype == SymbolMetaType::kConstraint;
  const auto *owner = target.Parent();
  const auto *family = owner;
  std::set<const SymbolTableNode *> seen;
  for (auto *base = owner; base && seen.insert(base).second;
       base = LookupBaseClass(*base)) {
    if (base->Find(old) != base->end()) family = base;
  }
  absl::Status status;
  root.ApplyPreOrder([&](const SymbolTableNode &scope) {
    if (!status.ok() || scope.Value().metatype != SymbolMetaType::kClass)
      return;
    std::set<const SymbolTableNode *> chain;
    for (auto *base = &scope; base; base = LookupBaseClass(*base)) {
      const auto *syntax = base->Value().syntax_origin;
      const auto *header = syntax ? GetClassHeader(*syntax) : nullptr;
      if (!header || (*header)[6] ||
          base->Value().has_conflicting_declaration ||
          !chain.insert(base).second ||
          ((*header)[5] && !LookupBaseClass(*base))) {
        status = absl::FailedPreconditionError("Incomplete class hierarchy");
        return;
      }
    }
    if (!chain.count(family)) return;
    for (const auto *base : chain) {
      const auto entry = base->Find(old);
      if (name != old && base->Find(name) != base->end()) {
        status =
            absl::InvalidArgumentError("Name conflicts in class hierarchy");
        return;
      }
      if (entry == base->end() || &entry->second == &target) continue;
      const auto &member = entry->second;
      const auto *decl = verible::MaybeNode(member.Value().syntax_origin);
      if (!constraint ||
          member.Value().metatype != SymbolMetaType::kConstraint ||
          member.Value().has_conflicting_declaration || !decl ||
          !decl->MatchesTag(NodeEnum::kConstraintDeclaration)) {
        status =
            absl::FailedPreconditionError("Incompatible inherited declaration");
        return;
      }
      targets->insert(&member);
    }
  });
  return status;
}

absl::Status CheckVerificationRename(
    const SymbolTableNode &root, const SymbolTableNode &target,
    std::string_view name, std::set<const SymbolTableNode *> *targets) {
  const auto &owner = *target.Parent();
  const auto &info = target.Value();
  for (const auto *scope = &owner; scope; scope = scope->Parent()) {
    if (scope->Value().has_conflicting_declaration ||
        (scope->Key() && scope->Key()->starts_with("%") &&
         scope->Value().metatype != SymbolMetaType::kCovergroup))
      return absl::FailedPreconditionError("Ambiguous or generated scope");
  }
  const auto *decl = IsFormal(target) ? info.declaration_syntax
                                      : verible::MaybeNode(info.syntax_origin);
  if (!decl || (info.metatype == SymbolMetaType::kConstraint &&
                !decl->MatchesTag(NodeEnum::kConstraintDeclaration)))
    return absl::InvalidArgumentError("Incomplete verification declaration");
  if (info.metatype == SymbolMetaType::kCoverageItem) {
    if (IsImplicitCoverpoint(target))
      return absl::InvalidArgumentError("Select an explicit coverage label");
    const auto &group = *owner.Parent();
    if (name != *target.Key() &&
        (group.Find(name) != group.end() || name == "sample" ||
         name == "get_coverage" || name == "get_inst_coverage" ||
         name == "set_inst_name" || name == "start" || name == "stop"))
      return absl::InvalidArgumentError("Name conflicts in covergroup");
  }
  const auto &routine = IsFormal(target) ? owner : target;
  const auto label = EndLabel(routine);
  if (!label.empty() && label != *routine.Key())
    return absl::InvalidArgumentError("Mismatched verification end label");
  if (name != *target.Key() && (target.Find(name) != target.end() ||
                                (IsFormal(target) && name == *owner.Key())))
    return absl::InvalidArgumentError("Name conflicts with verification scope");
  if (owner.Value().metatype == SymbolMetaType::kClass)
    return CheckVerificationHierarchy(root, target, name, targets);
  return absl::OkStatus();
}

const verible::Symbol *MethodPorts(const verible::SyntaxTreeNode &decl) {
  const verible::Symbol *group = nullptr;
  if (decl.MatchesTag(NodeEnum::kClassConstructor)) {
    return MethodPorts(verible::SymbolCastToNode(*decl[1]));
  }
  if (decl.MatchesTag(NodeEnum::kClassConstructorPrototype)) {
    group = decl[2].get();
  } else if (decl.MatchesTagAnyOf({NodeEnum::kFunctionDeclaration,
                                   NodeEnum::kFunctionPrototype})) {
    group = GetFunctionHeaderFormalPortsGroup(*decl.front());
  } else {
    group =
        verible::GetSubtreeAsSymbol(*decl.front(), NodeEnum::kTaskHeader, 4);
  }
  return group ? verible::GetSubtreeAsSymbol(*group, NodeEnum::kParenGroup, 1)
               : nullptr;
}

// An extern definition may omit defaults supplied in the prototype.
bool MatchingMethodPorts(const verible::SyntaxTreeNode &prototype,
                         const verible::SyntaxTreeNode &definition) {
  const auto *decl = verible::MaybeNode(MethodPorts(prototype));
  const auto *body = verible::MaybeNode(MethodPorts(definition));
  if (!decl || !body) return decl == body;
  if (decl->size() != body->size()) return false;
  for (size_t i = 0; i < decl->size(); ++i) {
    const auto *a = verible::MaybeNode((*decl)[i].get());
    const auto *b = verible::MaybeNode((*body)[i].get());
    if (!a || !b) {
      if (!verible::EqualTreesByEnumString((*decl)[i].get(), (*body)[i].get()))
        return false;
      continue;
    }
    if (!a->MatchesTag(NodeEnum::kPortItem) ||
        !b->MatchesTag(NodeEnum::kPortItem) ||
        !verible::EqualTreesByEnumString((*a)[0].get(), (*b)[0].get()) ||
        !verible::EqualTreesByEnumString((*a)[1].get(), (*b)[1].get()) ||
        ((*b)[2] &&
         !verible::EqualTreesByEnumString((*a)[2].get(), (*b)[2].get())))
      return false;
  }
  return true;
}

bool CompleteMethod(const SymbolTableNode &method) {
  const auto &info = method.Value();
  const auto *decl = verible::MaybeNode(info.syntax_origin);
  if (!decl || info.has_conflicting_declaration) return false;
  const auto label = EndLabel(method);
  if (!label.empty() && label != *method.Key()) return false;
  const bool prototype = decl->MatchesTagAnyOf(
      {NodeEnum::kFunctionPrototype, NodeEnum::kTaskPrototype,
       NodeEnum::kClassConstructorPrototype});
  if (!prototype) return !info.out_of_line_definition;
  if (!info.out_of_line_definition) return info.is_pure_virtual_method;
  const auto &body = *info.out_of_line_definition;
  if (!MatchingMethodPorts(*decl, body)) return false;
  if (decl->MatchesTag(NodeEnum::kFunctionPrototype)) {
    return verible::EqualTreesByEnumString(
        GetFunctionHeaderReturnType(*decl->front()),
        GetFunctionHeaderReturnType(*body.front()));
  }
  return true;
}

// Find the highest declaration of a method in this inheritance chain.
// A constructor belongs to its own class even when a base also has one.
const SymbolTableNode *FamilyRoot(const SymbolTableNode &member) {
  const auto *root = &member;
  if (*member.Key() == "new") return root;
  std::set<const SymbolTableNode *> seen;
  for (auto *base = LookupBaseClass(*member.Parent());
       base && seen.insert(base).second; base = LookupBaseClass(*base)) {
    const auto entry = base->Find(*member.Key());
    if (entry != base->end()) root = &entry->second;
  }
  return root;
}

absl::Status CheckClassRename(const SymbolTableNode &root,
                              const SymbolTableNode &target,
                              std::string_view name,
                              std::set<const SymbolTableNode *> *targets) {
  const bool formal = IsFormal(target);
  const auto &member = formal ? *target.Parent() : target;
  const auto &owner = *member.Parent();
  const auto old = *member.Key();
  const auto *family = FamilyRoot(member);
  const bool virtual_method = family->Value().is_virtual_class_method;
  if (!formal && virtual_method)
    return absl::InvalidArgumentError("Cannot rename a virtual method");

  absl::Status status;
  root.ApplyPreOrder([&](const SymbolTableNode &scope) {
    if (!status.ok() || scope.Value().metatype != SymbolMetaType::kClass)
      return;
    const auto *header = GetClassHeader(*scope.Value().syntax_origin);
    if (!header || (*header)[6]) {
      status = absl::FailedPreconditionError(
          "Cannot verify interface class inheritance");
      return;
    }
    std::set<const SymbolTableNode *> chain;
    for (const auto *base = &scope; base; base = LookupBaseClass(*base)) {
      if (base->Value().metatype != SymbolMetaType::kClass ||
          !chain.insert(base).second ||
          base->Value().has_conflicting_declaration ||
          (base->Value().parent_type.user_defined_type &&
           !LookupBaseClass(*base))) {
        status = absl::FailedPreconditionError("Incomplete class hierarchy");
        return;
      }
    }
    if (!formal && chain.count(&owner)) {
      for (const auto *base : chain) {
        const auto existing = base->Find(old);
        if ((existing != base->end() && &existing->second != &member) ||
            (name != old && base->Find(name) != base->end())) {
          status =
              absl::InvalidArgumentError("Name conflicts in class hierarchy");
          return;
        }
      }
    }
    const auto found = scope.Find(old);
    if (found == scope.end() || !IsSubroutine(member)) return;
    const auto &method = found->second;
    if (FamilyRoot(method) != family) return;
    if (!CompleteMethod(method) ||
        (virtual_method && method.Value().is_static_class_member) ||
        method.Value().metatype != member.Value().metatype ||
        (method.Value().is_virtual_class_method && !virtual_method) ||
        (!virtual_method && &method != &member)) {
      status = absl::FailedPreconditionError(
          "Incomplete or incompatible method family");
      return;
    }
    if (!formal) return;
    const auto &signature =
        verible::SymbolCastToNode(*member.Value().syntax_origin);
    const auto &override_decl =
        verible::SymbolCastToNode(*method.Value().syntax_origin);
    const auto arg = method.Find(*target.Key());
    if (arg == method.end() || !IsFormal(arg->second) ||
        arg->second.Value().has_conflicting_declaration ||
        FormalNames(method) != FormalNames(member) ||
        !verible::EqualTreesByEnumString(MethodPorts(signature),
                                         MethodPorts(override_decl)) ||
        (name != *target.Key() &&
         (method.Find(name) != method.end() || name == old))) {
      status = absl::InvalidArgumentError(
          "Incompatible or conflicting method arguments");
      return;
    }
    targets->insert(&arg->second);
  });
  return status;
}

struct RenameFile {
  const VerilogSourceFile *source = nullptr;
  std::vector<verible::lsp::TextEdit> changes;
};

// A conventional include guard around definitions alone cannot hide a
// declaration or connection. Reject alternative branches and nested guards.
bool GuardedMacroDefinitions(const verible::TokenSequence &tokens) {
  std::vector<const verible::TokenInfo *> significant;
  for (const auto &token : tokens) {
    const auto kind = static_cast<verilog_tokentype>(token.token_enum());
    if (!token.isEOF() && !IsWhitespace(kind) && !IsComment(kind))
      significant.push_back(&token);
  }
  if (significant.size() < 6 || significant[0]->token_enum() != PP_ifndef ||
      significant[1]->token_enum() != PP_Identifier ||
      significant[2]->token_enum() != PP_define ||
      significant[3]->token_enum() != PP_Identifier ||
      significant[3]->text() != significant[1]->text() ||
      significant[4]->token_enum() != PP_define_body ||
      !significant[4]->text().empty() ||
      significant.back()->token_enum() != PP_endif)
    return false;
  bool in_definition = false;
  for (size_t i = 5; i + 1 < significant.size(); ++i) {
    const auto kind =
        static_cast<verilog_tokentype>(significant[i]->token_enum());
    if (IsPreprocessorControlFlow(kind) ||
        (!in_definition && kind != PP_define))
      return false;
    in_definition = kind != PP_define_body;
  }
  return !in_definition;
}

// An opaque macro item can conceal a hierarchical reference or an implicit
// port connection. Only accept a plain assignment to an unrelated identifier.
bool UnrelatedAssignment(std::string_view body, std::string_view old,
                         std::string_view name) {
  VerilogLexer lexer(body);
  const auto next = [&]() {
    for (;;) {
      const auto &token = lexer.DoNextToken();
      const auto kind = static_cast<verilog_tokentype>(token.token_enum());
      if (!IsWhitespace(kind) && !IsComment(kind)) return token;
    }
  };
  const auto lhs = next();
  return lhs.token_enum() == SymbolIdentifier && lhs.text() != old &&
         lhs.text() != name && next().token_enum() == '=' &&
         next().token_enum() == TK_DecNumber && next().token_enum() == ';' &&
         next().isEOF();
}

// Inspect all files before deciding whether a macro item has one safe
// definition. A definition can come from an included header or a later file.
class RenameMacroAudit {
 public:
  bool CheckFile(const verible::TokenSequence &tokens) {
    bool guarded = false;
    bool expect_macro_name = false;
    std::string_view *body = nullptr;
    for (const auto &item : tokens) {
      const auto kind = static_cast<verilog_tokentype>(item.token_enum());
      if (kind == PP_ifndef) guarded = GuardedMacroDefinitions(tokens);
      if (kind == PP_define) expect_macro_name = true;
      if (expect_macro_name && kind == PP_Identifier) {
        // Repeated definitions are ambiguous only if the macro is used.
        auto [definition, unique] = definitions.try_emplace(item.text());
        definition->second = {};
        body = unique ? &definition->second : nullptr;
        expect_macro_name = false;
      }
      if (kind == '(') body = nullptr;
      if (kind == PP_define_body && body) {
        *body = item.text();
        body = nullptr;
      }
      if (kind == MacroIdItem) macro_items.insert(item.text().substr(1));
      if ((IsPreprocessorControlFlow(kind) && !guarded) || kind == PP_undef ||
          kind == PP_undefineall || kind == MacroCallId ||
          kind == MacroIdentifier || kind == MacroArg)
        return false;
    }
    return true;
  }

  bool IsSafe(std::string_view old, std::string_view name) const {
    for (const auto macro : macro_items) {
      const auto definition = definitions.find(macro);
      if (definition == definitions.end() ||
          !UnrelatedAssignment(definition->second, old, name))
        return false;
    }
    return true;
  }

 private:
  std::map<std::string_view, std::string_view> definitions;
  std::set<std::string_view> macro_items;
};

// A published background snapshot can outlive the contents of a closed
// caller. Check the actual bytes before handing out unversioned ranges.
bool StillCurrent(const VerilogSourceFile &source,
                  const BufferTracker *tracker) {
  if (tracker) {
    const auto current = tracker->current();
    return current && current->parsed_successfully() &&
           &current->parser().Data() == source.GetTextStructure();
  }
  const auto disk = verible::file::GetContentAsString(source.ResolvedPath());
  return disk.ok() && *disk == source.GetContent();
}

absl::Status OrderEdits(std::vector<verible::lsp::TextEdit> *changes) {
  std::sort(changes->begin(), changes->end(), [](const auto &a, const auto &b) {
    return a.range.start < b.range.start;
  });
  const auto end = std::unique(
      changes->begin(), changes->end(), [](const auto &a, const auto &b) {
        return a.range.start == b.range.start && a.range.end == b.range.end &&
               a.newText == b.newText;
      });
  changes->erase(end, changes->end());
  if (std::adjacent_find(changes->begin(), changes->end(),
                         [](const auto &a, const auto &b) {
                           return verible::lsp::rangeOverlap(a.range, b.range);
                         }) != changes->end()) {
    return absl::FailedPreconditionError("Overlapping rename edits");
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<SymbolTableHandler::RenamePlan> SymbolTableHandler::PlanRename(
    const verible::lsp::TextDocumentPositionParams &params,
    const BufferTrackerContainer &buffers,
    std::optional<std::string_view> replacement) {
  const auto snapshot = GetSnapshot();
  const auto revision = project_revision_;
  const auto token = GetTokenAtTextDocumentPosition(params, buffers);
  if (snapshot && token) {
    switch (token->token_enum()) {
      case PP_Identifier:
      case PP_define_body:
      case PP_default_text:
      case MacroIdentifier:
      case MacroIdItem:
      case MacroCallId:
      case MacroNumericWidth:
      case MacroArg: {
        auto plan = PlanMacroRename(*snapshot, params, buffers, replacement);
        ReconcileProject();
        if (revision != project_revision_ || files_dirty_ ||
            snapshot_ != snapshot || (cancel_ && cancel_()))
          return absl::AbortedError("Project changed during rename");
        return plan;
      }
      default:
        break;
    }
  }
  if (!snapshot || !token || token->token_enum() != SymbolIdentifier) {
    return absl::InvalidArgumentError("Select an ordinary identifier");
  }
  const auto *target =
      RenameTarget(snapshot->FindDefinitionNode(token->text()));
  // Non-ANSI header names and end labels are absent from reference lookup.
  if (!target) {
    snapshot->table().Root().ApplyPreOrder([&](const SymbolTableNode &scope) {
      if (EndLabel(scope).data() == token->text().data()) target = &scope;
      if (scope.Value().metatype != SymbolMetaType::kModule &&
          scope.Value().metatype != SymbolMetaType::kInterface)
        return;
      const auto ports = ResolveModulePorts(scope);
      if (!ports) return;
      for (const auto &port : *ports) {
        if (port.name.data() == token->text().data()) target = port.formal;
      }
    });
  }
  if (!target || !target->Parent() || !target->Key() ||
      *target->Key() != token->text() ||
      target->Value().has_conflicting_declaration) {
    return absl::InvalidArgumentError("No unique declaration at this position");
  }
  const auto &info = target->Value();
  const auto &owner = *target->Parent();
  const auto old = *target->Key();
  const auto name = replacement.value_or(old);
  if (replacement && (!SimpleIdentifier(name) || name == old)) {
    return absl::InvalidArgumentError(
        "Choose a different non-keyword identifier");
  }
  if (replacement && owner.Find(name) != owner.end()) {
    return absl::InvalidArgumentError("Name already declared in this scope");
  }

  const bool verification = IsVerificationName(*target);
  if (verification &&
      (!snapshot->complete_filelist_ || snapshot->missing_files_))
    return absl::FailedPreconditionError(
        "Verification rename requires a complete project file list");
  std::set<const SymbolTableNode *> targets{target};
  if (verification) {
    const auto check = CheckVerificationRename(snapshot->table().Root(),
                                               *target, name, &targets);
    if (!check.ok()) return check;
  }
  const bool formal = IsFormal(*target);
  const bool callable = IsSubroutine(*target);
  const bool subroutine_edit = callable || (formal && !verification);
  const bool class_type = info.metatype == SymbolMetaType::kClass;
  const bool class_member =
      owner.Value().metatype == SymbolMetaType::kClass &&
      (callable || info.metatype == SymbolMetaType::kDataNetVariableInstance);
  const bool class_edit =
      class_type || class_member ||
      (formal && owner.Parent()->Value().metatype == SymbolMetaType::kClass);
  if (class_edit) {
    if (!snapshot->complete_filelist_ || snapshot->missing_files_)
      return absl::FailedPreconditionError(
          "Class rename requires a complete project file list");
    if (class_type) {
      const auto label = EndLabel(*target);
      if (!label.empty() && label != old)
        return absl::InvalidArgumentError("Mismatched class end label");
    } else {
      const auto check =
          CheckClassRename(snapshot->table().Root(), *target, name, &targets);
      if (!check.ok()) return check;
    }
  }
  if (subroutine_edit) {
    const auto &routine = formal ? owner : *target;
    const auto *decl = verible::MaybeNode(routine.Value().syntax_origin);
    if (snapshot->missing_files_ || (formal && !snapshot->complete_filelist_))
      return absl::FailedPreconditionError(
          "Subroutine rename requires a complete project file list");
    if (!class_edit && (routine.Value().has_conflicting_declaration || !decl ||
                        !decl->MatchesTagAnyOf({NodeEnum::kFunctionDeclaration,
                                                NodeEnum::kTaskDeclaration})))
      return absl::InvalidArgumentError(
          "Cannot rename DPI or incomplete subroutines");
    const auto label = EndLabel(routine);
    if (!label.empty() && label != *routine.Key())
      return absl::InvalidArgumentError("Mismatched subroutine end label");
    if (replacement &&
        (formal ? name == *routine.Key() : routine.Find(name) != routine.end()))
      return absl::InvalidArgumentError(
          "Name conflicts with the subroutine or its contents");
  }
  const bool parameter = info.metatype == SymbolMetaType::kParameter;
  if (parameter && (!snapshot->complete_filelist_ ||
                    owner.Value().has_conflicting_declaration)) {
    return absl::FailedPreconditionError(
        "Parameter rename requires a complete project and unique scope");
  }
  const bool literal = info.metatype == SymbolMetaType::kEnumConstant;
  const bool field = owner.Value().metatype == SymbolMetaType::kStruct ||
                     owner.Value().metatype == SymbolMetaType::kUnion;
  const bool type_edit =
      info.metatype == SymbolMetaType::kTypeAlias || literal || field;
  // Enum constants also have a visible alias in the enclosing lexical scope.
  const auto &visible_owner = literal ? *owner.Parent() : owner;
  if (type_edit) {
    if (!snapshot->complete_filelist_)
      return absl::FailedPreconditionError(
          "Type rename requires a complete project file list");
    for (const auto *scope = &owner; scope; scope = scope->Parent()) {
      if (scope->Value().has_conflicting_declaration)
        return absl::FailedPreconditionError(
            "Ambiguous enclosing type or scope");
    }
    if (literal) {
      const auto alias = visible_owner.Find(old);
      if (alias == visible_owner.end() ||
          alias->second.Value().has_conflicting_declaration ||
          CanonicalReferenceTarget(&alias->second) != target)
        return absl::FailedPreconditionError("Ambiguous enum literal alias");
    }
    if (replacement && !field) {
      const auto imported = LookupImportedSymbol(visible_owner, name);
      if (visible_owner.Find(name) != visible_owner.end() || !imported.ok() ||
          *imported)
        return absl::InvalidArgumentError(
            "Name conflicts in the declaring scope");
    }
  }

  const bool local = ProceduralVariable(*target);
  const bool hierarchical =
      local && owner.Value().metatype != SymbolMetaType::kLoopScope &&
      !owner.Key()->starts_with("%") && IsHierarchicallyVisible(owner, *target);
  const auto *syntax = verible::MaybeNode(info.syntax_origin);
  const bool instance =
      syntax && syntax->MatchesTagAnyOf({NodeEnum::kGateInstance,
                                         NodeEnum::kPrimitiveGateInstance});
  const bool hierarchy =
      (syntax && syntax->MatchesTag(NodeEnum::kGateInstance)) ||
      info.metatype == SymbolMetaType::kGenerate ||
      info.metatype == SymbolMetaType::kGenerateLoop ||
      info.metatype == SymbolMetaType::kProceduralBlock ||
      info.metatype == SymbolMetaType::kGenvar;
  if (hierarchy) {
    if (!snapshot->complete_filelist_)
      return absl::FailedPreconditionError(
          "Hierarchy rename requires a complete project file list");
    for (auto *scope = &owner; scope; scope = scope->Parent()) {
      if (scope->Value().has_conflicting_declaration)
        return absl::FailedPreconditionError("Ambiguous enclosing scope");
    }
    if (instance) {
      const auto *type = LookupDeclaredType(*target);
      if (!type || type->Value().has_conflicting_declaration ||
          (type->Value().metatype != SymbolMetaType::kModule &&
           type->Value().metatype != SymbolMetaType::kInterface))
        return absl::FailedPreconditionError("Unresolved instance type");
    }
  }
  if (info.metatype == SymbolMetaType::kDataNetVariableInstance && !instance) {
    if (!local && !formal && IsSubroutine(owner))
      return absl::InvalidArgumentError("Unknown subroutine declaration");
    if ((hierarchical || owner.Value().metatype == SymbolMetaType::kModule ||
         owner.Value().metatype == SymbolMetaType::kInterface) &&
        !snapshot->complete_filelist_) {
      return absl::FailedPreconditionError(
          "Hierarchical references require a complete project file list");
    }
  }

  const bool module = info.metatype == SymbolMetaType::kModule && syntax &&
                      syntax->MatchesTag(NodeEnum::kModuleDeclaration);
  if (module &&
      (!snapshot->complete_filelist_ || &owner != &snapshot->table().Root())) {
    return absl::FailedPreconditionError(
        "Module rename requires a top-level declaration and a complete project "
        "file list");
  }
  const bool interface_edit = IsInterfaceRename(*target);
  if (interface_edit) {
    if (!snapshot->complete_filelist_)
      return absl::FailedPreconditionError(
          "Interface rename requires a complete project file list");
    for (const auto *scope = &owner; scope; scope = scope->Parent()) {
      if (scope->Value().has_conflicting_declaration)
        return absl::FailedPreconditionError("Ambiguous enclosing scope");
    }
    const auto *type = LookupDeclaredType(*target);
    if (HasInterfaceSyntax(info) &&
        (!type || type->Value().has_conflicting_declaration ||
         (type->Value().metatype != SymbolMetaType::kInterface &&
          type->Value().metatype != SymbolMetaType::kModport)))
      return absl::FailedPreconditionError(
          "Unresolved or ambiguous interface type");
    if (type && type->Parent() &&
        type->Parent()->Value().has_conflicting_declaration)
      return absl::FailedPreconditionError("Ambiguous interface declaration");
    if (replacement && owner.Value().forwarded_members.count(name))
      return absl::InvalidArgumentError(
          "Name conflicts with a forwarded member");
  }
  const bool module_signal =
      !instance && info.metatype == SymbolMetaType::kDataNetVariableInstance &&
      owner.Value().metatype == SymbolMetaType::kModule;
  const bool check_module_connections =
      module_signal ||
      (parameter && owner.Value().metatype == SymbolMetaType::kModule);
  const bool interface_connection =
      interface_edit &&
      info.metatype == SymbolMetaType::kDataNetVariableInstance &&
      owner.Value().metatype != SymbolMetaType::kModport &&
      owner.Value().metatype != SymbolMetaType::kClocking;
  const bool package = info.metatype == SymbolMetaType::kPackage;
  if (package && !snapshot->complete_filelist_) {
    return absl::FailedPreconditionError(
        "Package rename requires a complete project file list");
  }
  const bool project_edit =
      module || module_signal || subroutine_edit || parameter || hierarchy ||
      package || interface_edit || type_edit || class_edit || verification;
  RenamePlan plan;
  std::map<std::string, RenameFile> edits;
  std::set<const char *> bound, other;
  absl::Status status;
  const auto record = [&](std::string_view id, const VerilogSourceFile *file,
                          std::string_view text) {
    if (!status.ok()) return;
    if ((id != old && id != ".*") || !file || !file->Status().ok() ||
        !file->GetTextStructure()) {
      status = absl::FailedPreconditionError("Cannot edit every occurrence");
      return;
    }
    const auto location = GetLocationFromSymbolName(id, file);
    if (!location) {
      status = absl::FailedPreconditionError(
          "Occurrence has no editable source range");
      return;
    }
    if (id.data() == token->text().data()) plan.range = location->range;
    if (id == old) bound.insert(id.data());
    auto &entry = edits[location->uri];
    if (entry.source && entry.source != file) {
      status = absl::FailedPreconditionError("Conflicting source versions");
      return;
    }
    entry.source = file;
    entry.changes.push_back(
        {.range = location->range, .newText = std::string(text)});
  };
  std::set<const char *> special;
  if (check_module_connections || interface_connection || hierarchy) {
    const auto connections =
        PlanConnections(*snapshot, *target, token->text(), name,
                        hierarchy && !interface_connection);
    if (!connections.ok()) return connections.status();
    if (hierarchy && !interface_connection && !connections->empty())
      return absl::FailedPreconditionError(
          "Cannot preserve implicit connection");
    for (const auto &edit : *connections) {
      special.insert(edit.span.data());
      record(edit.span, edit.file, edit.text);
    }
  }
  const auto add = [&](std::string_view id, const VerilogSourceFile *file) {
    if (!special.count(id.data())) record(id, file, name);
  };
  // Also account for a proposed hierarchy or package name in syntax the
  // resolver skips, such as an instance injected by bind into the target scope.
  const auto audit = [&](std::string_view id) {
    return id == old ||
           ((hierarchy || package || interface_edit) && id == name);
  };
  for (const auto *declaration : targets) {
    const auto &value = declaration->Value();
    add(*declaration->Key(), value.file_origin);
    if (const auto label = EndLabel(*declaration); !label.empty())
      add(label, snapshot->project().LookupFileOrigin(label));
    for (auto id : value.supplement_definitions)
      add(id, snapshot->project().LookupFileOrigin(id));
  }

  snapshot->table().Root().ApplyPreOrder([&](const SymbolTableNode &scope) {
    if (!status.ok()) return;
    if (info.metatype == SymbolMetaType::kDataNetVariableInstance &&
        IsImplicitCoverpoint(scope) && *scope.Key() == old &&
        LookupVisibleSymbol(*scope.Parent()->Parent(), old, *scope.Key()) ==
            target) {
      status = absl::FailedPreconditionError(
          "Cannot verify a rename involving an implicit coverpoint");
      return;
    }
    if (!targets.count(&scope) && scope.Key() && audit(*scope.Key())) {
      if (RenameTarget(&scope) != target) {
        other.insert(scope.Key()->data());
        if (const auto label = EndLabel(scope); audit(label))
          other.insert(label.data());
      } else if (subroutine_edit) {
        add(*scope.Key(), scope.Value().file_origin);
      }
    }
    if (subroutine_edit && IsSubroutine(scope) &&
        scope.Parent()->Value().metatype == SymbolMetaType::kModport) {
      const auto &routine = formal ? owner : *target;
      const auto &declarations = formal ? scope : *scope.Parent();
      if (RenameTarget(&scope) == &routine &&
          (scope.Value().has_conflicting_declaration ||
           FormalNames(scope) != FormalNames(routine) ||
           (replacement && declarations.Find(name) != declarations.end()))) {
        status =
            absl::InvalidArgumentError("Incompatible subroutine prototype");
        return;
      }
    }
    if (((type_edit && !field) ||
         ((callable || parameter || class_type || verification) &&
          owner.Value().metatype == SymbolMetaType::kPackage)) &&
        replacement && !scope.Value().package_imports.empty() &&
        RenameTarget(LookupImportedSymbol(scope, old).value_or(nullptr)) ==
            target) {
      const auto imported = LookupImportedSymbol(scope, name);
      if (!imported.ok() || *imported || scope.Find(name) != scope.end()) {
        status =
            absl::InvalidArgumentError("Name conflicts in an importing scope");
        return;
      }
    }
    if (project_edit && &scope != &owner &&
        (scope.Value().metatype == SymbolMetaType::kModule ||
         scope.Value().metatype == SymbolMetaType::kInterface)) {
      if (const auto ports = ResolveModulePorts(scope)) {
        for (const auto &port : *ports)
          if (audit(port.name)) other.insert(port.name.data());
      }
    }
    if (project_edit && !targets.count(&scope)) {
      for (auto id : scope.Value().supplement_definitions)
        if (audit(id)) other.insert(id.data());
    }
    if (interface_edit) {
      const auto &members = scope.Value().forwarded_members;
      const auto forwarded = members.find(old);
      if (forwarded != members.end() &&
          forwarded->second->resolved_symbol == target &&
          ((info.metatype == SymbolMetaType::kDataNetVariableInstance &&
            scope.Find(old) != scope.end()) ||
           (replacement &&
            (scope.Find(name) != scope.end() || members.count(name))))) {
        status = absl::InvalidArgumentError(
            "Name conflicts in a modport or clocking block");
        return;
      }
    }
    for (const auto &ref : scope.Value().local_references_to_bind) {
      if (ref.Empty()) continue;
      bool uses_target = false;
      bool incomplete = false;
      verible::ApplyPreOrder(*ref.components, [&](const ReferenceComponentNode
                                                      &node) {
        const auto &component = node.Value();
        const auto id = component.identifier;
        const auto *resolved = RenameTarget(component.resolved_symbol);
        const bool lexical =
            component.ref_type == ReferenceType::kUnqualified ||
            (component.ref_type == ReferenceType::kPatternKey && resolved &&
             resolved->Parent() &&
             resolved->Parent()->Value().metatype != SymbolMetaType::kStruct &&
             resolved->Parent()->Value().metatype != SymbolMetaType::kUnion);
        if (parameter && component.is_named_parameter &&
            (!resolved ||
             (resolved == target && !IsValidParameterOverride(node)))) {
          status = absl::FailedPreconditionError(
              "Invalid or ambiguous parameter override");
          return;
        }
        // A lexical lookup can find a local value where the syntax
        // requires a design unit. Do not silently skip that caller.
        if ((module || info.metatype == SymbolMetaType::kInterface) &&
            ((component.is_bind_reference && !resolved) ||
             (id == old && resolved != target &&
              (component.is_instantiation_type ||
               component.is_bind_reference)))) {
          status = absl::FailedPreconditionError(
              "Cannot verify a design instance or bind directive");
          return;
        }
        incomplete |=
            !resolved || resolved->Value().has_conflicting_declaration;
        if (type_edit) {
          for (auto *part = resolved; part; part = part->Parent())
            incomplete |= part->Value().has_conflicting_declaration;
        }
        if (interface_edit && resolved &&
            (info.metatype == SymbolMetaType::kInterface ||
             info.metatype == SymbolMetaType::kModport)) {
          const auto *type = LookupDeclaredType(*resolved);
          uses_target |=
              type == target ||
              (type && type->Value().metatype == SymbolMetaType::kModport &&
               type->Parent() == target);
        }
        if (targets.count(resolved)) {
          // The constructor's synthetic return type and implicit handles
          // resolve to a class but have no editable class identifier.
          if (class_type && (id == "this" || id == "super" || id == "new"))
            return;
          if (class_edit || verification) {
            for (const auto *part = &node; part; part = part->Parent()) {
              const auto *binding = part->Value().resolved_symbol;
              if (!binding || binding->Value().has_conflicting_declaration) {
                status =
                    absl::FailedPreconditionError("Ambiguous member reference");
                return;
              }
            }
          }
          uses_target = true;
          if (replacement && lexical && !component.is_cover_cross_item &&
              ((!ReachesScope(scope, visible_owner, name) &&
                ReachesScope(scope, visible_owner, old)) ||
               ((package || interface_edit || type_edit || class_edit ||
                 verification) &&
                !IsNameAvailable(scope, name, id)) ||
               (!class_edit && (callable || parameter) &&
                !ReachesScope(scope, visible_owner, old) &&
                LookupVisibleSymbol(scope, name, id)))) {
            status = absl::InvalidArgumentError(
                "A nested declaration would hide the new name");
            return;
          }
          add(id, project_edit || !scope.Value().file_origin
                      ? snapshot->project().LookupFileOrigin(id)
                      : scope.Value().file_origin);
        } else if (id == old) {
          if (resolved &&
              !(component.is_named_port && special.count(id.data())))
            other.insert(id.data());
          if (!resolved &&
              (verification || class_edit || type_edit || interface_edit ||
               module || subroutine_edit || parameter || hierarchy || package ||
               hierarchical || (module_signal && !lexical) ||
               (lexical && ReachesScope(scope, owner, old)))) {
            status = absl::FailedPreconditionError(
                "An occurrence cannot be resolved");
          } else if (!resolved && module_signal) {
            // An unqualified actual in another module cannot name this
            // signal. Count it in the audit and still check shared text
            // for conflicting bindings across inclusion contexts.
            other.insert(id.data());
          }
        } else if (replacement && id == name &&
                   ((lexical && ReachesScope(scope, visible_owner, name)) ||
                    (project_edit && !resolved && !lexical) ||
                    ((callable || class_edit || verification || parameter ||
                      (type_edit && !field)) &&
                     lexical &&
                     targets.count(
                         RenameTarget(LookupVisibleSymbol(scope, old, id)))) ||
                    (component.is_cover_cross_item &&
                     info.metatype == SymbolMetaType::kCoverageItem &&
                     owner.Parent() == &scope))) {
          status = absl::InvalidArgumentError(
              "The new name would capture an existing reference");
        } else if ((hierarchy || package || interface_edit) && id == name &&
                   resolved) {
          other.insert(id.data());
        }
      });
      // Even a resolved prefix is unsafe when the rest of the path is unknown.
      if (package && uses_target && incomplete)
        status = absl::FailedPreconditionError("Incomplete package reference");
      if (hierarchy && uses_target && incomplete)
        status =
            absl::FailedPreconditionError("Incomplete hierarchical reference");
      if (interface_edit && uses_target && incomplete)
        status =
            absl::FailedPreconditionError("Incomplete interface reference");
      if (type_edit && uses_target && incomplete)
        status = absl::FailedPreconditionError("Ambiguous type reference");
    }
  });
  if (!status.ok()) return status;
  if (!bound.count(token->text().data())) {
    return absl::FailedPreconditionError("Selection is no longer current");
  }
  for (const auto *id : bound) {
    if (other.count(id))
      return absl::FailedPreconditionError("Source has conflicting bindings");
  }

  // The resolver can omit tokens, e.g. inside macro arguments. A standalone
  // rename must account for every occurrence within its lexical scope.
  if (local) {
    if (!owner.Value().syntax_origin)
      return absl::FailedPreconditionError("Unknown local scope");
    const auto span = verible::StringSpanOfSymbol(*owner.Value().syntax_origin);
    const auto &text = *info.file_origin->GetTextStructure();
    if (!text.ContainsText(span))
      return absl::FailedPreconditionError("Scope crosses source files");
    for (const auto &item : text.TokenStream()) {
      if (!verible::IsSubRange(item.text(), span)) continue;
      if (IsPreprocessorControlFlow(
              static_cast<verilog_tokentype>(item.token_enum())) ||
          item.token_enum() == MacroCallId ||
          item.token_enum() == MacroIdentifier ||
          item.token_enum() == MacroArg || item.token_enum() == PP_include ||
          (item.token_enum() == EscapedIdentifier &&
           (item.text().substr(1) == old || item.text().substr(1) == name)) ||
          (item.text() == old && !bound.count(item.text().data()) &&
           !other.count(item.text().data()))) {
        return absl::FailedPreconditionError(
            "Cannot prove all local uses are editable");
      }
    }
  }

  if (project_edit) {
    if (snapshot->project().HasUnresolvedIncludes())
      return absl::FailedPreconditionError("Missing project include");
    // Account for source omitted by the resolver, including callers that
    // could hide an implicit connection without spelling the selected name.
    RenameMacroAudit macros;
    for (const auto &[path, file] : snapshot->project()) {
      if (!file->Status().ok() || !file->GetTextStructure())
        return absl::FailedPreconditionError("Incomplete project source");
      const auto &tree = file->GetTextStructure()->SyntaxTree();
      if (parameter && !check_module_connections && tree) {
        // A shorthand connection also reads a caller expression, but its
        // only indexed reference is the port label.
        for (const auto &port : FindAllActualNamedPort(*tree)) {
          if (GetActualNamedPortParenGroup(*port.match)) continue;
          const auto *label = GetActualNamedPortName(*port.match);
          if (!label || label->get().text() == old ||
              label->get().text() == name)
            return absl::FailedPreconditionError(
                "Cannot verify implicit connections");
        }
      }
      const auto &tokens = file->GetTextStructure()->TokenStream();
      if (!macros.CheckFile(tokens))
        return absl::FailedPreconditionError(
            "Cannot verify project preprocessing");
      for (const auto &item : tokens) {
        const auto kind = static_cast<verilog_tokentype>(item.token_enum());
        if (parameter && kind == TK_defparam)
          return absl::FailedPreconditionError(
              "Cannot verify defparam paths during parameter rename");
        if (module && (kind == TK_config || kind == TK_library))
          return absl::FailedPreconditionError(
              "Cannot verify library or configuration bindings");
        if ((kind == EscapedIdentifier &&
             (item.text().substr(1) == old || item.text().substr(1) == name)) ||
            (kind == SymbolIdentifier && audit(item.text()) &&
             !bound.count(item.text().data()) &&
             !other.count(item.text().data()))) {
          return absl::FailedPreconditionError(
              "Cannot prove all project occurrences are editable");
        }
      }
    }
    if (!macros.IsSafe(old, name))
      return absl::FailedPreconditionError(
          "Cannot verify project connections inside a macro");
  }

  for (auto &[uri, entry] : edits) {
    // PathToLSPUri can escape the same path differently from the client
    // (e.g. c%3a versus c%3A). Check the open parse before consulting disk.
    const auto *tracker = buffers.FindBufferTrackerOrNull(uri);
    if (!tracker)
      tracker = buffers.FindBufferTrackerForPath(entry.source->ResolvedPath());
    if (!StillCurrent(*entry.source, tracker)) {
      return absl::AbortedError("Source changed during rename");
    }
    if (!replacement) continue;
    const auto ordered = OrderEdits(&entry.changes);
    if (!ordered.ok()) return ordered;
    plan.edit.changes[tracker ? tracker->current()->uri() : uri] =
        entry.changes;
  }
  ReconcileProject();
  if (revision != project_revision_ || files_dirty_ || snapshot_ != snapshot ||
      (cancel_ && cancel_()))
    return absl::AbortedError("Project changed during rename");
  return plan;
}

std::optional<verible::lsp::Range>
SymbolTableHandler::FindRenameableRangeAtCursor(
    const verible::lsp::PrepareRenameParams &params,
    const BufferTrackerContainer &buffers) {
  const auto plan = PlanRename(params, buffers, std::nullopt);
  if (!plan.ok()) return std::nullopt;
  return plan->range;
}

verible::lsp::WorkspaceEdit
SymbolTableHandler::FindRenameLocationsAndCreateEdits(
    const verible::lsp::RenameParams &params,
    const BufferTrackerContainer &buffers, std::string *reason) {
  auto plan = PlanRename(params, buffers, params.newName);
  if (!plan.ok()) {
    if (reason) *reason = std::string(plan.status().message());
    return {};
  }
  if (reason) reason->clear();
  return std::move(plan->edit);
}

void SymbolTableHandler::CollectReferencesReferenceComponents(
    const ReferenceComponentNode *ref, const SymbolTableNode *ref_origin,
    const SymbolTableNode *definition_node,
    std::vector<verible::lsp::Location> *references) {
  if (CanonicalReferenceTarget(ref->Value().resolved_symbol) ==
      definition_node) {
    const auto loc = GetLocationFromSymbolName(ref->Value().identifier,
                                               ref_origin->Value().file_origin);
    if (loc) references->push_back(*loc);
  }
  for (const auto &childref : ref->Children()) {
    CollectReferencesReferenceComponents(&childref, ref_origin, definition_node,
                                         references);
  }
}

void SymbolTableHandler::CollectReferences(
    const SymbolTableNode *context, const SymbolTableNode *definition_node,
    std::vector<verible::lsp::Location> *references) {
  if (!context) return;
  for (const auto &ref : context->Value().local_references_to_bind) {
    if (ref.Empty()) continue;
    CollectReferencesReferenceComponents(ref.components.get(), context,
                                         definition_node, references);
  }
  for (const auto &child : context->Children()) {
    CollectReferences(&child.second, definition_node, references);
  }
}

std::shared_ptr<const ProjectSnapshot> SymbolTableHandler::GetSnapshot() {
  if (deferred_ || prepared_) return snapshot_;
  if (!curr_project_) return nullptr;
  ReconcileProject();
  if (files_dirty_) RebuildSymbolTable();
  return snapshot_;
}

const SymbolTable *SymbolTableHandler::GetResolvedSymbolTable() {
  const auto snapshot = GetSnapshot();
  return snapshot ? &snapshot->table() : nullptr;
}

void SymbolTableHandler::Invalidate() {
  ++project_revision_;
  files_dirty_ = true;
}

bool SymbolTableHandler::ReloadDiskFile(std::string_view path) {
  if (deferred_ && !path.empty()) {
    changes_.disk.emplace(path);
    Invalidate();
    return true;
  }
  if (!curr_project_ || path.empty()) return false;
  // A notification may concern a new file, a missing include, or the file
  // list itself. Reconcile on demand, preserving all editor overlays.
  curr_project_->InvalidateDiskFile(path);
  Invalidate();
  return true;
}

void SymbolTableHandler::UpdateFileContent(
    std::string_view path, std::shared_ptr<const VerilogAnalyzer> parsed) {
  if (deferred_) {
    changes_.overlays[std::string(path)] = std::move(parsed);
    Invalidate();
    return;
  }
  if (!curr_project_) return;
  Invalidate();
  const auto key = curr_project_->GetRelativePathToSource(path);
  if (parsed) {
    open_files_.insert(key);
    curr_project_->UpdateFileContents(path, parsed);
  } else {
    open_files_.erase(key);
    filelist_needs_recheck_ = true;
    if (listed_files_.count(key)) {
      curr_project_->UpdateFileContents(path, nullptr);
    } else {
      curr_project_->RemoveRegisteredFile(key);
    }
  }
}

BufferTrackerContainer::ChangeCallback
SymbolTableHandler::CreateBufferTrackerListener() {
  return [this](const std::string &uri,
                const verilog::BufferTracker *buffer_tracker) {
    if (!deferred_ && !curr_project_) return;
    const std::string path = verible::lsp::LSPUriToPath(uri);
    if (path.empty()) {
      LOG(ERROR) << "Could not convert LS URI to path:  " << uri;
      return;
    }
    // Preserve token identity even when the current edit has syntax errors.
    UpdateFileContent(path, buffer_tracker
                                ? buffer_tracker->current()->shared_parser()
                                : nullptr);
  };
}

};  // namespace verilog
