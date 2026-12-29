// Copyright 2017-2021 The Verible Authors.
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

#include "verible/verilog/formatting/format-style-init.h"

#include <ostream>
#include <sstream>
#include <string>
#include <string_view>

#include "absl/flags/flag.h"
#include "verible/common/formatting/align.h"
#include "verible/common/formatting/basic-format-style-init.h"
#include "verible/common/formatting/basic-format-style.h"
#include "verible/common/util/enum-flags.h"
#include "verible/verilog/formatting/format-style.h"

using verible::AlignmentPolicy;
using verible::IndentationStyle;
using verilog::formatter::AlignmentColumnMode;
using verilog::formatter::AlignmentGroupBoundary;

// Alignment enum flag support.
namespace verilog {
namespace formatter {

static const verible::EnumNameMap<AlignmentColumnMode> &
AlignmentColumnModeNameMap() {
  static const verible::EnumNameMap<AlignmentColumnMode> names({
      {"exact-column", AlignmentColumnMode::kExactColumn},
      {"tab-stop", AlignmentColumnMode::kTabStop},
  });
  return names;
}

std::ostream &operator<<(std::ostream &stream, AlignmentColumnMode mode) {
  return AlignmentColumnModeNameMap().Unparse(mode, stream);
}

bool AbslParseFlag(std::string_view text, AlignmentColumnMode *mode,
                   std::string *error) {
  return AlignmentColumnModeNameMap().Parse(text, mode, error,
                                            "AlignmentColumnMode");
}

std::string AbslUnparseFlag(const AlignmentColumnMode &mode) {
  std::ostringstream stream;
  stream << mode;
  return stream.str();
}

static const verible::EnumNameMap<AlignmentGroupBoundary> &
AlignmentGroupBoundaryNameMap() {
  static const verible::EnumNameMap<AlignmentGroupBoundary>
      kAlignmentGroupBoundaryNameMap({
          {"none", AlignmentGroupBoundary::kNone},
          {"blank-lines", AlignmentGroupBoundary::kBlankLines},
          {"separator-comments", AlignmentGroupBoundary::kSeparatorComments},
          {"blank-lines-and-separator-comments",
           AlignmentGroupBoundary::kBlankLinesAndSeparatorComments},
      });
  return kAlignmentGroupBoundaryNameMap;
}

std::ostream &operator<<(std::ostream &stream,
                         AlignmentGroupBoundary boundary) {
  return AlignmentGroupBoundaryNameMap().Unparse(boundary, stream);
}

bool AbslParseFlag(std::string_view text, AlignmentGroupBoundary *boundary,
                   std::string *error) {
  return AlignmentGroupBoundaryNameMap().Parse(text, boundary, error,
                                               "AlignmentGroupBoundary");
}

std::string AbslUnparseFlag(const AlignmentGroupBoundary &boundary) {
  std::ostringstream stream;
  stream << boundary;
  return stream.str();
}

}  // namespace formatter
}  // namespace verilog

ABSL_FLAG(bool, try_wrap_long_lines, false,
          "If true, let the formatter attempt to optimize line wrapping "
          "decisions where wrapping is needed, else leave them unformatted.  "
          "This is a short-term measure to reduce risk-of-harm.");

ABSL_FLAG(bool, expand_coverpoints, false,
          "If true, always expand coverpoints.");

ABSL_FLAG(bool, use_tabs, false,
          "Use tabs for indentation and wrapping, and for alignment padding "
          "in tab-stop mode. Tab width is indentation_spaces.");

ABSL_FLAG(AlignmentColumnMode, alignment_column_mode,
          AlignmentColumnMode::kExactColumn,
          "Place aligned columns: {exact-column,tab-stop}. Tab stops use "
          "indentation_spaces and are measured from the start of the line.");

ABSL_FLAG(bool, alignment_tab_stop_subcolumns, false,
          "Round internal alignment subcolumns to tab stops, including "
          "columns inside dimensions, when alignment_column_mode=tab-stop.");

ABSL_FLAG(int, named_connection_minimum_gap, -1,
          "Minimum spaces before '(' in aligned named parameters and ports. "
          "A negative value selects 0 for exact-column or 1 for tab-stop.");

ABSL_FLAG(bool, instance_layout, false,
          "Expand module/interface instance port lists and use configurable "
          "instance indentation and delimiter placement.");
ABSL_FLAG(bool, instance_compact_wildcard_ports, false,
          "Keep wildcard-only instance port lists on the instance name line "
          "when instance_layout is enabled and the list fits.");
