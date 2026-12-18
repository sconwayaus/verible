module tb;
    timeunit        1ns;
    timeprecision   1ps;
    bit   clk = 0;
    event done;
    always #5 clk = ~clk;
    initial begin
        fork
            begin
                repeat(3) @(posedge clk);
                ->done;
            end
            begin
                #100;
                $fatal(1, "timeout");
            end
        join_any
        disable fork;
        $finish;
    end
    final $display("Finished");
endmodule
