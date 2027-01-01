# Project tasks

## SystemVerilog compatibility review of `my_master` at `3e4b70ce`

The fixes and regression tests were merged into `my_master`. All 657 Bazel tests passed. Both formatter branches reproduced the 26-file baseline and preserved tokens and second-pass output with their options enabled.

### Reproduced defects

- [x] **High** — Preserve parameter and localparam input connections during port rename (IEEE 1800-2017 §§23.3.2.3–4).

  ```systemverilog
  module child(input logic foo);
  endmodule

  module top;
    localparam logic foo = 1;
    child u(.*);
  endmodule
  ```

  The checker reports an omitted input. Renaming the child port to `bar` changes only the declaration, leaving `child u(.*);` without a matching actual. Verilator accepts the original and rejects the result. Update `ImplicitSignal` in `module-instantiation.cc` so a compatible value parameter can supply an input. The expected caller is `child u(.bar(foo), .*);`.

  In `module-instantiation_test.cc` and `symbol-table-handler_test.cc`, cover both `parameter` and `localparam` with `.*` and `.foo`. Check for spurious omitted-input and unresolved-shorthand diagnostics. Renaming the actual to `bar` must preserve the formal with `.foo(bar)`. Reject unsafe edits when the binding is uncertain. Verify that constants cannot serve as writable output or inout actuals.

- [x] **High** — Prevent `.*` from importing a package member during port rename (IEEE 1800-2017 §23.3.2.4).

  ```systemverilog
  package p;
    logic foo = 1;
  endpackage

  module child(input logic foo = 0);
  endmodule

  module top;
    import p::*;
    child u(.*);
  endmodule
  ```

  Renaming the child port to `bar` generates `child u(.bar(foo), .*);`. The explicit reference imports `p::foo` and can change the input from its default `0` to `1`. Keep `child u(.*);` unchanged in this example. Check the binding before and after applying the edits in `module-instantiation_test.cc` and `symbol-table-handler_test.cc`.

  | Caller before `child u(.*);` | Expected source of the input after rename |
  |---|---|
  | `import p::*;` alone | Port default |
  | `import p::foo;` | `p::foo` |
  | `import p::*; wire q = foo;` | `p::foo` through the earlier reference |
  | `import p::*; logic foo;` | Local `foo` |
  | No matching declaration or import | Port default |

- [x] **High** — Reject all compiler directive names during macro rename (IEEE 1800-2017 Clause 22, especially §22.5.1).

  ```systemverilog
  `define WIDTH 8
  module m;
    localparam A = `WIDTH;
  endmodule
  ```

  Renaming `WIDTH` to `line` currently produces the following invalid source. Verilator also rejects the equivalent edit with `undefineall`.

  ```systemverilog
  `define line 8
  module m;
    localparam A = `line;
  endmodule
  ```

  Share directive recognition between the lexer and `macro-rename.cc`. Add table-driven tests in `verilog-lexer_test.cc` and `symbol-table-handler_test.cc` for every standard directive, including those that normally take arguments. Test both declaration and invocation selections. Expect no edits for reserved names and both edits for `SIZE`.

- [x] **Medium** — Honor `` `undefineall `` in preprocessing and macro editor features (IEEE 1800-2017 §22.5.3).

  ```systemverilog
  `define WIDTH 8
  `undefineall
  `ifndef WIDTH
    `define ACTIVE 1
  `endif
  module m;
    localparam A = `ACTIVE;
  endmodule
  ```

  Verilator accepts this source. The server refuses to rename `ACTIVE` to `ENABLED`. Expect edits to both the definition and invocation. In the inverse case below the server accepts a rename of `DEAD` to `NEW` even though the definition is inactive. Expect no edits.

  ```systemverilog
  `define WIDTH 8
  `undefineall
  `ifdef WIDTH
    `define DEAD 1
  `endif
  module m; endmodule
  ```

  In `verilog-preprocess_test.cc`, clear multiple source definitions, including those from included headers and earlier files in the same compilation unit. Verify that an inactive `` `undefineall `` and an active `` `resetall `` both preserve definitions. In `verilog-language-server_test.cc`, check completion, navigation and rename against the active definitions.

### Additional regression coverage

These cases need coverage beyond the four reproductions above. Check existing tests first and add missing cases.

- [x] **High** — Test defaulted input ports in `module-instantiation_test.cc`. Compare omission, explicit `.foo()`, shorthand `.foo` and `.*` with and without a matching caller declaration. Distinguish default use, an open connection and a missing required name. Include incompatible widths and check that rename preserves the original connection semantics.
- [x] **High** — Test rename results in `symbol-table-handler_test.cc` and `verilog-language-server_test.cc`. Apply the workspace edits, reparse the project and check each reference against its intended declaration. Include a closed caller, an unsaved buffer and an unrelated same-spelled symbol. Check diagnostics after the edit.
- [x] **High** — Test package lookup in `symbol-table_test.cc`. Cover explicit and wildcard imports, local shadowing and two packages exporting the same name. Verify that ambiguous references do not silently select a declaration or permit an unsafe rename.
- [x] **High** — Exercise nested macro expansion, token concatenation, stringification and conditional definitions in `verilog-preprocess_test.cc` and `symbol-table-handler_test.cc`. Check expansion results and reject partial renames when generated identifiers have no unique editable source.
- [x] **High** — Test declaration splitting in `one-variable-per-declaration-rule_test.cc`. Apply each autofix and reparse. Verify inherited directions, signedness, packed dimensions, attributes and variable lifetime for every declarator. Withhold the fix if splitting would change meaning.
- [x] **Medium** — Test parameter values displayed by hover in `verilog-language-server_test.cc`. Cover signed arithmetic, width truncation, unsized literals, X/Z values and instance overrides. Check exact supported values and ensure unsupported expressions or overrides do not produce misleading constants.
- [x] **Medium** — Test named and unnamed generate blocks, nested generate loops and hierarchical references in `symbol-table_test.cc` and `symbol-table-handler_test.cc`. Verify scope resolution and ensure edits leave unrelated declarations in sibling scopes unchanged.
- [x] **Medium** — Test modport aliases, interface arrays and parameterized interfaces in `module-instantiation_test.cc` and `symbol-table-handler_test.cc`. Verify that renaming a member preserves independent aliases and reaches the intended connected instances.
- [x] **Medium** — Add self-contained formatter cases in `formatter_module_test.cc` for escaped identifier terminators, macro line continuations, compiler directives and attributes. Check syntax, non-whitespace token preservation, directive boundaries and second-pass idempotence.

## Review findings from `my_master` at `87297b0c`

- [x] **High** — `numeric-format-string-style` checks radix prefixes only in literal text between specifiers. The regression covers `$display("0x%0h%0d", a, b);` and preserves both specifiers. Fixed on `numeric_format_string_autofix` at `426257d8`.

- [x] **High** — Local variable rename rejects escaped spellings of the old or proposed name in scope. Both `prepareRename` and `rename` reject the declaration in `initial begin int abc; \abc  = 1; end`. Fixed on `lsp_local_rename` at `53f0a8cb`.

- [x] **High** — Renaming `type` to `xyz` in `` `define DOUBLE(type) ((type)+(type)) `` changes all three occurrences from any of the three positions. Fixed on `lsp_macro_rename` at `bc63935b`.

- [x] **High** — Macro rename rejects compiler directive names. Tests reject replacing `WIDTH` with `ifdef`, `timescale`, `undef` or `default_nettype` and accept `SIZE`. Fixed on `lsp_macro_rename` at `bc63935b`.

- [x] **Medium** — `default-nettype` requires the exact spelling `none` at the first module, class or interface. Tests cover both directive orders and the effect of `` `resetall ``. Fixed on `default_nettype` at `e1ffb8fb`.

The four feature branches were merged into `my_master` at `a2c3c762`. All 487 integrated Bazel test targets passed across analysis, lint, language server, LSP and preprocessing. The JSON comparison check passed and both generated lint descriptions were verified.

