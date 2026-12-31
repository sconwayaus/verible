// Copyright 2021-2022 The Verible Authors.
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

#include <cstddef>
#include <deque>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol-operators.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/text/macro-definition.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/text/token-info.h"
#include "verible/common/util/file-util.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/parser/verilog-lexer.h"
#include "verible/verilog/parser/verilog-token-enum.h"
#include "verible/verilog/preprocessor/verilog-preprocess.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"
#include "verible/verilog/tools/ls/macro-source.h"
#include "verible/verilog/tools/ls/symbol-table-handler.h"

namespace verilog {

std::string AbsoluteMacroPath(const std::filesystem::path &candidate) {
  namespace fs = std::filesystem;
  if (candidate.empty()) return {};
  std::error_code error;
  auto absolute = fs::absolute(candidate, error);
  // Match the forward slashes in paths decoded from editor file URIs.
  return error ? std::string() : absolute.lexically_normal().generic_string();
}

VerilogPreprocess::MacroIncludeOpener MacroIncludeOpener(
    const VerilogProject *project, const BufferTrackerContainer &buffers) {
  namespace fs = std::filesystem;
  return [project, &buffers](std::string_view includer, std::string_view name)
             -> std::optional<VerilogPreprocess::MacroInclude> {
    const auto read = [&](const fs::path &candidate)
        -> std::optional<VerilogPreprocess::MacroInclude> {
      const std::string resolved = AbsoluteMacroPath(candidate);
      if (resolved.empty()) return std::nullopt;
      if (const auto *tracker = buffers.FindBufferTrackerForPath(resolved)) {
        if (const auto buffer = tracker->current()) {
          return VerilogPreprocess::MacroInclude{
              resolved, std::string(buffer->parser().Data().Contents())};
        }
      }
      auto contents = verible::file::GetContentAsString(resolved);
      if (!contents.ok()) return std::nullopt;
      return VerilogPreprocess::MacroInclude{resolved, std::move(*contents)};
    };

    const fs::path include(name);
    if (include.empty()) return std::nullopt;
    if (include.is_absolute()) return read(include);
    if (!includer.empty()) {
      if (auto source = read(fs::path(includer).parent_path() / include)) {
        return source;
      }
    }
    if (project) {
      const fs::path root(project->TranslationUnitRoot());
      for (const auto &directory : project->IncludePaths()) {
        if (auto source = read(root / fs::path(directory) / include)) {
          return source;
        }
      }
      return read(root / include);
    }
    return std::nullopt;
  };
}

namespace {

using verible::TokenInfo;
using verible::lsp::Position;
using verible::lsp::Range;
using Source = VerilogPreprocessData::MacroIncludeSource;

// A shared header is copied for each inclusion. Use the physical source
// position to compare bindings and to issue one edit per occurrence.
using Site = std::pair<std::string, Position>;
struct Occurrence {
  Range range;
  std::string_view name;
  std::set<Site> definitions;
  bool unresolved = false;
};

struct MacroEdits {
  std::map<Site, Occurrence> occurrences;
  std::map<std::string, std::string_view> contents;
  std::set<std::string_view> unsafe_names;
  std::map<Site, std::string_view> inactive;
  std::set<Site> unsafe_definitions;
  std::set<Site> parameters;
  std::set<std::string_view> macro_names;
  std::optional<Site> selected;
};

// Macro bodies are opaque to the outer lexer. Lex their original text
// without expanding it, including arguments of nested macro invocations.
void VisitBody(std::string_view body,
               const std::function<void(const TokenInfo &)> &visit) {
  RecursiveLexText(body, [&](const TokenInfo &token) {
    if (token.token_enum() == MacroArg) {
      VisitBody(token.text(), visit);
    } else {
      visit(token);
    }
  });
}

// A declaration in replacement text can introduce names at the expansion
// site. Those names lack a unique source binding in the unexpanded tree.
bool IntroducesDeclaration(int kind) {
  switch (kind) {
    case TK_module:
    case TK_interface:
    case TK_package:
    case TK_class:
    case TK_function:
    case TK_task:
    case TK_typedef:
    case TK_parameter:
    case TK_localparam:
    case TK_wire:
    case TK_reg:
    case TK_logic:
    case TK_bit:
    case TK_int:
    case TK_integer:
      return true;
    default:
      return false;
  }
}

bool IsInvocation(int kind) {
  return kind == MacroIdentifier || kind == MacroCallId ||
         kind == MacroIdItem || kind == MacroNumericWidth;
}

}  // namespace

absl::StatusOr<SymbolTableHandler::RenamePlan>
SymbolTableHandler::PlanMacroRename(
    const ProjectSnapshot &snapshot,
    const verible::lsp::TextDocumentPositionParams &params,
    const BufferTrackerContainer &buffers,
    std::optional<std::string_view> replacement) {
  using verible::lsp::LSPUriToPath;
  using verible::lsp::PathToLSPUri;
  const auto &project = snapshot.project();
  const auto path = AbsoluteMacroPath(LSPUriToPath(params.textDocument.uri));
  if (path.empty() ||
      (!snapshot.filelist_path_.empty() && !snapshot.complete_filelist_)) {
    return absl::FailedPreconditionError(
        "Macro rename requires complete sources");
  }
  if (replacement) {
    VerilogLexer lexer(*replacement);
    const auto &name = lexer.DoNextToken();
    if (name.token_enum() != SymbolIdentifier || name.text() != *replacement ||
        *replacement == "__FILE__" || *replacement == "__LINE__")
      return absl::InvalidArgumentError(
          "Expected an ordinary macro identifier");
  }

  std::vector<VerilogPreprocess::MacroInclude> roots;
  for (const auto &key : snapshot.compilation_order_) {
    const auto *file = project.LookupRegisteredFile(key);
    if (!file || !file->GetTextStructure())
      return absl::FailedPreconditionError("Cannot read a listed macro source");
    roots.push_back({AbsoluteMacroPath(file->ResolvedPath()),
                     std::string(file->GetContent())});
  }
  const auto open = MacroIncludeOpener(&project, buffers);
  // Appending a scan must not copy earlier results that own included text.
  std::deque<VerilogPreprocessData> scans;
  MacroEdits edits;
  const auto scan =
      [&](const std::vector<VerilogPreprocess::MacroInclude> &files) {
        auto &data = scans.emplace_back(VerilogPreprocess::ScanMacroProject(
            files, open, snapshot.preprocessing_));
        if (!data.errors.empty()) return false;
        for (const auto &source : data.macro_include_sources) {
          const auto text = source.text->Data().Contents();
          if (edits.contents.try_emplace(source.path, text).first->second !=
              text)
            return false;
        }
        return true;
      };
  if (!roots.empty() && !scan(roots))
    return absl::FailedPreconditionError(
        "Cannot verify project macro bindings");

  // Unlisted open documents have no known compilation order. Scan each as
  // a separate root unless it was already reached through an include.
  bool complete = true;
  buffers.ForEachOpenBuffer([&](const std::string &uri,
                                const BufferTracker *tracker) {
    const auto root = AbsoluteMacroPath(LSPUriToPath(uri));
    if (!complete || edits.contents.count(root)) return;
    const auto buffer = tracker->current();
    complete = buffer && !root.empty() &&
               scan({{root, std::string(buffer->parser().Data().Contents())}});
  });
  if (!complete)
    return absl::FailedPreconditionError("Cannot verify open macro sources");

  for (const auto &data : scans) {
    std::map<const char *, const Source *> sources;
    for (const auto &source : data.macro_include_sources)
      sources.emplace(source.text->Data().Contents().data(), &source);

    const auto locate = [&](std::string_view name) -> std::optional<Site> {
      const auto after = sources.upper_bound(name.data());
      if (after == sources.begin()) return std::nullopt;
      const auto &source = *std::prev(after)->second;
      const auto &text = source.text->Data();
      if (!text.ContainsText(name)) return std::nullopt;
      return Site{source.path,
                  PositionAtOffset(text, name.data() - text.Contents().data())};
    };
    const auto record = [&](std::string_view name,
                            const std::optional<Site> &definition) {
      const auto site = locate(name);
      if (!site) {
        edits.unsafe_names.insert(name);
        return;
      }
      const auto &[file, start] = *site;
      Range range{.start = start, .end = start};
      range.end.character += static_cast<int>(name.size());
      auto &entry = edits.occurrences[*site];
      entry.range = range;
      entry.name = name;
      if (definition)
        entry.definitions.insert(*definition);
      else
        entry.unresolved = true;
      if (file == path && params.position >= start &&
          params.position < range.end)
        edits.selected = site;
    };
    const auto record_use =
        [&](const VerilogPreprocessData::MacroInvocation &use) {
          auto name = use.invocation.text();
          if (name.starts_with('`')) name.remove_prefix(1);
          edits.macro_names.insert(name);
          if (!use.active) {
            if (const auto site = locate(name))
              edits.inactive.emplace(*site, name);
            return;
          }
          record(name, use.definition ? locate(use.definition->text())
                                      : std::nullopt);
        };
    for (const auto &call : data.macro_invocations) record_use(call);
    for (const auto &directive : data.macro_directives) record_use(directive);

    // Re-including a header may register the very same physical declaration.
    // A different definition without an intervening undef is ambiguous.
    for (const auto &warning : data.warnings) {
      const auto name = warning.token_info.text();
      const auto site = locate(name);
      for (const auto &definition : data.macro_history) {
        if (definition.Name() == name && locate(definition.Name()) != site)
          edits.unsafe_names.insert(name);
      }
    }

    for (const auto &definition : data.macro_history) {
      const auto id = locate(definition.Name());
      if (!id)
        return absl::FailedPreconditionError("Missing macro declaration");
      if (!edits.occurrences.count(*id)) continue;
      std::map<std::string_view, Site> formals;
      for (const auto &formal : definition.Parameters()) {
        const auto site = locate(formal.name.text());
        if (!site || !formals.emplace(formal.name.text(), *site).second)
          return absl::FailedPreconditionError("Ambiguous macro parameter");
        edits.parameters.insert(*site);
        record(formal.name.text(), site);
      }
      const auto body = definition.DefinitionText().text();
      bool unsafe = false;
      bool capture = replacement && formals.count(*replacement);
      const auto inspect = [&](const TokenInfo &token) {
        const auto text = token.text();
        if (IsInvocation(token.token_enum())) {
          // These references are resolved at expansion time.
          edits.unsafe_names.insert(text.substr(1));
          unsafe = true;
        } else if (const auto formal = formals.find(text);
                   formal != formals.end()) {
          // Macro substitution matches token text, including keywords, before
          // the expanded text is interpreted as SystemVerilog.
          record(text, formal->second);
        } else if (token.token_enum() == TK_OTHER || text.starts_with('`') ||
                   IntroducesDeclaration(token.token_enum())) {
          unsafe = true;
        } else if (token.token_enum() == SymbolIdentifier) {
          if (replacement && text == *replacement) capture = true;
        }
      };
      VisitBody(body, inspect);
      for (const auto &formal : definition.Parameters()) {
        if (formal.HasDefaultText()) {
          // Default values are actual argument text, not body substitutions.
          VisitBody(formal.default_value.text(), [&](const TokenInfo &token) {
            if (IsInvocation(token.token_enum())) {
              edits.unsafe_names.insert(token.text().substr(1));
              unsafe = true;
            } else if (token.text().starts_with('`') ||
                       token.token_enum() == TK_OTHER) {
              unsafe = true;
            }
          });
        }
      }
      if (unsafe) edits.unsafe_definitions.insert(*id);
      if (unsafe || capture) {
        for (const auto &[name, site] : formals)
          edits.unsafe_definitions.insert(site);
      }
    }
  }

  // A guarded header may be included again with its entire body inactive.
  // Only a distinct, unverified source occurrence makes the name ambiguous.
  for (const auto &[site, name] : edits.inactive) {
    if (!edits.occurrences.count(site)) edits.unsafe_names.insert(name);
  }
  if (!edits.selected)
    return absl::InvalidArgumentError(
        "Select a macro name or formal parameter");
  const auto &selected = edits.occurrences.at(*edits.selected);
  if (selected.unresolved || selected.definitions.size() != 1)
    return absl::FailedPreconditionError("No unique active macro definition");
  const auto &target = *selected.definitions.begin();
  if (edits.unsafe_definitions.count(target))
    return absl::FailedPreconditionError(
        "Unsafe expansion or macro parameter capture");
  if (replacement && *replacement == selected.name)
    return absl::InvalidArgumentError("Choose a different name");
  const bool formal = edits.parameters.count(target);
  if (!formal && (edits.unsafe_names.count(selected.name) ||
                  (replacement && edits.unsafe_names.count(*replacement))))
    return absl::FailedPreconditionError(
        "Unverified macro use in a conditional or expansion");

  if (!formal && replacement) {
    // A bare identifier can become a compiler directive after a backtick.
    const std::string invocation = "`" + std::string(*replacement);
    VerilogLexer lexer(invocation);
    if (!IsInvocation(lexer.DoNextToken().token_enum()))
      return absl::InvalidArgumentError("Reserved compiler directive name");
    if (edits.macro_names.count(*replacement))
      return absl::FailedPreconditionError("Macro name already used");
  }
  for (const auto &define : snapshot.preprocessing_.defines) {
    if (!formal && (define.name == selected.name ||
                    (replacement && define.name == *replacement)))
      return absl::FailedPreconditionError(
          "Macro name is defined by the file list");
  }
  RenamePlan plan;
  plan.range = selected.range;
  for (const auto &[site, occurrence] : edits.occurrences) {
    if (!occurrence.definitions.count(target)) {
      continue;
    }
    if (occurrence.unresolved || occurrence.definitions.size() != 1)
      return absl::FailedPreconditionError(
          "Conflicting macro bindings in shared source");
    if (!replacement) continue;
    const auto *tracker = buffers.FindBufferTrackerForPath(site.first);
    const auto uri =
        tracker ? tracker->current()->uri() : PathToLSPUri(site.first);
    plan.edit.changes[uri].push_back(verible::lsp::TextEdit{
        .range = occurrence.range, .newText = std::string(*replacement)});
  }
  for (const auto &[file, contents] : edits.contents) {
    const auto *tracker = buffers.FindBufferTrackerForPath(file);
    if (tracker) {
      const auto buffer = tracker->current();
      if (buffer && buffer->parser().Data().Contents() == contents) continue;
    } else {
      const auto disk = verible::file::GetContentAsString(file);
      if (disk.ok() && *disk == contents) continue;
    }
    return absl::AbortedError("Source changed during macro rename");
  }
  if (FindFileList(project.TranslationUnitRoot()) != snapshot.filelist_path_)
    return absl::AbortedError("File list changed during macro rename");
  if (snapshot.filelist_content_) {
    const auto current =
        verible::file::GetContentAsString(snapshot.filelist_path_);
    if (!current.ok() || *current != *snapshot.filelist_content_)
      return absl::AbortedError("File list changed during macro rename");
  }
  return plan;
}

}  // namespace verilog
