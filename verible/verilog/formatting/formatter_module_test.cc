// Copyright 2017-2026 The Verible Authors.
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

// Test cases in this file should be *insensitive* to wrapping penalties.
// Penalty-sensitive tests belong in formatter-tuning_test.cc.

#include <array>
#include <sstream>
#include <string>
#include <string_view>

#include "absl/log/log.h"
#include "gtest/gtest.h"
#include "verible/verilog/formatting/format-style.h"
#include "verible/verilog/formatting/formatter-test-utils.h"
#include "verible/verilog/formatting/formatter.h"

namespace verilog {
namespace formatter {
namespace {

static constexpr FormatterTestCase kModuleFormatterTestCases[] = {
    // parameter test cases
    {
        "  parameter  int   foo=0 ;",
        "parameter int foo = 0;\n",
    },
    {
        "  parameter  int   foo=bar [ 0 ] ;",  // index expression
        "parameter int foo = bar[0];\n",
    },
    {
        "  parameter  int   foo=bar [ a+b ] ;",  // binary inside index expr
        "parameter int foo = bar[a+b];\n",       // allowed to be 0 spaces
                                                 // (preserved)
    },
    {
        "  parameter  int   foo=bar [ a+ b ] ;",  // binary inside index expr
        "parameter int foo = bar[a+b];\n",        // allowed to be 0 spaces
                                                  // (symmetrized)
    },
    {
        "  parameter  int   foo=bar [ a +b ] ;",  // compact binary inside
        "parameter int foo = bar[a+b];\n",        // index expression
    },
    {
        "  parameter  int   foo=bar [ a  +b ] ;",  // compact binary inside
        "parameter int foo = bar[a+b];\n",         // index expression
    },
    {
        // with line continuations
        "  parameter  \\\nint   \\\nfoo=a+ \\\nb ;",
        "parameter\\\n    int\\\n    foo = a +\\\n    b;\n",
        // TODO(fangism): should text following a line continuation hang-indent?
    },
    // unary prefix expressions
    {
        "  parameter  int   foo=- 1 ;",
        "parameter int foo = -1;\n",
    },
    {
        "  parameter  int   foo=+ 7 ;",
        "parameter int foo = +7;\n",
    },
    {
        "  parameter  int   foo=- J ;",
        "parameter int foo = -J;\n",
    },
    {
        "  parameter  int   foo=- ( y ) ;",
        "parameter int foo = -(y);\n",
    },
    {
        "  parameter  int   foo=- ( z*y ) ;",
        "parameter int foo = -(z * y);\n",
    },
    {
        "  parameter  int   foo=-  z*- y  ;",
        "parameter int foo = -z * -y;\n",
    },
    {
        "  parameter  int   foo=( - 2 ) ;",  //
        "parameter int foo = (-2);\n",
    },
    {
        "  parameter  int   foo=$bar(-  z,- y ) ;",
        "parameter int foo = $bar(-z, -y);\n",
    },
    {"  parameter int a=b&~(c<<d);", "parameter int a = b & ~(c << d);\n"},
    {"  parameter int a=~~~~b;", "parameter int a = ~~~~b;\n"},
    {"  parameter int a = ~ ~ ~ ~ b;", "parameter int a = ~~~~b;\n"},
    {"  parameter int a   =   ~--b;", "parameter int a = ~--b;\n"},
    {"  parameter int a   =   ~ --b;", "parameter int a = ~--b;\n"},
    {"  parameter int a = ~ ++ b;", "parameter int a = ~++b;\n"},
    {"  parameter int a=--b- --c;", "parameter int a = --b - --c;\n"},
    // ^~ and ~^ are bitwise nor, but ^ ~ isn't
    {"  parameter int a=b^~(c<<d);", "parameter int a = b ^~ (c << d);\n"},
    {"  parameter int a=b~^(c<<d);", "parameter int a = b ~^ (c << d);\n"},
    {"  parameter int a=b^ ~ (c<<d);", "parameter int a = b ^ ~(c << d);\n"},
    {"  parameter int a=b ^ ~(c<<d);", "parameter int a = b ^ ~(c << d);\n"},

    {"  parameter int a=b^~{c};", "parameter int a = b ^~ {c};\n"},
    {"  parameter int a=b~^{c};", "parameter int a = b ~^ {c};\n"},
    {"  parameter int a=b^ ~ {c};", "parameter int a = b ^ ~{c};\n"},
    {"  parameter int a=b ^ ~{c};", "parameter int a = b ^ ~{c};\n"},

    {"  parameter int a={a}^{b};", "parameter int a = {a} ^ {b};\n"},
    {"  parameter int a={b}^(c);", "parameter int a = {b} ^ (c);\n"},
    {"  parameter int a=b[0]^ {c};", "parameter int a = b[0] ^ {c};\n"},
    {"  parameter int a={c}^a[b];", "parameter int a = {c} ^ a[b];\n"},
    {"  parameter int a=(c)^{a[b]};", "parameter int a = (c) ^ {a[b]};\n"},

    {"  parameter int a={^{a,^b},c};", "parameter int a = {^{a, ^b}, c};\n"},
    {"  parameter int a=(a)^(^d[e]^{c});",
     "parameter int a = (a) ^ (^d[e] ^ {c});\n"},
    {"  parameter int a=(a)^(^d[e]^f[g]);",
     "parameter int a = (a) ^ (^d[e] ^ f[g]);\n"},
    {"  parameter int a=(b^(c^(d^e)));",
     "parameter int a = (b ^ (c ^ (d ^ e)));\n"},
    {"  parameter int a={b^{c^{d^e}}};",
     "parameter int a = {b ^ {c ^ {d ^ e}}};\n"},
    {"  parameter int a={b^{c[d^e]}};",
     "parameter int a = {b ^ {c[d^e]}};\n"},  // allow 0 spaces inside "[d^e]"
    {"  parameter int a={(b^c),(d^^e)};",
     "parameter int a = {(b ^ c), (d ^ ^e)};\n"},

    {"  parameter int a={(b[x]^{c[y]})};",
     "parameter int a = {(b[x] ^ {c[y]})};\n"},
    {"  parameter int a={d^^e[f] ^ (g)};",
     "parameter int a = {d ^ ^e[f] ^ (g)};\n"},

    // ~| is unary reduction NOR, |~ and | ~ aren't
    {"  parameter int a=b| ~(c<<d);", "parameter int a = b | ~(c << d);\n"},
    {"  parameter int a=b|~(c<<d);", "parameter int a = b | ~(c << d);\n"},
    {"  parameter int a=b| ~| ( c<<d);", "parameter int a = b | ~|(c << d);\n"},
    {"  parameter int a=b| ~| ~| ( c<<d);",
     "parameter int a = b | ~|~|(c << d);\n"},
    {"  parameter int a=b| ~~~( c<<d);",
     "parameter int a = b | ~~~(c << d);\n"},
    {
        "  parameter  int   foo=- - 1 ;",  // double negative
        "parameter int foo = - -1;\n",
    },
    {
        "  parameter  int   ternary=1?2:3;",
        "parameter int ternary = 1 ? 2 : 3;\n",
    },
    {
        "  parameter  int   ternary=a?b:c;",
        "parameter int ternary = a ? b : c;\n",
    },
    {
        "  parameter  int   ternary=\"a\"?\"b\":\"c\";",
        "parameter int ternary = \"a\" ? \"b\" : \"c\";\n",
    },
    {
        "  parameter  int   t=`\"a`\"?`\"b`\":`\"c`\";",
        "parameter int t = `\"a`\" ? `\"b`\" : `\"c`\";\n",
    },
    {
        "  parameter  int   ternary=(a)?(b):(c);",
        "parameter int ternary = (a) ? (b) : (c);\n",
    },
    {
        "  parameter  int   ternary={a}?{b}:{c};",
        "parameter int ternary = {a} ? {b} : {c};\n",
    },
    {
        "  parameter  int   long_ternary=cond?long_option_t:long_option_f;",
        "parameter int long_ternary = cond ?\n"
        "    long_option_t : long_option_f;\n",
    },
    {
        "  parameter  int   break_two=cond\n"
        "? a_really_long_option_number_one:a_really_long_option_number_two;",
        "parameter int break_two = cond ?\n"
        "    a_really_long_option_number_one :\n"
        "    a_really_long_option_number_two;\n",
    },
    {
        "  assign   ternary=1?2:3;",
        "assign ternary = 1 ? 2 : 3;\n",
    },
    {
        "  assign   ternary=a?b:c;",
        "assign ternary = a ? b : c;\n",
    },
    {
        "  assign   ternary={a}?{b}:{c};",
        "assign ternary = {a} ? {b} : {c};\n",
    },
    {
        "  assign   break_two=cond\n"
        "? a_really_long_option_number_one:a_really_long_option_number_two;",
        "assign break_two = cond ?\n"
        "    a_really_long_option_number_one :\n"
        "    a_really_long_option_number_two;\n",
    },
    {
        "assign prefetch_d     =\n"
        "lookup_grant_ic0 ? (lookup_addr_aligned + ADDR) :\n"
        "                   addr_i;",
        "assign prefetch_d = lookup_grant_ic0 ?\n"
        "    (lookup_addr_aligned + ADDR) :\n"
        "    addr_i;\n",
    },
    {
        "assign prefetch_d     =\n"
        "lookup_grant_ic0 ? (lookup_addr + 1) :\n"
        "                   addr_i;",
        "assign prefetch_d = lookup_grant_ic0 ?\n"
        "    (lookup_addr + 1) : addr_i;\n",
    },
    {
        "module test;\n"
        " assign next = // EOL\n"
        "  foo ? '0 :\n"
        "  cnt;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next =  // EOL\n"
        "      foo ? '0 : cnt;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo // EOL\n"
        "  ? '0 :\n"
        "  cnt;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo  // EOL\n"
        "      ? '0 : cnt;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? // EOL\n"
        "  '0 :\n"
        "  cnt;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ?  // EOL\n"
        "      '0 : cnt;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? '0 // EOL\n"
        "  :\n"
        "  cnt;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ? '0  // EOL\n"
        "      : cnt;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? '0 : // EOL\n"
        "  cnt;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ? '0 :  // EOL\n"
        "      cnt;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? '0 : // EOL\n"
        "  bar ? '1 : '0;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ? '0 :  // EOL\n"
        "      bar ? '1 : '0;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? '0 : // EOL\n"
        "  bar // EOL2\n"
        " ? '1 : '0;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ? '0 :  // EOL\n"
        "      bar  // EOL2\n"
        "      ? '1 : '0;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? '0 : // EOL\n"
        "  bar ? // EOL2\n"
        "  '1 : '0;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ? '0 :  // EOL\n"
        "      bar ?  // EOL2\n"
        "      '1 : '0;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? '0 : // EOL\n"
        "  bar ? '1 // EOL2\n"
        "  : '0;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ? '0 :  // EOL\n"
        "      bar ? '1  // EOL2\n"
        "      : '0;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? '0 : // EOL\n"
        "  bar ? '1 : // EOL2\n"
        "  '0;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ? '0 :  // EOL\n"
        "      bar ? '1 :  // EOL2\n"
        "      '0;\n"
        "endmodule\n",
    },
    {
        "assign prefetch_d     =\n"
        "lookup_ic0 ? // EOL\n"
        " (lookup_addr + 1) :// BOO\n"
        "                   addr_i;",
        "assign prefetch_d = lookup_ic0 ?  // EOL\n"
        "    (lookup_addr + 1) :  // BOO\n"
        "    addr_i;\n",
    },
    {
        "module test;\n"
        " assign next = (foo) ? '0          : // clear \n"
        "           (bar) ? cnt + 1'b1  : // count \n"
        "                   cnt;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = (foo) ? '0 :  // clear \n"
        "      (bar) ? cnt + 1'b1 :  // count \n"
        "      cnt;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = // FOO\n"
        "  (foo) ? '0          : // clear \n"
        "           (bar) ? cnt + 1'b1  : // count \n"
        "                   cnt;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next =  // FOO\n"
        "      (foo) ? '0 :  // clear \n"
        "      (bar) ? cnt + 1'b1 :  // count \n"
        "      cnt;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? a_really_long_identifier : // EOL\n"
        "  cnt;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ?\n"
        "      a_really_long_identifier :  // EOL\n"
        "      cnt;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? a_really_long_identifier : // EOL\n"
        "  another_really_long_identifier;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ?\n"
        "      a_really_long_identifier :  // EOL\n"
        "      another_really_long_identifier;\n"
        "endmodule\n",
    },
    {
        "module test;\n"
        " assign next = foo ? a_really_long_identifier : "
        "another_really_long_identifier;\n"
        "endmodule\n",
        "module test;\n"
        "  assign next = foo ?\n"
        "      a_really_long_identifier :\n"
        "      another_really_long_identifier;\n"
        "endmodule\n",
    },
    {
        "assign m = check                ? {10'b0, foo} :\n"
        "           (bar && (baz == '0)) ? hello        :\n"
        "           world                ? temp1        : temp2;\n",
        "assign m = check ? {10'b0, foo} :\n"
        "    (bar && (baz == '0)) ? hello :\n"
        "    world ? temp1 : temp2;\n",
    },
    {
        "assign {a, b} = !(c == d) ? {1'b0, e} :\n"
        "                ((e == f) && g) ?\n"
        "                {1'b0, f} : (h) ?\n"
        "                {1'b0, e} - 1'b1 :\n"
        "                {1'b0, e} + 1'b1;\n",
        "assign {a, b} = !(c == d) ? {1'b0, e} :\n"
        "    ((e == f) && g) ? {1'b0, f} : (h) ?\n"
        "    {1'b0, e} - 1'b1 : {1'b0, e} + 1'b1;\n",
    },
    {
        "assign {aaaaaaaaaa, bbbbbbbbb} = {1'b0, cccccccccccccccccc[15:0]} +\n"
        "                                 {1'b0, ddddddddddddddddd[15:0]};\n",
        "assign {aaaaaaaaaa, bbbbbbbbb} =\n"
        "    {1'b0, cccccccccccccccccc[15:0]} +\n"
        "    {1'b0, ddddddddddddddddd[15:0]};\n",
    },
    {
        "covergroup a(string b);\n"
        "foobar: cross foo, bar {"
        "ignore_bins baz = binsof(qux) intersect {1, 2, 3, 4, 5, 6, 7};"
        "}\n"
        "endgroup : a\n",
        "covergroup a(string b);\n"
        "  foobar: cross foo, bar{\n"
        "    ignore_bins baz =\n"
        "        binsof (qux) intersect {\n"
        "      1, 2, 3, 4, 5, 6, 7\n"
        "    };\n"
        "  }\n"
        "endgroup : a\n",
    },
    {
        "assign {aa, bb} = {1'b0, cc} + {1'b0, dd};\n",
        "assign {aa, bb} = {1'b0, cc} +\n"
        "    {1'b0, dd};\n",
    },

    // streaming operators
    {
        "   parameter  int  b={ >>   { a } } ;",
        "parameter int b = {>>{a}};\n",
    },
    {
        "   parameter  int  b={ >>   { a , b,  c } } ;",
        "parameter int b = {>>{a, b, c}};\n",
    },
    {
        "   parameter  int  b={ >> 4  { a } } ;",
        "parameter int b = {>>4{a}};\n",
    },
    {
        "   parameter  int  b={ >> byte  { a } } ;",
        "parameter int b = {>>byte{a}};\n",
    },
    {
        "   parameter  int  b={ >> my_type_t  { a } } ;",
        "parameter int b = {>>my_type_t{a}};\n",
    },
    {
        "   parameter  int  b={ >> `GET_TYPE  { a } } ;",
        "parameter int b = {>>`GET_TYPE{a}};\n",
    },
    {
        "   parameter  int  b={ >> 4  {{ >> 2 { a }  }} } ;",
        "parameter int b = {>>4{{>>2{a}}}};\n",
    },
    {
        "   parameter  int  b={ <<   { a } } ;",
        "parameter int b = {<<{a}};\n",
    },
    {
        "   parameter  int  b={ <<   { a , b,  c } } ;",
        "parameter int b = {<<{a, b, c}};\n",
    },
    {
        "   parameter  int  b={ << 4  { a } } ;",
        "parameter int b = {<<4{a}};\n",
    },
    {
        "   parameter  int  b={ << byte  { a } } ;",
        "parameter int b = {<<byte{a}};\n",
    },
    {
        "   parameter  int  b={ << my_type_t  { a } } ;",
        "parameter int b = {<<my_type_t{a}};\n",
    },
    {
        "   parameter  int  b={ << `GET_TYPE  { a } } ;",
        "parameter int b = {<<`GET_TYPE{a}};\n",
    },
    {
        "   parameter  int  b={ << 4  {{ << 2 { a }  }} } ;",
        "parameter int b = {<<4{{<<2{a}}}};\n",
    },

    // basic module test cases
    {"module foo;endmodule:foo\n",
     "module foo;\n"
     "endmodule : foo\n"},
    {"module\nfoo\n;\nendmodule\n:\nfoo\n",
     "module foo;\n"
     "endmodule : foo\n"},
    {"module\tfoo\t;\tendmodule\t:\tfoo",
     "module foo;\n"
     "endmodule : foo\n"},
    {"module foo;     // foo\n"
     "endmodule:foo\n",
     "module foo;  // foo\n"
     "endmodule : foo\n"},
    {"module foo;/* foo */endmodule:foo\n",
     "module foo;  /* foo */\n"
     "endmodule : foo\n"},
    {"module pm #(\n"
     "//comment\n"
     ") (wire ww);\n"
     "endmodule\n",
     "module pm #(\n"
     "    //comment\n"  // comment indented
     ") (\n"
     "    wire ww\n"
     ");\n"
     "endmodule\n"},
    {"module pm ( ) ;\n"  // empty ports list
     "endmodule\n",
     "module pm ();\n"
     "endmodule\n"},
    {"module pm #(\n"
     "//comment\n"
     ") ( );\n"
     "endmodule\n",
     "module pm #(\n"
     "    //comment\n"  // comment indented
     ") ();\n"          // (); grouped together
     "endmodule\n"},
    {"`ifdef FOO\n"
     "    `ifndef BAR\n"
     "    `endif\n"
     "`endif\n",
     "`ifdef FOO\n"
     "`ifndef BAR\n"
     "`endif\n"
     "`endif\n"},
    {"module foo(\n"
     "       `include \"ports.svh\"\n"
     "         ) ; endmodule\n",
     "module foo (\n"
     "    `include \"ports.svh\"\n"
     ");\n"
     "endmodule\n"},
    {"module foo(\n"
     "       `define FOO\n"
     "`undef\tFOO\n"
     "         ) ; endmodule\n",
     "module foo (\n"
     "    `define FOO\n"
     "    `undef FOO\n"
     ");\n"
     "endmodule\n"},
    {"module foo(  input x  , output y ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  x,\n"  // aligned
     "    output y\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"
     "// comment\n"
     "  input x  , output y ) ;endmodule:foo\n",
     "module foo (\n"
     "    // comment\n"
     "    input  x,\n"  // aligned
     "    output y\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input[2:0]x  , output y [3:0] ) ;endmodule:foo\n",
     // each port item should be on its own line
     "module foo (\n"
     "    input  [2:0] x,\n"  // aligned
     "    output       y[3:0]\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  , output reg yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x,\n"  // aligned
     "    output reg  yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  ,//c1\n"
     "output reg yyy //c2\n"
     " ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x,   //c1\n"  // aligned
     "    output reg  yyy  //c2\n"  // aligned
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  ,/* c1 */\n"
     "output reg yyy /* c2 */\n"
     " ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x,   /* c1 */\n"  // aligned
     "    output reg  yyy  /* c2 */\n"  // aligned
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"
     "// comment\n"
     "input wire x  ,//c1\n"
     "output reg yyy //c2\n"
     " ) ;endmodule:foo\n",
     "module foo (\n"
     "    // comment\n"
     "    input  wire x,   //c1\n"  // aligned
     "    output reg  yyy  //c2\n"  // aligned
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"
     "/* comment */\n"
     "input wire x  ,/* c1 */\n"
     "output reg yyy /* c2 */\n"
     " ) ;endmodule:foo\n",
     "module foo (\n"
     "    /* comment */\n"
     "    input  wire x,   /* c1 */\n"  // aligned
     "    output reg  yyy  /* c2 */\n"  // aligned
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  ,/* c1\n"
     "c2\n"
     "c3 */\n"
     "output reg yyy /* c4 */\n"
     " ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x,   /* c1\n"
     "c2\n"
     "c3 */\n"  // TODO: align multiline comments
     "    output reg  yyy  /* c4 */\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  ,/* c1 */\n"
     "output reg yyy,\n"
     "output z // c2\n"
     " ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x,    /* c1 */\n"  // aligned
     "    output reg  yyy,\n"
     "    output      z     // c2\n"  // aligned
     ");\n"
     "endmodule : foo\n"},
    {"module m(input logic [4:0] foo,  // comment\n"
     "input logic bar // comment\n"
     " ) ;endmodule:m\n",
     "module m (\n"
     "    input logic [4:0] foo,  // comment\n"  // aligned
     "    input logic       bar   // comment\n"  // aligned
     ");\n"
     "endmodule : m\n"},
    {"module foo(  input wire x  , output yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x,\n"  // aligned
     "    output      yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   x  , output reg yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input      x,\n"  // aligned
     "    output reg yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   x  , output reg[a:b]yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input            x,\n"  // aligned
     "    output reg [a:b] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   [a:b]x  , output reg  yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input      [a:b] x,\n"  // aligned
     "    output reg       yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   x  , "
     "  output logic  yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input        x,\n"  // aligned
     "    output logic yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   [a:c]x  , "
     "  output logic[a-b: c]  yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input        [  a:c] x,\n"  // aligned
     "    output logic [a-b:c] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   [a:c]x  , "
     "  output logic[a - b: c]  yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input        [    a:c] x,\n"  // aligned
     "    output logic [a - b:c] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   [a:c]x  , input zzz ,"
     "  output logic[a - b: c]  yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input        [    a:c] x,\n"    // aligned []'s
     "    input                  zzz,\n"  // aligned ids
     "    output logic [a - b:c] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   [a:b]x  , "
     "  output reg[e: f]  yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input      [a:b] x,\n"  // aligned
     "    output reg [e:f] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   tri[aa: bb]x  , "
     "  output reg[e: f]  yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  tri [aa:bb] x,\n"  // aligned
     "    output reg [  e:f] yy\n"  // TODO(b/70310743): align ':'
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input   [a:b][c:d]x  , "
     "  output reg[e: f]  yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input      [a:b][c:d] x,\n"  // aligned
     "    output reg [e:f]      yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  [j:k], output reg yy ) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x [j:k],\n"  // aligned
     "    output reg  yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  , output reg yy [j:k]) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x,\n"  // aligned
     "    output reg  yy[j:k]\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  [p:q], output reg yy [j:k]) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire x [p:q],\n"  // aligned
     "    output reg  yy[j:k]\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  [p:q][r:s], output reg yy [j:k]) "
     ";endmodule:foo\n",
     "module foo (\n"
     "    input  wire x [p:q][r:s],\n"  // aligned
     "    output reg  yy[j:k]\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire x  [p:q][rr:ss], output reg yy [jj:kk][m:n]) "
     ";endmodule:foo\n",
     "module foo (\n"
     // TODO(b/70310743): align :'s
     "    input  wire x [  p:q][rr:ss],\n"
     "    output reg  yy[jj:kk][  m:n]\n"  // aligned
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire   [p:q]x, output reg yy [j:k]) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire [p:q] x,\n"  // aligned
     "    output reg        yy[j:k]\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire  x [p:q], output reg[j:k]yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire       x [p:q],\n"  // aligned
     "    output reg  [j:k] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input pkg::bar_t  x , output reg  yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input  pkg::bar_t x,\n"  // aligned
     "    output reg        yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input wire  x , output pkg::bar_t  yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input  wire       x,\n"  // aligned
     "    output pkg::bar_t yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input pkg::bar_t#(1)  x , output reg  yy) ;endmodule:foo\n",
     "module foo (\n"  // with parameterized port type
     "    input  pkg::bar_t#(1) x,\n"
     "    output reg            yy\n"  // aligned
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input signed x , output reg  yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input  signed x,\n"  // aligned
     "    output reg    yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input signed x , output reg [m:n] yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input  signed       x,\n"  // aligned
     "    output reg    [m:n] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input int signed x , output reg [m:n] yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input  int signed       x,\n"  // aligned
     "    output reg        [m:n] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(  input signed x , output pkg::bar_t  yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input  signed     x,\n"  // aligned
     "    output pkg::bar_t yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module somefunction ("
     "logic clk, int   a, int b);endmodule",
     "module somefunction (\n"
     "    logic clk,\n"  // direction missing
     "    int   a,\n"    // direction missing
     "    int   b\n"     // direction missing
     ");\n"
     "endmodule\n"},
    {"module somefunction ("
     "logic clk, input int   a, int b);endmodule",
     "module somefunction (\n"
     "          logic clk,\n"  // direction missing
     "    input int   a,\n"
     "          int   b\n"  // direction missing
     ");\n"
     "endmodule\n"},
    {"module somefunction ("
     "input logic clk, input int   a, int b);endmodule",
     "module somefunction (\n"
     "    input logic clk,\n"
     "    input int   a,\n"
     "          int   b\n"  // direction missing
     ");\n"
     "endmodule\n"},
    {"module somefunction ("
     "input clk, input int   a, int b);endmodule",
     "module somefunction (\n"
     "    input     clk,\n"  // type missing
     "    input int a,\n"
     "          int b\n"
     ");\n"
     "endmodule\n"},
    {"module somefunction ("
     "input logic clk, input a, int b);endmodule",
     "module somefunction (\n"
     "    input logic clk,\n"
     "    input       a,\n"  // type missing
     "          int   b\n"   // direction missing
     ");\n"
     "endmodule\n"},
    {"module t;\n"
     "    input bit i_bit;\n"
     "input   byte  i_byte ;\n"
     "input chandle i_chandle;\n"
     "input event i_event;\n"
     "input int i_int;\n"
     "input integer i_inte;\n"
     "input longint i_longint;\n"
     "input real i_real;\n"
     "input realtime i_realtime;\n"
     "input shortint i_shortint;\n"
     "input shortreal i_shortreal;\n"
     "input string i_string;\n"
     "input time i_time;\n"
     "     output bit o_bit;\n"
     "output    byte   o_byte  ;  \n"
     "output chandle o_chandle;\n"
     "output event o_event;\n"
     "output int o_int;\n"
     "output integer o_inte;\n"
     "output longint o_longint;\n"
     "output real o_real;\n"
     "output realtime o_realtime;\n"
     "output shortint o_shortint;\n"
     "output shortreal o_shortreal;\n"
     "output string o_string;\n"
     "output time o_time;\n"
     "endmodule\n",
     "module t;\n"
     "  input bit i_bit;\n"
     "  input byte i_byte;\n"
     "  input chandle i_chandle;\n"
     "  input event i_event;\n"
     "  input int i_int;\n"
     "  input integer i_inte;\n"
     "  input longint i_longint;\n"
     "  input real i_real;\n"
     "  input realtime i_realtime;\n"
     "  input shortint i_shortint;\n"
     "  input shortreal i_shortreal;\n"
     "  input string i_string;\n"
     "  input time i_time;\n"
     "  output bit o_bit;\n"
     "  output byte o_byte;\n"
     "  output chandle o_chandle;\n"
     "  output event o_event;\n"
     "  output int o_int;\n"
     "  output integer o_inte;\n"
     "  output longint o_longint;\n"
     "  output real o_real;\n"
     "  output realtime o_realtime;\n"
     "  output shortint o_shortint;\n"
     "  output shortreal o_shortreal;\n"
     "  output string o_string;\n"
     "  output time o_time;\n"
     "endmodule\n"},
    {"module t (\n"
     "    input bit i_bit,\n"
     "input     byte   i_byte  ,\n"
     "input chandle i_chandle,\n"
     "input event i_event,\n"
     "input int i_int,\n"
     "input integer i_inte,\n"
     "input longint i_longint,\n"
     "input real i_real,\n"
     "input realtime i_realtime,\n"
     "input shortint i_shortint,\n"
     "input shortreal i_shortreal,\n"
     "input string i_string,\n"
     "input time i_time,\n"
     "    output bit o_bit,\n"
     "output     byte   o_byte  ,  \n"
     "output chandle o_chandle,\n"
     "output event o_event,\n"
     "output int o_int,\n"
     "output integer o_inte,\n"
     "output longint o_longint,\n"
     "output real o_real,\n"
     "output realtime o_realtime,\n"
     "output shortint o_shortint,\n"
     "output shortreal o_shortreal,\n"
     "output string o_string,\n"
     "output time o_time);\n"
     "endmodule\n",
     "module t (\n"
     "    input  bit       i_bit,\n"
     "    input  byte      i_byte,\n"
     "    input  chandle   i_chandle,\n"
     "    input  event     i_event,\n"
     "    input  int       i_int,\n"
     "    input  integer   i_inte,\n"
     "    input  longint   i_longint,\n"
     "    input  real      i_real,\n"
     "    input  realtime  i_realtime,\n"
     "    input  shortint  i_shortint,\n"
     "    input  shortreal i_shortreal,\n"
     "    input  string    i_string,\n"
     "    input  time      i_time,\n"
     "    output bit       o_bit,\n"
     "    output byte      o_byte,\n"
     "    output chandle   o_chandle,\n"
     "    output event     o_event,\n"
     "    output int       o_int,\n"
     "    output integer   o_inte,\n"
     "    output longint   o_longint,\n"
     "    output real      o_real,\n"
     "    output realtime  o_realtime,\n"
     "    output shortint  o_shortint,\n"
     "    output shortreal o_shortreal,\n"
     "    output string    o_string,\n"
     "    output time      o_time\n"
     ");\n"
     "endmodule\n"},
    {"module m;foo bar(.baz({larry, moe, curly}));endmodule",
     "module m;\n"
     "  foo bar (.baz({larry, moe, curly}));\n"
     "endmodule\n"},
    {"module m;foo bar(.baz({larry,// expand this\n"
     "moe, curly}));endmodule",
     "module m;\n"
     "  foo bar (\n"
     "      .baz({\n"
     "        larry,  // expand this\n"
     "        moe,\n"
     "        curly\n"
     "      })\n"
     "  );\n"
     "endmodule\n"},
    {"parameter priv_reg_t impl_csr[] = {\n"
     "// Machine mode mode CSR\n"
     "MVENDORID, //\n"
     "MARCHID,   //\n"
     "DSCRATCH0, //\n"
     "DSCRATCH1  //\n"
     "};",
     "parameter priv_reg_t impl_csr[] = {\n"
     "  // Machine mode mode CSR\n"
     "  MVENDORID,  //\n"
     "  MARCHID,  //\n"
     "  DSCRATCH0,  //\n"
     "  DSCRATCH1  //\n"
     "};\n"},
    {"parameter priv_reg_t impl_csr[] = {\n"
     "// Expand elements\n"
     "MVENDORID,\n"
     "MARCHID,\n"
     "DSCRATCH0,\n"
     "DSCRATCH1\n"
     "};",
     "parameter priv_reg_t impl_csr[] = {\n"
     "  // Expand elements\n"
     "  MVENDORID,\n"
     "  MARCHID,\n"
     "  DSCRATCH0,\n"
     "  DSCRATCH1\n"
     "};\n"},
    /* TODO(b/158131099): to fix these, reinterpret 'b' as a kPortDeclaration
    {"module somefunction ("
     "input logic clk, input a, b);endmodule",
     "module somefunction (\n"
     "    input logic clk,\n"
     "    input       a,\n"  // type missing
     "                b\n"  // type and direction missing
     ");\n"
     "endmodule\n"},
    {"module somefunction ("
     "input logic clk, int a, b);endmodule",
     "module somefunction (\n"
     "    input logic clk,\n"
     "          int   a,\n"  // direction missing
     "                b\n"  // type and direction missing
     ");\n"
     "endmodule\n"},
     */
    {"module foo(\n"
     "//c1\n"
     "input wire x , \n"
     "//c2\n"
     "output reg  yy\n"
     "//c3\n"
     ") ;endmodule:foo\n",
     "module foo (\n"
     "    //c1\n"
     "    input  wire x,\n"  // aligned, ignoring comments
     "    //c2\n"
     "    output reg  yy\n"
     "    //c3\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"
     "//c1\n"
     "input wire x , \n"
     "//c2a\n"  // longer comment
     "//c2b\n"
     "output reg  yy\n"
     "//c3\n"
     ") ;endmodule:foo\n",
     "module foo (\n"
     "    //c1\n"
     "    input  wire x,\n"  // aligned, ignoring comments
     "    //c2a\n"           // note: separated by 2 lines of comments
     "    //c2b\n"
     "    output reg  yy\n"
     "    //c3\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"
     "`ifdef   FOO\n"
     "input wire x , \n"
     " `else\n"
     "output reg  yy\n"
     " `endif\n"
     ") ;endmodule:foo\n",
     "module foo (\n"
     "`ifdef FOO\n"
     "    input  wire x,\n"  // aligned, ignoring preprocessor conditionals
     "`else\n"
     "    output reg  yy\n"
     "`endif\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"
     "input w , \n"
     "`define   FOO BAR\n"
     "input wire x , \n"
     " `include  \"stuff.svh\"\n"
     "output reg  yy\n"
     " `undef    FOO\n"
     "output zz\n"
     ") ;endmodule:foo\n",
     "module foo (\n"
     "    input       w,\n"  // aligned, ignoring preprocessor directives
     "    `define FOO BAR\n"
     "    input  wire x,\n"
     "    `include \"stuff.svh\"\n"
     "    output reg  yy\n"
     "    `undef FOO\n"
     "    output      zz\n"  // aligned, ignoring preprocessor directives
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"
     "input wire x , \n  \n"  // blank line, separating alignment groups
     "output reg  yy\n"
     ") ;endmodule:foo\n",
     "module foo (\n"
     "    input wire x,\n"  // not aligned, due to blank line separating groups
     "\n"
     "    output reg yy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"
     "input wire x1 [r:s],\n"
     "input [p:q] x2 , \n  \n"  // blank line, separating alignment groups
     "output reg  [jj:kk]yy1,\n"
     "output pkg::barr_t [mm:nn] yy2\n"
     ") ;endmodule:foo\n",
     "module foo (\n"
     "    input wire       x1[r:s],\n"  // aligned in this group, but not across
                                        // groups
     "    input      [p:q] x2,\n"
     "\n"
     "    output reg         [jj:kk] yy1,\n"
     "    output pkg::barr_t [mm:nn] yy2\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo(\n"  // same as previous, with comments
     " //c1\n"
     "input wire x1 [r:s],\n"
     "input [p:q] x2 , \n"
     " //c2\n\n"  // blank line, separating alignment groups
     " //c3\n"
     "output reg  [jj:kk]yy1,\n"
     " //c4\n"
     "output pkg::barr_t [mm:nn] yy2\n"
     ") ;endmodule:foo\n",
     "module foo (\n"
     "    //c1\n"
     "    input wire       x1[r:s],\n"  // aligned in this group, but not across
                                        // groups
     "    input      [p:q] x2,\n"
     "    //c2\n"
     "\n"
     "    //c3\n"
     "    output reg         [jj:kk] yy1,\n"
     "    //c4\n"
     "    output pkg::barr_t [mm:nn] yy2\n"
     ");\n"
     "endmodule : foo\n"},

