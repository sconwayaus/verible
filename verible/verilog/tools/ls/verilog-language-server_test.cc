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

#include "verible/verilog/tools/ls/verilog-language-server.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol-enums.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/strings/line-column-map.h"
#include "verible/common/util/file-util.h"
#include "verible/verilog/analysis/verilog-linter.h"

#undef ASSERT_OK
#define ASSERT_OK(value)                             \
  if (const auto &status__ = (value); status__.ok()) \
    ;                                                \
  else                                               \
    EXPECT_TRUE(status__.ok()) << status__

namespace verilog {
namespace {

// TODO (glatosinski) for JSON messages use types defined in lsp-protocol.h

using nlohmann::json;
using verible::lsp::CompletionItemKind;
using verible::lsp::PathToLSPUri;

// TODO (glatosinski) use better sample modules
static constexpr std::string_view  //
    kSampleModuleA(
        R"(module a;
  assign var1 = 1'b0;
  assign var2 = var1 | 1'b1;
endmodule
)");
static constexpr std::string_view  //
    kSampleModuleB(
        R"(module b;
  assign var1 = 1'b0;
  assign var2 = var1 | 1'b1;
  a vara;
  assign vara.var1 = 1'b1;
endmodule
)");

TEST(VerilogLanguageServerRunTest, CancelledAndObsoleteCompletions) {
  constexpr std::string_view uri = "file:///unsaved.sv";
  std::string request_stream;
  const auto add = [&](std::string_view method, json params,
                       json id = nullptr) {
    json request = {{"jsonrpc", "2.0"}, {"method", method}, {"params", params}};
    if (!id.is_null()) request["id"] = id;
    const std::string body = request.dump();
    absl::StrAppend(&request_stream, "Content-Length: ", body.size(),
                    "\r\n\r\n", body);
  };
  const auto document = [&](int version) {
    return json{{"uri", uri}, {"version", version}};
  };
  const json position = {{"line", 0}, {"character", 44}};
  const json completion = {{"textDocument", {{"uri", uri}}},
                           {"position", position}};
  add("initialize", nullptr, 1);
  auto opening_document = document(1);
  opening_document["text"] =
      "module m; int old_value; int out; assign out = va; endmodule";
  add("textDocument/didOpen", {{"textDocument", opening_document}});
  add("textDocument/completion", completion, 2);
  add("$/cancelRequest", {{"id", 2}});
  add("textDocument/completion", completion, "old");
  add("textDocument/didChange",
      {{"textDocument", document(2)},
       {"contentChanges",
        {{{"text",
           "module m; int valid; int out; assign out = va; endmodule"}}}}});
  add("textDocument/completion", completion, "latest");
  // A late duplicate/older update must not invalidate completion at version 2.
  add("textDocument/didChange",
      {{"textDocument", document(1)}, {"contentChanges", {{{"text", ""}}}}});
  add("textDocument/completion", completion, "after-stale-change");
  add("shutdown", nullptr, 3);

  std::map<json, json> responses;
  VerilogLanguageServer server(false, [&](std::string_view reply) {
    const auto response = json::parse(reply);
    if (response.contains("id")) responses[response["id"]] = response;
  });
  ASSERT_OK(server.Run([&](char *data, int capacity) {
    const size_t count =
        std::min(request_stream.size(), static_cast<size_t>(capacity));
    std::copy_n(request_stream.begin(), count, data);
    request_stream.erase(0, count);
    return static_cast<int>(count);
  }));
  EXPECT_EQ(responses[2]["error"]["code"], -32800);
  EXPECT_EQ(responses["old"]["error"]["code"], -32801);
  for (const auto *request : {"latest", "after-stale-change"}) {
    const auto &items = responses[request]["result"];
    ASSERT_TRUE(items.is_array()) << responses[request].dump();
    ASSERT_EQ(items.size(), 1) << items.dump();
    EXPECT_EQ(items.front()["label"], "valid");
  }
}

TEST(VerilogLanguageServerRunTest, BackgroundInstantiationDiagnostics) {
  const std::string caller =
      PathToLSPUri(std::filesystem::absolute("caller.sv").string());
  const std::string child =
      PathToLSPUri(std::filesystem::absolute("child.sv").string());
  std::string input;
  const auto add = [&](std::string_view method, json params, int id = 0) {
    json message = {{"jsonrpc", "2.0"}, {"method", method}, {"params", params}};
    if (id) message["id"] = id;
    const auto body = message.dump();
    absl::StrAppend(&input, "Content-Length: ", body.size(), "\r\n\r\n", body);
  };
  add("initialize", nullptr, 1);
  add("workspace/didChangeConfiguration",
      {{"settings",
        {{"verible", {{"instantiationChecks", {{"enabled", true}}}}}}}});
  const auto open = [&](const std::string &uri, std::string_view text) {
    add("textDocument/didOpen",
        {{"textDocument", {{"uri", uri}, {"version", 1}, {"text", text}}}});
  };
  open(caller, "module caller; child u(); endmodule\n");
  open(child, "module child; endmodule\n");
  add("textDocument/didChange",
      {{"textDocument", {{"uri", child}, {"version", 2}}},
       {"contentChanges",
        {{{"text", "module child(input logic ready); endmodule\n"}}}}});

  // Wait for the debounced publication before pulling. No project request
  // should be needed to trigger the check.
  std::promise<void> published;
  std::vector<json> pushes;
  std::map<int, json> pulls;
  VerilogLanguageServer server(true, [&](std::string_view reply) {
    const auto response = json::parse(reply);
    if (response.contains("id")) {
      const int id = response.at("id");
      if (id == 2 || id == 3) pulls[id] = response.at("result").at("items");
    } else if (response.at("method") == "textDocument/publishDiagnostics" &&
               response.at("params").at("uri") == caller) {
      pushes.push_back(response.at("params").at("diagnostics"));
      if (pushes.size() == 2) published.set_value();
    }
  });
  bool sent_shutdown = false;
  ASSERT_OK(server.Run([&](char *data, int capacity) {
    if (input.empty() && !sent_shutdown) {
      EXPECT_EQ(published.get_future().wait_for(std::chrono::seconds(10)),
                std::future_status::ready);
      const json doc = {{"textDocument", {{"uri", caller}}}};
      add("textDocument/diagnostic", doc, 2);
      add("textDocument/didChange",
          {{"textDocument", {{"uri", child}, {"version", 3}}},
           {"contentChanges", {{{"text", "module other; endmodule\n"}}}}});
      add("textDocument/diagnostic", doc, 3);
      add("shutdown", nullptr, 4);
      sent_shutdown = true;
    }
    const auto count = std::min(input.size(), static_cast<size_t>(capacity));
    std::copy_n(input.begin(), count, data);
    input.erase(0, count);
    return static_cast<int>(count);
  }));
  ASSERT_EQ(pushes.size(), 3);
  EXPECT_EQ(pushes[0], pushes[2]);
  ASSERT_EQ(pushes[1].size(), pushes[0].size() + 1);
  EXPECT_EQ(pushes[1].back()["code"], "instantiation-omitted-port");
  EXPECT_EQ(pulls[2], pushes[1]);
  EXPECT_EQ(pulls[3], pushes[2]);
}

class VerilogLanguageServerTest : public ::testing::Test {
 public:
  // Sends initialize request from client mock to the Language Server.
  // It does not parse the response nor fetch it in any way (for other
  // tests to check e.g. server/client capabilities).
  virtual absl::Status InitializeCommunication() {
    const std::string_view initialize =
        R"({ "jsonrpc": "2.0", "id": 1, "method": "initialize", "params": null })";

    SetRequest(initialize);
    return ServerStep();
  }

  // Runs SetRequest and ServerStep, returning the status from the
  // Language Server
  // TODO: accept nlohmann::json object directly ?
  absl::Status SendRequest(std::string_view request) {
    SetRequest(request);
    return ServerStep();
  }

  // Returns the latest responses from the Language Server
  std::string GetResponse() {
    std::string response = response_stream_.str();
    response_stream_.str("");
    response_stream_.clear();
    absl::SetFlag(&FLAGS_rules_config_search, true);
    return response;
  }

  // Returns response to textDocument/initialize request
  const std::string &GetInitializeResponse() const {
    return initialize_response_;
  }

 protected:
  // Wraps request for the Language Server in RPC header
  void SetRequest(std::string_view request) {
    request_stream_.clear();
    request_stream_.str(
        absl::StrCat("Content-Length: ", request.size(), "\r\n\r\n", request));
  }

  // Performs single VerilogLanguageServer step, fetching latest request
  absl::Status ServerStep() {
    return server_->Step([this](char *message, int size) -> int {
      request_stream_.read(message, size);
      return request_stream_.gcount();
    });
  }

  // Sets up the testing environment - creates Language Server object and
  // sends textDocument/initialize request.
  // It stores the response in initialize_response field for further processing
  void SetUp() override {  // not yet final
    const bool push_notifications = true;
    server_ = std::make_unique<VerilogLanguageServer>(
        push_notifications,
        [this](std::string_view response) { response_stream_ << response; });

    absl::Status status = InitializeCommunication();
    EXPECT_TRUE(status.ok()) << "Failed to read request:  " << status;
    initialize_response_ = GetResponse();
  }

  // Currently tested instance of VerilogLanguageServer
  std::unique_ptr<VerilogLanguageServer> server_;

  // Response from textDocument/initialize request - left for checking e.g
  // server capabilities
  std::string initialize_response_;

  // Stream for passing requests to the Language Server
  std::stringstream request_stream_;

  // Stream for receiving responses from the Language Server
  std::stringstream response_stream_;
};

class VerilogLanguageServerSymbolTableTest : public VerilogLanguageServerTest {
 public:
  absl::Status InitializeCommunication() final {
    json initialize_request = {
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "initialize"},
        {"params", {{"rootUri", PathToLSPUri(root_dir)}}}};
    if (SupportsCompletionSnippets()) {
      initialize_request["params"]["capabilities"]["textDocument"]["completion"]
                        ["completionItem"]["snippetSupport"] = true;
    }
    if (SupportsRichCompletion()) {
      auto &item = initialize_request["params"]["capabilities"]["textDocument"]
                                     ["completion"]["completionItem"];
      item["labelDetailsSupport"] = true;
      item["documentationFormat"] = {"markdown", "plaintext"};
    }
    return SendRequest(initialize_request.dump());
  }

 protected:
  virtual bool SupportsCompletionSnippets() const { return false; }
  virtual bool SupportsRichCompletion() const { return false; }

  void SetUp() final {
    absl::SetFlag(&FLAGS_rules_config_search, true);
    std::string test_name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::replace(test_name.begin(), test_name.end(), '/', '_');
    root_dir = verible::file::JoinPath(::testing::TempDir(), test_name);
    absl::Status status = verible::file::CreateDir(root_dir);
    ASSERT_OK(status) << status;
    VerilogLanguageServerTest::SetUp();
  }

  void TearDown() final { std::filesystem::remove(root_dir); }

  // path to the project
  std::string root_dir;
};

// Verifies textDocument/initialize request handling
TEST_F(VerilogLanguageServerTest, InitializeRequest) {
  std::string response_str = GetInitializeResponse();
  json response = json::parse(response_str);

  EXPECT_EQ(response["id"], 1) << "Response message ID invalid";
  EXPECT_EQ(response["result"]["serverInfo"]["name"],
            "Verible Verilog language server.")
      << "Invalid Language Server name";
  EXPECT_EQ(response["result"]["capabilities"]["textDocumentSync"]["save"],
            true);
}

static std::string DidOpenRequest(std::string_view name,
                                  std::string_view content) {
  return nlohmann::json{//
                        {"jsonrpc", "2.0"},
                        {"method", "textDocument/didOpen"},
                        {"params",
                         {{"textDocument",
                           {
                               {"uri", name},
                               {"text", content},
                           }}}}}
      .dump();
}

TEST_F(VerilogLanguageServerSymbolTableTest, RefreshInstantiationDiagnostics) {
  const std::string child_path = verible::file::JoinPath(root_dir, "child.sv");
  const std::string child_uri = PathToLSPUri(child_path);
  const std::string caller_uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "caller.sv"));
  const std::string filelist_path =
      verible::file::JoinPath(root_dir, "verible.filelist");
  constexpr std::string_view child = "module child; endmodule\n";
  constexpr std::string_view child_with_input =
      "module child(input logic ready); endmodule\n";
  constexpr std::string_view open_caller =
      "module caller;\n  child u();\nendmodule\n";
  constexpr std::string_view connected_caller =
      "module caller;\n  child u(.ready(1'b1));\nendmodule\n";

  ASSERT_OK(verible::file::SetContents(child_path, child));
  // Absolute file-list entries are common in generated project file lists.
  ASSERT_OK(verible::file::SetContents(filelist_path, child_path + "\n"));

  const auto send_notification = [&](std::string_view method,
                                     const json &params) {
    const json notification{
        {"jsonrpc", "2.0"}, {"method", method}, {"params", params}};
    ASSERT_OK(SendRequest(notification.dump()));
  };
  const auto change = [&](const std::string &uri, std::string_view text) {
    send_notification("textDocument/didChange",
                      {{"textDocument", {{"uri", uri}}},
                       {"contentChanges", json::array({{{"text", text}}})}});
  };
  const auto caller_findings = [&]() {
    std::istringstream response(GetResponse());
    json findings = json::array();
    bool published = false;
    while ((response >> std::ws).peek() != std::char_traits<char>::eof()) {
      json message;
      response >> message;
      if (message["method"] != "textDocument/publishDiagnostics" ||
          message["params"]["uri"] != caller_uri) {
        continue;
      }
      published = true;
      for (const auto &diagnostic : message["params"]["diagnostics"]) {
        if (diagnostic["source"] == "verible-instantiation") {
          findings.push_back(diagnostic);
        }
      }
    }
    return std::pair(published, findings);
  };

  ASSERT_OK(SendRequest(DidOpenRequest(caller_uri, open_caller)));
  auto initial = caller_findings();
  EXPECT_TRUE(initial.first);
  EXPECT_TRUE(initial.second.empty());
  ASSERT_OK(SendRequest(DidOpenRequest(child_uri, child)));
  EXPECT_FALSE(caller_findings().first);

  const auto configure = [&](const json &options) {
    send_notification(
        "workspace/didChangeConfiguration",
        {{"settings", {{"verible", {{"instantiationChecks", options}}}}}});
  };
  change(child_uri, child_with_input);
  EXPECT_FALSE(caller_findings().first);
  configure({{"enabled", true}});
  const auto missing = caller_findings();
  ASSERT_TRUE(missing.first);
  ASSERT_EQ(missing.second.size(), 1);
  EXPECT_EQ(missing.second[0]["code"], "instantiation-omitted-port");
  EXPECT_EQ(missing.second[0]["range"]["start"]["line"], 1);
  EXPECT_EQ(missing.second[0]["range"]["start"]["character"], 8);
  EXPECT_EQ(missing.second[0]["range"]["end"]["character"], 9);

  const json pull_request{
      {"jsonrpc", "2.0"},
      {"id", 2},
      {"method", "textDocument/diagnostic"},
      {"params", {{"textDocument", {{"uri", caller_uri}}}}}};
  ASSERT_OK(SendRequest(pull_request.dump()));
  const auto pulled = json::parse(GetResponse());
  const auto &items = pulled["result"]["items"];
  EXPECT_NE(std::find(items.begin(), items.end(), missing.second[0]),
            items.end());

  change(caller_uri, connected_caller);
  auto fixed = caller_findings();
  EXPECT_TRUE(fixed.first);
  EXPECT_TRUE(fixed.second.empty());

  change(caller_uri, open_caller);
  ASSERT_EQ(caller_findings().second.size(), 1);
  configure({{"enabled", true}, {"omittedInput", false}});
  auto direction_disabled = caller_findings();
  EXPECT_TRUE(direction_disabled.first);
  EXPECT_TRUE(direction_disabled.second.empty());
  configure({{"enabled", true}, {"omittedInput", true}});
  ASSERT_EQ(caller_findings().second.size(), 1);
  configure({{"enabled", false}});
  auto disabled = caller_findings();
  EXPECT_TRUE(disabled.first);
  EXPECT_TRUE(disabled.second.empty());
  configure({{"enabled", true}});
  ASSERT_EQ(caller_findings().second.size(), 1);

  // Rename the declaration in the unsaved child buffer. The previous binding
  // must disappear even though the caller has not changed.
  change(child_uri, "module other(input logic ready); endmodule\n");
  auto unavailable = caller_findings();
  EXPECT_TRUE(unavailable.first);
  EXPECT_TRUE(unavailable.second.empty());

  // Closing the buffer falls back to disk. A client file-watcher can then
  // trigger reanalysis without opening the declaration in an editor.
  send_notification("textDocument/didClose",
                    {{"textDocument", {{"uri", child_uri}}}});
  EXPECT_FALSE(caller_findings().first);
  ASSERT_OK(verible::file::SetContents(child_path, child_with_input));
  const auto watch = [&](int type) {
    send_notification(
        "workspace/didChangeWatchedFiles",
        {{"changes", json::array({{{"uri", child_uri}, {"type", type}}})}});
  };
  watch(2);
  ASSERT_EQ(caller_findings().second.size(), 1);
  ASSERT_TRUE(std::filesystem::remove(child_path));
  watch(3);
  const auto deleted = caller_findings();
  EXPECT_TRUE(deleted.first);
  EXPECT_TRUE(deleted.second.empty());

  ASSERT_TRUE(std::filesystem::remove(filelist_path));
}

// Checks automatic diagnostics for opened file and textDocument/diagnostic
// request for file with invalid syntax
TEST_F(VerilogLanguageServerTest, SyntaxError) {
  const std::string wrong_file =
      DidOpenRequest("file://syntaxerror.sv", "brokenfile");
  ASSERT_OK(SendRequest(wrong_file)) << "process file with syntax error";
  json response = json::parse(GetResponse());
  EXPECT_EQ(response["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(response["params"]["uri"], "file://syntaxerror.sv")
      << "Diagnostics for invalid file";
  EXPECT_TRUE(absl::StrContains(
      response["params"]["diagnostics"][0]["message"].get<std::string>(),
      "syntax error"))
      << "No syntax error found";

  // query diagnostics explicitly
  const std::string_view diagnostic_request = R"(
    {
      "jsonrpc": "2.0", "id": 2, "method": "textDocument/diagnostic",
      "params":
      {
        "textDocument": {"uri": "file://syntaxerror.sv"}
      }
    }
  )";
  ASSERT_OK(SendRequest(diagnostic_request))
      << "Failed to process file with syntax error";
  response = json::parse(GetResponse());
  EXPECT_EQ(response["id"], 2) << "Invalid id";
  EXPECT_EQ(response["result"]["kind"], "full") << "Diagnostics kind invalid";
  EXPECT_TRUE(absl::StrContains(
      response["result"]["items"][0]["message"].get<std::string>(),
      "syntax error"))
      << "No syntax error found";
}

// Tests diagnostics for file with linting error before and after fix
TEST_F(VerilogLanguageServerTest, LintErrorDetection) {
  const std::string lint_error =
      DidOpenRequest("file://mini.sv", "module mini();\nendmodule");
  ASSERT_OK(SendRequest(lint_error)) << "process file with linting error";

  const json diagnostics = json::parse(GetResponse());

  // Firstly, check correctness of diagnostics
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics["params"]["uri"], "file://mini.sv")
      << "Diagnostics for invalid file";
  EXPECT_TRUE(absl::StrContains(
      diagnostics["params"]["diagnostics"][0]["message"].get<std::string>(),
      "File must end with a newline."))
      << "No syntax error found";
  EXPECT_EQ(diagnostics["params"]["diagnostics"][0]["range"]["start"]["line"],
            1);
  EXPECT_EQ(
      diagnostics["params"]["diagnostics"][0]["range"]["start"]["character"],
      9);

  // Secondly, request a code action at the EOF error message position
  const std::string_view action_request =
      R"({"jsonrpc":"2.0", "id":10, "method":"textDocument/codeAction","params":{"textDocument":{"uri":"file://mini.sv"},"range":{"start":{"line":1,"character":9},"end":{"line":1,"character":9}}}})";
  ASSERT_OK(SendRequest(action_request));

  const json action = json::parse(GetResponse());
  EXPECT_EQ(action["id"], 10);
  EXPECT_EQ(
      action["result"][0]["edit"]["changes"]["file://mini.sv"][0]["newText"],
      "\n");
  // Thirdly, apply change suggested by a code action and check diagnostics
  const std::string_view apply_fix =
      R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"file://mini.sv"},"contentChanges":[{"range":{"start":{"character":9,"line":1},"end":{"character":9,"line":1}},"text":"\n"}]}})";
  ASSERT_OK(SendRequest(apply_fix));

  const json diagnostic_of_fixed = json::parse(GetResponse());
  EXPECT_EQ(diagnostic_of_fixed["method"], "textDocument/publishDiagnostics");
  EXPECT_EQ(diagnostic_of_fixed["params"]["uri"], "file://mini.sv");
  EXPECT_EQ(diagnostic_of_fixed["params"]["diagnostics"].size(), 0);
}

TEST_F(VerilogLanguageServerSymbolTableTest, QualifiesPackageReferences) {
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "packages.sv\n", "verible.filelist");
  constexpr std::string_view package_source = R"(package bus_pkg;
  typedef enum logic {IDLE, BUSY} state_t;
  typedef struct packed {logic valid;} packet_t;
  typedef union packed {logic a; logic b;} word_t;
  typedef int count_t;
  parameter int WIDTH = 8;
  localparam int BASE = 1;
  function automatic int clog2(input int value);
    return $clog2(value);
  endfunction
  task automatic reset_count();
  endtask
  class driver;
  endclass
  class cfg;
    static int max_err;
  endclass
  int global_count;
  wire global_net;
endpackage
)";
  const verible::file::testing::ScopedTestFile packages(
      root_dir, package_source, "packages.sv");

  constexpr std::string_view source = R"(module consumer;
  import bus_pkg::*;
  state_t state = /*é🙂*/ IDLE;
  packet_t packet;
  word_t word_value;
  count_t tally;
  logic [WIDTH-BASE:0] data;
  driver d;
  int errors = cfg::max_err;
  int count = global_count;
  wire net_value = global_net;
  initial begin
    tally = clog2(17);
    reset_count();
  end
endmodule
)";
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "consumer.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  verible::lsp::CodeActionParams params{
      .textDocument = {.uri = uri},
      .range = {.start = {0, 0}, .end = {16, 0}},
      .context = {.only = {"refactor"}, .has_only = true},
      .has_context = true,
  };
  auto actions = [&](int id) {
    const json request = {{"jsonrpc", "2.0"},
                          {"id", id},
                          {"method", "textDocument/codeAction"},
                          {"params", params}};
    EXPECT_TRUE(SendRequest(request.dump()).ok());
    return json::parse(GetResponse()).at("result");
  };

  const auto result = actions(2);
  ASSERT_EQ(result.size(), 1) << result;
  EXPECT_EQ(result[0].at("kind"), "refactor.rewrite");
  EXPECT_EQ(result[0].at("title"), "Qualify package references");
  const auto &changes = result[0].at("edit").at("changes");
  ASSERT_EQ(changes.size(), 1);
  const auto &edits = changes.at(uri);

  constexpr struct {
    int line;
    int column;
    size_t offset;
    std::string_view token;
  } expected[] = {
      {2, 2, 40, "state_t"},         // enum typedef
      {2, 26, 67, "IDLE"},           // enum literal after a multibyte character
      {3, 2, 75, "packet_t"},        // struct typedef
      {4, 2, 94, "word_t"},          // union typedef
      {5, 2, 115, "count_t"},        // basic typedef
      {6, 9, 139, "WIDTH"},          // parameter
      {6, 15, 145, "BASE"},          // localparam
      {7, 2, 161, "driver"},         // class type
      {8, 15, 186, "cfg"},           // class prefix for static member access
      {9, 14, 214, "global_count"},  // package variable
      {10, 19, 247, "global_net"},   // package net
      {12, 12, 287, "clog2"},        // function
      {13, 4, 302, "reset_count"},   // task
  };
  ASSERT_EQ(edits.size(), std::size(expected)) << edits;
  std::string updated(source);
  for (size_t i = edits.size(); i-- > 0;) {
    const auto &[line, column, offset, token] = expected[i];
    SCOPED_TRACE(i);
    const json position = {{"line", line}, {"character", column}};
    const json edit = {
        {"range", {{"start", position}, {"end", position}}},
        {"newText", "bus_pkg::"},
    };
    EXPECT_EQ(edits[i], edit);
    EXPECT_EQ(source.substr(offset, token.size()), token);
    updated.insert(offset, edits[i].at("newText").get<std::string>());
  }

  params.range = {.start = {2, 27}, .end = {2, 27}};
  const auto cursor_result = actions(3);
  ASSERT_EQ(cursor_result.size(), 1) << cursor_result;
  EXPECT_EQ(cursor_result[0].at("edit").at("changes").at(uri),
            json::array({edits[1]}));
  params.context.only = {"quickfix"};
  EXPECT_TRUE(actions(4).empty());

  const json change = {
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didChange"},
      {"params",
       {{"textDocument", {{"uri", uri}}},
        {"contentChanges", json::array({{{"text", updated}}})}}},
  };
  ASSERT_OK(SendRequest(change.dump()));
  const auto rewritten_diagnostics = json::parse(GetResponse());
  for (const auto &diagnostic :
       rewritten_diagnostics["params"]["diagnostics"]) {
    EXPECT_NE(diagnostic["severity"], 1) << diagnostic;
  }
  params.context.only = {"refactor.rewrite"};
  params.range = {.start = {0, 0}, .end = {16, 0}};
  EXPECT_TRUE(actions(5).empty());
}

TEST_F(VerilogLanguageServerSymbolTableTest,
       QualifiesExplicitAndReexportedImportsWithoutChangingBindings) {
  constexpr std::string_view source = R"(package original_pkg;
  parameter int VALUE = 1;
  parameter int WIDTH = 1;
  int data;
  class cfg;
    static int member;
  endclass
  localparam int local_use = VALUE;
endpackage
package public_pkg;
  import original_pkg::*;
  export original_pkg::*;
  localparam int exposes_value = VALUE;
endpackage
package other_pkg;
  parameter int VALUE = 2;
endpackage
package \escaped-pkg ;
  parameter int \escaped-value = 1;
endpackage
module explicit_consumer;
  import public_pkg::VALUE;
  import \escaped-pkg ::*;
  int imported_value = VALUE;
  int escaped_value = \escaped-value ;
endmodule
module shadows #(parameter int WIDTH = 3) (input int data);
  import original_pkg::*;
  int shadowed_parameter = WIDTH;
  int shadowed_port = data;
  int qualified = original_pkg /* qualifier */ :: VALUE;
  int member_only = original_pkg::cfg::member;
  initial begin
    int VALUE = 3;
    int shadowed_local = VALUE;
  end
endmodule
module ambiguous;
  import original_pkg::*;
  import other_pkg::*;
  int unresolved = VALUE;
endmodule
module shadowed_package;
  import original_pkg::VALUE;
  class original_pkg;
  endclass
  int unchanged = VALUE;
endmodule
package unit_pkg;
  parameter int UNIT_VALUE = 3;
endpackage
import unit_pkg::*;
module unit_consumer;
  int already_scoped = $unit /* qualifier */ :: UNIT_VALUE;
  int unqualified = UNIT_VALUE;
endmodule
)";
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "design.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  const json request = {
      {"jsonrpc", "2.0"},
      {"id", 2},
      {"method", "textDocument/codeAction"},
      {"params",
       {{"textDocument", {{"uri", uri}}},
        {"range",
         {{"start", {{"line", 0}, {"character", 0}}},
          {"end", {{"line", 56}, {"character", 0}}}}},
        {"context", {{"only", {"refactor.rewrite"}}}}}},
  };
  ASSERT_OK(SendRequest(request.dump()));
  const auto result = json::parse(GetResponse()).at("result");
  ASSERT_EQ(result.size(), 1) << result;
  const auto &edits = result[0].at("edit").at("changes").at(uri);
  ASSERT_EQ(edits.size(), 3) << edits;
  const json original = {{"line", 23}, {"character", 23}};
  const json escaped = {{"line", 24}, {"character", 22}};
  EXPECT_EQ(edits[0], (json{{"range", {{"start", original}, {"end", original}}},
                            {"newText", "original_pkg::"}}));
  EXPECT_EQ(edits[1], (json{{"range", {{"start", escaped}, {"end", escaped}}},
                            {"newText", "\\escaped-pkg ::"}}));
  const json unit = {{"line", 54}, {"character", 20}};
  EXPECT_EQ(edits[2], (json{{"range", {{"start", unit}, {"end", unit}}},
                            {"newText", "unit_pkg::"}}));
}

// Tests textDocument/documentSymbol request support; expect document outline.
TEST_F(VerilogLanguageServerTest, DocumentSymbolRequestTest) {
  // Create file, absorb diagnostics
  const std::string mini_module = DidOpenRequest("file://mini_pkg.sv", R"(
package mini;

function static void fun_foo();
endfunction

class some_class;
   function void member();
   endfunction
endclass
endpackage

module mini(input clk);
  always@(posedge clk) begin : labelled_block
  end

  reg foo;
  net bar;
  some_class baz();

endmodule
)");

  ASSERT_OK(SendRequest(mini_module));

  // Expect to receive diagnostics right away. Ignore.
  const json diagnostics = json::parse(GetResponse());
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";

  // Request a document symbol
  const std::string_view document_symbol_request =
      R"({"jsonrpc":"2.0", "id":11, "method":"textDocument/documentSymbol","params":{"textDocument":{"uri":"file://mini_pkg.sv"}}})";
  ASSERT_OK(SendRequest(document_symbol_request));

  // TODO: by default, the Kate workarounds are active, so
  // Module -> Method and Namespace -> Class. Remove by default.
  const json document_symbol = json::parse(GetResponse());
  EXPECT_EQ(document_symbol["id"], 11);

  std::vector<verible::lsp::DocumentSymbol> toplevel =
      document_symbol["result"];
  EXPECT_EQ(toplevel.size(), 2);

  EXPECT_EQ(toplevel[0].kind, verible::lsp::SymbolKind::kPackage);
  EXPECT_EQ(toplevel[0].name, "mini");

  EXPECT_EQ(toplevel[1].kind, verible::lsp::SymbolKind::kMethod);  // module.
  EXPECT_EQ(toplevel[1].name, "mini");

  // Descend tree into package and look at expected nested symbols there.
  std::vector<verible::lsp::DocumentSymbol> package = toplevel[0].children;
  EXPECT_EQ(package.size(), 2);
  EXPECT_EQ(package[0].kind, verible::lsp::SymbolKind::kFunction);
  EXPECT_EQ(package[0].name, "fun_foo");

  EXPECT_EQ(package[1].kind, verible::lsp::SymbolKind::kClass);
  EXPECT_EQ(package[1].name, "some_class");

  // Descend tree into class and find nested function.
  std::vector<verible::lsp::DocumentSymbol> class_block = package[1].children;
  EXPECT_EQ(class_block.size(), 1);
  EXPECT_EQ(class_block[0].kind, verible::lsp::SymbolKind::kFunction);
  EXPECT_EQ(class_block[0].name, "member");

  // Descent tree into module and find labelled block.
  std::vector<verible::lsp::DocumentSymbol> module = toplevel[1].children;
  EXPECT_EQ(module.size(), 4);
  EXPECT_EQ(module[0].kind, verible::lsp::SymbolKind::kNamespace);
  EXPECT_EQ(module[0].name, "labelled_block");

  EXPECT_EQ(module[1].kind, verible::lsp::SymbolKind::kVariable);
  EXPECT_EQ(module[1].name, "foo");

  EXPECT_EQ(module[2].kind, verible::lsp::SymbolKind::kVariable);
  EXPECT_EQ(module[2].name, "bar");

  EXPECT_EQ(module[3].kind, verible::lsp::SymbolKind::kVariable);
  EXPECT_EQ(module[3].name, "baz");
}

