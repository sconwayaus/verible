module loops (
    input  logic [7:0] a,
    output logic [7:0] y
);
    always_comb begin
        for (int i = 0; i < 8; i++) begin
            if (i % 2 == 0) y[i] = a[i];
            else y[i] = ~a[i];
        end
    end
endmodule