ABSL_FLAG(
    int, instance_module_indent, 0,
    "Instance module type indentation in levels from the enclosing scope.");
ABSL_FLAG(
    int, instance_name_indent, 1,
    "Instance name indentation in levels from the module type when split.");
ABSL_FLAG(
    int, instance_parameter_indent, 2,
    "Expanded instance parameter indentation in levels from the module type.");
ABSL_FLAG(int, instance_port_indent, 2,
          "Expanded instance port indentation in levels from the module type.");
ABSL_FLAG(bool, instance_parameter_close_on_new_line, false,
          "Place the instance parameter closing parenthesis on its own line.");
ABSL_FLAG(bool, instance_port_close_on_new_line, false,
          "Place the instance port closing parenthesis on its own line.");
ABSL_FLAG(bool, instance_on_parameter_close_line, false,
          "Keep the instance name on the parameter closing parenthesis line.");
ABSL_FLAG(bool, declaration_column_alignment, false,
          "Use semantic declaration columns with compact dimensions and "
          "indent inherited names under the preceding declaration.");
ABSL_FLAG(bool, declaration_align_direction, true,
          "Align direction and parameter keywords in declaration column mode.");
ABSL_FLAG(bool, declaration_align_type, true,
          "Align data types in declaration column mode.");
ABSL_FLAG(bool, declaration_align_packed_dimensions, true,
          "Align whole packed dimensions in declaration column mode.");
ABSL_FLAG(bool, declaration_align_identifier, true,
          "Align declared identifiers in declaration column mode.");
ABSL_FLAG(
    bool, declaration_align_assignment, true,
    "Align declaration initializer operators in declaration column mode.");

ABSL_FLAG(
    bool, expand_modport_lists, false,
    "Expand modport lists with one entry per line and aligned signal names.");

// These flags exist in the short term to disable formatting of some regions.
// Do not expect to be able to use these in the long term, once they find
// a better home in a configuration struct.

// "indent" means 2 spaces, "wrap" means 4 spaces.
ABSL_FLAG(IndentationStyle, port_declarations_indentation,
          IndentationStyle::kWrap, "Indent port declarations: {indent,wrap}");
ABSL_FLAG(IndentationStyle, formal_parameters_indentation,
          IndentationStyle::kWrap, "Indent formal parameters: {indent,wrap}");
ABSL_FLAG(IndentationStyle, named_parameter_indentation,
          IndentationStyle::kWrap,
          "Indent named parameter assignments: {indent,wrap}");
ABSL_FLAG(IndentationStyle, named_port_indentation, IndentationStyle::kWrap,
          "Indent named port connections: {indent,wrap}");