TEST_F(VerilogLanguageServerTest, DocumentSymbolRequestWithoutVariablesTest) {
  server_->include_variables = false;
  // Create file, absorb diagnostics
  const std::string mini_module = DidOpenRequest("file://mini_pkg.sv", R"(
package mini;

function static void fun_foo();
endfunction

class some_class;
   function void member();
   endfunction
endclass
endpackage

module mini(input clk);
  always@(posedge clk) begin : labelled_block
  end

  reg foo;
  net bar;
  some_class baz();

endmodule
)");

  ASSERT_OK(SendRequest(mini_module));

  // Expect to receive diagnostics right away. Ignore.
  const json diagnostics = json::parse(GetResponse());
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";

  // Request a document symbol
  const std::string_view document_symbol_request =
      R"({"jsonrpc":"2.0", "id":11, "method":"textDocument/documentSymbol","params":{"textDocument":{"uri":"file://mini_pkg.sv"}}})";
  ASSERT_OK(SendRequest(document_symbol_request));

  // TODO: by default, the Kate workarounds are active, so
  // Module -> Method and Namespace -> Class. Remove by default.
  const json document_symbol = json::parse(GetResponse());
  EXPECT_EQ(document_symbol["id"], 11);

  std::vector<verible::lsp::DocumentSymbol> toplevel =
      document_symbol["result"];
  EXPECT_EQ(toplevel.size(), 2);

  EXPECT_EQ(toplevel[0].kind, verible::lsp::SymbolKind::kPackage);
  EXPECT_EQ(toplevel[0].name, "mini");

  EXPECT_EQ(toplevel[1].kind, verible::lsp::SymbolKind::kMethod);  // module.
  EXPECT_EQ(toplevel[1].name, "mini");

  // Descend tree into package and look at expected nested symbols there.
  std::vector<verible::lsp::DocumentSymbol> package = toplevel[0].children;
  EXPECT_EQ(package.size(), 2);
  EXPECT_EQ(package[0].kind, verible::lsp::SymbolKind::kFunction);
  EXPECT_EQ(package[0].name, "fun_foo");

  EXPECT_EQ(package[1].kind, verible::lsp::SymbolKind::kClass);
  EXPECT_EQ(package[1].name, "some_class");

  // Descend tree into class and find nested function.
  std::vector<verible::lsp::DocumentSymbol> class_block = package[1].children;
  EXPECT_EQ(class_block.size(), 1);
  EXPECT_EQ(class_block[0].kind, verible::lsp::SymbolKind::kFunction);
  EXPECT_EQ(class_block[0].name, "member");

  // Descent tree into module and find labelled block.
  std::vector<verible::lsp::DocumentSymbol> module = toplevel[1].children;
  EXPECT_EQ(module.size(), 1);
  EXPECT_EQ(module[0].kind, verible::lsp::SymbolKind::kNamespace);
  EXPECT_EQ(module[0].name, "labelled_block");
}
// Tests closing of the file in the LS context and checks if the LS
// responds gracefully to textDocument/documentSymbol request for
// closed file.
TEST_F(VerilogLanguageServerTest,
       DocumentClosingFollowedByDocumentSymbolRequest) {
  const std::string mini_module =
      DidOpenRequest("file://mini.sv", "module mini();\nendmodule\n");
  ASSERT_OK(SendRequest(mini_module));

  GetResponse();  // ignore response.

  // Close the file from the Language Server perspective
  const std::string_view closing_request = R"(
    {
      "jsonrpc":"2.0",
      "method":"textDocument/didClose",
      "params":{
        "textDocument":{
          "uri":"file://mini.sv"
        }
      }
    })";
  ASSERT_OK(SendRequest(closing_request));

  // Try to request document symbol for closed file (server should return empty
  // response gracefully)
  const std::string_view document_symbol_request =
      R"({"jsonrpc":"2.0", "id":13, "method":"textDocument/documentSymbol","params":{"textDocument":{"uri":"file://mini.sv"}}})";
  ASSERT_OK(SendRequest(document_symbol_request));

  json document_symbol = json::parse(GetResponse());
  EXPECT_EQ(document_symbol["id"], 13);
  EXPECT_EQ(document_symbol["result"].size(), 0);
}

// Tests textDocument/documentHighlight request
TEST_F(VerilogLanguageServerTest, SymbolHighlightingTest) {
  // Create sample file and make sure diagnostics do not have errors
  const std::string mini_module = DidOpenRequest(
      "file://sym.sv", "module sym();\nassign a=1;assign b=a+1;endmodule\n");
  ASSERT_OK(SendRequest(mini_module));

  const json diagnostics = json::parse(GetResponse());
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics["params"]["uri"], "file://sym.sv")
      << "Diagnostics for invalid file";
  EXPECT_EQ(diagnostics["params"]["diagnostics"].size(), 0)
      << "The test file has errors";
  const std::string_view highlight_request1 =
      R"({"jsonrpc":"2.0", "id":20, "method":"textDocument/documentHighlight","params":{"textDocument":{"uri":"file://sym.sv"},"position":{"line":1,"character":7}}})";
  ASSERT_OK(SendRequest(highlight_request1));

  const json highlight_response1 = json::parse(GetResponse());
  EXPECT_EQ(highlight_response1["id"], 20);
  EXPECT_EQ(highlight_response1["result"].size(), 2);
  EXPECT_EQ(
      highlight_response1["result"][0],
      json::parse(
          R"({"range":{"start":{"line":1, "character": 7}, "end":{"line":1, "character": 8}}})"));
  EXPECT_EQ(
      highlight_response1["result"][1],
      json::parse(
          R"({"range":{"start":{"line":1, "character": 20}, "end":{"line":1, "character": 21}}})"));

  const std::string_view highlight_request2 =
      R"({"jsonrpc":"2.0", "id":21, "method":"textDocument/documentHighlight","params":{"textDocument":{"uri":"file://sym.sv"},"position":{"line":1,"character":2}}})";
  ASSERT_OK(SendRequest(highlight_request2));

  const json highlight_response2 = json::parse(GetResponse());
  EXPECT_EQ(highlight_response2["id"], 21);
  EXPECT_EQ(highlight_response2["result"].size(), 0);
}

// Tests structure holding data for test textDocument/rangeFormatting requests
struct FormattingRequestParams {
  FormattingRequestParams(int id, int start_line, int start_character,
                          int end_line, int end_character,
                          std::string_view new_text, int new_text_start_line,
                          int new_text_start_character, int new_text_end_line,
                          int new_text_end_character)
      : id(id),
        start_line(start_line),
        start_character(start_character),
        end_line(end_line),
        end_character(end_character),
        new_text(new_text),
        new_text_start_line(new_text_start_line),
        new_text_start_character(new_text_start_character),
        new_text_end_line(new_text_end_line),
        new_text_end_character(new_text_end_character) {}

  int id;
  int start_line;
  int start_character;
  int end_line;
  int end_character;

  std::string_view new_text;
  int new_text_start_line;
  int new_text_start_character;
  int new_text_end_line;
  int new_text_end_character;
};

// Creates a textDocument/rangeFormatting request from FormattingRequestParams
// structure
std::string FormattingRequest(std::string_view file,
                              const FormattingRequestParams &params) {
  json formattingrequest = {
      {"jsonrpc", "2.0"},
      {"id", params.id},
      {"method", "textDocument/rangeFormatting"},
      {"params",
       {{"textDocument", {{"uri", file}}},
        {"range",
         {
             {"start",
              {{"line", params.start_line},
               {"character", params.start_character}}},
             {"end",
              {{"line", params.end_line}, {"character", params.end_character}}},
         }}}}};
  return formattingrequest.dump();
}

// Runs tests for textDocument/rangeFormatting requests
TEST_F(VerilogLanguageServerTest, RangeFormattingTest) {
  // Create sample file and make sure diagnostics do not have errors
  const std::string mini_module = DidOpenRequest(
      "file://fmt.sv", "module fmt();\nassign a=1;\nassign b=2;endmodule\n");
  ASSERT_OK(SendRequest(mini_module));

  const json diagnostics = json::parse(GetResponse());

  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics["params"]["uri"], "file://fmt.sv")
      << "Diagnostics for invalid file";
  EXPECT_EQ(diagnostics["params"]["diagnostics"].size(), 0)
      << "The test file has errors";
  const std::vector<FormattingRequestParams> formatting_params{
      {30, 1, 0, 2, 0, "  assign a=1;\n", 1, 0, 2, 0},
      {31, 1, 0, 1, 1, "  assign a=1;\n", 1, 0, 2, 0},
      {32, 2, 0, 2, 1, "  assign b=2;\nendmodule\n", 2, 0, 3, 0},
      {33, 1, 0, 3, 0, "  assign a = 1;\n  assign b = 2;\nendmodule\n", 1, 0, 3,
       0}};

  for (const auto &params : formatting_params) {
    const std::string request = FormattingRequest("file://fmt.sv", params);
    ASSERT_OK(SendRequest(request));

    const json response = json::parse(GetResponse());
    EXPECT_EQ(response["id"], params.id) << "Invalid id";
    EXPECT_EQ(response["result"].size(), 1)
        << "Invalid result size for id:  " << params.id;
    EXPECT_EQ(std::string(response["result"][0]["newText"]), params.new_text)
        << "Invalid patch for id:  " << params.id;
    EXPECT_EQ(response["result"][0]["range"]["start"]["line"],
              params.new_text_start_line)
        << "Invalid range for id:  " << params.id;
    EXPECT_EQ(response["result"][0]["range"]["start"]["character"],
              params.new_text_start_character)
        << "Invalid range for id:  " << params.id;
    EXPECT_EQ(response["result"][0]["range"]["end"]["line"],
              params.new_text_end_line)
        << "Invalid range for id:  " << params.id;
    EXPECT_EQ(response["result"][0]["range"]["end"]["character"],
              params.new_text_end_character)
        << "Invalid range for id:  " << params.id;
  }

  const FormattingRequestParams invalid_formatting_params{
      34, 6, 0, 1, 1, "  assign a=1;\n", 1, 0, 2, 0};
  const std::string invalid_request =
      FormattingRequest("file://fmt.sv", invalid_formatting_params);
  ASSERT_OK(SendRequest(invalid_request));
  const json empty_response = json::parse(GetResponse());
  ASSERT_TRUE(empty_response["result"].empty());
}

// Runs test of entire document formatting with textDocument/formatting request
TEST_F(VerilogLanguageServerTest, FormattingTest) {
  // Create sample file and make sure diagnostics do not have errors
  const std::string mini_module = DidOpenRequest(
      "file://fmt.sv", "module fmt();\nassign a=1;\nassign b=2;endmodule\n");
  ASSERT_OK(SendRequest(mini_module));

  const json diagnostics = json::parse(GetResponse());

  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics["params"]["uri"], "file://fmt.sv")
      << "Diagnostics for invalid file";
  EXPECT_EQ(diagnostics["params"]["diagnostics"].size(), 0)
      << "The test file has errors";

  const std::string_view formatting_request =
      R"({"jsonrpc":"2.0", "id":34, "method":"textDocument/formatting","params":{"textDocument":{"uri":"file://fmt.sv"}}})";

  ASSERT_OK(SendRequest(formatting_request));

  const json response = json::parse(GetResponse());
  EXPECT_EQ(response["id"], 34);
  EXPECT_EQ(response["result"].size(), 1);
  EXPECT_EQ(std::string(response["result"][0]["newText"]),
            "module fmt ();\n  assign a = 1;\n  assign b = 2;\nendmodule\n");
  EXPECT_EQ(
      response["result"][0]["range"],
      json::parse(
          R"({"start":{"line":0, "character": 0}, "end":{"line":3, "character": 0}})"));
}

TEST_F(VerilogLanguageServerTest, FormattingFileWithEmptyNewline_issue1667) {
  const std::string fmt_module = DidOpenRequest(
      "file://fmt.sv", "module fmt();\nassign a=1;\nassign b=2;endmodule");
  // ---------------------------------------------------- no newline ---^
  ASSERT_OK(SendRequest(fmt_module));

  GetResponse();  // Ignore diagnostics.

  const std::string_view formatting_request = R"(
{"jsonrpc":"2.0", "id":1,
 "method": "textDocument/formatting",
 "params": {"textDocument":{"uri":"file://fmt.sv"}}})";

  ASSERT_OK(SendRequest(formatting_request));

  const json response = json::parse(GetResponse());

  // Formatted output now has a newline at end.
  EXPECT_EQ(std::string(response["result"][0]["newText"]),
            "module fmt ();\n  assign a = 1;\n  assign b = 2;\nendmodule\n");

  // Full range of original file, including the characters of the last line.
  EXPECT_EQ(response["result"][0]["range"], json::parse(R"(
{"start":{"line":0, "character": 0},
 "end":  {"line":2, "character": 20}})"));
}

TEST_F(VerilogLanguageServerTest, FormattingFileWithSyntaxErrors_issue1843) {
  // Contains syntax errors. Shouldn't crash
  const std::string file_contents =
      "module fmt(input logic a,);\nassign a=1;\nendmodule";
  const std::string fmt_module = DidOpenRequest("file://fmt.sv", file_contents);
  ASSERT_OK(SendRequest(fmt_module));

  GetResponse();  // Ignore diagnostics.

  const std::string_view formatting_request = R"(
{"jsonrpc":"2.0", "id":1,
 "method": "textDocument/formatting",
 "params": {"textDocument":{"uri":"file://fmt.sv"}}})";

  // Doesn't crash.
  ASSERT_OK(SendRequest(formatting_request));
  const json response = json::parse(GetResponse());
}

// Creates a request based on TextDocumentPosition parameters
std::string TextDocumentPositionBasedRequest(std::string_view method,
                                             std::string_view file, int id,
                                             int line, int character) {
  verible::lsp::TextDocumentPositionParams params{
      .textDocument = {.uri = {file.begin(), file.end()}},
      .position = {.line = line, .character = character}};
  json request = {
      {"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
  return request.dump();
}

// Creates a textDocument/definition request
std::string DefinitionRequest(std::string_view file, int id, int line,
                              int character) {
  return TextDocumentPositionBasedRequest("textDocument/definition", file, id,
                                          line, character);
}

TEST_F(VerilogLanguageServerSymbolTableTest, NavigateLiteralIncludes) {
  using verible::file::testing::ScopedTestFile;
  constexpr std::string_view source =
      "`include \"quoted.inc\"\n`include <standard>\n`include "
      "\"missing.inc\"\n";
  const ScopedTestFile quoted(root_dir, "", "quoted.inc");
  const ScopedTestFile standard(root_dir, "", "standard");
  const ScopedTestFile document(root_dir, source, "source.sv");
  const auto uri = PathToLSPUri(document.filename());

  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();  // Published diagnostics.

  const json request = {{"jsonrpc", "2.0"},
                        {"id", 2},
                        {"method", "textDocument/documentLink"},
                        {"params", {{"textDocument", {{"uri", uri}}}}}};
  // Quoted includes can also use the directory containing the project file
  // list.
  const ScopedTestFile filelist(root_dir, "", "verible.filelist");
  ASSERT_OK(SendRequest(request.dump()));
  const auto links = json::parse(GetResponse()).at("result");
  ASSERT_EQ(links.size(), 2);
  EXPECT_EQ(links[0]["target"], PathToLSPUri(quoted.filename()));
  EXPECT_EQ(links[1]["target"], PathToLSPUri(standard.filename()));
  EXPECT_EQ(links[1]["range"]["start"]["character"], 10);
  EXPECT_EQ(links[1]["range"]["end"]["character"], 18);

  ASSERT_OK(SendRequest(DefinitionRequest(uri, 3, 1, 10)));
  const auto definitions = json::parse(GetResponse()).at("result");
  ASSERT_EQ(definitions.size(), 1);
  EXPECT_EQ(definitions[0]["uri"], PathToLSPUri(standard.filename()));
}

// Creates a textDocument/references request
std::string ReferencesRequest(std::string_view file, int id, int line,
                              int character) {
  return TextDocumentPositionBasedRequest("textDocument/references", file, id,
                                          line, character);
}

void CheckDefinitionEntry(const json &entry, verible::LineColumn start,
                          verible::LineColumn end,
                          const std::string &file_uri) {
  ASSERT_EQ(entry["range"]["start"]["line"], start.line);
  ASSERT_EQ(entry["range"]["start"]["character"], start.column);
  ASSERT_EQ(entry["range"]["end"]["line"], end.line);
  ASSERT_EQ(entry["range"]["end"]["character"], end.column);
  ASSERT_EQ(entry["uri"], file_uri);
}

// Performs assertions on textDocument/definition responses where single
// definition is expected
void CheckDefinitionResponseSingleDefinition(const json &response, int id,
                                             verible::LineColumn start,
                                             verible::LineColumn end,
                                             const std::string &file_uri) {
  ASSERT_EQ(response["id"], id);
  ASSERT_EQ(response["result"].size(), 1);
  CheckDefinitionEntry(response["result"][0], start, end, file_uri);
}

TEST_F(VerilogLanguageServerTest, CompleteMacrosAfterUndefineall) {
  const std::string uri = "file://macro_clear_completion.sv";
  ASSERT_OK(SendRequest(DidOpenRequest(uri,
                                       "`define WIDTH 8\n"
                                       "`undefineall\n"
                                       "`ifdef WIDTH\n"
                                       "`define DEAD 1\n"
                                       "`else\n"
                                       "`define ACTIVE 1\n"
                                       "`endif\n"
                                       "module m;\n"
                                       "logic a = `")));
  GetResponse();
  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
      "textDocument/completion", uri, 2, 8, 11)));
  const auto items = json::parse(GetResponse())["result"];
  ASSERT_EQ(items.size(), 1);
  EXPECT_EQ(items[0]["label"], "ACTIVE");
}

TEST_F(VerilogLanguageServerTest, CompleteActiveMacrosInUnsavedSource) {
  const std::string uri = "file://macro_completion.sv";
  ASSERT_OK(SendRequest(DidOpenRequest(uri,
                                       "`define BOB_MACRO 1\n"
                                       "`define OTHER_MACRO(x) (x)\n"
                                       "`ifdef MISSING\n"
                                       "`define BOB_INACTIVE 2\n"
                                       "`endif\n"
                                       "`define BOB_REMOVED 3\n"
                                       "`undef BOB_REMOVED\n"
                                       "module macro_completion;\n"
                                       "logic a = `BO_tail;\n"
                                       "`define BOB_LATER 4\n"
                                       "logic b = `")));
  GetResponse();

  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
      "textDocument/completion", uri, 2, 8, 13)));
  const auto partial = json::parse(GetResponse())["result"];
  ASSERT_EQ(partial.size(), 1);
  EXPECT_EQ(partial[0]["label"], "BOB_MACRO");
  EXPECT_EQ(partial[0]["detail"], "1");
  EXPECT_EQ(partial[0]["textEdit"]["newText"], "BOB_MACRO");
  EXPECT_EQ(partial[0]["textEdit"]["range"]["start"]["character"], 11);
  EXPECT_EQ(partial[0]["textEdit"]["range"]["end"]["character"], 18);

  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
      "textDocument/completion", uri, 3, 10, 11)));
  const auto bare = json::parse(GetResponse())["result"];
  ASSERT_EQ(bare.size(), 3);
  EXPECT_EQ(bare[0]["label"], "BOB_LATER");
  EXPECT_EQ(bare[1]["label"], "BOB_MACRO");
  EXPECT_EQ(bare[2]["label"], "OTHER_MACRO");
  EXPECT_EQ(bare[0]["textEdit"]["range"]["start"]["character"], 11);
  EXPECT_EQ(bare[0]["textEdit"]["range"]["end"]["character"], 11);
}

TEST_F(VerilogLanguageServerSymbolTableTest,
       CompleteMacrosFromIncludedHeaders) {
  const std::string incdir = verible::file::JoinPath(root_dir, "src");
  ASSERT_OK(verible::file::CreateDir(incdir));
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "+incdir+src/\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile outer(
      incdir, "`include \"test.svh\"\n", "outer.svh");
  const verible::file::testing::ScopedTestFile header(
      incdir,
      "// A simple test macro that lives in an include file\n"
      "`define TEST b = 1;\n"
      "`ifdef MISSING\n"
      "`define TEST_INACTIVE b = 2;\n"
      "`endif\n",
      "test.svh");
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "top.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri,
                                       "module top;\n"
                                       "`TE\n"
                                       "`include \"outer.svh\"\n"
                                       "`TE\n"
                                       "`undef TEST\n"
                                       "`TE\n"
                                       "endmodule\n")));
  GetResponse();

  const auto complete = [&](int line) -> json {
    EXPECT_TRUE(
        SendRequest(TextDocumentPositionBasedRequest("textDocument/completion",
                                                     uri, line + 2, line, 3))
            .ok());
    return json::parse(GetResponse())["result"];
  };
  EXPECT_TRUE(complete(1).empty());
  const auto included = complete(3);
  ASSERT_EQ(included.size(), 1);
  EXPECT_EQ(included[0]["label"], "TEST");
  EXPECT_EQ(included[0]["detail"], "b = 1;");
  EXPECT_EQ(included[0]["textEdit"]["newText"], "TEST");
  EXPECT_EQ(included[0]["textEdit"]["range"]["start"]["character"], 1);
  EXPECT_EQ(included[0]["textEdit"]["range"]["end"]["character"], 3);
  EXPECT_TRUE(complete(5).empty());

  ASSERT_OK(SendRequest(DidOpenRequest(PathToLSPUri(header.filename()),
                                       "`define TEST_EDITED b = 3;\n")));
  GetResponse();
  const auto edited = complete(3);
  ASSERT_EQ(edited.size(), 1);
  EXPECT_EQ(edited[0]["label"], "TEST_EDITED");
  EXPECT_EQ(edited[0]["detail"], "b = 3;");

  ASSERT_TRUE(std::filesystem::remove(header.filename()));
  ASSERT_TRUE(std::filesystem::remove(outer.filename()));
  ASSERT_TRUE(std::filesystem::remove(incdir));
}

TEST_F(VerilogLanguageServerTest, HoverShowsMacroDefinitionActiveAtUse) {
  const std::string uri = "file://macro_hover.sv";
  ASSERT_OK(
      SendRequest(DidOpenRequest(uri,
                                 "`define BOB_MACRO 1\n"
                                 "module macro_hover;\n"
                                 "logic a = `BOB_MACRO;\n"
                                 "`undef BOB_MACRO\n"
                                 "logic b = `BOB_MACRO;\n"
                                 "`define BOB_MACRO(value) ((value) + 1)\n"
                                 "logic c = `BOB_MACRO(0);\n"
                                 "endmodule\n")));
  GetResponse();

  ASSERT_OK(SendRequest(
      TextDocumentPositionBasedRequest("textDocument/hover", uri, 2, 2, 10)));
  const auto object = json::parse(GetResponse())["result"];
  EXPECT_EQ(object["contents"]["value"],
            "```systemverilog\n`define BOB_MACRO 1\n```");
  EXPECT_EQ(object["range"]["start"]["character"], 10);
  EXPECT_EQ(object["range"]["end"]["character"], 20);

  ASSERT_OK(SendRequest(
      TextDocumentPositionBasedRequest("textDocument/hover", uri, 3, 4, 12)));
  EXPECT_EQ(json::parse(GetResponse())["result"]["contents"]["value"], "");

  ASSERT_OK(SendRequest(
      TextDocumentPositionBasedRequest("textDocument/hover", uri, 4, 6, 12)));
  EXPECT_EQ(json::parse(GetResponse())["result"]["contents"]["value"],
            "```systemverilog\n`define BOB_MACRO(value) ((value) + 1)\n```");
}

TEST_F(VerilogLanguageServerSymbolTableTest, MacroHoverShowsHeaderComments) {
  constexpr std::string_view header =
      "// Detached comment.\n\n"
      "/* Width of the field. */\n"
      "`define WIDTH 8 // Trailing comment.\n";
  constexpr std::string_view source =
      "`include \"width.inc\"\n"
      "module top;\n"
      "  localparam W = `WIDTH;\n"
      "endmodule\n";
  const verible::file::testing::ScopedTestFile definition(root_dir, header,
                                                          "width.inc");
  const verible::file::testing::ScopedTestFile top(root_dir, source, "top.sv");
  const auto uri = PathToLSPUri(top.filename());
  const auto header_uri = PathToLSPUri(definition.filename());
  GetInitializeResponse();
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  const json expected =
      "```systemverilog\n`define WIDTH 8\n```\n\nWidth of the field.";
  ASSERT_OK(SendRequest(
      TextDocumentPositionBasedRequest("textDocument/hover", uri, 2, 2, 18)));
  EXPECT_EQ(json::parse(GetResponse())["result"]["contents"]["value"],
            expected);

  ASSERT_OK(SendRequest(DidOpenRequest(header_uri, header)));
  GetResponse();
  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest("textDocument/hover",
                                                         header_uri, 3, 3, 9)));
  EXPECT_EQ(json::parse(GetResponse())["result"]["contents"]["value"],
            expected);
}

TEST_F(VerilogLanguageServerSymbolTableTest,
       MacroHoverShowsDocumentedHeaderMacrosAtCallSites) {
  constexpr std::string_view header =
      R"(// -------------------------------------------------------
// -- TEST
// -------------------------------------------------------
// A simple test macro that lives in an include file
// -------------------------------------------------------
`define TEST b = 1;

// -------------------------------------------------------
// -- A_PLUS_B
// -------------------------------------------------------
// Performs a simple integer math function called addition. Takes two numbers (integers in fact) and adds them together
// and returns the result.
//
// @param a the first value to add
// @param b the second value to add
// @return a + b
// -------------------------------------------------------
`define A_PLUS_B(a, b) a + b;
)";
  constexpr std::string_view source = R"(`include "macros.svh"
module top;
  int b;
  initial begin
    `TEST
    b = `A_PLUS_B(1, 2);
  end
endmodule
)";
  const std::string src = verible::file::JoinPath(root_dir, "src");
  ASSERT_OK(verible::file::CreateDir(src));
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "+incdir+src/\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile definition(src, header,
                                                          "macros.svh");
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "top.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  const auto hover_at = [&](int line, int column) -> json {
    EXPECT_TRUE(SendRequest(TextDocumentPositionBasedRequest(
                                "textDocument/hover", uri, 2, line, column))
                    .ok());
    return json::parse(GetResponse())["result"]["contents"]["value"];
  };
  EXPECT_EQ(hover_at(4, 6),
            "```systemverilog\n`define TEST b = 1;\n```\n\n"
            "A simple test macro that lives in an include file");
  EXPECT_EQ(hover_at(5, 11),
            "```systemverilog\n`define A_PLUS_B(a, b) a + b;\n```\n\n"
            "Performs a simple integer math function called addition. "
            "Takes two numbers (integers in fact) and adds them together\n"
            "and returns the result.\n\n"
            "@param a the first value to add\n\n"
            "@param b the second value to add\n\n"
            "@return a + b");

  ASSERT_OK(SendRequest(
      DidOpenRequest(PathToLSPUri(definition.filename()),
                     "// Sum two values from the unsaved header.\n"
                     "`define A_PLUS_B(left, right) left + right;\n")));
  GetResponse();
  EXPECT_EQ(hover_at(5, 11),
            "```systemverilog\n`define A_PLUS_B(left, right) left + right;\n"
            "```\n\nSum two values from the unsaved header.");

  ASSERT_TRUE(std::filesystem::remove(definition.filename()));
  ASSERT_TRUE(std::filesystem::remove(src));
}

TEST_F(VerilogLanguageServerTest, MacroDefinitionsFollowActiveSourceOrder) {
  const std::string uri = "file://macro_order.sv";
  ASSERT_OK(SendRequest(DidOpenRequest(uri,
                                       "`define WIDTH 8\n"
                                       "module macro_order;\n"
                                       "  localparam A = `WIDTH;\n"
                                       "`ifdef MISSING\n"
                                       "`undef WIDTH\n"
                                       "`define WIDTH 64\n"
                                       "`else\n"
                                       "  localparam B = `WIDTH;\n"
                                       "`endif\n"
                                       "`undef WIDTH\n"
                                       "  localparam C = `WIDTH;\n"
                                       "`define WIDTH 16\n"
                                       "`define INCR(x) ((x) + 1)\n"
                                       "  localparam D = `INCR(`WIDTH);\n"
                                       "endmodule\n")));
  GetResponse();  // Ignore diagnostics.

  ASSERT_OK(SendRequest(DefinitionRequest(uri, 2, 2, 17)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 2, {0, 8},
                                          {0, 13}, uri);
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 3, 7, 18)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 3, {0, 8},
                                          {0, 13}, uri);
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 4, 10, 17)));
  EXPECT_TRUE(json::parse(GetResponse())["result"].empty());
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 5, 13, 17)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 5,
                                          {12, 8}, {12, 12}, uri);
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 6, 13, 23)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 6,
                                          {11, 8}, {11, 13}, uri);
}

TEST_F(VerilogLanguageServerTest, MacroDefinitionAfterUndefineall) {
  const std::string uri = "file://macro_clear.sv";
  ASSERT_OK(SendRequest(DidOpenRequest(uri,
                                       "`define WIDTH 8\n"
                                       "`undefineall\n"
                                       "`ifndef WIDTH\n"
                                       "`define ACTIVE 1\n"
                                       "`endif\n"
                                       "module m;\n"
                                       "  localparam A = `ACTIVE;\n"
                                       "  localparam B = `WIDTH;\n"
                                       "endmodule\n"
                                       "`ifdef WIDTH\n"
                                       "`define DEAD 1\n"
                                       "`endif\n")));
  GetResponse();
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 2, 6, 18)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 2, {3, 8},
                                          {3, 14}, uri);
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 3, 7, 18)));
  EXPECT_TRUE(json::parse(GetResponse())["result"].empty());
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 4, 10, 8)));
  EXPECT_TRUE(json::parse(GetResponse())["result"].empty());
}

TEST_F(VerilogLanguageServerTest, MacroDefinitionUsesUnsavedBuffer) {
  const std::string uri = "file://macro_edit.sv";
  ASSERT_OK(
      SendRequest(DidOpenRequest(uri,
                                 "`define WIDTH 8\nmodule macro_edit;\n"
                                 "  localparam A = `WIDTH;\nendmodule\n")));
  GetResponse();
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 2, 2, 18)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 2, {0, 8},
                                          {0, 13}, uri);

  ASSERT_OK(SendRequest(R"json({
    "jsonrpc":"2.0","method":"textDocument/didChange","params":{
      "textDocument":{"uri":"file://macro_edit.sv","version":2},
      "contentChanges":[{"range":{"start":{"line":2,"character":0},
                                  "end":{"line":2,"character":0}},
                         "text":"`undef WIDTH\n`define WIDTH 16\n"}]}})json"));
  GetResponse();
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 3, 4, 18)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 3, {3, 8},
                                          {3, 13}, uri);
}

TEST_F(VerilogLanguageServerTest, MacroReferencesGroupByDefinitionLocation) {
  const std::string uri = "file://macro_refs.sv";
  ASSERT_OK(SendRequest(DidOpenRequest(uri,
                                       "`define WIDTH 8\n"
                                       "module macro_refs;\n"
                                       "localparam A = `WIDTH;\n"
                                       "`ifdef MISSING\n"
                                       "localparam INACTIVE = `WIDTH;\n"
                                       "`endif\n"
                                       "localparam B = `WIDTH;\n"
                                       "`undef WIDTH\n"
                                       "localparam C = `WIDTH;\n"
                                       "`define WIDTH 16\n"
                                       "localparam D = `WIDTH;\n"
                                       "endmodule\n")));
  GetResponse();

  ASSERT_OK(SendRequest(ReferencesRequest(uri, 2, 2, 16)));
  const auto first = json::parse(GetResponse())["result"];
  ASSERT_EQ(first.size(), 2);
  CheckDefinitionEntry(first[0], {2, 15}, {2, 21}, uri);
  CheckDefinitionEntry(first[1], {6, 15}, {6, 21}, uri);

  auto request = json::parse(ReferencesRequest(uri, 3, 9, 8));
  request["params"]["context"] = {{"includeDeclaration", true}};
  ASSERT_OK(SendRequest(request.dump()));
  const auto second = json::parse(GetResponse())["result"];
  ASSERT_EQ(second.size(), 2);
  CheckDefinitionEntry(second[0], {9, 8}, {9, 13}, uri);
  CheckDefinitionEntry(second[1], {10, 15}, {10, 21}, uri);

  ASSERT_OK(SendRequest(ReferencesRequest(uri, 4, 8, 15)));
  EXPECT_TRUE(json::parse(GetResponse())["result"].empty());
}

// Creates a textDocument/hover request
std::string HoverRequest(std::string_view file, int id, int line,
                         int character) {
  return TextDocumentPositionBasedRequest("textDocument/hover", file, id, line,
                                          character);
}

// Checks if the hover appears on port symbols
// In this test the hover for "sum" symbol in assign
// is checked
TEST_F(VerilogLanguageServerSymbolTableTest, HoverOverSymbol) {
  std::string_view filelist_content = "mod.v\n";
  static constexpr std::string_view  //
      module_content(
          R"(module mod(
    input clk,
    input reg [31:0] a,
    input reg [31:0] b,
    output reg [31:0] sum);
  always @(posedge clk) begin : addition
    assign sum = a + b; // hover over sum
  end
endmodule
)");

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module(root_dir, module_content,
                                                      "mod.v");

  const std::string module_open_request =
      DidOpenRequest("file://" + module.filename(), module_content);
  ASSERT_OK(SendRequest(module_open_request));

  GetResponse();

  std::string hover_request = HoverRequest("file://" + module.filename(), 2,
                                           /* line */ 6, /* column */ 12);

  ASSERT_OK(SendRequest(hover_request));
  json response = json::parse(GetResponse());
  verible::lsp::Hover hover = response["result"];
  ASSERT_EQ(hover.contents.kind, "markdown");
  ASSERT_TRUE(absl::StrContains(hover.contents.value, "### port sum\n"));
  ASSERT_TRUE(absl::StrContains(hover.contents.value, "Type: reg [31:0]"));
  ASSERT_TRUE(absl::StrContains(hover.contents.value, "Direction: output"));
}

