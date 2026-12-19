// Module documentation
module comments #(  // parameter comment
    parameter int W = 8
) (
    input logic             clk, // clock
    input logic [W-1:0]     d,
    output logic [W-1:0]    q
);
    /* Preserve this block.
     * Its internal alignment is intentional.
     */
    always_ff @(posedge clk) begin
        // q <= 0;
        q <= d;  // capture
    end
    // @blockdiagram-begin
    // ┌─────┐    ┌─────┐
    // │  D  ├───►│  Q  │
    // └─────┘    └─────┘
    // @blockdiagram-end
endmodule
