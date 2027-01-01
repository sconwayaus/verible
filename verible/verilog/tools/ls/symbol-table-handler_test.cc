// Copyright 2017-2023 The Verible Authors.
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

#include "verible/verilog/tools/ls/symbol-table-handler.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/flags/reflection.h"
#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "verible/common/lsp/lsp-file-utils.h"
#include "verible/common/lsp/lsp-protocol.h"
#include "verible/common/lsp/lsp-text-buffer.h"
#include "verible/common/util/file-util.h"
#include "verible/verilog/analysis/module-instantiation.h"
#include "verible/verilog/analysis/symbol-table.h"
#include "verible/verilog/analysis/verilog-project.h"
#include "verible/verilog/tools/ls/lsp-parse-buffer.h"

ABSL_DECLARE_FLAG(std::string, file_list_path);

namespace verilog {
namespace {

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

class SymbolTableHandlerTest : public ::testing::Test {
 protected:
  void SetUp() final {
    sources_dir = verible::file::JoinPath(
        ::testing::TempDir(),
        ::testing::UnitTest::GetInstance()->current_test_info()->name());
    const absl::Status status = verible::file::CreateDir(sources_dir);
    ASSERT_TRUE(status.ok()) << status;
  }

  void TearDown() final { std::filesystem::remove(sources_dir); }

  std::string sources_dir;
};

// Tests the behavior of SymbolTableHandler for not existing directory.
TEST_F(SymbolTableHandlerTest, InitializationNoRoot) {
  std::shared_ptr<VerilogProject> project = std::make_shared<VerilogProject>(
      "non-existing-root", std::vector<std::string>());

  SymbolTableHandler symbol_table_handler;

  symbol_table_handler.SetProject(project);
}

// Tests the behavior of SymbolTableHandler for an empty directory.
TEST_F(SymbolTableHandlerTest, EmptyDirectoryProject) {
  std::shared_ptr<VerilogProject> project =
      std::make_shared<VerilogProject>(sources_dir, std::vector<std::string>());

  SymbolTableHandler symbol_table_handler;

  symbol_table_handler.SetProject(project);

  symbol_table_handler.BuildProjectSymbolTable();
}

TEST_F(SymbolTableHandlerTest, NullVerilogProject) {
  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(nullptr);
}

TEST_F(SymbolTableHandlerTest, InvalidFileListSyntax) {
  const verible::file::testing::ScopedTestFile filelist(sources_dir, "@@",
                                                        "verible.filelist");

  std::shared_ptr<VerilogProject> project =
      std::make_shared<VerilogProject>(sources_dir, std::vector<std::string>());

  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  symbol_table_handler.BuildProjectSymbolTable();
}

TEST_F(SymbolTableHandlerTest, LoadFileList) {
  std::string_view filelist_content =
      "a.sv\n"
      "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(sources_dir,
                                                        kSampleModuleB, "b.sv");

  std::shared_ptr<VerilogProject> project =
      std::make_shared<VerilogProject>(sources_dir, std::vector<std::string>{});

  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  std::vector<absl::Status> diagnostics =
      symbol_table_handler.BuildProjectSymbolTable();
  ASSERT_EQ(diagnostics.size(), 0);
}

TEST_F(SymbolTableHandlerTest, FileListWithNonExistingFile) {
  std::string_view filelist_content =
      "a.sv\n"
      "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");

  std::shared_ptr<VerilogProject> project =
      std::make_shared<VerilogProject>(sources_dir, std::vector<std::string>{});

  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  std::vector<absl::Status> diagnostics =
      symbol_table_handler.BuildProjectSymbolTable();
  ASSERT_EQ(diagnostics.size(), 1);
}

TEST_F(SymbolTableHandlerTest, MissingFileList) {
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(sources_dir,
                                                        kSampleModuleB, "b.sv");

  std::shared_ptr<VerilogProject> project =
      std::make_shared<VerilogProject>(sources_dir, std::vector<std::string>{});

  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  std::vector<absl::Status> diagnostics =
      symbol_table_handler.BuildProjectSymbolTable();
  ASSERT_EQ(diagnostics.size(), 0);
}

TEST_F(SymbolTableHandlerTest, DefinitionNotTrackedFile) {
  std::string_view filelist_content =
      "a.sv\n"
      "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(sources_dir,
                                                        kSampleModuleB, "b.sv");

  std::shared_ptr<VerilogProject> project =
      std::make_shared<VerilogProject>(sources_dir, std::vector<std::string>{});

  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  verible::lsp::DefinitionParams gotorequest;
  gotorequest.textDocument.uri = "file://b.sv";
  gotorequest.position.line = 2;
  gotorequest.position.character = 17;

  std::vector<absl::Status> diagnostics =
      symbol_table_handler.BuildProjectSymbolTable();

  verilog::BufferTrackerContainer parsed_buffers;
  parsed_buffers.FindBufferTrackerOrNull(gotorequest.textDocument.uri);
  EXPECT_EQ(
      parsed_buffers.FindBufferTrackerOrNull(gotorequest.textDocument.uri),
      nullptr);

  std::vector<verible::lsp::Location> location =
      symbol_table_handler.FindDefinitionLocation(gotorequest, parsed_buffers);
  EXPECT_EQ(location.size(), 0);
}

TEST_F(SymbolTableHandlerTest, FindReferencesToPackageEnumConstant) {
  constexpr std::string_view package_source = R"(package state_pkg;
  typedef enum logic {IDLE, BUSY} state_t;
endpackage
package public_state_pkg;
  import state_pkg::*;
  export state_pkg::state_t, state_pkg::IDLE;
endpackage
)";
  constexpr std::string_view consumer_source = R"(module wildcard_user;
  import state_pkg::*;
  state_t state;
  assign state = IDLE;
endmodule
module explicit_user;
  import state_pkg::state_t, state_pkg::IDLE;
  state_t state;
  assign state = IDLE;
endmodule
module qualified_user;
  state_pkg::state_t state;
  assign state = state_pkg::IDLE;
endmodule
module reexport_user;
  import public_state_pkg::state_t;
  state_t state;
  assign state = public_state_pkg::IDLE;
endmodule
)";
  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, "consumers.sv\nstate_pkg.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile package(
      sources_dir, package_source, "state_pkg.sv");
  const verible::file::testing::ScopedTestFile consumers(
      sources_dir, consumer_source, "consumers.sv");
  const std::string package_uri =
      verible::lsp::PathToLSPUri(sources_dir + "/state_pkg.sv");
  const std::string consumer_uri =
      verible::lsp::PathToLSPUri(sources_dir + "/consumers.sv");

  SymbolTableHandler handler;
  handler.SetProject(std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>{}));
  BufferTrackerContainer buffers;
  buffers.AddChangeListener(handler.CreateBufferTrackerListener());
  verible::lsp::EditTextBuffer package_buffer(package_source);
  verible::lsp::EditTextBuffer consumer_buffer(consumer_source);
  buffers.GetSubscriptionCallback()(package_uri, &package_buffer);
  buffers.GetSubscriptionCallback()(consumer_uri, &consumer_buffer);
  EXPECT_TRUE(handler.BuildProjectSymbolTable().empty());

  const std::vector<verible::lsp::Location> expected = {
      {{package_uri}, {{1, 22}, {1, 26}}},
      {{package_uri}, {{5, 40}, {5, 44}}},
      {{consumer_uri}, {{3, 17}, {3, 21}}},
      {{consumer_uri}, {{6, 40}, {6, 44}}},
      {{consumer_uri}, {{8, 17}, {8, 21}}},
      {{consumer_uri}, {{12, 28}, {12, 32}}},
      {{consumer_uri}, {{17, 35}, {17, 39}}},
  };
  const auto same_location = [](const auto &left, const auto &right) {
    return left.uri == right.uri &&
           left.range.start.line == right.range.start.line &&
           left.range.start.character == right.range.start.character &&
           left.range.end.line == right.range.end.line &&
           left.range.end.character == right.range.end.character;
  };
  for (const auto &cursor : expected) {
    SCOPED_TRACE(cursor.uri + " line " +
                 std::to_string(cursor.range.start.line));
    verible::lsp::ReferenceParams params;
    params.textDocument.uri = cursor.uri;
    params.position = cursor.range.start;
    const auto definitions = handler.FindDefinitionLocation(params, buffers);
    ASSERT_EQ(definitions.size(), 1);
    EXPECT_TRUE(same_location(definitions.front(), expected.front()));

    const auto references = handler.FindReferencesLocations(params, buffers);
    ASSERT_EQ(references.size(), expected.size());
    for (const auto &location : expected) {
      EXPECT_EQ(std::count_if(references.begin(), references.end(),
                              [&](const auto &reference) {
                                return same_location(reference, location);
                              }),
                1);
    }
  }
}

TEST_F(SymbolTableHandlerTest,
       FindRenamableRangeAtCursorReturnsNullUntrackedFile) {
  std::string_view filelist_content = "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(sources_dir,
                                                        kSampleModuleB, "b.sv");
  verible::lsp::PrepareRenameParams parameters;
  parameters.textDocument.uri =
      verible::lsp::PathToLSPUri(sources_dir + "/c.sv");
  parameters.position.line = 1;
  parameters.position.character = 11;

  std::shared_ptr<VerilogProject> project = std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>(), "");
  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  verilog::BufferTrackerContainer parsed_buffers;
  parsed_buffers.AddChangeListener(
      symbol_table_handler.CreateBufferTrackerListener());

  // Add trackers for the files we're going to process - normally done by the
  // LSP but we don't have one
  auto a_buffer = verible::lsp::EditTextBuffer(kSampleModuleA);
  parsed_buffers.GetSubscriptionCallback()(
      verible::lsp::PathToLSPUri(sources_dir + "/a.sv"), &a_buffer);
  symbol_table_handler.BuildProjectSymbolTable();
  ASSERT_FALSE(parsed_buffers.FindBufferTrackerOrNull(
                   parameters.textDocument.uri) != nullptr);

  std::optional<verible::lsp::Range> edit_range =
      symbol_table_handler.FindRenameableRangeAtCursor(parameters,
                                                       parsed_buffers);
  ASSERT_FALSE(edit_range.has_value());
}

// TODO(hzeller): In the test as written, this should not work, as 'vara'
// is of type module a, so it should complain about a null definition. However,
// the renamable range actually returns something useful.
// (verify: is this #1678 fixing it ?)
TEST_F(SymbolTableHandlerTest,
       FindRenamableRangeAtCursorReturnsNullDefinitionUnknown) {
  std::string_view filelist_content = "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(sources_dir,
                                                        kSampleModuleB, "b.sv");
  verible::lsp::PrepareRenameParams parameters;
  parameters.textDocument.uri =
      verible::lsp::PathToLSPUri(sources_dir + "/b.sv");
  parameters.position.line = 3;  // pointing to 'vara'
  parameters.position.character = 5;

  std::shared_ptr<VerilogProject> project = std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>(), "");
  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  verilog::BufferTrackerContainer parsed_buffers;
  parsed_buffers.AddChangeListener(
      symbol_table_handler.CreateBufferTrackerListener());

  // Add trackers for the files we're going to process - normally done by the
  // LSP but we don't have one
  auto b_buffer = verible::lsp::EditTextBuffer(kSampleModuleB);
  parsed_buffers.GetSubscriptionCallback()(parameters.textDocument.uri,
                                           &b_buffer);
  symbol_table_handler.BuildProjectSymbolTable();
  ASSERT_TRUE(parsed_buffers.FindBufferTrackerOrNull(
                  parameters.textDocument.uri) != nullptr);

  std::optional<verible::lsp::Range> edit_range =
      symbol_table_handler.FindRenameableRangeAtCursor(parameters,
                                                       parsed_buffers);

  // This was ASSERT_FALSE(), but in fact we get the range of 'vara' back,
  // and renaming that actually works. TODO: Check intent of this test.
  ASSERT_TRUE(edit_range.has_value());
}

TEST_F(SymbolTableHandlerTest, FindRenamableRangeAtCursorReturnsLocation) {
  std::string_view filelist_content =
      "a.sv\n"
      "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(sources_dir,
                                                        kSampleModuleB, "b.sv");
  verible::lsp::PrepareRenameParams parameters;
  parameters.textDocument.uri =
      verible::lsp::PathToLSPUri(sources_dir + "/a.sv");
  parameters.position.line = 1;
  parameters.position.character = 11;

  std::shared_ptr<VerilogProject> project = std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>(), "");
  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  verilog::BufferTrackerContainer parsed_buffers;
  parsed_buffers.AddChangeListener(
      symbol_table_handler.CreateBufferTrackerListener());

  // Add trackers for the files we're going to process - normally done by the
  // LSP but we don't have one
  auto a_buffer = verible::lsp::EditTextBuffer(kSampleModuleA);
  parsed_buffers.GetSubscriptionCallback()(parameters.textDocument.uri,
                                           &a_buffer);
  symbol_table_handler.BuildProjectSymbolTable();
  ASSERT_TRUE(parsed_buffers.FindBufferTrackerOrNull(
                  parameters.textDocument.uri) != nullptr);

  std::optional<verible::lsp::Range> edit_range =
      symbol_table_handler.FindRenameableRangeAtCursor(parameters,
                                                       parsed_buffers);
  ASSERT_TRUE(edit_range.has_value());
  if (edit_range.has_value()) {  // Access after test. Makes .clang-tidy happy
    EXPECT_EQ(edit_range.value().start.line, 1);
    EXPECT_EQ(edit_range.value().start.character, 9);
  }
}
TEST_F(SymbolTableHandlerTest,
       FindRenameLocationsAndCreateEditsReturnsLocationsTest) {
  std::string_view filelist_content =
      "a.sv\n"
      "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(sources_dir,
                                                        kSampleModuleB, "b.sv");
  verible::lsp::RenameParams parameters;
  parameters.textDocument.uri =
      verible::lsp::PathToLSPUri(sources_dir + "/a.sv");
  parameters.position.line = 1;
  parameters.position.character = 11;
  parameters.newName = "aaa";

  std::shared_ptr<VerilogProject> project = std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>(), "");
  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  verilog::BufferTrackerContainer parsed_buffers;
  parsed_buffers.AddChangeListener(
      symbol_table_handler.CreateBufferTrackerListener());

  // Add trackers for the files we're going to process - normally done by the
  // LSP but we don't have one
  auto a_buffer = verible::lsp::EditTextBuffer(kSampleModuleA);
  parsed_buffers.GetSubscriptionCallback()(parameters.textDocument.uri,
                                           &a_buffer);
  symbol_table_handler.BuildProjectSymbolTable();
  ASSERT_TRUE(parsed_buffers.FindBufferTrackerOrNull(
                  parameters.textDocument.uri) != nullptr);

  verible::lsp::WorkspaceEdit edit_range =
      symbol_table_handler.FindRenameLocationsAndCreateEdits(parameters,
                                                             parsed_buffers);
  EXPECT_EQ(edit_range.changes[parameters.textDocument.uri].size(), 2);
  EXPECT_EQ(
      edit_range.changes[verible::lsp::PathToLSPUri(sources_dir + "/b.sv")]
          .size(),
      1);
}

TEST_F(SymbolTableHandlerTest,
       FindRenameLocationsAndCreateEditsReturnsLocationsOnDirtyFilesTest) {
  std::string_view filelist_content =
      "a.sv\n"
      "b.sv\n";

  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const verible::file::testing::ScopedTestFile module_a(sources_dir,
                                                        kSampleModuleA, "a.sv");
  const verible::file::testing::ScopedTestFile module_b(sources_dir,
                                                        kSampleModuleB, "b.sv");
  verible::lsp::RenameParams parameters;
  parameters.textDocument.uri =
      verible::lsp::PathToLSPUri(sources_dir + "/a.sv");
  parameters.position.line = 1;
  parameters.position.character = 11;
  parameters.newName = "aaa";

  std::shared_ptr<VerilogProject> project = std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>(), "");
  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  verilog::BufferTrackerContainer parsed_buffers;
  parsed_buffers.AddChangeListener(
      symbol_table_handler.CreateBufferTrackerListener());

  // Add trackers for the files we're going to process - normally done by the
  // LSP but we don't have one
  auto a_buffer = verible::lsp::EditTextBuffer(kSampleModuleA);
  parsed_buffers.GetSubscriptionCallback()(parameters.textDocument.uri,
                                           &a_buffer);
  symbol_table_handler.BuildProjectSymbolTable();
  ASSERT_TRUE(parsed_buffers.FindBufferTrackerOrNull(
                  parameters.textDocument.uri) != nullptr);

  verible::lsp::WorkspaceEdit edit_range =
      symbol_table_handler.FindRenameLocationsAndCreateEdits(parameters,
                                                             parsed_buffers);
  EXPECT_EQ(edit_range.changes[parameters.textDocument.uri].size(), 2);
  EXPECT_EQ(
      edit_range.changes[verible::lsp::PathToLSPUri(sources_dir + "/b.sv")]
          .size(),
      1);

  parameters.newName = "bbb";

  edit_range = symbol_table_handler.FindRenameLocationsAndCreateEdits(
      parameters, parsed_buffers);
  EXPECT_EQ(edit_range.changes[parameters.textDocument.uri].size(), 2);
  EXPECT_EQ(
      edit_range.changes[verible::lsp::PathToLSPUri(sources_dir + "/b.sv")]
          .size(),
      1);
}

class RenameTest : public SymbolTableHandlerTest {
 protected:
  void Open(std::string_view source) {
    if (uri.empty()) {
      uri = verible::lsp::PathToLSPUri(sources_dir + "/m.sv");
      handler.SetProject(std::make_shared<VerilogProject>(
          sources_dir, std::vector<std::string>(), ""));
      buffers.AddChangeListener(handler.CreateBufferTrackerListener());
    }
    auto buffer = verible::lsp::EditTextBuffer(source);
    buffer.set_last_global_version(++version);
    buffers.GetSubscriptionCallback()(uri, &buffer);
  }

  int version = 0;
  verible::lsp::WorkspaceEdit Rename(int line, int column,
                                     std::string_view name = "fresh") {
    verible::lsp::RenameParams params;
    params.textDocument.uri = uri;
    params.position = {line, column};
    params.newName = name;
    return handler.FindRenameLocationsAndCreateEdits(params, buffers, &reason);
  }

  void ApplyAndReopen(std::string_view source, const nlohmann::json &changes) {
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    std::string edited(source);
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      size_t offset = 0;
      for (int line = 0; line < it->range.start.line; ++line)
        offset = edited.find('\n', offset) + 1;
      offset += it->range.start.character;
      ASSERT_EQ(it->range.start.line, it->range.end.line);
      edited.replace(offset,
                     it->range.end.character - it->range.start.character,
                     it->newText);
    }
    Open(edited);
    ASSERT_NE(handler.GetSnapshot(), nullptr);
  }

  std::string reason;
  std::string uri;
  SymbolTableHandler handler;
  BufferTrackerContainer buffers;
};

TEST_F(RenameTest, VerificationNames) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  constexpr std::string_view source = R"(module m(input logic clk, data);
sequence seq(logic value);
  value;
endsequence : seq
property prop(logic arg);
  @(posedge clk) seq(.value(arg));
endproperty : prop
check_ok: assert property (prop(.arg(data)));
covergroup cg @(posedge clk);
  point_a: coverpoint data { bins high = {1}; }
  point_b: coverpoint clk;
  pair_ab: cross point_a, point_b { bins both = binsof(point_a.high); }
endgroup : cg
cg group_handle = new;
endmodule
module caller;
  m dut();
  initial begin
    $assertoff(0, dut.check_ok);
    $display(dut.group_handle.pair_ab.get_coverage());
  end
endmodule
module unrelated;
  logic seq, prop, value, arg, check_ok, cg, point_a, pair_ab, high;
endmodule
)";
  struct Occurrence {
    int line;
    int column;
  };
  const auto check = [&](std::string_view name,
                         std::vector<Occurrence> occurrences) {
    SCOPED_TRACE(name);
    Open(source);
    std::vector<verible::lsp::TextEdit> expected;
    for (const auto &[line, column] : occurrences) {
      expected.push_back(
          {{{line, column}, {line, column + int(name.size())}}, "fresh"});
    }
    for (const auto &[line, column] : occurrences) {
      SCOPED_TRACE(line);
      const auto changes = Rename(line, column).changes;
      ASSERT_EQ(changes, (nlohmann::json{{uri, expected}})) << reason;
    }
    ApplyAndReopen(
        source,
        Rename(occurrences.front().line, occurrences.front().column).changes);
    for (const auto &[line, column] : occurrences) {
      const auto changes = Rename(line, column, name).changes;
      ASSERT_EQ(changes.size(), 1) << reason;
      EXPECT_EQ(changes.at(uri).size(), occurrences.size());
    }
  };
  check("seq", {{1, 9}, {3, 14}, {5, 17}});
  check("prop", {{4, 9}, {6, 14}, {7, 27}});
  check("value", {{1, 19}, {2, 2}, {5, 22}});
  check("arg", {{4, 20}, {5, 28}, {7, 33}});
  check("check_ok", {{7, 0}, {18, 22}});
  check("cg", {{8, 11}, {12, 11}, {13, 0}});
  check("point_a", {{9, 2}, {11, 17}, {11, 55}});
  check("pair_ab", {{11, 2}, {19, 30}});
  check("high", {{9, 34}, {11, 63}});
  Open(source);
  EXPECT_TRUE(Rename(9, 2, "point_b").changes.empty());
  EXPECT_TRUE(Rename(1, 9, "prop").changes.empty());
  EXPECT_TRUE(Rename(4, 20, "prop").changes.empty());
  EXPECT_TRUE(Rename(1, 19, "seq").changes.empty());
  EXPECT_TRUE(Rename(7, 0, "cg").changes.empty());
  EXPECT_TRUE(Rename(8, 11, "check_ok").changes.empty());
  EXPECT_TRUE(Rename(11, 2, "point_b").changes.empty());
}

