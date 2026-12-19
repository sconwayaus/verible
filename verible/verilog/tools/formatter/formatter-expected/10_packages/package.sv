package math_pkg;
    parameter int WIDTH = 8;

    typedef logic [WIDTH-1:0] data_t;

    function automatic data_t add(input data_t a, b);
        return a + b;
    endfunction
endpackage : math_pkg

module package_user(
    input math_pkg::data_t  a,
                            b,
    output math_pkg::data_t y
);
    import math_pkg::*;

    assign y = add(a, b);
endmodule
