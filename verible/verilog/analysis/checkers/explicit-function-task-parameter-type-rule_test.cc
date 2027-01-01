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

#include "verible/verilog/analysis/checkers/explicit-function-task-parameter-type-rule.h"

#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "gtest/gtest.h"
#include "verible/common/analysis/lint-rule-status.h"
#include "verible/common/analysis/linter-test-utils.h"
#include "verible/common/analysis/syntax-tree-lint-rule.h"
#include "verible/common/analysis/syntax-tree-linter-test-utils.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {
namespace analysis {
namespace {

using verible::LintTestCase;
using verible::RunLintTestCases;

// All tokens referenced by rule findings are of the same type.
constexpr int kToken = SymbolIdentifier;

// Tests that no explicit-function-task-parameter-type rule violations are
// found.
TEST(ExplicitFunctionTaskParameterTypeRuleTest, BasicFunctionAcceptTests) {
  const std::initializer_list<LintTestCase> kTestCases = {
      {""},
      {"function foo (int bar); endfunction"},
      {"function foo (int bar, int bar_2); endfunction"},
      {"function foo (bit [10:0] bar); endfunction"},
      {"function automatic foo (int bar); endfunction"},
  };
  RunLintTestCases<VerilogAnalyzer, ExplicitFunctionTaskParameterTypeRule>(
      kTestCases);
}

// Tests that no explicit-function-task-parameter-type rule violations are
// found.
TEST(ExplicitFunctionTaskParameterTypeRuleTest, BasicTaskAcceptTests) {
  const std::initializer_list<LintTestCase> kTestCases = {
      {""},
      {"task foo (int bar); endtask"},
      {"task foo (int bar, int bar_2); endtask"},
      {"task foo (bit [10:0] bar); endtask"},
      {"task automatic foo (int bar); endtask"},
  };
  RunLintTestCases<VerilogAnalyzer, ExplicitFunctionTaskParameterTypeRule>(
      kTestCases);
}

// Tests that the expected number of explicit-function-task-parameter-type rule
// violations are found for functions.
TEST(ExplicitFunctionTaskParameterTypeRuleTest, BasicFunctionViolationTests) {
  const std::initializer_list<LintTestCase> kTestCases = {
      {"function foo (",
       {kToken, "bar"},
       ", ",
       {kToken, "bar_2"},
       "); endfunction"},
      {"function foo (int bar, ", {kToken, "bar_2"}, "); endfunction"},
      {"function foo (input ", {kToken, "bar"}, "); endfunction"},
      {"function foo (bit foo, inout ", {kToken, "bar"}, "); endfunction"},
      {"function foo (input ",
       {kToken, "foo"},
       ", inout ",
       {kToken, "bar"},
       "); endfunction"},
      {"function foo (int foo, ref ", {kToken, "bar"}, "); endfunction"},
      {"function static foo(", {kToken, "bar"}, "); endfunction"},
  };
  RunLintTestCases<VerilogAnalyzer, ExplicitFunctionTaskParameterTypeRule>(
      kTestCases);
}

// Tests that the expected number of explicit-function-task-parameter-type rule
// violations are found for tasks.
TEST(ExplicitFunctionTaskParameterTypeRuleTest, BasicTaskViolationTests) {
  const std::initializer_list<LintTestCase> kTestCases = {
      {"task foo (", {kToken, "bar"}, ", ", {kToken, "bar_2"}, "); endtask"},
      {"task foo (int bar, ", {kToken, "bar_2"}, "); endtask"},
      {"task foo (input ", {kToken, "bar"}, "); endtask"},
      {"task foo (bit foo, inout ", {kToken, "bar"}, "); endtask"},
      {"task foo (input ",
       {kToken, "foo"},
       ", inout ",
       {kToken, "bar"},
       "); endtask"},
      {"task foo (int foo, ref ", {kToken, "bar"}, "); endtask"},
      {"task static foo(", {kToken, "bar"}, "); endtask"},
  };
  RunLintTestCases<VerilogAnalyzer, ExplicitFunctionTaskParameterTypeRule>(
      kTestCases);
}

// Tests that the expected number of explicit-function-task-parameter-type rule
// violations are found.
TEST(ExplicitFunctionTaskParameterTypeRuleTest, FunctionAsMember) {
  const std::initializer_list<LintTestCase> kTestCases = {
      {"class foo; function bar(int bar); endfunction endclass"},
      {"class foo; function bar(", {kToken, "bar"}, "); endfunction endclass"},
      {"class foo; function bar(",
       {kToken, "bar"},
       "); endfunction\n"
       "function bar_2(",
       {kToken, "bar_2"},
       "); "
       "endfunction endclass"},
      {"class foo; function bar(",
       {kToken, "foo"},
       ", ",
       {kToken, "bar2"},
       "); endfunction endclass"},
      {"module foo; function static bar(int bar); endfunction endmodule"},
      {"module foo; function automatic bar(",
       {kToken, "bar"},
       "); endfunction endmodule"},
      {"package foo; function automatic bar(int bar); endfunction "
       "endpackage"},
      {"package foo; function static bar(",
       {kToken, "bar"},
       "); endfunction endpackage"},
  };
  RunLintTestCases<VerilogAnalyzer, ExplicitFunctionTaskParameterTypeRule>(
      kTestCases);
}

// Tests that the expected number of explicit-function-task-parameter-type rule
// violations are found.
TEST(ExplicitFunctionTaskParameterTypeRuleTest, TaskAsMember) {
  const std::initializer_list<LintTestCase> kTestCases = {
      {"class foo; task bar(int bar); endtask endclass"},
      {"class foo; task bar(", {kToken, "bar"}, "); endtask endclass"},
      {"class foo; task bar(",
       {kToken, "bar"},
       "); endtask task bar_2(",
       {kToken, "bar_2"},
       "); "
       "endtask endclass"},
      {"class foo; task bar(",
       {kToken, "foo"},
       ", ",
       {kToken, "bar2"},
       "); endtask endclass"},
      {"module foo; task static bar(int bar); endtask endmodule"},
      {"module foo; task automatic bar(",
       {kToken, "bar"},
       "); endtask endmodule"},
      {"package foo; task automatic bar(int bar); endtask "
       "endpackage"},
      {"package foo; task static bar(",
       {kToken, "bar"},
       "); endtask endpackage"},
  };
  RunLintTestCases<VerilogAnalyzer, ExplicitFunctionTaskParameterTypeRule>(
      kTestCases);
}

TEST(ExplicitFunctionTaskParameterTypeRuleTest, ViolationLocation) {
  const std::initializer_list<LintTestCase> kTestCases = {
      {"function foo (int bar, ", {kToken, "bar_2"}, "); endfunction"},
  };
  RunLintTestCases<VerilogAnalyzer, ExplicitFunctionTaskParameterTypeRule>(
      kTestCases);
}

constexpr std::string_view kRequireDirection = "require_direction:true";

TEST(ExplicitFunctionTaskParameterTypeRuleTest, RequireDirection) {
  const std::initializer_list<LintTestCase> cases = {
      {"task automatic check_trap(input trap_cause_t cause, input word_t pc, ",
       {kToken, "value"},
       "); endtask"},
      {"task automatic check_trap(input trap_cause_t cause, input word_t pc, "
       "word_t ",
       {kToken, "value"},
       "); endtask"},
      {"task automatic check_trap(input trap_cause_t cause, input word_t pc, "
       "input word_t value); endtask"},
      {"function automatic void f(input int a, output int b, inout int c, "
       "ref int d, const ref int e); endfunction"},
      {"task automatic t(input int a, output int b, inout int c, "
       "ref int d, const ref int e); endtask"},
      {"function int f(int ",
       {kToken, "a"},
       " = 1, input ",
       {kToken, "b"},
       ", const ref ",
       {kToken, "c"},
       "); endfunction"},
      {"class C; extern task t(int ",
       {kToken, "a"},
       "); "
       "function new(int ",
       {kToken, "b"},
       "); endfunction endclass"},
      {"covergroup cg(int ",
       {kToken, "a"},
       ") with function sample(int ",
       {kToken, "b"},
       "); endgroup"},
      {"task t; input int a; endtask module m(input int a); endmodule"},
  };
  verible::RunConfiguredLintTestCases<VerilogAnalyzer,
                                      ExplicitFunctionTaskParameterTypeRule>(
      cases, kRequireDirection);
}

TEST(ExplicitFunctionTaskParameterTypeRuleTest, Configuration) {
  ExplicitFunctionTaskParameterTypeRule rule;
  EXPECT_FALSE(rule.Configure("require_direction:invalid").ok());
  EXPECT_TRUE(rule.Configure("require_direction:false").ok());
  verible::RunConfiguredLintTestCases<VerilogAnalyzer,
                                      ExplicitFunctionTaskParameterTypeRule>(
      {{"task t(int a, input ", {kToken, "b"}, "); endtask"}},
      "require_direction:false");
}

TEST(ExplicitFunctionTaskParameterTypeRuleTest, TypeOnlyFixes) {
  verible::RunApplyFixCases<VerilogAnalyzer,
                            ExplicitFunctionTaskParameterTypeRule>({
      {"task t(input int a, b); endtask",
       "task t(input int a, int b); endtask"},
      {"function f(a); endfunction", "function f(logic a); endfunction"},
      {"task t(input int a, output b); endtask",
       "task t(input int a, output logic b); endtask"},
  });
}

TEST(ExplicitFunctionTaskParameterTypeRuleTest, DirectionAndTypeFixes) {
  verible::RunApplyFixCases<VerilogAnalyzer,
                            ExplicitFunctionTaskParameterTypeRule>(
      {
          {"task automatic check_trap(input trap_cause_t cause, input word_t "
           "pc, value); endtask",
           "task automatic check_trap(input trap_cause_t cause, input word_t "
           "pc, input word_t value); endtask"},
          {"task automatic check_trap(input trap_cause_t cause, input word_t "
           "pc, word_t value); endtask",
           "task automatic check_trap(input trap_cause_t cause, input word_t "
           "pc, input word_t value); endtask"},
          {"function f(int a = 1); endfunction",
           "function f(input int a = 1); endfunction"},
          {"task t(a); endtask", "task t(input logic a); endtask"},
          {"task t(output int a, bit b); endtask",
           "task t(output int a, output bit b); endtask"},
          {"task t(inout logic signed [7:0] a[2], b[3]); endtask",
           "task t(inout logic signed [7:0] a[2], inout logic signed [7:0] "
           "b[3]); endtask"},
          {"task automatic t(const ref pkg::word_t a, b); endtask",
           "task automatic t(const ref pkg::word_t a, const ref pkg::word_t "
           "b); endtask"},
          {"task automatic t(const /* read only */ ref int a, b); endtask",
           "task automatic t(const /* read only */ ref int a, const ref int "
           "b); endtask"},
          {"task automatic t(ref int a, b); endtask",
           "task automatic t(ref int a, ref int b); endtask"},
          {"task t(input signed [7:0] a); endtask",
           "task t(input logic signed [7:0] a); endtask"},
          {"task t(output int a, [3:0] b); endtask",
           "task t(output int a, output logic [3:0] b); endtask"},
          {"task t(input int a, /* comment */ b = 1); endtask",
           "task t(input int a, /* comment */ input int b = 1); endtask"},
          {"covergroup cg(int a); endgroup",
           "covergroup cg(input int a); endgroup"},
      },
      kRequireDirection);
}

verible::LintRuleStatus LintWithDirection(const VerilogAnalyzer &analyzer) {
  auto rule = std::make_unique<ExplicitFunctionTaskParameterTypeRule>();
  EXPECT_TRUE(rule->Configure(kRequireDirection).ok());
  verible::LintRunner<verible::SyntaxTreeLintRule> runner(std::move(rule));
  return runner.Run(analyzer.Data(), "");
}

TEST(ExplicitFunctionTaskParameterTypeRuleTest, MultipleFixesAndDiagnostics) {
  VerilogAnalyzer analyzer(
      "task t(output int a, b, bit c, d, input e, f); endtask", "");
  ASSERT_TRUE(analyzer.Analyze().ok());
  const auto status = LintWithDirection(analyzer);
  ASSERT_EQ(status.violations.size(), 5);
  auto violation = status.violations.begin();
  EXPECT_EQ(
      violation++->reason,
      "Specify an explicit direction and storage type for this parameter.");
  EXPECT_EQ(violation++->reason,
            "Specify an explicit direction for this parameter.");
  ++violation;
  EXPECT_EQ(violation->reason,
            "Specify an explicit storage type for this parameter.");

  verible::AutoFix combined;
  for (const auto &finding : status.violations) {
    ASSERT_EQ(finding.autofixes.size(), 1);
    ASSERT_TRUE(combined.AddEdits(finding.autofixes.front().Edits()));
  }
  const std::string fixed = combined.Apply(analyzer.Data().Contents());
  EXPECT_EQ(fixed,
            "task t(output int a, output int b, output bit c, output bit d, "
            "input logic e, input logic f); endtask");
  VerilogAnalyzer reparsed(fixed, "");
  ASSERT_TRUE(reparsed.Analyze().ok());
  EXPECT_TRUE(LintWithDirection(reparsed).violations.empty());
}

TEST(ExplicitFunctionTaskParameterTypeRuleTest, UnsafeInheritance) {
  for (const auto code : {
           "task t(input struct packed {bit x;} a, b); endtask",
           "task t(input logic /* width */ [7:0] a, b); endtask",
           R"(task t(
`ifdef EXTRA
output bit x,
`endif
b); endtask)",
           R"(task t(input int a,
`ifdef EXTRA
output bit x,
`endif
b); endtask)",
       }) {
    VerilogAnalyzer analyzer(code, "");
    ASSERT_TRUE(analyzer.Analyze().ok()) << code;
    const auto status = LintWithDirection(analyzer);
    ASSERT_EQ(status.violations.size(), 1) << code;
    EXPECT_TRUE(status.violations.begin()->autofixes.empty()) << code;
  }
}

}  // namespace
}  // namespace analysis
}  // namespace verilog
