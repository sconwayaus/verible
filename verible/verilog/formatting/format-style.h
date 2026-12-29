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

#ifndef VERIBLE_VERILOG_FORMATTING_FORMAT_STYLE_H_
#define VERIBLE_VERILOG_FORMATTING_FORMAT_STYLE_H_

#include <iosfwd>
#include <string>
#include <string_view>

#include "verible/common/formatting/align.h"
#include "verible/common/formatting/basic-format-style.h"

namespace verilog {
namespace formatter {

// Placement of columns in groups selected for alignment.
enum class AlignmentColumnMode { kExactColumn, kTabStop };

std::ostream &operator<<(std::ostream &, AlignmentColumnMode);
bool AbslParseFlag(std::string_view text, AlignmentColumnMode *mode,
                   std::string *error);
std::string AbslUnparseFlag(const AlignmentColumnMode &mode);

// Control what breaks alignment groups for module items, statements,
// and class items.
enum class AlignmentGroupBoundary {
  // No additional group splitting (default, current behavior).
  kNone,
  // Blank lines break alignment groups.
  kBlankLines,
  // Separator comment lines (e.g., // ----) break alignment groups.
  kSeparatorComments,
  // Both blank lines and separator comments break alignment groups.
  kBlankLinesAndSeparatorComments,
};

std::ostream &operator<<(std::ostream &, AlignmentGroupBoundary);
bool AbslParseFlag(std::string_view text, AlignmentGroupBoundary *boundary,
                   std::string *error);
std::string AbslUnparseFlag(const AlignmentGroupBoundary &boundary);

// Style parameters that are specific to Verilog formatter
struct FormatStyle : public verible::BasicFormatStyle {
  using AlignmentPolicy = verible::AlignmentPolicy;
  using IndentationStyle = verible::IndentationStyle;

  FormatStyle() { over_column_limit_penalty = 10000; }

  FormatStyle(const FormatStyle &) = default;

  // InitializeFromFlags() [format-style-init.cc] provides flags that are
  // named like these fields and allow configuration on the command line.
  // So field foo here can be configured with flag --foo.

  // TODO(hzeller): some of these are plural, some singular. Come up with
  // a consistent scheme.

  // Emit tabs for indentation and for padding in tab-stop alignment mode.
  bool use_tabs = false;

  int TabWidth() const { return use_tabs ? indentation_spaces : 0; }

  bool AlignWithTabs() const {
    return TabWidth() > 0 &&
           alignment_column_mode == AlignmentColumnMode::kTabStop;
  }

  AlignmentColumnMode alignment_column_mode = AlignmentColumnMode::kExactColumn;

  // Include internal subcolumns (e.g. inside dimensions) in tab-stop placement.
  bool alignment_tab_stop_subcolumns = false;

  // Minimum spaces before a named connection's opening parenthesis when
  // aligned. A negative value selects the default for the column mode.
  int named_connection_minimum_gap = -1;

  int NamedConnectionMinimumGap() const {
    if (named_connection_minimum_gap >= 0) return named_connection_minimum_gap;
    return alignment_column_mode == AlignmentColumnMode::kTabStop ? 1 : 0;
  }

  bool NamedConnectionSpacingEnabled() const {
    return alignment_column_mode == AlignmentColumnMode::kTabStop ||
           NamedConnectionMinimumGap() > 0;
  }

  // Opt-in layout for module/interface instances. Indents are in levels of
  // indentation_spaces, measured from the module type unless stated otherwise.
  bool instance_layout = false;
  bool instance_compact_wildcard_ports = false;
  int instance_module_indent = 0;  // From the enclosing scope.
  int instance_name_indent = 1;
  int instance_parameter_indent = 2;
  int instance_port_indent = 2;
  bool instance_parameter_close_on_new_line = false;
  bool instance_port_close_on_new_line = false;
  bool instance_on_parameter_close_line = false;

