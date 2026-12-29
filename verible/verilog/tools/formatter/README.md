# SystemVerilog Formatter

<!--*
freshness: { owner: 'hzeller' reviewed: '2020-10-07' }
*-->

`verible-verilog-format` is the SystemVerilog formatter tool. You can
get a full set of available flags using the `--helpfull` flag.

For automatic formatting suggestions on github pull requests, there is a
[easy to integrate github action available][github-format-action].

## Usage

```
usage: verible-verilog-format [options] <file> [<file...>]
To pipe from stdin, use '-' as <file>.

  Flags from common/formatting/basic_format_style_init.cc:
    --column_limit (Target line length limit to stay under when formatting.);
      default: 100;
    --indentation_spaces (Each indentation level adds this many spaces.);
      default: 2;
    --line_break_penalty (Penalty added to solution for each introduced line
      break.); default: 2;
    --line_terminator (Line terminator. The 'auto' option chooses the output
      depending on the observed input. The explicit choice CR or CRLF fixes the
      output line terminator.); default: auto;
    --over_column_limit_penalty (For penalty minimization, this represents the
      baseline penalty value of exceeding the column limit. Additional penalty
      of 1 is incurred for each character over this limit); default: 100;
    --wrap_spaces (Each wrap level adds this many spaces. This applies when the
      first element after an open-group section is wrapped. Otherwise, the
      indentation level is set to the column position of the open-group
      operator.); default: 4;

  Flags from verilog/formatting/format_style_init.cc:
    --alignment_column_mode (Place aligned columns: {exact-column,tab-stop}.
      Tab stops use indentation_spaces and are measured from the start of the
      line.); default: exact-column;
    --alignment_tab_stop_subcolumns (Round internal alignment subcolumns,
      including those inside packed and unpacked dimensions, to tab stops when
      alignment_column_mode=tab-stop.); default: false;
    --assign_keyword_single_space (Keep one space after assign in simple
      continuous assignments while retaining assignment operator alignment.);
      default: false;
    --assignment_statement_alignment (Format various assignments in
      module, generate, interface, and package bodies:
      {align,flush-left,preserve,infer}); default: infer;
    --blank_line_between_compact_instances (When blank_line_between_instances
      is enabled, also separate adjacent single-line instance declarations.);
      default: true;
    --blank_line_between_design_units (Insert a blank line between design units.);
      default: false;
    --blank_line_between_instances (Insert a blank line between module instance
      declarations.); default: false;
    --blank_line_between_procedural_blocks (Insert a blank line between
      procedural blocks.); default: false;
    --blank_line_between_subprograms (Insert a blank line between function and
      task declarations.); default: false;
    --blank_line_between_typedefs (Insert a blank line between typedef
      declarations.); default: false;
    --blank_line_between_modports (Insert a blank line between modport
      declarations.); default: false;
    --blank_line_between_declarations_and_statements (Insert a blank line between
      declaration and implementation sections.); default: false;
    --case_item_body_single_space (Use a single space after case item colons
      before same-line bodies. Overrides case_items_alignment=align or infer;
      preserve keeps original spacing.); default: false;
    --case_items_alignment (Format case items:
      {align,flush-left,preserve,infer}); default: infer;
    --class_member_variable_alignment (Format class member variables:
      {align,flush-left,preserve,infer}); default: infer;
    --class_parameter_space (If true, keep/insert a space
      before '#' in a class parameterized typedef, e.g. "typedef
      my_class #(.P(P)) my_class_t;". If false (default), no space is
      inserted, matching the IEEE convention used for parameterized class
      instantiations, e.g. "type#(params...)::method(...)".); default: false;
    --compact_indexing_and_selections (Use compact binary expressions inside
      indexing / bit selection operators); default: true;
    --declaration_column_alignment (Use semantic declaration columns with
      compact dimensions and indent inherited names under the preceding
      declaration.); default: false;
    --declaration_align_direction (Align direction and parameter keywords in
      declaration column mode.); default: true;
    --declaration_align_type (Align data types in declaration column mode.);
      default: true;
    --declaration_align_packed_dimensions (Align whole packed dimensions in
      declaration column mode.); default: true;
    --declaration_align_identifier (Align declared identifiers in declaration
      column mode.); default: true;
    --declaration_align_assignment (Align declaration initializer operators
      in declaration column mode.); default: true;
    --distribution_items_alignment (Align distribution items:
      {align,flush-left,preserve,infer}); default: infer;
    --enum_assignment_statement_alignment (Format assignments with enums:
      {align,flush-left,preserve,infer}); default: infer;
    --expand_coverpoints (If true, always expand coverpoints.); default: false;
    --expand_modport_lists (Expand modport lists with one entry per line and
      aligned signal names.); default: false;
    --formal_parameters_alignment (Format formal parameters in module/
      interface/class headers (inside #(...)): {align,flush-left,preserve,infer});
      default: infer;
    --formal_parameters_indentation (Indent formal parameters: {indent,wrap});
      default: wrap;
    --instance_layout (Enable configurable module/interface instance layout,
      expanding even single-port lists.); default: false;
    --instance_compact_wildcard_ports (Keep wildcard-only instance port lists on
      the instance name line when instance_layout is enabled and the list
      fits.); default: false;
    --instance_module_indent (Module type indentation in levels from the
      enclosing scope.); default: 0;
    --instance_name_indent (Split instance name indentation in levels from
      the module type.); default: 1;
    --instance_parameter_indent (Expanded actual parameter indentation in
      levels from the module type.); default: 2;
    --instance_port_indent (Expanded port indentation in levels from the
      module type.); default: 2;
    --instance_parameter_close_on_new_line (Place the instance parameter
      closing parenthesis on its own line.); default: false;
    --instance_port_close_on_new_line (Place the instance port closing
      parenthesis on its own line.); default: false;
    --instance_on_parameter_close_line (Keep the instance name on the
      parameter closing parenthesis line.); default: false;
    --macro_continuation_indent (Indent multiline macro continuations by this
      many indentation levels relative to the directive. Negative values
      preserve the existing indentation.); default: -1;
    --module_net_variable_alignment (Format net/variable declarations
      in module, generate, interface, and package bodies:
      {align,flush-left,preserve,infer}); default: infer;
    --named_parameter_alignment (Format named actual parameters:
      {align,flush-left,preserve,infer}); default: infer;
    --named_connection_minimum_gap (Minimum spaces before '(' in aligned named
      parameters and ports. A negative value selects 0 for exact-column or 1
      for tab-stop.); default: -1;
    --named_parameter_indentation (Indent named parameter assignments:
      {indent,wrap}); default: wrap;
    --named_port_alignment (Format named port connections:
      {align,flush-left,preserve,infer}); default: infer;
    --named_port_indentation (Indent named port connections: {indent,wrap});
      default: wrap;
    --parameter_declaration_alignment (Format parameter/localparam declarations
      in module, generate, interface, and package bodies:
      {align,flush-left,preserve,infer}); default: infer;
      NOTE: class body parameter declarations are NOT affected.
    --port_declarations_alignment (Format port declarations:
      {align,flush-left,preserve,infer}); default: infer;
    --port_declarations_indentation (Indent port declarations: {indent,wrap});
      default: wrap;
    --port_declarations_right_align_packed_dimensions (If true, packed
      dimensions in contexts with enabled alignment are aligned to the right.);
      default: false;
    --port_declarations_right_align_unpacked_dimensions (If true, unpacked
      dimensions in contexts with enabled alignment are aligned to the right.);
      default: false;
    --space_before_control_paren (Space before parentheses of if, case, casex,
      casez, for, foreach, repeat, while and wait); default: true;
    --space_before_assertion_paren (Space before immediate and concurrent
      assertion parentheses, including disable iff); default: true;
    --space_before_declaration_paren (Space between a module, interface or
      program name and its port list); default: true;
    --space_before_modport_paren (Space between a modport name and its port
      list); default: false;
    --space_before_instance_paren (Space between a module/interface instance
      name or array dimensions and its port list); default: true;
    --space_before_named_block_colon (Insert a space before the colon in
      named block and declaration end labels, e.g. "begin : label",
      "join : label" and "endmodule : m". If false, omit the space before
      the colon.); default: true;
    --reindent_block_comments (Shift continuation lines of multiline block
      comments with the opener, preserving their relative layout.);
      default: false;
    --preserve_comment_trailing_whitespace (Preserve trailing whitespace
      inside comments when remove_trailing_whitespace is enabled.);
      default: true;
    --remove_trailing_whitespace (Remove trailing spaces and tabs on
      formatting-enabled lines.); default: false;
      Set preserve_comment_trailing_whitespace=false to also clean line
      comments and interior lines of block comments. Cleanup preserves
      disabled ranges, literal and unexpanded macro tokens, and whitespace
      whose removal would create a line continuation. Line endings follow
      the line_terminator setting.
    --struct_union_members_alignment (Format struct/union members:
      {align,flush-left,preserve,infer}); default: infer;
    --try_wrap_long_lines (If true, let the formatter attempt to optimize line
      wrapping decisions where wrapping is needed, else leave them unformatted.
      This is a short-term measure to reduce risk-of-harm.); default: false;
    --use_tabs (Use tabs for indentation and wrapping, and for alignment
      padding in tab-stop mode. Tab width is indentation_spaces.); default: false;
    --wrap_end_else_clauses (Split end and else keywords into separate lines);
      default: false;
    --alignment_group_boundary (Control what breaks alignment groups for module
      items, statements, and class items: {none,blank-lines,separator-comments,
      blank-lines-and-separator-comments}); default: none;

  Flags from verilog/tools/formatter/verilog_format.cc:
    --failsafe_success (If true, always exit with 0 status, even if there were
      input errors or internal errors. In all error conditions, the original
      text is always preserved. This is useful in deploying services where
      fail-safe behaviors should be considered a success.); default: true;
    --i (Alias for --inplace.); default: false;
    --inplace (If true, overwrite the input file on successful conditions.);
      default: false;
    --lines (Specific lines to format, 1-based, comma-separated, inclusive N-M
      ranges, N is short for N-N. By default, left unspecified, all lines are
      enabled for formatting. (repeatable, cumulative)); default: ;
    --max_search_states (Limits the number of search states explored during line
      wrap optimization.); default: 100000;
    --show_equally_optimal_wrappings (If true, print when multiple optimal
      solutions are found (stderr), but continue to operate normally.);
      default: false;
    --show_inter_token_info (If true, along with show_token_partition_tree,
      include inter-token information such as spacing and break penalties.);
      default: false;
    --show_largest_token_partitions (If > 0, print token partitioning and then
      exit without formatting output.); default: 0;
    --show_token_partition_tree (If true, print diagnostics after token
      partitioning and then exit without formatting output.); default: false;
    --stdin_name (When using '-' to read from stdin, this gives an alternate
      name for diagnostic purposes. Otherwise this is ignored.);
      default: "<stdin>";
    --verbose (Be more verbose.); default: false;
    --verify_convergence (If true, and not incrementally formatting with
      --lines, verify that re-formatting the formatted output yields no further
      changes, i.e. formatting is convergent.); default: true;
```

