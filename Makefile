CC ?= cc
CFLAGS ?= -O3 -std=c11 -Wall -Wextra -fPIC
libcapture.so: kernel.c
	$(CC) $(CFLAGS) -shared -o $@ $<

clean:
	rm -f libcapture.so