TEST_F(RenameTest, VerificationConstraints) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(class base;
  rand int data;
  constraint limits { data > 0; }
endclass
class child extends base;
  function void disable_limit();
    limits.constraint_mode(0);
  endfunction
endclass
module m;
  child obj;
  initial obj.limits.constraint_mode(1);
endmodule
)");
  for (const auto &[line, column] :
       std::vector<std::pair<int, int>>{{2, 13}, {6, 4}, {11, 14}}) {
    auto changes = Rename(line, column).changes;
    EXPECT_EQ(changes[uri].size(), 3) << reason;
    EXPECT_TRUE(Rename(line, column, "data").changes.empty());
  }
}

TEST_F(RenameTest, VerificationConstraintFamily) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  constexpr std::string_view source = R"(class base;
  rand int data;
  constraint limits { data > 0; }
endclass
class child extends base;
  constraint limits { data < 10; }
  function void configure();
    super.limits.constraint_mode(0);
    limits.constraint_mode(1);
  endfunction
endclass
class sibling extends base;
  constraint reserved_name { data > 1; }
endclass
class unrelated;
  constraint limits { 1; }
endclass
)";
  Open(source);
  for (const auto &[line, column] :
       std::vector<std::pair<int, int>>{{2, 13}, {5, 13}, {7, 10}, {8, 4}}) {
    auto changes = Rename(line, column).changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    ASSERT_EQ(changes[uri].size(), 4);
    EXPECT_EQ(changes[uri][0]["range"]["start"]["line"], 2);
    EXPECT_EQ(changes[uri][1]["range"]["start"]["line"], 5);
    EXPECT_EQ(changes[uri][2]["range"]["start"]["line"], 7);
    EXPECT_EQ(changes[uri][3]["range"]["start"]["line"], 8);
    EXPECT_TRUE(Rename(line, column, "reserved_name").changes.empty());
    ApplyAndReopen(source, changes);
    EXPECT_EQ(Rename(line, column, "limits").changes[uri].size(), 4) << reason;
    Open(source);
  }
  Open(R"(class base;
  constraint limits { 1; }
endclass
class child extends missing;
  constraint limits { 0; }
endclass
)");
  EXPECT_TRUE(Rename(1, 13).changes.empty());
  EXPECT_TRUE(Rename(4, 13).changes.empty());
}

TEST_F(RenameTest, VerificationExplicitCoverageOnly) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(module m(input logic clk, data);
  covergroup cg @(posedge clk);
    coverpoint data;
    point_a: coverpoint clk { bins high = {1}; bins low = {0}; }
    pair_ab: cross data, point_a { bins both = binsof(point_a.high); }
  endgroup
endmodule
)");
  EXPECT_TRUE(Rename(4, 19).changes.empty());
  EXPECT_TRUE(Rename(3, 4, "data").changes.empty());
  EXPECT_TRUE(Rename(3, 36, "low").changes.empty());
  EXPECT_TRUE(Rename(3, 4, "sample").changes.empty());
  EXPECT_TRUE(Rename(0, 26).changes.empty()) << reason;
}

TEST_F(RenameTest, VerificationSharedHeader) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(
      sources_dir, "property sampled; prop; endproperty\n", "use.svh");
  Open(R"(module m;
  property prop; 1; endproperty
  `include "use.svh"
endmodule
module n;
  property prop; 1; endproperty
  `include "use.svh"
endmodule
)");
  EXPECT_TRUE(Rename(1, 11).changes.empty());
  EXPECT_TRUE(Rename(5, 11).changes.empty());
  Open(R"(module m;
  property prop; 1; endproperty
  `include "use.svh"
endmodule
)");
  const auto changes = Rename(1, 11).changes;
  ASSERT_EQ(changes.size(), 2) << reason;
  EXPECT_EQ(changes.at(verible::lsp::PathToLSPUri(header.filename())).size(),
            1);
}

TEST_F(RenameTest, VerificationCoverageNamespaces) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(class monitor;
  int data;
  covergroup cg;
    first: coverpoint data { bins active = {1}; }
    second: coverpoint data { bins active = {2}; }
    pair_ab: cross first, second {
      bins hit = binsof(first.active) && binsof(second);
    }
  endgroup : cg
  function void read();
    $display(cg.first.get_coverage());
  endfunction
endclass
)");
  EXPECT_EQ(Rename(2, 13).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(3, 4).changes[uri].size(), 4) << reason;
  EXPECT_EQ(Rename(4, 4).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(6, 30).changes[uri].size(), 2) << reason;
  EXPECT_EQ(Rename(4, 35).changes[uri].size(), 1) << reason;
  EXPECT_EQ(Rename(6, 11).changes[uri].size(), 1) << reason;
  EXPECT_TRUE(Rename(3, 4, "second").changes.empty());
}

TEST_F(RenameTest, VerificationPackageImports) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(package defs;
  sequence seq(logic value); value; endsequence : seq
endpackage
module caller(input logic value);
  import defs::seq;
  assert property (seq(.value(value)));
endmodule
module other;
  import defs::*;
  assert property (seq(1));
  logic taken;
endmodule
)");
  EXPECT_EQ(Rename(4, 15).changes[uri].size(), 5) << reason;
  EXPECT_EQ(Rename(5, 24).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(5, 30).changes[uri].size(), 2) << reason;
  EXPECT_TRUE(Rename(1, 11, "taken").changes.empty());
}

TEST_F(RenameTest, VerificationAmbiguousReferences) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  const auto reject = [&](int line, int column) {
    verible::lsp::PrepareRenameParams prepare;
    prepare.textDocument.uri = uri;
    prepare.position = {line, column};
    EXPECT_FALSE(handler.FindRenameableRangeAtCursor(prepare, buffers));
    EXPECT_TRUE(Rename(line, column).changes.empty());
  };
  Open(R"(module m;
  sequence seq(logic value); value; endsequence
  property prop(logic arg); seq(.value(arg)); endproperty
  check_ok: assert property (prop(.arg(1)));
endmodule
module caller;
  initial $assertoff(0, missing.check_ok);
  assert property (missing.prop(.arg(1)));
  assert property (missing.seq(.value(1)));
endmodule
)");
  reject(1, 11);
  reject(1, 21);
  reject(2, 11);
  reject(2, 22);
  reject(3, 2);
  Open(R"(module m(input logic clk, data);
  covergroup cg;
    point_a: coverpoint data { bins high = {1}; }
    point_b: coverpoint clk;
    pair_ab: cross point_a, point_b { bins both = binsof(missing.high); }
  endgroup
  missing::cg handle;
  initial $display(handle.pair_ab.get_coverage(), handle.point_a.get_coverage());
endmodule
)");
  reject(1, 13);
  reject(2, 4);
  reject(2, 36);
  reject(4, 4);
  Open(R"(class base;
  constraint limits { 1; }
endclass
module m;
  missing obj;
  initial obj.limits.constraint_mode(0);
endmodule
)");
  reject(1, 13);
  Open(R"(class base;
  extern constraint limits;
endclass
constraint base::limits { 1; }
)");
  reject(1, 20);
  reject(3, 17);
}

TEST_F(RenameTest, VerificationRequiresCompleteProject) {
  Open(R"(module m;
  property prop; 1; endproperty
  check_ok: assert property (prop);
endmodule
)");
  EXPECT_TRUE(Rename(1, 11).changes.empty());
  EXPECT_TRUE(Rename(2, 2).changes.empty());
  const verible::file::testing::ScopedTestFile list(
      sources_dir, "m.sv\nmissing.sv\n", "verible.filelist");
  EXPECT_TRUE(Rename(1, 11).changes.empty());
  EXPECT_TRUE(Rename(2, 2).changes.empty());
}

TEST_F(RenameTest, VerificationRenameRechecksCaller) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\nclient.sv\n",
                            "verible.filelist");
  const ScopedTestFile client(sources_dir, R"(module client;
  assert property (defs::seq(.value(1)));
endmodule
)",
                              "client.sv");
  Open(R"(package defs;
  sequence seq(logic value); value; endsequence
endpackage
)");
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {1, 21};
  ASSERT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
  ASSERT_TRUE(verible::file::SetContents(client.filename(), R"(module client;
  assert property (missing::seq(.value(1)));
endmodule
)")
                  .ok());
  EXPECT_TRUE(Rename(1, 21).changes.empty());
}

TEST_F(RenameTest, VerificationRejectsUnresolvedUses) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(module m;
  sequence seq(logic value); value; endsequence
  assert property (seq(.value(1)));
  assert property (missing(.value(0)));
endmodule
)");
  EXPECT_TRUE(Rename(1, 21).changes.empty());
  EXPECT_TRUE(Rename(2, 24).changes.empty());
  Open(R"(module m;
  property prop; 1; endproperty : wrong
  assert property (prop);
endmodule
)");
  EXPECT_TRUE(Rename(1, 11).changes.empty());
  EXPECT_TRUE(Rename(2, 19).changes.empty());
}

TEST_F(RenameTest, MacroEditsReparseAndKeepBindings) {
  const std::string source =
      "`define ADD(x) (x + x)\n"
      "module m; logic x;\n"
      "localparam A = `ADD(2);\n"
      "`undef ADD\n"
      "`define ADD(x) (x + 1)\n"
      "localparam B = `ADD(3);\n"
      "endmodule\n";
  Open(source);
  const auto apply = [&](const nlohmann::json &changes) {
    std::string result = source;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      size_t offset = 0;
      for (int line = 0; line < it->range.start.line; ++line)
        offset = result.find('\n', offset) + 1;
      result.replace(offset + it->range.start.character,
                     it->range.end.character - it->range.start.character,
                     it->newText);
    }
    return result;
  };
  const auto names = Rename(2, 16, "PLUS").changes;
  const auto arguments = Rename(0, 16, "value").changes;
  ASSERT_EQ(names.size(), 1);
  ASSERT_EQ(arguments.size(), 1);
  const auto renamed = apply(names);
  EXPECT_EQ(renamed,
            "`define PLUS(x) (x + x)\n"
            "module m; logic x;\n"
            "localparam A = `PLUS(2);\n"
            "`undef PLUS\n"
            "`define ADD(x) (x + 1)\n"
            "localparam B = `ADD(3);\n"
            "endmodule\n");
  Open(renamed);
  ASSERT_TRUE(
      buffers.FindBufferTrackerOrNull(uri)->current()->parsed_successfully());
  EXPECT_EQ(Rename(2, 16, "NEW").changes.at(uri).size(), 3);
  EXPECT_EQ(Rename(5, 16).changes.at(uri).size(), 2);
  const auto changed = apply(arguments);
  EXPECT_EQ(changed, "`define ADD(value) (value + value)\n" +
                         source.substr(source.find('\n') + 1));
  Open(changed);
  ASSERT_TRUE(
      buffers.FindBufferTrackerOrNull(uri)->current()->parsed_successfully());
  EXPECT_EQ(Rename(0, 20, "x").changes.at(uri).size(), 3);
  EXPECT_EQ(Rename(4, 12).changes.at(uri).size(), 2);
}

TEST_F(RenameTest, MacroConditionalAndNestedInvocation) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "+define+FEATURE=1\nm.sv\n",
                            "verible.filelist");
  Open(
      "`define W 1\n"
      "`ifndef W\n`define OTHER 0\n"
      "`elsif W\n"
      "module m; localparam A = `F(`W); endmodule\n"
      "`endif\n");
  const auto changes = Rename(3, 7).changes;
  ASSERT_EQ(changes.size(), 1) << reason;
  ASSERT_EQ(changes.at(uri).size(), 4);
  EXPECT_EQ(changes.at(uri)[3]["range"]["start"]["character"], 29);
  EXPECT_TRUE(Rename(0, 8, "FEATURE").changes.empty());
  EXPECT_TRUE(Rename(0, 8, "F").changes.empty());
  EXPECT_TRUE(Rename(0, 8, "module").changes.empty());
  Open(
      "`define W 1\n`ifdef FEATURE\n`define X 2\n`else\n`define W 2\n`endif\n");
  EXPECT_TRUE(Rename(0, 8).changes.empty());
}

TEST_F(RenameTest, MacroArgumentWithKeywordSpelling) {
  Open("`define DOUBLE(type) ((type)+(type))\nmodule m; endmodule\n");
  const int columns[] = {15, 23, 30};
  for (int column : columns) {
    const auto changes = Rename(0, column, "xyz").changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    ASSERT_EQ(edits.size(), 3);
    for (size_t i = 0; i < edits.size(); ++i) {
      EXPECT_EQ(edits[i].range.start.line, 0);
      EXPECT_EQ(edits[i].range.start.character, columns[i]);
      EXPECT_EQ(edits[i].range.end.character, columns[i] + 4);
      EXPECT_EQ(edits[i].newText, "xyz");
    }
  }
  EXPECT_EQ(Rename(0, 15, "ifdef").changes.at(uri).size(), 3);
}

TEST_F(RenameTest, MacroNameRejectsCompilerDirectives) {
  Open("`define WIDTH 8\nmodule m; localparam A = `WIDTH; endmodule\n");
  const char *reserved[] = {
      "begin_keywords",
      "celldefine",
      "default_nettype",
      "define",
      "else",
      "elsif",
      "end_keywords",
      "endcelldefine",
      "endif",
      "ifdef",
      "ifndef",
      "include",
      "line",
      "nounconnected_drive",
      "pragma",
      "resetall",
      "timescale",
      "unconnected_drive",
      "undef",
      "undefineall",
      "__FILE__",
      "__LINE__",
  };
  for (const auto &[line, column] : {std::pair{0, 8}, std::pair{1, 27}}) {
    for (const char *name : reserved) {
      EXPECT_TRUE(Rename(line, column, name).changes.empty()) << name;
      EXPECT_FALSE(reason.empty()) << name;
    }
    const auto changes = Rename(line, column, "SIZE").changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    ASSERT_EQ(edits.size(), 2);
    EXPECT_EQ(edits[0].range.start.line, 0);
    EXPECT_EQ(edits[1].range.start.line, 1);
    EXPECT_EQ(edits[0].newText, "SIZE");
    EXPECT_EQ(edits[1].newText, "SIZE");
  }
}

TEST_F(RenameTest, MacroRenameAfterUndefineall) {
  Open(
      "`define WIDTH 8\n"
      "`undefineall\n"
      "`ifndef WIDTH\n"
      "`define ACTIVE 1\n"
      "`endif\n"
      "`ifdef WIDTH\n"
      "`define DEAD 1\n"
      "`endif\n"
      "module m; localparam A = `ACTIVE; endmodule\n");
  EXPECT_TRUE(Rename(6, 8, "NEW").changes.empty());
  const auto changes = Rename(3, 8, "ENABLED").changes;
  ASSERT_EQ(changes.size(), 1) << reason;
  const auto edits = changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
  ASSERT_EQ(edits.size(), 2);
  EXPECT_EQ(edits[0].range.start.line, 3);
  EXPECT_EQ(edits[1].range.start.line, 8);
  EXPECT_EQ(edits[0].newText, "ENABLED");
  EXPECT_EQ(edits[1].newText, "ENABLED");
}

TEST_F(RenameTest, RejectPartialRenamesInsideNestedExpansions) {
  for (const char *body : {"x``_suffix", "`\"x`\""}) {
    Open(std::string("`define INNER(x) ") + body +
         "\n`define OUTER(y) `INNER(y)\n"
         "module m; localparam A = `OUTER(foo); endmodule\n");
    EXPECT_TRUE(Rename(0, 8).changes.empty());
    EXPECT_TRUE(Rename(0, 14).changes.empty());
    EXPECT_TRUE(Rename(1, 8).changes.empty());
    EXPECT_TRUE(Rename(1, 14).changes.empty());
    EXPECT_TRUE(Rename(2, 27).changes.empty());
  }
}

TEST_F(RenameTest, MacroArgumentRejectsUnusedParameterCollision) {
  Open("`define F(x,y) x\nmodule m; endmodule\n");
  EXPECT_TRUE(Rename(0, 10, "y").changes.empty());
  EXPECT_FALSE(reason.empty());
  Open("`define F(x) x + 1\n`define G(x) x + 2\nmodule m; endmodule\n");
  EXPECT_EQ(Rename(0, 10, "G").changes.at(uri).size(), 2);
}

TEST_F(RenameTest, MacroUnsavedHeaderAndGuard) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "`define STALE 1\n", "defs.svh");
  Open(
      "`include \"defs.svh\"\n`include \"defs.svh\"\n"
      "module m; localparam A = `W; endmodule\n");
  const auto header_uri = verible::lsp::PathToLSPUri(header.filename());
  auto buffer = verible::lsp::EditTextBuffer(
      "`ifndef DEFS\n`define DEFS\n`define W 1\n`endif\n");
  buffer.set_last_global_version(++version);
  buffers.GetSubscriptionCallback()(header_uri, &buffer);
  const auto changes = Rename(2, 26).changes;
  ASSERT_EQ(changes.size(), 2) << reason;
  ASSERT_EQ(changes.at(header_uri).size(), 1);
  EXPECT_EQ(changes.at(header_uri)[0]["range"]["start"]["line"], 2);
  EXPECT_EQ(changes.at(uri).size(), 1);
  uri = header_uri;
  const auto from_header = Rename(2, 8).changes;
  EXPECT_EQ(from_header, changes);
  const auto guard = Rename(0, 8).changes;
  ASSERT_EQ(guard.size(), 1) << reason;
  EXPECT_EQ(guard.at(header_uri).size(), 2);
}

TEST_F(RenameTest, MacroDefinitionLifetime) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  Open(
      "`define WIDTH 8\n"
      "module m; logic WIDTH;\n"
      "localparam A = `WIDTH;\n"
      "`ifdef WIDTH\n"
      "localparam B = `WIDTH;\n"
      "`endif\n"
      "`undef WIDTH\n"
      "`define WIDTH 16\n"
      "localparam C = `WIDTH;\n"
      "endmodule\n");
  for (const int line : {0, 2, 3, 6}) {
    const auto changes = Rename(line, line == 2 ? 16 : 8).changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    ASSERT_EQ(edits.size(), 5);
    const int lines[] = {0, 2, 3, 4, 6};
    const int columns[] = {8, 16, 7, 16, 7};
    for (size_t i = 0; i < edits.size(); ++i) {
      EXPECT_EQ(edits[i].range.start.line, lines[i]);
      EXPECT_EQ(edits[i].range.start.character, columns[i]);
      EXPECT_EQ(edits[i].range.end.character, columns[i] + 5);
      EXPECT_EQ(edits[i].newText, "fresh");
    }
  }
  const auto second = Rename(8, 16).changes;
  ASSERT_EQ(second.size(), 1) << reason;
  ASSERT_EQ(second.at(uri).size(), 2);
  EXPECT_EQ(second.at(uri)[0]["range"]["start"]["line"], 7);
  EXPECT_EQ(second.at(uri)[1]["range"]["start"]["line"], 8);
}

TEST_F(RenameTest, MacroArgumentScope) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  Open(
      "`define SUM(x,y=1) ((x) + y + x) /* x */\n"
      "`define OTHER(x) x\n"
      "module m; logic x; assign x = `SUM(x,2); endmodule\n");
  for (int column : {12, 21}) {
    const auto changes = Rename(0, column).changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    ASSERT_EQ(edits.size(), 3);
    const int columns[] = {12, 21, 30};
    for (size_t i = 0; i < edits.size(); ++i) {
      EXPECT_EQ(edits[i].range.start.line, 0);
      EXPECT_EQ(edits[i].range.start.character, columns[i]);
      EXPECT_EQ(edits[i].range.end.character, columns[i] + 1);
      EXPECT_EQ(edits[i].newText, "fresh");
    }
  }
  EXPECT_TRUE(Rename(0, 12, "y").changes.empty());
}

TEST_F(RenameTest, MacroHeaderAndClosedConsumer) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\ncaller.sv\n",
                            "verible.filelist");
  const ScopedTestFile header(sources_dir, "`define WIDTH 8\n", "defs.svh");
  const ScopedTestFile caller(
      sources_dir,
      "`include \"defs.svh\"\n"
      "module caller; localparam B = `WIDTH; endmodule\n",
      "caller.sv");
  Open("`include \"defs.svh\"\nmodule m; localparam A = `WIDTH; endmodule\n");
  const auto changes = Rename(1, 26).changes;
  ASSERT_EQ(changes.size(), 3) << reason;
  for (const auto &[path, column] : std::map<std::string, int>{
           {uri, 26},
           {verible::lsp::PathToLSPUri(header.filename()), 8},
           {verible::lsp::PathToLSPUri(caller.filename()), 31}}) {
    ASSERT_EQ(changes.at(path).size(), 1);
    const auto edit = changes.at(path).front().get<verible::lsp::TextEdit>();
    EXPECT_EQ(edit.range.start.line, column == 8 ? 0 : 1);
    EXPECT_EQ(edit.range.start.character, column);
    EXPECT_EQ(edit.range.end.character, column + 5);
    EXPECT_EQ(edit.newText, "fresh");
  }
}