### Parenthesis spacing

The five `space_before_*_paren` flags can be set independently. For example,
`--space_before_control_paren=false` formats `if (en)` as `if(en)`, including
conditions in generate constructs and constraints. Use
`--space_before_modport_paren=true` to format `modport source(` as
`modport source (`. All five flags default to legacy spacing.

The declaration option applies to module, interface and program names directly
followed by a port list. The instance option also applies to arrayed instances.
Parameter delimiters (`#(` and `) (`), named connections (`.a(a)`), built-in
primitive gates, calls, casts and event controls retain their existing spacing.
Whitespace required after an escaped identifier is always preserved. For
deferred immediate assertions using `#0`, the default assertion option retains
the input spacing after `#0`, and `false` removes it.

## Tab indentation

Set `--use_tabs=true` to emit literal tabs for indentation, including wrapped
lines. Set your editor's tab width to `--indentation_spaces`. With a width of
four, six columns of indentation take one tab and two spaces.

With `--alignment_column_mode=tab-stop`, the formatter also uses tabs for
alignment padding. Each tab advances to the next stop measured from the start
of the line. For example, padding from column 5 to column 10 takes one tab to
column 8 and two spaces. Exact-column alignment and ordinary spacing between
tokens use spaces.

```shell
verible-verilog-format --use_tabs --indentation_spaces=4 --wrap_spaces=8 \
  --alignment_column_mode=tab-stop --assignment_statement_alignment=align design.sv
```

