module attributes(
    input logic     clk,
                    d,
    output logic    q
);
    (* ASYNC_REG="TRUE",keep="true" *) logic [1:0] sync;

    always_ff @(posedge clk) sync <= {sync[0], d};

    assign q = sync[1];
endmodule
