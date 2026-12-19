interface tb_if(
    input logic clk
);
    logic req, ack;
    
    clocking cb @(posedge clk);
        default input #1step output #0;
        output req;
        input ack;
    endclocking
endinterface

program automatic stimulus(
    tb_if bus
);
    initial begin
        @(bus.cb);
        bus.cb.req <= 1;
    end
endprogram
