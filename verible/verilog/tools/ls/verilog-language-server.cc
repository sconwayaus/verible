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

#include "verible/verilog/tools/ls/verilog-language-server.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/status/status.h"
#include "nlohmann/json.hpp"
#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol-enums.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/util/file-util.h"
#include "verible/common/util/init-command-line.h"
#include "verible/common/util/logging.h"
#include "verible/verilog/analysis/module-instantiation.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/tools/ls/hover.h"
#include "verible/verilog/tools/ls/lsp-conversion.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"
#include "verible/verilog/tools/ls/symbol-table-handler.h"
#include "verible/verilog/tools/ls/verible-lsp-adapter.h"

ABSL_FLAG(bool, variables_in_outline, true,
          "Variables should be included into the symbol outline");

ABSL_FLAG(bool, lsp_enable_hover, false,
          "Enable hover mode, which is experimental right now");

ABSL_FLAG(bool, lsp_check_instantiations, false,
          "Publish module instantiation diagnostics.");
ABSL_FLAG(bool, instantiation_omitted_input, true,
          "Report omitted input and interface ports in module instantiation "
          "diagnostics.");
ABSL_FLAG(bool, instantiation_omitted_output, false,
          "Report omitted output ports in module instantiation diagnostics.");
ABSL_FLAG(bool, instantiation_omitted_inout, false,
          "Report omitted inout ports in module instantiation diagnostics.");

