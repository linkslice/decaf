CC=gcc
CFLAGS=-Wall -O2 $(shell pkg-config --cflags dbus-1 libsystemd)
LIBS=$(shell pkg-config --libs dbus-1 libsystemd)
SRC=src/decaf.c
OUT=decaf

all:
	$(CC) $(CFLAGS) -o $(OUT) $(SRC) $(LIBS)

clean:
	rm -f $(OUT)

install: all
	install -m 755 $(OUT) /usr/local/bin/

uninstall:
	rm -f /usr/local/bin/$(OUT)

.PHONY: all clean install uninstall
