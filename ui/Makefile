CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter
SDK      = ../raven-sdk/gnu-shared
PKGCONF  = PKG_CONFIG_PATH=$(SDK)/lib/pkgconfig
CFLAGS  += $(shell $(PKGCONF) pkg-config --cflags raven)
LDLIBS  += $(shell $(PKGCONF) pkg-config --libs raven)
LDFLAGS += -Wl,-rpath,$(abspath $(SDK)/lib)

all: clip-ui

clip-ui: main.c
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

clean:
	rm -f clip-ui

.PHONY: all clean
