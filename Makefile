CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic
PREFIX ?= /usr/local

wayluse: wayluse.c dump.c dump.h
	$(CC) $(CFLAGS) -o $@ wayluse.c dump.c

install: wayluse
	install -Dm755 wayluse $(DESTDIR)$(PREFIX)/bin/wayluse

clean:
	rm -f wayluse

.PHONY: install clean
