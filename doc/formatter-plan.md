# SystemVerilog formatting guide and branch plan

This is a design for review. Only flags in the [formatter CLI guide](../verible/verilog/tools/formatter/README.md)
or identified below as tested are available today. Keep the
[current flag file](../verible/verilog/tools/formatter/formatter-baseline/.verible-format.rules)
as the reference for reproducing the baseline.

## Agreed design

All new features are opt-in. Existing CLI flags and their defaults retain
their behavior unless the user enables a new option. The fork's preferred
settings will be recorded in its own flag file once implemented.

By default, use spaces for padding on tab stops measured from the start of each line.
The stop width follows `indentation_spaces`. Support this for every existing
alignable context and for the new alignment contexts in this plan.

With `--use_tabs=true`, use literal tabs for indentation and wrapping. In
`tab-stop` mode, also use tabs for alignment padding. Use spaces for the
remaining columns after the last full stop and for exact-column padding.

Use a global column placement mode independently of the existing alignment
policies. The preferred profile selects tab stops, and each existing policy
continues to decide whether its group aligns. Exact CLI flag spellings in
this guide are design proposals.

## What the examples establish

The [input](../verible/verilog/tools/formatter/formatter-corpus),
[baseline](../verible/verilog/tools/formatter/formatter-baseline) and
[expected](../verible/verilog/tools/formatter/formatter-expected) trees each
contain 27 SystemVerilog files across 23 categories. The rules files in the
last two trees are identical. Using the local Verible binaries, all 26 valid
inputs reproduced the baseline byte for byte. All 26 corresponding baseline
and expected files parsed. All 27 expected files differ from baseline.

Keep the 200-column limit, four-space indentation, eight-space continuation,
automatic line endings, compact indexing and existing line-break penalties
as the starting point. Keep blank lines and separator comments as alignment
boundaries where supported. Creating blank lines is a separate decision.

### What current flags can do

Tests on the original inputs produced these results with overrides applied
after the flag file.

| Override | Result |
| --- | --- |
| `--case_items_alignment=flush-left` | Matches the single space after case labels in `06_control_flow/case.sv`. The space before the selector still needs a separate rule. |
| `--named_parameter_indentation=wrap` | Moves `.W` to the same eight-space offset as the ports in example 12. The closing delimiters stay on separate lines. |
| `--named_parameter_alignment=align --named_port_alignment=align` | Still produces `.W(8)` and `.a(a)`. A minimum gap must also apply to a one-row group. |
| `--formal_parameters_alignment=align --port_declarations_alignment=align` | Lines up the equals signs and port names in `01_modules/ansi.sv`, but at different columns from the target. In `12`, inherited `z` stays at the left margin of the list. |
| `--module_net_variable_alignment=align` | Pads dimensions in `02_declarations/arrays.sv`, including `[ 7:0]`. The target moves only the identifier and keeps `mem[0:N-1]` intact. |

### Alignment policy and column placement

The existing policies control whether the formatter aligns a group.

| Existing policy | Meaning |
| --- | --- |
| `align` | Attempt alignment even for previously unaligned input. |
| `infer` | Infer alignment, flush-left or preservation from original spacing. |
| `flush-left` | Use normal minimum token spacing without column alignment. |
| `preserve` | Preserve the original spacing of the group. |

The agreed global `--alignment_column_mode={exact-column,tab-stop}`, defaulting
to `exact-column`, controls where aligned columns land. For example, at
four-space indentation with a minimum gap of one, exact-column and tab-stop
placement differ when the longest name ends between stops.

```systemverilog
    // exact-column
    .abc (a),
    .d   (b)

    // tab-stop
    .abc    (a),
    .d      (b)
```

Here the longest name ends at offset 8, and the earliest common parenthesis
is at 9. The next four-space stop is 12. With a separate column mode, a
group using `infer` still might choose flush-left or preserve. Set a group
to `align` to request alignment regardless of its original whitespace.

Keep inference based on the existing alignment heuristics before rounding
the selected columns. Apply the selected placement mode when a group
chooses alignment. A group that chooses flush-left or preservation keeps
the corresponding spacing policy.

The preferred instance profile explicitly selects alignment for named
parameters and ports, including single-row lists.

```ini
--alignment_column_mode=tab-stop
--named_parameter_alignment=align
--named_port_alignment=align
```