## Project backlog

- [ ] Implement [SystemVerilog rename refactoring](doc/refactoring-guide.md) in the language server. Follow the guide’s branch dependencies and verification steps.

  - [x] [Stage 1](doc/refactoring-guide.md#stage-1-local-variables-and-shared-rename-planning) — Local variables and shared rename planning (`lsp_local_rename`)

    Implemented on `lsp_local_rename` at `e1eea889` and integrated into `my_master` at `4fc0fc10`. All 85 feature and 95 integrated test targets passed, along with the JSON comparison check. The handler tests passed ten repeated runs after fixing same-tick disk change detection on Linux. Standalone rename requires provably local bindings. Hierarchically visible variables require a file list. Macro-dependent locals and escaped identifiers remain unsupported. See the [language server README](verible/verilog/tools/ls/README.md#renaming-a-variable).

  - [x] [Stage 2](doc/refactoring-guide.md#stage-2-module-signals-and-ports) — Module signals and ports (`lsp_project_rename`)

    Implemented on `lsp_project_rename` at `92ea2d99` and integrated into `my_master` at `4b3cb0bf`. All 86 feature and 95 integrated targets passed, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-a-module-signal-or-port) handles ANSI and simple non-ANSI ports, hierarchical references and implicit connections with diagnostics enabled or disabled. Select a distinct declaration or use for shorthand. Unresolved callers, conflicting shared bindings, macro calls and conditional compilation can prevent project rename.

    Fixed workspace-relative entries in nested file lists and overly broad connection checks on `lsp_project_rename` at `6f61ddc7`, integrated at `9e05e7e4`. All 86 feature and 95 integrated targets passed, along with the JSON comparison check. A reduced RV32I example returned both edits for `core_halted`. Duplicate module definitions and unresolved wildcards that could bind the signal still prevent rename.

    - [x] Allow port renames when an ambiguous instance cannot affect the selected port (`lsp_project_rename`).

      Implemented at `e47089fe` and integrated into `my_master` at `fc3fa4fa`. With two definitions of `module test`, both `prepareRename` and `rename` succeed for `core.en` when a separate `top` contains `test u(.clk(w));` or `test u(.*);`. The edits cover the declaration, use and caller label. The server still rejects ambiguous callers that could bind the port or capture its new name through an implicit connection. All 86 feature and 95 integrated test targets passed, along with the JSON comparison check.

    - [x] Support RV32I module signal rename with guarded macro definitions and an unrelated assignment (`lsp_project_rename`).

      Implemented at `9ac53f8f` and integrated at `085eb7de`. Both builds returned the five edits for `byte_mask` in `rv32i_core.sv` from lines 117, 259, 263, 264 and 265 using the original `.vscode/verible.filelist`. The server resolves workspace-relative include directories and checks standalone macro assignments against both names. All 86 feature and 95 integrated test targets passed, along with the JSON comparison check.

    - [x] Allow RV32I fetch port rename when a separate module has an unresolved signal of the same name (`lsp_project_rename`).

      Implemented at `162cb614` and integrated into `my_master` at `55a3310e`. Both builds returned four edits for `rv32i_fetch.reset` from the declaration, either use and the caller label. The unresolved actual in the draft testbench stayed unchanged. The edited files parsed successfully. All 86 feature and 95 integrated test targets passed, along with the JSON comparison check.

  - [ ] [Stage 3](doc/refactoring-guide.md#stage-3-signal-and-port-suggestions) — Signal and port suggestions (`lsp_rename_suggestions`)

    **Deferred.** Keep manual rename only. The signal and port naming regexes can validate a proposed name, but they do not determine the intended replacement.

  - [x] [Stage 4](doc/refactoring-guide.md#stage-4-functions-tasks-and-formal-arguments) — Functions, tasks and formal arguments (`lsp_callable_rename`)

    Implemented on `lsp_callable_rename` at `d798c1fc` and integrated into `my_master` at `75950225`. All 86 feature and 95 integrated targets passed, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-a-function-task-or-formal-argument) updates recursive calls, implicit results, end labels, imports, exports and linked modport prototypes. Formal arguments require a file list. Named calls keep caller expressions intact. Class methods and DPI linkage remain unsupported.

  - [x] [Stage 5](doc/refactoring-guide.md#stage-5-value-parameters-type-parameters-and-localparams) — Value parameters, type parameters and localparams (`lsp_parameter_rename`)

    Implemented on `lsp_parameter_rename` at `ad19c31e` and integrated into `my_master` at `2b9fde0f`. All 86 feature and 95 integrated targets passed, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-a-parameter-or-localparam) requires a project file list and renames formal labels and caller expressions independently. Unresolved named overrides, conflicting shared bindings and `defparam` block parameter rename.

    - [x] Allow renaming `WORDS` in `rv32i_ram.sv` with an unrelated wildcard connection and guarded macros.

      Fixed on `lsp_parameter_rename` at `80c7b661` and integrated into `my_master` at `2f065dd0`. The server checks implicit connections in the caller's scope and verifies simple macro assignments against both names. On the full RV32I file list, both the declaration and the array bound produced exactly two edits in the RAM. The edited file parsed successfully. All 86 feature and 95 integrated test targets passed on Linux, along with the JSON comparison check.

  - [x] [Stage 6](doc/refactoring-guide.md#stage-6-module-names) — Module names (`lsp_module_rename`)

    Implemented on `lsp_module_rename` at `8159b3c2` and integrated into `my_master` at `fb3e238f`. All 86 feature and 95 integrated targets passed, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-a-module) updates declarations, closing labels, instance types and resolved `bind` targets and types. Module rename requires a complete project file list. Nested modules, unresolved `bind` references and library or configuration declarations can block rename. Review filenames and external top-level selections separately.

  - [x] [Stage 7](doc/refactoring-guide.md#stage-7-instances-and-named-scopes) — Instances and named scopes (`lsp_hierarchy_rename`)

    Implemented on `lsp_hierarchy_rename` at `541427d5` and integrated into `my_master` at `4971eaf0`. All 86 feature and 95 integrated targets passed, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-an-instance-named-block-or-genvar) updates selected segments of indexed paths, matching labels, `disable` targets and `bind` paths. A complete file list is required. Unresolved paths, conflicting header bindings and implicit connections that could use the old or new name can block rename. Synthesized block names remain unsupported.

  - [x] [Stage 8](doc/refactoring-guide.md#stage-8-package-names) — Package names (`lsp_package_rename`)

    Implemented on `lsp_package_rename` at `4d3986df` and integrated into `my_master` at `d2b7e45d`. All 86 feature and 95 integrated targets passed, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-a-package) updates package declarations, closing labels, imports, re-exports and qualified uses. Member names and filenames stay unchanged. A complete file list is required. Unresolved references, conflicting header bindings and name collisions can block rename.

  - [x] [Stage 9](doc/refactoring-guide.md#stage-9-interfaces-modports-and-clocking-blocks) — Interfaces, modports and clocking blocks (`lsp_interface_rename`)

    Implemented on `lsp_interface_rename` at `0d3ab824` and integrated into `my_master` at `b02e99d2`. All 86 feature and 95 integrated targets passed, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-interfaces-modports-and-clocking-blocks) handles typed ports, parameterized and virtual interfaces, closing labels, clocking references and modport imports and exports. Explicit aliases retain their names when the backing signal changes. Resolved shorthand and wildcard connections can expand to preserve the original bindings. A complete file list is required. Unresolved virtual dispatch, hidden members and conflicting shared headers block affected renames.

  - [x] Verify RAM parameter rename and review all implemented rename branches against RV32I.

    The Windows server at `29d50c33` rejected all three RAM parameters because the testbench used `.*`. The installed `850afe7d` build returned the expected edits for saved files, but rejected unsaved buffers when the URI used `%3A` and the server generated `%3a`. The shared planner now checks the editor's current parse by decoded path and returns the original editor URI (`lsp_local_rename` at `13135966`).

    The project audit verifies guarded definitions and standalone simple assignments across rename kinds (`lsp_project_rename` at `1eebff44`). The hierarchy planner now checks implicit connections in the caller's scope (`f6b46def`). Regression cases cover RAM parameters with a closed caller (`c6ebf538`), functions and arguments (`b38662ff`), modules (`8d12d61d`), packages (`c6e7bfbf`) and interfaces and modports (`14f89858`).

    Integrated at `930d87dd` on `my_master`. All 85 local, 86 per project feature and 95 integrated test targets passed on Linux. Clang-format 19.1.7 and the JSON comparison checker passed. The integrated server returned the expected edits for 18 RV32I targets with unsaved buffers and alternate URI escaping. Each edited file parsed successfully. The three RAM parameters returned 3, 6 and 4 edits respectively from either the declaration or the override label, leaving ROM overrides intact.

  - [x] [Stage 10](doc/refactoring-guide.md#stage-10-typedefs-enums-and-aggregate-members) — Typedefs, enums and aggregate members (`lsp_type_rename`)

    Added characterization tests at `c0706b84`, implemented on `lsp_type_rename` at `ccb016a9` and integrated into `my_master` at `0656c4d3`. All 86 feature and 95 integrated test targets passed on Linux, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-a-typedef-enum-literal-or-aggregate-field) requires a complete file list. It updates typedef references and casts, enum imports and re-exports, and typed field selectors and assignment-pattern keys. Ambiguous bindings and unresolved pattern destinations block affected renames. An explicit type can identify the destination in a call argument.

  - [x] [Stage 11](doc/refactoring-guide.md#stage-11-classes-fields-and-methods) — Classes, fields and methods (`lsp_class_rename`)

    Added characterization tests at `39c9d249`, implemented on `lsp_class_rename` at `5c70d9f1` and integrated into `my_master` at `d1ea0840`. All 86 feature and 95 integrated test targets passed on Linux, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-a-class-field-method-or-method-argument) requires a complete file list. It links forward declarations, extern methods, constructors, inherited members and typed callers. Virtual method names remain unsupported. Formal arguments can be renamed across a verified override family. UVM factory strings require separate review.

  - [x] [Stage 12](doc/refactoring-guide.md#stage-12-assertions-coverage-and-constraints) — Assertions, coverage and constraints (`lsp_verification_rename`)

    Added characterization tests at `2ad7ceda`, implemented on `lsp_verification_rename` at `4265446e` and integrated into `my_master` at `dd9703d0`. All 86 feature and 95 integrated test targets passed on Linux, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-assertions-coverage-items-and-constraints) requires a complete project file list. It updates properties, sequences, formal arguments, concurrent assertion labels, explicit coverage names and `binsof` references. Inline constraints rename together across a verified override family. Implicit coverpoint names, generated names, immediate assertion labels and out-of-line constraints remain unsupported.

  - [x] [Stage 13](doc/refactoring-guide.md#stage-13-macros-and-macro-arguments) — Macros and macro arguments (`lsp_macro_rename`)

    Added characterization tests at `239203d6`, implemented on `lsp_macro_rename` at `e563ceb2` and integrated into `my_master` at `1281ce62`. All 87 feature and 96 integrated test targets passed on Linux, including the preprocessor tests, along with the JSON comparison check. The [language server](verible/verilog/tools/ls/README.md#renaming-macros-and-macro-arguments) processes the file list in order as one compilation unit and follows includes and unsaved buffers. Standalone rename uses open sources and resolved includes. Macro edits follow active definitions through conditional tests and `undef`. Formal parameters are scoped to one definition. Ambiguous bindings, token pasting, stringification and generated declarations can prevent rename.

  - [ ] [Stage 14](doc/refactoring-guide.md#stage-14-optional-file-moves) — Optional file moves (`lsp_rename_files`)

    Deferred. The worktree at `/tmp/verible-rename-files` contains the prerequisite merge `f03675f3` and an uncommitted fix for a duplicate declaration. The filtered rename tests passed in both LS test targets. File moves remain unimplemented. Confirm the editor workflow, supported build references and filename conventions before resuming.

  - [ ] [Stage 15](doc/refactoring-guide.md#stage-15-additional-naming-suggestions) — Additional naming suggestions (`lsp_symbol_suggestions`)

    **Deferred.** Revisit after Stage 3 provides the shared code action filtering for naming suggestions.

- [ ] Investigate Windows GitHub Actions compiler and linker warnings observed in the 18 December 2026 [CI run](https://github.com/sconwayaus/verible/actions/runs/50231530441).

  - Trace the MSVC C++ standard options in `.bazelrc` and the Bazel Windows toolchain. Resolve D9025, D9002, D9024 and D9027 by eliminating redundant or malformed `/std:c++20` arguments while verifying that both host tools and target code compile in C++20 mode.
  - Investigate LNK4315 on Visual Studio 18. Check whether Bazel can request `/DEBUG:FULL` directly instead of the unsupported `/DEBUG:FASTLINK`, and measure the effect on Windows build time and cache size.
  - Investigate C4267 in `verible/verilog/formatting/tree-unwrapper.cc` for a potentially narrowing size conversion, and LNK4001 when linking Protobuf's `protoc.exe` for the host toolchain.
  - Reproduce the warnings on native Windows and compare against upstream `master`. Verify the optimized binaries and full Windows test suite after any fixes.

- [x] Implement the opt-in `always-ff-single-clock` lint rule on branch `always_ff_rule`, based on `master`.

  Inspect the leading event control of each `always_ff` with multiple sensitivity-list entries. Count each distinct signal once, even when both edges appear. Exclude signals read in control conditions anywhere in the body, including nested `if` conditions, `case` selectors, and ternary predicates. Reads used only as data, such as ternary result expressions or standalone call arguments, and writes alone do not exclude a signal. Match references syntactically and skip lists containing expressions that cannot be identified as direct signal references.

  Exactly one candidate clock must remain. For zero or multiple candidates, report one violation spanning the entire `@(...)`. Give the candidate count and list any remaining names in source order. Do not offer an autofix because either the event list or the body may need correction.

  ```systemverilog
  // Flag the whole event control. Neither clk nor n_areset is read.
  always_ff @(posedge clk or negedge n_areset) begin
      a <= b;
  end

  // Accept. Only clk remains after checking the reset condition.
  always_ff @(posedge clk or negedge n_areset) begin
      if (!n_areset) a <= '0;
      else a <= b;
  end

  // Flag. Both signals appear in the condition, leaving no candidate.
  always_ff @(posedge clk or negedge n_areset)
      if (clk && n_areset) a <= b;

  // Flag. Reading n_areset as data leaves two candidates.
  always_ff @(posedge clk or negedge n_areset) a <= n_areset;

  // Accept. Both edges refer to the same signal.
  always_ff @(posedge clk or negedge clk) a <= b;
  ```

  Unit tests cover the diagnostic range across multiple lines, both list separators, single statements and nested blocks, a single clock, multiple asynchronous controls, and ordinary `always` blocks.

- [x] Add the opt-in `instance-name-differs-from-type` lint rule on branch `instance_name_differs_from_type`, based on `master`. Flag exact, case-sensitive module and interface instance names that match their type, including in comma-separated declarations.

- [x] Add the opt-in `no-empty-parameter-list` lint rule on branch `no_empty_parameter_list`, based on `master`. Flag empty `#()` lists, including those containing only comments or whitespace. Preserve comments in the autofix. Enable `instantiations`, `module_headers`, and `interface_headers` independently, each defaulting to true.

- [x] Add autofixes for `numeric-format-string-style` on branch `numeric_format_string_autofix`. Default to `'h` and `'b` with `0x` and `0b` as alternatives. Remove recognized prefixes before decimal specifiers and preserve ambiguous text.

- [x] Navigate to literal include filenames through Go to Definition and document links on branch `lsp_include_navigation`, based on `master`. Share quoted and angle-bracket lookup across navigation, indexing, and preprocessing. Accept command-line and file-list include directories and arbitrary file extensions.

- [x] Print the language server's absolute include search directories to stderr at startup. Branch `lsp_include_path_diagnostics` displays paths in lookup order and preserves include resolution.

- [x] Add project-wide module instantiation checks on `check-instantiations`, based on `master`.

  - [x] Compare resolved cross-file instances with their declarations. Verify value and type parameter defaults, empty overrides, omitted and explicitly empty ports, direction settings, extra arguments, localparams, lexical shorthand and wildcard matching, and ambiguous targets.
  - [x] Add `verible-verilog-project check-instantiations`. Verify the existing project input options, diagnostic ranges and codes, human and JSON output, and exit status.
  - [x] Publish the same findings in the language server. Verify that an unsaved child declaration edit updates the open caller and that connecting the port, disabling checks, or losing the declaration clears the finding.
  - [ ] Extend project preprocessing and elaboration for macro-generated or conditional signatures, generate branch selection, and external library binding. Verify that only active declarations and instances contribute findings before enabling comparisons for these cases.
  - [ ] Add driver analysis for input ports connected to undriven signals. Verify connectivity through assignments and instance outputs independently of omitted and explicitly empty connections.

- [ ] Improve project-wide symbol-table performance and responsiveness in the language server.

  With instantiation diagnostics enabled, the `check-instantiations` branch requests a resolved project symbol table after each editor change. With diagnostics disabled, the server defers rebuilding until a symbol-dependent request arrives. The fork's integrated `my_master` also depends on the symbol table for completion, hover, signature help, inlay hints, package qualification, navigation, rename, and AUTO expansion. Completion and signature help can build additional temporary project tables when recovering incomplete expressions. Treat project analysis as shared LSP infrastructure.

  Preliminary synthetic benchmarks on `check-instantiations` (development/fastbuild configuration, generated designs with 17-port leaf modules) demonstrate the cost.

  | Project lines | Edit, checks disabled | Edit, checks enabled | Go to Definition after an edit, checks disabled |
  | ---: | ---: | ---: | ---: |
  | 8,410 | 11 ms | 111 ms | 93 ms |
  | 41,210 | 10 ms | 529 ms | 460 ms |
  | 82,210 | 10 ms | 1.06 s | 922 ms |
  | 205,210 | 10 ms | 2.54 s | 2.33 s |

  At 205,210 lines, a checker-only refresh using an already resolved table took about 274 ms. Rebuilding and resolving the project symbol table accounts for most edit latency. Cached definition requests took about 0.1–29 ms depending on the lookup position and project size. The results are indicative measurements from a relinked development binary. Use the Stage 0 optimised-build baseline for comparisons between implementation stages.

  **Stage 0 review and decisions (17 December 2026)**

  The [optimised baseline](benchmarks/lsp/results/stage0/README.md) confirms the architecture and staged branch order. On the 1M-line integrated `my_master`, with 14,710 source files, the median edit latency was 1.37 ms with instantiation checks disabled and 886 ms with checks enabled. Enabled checks increased the p95 latency of a 40-edit typing burst at 50 ms intervals to 31.3 s. With checks disabled, the median definition after an edit took 762 ms, incomplete port completion took 763 ms and cached definition took 26.4 ms. The first signature-help request after an edit took 797 ms, with a median of 27 ms across repeated requests. The instrumented enabled configuration measured median symbol-table construction, resolution and instantiation checking times of 420 ms, 117 ms and 168 ms respectively. Construction and resolution account for about 76% of these three recurring phases.

  Preserve the responsive edit path when adding project tracking, establish snapshot ownership and memory costs before introducing concurrency, and move full project analysis off the dispatch thread. Treat completion and signature-help recovery as Stage 3 acceptance requirements. Keep instantiation diagnostics opt-in until the latency and correctness targets are met. Defer lookup indexing and incremental symbol-table construction to profiling-driven work after the background architecture has been evaluated. Keep the full-build algorithm as the correctness reference. Cached definition latency is already within the provisional 50 ms target.

  Peak resident memory at 1M lines was approximately 1.76 GiB with checks enabled. Two independent project snapshots of comparable size could approach 3.5 GiB, with temporary analysis structures and retained readers adding further memory costs. This is an estimate to evaluate during Stage 2.

  **Upstream developer discussions**

  - [SymbolTable: update incrementally? (#1682)](https://github.com/chipsalliance/verible/issues/1682) proposes measuring parsing, building and resolution costs, targeting user query latency below 500 ms at the 99th percentile, and evaluating incremental updates against their maintenance cost. [David Fang's response](https://github.com/chipsalliance/verible/issues/1682#issuecomment-1416600953) describes the difficulty of reversing changes to the accumulated table and tracking changed inter-file dependencies.
  - [Initial LSP definition support (#1530)](https://github.com/chipsalliance/verible/pull/1530#issuecomment-1405651387) discusses inexpensive single-file resolution and a historical full-project build taking approximately 40 seconds. A [review comment](https://github.com/chipsalliance/verible/pull/1530#discussion_r1088470415) proposes an index to speed up symbol lookup.
  - [Platform-independent thread pool (#1657)](https://github.com/chipsalliance/verible/pull/1657) was introduced in preparation for processing large language-server file lists in parallel.
  - [Asynchronous buffer ownership preparation (#1785)](https://github.com/chipsalliance/verible/pull/1785) provides shared ownership of current and last-good parsed buffers. [Henner Zeller's comment](https://github.com/chipsalliance/verible/pull/1785#issuecomment-1462316965) discusses the differing freshness needs of navigation and source-editing operations.
  - [Verible Developers mailing-list discussion](https://groups.google.com/g/verible-dev/c/eIv9xZ3s6fM) and [GitHub follow-up (#1929)](https://github.com/chipsalliance/verible/issues/1929#issuecomment-2336828849) describe project-level analysis through the project tool with LSP integration.

  **Architecture**

  Keep full symbol-table construction and resolution initially. Double-buffer complete project snapshots, with each snapshot owning its project, resolved symbol table, and the source buffers, analysis results, and other storage referenced by either. A symbol table contains pointers and string views into source data, so `ParsedVerilogSourceFile` retains shared ownership of the editor analyser. Keep the active snapshot alive throughout each operation and retire it only when all readers release it. Share unchanged parsed files between snapshots only where lazy caches and other mutable state can be accessed safely.

  The integrated fork already provides an input thread and message queue for completion cancellation through `lsp_scope_completion` (commit `2d8f06b1`). Reuse this infrastructure. Keep editor changes, local syntax and lint diagnostics, request dispatch, snapshot publication, and LSP writes on the dispatch thread. Add one project analysis worker. Queue a single latest pending project revision and coalesce analysis requests while applying every editor edit in order. Publish completed results through the dispatch thread after revision validation. Make the background refresh idle debounce configurable, initially 500 ms. Request immediate analysis on save and when an interactive request requires analysis for which a compatible snapshot is unavailable. Reuse an in-progress analysis where it can satisfy the request, and observe the same worker and pending-revision limits. Add cooperative cancellation at safe boundaries and evaluate a maximum scheduling delay to mitigate starvation during continuous editing.

  Keep local syntax/lint diagnostics, formatting and document outlines responsive using current buffers. Navigation and hover can use an older active snapshot when source identity and source positions can be validated. Existing lookups often compare source memory ranges, so use matching buffer generations or a verified mapping between them. Completion should use the current text with compatible cached symbols. Find References, Rename, AUTO expansion and source-changing code actions require a current, consistent snapshot. Defer or cancel requests safely when their required snapshot is unavailable, without blocking editor message processing during the rebuild. Publish instantiation findings only for the matching current project revision and configuration.

  **Staged branch plan**

  - [x] Stage 0 — Establish a reproducible benchmark. Measure optimised builds of `master`, `check-instantiations` and `my_master` using the same projects and request sequences. Include generated projects of roughly 10k, 100k, 500k and 1M lines, average module interfaces of approximately 10 ports, plus representative real projects where available. Record initial loading, individual edits and continuous typing, cold and cached navigation, completion of incomplete expressions, signature help, inlay hints, separate parsing/build/resolution/checking times and peak memory. Record latency distributions and verify that results resolve to correct targets. Make instantiation diagnostics opt-in on `check-instantiations` while the synchronous performance issue is being addressed, and retain the project CLI for full checks.

    Completed the two optimised benchmark matrices (20 end-to-end runs and 20 instrumented phase runs) for all four generated sizes. See the [reproduction instructions](benchmarks/lsp/README.md) and [Stage 0 results](benchmarks/lsp/results/stage0/README.md), including raw latency samples, peak memory, phase timings and verified targets. Instantiation diagnostics default to disabled on `check-instantiations` and the integrated `my_master` (enable with `--lsp_check_instantiations=true`). The project CLI passed on all four generated designs. No representative real project file list was available in the local workspace.

  - [x] Stage 1 — `lsp_project_tracking`, based on `master`. Consolidate generic project change handling from `check-instantiations`. Track open buffers, versions, ordered incremental changes, saves, closes and project revisions. Register or support filesystem watchers, and reconcile on-disk source and include changes, file creation, deletion, rename, and file-list additions/removals. Preserve unsaved editor buffers over disk contents and recover from missed filesystem notifications with metadata reconciliation and content verification where required. Register save notifications with the client. Verify external changes, unsaved changes, reopened files, replaced content and include paths are reflected in the next analysis. Every relevant change must invalidate the appropriate project revision. Keep invalidation inexpensive and schedule project-wide scans and filesystem metadata reconciliation away from synchronous editor changes. Benchmark the added tracking overhead independently against the Stage 0 checks-disabled measurements, including the 14,710-file project. Apply the provisional targets of less than 5 ms additional synchronous edit overhead, less than 20 ms typical total edit latency and less than 50 ms p95 edit latency.

    Implemented on `lsp_project_tracking` at `7324e833` and merged into `my_master` at `c858f959`. All 651 optimized tests passed. The portable disk verification path passed the handler and server tests on Linux with the Linux metadata optimization disabled. Native Windows validation passed all eight optimized LSP, project and symbol-table test targets on Windows using MSVC 14.44.35207, Windows SDK 10.0.26100.0, Bazel 7.6.2 and WinFlexBison 2.5.25. The [Stage 1 measurements](benchmarks/lsp/results/stage1/README.md) met the edit targets at all four sizes. The 14,710-file project added 0.18 ms at the median. Linux cached definition p95 reached 50.14 ms with synchronous reconciliation. The [native Windows benchmarks](benchmarks/lsp/results/stage1/windows/README.md) measured 1.89 ms median edits and 4.45 s median cached definitions on the integrated 14,710-file project.

  - [x] Stage 2 — `lsp_project_snapshot`, based on `lsp_project_tracking`. Introduce owned project snapshots and retain the synchronous analysis path initially. Test coexistence of old and new snapshots, edits and closes while a snapshot is retained, removed declarations, reference and source-range validity, release of retired snapshots, and equivalent results to the current full-build algorithm. Audit mutable lazy caches, non-owning source pointers and snapshot destruction order before sharing objects across threads. Measure memory with one active snapshot, at peak during replacement, after publication and release of retired readers, and through repeated rebuilds. Evaluate the memory savings and correctness of safely sharing unchanged parsed files. Assess the memory cost at all four project sizes before accepting the snapshot implementation, and repeat the measurements during cancellation and concurrent analysis in Stage 3.

    Implemented on `lsp_project_snapshot` at `ee77203b` and merged into `my_master` through `a0d8855d`. All 651 optimised Linux tests passed. The [Stage 2 memory measurements and ownership audit](benchmarks/lsp/results/stage2/README.md) cover all four sizes. Sharing unchanged sources reduced the 1M-line replacement peak from 3,206 MiB to 1,837 MiB. Retired snapshots expired and RSS stabilised over six replacements. Analysis remains synchronous. Isolate or synchronise lazy text caches, parsing and disk metadata before sharing sources across threads in Stage 3.

  - [x] Stage 3 — `lsp_background_analysis`, based on `lsp_project_snapshot` and `lsp_scope_completion`. Extend the existing message queue to handle worker completion events and debounce deadlines. Build and resolve a replacement snapshot in the worker and publish it on the dispatch thread only if its revision remains current. Reuse the existing thread-pool infrastructure where suitable. Retain a configurable synchronous fallback for comparison. Verify edit bursts, cancellation, stale-result rejection, pending requests, configuration changes, shutdown, and responsiveness during rebuilding. Use sanitizers where available to detect lifetime defects and data races. Review all symbol-table consumers in the integrated fork. Completion and signature-help recovery must avoid synchronous full-project table construction or resolution on the dispatch thread in background-analysis mode, including temporary tables built from incomplete source. Use compatible snapshots or schedule recovery work with revision validation and cancellation. Verify interactive requests requiring fresh analysis trigger immediate scheduling, while deferred background refresh observes the idle debounce. Assess remaining recovery costs using the extended benchmark.

    Implemented on `lsp_background_analysis` at `08dbde31` and integrated into `my_master` through `076c3ccd`. All 651 optimised Linux tests passed. See the [Stage 3 benchmark and concurrency checks](benchmarks/lsp/results/stage3/README.md). At 1M lines, local edit and outline p95 was 0.71 ms. A definition during rebuilding took 835 ms and incomplete signature recovery took 1.55 s. Keep instantiation checks opt-in.

  - [x] Stage 4 — `lsp_instantiation_diagnostics`, based on `lsp_background_analysis` and `check-instantiations`. Publish local syntax/lint diagnostics immediately. Schedule instantiation checking in the background against the worker's resolved snapshot and publish only current findings for open affected buffers. Clear stale findings on edits, configuration changes, deletion, and unavailable or changed declarations. Keep push and pull diagnostics consistent. Verify cross-file caller updates, including unsaved module declaration changes, and ensure the checker adds less than 5 ms of synchronous edit processing. Keep checks opt-in until the latency and correctness targets are met, then evaluate restoring default-on instantiation checks.

    Implemented on `lsp_instantiation_diagnostics` at `95643e50` and integrated into `my_master` at `4a81232a`. The server publishes local diagnostics immediately and clears stale caller warnings while the worker checks the latest resolved snapshot. The background regression verifies unsaved declaration changes and matching push and pull results. The [Stage 4 benchmark](benchmarks/lsp/results/stage4/README.md) measured 0.687 ms p95 for edits with checks enabled at 1M lines, up 0.034 ms. Follow-up validation passed all 651 optimized Linux targets and eight native Windows targets after fixing Windows parser generation on `fix_windows_parser_error_recovery` at `9296b71b`. The [follow-up measurements](benchmarks/lsp/results/stage4/followup/README.md) found a p95 edit latency of 1.303 ms with 100 open callers on the million-line project, up 0.122 ms. The native Windows million-line edit benchmark also passed, measuring 1.103 ms p95 with checks enabled. Fresh Linux definition latency increased from 686 ms to 887 ms at the median with one open caller. Keep checks opt-in because requests waiting for the shared worker still incur the checking cost.

  - [ ] Stage 5 — Optional profiling-driven optimisation. Consider a separate `lsp_symbol_lookup_index` branch based on `lsp_background_analysis` to index resolved references by file and source offset. Evaluate safe single-file resolution, parallel parsing, temporary completion/signature-help analysis reduction and incremental symbol-table building only if the measured benefits justify the complexity. For incremental rebuilding, prove dependency invalidation against full-build results, including changes in resolution, package imports, includes, ambiguity and moved declarations. Named port matching optimisations are a low priority for typical 10-port modules.

    Follow-up profiling measured 511 ms construction, 129 ms resolution and 192 ms checking on the 1M-line project. Steady cached definition p50 was 46 ms. The first definition immediately after snapshot replacement took around 198 ms, consistent with retirement on the shared worker. Defer a lookup index until a prototype demonstrates sufficient benefit for its memory and construction costs. Investigate reducing rebuild, retirement and checker costs first. See the [Stage 5 assessment](benchmarks/lsp/results/stage4/followup/README.md#stage-5-assessment).

  **Benchmark extensions for Stage 3 and later**

  - Measure cold and cached signature help separately, including recovery of incomplete function calls.
  - Measure navigation while a background rebuild is running and completion during continuous typing. Verify the returned results and their source positions against the applicable document and project revisions.
  - Measure the time from the final edit to publication of a current snapshot and the memory costs identified in Stage 2, including concurrent active and replacement snapshots and cancellation.
  - Collect at least 100 latency samples for each workload assessed against a p99 target. Retain the raw samples and distinguish cold requests, cached requests and requests waiting for analysis.
  - Add representative real-world RTL projects when file lists become available, alongside the same generated designs and request sequences used for Stage 0.

  **Fork integration**

  Keep the first two infrastructure branches suitable for independent upstream contributions. Initially reuse `lsp_scope_completion` for background dispatch infrastructure and consider extracting its general-purpose queue into an upstream-compatible branch later.

  Register the branches as they are implemented in the `BRANCHES_TO_UPDATE` array of [update_origin.sh](update_origin.sh), with the existing `lsp_scope_completion` entry preceding the new dependent entries.

  ```bash
  "lsp_project_tracking"
  "lsp_project_snapshot lsp_project_tracking"
  "lsp_background_analysis lsp_project_snapshot lsp_scope_completion"
  "check-instantiations"
  "lsp_instantiation_diagnostics lsp_background_analysis check-instantiations"
  "fix_windows_parser_error_recovery"
  ```

  Keep a single registration of `check-instantiations`. Register the corresponding merge order in `BRANCHES_TO_MERGE` in [merge.sh](merge.sh) after the existing LSP branches.

  ```bash
  "origin/lsp_project_tracking"
  "origin/lsp_project_snapshot"
  "origin/lsp_background_analysis"
  "origin/check-instantiations"
  "origin/lsp_instantiation_diagnostics"
  "origin/fix_windows_parser_error_recovery"
  ```

  If implemented, add `lsp_symbol_lookup_index` after its base to both scripts. Merge and test each completed stage in `my_master`, including the overlapping completion, hover, macro, include-navigation and reference features. Verify the relevant project and language-server tests and the integrated optimised Bazel suite before publishing a fork build.

  **Provisional performance and correctness targets**

  | Metric | Target |
  | --- | --- |
  | Additional synchronous edit overhead | < 5 ms |
  | Typical total edit latency | < 20 ms |
  | 95th-percentile edit latency | < 50 ms |
  | Cached Go to Definition | < 50 ms |
  | Navigation query latency, 99th percentile | < 500 ms |
  | Concurrent project rebuilds | 1 |
  | Pending project rebuilds | At most 1 |
  | Lost editor changes | 0 |
  | Stale instantiation results published | 0 |
  | Incorrect source edits from stale snapshots | 0 |

  Measure memory as well as latency. Double buffering retains the previous project snapshot during the rebuild and may increase peak memory consumption. Avoid accepting an optimisation until its correctness and memory costs have been evaluated using representative project sizes.

- [ ] Add an opt-in lint rule for Verilog-2001/2005 compatibility that flags whole unpacked arrays in assignments and module port connections.

  Flag the whole-array copy below. Accept assignments that index each array down to an element, including copies written in a loop. For module port connections, accept individual elements or a packed vector assembled from them.

  ```verilog
  reg [7:0] mem [0:3];
  reg [7:0] mem_buf [0:3];

  always @* begin
      mem_buf = mem;  // Flag this whole-array copy.
  end
  ```

- [ ] Add a lint rule that checks for assignment width mismatches when both sides have statically known widths.

  Start with direct assignments between signals with explicit, constant widths. For example, flag `assign dst = src;` when `src` is 8 bits and `dst` is 4 bits. Accept equal-width assignments and explicit slices that match the destination width. Defer arithmetic and other complex expressions until their widths can be evaluated reliably.

- [x] Add the opt-in `one-variable-per-declaration` lint rule on branch `one_variable_per_declaration`, based on `master`. Require separate declarations on separate lines for variables, nets, ports, and struct and union members. Require explicit declarations for subroutine arguments and for-loop initializer variables while preserving their existing line layout. Provide autofixes where the declaration prefix can be repeated safely.

  The rule should flag this declaration.

  ```systemverilog
  External_Mem_t ex_mem, executed, request_stage;
  ```

  The rule should accept these declarations.

  ```systemverilog
  External_Mem_t ex_mem;
  External_Mem_t executed;
  External_Mem_t request_stage;
  ```

- [ ] Add a SystemVerilog lint rule that requires each signal in an interface modport to be declared on its own line with an explicit direction.

  The rule should flag this modport declaration.

  ```systemverilog
  modport initiator (
      output req_valid, req_addr, req_write, req_wdata, req_be,
      input req_ready, rsp_valid, rsp_rdata, rsp_error
  );
  ```

  The equivalent declaration should pass with one signal per line and an explicit direction. This lint task is separate from the token-preserving modport formatter expansion in [the formatter plan](doc/formatter-plan.md).

  ```systemverilog
  modport initiator (
      output req_valid,
      output req_addr,
      output req_write,
      output req_wdata,
      output req_be,
      input req_ready,
      input rsp_valid,
      input rsp_rdata,
      input rsp_error
  );
  ```

- [x] Add a SystemVerilog lint rule for module instance name conflicts.

  Flag the second instance when two module instances declare the same name in the same scope. Account for nested scopes, such as named `begin`/`end` blocks, where separate scopes can reuse an instance name. Investigate whether the same check can catch conflicts with other kinds of symbols declared in that scope.

  Duplicate instance names can cause Shift-click navigation from the second instance's port connections to fail to reach the corresponding port declarations.

  Implemented on `instance_name_conflicts` at `d2d8f3ef`, based on `master`. Enable the rule with `--rules=instance-name-conflicts`. It checks module and interface instances even when the type is unavailable. It flags the later declaration and points to the first when an instance shares a name with another instance, port, net, variable, or parameter in the same scope. Separate blocks can reuse names. All 427 checker and lint CLI tests passed, and the generated help and Markdown confirmed the rule is opt-in.

- [x] Extend `explicit-function-task-parameter-type` to require an explicit direction as well as an explicit type on every parameter in a function or task argument list. Accept valid direction specifiers such as `input`, `output`, `inout`, `ref`, and `const ref`.

  Implemented on `explicit_function_task_parameter_direction` at `9027a175`. Set `require_direction:true` to check directions on all argument lists covered by the rule, including covergroups. The default checks storage types only. All 435 analysis, lint and port tests passed.

  Flag `value` in both examples. The first omits its direction and type. The second specifies its type and omits its direction.

  ```systemverilog
  task automatic check_trap(input trap_cause_t cause, input word_t pc, value);
  task automatic check_trap(input trap_cause_t cause, input word_t pc, word_t value);
  ```

  Accept the declaration with a direction and type for each parameter.

  ```systemverilog
  task automatic check_trap(input trap_cause_t cause, input word_t pc, input word_t value);
  ```

- [x] Add an autofix for missing parameter directions and types when they can be resolved from SystemVerilog's inheritance and default rules without changing the declaration's meaning. Both violations above produce the accepted declaration with `require_direction:true`. The default autofix supplies only missing types.

- [ ] Implement the opt-in formatting features in the [formatter guide and branch plan](doc/formatter-plan.md), in the proposed dependency order. Keep column placement independent of existing alignment policies and reconcile expected fixtures with the agreed settings.

  - [x] `format_paren_spacing`: implement the five independent parenthesis spacing flags. All 25 requested Bazel test targets passed, and all 26 valid corpus files matched the default baseline and passed syntax, raw-token equivalence and idempotency checks with the new settings.
  - [x] `format_declaration_columns`: implemented semantic declaration columns on `4a8e8bd5`, based on `format_tab_stops`. All 25 requested Bazel test targets passed. All 26 valid corpus files reproduced the default baseline and passed syntax, raw-token equivalence and idempotency checks in exact-column and tab-stop modes, with independent field controls and inherited-name alignment.
    - [x] Align names across inline attributes on `153856d7`, merged into `my_master` at `52a805fa`. With four-space tab stops, the RAM example aligns all five names in column 33. All 25 formatter tests passed on both branches. All 26 valid corpus files matched the default baseline and passed syntax, raw-token equivalence and idempotence checks in both column modes, including with tabs on `my_master`.
  - [x] `format_modport_lists`: implemented opt-in modport expansion and alignment on `66bb1439`, based on `format_declaration_columns`. All 25 requested Bazel test targets passed, all 26 valid corpus files matched the default baseline, and the interface corpus passed syntax, raw-token equivalence and idempotency checks in exact-column and tab-stop modes.
  - [x] `format_section_spacing`: implemented seven independent opt-in section spacing flags on `fe0d065e`, based on `master`. All 25 requested Bazel test targets passed. All 26 valid corpus files matched the default baseline and passed syntax, raw-token equivalence and idempotency checks with each flag individually and all seven enabled together.

- [x] Add `--use_tabs` on `format_tab_indentation` at `10c17b8f`, based on `format_tab_stops`. Use `indentation_spaces` for tab width and emit tabs for indentation, wrapping and tab-stop alignment padding. All 29 test targets passed. All 26 valid corpus files matched the default baseline and passed syntax, raw-token equivalence and idempotence checks with tabs enabled in both column modes.

- [x] Update `format_tab_stops` with an opt-in [single-space continuous assignment keyword option](doc/formatter-plan.md#single-space-after-continuous-assignment-keywords), retaining assignment operator alignment and the global column mode for other columns and contexts.

  Implemented on `format_tab_stops` at `9d9bbc8c` and `5b00602c`. Plain and modified continuous assignments share the aligned `=` column. All 25 requested Bazel test targets passed, and all 26 valid corpus files matched the default baseline and passed syntax, raw-token equivalence and idempotence checks in both column modes with explicit and inferred alignment.

- [x] Update `format_section_spacing` with a [compact-instance spacing exception](doc/formatter-plan.md#adjacent-compact-instances) to avoid automatic blank lines between adjacent single-line module and interface instances.

  Implemented on `format_section_spacing` at `caab786b`. Compactness is measured after wrapping. All 25 requested Bazel test targets passed, and all 26 valid corpus files matched the default baseline and passed syntax, raw-token equivalence and idempotence checks with both exception settings.

  Both updates are integrated into local `my_master` at `e8f972ca`. All 25 formatter test targets passed, and all 26 valid corpus files passed combined verification in both column modes and all eight instance-layout combinations. With the existing preferred flag configuration, the two new options leave the corpus output unchanged, including the 17 pre-existing differences from the expected fixtures.

- [x] Add an opt-in `verible-verilog-format` style for module instantiations. For parameterized instances, allow the instance name and opening port parenthesis on a new, indented line. Keep unparameterized instance names on the module type line and expand even single-port lists in the new style. See the [instance layout settings](doc/formatter-plan.md#instantiation-layout). Keep each list's closing parenthesis on its last entry's line and leave room for padding before the named argument parentheses.

  Expected output with four-space indentation and an eight-space continuation from the module type line.

  ```systemverilog
      rv32i_rom #(
              .BASE_ADDR  (ROM_BASE),
              .ADDR_BITS  (ROM_ADDR_BITS),
              .INIT_FILE  (ROM_INIT_FILE))
          rom (
              .clk    (clk),
              .reset  (reset),
              .imem   (imem));
  ```

  `--indentation_spaces=4 --wrap_spaces=8` gives both lists the requested indentation with the default `wrap` modes. The named parameter and port `align` modes align the opening parentheses with zero padding after the longest name. The `preserve` modes keep the example's padding when already present, but still move `) rom (` and `);` onto their own lines. `--try_wrap_long_lines` made no difference on this example.

  Start with the instantiation and named-list handling in `verible/verilog/formatting/tree-unwrapper.cc` for line breaks and `verible/verilog/formatting/align.cc` for padding. Add a formatter regression case for this example that checks both the expected output and idempotence.

  Implemented on `format_instance_layout` at `540db5e9`, based on `format_tab_stops`. All 25 requested Bazel test targets passed, all 26 valid corpus files reproduced the default baseline, and all 26 passed syntax, raw-token equivalence and idempotency checks with the new layout enabled. The C++ tests cover the ROM example and all eight delimiter/name line-break combinations.

- [x] Update `format_instance_layout` with the opt-in `--instance_compact_wildcard_ports=true` option to format `rv32i_soc dut (.*);` on one line while preserving explicit and mixed connection layouts. See the [compact wildcard-only port list plan](doc/formatter-plan.md#compact-wildcard-only-port-lists).

  Implemented on `format_instance_layout` at `7b20c6d8`. All 25 requested Bazel test targets passed. All 26 valid corpus files matched the default baseline and passed syntax, raw-token equivalence and idempotence checks across all eight delimiter/name placement combinations. Both instance-parenthesis spacing modes passed in a temporary combined build.

- [x] Verify that Go to Definition and Find References work for package enum values in `verible-verilog-ls`.

  The regression in `symbol-table-handler_test.cc` covers wildcard and explicit imports, package-qualified values, and re-exported values.

- [x] Complete package members after `package_name::` and through imports in `verible-verilog-ls`.

  Branch `lsp_package_enum_completion` builds on `lsp_completion_kind` and integrates `lsp_argument_hints`. It suggests visible enum members after `package_name::` and when completing a name in a scope that imports them.

- [x] Add a language-server refactor to qualify imported package references.

  Branch `lsp_qualify_package_references` builds on `lsp_package_enum_completion`. The refactor inserts the declaring package name at references in the selected range and preserves import declarations.

- [ ] Fix `verible-verilog-format` putting multiple `export` declarations in a SystemVerilog package on one line. Format each declaration on its own line.

  Very low priority. I don't use package exports.

- [ ] Complete symbol-table indexing for SystemVerilog interface members.

  Feature branch `interface_member_indexing` is based on `master`.

  Audit named declarations in interface headers and bodies. Cover ports, nets and variables, parameters and localparams, typedefs and enum literals, functions and tasks, instances and named generate scopes, clocking blocks, properties and sequences, covergroups, and modports. Preserve lexical scope for nested declarations, including function and task arguments and locals.

  In a `verible-verilog-project` repro, `symbol-table-defs` lists interface ports, nets, variables, parameters, typedefs, functions, and tasks, but omits modport names and the clocking block. `symbol-table-refs` resolves a task call through a plain interface instance, but fails to resolve `bus_if.reader` in a module port declaration or subsequent member access through that port.

  Index each modport, including multiple modports in one declaration. Resolve listed signals, alias expressions, clocking blocks, and imported or exported functions and tasks to the appropriate declarations. Preserve modport-local names and keep imported or exported prototypes from creating duplicate interface-level symbols.

  Add symbol-table regression tests for declaration scope and reference resolution within the interface and through instances, typed interface ports with and without a modport, and virtual interface handles. Verify that Go to Definition and Find References work across files for modports and the members exposed through them.

  The four code review follow-ups are very low priority. I don't use these constructs.

  - [ ] Preserve separate scopes for a named generate loop's header and body. Add a regression where the loop bound refers to an interface parameter and a body-local parameter of the same name shadows it only within the body. The named block should still be reachable hierarchically.
  - [ ] Reuse extern prototype arguments when indexing legacy body-style argument declarations in out-of-line methods. Cover `extern task foo(input int value);` followed by `task C::foo;` with `input int value;` in its body. The body reference should resolve to the prototype argument without a duplicate-symbol diagnostic.
  - [ ] Resolve a bare modport export to its provider definition. Cover `export receive` with a connected module defining `task bus.receive` and verify that the export resolves without treating the interface port as a class qualifier.
  - [ ] Preserve the source type of simple modport signal aliases. With `input .message(payload)` and a struct-typed `payload`, resolve `bus.message.ready` to the struct field and keep `bus.message` linked to the modport alias declaration.

- [x] Complete reachable SystemVerilog package names in import declarations.

  Implemented on `lsp_package_enum_completion` using packages from the project symbol table.

- [x] Complete visible SystemVerilog names with declaration details in unsaved buffers.

  Branch `lsp_scope_completion` builds on `lsp_completion_metadata`.
  See the [completion coverage table](verible/verilog/tools/ls/README.md#systemverilog-completion)
  for supported contexts and remaining parser and project index gaps.
  Recover an unfinished procedural assignment when the following line makes
  its partial identifier look like a type declaration.
  Complete local and imported names in a conditional expression while its
  false branch is missing.
  Insert parentheses when completing a function, task, or built-in method call.
  Add editable placeholders for function and task arguments in editors with
  snippet support.

- [x] Add SystemVerilog member completion to the language server.

  Feature branch `lsp_member_completion` uses the interface indexing and package re-export branches. The LSP regressions cover member edits and Go to Definition through modports, typedefs, and indexed access with unsaved source across multiple files.

- [x] Emit an LSP `CompletionItem.kind` for every SystemVerilog member completion.

  Feature branch `lsp_completion_kind` is based on `lsp_member_completion`. Its provider completes members after a receiver and a dot.

  | Completion candidate | LSP `CompletionItemKind` |
  | --- | --- |
  | Module or primitive instance | `Module` (9) |
  | Interface instance or modport | `Interface` (8) |
  | Named generate block, generate loop, named procedural block, or clocking block | `Module` (9) |
  | Module or interface port, modport or clocking signal, struct or union field, class data member, or embedded covergroup | `Field` (5) |
  | Other nets, signals and variables, including visible static locals and ordinary class or covergroup handles | `Variable` (6) |
  | Named event declaration | `Event` (23) |
  | Value parameter, localparam, or explicitly const data declaration | `Constant` (21) |
  | Type parameter, including a local type parameter | `TypeParameter` (25) |
  | Function or task outside a class, including one exposed by a modport | `Function` (3) |
  | Class function or task, including inherited and static methods | `Method` (2) |
  | Built-in string, enum, array, queue, or covergroup operation | `Method` (2) |
  | Named standalone covergroup declaration | `Class` (7) |
  | Assertion property declaration, coverpoint, or cover cross | `Property` (10) |
  | Sequence declaration or named assertion | `Reference` (18) |
  | Candidate with insufficient declaration information, such as an instance of an unavailable design unit | `Text` (1). A known data declaration with an unresolved type still gets its declaration kind. |

  Carry the candidate name and declaration through member enumeration, with an explicit marker for built-ins. Use the declaration's owner and syntax where the symbol metatype groups several kinds together. Identify instances from their declaration syntax and use the resolved type to distinguish interface instantiations. Distinguish value and type parameters from the declaration because both use `kParameter`. Classify forwarded callables and clocking blocks from their resolved declarations. Signals exposed by modports or clocking blocks get the same kind whether forwarded or aliased.

  The language-server regressions check serialized kinds for parsed and recovered input, including inherited members, forwarded and aliased signals, value and type parameters, event typedefs, built-in methods, and named gate primitives. A multi-file hierarchy also covers legacy and ANSI ports, an instance whose design unit is unavailable, and a variable with an unresolved type.

- [x] Insert brackets when completing named generate loops.

  Keep the module completion kind and use a snippet with the cursor between the brackets when the client advertises snippet support. Insert plain brackets for other clients and preserve an index already present in the buffer.

- [x] Catch mixed JSON and string-view comparisons that can fail on MSVC.

  Branch `clang-json-comparison-check` adds a Clang AST check to the clang-tidy CI job for direct comparisons and GoogleTest assertions.

- [x] Add signature help and positional argument inlay hints for SystemVerilog function and task calls. See the [implementation plan](CHANGES.md).

- [x] Show source-backed types, values, scopes, and declarations in SystemVerilog LSP completions. Include the originating typedef for enum values.

- [x] Show the declaring typedef for enum values on hover, with its package qualifier when available, and label variable, net, port, and instance declarations by kind.

  Branch `lsp_hover_details` uses the enum typedef metadata from `lsp_completion_metadata`.
  Hover also shows declared port directions and types, aggregate typedef kinds,
  unpacked dimensions, function and task signatures, and leading declaration comments.
  Show written enum and parameter values, supported integer parameter defaults,
  and struct members on typedefs and variables. Treat dashed comments as
  declaration documentation boundaries.

- [x] Show module documentation at declarations and instantiations.

  Read the first module's documentation from the file header and use adjacent
  comments for later modules. Format headings, paragraphs, nested lists, and HDL
  diagrams and tables in Markdown hover hints.

- [ ] Index SystemVerilog macro definitions and invocations in the project symbol table.

  Resolve each backtick invocation to the active `define` so Go to Definition opens the definition and Find References lists its invocations. Cover object-like and function-like macros, conditional definitions, and `undef` followed by redefinition. Resolving macros defined in headers also depends on the include preprocessing task below.

- [x] Show the active SystemVerilog macro definition and its leading comments in `verible-verilog-ls` hover hints at the definition or an invocation, including definitions from headers. Branch `lsp_macro_hover` reuses function hover comment formatting.

- [x] Complete active macros defined in SystemVerilog include files.

  Branch `lsp_macro_completion` follows nested includes before the cursor using the same macro scan as Go to Definition. It reads unsaved headers and honors conditional directives and `undef`.

- [x] Complete declarations from separately parseable top-level SystemVerilog includes.

  Branch `lsp_scope_completion` tracks include sites for compilation-unit visibility and keeps definition locations in their original headers.

- [x] Complete function-like SystemVerilog macros in `verible-verilog-ls` with parentheses and argument placeholders. Branch `lsp_macro_completion` also provides signature help and inlay hints using the active definition at the invocation.

- [ ] Index symbols from SystemVerilog include files in the including compilation unit's preprocessing context. This is a larger change to project indexing.

  `SymbolTable` already opens literal `include` targets and visits their syntax trees when they parse independently. Its `EnterIncludeFile` comment points to preprocessing for headers that fail standalone parsing. Assess the existing `VerilogPreprocess` include and macro expansion support as the starting point.

  Apply the project's include paths and macro definitions before parsing the combined token stream. Handle nested includes and conditional branches, and retain original file and token locations so Go to Definition and Find References work across include boundaries. Test a header containing a fragment that only parses at its include site and a guarded header whose declarations are referenced from the including file.

  Verible's developer notes call out directives inside macro expansions and propose a standalone preprocessing test suite. The language server discussion covers file lists as input to project-wide symbol resolution. [SystemVerilog Preprocessor (#183)](https://github.com/chipsalliance/verible/issues/183) · [Language server project configuration (#1188)](https://github.com/chipsalliance/verible/issues/1188) · [Parser design](doc/parser_design.md)

- [x] Preserve the original syntax diagnostic when a macro-expansion retry fails. Feature branch `preserve_syntax_diagnostics` is based on `master`.

  In this example, a preprocessing diagnostic at `` `TEST `` masked the syntax diagnostic at `endmodule`, where the parser encounters the incomplete assignment.

  ```systemverilog
  `TEST
  module test ();
      int a;

      assign a = 1
  endmodule
  ```

- [ ] Report the missing semicolon after `assign a = 1` at the insertion point in the example above.
