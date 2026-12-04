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

#include "verible/verilog/analysis/checkers/always-block-rule.h"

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

TEST(AlwaysBlockTest, FunctionFailures) {
  constexpr int kToken = TK_always;
  const std::initializer_list<LintTestCase> kAlwaysBlockTestCases = {

      // FIXME: This rule should change to always-ff-rule and look for always
      // @(posedge/negedge)
      {""},
      {"module m;\nendmodule\n"},
      {"module m;\ninitial begin end\nendmodule"},

      // These lines are covered by the always-comb-rule
      {"module m;always @* begin end\nendmodule"},
      {"module m;always @(*) begin end\nendmodule"},
      {"module m;always @( *) begin end\nendmodule"},
      {"module m;always @(* ) begin end\nendmodule"},
      {"module m;always @( * ) begin end\nendmodule"},
      {"module m;always @(/*t*/*) begin end\nendmodule"},
      {"module m;always @(*/*t*/) begin end\nendmodule"},
      {"module m;\nalways @(/*t*/*/*t*/) begin end\nendmodule"},

      {"module m;\nalways_ff begin a <= b; end\nendmodule"},
      {"module m;\nalways_comb begin a = b; end\nendmodule"},

      {"module m;\nalways_ff @(posedge clk) begin a <= b; end\nendmodule"},
      {"module m;\nalways_latch begin if(a) b = c; end\nendmodule"},
      {"module m;\n",
       {kToken, "always"},
       " @(posedge clk) begin a = b; end\nendmodule"},
      {"module m;\n",
       {kToken, "always"},
       " @(negedge clk) begin a = b; end\nendmodule"},
      {"module m;\n",
       {kToken, "always"},
       " @(clk) begin a = b; end\nendmodule"},
      {"module m;\n",
       {kToken, "always"},
       " @(a or b) begin a = b; end\nendmodule"},
      {"module m;\nalways #10 clk <= !clk;\nendmodule"},
      {"module m;\nalways_comb begin a = b; end\nendmodule"},
      {"module m;\nalways_comb begin a = b; end\nendmodule"},
  };

  RunLintTestCases<VerilogAnalyzer, AlwaysBlockRule>(kAlwaysBlockTestCases);
}

}  // namespace
}  // namespace analysis
}  // namespace verilog
