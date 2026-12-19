CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter
RAVEN_STATIC ?= 0

ifeq ($(RAVEN_STATIC),1)
SDK      = ../raven-sdk/gnu-static
TARGET   = clip-ui-static
else
SDK      = ../raven-sdk/gnu-shared
TARGET   = clip-ui
endif

PKGCONF  = PKG_CONFIG_PATH=$(SDK)/lib/pkgconfig
CFLAGS  += $(shell $(PKGCONF) pkg-config --cflags raven)
LDLIBS  += $(shell $(PKGCONF) pkg-config --libs raven)

ifeq ($(RAVEN_STATIC),1)
# self-contained: the binary only needs libc/libm/libX11/libxcb
else
# relocatable inside the project tree: no absolute build path in the binary
LDFLAGS += -Wl,-rpath,'$$ORIGIN/../raven-sdk/gnu-shared/lib'
endif

all: $(TARGET)

$(TARGET): main.c emoji_data.h
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

clean:
	rm -f clip-ui clip-ui-static

.PHONY: all clean