## Exit status

`--failsafe_success` defaults to **true**: even if formatting fails (parse
error, non-convergence, internal error), the tool prints a diagnostic and still
exits 0, leaving the original text intact. That is intentional for editor
integrations that should not block saves.

CI and scripts that must fail the job when the formatter cannot format a file
should pass `--failsafe_success=false`. Then `verible-verilog-format` exits
non-zero on those errors.

## Disabling Formatting {#disable-formatting}

When you want to exempt a range of text from formatting, write:

```
// verilog_format: off
... untouched code ...
// verilog_format: on
```

or

```
/* verilog_format: off */
... untouched code ...
/* verilog_format: on */
```

As a good practice, include a reason why you choose to disable a section.

```
// verilog_format: off  // my alignment is prettier than the tool's

// verilog_format: off  // issue #N: working around.
```

These directives take precedence over `--lines` specifications.

## Reindenting block comments

Enable `--reindent_block_comments` to shift the continuation lines of a
multiline `/* ... */` comment by the change in its opener's column, including
comments that begin after other code. The shift preserves relative indentation,
content, line endings, and whitespace-only lines. Leading tabs in shifted
lines are expanded to spaces using tab stops of `--indentation_spaces` columns.

The interior is preserved when a uniform left shift would cross column zero,
when the opener's column is unchanged, or when additional tokens follow the
closing delimiter on the same line or in the same wrapping partition. Comments
inside opaque macro tokens and comments that overlap disabled formatting ranges
are also preserved.

