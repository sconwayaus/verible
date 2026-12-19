module decoder(
    input logic [1:0]   op,
    input logic         a,
                        b,
    output logic        y
);
    always_comb begin
        unique case(op)
            2'b00: y = a & b;
            2'b01: begin
                y = a | b;
            end
            2'b10: y = a ^ b;
            default: y = 0;
        endcase
    end
endmodule
