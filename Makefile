CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter -Isrc -Ibuild
PKGS     = wayland-client xcb xcb-xfixes
CFLAGS  += $(shell pkg-config --cflags $(PKGS))
LDLIBS  += $(shell pkg-config --libs $(PKGS)) -lpthread -lm

BUILD    = build
PROTO_H  = $(BUILD)/ext-data-control-v1.h
PROTO_C  = $(BUILD)/ext-data-control-v1.c
SRCS     = src/clipd.c src/store.c src/sha256.c src/backend-wayland.c src/backend-x11.c
OBJS     = $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS)) $(BUILD)/ext-data-control-v1.o

all: $(BUILD)/clipd

$(BUILD):
	mkdir -p $(BUILD)

$(PROTO_H): protocols/ext-data-control-v1.xml | $(BUILD)
	wayland-scanner client-header $< $@

$(PROTO_C): protocols/ext-data-control-v1.xml | $(BUILD)
	wayland-scanner private-code $< $@

$(BUILD)/ext-data-control-v1.o: $(PROTO_C) $(PROTO_H)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: src/%.c $(PROTO_H) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/clipd: $(OBJS)
	$(CC) $^ -o $@ $(LDLIBS)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
