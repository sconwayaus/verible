module subprograms (
    input  logic [7:0] a,
    b,
    output logic [7:0] y
);
    function automatic logic [7:0] max(input logic [7:0] x, z);
        return x > z ? x : z;
    endfunction
    task automatic invert(input logic [7:0] x, output logic [7:0] z);
        z = ~x;
    endtask
    always_comb invert(max(a, b), y);
endmodule
