module assertions (
    input logic clk,
    rst_n,
    req,
    ack
);
    sequence response; ##[1:3] ack; endsequence
    property handshake;
        @(posedge clk) disable iff (!rst_n) req |-> response;
    endproperty
    check_req :
    assert property (handshake)
    else $error("Missing ack");
    cover property (@(posedge clk) req ##1 ack);
endmodule