TEST_F(VerilogLanguageServerSymbolTableTest, HoverShowsModuleDocumentation) {
  constexpr std::string_view definitions = R"sv(
// TITLE: First design
// SUMMARY: A description that
//          wraps to the next line.
// ----------------------------
// -- first_module
// ----------------------------
// CPU cycles are counted here.
//
// -- A new paragraph.
// 1. First
// 2. Second
//     a. Nested
//         C. Deeply nested
//     b. Nested sibling
// 3. Third
//
// - First bullet
//     • Nested bullet
//         + Deeply nested bullet
// - Second bullet
//
// TIMING DIAGRAM:
// @hdlmetadata ignored
// @hdlwave-begin
//        ┌─┐
// clk  ──┘ └──
//
// 1. Timing annotation
// @hdlwave-end
// BLOCK DIAGRAM:
// @hdlblock-begin
//   ┌───┐
//   └───┘
// @hdlblock-end
// PARAMETERS:
// @hdltable-begin
//   │ A │
// @hdltable-end
// INSTANTIATION TEMPLATE:
// first_module dut (
//     .clk (clk));
// ----------------------------
`default_nettype none

package definitions_pkg;
endpackage
import definitions_pkg::*;
`define UNRELATED_VALUE 0
`include "empty.svh"

// Unrelated comment before first module.
module first_module(input wire clk);
endmodule

// This comment is separated from the second module.

/**
 * OVERVIEW: The second design.
 *
 * Uses the same format.
 * - Entry
 *     • Nested entry
 */
module second_module;
endmodule

// Separated from the third module.

module third_module;
endmodule
)sv";
  constexpr std::string_view consumer = R"(module consumer(input wire clk);
  first_module first_instance(.clk(clk));
  second_module second_instance();
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "definitions.sv\nconsumer.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile header(root_dir, "\n",
                                                      "empty.svh");
  const verible::file::testing::ScopedTestFile definition_file(
      root_dir, definitions, "definitions.sv");
  const verible::file::testing::ScopedTestFile consumer_file(root_dir, consumer,
                                                             "consumer.sv");
  const std::string definition_uri = PathToLSPUri(definition_file.filename());
  const std::string consumer_uri = PathToLSPUri(consumer_file.filename());

  ASSERT_OK(SendRequest(DidOpenRequest(consumer_uri, consumer)));
  GetResponse();
  ASSERT_OK(SendRequest(HoverRequest(consumer_uri, 2, 1, 3)));
  const auto first =
      json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
  EXPECT_EQ(first.contents.value,
            "### module first_module\n\n"
            "**TITLE:** First design\n\n"
            "**SUMMARY:** A description that\n"
            "wraps to the next line.\n\n"
            "CPU cycles are counted here.\n\n"
            "A new paragraph.\n\n"
            "1. First\n"
            "2. Second\n"
            "   1. Nested\n\n"
            "      3. Deeply nested\n"
            "   2. Nested sibling\n"
            "3. Third\n\n"
            "- First bullet\n"
            "  - Nested bullet\n"
            "    - Deeply nested bullet\n"
            "- Second bullet\n\n"
            "#### TIMING DIAGRAM\n\n"
            "```\n"
            "       ┌─┐\n"
            "clk  ──┘ └──\n\n"
            "1. Timing annotation\n"
            "```\n\n"
            "#### BLOCK DIAGRAM\n\n"
            "```\n"
            "  ┌───┐\n"
            "  └───┘\n"
            "```\n\n"
            "#### PARAMETERS\n\n"
            "```\n"
            "  │ A │\n"
            "```\n\n"
            "#### INSTANTIATION TEMPLATE\n\n"
            "```systemverilog\n"
            "first_module dut (\n"
            "    .clk (clk));\n"
            "```");

  ASSERT_OK(SendRequest(HoverRequest(consumer_uri, 3, 2, 3)));
  const auto second =
      json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
  EXPECT_EQ(second.contents.value,
            "### module second_module\n\n"
            "**OVERVIEW:** The second design.\n\n"
            "Uses the same format.\n\n"
            "- Entry\n"
            "  - Nested entry");

  ASSERT_OK(SendRequest(DidOpenRequest(definition_uri, definitions)));
  GetResponse();
  struct DeclarationHover {
    std::string_view declaration;
    std::string_view expected;
  };
  const DeclarationHover cases[] = {
      {"module first_module", first.contents.value},
      {"module second_module", second.contents.value},
      {"module third_module", "### module third_module\n\n"},
  };
  int id = 4;
  for (const auto &test : cases) {
    const auto offset = definitions.find(test.declaration);
    ASSERT_NE(offset, std::string_view::npos);
    const int line =
        std::count(definitions.begin(), definitions.begin() + offset, '\n');
    ASSERT_OK(SendRequest(HoverRequest(definition_uri, id++, line, 7)));
    const auto hover =
        json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
    EXPECT_EQ(hover.contents.value, test.expected);
  }
}

TEST_F(VerilogLanguageServerSymbolTableTest, HoverShowsPortTypesAndArrayShape) {
  constexpr std::string_view source = R"(interface rv32i_imem_interface;
  logic valid;
  modport initiator(output valid);
endinterface
module top(
  input wire reset, reset_n,
  input wire logic [3:0] lane[2],
  rv32i_imem_interface.initiator imem
);
  logic [3:0] byte_mask2[10];
  wire [3:0] bus[4];
endmodule
module legacy(data);
  output data[8];
  reg [3:0] data[8];
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(root_dir, "top.sv\n",
                                                        "verible.filelist");
  const verible::file::testing::ScopedTestFile module(root_dir, source,
                                                      "top.sv");
  const std::string uri = PathToLSPUri(module.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  struct HoverCase {
    int line;
    int column;
    std::string_view heading;
    std::string_view details;
  };
  const HoverCase cases[] = {
      {5, 13, "port reset", "Type: wire\n\nDirection: input"},
      {5, 20, "port reset_n", "Type: wire\n\nDirection: input"},
      {6, 25, "port lane",
       "Type: wire logic [3:0]\n\nDirection: input\n\nUnpacked dimensions: "
       "[2]"},
      {7, 33, "port imem", "Type: rv32i_imem_interface.initiator"},
      {9, 14, "local variable byte_mask2",
       "Type: logic [3:0]\n\nUnpacked dimensions: [10]"},
      {10, 13, "net bus", "Type: wire [3:0]\n\nUnpacked dimensions: [4]"},
      {13, 9, "port data",
       "Type: reg [3:0]\n\nDirection: output\n\nUnpacked dimensions: [8]"},
  };
  int request_id = 2;
  for (const auto &test : cases) {
    SCOPED_TRACE(test.heading);
    ASSERT_OK(
        SendRequest(HoverRequest(uri, request_id++, test.line, test.column)));
    const auto response = json::parse(GetResponse());
    const verible::lsp::Hover hover = response["result"];
    EXPECT_EQ(hover.contents.value,
              absl::StrCat("### ", test.heading, "\n\n---\n\n", test.details,
                           "\n\n---"));
  }
}

TEST_F(VerilogLanguageServerSymbolTableTest, HoverShowsEnumAndDataKinds) {
  constexpr std::string_view package_content = R"(package rv32i_package;
  typedef enum logic [3:0] {
    TRAP_INSTR_MISALIGNED = 4'd0
  } Trap_Cause_t;
  typedef struct packed { logic valid; } Mem_Write_Back_t;
  typedef Mem_Write_Back_t Id_Ex_t;
endpackage
)";
  constexpr std::string_view module_content = R"(module child; endmodule
module top;
  import rv32i_package::*;
  Id_Ex_t decoded;
  wire ready;
  child u_child();
  Trap_Cause_t cause = TRAP_INSTR_MISALIGNED;
  Trap_Cause_t other = rv32i_package::TRAP_INSTR_MISALIGNED;
  typedef enum {OFF, ON} state_t;
  state_t state = ON;
  enum logic {CLEAR, SET} flag = SET;
  Mem_Write_Back_t mem_wb;
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "rv32i_package.sv\ntop.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile package(
      root_dir, package_content, "rv32i_package.sv");
  const verible::file::testing::ScopedTestFile module(root_dir, module_content,
                                                      "top.sv");
  const std::string module_uri = PathToLSPUri(module.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(module_uri, module_content)));
  GetResponse();

  struct HoverCase {
    int line;
    int column;
    std::string_view heading;
    std::string_view type;
  };
  const HoverCase cases[] = {
      {3, 10, "local variable decoded",
       "Id_Ex_t\n\nDefined as: typedef struct packed\n\nMembers\n\n"
       "```systemverilog\nstruct packed { logic valid; }\n```"},
      {4, 7, "net ready", "wire"},
      {5, 8, "instance u_child", "child"},
      {6, 24, "enum value TRAP_INSTR_MISALIGNED",
       "rv32i_package::Trap_Cause_t\n\nWritten value: `4'd0`"},
      {7, 39, "enum value TRAP_INSTR_MISALIGNED",
       "rv32i_package::Trap_Cause_t\n\nWritten value: `4'd0`"},
      {9, 18, "enum value ON", "state_t"},
      {10, 14, "enum value CLEAR", "enum logic"},
      {6, 15, "local variable cause",
       "Trap_Cause_t\n\nDefined as: typedef enum logic [3:0]"},
      {11, 20, "local variable mem_wb",
       "Mem_Write_Back_t\n\nDefined as: typedef struct packed\n\nMembers\n\n"
       "```systemverilog\nstruct packed { logic valid; }\n```"},
  };
  int request_id = 2;
  for (const auto &test : cases) {
    SCOPED_TRACE(test.heading);
    ASSERT_OK(SendRequest(
        HoverRequest(module_uri, request_id++, test.line, test.column)));
    const auto response = json::parse(GetResponse());
    const verible::lsp::Hover hover = response["result"];
    EXPECT_EQ(hover.contents.kind, "markdown");
    EXPECT_EQ(hover.contents.value,
              absl::StrCat("### ", test.heading, "\n\n---\n\nType: ", test.type,
                           "\n\n---"));
  }

  const std::string package_uri = PathToLSPUri(package.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(package_uri, package_content)));
  GetResponse();
  ASSERT_OK(SendRequest(HoverRequest(package_uri, request_id, 2, 4)));
  const auto response = json::parse(GetResponse());
  const verible::lsp::Hover hover = response["result"];
  EXPECT_EQ(
      hover.contents.value,
      "### enum value TRAP_INSTR_MISALIGNED\n\n---\n\n"
      "Type: rv32i_package::Trap_Cause_t\n\nWritten value: `4'd0`\n\n---");
}

TEST_F(VerilogLanguageServerSymbolTableTest, HoverShowsSignaturesAndComments) {
  constexpr std::string_view package_content = R"(package decoder_pkg;
  typedef struct packed { logic valid; } Decode_t;
  typedef logic [31:0] word_t;
  // Description for a different section.
  // ---- Decoder helpers
  // -- Decodes opcode into code controls.
  // @param instruction op code
  // @returns signals to the core
  // ----
  function automatic Decode_t decode_instruction(input word_t instruction);
    return '0;
  endfunction

  /**
   * Copy the input word.
   *
   * Store it in the output argument.
   * @param[in] value Input word.
   */
  task automatic transfer(input word_t value, output word_t result);
    result = value;
  endtask

  // This describes the variable.
  int scratch; // This is trailing.
  int untouched;

  // This comment is detached by a blank line.

  task legacy;
    input word_t value;
    output word_t result;
    result = value;
  endtask
endpackage
)";
  constexpr std::string_view module_content = R"(module top;
  import decoder_pkg::*;
  Decode_t decoded;
  word_t word_out;
  initial begin
    decoded = decode_instruction('0);
    transfer('0, word_out);
    legacy('0, word_out);
  end
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "decoder_pkg.sv\ntop.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile package(
      root_dir, package_content, "decoder_pkg.sv");
  const verible::file::testing::ScopedTestFile module(root_dir, module_content,
                                                      "top.sv");
  const std::string module_uri = PathToLSPUri(module.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(module_uri, module_content)));
  GetResponse();

  struct HoverCase {
    int line;
    int column;
    std::string_view contents;
    std::string_view excluded;
  };
  const HoverCase calls[] = {
      {5, 14,
       "function automatic Decode_t decode_instruction(input word_t "
       "instruction);\n```\n\n---\n\nType: Decode_t\n\n"
       "Defined as: typedef struct packed\n\n---\n\n"
       "Decodes opcode into code controls.\n\n"
       "@param instruction op code\n\n@returns signals to the core",
       "Description for a different section."},
      {6, 4,
       "```systemverilog\ntask automatic transfer(input word_t value, "
       "output word_t result);\n```\n\n"
       "Copy the input word.\n\nStore it in the output argument.\n\n"
       "@param[in] value Input word.",
       "result = value;"},
      {7, 4,
       "```systemverilog\ntask legacy;\n  input word_t value;\n"
       "  output word_t result;\n```",
       "This comment is detached"},
  };
  int request_id = 2;
  for (const auto &test : calls) {
    SCOPED_TRACE(test.contents);
    ASSERT_OK(SendRequest(
        HoverRequest(module_uri, request_id++, test.line, test.column)));
    const auto response = json::parse(GetResponse());
    const verible::lsp::Hover hover = response["result"];
    EXPECT_TRUE(absl::StrContains(hover.contents.value, test.contents))
        << hover.contents.value;
    EXPECT_FALSE(absl::StrContains(hover.contents.value, test.excluded))
        << hover.contents.value;
  }

  const std::string package_uri = PathToLSPUri(package.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(package_uri, package_content)));
  GetResponse();
  ASSERT_OK(SendRequest(HoverRequest(package_uri, request_id++, 24, 6)));
  const auto scratch =
      json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
  EXPECT_TRUE(absl::StrContains(scratch.contents.value,
                                "This describes the variable."));
  EXPECT_FALSE(absl::StrContains(scratch.contents.value, "This is trailing."));

  ASSERT_OK(SendRequest(HoverRequest(package_uri, request_id, 25, 6)));
  const auto untouched =
      json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
  EXPECT_EQ(untouched.contents.value,
            "### variable untouched\n\n---\n\nType: int\n\n---");
}

TEST_F(VerilogLanguageServerSymbolTableTest, HoverOnTypesShowsDocumentation) {
  constexpr std::string_view source = R"(package types_pkg;
  // -- Packet metadata for writeback.
  typedef struct packed {
    logic valid;
    logic [31:0] value;
  } writeback_t;

  /** Packet processing state. */
  class processor;
    writeback_t result;
  endclass
endpackage
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "types_pkg.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile file(root_dir, source,
                                                    "types_pkg.sv");
  const std::string uri = PathToLSPUri(file.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  ASSERT_OK(SendRequest(HoverRequest(uri, 2, 9, 4)));
  const auto type =
      json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
  EXPECT_TRUE(absl::StrContains(type.contents.value,
                                "Members\n\n```systemverilog\nstruct packed"));
  EXPECT_TRUE(absl::StrContains(type.contents.value, "logic valid;"));
  EXPECT_TRUE(absl::StrContains(type.contents.value, "logic [31:0] value;"));
  EXPECT_TRUE(
      absl::StrContains(type.contents.value, "Packet metadata for writeback."));

  ASSERT_OK(SendRequest(HoverRequest(uri, 3, 8, 8)));
  const auto class_hover =
      json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
  EXPECT_EQ(class_hover.contents.value,
            "### class processor\n\nPacket processing state.");

  ASSERT_OK(SendRequest(HoverRequest(uri, 4, 9, 16)));
  const auto field =
      json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
  EXPECT_TRUE(absl::StrContains(field.contents.value, "### field result"));
  EXPECT_TRUE(absl::StrContains(field.contents.value, "logic [31:0] value;"));
}

TEST_F(VerilogLanguageServerSymbolTableTest, HoverShowsParameterDefaults) {
  constexpr std::string_view source = R"(package constants_pkg;
  parameter int BASE = 3;
endpackage
module child #(parameter int WIDTH = (constants_pkg::BASE + 2) * 4);
  localparam int PAIR = WIDTH << 1, NEGATIVE = -(4 + 1);
  localparam logic [7:0] FLAG = 8'h2a;
  localparam UNKNOWN = 8'hxx;
  localparam OVERFLOW = 2_000_000_000 * 2;
  localparam CYCLE_A = CYCLE_B, CYCLE_B = CYCLE_A;
  localparam TRUNCATED = 2'hf;
  localparam int SIGNED_HEX = 8'shff;
  localparam int unsigned UNSIGNED_EXPR = (2 + 4) | 1;
endmodule
module top;
  child #(.WIDTH(99)) instance_with_override();
  localparam int QUOTIENT = -7 / 2;
  localparam int REMAINDER = -7 % 2;
  localparam logic [3:0] NARROW = 8'h1f;
  localparam logic signed [3:0] SIGNED_NARROW = 8'shff;
  localparam BASED = 'hff;
  localparam UNSIZED = '1;
  localparam WIDE = 'h1_0000_0000;
  localparam HIGH_Z = 8'bzzzz_zzzz;
  localparam MIXED = 8'hxz;
  localparam DIV_BY_ZERO = 1 / 0;
  localparam INSTANCE_WIDTH = instance_with_override.WIDTH;
  localparam INSTANCE_PAIR = instance_with_override.PAIR;
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(root_dir, "top.sv\n",
                                                        "verible.filelist");
  const verible::file::testing::ScopedTestFile file(root_dir, source, "top.sv");
  const std::string uri = PathToLSPUri(file.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  const struct {
    int line;
    int column;
    std::string_view written;
    std::string_view resolved;
  } cases[] = {
      {1, 16, "3", ""},
      {3, 29, "(constants_pkg::BASE + 2) * 4", "20"},
      {4, 17, "WIDTH << 1", "40"},
      {4, 37, "-(4 + 1)", "-5"},
      {5, 25, "8'h2a", "42"},
      {6, 13, "8'hxx", ""},
      {7, 13, "2_000_000_000 * 2", ""},
      {8, 13, "CYCLE_B", ""},
      {9, 13, "2'hf", ""},
      {10, 17, "8'shff", "-1"},
      {11, 26, "(2 + 4) | 1", "7"},
      {15, 17, "-7 / 2", "-3"},
      {16, 17, "-7 % 2", "-1"},
      {17, 25, "8'h1f", ""},
      {18, 32, "8'shff", "-1"},
      {19, 13, "'hff", "255"},
      {20, 13, "'1", ""},
      {21, 13, "'h1_0000_0000", ""},
      {22, 13, "8'bzzzz_zzzz", ""},
      {23, 13, "8'hxz", ""},
      {24, 13, "1 / 0", ""},
      // The instance override prevents using the declaration defaults here.
      {25, 13, "instance_with_override.WIDTH", ""},
      {26, 13, "instance_with_override.PAIR", ""},
  };
  int request_id = 2;
  for (const auto &test : cases) {
    SCOPED_TRACE(test.written);
    ASSERT_OK(
        SendRequest(HoverRequest(uri, request_id++, test.line, test.column)));
    const auto hover =
        json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
    EXPECT_TRUE(
        absl::StrContains(hover.contents.value,
                          absl::StrCat("Written value: `", test.written, "`")))
        << hover.contents.value;
    if (test.resolved.empty()) {
      EXPECT_FALSE(absl::StrContains(hover.contents.value, "Resolved default:"))
          << hover.contents.value;
    } else {
      EXPECT_TRUE(absl::StrContains(
          hover.contents.value,
          absl::StrCat("Resolved default: `", test.resolved, "`")))
          << hover.contents.value;
    }
  }

  // Hover on the named override itself describes the formal's default.
  ASSERT_OK(SendRequest(HoverRequest(uri, request_id, 14, 11)));
  const auto formal =
      json::parse(GetResponse())["result"].get<verible::lsp::Hover>();
  EXPECT_EQ(formal.contents.value,
            "### parameter WIDTH\n\n---\n\nType: int\n\n"
            "Written value: `(constants_pkg::BASE + 2) * 4`\n\n"
            "Resolved default: `20`\n\n---");
}

// Checks if the hover appears on "end" token when block name is available
TEST_F(VerilogLanguageServerSymbolTableTest, HoverOverEnd) {
  std::string_view filelist_content = "mod.v\n";
  static constexpr std::string_view  //
      module_content(
          R"(module mod(
    input clk,
    input reg [31:0] a,
    input reg [31:0] b,
    output reg [31:0] sum);
  always @(posedge clk) begin : addition
    assign sum = a + b;
  end // hover over end
endmodule
)");

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module(root_dir, module_content,
                                                      "mod.v");

  const std::string module_open_request =
      DidOpenRequest("file://" + module.filename(), module_content);
  ASSERT_OK(SendRequest(module_open_request));

  GetResponse();

  std::string hover_request = HoverRequest("file://" + module.filename(), 2,
                                           /* line */ 7, /* column */ 3);

  ASSERT_OK(SendRequest(hover_request));
  json response = json::parse(GetResponse());
  verible::lsp::Hover hover = response["result"];

  ASSERT_EQ(hover.contents.kind, "markdown");
  ASSERT_TRUE(absl::StrContains(hover.contents.value, "End of block"));
  ASSERT_TRUE(absl::StrContains(hover.contents.value, "Name: addition"));
}

TEST_F(VerilogLanguageServerSymbolTableTest,
       MacroDefinitionFollowsIncludesInSourceOrder) {
  const std::string incdir = verible::file::JoinPath(root_dir, "headers");
  ASSERT_OK(verible::file::CreateDir(incdir));
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "+incdir+headers\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile outer(
      incdir, "`ifdef SELECT\n`include \"nested.svh\"\n`endif\n", "outer.svh");
  const verible::file::testing::ScopedTestFile nested(
      incdir, "`include \"outer.svh\"\n`undef WIDTH\n`define WIDTH 32\n",
      "nested.svh");
  const verible::file::testing::ScopedTestFile inactive(
      incdir, "`define WIDTH 64\n", "inactive.svh");

  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "top.sv"));
  const std::string nested_uri = PathToLSPUri(nested.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(uri,
                                       "`define SELECT\n"
                                       "`define WIDTH 8\n"
                                       "module top;\n"
                                       "localparam A = `WIDTH;\n"
                                       "`include \"outer.svh\"\n"
                                       "`ifdef MISSING\n"
                                       "`include \"inactive.svh\"\n"
                                       "`endif\n"
                                       "`include \"missing.svh\"\n"
                                       "localparam B = `WIDTH;\n"
                                       "endmodule\n")));
  GetResponse();

  ASSERT_OK(SendRequest(DefinitionRequest(uri, 2, 3, 17)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 2, {1, 8},
                                          {1, 13}, uri);
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 3, 9, 17)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 3, {2, 8},
                                          {2, 13}, nested_uri);

  ASSERT_OK(SendRequest(
      DidOpenRequest(nested_uri, "\n\n\n`undef WIDTH\n`define WIDTH 48\n")));
  GetResponse();
  ASSERT_OK(SendRequest(DefinitionRequest(uri, 4, 9, 17)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 4, {4, 8},
                                          {4, 13}, nested_uri);
  ASSERT_TRUE(std::filesystem::remove(outer.filename()));
  ASSERT_TRUE(std::filesystem::remove(nested.filename()));
  ASSERT_TRUE(std::filesystem::remove(inactive.filename()));
  ASSERT_TRUE(std::filesystem::remove(incdir));
}

// Performs simple textDocument/definition request with no VerilogProject set
TEST_F(VerilogLanguageServerSymbolTableTest, DefinitionRequestNoProjectTest) {
  std::string definition_request = DefinitionRequest("file://b.sv", 2, 3, 18);
  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  ASSERT_EQ(response["id"], 2);
  ASSERT_EQ(response["result"].size(), 0);
}

// Performs simple textDocument/definition request
TEST_F(VerilogLanguageServerSymbolTableTest, DefinitionRequestTest) {
  std::string_view filelist_content = "a.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics
  GetResponse();

  // find definition for "var1" variable in a.sv file
  const std::string definition_request =
      DefinitionRequest(module_a_uri, 2, 2, 16);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(response, 2, {.line = 1, .column = 9},
                                          {.line = 1, .column = 13},
                                          module_a_uri);
}

// Check textDocument/definition request when there are two symbols of the same
// name (variable name), but in different modules
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestSameVariablesDifferentModules) {
  std::string_view filelist_content = "a.sv\nb.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_b_uri = PathToLSPUri(module_b.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));
  const std::string module_b_open_request =
      DidOpenRequest(module_b_uri, kSampleModuleB);
  ASSERT_OK(SendRequest(module_b_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in b.sv file
  std::string definition_request = DefinitionRequest(module_b_uri, 2, 2, 16);

  ASSERT_OK(SendRequest(definition_request));
  json response_b = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(
      response_b, 2, {.line = 1, .column = 9}, {.line = 1, .column = 13},
      module_b_uri);

  // find definition for "var1" variable in a.sv file
  const std::string definition_request2 =
      DefinitionRequest(module_a_uri, 3, 2, 16);

  ASSERT_OK(SendRequest(definition_request2));
  json response_a = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(
      response_a, 3, {.line = 1, .column = 9}, {.line = 1, .column = 13},
      module_a_uri);
}

// Check textDocument/definition request where we want definition of a symbol
// inside other module edited in buffer
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestSymbolFromDifferentOpenedModule) {
  std::string_view filelist_content = "a.sv\nb.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_b_uri = PathToLSPUri(module_b.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));
  const std::string module_b_open_request =
      DidOpenRequest(module_b_uri, kSampleModuleB);
  ASSERT_OK(SendRequest(module_b_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in b.sv file
  const std::string definition_request =
      DefinitionRequest(module_b_uri, 2, 4, 14);

  ASSERT_OK(SendRequest(definition_request));
  json response_b = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(
      response_b, 2, {.line = 1, .column = 9}, {.line = 1, .column = 13},
      module_a_uri);
}

// Check textDocument/definition request where we want definition of a symbol
// inside other module that is not edited in buffer
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestSymbolFromDifferentNotOpenedModule) {
  std::string_view filelist_content = "a.sv\nb.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_b_uri = PathToLSPUri(module_b.filename());
  const std::string module_b_open_request =
      DidOpenRequest(module_b_uri, kSampleModuleB);
  ASSERT_OK(SendRequest(module_b_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in b.sv file
  const std::string definition_request =
      DefinitionRequest(module_b_uri, 2, 4, 14);

  ASSERT_OK(SendRequest(definition_request));
  json response_b = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(
      response_b, 2, {.line = 1, .column = 9}, {.line = 1, .column = 13},
      module_a_uri);
}

TEST_F(VerilogLanguageServerSymbolTableTest, WatchedFileAndSaveNotifications) {
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "a.sv\nb.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");
  const auto a_uri = PathToLSPUri(module_a.filename());
  const auto b_uri = PathToLSPUri(module_b.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(b_uri, kSampleModuleB)));
  GetResponse();
  ASSERT_OK(SendRequest(DefinitionRequest(b_uri, 2, 4, 14)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 2,
                                          {.line = 1, .column = 9},
                                          {.line = 1, .column = 13}, a_uri);

  ASSERT_OK(verible::file::SetContents(
      module_a.filename(), std::string("\n") + std::string(kSampleModuleA)));
  ASSERT_OK(SendRequest(
      (json{{"jsonrpc", "2.0"},
            {"method", "workspace/didChangeWatchedFiles"},
            {"params", {{"changes", {{{"uri", a_uri}, {"type", 2}}}}}}})
          .dump()));
  EXPECT_TRUE(GetResponse().empty());
  ASSERT_OK(SendRequest(DefinitionRequest(b_uri, 3, 4, 14)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 3,
                                          {.line = 2, .column = 9},
                                          {.line = 2, .column = 13}, a_uri);

  ASSERT_OK(SendRequest(DidOpenRequest(a_uri, kSampleModuleA)));
  GetResponse();
  ASSERT_OK(SendRequest((json{{"jsonrpc", "2.0"},
                              {"method", "textDocument/didSave"},
                              {"params", {{"textDocument", {{"uri", a_uri}}}}}})
                            .dump()));
  EXPECT_TRUE(GetResponse().empty());
  ASSERT_OK(SendRequest(DefinitionRequest(b_uri, 4, 4, 14)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 4,
                                          {.line = 1, .column = 9},
                                          {.line = 1, .column = 13}, a_uri);
}

// Check textDocument/definition request where we want definition of a symbol
// inside other module which was opened and closed
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestSymbolFromDifferentOpenedAndClosedModule) {
  std::string_view filelist_content = "a.sv\nb.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_b_uri = PathToLSPUri(module_b.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));
  const std::string module_b_open_request =
      DidOpenRequest(module_b_uri, kSampleModuleB);
  ASSERT_OK(SendRequest(module_b_open_request));

  // Close a.sv from the Language Server perspective
  const std::string closing_request = json{
      //
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didClose"},
      {"params",
       {{"textDocument",
         {
             {"uri", module_a_uri},
         }}}}}.dump();
  ASSERT_OK(SendRequest(closing_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable of a module in b.sv file
  const std::string definition_request =
      DefinitionRequest(module_b_uri, 2, 4, 14);

  ASSERT_OK(SendRequest(definition_request));
  json response_b = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(
      response_b, 2, {.line = 1, .column = 9}, {.line = 1, .column = 13},
      module_a_uri);

  // perform double check
  ASSERT_OK(SendRequest(definition_request));
  response_b = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(
      response_b, 2, {.line = 1, .column = 9}, {.line = 1, .column = 13},
      module_a_uri);
}

// Check textDocument/definition request where we want definition of a symbol
// when there are incorrect files in the project
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestInvalidFileInWorkspace) {
  std::string_view filelist_content = "a.sv\nb.sv\n";

  static constexpr std::string_view  //
      sample_module_b_with_error(
          R"(module b;
  assign var1 = 1'b0;
  assigne var2 = var1 | 1'b1;
  a vara;
  assign vara.var1 = 1'b1;
endmodule
)");

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(
      root_dir, sample_module_b_with_error, "b.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in a.sv file
  const std::string definition_request =
      DefinitionRequest(module_a_uri, 2, 2, 16);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(response, 2, {.line = 1, .column = 9},
                                          {.line = 1, .column = 13},
                                          module_a_uri);
}

// Check textDocument/definition request where we want definition of a symbol
// inside incorrect file
TEST_F(VerilogLanguageServerSymbolTableTest, DefinitionRequestInInvalidFile) {
  std::string_view filelist_content = "a.sv\nb.sv\n";

  static constexpr std::string_view  //
      sample_module_b_with_error(
          R"(module b;
  assign var1 = 1'b0;
  assigne var2 = var1 | 1'b1;
  a vara;
  assign vara.var1 = 1'b1;
endmodule
)");

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(
      root_dir, sample_module_b_with_error, "b.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_b_uri = PathToLSPUri(module_b.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable of a module in b.sv file
  const std::string definition_request =
      DefinitionRequest(module_b_uri, 2, 4, 15);

  ASSERT_OK(SendRequest(definition_request));
  json response_b = json::parse(GetResponse());

  // For now when the file is invalid we will not be able to obtain symbols
  // from it if it was incorrect from the start
  ASSERT_EQ(response_b["id"], 2);
  ASSERT_EQ(response_b["result"].size(), 0);
}

// Check textDocument/definition request when URI is not supported
TEST_F(VerilogLanguageServerSymbolTableTest, DefinitionRequestUnsupportedURI) {
  std::string_view filelist_content = "a.sv";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in a.sv file
  const std::string definition_request = DefinitionRequest(
      absl::StrReplaceAll(module_a_uri, {{"file://", "https://"}}), 2, 2, 16);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  ASSERT_EQ(response["id"], 2);
  ASSERT_EQ(response["result"].size(), 0);
}

// Check textDocument/definition when the cursor points at definition
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestCursorAtDefinition) {
  std::string_view filelist_content = "a.sv";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in a.sv file
  const std::string definition_request =
      DefinitionRequest(module_a_uri, 2, 1, 10);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(response, 2, {.line = 1, .column = 9},
                                          {.line = 1, .column = 13},
                                          module_a_uri);
}

// Check textDocument/definition when the cursor points at nothing
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestCursorAtNoSymbol) {
  std::string_view filelist_content = "a.sv";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in a.sv file
  const std::string definition_request =
      DefinitionRequest(module_a_uri, 2, 1, 0);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  ASSERT_EQ(response["id"], 2);
  ASSERT_EQ(response["result"].size(), 0);
}

// Check textDocument/definition when the cursor points at nothing
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestCursorAtUnknownSymbol) {
  std::string_view filelist_content = "b.sv";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");

  const std::string module_b_uri = PathToLSPUri(module_b.filename());
  const std::string module_b_open_request =
      DidOpenRequest(module_b_uri, kSampleModuleB);
  ASSERT_OK(SendRequest(module_b_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in a.sv file
  const std::string definition_request =
      DefinitionRequest(module_b_uri, 2, 3, 2);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  ASSERT_EQ(response["id"], 2);
  ASSERT_EQ(response["result"].size(), 0);
}

// Performs simple textDocument/definition request when no verible.filelist
// file is provided in the workspace
TEST_F(VerilogLanguageServerSymbolTableTest, DefinitionRequestNoFileList) {
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics
  GetResponse();

  // find definition for "var1" variable in a.sv file
  const std::string definition_request =
      DefinitionRequest(module_a_uri, 2, 2, 16);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  ASSERT_EQ(response["result"].size(), 1);
  ASSERT_EQ(response["result"][0]["uri"], module_a_uri);
}

// Check textDocument/definition request where we want definition of a symbol
// inside other module edited in buffer without a filelist
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestSymbolFromDifferentOpenedModuleNoFileList) {
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_b_uri = PathToLSPUri(module_b.filename());

  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));
  const std::string module_b_open_request =
      DidOpenRequest(module_b_uri, kSampleModuleB);
  ASSERT_OK(SendRequest(module_b_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find definition for "var1" variable in b.sv file
  const std::string definition_request =
      DefinitionRequest(module_b_uri, 2, 4, 14);

  ASSERT_OK(SendRequest(definition_request));
  json response_b = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(
      response_b, 2, {.line = 1, .column = 9}, {.line = 1, .column = 13},
      module_a_uri);
}

TEST_F(VerilogLanguageServerSymbolTableTest, MultipleDefinitionsOfSameSymbol) {
  static constexpr std::string_view filelist_content =
      "bar_1.sv\nbar_2.sv\nfoo.sv";

  static constexpr std::string_view  //
      bar_1(
          R"(module bar();
endmodule
)");
  static constexpr std::string_view  //
      bar_2(
          R"(module bar();
endmodule
)");
  static constexpr std::string_view  //
      foo(
          R"(module foo();
  bar x;
endmodule
)");

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_bar_1(root_dir, bar_1,
                                                            "bar_1.sv");
  const verible::file::testing::ScopedTestFile module_bar_2(root_dir, bar_2,
                                                            "bar_2.sv");
  const verible::file::testing::ScopedTestFile module_foo(root_dir, foo,
                                                          "foo.sv");

  const std::string module_foo_uri = PathToLSPUri(module_foo.filename());
  const std::string module_bar_1_uri = PathToLSPUri(module_bar_1.filename());

  const std::string foo_open_request = DidOpenRequest(module_foo_uri, foo);
  ASSERT_OK(SendRequest(foo_open_request));

  GetResponse();

  // find definition for "bar" type
  const std::string definition_request =
      DefinitionRequest(module_foo_uri, 2, 1, 3);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(response, 2, {.line = 0, .column = 7},
                                          {.line = 0, .column = 10},
                                          module_bar_1_uri);
}

// Sample of badly styled module
constexpr static std::string_view badly_styled_module =
    "module my_module(input logic in, output logic out);\n\tassign out = in; "
    "\nendmodule";

// Checks if a given substring (lint rule type) is present
// in linter diagnostics.
bool CheckDiagnosticsContainLinterIssue(const json &diagnostics,
                                        std::string_view lint_issue_type) {
  for (const auto &d : diagnostics) {
    if (absl::StrContains(d["message"].get<std::string>(), lint_issue_type)) {
      return true;
    }
  }
  return false;
}

// Performs default run of the linter, without configuration file.
TEST_F(VerilogLanguageServerSymbolTableTest, DefaultConfigurationTest) {
  const verible::file::testing::ScopedTestFile module_mod(
      root_dir, badly_styled_module, "my_mod.sv");

  const std::string mod_open_request =
      DidOpenRequest(PathToLSPUri(module_mod.filename()), badly_styled_module);

  ASSERT_OK(SendRequest(mod_open_request));

  const json diagnostics = json::parse(GetResponse());

  ASSERT_EQ(diagnostics["method"], "textDocument/publishDiagnostics");
  ASSERT_GT(diagnostics["params"]["diagnostics"].size(), 0);

  ASSERT_TRUE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "module-filename"));
  ASSERT_TRUE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "no-tabs"));
  ASSERT_TRUE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "no-trailing-spaces"));
  ASSERT_TRUE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "posix-eof"));
}

