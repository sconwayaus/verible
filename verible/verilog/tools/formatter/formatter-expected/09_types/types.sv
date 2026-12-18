package types_pkg;
    typedef enum logic [1:0] {
        IDLE,
        RUN,
        DONE
    } state_t;

    typedef struct packed {
        logic valid;
        logic [7:0] data;
    } packet_t;
    
    typedef union packed {
        logic [15:0] word;
        logic [1:0][7:0] bytes;
    } word_t;
endpackage
