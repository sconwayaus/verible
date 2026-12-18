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

#include "verible/verilog/analysis/checkers/always-ff-single-clock-rule.h"

#include "gtest/gtest.h"
#include "verible/common/analysis/linter-test-utils.h"
#include "verible/common/analysis/syntax-tree-linter-test-utils.h"
#include "verible/verilog/analysis/verilog-analyzer.h"

namespace verilog {
namespace analysis {
namespace {

TEST(AlwaysFFSingleClockRuleTest, AcceptsOneCandidate) {
  verible::RunLintTestCases<VerilogAnalyzer, AlwaysFFSingleClockRule>({
      {"module m; always_ff begin a <= b; end endmodule"},
      {"module m; always_ff @clk a <= b; endmodule"},
      {"module m; always_ff @(posedge clk) a <= b; endmodule"},
      {"module m; always_ff @(posedge clk or negedge clk) a <= b; endmodule"},
      {"module m; always_ff @(posedge clk or negedge rst_n) "
       "if (!rst_n) a <= '0; else a <= b; endmodule"},
      {"module m; always_ff @(posedge clk, negedge rst_n, negedge set_n) "
       "begin if (!rst_n) a <= '0; else begin "
       "case (set_n) 0: a <= '1; default: a <= b; endcase end end endmodule"},
      {"module m; always_ff @(posedge clk or negedge bus.rst_n) "
       "if (!bus . rst_n) a <= '0; endmodule"},
      {"module m; always_ff @(posedge clk or negedge (rst_n) iff en) "
       "if (is_active(rst_n)) a <= '0; endmodule"},
      {"module m; always_ff @(posedge clk or negedge rst_n) "
       "case (1'b0) rst_n: a <= '0; default: a <= b; endcase endmodule"},
      {"module m; always_ff @(posedge clk or negedge rst_n) "
       "for (int i = 0; rst_n && i < 2; ++i) a[i] <= b; endmodule"},
      {"module m; always @(posedge clk or negedge rst_n) a <= b; endmodule"},
      {"module m; always_ff @(posedge (clk & gate) or negedge rst_n) "
       "a <= b; endmodule"},
  });
}

TEST(AlwaysFFSingleClockRuleTest, FlagsWholeList) {
  verible::RunLintTestCases<VerilogAnalyzer, AlwaysFFSingleClockRule>({
      {"module m; always_ff ",
       {'@', "@(posedge clk or\n    negedge rst_n)"},
       " begin a <= b; end endmodule"},
      {"module m; always_ff ",
       {'@', "@(posedge clk, negedge rst_n)"},
       " if (clk && rst_n) a <= b; endmodule"},
      {"module m; always_ff ",
       {'@', "@(posedge clk or negedge clk)"},
       " if (clk) a <= b; endmodule"},
      {"module m; always_ff ",
       {'@', "@(posedge clk or negedge rst_n)"},
       " begin rst_n <= b; a <= rst_n; end endmodule"},
      {"module m; always_ff ",
       {'@', "@(posedge clk or negedge rst_n)"},
       " if (!bus.rst_n) a <= b; endmodule"},
      {"module m; always_ff ",
       {'@', "@(posedge clk or negedge rst_n iff rst_n)"},
       " a <= b; endmodule"},
  });
}

TEST(AlwaysFFSingleClockRuleTest, TernaryPredicates) {
  verible::RunLintTestCases<VerilogAnalyzer, AlwaysFFSingleClockRule>({
      {"module m; always_ff @(posedge clk or negedge rst_n) "
       "a <= rst_n ? b : '0; endmodule"},
      {"module m; always_ff @(posedge clk or negedge rst_n or negedge set_n) "
       "a <= !rst_n ? '0 : !set_n ? '1 : b; endmodule"},
      {"module m; always_ff ",
       {'@', "@(posedge clk or negedge rst_n)"},
       " a <= enable ? rst_n : b; endmodule"},
      {"module m; always_ff ",
       {'@', "@(posedge clk or negedge rst_n)"},
       " a <= enable ? b : rst_n; endmodule"},
      {"module m; always_ff ",
       {'@', "@(posedge clk or negedge rst_n)"},
       " a <= clk && rst_n ? b : '0; endmodule"},
  });
}

}  // namespace
}  // namespace analysis
}  // namespace verilog
