# SystemVerilog macro navigation

| Branch | Base | Deliverable |
| --- | --- | --- |
| `lsp_macro_definition` | `master` | Go to Definition for macros defined and invoked in the same file. |
| `lsp_macro_header_definition` | `lsp_macro_definition` | Go to Definition for macros defined in included headers. |
| `lsp_macro_references` | `lsp_macro_definition` | Find References using the invocation-to-definition bindings. |

The two follow-ups can proceed independently. When combined, Find References
uses bindings for definitions in both source files and headers.

## Same-file Go to Definition

Record each backtick invocation's source range and the source range of the
definition active at the call site. Reuse the preprocessor's directive handling
and collect the bindings without expanding the macros. Have the language
server's Go to Definition handler look up macro invocations by source position.

The first milestone is a language-server regression where two calls to
`WIDTH` jump to different definition lines after an intervening
`undef` and redefinition. Also cover object-like and function-like macros,
conditional definitions, an `undef` in an inactive branch, and edits in unsaved
buffers. An undefined call yields no location, and the scan continues.

## Follow-ups

- Carry the active macro table through includes in source order, using the
  project's include paths and preserving each definition's original file and
  range. Navigation into headers can ship independently of indexing ordinary
  declarations from included source fragments.
- Reverse the invocation-to-definition bindings for Find References. Group
  references by definition location so successive definitions of the same name
  have separate reference lists.

## Fork integration

Keep `master` as an upstream mirror and integrate the feature branches into
`my_master`. When each branch is ready for integration, register it in
`BRANCHES_TO_UPDATE` in `update_origin.sh`, with `lsp_macro_definition` listed
before its dependents. Add each published `origin/<branch>` to
`BRANCHES_TO_MERGE` in `merge.sh` in the same dependency order.
