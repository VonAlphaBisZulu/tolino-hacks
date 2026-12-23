# make            build libtolinom.so and update.tar (needs dropbearmulti, see below)
# make dropbear   cross-compile Dropbear
# make test       run the tests of the device helper
CROSS   ?= arm-linux-gnueabihf-
CC      := $(CROSS)gcc
CXX     := $(CROSS)g++
STRIP   := $(CROSS)strip
VERSION := $(shell cat VERSION)
FLAGS   := -Os -fPIC -fvisibility=hidden -Wall -Ithird_party/NickelHook -DTH_VERSION='"$(VERSION)"' -DNH_VERSION='"$(VERSION)"'
OBJS    := $(patsubst src/%.cc,build/%.o,$(wildcard src/*.cc)) build/nh.o

all: update.tar

libtolinom.so: $(OBJS) src/exports.map
	$(CXX) -shared -static-libstdc++ -static-libgcc -Wl,--version-script=src/exports.map -Wl,-z,defs -o $@ $(OBJS) -ldl -lpthread
	$(STRIP) $@

build/%.o: src/%.cc src/common.h VERSION | build
	$(CXX) $(FLAGS) -std=c++17 -Wno-cast-function-type -c -o $@ $<

build/nh.o: third_party/NickelHook/nh.c | build
	$(CC) $(FLAGS) -w -c -o $@ $<

build:
	mkdir -p $@

dropbear:
	./build-dropbear.sh

update.tar: libtolinom.so dropbearmulti driver.sh VERSION device/th.py $(shell find apps icons -type f)
	./package.sh

test:
	python3 -m unittest discover tests

clean:
	rm -rf build libtolinom.so update.tar

.PHONY: all dropbear test clean
