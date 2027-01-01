# SystemVerilog Project Multi-tool

<!--*
freshness: { owner: 'hzeller' reviewed: '2020-12-21' }
*-->

`verible-verilog-project` is a multi-tool that operates on whole Verilog
projects, consisting of a file list and related configurations. This serves as a
diagnostic tool for analyzing (and potentially transforming) project-level
sources.

## Usage

```
verible-verilog-project COMMAND [options...]

available commands:
  check-instantiations
  file-deps
  help
  symbol-table-defs
  symbol-table-refs

  Flags from verilog/tools/project/project_tool.cc:
    --file_list_path (The path to the file list which contains the names of
      SystemVerilog files.
      The files should be ordered by definition dependencies.); default: "";
    --file_list_root (The absolute location which we prepend to the files in the
      file list (where listed files are relative to).); default: ".";
    --include_dir_paths (Comma separated paths of the directories used to look
      for included files.
      Note: The order of the files here is important.
      File search will stop at the the first found among the listed directories.
      e.g --include_dir_paths directory1,directory2
      if "A.sv" exists in both "directory1" and "directory2" the one in
      "directory1" is the one we will use.
      ); default: ;
```

## Commands

### `symbol-table-defs`

Builds a unified symbol table over all project files, and prints a
human-readable representation. This does not show nor attempt to resolve symbol
references.

### `symbol-table-refs`

Builds a unified symbol table over all project files, attempts to resolve all
symbol references to definitions, and prints a human-readable representation of
the references.

### `file-deps`

Prints inter-file dependencies.

Example output:

```
"foo.sv" depends on "bar.sv" for symbols { bar baz }
"bar.sv" depends on "baz.sv" for symbols { quux }
```

### `check-instantiations`

Compares module instantiations with the declarations resolved by the project
symbol table. Use the same file-list, source-file and include-directory options
as the other project commands.

```bash
verible-verilog-project check-instantiations --file_list_path=verible.filelist
verible-verilog-project check-instantiations --file_list_path=verible.filelist --output_format=json
```

An omitted port is absent from the instance's connection list. The omission
settings also apply to ports with declared defaults. An unmatched `.*` uses
the declared input default when present. A wildcard can use a package member
brought into scope by an explicit import or an earlier reference. Value
parameters and localparams can supply inputs, but cannot drive writable ports.

| Flag | Default | Reports |
| --- | --- | --- |
| `--instantiation_omitted_input` | `true` | Omitted input and interface ports |
| `--instantiation_omitted_output` | `false` | Omitted output ports |
| `--instantiation_omitted_inout` | `false` | Omitted inout ports |

Use `--noinstantiation_omitted_input` to suppress input and interface omissions.
Explicitly empty input and interface connections are reported independently of
these settings.

| Diagnostic code | Meaning |
| --- | --- |
| `instantiation-missing-parameter` | A value or type parameter has no default and no override. An empty named override requests the default. |
| `instantiation-omitted-port` | The instance omits a port for which omission reporting is enabled. |
| `instantiation-unconnected-input` | The instance specifies an input using `.port()` or an empty positional slot. |
| `instantiation-unconnected-interface` | The instance specifies an interface port using `.port()` or an empty positional slot. |
| `instantiation-extra-port` | An unknown port name or extra positional port argument. |
| `instantiation-extra-parameter` | An unknown parameter name or extra positional parameter argument. |
| `instantiation-localparam-override` | A named override targets a local parameter. |
| `instantiation-unresolved-shorthand` | A shorthand `.port` connection has no matching visible signal or input value. |
| `instantiation-incompatible-implicit-port` | A wildcard binding is ambiguous, references a value unsuitable for the port direction, or has a known width mismatch. |

Diagnostics use the instance name for omissions and the argument name or
expression for explicit connections and overrides. A separator marks an empty
positional port slot. Human output goes to stderr and uses one-based locations.
JSON output goes to stdout as an array of objects with `path`, `code`,
`message` and `range` fields. Each range has `start` and `end` positions
containing zero-based `line` and `column` fields. The end is exclusive. Exit
status is 0 for a clean check and 1 for findings or project setup/build errors.
Project errors are printed to stderr.

Named and positional arguments are matched against the source declaration.
Explicit named connections take precedence over `.*`. Wildcard matching uses
visible signals in the caller's lexical scopes. Connection types, widths and
signal drivers are outside the analysis.

The checker skips unresolved or ambiguous module targets and files with parse
errors. External libraries need a source declaration in the project. Simple
non-ANSI declarations with bare names in the header and direction declarations
in the body are supported. Legacy port aliases, concatenations, and selections
in the header are skipped. The checker can inspect instances in indexed
generate scopes. It does not elaborate the generate conditions or loops.
Preprocessor branches and macro-generated interface fragments are outside its
scope. A parameter or port comparison is skipped when its list contains
unsupported directives. The parser does not accept empty positional parameter
override slots.
