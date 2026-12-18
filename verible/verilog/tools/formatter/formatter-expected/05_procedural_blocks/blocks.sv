module blocks(
    input logic     clk,
                    rst,
                    en,
                    d,
    output logic    q,
                    l,
                    c
);
    always @(posedge clk) begin
        if(rst) q <= 0;
        else q <= d;
    end

    always_latch begin
        if(en) l = d;
    end

    always_comb c = q ^ l;
endmodule
