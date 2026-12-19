CC      = cc
CFLAGS  = -std=c11 -O2 -g -Wall -Wextra
SRCS    = main.c prefix_cache.c shell.c
HDRS    = prefix_cache.h shell.h

prefixsim: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

debug: prefixsim-debug

prefixsim-debug: $(SRCS) $(HDRS)
	$(CC) -std=c11 -O0 -g -Wall -Wextra -fsanitize=address,undefined -o $@ $(SRCS)

clean:
	rm -rf prefixsim prefixsim-debug *.o *.dSYM

.PHONY: debug clean
