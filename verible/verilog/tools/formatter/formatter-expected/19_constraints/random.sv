package random_pkg;
    class transaction;
        rand bit write;
        rand bit [7:0] addr;
        randc bit [1:0] tag;
        
        constraint legal {
            addr inside {[0 : 127]};
            if(write) addr % 4 == 0;
            solve write before addr;
            write dist {
                0 := 1,
                1 := 3
            };
        }
    endclass
endpackage
