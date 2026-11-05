# Build and run the Whisper SystemC cluster test.
# SystemC 3.0.2 and CCI 1.0.2 are built as C++17. The wrapper is C++20
# (Whisper's headers require it) and sets SC_CPLUSPLUS to the library's
# standard so the SystemC 3 ABI tag matches.
# `:=` so a stale SYS_HOME or CCI_HOME in the environment does not win.
# Override on the make command line: make SYS_HOME=... CCI_HOME=...

ROOT       := $(abspath ..)
BUILD      := $(ROOT)/build-Linux
SYS_HOME   := /home/pdroy/local/systemc-3.0.2
CCI_HOME   := /home/pdroy/local/systemc-cci-1.0.2
BOOST_ROOT ?= /tmp/boost-1.84.0
CXX        ?= g++
CXXFLAGS   := -std=c++20 -DSC_CPLUSPLUS=201703L -O1 -fPIC -Wall -Wextra -Wno-unused-parameter
CXXFLAGS   += -I$(ROOT) -I$(CURDIR) -I$(SYS_HOME)/include -I$(CCI_HOME)/include \
              -isystem $(BOOST_ROOT)/include
# RPATH (not RUNPATH) so these libraries win over an older CCI or SystemC
# that happens to be on LD_LIBRARY_PATH.
LDFLAGS    := -L$(SYS_HOME)/lib64 -L$(CCI_HOME)/lib64 -L$(BOOST_ROOT)/lib \
              -Wl,--disable-new-dtags \
              -Wl,-rpath,$(SYS_HOME)/lib64 -Wl,-rpath,$(CCI_HOME)/lib64 \
              -Wl,-rpath,$(BOOST_ROOT)/lib
LIBS       := $(BUILD)/librvcore.a \
              $(ROOT)/virtual_memory/libvirtual_memory.a \
              $(ROOT)/pci/libpci.a \
              $(ROOT)/third_party/softfloat/build/RISCV-GCC/softfloat.a \
              -lsystemc -lcci -lboost_program_options -lpthread -ldl -lz -lm -lrt -lutil

OBJS := whisper_hart.o whisper_cluster.o test/cluster_tb.o test/prod_tb.o test/latency_tb.o

.PHONY: all test clean zephyr-test example latency-test

all: test/cluster_tb test/prod_tb

test: test/cluster_tb test/prod_tb test/latency_tb
	./test/cluster_tb
	./test/prod_tb
	bash test/latency_stats.sh

latency-test: test/latency_tb
	bash test/latency_stats.sh

ZEPHYR_ELF ?= zephyr/build/zephyr/zephyr.elf

zephyr-test: test/zephyr_tb
	./test/zephyr_tb $(ZEPHYR_ELF) pin
	./test/zephyr_tb $(ZEPHYR_ELF) aclint

test/cluster_tb: whisper_hart.o whisper_cluster.o test/cluster_tb.o
	$(CXX) -o $@ whisper_hart.o whisper_cluster.o test/cluster_tb.o $(LDFLAGS) $(LIBS)

test/prod_tb: whisper_hart.o whisper_cluster.o test/prod_tb.o
	$(CXX) -o $@ whisper_hart.o whisper_cluster.o test/prod_tb.o $(LDFLAGS) $(LIBS)

test/latency_tb: whisper_hart.o whisper_cluster.o test/latency_tb.o
	$(CXX) -o $@ whisper_hart.o whisper_cluster.o test/latency_tb.o $(LDFLAGS) $(LIBS)

test/zephyr_tb: whisper_hart.o whisper_cluster.o test/zephyr_tb.o
	$(CXX) -o $@ whisper_hart.o whisper_cluster.o test/zephyr_tb.o $(LDFLAGS) $(LIBS)

example: example/platform
	./example/platform

example/platform: whisper_hart.o whisper_cluster.o example/platform.o
	$(CXX) -o $@ whisper_hart.o whisper_cluster.o example/platform.o $(LDFLAGS) $(LIBS)

whisper_hart.o: whisper_hart.cpp whisper_hart.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ whisper_hart.cpp

whisper_cluster.o: whisper_cluster.cpp whisper_cluster.hpp whisper_hart.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ whisper_cluster.cpp

test/cluster_tb.o: test/cluster_tb.cpp whisper_cluster.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ test/cluster_tb.cpp

test/prod_tb.o: test/prod_tb.cpp whisper_cluster.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ test/prod_tb.cpp

test/latency_tb.o: test/latency_tb.cpp whisper_cluster.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ test/latency_tb.cpp

test/zephyr_tb.o: test/zephyr_tb.cpp whisper_cluster.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ test/zephyr_tb.cpp

example/platform.o: example/platform.cpp whisper_cluster.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ example/platform.cpp

clean:
	rm -f $(OBJS) test/zephyr_tb.o test/cluster_tb test/prod_tb test/latency_tb test/zephyr_tb \
	      example/platform.o example/platform
