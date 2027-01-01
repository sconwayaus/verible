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

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "verible/common/strings/line-column-map.h"
#include "verible/common/util/file-util.h"
#include "verible/verilog/analysis/symbol-table.h"
#include "verible/verilog/analysis/verilog-project.h"

namespace verilog {
namespace {
using testing::ElementsAre;
using testing::HasSubstr;
using testing::IsEmpty;
using verible::file::testing::ScopedTestFile;

class InstantiationTest : public testing::Test {
 protected:
  VerilogProject project_{testing::TempDir(), {}};
  SymbolTable symbols_{&project_};
  std::vector<absl::Status> build_statuses_;

  void AddFile(const ScopedTestFile &file) {
    symbols_.BuildSingleTranslationUnit(file.filename(), &build_statuses_);
  }

  void Resolve() {
    std::vector<absl::Status> resolution_statuses;
    symbols_.Resolve(&resolution_statuses);
  }

  static std::vector<std::string_view> Codes(
      const std::vector<ModuleInstantiationDiagnostic> &findings) {
    std::vector<std::string_view> codes;
    for (const auto &finding : findings) codes.push_back(finding.code);
    return codes;
  }
};

TEST_F(InstantiationTest, PortBindingsPreserveSourceAndUnmatchedWildcards) {
  ScopedTestFile file(
      testing::TempDir(),
      "module child(input a,b,c,d,e); endmodule\n"
      "module parent; wire a,b,c; child u(.a(a|b), .b, .d(), .*); endmodule\n");
  AddFile(file);
  ASSERT_TRUE(build_statuses_.empty());
  Resolve();
  const auto &parent = symbols_.Root().Find("parent")->second;
  const auto &child = symbols_.Root().Find("child")->second;
  const auto connections = ResolvePortConnections(parent.Find("u")->second);
  ASSERT_TRUE(connections);
  ASSERT_EQ(connections->size(), 5);
  const auto &ports = *connections;
  EXPECT_EQ(ports[0].module, &child);
  EXPECT_EQ(ports[0].formal, &child.Find("a")->second);
  EXPECT_EQ(ports[0].span, "a");
  EXPECT_EQ(ports[0].expression, "a|b");
  EXPECT_EQ(ports[1].kind, ConnectionKind::kShorthand);
  EXPECT_EQ(ports[1].implicit_actual, &parent.Find("b")->second);
  EXPECT_EQ(ports[2].kind, ConnectionKind::kNamed);
  EXPECT_TRUE(ports[2].expression.empty());
  EXPECT_EQ(ports[3].kind, ConnectionKind::kWildcard);
  EXPECT_EQ(ports[3].span, ".*");
  EXPECT_EQ(ports[3].implicit_actual, &parent.Find("c")->second);
  EXPECT_EQ(ports[4].formal, &child.Find("e")->second);
  EXPECT_EQ(ports[4].implicit_actual, nullptr);
}

TEST_F(InstantiationTest, OnlyUniqueOverridableParametersAreValid) {
  ScopedTestFile file(
      testing::TempDir(),
      "module m #(parameter W=1, parameter type T=int, parameter N=1); "
      "parameter B=2; localparam L=3; endmodule\n"
      "module a; m #(.W(2), .T(bit), .B(1), .L(4), .N(3), .N(5)) u(); "
      "endmodule\n");
  AddFile(file);
  ASSERT_TRUE(build_statuses_.empty());
  Resolve();
  const auto &caller = symbols_.Root().Find("a")->second;
  int checked = 0;
  for (const auto &ref : caller.Value().local_references_to_bind) {
    if (ref.Empty()) continue;
    for (const auto &label : ref.components->Children()) {
      const auto name = label.Value().identifier;
      EXPECT_EQ(IsValidParameterOverride(label), name == "W" || name == "T")
          << name;
      ++checked;
    }
  }
  EXPECT_EQ(checked, 6);
}

TEST_F(InstantiationTest, ParameterizedInterfaceArrayAndAliasedView) {
  ScopedTestFile file(testing::TempDir(), R"(
interface link #(parameter int W = 4);
  logic [W-1:0] data;
  modport sink(input .payload(data));
endinterface
module consumer(link.sink bus);
  wire seen = bus.payload[0];
endmodule
module group(link.sink lanes[1:0]); endmodule
module top;
  link #(.W(8)) lanes[1:0]();
  consumer left(.bus(lanes[0])), right(.bus(lanes[1]));
  group all_lanes(.*);
endmodule
)");
  AddFile(file);
  ASSERT_THAT(build_statuses_, IsEmpty());
  std::vector<absl::Status> diagnostics;
  symbols_.Resolve(&diagnostics);
  ASSERT_THAT(diagnostics, IsEmpty());
  EXPECT_THAT(CheckModuleInstantiations(symbols_), IsEmpty());
  const auto &root = symbols_.Root();
  const auto &top = root.Find("top")->second;
  const auto &array = top.Find("lanes")->second;
  EXPECT_EQ(LookupDeclaredType(array), &root.Find("link")->second);
  const auto &consumer = root.Find("consumer")->second;
  const auto &view = root.Find("link")->second.Find("sink")->second;
  EXPECT_EQ(LookupDeclaredType(consumer.Find("bus")->second), &view);
  for (const auto &[name, expression] :
       {std::pair{"left", "lanes[0]"}, std::pair{"right", "lanes[1]"}}) {
    const auto ports = ResolvePortConnections(top.Find(name)->second);
    ASSERT_TRUE(ports);
    ASSERT_EQ(ports->size(), 1u);
    EXPECT_EQ(ports->front().formal, &consumer.Find("bus")->second);
    EXPECT_EQ(ports->front().expression, expression);
  }
  const auto group = ResolvePortConnections(top.Find("all_lanes")->second);
  ASSERT_TRUE(group);
  ASSERT_EQ(group->size(), 1u);
  EXPECT_EQ(group->front().implicit_actual, &array);
  EXPECT_EQ(group->front().formal,
            &root.Find("group")->second.Find("lanes")->second);
}

TEST_F(InstantiationTest, InterfaceAndNonAnsiViewConnections) {
  ScopedTestFile file(testing::TempDir(), R"(interface link(input logic clk);
  modport sink(input clk);
endinterface
module consumer(bus);
  link.sink bus;
endmodule
module top;
  logic clk;
  link bus(.*);
  consumer inst(.bus);
endmodule
)");
  AddFile(file);
  ASSERT_TRUE(build_statuses_.empty());
  Resolve();
  const auto &root = symbols_.Root();
  const auto &top = root.Find("top")->second;
  const auto &bus = top.Find("bus")->second;
  const auto clock = ResolvePortConnections(bus);
  ASSERT_TRUE(clock);
  ASSERT_EQ(clock->size(), 1u);
  EXPECT_EQ(clock->front().formal,
            &root.Find("link")->second.Find("clk")->second);
  EXPECT_EQ(clock->front().implicit_actual, &top.Find("clk")->second);
  const auto view = ResolvePortConnections(top.Find("inst")->second);
  ASSERT_TRUE(view);
  ASSERT_EQ(view->size(), 1u);
  EXPECT_EQ(view->front().formal,
            &root.Find("consumer")->second.Find("bus")->second);
  EXPECT_EQ(view->front().implicit_actual, &bus);
}

TEST_F(InstantiationTest, ValueParametersSupplyInputConnectionsOnly) {
  ScopedTestFile file(testing::TempDir(), R"(
module child(input logic foo); endmodule
module writer(output logic foo); endmodule
module bidirectional(inout wire foo); endmodule
module parent;
  parameter logic foo = 1;
  child u(.*), v(.foo);
  writer a(.*), b(.foo);
  bidirectional c(.*), d(.foo);
endmodule
module other;
  localparam logic foo = 1;
  child u(.*), v(.foo);
  writer a(.*), b(.foo);
  bidirectional c(.*), d(.foo);
endmodule
module types;
  parameter type foo = logic;
  child u(.*), v(.foo);
endmodule
)");
  AddFile(file);
  ASSERT_THAT(build_statuses_, IsEmpty());
  Resolve();
  const auto findings = CheckModuleInstantiations(
      symbols_, {.omitted_output = true, .omitted_inout = true});
  ASSERT_EQ(findings.size(), 10);
  for (size_t i = 0; i < findings.size(); ++i) {
    EXPECT_EQ(findings[i].code, i % 2 == 0
                                    ? "instantiation-incompatible-implicit-port"
                                    : "instantiation-unresolved-shorthand");
    EXPECT_THAT(findings[i].message, HasSubstr("'foo'"));
  }
}

TEST_F(InstantiationTest, DefaultedInputAndExplicitOpenConnections) {
  ScopedTestFile file(testing::TempDir(), R"(
module child(input logic [3:0] foo = 0); endmodule
module required(input logic [3:0] foo); endmodule
module absent;
  child omitted(), unconnected(.foo()), shorthand(.foo), dot_star(.*);
  required missing(.*);
endmodule
module matching;
  logic [3:0] foo;
  child omitted(), unconnected(.foo()), shorthand(.foo), dot_star(.*);
endmodule
module incompatible;
  logic [7:0] foo;
  child shorthand(.foo), dot_star(.*);
endmodule
)");
  AddFile(file);
  ASSERT_THAT(build_statuses_, IsEmpty());
  Resolve();
  const auto findings = CheckModuleInstantiations(symbols_);
  EXPECT_THAT(
      Codes(findings),
      ElementsAre(
          "instantiation-omitted-port", "instantiation-unconnected-input",
          "instantiation-unresolved-shorthand", "instantiation-omitted-port",
          "instantiation-omitted-port", "instantiation-unconnected-input",
          "instantiation-incompatible-implicit-port"));
}

TEST_F(InstantiationTest, PackageWildcardRequiresEarlierUseForDotStar) {
  ScopedTestFile file(testing::TempDir(), R"(
package p; logic foo; endpackage
module child(input logic foo); endmodule
module unused;
  import p::*;
  child u(.*);
  wire q = foo;
endmodule
module named;
  import p::foo;
  child u(.*);
endmodule
module used;
  import p::*;
  wire q = foo;
  child u(.*);
endmodule
module local_signal;
  import p::*;
  logic foo;
  child u(.*);
endmodule
module no_import;
  child u(.*);
endmodule
module late_import;
  wire q = foo;
  import p::*;
  child u(.*);
endmodule
)");
  AddFile(file);
  ASSERT_THAT(build_statuses_, IsEmpty());
  Resolve();
  const auto findings = CheckModuleInstantiations(symbols_);
  ASSERT_THAT(Codes(findings), ElementsAre("instantiation-omitted-port",
                                           "instantiation-omitted-port",
                                           "instantiation-omitted-port"));
  EXPECT_EQ(findings[0].range.start.line, 5);
  EXPECT_EQ(findings[1].range.start.line, 23);
  EXPECT_EQ(findings[2].range.start.line, 28);
}

TEST_F(InstantiationTest, CrossFileNamedAndEmptyOverrides) {
  ScopedTestFile caller(
      testing::TempDir(),
      "module parent;\n"
      "  child #(.W(), .D(), .BAD(1), .L(2), .L2(3)) a(.clk(), .bad(1)), b();\n"
      "endmodule\n");
  ScopedTestFile child(
      testing::TempDir(),
      "module child #(parameter int W, parameter int D=1, parameter type T,"
      "  parameter type U=logic, localparam L=1, L2=2)"
      "  (input clk=1, output done, inout wire bus);\n"
      "endmodule\n");
  AddFile(caller);
  AddFile(child);
  ASSERT_THAT(build_statuses_, IsEmpty());
  Resolve();

  const auto findings = CheckModuleInstantiations(symbols_);
  ASSERT_THAT(Codes(findings), ElementsAre("instantiation-missing-parameter",
                                           "instantiation-extra-parameter",
                                           "instantiation-localparam-override",
                                           "instantiation-localparam-override",
                                           "instantiation-missing-parameter",
                                           "instantiation-unconnected-input",
                                           "instantiation-extra-port",
                                           "instantiation-missing-parameter",
                                           "instantiation-omitted-port"));
  EXPECT_EQ(findings.front().path, caller.filename());
  EXPECT_EQ(findings.front().range,
            (verible::LineColumnRange{{1, 11}, {1, 12}}));
  EXPECT_THAT(findings.front().message, HasSubstr("'W'"));
  EXPECT_THAT(findings[4].message, HasSubstr("'T'"));
  EXPECT_THAT(findings.back().message, HasSubstr("'clk'"));
}

TEST_F(InstantiationTest, PositionalArgumentsAndDirectionSettings) {
  ScopedTestFile file(testing::TempDir(), R"(
module child #(parameter W, localparam L=1, parameter type T=int)
    (input a,b, output c, inout wire d);
endmodule
module parent;
  child #(1, logic, 2) extra(,1,,,0);
  child #(1) omitted(1);
  child #(1) trailing(1,);
endmodule
)");
  AddFile(file);
  ASSERT_THAT(build_statuses_, IsEmpty());
  Resolve();

  const auto defaults = CheckModuleInstantiations(symbols_);
  EXPECT_THAT(Codes(defaults), ElementsAre("instantiation-extra-parameter",
                                           "instantiation-unconnected-input",
                                           "instantiation-extra-port",
                                           "instantiation-omitted-port",
                                           "instantiation-unconnected-input"));
  const auto outputs = CheckModuleInstantiations(
      symbols_, {.omitted_input = false, .omitted_output = true});
  EXPECT_THAT(
      Codes(outputs),
      ElementsAre("instantiation-extra-parameter",
                  "instantiation-unconnected-input", "instantiation-extra-port",
                  "instantiation-omitted-port", "instantiation-omitted-port",
                  "instantiation-unconnected-input"));
  EXPECT_THAT(outputs[3].message, HasSubstr("output port 'c'"));
  const auto inouts = CheckModuleInstantiations(
      symbols_, {.omitted_input = false, .omitted_inout = true});
  EXPECT_THAT(
      Codes(inouts),
      ElementsAre("instantiation-extra-parameter",
                  "instantiation-unconnected-input", "instantiation-extra-port",
                  "instantiation-omitted-port", "instantiation-omitted-port",
                  "instantiation-unconnected-input"));
  EXPECT_THAT(inouts[3].message, HasSubstr("inout port 'd'"));
}

TEST_F(InstantiationTest, OmittedAndExplicitlyUnconnectedInterfacePorts) {
  ScopedTestFile caller(testing::TempDir(), R"(
module parent;
  link_if bus();
  child omitted(.clk(1), .alternate(bus), .plain(bus));
  child named_empty(.clk(), .bus(), .alternate(bus), .plain(bus));
  child positional_empty(1, bus, , bus);
  child wildcard_inst(.clk(1), .alternate(bus), .plain(bus), .*);
  child plain_empty(.clk(1), .bus, .alternate(bus), .plain());
endmodule
)");
  ScopedTestFile definitions(testing::TempDir(), R"(
interface link_if;
  logic data;
  modport sink(input data);
endinterface
module child(input clk, link_if . sink bus, alternate, link_if plain);
endmodule
)");
  AddFile(caller);
  AddFile(definitions);
  ASSERT_THAT(build_statuses_, IsEmpty());
  Resolve();

  const auto findings = CheckModuleInstantiations(symbols_);
  ASSERT_THAT(Codes(findings),
              ElementsAre("instantiation-omitted-port",
                          "instantiation-unconnected-input",
                          "instantiation-unconnected-interface",
                          "instantiation-unconnected-interface",
                          "instantiation-unconnected-interface"));
  EXPECT_EQ(findings[0].message,
            "Omitted interface port 'bus' (link_if.sink) for module 'child'");
  EXPECT_EQ(findings[1].message,
            "Input port 'clk' is explicitly unconnected for module 'child'");
  EXPECT_EQ(findings[2].message,
            "Interface port 'bus' (link_if.sink) is explicitly unconnected for "
            "module 'child'");
  EXPECT_EQ(findings[3].message,
            "Interface port 'alternate' (link_if.sink) is explicitly "
            "unconnected for module 'child'");
  EXPECT_EQ(findings[4].message,
            "Interface port 'plain' (link_if) is explicitly unconnected for "
            "module 'child'");
  EXPECT_THAT(
      Codes(CheckModuleInstantiations(symbols_, {.omitted_input = false})),
      ElementsAre("instantiation-unconnected-input",
                  "instantiation-unconnected-interface",
                  "instantiation-unconnected-interface",
                  "instantiation-unconnected-interface"));
}

TEST_F(InstantiationTest,
       ImplicitConnectionsInGenerateScopeAndLegacyPortOrder) {
  ScopedTestFile file(testing::TempDir(), R"(
module child(c, a, b);
  input a, b;
  output c;
  parameter int W=1, D=2;
  localparam type L=int, L2=logic;
endmodule
module parent;
  wire a;
  localparam b = 0;
  if (1) begin : g
    wire c;
    child #(.D(1), .L2(int)) wildcard_inst(.a, .*);
    child implicit_missing(.b, .*);
    child empty_overrides_wildcard(.a(), .*);
    child #(1,2) positional(0,);
  end
endmodule
)");
  AddFile(file);
  ASSERT_THAT(build_statuses_, IsEmpty());
  Resolve();
  const auto findings =
      CheckModuleInstantiations(symbols_, {.omitted_output = true});
  ASSERT_THAT(Codes(findings),
              ElementsAre("instantiation-localparam-override",
                          "instantiation-incompatible-implicit-port",
                          "instantiation-incompatible-implicit-port",
                          "instantiation-unconnected-input",
                          "instantiation-omitted-port",
                          "instantiation-unconnected-input"));
  EXPECT_THAT(findings.back().message, HasSubstr("'a'"));
}

TEST_F(InstantiationTest, SkipsUnknownDuplicateAndConditionalDefinitions) {
  ScopedTestFile caller(testing::TempDir(), R"(
module parent;
  unknown missing(.bad(1));
  duplicate ambiguous();
  conditional guarded();
  header_conditional guarded_port();
  good known();
endmodule
)");
  ScopedTestFile definitions(testing::TempDir(), R"(
module duplicate(input a); endmodule
`ifdef FOO
module conditional(input a); endmodule
`endif
module header_conditional(
`ifdef FOO
  input a
`endif
); endmodule
module good(input a); endmodule
)");
  ScopedTestFile duplicate(testing::TempDir(),
                           "module duplicate(input b); endmodule\n");
  AddFile(caller);
  AddFile(definitions);
  ASSERT_THAT(build_statuses_, IsEmpty());
  AddFile(duplicate);
  ASSERT_FALSE(build_statuses_.empty());
  Resolve();
  const auto findings = CheckModuleInstantiations(symbols_);
  ASSERT_THAT(Codes(findings), ElementsAre("instantiation-omitted-port"));
  EXPECT_THAT(findings.front().message, HasSubstr("'good'"));
}
TEST_F(InstantiationTest, SkipsMacroGeneratedPositionalLists) {
  ScopedTestFile file(testing::TempDir(), R"(
`define PORTS .a(1), .b(1)
`define PARAMS .A(1), .B(1)
module child #(parameter A, parameter B)(input a, b);
endmodule
module parent;
  child #(`PARAMS) macro_params(.a(1), .b(1));
  child #(1, 2) macro_ports(`PORTS);
endmodule
)");
  AddFile(file);
  ASSERT_THAT(build_statuses_, IsEmpty());
  Resolve();
  EXPECT_THAT(CheckModuleInstantiations(symbols_), IsEmpty());
}

}  // namespace
}  // namespace verilog