  // Opt-in semantic declaration fields. Disabled fields use ordinary token
  // spacing within the preceding aligned column.
  bool declaration_column_alignment = false;
  bool declaration_align_direction = true;
  bool declaration_align_type = true;
  bool declaration_align_packed_dimensions = true;
  bool declaration_align_identifier = true;
  bool declaration_align_assignment = true;

  // Expand modport lists with one entry per line and aligned signal names.
  bool expand_modport_lists = false;

  // Control indentation amount for port declarations.
  IndentationStyle port_declarations_indentation = IndentationStyle::kWrap;

  // Control how named port_declaration (e.g. in modules, interfaces) are
  // formatted.  Internal tests assume these are forced to kAlign.
  AlignmentPolicy port_declarations_alignment = AlignmentPolicy::kAlign;

  // Control how struct and union members are formatted.
  AlignmentPolicy struct_union_members_alignment = AlignmentPolicy::kAlign;

  // Control indentation amount for named parameter assignments.
  IndentationStyle named_parameter_indentation = IndentationStyle::kWrap;

  // Control how named parameters (e.g. in module instances) are formatted.
  // For internal testing purposes, this is default to kAlign.
  AlignmentPolicy named_parameter_alignment = AlignmentPolicy::kAlign;

  // Control indentation amount for named port connections.
  IndentationStyle named_port_indentation = IndentationStyle::kWrap;

  // Control how named ports (e.g. in module instances) are formatted.
  // Internal tests assume these are forced to kAlign.
  AlignmentPolicy named_port_alignment = AlignmentPolicy::kAlign;

  // Control how module-local net/variable declarations are formatted.
  // Applies in module, generate, interface, and package bodies.
  // Internal tests assume these are forced to kAlign.
  AlignmentPolicy module_net_variable_alignment = AlignmentPolicy::kAlign;

  // Control how various assignment statements should be aligned.
  // Applies in module, generate, interface, and package bodies.
  // This covers: continuous assignment statements,
  // blocking, and nonblocking assignments.
  // Internal tests assume these are forced to kAlign.
  AlignmentPolicy assignment_statement_alignment = AlignmentPolicy::kAlign;

  // Keep normal spacing after assign while aligning the assignment operator.
  bool assign_keyword_single_space = false;

  // Control how assignments in enumerations should be aligned.
  AlignmentPolicy enum_assignment_statement_alignment = AlignmentPolicy::kAlign;

  // Control indentation amount for formal parameter declarations.
  IndentationStyle formal_parameters_indentation = IndentationStyle::kWrap;

  // Control how formal parameters in module/interface/class headers
  // (inside #(...)) are formatted.  For parameter/localparam
  // declarations in module, generate, interface, and package bodies,
  // see parameter_declaration_alignment.
  // Internal tests assume these are forced to kAlign.
  AlignmentPolicy formal_parameters_alignment = AlignmentPolicy::kAlign;

  // Control how parameter/localparam declarations are formatted.
  // Applies in module, generate, interface, and package bodies.
  // Class body parameter declarations are not affected.
  // For formal parameters in #(...) headers, see formal_parameters_alignment.
  // Internal tests assume these are forced to kAlign.
  AlignmentPolicy parameter_declaration_alignment = AlignmentPolicy::kAlign;

  // Control how class member variables are formatted.
  // Internal tests assume these are forced to kAlign.
  AlignmentPolicy class_member_variable_alignment = AlignmentPolicy::kAlign;

  // Control how case items are formatted.
  // Internal tests assume these are forced to kAlign.
  AlignmentPolicy case_items_alignment = AlignmentPolicy::kAlign;

  // Use a single space between case item colons and same-line bodies.
  // Overrides case_items_alignment except when explicitly set to kPreserve.
  bool case_item_body_single_space = false;

  // Control how distribution items are formatted.
  // Internal tests assume these are forced to kAlign.
  AlignmentPolicy distribution_items_alignment = AlignmentPolicy::kAlign;

  bool port_declarations_right_align_packed_dimensions = false;
  bool port_declarations_right_align_unpacked_dimensions = false;

