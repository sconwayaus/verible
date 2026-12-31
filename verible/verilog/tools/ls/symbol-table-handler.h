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

#ifndef VERILOG_TOOLS_LS_SYMBOL_TABLE_HANDLER_H
#define VERILOG_TOOLS_LS_SYMBOL_TABLE_HANDLER_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/strings/line-column-map.h"
#include "verible/common/text/symbol.h"
#include "verible/common/text/token-info.h"
#include "verible/verilog/analysis/symbol-table.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/analysis/verilog-filelist.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"

namespace verible {
class TextStructureView;
}

namespace verilog {

// Looks for FileList file for SymbolTableHandler
std::string FindFileList(std::string_view current_dir);

// Returns the source header of a function or task declaration or prototype.
const verible::SyntaxTreeNode *GetSubroutineHeader(
    const verible::Symbol *declaration);

// Returns the raw comments directly above a declaration, in source order.
std::vector<std::string_view> GetLeadingDeclarationComments(
    const SymbolInfo &info, std::string_view declaration);
std::vector<std::string_view> GetLeadingDeclarationComments(
    const verible::TextStructureView &text, std::string_view declaration);

// An owned analysis generation. Keep the handle while using any node,
// token or source view. The table must be destroyed before its project.
class ProjectSnapshot {
 public:
  ProjectSnapshot(const VerilogProject &project, uint64_t revision)
      : revision_(revision),
        project_(project.CreateSnapshot()),
        table_(project_.get()) {}

  // The token must come from a source in this generation.
  const SymbolTableNode *FindDefinitionNode(std::string_view symbol) const;

  uint64_t revision() const { return revision_; }
  const VerilogProject &project() const { return *project_; }
  const SymbolTable &table() const { return table_; }

 private:
  friend class SymbolTableHandler;
  const uint64_t revision_;
  const std::unique_ptr<VerilogProject> project_;
  bool complete_filelist_ = false;
  bool missing_files_ = false;
  // The project map is sorted by path, but macro bindings depend on list order.
  std::vector<std::string> compilation_order_;
  FileList::PreprocessingInfo preprocessing_;
  std::string filelist_path_;
  std::optional<std::string> filelist_content_;
  SymbolTable table_;
};

// A class interfacing the SymbolTable with the LSP messages.
// It manages the SymbolTable and its necessary components,
// and provides such information as symbol definitions
// based on LSP requests.
// The provided information is in LSP-friendly format.
class SymbolTableHandler {
 public:
  // In background mode the dispatch handler records only the last overlay
  // per path. The worker exclusively owns the mutable file tracker.
  struct Changes {
    std::shared_ptr<VerilogProject> project;
    std::map<std::string, std::shared_ptr<const VerilogAnalyzer>> overlays;
    std::set<std::string> disk;
  };
  bool HasCurrentAnalysis() const { return !deferred_ || !files_dirty_; }
  bool AnalysisDeferred() const { return deferred_; }
  void DeferAnalysis(bool enable) { deferred_ = enable; }
  Changes TakeChanges() { return std::exchange(changes_, {}); }
  std::shared_ptr<const ProjectSnapshot> Analyze(
      const Changes &changes, const std::function<bool()> &cancel);
  void Publish(std::shared_ptr<const ProjectSnapshot> snapshot);
  void SetCancellation(std::function<bool()> cancel) {
    cancel_ = std::move(cancel);
  }

  // Sets the project for the symbol table.
  // VerilogProject requires root, include_paths and corpus to
  // create a base of files that may contain definitions for symbols.
  // The next symbol request builds the first snapshot.
  void SetProject(const std::shared_ptr<VerilogProject> &project);

  std::vector<verible::lsp::DocumentLink> FindIncludeLinks(
      std::string_view uri, const BufferTrackerContainer &parsed_buffers);

  struct CompletionCapabilities {
    bool snippets = false;
    bool label_details = false;
    bool markdown = false;
  };

  // Completes names visible at the current buffer position.
  std::vector<verible::lsp::CompletionItem> Complete(
      const verible::lsp::CompletionParams &params,
      const BufferTrackerContainer &parsed_buffers,
      CompletionCapabilities capabilities,
      const std::function<bool()> &obsolete);

  std::optional<verible::lsp::SignatureHelp> GetSignatureHelp(
      const verible::lsp::TextDocumentPositionParams &params,
      const BufferTrackerContainer &parsed_buffers);

  std::vector<verible::lsp::InlayHint> GetInlayHints(
      const verible::lsp::InlayHintParams &params,
      const BufferTrackerContainer &parsed_buffers);

  // Inserts the declaring package name before imported references in range.
  std::vector<verible::lsp::TextEdit> GetPackageQualificationEdits(
      const verible::TextStructureView &text, const verible::lsp::Range &range);

  // Finds the definition for a symbol provided in the DefinitionParams
  // message delivered i.e. in textDocument/definition message.
  // Provides a list of locations with symbol's definitions.
  std::vector<verible::lsp::Location> FindDefinitionLocation(
      const verible::lsp::TextDocumentPositionParams &params,
      const verilog::BufferTrackerContainer &parsed_buffers);

  // Definition pointers are borrowed until the next rebuild or project change.
  const SymbolTableNode *FindDefinitionNode(std::string_view symbol);