// Checks the work of linter in language server when
// configuration file with "-no-tabs" file is present
TEST_F(VerilogLanguageServerSymbolTableTest, ParsingLinterNoTabs) {
  constexpr std::string_view lint_config = "-no-tabs";
  const verible::file::testing::ScopedTestFile module_mod(
      root_dir, badly_styled_module, "my_mod.sv");
  const verible::file::testing::ScopedTestFile lint_file(root_dir, lint_config,
                                                         ".rules.verible_lint");
  const std::string mod_open_request =
      DidOpenRequest(PathToLSPUri(module_mod.filename()), badly_styled_module);

  ASSERT_OK(SendRequest(mod_open_request));

  const json diagnostics = json::parse(GetResponse());

  ASSERT_EQ(diagnostics["method"], "textDocument/publishDiagnostics");
  ASSERT_GT(diagnostics["params"]["diagnostics"].size(), 0);

  ASSERT_TRUE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "module-filename"));
  ASSERT_FALSE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "no-tabs"));
  ASSERT_TRUE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "no-trailing-spaces"));
  ASSERT_TRUE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "posix-eof"));
}

// Performs another check on linter configuration with more disabled
// rules
TEST_F(VerilogLanguageServerSymbolTableTest,
       ParsingLinterNoTabsIgnoreModuleName) {
  constexpr std::string_view lint_config =
      "-module-filename\n-posix-eof\n-no-tabs";
  const verible::file::testing::ScopedTestFile module_mod(
      root_dir, badly_styled_module, "my_mod.sv");
  const verible::file::testing::ScopedTestFile lint_file(root_dir, lint_config,
                                                         ".rules.verible_lint");
  const std::string mod_open_request =
      DidOpenRequest(PathToLSPUri(module_mod.filename()), badly_styled_module);

  ASSERT_OK(SendRequest(mod_open_request));

  const json diagnostics = json::parse(GetResponse());

  ASSERT_EQ(diagnostics["method"], "textDocument/publishDiagnostics");
  ASSERT_GT(diagnostics["params"]["diagnostics"].size(), 0);

  ASSERT_FALSE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "module-filename"));
  ASSERT_FALSE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "no-tabs"));
  ASSERT_TRUE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "no-trailing-spaces"));
  ASSERT_FALSE(CheckDiagnosticsContainLinterIssue(
      diagnostics["params"]["diagnostics"], "posix-eof"));
}

// compares references returned by the VerilogLanguageServer with the list
// of references from exemplar
void CheckReferenceResults(json results, json exemplar) {
  ASSERT_EQ(results.size(), exemplar.size());
  std::sort(results.begin(), results.end(),
            [](const json &a, const json &b) { return a.dump() < b.dump(); });
  std::sort(exemplar.begin(), exemplar.end(),
            [](const json &a, const json &b) { return a.dump() < b.dump(); });
  ASSERT_EQ(results, exemplar);
}

// Creates single reference entry for comparison purposes
json ReferenceEntry(verible::LineColumn start, verible::LineColumn end,
                    const std::string &uri) {
  return {{"range",
           {{"end", {{"character", end.column}, {"line", end.line}}},
            {"start", {{"character", start.column}, {"line", start.line}}}}},
          {"uri", uri}};
}

void CheckNoSyntaxErrors(std::string_view response) {
  const json notification = json::parse(response);
  ASSERT_EQ(notification["method"], "textDocument/publishDiagnostics");
  const auto &diagnostics = notification["params"]["diagnostics"];
  ASSERT_TRUE(diagnostics.is_array()) << notification;
  for (const auto &diagnostic : diagnostics) {
    EXPECT_NE(diagnostic["severity"],
              static_cast<int>(verible::lsp::DiagnosticSeverity::kError))
        << diagnostic;
  }
}

// Check textDocument/references request when there are two symbols of the same
// name (variable name) in two modules
TEST_F(VerilogLanguageServerSymbolTableTest,
       ReferencesRequestSameVariablesDifferentModules) {
  std::string_view filelist_content = "a.sv\nb.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());
  const std::string module_b_uri = PathToLSPUri(module_b.filename());

  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));
  const std::string module_b_open_request =
      DidOpenRequest(module_b_uri, kSampleModuleB);
  ASSERT_OK(SendRequest(module_b_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find references for "var1" variable in a.sv file
  std::string references_request = ReferencesRequest(module_a_uri, 2, 1, 11);

  ASSERT_OK(SendRequest(references_request));
  json response_a = json::parse(GetResponse());

  ASSERT_EQ(response_a["id"], 2);

  json var1_a_refs = {ReferenceEntry(
                          {
                              .line = 2,
                              .column = 16,
                          },
                          {.line = 2, .column = 20}, module_a_uri),
                      ReferenceEntry(
                          {
                              .line = 1,
                              .column = 9,
                          },
                          {.line = 1, .column = 13}, module_a_uri),
                      ReferenceEntry(
                          {
                              .line = 4,
                              .column = 14,
                          },
                          {.line = 4, .column = 18}, module_b_uri)};

  CheckReferenceResults(response_a["result"], var1_a_refs);

  // find references for "var1" variable in b.sv file
  references_request = ReferencesRequest(module_b_uri, 3, 2, 18);

  ASSERT_OK(SendRequest(references_request));
  json response_b = json::parse(GetResponse());

  ASSERT_EQ(response_b["id"], 3);

  json var1_b_refs = {
      ReferenceEntry(
          {
              .line = 1,
              .column = 9,
          },
          {.line = 1, .column = 13}, module_b_uri),
      ReferenceEntry(
          {
              .line = 2,
              .column = 16,
          },
          {.line = 2, .column = 20}, module_b_uri),
  };

  CheckReferenceResults(response_b["result"], var1_b_refs);
}

// Check textDocument/references behavior when pointing to an invalid space
TEST_F(VerilogLanguageServerSymbolTableTest, CheckReferenceInvalidLocation) {
  std::string_view filelist_content = "a.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());

  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find references for "var1" variable in a.sv file
  std::string references_request = ReferencesRequest(module_a_uri, 2, 1, 0);

  ASSERT_OK(SendRequest(references_request));
  json response_a = json::parse(GetResponse());

  ASSERT_EQ(response_a["id"], 2);
  ASSERT_EQ(response_a["result"].size(), 0);
}

// Check textDocument/references behavior when pointing to a keyword
TEST_F(VerilogLanguageServerSymbolTableTest, CheckReferenceKeyword) {
  std::string_view filelist_content = "a.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(root_dir,
                                                        kSampleModuleA, "a.sv");

  const std::string module_a_uri = PathToLSPUri(module_a.filename());

  const std::string module_a_open_request =
      DidOpenRequest(module_a_uri, kSampleModuleA);
  ASSERT_OK(SendRequest(module_a_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find references for "var1" variable in a.sv file
  std::string references_request = ReferencesRequest(module_a_uri, 2, 1, 5);

  ASSERT_OK(SendRequest(references_request));
  json response_a = json::parse(GetResponse());

  ASSERT_EQ(response_a["id"], 2);
  ASSERT_EQ(response_a["result"].size(), 0);
}

// Check textDocument/references behavior when pointing to an unknown symbol
TEST_F(VerilogLanguageServerSymbolTableTest, CheckReferenceUnknownSymbol) {
  std::string_view filelist_content = "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_b(root_dir,
                                                        kSampleModuleB, "b.sv");

  const std::string module_b_uri = PathToLSPUri(module_b.filename());

  const std::string module_b_open_request =
      DidOpenRequest(module_b_uri, kSampleModuleB);
  ASSERT_OK(SendRequest(module_b_open_request));

  // obtain diagnostics for both files
  GetResponse();

  // find references for "var1" variable in a.sv file
  std::string references_request = ReferencesRequest(module_b_uri, 2, 4, 16);

  ASSERT_OK(SendRequest(references_request));
  json response_b = json::parse(GetResponse());

  ASSERT_EQ(response_b["id"], 2);
  ASSERT_EQ(response_b["result"].size(), 0);
}

// Checks the definition request for module type in different module
TEST_F(VerilogLanguageServerSymbolTableTest, DefinitionRequestModule) {
  static constexpr std::string_view  //
      instmodule(
          R"(module InstModule (
    o,
    i
);
  output [31:0] o;
  input i;
  wire [31:0] o = {32{i}};
endmodule

module ExampInst (
    o,
    i
);

  output o;
  input i;

  InstModule instName (  /*AUTOINST*/);

endmodule
)");
  const verible::file::testing::ScopedTestFile module_instmodule(
      root_dir, instmodule, "instmodule.sv");

  const std::string module_instmodule_uri =
      PathToLSPUri(module_instmodule.filename());
  const std::string foo_open_request =
      DidOpenRequest(module_instmodule_uri, instmodule);
  ASSERT_OK(SendRequest(foo_open_request));

  GetResponse();

  // find definition for "InstModule"
  const std::string definition_request =
      DefinitionRequest(module_instmodule_uri, 2, 17, 3);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(response, 2, {.line = 0, .column = 7},
                                          {.line = 0, .column = 17},
                                          module_instmodule_uri);
}

// Checks the go-to definition when pointing to the definition of the symbol
TEST_F(VerilogLanguageServerSymbolTableTest, DefinitionRequestSelf) {
  static constexpr std::string_view  //
      instmodule(
          R"(module InstModule (
    o,
    i
);
  output [31:0] o;
  input i;
  wire [31:0] o = {32{i}};
endmodule

module ExampInst (
    o,
    i
);

  output o;
  input i;

  InstModule instName (  /*AUTOINST*/);

endmodule
)");
  const verible::file::testing::ScopedTestFile module_instmodule(
      root_dir, instmodule, "instmodule.sv");

  const std::string module_instmodule_uri =
      PathToLSPUri(module_instmodule.filename());
  const std::string foo_open_request =
      DidOpenRequest(module_instmodule_uri, instmodule);
  ASSERT_OK(SendRequest(foo_open_request));

  GetResponse();

  // find definition for "InstModule"
  const std::string definition_request =
      DefinitionRequest(module_instmodule_uri, 2, 0, 8);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  CheckDefinitionResponseSingleDefinition(response, 2, {.line = 0, .column = 7},
                                          {.line = 0, .column = 17},
                                          module_instmodule_uri);
}

// Checks the definition request for module port
// This check verifies ports with types defined inside port list
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestPortTypesInsideList) {
  static constexpr std::string_view  //
      instmodule(
          R"(module InstModule (
    output logic [31:0] o,
    input logic i
);
  wire [31:0] o = {32{i}};
endmodule
)");
  const verible::file::testing::ScopedTestFile module_instmodule(
      root_dir, instmodule, "instmodule.sv");

  const std::string module_instmodule_uri =
      PathToLSPUri(module_instmodule.filename());
  const std::string foo_open_request =
      DidOpenRequest(module_instmodule_uri, instmodule);
  ASSERT_OK(SendRequest(foo_open_request));

  GetResponse();

  // find definition for "i"
  std::string definition_request =
      DefinitionRequest(module_instmodule_uri, 2, 4, 22);
  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());
  CheckDefinitionResponseSingleDefinition(
      response, 2, {.line = 2, .column = 16}, {.line = 2, .column = 17},
      module_instmodule_uri);
}

// Checks the definition request for module port
// This check verifies ports with types defined outside port list
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestPortTypesOutsideList) {
  static constexpr std::string_view  //
      instmodule(
          R"(module InstModule (
    o,
    i
);
  output logic [31:0] o;
  input logic i;
  wire [31:0] o = {32{i}};
endmodule
)");
  const verible::file::testing::ScopedTestFile module_instmodule(
      root_dir, instmodule, "instmodule.sv");

  const std::string module_instmodule_uri =
      PathToLSPUri(module_instmodule.filename());
  const std::string foo_open_request =
      DidOpenRequest(module_instmodule_uri, instmodule);
  ASSERT_OK(SendRequest(foo_open_request));

  GetResponse();

  // find definition for "bar" type
  const std::string definition_request =
      DefinitionRequest(module_instmodule_uri, 2, 6, 22);

  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());
  CheckDefinitionResponseSingleDefinition(
      response, 2, {.line = 5, .column = 14}, {.line = 5, .column = 15},
      module_instmodule_uri);
}

// Checks jumps to different variants of kModulePortDeclaration
// * port with implicit type
// * kPortIdentifier (reg with assignment)
// * port with dimensions
// * simple port
TEST_F(VerilogLanguageServerSymbolTableTest,
       DefinitionRequestPortPortIdentifierVariant) {
  static constexpr std::string_view  //
      port_identifier(
          R"(module port_identifier(a, rst, clk, out);
    input logic [15:0] a;
    input rst;
    input logic clk;
    output reg [15:0] out = 0;

    always @(posedge clk) begin
        if (! rst) begin
            out = 0;
        end
        else begin
            out = out + a;
        end
    end
endmodule)");
  const verible::file::testing::ScopedTestFile module_port_identifier(
      root_dir, port_identifier, "port_identifier.sv");

  const std::string module_port_identifier_uri =
      PathToLSPUri(module_port_identifier.filename());
  const std::string foo_open_request =
      DidOpenRequest(module_port_identifier_uri, port_identifier);
  ASSERT_OK(SendRequest(foo_open_request));

  GetResponse();

  // find definition for "a"
  std::string definition_request =
      DefinitionRequest(module_port_identifier_uri, 2, 11, 24);
  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());
  CheckDefinitionResponseSingleDefinition(
      response, 2, {.line = 1, .column = 23}, {.line = 1, .column = 24},
      module_port_identifier_uri);

  // find definition for "clk"
  definition_request = DefinitionRequest(module_port_identifier_uri, 3, 6, 22);
  ASSERT_OK(SendRequest(definition_request));
  response = json::parse(GetResponse());
  CheckDefinitionResponseSingleDefinition(
      response, 3, {.line = 3, .column = 16}, {.line = 3, .column = 19},
      module_port_identifier_uri);

  // find definition for "rst"
  definition_request = DefinitionRequest(module_port_identifier_uri, 4, 6, 22);
  ASSERT_OK(SendRequest(definition_request));
  response = json::parse(GetResponse());
  CheckDefinitionResponseSingleDefinition(
      response, 4, {.line = 3, .column = 16}, {.line = 3, .column = 19},
      module_port_identifier_uri);

  // find first definition for "out"
  definition_request = DefinitionRequest(module_port_identifier_uri, 5, 8, 13);
  ASSERT_OK(SendRequest(definition_request));
  response = json::parse(GetResponse());
  CheckDefinitionResponseSingleDefinition(
      response, 5, {.line = 4, .column = 22}, {.line = 4, .column = 25},
      module_port_identifier_uri);

  // find second definition for "out"
  definition_request = DefinitionRequest(module_port_identifier_uri, 6, 11, 18);
  ASSERT_OK(SendRequest(definition_request));
  response = json::parse(GetResponse());
  CheckDefinitionResponseSingleDefinition(
      response, 6, {.line = 4, .column = 22}, {.line = 4, .column = 25},
      module_port_identifier_uri);
}

// Verifies the work of the go-to definition request when the
// definition of the symbol is split into multiple lines,
// e.g. for port module declarations.
TEST_F(VerilogLanguageServerSymbolTableTest, MultilinePortDefinitions) {
  static constexpr std::string_view  //
      port_identifier(
          R"(module port_identifier(i, o, trigger);
  input trigger;
  input i;
  output o;

  reg [31:0] i;
  wire [31:0] o;

  always @(posedge clock)
    assign o = i;
endmodule
)");
  const verible::file::testing::ScopedTestFile module_port_identifier(
      root_dir, port_identifier, "port_identifier.sv");

  const std::string module_port_identifier_uri =
      PathToLSPUri(module_port_identifier.filename());
  const std::string foo_open_request =
      DidOpenRequest(module_port_identifier_uri, port_identifier);
  ASSERT_OK(SendRequest(foo_open_request));

  json diagnostics = json::parse(GetResponse());
  ASSERT_EQ(diagnostics["method"], "textDocument/publishDiagnostics");
  ASSERT_EQ(diagnostics["params"]["uri"], module_port_identifier_uri);
  ASSERT_EQ(diagnostics["params"]["diagnostics"].size(), 0);

  // find definition for "i"
  std::string definition_request =
      DefinitionRequest(module_port_identifier_uri, 2, 9, 15);
  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  ASSERT_EQ(response["id"], 2);
  ASSERT_EQ(response["result"].size(), 2);

  std::sort(
      response["result"].begin(), response["result"].end(),
      [](const json &a, const json &b) -> bool { return a.dump() < b.dump(); });

  CheckDefinitionEntry(response["result"][0], {.line = 5, .column = 13},
                       {.line = 5, .column = 14}, module_port_identifier_uri);
  CheckDefinitionEntry(response["result"][1], {.line = 2, .column = 8},
                       {.line = 2, .column = 9}, module_port_identifier_uri);
}

// Verifies the work of the go-to definition request when
// definition of the symbol later in the definition list is requested
TEST_F(VerilogLanguageServerSymbolTableTest, MultilinePortDefinitionsWithList) {
  static constexpr std::string_view  //
      port_identifier(
          R"(module port_identifier(a, b, o, trigger);
  input trigger;
  input a, b;
  output o;

  reg [31:0] a, b;
  wire [31:0] o;

  always @(posedge clock)
    assign o = a + b;
endmodule
)");
  const verible::file::testing::ScopedTestFile module_port_identifier(
      root_dir, port_identifier, "port_identifier.sv");

  const std::string module_port_identifier_uri =
      PathToLSPUri(module_port_identifier.filename());
  const std::string foo_open_request =
      DidOpenRequest(module_port_identifier_uri, port_identifier);
  ASSERT_OK(SendRequest(foo_open_request));

  json diagnostics = json::parse(GetResponse());
  ASSERT_EQ(diagnostics["method"], "textDocument/publishDiagnostics");
  ASSERT_EQ(diagnostics["params"]["uri"], module_port_identifier_uri);
  ASSERT_EQ(diagnostics["params"]["diagnostics"].size(), 0);

  // find definition for "i"
  std::string definition_request =
      DefinitionRequest(module_port_identifier_uri, 2, 5, 16);
  ASSERT_OK(SendRequest(definition_request));
  json response = json::parse(GetResponse());

  ASSERT_EQ(response["id"], 2);
  ASSERT_EQ(response["result"].size(), 2);

  std::sort(
      response["result"].begin(), response["result"].end(),
      [](const json &a, const json &b) -> bool { return a.dump() < b.dump(); });

  CheckDefinitionEntry(response["result"][0], {.line = 2, .column = 11},
                       {.line = 2, .column = 12}, module_port_identifier_uri);
  CheckDefinitionEntry(response["result"][1], {.line = 5, .column = 16},
                       {.line = 5, .column = 17}, module_port_identifier_uri);
}

std::string RenameRequest(const verible::lsp::RenameParams &params) {
  json request = {{"jsonrpc", "2.0"},
                  {"id", 2},
                  {"method", "textDocument/rename"},
                  {"params", params}};
  return request.dump();
}
std::string PrepareRenameRequest(
    const verible::lsp::PrepareRenameParams &params) {
  json request = {{"jsonrpc", "2.0"},
                  {"id", 2},
                  {"method", "textDocument/prepareRename"},
                  {"params", params}};
  return request.dump();
}
TEST_F(VerilogLanguageServerSymbolTableTest, RenameMacroAfterUndefineall) {
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const verible::file::testing::ScopedTestFile list(root_dir, "m.sv\n",
                                                    "verible.filelist");
  ASSERT_OK(SendRequest(
      DidOpenRequest(uri,
                     "`define WIDTH 8\n"
                     "`undefineall\n"
                     "`ifdef WIDTH\n"
                     "`define DEAD 1\n"
                     "`else\n"
                     "`define ACTIVE 1\n"
                     "`endif\n"
                     "module m; localparam A = `ACTIVE; endmodule\n")));
  GetResponse();
  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.position = {3, 8};
  rename.newName = "NEW";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  EXPECT_TRUE(json::parse(GetResponse()).contains("error"));
  rename.position = {7, 26};
  rename.newName = "ENABLED";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto response = json::parse(GetResponse());
  ASSERT_TRUE(response.contains("result")) << response;
  const auto edits = response["result"]["changes"][uri];
  ASSERT_EQ(edits.size(), 2);
  EXPECT_EQ(edits[0]["range"]["start"]["line"], 5);
  EXPECT_EQ(edits[1]["range"]["start"]["line"], 7);
  EXPECT_EQ(edits[0]["newText"], "ENABLED");
  EXPECT_EQ(edits[1]["newText"], "ENABLED");
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameMacroAtInvocation) {
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const verible::file::testing::ScopedTestFile list(root_dir, "m.sv\n",
                                                    "verible.filelist");
  ASSERT_OK(SendRequest(
      DidOpenRequest(uri,
                     "`define WIDTH 8\n"
                     "module m; localparam A = `WIDTH; endmodule\n")));
  GetResponse();
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {1, 27};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  const auto range = json::parse(GetResponse())["result"];
  ASSERT_TRUE(range.is_object()) << range;
  EXPECT_EQ(range["start"]["character"], 26);
  EXPECT_EQ(range["end"]["character"], 31);
  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.position = prepare.position;
  rename.newName = "ifdef";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto rejected = json::parse(GetResponse());
  EXPECT_TRUE(rejected.contains("error")) << rejected;
  rename.newName = "SIZE";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto response = json::parse(GetResponse());
  ASSERT_TRUE(response.contains("result")) << response;
  const auto edits = response["result"]["changes"][uri];
  ASSERT_EQ(edits.size(), 2);
  EXPECT_EQ(edits[0]["range"]["start"]["character"], 8);
  EXPECT_EQ(edits[1]["range"], range);
  EXPECT_EQ(edits[1]["newText"], "SIZE");
}

// Runs tests for textDocument/rangeFormatting requests
TEST_F(VerilogLanguageServerSymbolTableTest,
       PrepareRenameReturnsRangeOfEditableSymbol) {
  // Create sample file and make sure diagnostics do not have errors
  std::string file_uri = PathToLSPUri(std::string_view(root_dir + "/fmt.sv"));
  verible::lsp::PrepareRenameParams params;
  params.position.line = 2;
  params.position.character = 1;
  params.textDocument.uri = file_uri;

  const std::string mini_module =
      DidOpenRequest(file_uri,
                     "module fmt();\nfunction automatic "
                     "bar();\nbar();\nbar();\nendfunction;\nendmodule\n");
  ASSERT_OK(SendRequest(mini_module));

  const json diagnostics = json::parse(GetResponse());
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics["params"]["uri"], file_uri)
      << "Diagnostics for invalid file";

  EXPECT_EQ(diagnostics["params"]["diagnostics"].size(), 0)
      << "The test file has errors";
  ASSERT_OK(SendRequest(PrepareRenameRequest(params)));

  const json response = json::parse(GetResponse());
  EXPECT_EQ(response["result"]["start"]["line"], 2)
      << "Invalid result for id:  ";
  EXPECT_EQ(response["result"]["start"]["character"], 0)
      << "Invalid result for id:  ";
  EXPECT_EQ(response["result"]["end"]["line"], 2) << "Invalid result for id:  ";
  EXPECT_EQ(response["result"]["end"]["character"], 3)
      << "Invalid result for id:  ";
}

