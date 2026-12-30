# SPDX-License-Identifier: GPL-2.0-only
# Standalone target. No submodule, WebUSB or CMake configuration changes.
CXX := clang++
DSP := ../dsp/hdz
OBJ := $(patsubst $(DSP)/%.cpp,build/%.o,$(wildcard $(DSP)/*.cpp))
FLAGS := -std=c++20 -O3 -Wall -Wextra -MMD -MP -I. -Ibuild -I$(DSP) -I../tools
FRAMEWORKS := -framework Cocoa -framework QuartzCore
USB := $(shell pkg-config --cflags libusb-1.0)
.PHONY: all fetch test
all: build/open58-tx20
build:
	mkdir -p $@
fetch: | build
	python3 fetch.py $(if $(OFFLINE),"$(OFFLINE)")
build/vendor/.verified: fetch.py ax8852a.patch | build
	@echo "Run make fetch first (see README.md)" >&2; exit 1
build/%.o: $(DSP)/%.cpp | build
	$(CXX) $(FLAGS) -ffast-math -c $< -o $@
build/viewer.o: viewer.mm | build
	$(CXX) $(FLAGS) -fobjc-arc -fmodules-cache-path="$(CURDIR)/build/cache" -c $< -o $@
build/ax8852a.o: build/vendor/.verified
	$(CXX) $(FLAGS) $(USB) -c build/vendor/ax8852a.cpp -o $@
build/device.o: device.cpp build/vendor/.verified
	$(CXX) $(FLAGS) $(USB) -c device.cpp -o $@
build/open58-tx20: build/viewer.o build/ax8852a.o build/device.o $(OBJ)
	$(CXX) $^ $(FRAMEWORKS) $(shell pkg-config --libs libusb-1.0) -o $@
build/mock.o: mock.cpp | build
	$(CXX) $(FLAGS) -c $< -o $@
build/mock: build/mock.o build/viewer.o $(OBJ)
	$(CXX) $^ $(FRAMEWORKS) -o $@
build/tests.o: ../tests/hdz_tests.cpp | build
	$(CXX) $(FLAGS) -UNDEBUG -c $< -o $@
build/hdz_tests: build/tests.o $(OBJ)
	$(CXX) $^ -o $@
build/pack: test_pack.cpp | build
	$(CXX) $(FLAGS) $< -o $@
test: build/mock build/hdz_tests build/pack
	python3 check.py
-include $(wildcard build/*.d)