TEST_F(RenameTest, RejectUnsafeMacroRenames) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  for (const auto *body : {"x``_suffix", "`\"x`\"", "logic x;", "x + fresh"}) {
    Open(std::string("`define F(x) ") + body + "\nmodule m; endmodule\n");
    EXPECT_TRUE(Rename(0, 10).changes.empty());
    EXPECT_FALSE(reason.empty());
    if (std::string_view(body) != "x + fresh") {
      EXPECT_TRUE(Rename(0, 8).changes.empty());
      EXPECT_FALSE(reason.empty());
    }
  }
  Open("`define F 1\n`define G 2\nmodule m; endmodule\n");
  EXPECT_TRUE(Rename(0, 8, "G").changes.empty());
}

TEST_F(RenameTest, MacroFileListOrderAndRecheck) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "z.sv\nm.sv\n", "verible.filelist");
  const ScopedTestFile first(sources_dir, "`define WIDTH 8\n", "z.sv");
  Open("module m; localparam A = `WIDTH; endmodule\n");
  const auto changes = Rename(0, 26).changes;
  ASSERT_EQ(changes.size(), 2) << reason;
  EXPECT_EQ(changes.at(verible::lsp::PathToLSPUri(first.filename())).size(), 1);
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {0, 26};
  ASSERT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
  ASSERT_TRUE(
      verible::file::SetContents(first.filename(), "`undef WIDTH\n").ok());
  EXPECT_TRUE(Rename(0, 26).changes.empty());
  EXPECT_FALSE(reason.empty());
}

TEST_F(RenameTest, MacroSharedHeaderRequiresOneBinding) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "localparam A = `WIDTH;\n",
                              "use.svh");
  Open(
      "`define WIDTH 8\n"
      "module m;\n`include \"use.svh\"\nendmodule\n"
      "`undef WIDTH\n`define WIDTH 16\n"
      "module n;\n`include \"use.svh\"\nendmodule\n");
  EXPECT_TRUE(Rename(0, 8).changes.empty());
  EXPECT_FALSE(reason.empty());
  EXPECT_TRUE(Rename(5, 8).changes.empty());
}

TEST_F(RenameTest, MacroStandaloneAndCapture) {
  Open("`define F(x) x + 1\nmodule m; localparam A = `F(2); endmodule\n");
  ASSERT_EQ(Rename(1, 26).changes.size(), 1) << reason;
  ASSERT_EQ(Rename(0, 13).changes.at(uri).size(), 2);
  Open("`define F 1\n`ifdef fresh\n`define G 3\n`endif\nmodule m; endmodule\n");
  EXPECT_TRUE(Rename(0, 8).changes.empty());
  Open("`define F 1\n`include \"missing.svh\"\nmodule m; endmodule\n");
  EXPECT_TRUE(Rename(0, 8).changes.empty());
}

TEST_F(RenameTest, ExplicitDeclarationAndPortLabel) {
  const verible::file::testing::ScopedTestFile list(
      sources_dir, "m.sv\ncaller.sv\n", "verible.filelist");
  const verible::file::testing::ScopedTestFile file(
      sources_dir, "module m; endmodule", "m.sv");
  const verible::file::testing::ScopedTestFile caller(
      sources_dir,
      "module caller; logic data;\nm inst(.data(data)); endmodule\n",
      "caller.sv");
  Open("module m(input logic data);\nlogic x; assign x = data; endmodule\n");
  const auto other = verible::lsp::PathToLSPUri(caller.filename());
  for (int line : {0, 1}) {
    auto edit = Rename(line, 21);
    ASSERT_EQ(edit.changes.size(), 2);
    ASSERT_EQ(edit.changes[uri].size(), 2);
    ASSERT_EQ(edit.changes[other].size(), 1);
    const auto label =
        edit.changes[other].front().get<verible::lsp::TextEdit>();
    EXPECT_EQ(label.range.start.line, 1);
    EXPECT_EQ(label.range.start.character, 8);
    EXPECT_EQ(label.range.end.character, 12);
    EXPECT_EQ(label.newText, "fresh");
  }
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {0, 21};
  ASSERT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
  ASSERT_TRUE(verible::file::SetContents(
                  caller.filename(),
                  "module caller; logic data;\nm inst(.data(data));\nm "
                  "inst2(.data(data)); endmodule\n")
                  .ok());
  auto updated = Rename(0, 21);
  ASSERT_EQ(updated.changes[other].size(), 2);
  EXPECT_EQ(updated.changes[other][1]["range"]["start"]["line"], 2);
  // No watcher notification reached the dispatcher since publication.
  handler.DeferAnalysis(true);
  ASSERT_TRUE(verible::file::SetContents(caller.filename(),
                                         "module caller; endmodule\n")
                  .ok());
  EXPECT_TRUE(Rename(0, 21).changes.empty());
}

TEST_F(RenameTest, SharedHeaderRequiresAgreementAcrossInclusions) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "logic x = data;\n", "caller.svh");
  Open(
      "module a; logic data;\n`include \"caller.svh\"\nendmodule\n"
      "module b; logic data;\n`include \"caller.svh\"\nendmodule\n");
  EXPECT_TRUE(Rename(0, 16).changes.empty());
  EXPECT_EQ(reason, "Source has conflicting bindings");
  Open("module a; logic data;\n`include \"caller.svh\"\nendmodule\n");
  const auto changes = Rename(0, 16).changes;
  ASSERT_EQ(changes.size(), 2) << reason;
  const auto &edits = changes.at(verible::lsp::PathToLSPUri(header.filename()));
  ASSERT_EQ(edits.size(), 1);
  EXPECT_EQ(edits.front()["newText"], "fresh");
}

TEST_F(RenameTest, LinkedDeclarationsAndHierarchicalUse) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "module m(data);\ninput data;\nwire data;\nendmodule\n"
      "module top; m u(.data());\nwire x = u.data; endmodule\n");
  for (auto [line, column] : std::vector<std::pair<int, int>>{
           {0, 9}, {1, 6}, {2, 5}, {4, 17}, {5, 11}}) {
    SCOPED_TRACE(line);
    EXPECT_EQ(Rename(line, column).changes[uri].size(), 5);
  }
}

TEST_F(RenameTest, NestedFileListUsesProjectRootAsFallback) {
  const absl::FlagSaver flags;
  absl::SetFlag(&FLAGS_file_list_path, ".vscode/verible.filelist");
  const auto dir = verible::file::JoinPath(sources_dir, ".vscode");
  ASSERT_TRUE(verible::file::CreateDir(dir).ok());
  const auto headers = verible::file::JoinPath(sources_dir, "src");
  ASSERT_TRUE(verible::file::CreateDir(headers).ok());
  {
    const verible::file::testing::ScopedTestFile list(
        dir, "+incdir+./src\n./m.sv\n./caller.sv\n", "verible.filelist");
    const verible::file::testing::ScopedTestFile header(
        headers, "`define VALUE 1\n", "defs.svh");
    Open(
        "module m; logic data; assign data = 1; endmodule\n"
        "`include \"defs.svh\"\n");
    EXPECT_TRUE(Rename(0, 17).changes.empty());
    const verible::file::testing::ScopedTestFile caller(
        sources_dir, "module top; m u(); wire x = u.data; endmodule\n",
        "caller.sv");
    auto edit = Rename(0, 17);
    EXPECT_EQ(edit.changes[uri].size(), 2) << reason;
    const auto caller_uri =
        verible::lsp::PathToLSPUri(sources_dir + "/caller.sv");
    EXPECT_EQ(edit.changes[caller_uri].size(), 1);
    // A file next to the list takes precedence, even after a fallback.
    const verible::file::testing::ScopedTestFile nearer(
        dir, "module other; endmodule\n", "caller.sv");
    edit = Rename(0, 29);
    EXPECT_EQ(edit.changes.size(), 1) << reason;
    EXPECT_EQ(edit.changes[uri].size(), 2);
  }
  std::filesystem::remove(headers);
  std::filesystem::remove(dir);
}

TEST_F(RenameTest, GuardedMacroDefinitionsAndUnrelatedAssignment) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\ncaller.sv\n",
                            "verible.filelist");
  const ScopedTestFile header(sources_dir,
                              "`ifndef GUARD\n`define GUARD\n"
                              "`define SET b = 1;\n"
                              "`define ADD(a,b) a + b\n`endif\n",
                              "macros.svh");
  const ScopedTestFile caller(sources_dir,
                              "`include \"macros.svh\"\n"
                              "module caller; int b;\n`SET\nendmodule\n",
                              "caller.sv");
  Open(
      "`include \"macros.svh\"\n"
      "module m; logic data; assign data = 1; endmodule\n");
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {1, 16};
  EXPECT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
  EXPECT_EQ(Rename(1, 16).changes[uri].size(), 2) << reason;
  EXPECT_TRUE(Rename(1, 16, "b").changes.empty());
  for (const auto *definition :
       {"`define SET data = 1;\n", "`define SET u.data = 1;\n",
        "`define SET u(.*);\n", "`define SET `OTHER\n",
        "`define SET b = 1;\n`undefineall\n",
        "`define SET b = 1;\n`define SET data = 1;\n",
        "`ifndef GUARD\n`define GUARD\n"
        "`define SET b = 1;\nlogic data;\n`endif\n",
        "`ifndef GUARD\n`define GUARD\n"
        "`define SET b = 1;\n`else\n`endif\n"}) {
    SCOPED_TRACE(definition);
    ASSERT_TRUE(verible::file::SetContents(header.filename(), definition).ok());
    EXPECT_TRUE(Rename(1, 16).changes.empty());
  }
}

TEST_F(RenameTest, InternalSignalOnlyRequiresRelevantConnections) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const auto *caller : {"missing u();", "missing u(.x(data));",
                             "missing u(.x);", "missing u(data);"}) {
    SCOPED_TRACE(caller);
    Open(std::string("module m; logic data;\n") + caller + "\nendmodule\n");
    EXPECT_EQ(
        Rename(0, 17).changes[uri].size(),
        std::string_view(caller).find("data") == std::string_view::npos ? 1 : 2)
        << reason;
  }
  Open("module m; logic data; endmodule\nmodule m; endmodule\n");
  EXPECT_TRUE(Rename(0, 17).changes.empty());
  EXPECT_NE(reason.find("Conflicting declarations of m"), std::string::npos)
      << reason;
  for (const auto *caller :
       {"missing u(.*);", "missing u(.data);", "missing u(.fresh);"}) {
    SCOPED_TRACE(caller);
    Open(std::string("module m; logic data;\n") + caller + "\nendmodule\n");
    EXPECT_TRUE(Rename(0, 17).changes.empty());
  }
}

TEST_F(RenameTest, UnrelatedPositionalInstanceDoesNotBlockPort) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "module m(input clk); missing u(clk); endmodule\n"
      "module top; m child(.clk()); endmodule\n");
  EXPECT_EQ(Rename(0, 16).changes[uri].size(), 3) << reason;
}

TEST_F(RenameTest, UnresolvedActualInAnotherModuleDoesNotBlockPort) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\ndraft.sv\n",
                            "verible.filelist");
  const ScopedTestFile draft(sources_dir,
                             "`default_nettype none\n"
                             "module draft; core u(.reset(reset)); endmodule\n",
                             "draft.sv");
  Open(
      "module fetch(input reset); wire x = !reset; endmodule\n"
      "module core(input reset); fetch u(.reset(reset)); endmodule\n");
  for (int column : {19, 37}) {
    verible::lsp::PrepareRenameParams prepare;
    prepare.textDocument.uri = uri;
    prepare.position = {0, column};
    EXPECT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
    const auto changes = Rename(0, column, "reset_in").changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    ASSERT_EQ(edits.size(), 3);
    EXPECT_EQ(edits[0].range.start.character, 19);
    EXPECT_EQ(edits[1].range.start.character, 37);
    EXPECT_EQ(edits[2].range.start.line, 1);
    EXPECT_EQ(edits[2].range.start.character, 35);
    for (const auto &edit : edits) EXPECT_EQ(edit.newText, "reset_in");
  }
  Open(
      "module fetch(input reset); endmodule\n"
      "module core(input reset); fetch u(.reset(reset));\n"
      "wire x = u.reset; endmodule\n");
  const auto hierarchical = Rename(0, 19, "reset_in").changes;
  ASSERT_EQ(hierarchical.size(), 1) << reason;
  EXPECT_EQ(hierarchical.at(uri).size(), 3);
  Open(
      "module fetch(input reset); endmodule\n"
      "module core(input reset); wire x = missing.reset; endmodule\n");
  EXPECT_TRUE(Rename(0, 19, "reset_in").changes.empty());
  Open(
      "module fetch(input reset); wire x = reset_in; endmodule\n"
      "module core(input reset); endmodule\n");
  EXPECT_TRUE(Rename(0, 19, "reset_in").changes.empty());
}

TEST_F(RenameTest, AmbiguousInstanceCanUsePortAsImplicitActual) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  verible::lsp::PrepareRenameParams prepare;
  prepare.position = {0, 18};
  for (const auto *connection : {".en", ".fresh", ".*", ".clk(en)"}) {
    SCOPED_TRACE(connection);
    Open(std::string("module core(input en); test u(") + connection +
         "); endmodule\n"
         "module test(input fresh, clk); endmodule\n"
         "module test(input fresh, clk); endmodule\n");
    prepare.textDocument.uri = uri;
    const std::string_view actual = connection;
    const bool safe = actual == ".clk(en)";
    EXPECT_EQ(handler.FindRenameableRangeAtCursor(prepare, buffers).has_value(),
              safe || actual == ".fresh");
    EXPECT_EQ(Rename(0, 18).changes[uri].size(), safe ? 2 : 0) << reason;
  }
}

TEST_F(RenameTest, PortRenamePreservesIncompleteWiring) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string child =
      "module m(input data, clk); wire x = data; endmodule\n";
  for (const auto *caller : {"m u();", "m u(.clk(w));", "m u(.typo(data));",
                             "m u(.*);", "m u(1, 2, 3);"}) {
    SCOPED_TRACE(caller);
    Open(child + "module top; " + caller + " endmodule\n");
    const auto changes = Rename(0, 15).changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    EXPECT_EQ(changes.at(uri).size(), 2);
  }
  for (const auto *caller :
       {"m u(.data());", "m u(.data(unknown));", "m u(.data(clk));",
        "m u(.bad(1), .data(unknown));", "m u(.clk, .data(1));",
        "m u(.clk(1), .clk(0), .data(1));", "m u(.data);"}) {
    SCOPED_TRACE(caller);
    Open(child + "module top; " + caller + " endmodule\n");
    verible::lsp::PrepareRenameParams prepare;
    prepare.textDocument.uri = uri;
    prepare.position = {0, 15};
    EXPECT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
    const auto changes = Rename(0, 15).changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    ASSERT_EQ(edits.size(), 3);
    EXPECT_EQ(edits.back().range.start.line, 1);
    EXPECT_EQ(edits.back().range.start.character,
              12 + std::string_view(caller).find("data"));
    const bool shorthand = std::string_view(caller) == "m u(.data);";
    EXPECT_EQ(edits.back().newText, shorthand ? "fresh(data)" : "fresh");
  }
  Open(child + "module top; m u(.data(1), .data(0)); endmodule\n");
  const auto repeated = Rename(0, 15).changes;
  ASSERT_EQ(repeated.size(), 1) << reason;
  const auto edits =
      repeated.at(uri).get<std::vector<verible::lsp::TextEdit>>();
  ASSERT_EQ(edits.size(), 4);
  EXPECT_EQ(edits[2].range.start.character, 17);
  EXPECT_EQ(edits[3].range.start.character, 27);
  EXPECT_EQ(edits[2].newText, "fresh");
  EXPECT_EQ(edits[3].newText, "fresh");
  Open(child + "module top; wire fresh; m u(.*); endmodule\n");
  EXPECT_TRUE(Rename(0, 15).changes.empty());
  Open(child + "module top; m u(.fresh(1), .data(1)); endmodule\n");
  EXPECT_TRUE(Rename(0, 15).changes.empty());
}

TEST_F(RenameTest, RefusesIncompleteOrAmbiguousConnections) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const auto *caller :
       {"missing u(.*);", "m u(.data(`VALUE));",
        "`ifdef TEST\nm u(.data());\n`endif\n", "`include \"missing.svh\"\n"}) {
    SCOPED_TRACE(caller);
    Open(std::string("module m(input data); endmodule\nmodule top;\n") +
         caller + "\nendmodule\n");
    EXPECT_TRUE(Rename(0, 15).changes.empty());
  }
  Open("module m(.other(data)); input data; endmodule\n");
  EXPECT_TRUE(Rename(0, 30).changes.empty());
  Open(
      "module m(input data, fresh); endmodule\n"
      "module top; wire data; m u(.*); endmodule\n");
  EXPECT_TRUE(Rename(1, 17).changes.empty());
  EXPECT_TRUE(Rename(0, 15).changes.empty());
}

TEST_F(RenameTest, PackageImportsAndDefaultedWildcardInputs) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string declarations =
      "package p; logic foo = 1; endpackage\n"
      "module child(input logic foo = 0); endmodule\n";
  for (const auto *caller :
       {"import p::*;", "import p::foo;", "import p::*; wire q = foo;",
        "import p::*; logic foo;", ""}) {
    SCOPED_TRACE(caller);
    const std::string_view body = caller;
    const bool local = body.ends_with("logic foo;");
    const bool imported =
        body.ends_with("wire q = foo;") || body == "import p::foo;";
    const bool connected = local || imported;
    const std::string original =
        declarations + "module top; " + caller + " child u(.*); endmodule\n";
    Open(original);
    const auto before = handler.GetSnapshot();
    ASSERT_TRUE(before);
    const auto &root = before->table().Root();
    const auto &top = root.Find("top")->second;
    const auto *actual = local ? &top.Find("foo")->second
                         : imported
                             ? &root.Find("p")->second.Find("foo")->second
                             : nullptr;
    const auto bindings = ResolvePortConnections(top.Find("u")->second);
    ASSERT_TRUE(bindings);
    ASSERT_EQ(bindings->size(), 1);
    EXPECT_EQ(bindings->front().implicit_actual, actual);
    const auto changes = Rename(1, 25, "bar").changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    ASSERT_EQ(edits.size(), connected ? 2 : 1);
    verible::lsp::EditTextBuffer buffer(original);
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      ASSERT_TRUE(buffer.ApplyChange(
          {.range = it->range, .has_range = true, .text = it->newText}));
    }
    buffer.RequestContent([&](std::string_view text) {
      EXPECT_EQ(text,
                "package p; logic foo = 1; endpackage\n"
                "module child(input logic bar = 0); endmodule\n"
                "module top; " +
                    std::string(caller) +
                    (connected ? " child u(.bar(foo), .*); endmodule\n"
                               : " child u(.*); endmodule\n"));
      Open(text);
    });
    const auto after = handler.GetSnapshot();
    ASSERT_TRUE(after);
    EXPECT_TRUE(CheckModuleInstantiations(after->table()).empty());
    const auto &new_root = after->table().Root();
    const auto &new_top = new_root.Find("top")->second;
    const auto updated = ResolvePortConnections(new_top.Find("u")->second);
    ASSERT_TRUE(updated);
    ASSERT_EQ(updated->size(), 1);
    const auto &connection = updated->front();
    EXPECT_EQ(connection.formal,
              &new_root.Find("child")->second.Find("bar")->second);
    if (connected) {
      EXPECT_EQ(connection.kind, ConnectionKind::kNamed);
      const auto &owner = local ? new_top : new_root.Find("p")->second;
      EXPECT_EQ(after->FindDefinitionNode(connection.expression),
                &owner.Find("foo")->second);
    } else {
      EXPECT_EQ(connection.kind, ConnectionKind::kWildcard);
      EXPECT_EQ(connection.implicit_actual, nullptr);
    }
  }
}

TEST_F(RenameTest, RefusesIncompatibleImplicitActuals) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const auto *declaration :
       {"logic [7:0] foo;", "localparam logic [7:0] foo = 1;",
        "parameter type foo = logic;",
        "parameter int W = 4; logic [W-1:0] foo;",
        "localparam foo = $bits(int);"}) {
    SCOPED_TRACE(declaration);
    Open(
        "module child(input logic [3:0] foo = 0); endmodule\n"
        "module top; " +
        std::string(declaration) + " child u(.*); endmodule\n");
    EXPECT_TRUE(Rename(0, 31, "bar").changes.empty());
  }
  for (const auto *direction : {"output logic", "inout wire"}) {
    SCOPED_TRACE(direction);
    Open("module child(" + std::string(direction) +
         " foo); endmodule\n"
         "module top; localparam logic foo = 1; child u(.*); endmodule\n");
    EXPECT_TRUE(Rename(0, 14 + std::string_view(direction).size(), "bar")
                    .changes.empty());
  }
}

