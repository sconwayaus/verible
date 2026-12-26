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

#include "verible/verilog/analysis/checkers/no-empty-parameter-list-rule.h"

#include "gtest/gtest.h"
#include "verible/common/analysis/linter-test-utils.h"
#include "verible/common/analysis/syntax-tree-linter-test-utils.h"
#include "verible/verilog/analysis/verilog-analyzer.h"

namespace verilog {
namespace analysis {
namespace {

using verible::RunConfiguredLintTestCases;
using verible::RunLintTestCases;

TEST(NoEmptyParameterListRuleTest, EmptyLists) {
  RunLintTestCases<VerilogAnalyzer, NoEmptyParameterListRule>({
      {"module top ", {'#', "#()"}, "(); endmodule"},
      {"interface bus ", {'#', "#( )"}, "; endinterface"},
      {"module top; my_module ", {'#', "#()"}, " module_inst(); endmodule"},
      {"module top; bus ", {'#', "# (\n  )"}, " a(), b(); endmodule"},
      {"module top; if (1) child ", {'#', "#()"}, " array[2](); endmodule"},
      {"bind top child ", {'#', "#()"}, " inst();"},
      {"module top ", {'#', "#( /* defaults */ )"}, "; endmodule"},
      {"interface bus; child ",
       {'#', "#(// defaults\n)"},
       " inst(); endinterface"},
  });
}

TEST(NoEmptyParameterListRuleTest, OtherSyntax) {
  RunLintTestCases<VerilogAnalyzer, NoEmptyParameterListRule>({
      {"module top(); child inst(); endmodule"},
      {"interface bus #(parameter int N = 1)(); endinterface"},
      {"module top #(parameter type T = int); endmodule"},
      {"module top; child #(1) a(); child #(.WIDTH()) b(); endmodule"},
      {"module top; child #(.WIDTH(4)) a(); child #(.WIDTH) b(); endmodule"},
      {"module top; foo #() obj = new(); foo #() other; endmodule"},
      {"module top; child #(.T(foo #())) inst(); endmodule"},
      {"class c #(); endclass"},
      {"program p #(); endprogram"},
      {"module top; initial #1 a = b; endmodule"},
  });
}

TEST(NoEmptyParameterListRuleTest, IndependentOptions) {
  RunConfiguredLintTestCases<VerilogAnalyzer, NoEmptyParameterListRule>(
      {{"module top #(); child ", {'#', "#()"}, " inst(); endmodule"},
       {"interface bus #(); endinterface"}},
      "module_headers:false;interface_headers:false");
  RunConfiguredLintTestCases<VerilogAnalyzer, NoEmptyParameterListRule>(
      {{"module top ", {'#', "#()"}, "; child #() inst(); endmodule"},
       {"interface bus #(); endinterface"}},
      "instantiations:false;interface_headers:false");
  RunConfiguredLintTestCases<VerilogAnalyzer, NoEmptyParameterListRule>(
      {{"module top #(); child #() inst(); endmodule"},
       {"interface bus ", {'#', "#()"}, "; endinterface"}},
      "instantiations:false;module_headers:false");
  RunConfiguredLintTestCases<VerilogAnalyzer, NoEmptyParameterListRule>(
      {{"module top #(); child #() inst(); endmodule"},
       {"interface bus #(); endinterface"}},
      "instantiations:false;module_headers:false;interface_headers:false");
}

TEST(NoEmptyParameterListRuleTest, Autofix) {
  verible::RunApplyFixCases<VerilogAnalyzer, NoEmptyParameterListRule>({
      {"module top; child #() inst(); endmodule",
       "module top; child inst(); endmodule"},
      {"module top; child#()inst(); endmodule",
       "module top; child inst(); endmodule"},
      {"module top#()(); endmodule", "module top(); endmodule"},
      {"module top #()(); endmodule", "module top(); endmodule"},
      {"module \\top #()(); endmodule", "module \\top (); endmodule"},
      {"interface bus #(\n  ); endinterface", "interface bus; endinterface"},
      {"module top; child#(/* defaults */)inst(); endmodule",
       "module top; child/* defaults */inst(); endmodule"},
      {"module top #/* ( */(// keep )\n)(); endmodule",
       "module top /* ( */// keep )\n(); endmodule"},
  });
}

}  // namespace
}  // namespace analysis
}  // namespace verilog