    {// align null-statement (issue #824)
     "class sample;"
     "bit a;;"
     "bit b;"
     "endclass",
     "class sample;\n"
     "  bit a;\n"
     "  ;\n"
     "  bit b;\n"
     "endclass\n"},
    {"class sample;"
     "bit a;;"
     "endclass",
     "class sample;\n"
     "  bit a;\n"
     "  ;\n"
     "endclass\n"},
    {"class sample;"
     "bit a;"
     "bit b;;"
     "endclass",
     "class sample;\n"
     "  bit a;\n"
     "  bit b;\n"
     "  ;\n"
     "endclass\n"},

    {// aligning here just barely fits in the 40col limit
     "module foo(  input int signed x [a:b],"
     "output reg [mm:nn] yy) ;endmodule:foo\n",
     "module foo (\n"
     // ---------------40col----------------->
     "    input  int signed         x [a:b],\n"  // aligned, still fits
     "    output reg        [mm:nn] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {// when aligning would result in exceeding column limit, don't align for
     // now
     "module foo(  input int signed x [aa:bb],"
     "output reg [mm:nn] yy) ;endmodule:foo\n",
     "module foo (\n"
     // ---------------40col----------------->
     //   input  int signed         x [aa:bb],\n"
     //   output reg        [mm:nn] yy\n"
     "    input  int signed         x [aa:bb],\n"  // aligned, still fits
     "    output reg        [mm:nn] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {// when aligning would result in exceeding column limit, don't align for
     // now
     "module foo(  input int signed x [aa:bb],"
     "output reg [mm:nn] yyy) ;endmodule:foo\n",
     "module foo (\n"
     // ---------------40col----------------->
     //   input  int signed         x  [aa:bb],\n"  // over limit, by comma
     //   output reg        [mm:nn] yyy\n"
     "    input int signed x[aa:bb],\n"  // aligned would be 41 columns
     "    output reg [mm:nn] yyy\n"
     ");\n"
     "endmodule : foo\n"},
    {// when aligning would result in exceeding column limit, don't align for
     // now
     "module foo(  input int signed x [a:b],//c\n"
     "output reg [m:n] yy) ;endmodule:foo\n",
     "module foo (\n"
     // ---------------40col---------------->
     //   input  int signed       x [a:b],  //c\n"  // over limit, by comment
     //   output reg        [m:n] yy\n"
     "    input int signed x[a:b],  //c\n"  // aligned would be 42 columns
     "    output reg [m:n] yy\n"
     ");\n"
     "endmodule : foo\n"},
    {// aligning interfaces in port headers like types
     // TODO(b/161181877): flush interface port type left (multi-column)
     "module foo(  input clk , inter.face yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input            clk,\n"  // aligned
     "          inter.face yy\n"
     ");\n"
     "endmodule : foo\n"},
    {// aligning interfaces in port headers like types
     // TODO(b/161181877): flush interface port type left (multi-column)
     "module foo(  input wire   clk , inter.face yy) ;endmodule:foo\n",
     "module foo (\n"
     "    input wire       clk,\n"  // aligned
     "          inter.face yy\n"
     ");\n"
     "endmodule : foo\n"},

