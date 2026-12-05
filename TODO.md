# Project tasks

- [ ] Add a SystemVerilog lint rule that requires each variable to have its own declaration on a separate line.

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

  The equivalent declaration should pass with one signal per line.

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

- [ ] Extend `explicit-function-task-parameter-type` to require an explicit direction as well as an explicit type on every parameter in a function or task argument list. Accept valid direction specifiers such as `input`, `output`, `inout`, `ref`, and `const ref`.

  Flag `value` in both examples. The first omits its direction and type. The second specifies its type and omits its direction.

  ```systemverilog
  task automatic check_trap(input trap_cause_t cause, input word_t pc, value);
  task automatic check_trap(input trap_cause_t cause, input word_t pc, word_t value);
  ```

  Accept the declaration with a direction and type for each parameter.

  ```systemverilog
  task automatic check_trap(input trap_cause_t cause, input word_t pc, input word_t value);
  ```

- [ ] Add an autofix for missing parameter directions and types when they can be resolved from SystemVerilog's inheritance and default rules without changing the declaration's meaning. Both violations above should produce the accepted declaration. This can be a separate PR.

- [ ] Add an opt-in `verible-verilog-format` style for multiline parameterized module instantiations. Put the instance name and opening port parenthesis on a new, indented line. Keep each list's closing parenthesis on its last entry's line and leave room for padding before the named argument parentheses.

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

- [ ] Investigate why `verible-verilog-ls` fails to find references to enum values declared in a package and used in modules that import it.

  Reproduce with a package declaring `typedef enum logic {IDLE, BUSY} state_t;` and a module that uses `import state_pkg::*;` and assigns `IDLE` to a variable of type `state_t`. Check that Go to Definition on the use of `IDLE` reaches the enum member declaration and that Find References on the declaration includes the use in the importing module. Compare wildcard and explicit imports to narrow down where resolution fails.
