// Copyright 2026 The Verible Authors.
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

#include "verible/verilog/analysis/checkers/one-variable-per-declaration-rule.h"

#include "gtest/gtest.h"
#include "verible/common/analysis/linter-test-utils.h"
#include "verible/common/analysis/text-structure-linter-test-utils.h"
#include "verible/verilog/analysis/verilog-analyzer.h"
#include "verible/verilog/parser/verilog-token-enum.h"

namespace verilog::analysis {
namespace {

using verible::RunApplyFixCases;
using verible::RunLintTestCases;

TEST(OneVariablePerDeclarationRuleTest, SeparateDeclarationsAndLines) {
  RunLintTestCases<VerilogAnalyzer, OneVariablePerDeclarationRule>({
      {"module m;\n"
       "  External_Mem_t ex_mem, ",
       {SymbolIdentifier, "executed"},
       ", ",
       {SymbolIdentifier, "request_stage"},
       ";\nendmodule"},
      {"module m;\n"
       "  External_Mem_t ex_mem;\n"
       "  External_Mem_t executed;\n"
       "  External_Mem_t request_stage;\n"
       "endmodule"},
      {"module m; logic a,\n  ", {SymbolIdentifier, "b"}, "; endmodule"},
      {"module m; logic a; bit ", {SymbolIdentifier, "b"}, "; endmodule"},
      {"module m; logic a =\n  f(1, 2); bit ",
       {SymbolIdentifier, "b"},
       "; endmodule"},
      {"class C; local int x, ", {SymbolIdentifier, "y"}, "; endclass"},
      {"module m; trireg (small) a, ", {SymbolIdentifier, "b"}, "; endmodule"},
      {"module m; wire a = 1'b0, ", {SymbolIdentifier, "b"}, "; endmodule"},
      {"typedef struct packed { int a, ", {SymbolIdentifier, "b"}, "; } t;"},
      {"typedef union packed { int a; int ", {SymbolIdentifier, "b"}, "; } t;"},
      {"module m(input logic a, ",
       {SymbolIdentifier, "b"},
       ", output bit ",
       {SymbolIdentifier, "c"},
       "); endmodule"},
      {"module m(a, b); input wire a, ",
       {SymbolIdentifier, "b"},
       "; endmodule"},
      {"module m(a, b);\n  input a;\n  output b;\nendmodule"},
      {"module m;\n"
       "  child u0(), u1();\n"
       "  logic x = f(1, 2);\n"
       "  logic [1:0] y = {1'b0, 1'b1};\n"
       "  localparam int A = 0, B = 1;\n"
       "endmodule"},
      {"interface i;\n  logic a;\n  logic b;\n"
       "  modport mp(input a, b);\nendinterface"},
  });
}

TEST(OneVariablePerDeclarationRuleTest, InlineDeclarations) {
  RunLintTestCases<VerilogAnalyzer, OneVariablePerDeclarationRule>({
      {"function automatic int f(input int a, ",
       {SymbolIdentifier, "b"},
       ", output int c); return a + b; endfunction"},
      {"function automatic int f(input int a, input int b);"
       " return a + b; endfunction"},
      {"task automatic t; input int a, ", {SymbolIdentifier, "b"}, "; endtask"},
      {"task automatic t; input int a; input int b; endtask"},
      {"module m; initial for (int i = 0, ",
       {SymbolIdentifier, "j"},
       " = 1; i < j; i++) begin end endmodule"},
      {"module m; initial for (int i = 0, int j = 1; i < j; i++)"
       " begin end endmodule"},
      {"module m; int i;\n int j;\n"
       " initial for (i = 0, j = 1; i < j; i++) begin end endmodule"},
  });
}

TEST(OneVariablePerDeclarationRuleTest, SplitDeclarationAutofixes) {
  RunApplyFixCases<VerilogAnalyzer, OneVariablePerDeclarationRule>({
      {"module m;\n  External_Mem_t a[2], b = f(1, 2);\nendmodule\n",
       "module m;\n  External_Mem_t a[2];\n  External_Mem_t b = f(1, 2);\n"
       "endmodule\n"},
      {"module m;\n  (* keep = 1 *) logic a, b;\nendmodule\n",
       "module m;\n  (* keep = 1 *) logic a;\n  (* keep = 1 *) logic b;\n"
       "endmodule\n"},
      {"module m;\n  logic a; bit b;\nendmodule\n",
       "module m;\n  logic a;\n  bit b;\nendmodule\n"},
      {"module m;\r\n  wire a, b;\r\nendmodule\r\n",
       "module m;\r\n  wire a;\r\n  wire b;\r\nendmodule\r\n"},
      {"module m;\n  wire a, // retained\n  b;\nendmodule\n",
       "module m;\n  wire a; // retained\n  wire b;\nendmodule\n"},
      {"module m(\n    input logic [2:0] a, b[2]\n); endmodule\n",
       "module m(\n    input logic [2:0] a,\n    input logic [2:0] b[2]\n"
       "); endmodule\n"},
      {"module m(a,b);\n  input wire a, b;\nendmodule\n",
       "module m(a,b);\n  input wire a;\n  input wire b;\nendmodule\n"},
      {"typedef union packed {\n  int a, /* retained */ b;\n} u_t;\n",
       "typedef union packed {\n  int a; /* retained */\n  int b;\n} u_t;\n"},
  });
}

TEST(OneVariablePerDeclarationRuleTest, KeepCommentWithFirstDeclaration) {
  RunApplyFixCases<VerilogAnalyzer, OneVariablePerDeclarationRule>({
      {"int a, b; // some comment", "int a; // some comment\nint b;"},
      {"module m;\r\n  wire a,\r\n  b; // retained\r\nendmodule\r\n",
       "module m;\r\n  wire a; // retained\r\n  wire b;\r\nendmodule\r\n"},
      {"int a, /* between */ b; // trailing\n",
       "int a; /* between */ // trailing\nint b;\n"},
      {"int a, // first\n    b; // second\n",
       "int a; // first\n    int b; // second\n"},
  });
}

TEST(OneVariablePerDeclarationRuleTest, AnonymousTypeIsDiagnosedWithoutFix) {
  constexpr char kSource[] = "module m; enum {A, B} a, b; endmodule";
  VerilogAnalyzer analyzer(kSource, "test.sv");
  ASSERT_TRUE(analyzer.Analyze().ok());
  OneVariablePerDeclarationRule rule;
  rule.Lint(analyzer.Data(), "test.sv");
  const auto report = rule.Report();
  ASSERT_EQ(report.violations.size(), 1);
  EXPECT_TRUE(report.violations.begin()->autofixes.empty());
}

TEST(OneVariablePerDeclarationRuleTest, InlineAutofixes) {
  RunApplyFixCases<VerilogAnalyzer, OneVariablePerDeclarationRule>({
      {"task automatic t(input int a, b = 1); endtask",
       "task automatic t(input int a, input int b = 1); endtask"},
      {"task automatic t; input int a, b; endtask",
       "task automatic t; input int a; input int b; endtask"},
      {"module m; initial for (int i = 0, j = 1; i < j; i++) begin end "
       "endmodule",
       "module m; initial for (int i = 0, int j = 1; i < j; i++) begin end "
       "endmodule"},
  });
}

}  // namespace
}  // namespace verilog::analysis