## Formatting included files

For files that are included as snippets in other contexts, e.g. only statements,
or only module body items, adding a
[parsing mode directive](../../analysis#alternative-parsing-modes) (such as `//
verilog_syntax: parse-as-module-body`) will let the formatter parse and format
such files successfully.

## Interactive Formatting

The formatter is ever a work-in-progress and may not always behave the way a
user would like it to behave. If you wish to review changes introduced by the
formatter and apply them interactively, we've provided a helper script (that is
actually formatter-agnostic) for the job.

```
verible-transform-interactive.sh -- verible-verilog-format -- files...
```

This will run the formatter on the affected files without modifying them
initially, and pass the `diff`-generated patch into a tool
(`verible-patch-tool`) that interactively applies patch hunks.

Answer the \[y/n\] prompts.

The original files will be modified in-place with the elected changes.

For convenience, one could create an alias like:

```
alias verilog-format-interactive='verible-transform-interactive.sh -- verible-verilog-format --'
```

## Incremental Formatting

If you wish to format only changed lines (a.k.a. incremental or partial
formatting), the following tools are provided to assist.

### Git users

`git-verible-verilog-format.sh` (installed along with `verible-verilog-format`)
can be run from within any subdirectory of a Git project. It automatically
detects new and changed lines, and generates the `--lines` flag for each
modified file in your workspace.

From `--help`:

```
git-verible-verilog-format.sh:
Performs incremental file formatting (verible-verilog-format) based on current diffs.
New files explicitly git-add-ed by the user are wholly formatted.

Actions:
  1) Runs 'git add -u' to stage currently modified files to the index.
     To format new files (wholly), 'git add' those before calling this script.
  2) Runs 'git diff -u --cached' to generate a unified diff.
  3) Diff is scanned to determine added or modified lines in each file.
  4) Invokes 'verible-verilog-format --inplace' on all touched or new Verilog files,
     but does not 'git add' so that the changes may be examined and tested.
     Formatting can be easily undone with:
       'git diff | git apply --reverse -'.