TEST_F(RenameTest, PassThroughAcrossUnsavedAndClosedCallers) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\na.sv\nb.sv\n",
                            "verible.filelist");
  const ScopedTestFile a(sources_dir, "module a; endmodule\n", "a.sv");
  const std::string closed = "module b; wire data; m u(.*); endmodule\n";
  const ScopedTestFile b(sources_dir, closed, "b.sv");
  const std::string child =
      "module m(input data); leaf l(.data); endmodule\n"
      "module leaf(input data); endmodule\n";
  const std::string caller =
      "module a; wire data; m u(.data); leaf v(.data); endmodule\n";
  Open(child);
  const auto open_uri = verible::lsp::PathToLSPUri(a.filename());
  const auto closed_uri = verible::lsp::PathToLSPUri(b.filename());
  auto buffer = verible::lsp::EditTextBuffer(caller);
  buffer.set_last_global_version(++version);
  buffers.GetSubscriptionCallback()(open_uri, &buffer);
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  const auto changes = Rename(0, 15).changes;
  ASSERT_EQ(changes.size(), 3);
  const auto apply = [&](const std::string &path, std::string source) {
    const auto edits =
        changes.at(path).get<std::vector<verible::lsp::TextEdit>>();
    size_t limit = source.size();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      const auto &range = it->range;
      EXPECT_EQ(range.start.line, 0);
      EXPECT_EQ(range.end.line, 0);
      EXPECT_LE(range.end.character, limit);
      limit = range.start.character;
      source.replace(limit, range.end.character - range.start.character,
                     it->newText);
    }
    return source;
  };
  const auto updated = apply(uri, child);
  const auto unsaved = apply(open_uri, caller);
  const auto disk = apply(closed_uri, closed);
  EXPECT_EQ(updated,
            "module m(input fresh); leaf l(.data(fresh)); endmodule\n"
            "module leaf(input data); endmodule\n");
  EXPECT_EQ(
      unsaved,
      "module a; wire data; m u(.fresh(data)); leaf v(.data); endmodule\n");
  EXPECT_EQ(disk, "module b; wire data; m u(.fresh(data), .*); endmodule\n");
  Open(updated);
  auto changed = verible::lsp::EditTextBuffer(unsaved);
  changed.set_last_global_version(++version);
  buffers.GetSubscriptionCallback()(open_uri, &changed);
  ASSERT_TRUE(verible::file::SetContents(b.filename(), disk).ok());
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  const auto snapshot = handler.GetSnapshot();
  ASSERT_TRUE(snapshot);
  EXPECT_TRUE(CheckModuleInstantiations(snapshot->table()).empty());
  const auto &root = snapshot->table().Root();
  for (const auto *caller_name : {"a", "b", "m"}) {
    const auto &parent = root.Find(caller_name)->second;
    const bool is_child = parent.Key()->compare("m") == 0;
    const auto connections =
        ResolvePortConnections(parent.Find(is_child ? "l" : "u")->second);
    ASSERT_TRUE(connections);
    ASSERT_EQ(connections->size(), 1);
    const auto &connection = connections->front();
    const auto &callee = root.Find(is_child ? "leaf" : "m")->second;
    EXPECT_EQ(connection.formal,
              &callee.Find(is_child ? "data" : "fresh")->second);
    EXPECT_EQ(snapshot->FindDefinitionNode(connection.expression),
              &parent.Find(is_child ? "fresh" : "data")->second);
  }
  const auto &parent = root.Find("a")->second;
  const auto sibling = ResolvePortConnections(parent.Find("v")->second);
  ASSERT_TRUE(sibling);
  ASSERT_EQ(sibling->size(), 1);
  EXPECT_EQ(sibling->front().formal,
            &root.Find("leaf")->second.Find("data")->second);
  EXPECT_EQ(sibling->front().implicit_actual, &parent.Find("data")->second);
  const auto reverse = Rename(0, 15, "data").changes;
  ASSERT_EQ(reverse.size(), 3);
  EXPECT_EQ(reverse.at(uri).size(), 2);
  EXPECT_EQ(reverse.at(open_uri).size(), 1);
  EXPECT_EQ(reverse.at(closed_uri).size(), 1);
}

TEST_F(RenameTest, CallableWithGuardedMacros) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir,
                              "`ifndef GUARD\n`define GUARD\n"
                              "`define SET b = 1;\n`endif\n",
                              "macros.svh");
  Open(
      "`include \"macros.svh\"\n"
      "module m; function int f(int arg); return arg; endfunction int y = "
      "f(.arg(1)); endmodule\n"
      "module tb; int b;\n`SET\nendmodule\n");
  EXPECT_EQ(Rename(1, 23).changes[uri].size(), 2) << reason;
  EXPECT_EQ(Rename(1, 29).changes[uri].size(), 3) << reason;
  EXPECT_TRUE(Rename(1, 23, "b").changes.empty());
}

TEST_F(RenameTest, NamedArgumentAcrossProject) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\np.sv\nb.sv\n",
                            "verible.filelist");
  const std::string declaration =
      "package p; function automatic int f(int count, int step = count); "
      "return count + step; endfunction : f endpackage\n";
  const std::string caller =
      "module m; import p::f; int count = f(.count(f(.count(1)))); endmodule\n";
  const std::string closed =
      "module b; int count = p::f(.count(2)) + p::f(3); endmodule\n";
  const ScopedTestFile p(sources_dir, declaration, "p.sv");
  const ScopedTestFile b(sources_dir, closed, "b.sv");
  const auto package_uri = verible::lsp::PathToLSPUri(p.filename());
  const auto closed_uri = verible::lsp::PathToLSPUri(b.filename());
  Open(caller);
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  const int label = caller.find(".count") + 1;
  const auto changes = Rename(0, label, "size").changes;
  ASSERT_EQ(changes.size(), 3) << reason;
  const auto apply = [&](const std::string &path, std::string source) {
    const auto edits =
        changes.at(path).get<std::vector<verible::lsp::TextEdit>>();
    int limit = source.size();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      const auto &range = it->range;
      EXPECT_EQ(range.start.line, 0);
      EXPECT_EQ(range.end.line, 0);
      EXPECT_LE(range.end.character, limit);
      limit = range.start.character;
      EXPECT_EQ(range.end.character, limit + 5);
      EXPECT_EQ(source.substr(limit, 5), "count");
      source.replace(limit, 5, it->newText);
    }
    return source;
  };
  const auto updated = apply(package_uri, declaration);
  const auto unsaved = apply(uri, caller);
  const auto disk = apply(closed_uri, closed);
  EXPECT_EQ(updated,
            "package p; function automatic int f(int size, int step = size); "
            "return size + step; endfunction : f endpackage\n");
  EXPECT_EQ(
      unsaved,
      "module m; import p::f; int count = f(.size(f(.size(1)))); endmodule\n");
  EXPECT_EQ(disk,
            "module b; int count = p::f(.size(2)) + p::f(3); endmodule\n");
  EXPECT_TRUE(Rename(0, label, "step").changes.empty());
  Open(unsaved);
  ASSERT_TRUE(verible::file::SetContents(p.filename(), updated).ok());
  ASSERT_TRUE(verible::file::SetContents(b.filename(), disk).ok());
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  EXPECT_EQ(Rename(0, label, "count").changes.size(), 3) << reason;
  const auto calls = Rename(0, caller.find("::f") + 2).changes;
  ASSERT_EQ(calls.size(), 3) << reason;
  EXPECT_EQ(calls.at(package_uri).size(), 2);
  EXPECT_EQ(calls.at(uri).size(), 3);
  EXPECT_EQ(calls.at(closed_uri).size(), 2);
}

TEST_F(RenameTest, RecursiveResultAndTask) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "module m;\n"
      "function automatic int f(input int n);\n"
      "f = n ? f(n-1) : 0; endfunction : f\n"
      "task t; input int count; output int result;\n"
      "result = f(count); endtask : t\n"
      "int count, y; initial t(.count(count), .result(y)); endmodule\n");
  for (int col : {0, 8, 34}) {
    EXPECT_EQ(Rename(2, col).changes[uri].size(), 5) << reason;
  }
  EXPECT_EQ(Rename(1, 23).changes[uri].size(), 5) << reason;
  EXPECT_EQ(Rename(3, 5).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(5, 22).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(3, 18).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(4, 0).changes[uri].size(), 3) << reason;
  EXPECT_TRUE(Rename(2, 0, "n").changes.empty());
  EXPECT_TRUE(Rename(1, 35, "f").changes.empty());
}

TEST_F(RenameTest, ModportPrototype) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "interface i;\n"
      "task t(ref int x); x++; endtask : t\n"
      "modport mp(import task t(ref int x));\n"
      "endinterface\n");
  EXPECT_EQ(Rename(1, 5).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(2, 23).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(1, 15).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(2, 33).changes[uri].size(), 3) << reason;
}

TEST_F(RenameTest, ImportedAndReexportedFunction) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "package p; function int f(); return 1; endfunction : f endpackage\n"
      "package q; import p::f; export p::f; endpackage\n"
      "module m; import q::*; int x = f() + q::f(); endmodule\n"
      "module other; function int f(); return 0; endfunction : f endmodule\n");
  const auto changes = Rename(0, 24).changes;
  ASSERT_EQ(changes.size(), 1) << reason;
  EXPECT_EQ(changes.at(uri).size(), 6);
  EXPECT_EQ(Rename(2, 31).changes, changes) << reason;
}

TEST_F(RenameTest, AmbiguousWildcardAndMismatchedPrototype) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "package p; function int f(); return 1; endfunction endpackage\n"
      "package a; int fresh; endpackage\n"
      "package b; int fresh; endpackage\n"
      "module m; import p::*, a::*, b::*; int y = f(); endmodule\n");
  EXPECT_TRUE(Rename(0, 24).changes.empty());
  EXPECT_EQ(Rename(0, 24, "compute").changes[uri].size(), 2) << reason;
  Open(
      "interface i;\n"
      "task t(ref int x, ref int y); x++; endtask : t\n"
      "modport mp(import task t(ref int y, ref int x));\n"
      "endinterface\n");
  EXPECT_TRUE(Rename(1, 15).changes.empty());
  EXPECT_TRUE(Rename(1, 5).changes.empty());
}

TEST_F(RenameTest, ClassMethodsAndFormals) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\ncaller.sv\n",
                            "verible.filelist");
  const ScopedTestFile disk(sources_dir, "class stale; endclass\n", "m.sv");
  const std::string caller =
      "module caller; pkg::C obj; int count;\n"
      "initial obj.send(.count(count));\n"
      "int y = obj.get(.count(count)); endmodule\n";
  const ScopedTestFile closed(sources_dir, caller, "caller.sv");
  const auto other = verible::lsp::PathToLSPUri(closed.filename());
  const std::string source =
      "package pkg; class C; int value;\n"
      "extern function int get(int count);\n"
      "extern task send(int count);\n"
      "endclass : C\n"
      "function int C::get(int count);\n"
      "get = value + count; endfunction : get\n"
      "task C::send(int count);\n"
      "value = count; endtask : send endpackage\n"
      "class D; function int get(int count); return count; endfunction "
      "endclass\n";
  Open(source);
  const auto method = Rename(1, 20, "read").changes;
  ASSERT_EQ(method.size(), 2) << reason;
  EXPECT_EQ(method.at(uri).size(), 4);
  EXPECT_EQ(method.at(other).size(), 1);
  EXPECT_EQ(Rename(5, 0, "read").changes, method);
  EXPECT_EQ(Rename(5, 35, "read").changes, method);
  const auto formal = Rename(4, 25, "size").changes;
  ASSERT_EQ(formal.size(), 2) << reason;
  EXPECT_EQ(formal.at(uri).size(), 3);
  EXPECT_EQ(formal.at(other).size(), 1);
  EXPECT_EQ(Rename(1, 28, "size").changes, formal);
  EXPECT_EQ(Rename(5, 15, "size").changes, formal);
  EXPECT_TRUE(Rename(1, 20, "send").changes.empty());
  EXPECT_TRUE(Rename(1, 28, "value").changes.empty());
  const auto task = Rename(2, 12).changes;
  ASSERT_EQ(task.size(), 2) << reason;
  EXPECT_EQ(task.at(uri).size(), 3);
  EXPECT_EQ(task.at(other).size(), 1);
  EXPECT_EQ(Rename(6, 9).changes, task);
  EXPECT_EQ(Rename(2, 21).changes, Rename(7, 9).changes);
  EXPECT_EQ(Rename(2, 21).changes[uri].size(), 3) << reason;

  const auto apply = [&](std::string text, const std::string &path) {
    const auto edits =
        method.at(path).get<std::vector<verible::lsp::TextEdit>>();
    size_t limit = text.size();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      const auto &range = it->range;
      size_t offset = 0;
      for (int i = 0; i < range.start.line; ++i)
        offset = text.find('\n', offset) + 1;
      offset += range.start.character;
      EXPECT_EQ(range.end.line, range.start.line);
      EXPECT_EQ(range.end.character, range.start.character + 3);
      EXPECT_LE(offset + 3, limit);
      EXPECT_EQ(text.substr(offset, 3), "get");
      EXPECT_EQ(it->newText, "read");
      text.replace(offset, 3, it->newText);
      limit = offset;
    }
    return text;
  };
  const auto updated = apply(source, uri);
  EXPECT_EQ(updated.substr(updated.find("class D")),
            source.substr(source.find("class D")));
  const auto revised = apply(caller, other);
  EXPECT_EQ(revised,
            "module caller; pkg::C obj; int count;\n"
            "initial obj.send(.count(count));\n"
            "int y = obj.read(.count(count)); endmodule\n");
  ASSERT_TRUE(verible::file::SetContents(closed.filename(), revised).ok());
  Open(updated);
  EXPECT_TRUE(handler.BuildProjectSymbolTable().empty());
  EXPECT_EQ(Rename(5, 0, "get").changes[uri].size(), 4) << reason;
}

TEST_F(RenameTest, ClassInheritanceAndConstructor) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "class C #(int N = 1);\n"
      "int value; static int total;\n"
      "extern function new(int value);\n"
      "function int get(); return this.value; endfunction : get\n"
      "endclass : C\n"
      "function C::new(int value); this.value = value; endfunction\n"
      "class D extends C#(2);\n"
      "function int test(); int value; value = super.value;\n"
      "return super.get() + this.get() + value; endfunction\n"
      "endclass\n"
      "module m; C#(3) obj; D d; int x = d.value + obj.get() + C::total; "
      "endmodule\n"
      "class Other; int value; endclass\n");
  const auto type = Rename(0, 6).changes;
  ASSERT_EQ(type.size(), 1) << reason;
  EXPECT_EQ(type.at(uri).size(), 6);
  EXPECT_EQ(Rename(4, 11).changes, type);
  EXPECT_EQ(Rename(5, 9).changes, type);
  EXPECT_EQ(Rename(6, 16).changes, type);
  EXPECT_TRUE(Rename(5, 12).changes.empty());
  const auto field = Rename(1, 4).changes;
  ASSERT_EQ(field.size(), 1) << reason;
  EXPECT_EQ(field.at(uri).size(), 5);
  EXPECT_EQ(Rename(5, 34).changes, field);
  EXPECT_EQ(Rename(7, 47).changes, field);
  EXPECT_EQ(Rename(10, 36).changes, field);
  EXPECT_TRUE(Rename(1, 4, "total").changes.empty());
  EXPECT_TRUE(Rename(1, 4, "test").changes.empty());
  EXPECT_EQ(Rename(1, 23).changes[uri].size(), 2) << reason;
  EXPECT_EQ(Rename(2, 25).changes[uri].size(), 3) << reason;
  EXPECT_EQ(Rename(5, 42).changes, Rename(2, 25).changes);
  EXPECT_EQ(Rename(3, 13).changes[uri].size(), 5) << reason;
  EXPECT_EQ(Rename(8, 13).changes, Rename(3, 13).changes);
}

TEST_F(RenameTest, VirtualFormalFamily) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string base =
      "class Base; virtual function int f(int x); return x; endfunction "
      "endclass\n";
  const std::string derived =
      "class D extends Base; function int f(int x); return x; endfunction "
      "endclass\n";
  const std::string caller =
      "module m; D d; Base b; int y = d.f(.x(1)) + b.f(.x(2)); endmodule\n";
  Open(base + derived + caller);
  EXPECT_TRUE(Rename(0, base.find("f(")).changes.empty());
  EXPECT_TRUE(Rename(1, derived.find("f(")).changes.empty());
  const auto edits = Rename(0, base.find("x)")).changes;
  ASSERT_EQ(edits.size(), 1) << reason;
  EXPECT_EQ(edits.at(uri).size(), 6);
  EXPECT_EQ(Rename(1, derived.find("x)")).changes, edits);
  EXPECT_EQ(Rename(2, caller.find(".x") + 1).changes, edits);
  Open(base +
       "class D extends Base; function int f(int y); return y; endfunction "
       "endclass\n");
  EXPECT_TRUE(Rename(0, base.find("x)")).changes.empty());
  Open(base + "class D extends Missing; endclass\n");
  EXPECT_TRUE(Rename(0, base.find("x)")).changes.empty());
}

TEST_F(RenameTest, ClassForwardAndStaticAccess) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "package p; typedef class C;\n"
      "class C; static function int read(); return 1; endfunction endclass : "
      "C\n"
      "endpackage\n"
      "module m; import p::C; C obj; int y = p::C::read(); string tag = \"C\"; "
      "endmodule\n");
  const auto edits = Rename(0, 25).changes;
  ASSERT_EQ(edits.size(), 1) << reason;
  EXPECT_EQ(edits.at(uri).size(), 6);
  EXPECT_EQ(Rename(3, 20).changes, edits);
  EXPECT_EQ(Rename(3, 41).changes, edits);
  EXPECT_EQ(Rename(3, 44).changes[uri].size(), 2) << reason;
  EXPECT_TRUE(Rename(0, 25, "obj").changes.empty());
}

TEST_F(RenameTest, ClassMethodDefinitionInInclude) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile body(
      sources_dir, "function int C::get(int x); return x; endfunction : get\n",
      "body.svh");
  Open(
      "class C; extern function int get(int x = 1); endclass\n"
      "`include \"body.svh\"\n"
      "module m; C obj; int n = obj.get(.x(2)); endmodule\n");
  const auto header = verible::lsp::PathToLSPUri(body.filename());
  const auto method = Rename(0, 29).changes;
  ASSERT_EQ(method.size(), 2) << reason;
  EXPECT_EQ(method.at(uri).size(), 2);
  EXPECT_EQ(method.at(header).size(), 2);
  const auto formal = Rename(0, 37).changes;
  ASSERT_EQ(formal.size(), 2) << reason;
  EXPECT_EQ(formal.at(uri).size(), 2);
  EXPECT_EQ(formal.at(header).size(), 2);
}

TEST_F(RenameTest, ClassMemberCapture) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "int fallback;\n"
      "class Base; int value; endclass\n"
      "class D extends Base;\n"
      "function int read(); int local_value; return value + fallback; "
      "endfunction\n"
      "endclass\n");
  EXPECT_TRUE(Rename(1, 16, "local_value").changes.empty());
  EXPECT_TRUE(Rename(1, 16, "fallback").changes.empty());
  EXPECT_EQ(Rename(1, 16).changes[uri].size(), 2) << reason;
  Open("class C; int x; endclass : D\n");
  EXPECT_TRUE(Rename(0, 6).changes.empty());
  Open(
      "class C; int x; endclass\n"
      "module m; C obj; int y = unknown.x; endmodule\n");
  EXPECT_TRUE(Rename(0, 13).changes.empty());
}

TEST_F(RenameTest, ClassMethodSharedHeader) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "int x = obj.read();\n", "call.svh");
  const std::string classes =
      "class A; function int read(); return 1; endfunction endclass\n"
      "class B; function int read(); return 2; endfunction endclass\n"
      "module a; A obj;\n`include \"call.svh\"\nendmodule\n";
  Open(classes + "module b; B obj;\n`include \"call.svh\"\nendmodule\n");
  EXPECT_TRUE(Rename(0, 22).changes.empty());
  EXPECT_EQ(reason, "Source has conflicting bindings");
  Open(classes + "module b; A obj;\n`include \"call.svh\"\nendmodule\n");
  const auto edits = Rename(0, 22).changes;
  ASSERT_EQ(edits.size(), 2) << reason;
  EXPECT_EQ(edits.at(verible::lsp::PathToLSPUri(header.filename())).size(), 1);
}

TEST_F(RenameTest, ClassConstructorNamedArgument) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "class C; int x;\n"
      "function new(int x); this.x = x; endfunction\n"
      "endclass\n"
      "module m; int x; C a = new(.x(x)); C b;\n"
      "initial b = new(.x(x)); endmodule\n");
  const auto edits = Rename(1, 17).changes;
  ASSERT_EQ(edits.size(), 1) << reason;
  EXPECT_EQ(edits.at(uri).size(), 4);
  EXPECT_EQ(Rename(3, 28).changes, edits);
  EXPECT_EQ(Rename(4, 17).changes, edits);
  EXPECT_EQ(Rename(0, 13).changes[uri].size(), 2) << reason;
}