    // module local variable/net declaration alignment test cases
    {"module m;\n"
     "logic a;\n"
     "bit b;\n"
     "endmodule\n",
     "module m;\n"
     "  logic a;\n"
     "  bit   b;\n"
     "endmodule\n"},
    {"module m;\n"
     "logic a;\n"
     "bit b;\n"
     "initial e=f;\n"  // separates alignment groups
     "wire c;\n"
     "bit d;\n"
     "endmodule\n",
     "module m;\n"
     "  logic a;\n"
     "  bit   b;\n"
     "  initial e = f;\n"  // separates alignment groups
     "  wire c;\n"
     "  bit  d;\n"
     "endmodule\n"},
    {"module m;\n"
     "// hello a\n"
     "logic a;\n"
     "// hello b\n"
     "bit b;\n"
     "endmodule\n",
     "module m;\n"
     "  // hello a\n"
     "  logic a;\n"
     "  // hello b\n"
     "  bit   b;\n"  // aligned across comments
     "endmodule\n"},
    {"module m;\n"
     "// hello a\n"
     "logic a;\n"
     "\n"  // extra blank line
     "// hello b\n"
     "bit b;\n"
     "endmodule\n",
     "module m;\n"
     "  // hello a\n"
     "  logic a;\n"
     "\n"              // extra blank line
     "  // hello b\n"  // aligned across blank lines
     "  bit   b;\n"    // aligned across comments
     "endmodule\n"},
    {"module m;\n"
     "logic [x:y]a;\n"  // packed dimensions
     "bit b;\n"
     "endmodule\n",
     "module m;\n"
     "  logic [x:y] a;\n"
     "  bit         b;\n"
     "endmodule\n"},
    {"module m;\n"
     "logic a;\n"
     "bit [pp:qq]b;\n"  // packed dimensions
     "endmodule\n",
     "module m;\n"
     "  logic         a;\n"
     "  bit   [pp:qq] b;\n"
     "endmodule\n"},
    {"module m;\n"
     "logic [x:y]a;\n"  // packed dimensions
     "bit [pp:qq]b;\n"  // packed dimensions
     "endmodule\n",
     "module m;\n"
     "  logic [  x:y] a;\n"
     "  bit   [pp:qq] b;\n"
     "endmodule\n"},
    {"module m;\n"
     "logic [x:y]a;\n"         // packed dimensions
     "wire [pp:qq] [e:f]b;\n"  // packed dimensions, 2D
     "endmodule\n",
     "module m;\n"
     "  logic [  x:y]      a;\n"
     "  wire  [pp:qq][e:f] b;\n"
     "endmodule\n"},
    {"module m;\n"
     "logic a [x:y];\n"  // unpacked dimensions
     "bit bbb;\n"
     "endmodule\n",
     "module m;\n"
     "  logic a   [x:y];\n"
     "  bit   bbb;\n"
     "endmodule\n"},
    {"module m;\n"
     "logic aaa ;\n"
     "wire w [yy:zz];\n"  // unpacked dimensions
     "endmodule\n",
     "module m;\n"
     "  logic aaa;\n"
     "  wire  w   [yy:zz];\n"
     "endmodule\n"},
    {"module m;\n"
     "logic aaa [s:t] ;\n"  // unpacked dimensions
     "wire w [yy:zz];\n"    // unpacked dimensions
     "endmodule\n",
     "module m;\n"
     "  logic aaa[  s:t];\n"
     "  wire  w  [yy:zz];\n"
     "endmodule\n"},
    {"module m;\n"
     "logic aaa [s:t] ;\n"     // unpacked dimensions
     "wire w [yy:zz][u:v];\n"  // unpacked dimensions, 2D
     "endmodule\n",
     "module m;\n"
     "  logic aaa[  s:t];\n"
     "  wire  w  [yy:zz] [u:v];\n"
     // TODO(b/165323560): unwanted space between unpacked dimensions of 'w'
     "endmodule\n"},
    {"module m;\n"
     "qqq::rrr s;\n"     // user-defined type
     "wire [pp:qq]w;\n"  // packed dimensions
     "endmodule\n",
     "module m;\n"
     "  qqq::rrr         s;\n"
     "  wire     [pp:qq] w;\n"
     "endmodule\n"},
    {"module m;\n"
     "qqq#(rr) s;\n"     // parameterized type
     "wire [pp:qq]w;\n"  // packed dimensions
     "endmodule\n",
     "module m;\n"
     "  qqq #(rr)         s;\n"
     "  wire      [pp:qq] w;\n"
     "endmodule\n"},
    {"module m;\n"
     "logic a;\n"
     "bit b;\n"
     "my_module  my_inst( );\n"  // module instance separates alignment groups
     "wire c;\n"
     "bit d;\n"
     "endmodule\n",
     "module m;\n"
     "  logic a;\n"  // these two are aligned
     "  bit   b;\n"
     "  my_module my_inst ();\n"  // module instance separates alignment groups
     "  wire c;\n"                // these two are aligned
     "  bit  d;\n"
     "endmodule\n"},
    {"module m;\n"
     "logic aaa = expr1;\n"
     "bit b = expr2;\n"
     "endmodule\n",
     "module m;\n"
     "  logic aaa = expr1;\n"
     "  bit   b = expr2;\n"  // no alignment at '=' yet
     "endmodule\n"},
    {"(* foo='{\"bar_.*\"} *)\n"  // funny attribute
     "module mattr;\n"
     "(* attr1=\"value1\" *)\n"  // attribute ignored
     "ex_input_pins_t ex_input_pins;\n"
     "(* attr2=\"value2\" *)\n"  // attribute ignored
     "ex_output_pins_t ex_output_pins;\n"
     "(* attr3=\"value3\" *)\n"  // attribute ignored
     "ex wrap_ex ( );\n"
     "endmodule\n",
     "(* foo='{\"bar_.*\"} *)\n"
     "module mattr;\n"
     "  (* attr1=\"value1\" *)\n"           // indented
     "  ex_input_pins_t  ex_input_pins;\n"  // aligned
     "  (* attr2=\"value2\" *)\n"           // indented
     "  ex_output_pins_t ex_output_pins;\n"
     "  (* attr3=\"value3\" *)\n"  // indented
     "  ex wrap_ex ();\n"
     "endmodule\n"},
    {"module mattr;\n"
     "ex_input_pins_t ex_input_pins;\n"
     "ex_output_pins_t ex_output_pins;\n"
     "(* package_definition=\"ex_pkg\" *)\n"  // attribute ignored
     "ex wrap_ex (\n"
     ".clk(ex_input_pins.clk),\n"
     ".rst(ex_input_pins.rst),\n"
     ".in(ex_input_pins.in)\n"
     ");\n"
     "endmodule\n",
     "module mattr;\n"
     "  ex_input_pins_t  ex_input_pins;\n"  // aligned
     "  ex_output_pins_t ex_output_pins;\n"
     "  (* package_definition=\"ex_pkg\" *)\n"  // indented
     "  ex wrap_ex (\n"
     "      .clk(ex_input_pins.clk),\n"
     "      .rst(ex_input_pins.rst),\n"
     "      .in (ex_input_pins.in)\n"  // aligned
     "  );\n"
     "endmodule\n"},
    {"module test;\n"
     "bind entropy_src tlul_assert #(.EndpointType(\"Device\"))\n"
     "tlul_assert_device (.clk_i, .rst_ni, .h2d(tl_i), .d2h(tl_o));\n"
     "endmodule\n",
     "module test;\n"
     "  bind entropy_src tlul_assert #(\n"
     "      .EndpointType(\"Device\")\n"
     "  ) tlul_assert_device (\n"
     "      .clk_i,\n"
     "      .rst_ni,\n"
     "      .h2d(tl_i),\n"
     "      .d2h(tl_o)\n"
     "  );\n"
     "endmodule\n"},
    {"module test;\n"
     "bind entropy_src tlul_assert #(.EndpointType(\"Device\"))\n"
     "tlul_assert_device (.clk_i, .rst_ni,\n\n .h2d(tl_i),\n\n .d2h(tl_o));\n"
     "endmodule\n",
     "module test;\n"
     "  bind entropy_src tlul_assert #(\n"
     "      .EndpointType(\"Device\")\n"
     "  ) tlul_assert_device (\n"
     "      .clk_i,\n"
     "      .rst_ni,\n"
     "\n"
     "      .h2d(tl_i),\n"
     "\n"
     "      .d2h(tl_o)\n"
     "  );\n"
     "endmodule\n"},
    {"bind expand_me long_name #(.W(W_CONST), .D(D_CONST)) instaaance_name ("
     ".in(iiiiiiiin),\n\n .out(ooooooout),\n .clk(ccccccclk),\n\n"
     ".in1234 (in),\n //c1\n .out1234(out),\n .clk1234(clk),);",
     "bind expand_me long_name #(\n"
     "    .W(W_CONST),\n"
     "    .D(D_CONST)\n"
     ") instaaance_name (\n"
     "    .in(iiiiiiiin),\n"
     "\n"
     "    .out(ooooooout),\n"
     "    .clk(ccccccclk),\n"
     "\n"
     "    .in1234 (in),\n"
     "    //c1\n"
     "    .out1234(out),\n"
     "    .clk1234(clk),\n"
     ");\n"},
    {"initial // clock generation\n begin\n clk = 0;\n forever begin\n"
     "#4ns clk = !clk;\n end\n end\n",
     "initial  // clock generation\n"
     "  begin\n"
     "    clk = 0;\n"
     "    forever begin\n"
     "      #4ns clk = !clk;\n"
     "    end\n"
     "  end\n"},
    {"module foo #(int x,int y) ;endmodule:foo\n",  // parameters
     "module foo #(\n"
     "    int x,\n"
     "    int y\n"
     ");\n"  // each parameter on its own line
     "endmodule : foo\n"},
    {"module foo #(int x)(input y) ;endmodule:foo\n",
     // parameter and port
     "module foo #(\n"
     "    int x\n"
     ") (\n"
     "    input y\n"
     ");\n"  // each paramater and port item should be on its own line
     "endmodule : foo\n"},
    {"module foo #(parameter int x,parameter int y) ;endmodule:foo\n",
     // parameters don't fit (also should be on its own line)
     "module foo #(\n"
     "    parameter int x,\n"
     "    parameter int y\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo #(parameter int xxxx,parameter int yyyy) ;endmodule:foo\n",
     // parameters don't fit
     "module foo #(\n"
     "    parameter int xxxx,\n"
     "    parameter int yyyy\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo #(parameter int x = $clog2  (N) ,parameter int y ) "
     ";endmodule:foo\n",
     // parameters don't fit
     "module foo #(\n"
     "    parameter int x = $clog2(N),\n"  // no space after $clog2
     "    parameter int y\n"
     ");\n"
     "endmodule : foo\n"},
    {"module foo #(//comment\n"
     "parameter bar =1,\n"
     "localparam baz =2"
     ") ();"
     "endmodule",
     "module foo #(  //comment\n"
     "    parameter  bar = 1,\n"
     "    localparam baz = 2\n"
     ") ();\n"
     "endmodule\n"},
    {"module foo #("
     "parameter  bar =1,//comment\n"
     "localparam baz =2"
     ") ();"
     "endmodule",
     "module foo #(\n"
     "    parameter  bar = 1,  //comment\n"
     "    localparam baz = 2\n"
     ") ();\n"
     "endmodule\n"},
    {"module foo #("
     "parameter  bar =1,"
     "localparam baz =2//comment\n"
     ") ();"
     "endmodule",
     "module foo #(\n"
     "    parameter  bar = 1,\n"
     "    localparam baz = 2   //comment\n"
     ") ();\n"
     "endmodule\n"},
    {"module foo #("
     "parameter  bar =1//comment\n"
     ",localparam baz =2\n"
     ") ();"
     "endmodule",
     "module foo #(\n"
     "      parameter  bar = 1  //comment\n"
     "    , localparam baz = 2\n"
     ") ();\n"
     "endmodule\n"},
    {"module foo;"
     // fit in one line
     "parameter int i = '{\n"
     "1,\n"
     "2,\n"
     "3\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  parameter int i = '{1, 2, 3};\n"
     "endmodule\n"},
    {"module foo;"
     // too long for one line, expand
     "localparam logic [63:0] RC[24] = '{\n"
     "64'h 1,\n"
     "64'h 2,\n"
     "64'h 3\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  localparam logic [63:0] RC[24] = '{\n"
     "      64'h1,\n"
     "      64'h2,\n"
     "      64'h3\n"
     "  };\n"
     "endmodule\n"},
    {"module foo;"
     "parameter int i = '{\n"
     // force expansion
     "1, //\n"
     "2,\n"
     "3\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  parameter int i = '{\n"
     "      1,  //\n"
     "      2,\n"
     "      3\n"
     "  };\n"
     "endmodule\n"},
    {"module foo;"
     "localparam logic [63:0] RC[24] = '{\n"
     "64'h 0000_0000_0000_0001, // 0\n"
     "64'h 0000_0000_0000_8082, // 1\n"
     "64'h 8000_0000_8000_8008 // 23\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  localparam logic [63:0] RC[24] = '{\n"
     "      64'h0000_0000_0000_0001,  // 0\n"
     "      64'h0000_0000_0000_8082,  // 1\n"
     "      64'h8000_0000_8000_8008  // 23\n"
     "  };\n"
     "endmodule\n"},
    {"module foo;"
     // nest two patterns
     "parameter logic [11:0] i = '{\n"
     "'{1,2,3},\n"
     "'{1,2,3}\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  parameter logic [11:0] i = '{\n"
     "      '{1, 2, 3},\n"
     "      '{1, 2, 3}\n"
     "  };\n"
     "endmodule\n"},
    {"module foo;"
     // nest two patterns, expand interior
     "parameter logic [11:0] i = '{\n"
     "'{1, //\n"
     " 2,3},\n"
     "'{1,2,3}\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  parameter logic [11:0] i = '{\n"
     "      '{\n"
     "          1,  //\n"
     "          2,\n"
     "          3\n"
     "      },\n"
     "      '{1, 2, 3}\n"
     "  };\n"
     "endmodule\n"},
    {"module foo;"
     // nest two patterns, expand both
     "parameter nest [2] i = '{\n"
     "'{first : 32'h0000_0001,\n"
     "  second : 32'h0000_0011,\n"
     "  third: 32'h0000_0111},\n"
     "'{first : 32'h1000_0001,\n"
     "  second : 32'h1000_0011,\n"
     "  third: 32'h1000_0111}\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  parameter nest [2] i = '{\n"
     "      '{\n"
     "          first : 32'h0000_0001,\n"
     "          second : 32'h0000_0011,\n"
     "          third: 32'h0000_0111\n"
     "      },\n"
     "      '{\n"
     "          first : 32'h1000_0001,\n"
     "          second : 32'h1000_0011,\n"
     "          third: 32'h1000_0111\n"
     "      }\n"
     "  };\n"
     "endmodule\n"},
    {"module foo;"
     // nest three patterns
     "parameter logic [11:0] i = '{\n"
     "'{'{1,2,3},4}\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  parameter logic [11:0] i = '{\n"
     "      '{'{1, 2, 3}, 4}\n"
     "  };\n"
     "endmodule\n"},
    {"module foo;"
     // nest three patterns, expand interior
     "parameter logic [11:0] i = '{\n"
     "'{\n"
     "'{first : 32'h0000_0001,\n"
     "  second : 32'h0000_0011,\n"
     "  third: 32'h0000_0111},\n"
     "  4},\n"
     "  5,\n"
     "  '{1,2,3}\n"
     "};\n"
     "endmodule",
     "module foo;\n"
     "  parameter logic [11:0] i = '{\n"
     "      '{\n"
     "          '{\n"
     "              first : 32'h0000_0001,\n"
     "              second : 32'h0000_0011,\n"
     "              third: 32'h0000_0111\n"
     "          },\n"
     "          4\n"
     "      },\n"
     "      5,\n"
     "      '{1, 2, 3}\n"
     "  };\n"
     "endmodule\n"},
    {"module    top;"
     "foo#(  \"test\"  ) foo(  );"
     "bar#(  \"test\"  ,5) bar(  );"
     "endmodule\n",
     "module top;\n"
     "  foo #(\"test\") foo ();\n"  // module instantiation, string arg
     "  bar #(\"test\", 5) bar ();\n"
     "endmodule\n"},
    {"module    top;"
     "foo#(  `\"test`\"  ) foo(  );"
     "bar#(  `\"test`\"  ,5) bar(  );"
     "endmodule\n",
     "module top;\n"
     "  foo #(`\"test`\") foo ();\n"  // module instantiation, eval string arg
     "  bar #(`\"test`\", 5) bar ();\n"
     "endmodule\n"},
    {"`ifdef FOO\n"
     "  module bar;endmodule\n"
     "`endif\n",
     "`ifdef FOO\n"
     "module bar;\n"
     "endmodule\n"
     "`endif\n"},
    {"`ifdef FOO\n"
     "  module bar;endmodule\n"
     "`else module baz;endmodule\n"
     "`endif\n",
     "`ifdef FOO\n"
     "module bar;\n"
     "endmodule\n"
     "`else\n"
     "module baz;\n"
     "endmodule\n"
     "`endif\n"},
    {"`ifdef FOO\n"
     "  module bar;endmodule\n"
     "`else /* glue me */ module baz;endmodule\n"
     "`endif\n",
     "`ifdef FOO\n"
     "module bar;\n"
     "endmodule\n"
     "`else  /* glue me */\n"
     "module baz;\n"
     "endmodule\n"
     "`endif\n"},
    {"`ifdef FOO\n"
     "  module bar;endmodule\n"
     "`else// different unit\n"
     "  module baz;endmodule\n"
     "`endif\n",
     "`ifdef FOO\n"
     "module bar;\n"
     "endmodule\n"
     "`else  // different unit\n"
     "module baz;\n"
     "endmodule\n"
     "`endif\n"},