// For most of the following in this group, kInferUserIntent is a reasonable
// default behavior because it allows for user-control with minimal invasiveness
// and burden on the user.
ABSL_FLAG(AlignmentPolicy, port_declarations_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format port declarations: {align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, struct_union_members_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format struct/union members: {align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, named_parameter_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format named actual parameters: {align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, named_port_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format named port connections: {align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, module_net_variable_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format net/variable declarations in module, generate, "
          "interface, and package bodies: {align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, formal_parameters_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format formal parameters in module/interface/class headers "
          "(inside #(...)): {align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, parameter_declaration_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format parameter/localparam declarations in module, generate, "
          "interface, and package bodies "
          "(class body parameter declarations are NOT affected): "
          "{align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, class_member_variable_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format class member variables: {align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, case_items_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format case items: {align,flush-left,preserve,infer}");
ABSL_FLAG(bool, case_item_body_single_space, false,
          "Use a single space after case item colons before same-line bodies. "
          "Overrides case_items_alignment=align or infer; preserve keeps "
          "original spacing.");
ABSL_FLAG(AlignmentPolicy, distribution_items_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Align distribution items: {align,flush-left,preserve,infer}");
ABSL_FLAG(bool, assign_keyword_single_space, false,
          "Keep one space after assign in simple continuous assignments "
          "while retaining assignment operator alignment.");
ABSL_FLAG(AlignmentPolicy, assignment_statement_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format various assignments in module, generate, interface, "
          "and package bodies: {align,flush-left,preserve,infer}");
ABSL_FLAG(AlignmentPolicy, enum_assignment_statement_alignment,
          AlignmentPolicy::kInferUserIntent,
          "Format assignments with enums: {align,flush-left,preserve,infer}");

ABSL_FLAG(bool, compact_indexing_and_selections, true,
          "Use compact binary expressions inside indexing / bit selection "
          "operators");

ABSL_FLAG(bool, class_parameter_space, false,
          "If true, keep/insert a space before '#' in a class"
          "parameterized typedef, e.g. \"typedef my_class #(.P(P)) "
          "my_class_t;\".  If false (default), no space is inserted, "
          "matching the convention used for IEEE parameterized class "
          "instantiations, e.g. \"type#(params...)::method(...)\".");

ABSL_FLAG(bool, space_before_named_block_colon, true,
          "Insert a space before the colon in named block and declaration "
          "end labels, e.g. \"begin : label\", \"join : label\" and "
          "\"endmodule : m\". If false, omit the space before the colon.");
ABSL_FLAG(int, macro_continuation_indent, -1,
          "Indent multiline macro continuations by this many indentation "
          "levels relative to the directive. Negative values preserve the "
          "existing indentation.");
ABSL_FLAG(bool, remove_trailing_whitespace, false,
          "Remove trailing spaces and tabs on formatting-enabled lines.");
ABSL_FLAG(bool, preserve_comment_trailing_whitespace, true,
          "Preserve trailing whitespace inside comments when "
          "remove_trailing_whitespace is enabled.");

ABSL_FLAG(bool, wrap_end_else_clauses, false,
          "Split end and else keywords into separate lines");

ABSL_FLAG(bool, space_before_control_paren, true,
          "Insert a space before condition and loop parentheses.");
ABSL_FLAG(bool, space_before_assertion_paren, true,
          "Insert a space before assertion parentheses.");
ABSL_FLAG(bool, space_before_declaration_paren, true,
          "Insert a space between a module, interface or program declaration "
          "name and its port list.");
ABSL_FLAG(bool, space_before_modport_paren, false,
          "Insert a space between a modport name and its port list.");
ABSL_FLAG(bool, space_before_instance_paren, true,
          "Insert a space between an instance name and its port list.");
ABSL_FLAG(bool, reindent_block_comments, false,
          "Shift continuation lines of multiline block comments with the "
          "opener, preserving their relative layout.");

ABSL_FLAG(AlignmentGroupBoundary, alignment_group_boundary,
          AlignmentGroupBoundary::kNone,
          "Control what breaks alignment groups for module items, statements, "
          "and class items: {none,blank-lines,separator-comments,"
          "blank-lines-and-separator-comments}");

ABSL_FLAG(bool, port_declarations_right_align_packed_dimensions, false,
          "If true, packed dimensions in contexts with enabled alignment are "
          "aligned to the right.");

ABSL_FLAG(bool, port_declarations_right_align_unpacked_dimensions, false,
          "If true, unpacked dimensions in contexts with enabled alignment are "
          "aligned to the right.");

ABSL_FLAG(bool, blank_line_between_compact_instances, true,
          "When blank_line_between_instances is enabled, also separate "
          "adjacent single-line instance declarations.");

ABSL_FLAG(bool, blank_line_between_design_units, false,
          "Insert a blank line between design units.");

ABSL_FLAG(bool, blank_line_between_instances, false,
          "Insert a blank line between module instance declarations.");

ABSL_FLAG(bool, blank_line_between_procedural_blocks, false,
          "Insert a blank line between procedural blocks.");

ABSL_FLAG(bool, blank_line_between_subprograms, false,
          "Insert a blank line between function and task declarations.");

ABSL_FLAG(bool, blank_line_between_typedefs, false,
          "Insert a blank line between typedef declarations.");

ABSL_FLAG(bool, blank_line_between_modports, false,
          "Insert a blank line between modport declarations.");

ABSL_FLAG(
    bool, blank_line_between_declarations_and_statements, false,
    "Insert a blank line between declaration and implementation sections.");

// -- Deprecated flags. These were typos. Remove after 2022-01-01
ABSL_RETIRED_FLAG(
    AlignmentPolicy, net_variable_alignment,  //
    AlignmentPolicy::kInferUserIntent,
    "Format net/variable declarations: {align,flush-left,preserve,infer}");

ABSL_RETIRED_FLAG(
    AlignmentPolicy, class_member_variables_alignment,
    AlignmentPolicy::kInferUserIntent,
    "Format class member variables: {align,flush-left,preserve,infer}");

namespace verilog {
namespace formatter {
void InitializeFromFlags(FormatStyle *style) {
  verible::InitializeFromFlags(style);  // Initialize BasicFormatStyle

#define STYLE_FROM_FLAG(name) style->name = absl::GetFlag(FLAGS_##name)

  // In the same sequence as declared in struct FormatStyle
  STYLE_FROM_FLAG(use_tabs);
  STYLE_FROM_FLAG(alignment_column_mode);
  STYLE_FROM_FLAG(alignment_tab_stop_subcolumns);
  STYLE_FROM_FLAG(named_connection_minimum_gap);
  STYLE_FROM_FLAG(instance_layout);
  STYLE_FROM_FLAG(instance_compact_wildcard_ports);
  STYLE_FROM_FLAG(instance_module_indent);
  STYLE_FROM_FLAG(instance_name_indent);
  STYLE_FROM_FLAG(instance_parameter_indent);
  STYLE_FROM_FLAG(instance_port_indent);
  STYLE_FROM_FLAG(instance_parameter_close_on_new_line);
  STYLE_FROM_FLAG(instance_port_close_on_new_line);
  STYLE_FROM_FLAG(instance_on_parameter_close_line);
  STYLE_FROM_FLAG(declaration_column_alignment);
  STYLE_FROM_FLAG(declaration_align_direction);
  STYLE_FROM_FLAG(declaration_align_type);
  STYLE_FROM_FLAG(declaration_align_packed_dimensions);
  STYLE_FROM_FLAG(declaration_align_identifier);
  STYLE_FROM_FLAG(declaration_align_assignment);
  STYLE_FROM_FLAG(expand_modport_lists);
  STYLE_FROM_FLAG(port_declarations_indentation);
  STYLE_FROM_FLAG(port_declarations_alignment);
  STYLE_FROM_FLAG(struct_union_members_alignment);
  STYLE_FROM_FLAG(named_parameter_indentation);
  STYLE_FROM_FLAG(named_parameter_alignment);
  STYLE_FROM_FLAG(named_port_indentation);
  STYLE_FROM_FLAG(named_port_alignment);
  STYLE_FROM_FLAG(module_net_variable_alignment);
  STYLE_FROM_FLAG(assignment_statement_alignment);
  STYLE_FROM_FLAG(assign_keyword_single_space);
  STYLE_FROM_FLAG(enum_assignment_statement_alignment);
  STYLE_FROM_FLAG(formal_parameters_indentation);
  STYLE_FROM_FLAG(formal_parameters_alignment);
  STYLE_FROM_FLAG(parameter_declaration_alignment);
  STYLE_FROM_FLAG(class_member_variable_alignment);
  STYLE_FROM_FLAG(case_items_alignment);
  STYLE_FROM_FLAG(case_item_body_single_space);
  STYLE_FROM_FLAG(distribution_items_alignment);
  STYLE_FROM_FLAG(port_declarations_right_align_packed_dimensions);
  STYLE_FROM_FLAG(port_declarations_right_align_unpacked_dimensions);
  STYLE_FROM_FLAG(try_wrap_long_lines);
  STYLE_FROM_FLAG(expand_coverpoints);
  STYLE_FROM_FLAG(compact_indexing_and_selections);
  STYLE_FROM_FLAG(class_parameter_space);
  STYLE_FROM_FLAG(space_before_named_block_colon);
  STYLE_FROM_FLAG(wrap_end_else_clauses);
  STYLE_FROM_FLAG(space_before_control_paren);
  STYLE_FROM_FLAG(space_before_assertion_paren);
  STYLE_FROM_FLAG(space_before_declaration_paren);
  STYLE_FROM_FLAG(space_before_modport_paren);
  STYLE_FROM_FLAG(space_before_instance_paren);
  STYLE_FROM_FLAG(reindent_block_comments);
  STYLE_FROM_FLAG(macro_continuation_indent);
  STYLE_FROM_FLAG(remove_trailing_whitespace);
  STYLE_FROM_FLAG(preserve_comment_trailing_whitespace);
  STYLE_FROM_FLAG(alignment_group_boundary);
  STYLE_FROM_FLAG(blank_line_between_design_units);
  STYLE_FROM_FLAG(blank_line_between_instances);
  STYLE_FROM_FLAG(blank_line_between_compact_instances);
  STYLE_FROM_FLAG(blank_line_between_procedural_blocks);
  STYLE_FROM_FLAG(blank_line_between_subprograms);
  STYLE_FROM_FLAG(blank_line_between_typedefs);
  STYLE_FROM_FLAG(blank_line_between_modports);
  STYLE_FROM_FLAG(blank_line_between_declarations_and_statements);

#undef STYLE_FROM_FLAG
}

}  // namespace formatter
}  // namespace verilog
