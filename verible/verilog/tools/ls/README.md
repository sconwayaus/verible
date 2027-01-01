# SystemVerilog Language Server

The language server can be hooked up to your IDE or text editor to provide
assistance while programming. It helps highlight syntax errors or lint
violations and provides fixes for issues if they are available.

The language server is part of the Verible suite and called
`verible-verilog-ls`.

### This is work in progress

There are a few changes in the review pipeline, so here is the current
progress

  - [x] Publish diagnostics for syntax errors and lint rules
    - [x] Use lint configuration from `.rules.verible_lint` instead of all enabled
  - [x] Provide code actions for autofixes provided by lint rules
  - [x] Generate file symbol outline ('navigation tree')
  - [x] Provide formatting.
  - [x] Highlight all the symbols that are the same as current under cursor.
    - [ ] Take scope and type into account to only highlight _same_ symbols.
  - [o] Provide useful information on hover
        ([#1187](https://github.com/chipsalliance/verible/issues/1187))
        Experimental right now, enable with `--lsp_enable_hover`
  - [x] Complete module instance, interface, modport, struct, generate block, and clocking block members after `.`.
  - [x] Complete package names in `import` declarations using packages indexed from `verible.filelist` and open buffers.
  - [x] Complete package enum values after `package_name::` and suggest visible imported enum values by name.
  - [x] Qualify imported references through the **Qualify package references** code action. Place the cursor on a reference or select a range to insert the declaring package name. Import declarations stay in place.
  - [x] Complete static variables through named procedural blocks and task and function scopes.
  - [x] Complete union fields, visible class members, coverage items, and type-specific built-in methods.
  - [x] Show signature help while typing calls to user-defined functions and tasks with a parameter list in the declaration header.
  - [x] Show parameter name inlay hints for positional arguments. Enable inlay hints in your editor to display them.
  - [x] Find definition of a symbol even if in another file (check [Configuring the Language Server for a project](#configuring-the-language-server-for-a-project)).
  - [x] Find references of a symbol even if in another file (check [Configuring the Language Server for a project](#configuring-the-language-server-for-a-project)).
  - [ ] Find declaration of a symbol even if in another file.
        ([#1189](https://github.com/chipsalliance/verible/issues/1189))
  - [x] Open literal include filenames with Go to Definition or document links.
        ([#1190](https://github.com/chipsalliance/verible/issues/1190))
  - [x] Rename explicitly declared procedural variables.

## Renaming a variable

Invoke your editor's Rename command on the declaration or a use. For example,
renaming the outer `count` below changes its declaration and
the final assignment. The inner variable keeps its name.

```systemverilog
initial begin
  int count = 0;
  begin
    int count = 2;
    count++;
  end
  count = count + 1;
end
```

Standalone rename supports local variables in procedural blocks, functions,
tasks and typed `for` initializers when their uses are confined to local
scopes. Static variables accessible through named blocks or subroutines,
module signals and ports require a configured
[project file list](#configuring-the-language-server-for-a-project).
Include all callers in `verible.filelist`. The server sees listed files,
resolved includes and open buffers, including unsaved edits. It cannot check
unlisted closed consumers, other build configurations, external constraints,
DPI linkage or names embedded in strings. Review project edits before applying
them, particularly for implicit port connections.

Choose a different ordinary identifier. Keywords, conflicting declarations,
changes that would hide or capture a reference, and incomplete local bindings
can cause the server to refuse the rename. The server rejects escaped
spellings of either the old or proposed name in the local scope. Locals
whose scope contains macro calls or conditional compilation are unsupported.
Comments, strings and paths stay unchanged. If a file changes
while the server prepares edits, retry the command on the current buffer.

### Renaming an instance, named block or genvar

List the design and its callers in `verible.filelist`. Select a module or
interface instance, a named generate or procedural block, or a genvar at
its declaration or a resolved use. In `top.lanes[2].u_fifo[1].data`, selecting
`lanes` changes that block's name, its matching end label and references to
that block. Both indices and the other path segments stay unchanged. You can
also select a matching `end` or `join` label, a `disable` target or an instance
path in a `bind` directive.

The server declines incomplete paths, conflicting bindings in shared headers,
mismatched labels and names that would hide another reference. Synthesized
names such as `genblk1` have no source declaration to rename. The server
checks implicit port connections in the caller scope. A shorthand or
wildcard that could use either name can prevent verification. Review external
constraints, unlisted consumers and paths stored in strings separately.

### Renaming a module signal or port

Select a declaration, a resolved use such as `u.data`, or one side of an
explicit connection such as `.data(data)`. The label names the child port.
The expression refers to the caller's signal. Simple non-ANSI ports update
both the header and the body. Positional connections keep their order.

For `.data`, select a separate declaration or use to choose which side to
rename. Renaming the port to `data_i` produces `.data_i(data)`. Renaming the
signal to `payload` produces `.data(payload)`. For a matching `.*`, the
server adds the explicit connection before the wildcard and leaves the
other connections implicit. A wildcard can use a value parameter for an input.
A wildcard package import contributes a name only after an earlier reference
has imported it. An unmatched wildcard keeps using the input default, if any.
These checks run even with instantiation
diagnostics disabled.

Port rename updates the labels that identify the selected declaration.
Omitted ports stay omitted. Open connections, wrong or undeclared actuals,
and unrelated extra labels keep their original wiring. Repeated labels for
the selected port are all renamed. A shorthand
`.data` becomes `.data_i(data)` even if the caller has yet to declare `data`.
An unmatched wildcard stays unchanged if it would still be unmatched.

The server declines the whole rename if it cannot verify the bindings.
Examples include missing or unparseable sources, ambiguous callers,
aliased ports, conflicting uses of a shared header, or a new name that
would accidentally connect an omitted port.
An ambiguous instance of another module can stay unchanged during a port
rename. The server checks whether a shorthand or wildcard could use the
selected signal under its old or new name in the caller's scope. An unresolved
unqualified signal in a separate module, such as the expression in
`.reset(reset)`, does not block a port rename when lookup cannot reach the
selected declaration. Unresolved hierarchical references still block rename.
Include only one definition of each module in the project, including testbenches.
Project renames support an include guard around macro definitions alone.
A standalone macro item such as `` `SET `` is also supported if
its sole definition expands to a plain decimal assignment such as `b = 1;`
and the assigned identifier differs from both names. Other macro calls and
conditional compilation can prevent verification. Check external top-level
selections, constraint paths and UVM factory strings separately.

### Renaming a function, task or formal argument

Select the declaration or a resolved use. Renaming a function or task updates
calls, including recursive, qualified and imported calls, explicit imports
and exports, linked modport prototypes and matching end labels. Assignments
to a function's implicit result follow the function name.

Configure [`verible.filelist`](#configuring-the-language-server-for-a-project)
with all callers before renaming a formal argument. Without a file list,
function and task names can still be renamed within the open sources and
resolved includes. Closed callers outside that scope will keep the old name.

For example, select the label after the dot in `f(.count(count))` and rename
it to `size`. The call becomes `f(.size(count))`. The declaration, body,
default expressions and other named calls follow the formal. The caller's
variable, positional arguments and omitted defaults stay unchanged.
Both header and non-ANSI argument declarations are supported.

The server declines DPI imports and exports, incompatible
prototypes and renames that could change which declaration a name refers to.
Missing files, unresolved occurrences, conflicting bindings in shared headers,
macros and conditional compilation can also prevent a complete rename.

### Renaming a parameter or localparam

Include all callers in `verible.filelist`. Select the declaration or a
resolved use of a value parameter, type parameter or localparam. In
`child #(.WIDTH(WIDTH)) u();`, select the first `WIDTH` to rename the
child parameter and its override labels. Select the second to rename the
caller’s declaration and uses. Positional overrides stay in order. The
server updates references in defaults, dimensions, casts, generate conditions
and module, interface and class specializations.

For module parameters and localparams, the server checks whether a shorthand
or wildcard port connection could use the old or new name in the caller.
An unrelated connection such as `soc dut(.*);` in a testbench allows renaming
a localparam inside the RAM. Use explicit port expressions for affected
connections. Guarded macro definitions and standalone macros that expand to
a simple assignment to an unrelated identifier are supported.

The server declines parameter rename for unresolved named overrides,
duplicate labels for the selected parameter, conflicting shared bindings,
name capture or `defparam`. Other macro calls and conditional compilation
can prevent verification. Review external overrides supplied by build
scripts separately.

### Renaming a module

List the module and its callers in `verible.filelist`. Select the declaration,
its matching `endmodule : name` label, an instantiation type, or a resolved
`bind` target or bound type. For example, renaming `fifo` to `fifo_core`
changes `fifo #(.N(2)) a(), b();` to `fifo_core #(.N(2)) a(), b();`.
The instance names and parameter overrides stay the same.

The server declines the entire rename for duplicate or nested module
declarations, mismatched labels, conflicting include contexts, incomplete
sources, unresolved `bind` references, or library and configuration declarations.
Unverified macro expansions and conditional compilation can also prevent
verification.
Review filenames, build settings that select a top module, external
constraints and unlisted consumers separately. Rename leaves those unchanged.

### Renaming a package

Include the package and all consumers in `verible.filelist`. Select the
package name in its declaration, matching closing label, import, export or
qualified use. Renaming `cfg` to `settings` updates `endpackage : cfg`,
`import cfg::W`, `export cfg::*` and `cfg::W`. Named and wildcard imports
and re-exports follow the same rule. A consumer importing through another
package keeps its unqualified `W`. Member names and filenames stay unchanged.

The server declines conflicting names, mismatched closing labels, incomplete
package references and conflicting bindings in shared headers. Macro calls,
conditional compilation and missing sources can also prevent verification.
Review external consumers and any package filename conventions separately.

### Renaming interfaces, modports and clocking blocks

Configure a complete [project file list](#adding-veriblefilelist-for-project-wide-symbol-discovery).
Each name in `bus_if.master bus` is a separate target. Select `bus_if` to
rename the interface, `master` to rename the view, or `bus` to rename the
port. The server follows resolved instances, parameterized types, typed
ports and virtual interface declarations. It updates matching closing labels,
clocking references, and modport imports and exports.

A forwarded member such as `input data` shares the signal's name. In
`.valid(data)` and `sampled = data`, the explicit names `valid` and
`sampled` have their own uses. Renaming `data` updates the expressions and
forwarded uses while preserving those aliases. For shorthand and wildcard
connections, select a separate declaration or use. The server can expand
the connection to keep the original formal and actual linked.

The server declines ambiguous or unresolved bindings, including virtual
dispatch it cannot resolve, hidden members, conflicting shared headers,
mismatched closing labels and changes that would alter implicit connections.
Review external constraints and consumers outside the project separately.

### Renaming a typedef, enum literal or aggregate field

Provide a complete `verible.filelist` and select a declaration or a use.
Renaming a typedef updates its type references, including scoped names and
casts. In `typedef word_t alias_t;`, renaming `word_t` leaves `alias_t` and
its uses intact. Renaming an enum literal updates explicit imports,
re-exports, qualified names and unqualified uses of the same declaration.

For a struct or union field, the server follows the receiver type through
typedefs. It updates matching selectors and named assignment-pattern keys
in initializers, assignments, explicitly typed patterns and nested fields.
In `item = '{flag:flag};`, the key on the left denotes the field and the
expression on the right uses its own binding.

The server declines the entire rename for ambiguous declarations, name
capture, conflicting header bindings, or unresolved selectors or pattern
keys that could refer to the selected name. Patterns whose destination
depends on a call argument or an unsupported expression can require an
explicit type. Review consumers outside the project file list separately.

### Renaming a class, field, method or method argument

Configure [`verible.filelist`](#configuring-the-language-server-for-a-project)
with the complete project, including callers and derived classes. Select a
declaration or a resolved use. A class rename updates forward declarations,
parameterized types, imports, `extends`, scope qualifiers and matching end
labels. In `C::new` only `C` changes.

A field or nonvirtual method rename follows typed handles, inherited uses,
`this`, `super` and static qualifiers. The server links extern prototypes to
out-of-line definitions and updates matching end labels. In a constructor,
renaming the field in `this.value = value` preserves the shadowing argument.
Renaming that argument updates named constructor calls such as
`new(.value(value))` and leaves the caller's expression intact.

The server declines virtual method names. It can rename a virtual method's
argument when it verifies the entire override family and matching signatures
in the project. Missing definitions, unresolved bases, incompatible signatures,
name capture and conflicting bindings in shared headers can block the edit.

Strings, including UVM factory names, stay unchanged. Review registrations
and lookups by string separately. The server can only check listed sources,
resolved includes and open buffers. Other build configurations and unlisted
closed callers may still refer to the original name.

### Renaming assertions, coverage items and constraints

Configure a complete [project file list](#configuring-the-language-server-for-a-project)
before renaming a verification name. Select a declaration or a resolved use.
Properties and sequences include matching end labels, imports and calls.
Renaming a formal in `seq(.value(data))` updates the declaration, body and
named argument label. The caller's expression stays intact. Concurrent
assertion labels include resolved hierarchical references.

The server also supports covergroups, explicitly named coverpoints, crosses
and bins. For example, renaming `high` in `binsof(point_a.high)` updates the
bin in `point_a` and its selectors. A bin with the same name in a different
coverpoint keeps its name. A coverpoint rename also updates cross operands.

Renaming an inline class constraint updates inherited references, including
`constraint_mode` calls. A derived constraint with the same name overrides
the base constraint. The server renames the entire verified override family
together and declines the request if inheritance is incomplete or the new
name conflicts anywhere in that family.

Implicit coverpoint names, generated names, immediate assertion labels and
out-of-line constraint definitions are unsupported. Ambiguous references,
mismatched end labels, unresolved uses and conflicting bindings in shared
headers can prevent a complete rename.

### Renaming macros and macro arguments

Select a macro name in its definition, invocation, active conditional test
or undefinition. Enter the new name without a backtick. Compiler directive
names such as `ifdef` and `timescale` are reserved. The server follows
the selected definition through its uses and matching undefinition. A later
definition has its own references. An active `` `undefineall `` ends the
lifetime of all current definitions. Signals with the same name keep their
spelling.

```systemverilog
`define WIDTH 8
module m;
  logic WIDTH;
  localparam A = `WIDTH;
  `undef WIDTH
  `define WIDTH 16
  localparam B = `WIDTH;
endmodule
```

Renaming the first invocation to `SIZE` changes the first definition,
the value expression for `A` and the matching `` `undef WIDTH ``. The second
definition still supplies `B`.

Select a formal parameter in a macro header or its use in the body.
Renaming `x` in `` `define DOUBLE(x) ((x) + (x)) `` changes the three
occurrences of `x` in that definition. Actual arguments, comments and
strings keep their spelling. A parameter spelled like a SystemVerilog
keyword, such as `type`, follows the same substitution rules.

The server processes `verible.filelist` in order as one compilation unit,
using configured include directories and `+define+NAME=value` entries.
Includes are processed at their point of use. Unsaved buffers take
precedence over disk. Each unlisted open source starts a separate scan
unless a scan already reached it through an include. Without a file list,
the server uses open sources and their resolved includes. Include all
closed callers in the list. Other build configurations and unlisted closed
files are outside this scope.

The server declines a rename when a source is missing, a shared occurrence
has conflicting bindings, a conditional use is ambiguous, or the new name
would collide with another macro or capture a parameter. Token pasting,
stringification, generated declarations and references inside macro
expansions can also prevent a complete rename.

## Background project analysis

The server builds project symbols on one worker. Local diagnostics, document
outlines and formatting use the current editor text during a rebuild. A save
or a request for project symbols schedules work immediately. Other edits
restart a 500 ms idle timer. Set `--lsp_analysis_debounce_ms` to change the
delay or `--lsp_background_analysis=false` to use synchronous analysis.

Project requests wait for current symbols. If another edit invalidates their
input, the server can reply with LSP error `ContentModified` (-32801).
Cancellation uses `RequestCancelled` (-32800). Incomplete calls and member
expressions may still require a full temporary analysis on the worker.

## SystemVerilog completion

Invoke the editor's completion command while editing a SystemVerilog file.
For example, in an expression, typing `cou` offers a visible
`count_total` with its declared type, such as `logic [15:0]`. An inner
declaration of the same name takes precedence in its scope. Completion also
triggers after `.` and `::`, and after a space or comma in a package import.
The edit replaces the identifier under the cursor, including any suffix to
the right of the cursor. It preserves the receiver and surrounding code.
Function, task, and built-in method completions insert parentheses in call
positions where the argument list is missing. Editors with snippet support
get editable placeholders for formal parameters declared in a function or
task header. Editors without snippet support get plain `()`.

Typing a backtick offers macros active at that point, including definitions
from headers reached through configured include paths. Function-like macros
complete with parentheses and editable formal parameter names in clients that
support snippets. Signature help shows the formal list and the active
parameter while you type. Inlay hints label positional macro arguments.

For example,
`` `BO `` can complete to `` `BOB_MACRO `` after its definition. With
`--lsp_enable_hover`, hovering over the invocation shows its active
`` `define `` directive.

Symbol completion uses the latest editor buffer and the same symbol table used
for Go to Definition. A `verible.filelist` enables lookup in closed project
files. The completion provider tries small punctuation repairs on a private
copy of incomplete input. It uses UTF-16 positions, the LSP default.

| Context | Coverage |
| --- | --- |
| Unqualified expressions and statements | Module and interface ports, nets, variables, parameters, localparams, genvars, enum literals, functions, tasks, and formal arguments. Lookup walks enclosing scopes, including named and unnamed procedural and generate scopes and loop scopes. Later procedural locals and sibling declarations are excluded. The resolver does not separate a named generate loop's header from its body in all cases. |
| Compilation units and project visibility | Ordinary top-level declarations and imports are visible in their compilation unit, including declarations and imports from separately parseable headers. The project index still uses a shared root, so same-name compilation-unit declarations may collide. The file list models one project-wide design namespace without library maps or explicit multi-file compilation-unit groupings. |
| Types and instantiation | In recognized type positions, completion includes built-in types, indexed typedefs and classes, and type parameters. Instantiation positions also expose indexed module, interface, and program names. The parser needs enough following syntax to distinguish a type from an expression or a declaration name. |
| Packages and classes after `::` | Package names in imports and qualified package members were already supported. Unqualified lookup now uses the same explicit and wildcard import and export resolver for all supported declaration kinds. Ambiguous imports are omitted. Class qualifiers offer accessible static members and nested types. Parameter specialization remains limited to the resolver's underlying declaration model. |
| Members and hierarchy after `.` | Existing resolver-backed support includes structs, unions, classes, inheritance, `this` and `super`, interfaces, indexed chains, clocking blocks, modports, and named hierarchy such as generate blocks. The provider also has built-in string, enum, array, associative array, queue, and covergroup methods. Unresolved receiver types and generic interface ports without a known view remain unresolved. |
| Named associations | Suggest ports or overridable parameters from the instantiated declaration and omit names already named in that list. Expressions inside an association use the caller's scope. Recovery needs enough enclosing instance syntax to identify the design and list. |
| Macros and system routines | The lexer recognizes macros and system task/function identifiers. Backtick completion follows active macro definitions through includes. System routines have no completion catalogue. |
| Assertions, clocking and coverage | Ordinary visible symbols, indexed properties and sequences, and existing member completion apply. Dedicated grammar-aware suggestions for assertion, sequence, clocking and coverage constructs depend on more specific context and resolver information. |
| Includes and conditional compilation | The index follows project include paths for separately parseable includes. It lacks a compilation-unit preprocessing pass that consistently applies file-list defines, expands include fragments, and identifies the active branch at the cursor. |
| Incomplete or ambiguous input | Recovery handles a partial identifier, missing statement punctuation, and unfinished member or scope expressions when the parser can recover the surrounding construct. Overloads that the index represents as conflicting declarations are omitted. The server dispatches edits in order, ignores older document versions, and discards cancelled or superseded completion requests. Cancellation is checked between stages of parsing and index work. |

## Configuring the Language Server for a project

### Adding `verible.filelist` for project-wide symbol discovery

`verible-verilog-ls` by default loads and analyses only currently edited files in the editor.
To be able to utilize such features as going to definition, going to references, printing hover info project-wide, add a `verible.filelist` file to the project.

`verible.filelist` is a file containing a list of design files (listed line by line).
It is used to collect data necessary to build a symbol table and other helper structures to allow Language Server to find symbols' origin and type to support afore-mentioned features.

Package completion uses those indexed declarations. Invoke completion after
`package_name::` or while typing a name made visible by an import.

If a list of files used in design is already present, it can just be linked in the project root under name `verible.filelist`.
Otherwise, it can be easily created using such tools as `find`, e.g.:

```bash
find . -name "*.sv" -o -name "*.svh" -o -name "*.v" | sort > verible.filelist
```

Source paths can be absolute or relative to the file list. If a relative
entry is missing there, the server also checks the project root. For example,
`./sim/test.sv` in `.vscode/verible.filelist` resolves to `sim/test.sv` in the
workspace when `.vscode/sim/test.sv` is absent.
It is possible to change the default name of the filelist with the `--file_list_path <new-file-name>` flag.

Use `+incdir+path` in the file list or on the command line to configure
include directories. The language server also accepts comma-separated paths
through `--include_dir_paths`. Relative include directories are interpreted
from the server's working directory. Quoted includes search that working
directory first. Angle-bracket includes search the configured include
directories, or the source root when none are configured.

Open documents use the editor's current contents, including unsaved edits.
The server accepts save and watched-file notifications and checks source files,
includes, and the file list for external changes before project symbol analysis.
Closing a document restores its disk contents if it is listed in the project.
An unlisted document is removed from project-wide analysis on close unless it
is referenced by an include. Relative `+incdir+` entries also fall back to the
file list's directory and then the workspace root for nested file lists.

### Project Root
The Language Server looks for the `verible.filelist` file in the project root.

#### From Editor
The project root is typically determined by the editor and sent to the language server.
The provided workspace directory can vary between editors, usually it is a directory:

* Where the editor was started,
* Where the editor found the root of the project (e.g. based on `.git` directory)
* That is provided by the user in the project's settings in the editor.

#### Fallback
If there is no valid project root directory provided by the editor, Verible falls back to use the current directory.

You can override the project root that is used with the environment variable `VERIBLE_LS_PROJECTROOT_OVERRIDE`.
If that is set, it takes precedence over the editor-provided project root.

### Adding project-specific linter configuration

By default, Language Server publishes all possible linting issues for a given document.
It is possible to disable certain linter warnings for a given project using the `.rules.verible_lint` file.
It is a simple file that consists of comma-separated or newline-separated settings for rules, e.g.:

```
-module-filename
+posix-eof
-no-tabs
```

Disables the check for matching module and file name, tabs instead of spaces and enables rule disallowing ending file without an empty newline.
For more information on linter setup and available flags, check [SystemVerilog Style Linter](../lint/README.md).

Possibly the easiest way to introduce per-project linter configuration for the Language Server would be to run it with `--rules_config_search` path.
It will search for the `.rules.verible_lint` file up in the directory hierarchy with respect to the file's current path.

It is also possible to provide a direct path to the linter configuration, e.g.:
```bash
verible-verilog-ls --rules_config <path-to-config>
```

Or provide rules configuration directly, e.g.:
```bash
verible-verilog-ls --rules=+line-length=length:80,-no-tabs
```

### Module instantiation diagnostics

Enable module instantiation diagnostics with
`--lsp_check_instantiations=true` to publish findings alongside syntax and
lint diagnostics. Local diagnostics appear immediately. In background mode,
edits and configuration changes clear stale findings while the worker checks
the latest resolved project after the analysis debounce. Push notifications
and diagnostic requests use the same results for open files. Checking is
opt-in because it can delay requests waiting for the worker. Set up `verible.filelist`
to discover declarations across files. Edits to open declarations, including
unsaved changes, refresh diagnostics for open callers. Clients can also send
`workspace/didChangeWatchedFiles` for indexed source files that change on
disk. Open editor buffers take precedence over disk contents.

Set launch options in VS Code using the extension's **Verible → Arguments**
setting (`verible.arguments`). For example, this configuration also reports
omitted output ports.

```json
{
  "verible.arguments": [
    "--lsp_check_instantiations=true",
    "--instantiation_omitted_input=true",
    "--instantiation_omitted_output=true",
    "--instantiation_omitted_inout=false"
  ]
}
```

When checks are enabled, the defaults are input enabled, output disabled
and inout disabled. The standalone project command remains available for
full-project checks.
Explicitly empty input connections are independent of the direction options.

A client that updates configuration without restarting the server can send
`workspace/didChangeConfiguration` with
`settings.verible.instantiationChecks` containing boolean fields `enabled`,
`omittedInput`, `omittedOutput` and `omittedInout`. Missing fields fall
back to the launch flags. Diagnostics have source `verible-instantiation` and
include the same codes as the [project command](../project/README.md#check-instantiations),
which also describes the analysis limits.

### Other customizations of the Language Server

To check other configuration options for the `verible-verilog-ls`, run:

```bash
verible-verilog-ls --helpfull
```

## Hooking up to editor

After [installing the verible tools](../../../README.md#installation), you
can configure your editor to use the language server.

This will be specific to your editor. In essence, you need to tell
it to start the `verible-verilog-ls` language server whenever it works with
Verilog or SystemVerilog files.

Here are a few common editors, but there are many more that support language
servers. If you have configured it for your editor, consider sending
a pull request that adds a section to this README (or file an issue an
mention what you had to do and we add it here).

In alphabetical order

### Emacs

The `lsp-mode` needs to be installed from wherever you get your emacs
packages.

Here is a simple setup: put this in your `~/.emacs` file
and make sure the binary is in your `$PATH` (or use full path).

```elisp
(require 'lsp-mode)
(add-to-list 'lsp-language-id-configuration '(verilog-mode . "verilog"))
(lsp-register-client
 (make-lsp-client :new-connection (lsp-stdio-connection "verible-verilog-ls")
                  :major-modes '(verilog-mode)
                  :server-id 'verible-ls))

(add-hook 'verilog-mode-hook 'lsp)
```

It is also possible to automatically configure `eglot` and `lsp-mode` using
the [verilog-ext](https://github.com/gmlarumbe/verilog-ext.git) package:
```elisp
(require 'verilog-ext)
(verilog-ext-mode-setup)
(verilog-ext-eglot-set-server 've-verible-ls) ;`eglot' config
(verilog-ext-lsp-set-server 've-verible-ls)   ; `lsp' config
```

### Kakoune

First, go to [kak-lsp](https://github.com/kak-lsp/kak-lsp) project and follow the installation and configuration steps.
Then, either find a `kak-lsp.toml` language server configuration file or create a new one in the `~/.config/kak-lsp` directory (using [a default template](https://github.com/kak-lsp/kak-lsp/blob/master/kak-lsp.toml) from the project repository).

After this, in the `kak-lsp.toml` file create a new entry:

```toml
[languages.verilog]
filetypes = ["v", "sv"]
roots = ["verible.filelist", ".git"]
command = "verible-verilog-ls"
offset_encoding = "utf-8"
```

To add additional configuration arguments to the `verible-verilog-ls`, add `args` list, e.g.:

```toml
args = ["--rules_config_search"]
```

Later, in the `kakrc` file (usually located in `~/.config/kak/kakrc`), adjust a hook for enabling Language Server to start for `verilog` language, e.g.:

```kak
hook global WinSetOption filetype=(rust|python|go|javascript|typescript|c|cpp|verilog) %{
    lsp-enable-window
}
```

### Kate

https://docs.kde.org/trunk5/en/kate/kate/kate-application-plugin-lspclient.html

First, enable LSP by checking `Settings > Configure Kate > Plugins > LSP Client`
Then, there is a new `{} LSP Client` icon appearing on the left of the configure dialog. In the _User Server Settings_ tab, enter the lsp server configuration
to get it started up on our Verilog/SystemVerilog projects.

```json
{
    "servers": {
        "verilog": {
            "command": ["verible-verilog-ls"],
            "root": "",
            "url": "https://github.com/chipsalliance/verible"
        },
        "systemverilog": {
            "command": ["verible-verilog-ls"],
            "root": "",
            "url": "https://github.com/chipsalliance/verible"
        }
    }
}
```

It is possible to provide additional flags and arguments in `command` entry as list, e.g. `["verible-verilog-ls", "--rules_config_search"]`.

### Neovim

Make sure to have version `0.5.0` or newer and install the [nvim-lspconfig](https://github.com/neovim/nvim-lspconfig/) plugin.
You can install it with the popular [vim-plug](https://github.com/junegunn/vim-plug) plugin manager by adding the following code to your ~/.config/nvim/init.vim file:
```vim
call plug#begin()
Plug 'neovim/nvim-lspconfig'
call plug#end()
```
Then to install it open neovim and type: ``` :PlugInstall ```

After installing nvim-lspconfig, enable the verible config by appending the following script to your ~/.config/nvim/init.nvim file:

```lua
lua << EOF

-- Mappings.
-- See `:help vim.diagnostic.*` for documentation on any of the below functions
local opts = { noremap=true, silent=true }
vim.keymap.set('n', '<space>e', vim.diagnostic.open_float, opts)
vim.keymap.set('n', '[d', vim.diagnostic.goto_prev, opts)
vim.keymap.set('n', ']d', vim.diagnostic.goto_next, opts)
vim.keymap.set('n', '<space>q', vim.diagnostic.setloclist, opts)

-- Use an on_attach function to only map the following keys
-- after the language server attaches to the current buffer
local on_attach = function(client, bufnr)
  -- Enable completion triggered by <c-x><c-o>
  vim.api.nvim_buf_set_option(bufnr, 'omnifunc', 'v:lua.vim.lsp.omnifunc')

  -- Mappings.
  -- See `:help vim.lsp.*` for documentation on any of the below functions
  local bufopts = { noremap=true, silent=true, buffer=bufnr }
  vim.keymap.set('n', 'gD', vim.lsp.buf.declaration, bufopts)
  vim.keymap.set('n', 'gd', vim.lsp.buf.definition, bufopts)
  vim.keymap.set('n', 'K', vim.lsp.buf.hover, bufopts)
  vim.keymap.set('n', 'gi', vim.lsp.buf.implementation, bufopts)
  vim.keymap.set('n', '<C-k>', vim.lsp.buf.signature_help, bufopts)
  vim.keymap.set('n', '<space>wa', vim.lsp.buf.add_workspace_folder, bufopts)
  vim.keymap.set('n', '<space>wr', vim.lsp.buf.remove_workspace_folder, bufopts)
  vim.keymap.set('n', '<space>wl', function()
    print(vim.inspect(vim.lsp.buf.list_workspace_folders()))
  end, bufopts)
  vim.keymap.set('n', '<space>D', vim.lsp.buf.type_definition, bufopts)
  vim.keymap.set('n', '<space>rn', vim.lsp.buf.rename, bufopts)
  vim.keymap.set('n', '<space>a', vim.lsp.buf.code_action, bufopts)
  vim.keymap.set('n', 'gr', vim.lsp.buf.references, bufopts)
  vim.keymap.set('n', '<space>f', vim.lsp.buf.formatting, bufopts)
end

local lsp_flags = {
  -- This is the default in Nvim 0.7+
  debounce_text_changes = 150,
}

require'lspconfig'.verible.setup {
    on_attach = on_attach,
    flags = lsp_flags,
    root_dir = function() return vim.uv.cwd() end
}
EOF
```
This script initializes the verible language server in neovim and also enables shortcuts for functionalities such as auto-fix (space + a).
See https://github.com/neovim/nvim-lspconfig/blob/master/doc/server_configurations.md#verible for configuration options.

### Sublime

Consult https://lsp.readthedocs.io/

Installation steps

  1. Enable package control if not already `Tools > Install Package control...`
  2. Install LSP base package: `Preferences > Package Control` search for
     `Install Package`. Confirm, then search for `LSP`.
  3. Also, while at it, if you haven't already, install the `SystemVerilog`
     package, which gives  you general syntax highlighting.
  4. Go to `Preferences > Package Settings > LSP > Settings`. It opens
     a global setting file and a user setting skeleton. Put the following
     in your user `LSP.sublime-settings`; it already provides the empty outer
     braces, you need to add the `"clients"` section.

```json
// Settings in here override those in "LSP/LSP.sublime-settings"
{
  "clients": {
    "verible-verilog-ls": {
      "command": ["verible-verilog-ls"],
      "enabled": true,
      "selector": "source.systemverilog"
    }
  }
}
```

There is a `Tools > LSP > Troubleshoot Server Configuration` which might
be helpful in case of issues.

To customize the Language Server with additional flags, type the command flags in the `command` list, e.g. `["verible-verilog-ls", "--rules_config_search"]`.

### Vim

To make LSP work in Vim a dedicated LSP plugin is required.

The recommended plugin is [vim-lsp](https://github.com/prabirshrestha/vim-lsp), which is compatible with Vim8 and later releases.
Please refer to its README for installation guides and configuration recommendations.

To enable Verible with the following plugins, add the corresponding snippet to your configuration file (e.g. ``~/.vimrc``):

Configure with [vim-lsp](https://github.com/prabirshrestha/vim-lsp):

```viml
if executable('verible-verilog-ls')
    au User lsp_setup call lsp#register_server({
        \ 'name': 'verible-verilog-ls',
        \ 'cmd': {server_info->['verible-verilog-ls']},
        \ 'allowlist': ['verilog', 'systemverilog'],
        \ })
endif
```

Make sure ``verible-verilog-ls`` is available in your ``PATH`` and can be executed.
Alternatively modify the snippet above to use an absolute path.
To add configuration flags to customize the Language Server, add them to the list in the `server_info`.


Alternatively, Verible can be configured with [lsp](https://github.com/yegappan/lsp), which is written in vim9script and compatible with `vim v9+`.

Configure with [lsp](https://github.com/yegappan/lsp):

```viml
call LspAddServer([#{
    \   name: 'verible-verilog-ls',
    \   filetype: ['systemverilog', 'verilog'],
    \   path: 'verible-verilog-ls',
    \   args: []
    \ }])
```

Add configuration flags to args (eg. `args: ['--column_limit=80']`).

### VSCode

#### Use released extension

You can install the extension directly from the [VSCode marketplace](https://marketplace.visualstudio.com/items?itemName=CHIPSAlliance.verible).

To install the extension launch VS Code Quick Open (Ctrl+P), paste the following command, and press enter.

```
ext install CHIPSAlliance.verible
```

#### Build yourself

This is based on the VSCode [packaging extension](https://code.visualstudio.com/api/working-with-extensions/publishing-extension#packaging-extensions) guide.

First [install the verible tools](../../README.md#installation) and [vscode](https://code.visualstudio.com/Download).

For the following, you need a recent version of both
[nodejs](https://nodejs.org/) and [npm](https://www.npmjs.com/).

Change into the [vscode/](./vscode) subdirectory and run the following:

```bash
npm install
npm run vsix
code --install-extension verible.vsix
```

[release]: https://github.com/chipsalliance/verible/releases

#### Configuring Language Server arguments

To configure the extension, in Extensions list select Verible, and select `Extension Settings`.
In there you can find an `Arguments` setting, where you can add command-line arguments for `verible-verilog-ls` executable, e.g.:

* `--rules_config_search` - search recursively for linter configuration, starting from edited file's directory.
* `--rules_config="<path-to-config>"` - use linter configuration in a specified path
* `--wrap_end_else_clauses` - splits `end else` into separate lines.
* `--indentation_spaces=4` - indent width specified for the formatter.

There should be one flag per item.

For more language server options, check:

```bash
verible-verilog-ls --helpfull
```