    // unary: + - !  ~ & | ^  ~& ~| ~^ ^~
    {"module m;foo bar(.x(-{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(-{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(!{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(!{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(~{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(~{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(&{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(&{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(|{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(|{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(^{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(^{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(~&{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(~&{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(~|{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(~|{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(~^{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(~^{a, b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(^~{a,b}));endmodule",
     "module m;\n"
     "  foo bar (.x(^~{a, b}));\n"
     "endmodule\n"},

    // binary: + - * / % & | ^ ^~ ~^ && ||
    {"module m;foo bar(.x(a+b));endmodule",
     "module m;\n"
     "  foo bar (.x(a + b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a-b));endmodule",
     "module m;\n"
     "  foo bar (.x(a - b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a*b));endmodule",
     "module m;\n"
     "  foo bar (.x(a * b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a/b));endmodule",
     "module m;\n"
     "  foo bar (.x(a / b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a%b));endmodule",
     "module m;\n"
     "  foo bar (.x(a % b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a&b));endmodule",
     "module m;\n"
     "  foo bar (.x(a & b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a|b));endmodule",
     "module m;\n"
     "  foo bar (.x(a | b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a^b));endmodule",
     "module m;\n"
     "  foo bar (.x(a ^ b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a^~b));endmodule",
     "module m;\n"
     "  foo bar (.x(a ^~ b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a~^b));endmodule",
     "module m;\n"
     "  foo bar (.x(a ~^ b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a&&b));endmodule",
     "module m;\n"
     "  foo bar (.x(a && b));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a||b));endmodule",
     "module m;\n"
     "  foo bar (.x(a || b));\n"
     "endmodule\n"},

    // {a} op {b}
    {"module m;foo bar(.x({a}+{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} + {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}-{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} - {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}*{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} * {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}/{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} / {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}%{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} % {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}&{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} & {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}|{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} | {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}^{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} ^ {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}^~{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} ^~ {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}~^{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} ~^ {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}&&{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} && {b}));\n"
     "endmodule\n"},
    {"module m;foo bar(.x({a}||{b}));endmodule",
     "module m;\n"
     "  foo bar (.x({a} || {b}));\n"
     "endmodule\n"},

    // (a) op (b)
    {"module m;foo bar(.x((a)+(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) + (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)-(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) - (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)*(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) * (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)/(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) / (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)%(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) % (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)&(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) & (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)|(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) | (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)^(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) ^ (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)^~(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) ^~ (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)~^(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) ~^ (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)&&(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) && (b)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a)||(b)));endmodule",
     "module m;\n"
     "  foo bar (.x((a) || (b)));\n"
     "endmodule\n"},

    // a[b] op c
    {"module m;foo bar(.x(a[b]+c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] + c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]-c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] - c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]*c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] * c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]/c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] / c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]%c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] % c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]&c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] & c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]|c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] | c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]^c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] ^ c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]^~c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] ^~ c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]~^c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] ~^ c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]&&c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] && c));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b]||c));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] || c));\n"
     "endmodule\n"},

    // misc
    {"module m;foo bar(.x(a[1:0]^b[2:1]));endmodule",
     "module m;\n"
     "  foo bar (.x(a[1:0] ^ b[2:1]));\n"
     "endmodule\n"},

    {"module m;foo bar(.x(a[b] | b[c]));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] | b[c]));\n"
     "endmodule\n"},
    {"module m;foo bar(.x(a[b] & b[c]));endmodule",
     "module m;\n"
     "  foo bar (.x(a[b] & b[c]));\n"
     "endmodule\n"},

    {"module m;foo bar(.x((a^c)^(b^ ~c)));endmodule",
     "module m;\n"
     "  foo bar (.x((a ^ c) ^ (b ^ ~c)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a^c)^(b^~c)));endmodule",
     "module m;\n"
     "  foo bar (.x((a ^ c) ^ (b ^~ c)));\n"
     "endmodule\n"},
    {"module m;foo bar(.x((a^{c,d})^(b^^{c,d})));endmodule",
     "module m;\n"
     "  foo bar (\n"
     "      .x((a ^ {c, d}) ^ (b ^ ^{c, d}))\n"
     "  );\n"
     "endmodule\n"},

    {// module items mixed with preprocessor conditionals and comments
     "    module foo;\n"
     "// comment1\n"
     "  `ifdef SIM\n"
     "// comment2\n"
     " `elsif SYN\n"
     " // comment3\n"
     "       `else\n"
     "// comment4\n"
     " `endif\n"
     "// comment5\n"
     "  endmodule",
     "module foo;\n"
     "  // comment1\n"
     "`ifdef SIM\n"
     "  // comment2\n"
     "`elsif SYN\n"
     "  // comment3\n"
     "`else\n"
     "  // comment4\n"
     "`endif\n"
     "  // comment5\n"
     "endmodule\n"},
    {"  module bar;wire foo;reg bear;endmodule\n",
     "module bar;\n"
     "  wire foo;\n"
     "  reg  bear;\n"  // aligned
     "endmodule\n"},
    {" module bar;initial\nbegin a<=b . c ; end endmodule\n",
     "module bar;\n"
     "  initial begin\n"
     "    a <= b.c;\n"
     "  end\n"
     "endmodule\n"},
    {"module foo ();\nif (1) begin\n$finish(\n"
     "      1    ); $finish    ();\n  end\nendmodule",
     "module foo ();\n"
     "  if (1) begin\n"
     "    $finish(1);\n"
     "    $finish();\n"
     "  end\n"
     "endmodule\n"},
    {"  module bar;for(genvar i = 0 ; i<N ; ++ i  ) begin end endmodule\n",
     "module bar;\n"
     "  for (genvar i = 0; i < N; ++i) begin\n"
     "  end\n"
     "endmodule\n"},
    {"  module bar;for(genvar i = 0 ; i!=N ; i ++  ) begin "
     "foo f;end endmodule\n",
     "module bar;\n"
     "  for (genvar i = 0; i != N; i++) begin\n"
     "    foo f;\n"
     "  end\n"
     "endmodule\n"},
    {
        "module block_generate;\n"
        "`ASSERT(blah)\n"
        "generate endgenerate endmodule\n",
        "module block_generate;\n"
        "  `ASSERT(blah)\n"
        "  generate\n"
        "  endgenerate\n"
        "endmodule\n",
    },
    {
        "module conditional_generate;\n"
        "if(foo)  ; \t"  // null action
        "endmodule\n",
        "module conditional_generate;\n"
        "  if (foo);\n"
        "endmodule\n",
    },
    {
        "module conditional_generate;\n"
        "if(foo[a*b+c])  ; \t"  // null action
        "endmodule\n",
        "module conditional_generate;\n"
        "  if (foo[a*b+c]);\n"  // allow compact expressions inside []
        "endmodule\n",
    },
    {
        "module conditional_generate;\n"
        "if(foo)begin\n"
        "`ASSERT()\n"
        "`COVER()\n"
        " end\n"
        "endmodule\n",
        "module conditional_generate;\n"
        "  if (foo) begin\n"
        "    `ASSERT()\n"
        "    `COVER()\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module conditional_generate;\n"
        "`ASSERT()\n"
        "if(foo)begin\n"
        " end\n"
        "`COVER()\n"
        "endmodule\n",
        "module conditional_generate;\n"
        "  `ASSERT()\n"
        "  if (foo) begin\n"
        "  end\n"
        "  `COVER()\n"
        "endmodule\n",
    },
    {
        "module conditional_generate;\n"
        "if(foo)begin\n"
        "           // comment1\n"
        " // comment2\n"
        " end\n"
        "endmodule\n",
        "module conditional_generate;\n"
        "  if (foo) begin\n"
        "    // comment1\n"
        "    // comment2\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;"
        "for(genvar i=0; ;)\n; "   // null generate statement
        "for(genvar j=0 ;; )\n; "  // null generate statement
        "endmodule",
        "module m;\n"
        "  for (genvar i = 0;;);\n"
        "  for (genvar j = 0;;);\n"
        "endmodule\n",
    },
    {
        "module m ;"
        "for (genvar f = 0; f < N; f++) begin "
        "assign x = y; assign y = z;"
        "end endmodule",
        "module m;\n"
        "  for (genvar f = 0; f < N; f++) begin\n"
        "    assign x = y;\n"
        "    assign y = z;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        // standalone genvar statement
        "module m ;"
        "genvar f;"
        "for(f=0; f<N; f ++ )begin "
        "end endmodule",
        "module m;\n"
        "  genvar f;\n"
        "  for (f = 0; f < N; f++) begin\n"
        "  end\n"
        "endmodule\n",
    },
    {
        // multiple arguments to genvar statement
        "module m ;"
        "genvar f, g;"
        "for(f=0; f<N; f ++ )begin "
        "end for(g=N; g>0; g -- )begin "
        "end endmodule",
        "module m;\n"
        "  genvar f, g;\n"
        "  for (f = 0; f < N; f++) begin\n"
        "  end\n"
        "  for (g = N; g > 0; g--) begin\n"
        "  end\n"
        "endmodule\n",
    },
    {
        // multiple genvar statements
        "module m ;"
        "genvar f;"
        "genvar g;"
        "for(f=0; f<N; f ++ )begin "
        "end for(g=N; g>0; g -- )begin "
        "end endmodule",
        "module m;\n"
        "  genvar f;\n"
        "  genvar g;\n"
        "  for (f = 0; f < N; f++) begin\n"
        "  end\n"
        "  for (g = N; g > 0; g--) begin\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module event_control ;"
        "always@ ( posedge   clk )z<=y;"
        "endmodule\n",
        "module event_control;\n"
        "  always @(posedge clk) z <= y;\n"
        "endmodule\n",
    },
    {
        "module always_if ;"
        "always@ ( posedge   clk ) if (expr) z<=y;"
        "endmodule\n",
        "module always_if;\n"
        "  always @(posedge clk)\n"  // doesn't fit
        "    if (expr)\n"
        "      z <= y;\n"
        "endmodule\n",
    },
    {
        "module always_if ;"
        "always@*  if (expr) z<=y;"
        "endmodule\n",
        "module always_if;\n"
        "  always @* if (expr) z <= y;\n"  // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else ;"
        "always@*  if (expr) z<=y; else g<=0;"
        "endmodule\n",
        "module always_if_else;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"  // fits
        "    else g <= 0;\n"       // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else_if ;"
        "always@*  if (expr) z<=y; else if (w) g<=0;"
        "endmodule\n",
        "module always_if_else_if;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"    // fits
        "    else if (w) g <= 0;\n"  // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else_if_else ;"
        "always@*  if (expr) z<=y; else if (w) g<=0;else h<=1;"
        "endmodule\n",
        "module always_if_else_if_else;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"    // fits
        "    else if (w) g <= 0;\n"  // fits
        "    else h <= 1;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(b,  c)"
        "  for (;;)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(b, c) for (;;) s = y;\n"  // fits
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  for (i=0;i<k;++i)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    for (i = 0; i < k; ++i)\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  repeat (jj+kk)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    repeat (jj + kk)\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  foreach(jj[kk])\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    foreach (jj[kk])\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  while(jj[kk])\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    while (jj[kk])\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  do s=y;while(jj[kk]);\t"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    do\n"
        "      s = y;\n"
        "    while (jj[kk]);\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)  \n"
        "  case(jj)\tS:s = y;endcase\t"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    case (jj)\n"
        "      S: s = y;\n"
        "    endcase\n"
        "endmodule\n",
    },

    {
        "module always_if ;"
        "always@ ( posedge   clk ) if (expr) z<=y;"
        "endmodule\n",
        "module always_if;\n"
        "  always @(posedge clk)\n"  // doesn't fit
        "    if (expr)\n"
        "      z <= y;\n"
        "endmodule\n",
    },
    {
        "module always_if ;"
        "always@*  if (expr) z<=y;"
        "endmodule\n",
        "module always_if;\n"
        "  always @* if (expr) z <= y;\n"  // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else ;"
        "always@*  if (expr) z<=y; else g<=0;"
        "endmodule\n",
        "module always_if_else;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"  // fits
        "    else g <= 0;\n"       // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else_if ;"
        "always@*  if (expr) z<=y; else if (w) g<=0;"
        "endmodule\n",
        "module always_if_else_if;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"    // fits
        "    else if (w) g <= 0;\n"  // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else_if_else ;"
        "always@*  if (expr) z<=y; else if (w) g<=0;else h<=1;"
        "endmodule\n",
        "module always_if_else_if_else;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"    // fits
        "    else if (w) g <= 0;\n"  // fits
        "    else h <= 1;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(b,  c)"
        "  for (;;)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(b, c) for (;;) s = y;\n"  // fits
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  for (i=0;i<k;++i)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    for (i = 0; i < k; ++i)\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  repeat (jj+kk)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    repeat (jj + kk)\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  foreach(jj[kk])\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    foreach (jj[kk])\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  while(jj[kk])\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    while (jj[kk])\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  do s=y;while(jj[kk]);\t"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    do\n"
        "      s = y;\n"
        "    while (jj[kk]);\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)  \n"
        "  case(jj)\tS:s = y;endcase\t"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    case (jj)\n"
        "      S: s = y;\n"
        "    endcase\n"
        "endmodule\n",
    },

    {
        "module always_if ;"
        "always@ ( posedge   clk ) if (expr) z<=y;"
        "endmodule\n",
        "module always_if;\n"
        "  always @(posedge clk)\n"  // doesn't fit
        "    if (expr)\n"
        "      z <= y;\n"
        "endmodule\n",
    },
    {
        "module always_if ;"
        "always@*  if (expr) z<=y;"
        "endmodule\n",
        "module always_if;\n"
        "  always @* if (expr) z <= y;\n"  // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else ;"
        "always@*  if (expr) z<=y; else g<=0;"
        "endmodule\n",
        "module always_if_else;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"  // fits
        "    else g <= 0;\n"       // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else_if ;"
        "always@*  if (expr) z<=y; else if (w) g<=0;"
        "endmodule\n",
        "module always_if_else_if;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"    // fits
        "    else if (w) g <= 0;\n"  // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else_if_else ;"
        "always@*  if (expr) z<=y; else if (w) g<=0;else h<=1;"
        "endmodule\n",
        "module always_if_else_if_else;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"    // fits
        "    else if (w) g <= 0;\n"  // fits
        "    else h <= 1;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(b,  c)"
        "  for (;;)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(b, c) for (;;) s = y;\n"  // fits
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  for (i=0;i<k;++i)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    for (i = 0; i < k; ++i)\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  repeat (jj+kk)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    repeat (jj + kk)\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  foreach(jj[kk])\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    foreach (jj[kk])\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  while(jj[kk])\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    while (jj[kk])\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  do s=y;while(jj[kk]);\t"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    do\n"
        "      s = y;\n"
        "    while (jj[kk]);\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)  \n"
        "  case(jj)\tS:s = y;endcase\t"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    case (jj)\n"
        "      S: s = y;\n"
        "    endcase\n"
        "endmodule\n",
    },