TEST_F(RenameTest, UnsafeClassRenames) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const auto *source :
       {"class C;\nvirtual function int f(int x); return x; endfunction "
        "endclass\n",
        "class C;\nextern function int f(int x); endclass\n",
        "class C;\nextern function int f(int x); endclass\n"
        "function int C::f(int y); return y; endfunction\n",
        "class C;\nfunction int f(int x); return x; endfunction endclass\n"
        "class D extends C; function int f(int x); return x; endfunction "
        "endclass\n",
        "class C;\nfunction int f(int x); return x; endfunction endclass\n"
        "module m; int y = missing.f(1); endmodule\n"}) {
    SCOPED_TRACE(source);
    Open(source);
    EXPECT_TRUE(Rename(1, std::string_view(source).substr(9).find("f("))
                    .changes.empty());
  }
}

TEST_F(RenameTest, RefusesUnsafeSubroutines) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const auto *source :
       {"class c;\nfunction int f(int x); return x; endfunction : g endclass\n",
        "module m; export \"DPI-C\" function f;\nfunction int f(int x); return "
        "x; endfunction endmodule\n",
        "module m;\nfunction int f(int x); return x; endfunction : g "
        "endmodule\n",
        "module m;\nfunction int f(int x); return x; endfunction\n"
        "int y = missing.f(.x(1)); endmodule\n",
        "module m;\nfunction int f(int x); return x; endfunction\n"
        "int y = `CALL(f, x); endmodule\n"}) {
    SCOPED_TRACE(source);
    Open(source);
    EXPECT_TRUE(Rename(1, 13).changes.empty());
    EXPECT_TRUE(Rename(1, 19).changes.empty());
  }
  Open("module m; import \"DPI-C\"\nfunction int f(int x); endmodule\n");
  EXPECT_TRUE(Rename(1, 13).changes.empty());
  EXPECT_TRUE(Rename(1, 19).changes.empty());
  Open(
      "package p;\nfunction int f(int x); return x; endfunction endpackage\n"
      "module m; import p::*; int fresh; int y = f(2); endmodule\n");
  EXPECT_TRUE(Rename(1, 13).changes.empty());
  EXPECT_EQ(Rename(1, 13, "compute").changes[uri].size(), 2) << reason;
}

TEST_F(RenameTest, SharedCallMustHaveOneBinding) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "int y = f(.x(1));\n", "call.svh");
  Open(
      "module a;\nfunction int f(int x); return x; endfunction\n"
      "`include \"call.svh\"\nendmodule\n"
      "module b; function int f(int x); return x; endfunction\n"
      "`include \"call.svh\"\nendmodule\n");
  EXPECT_TRUE(Rename(1, 13).changes.empty());
  EXPECT_TRUE(Rename(1, 19).changes.empty());
}

TEST_F(RenameTest, ParameterOverrides) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\nb.sv\n", "verible.filelist");
  const std::string closed =
      "module b; m #(.WIDTH(2)) i(); m #(3) j(); endmodule\n";
  const ScopedTestFile b(sources_dir, closed, "b.sv");
  const auto disk_uri = verible::lsp::PathToLSPUri(b.filename());
  const std::string source =
      "module m #(parameter WIDTH=8, parameter N=WIDTH+1); "
      "logic [WIDTH-1:0] x; if (WIDTH>0) begin end endmodule "
      "module a; localparam WIDTH=4; m #(.WIDTH(WIDTH)) u(); "
      "m #(WIDTH) v(); endmodule "
      "module unrelated; parameter WIDTH=1; endmodule\n";
  Open(source);
  const auto label = source.find(".WIDTH") + 1;
  const auto actual = label + 6;
  const auto formal = Rename(0, label).changes;
  ASSERT_EQ(formal.size(), 2) << reason;
  EXPECT_EQ(Rename(0, source.find("WIDTH")).changes, formal);
  const auto caller = Rename(0, actual).changes;
  ASSERT_EQ(caller.size(), 1) << reason;
  EXPECT_EQ(Rename(0, source.find("WIDTH=4")).changes, caller);
  EXPECT_TRUE(Rename(0, label, "N").changes.empty());
  const auto apply = [](std::string text, const auto &changes) {
    const auto edits =
        changes.template get<std::vector<verible::lsp::TextEdit>>();
    size_t limit = text.size();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      const auto &range = it->range;
      EXPECT_EQ(range.start.line, 0);
      EXPECT_EQ(range.end.line, 0);
      EXPECT_LE(range.end.character, limit);
      limit = range.start.character;
      EXPECT_EQ(range.end.character, range.start.character + 5);
      EXPECT_EQ(text.substr(limit, 5), "WIDTH");
      text.replace(limit, 5, it->newText);
    }
    return text;
  };
  const auto updated = apply(source, formal.at(uri));
  const auto disk = apply(closed, formal.at(disk_uri));
  EXPECT_EQ(updated,
            "module m #(parameter fresh=8, parameter N=fresh+1); "
            "logic [fresh-1:0] x; if (fresh>0) begin end endmodule "
            "module a; localparam WIDTH=4; m #(.fresh(WIDTH)) u(); "
            "m #(WIDTH) v(); endmodule "
            "module unrelated; parameter WIDTH=1; endmodule\n");
  EXPECT_EQ(disk, "module b; m #(.fresh(2)) i(); m #(3) j(); endmodule\n");
  auto expected = source;
  expected.replace(source.find("WIDTH=4"), 5, "fresh");
  expected.replace(actual, 5, "fresh");
  expected.replace(source.find("WIDTH) v"), 5, "fresh");
  const auto actual_update = apply(source, caller.at(uri));
  EXPECT_EQ(actual_update, expected);
  Open(actual_update);
  EXPECT_TRUE(handler.BuildProjectSymbolTable().empty());
  EXPECT_EQ(Rename(0, actual, "WIDTH").changes.at(uri).size(), 3);
  Open(updated);
  ASSERT_TRUE(verible::file::SetContents(b.filename(), disk).ok());
  EXPECT_TRUE(handler.BuildProjectSymbolTable().empty());
  const auto snapshot = handler.GetSnapshot();
  ASSERT_TRUE(snapshot);
  EXPECT_TRUE(CheckModuleInstantiations(snapshot->table()).empty());
  const auto reverse = Rename(0, label, "WIDTH").changes;
  ASSERT_EQ(reverse.size(), 2) << reason;
  EXPECT_EQ(reverse.at(uri).size(), 5);
  EXPECT_EQ(reverse.at(disk_uri).size(), 1);
}

TEST_F(RenameTest, ParameterSpecializations) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const std::string kind : {"class", "interface", "module"}) {
    const auto source = kind +
                        " c #(parameter type T=int); T x; "
                        "function T f(); return T'(x); endfunction end" +
                        kind + " module m; c #(.T(bit)) u" +
                        (kind == "class" ? "" : "()") + "; endmodule\n";
    Open(source);
    const auto changes = Rename(0, source.find("T=")).changes;
    ASSERT_EQ(changes.size(), 1) << kind << reason;
    EXPECT_EQ(changes.at(uri).size(), 5) << kind;
    EXPECT_EQ(Rename(0, source.find(".T") + 1).changes, changes);
    EXPECT_EQ(Rename(0, source.find("T'")).changes, changes);
    auto updated = source;
    const auto edits =
        changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      EXPECT_EQ(source.at(it->range.start.character), 'T');
      updated.replace(it->range.start.character, 1, it->newText);
    }
    Open(updated);
    EXPECT_TRUE(handler.BuildProjectSymbolTable().empty()) << kind;
    EXPECT_EQ(Rename(0, updated.find(".fresh") + 1, "T").changes[uri].size(), 5)
        << kind;
  }
}

TEST_F(RenameTest, ShadowedLocalparams) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "module m; localparam W=1; wire [W:0] x;\n"
      "initial begin localparam W=2; int y=W; end endmodule\n");
  EXPECT_EQ(Rename(0, 21).changes[uri].size(), 2) << reason;
  EXPECT_EQ(Rename(1, 25).changes[uri].size(), 2) << reason;
}

TEST_F(RenameTest, AmbiguousPackageParameterRefusesPartialRename) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "package a; parameter int N = 1; endpackage\n"
      "package b; parameter int N = 2; endpackage\n"
      "module m; import a::*, b::*; int x = N; endmodule\n"
      "module n; int y = a::N; endmodule\n");
  EXPECT_TRUE(Rename(0, 25).changes.empty());
  EXPECT_TRUE(Rename(1, 25).changes.empty());
  EXPECT_TRUE(Rename(2, 37).changes.empty());
  EXPECT_TRUE(Rename(3, 21).changes.empty());
}

TEST_F(RenameTest, ParameterImportsAndSharedUses) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "wire [W:0] x;\n", "width.svh");
  const std::string source =
      "package p; parameter W=3; endpackage\n"
      "module a; import p::W; localparam N=p::W;\n"
      "`include \"width.svh\"\nendmodule\n";
  Open(source);
  const auto changes = Rename(0, 21).changes;
  ASSERT_EQ(changes.size(), 2) << reason;
  EXPECT_EQ(changes.at(uri).size(), 3);
  EXPECT_EQ(changes.at(verible::lsp::PathToLSPUri(header.filename())).size(),
            1);
  EXPECT_TRUE(Rename(0, 21, "N").changes.empty());
  Open(source +
       "module b; localparam W=1;\n"
       "`include \"width.svh\"\nendmodule\n");
  EXPECT_TRUE(Rename(0, 21).changes.empty());
}

TEST_F(RenameTest, RamParametersWithRomAndClosedCaller) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\nsoc.sv\n", "verible.filelist");
  const ScopedTestFile header(
      sources_dir, "`ifndef GUARD\n`define GUARD\n`define SET b = 1;\n`endif\n",
      "macros.svh");
  const ScopedTestFile soc(sources_dir, R"(
`include "macros.svh"
module soc(input clk);
  rom #(.BASE_ADDR(0), .ADDR_BITS(8), .INIT_FILE("rom")) r();
  ram #(.BASE_ADDR(1), .ADDR_BITS(10), .INIT_FILE("")) m();
endmodule
module tb; int b; wire clk;
`SET
  soc dut(.*);
endmodule
)",
                           "soc.sv");
  Open(R"(package types; typedef logic [31:0] word_t; endpackage
module ram #(
  parameter types::word_t BASE_ADDR = 0,
  parameter int unsigned ADDR_BITS = 10,
  parameter INIT_FILE = ""
) (input clk);
  localparam int WORDS = 2 ** ADDR_BITS;
  logic [ADDR_BITS-1:0] index;
  wire enabled = INIT_FILE != "" && BASE_ADDR != 0;
endmodule
module rom #(parameter BASE_ADDR=0, ADDR_BITS=8, INIT_FILE="") ();
  logic [ADDR_BITS-1:0] index;
endmodule
)");
  const auto caller = verible::lsp::PathToLSPUri(soc.filename());
  const int columns[] = {26, 25, 12};
  const int counts[] = {2, 3, 2};
  for (int i = 0; i < 3; ++i) {
    verible::lsp::PrepareRenameParams prepare;
    prepare.textDocument.uri = uri;
    prepare.position = {i + 2, columns[i]};
    ASSERT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
    const auto edits = Rename(i + 2, columns[i]).changes;
    ASSERT_EQ(edits.size(), 2) << reason;
    EXPECT_EQ(edits.at(uri).size(), counts[i]);
    for (const auto &edit : edits.at(uri))
      EXPECT_LT(edit["range"]["start"]["line"].get<int>(), 9);
    ASSERT_EQ(edits.at(caller).size(), 1);
    EXPECT_EQ(edits.at(caller)[0]["range"]["start"]["line"], 4);
  }
}

TEST_F(RenameTest, LocalparamWithUnrelatedWildcardAndGuardedMacros) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\ntb.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir,
                              "`ifndef GUARD\n`define GUARD\n"
                              "`define SET b = 1;\n`endif\n",
                              "macros.svh");
  const ScopedTestFile tb(sources_dir,
                          "`include \"macros.svh\"\n"
                          "module tb; int b; wire clk;\n`SET\n"
                          "soc dut(.*); endmodule\n",
                          "tb.sv");
  Open(
      "module ram;\n"
      "localparam int unsigned WORDS = 1024;\n"
      "logic memory [0:WORDS-1]; endmodule\n"
      "module rom; localparam WORDS = 8; logic mem[WORDS]; endmodule\n"
      "module soc(input clk); ram r(); rom q(); endmodule\n");
  const std::vector<verible::lsp::TextEdit> expected = {
      {{{1, 24}, {1, 29}}, "RAM_WORDS"}, {{{2, 16}, {2, 21}}, "RAM_WORDS"}};
  for (const auto &edit : expected) {
    verible::lsp::PrepareRenameParams prepare;
    prepare.textDocument.uri = uri;
    prepare.position = edit.range.start;
    EXPECT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
    const auto changes =
        Rename(prepare.position.line, prepare.position.character, "RAM_WORDS")
            .changes;
    ASSERT_EQ(changes.size(), 1) << reason;
    EXPECT_EQ(changes.at(uri), expected);
  }
  EXPECT_TRUE(Rename(1, 24, "b").changes.empty());
  ASSERT_TRUE(verible::file::SetContents(header.filename(),
                                         "`define SET b = dut.r.WORDS;\n")
                  .ok());
  EXPECT_TRUE(Rename(1, 24).changes.empty());
}

TEST_F(RenameTest, ParameterImplicitActuals) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const auto *kind : {"parameter", "localparam"}) {
    SCOPED_TRACE(kind);
    const std::string source =
        "module child(input logic foo); endmodule\n"
        "module m; " +
        std::string(kind) +
        " logic foo = 1;\n"
        "child u(.*); child v(.foo); endmodule\n";
    for (const bool formal : {true, false}) {
      SCOPED_TRACE(formal);
      Open(source);
      const auto original = handler.GetSnapshot();
      ASSERT_TRUE(original);
      EXPECT_TRUE(CheckModuleInstantiations(original->table()).empty());
      const auto changes =
          formal ? Rename(0, 25, "bar").changes
                 : Rename(1, 17 + std::string_view(kind).size(), "bar").changes;
      ASSERT_EQ(changes.size(), 1) << reason;
      const auto edits =
          changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
      ASSERT_EQ(edits.size(), 3);
      verible::lsp::EditTextBuffer buffer(source);
      for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
        ASSERT_TRUE(buffer.ApplyChange(
            {.range = it->range, .has_range = true, .text = it->newText}));
      }
      buffer.RequestContent([&](std::string_view updated) {
        const std::string expected =
            "module child(input logic " + std::string(formal ? "bar" : "foo") +
            "); endmodule\nmodule m; " + kind + " logic " +
            (formal ? "foo" : "bar") + " = 1;\n" +
            (formal
                 ? "child u(.bar(foo), .*); child v(.bar(foo)); endmodule\n"
                 : "child u(.foo(bar), .*); child v(.foo(bar)); endmodule\n");
        EXPECT_EQ(updated, expected);
        Open(updated);
      });
      const auto snapshot = handler.GetSnapshot();
      ASSERT_TRUE(snapshot);
      EXPECT_TRUE(CheckModuleInstantiations(snapshot->table()).empty());
      const auto &root = snapshot->table().Root();
      const auto &caller = root.Find("m")->second;
      const auto &child = root.Find("child")->second;
      for (const auto *instance : {"u", "v"}) {
        const auto connections =
            ResolvePortConnections(caller.Find(instance)->second);
        ASSERT_TRUE(connections);
        ASSERT_EQ(connections->size(), 1);
        const auto &connection = connections->front();
        EXPECT_EQ(connection.formal,
                  &child.Find(formal ? "bar" : "foo")->second);
        EXPECT_EQ(snapshot->FindDefinitionNode(connection.expression),
                  &caller.Find(formal ? "foo" : "bar")->second);
      }
    }
  }
  for (const auto *connection : {".fresh", ".*"}) {
    Open(std::string("module child(input WORDS, fresh); endmodule\n"
                     "module m; localparam WORDS=1; child u(") +
         connection + "); endmodule\n");
    EXPECT_TRUE(Rename(1, 21).changes.empty()) << connection;
  }
}

TEST_F(RenameTest, UnsafeParameterOverrides) {
  const std::string child = "module m #(parameter W=1); endmodule\n";
  Open(child);
  EXPECT_TRUE(Rename(0, 21).changes.empty());
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const std::string body :
       {"missing #(.W(1)) u();", "m #(.UNKNOWN(1)) u();", "m u(.W);",
        "m u(); defparam u.W=2;", "m #(.W(1), .W(2)) u();"}) {
    Open(child + "module a; " + body + " endmodule\n");
    EXPECT_TRUE(Rename(0, 21).changes.empty()) << body;
  }
}

TEST_F(RenameTest, ModuleWithGuardedMacros) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir,
                              "`ifndef GUARD\n`define GUARD\n"
                              "`define SET b = 1;\n`endif\n",
                              "macros.svh");
  Open(
      "`include \"macros.svh\"\n"
      "module fifo; endmodule module top; fifo u(); endmodule\n"
      "module tb; int b;\n`SET\nendmodule\n");
  EXPECT_EQ(Rename(1, 7).changes[uri].size(), 2) << reason;
  EXPECT_TRUE(Rename(1, 7, "b").changes.empty());
}

TEST_F(RenameTest, ModuleTypesAndLabelsAcrossProject) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\na.sv\nb.sv\n",
                            "verible.filelist");
  const ScopedTestFile a(sources_dir, "module a; endmodule\n", "a.sv");
  const std::string closed = "module b; fifo u_fifo(); endmodule // fifo\n";
  const ScopedTestFile b(sources_dir, closed, "b.sv");
  const std::string child =
      "module fifo #(parameter N=1); endmodule : fifo\n"
      "module unrelated; string fifo = \"fifo\"; endmodule\n";
  const std::string caller = "module a; fifo #(.N(2)) x(), y(); endmodule\n";
  Open(child);
  const auto open_uri = verible::lsp::PathToLSPUri(a.filename());
  const auto closed_uri = verible::lsp::PathToLSPUri(b.filename());
  const auto update = [&](const std::string &source) {
    auto buffer = verible::lsp::EditTextBuffer(source);
    buffer.set_last_global_version(++version);
    buffers.GetSubscriptionCallback()(open_uri, &buffer);
  };
  update(caller);
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  const auto changes = Rename(0, 7).changes;
  ASSERT_EQ(changes.size(), 3) << reason;
  EXPECT_EQ(Rename(0, 42).changes, changes);
  const auto apply = [&](const std::string &path, std::string source,
                         size_t count) {
    const auto edits =
        changes.at(path).get<std::vector<verible::lsp::TextEdit>>();
    EXPECT_EQ(edits.size(), count);
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      const auto &range = it->range;
      EXPECT_EQ(range.start.line, 0);
      EXPECT_EQ(range.end.line, 0);
      EXPECT_EQ(range.end.character, range.start.character + 4);
      EXPECT_EQ(source.substr(range.start.character, 4), "fifo");
      source.replace(range.start.character, 4, it->newText);
    }
    return source;
  };
  const auto updated = apply(uri, child, 2);
  const auto unsaved = apply(open_uri, caller, 1);
  const auto disk = apply(closed_uri, closed, 1);
  EXPECT_EQ(updated,
            "module fresh #(parameter N=1); endmodule : fresh\n"
            "module unrelated; string fifo = \"fifo\"; endmodule\n");
  EXPECT_EQ(unsaved, "module a; fresh #(.N(2)) x(), y(); endmodule\n");
  EXPECT_EQ(disk, "module b; fresh u_fifo(); endmodule // fifo\n");
  Open(updated);
  update(unsaved);
  ASSERT_TRUE(verible::file::SetContents(b.filename(), disk).ok());
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  ASSERT_TRUE(handler.GetSnapshot());
  EXPECT_TRUE(
      CheckModuleInstantiations(handler.GetSnapshot()->table()).empty());
  const auto reverse = Rename(0, 7, "fifo").changes;
  ASSERT_EQ(reverse.size(), 3) << reason;
  EXPECT_EQ(reverse.at(uri).size(), 2);
  EXPECT_EQ(reverse.at(open_uri).size(), 1);
  EXPECT_EQ(reverse.at(closed_uri).size(), 1);
}

TEST_F(RenameTest, ModuleBindTargetsAndTypes) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "module fifo #(parameter N=1); endmodule\n"
      "module monitor; endmodule module host; endmodule\n"
      "bind fifo monitor probe();\n"
      "bind host fifo #(.N(2)) u_fifo();\n");
  const auto changes = Rename(0, 7).changes;
  ASSERT_EQ(changes.at(uri).size(), 3) << reason;
  EXPECT_EQ(Rename(2, 5).changes, changes);
  EXPECT_EQ(Rename(3, 10).changes, changes);
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  EXPECT_EQ(changes.at(uri)[1]["range"]["start"]["character"], 5);
  EXPECT_EQ(changes.at(uri)[2]["range"]["start"]["character"], 10);
}

TEST_F(RenameTest, ModuleTypeInSharedHeader) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "bind fifo probe u();\n",
                              "caller.svh");
  Open(
      "module fifo; endmodule module probe; endmodule\n"
      "module a;\n`include \"caller.svh\"\nendmodule\n"
      "module b;\n`include \"caller.svh\"\nendmodule\n");
  const auto changes = Rename(0, 7).changes;
  ASSERT_EQ(changes.size(), 2) << reason;
  EXPECT_EQ(changes.at(verible::lsp::PathToLSPUri(header.filename())).size(),
            1);
  Open(
      "module fifo; endmodule module probe; endmodule\n"
      "module a;\n`include \"caller.svh\"\nendmodule\n"
      "module b; wire fifo;\n`include \"caller.svh\"\nendmodule\n");
  EXPECT_TRUE(Rename(0, 7).changes.empty());
}

