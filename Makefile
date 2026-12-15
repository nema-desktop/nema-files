PREFIX  ?= /usr
DESTDIR ?=
CC      ?= cc
CFLAGS  ?= -O2
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell pkg-config --cflags gtk+-3.0)
override LDLIBS += $(shell pkg-config --libs gtk+-3.0)
SRC = src/main.c src/window.c src/view.c src/ops.c src/clipboard.c

nema-files: $(SRC) src/nema-files.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC) $(LDLIBS)

install: nema-files
	install -Dm755 nema-files $(DESTDIR)$(PREFIX)/bin/nema-files
	install -Dm644 nema-files.desktop $(DESTDIR)$(PREFIX)/share/applications/nema-files.desktop

clean:
	rm -f nema-files

.PHONY: install clean
