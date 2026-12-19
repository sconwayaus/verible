module legacy(
    a,
    b,
    y
);
    input [7:0] a, b;
    output [7:0] y;
    
    assign y = a + b;
endmodule

module empty;
endmodule
