module generated #(
    parameter int N = 4,
    parameter bit INVERT = 1
) (
    input  logic [N-1:0] a,
    output logic [N-1:0] y
);
    generate
        for (genvar i = 0; i < N; i++) begin : g_bit
            if (INVERT) begin : g_inv
                assign y[i] = ~a[i];
            end
            else begin : g_direct
                assign y[i] = a[i];
            end
        end
    endgenerate
endmodule