The column-placement mode applies to all other alignable groups as well.
Their existing per-context policies and the new declaration field controls
determine which columns align.

Changing `--alignment_column_mode` affects the following contexts whenever
their columns are aligned.

* Module port declarations and named port and parameter connections.
* Formal parameter lists and body-level parameter/localparam declarations.
* Net and variable declarations, struct and union members, and class members.
* Continuous, blocking and nonblocking assignments.
* Enum assignments, case items and constraint distribution items.
* Modport signal lists when modport expansion and identifier alignment are enabled.

For named port connections, the default minimum gap also depends on the
column mode. The following outputs were verified with four-space indentation
and `--named_port_alignment=align`.

```systemverilog
        // tab-stop
        .clk        (clk),
        .reset_n    (reset_n)

        // exact-column
        .clk    (clk),
        .reset_n(reset_n)
```

### Single space after continuous assignment keywords

With four-space indentation, tab-stop mode places the left-hand side of a
grouped continuous assignment at offset 12 from the start of the line.
The six-character `assign` keyword starts at offset 4, so normal one-space
separation would place the identifier at offset 11. Rounding to the next
tab stop produces two spaces after `assign`, as shown in the current output.

```systemverilog
    assign  imem.req_ready  = !probe_reset && (!fetching || imem.rsp_valid) && (fast_fetch || cycle[1:0] != 2'b10);
    assign  imem.rsp_valid  = fetching && fetch_delay == 0;
    assign  imem.rsp_error  = fetch_addr >= 32'd64;
    assign  imem.rsp_data   = instructions[fetch_addr[5:2]];
```

The locally built formatter reproduces this output with
`--assignment_statement_alignment=align --alignment_column_mode=tab-stop`.
Selecting `exact-column` removes the extra space and changes column placement
throughout the formatter. Selecting `--assignment_statement_alignment=flush-left`
removes assignment operator alignment throughout continuous, blocking and
nonblocking assignment groups.

The implemented opt-in `--assign_keyword_single_space=true` option defaults to
`false`. For simple continuous assignments, use normal single-space
separation between `assign` and the left-hand side while continuing to align
the `=` column according to the selected column mode and assignment alignment
policy. The desired tab-stop output uses a single space before each identifier
and keeps the assignment operators at offset 28 in this example.

```systemverilog
    assign imem.req_ready   = !probe_reset && (!fetching || imem.rsp_valid) && (fast_fetch || cycle[1:0] != 2'b10);
    assign imem.rsp_valid   = fetching && fetch_delay == 0;
    assign imem.rsp_error   = fetch_addr >= 32'd64;
    assign imem.rsp_data    = instructions[fetch_addr[5:2]];
```

Implemented on `format_tab_stops` at `9d9bbc8c` and `5b00602c` in
`AssignmentColumnSchemaScanner` in Verilog `align.cc`. Plain assignments and
assignments with drive strengths or delays use normal spacing before their
left-hand sides and share the aligned `=` column. The option respects explicit
preservation, disabled formatting ranges and the existing alignment decision
made by `infer`, recognizing the already-aligned new layout on a second pass.
Tests cover drive strengths, delays, comments, escaped identifiers,
concatenations, mixed groups, both column modes, column-limit fallback and
unrelated alignment contexts. All 25 requested Bazel test targets and all 26
valid corpus files passed default and enabled-option verification.

### Review the fixtures before using exact comparisons

Comparing raw lexer token kinds and spellings, excluding whitespace tokens,
originally found three differences between valid inputs and expected output. All valid
baseline token streams matched the inputs.

* [11_interfaces](../verible/verilog/tools/formatter/formatter-expected/11_interfaces/interface.sv)
  originally added `input` before both `data` and `clk` in `sink`. The
  agreed fixture retains the inherited direction once and aligns the
  remaining identifiers underneath `valid`. A separate lint task already
  covers requiring explicit directions on individual signals.
* [13_preprocessor](../verible/verilog/tools/formatter/formatter-expected/13_preprocessor/macros.sv)
  changes whitespace **inside** a `PP_define_body` token. Treat macro
  continuation indentation separately from ordinary statements.
* [14_comments](../verible/verilog/tools/formatter/formatter-expected/14_comments/comments.sv)
  moves the interior lines of a `TK_COMMENT_BLOCK` with its opener.
  Preserve the relative indentation and the Unicode diagram.