    {
        "module always_if ;"
        "always@ ( posedge   clk ) if (expr) z<=y;"
        "endmodule\n",
        "module always_if;\n"
        "  always @(posedge clk)\n"  // doesn't fit
        "    if (expr)\n"
        "      z <= y;\n"
        "endmodule\n",
    },
    {
        "module always_if ;"
        "always@*  if (expr) z<=y;"
        "endmodule\n",
        "module always_if;\n"
        "  always @* if (expr) z <= y;\n"  // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else ;"
        "always@*  if (expr) z<=y; else g<=0;"
        "endmodule\n",
        "module always_if_else;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"  // fits
        "    else g <= 0;\n"       // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else_if ;"
        "always@*  if (expr) z<=y; else if (w) g<=0;"
        "endmodule\n",
        "module always_if_else_if;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"    // fits
        "    else if (w) g <= 0;\n"  // fits
        "endmodule\n",
    },
    {
        "module \talways_if_else_if_else ;"
        "always@*  if (expr) z<=y; else if (w) g<=0;else h<=1;"
        "endmodule\n",
        "module always_if_else_if_else;\n"
        "  always @*\n"
        "    if (expr) z <= y;\n"    // fits
        "    else if (w) g <= 0;\n"  // fits
        "    else h <= 1;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(b,  c)"
        "  for (;;)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(b, c) for (;;) s = y;\n"  // fits
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  for (i=0;i<k;++i)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    for (i = 0; i < k; ++i)\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  repeat (jj+kk)\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    repeat (jj + kk)\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  foreach(jj[kk])\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    foreach (jj[kk])\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  while(jj[kk])\ts = y;"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    while (jj[kk])\n"
        "      s = y;\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)"
        "  do s=y;while(jj[kk]);\t"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    do\n"
        "      s = y;\n"
        "    while (jj[kk]);\n"
        "endmodule\n",
    },
    {
        "module m;\n"
        "always @(posedge clk)  \n"
        "  case(jj)\tS:s = y;endcase\t"
        "endmodule",
        "module m;\n"
        "  always @(posedge clk)\n"
        "    case (jj)\n"
        "      S: s = y;\n"
        "    endcase\n"
        "endmodule\n",
    },

