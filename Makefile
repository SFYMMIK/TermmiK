# TermmiK
# Copyright (C) 2026 SfymmiK
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

CC ?= cc
OPTFLAGS ?= -O2

# Build for the CPU sitting in this machine (the terminal is meant to be as
# fast as possible). Set NATIVE=0 for a portable binary — e.g. when building
# on a distro build box or sharing the result with other machines.
NATIVE ?= 1
NATIVE_FLAGS =
ifeq ($(NATIVE),1)
    NATIVE_FLAGS = -march=native
endif

# CFLAGS/LDFLAGS may be overridden from the environment or the make command
# line; the flags TermmiK itself requires are appended with `override` so a
# custom CFLAGS/LDFLAGS still produces a working build. Use EXTRA_CFLAGS /
# EXTRA_LDFLAGS to add flags without replacing anything. EXTRA_CFLAGS comes
# last, so it can also replace NATIVE_FLAGS (e.g. EXTRA_CFLAGS=-march=x86-64).
CFLAGS ?= $(OPTFLAGS) -g
EXTRA_CFLAGS ?=
EXTRA_LDFLAGS ?=

override CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
                   -ffunction-sections -fdata-sections -flto=auto -Iinclude \
                   $(NATIVE_FLAGS) $(EXTRA_CFLAGS)
override LDFLAGS += -flto=auto -Wl,--gc-sections $(EXTRA_LDFLAGS)

LDLIBS = -lm -lpthread
STRIP ?= strip

SRCS = src/main.c src/pty.c src/vt_parser.c src/render.c src/alloc.c src/config.c src/font_list.c src/url.c src/shape.c

ifndef DISABLE_X11
    override CFLAGS += -D_HAS_X11
    LDLIBS += -lX11 -lXext
    SRCS += src/x11_backend.c
endif

ifndef DISABLE_WAYLAND
    override CFLAGS += -D_HAS_WAYLAND
    LDLIBS += -lwayland-client -lxkbcommon
    SRCS += src/wayland_backend.c src/xcursor.c src/xdg-shell-protocol.c src/xdg-decoration-protocol.c \
            src/primary-selection-protocol.c src/text-input-protocol.c
endif

# GPU (EGL/GLES2) renderer — falls back to the CPU renderer at runtime if the
# driver or display cannot provide a context.
ifndef DISABLE_GPU
    override CFLAGS += -D_HAS_GPU
    LDLIBS += -lEGL -lGLESv2
    ifndef DISABLE_WAYLAND
        LDLIBS += -lwayland-egl
    endif
    SRCS += src/gpu.c
endif

OBJS = $(patsubst src/%.c,build/%.o,$(SRCS))
HEADERS = $(wildcard include/*.h)
EXEC = TermmiK

# Standard installation paths
PREFIX ?= /usr/local
BINDIR = $(PREFIX)/bin
DATADIR = $(PREFIX)/share
DESKTOPDIR = $(DATADIR)/applications
ICONDIR = $(DATADIR)/icons/hicolor
ICON_SIZES = 16 24 32 48 64 128 256 512

all: build_dir $(EXEC)

build_dir:
	mkdir -p build

$(EXEC): $(OBJS)
	$(CC) $(LDFLAGS) $(OBJS) -o $(EXEC) $(LDLIBS)
	$(STRIP) $(EXEC)

build/%.o: src/%.c $(HEADERS)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf build $(EXEC)

# Create the bin directory if it doesn't exist, then copy the binary
install: $(EXEC)
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(DESKTOPDIR)
	install -m 755 $(EXEC) $(DESTDIR)$(BINDIR)/termmik
	install -m 644 termmik.desktop $(DESTDIR)$(DESKTOPDIR)/termmik.desktop
	@for size in $(ICON_SIZES); do \
		install -d $(DESTDIR)$(ICONDIR)/$${size}x$${size}/apps; \
		install -m 644 icons/termmik-$${size}.png $(DESTDIR)$(ICONDIR)/$${size}x$${size}/apps/termmik.png; \
	done

# Remove the binary
uninstall:
	rm -f $(DESTDIR)$(BINDIR)/termmik $(DESTDIR)$(DESKTOPDIR)/termmik.desktop
	@for size in $(ICON_SIZES); do \
		rm -f $(DESTDIR)$(ICONDIR)/$${size}x$${size}/apps/termmik.png; \
	done

.PHONY: all build_dir clean install uninstall