The original expected files contain trailing spaces (01 non-ANSI, 09, 11,
12, 17 collections, 19, 21 and 22). The cleanup option below covers these
spaces, including the one after `leaf #(8)`. Review exact fixture columns
after choosing alignment policies. Update assertion line-break expectations
and remove time declaration padding where those were the only requested
changes.
Keep `23_edge_cases/incomplete.sv` as a syntax-error test. Its edited
`if(` cannot be verified by normal formatting of a valid parse.

## Parentheses and statement spacing

Use five independent spacing switches, each supporting the current behavior
and the desired spacing. Match syntax contexts in the token annotator.

| Context | Proposed switch | Examples |
| --- | --- | --- |
| Conditions and loops | `space_before_control_paren` | `if(en)`, `case(op)`, `for(int i …)`, `foreach(dynamic_array[i])`, `repeat(3)` |
| Assertions | `space_before_assertion_paren` | `disable iff(!rst_n)`, `assert property(handshake)`, `cover property(@(posedge clk) …)` |
| Declaration headers | `space_before_declaration_paren` | `module legacy(`, `interface tb_if(`, `program automatic stimulus(` |
| Modport headers | `space_before_modport_paren` | `modport source(` |
| Instance port lists | `space_before_instance_paren` | `leaf u0 (` or `leaf u0(` |

Keep the instance spacing independent of named connection padding. Retain
spacing for `module leaf #(`, `) (`, `always_ff @(` and `max(a, b)`
according to their existing rules.

Test generate and constraint conditions as well as procedural code.
Add negative tests for calls, casts, event controls, comments, escaped
identifiers and macro invocations. Check `while`, `wait`, `casex` and
`casez` scope explicitly before extending beyond the examples.

### Space before module and interface instance port lists

The existing `--space_before_instance_paren=false` setting removes the space
between a module or interface instance name and its opening parenthesis,
including empty port lists. The locally built formatter produced the
following instance formatting with the flag set to `false` and automatic
instance separation disabled in both legacy and new instance layout modes.

```systemverilog
    rv32i_imem_interface imem();
    rv32i_dmem_interface dmem();
```

The flag is implemented on `format_paren_spacing` and defaults to `true`.
Select `false` in the preferred formatter profile. Use
`format_paren_spacing` for any regression coverage of empty interface port
lists. The existing setting also covers explicit port connections and
instance arrays. The `space_before_declaration_paren` flag separately
controls module and interface definition headers.

## Instantiation layout

[Example 12](../verible/verilog/tools/formatter/formatter-expected/12_module_instantiation/instances.sv)
shows two instances inside a module. The first uses named connections,
the second positional connections. The ANSI **declaration** of `leaf`
still closes its lists on separate lines.

```systemverilog
    leaf #(
            .W  (8))
        u0 (
            .a  (a),
            .y  (y));

    leaf #(8)
        u1 (
            a,
            z);
```

Unparameterized instances keep the module and instance names on one line.
Expand port lists even for a single connection when the new style is enabled,
unless the compact wildcard-only option below applies.

```systemverilog
    leaf u0 (
            .a  (a),
            .y  (y));
    leaf u1 (
            .a  (a));
```

These are design names and preferred values for the new instance style.
Use legacy behavior by default for the formatter as a whole.

| Setting | Default | Behavior |
| --- | --- | --- |
| `alignment` | `tabStop` | Use the global `alignment_column_mode` for the opening `(` within each aligned named list. `exact-column` uses the earliest common column that satisfies the gap. |
| `minimumGap` | `1` | Minimum spaces after each connection name, including the longest. |
| `moduleIndent` | `0` | Extra levels beyond the enclosing scope for the module type. |
| `instanceIndent` | legacy | Indentation of an instance name when it begins a line. Current output keeps the name on the parameter-close line or module-type line. Retain legacy indentation by default, and use a one-level offset in the preferred split layout. |
| `parameterIndent` | `2` | Levels from the module type to expanded parameter rows. |
| `portIndent` | `2` | Levels from the module type to expanded port rows, independent of the instance name. |
| `parameterCloseOnNewLine` | `false` | Attach the outer `)` to the final parameter. True breaks before it and aligns it with the line that opened the list. |
| `portCloseOnNewLine` | `false` | Attach `);` to the final port. True breaks before it and aligns it with the line that opened the list. |
| `instanceOnParameterCloseLine` | `false` | Break before the instance name. True keeps it after the outer `)` with one space. |

