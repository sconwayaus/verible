# SystemVerilog rename refactoring guide

This is an implementation plan. Track completed stages in [TODO.md](../TODO.md).
Start with **stage 1**. Stages 1 and 2 establish safe interactive rename.
Stage 3 adds editor suggestions. Stages 4–13 extend symbol coverage.
Stages 14 and 15 add optional file moves and further naming suggestions.

Extend the existing `textDocument/prepareRename` and `textDocument/rename` handlers for user-supplied names. Offer concrete naming suggestions through `textDocument/codeAction` using the same edit planner. Keep changes reviewable in the editor. A single-file lint autofix cannot update all callers.

## Working on one stage

1. Pick the first ready, unchecked stage in the recommended order. Skip stages marked
   deferred in [TODO.md](../TODO.md). Work on one feature
   branch per session. Use the listed base and additional merges for each stage. For example, stage 4 can proceed after stage 2 without stage 3.
2. Check that the prerequisite commits are available and that planned prerequisite
   stages have passed their completion checks. Create the branch from its listed
   base and merge each additional dependency in order. Resume an existing branch
   by checking its ancestry first. Keep the plan and checklist on `my_master_merge_script`.
3. Read the relevant tests on that base. Capture current behavior before adding
   resolver support. Implement the stage and run its acceptance cases plus the
   [shared checks](#verification-for-each-branch).
4. Register the branch in [update_origin.sh](../update_origin.sh)
   as `"branch base additional_dependencies"` (omit absent dependencies) and in [merge.sh](../merge.sh)
   as `"origin/branch"`, after its dependencies. Leave pushes to the maintainer.
   Check off the stage after both feature and integrated verification. Record
   pending integration or unsupported cases in the checklist for the next session.

## Existing support and safety requirements

- `SymbolTableHandler::FindRenameLocationsAndCreateEdits` already collects resolved references and groups edits by URI. Its two-file test covers `vara.var1` in a caller. Start with characterization tests for explicit declarations and port labels. Fill gaps in the existing symbol table before considering a separate index.
- Reuse `lsp_project_tracking`, `lsp_project_snapshot` and `lsp_background_analysis` for file-list reconciliation, unsaved buffers and revision checks. Scope project renames to the configured `verible.filelist`, resolved includes and open buffers. Explain in the LS README that unlisted closed consumers, other build configurations and external constraints cannot be checked.
- `lsp_background_analysis` already inherits package imports and re-exports,
  interface member indexing, argument hints, package enum completion and
  package qualification through `lsp_scope_completion`. Check those bindings
  before building another index.
- Keep comments, strings and paths unchanged during symbol rename. Only the optional file move in stage 14 may update paths. Flag known external dependencies such as top-level selections, hierarchical paths in constraints, DPI linkage and UVM factory strings for review. Suppress suggestions when a known dependency cannot be preserved. Test escaped identifiers and their terminating whitespace before enabling them.
- For member renames, account for explicit import and export lists and capture
  through wildcard imports. Check linked declarations, shorthand connections
  and end labels even when ordinary reference lookup omits them.
- Use one current snapshot per request. Return all edits together or decline
  with a reason. An unsafe target has no suggestion. Never fall back to a
  project-wide text replacement.

## Recommended branch sequence

### Stage 1 Local variables and shared rename planning

Create `lsp_local_rename` from `lsp_background_analysis`. No additional merges.

Reuse the snapshot and existing rename handlers. Keep formal arguments for stage 4.

- Share target eligibility between prepare, rename and suggestions. Resolve the cursor by source position to a declaration in one current snapshot. Classify by declaration syntax because `kDataNetVariableInstance` also covers instances. Preserve existing rename support for other symbol kinds.
- Start with explicitly declared procedural variables in supported blocks, functions, tasks and loops. Allow standalone use when the declaration and all uses are provably local. Test shadowing, sibling scopes, reads, writes, initializers and comma-separated declarations. Check named blocks for hierarchical access. Route module nets and variables through project checks even when all visible uses are in one file.
- Validate the replacement as one permitted identifier. Reject keywords, collisions and capture in either direction, including an existing reference that would start resolving to the renamed declaration. Use resolved identity throughout. Deduplicate identical edits by URI and full range, reject conflicting overlaps and return one ordered `WorkspaceEdit`. Report unsafe renames with a reason and suppress unsafe suggestions.
- Recheck the revision before returning edits. Recompute after a change between prepare and rename. The current protocol model only carries `changes`. Add versioned `documentChanges` for supporting clients before offering delayed multi-file actions, or recompute edits when invoked. Test stale open buffers and changed disk files.

**Acceptance tests**

A standalone file with two shadowed variables changes only the selected binding. A keyword, capture or stale request produces no edit. Existing two-file rename tests still pass.

### Stage 2 Module signals and ports

Create `lsp_project_rename` from `lsp_local_rename`. Also merge `lsp_instantiation_diagnostics`.

Use the resolved instance bindings from `check-instantiations`, inherited through `lsp_instantiation_diagnostics`. Defer interface views to stage 9.

- Extract reusable binding information from `analysis/module-instantiation.cc` and the symbol table. Record the resolved module, formal port, actual signal or expression, connection syntax and editable source spans. Make lookup independent of whether diagnostics are enabled.
- Require a configured project for public ports and potentially externally referenced signals. Include hierarchical references, all resolved callers and linked non-ANSI header/body declarations. Start with ANSI ports and simple non-ANSI declarations. Decline ambiguous aliases, missing relevant files, unresolved potential callers, macro-generated names and uncertain conditional bindings. Never return just the resolvable subset.
- Test both directions of each connection below, starting from declarations and unambiguous uses. For a shared shorthand token, require selection at a distinct declaration or use until the editor can disambiguate.

  | Original connection | Child port `data` → `data_i` | Parent net `data` → `payload` |
  | --- | --- | --- |
  | `.data(data)` | `.data_i(data)` | `.data(payload)` |
  | `.data` | `.data_i(data)` | `.data(payload)` |
  | `.data()` | `.data_i()` | unchanged |
  | positional `(data)` | unchanged | `(payload)` |
  | `.*` matching `data` | `.data_i(data), .*` | `.data(payload), .*` |

- Initially block affected wildcards. Enable explicit expansion only after checking old and new implicit matches, including accidental connections to previously unmatched ports. Preserve unrelated connections and comments. Test pass-through ports where one declaration serves as a formal and an actual.
- Apply returned edits in memory to a child, two callers and an unrelated same-named port. Include an unsaved caller and a closed caller. Reparse and resolve, compare bindings and connectivity, assert exact edits and check that no new diagnostics appear. Cover failure cases with zero partial edits.

**Acceptance tests**

Run the matrix above with diagnostics enabled and disabled. Every supported case preserves connectivity. Any unsupported wildcard or ambiguous shorthand selection returns no partial edit.

### Stage 3 Signal and port suggestions

Create `lsp_rename_suggestions` from `lsp_project_rename`. Also merge `port_name_style_rule`.

Reuse the package qualification action and the stage 2 planner. Keep other naming rules for stage 15.

- Follow the `lsp_qualify_package_references` example in `verible-lsp-adapter.cc` for `refactor.rewrite` and action filtering. Offer an action such as “Rename DataIn to data_in in 3 files” only for a verified candidate.
- Agree on supported conversions before implementation. A first option is camel case to snake case for `signal-name-style`. For `port-name-style`, preserve known polarity and direction conventions. Validate against the active rules and respect waivers for diagnostic suggestions. A regex can validate a name but cannot uniquely choose a suffix or infer polarity. Leave ambiguous choices to interactive rename.
- Cover suggestion titles, custom rules, disabled rules, collisions, stale actions and parity with manual rename in LS tests. Verify the renamed source no longer triggers the original suggestion.

**Acceptance tests**

The action and interactive rename return equivalent edits. Waived, ambiguous and stale suggestions yield no edits.

### Stage 4 Functions, tasks and formal arguments

Create `lsp_callable_rename` from `lsp_project_rename`. No additional merges.

Start with `FunctionCallResolvedNamedParameters` and the nested call tests in `symbol-table_test.cc`. Use argument hints to identify existing call mappings.

Update declarations, prototypes, calls, recursive calls, assignments to the implicit function result and matching end labels. Include qualified and imported calls. For a formal `count` → `size`, change `f(.count(count))` to `f(.size(count))`. Keep positional arguments, omitted defaults and caller expressions intact. Test non-ANSI formals, `ref`, output arguments, default expressions and nested calls. Defer class dispatch to the class branch and decline affected DPI imports/exports until linkage is understood.

**Acceptance tests**

Rename a formal from a named call in another file. Check its declaration, body and all named calls. A positional call stays identical. Verify recursive calls and result assignments separately.

### Stage 5 Value parameters, type parameters and localparams

Create `lsp_parameter_rename` from `lsp_project_rename`. No additional merges.

Reuse module signature analysis and named parameter binding tests. Exclude changes to parameter order and values.

Cover dependent defaults, dimensions, casts, generate conditions and named overrides in module, interface and class specializations. In `#(.WIDTH(WIDTH))` resolve the formal and caller independently. Keep positional overrides ordered. Include resolved `defparam` paths or decline the rename.

**Acceptance tests**

Rename both sides of a named override independently in separate tests. Verify type specialization, shadowed localparams and refusal for unresolved overrides.

### Stage 6 Module names

Create `lsp_module_rename` from `lsp_project_rename`. No additional merges.

Reuse resolved instance types and CST declaration labels. Leave filenames and top-level build settings for separate review.

Update declarations, `endmodule : name`, every instantiation type and resolved `bind` targets and bound types. For `fifo #(...) u_fifo (...)`, renaming `fifo` leaves `u_fifo` intact. Test multiple instances per statement and reject ambiguous library or configuration bindings.

**Acceptance tests**

Two callers change type, all instance names stay fixed and the closing label matches. An ambiguous target blocks every edit.

### Stage 7 Instances and named scopes

Create `lsp_hierarchy_rename` from `lsp_project_rename`. No additional merges.

Extend the existing hierarchical reference test and use generate and procedural scope nodes.

Rename module and interface instances, named generate blocks, procedural blocks and genvars. Update only the selected segment in paths such as `top.lanes[2].u_fifo.data`, plus matching labels, `disable` targets and bound instance paths. Test indexed arrays and repeated labels under different parents. Exclude synthesized `genblkN` names.

**Acceptance tests**

Select each segment of an indexed path separately. Verify the exact segment, matching labels and disable targets. Reject an unresolved path.

### Stage 8 Package names

Create `lsp_package_rename` from `lsp_project_rename`. No additional merges.

Reuse `fix-package_imports` and `fix-package_reexports`. Leave filenames unchanged. Member spellings belong to their respective symbol stages.

Update package declarations, end labels, explicit and wildcard imports, named and wildcard re-exports and `pkg::member` qualifiers. Test a consumer importing through a second package. Unqualified uses retain their spelling and must still bind to the same member.

**Acceptance tests**

Resolve a three-file import and re-export chain before and after the rename. A conflicting package name produces no edits.

### Stage 9 Interfaces, modports and clocking blocks

Create `lsp_interface_rename` from `lsp_project_rename`. No additional merges.

Extend `InterfaceModportMemberReferences` and `InterfaceModportLimitsMemberLookup` from the symbol-table tests. Exclude unresolved virtual interface dispatch.

Cover declarations, end labels, instantiations, typed ports, virtual interfaces and parameterized types. Treat the interface type, modport and port name in `bus_if.master bus` as distinct targets. Include clocking blocks, member access and modport imports/exports. Preserve explicit aliases and check implicit connections before changing shared signals.

**Acceptance tests**

Rename each target separately in a typed port and a virtual interface fixture. Check visibility, aliases and connectivity after each edit.

### Stage 10 Typedefs, enums and aggregate members

Create `lsp_type_rename` from `lsp_project_rename`. No additional merges.

Reuse package enum resolution and typed member lookup. Leave class definitions for stage 11.

Cover type references, casts, scoped names, enum literals, field selectors and named assignment-pattern keys. Keep typedef aliases independent of their underlying types. Reuse `CanonicalReferenceTarget` for enum aliases. Test identical field names on unrelated types and decline unresolved aggregate contexts.

**Acceptance tests**

A scoped enum literal and its imported alias change together exactly once per occurrence. A field rename changes only keys and selectors of the correct type.

### Stage 11 Classes, fields and methods

Create `lsp_class_rename` from `lsp_callable_rename`. No additional merges.

Extend the out-of-line function, task and constructor tests. Reuse stage 4 for callable arguments.

Link forward declarations, parameterized types, `extends`, static scope qualifiers, extern prototypes and out-of-line definitions. In `C::new` only the class name changes. Resolve fields, methods and arguments through typed handles, `this` and `super`. Test shadowing by constructor arguments. Decline virtual methods until the complete override family can be renamed together without creating or breaking an override.

**Acceptance tests**

Rename across a prototype, definition and typed caller. Verify constructor syntax, inherited uses and an unchanged shadowing local. Reject incomplete override families.

### Stage 12 Assertions, coverage and constraints

Create `lsp_verification_rename` from `lsp_callable_rename`. No additional merges.

Reuse property, sequence and coverage nodes and stage 4 formal argument handling. Exclude unsupported generated names.

Characterize properties, sequences, their formal arguments, assertion labels, covergroups, coverpoints, crosses, bins and named constraints. Enable each kind only after testing declaration and reference coverage, including inherited constraints and cross references.

**Acceptance tests**

For each enabled kind, test a resolved use and an ambiguous use. Check named sequence arguments, cross references and inherited constraints. Document remaining unsupported kinds.

### Stage 13 Macros and macro arguments

Create `lsp_macro_rename` from `lsp_project_rename`. Also merge `lsp_macro_references`, `lsp_macro_header_definition`.

Reuse header lookup and macro reference tracking. Keep preprocessor identities separate from SystemVerilog declarations.

Track active definitions, invocations, conditional tests, `undef` and redefinitions in compilation order. Scope macro arguments to one definition. Decline ambiguous configurations, token pasting, stringification and generated identifiers until source mapping is reliable.

**Acceptance tests**

Test two definitions separated by an undefinition, an included header and a same-spelled signal. Only uses of the selected active definition change. Reject unsafe expansions.

### Stage 14 Optional file moves

Create `lsp_rename_files` from `lsp_module_rename`. Also merge `lsp_package_rename`.

Reuse the module and package filename checks and LSP workspace edit model. Keep ordinary symbol rename available independently.

Show filename-rule implications separately. Offer a reviewed file move only with client resource-operation support and an unambiguous file owner. Check path collisions, case-only moves, file lists, includes and build references. Leave multi-declaration files in place by default. Test cancellation and unsupported clients.

**Acceptance tests**

Preview the move and all path edits together. Test successful application in a temporary project. Cancellation, unresolved build references and unsupported clients must leave files in place.

### Stage 15 Additional naming suggestions

**Deferred.** Stage 15 depends on the code action filtering planned for Stage 3,
which is also deferred.

Create `lsp_symbol_suggestions` from `lsp_rename_suggestions`. Also merge `lsp_parameter_rename`, `lsp_interface_rename`, `lsp_type_rename`, `interface_name_style_regex`, `parameter_type_name_style_regex`, `enum_name_declaration_style`, `struct_union_name_style_regex`.

Reuse stage 3 action filtering for parameters, interfaces, enums and aggregates. Exclude new lint rules and file moves.

Review `interface_name_style_regex`, `parameter_type_name_style_regex`, `enum_name_declaration_style` and `struct_union_name_style_regex`. The fork's `package-name-style` changes the package filename checker and `module_name_style_rule` is a placeholder. Keep interactive rename available without a style rule. Test that renaming a type never silently renames its instances or files.

**Acceptance tests**

For each supported rule, test one valid conversion and one ambiguous or waived case. Verify the action agrees with manual rename and clears the diagnostic.

## Verification for each branch

- For every symbol kind, test rename from both declaration and use. Include matching end labels, linked declarations, a same-spelled unrelated symbol and a collision. Apply the edits, reparse and check that each use still binds to its intended declaration. Test refusal when one required occurrence is uneditable or unresolved. Check shared headers in every known inclusion context and reject conflicting edits.
- Add focused C++ cases in `verible/verilog/analysis/symbol-table_test.cc`
  or `module-instantiation_test.cc` for binding changes. Exercise the edit
  planner in `verible/verilog/tools/ls/symbol-table-handler_test.cc` and
  requests, capabilities and responses in `verilog-language-server_test.cc`.
- For project edits include an unsaved file, a closed caller and an unrelated
  declaration. Assert exact URIs, ranges and replacements, no duplicate or
  overlapping edits, no new binding errors and unchanged unrelated source.
  Recheck after edits between prepare and rename. For suggestions, test
  action filtering and the result after the edit is applied.
- Update the [language server README](../verible/verilog/tools/ls/README.md)
  with supported cases, refusal reasons and project setup. Follow the
  [development guide](development.md) and the repository MSVC checks in
  [AGENTS.md](../AGENTS.md) for affected C++ files. Run the JSON comparison
  checker on integrated changes if unavailable on the feature branch.
- Run the following suite on the feature branch and again on integrated
  `my_master`. Resolve regressions before starting a dependent stage.

```sh
bazel test //verible/verilog/analysis/... //verible/verilog/tools/ls/... //verible/common/lsp/...
```