    {
        // begin/end with labels
        "module m ;initial  begin:yyy\tend:yyy endmodule",
        "module m;\n"
        "  initial begin : yyy\n"
        "  end : yyy\n"
        "endmodule\n",
    },
    {
        // conditional generate begin/end with labels
        "module m ;if\n( 1)  begin:yyy\tend:yyy endmodule",
        "module m;\n"
        "  if (1) begin : yyy\n"
        "  end : yyy\n"
        "endmodule\n",
    },
    {
        // begin/end with labels, nested
        "module m ;initial  begin:yyy if(1)begin:zzz "
        "end:zzz\tend:yyy endmodule",
        "module m;\n"
        "  initial begin : yyy\n"
        "    if (1) begin : zzz\n"
        "    end : zzz\n"
        "  end : yyy\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin #  1 x<=y ;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    #1 x <= y;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin x<=y ;  y<=z;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    x <= y;\n"
        "    y <= z;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin # 10 x<=y ;  # 20  y<=z;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    #10 x <= y;\n"
        "    #20 y <= z;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        // prefix increment/decrement as statement after a ')'
        "module m ;function automatic void f;"
        "if(a==8'ha0)++result; if(b==8'ha0)--result;"
        "i++; j--; c[i]++;"
        "endfunction endmodule",
        "module m;\n"
        "  function automatic void f;\n"
        "    if (a == 8'ha0) ++result;\n"
        "    if (b == 8'ha0) --result;\n"
        "    i++;\n"
        "    j--;\n"
        "    c[i]++;\n"
        "  endfunction\n"
        "endmodule\n",
    },
    {
        "module t;initial #2 ->e1; initial #3 ->>e1[3]; "
        "initial begin ->a; ->b; ->>c; ->>d; end endmodule",
        "module t;\n"
        "  initial #2 ->e1;\n"
        "  initial #3 ->>e1[3];\n"
        "  initial begin\n"
        "    ->a;\n"
        "    ->b;\n"
        "    ->>c;\n"
        "    ->>d;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        // qualified variables
        "module m ;initial  begin automatic int a; "
        " static byte s=0;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    automatic int a;\n"
        "    static byte   s = 0;\n"  // aligned
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin automatic int a,b; "
        " static byte s,t;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    automatic int a, b;\n"
        "    static byte s, t;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin   static byte a=1,b=0;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    static byte a = 1, b = 0;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin   const int a=0;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    const int a = 0;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin automatic   const int a=0;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    automatic const int a = 0;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin const  var automatic  int a=0;end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    const var automatic int a = 0;\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin static byte s  ={<<{a}};end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    static byte s = {<<{a}};\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m ;initial  begin static int s  ={>>4{a}};end endmodule",
        "module m;\n"
        "  initial begin\n"
        "    static int s = {>>4{a}};\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m; final  assert   (expr ) ;endmodule",
        "module m;\n"
        "  final assert (expr);\n"
        "endmodule\n",
    },
    {
        "module m; final  begin\tassert   (expr ) ;end  endmodule",
        "module m;\n"
        "  final begin\n"
        "    assert (expr);\n"
        "  end\n"
        "endmodule\n",
    },
    {
        "module m; final  assume   (expr ) ;endmodule",
        "module m;\n"
        "  final assume (expr);\n"
        "endmodule\n",
    },
    {
        "module m; final  cover   (expr ) ;endmodule",
        "module m;\n"
        "  final cover (expr);\n"
        "endmodule\n",
    },
    {
        // two consecutive clocking declarations in modules
        " module mcd ; "
        "clocking   cb @( posedge clk);\t\tendclocking "
        "clocking cb2   @ (posedge  clk\n); endclocking endmodule",
        "module mcd;\n"
        "  clocking cb @(posedge clk);\n"
        "  endclocking\n"
        "  clocking cb2 @(posedge clk);\n"
        "  endclocking\n"
        "endmodule\n",
    },
    {
        // two consecutive clocking declarations in modules, with end labels
        " module mcd ; "
        "clocking   cb @( posedge clk);\t\tendclocking:  cb "
        "clocking cb2   @ (posedge  clk\n); endclocking   :cb2 endmodule",
        "module mcd;\n"
        "  clocking cb @(posedge clk);\n"
        "  endclocking : cb\n"
        "  clocking cb2 @(posedge clk);\n"
        "  endclocking : cb2\n"
        "endmodule\n",
    },
    {
        // clocking declarations with ports in modules
        " module mcd ; "
        "clocking cb   @ (posedge  clk\n); input a; output b; endclocking "
        "endmodule",
        "module mcd;\n"
        "  clocking cb @(posedge clk);\n"
        "    input a;\n"
        "    output b;\n"
        "  endclocking\n"
        "endmodule\n",
    },
    {
        // DPI import declarations in modules
        "module mdi;"
        "import   \"DPI-C\" function  int add(\n) ;"
        "import \"DPI-C\"\t\tfunction int\nsleep( input int secs );"
        "import \"DPI-C\"\t\tfunction int\nwake( input int secs, output bit "
        "[2:0] z);"
        "endmodule",
        "module mdi;\n"
        "  import \"DPI-C\" function int add();\n"
        "  import \"DPI-C\" function int sleep(\n"
        "    input int secs\n"
        "  );\n"
        "  import \"DPI-C\" function int wake(\n"
        "    input  int       secs,\n"
        "    output bit [2:0] z\n"
        "  );\n"
        "endmodule\n",
    },
    {
        // DPI export declarations in modules
        "module m;"
        "export \"DPI-C\" function get;"
        "export \"DPI-C\" function mhpmcounter_get;\n"
        "export \"DPI-C\"\t\tfunction int\nwake( input int secs, output bit "
        "[2:0] z);"
        "endmodule",
        "module m;\n"
        "  export \"DPI-C\" function get;\n"
        "  export \"DPI-C\"\n"
        "      function mhpmcounter_get;\n"  // doesn't fit in 40-col
        "  export \"DPI-C\" function int wake(\n"
        "    input  int       secs,\n"
        "    output bit [2:0] z\n"
        "  );\n"
        "endmodule\n",
    },
    {// Two consecutive EOL comments in kDPIImportItem
     "import \"DPI-C\" context function void foo(\n"
     "  input bit first,\n"
     "  // c3\n"
     "  // c3+\n"
     "  input bit second\n"
     ");\n",
     "import \"DPI-C\" context\n"
     "    function void foo(\n"
     "  input bit first,\n"
     "  // c3\n"
     "  // c3+\n"
     "  input bit second\n"
     ");\n"},
    {"export \"\" t;\n", "export \"\" t;\n"},
    {"import \"DPI-C\" context function void func(input bit impl_i,"
     "input bit op_i,"
     "input bit [5:0] mode_i,"
     "input bit [3:0][31:0] iv_i,"
     "input bit [2:0] key_len_i,"
     "input bit [7:0][31:0] key_i,"
     "input bit [7:0] data_i[],"
     "output bit [7:0] data_o[]);",
     "import \"DPI-C\" context\n"
     "    function void func(\n"
     "  input  bit             impl_i,\n"
     "  input  bit             op_i,\n"
     "  input  bit [5:0]       mode_i,\n"
     "  input  bit [3:0][31:0] iv_i,\n"
     "  input  bit [2:0]       key_len_i,\n"
     "  input  bit [7:0][31:0] key_i,\n"
     "  input  bit [7:0]       data_i   [],\n"
     "  output bit [7:0]       data_o   []\n"
     ");\n"},
    {// module with system task call w or w/o parentheses
     "module m; initial begin #10 $display(\"foo\"); $display(\"bar\");"
     "end endmodule",
     "module m;\n"
     "  initial begin\n"
     "    #10 $display(\"foo\");\n"
     "    $display(\"bar\");\n"
     "  end\n"
     "endmodule\n"},
    {// module with system task call
     "module m; initial begin #10 $display; $display;"
     "end endmodule",
     "module m;\n"
     "  initial begin\n"
     "    #10 $display;\n"
     "    $display;\n"
     "  end\n"
     "endmodule\n"},

};

TEST(FormatterEndToEndTest, TabIndentationAndWrappedLines) {
  constexpr std::string_view expected =
      "module m;\n"
      "\tinitial begin\n"
      "\t\tf(long_arg,\n"
      "\t\t  next_arg,\n"
      "\t\t  third_arg,\n"
      "\t\t  fourth_arg);\n"
      "\tend\n"
      "endmodule\n";
  constexpr FormatterTestCase cases[] = {
      {"module m;\ninitial begin\n"
       "f(long_arg, next_arg, third_arg, fourth_arg);\nend\nendmodule\n",
       expected},
      {expected, expected},
      {"module m;\n    assign a = b; // note\n"
       "                  // continuation\nendmodule\n",
       "module m;\n\tassign a = b;  // note\n"
       "\t\t\t\t   // continuation\nendmodule\n"},
      {"module m;\n// verilog_format: off\n    assign x   =  y;\n"
       "// verilog_format: on\nendmodule\n",
       "module m;\n\t// verilog_format: off\n    assign x   =  y;\n"
       "// verilog_format: on\nendmodule\n"}};
  FormatStyle style;
  style.use_tabs = true;
  style.indentation_spaces = 4;
  style.wrap_spaces = 6;
  style.column_limit = 28;
  RunFormatterTestCases(style, cases);
}

TEST(FormatterEndToEndTest, ModuleFormatterTestCases) {
  RunFormatterTestCases40(kModuleFormatterTestCases);
}

static FormatStyle InstanceLayoutStyle() {
  FormatStyle style;
  style.column_limit = 200;
  style.indentation_spaces = 4;
  style.wrap_spaces = 8;
  style.instance_layout = true;
  style.alignment_column_mode = AlignmentColumnMode::kTabStop;
  style.named_parameter_alignment = FormatStyle::AlignmentPolicy::kAlign;
  style.named_port_alignment = FormatStyle::AlignmentPolicy::kAlign;
  return style;
}

TEST(FormatterEndToEndTest, InstanceLayout) {
  static constexpr FormatterTestCase kCases[] = {
      {"module m;\n"
       "leaf #(.W(8)) u0(.a(a),.y(y));\n"
       "leaf #(8) u1(a,z);\n"
       "leaf u2(.a(a));\n"
       "leaf u3(.a(a),.y(y));\n"
       "endmodule\n",
       "module m;\n"
       "    leaf #(\n"
       "            .W  (8))\n"
       "        u0 (\n"
       "            .a  (a),\n"
       "            .y  (y));\n"
       "    leaf #(8)\n"
       "        u1 (\n"
       "            a,\n"
       "            z);\n"
       "    leaf u2 (\n"
       "            .a  (a));\n"
       "    leaf u3 (\n"
       "            .a  (a),\n"
       "            .y  (y));\n"
       "endmodule\n"},
      {"module m;\n"
       "rv32i_rom #(.BASE_ADDR(ROM_BASE), .ADDR_BITS(ROM_ADDR_BITS), "
       ".INIT_FILE(ROM_INIT_FILE)) rom(.clk(clk), .reset(reset), "
       ".imem(imem));\n"
       "endmodule\n",
       "module m;\n"
       "    rv32i_rom #(\n"
       "            .BASE_ADDR  (ROM_BASE),\n"
       "            .ADDR_BITS  (ROM_ADDR_BITS),\n"
       "            .INIT_FILE  (ROM_INIT_FILE))\n"
       "        rom (\n"
       "            .clk    (clk),\n"
       "            .reset  (reset),\n"
       "            .imem   (imem));\n"
       "endmodule\n"},
      {"module m;\n"
       "leaf #(8,16,f(a,b)) u(.a(f(a,b)),.b({c,d}));\n"
       "leaf u0(.a(a)),u1(.b(b));\n"
       "leaf #(.W(8)) u2(.a(a)),u3(.b(b));\n"
       "leaf u4(.a(),.b,.*);\n"
       "leaf u5();\n"
       "leaf #() u6();\n"
       "endmodule\n",
       "module m;\n"
       "    leaf #(\n"
       "            8,\n"
       "            16,\n"
       "            f(a, b))\n"
       "        u (\n"
       "            .a  (f(a, b)),\n"
       "            .b  ({c, d}));\n"
       "    leaf\n"
       "        u0 (\n"
       "            .a  (a)),\n"
       "        u1 (\n"
       "            .b  (b));\n"
       "    leaf #(\n"
       "            .W  (8))\n"
       "        u2 (\n"
       "            .a  (a)),\n"
       "        u3 (\n"
       "            .b  (b));\n"
       "    leaf u4 (\n"
       "            .a  (),\n"
       "            .b,\n"
       "            .*);\n"
       "    leaf u5 ();\n"
       "    leaf #()\n"
       "        u6 ();\n"
       "endmodule\n"},
      {"module m;\n"
       "leaf #(.W(8) // p\n) u0(.a(a) // port\n);\n"
       "leaf #(.W(8),\n`ifdef FOO\n.X(9)\n`endif\n) u1(.a(a),\n"
       "`ifdef FOO\n.b(b)\n`endif\n);\n"
       "// verilog_format: off\n"
       "leaf   #(.W(8)) u2( .a(a));\n"
       "// verilog_format: on\n"
       "endmodule\n",
       "module m;\n"
       "    leaf #(\n"
       "            .W  (8)  // p\n"
       "    )\n"
       "        u0 (\n"
       "            .a  (a)  // port\n"
       "        );\n"
       "    leaf #(\n"
       "            .W  (8),\n"
       "`ifdef FOO\n"
       "            .X  (9)\n"
       "`endif\n"
       "    )\n"
       "        u1 (\n"
       "            .a  (a),\n"
       "`ifdef FOO\n"
       "            .b  (b)\n"
       "`endif\n"
       "        );\n"
       "    // verilog_format: off\n"
       "leaf   #(.W(8)) u2( .a(a));\n"
       "// verilog_format: on\n"
       "endmodule\n"},
  };
  const FormatStyle style = InstanceLayoutStyle();
  RunFormatterTestCases(style, kCases);
  for (const auto &test : kCases) {
    const FormatterTestCase repeat[] = {{test.expected, test.expected}};
    RunFormatterTestCases(style, repeat);
  }
}

TEST(FormatterEndToEndTest, InstanceLayoutBreakCombinations) {
  constexpr std::string_view input =
      "module m;\nleaf #(.W(8),.Long(16)) u(.a(a),.y(y));\nendmodule\n";
  for (bool parameter_close : {false, true}) {
    for (bool same_line : {false, true}) {
      for (bool port_close : {false, true}) {
        SCOPED_TRACE(::testing::Message() << parameter_close << ' ' << same_line
                                          << ' ' << port_close);
        FormatStyle style = InstanceLayoutStyle();
        style.instance_parameter_close_on_new_line = parameter_close;
        style.instance_on_parameter_close_line = same_line;
        style.instance_port_close_on_new_line = port_close;
        std::string expected =
            "module m;\n"
            "    leaf #(\n"
            "            .W      (8),\n"
            "            .Long   (16)";
        expected += parameter_close ? "\n    )" : ")";
        expected += same_line ? " u (\n" : "\n        u (\n";
        expected += "            .a  (a),\n            .y  (y)";
        if (port_close) {
          const int opening_indent = same_line ? (parameter_close ? 4 : 12) : 8;
          expected += '\n';
          expected.append(opening_indent, ' ');
        }
        expected += ");\nendmodule\n";
        const FormatterTestCase cases[] = {{input, expected},
                                           {expected, expected}};
        RunFormatterTestCases(style, cases);
      }
    }
  }
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardPorts) {
  constexpr std::string_view input =
      "module m;\n"
      "rv32i_soc dut(.*);\n"
      "leaf #(8) p(.*);\n"
      "leaf first(.*),second(.*);\n"
      "endmodule\n";
  constexpr std::string_view compact =
      "module m;\n"
      "    rv32i_soc dut (.*);\n"
      "    leaf #(8)\n"
      "        p (.*);\n"
      "    leaf\n"
      "        first (.*),\n"
      "        second (.*);\n"
      "endmodule\n";
  FormatStyle style = InstanceLayoutStyle();
  const FormatterTestCase expanded[] = {
      {input,
       "module m;\n"
       "    rv32i_soc dut (\n"
       "            .*);\n"
       "    leaf #(8)\n"
       "        p (\n"
       "            .*);\n"
       "    leaf\n"
       "        first (\n"
       "            .*),\n"
       "        second (\n"
       "            .*);\n"
       "endmodule\n"},
  };
  RunFormatterTestCases(style, expanded);
  style.instance_compact_wildcard_ports = true;
  for (bool port_close : {false, true}) {
    style.instance_port_close_on_new_line = port_close;
    const FormatterTestCase cases[] = {
        {input, compact}, {expanded[0].expected, compact}, {compact, compact}};
    RunFormatterTestCases(style, cases);
  }
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardParameterLayout) {
  constexpr std::string_view input =
      "module m;\nleaf #(.W(8)) u(.*);\nendmodule\n";
  for (bool parameter_close : {false, true}) {
    for (bool same_line : {false, true}) {
      for (bool port_close : {false, true}) {
        FormatStyle style = InstanceLayoutStyle();
        style.instance_compact_wildcard_ports = true;
        style.instance_parameter_close_on_new_line = parameter_close;
        style.instance_on_parameter_close_line = same_line;
        style.instance_port_close_on_new_line = port_close;
        std::string expected = "module m;\n    leaf #(\n            .W  (8)";
        expected += parameter_close ? "\n    )" : ")";
        expected += same_line ? " u (.*);\n" : "\n        u (.*);\n";
        expected += "endmodule\n";
        const FormatterTestCase cases[] = {{input, expected},
                                           {expected, expected}};
        RunFormatterTestCases(style, cases);
      }
    }
  }
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardMixedInstances) {
  FormatStyle style = InstanceLayoutStyle();
  style.instance_compact_wildcard_ports = true;
  constexpr std::string_view input =
      "module m;\nleaf #(.W(8)) a(.*),b(.a(a)),c(.*);\nendmodule\n";
  constexpr std::string_view expected =
      "module m;\n"
      "    leaf #(\n"
      "            .W  (8))\n"
      "        a (.*),\n"
      "        b (\n"
      "            .a  (a)),\n"
      "        c (.*);\n"
      "endmodule\n";
  const FormatterTestCase cases[] = {{input, expected}, {expected, expected}};
  RunFormatterTestCases(style, cases);
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardOtherPorts) {
  constexpr std::string_view input =
      "module m(input logic a, output logic b);\n"
      "leaf named(.a(a));\n"
      "leaf implicit_named(.a);\n"
      "leaf positional(a);\n"
      "leaf mixed(.a(a),.*);\n"
      "leaf empty();\n"
      "endmodule\n";
  for (bool port_close : {false, true}) {
    FormatStyle style = InstanceLayoutStyle();
    style.instance_port_close_on_new_line = port_close;
    std::ostringstream expanded;
    ASSERT_OK(FormatVerilog(input, "<filename>", style, expanded));
    const std::string expected = expanded.str();
    style.instance_compact_wildcard_ports = true;
    const FormatterTestCase cases[] = {{input, expected}, {expected, expected}};
    RunFormatterTestCases(style, cases);
  }
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardColumnLimit) {
  constexpr std::string_view input =
      "module m;\nleaf long_name(.*);\nendmodule\n";
  FormatStyle style = InstanceLayoutStyle();
  style.instance_compact_wildcard_ports = true;
  style.column_limit = 24;
  constexpr std::string_view compact =
      "module m;\n    leaf long_name (.*);\nendmodule\n";
  const FormatterTestCase fits[] = {{input, compact}, {compact, compact}};
  RunFormatterTestCases(style, fits);
  style.column_limit = 23;
  for (bool port_close : {false, true}) {
    style.instance_port_close_on_new_line = port_close;
    const std::string expected =
        port_close
            ? "module m;\n    leaf long_name (\n            .*\n    "
              ");\nendmodule\n"
            : "module m;\n    leaf long_name (\n            .*);\nendmodule\n";
    const FormatterTestCase cases[] = {{input, expected}, {expected, expected}};
    RunFormatterTestCases(style, cases);
  }
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardCommentsAndDirectives) {
  constexpr std::string_view input =
      "module m;\n"
      "leaf c0(// opening\n.*);\n"
      "leaf c1(.* // trailing\n);\n"
      "leaf c2(\n/* standalone */\n.*);\n"
      "leaf c3(.* /* multiline\ncomment */);\n"
      "leaf conditional(\n`ifdef ENABLE\n.*\n`endif\n);\n"
      "// verilog_format: off\n"
      "leaf   disabled (\n .* );\n"
      "// verilog_format: on\n"
      "endmodule\n";
  for (bool port_close : {false, true}) {
    FormatStyle style = InstanceLayoutStyle();
    style.instance_port_close_on_new_line = port_close;
    std::ostringstream expanded;
    ASSERT_OK(FormatVerilog(input, "<filename>", style, expanded));
    const std::string expected = expanded.str();
    style.instance_compact_wildcard_ports = true;
    const FormatterTestCase cases[] = {{input, expected}, {expected, expected}};
    RunFormatterTestCases(style, cases);
  }
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardInlineComments) {
  FormatStyle style = InstanceLayoutStyle();
  style.instance_compact_wildcard_ports = true;
  style.instance_port_close_on_new_line = true;
  constexpr std::string_view input =
      "module m;\n"
      "leaf a(/* before */ .*);\n"
      "leaf b(.* /* after */);\n"
      "endmodule\n";
  constexpr std::string_view expected =
      "module m;\n"
      "    leaf a (  /* before */ .*);\n"
      "    leaf b (.*  /* after */);\n"
      "endmodule\n";
  const FormatterTestCase cases[] = {{input, expected}, {expected, expected}};
  RunFormatterTestCases(style, cases);
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardPartialFormatting) {
  FormatStyle style = InstanceLayoutStyle();
  style.instance_compact_wildcard_ports = true;
  constexpr std::string_view input = "module m;\nleaf a (\n  .*);\nendmodule\n";
  for (const verible::LineNumberSet &lines :
       {verible::LineNumberSet{{2, 3}}, verible::LineNumberSet{{3, 4}}}) {
    std::ostringstream expanded;
    style.instance_compact_wildcard_ports = false;
    ASSERT_OK(FormatVerilog(input, "<filename>", style, expanded, lines));
    style.instance_compact_wildcard_ports = true;
    std::ostringstream actual;
    ASSERT_OK(FormatVerilog(input, "<filename>", style, actual, lines));
    EXPECT_EQ(actual.str(), expanded.str());
  }
}

TEST(FormatterEndToEndTest, InstanceCompactWildcardLayoutDisabled) {
  FormatStyle style;
  style.instance_compact_wildcard_ports = true;
  const FormatterTestCase cases[] = {
      {"module m;\nleaf u (\n.*);\nendmodule\n",
       "module m;\n  leaf u (.*);\nendmodule\n"},
  };
  RunFormatterTestCases(style, cases);
}

TEST(FormatterEndToEndTest, InstanceLayoutIndentation) {
  FormatStyle style = InstanceLayoutStyle();
  style.indentation_spaces = 3;
  style.instance_module_indent = 1;
  style.instance_name_indent = 3;
  style.instance_parameter_indent = 1;
  style.instance_port_indent = 2;
  style.instance_parameter_close_on_new_line = true;
  style.instance_port_close_on_new_line = true;
  style.alignment_column_mode = AlignmentColumnMode::kExactColumn;
  style.named_connection_minimum_gap = 1;
  static constexpr FormatterTestCase kCases[] = {
      {"module m;\nleaf #(.W(8),.Long(16)) u(.a(a),.y(y));\nendmodule\n",
       "module m;\n"
       "      leaf #(\n"
       "         .W    (8),\n"
       "         .Long (16)\n"
       "      )\n"
       "               u (\n"
       "            .a (a),\n"
       "            .y (y)\n"
       "               );\n"
       "endmodule\n"},
      {"module m;\nleaf #() u();\nendmodule\n",
       "module m;\n"
       "      leaf #()\n"
       "               u ();\n"
       "endmodule\n"},
  };
  RunFormatterTestCases(style, kCases);
  for (const auto &test : kCases) {
    const FormatterTestCase repeat[] = {{test.expected, test.expected}};
    RunFormatterTestCases(style, repeat);
  }
}

TEST(FormatterEndToEndTest, InstanceLayoutSinglePositionalParameterClose) {
  FormatStyle style = InstanceLayoutStyle();
  style.instance_parameter_close_on_new_line = true;
  style.instance_port_close_on_new_line = true;
  static constexpr FormatterTestCase kCases[] = {
      {"module m;\nleaf #(8) u0(a);\nleaf #(f(a,b)) u1(a);\nendmodule\n",
       "module m;\n"
       "    leaf #(8\n"
       "    )\n"
       "        u0 (\n"
       "            a\n"
       "        );\n"
       "    leaf #(f(a, b)\n"
       "    )\n"
       "        u1 (\n"
       "            a\n"
       "        );\n"
       "endmodule\n"},
  };
  RunFormatterTestCases(style, kCases);
  const FormatterTestCase repeat[] = {{kCases[0].expected, kCases[0].expected}};
  RunFormatterTestCases(style, repeat);
}

TEST(FormatterEndToEndTest, InstanceLayoutEscapedIdentifiers) {
  FormatStyle style = InstanceLayoutStyle();
  style.alignment_column_mode = AlignmentColumnMode::kExactColumn;
  style.named_connection_minimum_gap = 0;
  static constexpr FormatterTestCase kCases[] = {
      {"module m;\nleaf #(.\\W (8)) u(.\\port (a));\nendmodule\n",
       "module m;\n"
       "    leaf #(\n"
       "            .\\W (8))\n"
       "        u (\n"
       "            .\\port (a));\n"
       "endmodule\n"},
  };
  RunFormatterTestCases(style, kCases);
}

TEST(FormatterEndToEndTest, InstanceLayoutColumnLimit) {
  FormatStyle style = InstanceLayoutStyle();
  style.column_limit = 24;
  static constexpr FormatterTestCase kCases[] = {
      // Tab-stop padding would exceed the limit once the attached ');' is
      // included. Fall back to minimum spacing for the whole list.
      {"module m;\nleaf u(.abc(a),.a(b));\nendmodule\n",
       "module m;\n"
       "    leaf u (\n"
       "            .abc(a),\n"
       "            .a(b));\n"
       "endmodule\n"},
  };
  RunFormatterTestCases(style, kCases);
  const FormatterTestCase repeat[] = {{kCases[0].expected, kCases[0].expected}};
  RunFormatterTestCases(style, repeat);
}

TEST(FormatterEndToEndTest, InstanceLayoutDisabled) {
  FormatStyle style;
  style.column_limit = 200;
  style.instance_module_indent = 3;
  style.instance_name_indent = 4;
  style.instance_parameter_close_on_new_line = true;
  style.instance_port_close_on_new_line = true;
  static constexpr FormatterTestCase kCases[] = {
      {"module m;\nleaf #(.W(8)) u0(.a(a));\nendmodule\n",
       "module m;\n  leaf #(.W(8)) u0 (.a(a));\nendmodule\n"},
  };
  RunFormatterTestCases(style, kCases);
}

TEST(FormatterEndToEndTest, NamedBlockColonSpacing) {
  static constexpr char kSpaced[] =
      "module m;\n"
      "  if (1) begin : gen\n"
      "  end : gen\n"
      "  initial begin : outer\n"
      "    if (1) begin : inner\n"
      "    end : inner\n"
      "    case (sel)\n"
      "      0: begin : case_body\n"
      "        y = sel ? a : b;\n"
      "      end : case_body\n"
      "    endcase\n"
      "    prefix : begin\n"
      "      y = x[1:0];\n"
      "    end\n"
      "    fork : one\n"
      "      a = 1;\n"
      "    join : one\n"
      "    fork : two\n"
      "      a = 2;\n"
      "    join_any : two\n"
      "    fork : three\n"
      "      a = 3;\n"
      "    join_none : three\n"
      "  end : outer\n"
      "endmodule : m\n";
  static constexpr char kCompact[] =
      "module m;\n"
      "  if (1) begin: gen\n"
      "  end: gen\n"
      "  initial begin: outer\n"
      "    if (1) begin: inner\n"
      "    end: inner\n"
      "    case (sel)\n"
      "      0: begin: case_body\n"
      "        y = sel ? a : b;\n"
      "      end: case_body\n"
      "    endcase\n"
      "    prefix : begin\n"
      "      y = x[1:0];\n"
      "    end\n"
      "    fork: one\n"
      "      a = 1;\n"
      "    join: one\n"
      "    fork: two\n"
      "      a = 2;\n"
      "    join_any: two\n"
      "    fork: three\n"
      "      a = 3;\n"
      "    join_none: three\n"
      "  end: outer\n"
      "endmodule: m\n";
  const FormatterTestCase spaced[] = {{kCompact, kSpaced}, {kSpaced, kSpaced}};
  const FormatterTestCase compact[] = {{kSpaced, kCompact},
                                       {kCompact, kCompact}};
  FormatStyle style;
  RunFormatterTestCases(style, spaced);
  style.space_before_named_block_colon = false;
  RunFormatterTestCases(style, compact);
}

TEST(FormatterEndToEndTest, DeclarationEndLabelColonSpacing) {
  static constexpr char kSpaced[] =
      "package p;\n"
      "  class c;\n"
      "    function new();\n"
      "    endfunction : new\n"
      "    function void f();\n"
      "    endfunction : f\n"
      "    task t;\n"
      "    endtask : t\n"
      "  endclass : c\n"
      "endpackage : p\n"
      "interface i;\n"
      "endinterface : i\n"
      "program pr;\n"
      "endprogram : pr\n";
  static constexpr char kCompact[] =
      "package p;\n"
      "  class c;\n"
      "    function new();\n"
      "    endfunction: new\n"
      "    function void f();\n"
      "    endfunction: f\n"
      "    task t;\n"
      "    endtask: t\n"
      "  endclass: c\n"
      "endpackage: p\n"
      "interface i;\n"
      "endinterface: i\n"
      "program pr;\n"
      "endprogram: pr\n";
  const FormatterTestCase spaced[] = {{kCompact, kSpaced}, {kSpaced, kSpaced}};
  const FormatterTestCase compact[] = {{kSpaced, kCompact},
                                       {kCompact, kCompact}};
  FormatStyle style;
  RunFormatterTestCases(style, spaced);
  style.space_before_named_block_colon = false;
  RunFormatterTestCases(style, compact);
}

TEST(FormatterEndToEndTest, NamedBlockColonSpacingWithComments) {
  const FormatterTestCase cases[] = {{
      "module m;\n"
      "initial begin /* block */ : outer\n"
      "begin : \\escaped.label\n"
      "end : \\escaped.label\n"
      "// verilog_format: off\n"
      "begin   : untouched\n"
      "end:untouched\n"
      "// verilog_format: on\n"
      "end : outer\n"
      "endmodule\n",
      "module m;\n"
      "  initial begin  /* block */ : outer\n"
      "    begin: \\escaped.label\n"
      "    end: \\escaped.label\n"
      "    // verilog_format: off\n"
      "begin   : untouched\n"
      "end:untouched\n"
      "// verilog_format: on\n"
      "  end: outer\n"
      "endmodule\n",
  }};
  FormatStyle style;
  style.space_before_named_block_colon = false;
  RunFormatterTestCases(style, cases);
}

TEST(FormatterEndToEndTest, AlignedPortsPreserveEscapedNameTerminators) {
  static constexpr FormatterTestCase cases[] = {
      {R"sv(module m(input wire \a.b  , output wire q); endmodule
)sv",
       R"sv(module m (
    input  wire \a.b ,
    output wire q
);
endmodule
)sv"},
      {R"sv(module m(input wire a, input wire \b.c  , input wire longer); endmodule
)sv",
       R"sv(module m (
    input wire a,
    input wire \b.c ,
    input wire longer
);
endmodule
)sv"},
  };
  FormatStyle style;
  RunFormatterTestCases(style, cases);
}

TEST(FormatterEndToEndTest, TernaryInsideSubscriptExpression_issue2597) {
  static constexpr FormatterTestCase kTestCases[] = {
      // Outside subscript
      {"module foo ();\n"
       "assign a = b > 1'h0 ? 1'h0 : c;\n"
       "endmodule\n",

       "module foo ();\n"
       "  assign a = b > 1'h0 ? 1'h0 : c;\n"
       "endmodule\n"},

      // Inside subscript.
      {"module foo ();\n"
       "assign a = some_array[b > 1'h0 ? 1'h0 : c];\n"
       "endmodule\n",

       "module foo ();\n"
       "  assign a = some_array[b > 1'h0 ? 1'h0 : c];\n"
       "endmodule\n"},
  };

  FormatStyle style;
  style.indentation_spaces = 2;
  for (const auto &test_case : kTestCases) {
    VLOG(1) << "code-to-format:\n" << test_case.input << "<EOF>";
    std::ostringstream stream;
    const auto status =
        FormatVerilog(test_case.input, "<filename>", style, stream);
    // Require these test cases to be valid.
    EXPECT_OK(status) << status.message();
    EXPECT_EQ(stream.str(), test_case.expected) << "code:\n" << test_case.input;
  }
}