For a named last parameter, the two parameter switches give four distinct
boundaries. The symbol ↵ denotes a line break.

| Separate close | Same-line instance | Boundary |
| --- | --- | --- |
| false | false | `.W  (8)) ↵ u0 (` |
| false | true | `.W  (8)) u0 (` |
| true | false | `.W  (8) ↵ ) ↵ u0 (` |
| true | true | `.W  (8) ↵ ) u0 (` |

When both closes use separate lines, align them with the respective
opening lines, as agreed.

```systemverilog
    leaf #(
            .W  (8)
    )
        u0 (
            .a  (a),
            .y  (y)
        );
```

Exercise each row with both port-close settings. A trailing `//` must
force a safe newline before any following delimiter. Keep positional
arguments in order and never synthesize parentheses for `.name` or `.*`.

### Compact wildcard-only port lists

Update the existing `format_instance_layout` branch, based on
`format_tab_stops`, with `--instance_compact_wildcard_ports=true`. The new
boolean defaults to `false` and takes effect with `--instance_layout=true`.
Keep a port list consisting solely of `.*` on the instance name's line.
With the option enabled, the desired output is

```systemverilog
    rv32i_soc dut (.*);

    rv32i_soc other (
            .clk    (clk),
            .reset  (reset));

    rv32i_soc mixed (
            .clk    (clk),
            .*);
```

The compact wildcard list takes precedence over
`instance_port_close_on_new_line`. Respect `space_before_instance_paren`,
the existing parameter and instance-name layout, and the column limit.
Keep the existing expanded layout if comments or preprocessor directives
require a line break. Explicit named connections, positional connections,
mixed lists containing `.*`, and ANSI module declarations retain their
existing formatting.

Extend `formatter_module_test.cc` to cover the flag off and on, parameterized
and unparameterized instances, multiple instances, single explicit named
connections, positional connections, mixed lists, ANSI module declarations,
both port-close settings, column limits, comments, directives, disabled
ranges, and second-pass idempotence. Wire the flag through
`format-style.h` and `format-style-init.cc` and document it in the formatter
CLI guide. Run the branch verification below before integrating into
`my_master`.

### How to check a tab stop

Measure from the start of the physical line. With four-space stops and a
gap of one, a dot at offset 12 followed by `W` ends just before offset 14.
The earliest legal opening parenthesis is at 15. The first eligible stop
is 16, giving `.W  (8)`. For `.ab`, one space already reaches 16.
For `.abc`, the gap pushes the target to 17, so use 20. Pad every
eligible row to the same target, computing parameters and ports separately.
In `exactColumn` mode the latter group would use 17.

Include indentation and any preceding aligned fields in the calculation.
Check the rounded width including trailing comments against the column limit
before applying padding. Test an empty list, a single row, nested expressions,
empty `.name()` connections, directives, disabled ranges and multiple
instances in a declaration. Preserve the required lexical separator after
escaped identifiers even when a configured gap is zero.

## Declaration alignment

Provide independent alignment controls for direction, data type, packed
dimensions, identifier and assignment columns. Support the new column
placement mode for all alignable constructs. Keep the interior of packed
and unpacked dimensions compact, and retain the existing packed and unpacked
dimension controls. In the new declaration style, always align names that
inherit directions and types under the identifier column of their
declaration, including across line breaks.

```systemverilog
    input logic [7:0]   a,
                        b,
    output logic        valid
```

Review 01, 02, 03–06, 10–15, 20, 22 and 23. Under the new style, update
07 and 16 to align inherited identifiers too. The expected files currently
include a mix of compact and padded direction/type columns, and some
identifier columns fall off the four-space grid. Use the selected column
controls to reconcile those fixtures.

## Modports

Expand modports to one signal per line, align their directions and names,
and close with `);` on its own line. Preserve inherited directions.

```systemverilog
    modport sink(
        input   valid,
                data,
                clk,
        output  ready
    );
```

The existing lint-rule task in [TODO.md](../TODO.md) requires each signal
to have an explicit direction on its own line. Implement that separately
so teams can enforce explicit directions through lint while formatting
preserves the original tokens.

