module declarations;
    localparam int N = 4;

    logic signed [15:0] sample;
    logic [7:0]         mem[0:N-1];
    logic [1:0][7:0]    packed_data;
    logic [7:0]         matrix[0:3][0:3];
    wire [31:0]         bus;
endmodule