TEST_F(RenameTest, RejectsUnsafeModuleRename) {
  Open("module fifo; endmodule\n");
  EXPECT_TRUE(Rename(0, 7).changes.empty());
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const auto *suffix :
       {" : wrong", " module fifo; endmodule", " module fresh; endmodule",
        " module top; wire fresh; fifo u(); endmodule",
        " config cfg; design work.fifo; endconfig", " library lib rtl/*.v;",
        " module top; wire fifo; fifo u(); endmodule",
        " bind fifo missing probe();", " bind missing fifo inst();",
        " module top; `TYPE u(); endmodule"}) {
    Open(std::string("module fifo; endmodule") + suffix + "\n");
    EXPECT_TRUE(Rename(0, 7).changes.empty()) << suffix;
  }
}

TEST_F(RenameTest, PackageWithGuardedMacros) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir,
                              "`ifndef GUARD\n`define GUARD\n"
                              "`define SET b = 1;\n`endif\n",
                              "macros.svh");
  Open(
      "`include \"macros.svh\"\n"
      "package cfg; int n; endpackage module top; int y = cfg::n; endmodule\n"
      "module tb; int b;\n`SET\nendmodule\n");
  EXPECT_EQ(Rename(1, 8).changes[uri].size(), 2) << reason;
  EXPECT_TRUE(Rename(1, 8, "b").changes.empty());
}

TEST_F(RenameTest, PackageReexportsPreserveMemberBindings) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\napi.sv\nclient.sv\n",
                            "verible.filelist");
  const std::string source =
      "package cfg; parameter int W = 8; endpackage : cfg\n";
  const std::string bridge =
      "package api; import cfg::W; export cfg::W; endpackage "
      "package all_api; import cfg::*; export cfg::*; endpackage\n";
  const std::string client =
      "module client; import api::*; localparam int X = W + cfg::W; "
      "string s = \"cfg\"; endmodule module other; int cfg; endmodule // cfg\n";
  const ScopedTestFile api(sources_dir, "package api; endpackage\n", "api.sv");
  const ScopedTestFile disk(sources_dir, client, "client.sv");
  const auto api_uri = verible::lsp::PathToLSPUri(api.filename());
  const auto disk_uri = verible::lsp::PathToLSPUri(disk.filename());
  const auto update = [&](const std::string &text) {
    auto buffer = verible::lsp::EditTextBuffer(text);
    buffer.set_last_global_version(++version);
    buffers.GetSubscriptionCallback()(api_uri, &buffer);
  };
  const auto check_bindings = [&](std::string_view package) {
    ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
    const auto snapshot = handler.GetSnapshot();
    ASSERT_TRUE(snapshot);
    const auto *file = snapshot->project().LookupRegisteredFile("client.sv");
    ASSERT_NE(file, nullptr);
    const auto text = file->GetTextStructure()->Contents();
    const auto *member =
        snapshot->FindDefinitionNode(text.substr(text.find("W +"), 1));
    ASSERT_NE(member, nullptr);
    EXPECT_EQ(member, snapshot->FindDefinitionNode(
                          text.substr(text.find("::W") + 2, 1)));
    ASSERT_NE(member->Parent(), nullptr);
    EXPECT_EQ(member->Parent()->Value().metatype, SymbolMetaType::kPackage);
    EXPECT_EQ(*member->Parent()->Key(), package);
  };
  Open(source);
  update(bridge);
  check_bindings("cfg");
  EXPECT_TRUE(Rename(0, 8, "api").changes.empty());
  const auto changes = Rename(0, 8).changes;
  ASSERT_EQ(changes.size(), 3) << reason;
  EXPECT_EQ(Rename(0, source.rfind("cfg")).changes, changes) << reason;
  const auto apply = [&](const std::string &path, std::string text,
                         size_t count) {
    const auto edits =
        changes.at(path).get<std::vector<verible::lsp::TextEdit>>();
    EXPECT_EQ(edits.size(), count);
    size_t limit = text.size();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      const auto &range = it->range;
      EXPECT_EQ(range.start.line, 0);
      EXPECT_EQ(range.end.line, 0);
      EXPECT_LE(range.end.character, limit);
      limit = range.start.character;
      EXPECT_EQ(range.end.character, limit + 3);
      EXPECT_EQ(text.substr(limit, 3), "cfg");
      EXPECT_EQ(it->newText, "fresh");
      text.replace(limit, 3, it->newText);
    }
    return text;
  };
  const auto renamed = apply(uri, source, 2);
  const auto forwarded = apply(api_uri, bridge, 4);
  const auto consumer = apply(disk_uri, client, 1);
  EXPECT_EQ(renamed,
            "package fresh; parameter int W = 8; endpackage : fresh\n");
  EXPECT_EQ(forwarded,
            "package api; import fresh::W; export fresh::W; endpackage "
            "package all_api; import fresh::*; export fresh::*; endpackage\n");
  EXPECT_EQ(consumer,
            "module client; import api::*; localparam int X = W + fresh::W; "
            "string s = \"cfg\"; endmodule module other; int cfg; endmodule // "
            "cfg\n");
  Open(renamed);
  update(forwarded);
  ASSERT_TRUE(verible::file::SetContents(disk.filename(), consumer).ok());
  check_bindings("fresh");
  EXPECT_EQ(Rename(0, 8, "cfg").changes.size(), 3) << reason;
}

TEST_F(RenameTest, PackageQualifierInSharedHeader) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "int x = cfg::W;\n", "use.svh");
  const std::string prefix =
      "package cfg; parameter int W = 8; endpackage\n"
      "module a;\n`include \"use.svh\"\nendmodule\nmodule b;\n";
  const std::string suffix = "`include \"use.svh\"\nendmodule\n";
  Open(prefix + suffix);
  const auto changes = Rename(0, 8).changes;
  ASSERT_EQ(changes.size(), 2) << reason;
  EXPECT_EQ(changes.at(verible::lsp::PathToLSPUri(header.filename())).size(),
            1);
  Open(prefix + "class cfg; static int W; endclass\n" + suffix);
  EXPECT_TRUE(Rename(0, 8).changes.empty());
}

TEST_F(RenameTest, PackageRequiresCompleteAndUnambiguousUses) {
  Open("package cfg; endpackage\n");
  EXPECT_TRUE(Rename(0, 8).changes.empty());
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const auto *tail :
       {" : different", " module m; import cfg::missing; endmodule",
        " module m; int x = cfg::missing; endmodule",
        " module m; int fresh; int x = cfg::W; endmodule",
        " package values; int fresh; endpackage module m; import values::*; "
        "int x = cfg::W; endmodule",
        " module m; import fresh::*; endmodule",
        " module m; int x = `READ(cfg::W); endmodule"}) {
    Open(std::string("package cfg; parameter int W = 1; endpackage") + tail +
         "\n");
    EXPECT_TRUE(Rename(0, 8).changes.empty()) << tail;
  }
}

TEST_F(RenameTest, InterfaceWithGuardedMacros) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir,
                              "`ifndef GUARD\n`define GUARD\n"
                              "`define SET b = 1;\n`endif\n",
                              "macros.svh");
  Open(
      "`include \"macros.svh\"\n"
      "interface bus; logic data; modport view(input data); endinterface "
      "module top(bus.view p); endmodule\n"
      "module tb; int b;\n`SET\nendmodule\n");
  EXPECT_EQ(Rename(1, 10).changes[uri].size(), 2) << reason;
  EXPECT_EQ(Rename(1, 35).changes[uri].size(), 2) << reason;
  EXPECT_TRUE(Rename(1, 10, "b").changes.empty());
}

TEST_F(RenameTest, InterfaceViewsKeepIndependentBindings) {
  using verible::file::testing::ScopedTestFile;
  using verible::lsp::Position;
  const ScopedTestFile list(sources_dir, "m.sv\ntop.sv\n", "verible.filelist");
  const ScopedTestFile file(sources_dir, "module old; endmodule\n", "m.sv");
  const std::string top =
      "module top; logic clk;\n"
      "bus_if #(.W(1)) link(.clk);\n"
      "client c(.bus(link.master));\n"
      "wire x = link.other.data;\n"
      "endmodule\n";
  const ScopedTestFile caller(sources_dir, top, "top.sv");
  const auto caller_uri = verible::lsp::PathToLSPUri(caller.filename());
  const std::string source =
      R"(interface bus_if #(parameter int W=1)(input logic clk);
  logic data;
  task send; endtask
  clocking cb @(posedge clk);
    input data, sampled = data;
  endclocking : cb
  modport master(input data, .alias_d(data), clocking cb, import send),
          other(output .data(data), export send);
endinterface : bus_if
module client(bus_if #(.W(1)).master bus);
  virtual interface bus_if.master view;
  initial begin
    bus.send();
    view.send();
    if (bus.data && view.cb.data && bus.alias_d && view.cb.sampled) begin end
  end
endmodule
interface spare; logic data; modport master(input data); endinterface : spare
)";
  Open(source);
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  const auto apply = [](const auto &edits, std::string text,
                        const std::string &old) {
    size_t limit = text.size();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      const auto edit = it->template get<verible::lsp::TextEdit>();
      const auto &range = edit.range;
      EXPECT_EQ(range.start.line, range.end.line);
      EXPECT_EQ(range.end.character - range.start.character,
                static_cast<int>(old.size()));
      size_t offset = 0;
      for (int line = 0; line < range.start.line; ++line)
        offset = text.find('\n', offset) + 1;
      offset += range.start.character;
      EXPECT_LE(offset + old.size(), limit);
      EXPECT_EQ(text.substr(offset, old.size()), old);
      EXPECT_EQ(edit.newText, "fresh");
      text.replace(offset, old.size(), edit.newText);
      limit = offset;
    }
    return text;
  };
  struct Case {
    std::string old;
    std::vector<Position> positions;
    size_t count;
    size_t caller_count;
    std::string collision;
  };
  for (const Case &test : std::vector<Case>{
           {"bus_if", {{0, 10}, {8, 15}, {9, 14}, {10, 20}}, 4, 1, "spare"},
           {"master", {{6, 10}, {9, 30}, {10, 27}}, 3, 1, "other"},
           {"bus", {{9, 37}, {12, 4}}, 4, 1, "view"},
           {"view", {{10, 34}, {13, 4}}, 4, 0, "bus"},
           {"cb", {{3, 11}, {5, 16}, {6, 54}, {14, 25}}, 5, 0, "data"},
           {"data", {{1, 8}, {4, 10}, {6, 23}, {14, 12}}, 8, 0, "alias_d"},
           {"alias_d", {{6, 30}, {14, 40}}, 2, 0, "data"},
           {"sampled", {{4, 16}, {14, 59}}, 2, 0, "data"},
           {"clk", {{0, 50}, {3, 24}}, 2, 1, "data"},
           {"send", {{2, 7}, {6, 65}, {7, 45}, {12, 8}}, 5, 0, "data"},
       }) {
    SCOPED_TRACE(test.old);
    const auto declaration = test.positions.front();
    const auto changes =
        Rename(declaration.line, declaration.character).changes;
    ASSERT_EQ(changes.size(), test.caller_count ? 2u : 1u) << reason;
    ASSERT_EQ(changes.at(uri).size(), test.count);
    for (const auto &pos : test.positions) {
      EXPECT_EQ(Rename(pos.line, pos.character).changes, changes) << reason;
      EXPECT_TRUE(
          Rename(pos.line, pos.character, test.collision).changes.empty());
    }
    const auto updated = apply(changes.at(uri), source, test.old);
    EXPECT_EQ(updated.substr(updated.find("interface spare")),
              source.substr(source.find("interface spare")));
    std::string disk = top;
    if (test.caller_count) {
      ASSERT_EQ(changes.at(caller_uri).size(), test.caller_count);
      if (test.old == "clk") {
        EXPECT_EQ(changes.at(caller_uri)[0]["newText"], "fresh(clk)");
        disk.replace(disk.find(".clk"), 4, ".fresh(clk)");
      } else {
        disk = apply(changes.at(caller_uri), top, test.old);
      }
      ASSERT_TRUE(verible::file::SetContents(caller.filename(), disk).ok());
    }
    Open(updated);
    ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
    const auto snapshot = handler.GetSnapshot();
    const auto &root = snapshot->table().Root();
    const auto *file = snapshot->project().LookupRegisteredFile("m.sv");
    ASSERT_NE(file, nullptr);
    const auto text = file->GetContent();
    const auto *target =
        snapshot->FindDefinitionNode(text.substr(updated.find("fresh"), 5));
    ASSERT_NE(target, nullptr);
    for (size_t offset = updated.find("fresh"); offset != std::string::npos;
         offset = updated.find("fresh", offset + 5)) {
      EXPECT_EQ(snapshot->FindDefinitionNode(text.substr(offset, 5)), target);
    }
    const auto &bus =
        root.Find(test.old == "bus_if" ? "fresh" : "bus_if")->second;
    const auto &master =
        bus.Find(test.old == "master" ? "fresh" : "master")->second;
    const auto &client = root.Find("client")->second;
    for (const auto name : {"bus", "view"}) {
      const auto &port = client.Find(test.old == name ? "fresh" : name)->second;
      EXPECT_EQ(LookupDeclaredType(port), &master);
    }
    const auto &parent = root.Find("top")->second;
    const auto connections = ResolvePortConnections(parent.Find("c")->second);
    ASSERT_TRUE(connections);
    ASSERT_EQ(connections->size(), 1u);
    EXPECT_EQ(connections->front().formal,
              &client.Find(test.old == "bus" ? "fresh" : "bus")->second);
    EXPECT_EQ(connections->front().expression,
              test.old == "master" ? "link.fresh" : "link.master");
    const auto reverse =
        Rename(declaration.line, declaration.character, test.old).changes;
    ASSERT_EQ(reverse.at(uri).size(), test.count);
    Open(source);
    if (test.caller_count) {
      ASSERT_TRUE(verible::file::SetContents(caller.filename(), top).ok());
    }
  }
}

TEST_F(RenameTest, InterfaceArrayPreservesIndependentModportAlias) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(interface link #(parameter int W = 4);
  logic [W-1:0] data;
  modport sink(input .payload(data), data);
endinterface
module consumer(link.sink bus);
  wire seen = bus.payload[0] ^ bus.data[0];
endmodule
module top;
  link #(.W(8)) lanes[1:0]();
  consumer left(.bus(lanes[0])), right(.bus(lanes[1]));
  wire seen = lanes[0].data[0] ^ lanes[1].data[0];
endmodule
interface spare; logic data; modport sink(input data); endinterface
)");
  const auto changes = Rename(1, 18).changes;
  ASSERT_EQ(changes.size(), 1u) << reason;
  const auto edits = changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
  ASSERT_EQ(edits.size(), 6u);
  EXPECT_EQ(edits[0].range.start.line, 1);
  EXPECT_EQ(edits[1].range.start.line, 2);
  EXPECT_EQ(edits[2].range.start.line, 2);
  EXPECT_EQ(edits[3].range.start.line, 5);
  EXPECT_EQ(edits[4].range.start.line, 10);
  EXPECT_EQ(edits[5].range.start.line, 10);
  for (const auto &edit : edits) {
    const auto pos = edit.range.start;
    EXPECT_EQ(Rename(pos.line, pos.character).changes, changes) << reason;
  }
  const auto alias = Rename(2, 23).changes;
  ASSERT_EQ(alias.size(), 1u) << reason;
  ASSERT_EQ(alias.at(uri).size(), 2u);
  EXPECT_EQ(alias.at(uri)[1]["range"]["start"]["line"], 5);
  EXPECT_EQ(Rename(5, 20).changes, alias);
  EXPECT_EQ(Rename(8, 17).changes[uri].size(), 5u) << reason;
}

TEST_F(RenameTest, InterfaceImplicitConnectionsAndNonAnsiPorts) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(interface link(clk);
  input clk;
  modport sink(input clk);
endinterface
module child(bus);
  link.sink bus;
  wire used = bus.clk;
endmodule
module top;
  logic clk;
  link bus(.*);
  child a(.bus);
  child b(.*);
endmodule
)");
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  auto port = Rename(4, 13).changes;
  ASSERT_EQ(port[uri].size(), 5u) << reason;
  EXPECT_EQ(port, Rename(5, 12).changes);
  EXPECT_EQ(port[uri][3]["newText"], "fresh(bus)");
  EXPECT_EQ(port[uri][4]["newText"], ".fresh(bus), .*");
  auto instance = Rename(10, 7).changes;
  ASSERT_EQ(instance[uri].size(), 3u) << reason;
  EXPECT_EQ(instance[uri][1]["newText"], "bus(fresh)");
  EXPECT_EQ(instance[uri][2]["newText"], ".bus(fresh), .*");
  EXPECT_TRUE(Rename(11, 12).changes.empty());
  auto signal = Rename(0, 15).changes;
  ASSERT_EQ(signal[uri].size(), 5u) << reason;
  EXPECT_EQ(signal, Rename(6, 18).changes);
  EXPECT_EQ(signal[uri][4]["newText"], ".fresh(clk), .*");
  auto actual = Rename(9, 8).changes;
  ASSERT_EQ(actual[uri].size(), 2u) << reason;
  EXPECT_EQ(actual[uri][1]["newText"], ".clk(fresh), .*");
  EXPECT_TRUE(Rename(10, 7, "clk").changes.empty());
}

TEST_F(RenameTest, InterfaceRefusesIncompleteBindings) {
  using verible::file::testing::ScopedTestFile;
  Open("interface link; modport sink(); endinterface\n");
  EXPECT_TRUE(Rename(0, 10).changes.empty());
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  for (const auto *source : {
           "interface link; endinterface : wrong\n",
           "interface link; endinterface\nmodule m; virtual link.missing v; "
           "endmodule\n",
           "interface link; endinterface\nmodule m; link x(); wire y = "
           "x.missing; endmodule\n",
           "interface link; endinterface\nmodule m; virtual link v; logic "
           "fresh; endmodule\n"
           "module other; logic link; endmodule\n"
           "module nested; logic fresh; virtual link v; endmodule\n",
       }) {
    Open(source);
    EXPECT_TRUE(Rename(0, 10).changes.empty()) << source;
  }
  Open(R"(interface link;
  logic data, hidden;
  modport sink(input data);
endinterface
module consumer(link.sink bus);
  virtual link.sink view;
  wire x = bus.hidden;
  wire y = view.hidden;
endmodule
)");
  EXPECT_TRUE(Rename(1, 15).changes.empty());
  EXPECT_TRUE(Rename(2, 10).changes.empty());
  EXPECT_TRUE(Rename(5, 21).changes.empty());
  Open(R"(interface link;
  logic data;
  modport sink(input data);
endinterface
module consumer;
  virtual missing.sink view;
  wire x = view.data;
endmodule
)");
  EXPECT_TRUE(Rename(1, 8).changes.empty());
  EXPECT_TRUE(Rename(2, 10).changes.empty());
  EXPECT_TRUE(Rename(5, 23).changes.empty());
  Open(R"(interface link; logic data; endinterface
module child(input fresh); endmodule
module top; link bus(); child c(.*); endmodule
)");
  EXPECT_TRUE(Rename(2, 17).changes.empty());
}

TEST_F(RenameTest, InterfaceHeaderBindingsMustAgree) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "wire y = bus.data;\n", "uses.svh");
  Open(R"(interface first; logic data; endinterface
interface second; logic data; endinterface
module one(first bus);
`include "uses.svh"
endmodule
module two(second bus);
`include "uses.svh"
endmodule
)");
  EXPECT_TRUE(Rename(0, 24).changes.empty());
  EXPECT_TRUE(Rename(1, 25).changes.empty());
  Open(R"(interface first; logic data; endinterface
module one(first bus);
`include "uses.svh"
endmodule
module two(first bus);
`include "uses.svh"
endmodule
)");
  const auto changes = Rename(0, 24).changes;
  ASSERT_EQ(changes.size(), 2u) << reason;
  EXPECT_EQ(changes[verible::lsp::PathToLSPUri(header.filename())].size(), 1u);
}

TEST_F(RenameTest, UnsavedBuffersWithEquivalentUris) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\ncaller.sv\n",
                            "verible.filelist");
  const ScopedTestFile caller(sources_dir, "module top; endmodule\n",
                              "caller.sv");
  Open("module m(input logic data); endmodule\n");
  // The editor can escape a path character differently from PathToLSPUri.
  auto client_uri = verible::lsp::PathToLSPUri(caller.filename());
  client_uri.replace(client_uri.size() - 9, 1, "%63");
  verible::lsp::EditTextBuffer buffer(
      "module top; logic data;\nm u(.data(data)); endmodule\n");
  buffer.set_last_global_version(++version);
  buffers.GetSubscriptionCallback()(client_uri, &buffer);
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {0, 21};
  EXPECT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
  const auto changes = Rename(0, 21).changes;
  ASSERT_EQ(changes.size(), 2);
  EXPECT_EQ(changes.at(client_uri).size(), 1);
  EXPECT_EQ(changes.at(client_uri)[0]["range"]["start"]["line"], 1);
  handler.DeferAnalysis(true);
  buffer.set_last_global_version(++version);
  buffers.GetSubscriptionCallback()(client_uri, &buffer);
  EXPECT_TRUE(Rename(0, 21).changes.empty());
}

