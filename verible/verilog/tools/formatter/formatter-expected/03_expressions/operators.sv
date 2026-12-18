module expressions(
    input logic [7:0]   a,
                        b,
    input logic         sel,
    output logic [15:0] y,
    output logic        flag
);
    assign y = sel ? {a, b} : {2{a ^ b}};
    assign flag = (a >= b) && (|a) && !(a == 0);
endmodule