## Blank lines

Provide an independent option for each of the following boundaries.
The proposed switches insert an empty line when enabled, and preserve
existing formatter behavior by default. Retain existing blank lines and
keep comments with their associated declarations.

| Proposed switch | Boundary |
| --- | --- |
| `blank_line_between_design_units` | Module and interface declarations |
| `blank_line_between_instances` | Module instances |
| `blank_line_between_procedural_blocks` | Procedural blocks |
| `blank_line_between_subprograms` | Functions and tasks |
| `blank_line_between_typedefs` | Type declarations |
| `blank_line_between_modports` | Modport declarations |
| `blank_line_between_declarations_and_statements` | Declaration and implementation sections |

Test 04, 05, 09–12, 15, 18 and 22, including comments and preprocessing
directives at boundaries.

### Adjacent compact instances

`--blank_line_between_instances=true` currently inserts a blank line between
adjacent module or interface instances, including empty port lists that fit
on a single line. The locally built formatter reproduced this behavior with
both instance layout modes.

```systemverilog
    rv32i_imem_interface imem ();

    rv32i_dmem_interface dmem ();
```

Setting `--blank_line_between_instances=false` suppresses all automatic
instance separation. Existing blank lines are preserved in either mode.

The implemented `--blank_line_between_compact_instances=false` option defaults
to `true` for compatibility. When `blank_line_between_instances` is enabled,
setting the new flag to `false` suppresses automatic blank lines between
two adjacent instance declarations that each occupy a single formatted
line. A boundary involving a multiline instance still receives a blank
line. For example, with the compact-instance exception and
`--space_before_instance_paren=false`, the desired output is

```systemverilog
    rv32i_imem_interface imem();
    rv32i_dmem_interface dmem();

    rv32i_core core(
            .clk    (clk),
            .reset  (reset));
```

Determine compactness from the formatted layout, including empty port
lists, wildcard-only lists, parameterized instances and other single-line
module or interface instances. Preserve existing blank lines and the
existing rules for comments, attributes, preprocessor boundaries and
disabled formatting.

Implemented on `format_section_spacing` at `caab786b`. Section boundaries
are collected after the final wrapping decisions in `formatter.cc`. Tests cover
all four compact/multiline boundary combinations, both option values, existing
blank lines, comment and directive boundaries, column limits and idempotence.
All 25 requested Bazel test targets and all 26 valid corpus files passed default
and enabled-option verification.

## Other accepted formatting rules

| Feature | Proposed behavior |
| --- | --- |
| Case items | Provide a case-item body spacing option that selects legacy behavior or one space after the colon, independently of selector parenthesis spacing. The one-space setting takes precedence over alignment padding immediately after the colon. The existing `flush-left` alignment policy already achieves this in 06. |
| Named blocks | Add an option for spacing before the label colon, supporting `begin: label` and `begin : label`. Test named generate blocks and closing block labels. |
| Block comments | Shift internal lines by the opener's indentation change, retaining their relative layout. Test the block comment in 14 and preserve the Unicode diagram. |
| Multiline macros | Provide configurable continuation indentation, preserving existing behavior by default. Use a configurable indent in levels from the directive column. Test 13, continuation backslashes, token concatenation, macro quoting and expansion-sensitive whitespace. |
| Trailing whitespace | Provide an opt-in cleanup option and a separate option to preserve trailing whitespace inside comments, including multiline comments and whitespace at the end of line comments. Respect disabled formatting ranges and preserve multiline literal and macro semantics. |

Keep the existing enum expansion in 09 and 22, short single-statement
bodies, compact coverpoint in 20 and separate `end` / `else` in 08.
Assertion action layout and time declaration alignment are outside the
agreed feature set. Assertion parenthesis spacing remains supported.

## Proposed branch sequence

Keep this guide and the three example trees on `my_master_merge_script`.
Use self-contained C++ regression cases on feature branches so tests run
without the fork's corpus. Each row is a proposed review unit for an agreed feature.

