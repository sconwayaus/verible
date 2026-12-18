module collections;
    int dynamic_array[];
    int lookup[string];
    int queue[$];
    mailbox #(int) mb = new();
    semaphore sem = new(1);
    
    initial begin
        dynamic_array = new[4];
        foreach(dynamic_array[i]) dynamic_array[i] = i;
        lookup["key"] = 1;
        queue.push_back(2);
        mb.put(queue.pop_front());
        sem.get(1);
        sem.put(1);
    end
endmodule
