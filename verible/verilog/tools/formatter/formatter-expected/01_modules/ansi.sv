module counter #(
    parameter int WIDTH         = 8,
    parameter bit RESET_VALUE   = 0
) (
    input logic                 clk,
    input logic                 rst_n,
    input logic                 en,
    output logic [WIDTH-1:0]    count
);
    always_ff @(posedge clk or negedge rst_n) begin
        if(!rst_n) count <= {WIDTH{RESET_VALUE}};
        else if(en) count <= count + 1'b1;
    end
endmodule