| Branch | Base | Work and exit test |
| --- | --- | --- |
| `format_paren_spacing` | `master` | Implement all five context switches in `token-annotator.cc`. Verify both modes in `token-annotator_test.cc` and end-to-end tests. The existing [instance parenthesis spacing option](#space-before-module-and-interface-instance-port-lists) covers empty interface port lists. |
| `format_tab_stops` | `master` | Add optional column rounding for all alignable contexts in common formatting and named-list gap handling in Verilog `align.cc`. Test singletons, unequal names, exact stops, limits and unchanged legacy groups. Extend this branch with the opt-in [single-space continuous assignment keyword option](#single-space-after-continuous-assignment-keywords). |
| `format_instance_layout` | `format_tab_stops` | Reshape parameter lists, gate instances and port lists in `tree-unwrapper.cc`. Combine both features for example 12 and the longer ROM example in [TODO](../TODO.md). Test unparameterized and single-port instances, indentation, and all eight break combinations in `formatter_module_test.cc`. Extend this branch with the opt-in [compact wildcard-only port list](#compact-wildcard-only-port-lists) option. |
| `format_declaration_columns` | `format_tab_stops` | Add independent direction, type, packed dimension, identifier and assignment alignment controls without padding dimension contents. Test inherited names and group boundaries in `formatter_align_test.cc`. |
| `format_modport_lists` | `format_declaration_columns` | Expand and align modport rows while preserving tokens. Test grouped and repeated directions as separate inputs. |
| `format_section_spacing` | `master` | Add the seven independently selectable blank-line boundaries. Test existing blank lines, documentation comments and directives. Extend with the opt-in [compact-instance spacing exception](#adjacent-compact-instances). |
| `format_named_block_spacing` | `master` | Add optional label colon spacing in named blocks and test generate and procedural block labels. |
| `format_case_item_spacing` | `master` | Add case-item body spacing control and test interaction with case alignment. |
| `format_block_comments` | `master` | Investigate safe uniform reindentation and verification for 14 before changing comment text. |
| `format_macro_indentation` | `master` | Add configurable macro continuation indentation and verify macro-sensitive whitespace. |
| `format_trailing_whitespace` | `master` | Add cleanup and comment-whitespace preservation switches. Test comments, literals, disabled formatting and line endings. |
| `format_tab_indentation` | `format_tab_stops` | Add `--use_tabs` and verify wrapped lines, alignment in both column modes, preserved spacing and continuation comments. |

For each accepted feature, wire flags through `format-style.h` and
`format-style-init.cc`, update the [CLI guide](../verible/verilog/tools/formatter/README.md)
and follow the [formatter developer guide](formatter.md). Common alignment
currently returns early for fewer than two rows in
[`CalculateAlignmentSpacings`](../verible/common/formatting/align.cc).
Handle single named connections explicitly without changing unrelated lists.

When branches exist, register each in `BRANCHES_TO_UPDATE` in
[update_origin.sh](../update_origin.sh), with its base following its name
for dependencies, e.g. `"format_instance_layout format_tab_stops"`.
Add corresponding `"origin/format_instance_layout"` entries to
`BRANCHES_TO_MERGE` in [merge.sh](../merge.sh), bases first. Check the
combined output on `my_master`. Leave publication to the maintainer.

## Verification for each branch

1. Test the changed context with the option off and on. Run
   `bazel test //verible/common/formatting:align_test //verible/verilog/formatting/... //verible/verilog/tools/formatter/...`
   for integration coverage.
2. From the repository root, compare stdout with the baseline without
   modifying fixtures. For example, after building the CLI, run

   ```bash
   set -eo pipefail
   d=verible/verilog/tools/formatter
   file=12_module_instantiation/instances.sv
   bazel-bin/"$d"/verible-verilog-format --failsafe_success=false \
       --flagfile="$d/formatter-baseline/.verible-format.rules" \
       "$d/formatter-corpus/$file" | diff -u "$d/formatter-baseline/$file" -
   ```

3. Repeat across valid inputs with the baseline flags and then the chosen
   overrides. Compare only approved changes on each branch. At integration,
   compare against the reviewed expected files. Never run the in-place
   `format.sh` in the expected tree to generate reference answers.
4. Parse each result, compare raw token kinds and spellings excluding
   whitespace, and require byte-identical output on a second pass. Keep
   macro bodies and comments in the comparison, allowing only the explicitly
   enabled and verified whitespace changes within these tokens. Test the incomplete buffer
   separately with strict failure reporting and unchanged input on disk.
