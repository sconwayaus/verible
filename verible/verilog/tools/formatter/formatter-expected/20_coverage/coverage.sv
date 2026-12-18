module coverage(
    input logic         clk,
    input logic [3:0]   addr,
    input logic         wr
);
    covergroup cg @(posedge clk);
        cp_addr: coverpoint addr {bins low = {[0 : 7]}; bins high = {[8 : 15]};}
        cp_wr: coverpoint wr;
        access_cross: cross cp_addr, cp_wr;
    endgroup

    cg cov = new();
endmodule
