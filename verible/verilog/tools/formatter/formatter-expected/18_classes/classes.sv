package classes_pkg;
    virtual class base;
        pure virtual function int value();
    endclass

    class item extends base;
        local int data;

        function new(int data = 0);
            this.data = data;
        endfunction

        virtual function int value();
            return data;
        endfunction
    endclass
endpackage