usage: git-verible-verilog-format.sh [script options] [-- [verilog_format options]]
  (no positional arguments)
  Run from anywhere inside a git project tree.

script options: (options with arguments can be: --flag=VALUE or --flag VALUE)
  --help | -h : print help and exit
  --verbose | -v : execute verbosely
  --dry-run : stop before running formatter, and print formatting commands
  --formatter TOOL : path to verilog_format binary
       [using: /usr/local/bin/verible-verilog-format]
  -- : stops option processing, and forwards remaining args as flags to the
       underlying --formatter tool.
```

## Incremental Interactive Formatting

In your locally modified client (p4, git) run:

```shell
verible-verilog-format-changed-lines-interactive.sh
```

and follow the prompts.

> NOTE: git and hg users can pass in a different base revision to diff against:
>
> ```shell
> # Diff against the previous revision in hg
> verible-verilog-format-changed-lines-interactive.sh --rev .^
> # Diff against upstream mainline in git
> verible-verilog-format-changed-lines-interactive.sh --rev origin/main
> ```

## Aligned Formatting

There are several sections of code that are eligible for aligned formatting. In
each of these contexts, the user has some control over the alignment behavior.
Without alignment, the default behavior is to flush-left, which respects
indentation and minimum inter-token spacing constraints.

Yet, alignment is not always desired. So how does the formatter know whether or
not the user intended for alignment? It can only examine the original code and
make some judgment.

Consider the following example (module formal parameters):

```
module m #(
  int W,
  type T
);
  ...
endmodule
```

With alignment, this formats to:

```
module m #(
  int  W,
  type T
);
  ...
endmodule
```

When the spacing difference between between aligned and flushed-left formatting
is "sufficiently small", the formatter will align because the small difference
has low risk of compromising readability.

In contrast, aligning the following example _could_ be considered less readable.

original:

```systemverilog
module m #(
  int  W,
  some_long_name T
);
  ...
endmodule
```

aligned:

```systemverilog
module m #(
  int            W,
  some_long_name T
);
  ...
endmodule
```

To detect the above condition, the formatter examines the number of _excess_
spaces (spacing errors) within an alignment group (original vs. flushed-left).
If that value is lower than a threshold, the formatter infers that the author
intended flush-left formatting.

To induce alignment, the author needs to _inject_ four excess spaces _between_
any two tokens in any row in the aligned section, not before first tokens (which
fall under indentation, not alignment). In this example, spaces are deliberately
injected before `W` (but after `W` would work too):

```systemverilog
module m #(
  int      W,
  some_long_name T
);
  ...
endmodule
```

formatted with alignment:

```
module m #(
  int            W,
  some_long_name T
);
  ...
endmodule
```

This also implies that previously aligned code will most likely remain aligned.

Finally, if none of the above conditions hold, the formatter will leave the
original code as-is, preserving all pre-existing spaces.

### Alignment Column Placement

`--alignment_column_mode=exact-column` uses the earliest common column that
satisfies the spacing constraints. With `--alignment_column_mode=tab-stop`,
alignable columns are placed on a grid whose width is `--indentation_spaces`,
measured from the start of the physical line. Padding uses spaces by default.
Enable `--use_tabs` to use tabs up to the last stop and spaces for the remainder.
Right-aligned columns use their right edge. With
`--alignment_tab_stop_subcolumns=true`, the individual subcolumns of composite
fields (including dimensions) also use the grid, and determine the extent of
the composite field. The default is `false`, which retains the existing
internal alignment of composite fields.

The existing per-context alignment policies still select which groups align.
Inference uses the original exact-column spacing heuristics. Groups that would
exceed the column limit after padding fall back to minimum spacing.

For named parameters and ports, `--named_connection_minimum_gap` sets the
minimum number of spaces before the opening parenthesis in aligned connections,
including singleton lists. Its default of `-1` selects zero spaces in
exact-column mode and one space in tab-stop mode. A nonnegative value overrides
that choice, while escaped identifiers retain their required whitespace.
Singleton connections use the physical line's indentation and preceding text
to compute padding, including when the list fits inline.

For example, to align named parameter and port connections on four-space stops:

```shell
verible-verilog-format --indentation_spaces=4 --alignment_column_mode=tab-stop \
  --named_parameter_alignment=align --named_port_alignment=align design.sv
