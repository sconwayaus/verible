# SystemVerilog function and task argument hints

## Changes implemented

- LSP signature help (`textDocument/signatureHelp`) shows the declared signature while a function or task call is being typed and highlights the active formal parameter.
- LSP inlay hints (`textDocument/inlayHint`) display formal parameter names inline next to positional arguments.

## Proposed first release

Support user-defined functions and tasks declared with a formal list in the
header. Start with unqualified calls, package-qualified and imported calls, and
member calls that the project symbol table can already resolve. Use the project
file list for cross-file lookup and prefer open, unsaved documents when available.

For example, given `task write(input int address, input int data = 0);`,
signature help at `write(42, |` would display the declared header and highlight
`data`. At `write(.data(|))`, it would highlight `data` by name. Inlay hints for
`write(42, 7)` would display `address:` before `42` and `data:` before `7`.
`write(42, .data(7))` would display only `address:`.

## Implementation plan

### Stage 1 — Signature help for complete calls

1. **Resolve calls and extract formals.** Use the call CST accessors to find the callee and its argument list. Reuse the project symbol lookup used by Go to Definition and verify that the target is a function or task. Read its formal parameters in declaration order from the CST. Build the signature label from the header, preserving written types, directions, dimensions, and defaults. Both requests should use the same mapping from actual arguments to formal parameters. [Call CST accessors](verible/verilog/CST/functions.h) · [Project symbol lookup](verible/verilog/tools/ls/symbol-table-handler.cc)
2. **Add signature help.** Extend the protocol schema and advertise and register the request in the language server. Trigger on `(` and `,` and handle explicit requests. Select the innermost call at the cursor. Use the formal name for named arguments and the argument slot for positional arguments, including empty slots. Commas inside nested calls, concatenations, indexes, comments, or strings must leave the enclosing call's argument index unchanged. Return `null` when there is no reliable call target. [Protocol schema](verible/common/lsp/lsp-protocol.yaml) · [Language server](verible/verilog/tools/ls/verilog-language-server.cc) · [LSP signature help](https://github.com/microsoft/language-server-protocol/blob/gh-pages/_specifications/lsp/3.17/language/signatureHelp.md)

### Stage 2 — Signature help while typing

Try the current CST first. If the parser drops the call, use the current lexer tokens to locate its opening parenthesis and active argument, then try a bounded repair on a temporary copy so the existing symbol resolver still sees the enclosing scope and project. Use the current buffer for cursor and argument positions throughout. Check typing immediately after `(` and `,`, including a call on a new line that has never parsed successfully.

### Stage 3 — Inlay hints

Reuse the existing `InlayHintParams` and `InlayHint` types and the argument mapping from signature help. Advertise the provider and return parameter hints whose insertion positions fall in the requested range, including arguments of calls that start before the range. Place each hint at the first token of its positional expression. Skip named and omitted arguments, simple identifiers identical to their formal names, and arguments without a reliable mapping. Return hints in source order. Use editor settings to control display. Revisit a server flag if testing shows a performance concern that editor settings cannot address. [LSP inlay hints](https://github.com/microsoft/language-server-protocol/blob/gh-pages/_specifications/lsp/3.17/language/inlayHint.md)

## Verification

- Before committing each stage, run its tests against representative SystemVerilog designs and use Bazel coverage to verify that every executable line added or changed in that stage runs. Commit each verified stage before starting the next one.
- Add language server request tests for capability advertisement, initial and later active parameters, named and omitted arguments, nested calls, and recovery after incremental edits. Cover functions used in expressions and tasks used as statements. [Language server tests](verible/verilog/tools/ls/verilog-language-server_test.cc)
- Check package imports, member calls, and cross-file lookup, including an unsaved change to a formal parameter name. Include an unresolved or shadowed callee and a module instantiation to verify that hints appear only for resolved function and task calls.
- Check hint labels, order, and positions for a multiline call and a range beginning inside a call. Verify that `write(address, data)` yields no hints and that `write(address, 7)` still hints `data`. Include a non-ASCII character before an argument to exercise position conversion.
- Run the Bazel `verilog-language-server_test` and `symbol-table-handler_test` targets under `//verible/verilog/tools/ls`. Smoke-test typing and inlay rendering in the target editor.

Both Bazel targets passed at every stage. LCOV measured 105 of 105 changed
executable lines in stage 1, 91 of 91 in stage 2, and 71 of 71 in stage 3.

## Branch base

Base `lsp_argument_hints` on `lsp_member_completion` for its package and member
lookup and its recovery for unfinished expressions. Register the dependency in
`update_origin.sh` and add `origin/lsp_argument_hints` to `merge.sh` when the
feature is ready for fork integration. After all three stages pass, push the
feature branch, merge it into `my_master`, and push the integration branch.

## Open, low-priority follow-ups

- Evaluate argument hints for legacy body-style declarations, constructors,
  extern and modport prototypes, and built-in routines.