TEST_F(RenameTest, EnumLiteralAndTypedefAliases) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\nclient.sv\n",
                            "verible.filelist");
  const std::string caller =
      "module client; import p::IDLE;\n"
      "p::state_t x = IDLE;\n"
      "p::alias_t y = p::IDLE; endmodule\n";
  const ScopedTestFile client(sources_dir, caller, "client.sv");
  const auto disk = verible::lsp::PathToLSPUri(client.filename());
  const std::string source = R"(package p;
typedef enum {IDLE, BUSY} state_t;
typedef state_t alias_t;
endpackage
module m; import p::*;
alias_t a = IDLE;
state_t b = state_t'(p::IDLE);
endmodule
module other; typedef enum {IDLE} state_t; state_t c = IDLE; endmodule
)";
  Open(source);
  const auto literal = Rename(1, 14).changes;
  ASSERT_EQ(literal.size(), 2u) << reason;
  EXPECT_EQ(literal.at(uri).size(), 3u);
  EXPECT_EQ(literal.at(disk).size(), 3u);
  EXPECT_EQ(Rename(5, 12).changes, literal) << reason;
  EXPECT_EQ(Rename(6, 24).changes, literal) << reason;
  EXPECT_TRUE(Rename(1, 14, "BUSY").changes.empty());
  EXPECT_TRUE(Rename(1, 14, "alias_t").changes.empty());

  const auto type = Rename(1, 26).changes;
  ASSERT_EQ(type.size(), 2u) << reason;
  EXPECT_EQ(type.at(uri).size(), 4u);
  EXPECT_EQ(type.at(disk).size(), 1u);
  EXPECT_EQ(Rename(6, 12).changes, type) << reason;
  const auto alias = Rename(2, 16).changes;
  ASSERT_EQ(alias.size(), 2u) << reason;
  EXPECT_EQ(alias.at(uri).size(), 2u);
  EXPECT_EQ(alias.at(disk).size(), 1u);
  EXPECT_EQ(Rename(5, 0).changes, alias) << reason;

  const auto apply = [&](const std::string &path, std::string text) {
    const auto edits =
        literal.at(path).get<std::vector<verible::lsp::TextEdit>>();
    size_t limit = text.size();
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
      const auto &range = it->range;
      EXPECT_EQ(range.start.line, range.end.line);
      size_t offset = 0;
      for (int line = 0; line < range.start.line; ++line)
        offset = text.find('\n', offset) + 1;
      offset += range.start.character;
      EXPECT_LE(offset + 4, limit);
      EXPECT_EQ(range.end.character, range.start.character + 4);
      EXPECT_EQ(text.substr(offset, 4), "IDLE");
      EXPECT_EQ(it->newText, "fresh");
      text.replace(offset, 4, it->newText);
      limit = offset;
    }
    return text;
  };
  const auto updated = apply(uri, source);
  const auto closed = apply(disk, caller);
  EXPECT_EQ(updated, R"(package p;
typedef enum {fresh, BUSY} state_t;
typedef state_t alias_t;
endpackage
module m; import p::*;
alias_t a = fresh;
state_t b = state_t'(p::fresh);
endmodule
module other; typedef enum {IDLE} state_t; state_t c = IDLE; endmodule
)");
  EXPECT_EQ(closed,
            "module client; import p::fresh;\n"
            "p::state_t x = fresh;\n"
            "p::alias_t y = p::fresh; endmodule\n");
  Open(updated);
  ASSERT_TRUE(verible::file::SetContents(client.filename(), closed).ok());
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  const auto reverse = Rename(1, 14, "IDLE").changes;
  ASSERT_EQ(reverse.size(), 2u) << reason;
  EXPECT_EQ(reverse.at(uri).size(), 3u);
  EXPECT_EQ(reverse.at(disk).size(), 3u);
  EXPECT_EQ(Rename(6, 24, "IDLE").changes, reverse);
}

TEST_F(RenameTest, AggregateSelectorsAndPatternKeys) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  std::string source = R"(module m;
typedef struct packed {logic bit_a, bit_b;} first_t;
typedef union packed {logic bit_a, bit_b;} second_t;
typedef first_t alias_t;
alias_t a = '{bit_a:1, bit_b:0};
second_t b = '{bit_a:0};
logic bit_a;
initial begin
  a.bit_a = b.bit_a;
  a = '{bit_a:bit_a, default:0};
end
endmodule
)";
  Open(source);
  const auto changes = Rename(1, 29).changes;
  ASSERT_EQ(changes.size(), 1u) << reason;
  const std::vector<verible::lsp::TextEdit> expected{
      {{{1, 29}, {1, 34}}, "fresh"},
      {{{4, 14}, {4, 19}}, "fresh"},
      {{{8, 4}, {8, 9}}, "fresh"},
      {{{9, 8}, {9, 13}}, "fresh"}};
  EXPECT_EQ(changes.at(uri), nlohmann::json(expected));
  EXPECT_EQ(Rename(8, 4).changes, changes) << reason;
  EXPECT_EQ(Rename(9, 8).changes, changes) << reason;
  EXPECT_TRUE(Rename(1, 29, "bit_b").changes.empty());
  EXPECT_EQ(Rename(8, 14).changes[uri].size(), 3u) << reason;
  EXPECT_EQ(Rename(9, 14).changes[uri].size(), 2u) << reason;
  for (auto it = expected.rbegin(); it != expected.rend(); ++it) {
    const auto &start = it->range.start;
    size_t offset = 0;
    for (int line = 0; line < start.line; ++line)
      offset = source.find('\n', offset) + 1;
    source.replace(offset + start.character, 5, it->newText);
  }
  Open(source);
  ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
  EXPECT_EQ(Rename(9, 8, "bit_a").changes[uri].size(), 4u) << reason;
  EXPECT_EQ(Rename(8, 14).changes[uri].size(), 3u) << reason;
  EXPECT_EQ(Rename(9, 14).changes[uri].size(), 2u) << reason;
}

TEST_F(RenameTest, NestedPatternsAndUnknownReceivers) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string source = R"(package p;
typedef struct packed {logic flag;} item_t;
typedef struct packed {item_t item; logic flag;} outer_t;
endpackage
module m;
p::outer_t x = '{item:'{flag:0}, flag:1};
initial x.item = p::item_t'{flag:1};
endmodule
)";
  Open(source);
  const auto changes = Rename(1, 29).changes;
  ASSERT_EQ(changes.size(), 1u) << reason;
  EXPECT_EQ(changes.at(uri).size(), 3u);
  EXPECT_EQ(Rename(5, 24).changes, changes) << reason;
  EXPECT_EQ(Rename(6, 28).changes, changes) << reason;
  EXPECT_EQ(Rename(2, 42).changes[uri].size(), 2u) << reason;
  EXPECT_EQ(Rename(2, 31).changes[uri].size(), 3u) << reason;
  EXPECT_EQ(Rename(6, 20).changes[uri].size(), 3u) << reason;
  Open(source + "module bad; missing v = '{flag:0}; endmodule\n");
  EXPECT_TRUE(Rename(1, 29).changes.empty());
  EXPECT_TRUE(Rename(8, 26).changes.empty());
  Open(source + "module bad; missing v; wire y = v.flag; endmodule\n");
  EXPECT_TRUE(Rename(1, 29).changes.empty());
}

TEST_F(RenameTest, TypeRenameRequiresProjectAndRespectsImportCapture) {
  const std::string source =
      R"(package p; typedef enum {RED} color_t; endpackage
module m; import p::*; color_t c = RED; endmodule
)";
  Open(source);
  EXPECT_TRUE(Rename(0, 25).changes.empty());
  EXPECT_TRUE(Rename(0, 30).changes.empty());
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(source + "module n; import p::*; int taken; endmodule\n");
  EXPECT_TRUE(Rename(0, 25, "taken").changes.empty());
  Open(source + "module n; import p::*; int value = next_color; endmodule\n");
  EXPECT_TRUE(Rename(0, 25, "next_color").changes.empty());
  Open(source +
       "module n; import p::*; int taken; color_t t = RED; endmodule\n");
  EXPECT_TRUE(Rename(0, 30, "taken").changes.empty());
}

TEST_F(RenameTest, AggregateFieldSharedHeader) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "item_t a = '{flag:1};\n",
                              "uses.svh");
  const std::string source =
      R"(package p; typedef struct packed {logic flag;} item_t; endpackage
module a; import p::*;
`include "uses.svh"
endmodule
)";
  Open(source + R"(module b; import p::*;
`include "uses.svh"
endmodule
)");
  const auto changes = Rename(0, 40).changes;
  ASSERT_EQ(changes.size(), 2u) << reason;
  EXPECT_EQ(changes.at(verible::lsp::PathToLSPUri(header.filename())).size(),
            1u);
  Open(source + R"(module b; typedef struct packed {logic flag;} item_t;
`include "uses.svh"
endmodule
)");
  EXPECT_TRUE(Rename(0, 40).changes.empty());
  EXPECT_EQ(reason, "Source has conflicting bindings");
}

TEST_F(RenameTest, ArrayIndexIsAnExpression) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(module m;
typedef enum {FIRST, SECOND} index_t;
int data[2] = '{FIRST:1, default:0};
endmodule
)");
  const auto changes = Rename(1, 14).changes;
  ASSERT_EQ(changes.size(), 1u) << reason;
  EXPECT_EQ(changes.at(uri).size(), 2u);
  EXPECT_EQ(Rename(2, 16).changes, changes) << reason;
}

TEST_F(RenameTest, EnumReexportsAndWildcardCapture) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  const std::string source =
      R"(package p; typedef enum {IDLE} state_t; endpackage
package api; import p::IDLE; export p::IDLE; endpackage
module m; import api::*; int value = IDLE + api::IDLE; endmodule
)";
  Open(source);
  const auto changes = Rename(0, 25).changes;
  ASSERT_EQ(changes.size(), 1u) << reason;
  EXPECT_EQ(changes.at(uri).size(), 5u);
  EXPECT_EQ(Rename(1, 39).changes, changes) << reason;
  EXPECT_EQ(Rename(2, 49).changes, changes) << reason;
  Open(source + R"(package other; typedef enum {BUSY} state_t; endpackage
module n; import other::*; import p::*; int value = BUSY; endmodule
)");
  EXPECT_TRUE(Rename(0, 25, "BUSY").changes.empty());
  Open(source + "package api; int unrelated; endpackage\n");
  EXPECT_TRUE(Rename(0, 25).changes.empty());
}

TEST_F(RenameTest, StandaloneShadowing) {
  std::string source(
      "module m; initial begin\n"
      "int x = 1, y = x;\n"
      "begin int x; x = y; end\n"
      "begin int x; x++; end\n"
      "x = x + y; // x\n"
      "$display(\"x\", x); end endmodule\n");
  Open(source);
  for (int column : {4, 15}) {
    auto edit = Rename(1, column);
    ASSERT_EQ(edit.changes.size(), 1);
    ASSERT_EQ(edit.changes[uri].size(), 5);
  }
  EXPECT_EQ(Rename(2, 13).changes[uri].size(), 2);
  const auto edits =
      Rename(4, 0).changes[uri].get<std::vector<verible::lsp::TextEdit>>();
  ASSERT_EQ(edits.size(), 5);
  for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
    const auto &range = it->range;
    EXPECT_EQ(range.start.line, range.end.line);
    EXPECT_EQ(range.end.character, range.start.character + 1);
    size_t start = 0;
    for (int i = 0; i < range.start.line; ++i)
      start = source.find('\n', start) + 1;
    source.replace(start + range.start.character, 1, it->newText);
  }
  EXPECT_EQ(source,
            "module m; initial begin\n"
            "int fresh = 1, y = fresh;\n"
            "begin int x; x = y; end\n"
            "begin int x; x++; end\n"
            "fresh = fresh + y; // x\n"
            "$display(\"x\", fresh); end endmodule\n");
  Open(source);
  ASSERT_TRUE(
      buffers.FindBufferTrackerOrNull(uri)->current()->parsed_successfully());
  EXPECT_EQ(Rename(4, 0, "x").changes[uri].size(), 5);
  EXPECT_EQ(Rename(2, 13).changes[uri].size(), 2);
}

TEST_F(RenameTest, RejectsInvalidNamesAndCaptureInBothDirections) {
  Open(
      "module m; int outer; initial begin\n"
      "int x, y; y = outer;\n"
      "begin int inner; inner = x; end\n"
      "end endmodule\n");
  for (const auto *name : {"module", "x", "y", "outer", "inner", "a.b", "x ",
                           "x y", "", "1abc", "\\foo ", "$display"}) {
    EXPECT_TRUE(Rename(1, 4, name).changes.empty()) << name;
  }
  EXPECT_EQ(Rename(1, 4, "new_x").changes[uri].size(), 2);
}

TEST_F(RenameTest, RejectsEscapedLocalNames) {
  Open(R"(module m; initial begin
int abc; \abc  = 1; end endmodule
)");
  verible::lsp::PrepareRenameParams prepare;
  prepare.textDocument.uri = uri;
  prepare.position = {1, 4};
  EXPECT_FALSE(handler.FindRenameableRangeAtCursor(prepare, buffers));
  EXPECT_TRUE(Rename(1, 4, "renamed").changes.empty());

  Open(R"(module m; initial begin
int abc; abc = \renamed ; end endmodule
)");
  EXPECT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
  EXPECT_TRUE(Rename(1, 4, "renamed").changes.empty());
  EXPECT_EQ(Rename(1, 4, "other").changes[uri].size(), 2);
}

TEST_F(RenameTest, FunctionsTasksAndLoops) {
  Open(
      "module m;\n"
      "function automatic int f(input int arg);\n"
      "int x = arg; return x; endfunction : f\n"
      "task automatic t;\n"
      "int x; x = 0;\n"
      "for (int i = 0; i < 3; i++) x += i;\n"
      "endtask : t\nendmodule\n");
  EXPECT_EQ(Rename(2, 4).changes[uri].size(), 2);
  EXPECT_EQ(Rename(2, 20).changes[uri].size(), 2);
  EXPECT_EQ(Rename(4, 7).changes[uri].size(), 3);
  EXPECT_EQ(Rename(5, 9).changes[uri].size(), 4);
  EXPECT_EQ(Rename(5, 16).changes[uri].size(), 4);
  EXPECT_TRUE(Rename(2, 8).changes.empty());
}

TEST_F(RenameTest, AutomaticVariableInNamedBlockIsLocal) {
  Open(
      "module m; initial begin : blk\n"
      "automatic int x; x = 0; end : blk endmodule\n");
  EXPECT_EQ(Rename(1, 14).changes[uri].size(), 2);
}

TEST_F(RenameTest, IndexedHierarchyAcrossFiles) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\ncaller.sv\n",
                            "verible.filelist");
  const std::string source =
      "module fifo; logic data; endmodule\n"
      "module bank;\n"
      "for (genvar i=0; i<3; i++) begin : lanes\n"
      "fifo u_fifo[1:0]();\n"
      "wire x = i;\n"
      "end : lanes\n"
      "endmodule\n"
      "module tb; bank top(); wire y = top.lanes[2].u_fifo[1].data; endmodule\n"
      "module unrelated; if (1) begin : lanes fifo u_fifo(); end : lanes "
      "endmodule\n";
  const std::string caller =
      "module observer; wire z = tb.top.lanes[1].u_fifo[0].data; endmodule\n";
  const ScopedTestFile closed(sources_dir, caller, "caller.sv");
  const auto disk = verible::lsp::PathToLSPUri(closed.filename());
  for (const auto &[name, count] : std::vector<std::pair<std::string, int>>{
           {"top", 2}, {"lanes", 3}, {"u_fifo", 2}, {"data", 2}, {"i", 4}}) {
    SCOPED_TRACE(name);
    Open(source);
    ASSERT_TRUE(verible::file::SetContents(closed.filename(), caller).ok());
    ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
    const auto line = name == "i" ? 4 : 7;
    const auto start = source.find(name == "i" ? "wire x" : "module tb");
    const int col =
        source.find(name == "i" ? "i;" : name, source.find("=", start)) - start;
    // Keep columns stable when checking every edited site in reverse.
    const std::string replacement(name.size(), 'r');
    const auto changes = Rename(line, col, replacement).changes;
    ASSERT_EQ(changes.size(), name == "i" ? 1u : 2u) << reason;
    const auto apply = [&](const std::string &path, std::string text,
                           int expected) {
      const auto edits =
          changes.at(path).get<std::vector<verible::lsp::TextEdit>>();
      EXPECT_EQ(edits.size(), expected);
      size_t limit = text.size();
      for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
        const auto &range = it->range;
        size_t offset = 0;
        for (int n = 0; n < range.start.line; ++n)
          offset = text.find('\n', offset) + 1;
        offset += range.start.character;
        EXPECT_EQ(range.start.line, range.end.line);
        EXPECT_EQ(range.end.character - range.start.character, name.size());
        EXPECT_LE(offset + name.size(), limit);
        EXPECT_EQ(text.substr(offset, name.size()), name);
        EXPECT_EQ(it->newText, replacement);
        limit = offset;
        text.replace(offset, name.size(), it->newText);
      }
      return text;
    };
    const auto updated = apply(uri, source, count);
    EXPECT_EQ(updated.substr(updated.find("module unrelated")),
              source.substr(source.find("module unrelated")));
    if (name != "i") {
      ASSERT_TRUE(
          verible::file::SetContents(closed.filename(), apply(disk, caller, 1))
              .ok());
    }
    Open(updated);
    ASSERT_TRUE(handler.BuildProjectSymbolTable().empty());
    for (const auto &edit :
         changes.at(uri).get<std::vector<verible::lsp::TextEdit>>()) {
      const auto pos = edit.range.start;
      const auto reverse = Rename(pos.line, pos.character, name).changes;
      ASSERT_EQ(reverse.size(), changes.size()) << reason;
      EXPECT_EQ(reverse.at(uri).size(), count);
    }
  }
}

TEST_F(RenameTest, HierarchyBindTargets) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "module fifo; endmodule module monitor; endmodule\n"
      "module top; fifo dut[1:0](); endmodule\n"
      "bind top.dut[0] monitor a();\n"
      "bind fifo : top.dut[1] monitor b();\n"
      "bind top monitor injected();\n");
  EXPECT_TRUE(Rename(1, 17, "injected").changes.empty());
  for (auto [line, col] :
       std::vector<std::pair<int, int>>{{1, 17}, {2, 9}, {3, 16}})
    EXPECT_EQ(Rename(line, col).changes[uri].size(), 3) << reason;
}

TEST_F(RenameTest, HierarchyLabelsAndDisable) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "module m;\n"
      "initial begin : work\n"
      "fork : jobs\n"
      "disable jobs;\n"
      "join : jobs\n"
      "end : work\n"
      "initial disable work;\n"
      "endmodule\n");
  for (auto [line, col] : std::vector<std::pair<int, int>>{
           {1, 16}, {2, 7}, {3, 8}, {4, 7}, {5, 6}, {6, 16}})
    EXPECT_EQ(Rename(line, col).changes[uri].size(), 3) << reason;
}

TEST_F(RenameTest, HierarchyInterfaceAndGenvar) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "interface bus; logic req; endinterface\n"
      "module m; genvar j; bus link();\n"
      "for(j=0;j<2;j++) begin : row\n"
      "wire x = link.req; end : row\n"
      "endmodule\n");
  for (int col : {4, 8, 12})
    EXPECT_EQ(Rename(2, col).changes[uri].size(), 4) << reason;
  EXPECT_EQ(Rename(1, 17).changes[uri].size(), 4) << reason;
  EXPECT_EQ(Rename(1, 24).changes[uri].size(), 2) << reason;
  EXPECT_EQ(Rename(3, 9).changes[uri].size(), 2) << reason;
  EXPECT_TRUE(Rename(1, 24, "j").changes.empty());
  EXPECT_TRUE(Rename(1, 17, "link").changes.empty());
}

TEST_F(RenameTest, NestedGenerateRenameKeepsSiblingBindings) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(R"(module grid;
  for (genvar i=0; i<2; ++i) begin : row
    for (genvar j=0; j<2; ++j) begin : col
      wire value = i ^ j;
    end : col
    if (1) begin
      wire value = i;
    end
  end : row
  if (1) begin : sibling
    wire value;
  end
  wire x = row[0].col[1].value ^ sibling.value;
endmodule
)");
  const auto changes = Rename(3, 11).changes;
  ASSERT_EQ(changes.size(), 1u) << reason;
  const auto edits = changes.at(uri).get<std::vector<verible::lsp::TextEdit>>();
  ASSERT_EQ(edits.size(), 2u);
  EXPECT_EQ(edits[0].range.start.line, 3);
  EXPECT_EQ(edits[1].range.start.line, 12);
  EXPECT_EQ(edits[1].range.start.character, 25);
  EXPECT_EQ(Rename(12, 25).changes, changes);
  EXPECT_EQ(Rename(10, 10).changes[uri].size(), 2u) << reason;
  EXPECT_EQ(Rename(6, 12).changes[uri].size(), 1u) << reason;
  EXPECT_EQ(Rename(2, 40).changes[uri].size(), 3u) << reason;
  EXPECT_EQ(Rename(3, 19).changes[uri].size(), 5u) << reason;
}

TEST_F(RenameTest, ConditionalGenerateScopeAndCapture) {
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  Open(
      "module m; wire taken;\n"
      "if (1) begin : lane wire x; end : lane\n"
      "wire y = lane.x; // lane.x\n"
      "initial begin : other int nested; disable other; end : other\n"
      "endmodule\n");
  for (auto [line, col] :
       std::vector<std::pair<int, int>>{{1, 15}, {1, 34}, {2, 9}}) {
    EXPECT_EQ(Rename(line, col).changes[uri].size(), 3) << reason;
    EXPECT_TRUE(Rename(line, col, "taken").changes.empty());
  }
  EXPECT_TRUE(Rename(3, 16, "nested").changes.empty());
  EXPECT_TRUE(Rename(3, 16, "lane").changes.empty());
}

TEST_F(RenameTest, InstanceWithUnrelatedWildcard) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(
      sources_dir, "`ifndef GUARD\n`define GUARD\n`endif\n", "macros.svh");
  Open(
      "`include \"macros.svh\"\n"
      "module ram; logic data; endmodule\n"
      "module soc(input clk); ram mem(); endmodule\n"
      "module tb; wire clk; soc dut(.*); wire x = dut.mem.data; endmodule\n");
  for (const auto &pos :
       {verible::lsp::Position{2, 27}, verible::lsp::Position{3, 47}}) {
    verible::lsp::PrepareRenameParams prepare;
    prepare.textDocument.uri = uri;
    prepare.position = pos;
    EXPECT_TRUE(handler.FindRenameableRangeAtCursor(prepare, buffers));
    EXPECT_EQ(Rename(pos.line, pos.character).changes[uri].size(), 2) << reason;
  }
  for (const auto *connection : {".mem", ".fresh", ".*"}) {
    Open(std::string(
             "module ram; endmodule module child(input mem, fresh); endmodule\n"
             "module top; ram mem(); child u(") +
         connection + "); endmodule\n");
    EXPECT_TRUE(Rename(1, 16).changes.empty()) << connection;
  }
}