```

With `--assign_keyword_single_space=true`, aligned continuous assignments use
normal spacing for the keyword, optional drive strength, delay and left-hand
side. The assignment operators still align according to the selected column
mode. The option respects `--assignment_statement_alignment` and is disabled
by default.

### Instance Layout

Enable `--instance_layout=true` to expand module and interface instance port
lists, including single connections. Named parameter overrides and multiple
positional overrides are expanded as well. One positional override normally
stays beside the parameter opener, even when its closing parenthesis is on a
separate line. Empty parameter and port lists stay compact.
With four-space indentation, the following example uses the default
instance layout settings and tab-stop alignment for named connections.

```shell
verible-verilog-format --instance_layout=true --indentation_spaces=4 \
  --alignment_column_mode=tab-stop --named_parameter_alignment=align \
  --named_port_alignment=align design.sv
```

```systemverilog
module design;
    leaf #(
            .W  (8))
        u0 (
            .a  (a),
            .y  (y));
    leaf #(8)
        u1 (
            a,
            z);
    leaf u2 (
            .a  (a));
endmodule
```

The four indentation settings use nonnegative levels of `indentation_spaces`.
`instance_module_indent` adds indentation from the enclosing scope, and
`instance_name_indent`, `instance_parameter_indent`, and `instance_port_indent`
are measured from the module type. In declarations with multiple instances,
each instance name starts at the configured instance name indentation.

`instance_parameter_close_on_new_line` and `instance_port_close_on_new_line`
place their respective closing parentheses on separate lines aligned with the
lines that opened the lists. `instance_on_parameter_close_line` keeps the name
of a single parameterized instance on the closing parameter line. A trailing
line comment or preprocessor directive can require a separate line for a
closing delimiter or instance name.

With `--instance_compact_wildcard_ports=true`, a port list containing only
`.*` stays on the instance name line (for example, `leaf u (.*);`) when
it fits within the column limit and no comment or directive requires a
line break. This takes precedence over `instance_port_close_on_new_line`.
Parameter layout, instance name placement and spacing before the opening
parenthesis still apply. Disabled formatting ranges are respected. Explicit
named, positional and mixed port lists retain their normal instance layout.

The instance layout settings take effect when `instance_layout` is enabled.
The existing `named_parameter_alignment`, `named_port_alignment`,
`alignment_column_mode`, and `named_connection_minimum_gap` flags control
padding within named lists. The existing named parameter and port indentation
settings apply outside the new instance layout.


### Declaration Columns

Enable `--declaration_column_alignment=true` to use semantic fields for
alignment of port declarations (including wrapped subprogram arguments),
formal and body parameters, net and variable declarations, class members,
and struct and union members. By default, the formatter uses its existing
declaration alignment style.

Each boolean field option defaults to `true`. These options apply in declaration
column mode, and the direction and identifier options also apply to expanded
modport lists.

| Flag | Aligned field |
| --- | --- |
| `--declaration_align_direction` | Port direction or parameter declaration keyword |
| `--declaration_align_type` | Data type, including signing and net type |
| `--declaration_align_packed_dimensions` | Whole packed dimension sequence |
| `--declaration_align_identifier` | Declared name, including inherited names |
| `--declaration_align_assignment` | Initializer `=` |

Set a field option to `false` to use ordinary spacing after the preceding
field. Later enabled fields can still align. The existing alignment policies
select which declaration groups align, and `--alignment_column_mode` selects
the column placement. Inherited names stay under their declaration's
identifier across line breaks, blank lines and separator comments, including
when `infer` selects compact spacing. A boundary still starts a new alignment
group at the next explicit declaration. Explicit `flush-left` and `preserve`
retain their usual spacing behavior. Dimension contents use ordinary token spacing in this
mode, even if `--alignment_tab_stop_subcolumns` is enabled. The existing
`--port_declarations_right_align_packed_dimensions` and
`--port_declarations_right_align_unpacked_dimensions` flags align whole
dimension sequences by their right edges. Unpacked dimensions otherwise
stay attached to their identifier.

When identifier alignment is enabled and a declaration starts with an inline
attribute, the formatter measures the entire text before each name as one
field for that group. This keeps types and packed dimensions compact and
preserves an attribute attached directly to a type. With four-space tab
stops, the declarations can look like this.

```systemverilog
    (* ramstyle = "M20K" *)word_t   memory[0:WORDS-1];
    logic [32:0]                    offset;
    logic [ADDR_BITS-1:0]           index;
    logic                           address_ok;
