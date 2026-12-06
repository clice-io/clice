# Plain make, captured with bear: the compilers and their flags come from
# the scenario's command line.
FLAGS := -Iinclude -DCOMPAT_DEFINE=1

.PHONY: all std cuda

all: build/main.o build/util.o

build/main.o: src/main.cpp
	mkdir -p build
	$(CXX) $(FLAGS) $(CXXFLAGS) -c $< -o $@

build/util.o: src/util.c
	mkdir -p build
	$(CC) $(FLAGS) $(CFLAGS) -c $< -o $@

# `import std` and `import std.compat` without a module entry of their own
# in the database (-fmodules-driver, or GCC's prebuilt gcm.cache).
std: all build/mixed.o build/use_compat.o

build/mixed.o: std/mixed.cpp
	mkdir -p build
	$(CXX) $(FLAGS) $(CXXFLAGS) -c $< -o $@

build/use_compat.o: std/use_compat.cpp
	mkdir -p build
	$(CXX) $(FLAGS) $(CXXFLAGS) -c $< -o $@

# CUDA through nvcc: a device source and a host-language source.
cuda: build/kernel.o build/host.o

build/kernel.o: cuda/kernel.cu
	mkdir -p build
	$(NVCC) $(FLAGS) $(NVCCFLAGS) -c $< -o $@

build/host.o: cuda/host.cpp
	mkdir -p build
	$(NVCC) $(FLAGS) $(NVCCFLAGS) -c $< -o $@
