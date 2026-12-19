module assignments(
    input logic         clk,
    input logic [7:0]   a,
                        b,
    output logic [7:0]  q,
                        y
);
    always_comb begin
        y = a;
        y += b;
        y[3:0] ^= 4'hf;
    end

    always_ff @(posedge clk) q <= y;
endmodule
