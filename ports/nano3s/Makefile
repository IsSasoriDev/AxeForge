# AxeForge for the Avalon Nano 3S
#
#   make                 native build (for testing against sim/nano3s_sim.py)
#   make nano3s          static RISC-V 64 build for the Nano 3S (K230):
#                        needs riscv64-linux-gnu-g++ (Debian/Ubuntu: g++-riscv64-linux-gnu)
#   make dist            build/axeforge-nano3s.tar.gz: the binary, the web UI and the templates

CXX ?= g++
CC ?= gcc
CROSS ?= riscv64-linux-gnu-
CXXFLAGS += -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -Ithird_party -Isrc
CFLAGS += -O2 -Ithird_party
SRC = src/axeforged.cpp src/http.cpp src/avalon.cpp
UI = ../../main/web/index.html

build/axeforged: $(SRC) src/*.h third_party/cJSON.c | build
	$(CC) $(CFLAGS) -c third_party/cJSON.c -o build/cJSON.o
	$(CXX) $(CXXFLAGS) $(SRC) build/cJSON.o -o $@ -lpthread

nano3s: | build
	$(CROSS)gcc $(CFLAGS) -c third_party/cJSON.c -o build/cJSON-rv.o
	$(CROSS)g++ $(CXXFLAGS) -static $(SRC) build/cJSON-rv.o -o build/axeforged-nano3s -lpthread
	$(CROSS)strip build/axeforged-nano3s

dist: nano3s
	rm -rf build/dist && mkdir -p build/dist/axeforge/skeleton
	cp build/axeforged-nano3s build/dist/axeforge/axeforged
	cp skeleton/*.json build/dist/axeforge/skeleton/
	gzip -9 -n -c $(UI) > build/dist/axeforge/index.html.gz
	cp install/axeforge.init install/install.sh build/dist/axeforge/
	tar -C build/dist -czf build/axeforge-nano3s.tar.gz axeforge

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: nano3s dist clean
