# SystemVerilog member completion changes

## Changes already made

- Added member completion after `.` for interfaces, modports, and structs. Completion filters by the typed prefix and supports nested members, indexed arrays of supported types, and package-qualified or imported typedefs.
- Added completion in unfinished continuous assignments, including when the assignment and enclosing module are still being typed.
- Indexed interface declarations and their members for go-to-definition and find-references. Member lookup through a modport respects the members exposed by that modport. Preserved interface type lookup during branch integration.
- Added symbol lookup through explicit and wildcard package imports, including imports in nested scopes. Added package re-export resolution back to the original declaration and diagnostics for conflicting declarations.
- Added symbol-table and language server regression coverage for member completion, definition and reference navigation, and package lookup. Updated JSON comparisons for MSVC compatibility and made reference expectation arrays explicit.
- Added cross-file completion through module and interface instances, labeled generate blocks, and clocking blocks. Indexed generate paths use the block's declared members for any index. Completion preserves modport visibility and works in unfinished continuous assignments. Go-to-definition and find-references use the same source declarations.
- Added hierarchical completion and navigation through named `begin` and `fork` blocks and through task and function scopes. These paths expose static variables, including variables with inherited static lifetime and explicitly static variables inside automatic scopes.
- Added completion and navigation for named concurrent assertions, with regression coverage for named events, sequences, and properties in instance paths.
- Added completion and navigation for union fields, class properties and methods, and covergroup coverpoints and crosses. Class completion follows inheritance and respects `local` and `protected` visibility.
- Added built-in method completion for unpacked arrays, queues, strings, enums, and covergroups. Method suggestions follow the declared type through typedefs and array subscripts.

Hierarchy completion follows project source declarations. Callable completions insert the name. Go-to-definition and find-references use source declarations where available.