TEST(FormatterEndToEndTest, EscapedNamesAndContinuedMacroInModule) {
  // FormatVerilog reparses the result, verifies lexical equivalence and
  // checks convergence. The exact layout also pins the directive boundaries.
  static constexpr FormatterTestCase cases[] = {
      {R"sv(  `timescale 1ns/1ps
`default_nettype none
`define   SUM(a,b) (a+ \
      b)
(* keep_hierarchy = "yes" *) module  \my.mod   (output wire q, input wire \a.b  );
  `ifdef ENABLE
     (* keep = 1 *) wire \sum$1   ;
assign \sum$1   = `SUM(\a.b  , 1);
assign q=\sum$1   ;
  `else
assign q=\a.b ;
  `endif
endmodule
`undef SUM
`default_nettype wire
)sv",
       R"sv(`timescale 1ns / 1ps
`default_nettype none
`define SUM(a, b) (a+ \
      b)
(* keep_hierarchy = "yes" *) module \my.mod (
    output wire q,
    input  wire \a.b
);
`ifdef ENABLE
  (* keep = 1 *) wire \sum$1 ;
  assign \sum$1 = `SUM(\a.b , 1);
  assign q      = \sum$1 ;
`else
  assign q = \a.b ;
`endif
endmodule
`undef SUM
`default_nettype wire
)sv"},
  };
  FormatStyle style;
  style.space_before_declaration_paren = false;
  RunFormatterTestCases(style, cases);
}

TEST(FormatterEndToEndTest, ParenthesisSpacingOptions) {
  const struct {
    bool FormatStyle::*option;
    std::string_view legacy;
    std::string_view alternate;
  } cases[] = {
      {&FormatStyle::space_before_control_paren,
       R"sv(module m;
  initial begin
    if (a) b = max(a, b);
    if  /* comment */ (a) b = int'(a);
    for (int i = 0; i < 3; i++) b++;
    foreach (arr[i]) b++;
    repeat (3) b++;
    while (a) b++;
    do b++; while (a);
    wait (a) b++;
    case (a)
      default: b++;
    endcase
    casex (a)
      default: b++;
    endcase
    casez (a)
      default: b++;
    endcase
    @(posedge clk iff (a)) b++;
    `FOO(a);
  end
  if (P) begin : g
    for (genvar i = 0; i < 3; i++) begin : h
      leaf u ();
    end
  end
endmodule
class c;
  constraint cs {
    if (a) b == 1;
    foreach (arr[i]) arr[i] > 0;
  }
endclass
)sv",
       R"sv(module m;
  initial begin
    if(a) b = max(a, b);
    if  /* comment */ (a) b = int'(a);
    for(int i = 0; i < 3; i++) b++;
    foreach(arr[i]) b++;
    repeat(3) b++;
    while(a) b++;
    do b++; while(a);
    wait(a) b++;
    case(a)
      default: b++;
    endcase
    casex(a)
      default: b++;
    endcase
    casez(a)
      default: b++;
    endcase
    @(posedge clk iff (a)) b++;
    `FOO(a);
  end
  if(P) begin : g
    for(genvar i = 0; i < 3; i++) begin : h
      leaf u ();
    end
  end
endmodule
class c;
  constraint cs {
    if(a) b == 1;
    foreach(arr[i]) arr[i] > 0;
  }
endclass
)sv"},
      {&FormatStyle::space_before_assertion_paren,
       R"sv(module m;
  assert property (@(posedge clk) disable iff (!rst) p(a));
  assume property (a);
  cover property (a);
  cover sequence (a);
  restrict property (a);
  initial begin
    assert (a);
    assume (a);
    cover (a);
    assert final (a);
    assume #0 (a);
    expect (a);
    @(posedge clk iff (a)) b++;
  end
endmodule
)sv",
       R"sv(module m;
  assert property(@(posedge clk) disable iff(!rst) p(a));
  assume property(a);
  cover property(a);
  cover sequence(a);
  restrict property(a);
  initial begin
    assert(a);
    assume(a);
    cover(a);
    assert final(a);
    assume #0(a);
    expect(a);
    @(posedge clk iff (a)) b++;
  end
endmodule
)sv"},
      {&FormatStyle::space_before_declaration_paren,
       R"sv(module m (
    input a
);
endmodule
module \escaped (
    input a
);
endmodule
module p #(
    parameter P = 1
) (
    input a
);
endmodule
interface bus (
    input a
);
endinterface
program automatic stimulus (
    input a
);
endprogram
)sv",
       R"sv(module m(
    input a
);
endmodule
module \escaped (
    input a
);
endmodule
module p #(
    parameter P = 1
) (
    input a
);
endmodule
interface bus(
    input a
);
endinterface
program automatic stimulus(
    input a
);
endprogram
)sv"},
      {&FormatStyle::space_before_modport_paren,
       R"sv(interface bus;
  modport source(output a), sink(input a);
  modport named(input .name(a));
endinterface
)sv",
       R"sv(interface bus;
  modport source (output a), sink (input a);
  modport named (input .name(a));
endinterface
)sv"},
      {&FormatStyle::space_before_instance_paren,
       R"sv(module m;
  leaf u (a);
  leaf v (.p(max(a, b)));
  leaf #(.P(1)) u2 (.p(a));
  leaf arr[2] (a);
  leaf \escaped (a);
  and g (a, b, c);
endmodule
)sv",
       R"sv(module m;
  leaf u(a);
  leaf v(.p(max(a, b)));
  leaf #(.P(1)) u2(.p(a));
  leaf arr[2](a);
  leaf \escaped (a);
  and g (a, b, c);
endmodule
)sv"},
  };
  for (const auto &test_case : cases) {
    SCOPED_TRACE(test_case.legacy);
    FormatStyle style;
    style.indentation_spaces = 2;
    std::ostringstream legacy;
    EXPECT_OK(FormatVerilog(test_case.legacy, "<filename>", style, legacy));
    EXPECT_EQ(legacy.str(), test_case.legacy);

    style.*test_case.option = !(style.*test_case.option);
    std::ostringstream alternate;
    EXPECT_OK(FormatVerilog(test_case.legacy, "<filename>", style, alternate));
    EXPECT_EQ(alternate.str(), test_case.alternate);
    std::ostringstream second_pass;
    EXPECT_OK(FormatVerilog(alternate.str(), "<filename>", style, second_pass));
    EXPECT_EQ(second_pass.str(), alternate.str());
  }
}

TEST(FormatterEndToEndTest, IndependentSectionSpacingOptions) {
  struct TestCase {
    bool FormatStyle::*option;
    std::string_view input;
    std::string_view legacy;
    std::string_view spaced;
  };
  static constexpr TestCase kCases[] = {
      {&FormatStyle::blank_line_between_design_units,
       "package p; class a; endclass class b; endclass endpackage "
       "module m; endmodule interface i; endinterface",
       "package p;\n  class a;\n  endclass\n  class b;\n  endclass\n"
       "endpackage\nmodule m;\nendmodule\ninterface i;\nendinterface\n",
       "package p;\n  class a;\n  endclass\n\n  class b;\n  endclass\n"
       "endpackage\n\nmodule m;\nendmodule\n\ninterface i;\nendinterface\n"},
      {&FormatStyle::blank_line_between_instances,
       "module m; int x; leaf u(); leaf v(); leaf w(); endmodule",
       "module m;\n  int x;\n  leaf u ();\n  leaf v ();\n  leaf w "
       "();\nendmodule\n",
       "module m;\n  int x;\n  leaf u ();\n\n  leaf v ();\n\n  leaf w "
       "();\nendmodule\n"},
      {&FormatStyle::blank_line_between_instances,
       "module m; leaf u(), v(); leaf w(); endmodule",
       "module m;\n  leaf u (), v ();\n  leaf w ();\nendmodule\n",
       "module m;\n  leaf u (), v ();\n\n  leaf w ();\nendmodule\n"},
      {&FormatStyle::blank_line_between_procedural_blocks,
       "module m; int x; initial x=0; always_comb x=1; final x=2; endmodule",
       "module m;\n  int x;\n  initial x = 0;\n  always_comb x = 1;\n"
       "  final x = 2;\nendmodule\n",
       "module m;\n  int x;\n  initial x = 0;\n\n  always_comb x = 1;\n"
       "\n  final x = 2;\nendmodule\n"},
      {&FormatStyle::blank_line_between_subprograms,
       "package p; int x; function void f(); endfunction task t(); endtask "
       "endpackage",
       "package p;\n  int x;\n  function void f();\n  endfunction\n"
       "  task t();\n  endtask\nendpackage\n",
       "package p;\n  int x;\n  function void f();\n  endfunction\n\n"
       "  task t();\n  endtask\nendpackage\n"},
      {&FormatStyle::blank_line_between_typedefs,
       "package p; typedef int a; typedef int b; int x; endpackage",
       "package p;\n  typedef int a;\n  typedef int b;\n  int x;\nendpackage\n",
       "package p;\n  typedef int a;\n\n  typedef int b;\n  int "
       "x;\nendpackage\n"},
      {&FormatStyle::blank_line_between_modports,
       "interface i; logic a; modport p(input a); modport q(output a); "
       "endinterface",
       "interface i;\n  logic a;\n  modport p(input a);\n  modport q(output "
       "a);\nendinterface\n",
       "interface i;\n  logic a;\n  modport p(input a);\n\n  modport q(output "
       "a);\nendinterface\n"},
      {&FormatStyle::blank_line_between_declarations_and_statements,
       "module m; parameter int W=1; typedef int t; t x; leaf u(); leaf v(); "
       "initial begin int y; y=1; y=2; end assign x=1; endmodule",
       "module m;\n  parameter int W = 1;\n  typedef int t;\n  t x;\n"
       "  leaf u ();\n  leaf v ();\n  initial begin\n    int y;\n    y = 1;\n"
       "    y = 2;\n  end\n  assign x = 1;\nendmodule\n",
       "module m;\n  parameter int W = 1;\n\n  typedef int t;\n\n  t x;\n"
       "\n  leaf u ();\n  leaf v ();\n\n  initial begin\n    int y;\n\n    y = "
       "1;\n"
       "    y = 2;\n  end\n\n  assign x = 1;\nendmodule\n"},
  };
  for (const auto &test : kCases) {
    FormatStyle style;
    style.indentation_spaces = 2;
    const FormatterTestCase legacy[] = {{test.input, test.legacy}};
    RunFormatterTestCases(style, legacy);
    style.*test.option = true;
    const FormatterTestCase spaced[] = {{test.input, test.spaced}};
    RunFormatterTestCases(style, spaced);
  }
}

