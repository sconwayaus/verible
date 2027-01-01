`default_nettype none
module instance_name_conflicts;
  first_type u_child();
  // verilog_lint: waive instance-shadowing
  second_type u_child();
endmodule