TEST_F(VerilogLanguageServerSymbolTableTest, PrepareRenameReturnsNull) {
  // Create sample file and make sure diagnostics do not have errors
  std::string file_uri = PathToLSPUri(std::string_view(root_dir + "/fmt.sv"));
  verible::lsp::PrepareRenameParams params;
  params.position.line = 1;
  params.position.character = 1;
  params.textDocument.uri = file_uri;

  const std::string mini_module =
      DidOpenRequest(file_uri,
                     "module fmt();\nfunction automatic "
                     "bar();\nbar();\nbar();\nendfunction;\nendmodule\n");
  ASSERT_OK(SendRequest(mini_module));

  const json diagnostics = json::parse(GetResponse());
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics["params"]["uri"], file_uri)
      << "Diagnostics for invalid file";

  EXPECT_EQ(diagnostics["params"]["diagnostics"].size(), 0)
      << "The test file has errors";
  ASSERT_OK(SendRequest(PrepareRenameRequest(params)));

  const json response = json::parse(GetResponse());
  EXPECT_EQ(response["result"], nullptr) << "Invalid result for id:  ";
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameNamedBlockAfterChange) {
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const verible::file::testing::ScopedTestFile list(root_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string source = "module m;\ninitial begin : work end : work\n";
  const verible::file::testing::ScopedTestFile file(
      root_dir, source + "endmodule\n", "m.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source + "endmodule\n")));
  GetResponse();
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {1, 27};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  const auto range = json::parse(GetResponse())["result"];
  EXPECT_EQ(range["start"]["character"], 27);
  EXPECT_EQ(range["end"]["character"], 31);
  const json change = {
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didChange"},
      {"params",
       {{"textDocument", {{"uri", uri}}},
        {"contentChanges",
         json::array(
             {{{"text", source + "initial disable work; endmodule\n"}}})}}},
  };
  ASSERT_OK(SendRequest(change.dump()));
  GetResponse();
  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.position = prepare.position;
  rename.newName = "job";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto result = json::parse(GetResponse());
  ASSERT_TRUE(result.contains("result")) << result;
  const auto edits = result["result"]["changes"][uri];
  ASSERT_EQ(edits.size(), 3);
  EXPECT_EQ(edits[2]["range"]["start"]["line"], 2);
  EXPECT_EQ(edits[2]["range"]["start"]["character"], 16);
  EXPECT_EQ(edits[2]["newText"], "job");
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameRechecksEditedBuffer) {
  const auto init = json::parse(GetInitializeResponse());
  EXPECT_EQ(init["result"]["capabilities"]["renameProvider"]["prepareProvider"],
            true);
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(
      uri, "module m; initial begin\nint x; x++; end endmodule\n")));
  CheckNoSyntaxErrors(GetResponse());
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {1, 4};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  EXPECT_EQ(json::parse(GetResponse())["result"]["end"]["character"], 5);

  const json change = {
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didChange"},
      {"params",
       {{"textDocument", {{"uri", uri}}},
        {"contentChanges", json::array({{{"text",
                                          "module m; initial begin\nint x, y; "
                                          "y = x + x; end endmodule\n"}}})}}},
  };
  ASSERT_OK(SendRequest(change.dump()));
  CheckNoSyntaxErrors(GetResponse());
  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.position = prepare.position;
  for (const auto *name : {"y", "module"}) {
    rename.newName = name;
    ASSERT_OK(SendRequest(RenameRequest(rename)));
    const auto error = json::parse(GetResponse());
    EXPECT_FALSE(error.contains("result"));
    EXPECT_EQ(error["error"]["code"], -32803);
    EXPECT_FALSE(error["error"]["message"].get<std::string>().empty());
  }
  rename.newName = "counter";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  EXPECT_EQ(json::parse(GetResponse())["result"]["changes"][uri].size(), 3);
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameClassMethodFromCaller) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(root_dir, "m.sv\nc.sv\n", "verible.filelist");
  const ScopedTestFile definitions(root_dir,
                                   "class C; extern task send(); endclass\n"
                                   "task C::send(); endtask : send\n",
                                   "c.sv");
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const std::string source = "module m; C obj; initial obj.send(); endmodule\n";
  const ScopedTestFile caller(root_dir, source, "m.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  CheckNoSyntaxErrors(GetResponse());
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {0, 29};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  const auto range = json::parse(GetResponse())["result"];
  EXPECT_EQ(range["start"]["character"], 29);
  EXPECT_EQ(range["end"]["character"], 33);
  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.position = prepare.position;
  rename.newName = "write";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto changes = json::parse(GetResponse())["result"]["changes"];
  ASSERT_EQ(changes.size(), 2) << changes;
  EXPECT_EQ(changes.at(PathToLSPUri(definitions.filename())).size(), 3);
  ASSERT_EQ(changes.at(uri).size(), 1);
  EXPECT_EQ(changes.at(uri)[0]["range"], range);
  EXPECT_EQ(changes.at(uri)[0]["newText"], "write");
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameFromNamedCall) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(root_dir, "m.sv\np.sv\n", "verible.filelist");
  const ScopedTestFile package(root_dir,
                               "package p; function int f(int count); return "
                               "count; endfunction endpackage\n",
                               "p.sv");
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const std::string source =
      "module m; int count;\nint y = p::f(.count(count)); endmodule\n";
  const ScopedTestFile caller(root_dir, source, "m.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  CheckNoSyntaxErrors(GetResponse());
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {1, 14};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  EXPECT_EQ(json::parse(GetResponse())["result"]["start"]["character"], 14);
  const json change = {
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didChange"},
      {"params",
       {{"textDocument", {{"uri", uri}}},
        {"contentChanges",
         json::array({{{"text",
                        "module m; int count;\nint y = p::f(.count(count)) + "
                        "p::f(.count(0)); endmodule\n"}}})}}}};
  ASSERT_OK(SendRequest(change.dump()));
  CheckNoSyntaxErrors(GetResponse());
  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.position = prepare.position;
  rename.newName = "size";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto changes = json::parse(GetResponse())["result"]["changes"];
  ASSERT_EQ(changes.size(), 2) << changes;
  EXPECT_EQ(changes.at(PathToLSPUri(package.filename())).size(), 2);
  ASSERT_EQ(changes.at(uri).size(), 2);
  EXPECT_EQ(changes.at(uri)[0]["range"]["start"]["character"], 14);
  EXPECT_EQ(changes.at(uri)[1]["range"]["start"]["character"], 36);
  EXPECT_EQ(changes.at(uri)[1]["newText"], "size");
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameParameterOverride) {
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const verible::file::testing::ScopedTestFile list(root_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string source =
      "module m #(parameter W=1); endmodule\n"
      "module a; localparam W=2;\n"
      "m #(.W(W)) u(); endmodule\n";
  const verible::file::testing::ScopedTestFile file(root_dir, source, "m.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.newName = "width";
  for (int column : {7, 5}) {
    prepare.position = {2, column};
    ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
    const auto range = json::parse(GetResponse())["result"];
    EXPECT_EQ(range["start"]["character"], column);
    EXPECT_EQ(range["end"]["character"], column + 1);
    rename.position = prepare.position;
    ASSERT_OK(SendRequest(RenameRequest(rename)));
    const auto edits = json::parse(GetResponse())["result"]["changes"][uri];
    ASSERT_EQ(edits.size(), 2);
    EXPECT_EQ(edits[0]["range"]["start"]["line"], column == 5 ? 0 : 1);
    EXPECT_EQ(edits[1]["range"], range);
    EXPECT_EQ(edits[1]["newText"], "width");
  }
  const json change = {
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didChange"},
      {"params",
       {{"textDocument", {{"uri", uri}}},
        {"contentChanges",
         json::array({{{"text", source + "module b; missing #(.W(1)) v(); "
                                         "endmodule\n"}}})}}},
  };
  ASSERT_OK(SendRequest(change.dump()));
  GetResponse();
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  EXPECT_TRUE(json::parse(GetResponse()).contains("error"));
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  EXPECT_TRUE(json::parse(GetResponse())["result"].is_null());
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameModuleFromInstanceType) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(root_dir, "m.sv\nchild.sv\n", "verible.filelist");
  const ScopedTestFile child(root_dir, "module fifo; endmodule : fifo\n",
                             "child.sv");
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const std::string source = "module top; fifo a(), b(); endmodule\n";
  const ScopedTestFile file(root_dir, source, "m.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {0, 13};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  const auto range = json::parse(GetResponse())["result"];
  EXPECT_EQ(range["start"]["character"], 12);
  EXPECT_EQ(range["end"]["character"], 16);

  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.position = prepare.position;
  rename.newName = "queue_unit";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto changes = json::parse(GetResponse())["result"]["changes"];
  ASSERT_EQ(changes.size(), 2);
  ASSERT_EQ(changes.at(uri).size(), 1);
  EXPECT_EQ(changes.at(uri)[0]["range"], range);
  EXPECT_EQ(changes.at(uri)[0]["newText"], "queue_unit");
  EXPECT_EQ(changes.at(PathToLSPUri(child.filename())).size(), 2);

  // A second declaration appeared after prepare. No partial edits are safe.
  ASSERT_OK(verible::file::SetContents(
      child.filename(), "module fifo; endmodule\nmodule fifo; endmodule\n"));
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto response = json::parse(GetResponse());
  EXPECT_FALSE(response.contains("result"));
  EXPECT_TRUE(response.contains("error"));
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameInterfaceViewAfterChange) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(root_dir, "bus.sv\nclient.sv\n",
                            "verible.filelist");
  const ScopedTestFile bus(root_dir, R"(interface bus_if;
  logic data;
  modport master(input data), slave(output data);
endinterface : bus_if
)",
                           "bus.sv");
  const auto bus_uri = PathToLSPUri(bus.filename());
  const auto uri = PathToLSPUri(root_dir + "/client.sv");
  const std::string source =
      "module client(bus_if.master bus);\n"
      "  virtual interface bus_if.master view;\n"
      "  wire x = view.data;\n"
      "endmodule\n";
  const ScopedTestFile client(root_dir, source, "client.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  CheckNoSyntaxErrors(GetResponse());
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {0, 22};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  const auto range = json::parse(GetResponse())["result"];
  EXPECT_EQ(range["start"]["character"], 21);
  EXPECT_EQ(range["end"]["character"], 27);

  verible::lsp::RenameParams params;
  params.textDocument.uri = uri;
  params.position = prepare.position;
  params.newName = "slave";
  ASSERT_OK(SendRequest(RenameRequest(params)));
  EXPECT_EQ(json::parse(GetResponse())["error"]["code"], -32803);
  params.newName = "reader";
  ASSERT_OK(SendRequest(RenameRequest(params)));
  const auto changes = json::parse(GetResponse())["result"]["changes"];
  ASSERT_EQ(changes.size(), 2u);
  ASSERT_EQ(changes[uri].size(), 2u);
  ASSERT_EQ(changes[bus_uri].size(), 1u);
  EXPECT_EQ(changes[bus_uri][0]["newText"], "reader");
  EXPECT_EQ(changes[bus_uri][0]["range"]["start"]["line"], 2);
  EXPECT_EQ(changes[uri][1]["range"]["start"]["character"], 27);

  const json change = {
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didChange"},
      {"params",
       {{"textDocument", {{"uri", uri}}},
        {"contentChanges",
         json::array({{{"text",
                        "module client(bus_if.master bus);\n"
                        "  virtual interface bus_if.master view;\n"
                        "  wire x = view.hidden;\n"
                        "endmodule\n"}}})}}},
  };
  ASSERT_OK(SendRequest(change.dump()));
  GetResponse();
  ASSERT_OK(SendRequest(RenameRequest(params)));
  const auto result = json::parse(GetResponse());
  EXPECT_EQ(result["error"]["code"], -32803);
  EXPECT_FALSE(result.contains("result"));
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameWithUnrelatedInstance) {
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const verible::file::testing::ScopedTestFile list(root_dir, "m.sv\ncore.sv\n",
                                                    "verible.filelist");
  const verible::file::testing::ScopedTestFile core(
      root_dir, "module core; missing u(.*); endmodule\n", "core.sv");
  const std::string source =
      "module test;\nlogic core_halted;\nassign core_halted = 1;\nendmodule\n";
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {2, 8};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  EXPECT_FALSE(json::parse(GetResponse())["result"].is_null());

  verible::lsp::RenameParams params;
  params.textDocument.uri = uri;
  params.newName = "stopped";
  params.position = prepare.position;
  ASSERT_OK(SendRequest(RenameRequest(params)));
  const auto response = json::parse(GetResponse());
  ASSERT_TRUE(response.contains("result")) << response;
  const auto &changes = response["result"]["changes"];
  ASSERT_EQ(changes.size(), 1);
  ASSERT_TRUE(changes.contains(uri));
  const auto &edits = changes[uri];
  ASSERT_EQ(edits.size(), 2);
  EXPECT_EQ(edits[0]["range"]["start"]["line"], 1);
  EXPECT_EQ(edits[1]["range"]["start"]["line"], 2);
  for (const auto &edit : edits) EXPECT_EQ(edit["newText"], "stopped");
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameAggregatePatternKey) {
  const auto init = json::parse(GetInitializeResponse());
  EXPECT_EQ(init["result"]["capabilities"]["renameProvider"]["prepareProvider"],
            true);
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const verible::file::testing::ScopedTestFile list(root_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string source =
      "module m;\n"
      "typedef struct packed {logic flag;} item_t;\n"
      "item_t a = '{flag:1};\n"
      "wire x = a.flag; endmodule\n";
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {2, 13};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  const verible::lsp::Range key{{2, 13}, {2, 17}};
  EXPECT_EQ(json::parse(GetResponse())["result"], json(key));
  verible::lsp::RenameParams params;
  params.textDocument.uri = uri;
  params.position = prepare.position;
  params.newName = "valid";
  ASSERT_OK(SendRequest(RenameRequest(params)));
  const auto response = json::parse(GetResponse());
  const json expected = {{uri, std::vector<verible::lsp::TextEdit>{
                                   {{{1, 29}, {1, 33}}, "valid"},
                                   {key, "valid"},
                                   {{{3, 11}, {3, 15}}, "valid"}}}};
  ASSERT_TRUE(response.contains("result")) << response;
  EXPECT_EQ(response["result"]["changes"], expected) << response;
  const json change = {
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didChange"},
      {"params",
       {{"textDocument", {{"uri", uri}}},
        {"contentChanges",
         json::array(
             {{{"text",
                source +
                    "module bad; unknown v = '{flag:0}; endmodule\n"}}})}}}};
  ASSERT_OK(SendRequest(change.dump()));
  CheckNoSyntaxErrors(GetResponse());
  ASSERT_OK(SendRequest(RenameRequest(params)));
  const auto error = json::parse(GetResponse());
  EXPECT_FALSE(error.contains("result"));
  EXPECT_EQ(error["error"]["code"], -32803);
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameVerificationFormal) {
  using verible::file::testing::ScopedTestFile;
  const auto uri = PathToLSPUri(root_dir + "/defs.sv");
  const auto caller = PathToLSPUri(root_dir + "/client.sv");
  const ScopedTestFile list(root_dir, "defs.sv\nclient.sv\n",
                            "verible.filelist");
  const ScopedTestFile defs(root_dir, "package defs; endpackage\n", "defs.sv");
  const ScopedTestFile client(root_dir, R"(module client(input logic data);
  assert property (defs::seq(.value(data)));
endmodule
module other; logic value; endmodule
)",
                              "client.sv");
  const std::string source = R"(package defs;
  sequence seq(logic value);
    value;
  endsequence : seq
endpackage
)";
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {2, 4};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  const auto prepared = json::parse(GetResponse());
  const verible::lsp::Range use{{2, 4}, {2, 9}};
  ASSERT_EQ(prepared["result"], json(use)) << prepared;
  verible::lsp::RenameParams params;
  params.textDocument.uri = uri;
  params.position = prepare.position;
  params.newName = "sampled";
  ASSERT_OK(SendRequest(RenameRequest(params)));
  const auto response = json::parse(GetResponse());
  ASSERT_TRUE(response.contains("result")) << response;
  const json expected = {
      {uri, std::vector<verible::lsp::TextEdit>{{{{1, 21}, {1, 26}}, "sampled"},
                                                {use, "sampled"}}},
      {caller,
       std::vector<verible::lsp::TextEdit>{{{{1, 30}, {1, 35}}, "sampled"}}}};
  EXPECT_EQ(response["result"]["changes"], expected);
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenamePortWithAmbiguousInstance) {
  const auto uri = PathToLSPUri(root_dir + "/core.sv");
  const auto top_uri = PathToLSPUri(root_dir + "/top.sv");
  const verible::file::testing::ScopedTestFile list(
      root_dir, "core.sv\ntest.sv\ntop.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile duplicate(
      root_dir, "module test(input clk); endmodule\n", "test.sv");
  const verible::file::testing::ScopedTestFile core(
      root_dir, "module core; endmodule\n", "core.sv");
  const std::string source =
      "module core(input en);\n"
      "wire active = en; endmodule\n"
      "module test(input clk); endmodule\n";
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  for (const auto *connection : {".clk(w)", ".*"}) {
    SCOPED_TRACE(connection);
    const verible::file::testing::ScopedTestFile top(
        root_dir,
        std::string("module top; wire w;\ncore c(.en(w));\ntest u(") +
            connection + ");\nendmodule\n",
        "top.sv");
    verible::lsp::PrepareRenameParams prepare;
    prepare.textDocument.uri = uri;
    prepare.position = {0, 18};
    ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
    const auto prepared = json::parse(GetResponse());
    const verible::lsp::Range declaration{{0, 18}, {0, 20}};
    ASSERT_EQ(prepared["result"], json(declaration)) << prepared;
    verible::lsp::RenameParams params;
    params.textDocument.uri = uri;
    params.position = prepare.position;
    params.newName = "enable";
    ASSERT_OK(SendRequest(RenameRequest(params)));
    const auto response = json::parse(GetResponse());
    ASSERT_TRUE(response.contains("result")) << response;
    const auto &changes = response["result"]["changes"];
    const json expected = {
        {uri,
         std::vector<verible::lsp::TextEdit>{{declaration, "enable"},
                                             {{{1, 14}, {1, 16}}, "enable"}}},
        {top_uri,
         std::vector<verible::lsp::TextEdit>{{{{1, 8}, {1, 10}}, "enable"}}}};
    EXPECT_EQ(changes, expected);
  }
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenamePortConnections) {
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  const verible::file::testing::ScopedTestFile list(root_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string source =
      "module child(input data);\n"
      "wire x = data; endmodule\n"
      "module parent; logic data;\n"
      "child a(.data(data));\n"
      "child b(.data);\n"
      "child c(.data());\n"
      "child d(data);\n"
      "child e(/*keep*/ .*);\n"
      "endmodule\n";
  const verible::file::testing::ScopedTestFile file(root_dir, source, "m.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  for (bool enabled : {false, true}) {
    const json config = {
        {"jsonrpc", "2.0"},
        {"method", "workspace/didChangeConfiguration"},
        {"params",
         {{"settings",
           {{"verible", {{"instantiationChecks", {{"enabled", enabled}}}}}}}}}};
    ASSERT_OK(SendRequest(config.dump()));
    GetResponse();
    verible::lsp::PrepareRenameParams prepare;
    prepare.textDocument.uri = uri;
    prepare.position = {4, 9};
    ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
    EXPECT_TRUE(json::parse(GetResponse())["result"].is_null());
    verible::lsp::RenameParams params;
    params.textDocument.uri = uri;
    params.newName = "payload";
    params.position = prepare.position;
    ASSERT_OK(SendRequest(RenameRequest(params)));
    EXPECT_TRUE(json::parse(GetResponse()).contains("error"));

    for (bool formal : {false, true}) {
      params.newName = formal ? "data_i" : "payload";
      const std::vector<verible::lsp::Position> positions =
          formal
              ? std::vector<verible::lsp::Position>{{0, 19},
                                                    {1, 9},
                                                    {3, 9},
                                                    {5, 9}}
              : std::vector<verible::lsp::Position>{{2, 21}, {3, 14}, {6, 8}};
      for (const auto &position : positions) {
        params.position = position;
        ASSERT_OK(SendRequest(RenameRequest(params)));
        const auto response = json::parse(GetResponse());
        ASSERT_TRUE(response.contains("result")) << response;
        const auto changes = response["result"]["changes"];
        ASSERT_EQ(changes.size(), 1);
        const auto edits =
            changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
        std::string result = source;
        size_t limit = source.size();
        for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
          const auto &range = it->range;
          ASSERT_EQ(range.start.line, range.end.line);
          size_t offset = 0;
          for (int line = 0; line < range.start.line; ++line)
            offset = source.find('\n', offset) + 1;
          ASSERT_LE(offset + range.end.character, limit);
          limit = offset + range.start.character;
          result.replace(limit, range.end.character - range.start.character,
                         it->newText);
        }
        EXPECT_EQ(
            result,
            formal ? "module child(input data_i);\nwire x = data_i; endmodule\n"
                     "module parent; logic data;\nchild a(.data_i(data));\n"
                     "child b(.data_i(data));\nchild c(.data_i());\nchild "
                     "d(data);\n"
                     "child e(/*keep*/ .data_i(data), .*);\nendmodule\n"
                   : "module child(input data);\nwire x = data; endmodule\n"
                     "module parent; logic payload;\nchild a(.data(payload));\n"
                     "child b(.data(payload));\nchild c(.data());\nchild "
                     "d(payload);\n"
                     "child e(/*keep*/ .data(payload), .*);\nendmodule\n");
      }
    }
  }
}

TEST_F(VerilogLanguageServerSymbolTableTest, RejectsEscapedLocalUse) {
  const auto uri = PathToLSPUri(root_dir + "/m.sv");
  ASSERT_OK(SendRequest(DidOpenRequest(
      uri, "module m; initial begin\nint abc; \\abc  = 1; end endmodule\n")));
  CheckNoSyntaxErrors(GetResponse());
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {1, 4};
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  EXPECT_TRUE(json::parse(GetResponse())["result"].is_null());

  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.position = prepare.position;
  rename.newName = "renamed";
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto response = json::parse(GetResponse());
  EXPECT_FALSE(response.contains("result"));
  EXPECT_EQ(response["error"]["code"], -32803);
}

TEST_F(VerilogLanguageServerSymbolTableTest, ReparseRenamedWildcardInput) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(root_dir, "child.sv\ntop.sv\n", "verible.filelist");
  const ScopedTestFile child(root_dir, "module child; endmodule\n", "child.sv");
  std::string updated =
      "module top;\n"
      "localparam logic foo = 1;\n"
      "child u(.*);\n"
      "endmodule\n"
      "module sibling; logic foo; endmodule\n";
  const ScopedTestFile caller(root_dir, updated, "top.sv");
  const auto child_uri = PathToLSPUri(child.filename());
  const auto caller_uri = PathToLSPUri(caller.filename());
  const json config = {
      {"jsonrpc", "2.0"},
      {"method", "workspace/didChangeConfiguration"},
      {"params",
       {{"settings",
         {{"verible", {{"instantiationChecks", {{"enabled", true}}}}}}}}}};
  ASSERT_OK(SendRequest(config.dump()));
  GetResponse();
  ASSERT_OK(SendRequest(DidOpenRequest(
      child_uri, "module child(input logic foo);\nwire q = foo; endmodule\n")));
  GetResponse();
  verible::lsp::RenameParams params;
  params.textDocument.uri = child_uri;
  params.position = {0, 25};
  params.newName = "bar";
  ASSERT_OK(SendRequest(RenameRequest(params)));
  const auto response = json::parse(GetResponse());
  ASSERT_TRUE(response.contains("result")) << response;
  const auto &changes = response["result"]["changes"];
  ASSERT_EQ(changes.size(), 2);
  const auto edits =
      changes.at(caller_uri).get<std::vector<verible::lsp::TextEdit>>();
  ASSERT_EQ(edits.size(), 1);
  const auto &edit = edits.front();
  EXPECT_EQ(edit.range.start.line, 2);
  const auto offset = updated.find("child u(") + edit.range.start.character;
  updated.replace(offset, edit.range.end.character - edit.range.start.character,
                  edit.newText);
  EXPECT_EQ(updated,
            "module top;\nlocalparam logic foo = 1;\n"
            "child u(.bar(foo), .*);\nendmodule\n"
            "module sibling; logic foo; endmodule\n");
  ASSERT_OK(verible::file::SetContents(caller.filename(), updated));
  json content = json::array();
  for (const auto &change : changes.at(child_uri)) {
    content.insert(content.begin(), json{{"range", change["range"]},
                                         {"text", change["newText"]}});
  }
  const json notification = {
      {"jsonrpc", "2.0"},
      {"method", "textDocument/didChange"},
      {"params",
       {{"textDocument", {{"uri", child_uri}}}, {"contentChanges", content}}}};
  ASSERT_OK(SendRequest(notification.dump()));
  GetResponse();
  ASSERT_OK(SendRequest(DidOpenRequest(caller_uri, updated)));
  GetResponse();
  for (const auto &uri : {child_uri, caller_uri}) {
    const json diagnostics = {{"jsonrpc", "2.0"},
                              {"id", 2},
                              {"method", "textDocument/diagnostic"},
                              {"params", {{"textDocument", {{"uri", uri}}}}}};
    ASSERT_OK(SendRequest(diagnostics.dump()));
    const auto result = json::parse(GetResponse());
    for (const auto &item : result["result"]["items"]) {
      EXPECT_NE(item["source"], "verible-instantiation") << item;
      EXPECT_NE(item["severity"], 1) << item;
    }
  }
  ASSERT_OK(SendRequest(DefinitionRequest(caller_uri, 3, 2, 10)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 3,
                                          {0, 25}, {0, 28}, child_uri);
  ASSERT_OK(SendRequest(DefinitionRequest(caller_uri, 4, 2, 14)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 4,
                                          {1, 17}, {1, 20}, caller_uri);
  ASSERT_OK(SendRequest(DefinitionRequest(child_uri, 5, 1, 9)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 5,
                                          {0, 25}, {0, 28}, child_uri);
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameTestSymbolSingleFile) {
  // Create sample file and make sure diagnostics do not have errors
  std::string file_uri =
      PathToLSPUri(std::string_view(root_dir + "/rename.sv"));
  verible::lsp::RenameParams params;
  params.position.line = 2;
  params.position.character = 1;
  params.textDocument.uri = file_uri;
  params.newName = "foo";

  std::string_view filelist_content = "rename.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_foo(
      root_dir,
      "module rename();\nfunction automatic "
      "bar();\nbar();\nbar();\nendfunction;\nendmodule\n",
      "rename.sv");

  const std::string mini_module =
      DidOpenRequest(file_uri,
                     "module rename();\nfunction automatic "
                     "bar();\nbar();\nbar();\nendfunction;\nendmodule\n");

  ASSERT_OK(SendRequest(mini_module));

  const json diagnostics = json::parse(GetResponse());
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";

  EXPECT_EQ(diagnostics["params"]["uri"],
            PathToLSPUri(verible::lsp::LSPUriToPath(file_uri)))
      << "Diagnostics for invalid file";
  EXPECT_EQ(diagnostics["params"]["diagnostics"].size(), 0)
      << "The test file has errors";
  std::string request = RenameRequest(params);
  ASSERT_OK(SendRequest(request));

  const json response = json::parse(GetResponse());
  EXPECT_EQ(response["result"]["changes"].size(), 1)
      << "Invalid result size for id:  ";
  EXPECT_EQ(response["result"]["changes"][file_uri].size(), 3)
      << "Invalid result size for id:  ";
}

class VerilogLanguageServerMemberCompletionTest
    : public VerilogLanguageServerSymbolTableTest,
      public testing::WithParamInterface<bool> {
 protected:
  bool SupportsCompletionSnippets() const override { return GetParam(); }
  bool SupportsRichCompletion() const override { return GetParam(); }
};

INSTANTIATE_TEST_SUITE_P(ClientCapabilities,
                         VerilogLanguageServerMemberCompletionTest,
                         testing::Bool());

TEST_P(VerilogLanguageServerMemberCompletionTest, CompleteFunctionLikeMacro) {
  constexpr std::string_view source =
      "`include \"add.svh\"\n"
      "module top;\n"
      "  int result = `A_PL;\n"
      "  int existing = `A_PL(1, 2);\n"
      "endmodule\n";
  const verible::file::testing::ScopedTestFile filelist(root_dir, "",
                                                        "verible.filelist");
  const verible::file::testing::ScopedTestFile header(
      root_dir, "`define A_PLUS_B(a, b = 10) a + b\n", "add.svh");
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "top.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
      "textDocument/completion", uri, 2, 2, 20)));
  const auto items = json::parse(GetResponse())["result"];
  ASSERT_EQ(items.size(), 1);
  EXPECT_EQ(items[0]["label"], "A_PLUS_B");
  EXPECT_EQ(items[0]["detail"], "`A_PLUS_B(a, b = 10) a + b");
  EXPECT_EQ(items[0]["kind"], static_cast<int>(CompletionItemKind::kFunction));
  EXPECT_EQ(items[0]["textEdit"]["range"]["start"]["character"], 16);
  EXPECT_EQ(items[0]["textEdit"]["newText"],
            GetParam() ? "A_PLUS_B(${1:a}, ${2:b})" : "A_PLUS_B()");
  if (GetParam()) {
    EXPECT_EQ(items[0]["insertTextFormat"], 2);
  } else {
    EXPECT_FALSE(items[0].contains("insertTextFormat"));
  }

  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
      "textDocument/completion", uri, 3, 3, 22)));
  const auto existing = json::parse(GetResponse())["result"];
  ASSERT_EQ(existing.size(), 1);
  EXPECT_EQ(existing[0]["textEdit"]["newText"], "A_PLUS_B");
  EXPECT_FALSE(existing[0].contains("insertTextFormat"));
}

TEST_F(VerilogLanguageServerSymbolTableTest, MacroSignatureHelpAndInlayHints) {
  constexpr std::string_view source = R"(`include "add.svh"
module top;
  int before = `A_PLUS_B({1, 2}, /* second */ 3);
  int partial = `A_PLUS_B(4,
    5);
`undef A_PLUS_B
  int undefined_call = `A_PLUS_B(6, 7);
`define A_PLUS_B(left, right) left + right
  int after = `A_PLUS_B(left, `A_PLUS_B(8, 9));
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(root_dir, "",
                                                        "verible.filelist");
  const verible::file::testing::ScopedTestFile header(
      root_dir, "`define A_PLUS_B(a, b = 10) a + b\n", "add.svh");
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "top.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  const auto position = [&](std::string_view value) {
    return verible::LineColumnMap(source).GetLineColAtOffset(
        source, source.find(value));
  };
  const auto signature_at = [&](std::string_view value) {
    const auto cursor = position(value);
    EXPECT_TRUE(SendRequest(TextDocumentPositionBasedRequest(
                                "textDocument/signatureHelp", uri, 2,
                                cursor.line, cursor.column))
                    .ok());
    return json::parse(GetResponse())["result"];
  };
  const auto before = signature_at("3);");
  EXPECT_EQ(before["signatures"][0]["label"], "`A_PLUS_B(a, b = 10)");
  EXPECT_EQ(before["signatures"][0]["parameters"][1]["label"], "b = 10");
  EXPECT_EQ(before["activeParameter"], 1);
  EXPECT_EQ(signature_at("5);")["activeParameter"], 1);
  EXPECT_TRUE(signature_at("6, 7").is_null());
  const auto nested = signature_at("8, 9");
  EXPECT_EQ(nested["signatures"][0]["label"], "`A_PLUS_B(left, right)");
  EXPECT_EQ(nested["activeParameter"], 0);

  const json request = {{"jsonrpc", "2.0"},
                        {"id", 3},
                        {"method", "textDocument/inlayHint"},
                        {"params",
                         {{"textDocument", {{"uri", uri}}},
                          {"range",
                           {{"start", {{"line", 0}, {"character", 0}}},
                            {"end", {{"line", 9}, {"character", 0}}}}}}}};
  ASSERT_OK(SendRequest(request.dump()));
  const auto hints = json::parse(GetResponse())["result"];
  const std::vector<std::pair<std::string_view, std::string_view>> expected = {
      {"a:", "{1, 2}"},
      {"b:", "3);"},
      {"a:", "4,"},
      {"b:", "5);"},
      {"right:", "`A_PLUS_B(8"},
      {"left:", "8, 9"},
      {"right:", "9))"}};
  ASSERT_EQ(hints.size(), expected.size()) << hints;
  for (size_t i = 0; i < expected.size(); ++i) {
    const auto &[label, actual] = expected[i];
    EXPECT_EQ(hints[i]["label"], std::string(label));
    const auto anchor = position(actual);
    EXPECT_EQ(hints[i]["position"]["line"], anchor.line);
    EXPECT_EQ(hints[i]["position"]["character"], anchor.column);
    EXPECT_EQ(hints[i]["kind"], 2);
    EXPECT_EQ(hints[i]["paddingRight"], true);
  }

  constexpr std::string_view unfinished =
      "`include \"add.svh\"\nmodule edit; int value = `A_PLUS_B(1, ";
  const auto edit_uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "edit.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(edit_uri, unfinished)));
  GetResponse();
  const auto end = verible::LineColumnMap(unfinished)
                       .GetLineColAtOffset(unfinished, unfinished.size());
  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
      "textDocument/signatureHelp", edit_uri, 4, end.line, end.column)));
  const auto help = json::parse(GetResponse())["result"];
  EXPECT_EQ(help["activeParameter"], 1);
}

TEST_P(VerilogLanguageServerMemberCompletionTest, SubroutineCallCompletion) {
  constexpr std::string_view source = R"(module probe;
  typedef logic [31:0] word_t;
  typedef logic Decode_t;
  function automatic Decode_t decode_instruction(input word_t instruction);
    return instruction[0];
  endfunction
  task \submit$raw (input int address, input int \value$raw} ); endtask
  task reset_all(); endtask
  wire decoded = decode_i;
  wire existing = decode_i(0);
  initial begin
    \submit$ ;
    reset_a;
  end
endmodule
)";
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "calls.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  const auto complete = [&](std::string_view context, std::string_view prefix,
                            std::string_view plain, std::string_view snippet) {
    const size_t start = source.find(context);
    ASSERT_NE(start, std::string_view::npos);
    const size_t offset = source.find(prefix, start);
    ASSERT_NE(offset, std::string_view::npos);
    const auto cursor = verible::LineColumnMap(source).GetLineColAtOffset(
        source, offset + prefix.size());
    ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
        "textDocument/completion", uri, 2, cursor.line, cursor.column)));
    const auto items = json::parse(GetResponse())["result"];
    ASSERT_EQ(items.size(), 1) << items;
    const auto &item = items.front();
    const bool use_snippet = SupportsCompletionSnippets() && !snippet.empty();
    EXPECT_EQ(item["textEdit"]["newText"], json(use_snippet ? snippet : plain));
    if (use_snippet) {
      EXPECT_EQ(item["insertTextFormat"],
                static_cast<int>(verible::lsp::InsertTextFormat::kSnippet));
    } else {
      EXPECT_FALSE(item.contains("insertTextFormat"));
    }
  };

  complete("wire decoded", "decode_i", "decode_instruction()",
           "decode_instruction(${1:instruction})$0");
  complete("wire existing", "decode_i", "decode_instruction", "");
  complete("initial begin", R"(\submit$)", R"(\submit$raw ())",
           R"(\\submit\$raw (${1:address}, ${2:\\value\$raw\} })$0)");
  complete("initial begin", "reset_a", "reset_all()", "");
}

TEST_P(VerilogLanguageServerMemberCompletionTest, CompletionMetadata) {
  constexpr std::string_view source = R"(package control_pkg;
  typedef enum logic [1:0] {
    // Ready to receive work.
    IDLE = 2'b00,
    RUN = 2'b01,
    DONE
  } state_t;
  typedef struct packed { logic valid; } packet_t;
  packet_t packet;
  class controller;
  endclass
  function int calculate_crc(logic [31:0] data);
    return 0;
  endfunction
endpackage
package other_pkg;
  typedef enum logic { IDLE = 1'b1 } mode_t;
endpackage
interface control_if;
endinterface
module device #(parameter DATA_WIDTH = 32)
    (input logic clk_in, output logic [31:0] data_out);
  localparam int MIN_COUNT = 0, MAX_COUNT = 255;
  logic [7:0] counter;  // Number of transfers.
  control_pkg::state_t next_state;
  control_if iface();
  task reset_device();
  endtask
endmodule
module top;
  import control_pkg::IDLE;
  device dut();
  wire x = control_pkg::IDLE + control_pkg::RUN + control_pkg::DONE
         + control_pkg::state_t + control_pkg::packet_t
         + control_pkg::packet.valid + control_pkg::controller
         + other_pkg::IDLE + IDLE + control_pkg::calculate_crc
         + dut.clk_in + dut.data_out + dut.counter + dut.next_state
         + dut.DATA_WIDTH + dut.MAX_COUNT + dut.reset_device + dut.iface;
endmodule
)";
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "metadata.sv"));
  const auto capabilities =
      json::parse(GetInitializeResponse())["result"]["capabilities"];
  const auto &provider = capabilities["completionProvider"];
  if (SupportsRichCompletion()) {
    EXPECT_EQ(provider["completionItem"]["labelDetailsSupport"], true);
  } else {
    EXPECT_FALSE(provider.contains("completionItem"));
  }
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  CheckNoSyntaxErrors(GetResponse());

  const auto check = [&](std::string_view expression, CompletionItemKind kind,
                         std::string_view label_detail,
                         std::string_view description,
                         std::string_view declaration = "",
                         std::string_view comment = "",
                         std::string_view suffix = "") {
    SCOPED_TRACE(expression);
    const auto label = expression.substr(expression.find_last_of(".: ") + 1);
    const auto start =
        source.find(expression) + expression.size() - label.size();
    // With the cursor inside the existing name, the completion must replace
    // the whole token, including the suffix to the right of the cursor.
    const verible::LineColumnMap line_map(source);
    const auto first = line_map.GetLineColAtOffset(source, start);
    const auto last = line_map.GetLineColAtOffset(source, start + label.size());
    const auto cursor =
        line_map.GetLineColAtOffset(source, start + label.size() - 1);
    ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
        "textDocument/completion", uri, 2, cursor.line, cursor.column)));
    const auto items = json::parse(GetResponse())["result"];
    const json expected_label = label;
    const auto match = std::find_if(
        items.begin(), items.end(),
        [&](const auto &item) { return item["label"] == expected_label; });
    ASSERT_NE(match, items.end()) << items;
    const auto &item = *match;
    EXPECT_EQ(item["kind"], static_cast<int>(kind));
    EXPECT_EQ(item["sortText"],
              json(absl::StrCat(expression.starts_with("import ") ? "" : "0",
                                label)));
    EXPECT_EQ(
        item["textEdit"],
        (json{{"newText", absl::StrCat(label, suffix)},
              {"range",
               {{"start", {{"line", first.line}, {"character", first.column}}},
                {"end", {{"line", last.line}, {"character", last.column}}}}}}));
    EXPECT_FALSE(item.contains("additionalTextEdits"));
    if (SupportsRichCompletion()) {
      EXPECT_EQ(item["labelDetails"].value("detail", ""), label_detail);
      EXPECT_EQ(item["labelDetails"]["description"], json(description));
      EXPECT_EQ(item["documentation"]["kind"], "markdown");
    } else {
      EXPECT_FALSE(item.contains("labelDetails"));
      EXPECT_TRUE(item["documentation"].is_string());
    }
    if (!declaration.empty()) {
      EXPECT_EQ(item["detail"], json(declaration));
    }
    const auto documentation =
        SupportsRichCompletion()
            ? item["documentation"]["value"].get<std::string>()
            : item["documentation"].get<std::string>();
    EXPECT_NE(documentation.find(item["detail"].get<std::string>()),
              std::string::npos);
    if (kind == CompletionItemKind::kEnumMember) {
      EXPECT_NE(documentation.find(description), std::string::npos);
    }
    if (!comment.empty()) {
      EXPECT_NE(documentation.find(comment), std::string::npos);
    }
  };
  check("import control_pkg", CompletionItemKind::kModule, "", "package",
        "package control_pkg;");
  check("= control_pkg::IDLE", CompletionItemKind::kEnumMember, " = 2'b00",
        "state_t", "IDLE = 2'b00", "Ready to receive work.");
  check(" + IDLE", CompletionItemKind::kEnumMember, " = 2'b00", "state_t");
  check("control_pkg::RUN", CompletionItemKind::kEnumMember, " = 2'b01",
        "state_t");
  check("control_pkg::DONE", CompletionItemKind::kEnumMember, "", "state_t",
        "DONE");
  check("other_pkg::IDLE", CompletionItemKind::kEnumMember, " = 1'b1",
        "mode_t");
  check("control_pkg::state_t", CompletionItemKind::kEnum, " enum logic [1:0]",
        "control_pkg");
  check("control_pkg::packet_t", CompletionItemKind::kStruct, " struct packed",
        "control_pkg");
  check("control_pkg::packet.valid", CompletionItemKind::kField, " logic",
        "packet_t", "logic valid;");
  check("control_pkg::controller", CompletionItemKind::kClass, "",
        "control_pkg");
  check("control_pkg::calculate_crc", CompletionItemKind::kFunction,
        "(logic [31:0] data)", "control_pkg", "", "",
        SupportsCompletionSnippets() ? "(${1:data})$0" : "()");
  check("dut.clk_in", CompletionItemKind::kProperty, " logic", "input");
  check("dut.data_out", CompletionItemKind::kProperty, " logic [31:0]",
        "output");
  check("dut.counter", CompletionItemKind::kVariable, " logic [7:0]", "local",
        "logic [7:0] counter;", "Number of transfers.");
  check("dut.next_state", CompletionItemKind::kVariable,
        " control_pkg::state_t", "local");
  check("dut.DATA_WIDTH", CompletionItemKind::kConstant, " = 32", "parameter");
  check("dut.MAX_COUNT", CompletionItemKind::kConstant, " = 255", "localparam");
  check("dut.reset_device", CompletionItemKind::kMethod, "()", "task", "", "",
        "()");
  check("dut.iface", CompletionItemKind::kInterface, " control_if", "device");
}

