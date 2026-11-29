# nterm - a very small terminal emulator
CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra
PREFIX  ?= /usr/local

UNAME := $(shell uname -s)
ifeq ($(UNAME),Darwin)
  X11DIR ?= /opt/X11
  XCFLAGS = -I$(X11DIR)/include -I$(X11DIR)/include/freetype2
  XLIBS   = -L$(X11DIR)/lib -lX11 -lXft -lfontconfig
else
  XCFLAGS = $(shell pkg-config --cflags x11 xft fontconfig)
  XLIBS   = $(shell pkg-config --libs x11 xft fontconfig) -lutil
endif

SRC_CORE = src/term.c
HDR      = src/term.h src/config.h src/wcwidth.h

all: nterm

nterm: src/x11.c $(SRC_CORE) $(HDR)
	$(CC) -std=c99 $(CFLAGS) $(XCFLAGS) -o $@ src/x11.c $(SRC_CORE) $(XLIBS) $(LDFLAGS)

# Windows: build natively with MinGW, or cross compile from Linux
MINGW ?= x86_64-w64-mingw32-gcc
nterm.exe: src/win32.c $(SRC_CORE) $(HDR)
	$(MINGW) -std=c99 -O2 -Wall -Wextra -municode -mwindows -o $@ src/win32.c $(SRC_CORE) -lgdi32 -limm32 -lshell32 -s

install: nterm
	install -Dm755 nterm $(DESTDIR)$(PREFIX)/bin/nterm

clean:
	rm -f nterm nterm.exe

.PHONY: all install clean
