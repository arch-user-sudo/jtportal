CC ?= cc
PKGS = cairo pangocairo wayland-client xkbcommon udisks2 gio-unix-2.0 poppler-glib gdk-pixbuf-2.0 libpipewire-0.3
PROTO_DIR := protocols
SRC_DIR := src

CFLAGS ?= -march=native -O2 -g -std=c11 -Wall -Wextra -flto -s
CFLAGS += $(shell pkg-config --cflags $(PKGS)) -pthread -I$(PROTO_DIR)
LDLIBS = $(shell pkg-config --libs $(PKGS)) -lm -pthread

PROTO_SRC = $(PROTO_DIR)/xdg-shell-protocol.c \
            $(PROTO_DIR)/xdg-decoration-protocol.c \
            $(PROTO_DIR)/xdg-toplevel-icon-protocol.c \
            $(PROTO_DIR)/cursor-shape-protocol.c \
            $(PROTO_DIR)/tablet-protocol.c

PROTO_HDRS = $(PROTO_DIR)/xdg-shell-client-protocol.h \
             $(PROTO_DIR)/xdg-decoration-client-protocol.h \
             $(PROTO_DIR)/xdg-toplevel-icon-client-protocol.h \
             $(PROTO_DIR)/cursor-shape-client-protocol.h \
             $(PROTO_DIR)/tablet-client-protocol.h

WLR_PROTO_SRC = $(PROTO_DIR)/xdg-shell-protocol.c \
            $(PROTO_DIR)/ext-image-capture-source-v1-protocol.c \
            $(PROTO_DIR)/ext-image-copy-capture-v1-protocol.c \
            $(PROTO_DIR)/ext-foreign-toplevel-list-v1-protocol.c

PREFIX ?= /usr/local
BINDIR := $(PREFIX)/bin
ICONDIR := $(PREFIX)/share/icons/hicolor
PORTALDIR := $(PREFIX)/share/xdg-desktop-portal/portals
DBUSSERVICEDIR := $(PREFIX)/share/dbus-1/services
SYSTEMDUSERDIR := $(PREFIX)/lib/systemd/user

PORTAL_BIN := jtportal
PORTAL_CTL := jtportalctl
WLR_BIN := jtwlr
DOCDIR := $(PREFIX)/share/doc/$(PORTAL_BIN)

PORTAL_SRC := jtportal.c $(PROTO_SRC) $(PROTO_HDRS)

all: $(PORTAL_BIN) $(PORTAL_CTL) $(WLR_BIN)

$(PORTAL_BIN): $(PORTAL_SRC)
	$(CC) $(CFLAGS) -o $@ jtportal.c $(PROTO_SRC) $(LDFLAGS) $(LDLIBS)

$(PORTAL_CTL): jtportalctl.c
	$(CC) $(CFLAGS) \
		-DJT_CTL_PROGRAM=\"$(PORTAL_CTL)\" \
		-DJT_CTL_SOCKET=\"xdg-desktop-portal-jt-ctl.sock\" \
		-o $@ $< $(LDFLAGS) $(LDLIBS)

$(WLR_BIN): jtwlr.c $(WLR_PROTO_SRC)
	$(CC) $(CFLAGS) -o $@ jtwlr.c $(WLR_PROTO_SRC) $(LDFLAGS) $(LDLIBS)

install: all
	install -Dm755 $(PORTAL_BIN) $(DESTDIR)$(BINDIR)/$(PORTAL_BIN)
	install -Dm755 $(PORTAL_CTL) $(DESTDIR)$(BINDIR)/$(PORTAL_CTL)
	install -Dm755 $(WLR_BIN) $(DESTDIR)$(BINDIR)/$(WLR_BIN)
	install -Dm644 $(SRC_DIR)/jt.portal \
		$(DESTDIR)$(PORTALDIR)/jt.portal
	install -Dm644 $(SRC_DIR)/jtwlr.portal \
		$(DESTDIR)$(PORTALDIR)/jtwlr.portal
	install -Dm644 $(SRC_DIR)/jt-portals.conf.example \
		$(DESTDIR)$(DOCDIR)/jt-portals.conf.example
	install -Dm644 README.md $(DESTDIR)$(DOCDIR)/README.md
	install -Dm644 $(SRC_DIR)/icons/jtportal.svg \
		$(DESTDIR)$(ICONDIR)/scalable/apps/jtportal.svg
	install -Dm644 $(SRC_DIR)/icons/jtportal.png \
		$(DESTDIR)$(ICONDIR)/256x256/apps/jtportal.png
	install -d $(DESTDIR)$(DBUSSERVICEDIR) $(DESTDIR)$(SYSTEMDUSERDIR)
	sed 's|@BINDIR@|$(BINDIR)|g' $(SRC_DIR)/org.freedesktop.impl.portal.desktop.jt.service.in \
		> $(DESTDIR)$(DBUSSERVICEDIR)/org.freedesktop.impl.portal.desktop.jt.service
	sed 's|@BINDIR@|$(BINDIR)|g' $(SRC_DIR)/$(PORTAL_BIN).service.in \
		> $(DESTDIR)$(SYSTEMDUSERDIR)/$(PORTAL_BIN).service
	sed 's|@BINDIR@|$(BINDIR)|g' $(SRC_DIR)/org.freedesktop.impl.portal.desktop.jtwlr.service.in \
		> $(DESTDIR)$(DBUSSERVICEDIR)/org.freedesktop.impl.portal.desktop.jtwlr.service
	@if command -v gtk-update-icon-cache >/dev/null 2>&1; then \
		gtk-update-icon-cache -f -t $(DESTDIR)$(ICONDIR) >/dev/null 2>&1 || true; \
	fi
	@echo "installed to $(DESTDIR)$(PREFIX)"

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(PORTAL_BIN) $(DESTDIR)$(BINDIR)/$(PORTAL_CTL) $(DESTDIR)$(BINDIR)/$(WLR_BIN)
	rm -f $(DESTDIR)$(PORTALDIR)/jt.portal
	rm -f $(DESTDIR)$(PORTALDIR)/jtwlr.portal
	rm -rf $(DESTDIR)$(DOCDIR)
	rm -f $(DESTDIR)$(ICONDIR)/scalable/apps/jtportal.svg
	rm -f $(DESTDIR)$(ICONDIR)/256x256/apps/jtportal.png
	rm -f $(DESTDIR)$(DBUSSERVICEDIR)/org.freedesktop.impl.portal.desktop.jt.service
	rm -f $(DESTDIR)$(SYSTEMDUSERDIR)/$(PORTAL_BIN).service
	rm -f $(DESTDIR)$(DBUSSERVICEDIR)/org.freedesktop.impl.portal.desktop.jtwlr.service
	@if command -v gtk-update-icon-cache >/dev/null 2>&1; then \
		gtk-update-icon-cache -f -t $(DESTDIR)$(ICONDIR) >/dev/null 2>&1 || true; \
	fi

clean:
	rm -f $(PORTAL_BIN) $(PORTAL_CTL) $(WLR_BIN)

check: all
	./tests/portal-smoke.sh

.PHONY: all install uninstall clean check
