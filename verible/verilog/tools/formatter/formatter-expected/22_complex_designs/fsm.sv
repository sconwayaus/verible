module fsm(
    input logic     clk,
                    rst_n,
                    start,
                    done,
    output logic    busy
);
    typedef enum logic [1:0] {
        IDLE,
        RUN,
        FINISH
    } state_t;
    state_t state, next_state;

    always_ff @(posedge clk or negedge rst_n) begin
        if(!rst_n) state <= IDLE;
        else state <= next_state;
    end
    
    always_comb begin
        next_state = state;
        busy = 0;
        unique case(state)
            IDLE: if(start) next_state = RUN;
            RUN: begin
                busy = 1;
                if(done) next_state = FINISH;
            end
            FINISH: next_state = IDLE;
            default: next_state = IDLE;
        endcase
    end
endmodule
