module tokens(
    input  logic a,
                 b,
    output logic y
);
    wire \odd.name ;
    assign \odd.name = a;
    assign y = a  /* keep separator */ & b;
    initial $display("// not a comment /* or this */ endmodule");
endmodule