  // Finds the symbol of the definition for the given identifier.
  const verible::Symbol *FindDefinitionSymbol(std::string_view symbol);

  // Finds references of a symbol provided in the ReferenceParams
  // message delivered in textDocument/references message.
  // Provides a list of references' locations
  std::vector<verible::lsp::Location> FindReferencesLocations(
      const verible::lsp::ReferenceParams &params,
      const verilog::BufferTrackerContainer &parsed_buffers);

  std::optional<verible::lsp::Range> FindRenameableRangeAtCursor(
      const verible::lsp::PrepareRenameParams &params,
      const verilog::BufferTrackerContainer &parsed_buffers);

  verible::lsp::WorkspaceEdit FindRenameLocationsAndCreateEdits(
      const verible::lsp::RenameParams &params,
      const verilog::BufferTrackerContainer &parsed_buffers,
      std::string *reason = nullptr);

  // Returns TokenInfo for token pointed by the LSP request based on
  // TextDocumentPositionParams. If text is not found, nullopt is returned.
  std::optional<verible::TokenInfo> GetTokenAtTextDocumentPosition(
      const verible::lsp::TextDocumentPositionParams &params,
      const verilog::BufferTrackerContainer &parsed_buffers) const;

  // Refresh file-list configuration for source navigation.
  const VerilogProject *ProjectForNavigation() {
    if (curr_project_) ReconcileProject();
    return curr_project_.get();
  }

  // Creates a symbol table for entire project (public: needed in unit-test)
  std::vector<absl::Status> BuildProjectSymbolTable();

  std::shared_ptr<const ProjectSnapshot> GetSnapshot();
  // Borrowed until the next rebuild or project change.
  const SymbolTable *GetResolvedSymbolTable();

  // Project generation, advanced for editor events and reconciled disk changes.
  uint64_t project_revision() const { return project_revision_; }
  void Invalidate();
  bool ReloadDiskFile(std::string_view path);

  // Provide parsed editor content. A nullptr closes the overlay, restoring
  // a listed disk source or removing an unlisted file.
  void UpdateFileContent(std::string_view path,
                         std::shared_ptr<const VerilogAnalyzer> parsed);

  // Create a listener to be wired up to a buffer tracker. Whenever we
  // there is a change in the editor, this will update our internal project.
  BufferTrackerContainer::ChangeCallback CreateBufferTrackerListener();

 private:
  void ReconcileProject();

  std::vector<absl::Status> RebuildSymbolTable();

  struct RenamePlan {
    verible::lsp::Range range;
    verible::lsp::WorkspaceEdit edit;
  };
  static verible::lsp::Position PositionAtOffset(
      const verible::TextStructureView &text, size_t offset);
  absl::StatusOr<RenamePlan> PlanMacroRename(
      const ProjectSnapshot &snapshot,
      const verible::lsp::TextDocumentPositionParams &params,
      const BufferTrackerContainer &buffers,
      std::optional<std::string_view> replacement);

  // Preparation and execution independently validate the current selection.
  absl::StatusOr<RenamePlan> PlanRename(
      const verible::lsp::TextDocumentPositionParams &params,
      const BufferTrackerContainer &buffers,
      std::optional<std::string_view> replacement);

  // Returns the Location of the symbol name in source file
  // pointed by the file_origin.
  // If given symbol name is not found, std::nullopt is returned.
  std::optional<verible::lsp::Location> GetLocationFromSymbolName(
      std::string_view symbol_name, const VerilogSourceFile *file_origin);

  // Internal function for CollectReferences that iterates over
  // ReferenceComponentNodes
  void CollectReferencesReferenceComponents(
      const ReferenceComponentNode *ref, const SymbolTableNode *ref_origin,
      const SymbolTableNode *definition_node,
      std::vector<verible::lsp::Location> *references);

  // Collects all references of a given symbol in the references
  // vector.
  void CollectReferences(const SymbolTableNode *context,
                         const SymbolTableNode *definition_node,
                         std::vector<verible::lsp::Location> *references);

  // Looks for verible.filelist file down in directory structure and loads
  // data to project, reconciling additions, removals and include paths.
  bool LoadProjectFileList(std::string_view current_dir);

  // Parse all the files in the project.
  void ParseProjectFiles(VerilogProject *project);

  // Path to the filelist file for the project
  std::string filelist_path_;

  std::optional<std::string> filelist_content_;
  std::vector<std::string> base_include_paths_;
  // Recheck search-path fallbacks even when the file list itself is unchanged.
  bool filelist_needs_recheck_ = false;
  bool filelist_has_missing_entries_ = false;
  std::vector<std::string> compilation_order_;
  FileList::PreprocessingInfo preprocessing_;
  std::set<std::string> listed_files_;
  std::set<std::string> open_files_;
  uint64_t project_revision_ = 0;

  // tells that symbol table should be rebuilt due to changes in files
  Changes changes_;
  bool deferred_ = false;
  bool prepared_ = false;
  std::function<bool()> cancel_;
  bool files_dirty_ = true;

  // current VerilogProject for which the symbol table is created
  std::shared_ptr<VerilogProject> curr_project_;
  std::shared_ptr<const ProjectSnapshot> snapshot_;
};

};  // namespace verilog

#endif  // VERILOG_TOOLS_LS_SYMBOL_TABLE_HANDLER_H
