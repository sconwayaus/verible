// Copyright 2027 The Verible Authors.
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

#include "verible/verilog/analysis/checkers/instance-name-conflicts-rule.h"

#include <initializer_list>

#include "gtest/gtest.h"
#include "verible/common/analysis/linter-test-utils.h"
#include "verible/common/analysis/syntax-tree-linter-test-utils.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog {
namespace analysis {
namespace {

using verible::LintTestCase;
using verible::RunLintTestCases;

TEST(InstanceNameConflictsRuleTest, RepeatedInstances) {
  const std::initializer_list<LintTestCase> cases = {
      {"module m; a u(); b ", {SymbolIdentifier, "u"}, "(); endmodule"},
      {"module m; a #(1) u[3:0](), v(), ",
       {SymbolIdentifier, "u"},
       "(.p(v)); b ",
       {SymbolIdentifier, "u"},
       "(); endmodule"},
      {"module m; a u(); b U(); c ",
       {EscapedIdentifier, "\\u"},
       " (); endmodule"},
      {"module m; a \\u (); b ", {SymbolIdentifier, "u"}, "(); endmodule"},
      {"interface bus; endinterface module m; bus b(); bus ",
       {SymbolIdentifier, "b"},
       "(); endmodule"},
      {"interface bus; a u(); b ", {SymbolIdentifier, "u"}, "(); endinterface"},
      {"module m; a u(); b v(); endmodule module n; a u(); endmodule"},
  };
  RunLintTestCases<VerilogAnalyzer, InstanceNameConflictsRule>(cases);
}

TEST(InstanceNameConflictsRuleTest, NestedScopes) {
  const std::initializer_list<LintTestCase> cases = {
      {"module m; a u(); begin : left b u(); c ",
       {SymbolIdentifier, "u"},
       "(); end begin : right d u(); end e ",
       {SymbolIdentifier, "u"},
       "(); endmodule"},
      {"module m; a u(); generate if (P) begin : outer b u(); "
       "if (Q) begin : inner c u(); d ",
       {SymbolIdentifier, "u"},
       "(); end e ",
       {SymbolIdentifier, "u"},
       "(); end else begin : other "
       "f u(); end endgenerate endmodule"},
      {"module m; a u(); if (P) b u(); else c u(); "
       "for (genvar i=0; i<2; i++) d u(); "
       "case (P) 1: e u(); default: f u(); endcase endmodule"},
      {"module m; a u(); generate b ",
       {SymbolIdentifier, "u"},
       "(); endgenerate endmodule"},
      {"module m; a u(); if (P) begin : g logic u; b ",
       {SymbolIdentifier, "u"},
       "(); end endmodule"},
      {"module m; a u(); module n; b u(); endmodule endmodule"},
  };
  RunLintTestCases<VerilogAnalyzer, InstanceNameConflictsRule>(cases);
}

TEST(InstanceNameConflictsRuleTest, Ports) {
  const std::initializer_list<LintTestCase> cases = {
      {"module m(input logic a, b, output c); x ",
       {SymbolIdentifier, "a"},
       "(), ",
       {SymbolIdentifier, "b"},
       "(), ",
       {SymbolIdentifier, "c"},
       "(); endmodule"},
      {"module m(bus_if bus); x ", {SymbolIdentifier, "bus"}, "(); endmodule"},
      {"module m(a, b); input a, b; wire a; x ",
       {SymbolIdentifier, "a"},
       "(), ",
       {SymbolIdentifier, "b"},
       "(); endmodule"},
      {"module m; x u(); input a, ", {SymbolIdentifier, "u"}, "; endmodule"},
      {"module m; x u(); output logic a, ",
       {SymbolIdentifier, "u"},
       "; endmodule"},
      {"module m(a); input a; wire a; endmodule"},
  };
  RunLintTestCases<VerilogAnalyzer, InstanceNameConflictsRule>(cases);
}

TEST(InstanceNameConflictsRuleTest, NetsVariablesAndParameters) {
  const std::initializer_list<LintTestCase> cases = {
      {"module m; wire a, b = 1; logic c, d[2]; x ",
       {SymbolIdentifier, "a"},
       "(), ",
       {SymbolIdentifier, "b"},
       "(), ",
       {SymbolIdentifier, "c"},
       "(), ",
       {SymbolIdentifier, "d"},
       "(); endmodule"},
      {"module m; x a(), b(), c(), d(); wire ",
       {SymbolIdentifier, "a"},
       ", ",
       {SymbolIdentifier, "b"},
       " = 1; logic ",
       {SymbolIdentifier, "c"},
       ", ",
       {SymbolIdentifier, "d"},
       " = 0; endmodule"},
      {"module m #(parameter int A=1, B=2, parameter type T=int); "
       "localparam C=3, D=4; x ",
       {SymbolIdentifier, "A"},
       "(), ",
       {SymbolIdentifier, "B"},
       "(), ",
       {SymbolIdentifier, "T"},
       "(), ",
       {SymbolIdentifier, "C"},
       "(), ",
       {SymbolIdentifier, "D"},
       "(); endmodule"},
      {"module m; x a(), b(), c(), d(); parameter int ",
       {SymbolIdentifier, "a"},
       "=1, ",
       {SymbolIdentifier, "b"},
       "=2; localparam type ",
       {SymbolIdentifier, "c"},
       "=int, ",
       {SymbolIdentifier, "d"},
       "=logic; endmodule"},
      {"module m; wire a; logic a; parameter a=1; endmodule"},
  };
  RunLintTestCases<VerilogAnalyzer, InstanceNameConflictsRule>(cases);
}

TEST(InstanceNameConflictsRuleTest, ReferencesAndOtherScopes) {
  const std::initializer_list<LintTestCase> cases = {
      {"module m; a u(); b #(.u(u)) v(.u(u)); wire w = u.out; "
       "assign w = u.out; endmodule"},
      {"module m; a u(); typedef struct packed {logic u;} t; "
       "class c; logic u; endclass function void f(); logic u; endfunction "
       "task t1(); logic u; endtask initial begin : local_block logic u; end "
       "endmodule"},
      {"module m; a u(); bind target b u(); bind other c u(); endmodule"},
      {"module m; a u(); if (P) begin : g logic u; end endmodule"},
      {"module m; a u(); b v(); endmodule"},
  };
  RunLintTestCases<VerilogAnalyzer, InstanceNameConflictsRule>(cases);
}

}  // namespace
}  // namespace analysis
}  // namespace verilog
