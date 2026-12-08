# SystemVerilog member completion changes

## Changes already made

- Added member completion after `.` for interfaces, modports, and structs. Completion filters by the typed prefix and supports nested members, indexed arrays of supported types, and package-qualified or imported typedefs.
- Added completion in unfinished continuous assignments, including when the assignment and enclosing module are still being typed.
- Indexed interface declarations and their members for go-to-definition and find-references. Member lookup through a modport respects the members exposed by that modport. Preserved interface type lookup during branch integration.
- Added symbol lookup through explicit and wildcard package imports, including imports in nested scopes. Added package re-export resolution back to the original declaration and diagnostics for conflicting declarations.
- Added symbol-table and language server regression coverage for member completion, definition and reference navigation, and package lookup. Updated JSON comparisons for MSVC compatibility and made reference expectation arrays explicit.

## Changes pending

### Hierarchical member completion

Expand member completion across the elaborated design hierarchy so dotted paths can traverse the following scopes and complete the symbols they expose.

#### Intermediate scopes

- The top-level elaboration root, `$root`.
- Module, interface, program, checker, gate primitive, and user-defined primitive (UDP) instances.
- Named `begin : name` and `fork : name` blocks, plus labeled generate blocks with `[index]` selection for generate loops.
- Task and function scopes for access to their static variables.
- Struct and union objects, class handles, clocking blocks, and covergroup instances.

#### Terminal symbols

- Nets and variables with static lifetime, including `wire`, `logic`, `reg`, and `int` declarations.
- Task and function calls.
- Named event declarations.
- Sequence and property declarations, plus concurrent assertion labels.
- Interface modport definitions, such as `my_if.slave`.
- Object fields and properties, built-in methods such as `.size()`, and covergroup items such as coverpoints and crosses.
