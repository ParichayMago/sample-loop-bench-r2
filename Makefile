CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter

GUI_CFLAGS := $(shell pkg-config --cflags gtk+-3.0 sdl2)
GUI_LIBS := $(shell pkg-config --libs gtk+-3.0 sdl2) -lm

CORE := src/sample.c src/engine.c src/keys.c
HEADERS := src/sample.h src/engine.h src/keys.h

all: build/loopbench

build/loopbench: src/main.c $(CORE) $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(GUI_CFLAGS) -o $@ src/main.c $(CORE) $(GUI_LIBS)

build/test_core: tests/test_core.c $(CORE) $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_core.c $(CORE) -lm

run: build/loopbench
	./build/loopbench fixtures/reed.wav

test: build/test_core build/loopbench
	./build/test_core fixtures/reed.wav
	python3 tests/gui_test.py

clean:
	rm -rf build

.PHONY: all run test clean
