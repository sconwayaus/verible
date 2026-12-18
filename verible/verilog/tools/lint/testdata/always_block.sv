// verilog_lint: waive default-nettype
module always_block;
  always @(posedge clk) begin
    a <= b + c;
  end
endmodule
