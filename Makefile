CXX ?= g++
CXXFLAGS := -shared -fPIC -O2 -std=c++23 --no-gnu-unique $(shell pkg-config --cflags hyprland pixman-1 libdrm)

TARGET := snow.so
SRC := src/snow.cpp

all: $(TARGET)

$(TARGET): $(SRC)
	$(CXX) $(CXXFLAGS) $< -o $@

install: $(TARGET)
	install -Dm755 $(TARGET) $(HOME)/.config/hypr/plugins/snow/$(TARGET)

load: $(TARGET)
	hyprctl plugin load $(CURDIR)/$(TARGET)

unload:
	hyprctl plugin unload $(CURDIR)/$(TARGET)

clean:
	rm -f $(TARGET)

.PHONY: all install load unload clean