TEST_P(VerilogLanguageServerMemberCompletionTest,
       MemberCompletionAndDefinition) {
  constexpr std::string_view package_source = R"(package packet_pkg;
  typedef struct packed { logic ready; int length; } header_t;
  typedef header_t header_alias_t;
  typedef struct packed { header_alias_t header; } packet_t;
endpackage
package other_pkg;
  typedef struct packed { bit other; } packet_t;
endpackage
)";
  constexpr std::string_view reexport_source = R"(package public_pkg;
  import packet_pkg::header_t;
  export packet_pkg::header_t;
endpackage
)";
  constexpr std::string_view interface_source =
      R"(interface bus_if(input logic clk);
  logic valid, hidden;
  public_pkg::header_t header;
  public_pkg::header_t headers[2];
  clocking monitor_cb @(posedge clk);
    input valid;
    input sample_header = header;
  endclocking
  modport client(input valid, header, .message(header), clocking monitor_cb);
endinterface
)";
  constexpr std::string_view child_source = R"(module child #(
    parameter int ADDR_BITS = 10,
    parameter ROM_INIT_FILE = "demo.hex",
    parameter RAM_INIT_FILE = ""
)(input logic clk);
  parameter DEFAULT_FILE = ROM_INIT_FILE, BACKUP_FILE = DEFAULT_FILE;
  localparam type Word = logic;
  const int magic = 42;
  wire ready;
  bus_if link(clk);
  if (1) begin : selected
    logic enabled;
  end
  for (genvar i = 0; i < 2; ++i) begin : lane
    import public_pkg::*;
    header_t block_header[2];
    wire active;
    bus_if lane_bus(clk);
  end
  for (genvar i = 0; i < 2; ++i) begin : bank$lanes
    wire active;
  end
  clocking cb @(posedge clk);
    input ready;
  endclocking
  event monitor_ready;
  sequence monitor_seq;
    ready;
  endsequence
  property monitor_prop;
    @(posedge clk) monitor_seq;
  endproperty
  monitor_assert: assert property (monitor_prop);
  monitor_assume: assume property (monitor_prop);
  monitor_cover_prop: cover property (monitor_prop);
  monitor_cover_seq: cover sequence (monitor_seq);
  monitor_restrict: restrict property (monitor_prop);
  assert property (monitor_prop);
  monitor_immediate: assert #0 (ready);
  task start;
  endtask
  function int status();
    return 0;
  endfunction
endmodule
)";
  constexpr std::string_view header_source = R"(typedef struct packed {
  int from_header;
} included_t;
)";
  constexpr std::string_view top_source =
      R"(module top(bus_if.client bus, bus_if plain);
  import packet_pkg::*;
  import public_pkg::header_t;
  `include "fields.svh"
  logic clk;
  bus_if local_bus(clk);
  bus_if buses[2](clk);
  child u_child (.*);
  packet_t packet, packets[2];
  public_pkg::header_t qualified_header;
  header_t imported_header;
  included_t included;
  int i, j;
  wire out;
  assign out = buses[1].headers[j].ready + bus.valid + bus.header.ready
               + bus.message.length + packet.header.length + included.from_header
               + u_child.lane[1].active + u_child.lane[1].lane_bus.headers[j].length
               + u_child.lane[1].block_header[0].length;
  cover property (u_child.monitor_prop);
  cover sequence (u_child.monitor_seq);
  initial begin
    -> u_child.monitor_ready;
    $assertoff(0, u_child.monitor_assert);
    $display(bus.monitor_cb.sample_header.ready, u_child.cb.ready);
  end
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "top.sv\nz_bus.sv\nz_child.sv\nz_public.sv\nz_packet.sv\n",
      "verible.filelist");
  const verible::file::testing::ScopedTestFile package_file(
      root_dir, package_source, "z_packet.sv");
  const verible::file::testing::ScopedTestFile reexport_file(
      root_dir, reexport_source, "z_public.sv");
  const verible::file::testing::ScopedTestFile interface_file(
      root_dir, interface_source, "z_bus.sv");
  const verible::file::testing::ScopedTestFile child_file(
      root_dir, child_source, "z_child.sv");
  const verible::file::testing::ScopedTestFile header_file(
      root_dir, header_source, "fields.svh");
  const verible::file::testing::ScopedTestFile top_file(root_dir, top_source,
                                                        "top.sv");
  const std::string top_uri = PathToLSPUri(top_file.filename());
  const auto position = [](std::string_view text, size_t offset) {
    return verible::LineColumnMap(text).GetLineColAtOffset(text, offset);
  };

  const json init = json::parse(GetInitializeResponse());
  EXPECT_EQ(
      init["result"]["capabilities"]["completionProvider"]["triggerCharacters"],
      json::array({".", ":", " ", ",", "`"}));
  EXPECT_EQ(init["result"]["capabilities"]["definitionProvider"], true);

  ASSERT_OK(SendRequest(DidOpenRequest(top_uri, top_source)));
  CheckNoSyntaxErrors(GetResponse());

  const auto check_definition =
      [&](std::string_view receiver, std::string_view member,
          std::string_view declaration, std::string_view declaration_prefix,
          const verible::file::testing::ScopedTestFile &file) {
        SCOPED_TRACE(absl::StrCat(receiver, member));
        const auto use = top_source.find(absl::StrCat(receiver, member));
        const auto definition =
            declaration.find(absl::StrCat(declaration_prefix, member));
        ASSERT_NE(use, std::string_view::npos);
        ASSERT_NE(definition, std::string_view::npos);
        const auto cursor = position(top_source, use + receiver.size());
        const auto start = definition + declaration_prefix.size();
        ASSERT_OK(SendRequest(
            DefinitionRequest(top_uri, 2, cursor.line, cursor.column)));
        CheckDefinitionResponseSingleDefinition(
            json::parse(GetResponse()), 2, position(declaration, start),
            position(declaration, start + member.size()),
            PathToLSPUri(file.filename()));
      };
  check_definition("buses[1].", "headers", interface_source,
                   "public_pkg::header_t ", interface_file);
  check_definition("buses[1].headers[j].", "ready", package_source, "logic ",
                   package_file);
  check_definition("bus.", "valid", interface_source, "logic ", interface_file);
  check_definition("bus.", "header", interface_source, "public_pkg::header_t ",
                   interface_file);
  check_definition("bus.header.", "ready", package_source, "logic ",
                   package_file);
  check_definition("bus.", "message", interface_source, ".", interface_file);
  check_definition("bus.message.", "length", package_source, "int ",
                   package_file);
  check_definition("packet.", "header", package_source, "header_alias_t ",
                   package_file);
  check_definition("packet.header.", "length", package_source, "int ",
                   package_file);
  check_definition("included.", "from_header", header_source, "int ",
                   header_file);
  check_definition("u_child.lane[1].", "active", child_source, "wire ",
                   child_file);
  check_definition("u_child.lane[1].lane_bus.headers[j].", "length",
                   package_source, "int ", package_file);
  check_definition("u_child.lane[1].block_header[0].", "length", package_source,
                   "int ", package_file);
  check_definition("\n  public_pkg::", "header_t", package_source, "} ",
                   package_file);
  check_definition("u_child.cb.", "ready", child_source, "wire ", child_file);
  check_definition("u_child.", "monitor_ready", child_source, "event ",
                   child_file);
  check_definition("u_child.", "monitor_assert", child_source, "", child_file);
  check_definition("u_child.", "monitor_prop", child_source, "property ",
                   child_file);
  check_definition("u_child.", "monitor_seq", child_source, "sequence ",
                   child_file);
  check_definition("bus.monitor_cb.", "sample_header", interface_source,
                   "input ", interface_file);
  check_definition("bus.monitor_cb.sample_header.", "ready", package_source,
                   "logic ", package_file);

  const std::string child_uri = PathToLSPUri(child_file.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(child_uri, child_source)));
  CheckNoSyntaxErrors(GetResponse());
  const auto check_references = [&](std::string_view name,
                                    std::string_view declaration_prefix) {
    SCOPED_TRACE(name);
    const auto declaration =
        child_source.find(absl::StrCat(declaration_prefix, name));
    const auto use = top_source.find(absl::StrCat(".", name));
    ASSERT_NE(declaration, std::string_view::npos);
    ASSERT_NE(use, std::string_view::npos);
    const auto cursor =
        position(child_source, declaration + declaration_prefix.size());
    ASSERT_OK(SendRequest(
        ReferencesRequest(child_uri, 4, cursor.line, cursor.column)));
    CheckReferenceResults(
        json::parse(GetResponse())["result"],
        json::array({ReferenceEntry(position(top_source, use + 1),
                                    position(top_source, use + 1 + name.size()),
                                    top_uri)}));
  };
  check_references("active", "wire ");
  check_references("monitor_ready", "event ");
  check_references("monitor_assert", "");

  const std::string interface_uri = PathToLSPUri(interface_file.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(interface_uri, interface_source)));
  CheckNoSyntaxErrors(GetResponse());
  constexpr std::string_view alias = "sample_header";
  const auto alias_declaration = interface_source.find(alias);
  const auto alias_use = top_source.find(alias);
  ASSERT_NE(alias_declaration, std::string_view::npos);
  ASSERT_NE(alias_use, std::string_view::npos);
  const auto alias_position = position(interface_source, alias_declaration);
  ASSERT_OK(SendRequest(ReferencesRequest(interface_uri, 4, alias_position.line,
                                          alias_position.column)));
  CheckReferenceResults(
      json::parse(GetResponse())["result"],
      json::array({ReferenceEntry(
          position(top_source, alias_use),
          position(top_source, alias_use + alias.size()), top_uri)}));

  const auto change = [&](const std::string &uri, std::string_view source) {
    const json notification = {
        {"jsonrpc", "2.0"},
        {"method", "textDocument/didChange"},
        {"params",
         {{"textDocument", {{"uri", uri}}},
          {"contentChanges", json::array({{{"text", source}}})}}}};
    ASSERT_OK(SendRequest(notification.dump()));
    GetResponse();
  };
  const auto check_completion = [&](std::string_view expression,
                                    size_t cursor_in_expression,
                                    size_t start_in_expression,
                                    size_t end_in_expression, int trigger,
                                    std::vector<std::string_view> labels,
                                    std::string_view line_prefix =
                                        "assign out = ",
                                    std::string_view suffix = "\nendmodule\n") {
    SCOPED_TRACE(expression);
    std::string source(top_source.substr(0, top_source.find("assign out = ")));
    source.append(line_prefix);
    const auto start = source.size();
    source.append(expression);
    source.append(suffix);
    change(top_uri, source);
    const auto cursor = position(source, start + cursor_in_expression);
    json request = json::parse(TextDocumentPositionBasedRequest(
        "textDocument/completion", top_uri, 3, cursor.line, cursor.column));
    request["params"]["context"] = {{"triggerKind", trigger}};
    if (trigger == 2) request["params"]["context"]["triggerCharacter"] = ".";
    ASSERT_OK(SendRequest(request.dump()));
    const auto response = json::parse(GetResponse());
    ASSERT_TRUE(response.contains("result")) << response;
    const auto &result = response["result"];
    ASSERT_TRUE(result.is_array()) << result;
    ASSERT_EQ(result.size(), labels.size()) << result;
    const auto edit_start = position(source, start + start_in_expression);
    const auto edit_end = position(source, start + end_in_expression);
    for (size_t i = 0; i < labels.size(); ++i) {
      const bool indexed_scope =
          labels[i] == "lane" || labels[i] == "bank$lanes";
      const bool append_index =
          indexed_scope &&
          !expression.substr(end_in_expression).starts_with('[');
      const bool append_call =
          (labels[i] == "start" || labels[i] == "status") &&
          !expression.substr(end_in_expression).starts_with('(');
      const bool snippet = append_index && SupportsCompletionSnippets();
      const std::string expected_label =
          absl::StrCat(labels[i], indexed_scope ? "[]" : "");
      const std::string expected_edit = absl::StrCat(
          snippet && labels[i] == "bank$lanes" ? "bank\\$lanes" : labels[i],
          snippet ? "[$1]$0" : (append_index ? "[]" : ""),
          append_call ? "()" : "");
      if (indexed_scope) {
        EXPECT_EQ(result[i]["filterText"], json(labels[i]));
      } else {
        EXPECT_FALSE(result[i].contains("filterText"));
      }
      if (snippet) {
        EXPECT_EQ(result[i]["insertTextFormat"], 2);
      } else {
        EXPECT_FALSE(result[i].contains("insertTextFormat"));
      }
      static const std::map<std::string_view, CompletionItemKind> kinds = {
          {"ADDR_BITS", CompletionItemKind::kConstant},
          {"BACKUP_FILE", CompletionItemKind::kConstant},
          {"DEFAULT_FILE", CompletionItemKind::kConstant},
          {"RAM_INIT_FILE", CompletionItemKind::kConstant},
          {"ROM_INIT_FILE", CompletionItemKind::kConstant},
          {"Word", CompletionItemKind::kTypeParameter},
          {"magic", CompletionItemKind::kConstant},
          {"cb", CompletionItemKind::kModule},
          {"lane", CompletionItemKind::kModule},
          {"bank$lanes", CompletionItemKind::kModule},
          {"link", CompletionItemKind::kInterface},
          {"client", CompletionItemKind::kInterface},
          {"message", CompletionItemKind::kField},
          {"monitor_assert", CompletionItemKind::kReference},
          {"monitor_prop", CompletionItemKind::kProperty},
          {"monitor_ready", CompletionItemKind::kEvent},
          {"monitor_seq", CompletionItemKind::kReference},
          {"monitor_cb", CompletionItemKind::kModule},
          {"sample_header", CompletionItemKind::kField},
          {"selected", CompletionItemKind::kModule},
          {"start", CompletionItemKind::kMethod},
          {"status", CompletionItemKind::kFunction},
          {"active", CompletionItemKind::kVariable},
          {"length", CompletionItemKind::kField},
      };
      ASSERT_TRUE(result[i]["kind"].is_number_integer()) << result[i];
      if (const auto kind = kinds.find(labels[i]); kind != kinds.end()) {
        EXPECT_EQ(result[i]["kind"], static_cast<int>(kind->second))
            << labels[i];
      }
      EXPECT_EQ(result[i]["label"], expected_label);
      EXPECT_EQ(result[i]["textEdit"]["newText"], expected_edit);
      EXPECT_EQ(
          result[i]["textEdit"]["range"],
          (json{{"start",
                 {{"line", edit_start.line}, {"character", edit_start.column}}},
                {"end",
                 {{"line", edit_end.line}, {"character", edit_end.column}}}}));
    }
  };

  const std::vector<std::string_view> client_members = {"header", "message",
                                                        "monitor_cb", "valid"};
  const std::vector<std::string_view> interface_members = {
      "client", "clk", "header", "headers", "hidden", "monitor_cb", "valid"};
  check_completion("bus.;", 4, 4, 4, 2, client_members);
  check_completion("bus.;", 4, 4, 4, 1, client_members);
  check_completion("bus.va;", 6, 4, 6, 1, {"valid"});
  check_completion("bus.", 4, 4, 4, 2, client_members);
  check_completion("bus.va", 6, 4, 6, 1, {"valid"});
  check_completion("bus.valid;", 6, 4, 9, 1, {"valid"});
  // Preserve comments between the dot and the member being edited.
  check_completion("bus./* keep */valid;", 16, 14, 19, 1, {"valid"});
  check_completion("bus./* keep */;", 14, 14, 14, 1, client_members);
  check_completion("bus./* keep */;", 10, 10, 10, 1, {});
  check_completion("bus. // note", 12, 12, 12, 1, {});
  constexpr std::string_view windows_expression =
      "bus\r\n      /* \xc3\xa9 */ .valid;";
  const auto member_start = windows_expression.find("valid");
  check_completion(windows_expression, member_start + 2, member_start,
                   member_start + 5, 1, {"valid"});
  check_completion("local_bus.;", 10, 10, 10, 2, interface_members);
  check_completion("plain.;", 6, 6, 6, 2, interface_members);
  check_completion("bus.header.;", 11, 11, 11, 2, {"length", "ready"});
  check_completion("bus.message.;", 12, 12, 12, 2, {"length", "ready"});
  check_completion("packet.header.;", 14, 14, 14, 2, {"length", "ready"});
  check_completion("packets[i].;", 11, 11, 11, 2, {"header"});
  check_completion("buses[1].headers[j].;", 20, 20, 20, 2, {"length", "ready"});
  check_completion("buses[1].headers[j].", 20, 20, 20, 2, {"length", "ready"},
                   "assign ");
  check_completion("qualified_header.;", 17, 17, 17, 2, {"length", "ready"});
  check_completion("imported_header.;", 16, 16, 16, 2, {"length", "ready"});
  check_completion("included.;", 9, 9, 9, 2, {"from_header"});
  const std::vector<std::string_view> child_members = {"ADDR_BITS",
                                                       "BACKUP_FILE",
                                                       "DEFAULT_FILE",
                                                       "RAM_INIT_FILE",
                                                       "ROM_INIT_FILE",
                                                       "Word",
                                                       "bank$lanes",
                                                       "cb",
                                                       "clk",
                                                       "lane",
                                                       "link",
                                                       "magic",
                                                       "monitor_assert",
                                                       "monitor_assume",
                                                       "monitor_cover_prop",
                                                       "monitor_cover_seq",
                                                       "monitor_prop",
                                                       "monitor_ready",
                                                       "monitor_restrict",
                                                       "monitor_seq",
                                                       "ready",
                                                       "selected",
                                                       "start",
                                                       "status"};
  check_completion("u_child.", 8, 8, 8, 2, child_members);
  check_completion("u_child.ROM_", 12, 8, 12, 1, {"ROM_INIT_FILE"});
  check_completion("u_child.RAM_", 12, 8, 12, 1, {"RAM_INIT_FILE"});
  check_completion("u_child.link.", 13, 13, 13, 2, interface_members,
                   "initial begin\n    $display(", ")\n  end\nendmodule\n");
  check_completion("u_child.link.va", 15, 13, 15, 1, {"valid"},
                   "initial begin\n    $display(", ")\n  end\nendmodule\n");
  check_completion("u_child.link.", 13, 13, 13, 2, interface_members,
                   "initial $display(", ");\nendmodule\n");
  check_completion("u_child.link.", 13, 13, 13, 2, interface_members,
                   "initial begin\n    $display($unsigned(", "))");
  check_completion("u_child.ROM_", 12, 8, 12, 1, {"ROM_INIT_FILE"},
                   "initial $display(", ");\nendmodule\n");
  check_completion("u_child.monitor_", 16, 8, 16, 1,
                   {"monitor_assert", "monitor_assume", "monitor_cover_prop",
                    "monitor_cover_seq", "monitor_prop", "monitor_ready",
                    "monitor_restrict", "monitor_seq"});
  check_completion("u_child.sta", 11, 8, 11, 1, {"start", "status"});
  check_completion("u_child.sta(1);", 11, 8, 11, 1, {"start", "status"});
  check_completion("u_child.selected.", 17, 17, 17, 2, {"enabled"});
  check_completion("u_child.ba;", 10, 8, 10, 1, {"bank$lanes"});
  check_completion("u_child.la[7].active;", 10, 8, 10, 1, {"lane"});
  check_completion("u_child.lane[7].", 16, 16, 16, 2,
                   {"active", "block_header", "lane_bus"}, "assign ");
  check_completion("u_child.lane[7].ac", 18, 16, 18, 1, {"active"});
  check_completion("u_child.cb.", 11, 11, 11, 2, {"ready"});
  check_completion("u_child.link.client.", 20, 20, 20, 2, client_members);
  for (const std::string_view receiver :
       {"u_child.lane[1].lane_bus.headers[j].",
        "u_child.lane[1].block_header[0]."}) {
    const auto cursor = receiver.size();
    check_completion(receiver, cursor, cursor, cursor, 2, {"length", "ready"});
  }
  check_completion("bus.monitor_cb.", 15, 15, 15, 2,
                   {"sample_header", "valid"});
  constexpr std::string_view clocking_receiver =
      "bus.monitor_cb.sample_header.";
  const auto clocking_cursor = clocking_receiver.size();
  check_completion(clocking_receiver, clocking_cursor, clocking_cursor,
                   clocking_cursor, 2, {"length", "ready"}, "initial $display(",
                   ");\nendmodule\n");
  // Edit a new line between module items, with no enclosing expression yet.
  constexpr std::string_view following_item =
      "\n  wire following;\nendmodule\n";
  check_completion("u_child.", 8, 8, 8, 2, child_members, "\t", following_item);
  check_completion("local_bus.", 10, 10, 10, 2, interface_members, "  ",
                   following_item);
  check_completion("packet.", 7, 7, 7, 2, {"header"}, "  ", following_item);
  check_completion("packets[i].header.re", 20, 18, 20, 1, {"ready"}, "  ",
                   following_item);
  check_completion("u_child.", 8, 8, 8, 2, child_members,
                   "wire completion = ", following_item);
  check_completion("packet.header.", 14, 14, 14, 2, {"length", "ready"},
                   "if (1) begin : unfinished\n    ", "");
  check_completion("local_bus.va\n    , out = 0;", 12, 10, 12, 1, {"valid"},
                   "assign ");
  check_completion("local_bus.va\n    = 0;", 12, 10, 12, 1, {"valid"},
                   "assign ");
  check_completion(".", 1, 1, 1, 2, {"clk"}, "child extra(", ");\nendmodule\n");
  check_completion("bus.", 4, 4, 4, 2, client_members, "child extra(.clk(",
                   "));\nendmodule\n");
  check_completion("bus.hidden.;", 11, 11, 11, 2, {});
  check_completion("missing.;", 8, 8, 8, 2, {});
  check_completion("i.;", 2, 2, 2, 2, {});
  check_completion("0; // bus.", 10, 10, 10, 2, {});

  const std::string header_uri = PathToLSPUri(header_file.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(header_uri, header_source)));
  GetResponse();
  change(header_uri,
         "typedef struct packed { int unsaved_field; } included_t;\n");
  check_completion("included.;", 9, 9, 9, 2, {"unsaved_field"});

  const std::string package_uri = PathToLSPUri(package_file.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(package_uri, package_source)));
  GetResponse();
  change(package_uri,
         absl::StrReplaceAll(package_source, {{"packet_t", "old_packet_t"}}));
  check_completion("packets[i].;", 11, 11, 11, 2, {});
}

TEST_F(VerilogLanguageServerSymbolTableTest,
       UnfinishedContinuousAssignmentMemberCompletion) {
  constexpr std::string_view interface_source =
      R"(interface rv32i_imem_interface;
  logic req_addr, req_ready, req_valid, rsp_data, rsp_error, rsp_valid, hidden;
  modport initiator(output req_addr, req_valid,
                    input req_ready, rsp_data, rsp_error, rsp_valid);
endinterface
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "rv32i_imem_interface.sv\nfetch.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile interface_file(
      root_dir, interface_source, "rv32i_imem_interface.sv");
  const verible::file::testing::ScopedTestFile fetch_file(
      root_dir, "module fetch; endmodule\n", "fetch.sv");
  const std::string uri = PathToLSPUri(fetch_file.filename());
  GetInitializeResponse();

  const auto position = [](int line, int column) {
    return json{{"line", line}, {"character", column}};
  };
  const auto change = [&](const json &start, const json &end,
                          std::string_view value) {
    const json edit = {{"range", {{"start", start}, {"end", end}}},
                       {"text", value}};
    const json notification = {{"jsonrpc", "2.0"},
                               {"method", "textDocument/didChange"},
                               {"params",
                                {{"textDocument", {{"uri", uri}}},
                                 {"contentChanges", json::array({edit})}}}};
    ASSERT_OK(SendRequest(notification.dump()));
    GetResponse();
  };
  const auto insert = [&](int column, std::string_view value) {
    const auto point = position(3, column);
    change(point, point, value);
  };
  const auto check_completion =
      [&](int line, int start, int end, int trigger,
          const std::vector<std::string_view> &labels) {
        SCOPED_TRACE(trigger);
        json request = json::parse(TextDocumentPositionBasedRequest(
            "textDocument/completion", uri, 2, line, end));
        request["params"]["context"] = {{"triggerKind", trigger}};
        if (trigger == 2)
          request["params"]["context"]["triggerCharacter"] = ".";
        ASSERT_OK(SendRequest(request.dump()));
        json expected = json::array();
        for (const auto label : labels) {
          expected.push_back(
              {{"label", label},
               {"kind", static_cast<int>(CompletionItemKind::kField)},
               {"sortText", absl::StrCat("0", label)},
               {"textEdit",
                {{"range",
                  {{"start", position(line, start)},
                   {"end", position(line, end)}}},
                 {"newText", label}}}});
        }
        auto result = json::parse(GetResponse())["result"];
        for (auto &item : result) {
          EXPECT_FALSE(item.contains("labelDetails"));
          item.erase("detail");
          item.erase("documentation");
        }
        EXPECT_EQ(result, expected);
      };

  ASSERT_OK(SendRequest(DidOpenRequest(uri, R"(module fetch(
    rv32i_imem_interface.initiator imem
);
    // keep this comment
    wire existing;
endmodule)")));
  GetResponse();

  const std::vector<std::string_view> members = {"req_addr",  "req_ready",
                                                 "req_valid", "rsp_data",
                                                 "rsp_error", "rsp_valid"};
  insert(4, "assign imem");
  insert(15, ".");
  check_completion(3, 16, 16, 1, members);
  check_completion(3, 16, 16, 2, members);
  insert(16, "req_a");
  check_completion(3, 16, 21, 1, {"req_addr"});

  change(position(3, 15), position(5, 9), "");
  insert(15, ".");
  check_completion(3, 16, 16, 1, members);
  check_completion(3, 16, 16, 2, members);
  insert(16, "req_a");
  check_completion(3, 16, 21, 1, {"req_addr"});
}

TEST_F(VerilogLanguageServerSymbolTableTest, PackageImportCompletion) {
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "indexed.sv\nconsumer.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile indexed(
      root_dir,
      "package alpha_pkg; endpackage\n"
      "package beta_pkg; endpackage\n"
      "package \\escaped-pkg ; endpackage\n"
      "module alpha_module; endmodule\n",
      "indexed.sv");
  const verible::file::testing::ScopedTestFile unindexed(
      root_dir, "package alpha_unindexed; endpackage\n", "unindexed.sv");
  constexpr std::string_view initial = "module consumer; endmodule\n";
  const verible::file::testing::ScopedTestFile consumer(root_dir, initial,
                                                        "consumer.sv");
  const std::string uri = PathToLSPUri(consumer.filename());
  GetInitializeResponse();
  ASSERT_OK(SendRequest(DidOpenRequest(uri, initial)));
  GetResponse();
  const std::string open_uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "open.sv"));
  ASSERT_OK(
      SendRequest(DidOpenRequest(open_uri, "package open_pkg; endpackage\n")));
  GetResponse();

  const auto check =
      [&](std::string source, const std::vector<std::string_view> &labels,
          int prefix = 0, int suffix = 0, std::string_view trigger = "") {
        SCOPED_TRACE(source);
        const auto offset = source.find('@');
        ASSERT_NE(offset, std::string::npos);
        source.erase(offset, 1);
        const auto cursor =
            verible::LineColumnMap(source).GetLineColAtOffset(source, offset);
        const json change = {
            {"jsonrpc", "2.0"},
            {"method", "textDocument/didChange"},
            {"params",
             {{"textDocument", {{"uri", uri}}},
              {"contentChanges", json::array({{{"text", source}}})}}}};
        ASSERT_OK(SendRequest(change.dump()));
        GetResponse();
        json request = json::parse(TextDocumentPositionBasedRequest(
            "textDocument/completion", uri, 2, cursor.line, cursor.column));
        if (!trigger.empty()) {
          request["params"]["context"] = {{"triggerKind", 2},
                                          {"triggerCharacter", trigger}};
        }
        ASSERT_OK(SendRequest(request.dump()));
        json expected = json::array();
        const auto position = [&](int column) {
          return json{{"line", cursor.line}, {"character", column}};
        };
        for (const auto label : labels) {
          const auto insertion =
              label.starts_with('\\') && offset + suffix == source.size()
                  ? absl::StrCat(label, " ")
                  : std::string(label);
          expected.push_back(
              {{"label", label},
               {"kind", static_cast<int>(CompletionItemKind::kModule)},
               {"sortText", label},
               {"textEdit",
                {{"range",
                  {{"start", position(cursor.column - prefix)},
                   {"end", position(cursor.column + suffix)}}},
                 {"newText", insertion}}}});
        }
        auto result = json::parse(GetResponse())["result"];
        for (auto &item : result) {
          EXPECT_FALSE(item.contains("labelDetails"));
          item.erase("detail");
          item.erase("documentation");
        }
        EXPECT_EQ(result, expected);
      };

  check("import @", {"\\escaped-pkg", "alpha_pkg", "beta_pkg", "open_pkg"}, 0,
        0, " ");
  check("module consumer; import al@BAD::*; endmodule", {"alpha_pkg"}, 2, 3);
  check("module consumer import beta_pkg::*, alpha_pkg::item,@",
        {"\\escaped-pkg", "alpha_pkg", "beta_pkg", "open_pkg"}, 0, 0, ",");
  check("import \\esc@ ::*;", {"\\escaped-pkg"}, 4);
  check("import beta_pkg::*,\n /* next */ op@", {"open_pkg"}, 2);
  check("package local_pkg; endpackage\nmodule consumer; import loc@",
        {"local_pkg"}, 3);
  check("module consumer; import missing@; endmodule", {});
  check("module consumer; import beta_pkg::@; endmodule", {});
  check("module consumer; // import @\nendmodule", {});
  check("import @\"DPI-C\" function void f();", {});
  check("module consumer; initial f(beta_pkg::item, @); endmodule", {}, 0, 0,
        " ");
}