TEST_F(RenameTest, HierarchySharedHeaderAndImplicitConnections) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "m.sv\n", "verible.filelist");
  const ScopedTestFile header(sources_dir, "wire x = dut.data;\n", "use.svh");
  const std::string source =
      "module child; logic data; endmodule\n"
      "module a; child dut();\n`include \"use.svh\"\nendmodule\n";
  Open(source + "module b; child dut();\n`include \"use.svh\"\nendmodule\n");
  EXPECT_TRUE(Rename(1, 16).changes.empty());
  Open(source);
  const auto changes = Rename(1, 16).changes;
  ASSERT_EQ(changes.size(), 2) << reason;
  EXPECT_EQ(changes.at(verible::lsp::PathToLSPUri(header.filename())).size(),
            1);
  Open(
      "interface bus; endinterface module sink(bus link); endmodule\n"
      "module m; bus link(); sink s(.link); endmodule\n");
  auto shorthand = Rename(1, 14).changes;
  ASSERT_EQ(shorthand[uri].size(), 2u);
  EXPECT_EQ(shorthand[uri][1]["newText"], "link(fresh)");
  Open(
      "interface bus; endinterface module sink(bus link); endmodule\n"
      "module m; bus link(); sink s(.*); endmodule\n");
  auto wildcard = Rename(1, 14).changes;
  ASSERT_EQ(wildcard[uri].size(), 2u);
  EXPECT_EQ(wildcard[uri][1]["newText"], ".link(fresh), .*");
  Open("module m; unknown dut(); endmodule\n");
  EXPECT_TRUE(Rename(0, 18).changes.empty());
}

TEST_F(RenameTest, HierarchyRefusesPartialPaths) {
  const std::string decl = "module child; endmodule module m; child dut();\n";
  Open(decl + "endmodule\n");
  EXPECT_TRUE(Rename(0, 40).changes.empty());
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  for (const std::string path : {"unknown.dut", "dut.missing", "genblk1.dut"}) {
    Open(decl + "wire y = " + path + "; endmodule\n");
    EXPECT_TRUE(Rename(0, 40).changes.empty()) << path;
  }
  Open(decl + "wire y = dut; endmodule\n");
  EXPECT_TRUE(Rename(0, 40, "y").changes.empty());
  Open("module m; initial begin : work end : wrong endmodule\n");
  EXPECT_TRUE(Rename(0, 26).changes.empty());
}

TEST_F(RenameTest, RequiresProjectForHierarchicalAccess) {
  Open(
      "module m;\nlogic x; wire w;\ninitial begin : blk\n"
      "int y; y = x; end : blk\ninitial blk.y = 1; endmodule\n");
  EXPECT_TRUE(Rename(1, 6).changes.empty());
  EXPECT_TRUE(Rename(1, 14).changes.empty());
  EXPECT_TRUE(Rename(3, 4).changes.empty());
  const verible::file::testing::ScopedTestFile list(sources_dir, "m.sv\n",
                                                    "verible.filelist");
  EXPECT_EQ(Rename(1, 6).changes[uri].size(), 2);
  EXPECT_EQ(Rename(3, 4).changes[uri].size(), 3);
  EXPECT_EQ(Rename(4, 12).changes[uri].size(), 3);
}

TEST_F(RenameTest, RejectsUneditableUseAndObsoleteSnapshot) {
  Open("module m; initial begin\nint x; x = `VALUE(x); end endmodule\n");
  EXPECT_TRUE(Rename(1, 4).changes.empty());
  Open("module m; initial begin\nint x; x++; end endmodule\n");
  ASSERT_NE(handler.GetSnapshot(), nullptr);
  handler.DeferAnalysis(true);
  handler.Invalidate();
  EXPECT_TRUE(Rename(1, 4).changes.empty());
}

TEST_F(SymbolTableHandlerTest, UpdateWithUnparseableEditorContentRegression) {
  std::string_view filelist_content;
  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, filelist_content, "verible.filelist");
  const std::string uri = verible::lsp::PathToLSPUri(sources_dir + "/a.sv");
  std::shared_ptr<VerilogProject> project = std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>(), "");
  SymbolTableHandler symbol_table_handler;
  symbol_table_handler.SetProject(project);

  verilog::BufferTrackerContainer parsed_buffers;
  parsed_buffers.AddChangeListener(
      symbol_table_handler.CreateBufferTrackerListener());

  // We want to make sure that every change updates the project file with
  // the latest content.
  //
  // The verilog_project would react badly if it gets the exact same content
  // twice, as it would want to register its string_view locations in its
  // reverse map.
  //
  // If we'd filter to only send 'last_good()' content, which stays the same
  // while we have bad content, we'd attempt to register the same range.
  // multiple times with the project.
  //
  // So walking through the sequence good content (sets current() and
  // last_good()), parse error content (sets only current(), but leaves
  // last_good() as-is), and good content again (replaces current() as well
  // as last_good()), we make sure that this sequence will work.
  // Give our file list a valid content
  auto a_buffer = verible::lsp::EditTextBuffer(kSampleModuleA);
  a_buffer.set_last_global_version(1);
  parsed_buffers.GetSubscriptionCallback()(uri, &a_buffer);

  // Now, the content in the editor becomes invalid.
  auto broken_buffer = verible::lsp::EditTextBuffer("invalid-file");
  broken_buffer.set_last_global_version(2);
  parsed_buffers.GetSubscriptionCallback()(uri, &broken_buffer);

  // ... back to a valid parsed file. This replaces the previously broken file.
  a_buffer.set_last_global_version(3);
  parsed_buffers.GetSubscriptionCallback()(uri, &a_buffer);
}

TEST_F(SymbolTableHandlerTest, BackgroundOverlayCoalescingAndCancellation) {
  SymbolTableHandler dispatch, worker;
  dispatch.DeferAnalysis(true);
  dispatch.SetProject(std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>{}, "test-corpus"));
  BufferTrackerContainer buffers;
  buffers.AddChangeListener(dispatch.CreateBufferTrackerListener());
  const auto update = buffers.GetSubscriptionCallback();
  const auto uri = verible::lsp::PathToLSPUri(sources_dir + "/editor.sv");
  int version = 0;
  const auto change = [&](const std::string &text) {
    verible::lsp::EditTextBuffer buffer(text);
    buffer.set_last_global_version(++version);
    update(uri, &buffer);
  };
  change("module first; endmodule");
  auto initial = worker.Analyze(dispatch.TakeChanges(), [] { return false; });
  ASSERT_NE(initial, nullptr);
  dispatch.Publish(initial);
  change("module second; endmodule");
  change("module third; endmodule");
  auto edits = dispatch.TakeChanges();
  ASSERT_EQ(edits.overlays.size(), 1);
  EXPECT_EQ(worker.Analyze(edits, [] { return true; }), nullptr);
  EXPECT_EQ(dispatch.GetSnapshot(), initial);
  const auto retry =
      worker.Analyze(dispatch.TakeChanges(), [] { return false; });
  ASSERT_NE(retry, nullptr);
  dispatch.Publish(retry);
  const auto &root = dispatch.GetSnapshot()->table().Root();
  EXPECT_EQ(root.Find("first"), root.end());
  EXPECT_EQ(root.Find("second"), root.end());
  EXPECT_NE(root.Find("third"), root.end());
}

TEST_F(SymbolTableHandlerTest, RetainSnapshotAcrossEditCloseAndProjectReset) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "a.sv\nb.sv\n", "verible.filelist");
  const ScopedTestFile disk(sources_dir, "module disk; endmodule\n", "a.sv");
  const ScopedTestFile user(sources_dir, "module b; original u(); endmodule\n",
                            "b.sv");
  SymbolTableHandler handler;
  handler.SetProject(std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>{}, "test-corpus"));
  BufferTrackerContainer buffers;
  buffers.AddChangeListener(handler.CreateBufferTrackerListener());
  const auto update = buffers.GetSubscriptionCallback();
  const auto uri = verible::lsp::PathToLSPUri(disk.filename());
  verible::lsp::EditTextBuffer initial("\nmodule original; endmodule\n");
  initial.set_last_global_version(1);
  update(uri, &initial);
  auto old = handler.GetSnapshot();
  ASSERT_NE(old, nullptr);
  EXPECT_EQ(old, handler.GetSnapshot());
  EXPECT_EQ(old->table().Project(), &old->project());
  std::weak_ptr<const ProjectSnapshot> retired = old;
  std::weak_ptr<const VerilogAnalyzer> parser =
      buffers.FindBufferTrackerOrNull(uri)->current()->shared_parser();

  verible::lsp::EditTextBuffer edit("module changed; endmodule\n");
  edit.set_last_global_version(2);
  update(uri, &edit);
  const auto changed = handler.GetSnapshot();
  EXPECT_GT(changed->revision(), old->revision());
  const auto &root = changed->table().Root();
  EXPECT_EQ(root.Find("original"), root.end());
  EXPECT_NE(root.Find("changed"), root.end());
  EXPECT_EQ(changed->project().LookupRegisteredFile("b.sv"),
            old->project().LookupRegisteredFile("b.sv"));
  EXPECT_NE(changed->project().LookupRegisteredFile("a.sv"),
            old->project().LookupRegisteredFile("a.sv"));

  update(uri, nullptr);
  const auto closed = handler.GetSnapshot();
  EXPECT_NE(closed->table().Root().Find("disk"), closed->table().Root().end());
  EXPECT_EQ(closed->table().Root().Find("changed"),
            closed->table().Root().end());
  handler.SetProject(nullptr);
  EXPECT_EQ(handler.GetSnapshot(), nullptr);
  ASSERT_FALSE(parser.expired());
  const auto &before = old->table().Root();
  const auto def = before.Find("original");
  ASSERT_NE(def, before.end());
  const auto *file = old->project().LookupFileOrigin(def->first);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file, def->second.Value().file_origin);
  EXPECT_EQ(closed->project().LookupFileOrigin(def->first), nullptr);
  const auto range = file->GetTextStructure()->GetRangeForText(def->first);
  EXPECT_EQ(range.start.line, 1);
  EXPECT_EQ(range.start.column, 7);
  EXPECT_EQ(range.end.column, 15);
  const auto use = before.Find("b");
  ASSERT_NE(use, before.end());
  const auto &refs = use->second.Value().local_references_to_bind;
  ASSERT_FALSE(refs.empty());
  ASSERT_NE(refs.front().components, nullptr);
  const auto &ref = refs.front().components->Value();
  EXPECT_EQ(ref.identifier, "original");
  EXPECT_EQ(ref.resolved_symbol, &def->second);
  EXPECT_EQ(old->FindDefinitionNode(ref.identifier), &def->second);
  EXPECT_EQ(changed->FindDefinitionNode(ref.identifier), nullptr);
  const auto *origin = old->project().LookupFileOrigin(ref.identifier);
  ASSERT_NE(origin, nullptr);
  EXPECT_EQ(origin->Corpus(), "test-corpus");
  old.reset();
  EXPECT_TRUE(retired.expired());
  EXPECT_TRUE(parser.expired());
}

TEST_F(SymbolTableHandlerTest, SnapshotMatchesIndependentFullBuild) {
  using verible::file::testing::ScopedTestFile;
  const ScopedTestFile list(sources_dir, "a.sv\nb.sv\n", "verible.filelist");
  const ScopedTestFile definition(sources_dir, "module a; endmodule\n", "a.sv");
  const ScopedTestFile user(sources_dir, "module b; a u(); endmodule\n",
                            "b.sv");
  SymbolTableHandler handler;
  handler.SetProject(std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>{}));
  const auto first = handler.GetSnapshot();
  auto dump = [](const SymbolTable &table) {
    std::ostringstream out;
    table.PrintSymbolDefinitions(out);
    table.PrintSymbolReferences(out);
    return out.str();
  };
  for (const auto *source :
       {"module a; endmodule\n", "module other; endmodule\n"}) {
    ASSERT_TRUE(verible::file::SetContents(definition.filename(), source).ok());
    VerilogProject project(sources_dir, {});
    project.EnableFileTracking();
    ASSERT_TRUE(project.OpenTranslationUnit("a.sv").ok());
    ASSERT_TRUE(project.OpenTranslationUnit("b.sv").ok());
    SymbolTable reference(&project);
    std::vector<absl::Status> diagnostics;
    reference.Build(&diagnostics);
    reference.Resolve(&diagnostics);
    EXPECT_EQ(handler.BuildProjectSymbolTable(), diagnostics);
    EXPECT_EQ(dump(handler.GetSnapshot()->table()), dump(reference));
  }
  EXPECT_NE(first->table().Root().Find("a"), first->table().Root().end());
}

TEST_F(SymbolTableHandlerTest, ReconcileDiskAndFileListChanges) {
  const verible::file::testing::ScopedTestFile filelist(sources_dir, "a.sv\n",
                                                        "verible.filelist");
  const verible::file::testing::ScopedTestFile module(
      sources_dir, "module original; endmodule\n", "a.sv");
  SymbolTableHandler handler;
  handler.SetProject(std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>{}));
  auto has = [&](std::string_view name) {
    const auto &root = handler.GetResolvedSymbolTable()->Root();
    return root.Find(name) != root.Children().end();
  };

  EXPECT_TRUE(has("original"));
  const auto revision = handler.project_revision();
  EXPECT_TRUE(has("original"));
  EXPECT_EQ(handler.project_revision(), revision);
  const auto timestamp = std::filesystem::last_write_time(module.filename());
  ASSERT_TRUE(verible::file::SetContents(module.filename(),
                                         "module replaced; endmodule\n")
                  .ok());
  std::filesystem::last_write_time(module.filename(), timestamp);
  EXPECT_TRUE(has("replaced"));
  EXPECT_FALSE(has("original"));
  EXPECT_GT(handler.project_revision(), revision);

  const auto renamed = verible::file::JoinPath(sources_dir, "b.sv");
  std::filesystem::rename(module.filename(), renamed);
  EXPECT_FALSE(has("replaced"));
  ASSERT_TRUE(verible::file::SetContents(filelist.filename(), "b.sv\n").ok());
  EXPECT_TRUE(has("replaced"));
  ASSERT_TRUE(verible::file::SetContents(filelist.filename(), "").ok());
  EXPECT_FALSE(has("replaced"));
  std::filesystem::remove(filelist.filename());
  EXPECT_FALSE(has("replaced"));
  ASSERT_TRUE(verible::file::SetContents(filelist.filename(), "b.sv\n").ok());
  EXPECT_TRUE(has("replaced"));
  std::filesystem::remove(renamed);
  EXPECT_FALSE(has("replaced"));
  ASSERT_TRUE(
      verible::file::SetContents(renamed, "module created; endmodule\n").ok());
  EXPECT_TRUE(has("created"));
  std::filesystem::remove(renamed);
}

TEST_F(SymbolTableHandlerTest, OpenBufferOverridesDiskUntilClose) {
  const verible::file::testing::ScopedTestFile module(
      sources_dir, "module disk; endmodule\n", "a.sv");
  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, module.filename() + "\n", "verible.filelist");
  BufferTrackerContainer buffers;
  SymbolTableHandler handler;
  handler.SetProject(std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>{}));
  buffers.AddChangeListener(handler.CreateBufferTrackerListener());
  auto has = [&](std::string_view name) {
    const auto &root = handler.GetResolvedSymbolTable()->Root();
    return root.Find(name) != root.Children().end();
  };
  auto editor_path = std::filesystem::path(module.filename()).generic_string();
#ifdef _WIN32
  editor_path.replace(editor_path.size() - 4, 4, "A.SV");
#endif
  const auto uri = verible::lsp::PathToLSPUri(editor_path);
  verible::lsp::EditTextBuffer editor("module unsaved; endmodule\n");
  editor.set_last_global_version(1);
  buffers.GetSubscriptionCallback()(uri, &editor);
  EXPECT_TRUE(has("unsaved"));
  EXPECT_FALSE(has("disk"));
  ASSERT_TRUE(
      verible::file::SetContents(module.filename(), "module saved; endmodule\n")
          .ok());
  handler.ReloadDiskFile(module.filename());
  EXPECT_TRUE(has("unsaved"));
  EXPECT_FALSE(has("saved"));
  buffers.GetSubscriptionCallback()(uri, nullptr);
  EXPECT_FALSE(has("unsaved"));
  EXPECT_TRUE(has("saved"));

  verible::lsp::EditTextBuffer reopened("module reopened; endmodule\n");
  reopened.set_last_global_version(2);
  buffers.GetSubscriptionCallback()(uri, &reopened);
  EXPECT_TRUE(has("reopened"));
  EXPECT_FALSE(has("saved"));
  buffers.GetSubscriptionCallback()(uri, nullptr);
}

TEST_F(SymbolTableHandlerTest, ReconcileIncludesAndSearchPaths) {
  const verible::file::testing::ScopedTestFile source(
      sources_dir, "`include \"definitions.svh\"\n", "a.sv");
  const auto incdir = verible::file::JoinPath(sources_dir, "headers");
  ASSERT_TRUE(verible::file::CreateDir(incdir).ok());
  const verible::file::testing::ScopedTestFile filelist(
      sources_dir, "a.sv\n+incdir+headers\n", "verible.filelist");
  SymbolTableHandler handler;
  handler.SetProject(std::make_shared<VerilogProject>(
      sources_dir, std::vector<std::string>{}));
  auto has = [&](std::string_view name) {
    const auto &root = handler.GetResolvedSymbolTable()->Root();
    return root.Find(name) != root.Children().end();
  };

  EXPECT_FALSE(has("header"));
  std::shared_ptr<const ProjectSnapshot> retained;
  {
    const verible::file::testing::ScopedTestFile header(
        incdir, "module header; endmodule\n", "definitions.svh");
    EXPECT_TRUE(has("header"));
    retained = handler.GetSnapshot();
    ASSERT_TRUE(verible::file::SetContents(header.filename(),
                                           "module changed; endmodule\n")
                    .ok());
    EXPECT_TRUE(has("changed"));
    EXPECT_FALSE(has("header"));
    ASSERT_TRUE(verible::file::SetContents(filelist.filename(), "a.sv\n").ok());
    EXPECT_FALSE(has("changed"));
    ASSERT_TRUE(verible::file::SetContents(filelist.filename(),
                                           "a.sv\n+incdir+headers\n")
                    .ok());
    EXPECT_TRUE(has("changed"));
  }
  EXPECT_FALSE(has("changed"));
  const auto &root = retained->table().Root();
  const auto header = root.Find("header");
  ASSERT_NE(header, root.end());
  const auto *origin = retained->project().LookupFileOrigin(header->first);
  ASSERT_NE(origin, nullptr);
  EXPECT_EQ(origin->GetContent(), "module header; endmodule\n");
  std::filesystem::remove(incdir);
}

TEST_F(SymbolTableHandlerTest, MissingVerilogProject) {
  SymbolTableHandler symbol_table_handler;
  std::vector<absl::Status> diagnostics =
      symbol_table_handler.BuildProjectSymbolTable();

  ASSERT_EQ(diagnostics.size(), 1);
  ASSERT_FALSE(diagnostics[0].ok());
}

}  // namespace
}  // namespace verilog