  // Control what breaks alignment groups for module items, statements,
  // and class items.
  AlignmentGroupBoundary alignment_group_boundary =
      AlignmentGroupBoundary::kNone;

  // At this time line wrap optimization is problematic and risks ruining
  // otherwise reasonable code.  When set to false, this switch will make the
  // formatter give-up and leave code as-is in cases where it would otherwise
  // attempt to do line wrap optimization.  By doing nothing in those cases, we
  // reduce the risk of harming already decent code.
  bool try_wrap_long_lines = true;
  bool expand_coverpoints = true;

  // Compact binary expressions inside indexing / bit selection operators
  bool compact_indexing_and_selections = true;

  // Keep/insert a space before '#' in a parameterized class typedef
  bool class_parameter_space = false;

  // Insert a space before the colon in named block and declaration end labels.
  bool space_before_named_block_colon = true;

  // Split with a \n end and else clauses
  bool wrap_end_else_clauses = false;

  // Spacing before the opening parenthesis in selected syntax contexts.
  // Defaults retain the existing spacing in each context.
  bool space_before_control_paren = true;
  bool space_before_assertion_paren = true;
  bool space_before_declaration_paren = true;
  bool space_before_modport_paren = false;
  bool space_before_instance_paren = true;

  // Insert blank lines at selected section boundaries.
  bool blank_line_between_design_units = false;
  bool blank_line_between_instances = false;
  // When separating instances, also separate adjacent single-line instances.
  bool blank_line_between_compact_instances = true;
  bool blank_line_between_procedural_blocks = false;
  bool blank_line_between_subprograms = false;
  bool blank_line_between_typedefs = false;
  bool blank_line_between_modports = false;
  bool blank_line_between_declarations_and_statements = false;

  // Shift continuation lines of multiline block comments with the opener.
  bool reindent_block_comments = false;

  // Continuation indentation of multiline macro definitions in indentation
  // levels relative to the directive. Negative values preserve existing text.
  int macro_continuation_indent = -1;

  // Remove trailing spaces and tabs on enabled lines.
  bool remove_trailing_whitespace = false;

  // Retain trailing whitespace inside comments when cleanup is enabled.
  bool preserve_comment_trailing_whitespace = true;

  // -- Note: When adding new fields, add them in format-style-init.cc

  // TODO(fangism): introduce the following knobs:
  //
  // Unless forced by previous line, starting a line with a comma is
  // generally discouraged.
  // int break_before_separator_penalty = 20;

  // TODO(fangism): parameter to limit number of consecutive blank lines to
  // preserve between partitions.

  int PortDeclarationsIndentation() const {
    return port_declarations_indentation == IndentationStyle::kWrap
               ? wrap_spaces
               : indentation_spaces;
  }

  int FormalParametersIndentation() const {
    return formal_parameters_indentation == IndentationStyle::kWrap
               ? wrap_spaces
               : indentation_spaces;
  }

  int NamedParameterIndentation() const {
    return named_parameter_indentation == IndentationStyle::kWrap
               ? wrap_spaces
               : indentation_spaces;
  }

  int NamedPortIndentation() const {
    return named_port_indentation == IndentationStyle::kWrap
               ? wrap_spaces
               : indentation_spaces;
  }

  // -- Note: When adding a new AlignmentPolicy field, add it here
  // and to InitializeFromFlags in format-style-init.cc.
  void ApplyToAllAlignmentPolicies(AlignmentPolicy policy) {
    port_declarations_alignment = policy;
    struct_union_members_alignment = policy;
    named_parameter_alignment = policy;
    named_port_alignment = policy;
    module_net_variable_alignment = policy;
    formal_parameters_alignment = policy;
    parameter_declaration_alignment = policy;
    class_member_variable_alignment = policy;
    case_items_alignment = policy;
    assignment_statement_alignment = policy;
    enum_assignment_statement_alignment = policy;
    distribution_items_alignment = policy;
  }
};

}  // namespace formatter
}  // namespace verilog

#endif  // VERIBLE_VERILOG_FORMATTING_FORMAT_STYLE_H_