TEST_F(VerilogLanguageServerSymbolTableTest, LexicalCompletionInUnsavedBuffer) {
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "unsaved.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, "module probe; endmodule\n")));
  GetResponse();

  int version = 1;
  const auto change = [&](std::string_view source) {
    const json notification = {
        {"jsonrpc", "2.0"},
        {"method", "textDocument/didChange"},
        {"params",
         {{"textDocument", {{"uri", uri}, {"version", ++version}}},
          {"contentChanges", json::array({{{"text", source}}})}}}};
    ASSERT_OK(SendRequest(notification.dump()));
    GetResponse();
  };
  const auto complete = [&](std::string source, std::string_view name,
                            std::string_view type, CompletionItemKind kind,
                            int prefix, int suffix = 0,
                            std::string_view definition = "",
                            std::string_view insertion_suffix = "") {
    SCOPED_TRACE(source);
    const size_t offset = source.find('@');
    ASSERT_NE(offset, std::string::npos);
    source.erase(offset, 1);
    change(source);
    auto cursor =
        verible::LineColumnMap(source).GetLineColAtOffset(source, offset);
    // The emoji in the Unicode case is one code point and two UTF-16 units.
    if (source.find("🙂") < offset) ++cursor.column;
    ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
        "textDocument/completion", uri, 2, cursor.line, cursor.column)));
    const auto items = json::parse(GetResponse())["result"];
    ASSERT_TRUE(items.is_array());
    if (name.empty()) {
      EXPECT_TRUE(items.empty()) << items.dump();
      return;
    }
    ASSERT_EQ(items.size(), 1) << items.dump();
    const auto &item = items.front();
    EXPECT_EQ(item["label"], json(name));
    EXPECT_EQ(item["kind"], static_cast<int>(kind));
    EXPECT_EQ(item["detail"], json(type));
    const json expected = {
        {"newText", absl::StrCat(name, insertion_suffix)},
        {"range",
         {{"start",
           {{"line", cursor.line}, {"character", cursor.column - prefix}}},
          {"end",
           {{"line", cursor.line}, {"character", cursor.column + suffix}}}}}};
    EXPECT_EQ(item["textEdit"], expected);
    if (definition.empty()) return;
    source.replace(offset - prefix, prefix + suffix, name);
    change(source);
    ASSERT_OK(SendRequest(
        TextDocumentPositionBasedRequest("textDocument/definition", uri, 3,
                                         cursor.line, cursor.column - prefix)));
    const auto locations = json::parse(GetResponse())["result"];
    ASSERT_EQ(locations.size(), 1) << locations.dump();
    const size_t declaration = source.find(definition);
    ASSERT_NE(declaration, std::string::npos);
    const size_t name_offset = source.find(name, declaration);
    const auto target =
        verible::LineColumnMap(source).GetLineColAtOffset(source, name_offset);
    const json target_position = {{"line", target.line},
                                  {"character", target.column}};
    EXPECT_EQ(locations.front()["uri"], uri);
    EXPECT_EQ(locations.front()["range"]["start"], target_position);
  };

  using Kind = CompletionItemKind;
  complete(
      "module probe; logic executed; logic decoded;\n"
      "always_comb begin\n"
      "  exec@\n"
      "  decoded = '0;\n"
      "end\nendmodule\n",
      "executed", "logic", Kind::kVariable, 4);
  complete(
      "module probe; logic executed; logic decoded;\n"
      "always_comb begin\n"
      "  bit executed;\n"
      "  exec@\n"
      "  decoded = '0;\n"
      "end\nendmodule\n",
      "executed", "bit", Kind::kVariable, 4);
  complete(
      "module probe(input logic executed, output logic result);\n"
      "  typedef logic exec_type;\n"
      "  always_comb begin\n"
      "    exec@\n"
      "      decoded = executed;\n"
      "    result = decoded;\n"
      "  end\nendmodule\n",
      "exec_type", "typedef logic exec_type;", Kind::kReference, 4);
  complete(
      "module probe; logic [15:0] count_total; int value;\n"
      "initial value = cou@BAD; endmodule\n",
      "count_total", "logic [15:0]", Kind::kVariable, 3, 3, "logic [15:0]");
  complete(
      "module probe; logic [31:0] count_total; int value;\n"
      "initial value = cou@\nendmodule\n",
      "count_total", "logic [31:0]", Kind::kVariable, 3);
  complete(
      "module probe; logic [15:0] count_total; int value;\n"
      "initial begin value = cou@",
      "count_total", "logic [15:0]", Kind::kVariable, 3);
  constexpr std::string_view conditional =
      "module probe; logic bob; logic alice; logic frank;\n"
      "always_comb begin\n";
  for (const std::string_view expression : {
           "bob = frank ? al@\nend\nendmodule\n",
           "bob = frank ? al@; end\nendmodule\n",
           "bob = frank ? al@",
           "bob = frank ? frank ? al@\nend\nendmodule\n",
           "bob = frank ? frank ? 0 : al@\nend\nendmodule\n",
           "bob = frank ? (frank ? 0 : 1) + al@\nend\nendmodule\n",
           "bob = frank ? al@\n  : 0;\nend\nendmodule\n",
           "bob = frank ? 0 : al@\nend\nendmodule\n",
       }) {
    complete(absl::StrCat(conditional, expression), "alice", "logic",
             Kind::kVariable, 2);
  }
  complete(
      "module probe(input logic [3:0] count_port);\n"
      "wire test_value = cou@; endmodule\n",
      "count_port", "logic [3:0]", Kind::kField, 3, 0, "input");
  complete(
      "module probe; logic [15:0] count_total; int value;\n"
      "initial begin : first\n"
      "  bit count_total; value = cou@;\n"
      "end\ninitial begin : sibling\n"
      "  int count_other;\n"
      "end\nendmodule\n",
      "count_total", "bit", Kind::kVariable, 3, 0, "bit count_total");
  complete(
      "module probe; logic [15:0] count_total; int value;\n"
      "initial begin\n"
      "  int saved = cou@;\n"
      "  bit count_total; value = saved;\n"
      "end\nendmodule\n",
      "count_total", "logic [15:0]", Kind::kVariable, 3, 0, "logic [15:0]");
  complete(
      "module probe;\n"
      "function int f(input integer count_argument);\n"
      "  return cou@;\nendfunction\n"
      "task other(input int count_sibling); endtask\nendmodule\n",
      "count_argument", "integer", Kind::kVariable, 3, 0, "input");
  complete(
      "module probe; int count_total; int value;\n"
      "initial /* 🙂 */ value = cou@BAD; endmodule\n",
      "count_total", "int", Kind::kVariable, 3, 3, "int count_total");
  complete(
      "module probe; function int f(input int count_argument);\n"
      "  return cou@",
      "count_argument", "int", Kind::kVariable, 3);
  complete(
      "module probe; int value;\n"
      "initial for (int count_loop = 0; count_loop < 4; ++count_loop)\n"
      "  value = cou@;\n"
      "initial for (int count_sibling = 0; count_sibling < 4; "
      "++count_sibling)\n"
      "  value = 0;\nendmodule\n",
      "count_loop", "int", Kind::kVariable, 3, 0, "int count_loop");
  complete("module probe; int count_total; string str = \"cou@\"; endmodule\n",
           "", "", Kind::kText, 0);
  complete("module probe; int count_total; // cou@\nendmodule\n", "", "",
           Kind::kText, 0);
  complete(
      "module probe; int \\count-long ; int value;\n"
      "initial value = \\cou@ ; endmodule\n",
      "\\count-long", "int", Kind::kVariable, 4);
  complete(
      "module probe; task reset_all(); endtask\n"
      "initial reset_a@; endmodule\n",
      "reset_all", "task reset_all();", Kind::kMethod, 7, 0, "", "()");
  complete(
      "module probe; function int calculate(input int value);\n"
      "  return value; endfunction\n"
      "wire result = calc@; endmodule\n",
      "calculate", "function int calculate(input int value);", Kind::kFunction,
      4, 0, "", "()");
  complete(
      "module probe; function int calculate(input int value);\n"
      "  return value; endfunction\n"
      "wire result = calc@BAD /* arguments follow */ (1); endmodule\n",
      "calculate", "function int calculate(input int value);", Kind::kFunction,
      4, 3);
  complete(
      "module probe; function int \\calc-value (input int value);\n"
      "  return value; endfunction\n"
      "wire result = \\calc-@ ; endmodule\n",
      "\\calc-value", "function int \\calc-value (input int value);",
      Kind::kFunction, 6, 0, "", " ()");
  complete(
      "package routines; function int calculate(input int value);\n"
      "  return value; endfunction endpackage\n"
      "module probe; import routines::calc@; endmodule\n",
      "calculate", "function int calculate(input int value);", Kind::kFunction,
      4);
  complete(
      "module probe; function int calculate(input int value);\n"
      "  return calc@ + value; endfunction endmodule\n",
      "calculate", "function int calculate(input int value);", Kind::kFunction,
      4);
  complete(
      "module device; task worker(); static int state; endtask endmodule\n"
      "module probe; device dut(); wire result = dut.wor@.state; endmodule\n",
      "worker", "task worker();", Kind::kMethod, 3);
  complete(
      "interface probe; wire count_net; int value;\n"
      "initial value = cou@; endinterface\n",
      "count_net", "wire", Kind::kVariable, 3);
}

TEST_F(VerilogLanguageServerSymbolTableTest, IndexedCompletionContexts) {
  constexpr std::string_view declarations = R"(int choice_other_unit;
package values;
  parameter int choice_value = 1;
  typedef logic [7:0] choice_type;
  class Choice #(parameter int SIZE = 1);
    static int static_visible;
    local static int static_hidden;
    static function int static_fn();
      return 0;
    endfunction
    function int static_instance_fn();
      return 0;
    endfunction
    int static_instance;
    typedef int static_type;
  endclass
endpackage
module child #(parameter int FIRST = 1, SECOND = 2)
  (input logic first_port, second_port);
  localparam int SECRET = 0;
  int second_private;
endmodule
)";
  const verible::file::testing::ScopedTestFile indexed(root_dir, declarations,
                                                       "indexed.sv");
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "indexed.sv\n", "verible.filelist");
  const auto uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "editing.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, "module editing; endmodule\n")));
  GetResponse();

  const auto check = [&](std::string source,
                         const std::vector<std::string_view> &labels,
                         std::string_view definition = "") {
    SCOPED_TRACE(source);
    const auto offset = source.find('@');
    ASSERT_NE(offset, std::string::npos);
    source.erase(offset, 1);
    const auto cursor =
        verible::LineColumnMap(source).GetLineColAtOffset(source, offset);
    const auto change = [&](std::string_view replacement) {
      const json message = {
          {"jsonrpc", "2.0"},
          {"method", "textDocument/didChange"},
          {"params",
           {{"textDocument", {{"uri", uri}}},
            {"contentChanges", json::array({{{"text", replacement}}})}}}};
      ASSERT_OK(SendRequest(message.dump()));
      GetResponse();
    };
    change(source);
    ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
        "textDocument/completion", uri, 2, cursor.line, cursor.column)));
    const auto items = json::parse(GetResponse())["result"];
    std::vector<std::string> actual;
    for (const auto &item : items)
      actual.push_back(item["label"].get<std::string>());
    EXPECT_EQ(actual, (std::vector<std::string>(labels.begin(), labels.end())));
    if (definition.empty()) return;
    ASSERT_EQ(items.size(), 1) << items.dump();
    const auto &edit = items.front()["textEdit"];
    const auto &range = edit["range"];
    const int start = range["start"]["character"];
    const int end = range["end"]["character"];
    source.replace(offset - (cursor.column - start), end - start,
                   edit["newText"].get<std::string>());
    change(source);
    ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
        "textDocument/definition", uri, 3, cursor.line, start)));
    const auto locations = json::parse(GetResponse())["result"];
    ASSERT_EQ(locations.size(), 1) << locations.dump();
    EXPECT_EQ(locations.front()["uri"], PathToLSPUri(indexed.filename()));
    const auto target =
        verible::LineColumnMap(declarations)
            .GetLineColAtOffset(declarations, declarations.find(definition));
    const json target_position = {{"line", target.line},
                                  {"character", target.column}};
    EXPECT_EQ(locations.front()["range"]["start"], target_position);
  };
  check(
      "module editing; import values::*; wire output_signal = choice_@; "
      "endmodule\n",
      {"choice_value"}, "choice_value");
  check("module editing; import values::*; choice_@ data; endmodule\n",
        {"choice_type"}, "choice_type");
  check("module editing; wire out = values::Choice::static_v@; endmodule\n",
        {"static_visible"}, "static_visible");
  check("module editing; wire out = values::Choice::static_@; endmodule\n",
        {"static_fn", "static_type", "static_visible"});
  check("module editing; wire out = values::Choice#(2)::static_@; endmodule\n",
        {"static_fn", "static_type", "static_visible"});
  check("module editing; wire out = values::Choice::static_h@; endmodule\n",
        {});
  check("module editing; typedef bit logical_type; lo@ data; endmodule\n",
        {"logical_type", "logic", "longint"});
  check("module editing; typedef bit logical_type; wire out = lo@; endmodule\n",
        {});
  check("module editing; wire out = choice_@; import values::*; endmodule\n",
        {});
  check("module editing; logic child_private; chi@ dut(); endmodule\n",
        {"child"}, "child");
  check("module editing; child dut(.first_port(), .@); endmodule\n",
        {"second_port"}, "second_port");
  check("module editing; child #(.FIRST(3), .@) dut(); endmodule\n", {"SECOND"},
        "SECOND");
  check(
      "module editing; logic first_caller; child dut(.first_port(first_@)); "
      "endmodule\n",
      {"first_caller"});
}

TEST_F(VerilogLanguageServerSymbolTableTest,
       CompleteTopLevelDeclarationsFromIncludes) {
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "first.sv\nsecond.sv\nunrelated.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile outer(
      root_dir, "`include \"types.svh\"\n", "outer.svh");
  const verible::file::testing::ScopedTestFile header(
      root_dir, "typedef logic header_type;\n", "types.svh");
  constexpr std::string_view first_source =
      "module before_include;\n"
      "  header_typ value;\n"
      "endmodule\n"
      "`include \"outer.svh\"\n"
      "module after_include;\n"
      "  header_typ value;\n"
      "  header_type declared_value;\n"
      "endmodule\n";
  constexpr std::string_view second_source =
      "`include \"types.svh\"\n"
      "module second;\n"
      "  header_typ value;\n"
      "endmodule\n";
  constexpr std::string_view unrelated_source =
      "module unrelated;\n"
      "  header_typ value;\n"
      "endmodule\n";
  const verible::file::testing::ScopedTestFile first(root_dir, first_source,
                                                     "first.sv");
  const verible::file::testing::ScopedTestFile second(root_dir, second_source,
                                                      "second.sv");
  const verible::file::testing::ScopedTestFile unrelated(
      root_dir, unrelated_source, "unrelated.sv");
  const std::string first_uri = PathToLSPUri(first.filename());
  const std::string second_uri = PathToLSPUri(second.filename());
  const std::string unrelated_uri = PathToLSPUri(unrelated.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(first_uri, first_source)));
  GetResponse();
  ASSERT_OK(SendRequest(DidOpenRequest(second_uri, second_source)));
  GetResponse();
  ASSERT_OK(SendRequest(DidOpenRequest(unrelated_uri, unrelated_source)));
  GetResponse();

  const auto complete = [&](const std::string &uri, int line) -> json {
    EXPECT_TRUE(SendRequest(TextDocumentPositionBasedRequest(
                                "textDocument/completion", uri, 2, line, 12))
                    .ok());
    return json::parse(GetResponse())["result"];
  };
  EXPECT_TRUE(complete(first_uri, 1).empty());
  EXPECT_TRUE(complete(unrelated_uri, 1).empty());
  for (const auto &items : {complete(first_uri, 5), complete(second_uri, 2)}) {
    ASSERT_EQ(items.size(), 1);
    EXPECT_EQ(items[0]["label"], "header_type");
  }

  ASSERT_OK(SendRequest(DefinitionRequest(first_uri, 3, 6, 6)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 3,
                                          {0, 14}, {0, 25},
                                          PathToLSPUri(header.filename()));
}

TEST_F(VerilogLanguageServerSymbolTableTest, PackageMemberCompletion) {
  constexpr std::string_view packages = R"(package state_pkg;
  typedef enum logic [1:0] {IDLE, BUSY, WAITING} state_t;
  localparam int OTHER = 0;
endpackage
package other_pkg;
  typedef enum logic {IDLE, READY} other_t;
endpackage
package public_pkg;
  import state_pkg::*;
  import state_pkg::state_t;
  export state_pkg::BUSY;
  export state_pkg::state_t;
  export state_pkg::*;
  localparam int USE = WAITING;
endpackage
package members_pkg;
  typedef struct packed {logic valid;} packet_t;
  typedef union packed {logic first; logic second;} word_t;
  typedef int count_t;
  parameter int WIDTH = 8;
  localparam int MIN_WIDTH = 1;
  class cfg;
    static int max_err;
  endclass
  function automatic int classify(input int value);
    return value;
  endfunction
  task automatic clear();
  endtask
  int global_count;
  wire global_net;
endpackage
package members_api;
  import members_pkg::*;
  export members_pkg::classify, members_pkg::packet_t;
  export members_pkg::*;
  localparam int PUBLIC_WIDTH = WIDTH;
endpackage
package conflicting_pkg;
  parameter int WIDTH = 16;
endpackage
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "packages.sv\nconsumer.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile package_file(root_dir, packages,
                                                            "packages.sv");
  constexpr std::string_view initial = "module consumer; endmodule\n";
  const verible::file::testing::ScopedTestFile consumer_file(root_dir, initial,
                                                             "consumer.sv");
  const std::string uri = PathToLSPUri(consumer_file.filename());
  GetInitializeResponse();
  ASSERT_OK(SendRequest(DidOpenRequest(uri, initial)));
  GetResponse();

  using Kind = CompletionItemKind;
  const std::map<std::string_view, Kind> non_enum_literals = {
      {"MIN_WIDTH", Kind::kConstant},
      {"OTHER", Kind::kConstant},
      {"USE", Kind::kConstant},
      {"WIDTH", Kind::kConstant},
      {"cfg", Kind::kClass},
      {"classify", Kind::kFunction},
      {"clear", Kind::kFunction},
      {"count_t", Kind::kReference},
      {"global_count", Kind::kVariable},
      {"global_net", Kind::kVariable},
      {"other_t", Kind::kEnum},
      {"packet_t", Kind::kStruct},
      {"state_t", Kind::kEnum},
      {"word_t", Kind::kStruct},
  };
  const auto check = [&](std::string_view body,
                         const std::vector<std::string_view> &labels,
                         int prefix = 0, int suffix = 0) {
    SCOPED_TRACE(body);
    std::string source = absl::StrCat("module consumer;\n", body);
    const size_t offset = source.find('@');
    ASSERT_NE(offset, std::string::npos);
    source.erase(offset, 1);
    const auto cursor =
        verible::LineColumnMap(source).GetLineColAtOffset(source, offset);
    const json change = {
        {"jsonrpc", "2.0"},
        {"method", "textDocument/didChange"},
        {"params",
         {{"textDocument", {{"uri", uri}}},
          {"contentChanges", json::array({{{"text", source}}})}}}};
    ASSERT_OK(SendRequest(change.dump()));
    GetResponse();
    ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
        "textDocument/completion", uri, 2, cursor.line, cursor.column)));
    json expected = json::array();
    const auto position = [&](int column) {
      return json{{"line", cursor.line}, {"character", column}};
    };
    for (const auto label : labels) {
      const auto entry = non_enum_literals.find(label);
      const bool local_variable =
          label == "x" ||
          (label == "IDLE" &&
           body.find("int IDLE;") != std::string_view::npos) ||
          (label == "WIDTH" &&
           body.find("int WIDTH;") != std::string_view::npos);
      const auto kind = local_variable                     ? Kind::kVariable
                        : entry == non_enum_literals.end() ? Kind::kEnumMember
                                                           : entry->second;
      const bool routine = kind == Kind::kFunction || kind == Kind::kMethod;
      expected.push_back(
          {{"label", label},
           {"kind", static_cast<int>(kind)},
           {"sortText", absl::StrCat("0", label)},
           {"textEdit",
            {{"range",
              {{"start", position(cursor.column - prefix)},
               {"end", position(cursor.column + suffix)}}},
             {"newText", absl::StrCat(label, routine ? "()" : "")}}}});
    }
    auto result = json::parse(GetResponse())["result"];
    for (auto &item : result) {
      EXPECT_FALSE(item.contains("labelDetails"));
      item.erase("detail");
      item.erase("documentation");
    }
    EXPECT_EQ(result, expected);
  };

  check("wire x = state_pkg::@;\nendmodule",
        {"BUSY", "IDLE", "OTHER", "WAITING", "state_t"});
  check("wire x = state_pkg::@",
        {"BUSY", "IDLE", "OTHER", "WAITING", "state_t"});
  check("wire x = state_pkg::B@AD;\nendmodule", {"BUSY"}, 1, 2);
  check("wire x = state_pkg::\nB@;\nendmodule", {"BUSY"}, 1);
  check("wire x = 0; // state_pkg::@ comment\nendmodule", {});
  check("wire x = public_pkg::@;\nendmodule",
        {"BUSY", "USE", "WAITING", "state_t"});
  check("import state_pkg::*;\nwire x = I@;\nendmodule", {"IDLE"}, 1);
  check("import state_pkg::IDLE;\nwire x = @;\nendmodule", {"IDLE", "x"});
  check(
      "import state_pkg::IDLE;\nlogic x; logic a;\n"
      "always_comb begin\n  x = a ? ID@\nend\nendmodule\n",
      {"IDLE"}, 2);
  check("import public_pkg::*;\nwire x = @;\nendmodule",
        {"BUSY", "USE", "WAITING", "x"});
  check("import state_pkg::*;\nimport other_pkg::*;\nwire x = @;\nendmodule",
        {"BUSY", "OTHER", "READY", "WAITING", "x"});
  check("import state_pkg::IDLE;\nimport other_pkg::*;\nwire x = @;\nendmodule",
        {"IDLE", "READY", "x"});
  check("import state_pkg::*;\nint IDLE;\nwire x = I@;\nendmodule", {"IDLE"},
        1);
  check("wire x = I@;\nendmodule", {}, 1);

  check("wire x = members_pkg::@",
        {"MIN_WIDTH", "WIDTH", "cfg", "classify", "clear", "count_t",
         "global_count", "global_net", "packet_t", "word_t"});
  check("members_pkg::pa@cket_t packet;\nendmodule", {"packet_t"}, 2, 6);
  check("members_pkg::wo@ packet;\nendmodule", {"word_t"}, 2);
  check("members_pkg::cf@ driver;\nendmodule", {"cfg"}, 2);
  check("import members_pkg::gl@;\nendmodule", {"global_count", "global_net"},
        2);
  check("import members_pkg::WIDTH;\nwire x = W@;\nendmodule", {"WIDTH"}, 1);
  check("import members_pkg::*;\nwire x = gl@;\nendmodule",
        {"global_count", "global_net"}, 2);
  check("import members_pkg::*;\npacket_@ packet;\nendmodule", {"packet_t"}, 7);
  check("import members_pkg::*;\ninitial cl@;\nendmodule",
        {"classify", "clear"}, 2);
  check("wire x = members_api::cl@;\nendmodule", {"classify"}, 2);
  check("wire x = members_api::W@;\nendmodule", {"WIDTH"}, 1);
  check("wire x = members_api::g@;\nendmodule", {}, 1);
  check("import members_pkg::*;\nint WIDTH;\nwire x = W@;\nendmodule",
        {"WIDTH"}, 1);
  check(
      "import members_pkg::*;\nimport conflicting_pkg::*;\n"
      "wire x = W@;\nendmodule",
      {}, 1);
}

TEST_F(VerilogLanguageServerSymbolTableTest, ProceduralScopeCompletion) {
  constexpr std::string_view device_source = R"(module automatic device;
  typedef struct packed { logic ready; } status_t;
  task worker(input int item);
    int transient_state;
    static int retained_state;
    begin : nested
      int transient_nested;
      static int retained_nested;
      $display(transient_state + transient_nested + item);
    end
  endtask
  function static status_t snapshot();
    status_t saved;
    automatic int temporary;
    return saved;
  endfunction
  function automatic int query();
    static int count;
    int temporary;
    return count + temporary;
  endfunction
  initial begin
    begin : setup
      static int state;
      fork : threads
        int transient_count;
        static int retained_count;
        begin : producer
          static int value;
          $display(retained_count + transient_count);
        end
      join
    end
  end
  initial fork
    static int hidden;
    $display(hidden);
  join
endmodule
module static_device;
  int index;
  initial for (index = 0; index < 1; index++) begin : loop_body
    int state;
  end
  task worker(input int item);
    int retained_state;
    automatic int temporary;
  endtask
endmodule
)";
  constexpr std::string_view top_source = R"(module top;
  device u();
  static_device v();
  wire out;
  assign out = u.setup.threads.producer.value + u.worker.retained_state;
  wire ready = u.snapshot.saved.ready;
  wire count = u.query.count;
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "top.sv\nz_device.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile device_file(
      root_dir, device_source, "z_device.sv");
  const verible::file::testing::ScopedTestFile top_file(root_dir, top_source,
                                                        "top.sv");
  const std::string device_uri = PathToLSPUri(device_file.filename());
  const std::string top_uri = PathToLSPUri(top_file.filename());
  const auto position = [](std::string_view text, size_t offset) {
    return verible::LineColumnMap(text).GetLineColAtOffset(text, offset);
  };
  ASSERT_OK(SendRequest(DidOpenRequest(top_uri, top_source)));
  CheckNoSyntaxErrors(GetResponse());

  const auto check_navigation = [&](std::string_view declaration,
                                    std::string_view path,
                                    std::string_view name,
                                    std::string_view local_use = "") {
    SCOPED_TRACE(path);
    const auto decl_offset = device_source.find(declaration);
    const auto path_offset = top_source.find(path);
    ASSERT_NE(decl_offset, std::string_view::npos);
    ASSERT_NE(path_offset, std::string_view::npos);
    const auto decl_start = decl_offset + declaration.find(name);
    const auto use_start = path_offset + path.size() - name.size();
    const auto decl = position(device_source, decl_start);
    const auto use = position(top_source, use_start);
    ASSERT_OK(SendRequest(DefinitionRequest(top_uri, 2, use.line, use.column)));
    CheckDefinitionResponseSingleDefinition(
        json::parse(GetResponse()), 2, decl,
        position(device_source, decl_start + name.size()), device_uri);
    ASSERT_OK(
        SendRequest(ReferencesRequest(device_uri, 3, decl.line, decl.column)));
    json references = json::array({ReferenceEntry(
        use, position(top_source, use_start + name.size()), top_uri)});
    if (!local_use.empty()) {
      const auto local_offset = device_source.find(local_use);
      ASSERT_NE(local_offset, std::string_view::npos);
      const auto local_start = local_offset + local_use.size() - name.size();
      references.push_back(ReferenceEntry(
          position(device_source, local_start),
          position(device_source, local_start + name.size()), device_uri));
    }
    CheckReferenceResults(json::parse(GetResponse())["result"], references);
  };
  ASSERT_OK(SendRequest(DidOpenRequest(device_uri, device_source)));
  CheckNoSyntaxErrors(GetResponse());
  check_navigation("static int value;", "u.setup.threads.producer.value",
                   "value");
  check_navigation("static int retained_state;", "u.worker.retained_state",
                   "retained_state");
  check_navigation("begin : setup", "u.setup", "setup");
  check_navigation("fork : threads", "u.setup.threads", "threads");
  check_navigation("task worker(", "u.worker", "worker");
  check_navigation("status_t snapshot()", "u.snapshot", "snapshot");
  check_navigation("static int count;", "u.query.count", "count",
                   "return count");
  check_navigation("status_t saved;", "u.snapshot.saved", "saved",
                   "return saved");

  const auto check_completion = [&](std::string_view expression,
                                    const json &expected) {
    SCOPED_TRACE(expression);
    const auto expression_start = top_source.find("u.setup");
    const std::string source = absl::StrCat(
        top_source.substr(0, expression_start), expression, "\nendmodule\n");
    const json change = {
        {"jsonrpc", "2.0"},
        {"method", "textDocument/didChange"},
        {"params",
         {{"textDocument", {{"uri", top_uri}}},
          {"contentChanges", json::array({{{"text", source}}})}}}};
    ASSERT_OK(SendRequest(change.dump()));
    GetResponse();
    const auto cursor = position(source, expression_start + expression.size());
    ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
        "textDocument/completion", top_uri, 4, cursor.line, cursor.column)));
    const json result = json::parse(GetResponse())["result"];
    ASSERT_TRUE(result.is_array()) << result;
    json labels = json::array();
    for (const auto &item : result) labels.push_back(item["label"]);
    EXPECT_EQ(labels, expected);
  };
  check_completion("u.", json::array({"query", "setup", "snapshot", "worker"}));
  check_completion("u.setup.", json::array({"state", "threads"}));
  check_completion("u.setup.threads.",
                   json::array({"producer", "retained_count"}));
  check_completion("u.setup.threads.producer.va", json::array({"value"}));
  check_completion("u.worker.", json::array({"nested", "retained_state"}));
  check_completion("u.worker.tr", json::array());
  check_completion("u.worker.nested.", json::array({"retained_nested"}));
  check_completion("v.loop_body.", json::array({"state"}));
  check_completion("v.worker.", json::array({"item", "retained_state"}));
  check_completion("u.query.", json::array({"count"}));
  check_completion("u.snapshot.", json::array({"saved"}));
  check_completion("u.snapshot.saved.", json::array({"ready"}));
  check_completion("u.snapshot().", json::array({"ready"}));
}