TEST(FormatterEndToEndTest, SectionSpacingCompactInstances) {
  constexpr std::string_view input = R"(module m;
foo a();
foo b(.*);
foo c(.x(x),.y(y));
foo d(a,b);
foo #(.W(8)) e();
foo f(.a(a));

foo g();
foo h(), i();
endmodule
)";
  constexpr FormatterTestCase separated[] = {{input, R"(module m;
    foo a ();

    foo b (.*);

    foo c (
            .x(x),
            .y(y)
    );

    foo d (
            a,
            b
    );

    foo #(.W(8)) e ();

    foo f (.a(a));

    foo g ();

    foo h (), i ();
endmodule
)"}};
  constexpr FormatterTestCase compact[] = {{input, R"(module m;
    foo a ();
    foo b (.*);

    foo c (
            .x(x),
            .y(y)
    );

    foo d (
            a,
            b
    );

    foo #(.W(8)) e ();
    foo f (.a(a));

    foo g ();
    foo h (), i ();
endmodule
)"}};
  constexpr FormatterTestCase no_separation[] = {{input, R"(module m;
    foo a ();
    foo b (.*);
    foo c (
            .x(x),
            .y(y)
    );
    foo d (
            a,
            b
    );
    foo #(.W(8)) e ();
    foo f (.a(a));

    foo g ();
    foo h (), i ();
endmodule
)"}};
  FormatStyle style;
  style.indentation_spaces = 4;
  style.wrap_spaces = 8;
  style.blank_line_between_instances = true;
  RunFormatterTestCases(style, separated);
  style.blank_line_between_compact_instances = false;
  RunFormatterTestCases(style, compact);
  style.blank_line_between_instances = false;
  RunFormatterTestCases(style, no_separation);
}

TEST(FormatterEndToEndTest, SectionSpacingUsesFormattedInstanceLayout) {
  constexpr FormatterTestCase collapsed[] = {{R"(module m;
foo a(
);
foo #(
.W(8)
) e();
foo f(
.a(a)
);
foo b();
endmodule
)",
                                              R"(module m;
    foo a ();
    foo #(.W(8)) e ();
    foo f (.a(a));
    foo b ();
endmodule
)"}};
  constexpr FormatterTestCase wrapped[] = {{R"(module m;
foo a();
very_long_module_name very_long_instance_name();
foo b();
endmodule
)",
                                            R"(module m;
    foo a ();

    very_long_module_name
            very_long_instance_name
            ();

    foo b ();
endmodule
)"}};
  FormatStyle style;
  style.indentation_spaces = 4;
  style.wrap_spaces = 8;
  style.blank_line_between_instances = true;
  style.blank_line_between_compact_instances = false;
  RunFormatterTestCases(style, collapsed);
  style.column_limit = 24;
  style.try_wrap_long_lines = true;
  RunFormatterTestCases(style, wrapped);
}

TEST(FormatterEndToEndTest,
     SectionSpacingCompactInstanceCommentsAndDirectives) {
  constexpr FormatterTestCase cases[] = {{R"(module m;
foo a(); // trailing
         // continuation
// docs
foo b();
(* keep = 1 *) foo c();
foo d(.x(x),.y(y));
// docs
foo e();
`ifdef A
foo f();
foo g();
`endif
// verilog_format: off
foo h( );
foo i( );
// verilog_format: on
foo j();
foo k();
endmodule
)",
                                          R"(module m;
    foo a ();  // trailing
               // continuation
    // docs
    foo b ();
    (* keep = 1 *) foo c ();

    foo d (
            .x(x),
            .y(y)
    );

    // docs
    foo e ();
`ifdef A
    foo f ();
    foo g ();
`endif
    // verilog_format: off
foo h( );
foo i( );
// verilog_format: on
    foo j ();
    foo k ();
endmodule
)"}};
  FormatStyle style;
  style.indentation_spaces = 4;
  style.wrap_spaces = 8;
  style.blank_line_between_instances = true;
  style.blank_line_between_compact_instances = false;
  RunFormatterTestCases(style, cases);
}

TEST(FormatterEndToEndTest, SectionSpacingCommentsAndDirectives) {
  constexpr FormatterTestCase kCases[] = {
      {"module m;\n"
       "  initial x = 0;  // trailing\n"
       "                  // continuation\n"
       "  // documentation\n"
       "  /** more documentation */\n"
       "  initial x = 1;\n"
       "\n\n"
       "  initial x = 2;\n"
       "endmodule\n",
       "module m;\n"
       "  initial x = 0;  // trailing\n"
       "                  // continuation\n"
       "\n"
       "  // documentation\n"
       "  /** more documentation */\n"
       "  initial x = 1;\n"
       "\n\n"
       "  initial x = 2;\n"
       "endmodule\n"},
      {"module m;\n"
       "  initial x = 0;\n"
       "  (* keep = 1 *) initial x = 1;\n"
       "endmodule\n",
       "module m;\n"
       "  initial x = 0;\n\n"
       "  (* keep = 1 *) initial x = 1;\n"
       "endmodule\n"},
      {"module m;\n"
       "  initial x = 0;\n"
       "`ifdef A\n"
       "  initial x = 1;\n"
       "  initial x = 2;\n"
       "`else\n"
       "  initial x = 3;\n"
       "  initial x = 4;\n"
       "`endif\n"
       "  initial x = 5;\n"
       "endmodule\n",
       "module m;\n"
       "  initial x = 0;\n"
       "`ifdef A\n"
       "  initial x = 1;\n\n"
       "  initial x = 2;\n"
       "`else\n"
       "  initial x = 3;\n\n"
       "  initial x = 4;\n"
       "`endif\n"
       "  initial x = 5;\n"
       "endmodule\n"},
      {"module m;\n"
       "  initial x = 0;\n"
       "  // verilog_format: off\n"
       "  initial x=1;\n"
       "  initial x=2;\n"
       "  // verilog_format: on\n"
       "  initial x = 3;\n"
       "  initial x = 4;\n"
       "endmodule\n",
       "module m;\n"
       "  initial x = 0;\n"
       "  // verilog_format: off\n"
       "  initial x=1;\n"
       "  initial x=2;\n"
       "  // verilog_format: on\n"
       "  initial x = 3;\n\n"
       "  initial x = 4;\n"
       "endmodule\n"},
      {"module m;\r\n  initial x = 0;\r\n  initial x = 1;\r\nendmodule\r\n",
       "module m;\r\n  initial x = 0;\r\n\r\n  initial x = "
       "1;\r\nendmodule\r\n"},
  };
  FormatStyle style;
  style.blank_line_between_procedural_blocks = true;
  style.line_terminator = verible::LineTerminatorOptionStyle::kAuto;
  RunFormatterTestCases(style, kCases);
}

TEST(FormatterEndToEndTest, SectionSpacingSelectedLines) {
  constexpr std::string_view kInput =
      "module m;\n"
      "  initial x = 0;\n"
      "  initial x = 1;\n"
      "  initial x = 2;\n"
      "endmodule\n";
  FormatStyle style;
  style.blank_line_between_procedural_blocks = true;
  std::ostringstream output;
  EXPECT_OK(FormatVerilog(kInput, "<filename>", style, output, {{2, 4}}));
  EXPECT_EQ(output.str(),
            "module m;\n"
            "  initial x = 0;\n\n"
            "  initial x = 1;\n"
            "  initial x = 2;\n"
            "endmodule\n");
}

TEST(FormatterEndToEndTest, SectionSpacingAcrossCategories) {
  constexpr FormatterTestCase kCases[] = {
      {"interface i;\n  logic a;\n  modport p(input a);\n"
       "  modport q(output a);\nendinterface\n",
       "interface i;\n  logic a;\n\n  modport p(input a);\n\n"
       "  modport q(output a);\nendinterface\n"},
      {"class c;\n  int x;\n  function new();\n    x = 0;\n  endfunction\n"
       "  function void f();\n    int y;\n    y = x;\n  "
       "endfunction\nendclass\n",
       "class c;\n  int x;\n\n  function new();\n    x = 0;\n  endfunction\n\n"
       "  function void f();\n    int y;\n\n    y = x;\n  "
       "endfunction\nendclass\n"},
      {"module m;\n  if (1) begin : g\n    leaf u();\n    leaf v();\n  "
       "end\nendmodule\n",
       "module m;\n  if (1) begin : g\n    leaf u ();\n\n    leaf v ();\n  "
       "end\nendmodule\n"},
      {"class c;\n  rand int x;\n  constraint legal {x > 0;}\nendclass\n",
       "class c;\n  rand int x;\n\n  constraint legal {x > 0;}\nendclass\n"},
      {"module m;\n  covergroup cg;\n    coverpoint a;\n  endgroup\n"
       "  cg cov = new();\nendmodule\n",
       "module m;\n  covergroup cg;\n    coverpoint a;\n  endgroup\n\n"
       "  cg cov = new();\nendmodule\n"},
      {"interface i;\n  logic a;\n  clocking cb @(posedge a);\n"
       "    input a;\n  endclocking\nendinterface\n",
       "interface i;\n  logic a;\n\n  clocking cb @(posedge a);\n"
       "    input a;\n  endclocking\nendinterface\n"},
  };
  FormatStyle style;
  style.blank_line_between_declarations_and_statements = true;
  style.blank_line_between_instances = true;
  style.blank_line_between_modports = true;
  style.blank_line_between_subprograms = true;
  RunFormatterTestCases(style, kCases);
}

TEST(FormatterEndToEndTest, TimeunitsDeclarations) {
  static constexpr FormatterTestCase kTestCases[] = {
      // Top-level timeunit and timeprecision stay on separate lines.
      {"timeunit 1ns;\n"
       "timeprecision 1ps;\n",
       "timeunit 1ns;\n"
       "timeprecision 1ps;\n"},
      // Top-level compacted on one line is split onto separate lines.
      {"timeunit 1ns; timeprecision 1ps;\n",
       "timeunit 1ns;\n"
       "timeprecision 1ps;\n"},
      // Blank line between top-level timeunit and timeprecision is preserved.
      {"timeunit 1ns;\n"
       "\n"
       "timeprecision 1ps;\n",
       "timeunit 1ns;\n"
       "\n"
       "timeprecision 1ps;\n"},
      // Combined timeunit/precision slash form.
      {"timeunit 1ns/1ps;\n", "timeunit 1ns / 1ps;\n"},
      // Module-level timeunit and timeprecision.
      {"module m;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "  logic a;\n"
       "endmodule\n",
       "module m;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "  logic a;\n"
       "endmodule\n"},
      {"module m;\n"
       "  timeunit 1ns; timeprecision 1ps;\n"
       "  logic a;\n"
       "endmodule\n",
       "module m;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "  logic a;\n"
       "endmodule\n"},
      {"module m;\n"
       "  timeunit 1ns;\n"
       "\n"
       "  timeprecision 1ps;\n"
       "endmodule\n",
       "module m;\n"
       "  timeunit 1ns;\n"
       "\n"
       "  timeprecision 1ps;\n"
       "endmodule\n"},
      // Package-level timeunit and timeprecision.
      {"package p;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "  localparam int X = 1;\n"
       "endpackage\n",
       "package p;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "  localparam int X = 1;\n"
       "endpackage\n"},
      // Interface-level timeunit and timeprecision.
      {"interface iface;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "endinterface\n",
       "interface iface;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "endinterface\n"},
      // Program-level timeunit and timeprecision.
      {"program prog;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "endprogram\n",
       "program prog;\n"
       "  timeunit 1ns;\n"
       "  timeprecision 1ps;\n"
       "endprogram\n"},
  };

  FormatStyle style;  // default column_limit (100)
  RunFormatterTestCases(style, kTestCases);
}

TEST(FormatterModuleTest, ReindentBlockComments) {
  static constexpr FormatterTestCase kCases[] = {
      {"module m;\n"
       "/* Preserve this block.\n"
       " * ┌─────┐    ┌─────┐\n"
       " * │  D  ├───►│  Q  │\n"
       " * └─────┘    └─────┘\n"
       " */\n"
       "endmodule\n",
       "module m;\n"
       "    /* Preserve this block.\n"
       "     * ┌─────┐    ┌─────┐\n"
       "     * │  D  ├───►│  Q  │\n"
       "     * └─────┘    └─────┘\n"
       "     */\n"
       "endmodule\n"},
      {"module m;\n"
       "      /* left shift\n"
       "        content  \n"
       "       */\n"
       "endmodule\n",
       "module m;\n"
       "    /* left shift\n"
       "      content  \n"
       "     */\n"
       "endmodule\n"},
      {"module m;\n"
       "/* first\n"
       " * content\n"
       " */\n"
       "      /* second\n"
       "       * content\n"
       "       */\n"
       "endmodule\n",
       "module m;\n"
       "    /* first\n"
       "     * content\n"
       "     */\n"
       "    /* second\n"
       "     * content\n"
       "     */\n"
       "endmodule\n"},
      {"module m;\n"
       "/* tabs and blank lines\n"
       " \t* detail\n"
       " \t\n"
       "\n"
       "\t */\n"
       "endmodule\n",
       "module m;\n"
       "    /* tabs and blank lines\n"
       "        * detail\n"
       " \t\n"
       "\n"
       "         */\n"
       "endmodule\n"},
      {"module m;\n"
       "\t/* already at column four\n"
       "\t * detail\n"
       "\t */\n"
       "endmodule\n",
       "module m;\n"
       "    /* already at column four\n"
       "\t * detail\n"
       "\t */\n"
       "endmodule\n"},
      {"module m;\n"
       "/* CRLF\r\n"
       " * detail\r\n"
       " */\n"
       "endmodule\n",
       "module m;\n"
       "    /* CRLF\r\n"
       "     * detail\r\n"
       "     */\n"
       "endmodule\n"},
      {"`define FOO(a) a\n"
       "module m;\n"
       "initial $display(`FOO(1 /* comment\n"
       " * content\n"
       " */ + 2));\n"
       "endmodule\n",
       "`define FOO(a) a\n"
       "module m;\n"
       "    initial $display(`FOO(1  /* comment\n"
       " * content\n"
       " */ + 2));\n"
       "endmodule\n"},
      {"module m;\n"
       "wire a; /* inline\n"
       "         * detail\n"
       "         */\n"
       "endmodule\n",
       "module m;\n"
       "    wire a;  /* inline\n"
       "              * detail\n"
       "              */\n"
       "endmodule\n"},
      {"module m;\n"
       "        /* cannot shift uniformly\n"
       " * detail\n"
       "         */\n"
       "endmodule\n",
       "module m;\n"
       "    /* cannot shift uniformly\n"
       " * detail\n"
       "         */\n"
       "endmodule\n"},
      {"module m;\n"
       "/* one line */\n"
       "// unchanged comment spelling\n"
       "endmodule\n",
       "module m;\n"
       "    /* one line */\n"
       "    // unchanged comment spelling\n"
       "endmodule\n"},
      {"module m;\n"
       "// verilog_format: off\n"
       "/* disabled\n"
       " * content\n"
       " */\n"
       "// verilog_format: on\n"
       "endmodule\n",
       "module m;\n"
       "    // verilog_format: off\n"
       "/* disabled\n"
       " * content\n"
       " */\n"
       "// verilog_format: on\n"
       "endmodule\n"},
  };
  FormatStyle style;
  style.indentation_spaces = 4;
  style.reindent_block_comments = true;
  RunFormatterTestCases(style, kCases);
}

// The last line of a multiline comment contributes to the width of the
// following code. Changing that width after wrapping could prevent convergence.
TEST(FormatterModuleTest, PreserveBlockCommentBeforeFollowingCode) {
  static constexpr FormatterTestCase kCases[] = {
      {"module m;\n"
       "wire /* note\n"
       " * detail\n"
       " */ a, b, c, d, e, f;\n"
       "endmodule\n",
       "module m;\n"
       "    wire  /* note\n"
       " * detail\n"
       " */ a, b, c, d, e,\n"
       "        f;\n"
       "endmodule\n"},
  };
  FormatStyle style;
  style.indentation_spaces = 4;
  style.column_limit = 19;
  style.reindent_block_comments = true;
  RunFormatterTestCases(style, kCases);
}

TEST(FormatterModuleTest, ReindentBlockCommentsSelectedLines) {
  constexpr std::string_view kInput =
      "module m;\n/* text\n * content\n */\nendmodule\n";
  FormatStyle style;
  style.indentation_spaces = 4;
  style.reindent_block_comments = true;

  std::ostringstream partial;
  auto status = FormatVerilog(kInput, "<filename>", style, partial, {{2, 3}});
  EXPECT_OK(status) << status.message();
  EXPECT_EQ(partial.str(),
            "module m;\n    /* text\n * content\n */\nendmodule\n");

  std::ostringstream complete;
  status = FormatVerilog(kInput, "<filename>", style, complete, {{2, 5}});
  EXPECT_OK(status) << status.message();
  EXPECT_EQ(complete.str(),
            "module m;\n    /* text\n     * content\n     */\nendmodule\n");

  std::string range;
  status = FormatVerilogRange(kInput, "<filename>", style, &range, {2, 5});
  EXPECT_OK(status) << status.message();
  EXPECT_EQ(range, "    /* text\n     * content\n     */\n");
}

TEST(FormatterModuleTest, ReindentBlockCommentsDisabledByDefault) {
  static constexpr FormatterTestCase kCases[] = {
      {"module m;\n/* text\n * content\n */\nendmodule\n",
       "module m;\n    /* text\n * content\n */\nendmodule\n"},
  };
  FormatStyle style;
  style.indentation_spaces = 4;
  RunFormatterTestCases(style, kCases);
}

TEST(FormatterModuleTest, TrailingWhitespace) {
  constexpr std::string_view kInput =
      "module m; \t\n"
      "  // line comment \t\n"
      "  /* block comment \t\n"
      "     text \t\n"
      "     */ \t\n"
      "  wire w; \t\n"
      " \t\n"
      "endmodule \t";
  constexpr std::string_view kPreservedComments =
      "module m;\n"
      "  // line comment \t\n"
      "  /* block comment \t\n"
      "     text \t\n"
      "     */\n"
      "  wire w;\n"
      "\n"
      "endmodule\n";
  constexpr std::string_view kCleaned =
      "module m;\n"
      "  // line comment\n"
      "  /* block comment\n"
      "     text\n"
      "     */\n"
      "  wire w;\n"
      "\n"
      "endmodule\n";
  FormatStyle style;
  RunFormatterTestCases(
      style, std::array{FormatterTestCase{kInput, kPreservedComments}});
  style.remove_trailing_whitespace = true;
  RunFormatterTestCases(
      style, std::array{FormatterTestCase{kInput, kPreservedComments}});
  style.preserve_comment_trailing_whitespace = false;
  RunFormatterTestCases(style, std::array{FormatterTestCase{kInput, kCleaned}});
}

TEST(FormatterModuleTest, TrailingWhitespacePreservedWrapping) {
  constexpr std::string_view kInput =
      "module m;\n"
      "  assign really_long_identifier = some_name + \t\n"
      "     some_other_identifier + third_identifier;\n"
      "endmodule\n";
  constexpr std::string_view kExpected =
      "module m;\n"
      "  assign really_long_identifier = some_name +\n"
      "     some_other_identifier + third_identifier;\n"
      "endmodule\n";
  FormatStyle style;
  style.column_limit = 20;
  style.try_wrap_long_lines = false;
  RunFormatterTestCases(style, std::array{FormatterTestCase{kInput, kInput}});
  style.remove_trailing_whitespace = true;
  RunFormatterTestCases(style,
                        std::array{FormatterTestCase{kInput, kExpected}});
}

TEST(FormatterModuleTest, TrailingWhitespaceEOF) {
  FormatStyle style;
  style.remove_trailing_whitespace = true;
  style.preserve_comment_trailing_whitespace = false;
  constexpr FormatterTestCase kCases[] = {
      {"// comment \t", "// comment\n"},
      {"module m;\nendmodule \t", "module m;\nendmodule\n"},
      {" \t\n \t", "\n"},
  };
  RunFormatterTestCases(style, kCases);
}

TEST(FormatterModuleTest, TrailingWhitespaceDisabledFormatting) {
  constexpr std::string_view kInput =
      "module m;\n"
      "  // verilog_format: off\n"
      "  wire    w; \t\n"
      "  /* keep \t\n"
      "     these \t\n"
      "  */ \t\n"
      "  // verilog_format: on \t\n"
      "  // remove \t\n"
      "endmodule\n";
  constexpr std::string_view kExpected =
      "module m;\n"
      "  // verilog_format: off\n"
      "  wire    w; \t\n"
      "  /* keep \t\n"
      "     these \t\n"
      "  */ \t\n"
      "  // verilog_format: on \t\n"
      "  // remove\n"
      "endmodule\n";
  FormatStyle style;
  style.remove_trailing_whitespace = true;
  style.preserve_comment_trailing_whitespace = false;
  RunFormatterTestCases(style,
                        std::array{FormatterTestCase{kInput, kExpected}});
}

TEST(FormatterModuleTest, TrailingWhitespaceSelectedLines) {
  constexpr std::string_view kInput =
      "module m;\n"
      "  // keep \t\n"
      "  // remove \t\n"
      "  // keep \t\n"
      "endmodule\n";
  constexpr std::string_view kExpected =
      "module m;\n"
      "  // keep \t\n"
      "  // remove\n"
      "  // keep \t\n"
      "endmodule\n";
  FormatStyle style;
  style.remove_trailing_whitespace = true;
  style.preserve_comment_trailing_whitespace = false;
  std::ostringstream output;
  EXPECT_OK(FormatVerilog(kInput, "<file>", style, output, {{3, 4}}));
  EXPECT_EQ(output.str(), kExpected);
  std::string range;
  EXPECT_OK(FormatVerilogRange(kInput, "<file>", style, &range, {3, 4}));
  EXPECT_EQ(range, "  // remove\n");
}

TEST(FormatterModuleTest, TrailingWhitespacePartialBlockComment) {
  constexpr std::string_view kInput =
      "module m;\n"
      "  /* keep \t\n"
      "     remove \t\n"
      "     keep \t\n"
      "  */\n"
      "endmodule\n";
  constexpr std::string_view kExpected =
      "module m;\n"
      "  /* keep \t\n"
      "     remove\n"
      "     keep \t\n"
      "  */\n"
      "endmodule\n";
  FormatStyle style;
  style.remove_trailing_whitespace = true;
  style.preserve_comment_trailing_whitespace = false;
  std::ostringstream output;
  EXPECT_OK(FormatVerilog(kInput, "<file>", style, output, {{3, 4}}));
  EXPECT_EQ(output.str(), kExpected);
}

TEST(FormatterModuleTest, TrailingWhitespaceCRLF) {
  constexpr std::string_view kInput =
      "module m; \t\r\n"
      "  /* keep line endings \t\r\n"
      "     text \t\r\n"
      "  */ \t\r\n"
      "  // comment \t\r\n"
      "endmodule \t\r\n";
  constexpr std::string_view kExpected =
      "module m;\r\n"
      "  /* keep line endings\r\n"
      "     text\r\n"
      "  */\r\n"
      "  // comment\r\n"
      "endmodule\r\n";
  FormatStyle style;
  style.line_terminator = verible::LineTerminatorOptionStyle::kAuto;
  style.remove_trailing_whitespace = true;
  style.preserve_comment_trailing_whitespace = false;
  RunFormatterTestCases(style,
                        std::array{FormatterTestCase{kInput, kExpected}});
}

TEST(FormatterModuleTest, TrailingWhitespaceDisabledFormattingCRLF) {
  constexpr std::string_view kInput =
      "module m;\r\n"
      "  // verilog_format: off \t\r\n"
      "  wire    w; \t\r\n"
      "  // verilog_format: on \t\r\n"
      "  // remove \t\r\n"
      "endmodule\r\n";
  constexpr std::string_view kExpected =
      "module m;\r\n"
      "  // verilog_format: off\r\n"
      "  wire    w; \t\r\n"
      "  // verilog_format: on \t\r\n"
      "  // remove\r\n"
      "endmodule\r\n";
  FormatStyle style;
  style.line_terminator = verible::LineTerminatorOptionStyle::kAuto;
  style.remove_trailing_whitespace = true;
  style.preserve_comment_trailing_whitespace = false;
  RunFormatterTestCases(style,
                        std::array{FormatterTestCase{kInput, kExpected}});
}

TEST(FormatterModuleTest, TrailingWhitespaceMacroAndLiteral) {
  constexpr std::string_view kInput =
      "`define MULTILINE 1 + \\\n"
      "    2 \t\n"
      "module m;\n"
      "  string s = \"first\\\n"
      "second \t\";\n"
      "  initial $display(`\"first \t\nsecond`\");\n"
      "  // avoid creating a line continuation \\ \t\n"
      "  // clean \t\n"
      "endmodule\n";
  constexpr std::string_view kExpected =
      "`define MULTILINE 1 + \\\n"
      "    2 \t\n"
      "module m;\n"
      "  string s = \"first\\\n"
      "second \t\";\n"
      "  initial $display(`\"first \t\nsecond`\");\n"
      "  // avoid creating a line continuation \\ \t\n"
      "  // clean\n"
      "endmodule\n";
  FormatStyle style;
  style.remove_trailing_whitespace = true;
  style.preserve_comment_trailing_whitespace = false;
  RunFormatterTestCases(style,
                        std::array{FormatterTestCase{kInput, kExpected}});
}

}  // namespace
}  // namespace formatter
}  // namespace verilog
