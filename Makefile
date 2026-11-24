CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic
PREFIX ?= /usr/local

wayluse: wayluse.c
	$(CC) $(CFLAGS) -o $@ $<

install: wayluse
	install -Dm755 wayluse $(DESTDIR)$(PREFIX)/bin/wayluse

clean:
	rm -f wayluse

.PHONY: install clean