```

For example, combine compact types and packed dimensions with identifier
and initializer alignment on four-space tab stops.

```shell
verible-verilog-format --indentation_spaces=4 --alignment_column_mode=tab-stop \
  --declaration_column_alignment=true --declaration_align_type=false \
  --declaration_align_packed_dimensions=false --port_declarations_alignment=align \
  --module_net_variable_alignment=align design.sv
```

```systemverilog
    input logic [7:0]   a,
                        b,
    output logic        valid
```

### Modport Lists

Enable `--expand_modport_lists=true` to expand modport lists, including
single-entry lists. Each entry starts on its own line at one indentation
level beyond the modport header, and the closing `);` occupies a separate
line. Multiple modport items in a single declaration each have a header and
closing line, using `),` between items.

Signal directions and names align using `--alignment_column_mode` and the
`--declaration_align_direction` and `--declaration_align_identifier` field
controls. Directions begin at the row indentation. Disable identifier
alignment for compact spacing. Inherited directions are preserved, and their
names align with the preceding explicit direction when alignment is enabled.
Task/function imports and exports and clocking entries expand in separate
groups. Blank lines and configured separator comments break alignment groups
at the next explicit direction.

```shell
verible-verilog-format --expand_modport_lists=true --indentation_spaces=4 \
  --alignment_column_mode=tab-stop design.sv
```

```systemverilog
    modport sink(
        input   valid,
                data,
                clk,
        output  ready
    );
```

### Alignment Group Boundaries

By default, an aligned section (e.g. a block of module items, statements, or
class items) is treated as a single alignment group, even when the code is
visually divided into logically separate sub-sections. This means the formatter
aligns across blank lines and separator comments, which is not always desired.

For example, given:

```systemverilog
logic a;
logic [31:0] data;

// ----
logic en;
logic [7:0] count;
```

the default behavior treats all four declarations as one group and aligns the
second sub-section to the width of the first:

```systemverilog
logic        a;
logic [31:0] data;

// ----
logic        en;
logic [7:0]  count;
```

The `--alignment_group_boundary` flag lets you break alignment groups at
section boundaries so each sub-section is aligned independently:

*   `none` (default): no additional splitting; the whole section is one group.
*   `blank-lines`: a blank line starts a new alignment group.
*   `separator-comments`: a separator comment starts a new alignment group. A
    separator comment is a `//` comment on its own line whose text contains a
    run of four or more consecutive identical "divider" characters (any
    non-alphanumeric, non-whitespace character). The run may be surrounded by
    caption text, so all of `// ----`, `// ====`, `/////`, and
    `// ------ section heading ------` count. A trailing comment after code on
    the same line does not count.
*   `blank-lines-and-separator-comments`: both blank lines and separator
    comments start a new alignment group.

With `--alignment_group_boundary=separator-comments`, the separator comment
ends the first group so each sub-section is aligned to its own width:

```systemverilog
logic        a;
logic [31:0] data;

// ----
logic       en;
logic [7:0] count;
```