namespace verilog {
namespace {

bool ReadBooleanOption(const nlohmann::json &options, const char *key,
                       bool fallback) {
  const auto it = options.find(key);
  return it != options.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

ModuleInstantiationOptions InstantiationOptionsFromFlags() {
  return {.omitted_input = absl::GetFlag(FLAGS_instantiation_omitted_input),
          .omitted_output = absl::GetFlag(FLAGS_instantiation_omitted_output),
          .omitted_inout = absl::GetFlag(FLAGS_instantiation_omitted_inout)};
}

std::string DiagnosticPath(std::string_view path) {
  return std::filesystem::path(path).lexically_normal().generic_string();
}

}  // namespace

VerilogLanguageServer::VerilogLanguageServer(bool push_diagnostic_notification,
                                             const WriteFun &write_fun)
    : push_diagnostics_(push_diagnostic_notification),
      instantiation_checks_enabled_(
          absl::GetFlag(FLAGS_lsp_check_instantiations)),
      instantiation_options_(InstantiationOptionsFromFlags()),
      dispatcher_(write_fun),
      text_buffers_(&dispatcher_) {
  // All bodies the stream splitter extracts are pushed to the json dispatcher
  stream_splitter_.SetMessageProcessor(
      [this](std::string_view header, std::string_view body) {
        dispatcher_.DispatchMessage(body);
      });

  // Whenever the text changes in the editor, reparse affected code.
  text_buffers_.SetChangeListener(parsed_buffers_.GetSubscriptionCallback());

  // Install the latest editor buffer before checking any of its callers.
  parsed_buffers_.AddChangeListener(
      [this, update = symbol_table_handler_.CreateBufferTrackerListener()](
          const std::string &uri, const BufferTracker *tracker) {
        update(uri, tracker);
        RefreshDiagnostics(uri);
      });
  SetRequestHandlers();
}

verible::lsp::InitializeResult VerilogLanguageServer::GetCapabilities() {
  // send response with information what we do.
  verible::lsp::InitializeResult result;
  this->include_variables = absl::GetFlag(FLAGS_variables_in_outline);
  const bool enable_hover = absl::GetFlag(FLAGS_lsp_enable_hover);
  result.serverInfo = {
      .name = "Verible Verilog language server.",
      .version = verible::GetRepositoryVersion(),
  };
  result.capabilities = {
      {
          "textDocumentSync",
          {
              {"openClose", true},  // Want open/close events
              {"change", 2},        // Incremental updates
          },
      },
      {"codeActionProvider", true},               // Autofixes for lint errors
      {"documentSymbolProvider", true},           // Symbol-outline of file
      {"documentRangeFormattingProvider", true},  // Format selection
      {"documentFormattingProvider", true},       // Full file format
      {"documentHighlightProvider", true},        // Highlight same symbol
      {"definitionProvider", true},               // Provide going to definition
      {"referencesProvider", true},               // Provide going to references
      // Hover available, but not yet offered to client until tested.
      {"hoverProvider", enable_hover},  // Hover info over cursor
      {"renameProvider", true},         // Provide symbol renaming
      {"diagnosticProvider",            // Pull model of diagnostics.
       {
           {"interFileDependencies", true},
           {"workspaceDiagnostics", false},
       }},
  };

  return result;
}

void VerilogLanguageServer::SetRequestHandlers() {
  // Exchange of capabilities.
  dispatcher_.AddRequestHandler("initialize",
                                [this](const nlohmann::json &params) {
                                  return InitializeRequestHandler(params);
                                });

  dispatcher_.AddRequestHandler(  // Provide diagnostics on request
      "textDocument/diagnostic",
      [this](const verible::lsp::DocumentDiagnosticParams &p) {
        const auto *tracker =
            parsed_buffers_.FindBufferTrackerOrNull(p.textDocument.uri);
        auto report = verilog::GenerateDiagnosticReport(tracker, p);
        if (tracker) {
          AppendInstantiationDiagnostics(p.textDocument.uri, -1, report.items);
        }
        return report;
      });

  dispatcher_.AddNotificationHandler(
      "workspace/didChangeConfiguration", [this](const nlohmann::json &p) {
        const auto settings = p.find("settings");
        if (settings == p.end()) return;
        const auto verible = settings->find("verible");
        if (verible == settings->end()) return;
        const auto options = verible->find("instantiationChecks");
        if (options == verible->end()) return;

        instantiation_checks_enabled_ = ReadBooleanOption(
            *options, "enabled", absl::GetFlag(FLAGS_lsp_check_instantiations));
        auto defaults = InstantiationOptionsFromFlags();
        instantiation_options_ = {
            .omitted_input = ReadBooleanOption(*options, "omittedInput",
                                               defaults.omitted_input),
            .omitted_output = ReadBooleanOption(*options, "omittedOutput",
                                                defaults.omitted_output),
            .omitted_inout = ReadBooleanOption(*options, "omittedInout",
                                               defaults.omitted_inout)};
        RefreshDiagnostics();
      });

  dispatcher_.AddNotificationHandler(
      "workspace/didChangeWatchedFiles", [this](const nlohmann::json &p) {
        const auto changes = p.find("changes");
        if (changes == p.end() || !changes->is_array()) return;
        bool updated = false;
        for (const auto &change : *changes) {
          const auto uri = change.find("uri");
          if (uri == change.end() || !uri->is_string()) continue;
          const auto &name = uri->get_ref<const std::string &>();
          if (parsed_buffers_.FindBufferTrackerOrNull(name)) continue;
          updated |= symbol_table_handler_.ReloadDiskFile(
              verible::lsp::LSPUriToPath(name));
        }
        if (updated) RefreshDiagnostics();
      });

  dispatcher_.AddRequestHandler(  // Provide autofixes
      "textDocument/codeAction",
      [this](const verible::lsp::CodeActionParams &p) {
        return verilog::GenerateCodeActions(
            &symbol_table_handler_,
            parsed_buffers_.FindBufferTrackerOrNull(p.textDocument.uri), p);
      });

  dispatcher_.AddRequestHandler(  // Provide document outline/index
      "textDocument/documentSymbol",
      [this](const verible::lsp::DocumentSymbolParams &p) {
        // The `false` sets the kate workaround to the set default, as it was
        // not set here
        return verilog::CreateDocumentSymbolOutline(
            parsed_buffers_.FindBufferTrackerOrNull(p.textDocument.uri), p,
            false, this->include_variables);
      });

  dispatcher_.AddRequestHandler(  // Highlight related symbols under cursor
      "textDocument/documentHighlight",
      [this](const verible::lsp::DocumentHighlightParams &p) {
        return verilog::CreateHighlightRanges(
            parsed_buffers_.FindBufferTrackerOrNull(p.textDocument.uri), p);
      });

  dispatcher_.AddRequestHandler(  // format range of file
      "textDocument/rangeFormatting",
      [this](const verible::lsp::DocumentFormattingParams &p) {
        return verilog::FormatRange(
            parsed_buffers_.FindBufferTrackerOrNull(p.textDocument.uri), p);
      });
  dispatcher_.AddRequestHandler(  // format entire file
      "textDocument/formatting",
      [this](const verible::lsp::DocumentFormattingParams &p) {
        return verilog::FormatRange(
            parsed_buffers_.FindBufferTrackerOrNull(p.textDocument.uri), p);
      });
  dispatcher_.AddRequestHandler(  // go-to definition
      "textDocument/definition",
      [this](const verible::lsp::DefinitionParams &p) {
        return symbol_table_handler_.FindDefinitionLocation(p, parsed_buffers_);
      });
  dispatcher_.AddRequestHandler(  // go-to references
      "textDocument/references",
      [this](const verible::lsp::ReferenceParams &p) {
        return symbol_table_handler_.FindReferencesLocations(p,
                                                             parsed_buffers_);
      });
  dispatcher_.AddRequestHandler(
      "textDocument/prepareRename",
      [this](const verible::lsp::PrepareRenameParams &p) -> nlohmann::json {
        auto range = symbol_table_handler_.FindRenameableRangeAtCursor(
            p, parsed_buffers_);
        if (range.has_value()) return range.value();
        return nullptr;
      });
  dispatcher_.AddRequestHandler(
      "textDocument/rename", [this](const verible::lsp::RenameParams &p) {
        return symbol_table_handler_.FindRenameLocationsAndCreateEdits(
            p, parsed_buffers_);
      });
  dispatcher_.AddRequestHandler(
      "textDocument/hover", [this](const verible::lsp::HoverParams &p) {
        return CreateHoverInformation(&symbol_table_handler_, parsed_buffers_,
                                      p);
      });
  // The client sends a request to shut down. Use that to exit our loop.
  dispatcher_.AddRequestHandler("shutdown", [this](const nlohmann::json &) {
    shutdown_requested_ = true;
    return nullptr;
  });
}

absl::Status VerilogLanguageServer::Step(const ReadFun &read_fun) {
  return stream_splitter_.PullFrom(read_fun);
}

absl::Status VerilogLanguageServer::Run(const ReadFun &read_fun) {
  shutdown_requested_ = false;
  absl::Status status = absl::OkStatus();
  while (status.ok() && !shutdown_requested_) {
    status = Step(read_fun);
  }
  return status;
}

void VerilogLanguageServer::PrintStatistics() const {
  if (shutdown_requested_) {
    std::cerr << "Shutting down due to shutdown request." << std::endl;
  }

  std::cerr << "Statistics" << std::endl;
  std::cerr << "Largest message seen: "
            << stream_splitter_.StatLargestBodySeen() / 1024 << " kiB "
            << std::endl;
  for (const auto &stats : dispatcher_.GetStatCounters()) {
    fprintf(stderr, "%30s %9d\n", stats.first.c_str(), stats.second);
  }
}

verible::lsp::InitializeResult VerilogLanguageServer::InitializeRequestHandler(
    const verible::lsp::InitializeParams &p) {
  // set VerilogProject for the symbol table, if possible
  if (const char *override_path = getenv("VERIBLE_LS_PROJECTROOT_OVERRIDE")) {
    ConfigureProject(override_path);
  } else if (!p.rootUri.empty()) {
    std::string path = verible::lsp::LSPUriToPath(p.rootUri);
    if (path.empty()) {
      LOG(ERROR) << "Unsupported rootUri in initialize request:  " << p.rootUri
                 << std::endl;
      path = p.rootUri;
    }
    ConfigureProject(path);
  } else if (!p.rootPath.empty()) {
    ConfigureProject(p.rootPath);
  } else {
    LOG(INFO) << "No root URI provided in language server initialization "
              << "from IDE. Assuming root='.'";
    ConfigureProject("");
  }
  return GetCapabilities();
}

void VerilogLanguageServer::ConfigureProject(std::string_view project_root) {
  LOG(INFO) << "Initializing with project-root '" << project_root << "'";
  std::string proj_root = {project_root.begin(), project_root.end()};
  if (proj_root.empty()) {
    proj_root = std::string(verible::file::Dirname(FindFileList(".")));
  }
  if (proj_root.empty()) proj_root = ".";
  proj_root =
      std::filesystem::absolute({proj_root.begin(), proj_root.end()}).string();
  std::shared_ptr<VerilogProject> proj = std::make_shared<VerilogProject>(
      proj_root, std::vector<std::string>(), "");
  symbol_table_handler_.SetProject(proj);
}

void VerilogLanguageServer::RefreshDiagnostics(std::string_view changed_uri) {
  auto previous = std::exchange(instantiation_findings_, {});
  if (instantiation_checks_enabled_ && text_buffers_.size() != 0) {
    if (const auto *table = symbol_table_handler_.GetResolvedSymbolTable()) {
      for (auto &finding :
           CheckModuleInstantiations(*table, instantiation_options_)) {
        auto path = DiagnosticPath(finding.path);
        instantiation_findings_[std::move(path)].push_back(std::move(finding));
      }
    }
  }
  if (!push_diagnostics_) return;

  parsed_buffers_.ForEachOpenBuffer([&](const std::string &uri,
                                        const BufferTracker *tracker) {
    const auto path = DiagnosticPath(verible::lsp::LSPUriToPath(uri));
    const auto old = previous.find(path);
    const auto current = instantiation_findings_.find(path);
    if (uri == changed_uri ||
        (old == previous.end()) != (current == instantiation_findings_.end()) ||
        (old != previous.end() && current != instantiation_findings_.end() &&
         old->second != current->second)) {
      SendDiagnostics(uri, tracker);
    }
  });
  if (!changed_uri.empty()) {
    const std::string uri(changed_uri);
    if (!parsed_buffers_.FindBufferTrackerOrNull(uri) &&
        previous.contains(DiagnosticPath(verible::lsp::LSPUriToPath(uri)))) {
      SendDiagnostics(uri, nullptr);
    }
  }
}

void VerilogLanguageServer::AppendInstantiationDiagnostics(
    std::string_view uri, int limit,
    std::vector<verible::lsp::Diagnostic> &diagnostics) const {
  const auto found = instantiation_findings_.find(
      DiagnosticPath(verible::lsp::LSPUriToPath(uri)));
  if (found == instantiation_findings_.end()) return;

  for (const auto &finding : found->second) {
    if (limit >= 0 && diagnostics.size() >= static_cast<size_t>(limit)) break;
    diagnostics.push_back({
        .range = RangeFromLineColumn(finding.range),
        .severity = verible::lsp::DiagnosticSeverity::kWarning,
        .has_severity = true,
        .code = std::string(finding.code),
        .has_code = true,
        .source = "verible-instantiation",
        .message = finding.message,
    });
  }
}

void VerilogLanguageServer::SendDiagnostics(const std::string &uri,
                                            const BufferTracker *tracker) {
  // Keep the same total limit for local and project push diagnostics.
  static constexpr int kDiagnosticLimit = 500;
  verible::lsp::PublishDiagnosticsParams params;
  params.uri = uri;
  if (tracker) {
    params.diagnostics = verilog::CreateDiagnostics(*tracker, kDiagnosticLimit);
    AppendInstantiationDiagnostics(uri, kDiagnosticLimit, params.diagnostics);
  }
  dispatcher_.SendNotification("textDocument/publishDiagnostics", params);
}

};  // namespace verilog
