module leaf #(
    parameter int W = 8
) (
    input  logic [W-1:0]    a,
    output logic [W-1:0]    y
);
    assign y = ~a;
endmodule

module instances(
    input  logic [7:0]  a,
    output logic [7:0]  y,
                        z
);
    leaf #(
            .W  (8))
        u0 (
            .a  (a),
            .y  (y));

    leaf #(8) 
        u1 (
            a,
            z);
endmodule
