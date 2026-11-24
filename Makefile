CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic
PREFIX ?= /usr/local

all: wayluse wayctl xctl wptr

wayluse: wayluse.c dump.c dump.h x11dump.c x11dump.h
	$(CC) $(CFLAGS) -o $@ wayluse.c dump.c x11dump.c

wayctl: wayctl.c
	$(CC) $(CFLAGS) -o $@ wayctl.c

xctl: xctl.c
	$(CC) $(CFLAGS) -o $@ xctl.c

wptr: wptr.c
	$(CC) $(CFLAGS) -o $@ wptr.c -lm

install: all
	install -Dm755 wayluse $(DESTDIR)$(PREFIX)/bin/wayluse
	install -Dm755 wayctl $(DESTDIR)$(PREFIX)/bin/wayctl
	install -Dm755 xctl $(DESTDIR)$(PREFIX)/bin/xctl
	install -Dm755 wptr $(DESTDIR)$(PREFIX)/bin/wptr

clean:
	rm -f wayluse wayctl xctl wptr

.PHONY: all install clean
