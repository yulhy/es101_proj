CC = gcc
EXEC = guard_ctl
OBJS = $(EXEC).o
CFLAGS = -pthread

$(EXEC) : $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ 

clean:
	rm -f *.o
	rm -f *.i
	rm -f *.s
	rm -f $(EXEC)

.PHONY: clean
