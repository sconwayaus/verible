interface stream_if #(
    parameter int WIDTH = 8
) (
    input logic clk
);
    logic               valid,
                        ready;
    logic [WIDTH-1:0]   data;

    modport source(
        output  valid,
                data,
        input   ready,
                clk
    );

    modport sink(
        input   valid,
                data,
                clk,
        output  ready
    );
endinterface : stream_if

module stream_sink(
    stream_if.sink bus
);
    assign bus.ready = 1'b1;
endmodule
