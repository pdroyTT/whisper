# Whisper SystemC wrapper

This folder is a SystemC model of a small RISC-V CPU cluster. Add one module, `whisper_sc::whisper_cluster`, to your chip model. It runs 1 to 4 RV64 cores. This guide calls each core a hart.

Fast memory stays inside the module. Every other instruction fetch, load, store, and atomic goes out through a TLM socket, to memory and devices in your platform. Reset, interrupts, and NMI are ordinary SystemC pins.

Do three things:

1. Build Whisper and run the tests in this folder.
2. Connect the module to your memory and devices.
3. Load your program and run the simulation.

This file is enough to build, test, and connect the wrapper.

Commands are relative to the Whisper repository, the directory that contains `GNUmakefile` and the `systemc` folder. SystemC, CCI, and Boost are installed separately. Point these three names at the directories you chose:

| Name | What it points at |
|---|---|
| `SYS_HOME` | SystemC. The build reads `$SYS_HOME/include` and `$SYS_HOME/lib64`. |
| `CCI_HOME` | SystemC CCI, built against that same SystemC. The build reads `$CCI_HOME/include` and `$CCI_HOME/lib64`. |
| `BOOST_ROOT` | Boost. The build reads `$BOOST_ROOT/include` and `$BOOST_ROOT/lib`. |

Set them in the shell:

```bash
export SYS_HOME=/path/to/systemc-3.0.2
export CCI_HOME=/path/to/systemc-cci-1.0.2
export BOOST_ROOT=/path/to/boost-1.84.0
```

Any directory you can write to works for a new install.

Inside `systemc/`, also pass `SYS_HOME` and `CCI_HOME` on every `make` command. That makefile has its own values for those two names, so an `export` alone is ignored. `BOOST_ROOT` can come from the `export` or from the `make` command.

If your default `g++` is older than GCC 13, either enable GCC 13 in your shell (see Step 1) or pass `CXX=/path/to/g++-13` on every `make` command:

```bash
make test CXX=/path/to/g++-13 SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT
```

## What you need

