CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic

OBJS = atspi_bus.o atspi_role.o atspi_state.o atspi_error.o atspi_node.o atspi_dbus.o atspi_client.o atspi_convert.o

all: libatspi.a

libatspi.a: $(OBJS)
	ar rcs $@ $(OBJS)

test: libatspi.a
	$(CC) $(CFLAGS) -o /tmp/atspi-role-test tests/test_role.c libatspi.a
	/tmp/atspi-role-test
	$(CC) $(CFLAGS) -o /tmp/atspi-node-test tests/test_node.c libatspi.a
	/tmp/atspi-node-test
	$(CC) $(CFLAGS) -o /tmp/atspi-client-test tests/test_client.c libatspi.a
	/tmp/atspi-client-test
	$(CC) $(CFLAGS) -o /tmp/atspi-convert-test tests/test_convert.c libatspi.a
	/tmp/atspi-convert-test
	$(CC) $(CFLAGS) -o /tmp/atspi-dbus-test tests/test_dbus.c libatspi.a -lpthread
	/tmp/atspi-dbus-test

clean:
	rm -f $(OBJS) libatspi.a

.PHONY: all test clean