TEST_F(VerilogLanguageServerSymbolTableTest, ObjectAndBuiltinMemberCompletion) {
  constexpr std::string_view types_source = R"(package types;
  typedef union packed {
    int raw;
    struct packed { logic [31:0] word; } decoded;
  } data_t;
  typedef int index_t;
  typedef string text_t;
  class z_base;
    int public_field;
    protected int protected_field;
    local int local_field;
    static function int version();
      return 1;
    endfunction
    protected function int protected_method();
      return 0;
    endfunction
    local function int local_method();
      return 0;
    endfunction
    function int base_access(z_base peer);
      return peer.local_field;
    endfunction
    function text_t title();
      return "base";
    endfunction
  endclass
  class a_child extends z_base;
    int own_field;
    covergroup measurements;
      value: coverpoint own_field;
    endgroup
    function new();
      measurements = new;
    endfunction
    function int child_access();
      return this.protected_field;
    endfunction
    function int base_view();
      return super.protected_field;
    endfunction
  endclass
  class broken extends broken::missing;
    int field;
  endclass
endpackage
)";
  constexpr std::string_view top_source = R"(module top #(
  parameter types::data_t UNPACKED_ROW[2] = '{default:'0},
  parameter logic [1:0][7:0] PACKED_BITS = '0
);
  types::a_child obj;
  types::a_child objects[2];
  types::broken broken_handle;
  types::data_t payload;
  types::data_t payloads[2];
  types::data_t unpacked_cells[2][2];
  typedef types::data_t [1:0] packed_row_t;
  packed_row_t [1:0] packed_cells;
  packed_row_t [1:0] mixed_cells[2][2];
  logic [1:0][7:0] packed_bits;
  logic [1:0][7:0] mixed_bits[2][2];
  parameter types::data_t UNPACKED[2][2] = '{default:'{default:'0}};
  parameter types::data_t [1:0][1:0] PACKED = '0;
  parameter packed_row_t [1:0] MIXED[2][2] = '{default:'{default:'0}};
  typedef int row_t[];
  row_t rows[2];
  int pending[$:4];
  int lookup[string];
  int keyed[types::index_t];
  int by_integral[*];
  int fixed[3];
  types::text_t message;
  types::text_t messages[$];
  typedef enum {IDLE, BUSY} state_t;
  state_t state;
  state_t states[2];
  covergroup cg(input int left, right, extra);
    axis: coverpoint left;
    coverpoint right;
    combo: cross axis, right, extra;
  endgroup
  cg cov = new(0, 0, 0);
  initial begin
    foreach (objects[i]) objects[i] = new;
    cov.combo.option.weight = 1;
    cov.axis.option.weight = 1;
    cov.right.option.weight = 1;
    objects[0].measurements.value.option.weight = 1;
    $display(objects[0].title());
  end
  function types::data_t build();
    build.raw = 0;
  endfunction
  wire out = obj.public_field + payload.decoded.word;
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "top.sv\nz_types.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile types_file(
      root_dir, types_source, "z_types.sv");
  const verible::file::testing::ScopedTestFile top_file(root_dir, top_source,
                                                        "top.sv");
  const std::string types_uri = PathToLSPUri(types_file.filename());
  const std::string top_uri = PathToLSPUri(top_file.filename());
  const auto position = [](std::string_view text, size_t offset) {
    return verible::LineColumnMap(text).GetLineColAtOffset(text, offset);
  };
  ASSERT_OK(SendRequest(DidOpenRequest(top_uri, top_source)));
  CheckNoSyntaxErrors(GetResponse());

  const auto check_navigation = [&](std::string_view path,
                                    std::string_view name,
                                    const std::string &decl_uri,
                                    std::string_view decl_source,
                                    std::string_view decl_prefix,
                                    std::string_view other_reference = "") {
    SCOPED_TRACE(path);
    const auto decl_offset = decl_source.find(absl::StrCat(decl_prefix, name));
    const auto use_offset = top_source.find(path);
    ASSERT_NE(decl_offset, std::string_view::npos);
    ASSERT_NE(use_offset, std::string_view::npos);
    const auto decl_start = decl_offset + decl_prefix.size();
    const auto use_start = use_offset + path.size() - name.size();
    const auto decl = position(decl_source, decl_start);
    const auto use = position(top_source, use_start);
    ASSERT_OK(SendRequest(DefinitionRequest(top_uri, 2, use.line, use.column)));
    CheckDefinitionResponseSingleDefinition(
        json::parse(GetResponse()), 2, decl,
        position(decl_source, decl_start + name.size()), decl_uri);
    ASSERT_OK(SendRequest(ReferencesRequest(top_uri, 3, use.line, use.column)));
    json references = json::array({ReferenceEntry(
        use, position(top_source, use_start + name.size()), top_uri)});
    if (!other_reference.empty()) {
      const auto other_offset = decl_source.find(other_reference);
      ASSERT_NE(other_offset, std::string_view::npos);
      const auto other_start =
          other_offset + other_reference.size() - name.size();
      references.push_back(ReferenceEntry(
          position(decl_source, other_start),
          position(decl_source, other_start + name.size()), decl_uri));
    }
    CheckReferenceResults(json::parse(GetResponse())["result"], references);
  };
  ASSERT_OK(SendRequest(DidOpenRequest(types_uri, types_source)));
  CheckNoSyntaxErrors(GetResponse());
  check_navigation("obj.public_field", "public_field", types_uri, types_source,
                   "int ");
  check_navigation("payload.decoded.word", "word", types_uri, types_source,
                   "[31:0] ");
  check_navigation("cov.combo", "combo", top_uri, top_source, "");
  check_navigation("cov.axis", "axis", top_uri, top_source, "    ",
                   "cross axis");
  check_navigation("cov.right", "right", top_uri, top_source, "coverpoint ",
                   "cross axis, right");
  check_navigation("coverpoint right", "right", top_uri, top_source, "left, ");
  check_navigation("cross axis, right, extra", "extra", top_uri, top_source,
                   "right, ");
  check_navigation("objects[0].measurements.value", "value", types_uri,
                   types_source, "      ");
  check_navigation("objects[0].title", "title", types_uri, types_source,
                   "text_t ");

  const auto check_completion =
      [&](const std::string &uri, std::string_view source,
          std::string_view original, std::string_view expression,
          const json &expected) {
        SCOPED_TRACE(expression);
        const auto offset = source.find(original);
        ASSERT_NE(offset, std::string_view::npos);
        std::string edited(source);
        edited.replace(offset, original.size(), expression);
        const json change = {
            {"jsonrpc", "2.0"},
            {"method", "textDocument/didChange"},
            {"params",
             {{"textDocument", {{"uri", uri}}},
              {"contentChanges", json::array({{{"text", edited}}})}}}};
        ASSERT_OK(SendRequest(change.dump()));
        GetResponse();
        const auto cursor = position(edited, offset + expression.size());
        ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
            "textDocument/completion", uri, 4, cursor.line, cursor.column)));
        const json result = json::parse(GetResponse())["result"];
        ASSERT_TRUE(result.is_array()) << result;
        json labels = json::array();
        for (const auto &item : result) {
          static const std::map<std::string_view, CompletionItemKind> kinds = {
              {"axis", CompletionItemKind::kProperty},
              {"combo", CompletionItemKind::kProperty},
              {"right", CompletionItemKind::kProperty},
              {"value", CompletionItemKind::kProperty},
              {"decoded", CompletionItemKind::kField},
              {"raw", CompletionItemKind::kField},
              {"word", CompletionItemKind::kField},
              {"field", CompletionItemKind::kField},
              {"measurements", CompletionItemKind::kField},
              {"own_field", CompletionItemKind::kField},
              {"public_field", CompletionItemKind::kField},
              {"local_field", CompletionItemKind::kField},
              {"protected_field", CompletionItemKind::kField},
              {"base_access", CompletionItemKind::kFunction},
              {"base_view", CompletionItemKind::kFunction},
              {"child_access", CompletionItemKind::kFunction},
              {"title", CompletionItemKind::kFunction},
              {"version", CompletionItemKind::kFunction},
              {"local_method", CompletionItemKind::kFunction},
              {"protected_method", CompletionItemKind::kFunction},
          };
          const auto kind = kinds.find(item["label"].get<std::string_view>());
          const auto expected_kind =
              kind == kinds.end() ? CompletionItemKind::kMethod : kind->second;
          ASSERT_TRUE(item["kind"].is_number_integer()) << item;
          EXPECT_EQ(item["kind"], static_cast<int>(expected_kind)) << item;
          labels.push_back(item["label"]);
          const auto label = item["label"].get<std::string_view>();
          const bool callable = expected_kind == CompletionItemKind::kMethod ||
                                expected_kind == CompletionItemKind::kFunction;
          EXPECT_EQ(item["textEdit"]["newText"],
                    absl::StrCat(label, callable ? "()" : ""));
        }
        EXPECT_EQ(labels, expected);
      };
  const auto complete_top = [&](std::string_view expression,
                                const json &expected) {
    check_completion(top_uri, top_source, "obj.public_field", expression,
                     expected);
  };
  complete_top("payload.", json::array({"decoded", "raw"}));
  complete_top("payload.decoded.", json::array({"word"}));
  complete_top("payloads[0].decoded.", json::array({"word"}));
  complete_top("unpacked_cells[0].so", json::array({"sort"}));
  complete_top("unpacked_cells[0].de", json::array());
  complete_top("unpacked_cells[0].decoded.", json::array());
  complete_top("unpacked_cells[0][1].decoded.", json::array({"word"}));
  complete_top("packed_cells.", json::array());
  complete_top("packed_cells[0].", json::array());
  complete_top("packed_cells[0][1].", json::array({"decoded", "raw"}));
  complete_top("packed_cells[0][1][0].", json::array());
  complete_top("packed_bits.", json::array());
  complete_top("packed_bits[0].", json::array());
  complete_top("packed_bits[0][1].", json::array());
  complete_top("mixed_bits[0].su", json::array({"sum"}));
  complete_top("mixed_bits[0][1].", json::array());
  complete_top("mixed_bits[0][1][0].", json::array());
  complete_top("mixed_cells[0].so", json::array({"sort"}));
  complete_top("mixed_cells[0][1].", json::array());
  complete_top("mixed_cells[0][1][0].", json::array());
  complete_top("mixed_cells[0][1][0][1].decoded.", json::array({"word"}));
  complete_top("UNPACKED_ROW.su", json::array({"sum"}));
  complete_top("UNPACKED_ROW.so", json::array());
  complete_top("UNPACKED_ROW[0].decoded.", json::array({"word"}));
  complete_top("UNPACKED.de", json::array());
  complete_top("UNPACKED[0].su", json::array({"sum"}));
  complete_top("UNPACKED[0][1].decoded.", json::array({"word"}));
  complete_top("PACKED[0].", json::array());
  complete_top("PACKED[0][1].decoded.", json::array({"word"}));
  complete_top("MIXED[0].su", json::array({"sum"}));
  complete_top("MIXED[0][1][0].", json::array());
  complete_top("MIXED[0][1][0][1].decoded.", json::array({"word"}));
  complete_top("PACKED_BITS[0].", json::array());
  complete_top("obj.", json::array({"base_access", "base_view", "child_access",
                                    "measurements", "own_field", "public_field",
                                    "title", "version"}));
  complete_top("objects[0].title().le", json::array({"len"}));
  complete_top("objects[0].measurements.sa", json::array({"sample"}));
  complete_top("objects[0].measurements.va", json::array({"value"}));
  complete_top("broken_handle.", json::array({"field"}));
  complete_top("cov.", json::array({"axis", "combo", "get_coverage",
                                    "get_inst_coverage", "right", "sample",
                                    "set_inst_name", "start", "stop"}));
  complete_top("rows[0].si", json::array({"size"}));
  complete_top("rows.si", json::array());
  complete_top("rows[0][1].si", json::array());
  complete_top("pending.pu", json::array({"push_back", "push_front"}));
  complete_top("lookup.ne", json::array({"next"}));
  complete_top("keyed.ne", json::array({"next"}));
  complete_top("by_integral.ne", json::array());
  complete_top("fixed.si", json::array());
  complete_top("fixed.so", json::array({"sort"}));
  complete_top("fixed.find",
               json::array({"find", "find_first", "find_first_index",
                            "find_index", "find_last", "find_last_index"}));
  complete_top("message.le", json::array({"len"}));
  complete_top("messages[0].le", json::array({"len"}));
  complete_top("message[0].le", json::array());
  complete_top("state.na", json::array({"name"}));
  complete_top("states[0].na", json::array({"name"}));
  complete_top("cg.sa", json::array());
  check_completion(top_uri, top_source, "build.raw", "build.r",
                   json::array({"raw"}));
  check_completion(types_uri, types_source, "peer.local_field", "peer.lo",
                   json::array({"local_field", "local_method"}));
  check_completion(types_uri, types_source, "this.protected_field", "this.pr",
                   json::array({"protected_field", "protected_method"}));
  check_completion(types_uri, types_source, "super.protected_field", "super.pr",
                   json::array({"protected_field", "protected_method"}));
}

TEST_F(VerilogLanguageServerSymbolTableTest, CompletionKindsInDesignHierarchy) {
  constexpr std::string_view design_source = R"(package diagnostics;
  typedef struct packed { logic enabled; } settings_t;
  settings_t settings;
endpackage

interface control_if;
  logic data;
  task send(input logic bit_value);
    data = bit_value;
  endtask
  modport host(output data, import send);
endinterface

module legacy_output(status);
  output wire status;
endmodule

module endpoint(control_if.host bus);
endmodule

module controller(input logic clk, reset_n);
  typedef event event_t;
  typedef event_t notification_t;
  notification_t completed;
  legacy_output output_stage(clk);
  control_if control();
  endpoint bridge(control);
  virtual control_if virtual_control;
  wire enabled, gated_reset;
  and gate_enable(enabled, clk, reset_n);
  buf (gated_reset, reset_n);
  missing_vendor_ip vendor_core();
  missing_type pending_value;
  covergroup activity @(posedge clk);
    coverpoint reset_n;
  endgroup
  activity coverage = new;
  covergroup boot_activity @(posedge clk);
    coverpoint (reset_n && clk);
  endgroup
  boot_activity boot_coverage = new;
  initial begin : startup
    static int retries;
    retries = 0;
  end
endmodule
)";
  constexpr std::string_view top_prefix = R"(module top;
  logic clk, reset_n;
  controller dut(clk, reset_n);
  initial if ()";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "top.sv\nz_controller.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile design_file(
      root_dir, design_source, "z_controller.sv");
  constexpr std::string_view top_suffix = ") begin end\nendmodule\n";
  const auto top_source = absl::StrCat(top_prefix, "dut.completed", top_suffix);
  const verible::file::testing::ScopedTestFile top_file(root_dir, top_source,
                                                        "top.sv");
  const auto uri = PathToLSPUri(top_file.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(uri, top_source)));
  CheckNoSyntaxErrors(GetResponse());

  const auto check = [&](std::string_view receiver, std::string_view name,
                         int wire_kind) {
    SCOPED_TRACE(absl::StrCat(receiver, name));
    // Check both an existing reference and a partial edit in an unsaved buffer.
    for (const bool partial : {false, true}) {
      SCOPED_TRACE(partial);
      const auto prefix =
          name.substr(0, partial ? name.size() - 1 : name.size());
      const auto expression = absl::StrCat(top_prefix, receiver, prefix);
      const auto source = absl::StrCat(expression, top_suffix);
      const json change = {
          {"jsonrpc", "2.0"},
          {"method", "textDocument/didChange"},
          {"params",
           {{"textDocument", {{"uri", uri}}},
            {"contentChanges", json::array({{{"text", source}}})}}}};
      ASSERT_OK(SendRequest(change.dump()));
      GetResponse();
      const auto cursor = verible::LineColumnMap(source).GetLineColAtOffset(
          source, expression.size());
      ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
          "textDocument/completion", uri, 2, cursor.line, cursor.column)));
      const json response = json::parse(GetResponse());
      ASSERT_TRUE(response.contains("result")) << response;
      const auto &result = response["result"];
      ASSERT_EQ(result.size(), 1) << result;
      EXPECT_EQ(result.front()["label"], json(name));
      ASSERT_TRUE(result.front()["kind"].is_number_integer());
      EXPECT_EQ(result.front()["kind"], wire_kind);
      EXPECT_EQ(result.front()["sortText"], absl::StrCat("0", name));
      const bool callable =
          wire_kind == static_cast<int>(CompletionItemKind::kMethod);
      EXPECT_EQ(result.front()["textEdit"]["newText"],
                absl::StrCat(name, callable ? "()" : ""));
      EXPECT_EQ(
          result.front()["textEdit"]["range"],
          (json{
              {"start",
               {{"line", cursor.line},
                {"character", cursor.column - prefix.size()}}},
              {"end", {{"line", cursor.line}, {"character", cursor.column}}}}));
    }
  };
  check("dut.", "reset_n", 10);
  check("dut.", "completed", 23);
  check("dut.", "output_stage", 9);
  check("dut.output_stage.", "status", 10);
  check("dut.", "control", 8);
  check("dut.bridge.", "bus", 10);
  check("dut.", "virtual_control", 6);
  check("dut.control.", "host", 8);
  check("dut.control.host.", "send", 2);
  check("dut.", "gate_enable", 9);
  check("dut.", "vendor_core", 1);
  check("dut.", "pending_value", 6);
  check("dut.", "activity", 7);
  check("dut.", "coverage", 6);
  check("dut.boot_coverage.", "sample", 2);
  check("diagnostics::settings.", "enabled", 5);
  check("dut.", "startup", 9);
  check("dut.startup.", "retries", 6);
}

TEST_F(VerilogLanguageServerSymbolTableTest, SignatureHelpForBusTransactions) {
  constexpr std::string_view package_source = R"(package bus_pkg;
  function automatic int encode(input int address, input int byte_count = 4);
    return address + byte_count;
  endfunction
endpackage
)";
  constexpr std::string_view interface_source = R"(interface bus_if;
  task automatic send(input int address = 0, input int payload = 0);
  endtask
  task automatic flush();
  endtask
endinterface
)";
  constexpr std::string_view source = R"(class bus_driver;
  function int mask(input int start_bit, input int bit_count);
    return ((1 << bit_count) - 1) << start_bit;
  endfunction
endclass
module bus_test;
  import bus_pkg::*;
  bus_if bus();
  bus_driver driver;
  int byte_mask;
  function bus_driver active_driver();
    return driver;
  endfunction
  function int lane(input int channel, input int lane_count);
    return channel % lane_count;
  endfunction
  initial begin
    bus.send(encode(lane(3, 2), 6), 99);
    bus.send(.payload(8), .address(64));
    bus.send(, 32);
    bus.send({8'h00, 8'h10}, /* high, low */ 41);
    bus.send(bus_pkg::encode(16, 8), 55);
    bus.send(64, 1, 2);
    bus.send(.unknown(10));
    bus.flush();
    byte_mask = active_driver().mask(2, 4);
    unresolved(4);
  end
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "bus_pkg.sv\nbus_if.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile package_file(
      root_dir, package_source, "bus_pkg.sv");
  const verible::file::testing::ScopedTestFile interface_file(
      root_dir, interface_source, "bus_if.sv");
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "bus_test.sv"));
  const json init = json::parse(GetInitializeResponse());
  EXPECT_EQ(init["result"]["capabilities"]["signatureHelpProvider"]
                ["triggerCharacters"],
            json::array({"(", ","}));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  const auto request_signature = [&](std::string_view prefix) {
    const auto offset = source.find(prefix);
    if (offset == std::string_view::npos) {
      ADD_FAILURE() << prefix;
      return json();
    }
    const auto position = verible::LineColumnMap(source).GetLineColAtOffset(
        source, offset + prefix.size());
    EXPECT_TRUE(SendRequest(TextDocumentPositionBasedRequest(
                                "textDocument/signatureHelp", uri, 2,
                                position.line, position.column))
                    .ok());
    return json::parse(GetResponse()).at("result");
  };
  const auto check_signature = [&](std::string_view prefix,
                                   std::string_view label, int parameter) {
    const auto help = request_signature(prefix);
    ASSERT_FALSE(help.is_null()) << prefix;
    EXPECT_EQ(help.at("signatures").at(0).at("label"), json(label));
    EXPECT_EQ(help.at("activeParameter"), parameter);
  };
  constexpr std::string_view send =
      "task automatic send(input int address = 0, input int payload = 0)";
  constexpr std::string_view encode =
      "function automatic int encode(input int address, input int byte_count = "
      "4)";
  check_signature("bus.send(", send, 0);
  check_signature("lane(3, ",
                  "function int lane(input int channel, input int lane_count)",
                  1);
  check_signature("encode(lane(3, 2), ", encode, 1);
  check_signature("encode(lane(3, 2), 6), ", send, 1);
  check_signature("send(.payload(", send, 1);
  check_signature(".payload(8), .address(", send, 0);
  check_signature("send(, ", send, 1);
  check_signature("{8'h00, ", send, 0);
  check_signature("/* high,", send, 1);
  check_signature("bus_pkg::encode(16, ", encode, 1);
  check_signature("active_driver().mask(2, ",
                  "function int mask(input int start_bit, input int bit_count)",
                  1);

  const auto help = request_signature("send(.payload(");
  ASSERT_FALSE(help.is_null());
  const auto &parameters = help.at("signatures").at(0).at("parameters");
  ASSERT_EQ(parameters.size(), 2);
  EXPECT_EQ(parameters.at(0).at("label"), "input int address = 0");
  EXPECT_EQ(parameters.at(1).at("label"), "input int payload = 0");
  const auto flush = request_signature("bus.flush(");
  ASSERT_FALSE(flush.is_null());
  EXPECT_EQ(flush.at("signatures").at(0).at("label"), "task automatic flush()");
  EXPECT_FALSE(flush.contains("activeParameter"));
  EXPECT_TRUE(request_signature("send(64, 1, ").is_null());
  EXPECT_TRUE(request_signature("send(.unknown(").is_null());
  EXPECT_TRUE(request_signature("unresolved(").is_null());
  EXPECT_TRUE(request_signature("bus_if bus(").is_null());
  EXPECT_TRUE(request_signature("bus.flush();").is_null());
}

TEST_F(VerilogLanguageServerSymbolTableTest, SignatureHelpWhileEditingBusCall) {
  constexpr std::string_view package = R"(package bus_pkg;
  function automatic int encode(input int address, input int byte_count);
    return address + byte_count;
  endfunction
endpackage
)";
  constexpr std::string_view preamble = R"(module bus_test;
  logic [7:0] values [2];
  int payload;
  task automatic send(input int address = 0, input int word = 0);
  endtask
  initial begin
    )";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "bus_pkg.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile package_file(root_dir, package,
                                                            "bus_pkg.sv");
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "bus_test.sv"));
  ASSERT_OK(SendRequest(
      DidOpenRequest(PathToLSPUri(package_file.filename()),
                     absl::StrReplaceAll(package, {{"byte_count", "width"}}))));
  GetResponse();

  std::string source = absl::StrCat(preamble, "send(\n  end\nendmodule\n");
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();

  const auto request_help = [&](verible::LineColumn position) {
    EXPECT_TRUE(SendRequest(TextDocumentPositionBasedRequest(
                                "textDocument/signatureHelp", uri, 2,
                                position.line, position.column))
                    .ok());
    return json::parse(GetResponse()).at("result");
  };
  const auto get_position = [&](size_t offset) {
    return verible::LineColumnMap(source).GetLineColAtOffset(source, offset);
  };
  const auto change = [&](const json &content_change) {
    const json request = {
        {"jsonrpc", "2.0"},
        {"method", "textDocument/didChange"},
        {"params",
         {{"textDocument", {{"uri", uri}}},
          {"contentChanges", json::array({content_change})}}}};
    ASSERT_OK(SendRequest(request.dump()));
    GetResponse();
  };
  const auto check = [&](size_t offset, int active,
                         std::string_view parameter) {
    const auto help = request_help(get_position(offset));
    ASSERT_FALSE(help.is_null()) << source;
    EXPECT_EQ(help.at("activeParameter"), active);
    EXPECT_EQ(
        help.at("signatures").at(0).at("parameters").at(active).at("label"),
        json(parameter));
  };
  constexpr size_t open_call =
      preamble.size() + std::string_view("send(").size();
  check(open_call, 0, "input int address = 0");
  const auto caret = get_position(open_call);
  const json position = {{"line", caret.line}, {"character", caret.column}};
  change(
      {{"range", {{"start", position}, {"end", position}}}, {"text", "8, "}});
  source.insert(open_call, "8, ");
  check(open_call + 3, 1, "input int word = 0");

  const auto replace_statement = [&](std::string_view statement,
                                     std::string_view suffix =
                                         "\n  end\nendmodule\n") {
    ASSERT_NE(statement.find('|'), std::string_view::npos);
    source = absl::StrCat(preamble, statement, suffix);
    source.erase(preamble.size() + statement.find('|'), 1);
    change({{"text", source}});
  };
  const auto check_statement = [&](std::string_view statement, int active,
                                   std::string_view parameter) {
    replace_statement(statement);
    check(preamble.size() + statement.find('|'), active, parameter);
  };
  check_statement("send(8, bus_pkg::encode(16, |);", 1, "input int width");
  check_statement("send(.word(|", 1, "input int word = 0");
  check_statement("send(8, pay|load", 1, "input int word = 0");
  check_statement("send(8, {values[0], values[1|", 1, "input int word = 0");
  check_statement("send(8, payload|)", 1, "input int word = 0");
  replace_statement("send(8, |", "");
  check(source.size(), 1, "input int word = 0");

  for (const std::string_view statement :
       {"send(8, /* pending | payload */", "if (payload|);\n    send(",
        "if (payload|", "missing_task(|"}) {
    replace_statement(statement);
    EXPECT_TRUE(
        request_help(get_position(preamble.size() + statement.find('|')))
            .is_null())
        << source;
  }
  EXPECT_TRUE(request_help({-1, 0}).is_null());
  EXPECT_TRUE(request_help({0, 1000}).is_null());
}

TEST_F(VerilogLanguageServerSymbolTableTest, InlayHintsForBusTransactions) {
  constexpr std::string_view package = R"(package bus_pkg;
  function int encode(input int base, input int width);
    return base + width;
  endfunction
endpackage
)";
  constexpr std::string_view source = R"(interface bus_if;
  task send(input int address = 0, input int payload = 0);
  endtask
endinterface
module bus_test;
  bus_if bus();
  int address, payload;
  initial begin
    bus.send(address, payload);
    bus.send(address, 7);
    bus.send(42, .payload(91));
    bus.send(, 33);
    bus.send(12, 34, 95);
    bus.send(/* )"
                                      "\xc2\xb5"
                                      R"( */ 81,
             bus_pkg::encode(16, 4));
    bus.send(23,
`ifdef BUS_DEBUG
             100
`else
             110
`endif
             );
    missing_task(2);
  end
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "bus_pkg.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile package_file(root_dir, package,
                                                            "bus_pkg.sv");
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "bus_test.sv"));
  const json init = json::parse(GetInitializeResponse());
  EXPECT_EQ(init["result"]["capabilities"]["inlayHintProvider"], true);
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  CheckNoSyntaxErrors(GetResponse());

  const auto position = [&](std::string_view text) {
    const auto offset = source.find(text);
    EXPECT_NE(offset, std::string_view::npos) << text;
    const auto loc =
        verible::LineColumnMap(source).GetLineColAtOffset(source, offset);
    return verible::lsp::Position{.line = loc.line, .character = loc.column};
  };
  const auto hint = [](verible::lsp::Position anchor, std::string_view label) {
    return json{{"position", anchor},
                {"label", label},
                {"kind", verible::lsp::InlayHintKind::kParameter},
                {"paddingRight", true}};
  };
  const auto hints = [&](const verible::lsp::Position &start,
                         const verible::lsp::Position &end,
                         const std::string &document) {
    const verible::lsp::InlayHintParams params{
        .textDocument = {.uri = document},
        .range = {.start = start, .end = end}};
    const json request = {{"jsonrpc", "2.0"},
                          {"id", 2},
                          {"method", "textDocument/inlayHint"},
                          {"params", params}};
    EXPECT_TRUE(SendRequest(request.dump()).ok());
    return json::parse(GetResponse()).at("result");
  };

  const auto encode = position("bus_pkg::encode");
  const auto base = position("16, 4");
  const auto width = position("4));");
  EXPECT_EQ(hints({0, 0}, position("endmodule"), uri),
            json::array({hint(position("7);"), "payload:"),
                         hint(position("42, .payload"), "address:"),
                         hint(position("33);"), "payload:"),
                         hint(position("12, 34"), "address:"),
                         hint(position("34, 95"), "payload:"),
                         hint({13, 21}, "address:"), hint(encode, "payload:"),
                         hint(base, "base:"), hint(width, "width:")}));
  EXPECT_EQ(hints(encode, width, uri),
            json::array({hint(encode, "payload:"), hint(base, "base:")}));
  EXPECT_EQ(hints(encode, width, PathToLSPUri("unknown.sv")), json::array());

  ASSERT_OK(SendRequest(
      DidOpenRequest(PathToLSPUri(package_file.filename()),
                     absl::StrReplaceAll(package, {{"width", "byte_count"}}))));
  CheckNoSyntaxErrors(GetResponse());
  EXPECT_EQ(hints(width, position("bus.send(23"), uri),
            json::array({hint(width, "byte_count:")}));
}

TEST_F(VerilogLanguageServerSymbolTableTest, AmbiguousMemberCompletion) {
  constexpr std::string_view source = R"(package first_pkg;
  typedef struct packed { int first; } value_t;
endpackage
package second_pkg;
  typedef struct packed { int second; } value_t;
endpackage
module top;
  import first_pkg::*;
  import second_pkg::*;
  value_t item;
  first_pkg::value_t duplicate;
  second_pkg::value_t duplicate;
  assign out = item.;
  assign out = duplicate.;
endmodule
)";
  const std::string uri =
      PathToLSPUri(verible::file::JoinPath(root_dir, "top.sv"));
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
      "textDocument/completion", uri, 2, 12, 20)));
  EXPECT_EQ(json::parse(GetResponse())["result"], json::array());
  ASSERT_OK(SendRequest(TextDocumentPositionBasedRequest(
      "textDocument/completion", uri, 3, 13, 25)));
  EXPECT_EQ(json::parse(GetResponse())["result"], json::array());
}

TEST_F(VerilogLanguageServerSymbolTableTest, InterfaceModportNavigation) {
  constexpr std::string_view bus_source = R"(interface bus_if;
  logic data;
  modport reader(input data, .alias_data(data));
endinterface
)";
  constexpr std::string_view top_source = R"(module top(bus_if.reader bus);
  wire plain_data = bus.data;
  wire renamed_data = bus.alias_data;
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      root_dir, "bus_if.sv\ntop.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile bus_file(root_dir, bus_source,
                                                        "bus_if.sv");
  const verible::file::testing::ScopedTestFile top_file(root_dir, top_source,
                                                        "top.sv");
  const std::string bus_uri = PathToLSPUri(bus_file.filename());
  const std::string top_uri = PathToLSPUri(top_file.filename());

  ASSERT_OK(SendRequest(DidOpenRequest(top_uri, top_source)));
  GetResponse();

  ASSERT_OK(SendRequest(DefinitionRequest(top_uri, 2, 0, 20)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 2,
                                          {2, 10}, {2, 16}, bus_uri);
  ASSERT_OK(SendRequest(DefinitionRequest(top_uri, 3, 1, 26)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 3, {1, 8},
                                          {1, 12}, bus_uri);
  ASSERT_OK(SendRequest(DefinitionRequest(top_uri, 4, 2, 28)));
  CheckDefinitionResponseSingleDefinition(json::parse(GetResponse()), 4,
                                          {2, 30}, {2, 40}, bus_uri);

  ASSERT_OK(SendRequest(DidOpenRequest(bus_uri, bus_source)));
  GetResponse();

  ASSERT_OK(SendRequest(ReferencesRequest(bus_uri, 5, 2, 11)));
  const json modport_refs = json::parse(GetResponse());
  ASSERT_EQ(modport_refs["id"], 5);
  CheckReferenceResults(
      modport_refs["result"],
      json::array({ReferenceEntry({0, 18}, {0, 24}, top_uri)}));

  ASSERT_OK(SendRequest(ReferencesRequest(bus_uri, 6, 1, 9)));
  const json signal_refs = json::parse(GetResponse());
  ASSERT_EQ(signal_refs["id"], 6);
  CheckReferenceResults(signal_refs["result"],
                        {ReferenceEntry({2, 23}, {2, 27}, bus_uri),
                         ReferenceEntry({2, 41}, {2, 45}, bus_uri),
                         ReferenceEntry({1, 24}, {1, 28}, top_uri)});

  ASSERT_OK(SendRequest(ReferencesRequest(bus_uri, 7, 2, 31)));
  const json alias_refs = json::parse(GetResponse());
  ASSERT_EQ(alias_refs["id"], 7);
  CheckReferenceResults(
      alias_refs["result"],
      json::array({ReferenceEntry({2, 26}, {2, 36}, top_uri)}));
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameTestSymbolMultipleFiles) {
  // Create sample file and make sure diagnostics do not have errors
  std::string top_uri = PathToLSPUri(std::string_view(root_dir + "/top.sv"));
  std::string foo_uri = PathToLSPUri(std::string_view(root_dir + "/foo.sv"));
  verible::lsp::RenameParams params;
  params.position.line = 2;
  params.position.character = 9;
  params.textDocument.uri = top_uri;
  params.newName = "foobaz";
  std::string foosv =
      "package foo;\n"
      "    class foobar;\n"
      "    endclass;\n"
      "endpackage;\n";
  std::string topsv =
      "import foo::*;\n"
      "module top;\n"
      "  foo::foobar bar;\n"
      "endmodule;\n";
  std::string_view filelist_content = "./foo.sv\n./top.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_foo(root_dir, foosv,
                                                          "foo.sv");

  const verible::file::testing::ScopedTestFile module_top(root_dir, topsv,
                                                          "top.sv");
  const std::string top_request = DidOpenRequest(top_uri, topsv);
  ASSERT_OK(SendRequest(top_request));

  const json diagnostics = json::parse(GetResponse());
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics["params"]["uri"],
            PathToLSPUri(verible::lsp::LSPUriToPath(top_uri)))
      << "Diagnostics for invalid file";

  const std::string foo_request = DidOpenRequest(foo_uri, foosv);
  ASSERT_OK(SendRequest(foo_request));

  const json diagnostics_foo = json::parse(GetResponse());
  EXPECT_EQ(diagnostics_foo["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics_foo["params"]["uri"],
            PathToLSPUri(verible::lsp::LSPUriToPath(foo_uri)))
      << "Diagnostics for invalid file";

  // Complaints about package and file names
  EXPECT_EQ(diagnostics["params"]["diagnostics"].size(), 0)
      << "The test file has errors";
  std::string request = RenameRequest(params);
  ASSERT_OK(SendRequest(request));

  const json response = json::parse(GetResponse());
  EXPECT_EQ(response["result"]["changes"].size(), 2)
      << "Invalid result size for id:  ";
  EXPECT_EQ(response["result"]["changes"][top_uri].size(), 1)
      << "Invalid result size for id:  ";
  EXPECT_EQ(response["result"]["changes"][foo_uri].size(), 1)
      << "Invalid result size for id:  ";
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenamePackageFromUse) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(root_dir, "m.sv\nother.sv\n", "verible.filelist");
  const ScopedTestFile other(root_dir, "package taken; endpackage\n",
                             "other.sv");
  const std::string source =
      "package cfg; parameter int W = 1; endpackage : cfg\n"
      "package api;\n"
      "import cfg::*;\n"
      "export cfg::W;\n"
      "endpackage\n"
      "module m;\n"
      "int x = cfg::W;\n"
      "endmodule\n";
  const ScopedTestFile file(root_dir, source, "m.sv");
  const auto uri = PathToLSPUri(file.filename());
  ASSERT_OK(SendRequest(DidOpenRequest(uri, source)));
  GetResponse();
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  verible::lsp::RenameParams rename;
  rename.textDocument.uri = uri;
  rename.newName = "updated";
  for (int line : {2, 3, 6}) {
    const int column = line == 6 ? 8 : 7;
    prepare.position = {line, column};
    ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
    const auto range = json::parse(GetResponse())["result"];
    EXPECT_EQ(range["start"]["line"], line);
    EXPECT_EQ(range["start"]["character"], column);
    EXPECT_EQ(range["end"]["character"], column + 3);
    rename.position = prepare.position;
    ASSERT_OK(SendRequest(RenameRequest(rename)));
    const auto response = json::parse(GetResponse());
    ASSERT_TRUE(response.contains("result")) << response;
    EXPECT_EQ(response["result"]["changes"].at(uri).size(), 5);
  }
  ASSERT_OK(SendRequest(PrepareRenameRequest(prepare)));
  GetResponse();
  ASSERT_OK(verible::file::SetContents(other.filename(),
                                       "package updated; endpackage\n"));
  ASSERT_OK(SendRequest(RenameRequest(rename)));
  const auto error = json::parse(GetResponse());
  EXPECT_FALSE(error.contains("result"));
  EXPECT_EQ(error["error"]["code"], -32803);
}

TEST_F(VerilogLanguageServerSymbolTableTest, RenameTestPackageDistinction) {
  // Create sample file and make sure diagnostics do not have errors
  std::string file_uri =
      PathToLSPUri(std::string_view(root_dir + "/rename.sv"));
  verible::lsp::RenameParams params;
  params.position.line = 7;
  params.position.character = 15;
  params.textDocument.uri = file_uri;
  params.newName = "foobaz";
  std::string renamesv =
      "package foo;\n"
      "    class foobar;\n"
      "        bar::foobar baz;\n"
      "    endclass;\n"
      "endpackage;\n"
      "package bar;\n"
      "    class foobar;\n"
      "        foo::foobar baz;\n"
      "    endclass;\n"
      "endpackage;\n";
  std::string_view filelist_content = "rename.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      root_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_foo(root_dir, renamesv,
                                                          "rename.sv");

  const std::string mini_module = DidOpenRequest(file_uri, renamesv);
  ASSERT_OK(SendRequest(mini_module));

  const json diagnostics = json::parse(GetResponse());
  EXPECT_EQ(diagnostics["method"], "textDocument/publishDiagnostics")
      << "textDocument/publishDiagnostics not received";
  EXPECT_EQ(diagnostics["params"]["uri"],
            PathToLSPUri(verible::lsp::LSPUriToPath(file_uri)))
      << "Diagnostics for invalid file";

  // Complaints about package and file names
  EXPECT_EQ(diagnostics["params"]["diagnostics"].size(), 2)
      << "The test file has errors";
  std::string request = RenameRequest(params);
  ASSERT_OK(SendRequest(request));

  const json response = json::parse(GetResponse());
  EXPECT_EQ(response["result"]["changes"].size(), 1)
      << "Invalid result size for id:  ";
  EXPECT_EQ(response["result"]["changes"][file_uri].size(), 2)
      << "Invalid result size for id:  ";
}

// Tests correctness of Language Server shutdown request
TEST_F(VerilogLanguageServerTest, ShutdownTest) {
  const std::string_view shutdown_request =
      R"({"jsonrpc":"2.0", "id":100, "method":"shutdown","params":{}})";

  ASSERT_OK(SendRequest(shutdown_request));

  const json response = json::parse(GetResponse());
  EXPECT_EQ(response["id"], 100);
}

}  // namespace
}  // namespace verilog
