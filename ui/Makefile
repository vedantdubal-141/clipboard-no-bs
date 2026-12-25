CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter
# Default to the shared SDK only when one is actually present, so a plain
# `make -C ui` works from the portable (static-only) tree.
ifeq ($(RAVEN_STATIC),)
ifneq ($(wildcard ../raven-sdk/gnu-shared/lib/libraven.so),)
RAVEN_STATIC := 0
else
RAVEN_STATIC := 1
endif
endif

ifeq ($(RAVEN_STATIC),1)
SDK      = ../raven-sdk/gnu-static
TARGET   = clipboard-no-bs-static
else
SDK      = ../raven-sdk/gnu-shared
TARGET   = clipboard-no-bs
endif

PKGCONF  = PKG_CONFIG_PATH=$(SDK)/lib/pkgconfig
CFLAGS  += $(shell $(PKGCONF) pkg-config --cflags raven)
LDLIBS  += $(shell $(PKGCONF) pkg-config --libs raven) -lpthread

ifeq ($(RAVEN_STATIC),1)
# self-contained: the binary only needs libc/libm/libX11/libxcb
else
# relocatable inside the project tree: no absolute build path in the binary
LDFLAGS += -Wl,-rpath,'$$ORIGIN/../raven-sdk/gnu-shared/lib'
endif

all: $(TARGET)

PREFIX   ?= /usr/local
BINDIR   ?= $(PREFIX)/bin

$(TARGET): main.c emoji_data.h
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

install: $(TARGET)
	install -Dm755 $(TARGET) $(DESTDIR)$(BINDIR)/clipboard-no-bs

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/clipboard-no-bs

clean:
	rm -f clipboard-no-bs clipboard-no-bs-static

.PHONY: all install uninstall clean