| Tool | Version | Where to get it |
|---|---|---|
| GCC | 13 or newer | Your OS or vendor toolchain. `g++ --version` must report 13 or newer before you build. On Red Hat Enterprise Linux 8 the default compiler is older; use the GCC section of the appendix. Whisper and this wrapper are C++20. |
| SystemC, including TLM | 3.0.2 | [systemc 3.0.2](https://github.com/accellera-official/systemc/releases/tag/3.0.2) |
| SystemC CCI | 1.0.2, built against that SystemC | [cci v1.0.2](https://github.com/accellera-official/cci/releases/tag/v1.0.2) |
| Boost `program_options` | 1.84 | [Boost 1.84.0](https://github.com/boostorg/boost/releases/tag/boost-1.84.0) |
| Whisper | this repository | The root `make` writes `build-Linux/librvcore.a` |

Install GCC, SystemC, CCI, and Boost with the [appendix](#appendix-install-gcc-systemc-cci-and-boost). Use the shared C++17 builds of SystemC and CCI, and install their libraries in `lib64`. Boost older than 1.84 does not compile as C++20 with these sources.

### If the build says a library is missing

| Message | What to do |
|---|---|
| `g++` is older than 13, or `g++: command not found` | Install GCC 13 or newer and put it on `PATH`. On Red Hat Enterprise Linux 8, follow the GCC section of the appendix. |
| `cannot find -l:libboost_program_options.a` | The root makefile links `$BOOST_ROOT/lib/libboost_program_options.a`. Install Boost 1.84 from the appendix and rerun `make` with `BOOST_ROOT` set. The shared library is also required, and it is not a substitute for this archive. |
| `cannot find -lsystemc` or `cannot find -lcci` | Pass `SYS_HOME=...` and `CCI_HOME=...` on the `make` line inside `systemc/`. The `.so` files must be under `lib64` in those directories. |
| `error while loading shared libraries: libboost_program_options.so.1.84.0` | The test starts, then the loader cannot find the shared Boost library. Check that `$BOOST_ROOT/lib/libboost_program_options.so.1.84.0` exists. The path is saved in the test program at link time. After changing `BOOST_ROOT`, rebuild: from `systemc/`, run `make clean`, then `make test` again with `SYS_HOME`, `CCI_HOME`, and `BOOST_ROOT`. |
| `error while loading shared libraries: libsystemc` or `libcci` | The matching `.so` must be in the `lib64` directory you passed as `SYS_HOME` or `CCI_HOME`. Rebuild after changing either path. |
| Undefined references to `sc_core::` or `sc_dt::` symbols inside `libcci.so` | CCI was built against a different SystemC. Rebuild CCI with `CMAKE_PREFIX_PATH` and `SYSTEMC_HOME` set to the same `SYS_HOME` you pass to `make`. |
| `Cannot find sc_ver.h` during CCI `cmake` configure | Pass `-DSYSTEMC_HOME="$SYS_HOME"` in addition to `-DCMAKE_PREFIX_PATH="$SYS_HOME"` when configuring CCI. |

## Package layout

The package ships the wrapper as source and Whisper core as prebuilt libraries. SystemC, CCI, and Boost are not included; install them as listed in [What you need](#what-you-need). Paths below are relative to the package root `ascalon-systemc-f-<version>/`.

| Path | Contents |
| --- | --- |
| `README.md` | This file. |
| `LICENSE`, `NOTICE` | Apache-2.0 license. NOTICE text is pending Legal. |
| `VERSION` | The Whisper commit and wrapper commit the package was built from. `include/` and `lib/` must come from this commit. |
| `include/` | Whisper headers at the commit in `VERSION`, with their subdirectories. Used with `-I` when compiling the wrapper and your platform. |
| `lib/librvcore.a` | Whisper core. Replaces `build-Linux/librvcore.a` from Part 1, step 2. |
| `lib/libvirtual_memory.a` | Virtual memory model. Replaces `virtual_memory/libvirtual_memory.a` in the link line. |
| `lib/libpci.a` | PCI support. Replaces `pci/libpci.a` in the link line. |
| `lib/softfloat.a` | Soft-float library. Replaces `third_party/softfloat/build/RISCV-GCC/softfloat.a` in the link line. |
| `systemc/whisper_cluster.hpp`, `systemc/whisper_cluster.cpp` | The `whisper_cluster` SystemC/TLM-2.0 module. |
| `systemc/whisper_hart.hpp`, `systemc/whisper_hart.cpp` | The hart wrapper used by `whisper_cluster`. |
| `systemc/Makefile` | Builds the test and example programs. |
| `systemc/test/` | Sources for `cluster_tb`, `prod_tb`, and `latency_tb`, plus `cci_presets.hpp`, `latency_stats.sh`, and `zephyr_tb.cpp`. |
| `systemc/example/platform.cpp` | The example platform (Part 1, step 5). |
| `systemc/zephyr/` | Optional. `build_hello.sh`, `hello.conf`, and `ram.overlay` for the Zephyr hello-world test (Part 1, step 6). |

The libraries are built for x86_64 with FMA instructions (`-mfma`), so the CPU must support them.

Part 1, step 2 and Part 2, step 7 use repository paths such as `build-Linux/librvcore.a`, `virtual_memory/libvirtual_memory.a`, `pci/libpci.a`, and `-I.`. In the package, use the `lib/` and `include/` paths from the table instead.

The package does not include `DESIGN.md`, object files, the test and example binaries, `zephyr/build/`, or the repository's `build-Linux/` directory.

## Part 1. Run the tests

Run commands from the repository root unless a step says `cd systemc`. `make` at the root builds Whisper. `make` in `systemc/` builds the wrapper tests. They are different makefiles.

There are five test commands. Four run from `systemc/`. `make check` runs from the repository root and runs `make test` for you, after it builds the Whisper library:

| Command | What it runs | What a pass looks like |
|---|---|---|
| `make check` | From the repository root: builds `build-Linux/whisper`, then runs `make -C systemc test` | The same output as `make test` below |
| `make test` | `cluster_tb`, `prod_tb`, then the latency script | `ALL TESTS PASSED`, `PRODUCTION TESTS PASSED`, and `LATENCY PASSED` once for each of 7 settings |
| `make latency-test` | Only the latency script | `LATENCY PASSED` 7 times |
| `make example` | The example platform, `example/platform` | `PLATFORM EXAMPLE PASSED` |
| `make zephyr-test` | Zephyr hello world, twice. Optional, see step 6. | `ZEPHYR TEST PASSED` twice |

Short version, for a machine where the tools in the first section are installed. Each command is explained in the steps below:

```bash
# Repository root. Set SYS_HOME, CCI_HOME, and BOOST_ROOT first (see the top of this file).
source /opt/rh/gcc-toolset-13/enable        # RHEL 8 only. Once per terminal.
make -j$(nproc) BOOST_ROOT=$BOOST_ROOT      # step 2: Whisper library

cd systemc
make test    SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT   # step 3
make example SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT   # step 5
```

Every command stops at the first failure, with a non-zero exit code. If one stops, read the `[FAIL]` line above it. The table under [If the build says a library is missing](#if-the-build-says-a-library-is-missing) covers build and load errors.

### Step 1. Check the compiler

```bash
g++ --version
```

The first line must say GCC 13 or newer. If it names an older compiler, install GCC 13 from the appendix and run this check again in the same shell. A new terminal can go back to the older compiler.

On Red Hat Enterprise Linux 8, `source /opt/rh/gcc-toolset-13/enable` fixes this for the current terminal. You can instead leave `g++` alone and add `CXX=/opt/rh/gcc-toolset-13/root/usr/bin/g++` to each `make` command in `systemc/`.

### Step 2. Build the Whisper library

```bash
make -j$(nproc) BOOST_ROOT=$BOOST_ROOT
```

This writes `build-Linux/librvcore.a`. Memory callbacks are enabled, which the wrapper needs. Run this step again when the Whisper sources change.

### Step 3. Build and run the basic tests

```bash
cd systemc
make test SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT
```

`make test` compiles the wrapper when the sources are newer, then runs three things in this order: `test/cluster_tb`, `test/prod_tb`, and `test/latency_stats.sh`. Each builds a small SystemC platform, runs a short RISC-V program, and checks the result.

`make` in `systemc/` with no target only checks that `test/cluster_tb` and `test/prod_tb` are up to date. When they already are, Make prints:

```text
make: Nothing to be done for 'all'.
```

That means the test programs are already compiled. Run `make test` to run them.

### Rebuild

Each makefile has its own `clean`. Run the one for the directory you are about to rebuild.

From `systemc/`, this removes the wrapper objects, `test/cluster_tb`, `test/prod_tb`, `test/zephyr_tb`, and `example/platform`:

```bash
cd systemc
make clean
```

From the repository root, this removes `build-Linux`, including `librvcore.a`, and cleans the softfloat, pci, and virtual-memory libraries:

```bash
cd ..    # repository root, if the shell is still in systemc/
make clean
```

Cleaning `systemc/` leaves `build-Linux/librvcore.a` in place. Cleaning the root leaves the `systemc/` programs in place. To rebuild both, run this from the repository root:

```bash
make clean
make -j$(nproc) BOOST_ROOT=$BOOST_ROOT
make -C systemc clean
make -C systemc test SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT
```

### Step 4. Check that the tests passed

Each check prints `[PASS]` or `[FAIL]`. The last line is the summary.

`test/cluster_tb` is the basic path: one hart, fast memory, the data and device sockets, wait-for-interrupt, and the timer pin. Its last line is:

```text
ALL TESTS PASSED
```

`test/prod_tb` runs several clusters at once. It covers access size, a rejected load, interrupts, two harts, reset, NMI, atomics, misaligned addresses, and instruction fetch on its own socket. Its last line is:

```text
PRODUCTION TESTS PASSED
```

`test/latency_stats.sh` runs `test/latency_tb` seven times, once for each instruction-delay setting. Each run prints `---- <setting> ----`, a `RESULT` line, and `LATENCY PASSED`. The last lines of the whole `make test` output are:

```text
Each RESULT line is one simulated millisecond of the same loop.
loop_ns is the configured cost of one pass. ns_per_inst is charged time divided by instructions retired.
```

Each program returns exit code 0 on success. A failed check prints `[FAIL]` and the program returns 1. `make` stops there, so a failure in `cluster_tb` means `prod_tb` and the latency runs have not run yet.

#### What `latency_tb` checks

One hart runs a loop in fast memory for one simulated millisecond. The loop has 8 ALU instructions, one load, one store, one multiply, one divide, one floating-point operation, two branches, one CSR access, and one atomic. A pass means:

- The charged time equals the number of retired instructions of each class times the delay set for that class.
- The class counts add up to the total retired, and each class matches the loop shape (for example, two branches per pass).
- The charged time is about one millisecond, and the atomic counter in memory equals the number of atomics retired.

See [Instruction delay](#instruction-delay) for the settings.

#### What `cluster_tb` checks

One hart starts at `0x1000`. Fast memory is the first 1 MiB. The device window is `0x200000`–`0x300000`. One memory model is bound to `data`, `mmio`, and `ifetch`, and it records the socket and address of the last transaction. The test reads memory after each phase:

1. The program stores 42 in fast memory. The value at `0x2000` must be 42. The hart came out of reset, fetched its first instructions, and wrote local memory with no TLM transaction.
2. It loads a word planted in the memory model at `0x400000` and stores the result locally. The stored word must be `0x44332211`. The load went out on `data` and came back little-endian.
3. It stores 42 at `0x200000`. Those bytes must be in the memory model, and the last transaction must be on `mmio` at that address. The device window goes out on `mmio`.
4. It enables the timer interrupt and executes `wfi`. After 20 µs the hart must still be parked. The store that follows `wfi` in the program must still be absent.
5. The test raises `irq_timer`. The handler must store `0x99`, the hart must leave `wfi`, and the store after `wfi` must still be absent. A level on the timer pin wakes a parked hart, and Whisper takes the interrupt.

This is the path a platform uses: reset, local memory, a data socket, a device socket, and a pin interrupt that wakes a waiting hart.

#### What `prod_tb` checks

`prod_tb` builds several clusters in one simulation. Each cluster has its own program and its own memory model. A failing group prints `[FAIL]` under that group's heading.

| Group | What the program does | What a pass shows |
|---|---|---|
| Access sizes | Loads a byte, a halfword, a word, and a doubleword from the data socket. | Sizes 1, 2, 4, and 8 cross the socket and come back little-endian. |
| Bus error | Loads from an address the memory model rejects. | The load completes as 0. Whisper prints `Hart::memRead failed`. The next instruction runs. `mcause` stays unchanged. A failed store is omitted here, because that stops the simulation inside Whisper. |
| External interrupt | Raises `irq_ext` while interrupts are masked, then enables them. | The hart sees the pending interrupt in `mip` before it is enabled. After it is enabled, the handler runs. |
| Two harts | Two harts in one cluster each write a signature. | Both harts run. Each writes `0x55` at its own address. |
| Reset pin | A hart counts boots and increments a counter. The test holds `reset` high, then releases it, including once while the hart is in `wfi`. | The counter stays still while `reset` is high, and the boot count stays 1. The falling edge starts the hart again at `reset_pc` and clears `mstatus.MIE`, including a hart parked in `wfi`. Memory is left as it was. The boot count goes 1, then 2, then 3. |
| NMI pin | A handler records how many times it ran and reads `mcause`. | The handler stays idle before a rising edge. One rising edge runs it once with the configured `nmi_cause`. Holding the pin high leaves the count unchanged. A second rising edge runs it again. A rising edge also wakes a hart parked in `wfi`. |
| Atomics | Two harts each add 1000 with `amoadd.w` and 1000 with `lr.w`/`sc.w` to counters in TLM memory. | Both counters end at 2000. The harts interleave atomics on the same socket, and the simulation keeps running. |
| Misaligned access | Stores and loads at odd addresses, including a word that sits half in fast memory and half in TLM memory. | The odd address reaches the target as one transaction. The straddling word is split: two bytes stay in fast memory and two bytes go out on the socket. A later load reads the whole word back. |
| Instruction fetch | Code is placed in TLM memory and executed, with one data load from a different address. | Fetches arrive only on `ifetch`. The data load arrives only on `data`. `mmio` is idle. |

Together, the two programs cover local memory and the three sockets, every legal access size, a rejected load, one hart and two harts, every pin (`irq_timer`, `irq_ext`, `reset`, `nmi`), wait-for-interrupt, and atomics from two harts on the same bus. Run `cluster_tb` first. `prod_tb` checks the same connections while several of them are active together.

To run one program again without rebuilding:

```bash
./test/cluster_tb
./test/prod_tb
bash test/latency_stats.sh
```

### Step 5. Run the example platform

The example is the larger-system test. It puts the cluster inside a parent module with a bus, a RAM, and a peripheral, so it exercises all three sockets, every pin binding, and the instruction-delay settings together. Part 2 explains it line by line.

```bash
cd systemc
make example SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT
```

This builds `example/platform` and runs it. A pass prints every check as `[PASS]`, a timing summary, and:

```text
PLATFORM EXAMPLE PASSED
```

The program checks that the presets reached the cluster, that RAM, fast memory, and the peripheral each hold 42, and that the charged time matches the delay table. See the [appendix](#appendix-a-small-platform) for the full output and what each line means.

### Step 6. Optional: boot a Zephyr hello-world image

Skip this step for the basic test. It needs a Zephyr tree, a Python virtualenv with `west`, a RISC-V cross compiler, `dtc`, and `gperf`.

The image is upstream Zephyr `hello_world` for `qemu_riscv64`, with a 2 MiB RAM window that matches the cluster's fast memory in this test. It checks that the wrapper can boot that image. It is separate from product firmware.

| Variable | What to set it to | Where to get it |
|---|---|---|
| `ZEPHYR_BASE` | A git clone of Zephyr 4.3.0 that contains `samples/hello_world`. `build_hello.sh` runs `west init -l` in this tree, so the clone's `.git` directory has to be present. | [Zephyr 4.3.0](https://github.com/zephyrproject-rtos/zephyr/releases/tag/v4.3.0) |
| `ZEPHYR_VENV` | A Python virtualenv with an executable `bin/python` and `west` installed in that environment | [West install guide](https://docs.zephyrproject.org/latest/develop/west/install.html) |
| `ZEPHYR_TOOLS` | Directory that contains the executable files `dtc` and `gperf` | `dtc` and `gperf` from your OS packages |
| `CROSS_COMPILE` | Path prefix of a RISC-V ELF GCC, ending in `-`. `build_hello.sh` runs `${CROSS_COMPILE}gcc`, so the value includes the directory that contains the compiler. | [riscv-gnu-toolchain](https://github.com/riscv-collab/riscv-gnu-toolchain) |

Set those four variables, then build and run from the repository root:

```bash
export ZEPHYR_BASE=/path/to/zephyr-4.3.0
export ZEPHYR_VENV=/path/to/zephyr-venv
export ZEPHYR_TOOLS=/path/to/tools/bin
export CROSS_COMPILE=/path/to/riscv64-unknown-elf-
systemc/zephyr/build_hello.sh
cd systemc
make zephyr-test SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT
```

Set those four variables to your installation paths before running `systemc/zephyr/build_hello.sh` (or update the defaults at the top of `build_hello.sh`).

The test boots the same ELF twice, for one simulated second each time.

- `pin` uses a timer in the testbench and raises the `irq_timer` pin.
- `aclint` uses Whisper's built-in timer at address `0x02000000`.

Each run prints the Zephyr banner and ends with:

```text
ZEPHYR TEST PASSED
```

A pass is the banner plus at least 95 timer interrupts. If the image is somewhere else, set `ZEPHYR_ELF`. The default path is `zephyr/build/zephyr/zephyr.elf`.

## Part 2. Connect the wrapper to your system

Follow the steps below in your chip model. `example/platform.cpp` is the same sequence in one file, and its `sc_main` is numbered with the same steps. `test/cluster_tb.cpp` is the shortest test.

The example is a small system, `soc`, with the cluster inside it:

```text
soc
  cpu          whisper_sc::whisper_cluster   data, mmio, ifetch sockets and the pins
  bus          routes data and mmio accesses by address
  memory       RAM at 0x400000
  peripheral   one 32-bit register at 0x200000
```

In your own design, `soc` is your chip or subsystem module, and `bus`, `memory`, and `peripheral` are your interconnect and your models. The cluster is one more member. Three things differ from a testbench that has the cluster at the top level: the preset name carries the parent's path (step 2), the cluster is a member of your module (step 3), and the bindings go in your module's constructor (step 4).

### Step 1. Choose the memory map

Pick three address ranges before you write code:

- **Fast memory.** Code and data that stay inside the CPU module. An access here does not become a TLM transaction. Set `fast_mem_lo` and `fast_mem_hi`. The default is the first 1 MiB.
- **Devices.** The window that goes to the `mmio` socket. Set `mmio_lo` and `mmio_hi`. The default is `0x80000000`–`0x90000000`.
- **Everything else.** Main memory and any other target. Those accesses leave on the `data` socket.

An instruction fetch outside fast memory leaves on the `ifetch` socket. You can bind `ifetch` to the same RAM as `data`.

Also pick `reset_pc`, the address of the first instruction, and the ISA string. A program that uses control registers or `wfi` needs `zicsr` in that string, for example `rv64imafdc_zicsr_zifencei`.

### Step 2. Set the configuration

Configuration uses Accellera CCI. Register one global broker, then set values before the cluster is created. Each name is the cluster's full SystemC name, a dot, and the parameter.

- If the cluster is at the top level and named `"cpu"`, the reset address is `cpu.reset_pc`.
- If the cluster is named `"cpu"` inside a parent module named `"soc"`, the name is `soc.cpu.reset_pc`. Deeper nesting adds more parents: `chip.cluster0.cpu.reset_pc`. Use the name SystemC prints for the module (`cpu.name()`).

**A preset under a wrong name is ignored with no message.** The cluster then runs with the default for that setting. The setting can look fine by luck, because the defaults are a valid memory map. Read one value back after construction, as shown after the code below.

Set the values before the module exists. A value set later is rejected. A value you leave unset keeps the default in the Settings table. The broker has to stay alive until the simulation ends. The `new` below matches the Accellera CCI samples: the object stays allocated for the life of the process.

The code below is from `example/platform.cpp`, where the cluster is `soc.cpu`. In that file a small helper, `preset("reset_pc", value)`, adds the `soc.cpu.` prefix. The long form is shown here:

```cpp
#include "whisper_cluster.hpp"
#include <cci_configuration>

cci::cci_register_broker(new cci_utils::broker("global"));
auto broker = cci::cci_get_global_broker(cci::cci_originator("sc_main"));

// Memory map and ISA.
broker.set_preset_cci_value("soc.cpu.reset_pc",
    cci::cci_value(uint64_t{0x1000}));
broker.set_preset_cci_value("soc.cpu.isa",
    cci::cci_value(std::string("rv64imafdc_zicsr_zifencei")));
broker.set_preset_cci_value("soc.cpu.fast_mem_lo",
    cci::cci_value(uint64_t{0}));
broker.set_preset_cci_value("soc.cpu.fast_mem_hi",
    cci::cci_value(uint64_t{0x100000}));
broker.set_preset_cci_value("soc.cpu.mmio_lo",
    cci::cci_value(uint64_t{0x200000}));
broker.set_preset_cci_value("soc.cpu.mmio_hi",
    cci::cci_value(uint64_t{0x201000}));

// Instruction delay, in nanoseconds. A class left at 0 uses inst_latency_ns.
broker.set_preset_cci_value("soc.cpu.inst_latency_ns",
    cci::cci_value(uint64_t{1}));
broker.set_preset_cci_value("soc.cpu.latency_load_ns",
    cci::cci_value(uint64_t{3}));
broker.set_preset_cci_value("soc.cpu.latency_store_ns",
    cci::cci_value(uint64_t{2}));
broker.set_preset_cci_value("soc.cpu.latency_div_ns",
    cci::cci_value(uint64_t{10}));
```

The example sets all nine class delays, `latency_alu_ns` through `latency_atomic_ns`, from one table: `alu` 1, `load` 3, `store` 2, `mul` 3, `div` 10, `fp` 4, `branch` 1, `csr` 2, `atomic` 4. See [Instruction delay](#instruction-delay) for what each class covers.

`example/platform.cpp` uses these ranges. Keep fast memory and the device window apart. Fast memory is checked first, so an address inside both ranges stays in the CPU and never appears on `mmio`.

`test/cci_presets.hpp` does the same setup for the shipped tests. `register_global_broker()` creates the broker, and `preset("cpu", "reset_pc", value)` stores `cpu.reset_pc`. The first argument is the full instance name, so pass `"soc.cpu"` there for a nested cluster.

To check that the names were right, read a value back after step 3. Every setting is a public member of the cluster:

```cpp
if (cpu.mmio_lo.get_value() != 0x200000)
  throw std::runtime_error("presets did not reach the cluster; check the instance name");
```

### Step 3. Create the cluster

Create the cluster as a member of your parent module. Declare it so that it is constructed with the name used in the presets:

```cpp
struct soc : sc_core::sc_module
{
  whisper_sc::whisper_cluster cpu{"cpu"};     // full name: "soc.cpu"
  // ... bus, memory, peripheral, pin signals ...

  explicit soc(sc_core::sc_module_name name) : sc_core::sc_module(name)
  {
    // step 4: bindings go here
  }
};

soc system("soc");                            // after every preset is set
```

The full name is the parent's name, a dot, and `"cpu"`. It must match the prefix in the presets from step 2. For a cluster at the top level of `sc_main`, write `whisper_sc::whisper_cluster cpu("cpu");` and use `cpu.` as the prefix.

Construction reads the presets, builds 1 to 4 harts, and creates the interrupt pins. Read `cpu.irq_ext[i]` only after construction. Create `soc` in `sc_main` after the last preset, because a preset set after that is rejected.

`num_harts` must be 1, 2, 3, or 4. `fast_mem_hi` must be greater than `fast_mem_lo`. If you turn on the built-in timer, put its window outside fast memory.

### Step 4. Bind sockets and pins

Bind all three sockets. Bind `reset`. For each hart, bind one software pin, one timer pin, one external-interrupt pin, and one NMI pin. Do this once, in the constructor of the module that owns the cluster (the `soc` constructor in `example/platform.cpp`), or in `sc_main` when the cluster is at the top level. Elaboration fails with an unbound-port error when a socket or pin is left out.

```cpp
sc_core::sc_signal<bool> reset{"reset"};
sc_core::sc_vector<sc_core::sc_signal<bool>> msip{"msip", 1};
sc_core::sc_vector<sc_core::sc_signal<bool>> mtip{"mtip", 1};
sc_core::sc_vector<sc_core::sc_signal<bool>> meip{"meip", 1};
sc_core::sc_vector<sc_core::sc_signal<bool>> nmi{"nmi", 1};

reset.write(false);
msip[0].write(false);
mtip[0].write(false);
meip[0].write(false);
nmi[0].write(false);

cpu.data.bind(dram.tgt);      // main memory
cpu.mmio.bind(uart.tgt);      // devices in the mmio window
cpu.ifetch.bind(dram.tgt);    // instruction fetches; the same RAM is fine
cpu.reset.bind(reset);
cpu.irq_sw[0].bind(msip[0]);
cpu.irq_timer[0].bind(mtip[0]);
cpu.irq_ext[0].bind(meip[0]);
cpu.nmi[0].bind(nmi[0]);
```

The `soc` module in `example/platform.cpp` is this binding with a RAM, a peripheral, and a bus in front of those targets. The pin signals there are plain `sc_signal<bool>`. In a real chip, drive them from your reset controller and interrupt controller instead. To connect the targets directly, bind `data` and `ifetch` to the RAM and `mmio` to the peripheral.

For two harts, set `cpu.num_harts` to 2 and bind index 0 and index 1.

| Connection | Direction | What it does |
|---|---|---|
| `data` | CPU to your target | Loads and stores outside fast memory and outside the device window. |
| `mmio` | CPU to your target | Loads and stores from `mmio_lo` inclusive to `mmio_hi` exclusive. |
| `ifetch` | CPU to your target | Instruction fetches outside fast memory. |
| `reset` | Your signal to the CPU | High freezes every hart. The falling edge restarts each hart at `reset_pc`. Memory is left as it was. |
| `irq_sw[i]` | Your signal to hart `i` | Level for the machine software interrupt (MSIP). |
| `irq_timer[i]` | Your signal to hart `i` | Level for the machine timer interrupt (MTIP). The built-in timer takes over this pin when it is enabled. |
| `irq_ext[i]` | Your signal to hart `i` | Level for the machine external interrupt (MEIP). Drive this from your interrupt controller. |
| `nmi[i]` | Your signal to hart `i` | A rising edge sends one NMI. The hart jumps to `nmi_vec`, and `mcause` becomes `nmi_cause`. Holding the pin high does not send another NMI. |

The cluster has no interrupt controller, UART, or timer block. Your model supplies those. Two ways to get a timer interrupt:

- Leave `aclint_base` at 0. Your timer model drives `irq_timer`.
- Set `aclint_base` to the address your software expects. The Zephyr hello image uses `0x02000000`. Whisper's built-in timer then owns `mtime` and `mtimecmp`, advances `mtime` from SystemC time, and raises the timer interrupt. The registers are MSWI at offset 0, `mtimecmp` at offset `0x4000`, and `mtime` at offset `0xbff8`.

### Rules for your memory and devices

Return from `b_transport` without calling `wait()`. Whisper holds a lock across both halves of an atomic (`amo*`, `lr`, `sc`). A `wait()` during that lock stalls the simulation. Add bus delay by increasing the `delay` argument, then return.

A load with any TLM response other than `TLM_OK_RESPONSE` completes as the value 0. Whisper prints `Hart::memRead failed` and leaves `mcause` unchanged. The next instruction runs. A store with any other response stops the simulation inside Whisper. Use PMA or PMP when software needs a precise access fault. This wrapper opens the whole `mem_size` for access.

### Step 5. Load the program

Write the instructions into fast memory before `sc_start`. `debug_write` takes a byte address, a size of 1, 2, 4, or 8, and a little-endian value in the low bytes of a `uint64_t`. It returns false when the size is illegal or the write fails. A fast-memory address does not start a TLM transaction, so this call is safe from `sc_main` before the simulation starts.

```cpp
// addi x0, x0, 0  at the reset address chosen above
if (!cpu.debug_write(0x1000, 4, 0x00000013))
  throw std::runtime_error("failed to load instruction");
```

`debug_read` uses the same sizes and the same byte order. After `sc_start`, use it to read data the program stored in fast memory.

An address outside fast memory and outside the built-in timer window becomes a real `b_transport` on `data`, `mmio`, or `ifetch`. Call `debug_read` or `debug_write` for those addresses from a SystemC thread, after the simulation is running.

To run a program from your RAM, load that RAM in the testbench and set `reset_pc` to its first instruction. Fetches then come out on `ifetch`.

### Step 6. Run, then read the hart

```cpp
sc_core::sc_start(sc_core::sc_time(10, sc_core::SC_US));

uint64_t pc = cpu.pc(0);
bool parked = cpu.is_wfi(0);
uint64_t mcause = cpu.read_csr(0, 0x342);
uint64_t retired = cpu.retired_count(0);
```

Hart 0 is the first hart. `read_csr` takes the RISC-V register number: `mstatus` is `0x300`, `mepc` is `0x341`, `mcause` is `0x342`, `mip` is `0x344`, and `mhartid` is `0xf14`. These calls read state. They do not run an instruction.

Also available: `interrupt_count(hart)`, `mtime(hart)`, and `mtimecmp(hart)`. The last two follow the built-in timer when `aclint_base` is set.

Timing counters, for each hart:

```cpp
uint64_t charged = cpu.charged_ns(0);                                  // total core delay charged
uint64_t loads   = cpu.class_retired(0, whisper_sc::inst_class::load); // retired loads
```

`class_retired(hart, class)` counts retired instructions of one class. The classes are `alu`, `load`, `store`, `mul`, `div`, `fp`, `branch`, `csr`, and `atomic`. `charged_ns(hart)` is the sum, over all classes, of the count times the delay set for that class. It does not include delay a target adds in `b_transport`. `example/platform.cpp` prints both and checks that they agree.

`pc` and `retired_count` show that the hart ran. To see that a store reached your memory, read that memory after `sc_start`. `example/platform.cpp` checks the RAM and the peripheral that way.

To raise an interrupt from the testbench, write the pin and continue:

```cpp
meip[0].write(true);
sc_core::sc_start(sc_core::sc_time(10, sc_core::SC_US));
```

The hart sees the pin after it finishes its current group of instructions. The group size is `quantum_insts` in the Settings table. A hart waiting in `wfi` wakes when the pin changes.

### Step 7. Compile your platform

Your `sc_main` includes `systemc/whisper_cluster.hpp` and links the same libraries as `systemc/Makefile`. From the repository root:

```text
g++ -std=c++20 -DSC_CPLUSPLUS=201703L
    -I. -Isystemc -I$SYS_HOME/include -I$CCI_HOME/include -isystem $BOOST_ROOT/include
    systemc/whisper_hart.cpp systemc/whisper_cluster.cpp your_platform.cpp
    build-Linux/librvcore.a
    virtual_memory/libvirtual_memory.a
    pci/libpci.a
    third_party/softfloat/build/RISCV-GCC/softfloat.a
    -L$SYS_HOME/lib64 -L$CCI_HOME/lib64 -L$BOOST_ROOT/lib
    -Wl,--disable-new-dtags
    -Wl,-rpath,$SYS_HOME/lib64 -Wl,-rpath,$CCI_HOME/lib64 -Wl,-rpath,$BOOST_ROOT/lib
    -lsystemc -lcci -lboost_program_options -lpthread -ldl -lz -lm -lrt -lutil
```

If your compiler is not GCC 13 by default, use the GCC 13 `g++` here too (see Part 1, step 1). Run Part 1, step 2, before this link. That build produces the static libraries in the command. To keep the flags in one place, add your file to `systemc/Makefile` beside `example/platform`. From `systemc/`, `make example` builds and runs that program.

## Settings

Set these through CCI before you create the cluster, as in Part 2, step 2. Leave a row unset to keep its default.

| Preset | Type | Default | Meaning |
|---|---|---|---|
| `num_harts` | unsigned | 1 | Number of harts: 1, 2, 3, or 4. |
| `reset_pc` | uint64 | `0x1000` | Address of the first instruction after reset, and again when `reset` falls. |
| `nmi_vec` | uint64 | 0 | Address fetched when an NMI pin rises. |
| `nmi_cause` | uint64 | 0 | Value written to `mcause` for that NMI. |
| `mem_size` | uint64 | 4 GiB | Size of the address space Whisper is told about. |
| `fast_mem_lo`, `fast_mem_hi` | uint64 | `[0, 0x100000)` | Local memory. The start is included and the end is excluded. `hi` must be greater than `lo`. |
| `mmio_lo`, `mmio_hi` | uint64 | `[0x80000000, 0x90000000)` | Device window, sent to the `mmio` socket. When `lo` is greater than or equal to `hi`, there is no device window and those accesses go to `data`. |
| `isa` | string | `rv64imafdc` | Whisper ISA string. Add `_zicsr` when the program uses control registers or `wfi`. |
| `quantum_insts` | unsigned | 100 | Instructions one hart runs before it looks at the clock and the interrupt pins. The hart also looks early if the delays charged in that group reach `quantum_ns`. |
| `quantum_ns` | uint64 | 1000 | Global TLM quantum in nanoseconds. The wrapper writes this only when the quantum is still zero, so a value your platform already set is kept. |
| `inst_latency_ns` | uint64 | 1 | Nanoseconds charged for one retired instruction. Must be at least 1. |
| `latency_alu_ns` | uint64 | 0 | ALU and every instruction that is not in a class below. 0 uses `inst_latency_ns`. |
| `latency_load_ns` | uint64 | 0 | Loads, including floating-point and vector loads. 0 uses `inst_latency_ns`. |
| `latency_store_ns` | uint64 | 0 | Stores, including floating-point and vector stores. 0 uses `inst_latency_ns`. |
| `latency_mul_ns` | uint64 | 0 | Integer multiply. 0 uses `inst_latency_ns`. |
| `latency_div_ns` | uint64 | 0 | Integer divide and remainder. 0 uses `inst_latency_ns`. |
| `latency_fp_ns` | uint64 | 0 | Other floating-point arithmetic. 0 uses `inst_latency_ns`. |
| `latency_branch_ns` | uint64 | 0 | Branches, `jal`, and `jalr`. 0 uses `inst_latency_ns`. |
| `latency_csr_ns` | uint64 | 0 | CSR reads and writes. 0 uses `inst_latency_ns`. |
| `latency_atomic_ns` | uint64 | 0 | `amo`, `lr`, and `sc`. 0 uses `inst_latency_ns`. |
| `fetch_on_ifetch` | bool | true | Send instruction fetches outside fast memory to `ifetch`. Data still uses `data` or `mmio`. |
| `aclint_base` | uint64 | 0 | Base address of Whisper's built-in timer. 0 leaves the timer pin to your platform. The window must sit outside fast memory. |
| `aclint_size` | uint64 | `0x10000` | Size of that timer window. |
| `aclint_mtime_hz` | double | 10 MHz | How fast `mtime` advances relative to SystemC time. |

`quantum_ns` is how far a hart may run ahead of the rest of the SystemC model. Each retired instruction costs `inst_latency_ns`, or the class value when that value is not 0, plus any delay your target adds. The default is 1 ns per instruction. The default quantum, 1000 ns, is the balance used for firmware bring-up. A smaller quantum switches between the CPU and your devices more often. A larger one runs the CPU further before a pin interrupt is noticed.

## Instruction delay

Whisper runs each instruction, and the wrapper adds time afterwards. The time is not a pipeline. Two instructions that each take 3 ns take 6 ns here. A real core might overlap them. Cache hits, a missed branch, and two instructions waiting on the same hardware are not modeled. The settings are a knob for firmware and for rough timing.

Set `inst_latency_ns` for every instruction. Set a `latency_*_ns` value to override one class. Leave a class at 0 to keep the default. `inst_latency_ns` must be at least 1, so a hart always moves time forward and still lets the rest of the model run.

| Class | Which instructions |
|---|---|
| ALU | Add, shift, logic, fence, `ecall`, `wfi`, and anything not listed below. |
| Load | Integer, floating-point, and vector loads. |
| Store | Integer, floating-point, and vector stores. |
| Multiply | Integer multiply. |
| Divide | Integer divide and remainder. |
| Floating point | Other floating-point arithmetic, including floating-point multiply and divide. |
| Branch | Conditional branches, `jal`, and `jalr`. |
| CSR | Reads and writes of control registers. |
| Atomic | `amo`, `lr`, and `sc`. |

A load or store still keeps the delay the target adds in `b_transport`. Put the core's cost in the class setting and the memory's cost in the memory model. Using both for the same thing counts that access twice.

The hart runs a group of up to `quantum_insts` instructions, then pauses if the time it has added has reached `quantum_ns`. One instruction can run past the quantum by its own delay. A pin interrupt is noticed at that pause. A hart in `wfi` still wakes when the pin changes.

`test/latency_stats.sh` runs one fast-memory loop for one simulated millisecond at several of these settings and prints, for each setting, the charged time, the instructions retired, and a count per class. From `systemc/`:

```bash
make latency-test SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT
```

`make test` runs that script after `cluster_tb` and `prod_tb`.

## Add your own test

1. Copy `test/cluster_tb.cpp` to `test/<name>_tb.cpp`.
2. Change the presets, the program image, and the checks. Print a clear pass line. Return 0 on success and 1 on failure.
3. Add a link rule in `systemc/Makefile` beside `test/cluster_tb`. Link `whisper_hart.o`, `whisper_cluster.o`, and your object file with `$(LDFLAGS) $(LIBS)`.
4. From `systemc/`, run `make test/your_tb`, then `./test/your_tb`.

`test/prod_tb.cpp` shows several clusters in one `sc_main` when the simulation needs more than one CPU.

## Change the wrapper itself

Most platforms change only presets and bindings. Edit the C++ when the cluster needs a new setting or a new pin.

**A new setting.** In `whisper_cluster.hpp`, add an immutable `param<T>` beside the existing parameters, and a field on the private `values` struct. In `whisper_cluster.cpp`, copy the parameter inside `load_params()` and use `cfg_` where the constructor or the hart thread needs it. Set the preset `<instance>.<name>` before you construct the module. Put range checks in the constructor beside the checks for `num_harts` and fast memory.

**A new pin.** Add an `sc_in<bool>`, or an `sc_vector` of them, on the module. Size a per-hart vector in the constructor the same way `irq_ext` is sized. Sample it from an `SC_METHOD`. If the pin should wake a hart that is waiting in `wfi`, notify `wfi_event_[i]`. Add a check to `test/prod_tb.cpp` before a platform depends on the pin.

After either change, run `make test` from `systemc/` and confirm both pass lines from Part 1.

## Appendix: a small platform

`example/platform.cpp` is a complete `sc_main` for Part 2. It builds a module, `soc`, that holds one hart, a bus, a RAM, and a peripheral with one register. The program stores 42 in RAM, reads that word back, and stores it in the peripheral and in fast memory.

| Part 2 step | Where it is in `platform.cpp` |
|---|---|
| 1. Memory map and presets | `sc_main`, step 1: the memory-map presets and the loop over `latency_settings`. The `preset()` helper adds the `soc.cpu.` prefix. |
| 2. Settings | The same place. Latency values come from the `latency_settings` table. |
| 3. Create the cluster | The `soc` struct declares `whisper_cluster cpu{"cpu"}`. `sc_main` creates `soc system("soc")`. |
| 4. Bind sockets and pins | The body of the `soc` constructor. |
| 5. Load the program | `sc_main`, step 3: nine instructions written with `debug_write`. |
| 6. Run and read | `sc_main`, steps 4 and 5: `sc_start`, then `debug_read`, `retired_count`, `class_retired`, and `charged_ns`. |

| Range | What selects it | Where the access goes |
|---|---|---|
| `[0, 0x100000)` | `fast_mem_lo`, `fast_mem_hi` | Stays inside the CPU. The program starts at `reset_pc` `0x1000`. |
| `[0x200000, 0x201000)` | `mmio_lo`, `mmio_hi` | The `mmio` socket, then the peripheral. |
| `[0x400000, 0x410000)` | The bus. This window has no preset. | The `data` socket, then the RAM. |

The bus in that file is one example of an interconnect. A platform that already has a decoder binds `data` and `ifetch` to the RAM target and `mmio` to the peripheral.

Run it from `systemc/`, after Part 1 step 2 has produced `build-Linux/librvcore.a`. This is the same as Part 1, step 5. Use GCC 13 (Part 1, step 1) or pass it as `CXX`:

```bash
make example SYS_HOME=$SYS_HOME CCI_HOME=$CCI_HOME BOOST_ROOT=$BOOST_ROOT
```

That builds `example/platform` and runs it. To run the built program again without compiling:

```bash
./example/platform
```

The output ends like this. Your counts can differ slightly with the quantum settings:

```text
  [PASS] preset reached the cluster (mmio_lo)
  [PASS] RAM holds 42
  [PASS] load returned 42
  [PASS] peripheral holds 42
  hart 0 retired 9945 instructions
    alu: 4 x 1 ns
    load: 1 x 3 ns
    store: 3 x 2 ns
    branch: 9937 x 1 ns
  hart 0 charged 9950 ns
  [PASS] charged time matches the class delays
PLATFORM EXAMPLE PASSED
```

- The first check proves the presets reached the cluster. If you rename the cluster or its parent and forget the presets, this line fails with `got 0x80000000`, the default, and the charged-time check fails too.
- The next three checks prove the program ran and that each store went where the address map says: RAM through `data`, the peripheral through `mmio`, and fast memory without a transaction.
- `branch` is large because the program ends in `jal x0, 0`, a loop of one branch that runs until the 10 µs simulation ends. The charged time is the sum of count times delay: 4 + 3 + 6 + 9937 = 9950 ns.

The program returns 0 on success and 1 when a check fails. All checks run, even after a failure, so one run shows every problem.

## Appendix: install GCC, SystemC, CCI, and Boost

These tools come from the archives below. `bootstrap.sh` and the SystemC source trees are inside those archives. Pick any writable directories for `SYS_HOME`, `CCI_HOME`, and `BOOST_ROOT`. The examples use `$HOME/opt`. Build with GCC 13 or newer (`g++ --version`).

SystemC and CCI are C++17 libraries. The wrapper is compiled as C++20 and defines `SC_CPLUSPLUS=201703L` so it links with those C++17 libraries.

### GCC 13

`g++ --version` must report GCC 13 or newer before any build in this guide. On many Linux distributions, the `g++` on `PATH` is already GCC 13 after you install the vendor package.

Red Hat Enterprise Linux 8 is different. Its default compiler is GCC 8.5, which cannot build this tree. GCC 13 is a separate package, `gcc-toolset-13`. The path `/opt/rh/gcc-toolset-13/enable` is the same on every RHEL 8 machine where that package is installed.

```bash
sudo dnf install gcc-toolset-13
source /opt/rh/gcc-toolset-13/enable
g++ --version
```

The first line must say GCC 13. `source` applies to the current terminal. A new terminal has GCC 8.5 again, so run `source /opt/rh/gcc-toolset-13/enable` again before `make` and before the Boost, SystemC, and CCI builds below.

### SystemC 3.0.2

Download the 3.0.2 release from [github.com/accellera-official/systemc](https://github.com/accellera-official/systemc/releases/tag/3.0.2). The archive is `systemc-3.0.2.tar.gz`. Install the shared library into `lib64`:

```bash
mkdir -p "$HOME/src" "$HOME/opt"
cd "$HOME/src"
curl -L -o systemc-3.0.2.tar.gz \
  https://github.com/accellera-official/systemc/archive/refs/tags/3.0.2.tar.gz
tar xf systemc-3.0.2.tar.gz
cd systemc-3.0.2

export SYS_HOME="$HOME/opt/systemc-3.0.2"
cmake -G "Unix Makefiles" -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$SYS_HOME" \
  -DCMAKE_CXX_STANDARD=17 \
  -DCMAKE_INSTALL_LIBDIR=lib64 \
  -DENABLE_EXAMPLES=OFF \
  -DBUILD_SHARED_LIBS=ON
cmake --build build -j"$(nproc)"
cmake --install build
```

When this finishes, `$SYS_HOME/lib64/libsystemc.so` exists and points at `libsystemc.so.3.0.2`.

### CCI 1.0.2

Install SystemC first. Build CCI against that same SystemC. Download 1.0.2 from [github.com/accellera-official/cci](https://github.com/accellera-official/cci/releases/tag/v1.0.2):

```bash
cd "$HOME/src"
curl -L -o cci-1.0.2.tar.gz \
  https://github.com/accellera-official/cci/archive/refs/tags/v1.0.2.tar.gz
tar xf cci-1.0.2.tar.gz
cd cci-v1.0.2

export CCI_HOME="$HOME/opt/systemc-cci-1.0.2"
cmake -G "Unix Makefiles" -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$CCI_HOME" \
  -DCMAKE_CXX_STANDARD=17 \
  -DCMAKE_INSTALL_LIBDIR=lib64 \
  -DCMAKE_PREFIX_PATH="$SYS_HOME" \
  -DSYSTEMC_HOME="$SYS_HOME"
cmake --build build -j"$(nproc)"
cmake --install build
```

When this finishes, `$CCI_HOME/lib64/libcci.so` exists and points at `libcci.so.1.0.2`.

### Boost 1.84.0

Download the official source archive [boost_1_84_0.tar.gz](https://archives.boost.io/release/1.84.0/source/boost_1_84_0.tar.gz). The same release is tagged [boost-1.84.0](https://github.com/boostorg/boost/releases/tag/boost-1.84.0). Unpack it and run `bootstrap.sh` from inside that directory. The script is in the archive, not on `PATH`. This build needs only `program_options`, as both a static archive and a shared library:

```bash
cd "$HOME/src"
curl -L -o boost_1_84_0.tar.gz \
  https://archives.boost.io/release/1.84.0/source/boost_1_84_0.tar.gz
tar xf boost_1_84_0.tar.gz
cd boost_1_84_0

export BOOST_ROOT="$HOME/opt/boost-1.84.0"
./bootstrap.sh --with-libraries=program_options
./b2 -j"$(nproc)" cxxstd=20 link=static,shared runtime-link=shared \
  --prefix="$BOOST_ROOT" install
```

`./b2` is created by `bootstrap.sh` in the same directory. `BOOST_ROOT` is the install directory passed to `--prefix`. The source directory remains `boost_1_84_0`.

When this finishes, both of these files exist:

- `$BOOST_ROOT/lib/libboost_program_options.a`, linked by the repository root makefile
- `$BOOST_ROOT/lib/libboost_program_options.so.1.84.0`, loaded when the SystemC tests start
