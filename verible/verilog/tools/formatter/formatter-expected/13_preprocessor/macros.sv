`define ADD(a, b) ((a)+(b))
`define SET_PAIR(a, b) \
                    a = 1; \
                    b = 0;

module macros(
    output logic    a,
                    b
);
    always_comb begin
`ifdef REVERSE
        a = 0;
        b = 1;
`else
        `SET_PAIR(a, b)
`endif
    end
endmodule

`undef ADD
`undef SET_PAIR
