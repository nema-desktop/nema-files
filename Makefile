PREFIX  ?= /usr
DESTDIR ?=
CC      ?= cc
CFLAGS  ?= -O2
override CFLAGS  += -std=gnu11 -Wall -Wextra $(shell pkg-config --cflags gtk+-3.0)
override CPPFLAGS += -DLOCALEDIR=\"$(PREFIX)/share/locale\" -DNF_DATADIR=\"$(PREFIX)/share/nema-files\"
override LDLIBS  += $(shell pkg-config --libs gtk+-3.0)
SRC = src/main.c src/window.c src/view.c src/ops.c src/clipboard.c src/settings.c src/props.c src/preview.c src/archive.c src/rename.c src/desktop.c src/actions.c
LANGS = ar

all: nema-files $(LANGS:%=po/%.mo)

nema-files: $(SRC) src/nema-files.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC) $(LDLIBS)

po/%.mo: po/%.po
	msgfmt --check -o $@ $<

# regenerate the template after changing a string in the code
pot:
	xgettext --from-code=UTF-8 --keyword=_ --keyword=N_ --add-comments -o po/nema-files.pot $(SRC)
	for l in $(LANGS); do msgmerge -U --backup=none po/$$l.po po/nema-files.pot; done

install: all
	install -Dm755 nema-files $(DESTDIR)$(PREFIX)/bin/nema-files
	install -Dm644 nema-files.desktop $(DESTDIR)$(PREFIX)/share/applications/nema-files.desktop
	install -Dm644 nema-files-desktop.desktop $(DESTDIR)/etc/xdg/autostart/nema-files-desktop.desktop
	for i in data/icons/*.svg; do install -Dm644 $$i $(DESTDIR)$(PREFIX)/share/nema-files/icons/$$(basename $$i); done
	for b in data/bin/*; do install -Dm755 $$b $(DESTDIR)$(PREFIX)/bin/$$(basename $$b); done
	for a in data/actions/*.action; do install -Dm644 $$a $(DESTDIR)$(PREFIX)/share/nema-files/actions/$$(basename $$a); done
	for l in $(LANGS); do install -Dm644 po/$$l.mo $(DESTDIR)$(PREFIX)/share/locale/$$l/LC_MESSAGES/nema-files.mo; done

clean:
	rm -f nema-files po/*.mo

.PHONY: all install clean pot
