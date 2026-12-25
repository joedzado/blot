CXX      ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic -Wshadow -Wnull-dereference -Wnon-virtual-dtor -Woverloaded-virtual
CXXFLAGS += -std=c++17 -pthread $(shell pkg-config --cflags libjpeg libpng)
LDLIBS   += $(shell pkg-config --libs libjpeg libpng) -lz

SRCS := src/main.cpp src/image.cpp src/settings.cpp
ifeq ($(shell uname),Linux)
SRCS   += src/panel.cpp
LDLIBS += -lgpiod
endif

PREFIX ?= /usr/local

blot: $(SRCS) src/*.h
	$(CXX) $(CXXFLAGS) -o $@ $(SRCS) $(LDLIBS)

install: blot
	install -m 755 blot $(PREFIX)/bin/blot
	install -m 644 systemd/blot.service /etc/systemd/system/blot.service
	systemctl daemon-reload

clean:
	rm -f blot

.PHONY: install clean test

test: tests/orientation_test.cpp tests/resize_test.cpp tests/rotate_test.cpp tests/preview_test.cpp tests/dither_test.cpp tests/turns_test.cpp tests/blur_test.cpp tests/readback_test.cpp src/image.cpp src/image.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -o build/orientation_test tests/orientation_test.cpp src/image.cpp $(LDLIBS)
	./build/orientation_test
	$(CXX) $(CXXFLAGS) -o build/resize_test tests/resize_test.cpp src/image.cpp $(LDLIBS)
	./build/resize_test
	$(CXX) $(CXXFLAGS) -o build/rotate_test tests/rotate_test.cpp src/image.cpp $(LDLIBS)
	./build/rotate_test
	$(CXX) $(CXXFLAGS) -o build/preview_test tests/preview_test.cpp src/image.cpp $(LDLIBS)
	./build/preview_test
	$(CXX) $(CXXFLAGS) -o build/dither_test tests/dither_test.cpp src/image.cpp $(LDLIBS)
	./build/dither_test
	$(CXX) $(CXXFLAGS) -o build/turns_test tests/turns_test.cpp src/image.cpp $(LDLIBS)
	./build/turns_test
	$(CXX) $(CXXFLAGS) -o build/blur_test tests/blur_test.cpp src/image.cpp $(LDLIBS)
	./build/blur_test
	$(CXX) $(CXXFLAGS) -o build/readback_test tests/readback_test.cpp src/image.cpp $(LDLIBS)
	./build/readback_test
