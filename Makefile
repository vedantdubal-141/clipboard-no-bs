CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter -Isrc -Ibuild
PKGS     = wayland-client xcb xcb-xfixes
CFLAGS  += $(shell pkg-config --cflags $(PKGS))
LDLIBS  += $(shell pkg-config --libs $(PKGS)) -lpthread -lm

BUILD    = build
PROTO_H  = $(BUILD)/ext-data-control-v1.h
PROTO_C  = $(BUILD)/ext-data-control-v1.c
WLR_H    = $(BUILD)/wlr-data-control-unstable-v1.h
WLR_C    = $(BUILD)/wlr-data-control-unstable-v1.c
SRCS     = src/clipd.c src/store.c src/sha256.c src/backend-wayland.c src/backend-x11.c
OBJS     = $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS)) $(BUILD)/ext-data-control-v1.o $(BUILD)/wlr-data-control-unstable-v1.o

all: $(BUILD)/clipboard-no-bs-daemon

$(BUILD):
	mkdir -p $(BUILD)

$(PROTO_H): protocols/ext-data-control-v1.xml | $(BUILD)
	wayland-scanner client-header $< $@

$(PROTO_C): protocols/ext-data-control-v1.xml | $(BUILD)
	wayland-scanner private-code $< $@

$(WLR_H): protocols/wlr-data-control-unstable-v1.xml | $(BUILD)
	wayland-scanner client-header $< $@

$(WLR_C): protocols/wlr-data-control-unstable-v1.xml | $(BUILD)
	wayland-scanner private-code $< $@

$(BUILD)/ext-data-control-v1.o: $(PROTO_C) $(PROTO_H)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/wlr-data-control-unstable-v1.o: $(WLR_C) $(WLR_H)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: src/%.c $(PROTO_H) $(WLR_H) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

PREFIX   ?= /usr/local
BINDIR   ?= $(PREFIX)/bin
UNITDIR  ?= $(PREFIX)/lib/systemd/user

$(BUILD)/clipboard-no-bs-daemon: $(OBJS)
	$(CC) $^ -o $@ $(LDLIBS)

install: $(BUILD)/clipboard-no-bs-daemon
	install -Dm755 $(BUILD)/clipboard-no-bs-daemon $(DESTDIR)$(BINDIR)/clipboard-no-bs-daemon
	install -d $(DESTDIR)$(UNITDIR)
	sed 's|ExecStart=.*|ExecStart=$(BINDIR)/clipboard-no-bs-daemon|' packaging/clipboard-no-bs.service > $(DESTDIR)$(UNITDIR)/clipboard-no-bs.service
	chmod 644 $(DESTDIR)$(UNITDIR)/clipboard-no-bs.service

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/clipboard-no-bs-daemon $(DESTDIR)$(UNITDIR)/clipboard-no-bs.service

clean:
	rm -rf $(BUILD)

.PHONY: all install uninstall clean