This applies to module items, statements, and class items.

### Section spacing

The seven `--blank_line_between_*` Boolean options are independent and default
to `false`. Enable them to insert an empty line between adjacent items in the
same enclosing scope.

| Option | Boundary |
| --- | --- |
| `--blank_line_between_design_units` | Modules, interfaces, programs, packages and classes |
| `--blank_line_between_instances` | Separate module instantiation declarations (comma-separated instance lists stay together) |
| `--blank_line_between_procedural_blocks` | `always` (including `always_comb`, `always_ff` and `always_latch`), `initial` and `final` blocks |
| `--blank_line_between_subprograms` | Functions, tasks and class constructors, including method prototypes |
| `--blank_line_between_typedefs` | Consecutive `typedef` declarations |
| `--blank_line_between_modports` | Consecutive modport declarations |
| `--blank_line_between_declarations_and_statements` | Changes between parameter/import, typedef, data declaration, modport, subprogram, instance, procedural block, continuous assignment, clocking, constraint, covergroup and executable statement sections |

Set `--blank_line_between_compact_instances=false` to suppress new blank lines
between adjacent single-line module or interface instantiation declarations
when `--blank_line_between_instances=true`. Any boundary involving a multiline
instance still receives a blank line. Compactness is measured after formatting,
including wrapping of parameters and ports. The exception defaults to off
(`true` preserves the normal separation behavior).

Existing blank lines are preserved. Trailing comments stay with the preceding
item, and leading comments and attributes stay with the following item.
Preprocessor directives form boundaries, so spacing is applied within each
conditional branch. The options respect disabled formatting ranges and the
selected line terminator.

## Multiline macro indentation

Use `--macro_continuation_indent=5 --indentation_spaces=4` to indent
continuations 20 spaces from the formatted `` `define `` directive column.
The least-indented nonempty continuation line is moved to that offset, and
other continuation lines retain their relative indentation. The initial line
of the macro body, continuation backslashes and internal line endings are
preserved. A negative value (the default, `-1`) preserves body indentation.

Continuation lines are checked individually when the body contains
expansion-sensitive whitespace, including macro arguments, token concatenation,
macro quoting, multiline strings and comments. Sensitive lines retain their original indentation. Tabs in continuation
indentation are measured on the `indentation_spaces` tab-stop grid and replaced
with spaces when safe. If the least-indented line cannot safely move, the
body is preserved. Macros intersecting disabled formatting ranges retain
their body indentation.

## Failsafe Behavior

_A formatter must not corrupt data._

On rare conditions, you may observe that the formatter leaves the original code
untouched. You may have encountered a fail-safe condition, in which the
formatter conservatively gives up to keep your code from being corrupted. This
can happen for one of several reasons.

### Syntax Errors

On failure to lex/parse, the formatter gives up because it doesn't have a syntax
tree to work with.

### Internal Verification

Before outputting the formatted result, several properties are checked:

*   **Equivalence**: The output is lexically equivalent to the input, meaning
    that only whitespace between tokens may have changed, along with the
    exact indentation changes requested by `--reindent_block_comments`. For
    example, if two identifiers accidentally got merged together into one (by
    removing spaces between them), this check would fail. Lexical equivalence
    also implies that the output is still parseable.
*   **Convergence**: Re-formatting the _output_ results in no further changes.
    This property is particularly important when the formatter is used to
    _check_ that a file is formatted properly. Without convergence, such a check
    would fail after formatting, potentially asking the user to run formatting
    two or more times. Note that this requirement is stricter than _eventual
    convergence_, which allows multiple iterations before reaching a
    fixed-point.

### Internal Limits

If an optimization such as line-wrapping optimization fails to complete within
time resource limits, then the formatter also gives up to avoid hanging.

### Fatal Error

If the formatter crashes for any other reason, it will leave the original file
intact. The formatter does not attempt to open any file for writing in-place
until all formatting calculations have been done and internal verifications
pass.

[github-format-action]: https://github.com/chipsalliance/verible-formatter-action
