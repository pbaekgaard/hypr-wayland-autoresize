CXX ?= g++
CXXFLAGS := -shared -fPIC -O2 -std=c++23 -Wall -Wextra -Wno-unused-parameter $(shell pkg-config --cflags hyprland)
TARGET := hypr-wayland-autoresize.so
PREFIX ?= $(HOME)/.local
LIBDIR ?= $(PREFIX)/lib
BINDIR ?= $(PREFIX)/bin

all: $(TARGET)

$(TARGET): main.cpp
	$(CXX) $(CXXFLAGS) main.cpp -o $(TARGET)

install: $(TARGET)
	install -Dm755 $(TARGET) $(LIBDIR)/$(TARGET)
	install -Dm755 scripts/hypr-wayland-autoresize-load $(BINDIR)/hypr-wayland-autoresize-load

uninstall:
	rm -f $(LIBDIR)/$(TARGET) $(LIBDIR)/hypr-wayland-autoresize.abi $(BINDIR)/hypr-wayland-autoresize-load

clean:
	rm -f $(TARGET)

.PHONY: all install uninstall clean
