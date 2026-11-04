# Whisper SystemC Cluster Wrapper: Design and Test Status

Location: `systemc/` in the Whisper tree.

| File | Role |
|---|---|
| `whisper_hart.hpp/.cpp` | Thin C++ wrapper around one `WdRiscv::Hart<uint64_t>`. No SystemC in this layer. |
| `whisper_cluster.hpp/.cpp` | The `sc_module`. Owns the Whisper `System`, the hart threads, the TLM sockets, the interrupt pins. |
| `test/cluster_tb.cpp` | Self-checking bench with a TLM RAM target and a hand-assembled RV64 program. |
| `test/prod_tb.cpp` | Production bench: access sizes, bus error, masked/taken IRQ, two harts, reset pin, NMI pin, two-hart atomics, misaligned accesses, ifetch routing. |
| `test/zephyr_tb.cpp` | Boots upstream Zephyr 4.3.0 hello_world for one simulated second, with the timer on the `irq_timer` pin or on Whisper's shipped ACLINT. |
| `zephyr/` | Overlay, Kconfig fragment and build script for the Zephyr image. |
| `README.md` | Dependencies, CCI parameters, and how to build and use the cluster. |
| `Makefile` | Builds the objects and benches against `librvcore.a`, SystemC 3.0.2, CCI 1.0.2, Boost 1.84. |

Shape of the solution: it follows `smc/cpu_cluster` in `tt-oca-harness-model` (one Whisper
`System`, one SystemC thread per hart, loosely timed TLM-2.0 with a quantum keeper, IRQ pins that
write MIP, WFI that parks the thread). It leaves out the SMC-specific register file, watchdog,
and AXI extension. Cluster configuration is CCI parameters; see `README.md`.

---

## 1. What was built

### 1.1 The module from the outside

```
                 +----------------------------------------------+
 reset      ---->|                                              |
 irq_sw[i]  ---->|   whisper_sc::whisper_cluster                |====> data   (TLM-2.0 initiator, 64-bit)
 irq_timer[i]--->|                                              |====> mmio   (TLM-2.0 initiator, 64-bit)
 irq_ext[i] ---->|   1..4 RV64 harts, local fast memory,        |====> ifetch (TLM-2.0 initiator, 64-bit,
 nmi[i]     ---->|   optional built-in ACLINT                   |              instruction fetches)
                 +----------------------------------------------+
```

Configuration is immutable CCI parameters, not a C++ struct. The parent registers a global broker and calls `set_preset_cci_value("<instance>.<name>", ...)` before constructing the cluster. Names, types, and defaults:

| Field | Default | Meaning |
|---|---|---|
| `num_harts` | 1 | 1 to 4 harts in one core. |
| `reset_pc` | `0x1000` | PC after reset. |
| `nmi_vec` | `0` | Address the hart jumps to on NMI (`Hart::defineNmiPc`). |
| `nmi_cause` | `0` | `mcause` value reported for an NMI from the `nmi` pin. |
| `mem_size` | 4 GiB | Size of the address space Whisper is told about. |
| `fast_mem_lo/hi` | `[0, 1 MiB)` | Served inside the module without a bus transaction. |
| `mmio_lo/hi` | `[0x8000_0000, 0x9000_0000)` | Routed to the `mmio` socket. Everything else not in fast memory goes to `data`. |
| `isa` | `rv64imafdc` | Whisper ISA string. Add `_zicsr` if the program touches CSRs. |
| `quantum_insts` | 100 | Instructions run per hart before the thread considers yielding. |
| `quantum_ns` | 1000 | Global TLM quantum, applied only if the parent did not set one already. |
| `fetch_on_ifetch` | `true` | Send instruction fetches that leave fast memory to `ifetch` instead of `data`/`mmio`. |
| `aclint_base` | `0` (off) | Base of Whisper's built-in ACLINT (MSWI at +0, MTIMECMP at +0x4000, MTIME at +0xbff8). |
| `aclint_size` | `0x10000` | Size of the ACLINT window. |
| `aclint_mtime_hz` | 10 MHz | Rate at which `mtime` follows SystemC time. |

Debug backdoor (safe before `sc_start`): `debug_read`, `debug_write`, `read_csr`, `pc`, `is_wfi`,
`interrupt_count`, `retired_count`, `mtime`, `mtimecmp`.

### 1.2 How Whisper is embedded

1. One `WdRiscv::System<uint64_t>` is constructed with `coreCount = 1`, `hartsPerCore = num_harts`.
2. The system's default memory (SparseMem) is disconnected by installing two callbacks with
   `defineReadMemoryCallback` / `defineWriteMemoryCallback`. From then on, every fetch, load,
   store, atomic, peek and poke that Whisper performs lands in `whisper_cluster::mem_read_cb`
   or `mem_write_cb`. This is the only memory path; there is no second copy of memory.
3. Each hart gets `configIsa`, `defineResetPc`, `autoIncrementTimer(false)` (SystemC owns time,
   not Whisper), and one PMA region covering the whole `mem_size` with `Default|Cacheable`
   attributes so all accesses are legal and go through the callback.
4. `Hart::reset()` rebuilds the PMA table from the PMACFG CSRs and clears the default to
   "no access". The wrapper therefore re-applies the open PMA region *after* every reset.
   This was found by test: without it the first instruction fetch faulted.

### 1.3 Execution model, one hart

```
hart_thread(i):
    hart.reset()
    loop forever:
        if reset_req[i]:                   # reset pin went high
            while reset.read(): wait(reset_event)
            hart.reset(); reset_req[i] = false
            continue
        if hart.is_wfi():
            qk.sync()                      # give the rest of the system its turn
            if ACLINT on and mtimecmp armed:
                wait(until mtimecmp, or wfi_event[i])   # whichever is first
                sync_mtime(i)              # mtime := SystemC time; Whisper sets MTIP if due
            else:
                wait(wfi_event[i])         # sleep until an IRQ/NMI/reset pin changes
            continue
        if ACLINT on: sync_mtime(i)        # mtime := SystemC time + local offset
        retired = hart.step(quantum_insts) # run up to N instructions, stop early on WFI
        qk.inc(retired ns)                 # 1 ns per retired instruction
        if qk.need_sync(): qk.sync()       # yield when the quantum is used up
```

---

## 2. Why a quantum, and why these numbers

### 2.1 The problem a quantum solves

An ISS is fastest when it runs a long burst of instructions without stopping. SystemC is only
correct when every process gets its turn at the right simulated time. Those two goals pull in
opposite directions. The TLM-2.0 "loosely timed" style resolves this with a **quantum**: each
initiator is allowed to run ahead of the global SystemC clock by at most one quantum before it
must hand control back.

Plainly: the hart runs for a while on its own private clock (`qk.get_local_time()`), and only
when that private clock is a full quantum ahead of SystemC's clock does the thread call
`qk.sync()`, which is `wait(local_time)`. During that `wait` every other process in the system
runs and SystemC's clock catches up.

### 2.2 What the wrapper counts as time

Each retired instruction costs 1 ns of local time. This is the same crude rule
`smc_cpu_cluster` uses. It is not a performance model. It is a monotone clock that lets
peripherals with real timing (timers, UART baud, DMA latency) see the CPU make progress.

A bus access adds whatever delay the target returns from `b_transport`. The target's delay is
added to the hart's local time, so a slow peripheral really does slow the hart down.

### 2.3 The two knobs

- **`quantum_ns`** (global, default 1000 ns). This is the TLM global quantum. It bounds how far
  any hart drifts ahead of the system. With 1 ns per instruction it means "at most about 1000
  instructions of drift". The wrapper sets the global quantum only if nobody else has, so a parent
  platform that already chose a quantum wins.
- **`quantum_insts`** (per hart, default 100). This is how many instructions `step()` runs
  between checks of `need_sync()`. It must be no larger than `quantum_ns / 1 ns`, otherwise a
  hart could overshoot the global quantum by a full batch. The default (100 instructions against
  a 1000 ns quantum) checks ten times per quantum.

### 2.4 Trade-off in one table

| Quantum | Speed | Interrupt latency as seen by software | Cross-hart ordering accuracy |
|---|---|---|---|
| Small (10–100 ns) | Slow: many context switches | Near cycle-faithful | Good |
| Default (1000 ns) | Good | Up to ~1000 instructions late for pin-driven IRQs while running | Acceptable for firmware bring-up |
| Large (10 µs+) | Fast | Software sees interrupts in bursts | Harts can race far apart |

The default is the one the OCA harness ships with, which is the main reason it was kept: a
platform assembled from both pieces behaves consistently.

Note on interrupt latency: an IRQ pin change is processed by an `SC_METHOD` immediately when
SystemC sees it, and it writes MIP right away. But the hart thread will only *observe* the new
MIP when it gets control back, i.e. after its current burst of up to `quantum_insts`
instructions or at its next `qk.sync()`. A hart parked in WFI is woken in the same delta cycle,
so WFI-based firmware sees essentially zero latency.

---

## 3. How SystemC threads and the C++ hart loop yield control

### 3.1 Two kinds of "thread" and why they do not fight

- **SystemC threads** (`sc_spawn` with default options) are coroutines. Only one runs at a time.
  A SystemC thread gives up the CPU only when it calls `wait()`. Nothing preempts it.
- **The C++ hart loop** (`whisper_hart::step`) is ordinary code running *inside* that coroutine.
  Whisper's `singleStep()` is synchronous: it returns after one instruction. It has no idea
  SystemC exists.

So there is exactly one OS thread, one SystemC coroutine per hart, and Whisper code simply runs
in whichever coroutine called it. There is no locking and no data race by construction.

### 3.2 Where control actually leaves the hart

There are exactly three places where a hart coroutine yields:

1. **End of a batch when the quantum is used up**: `hart_thread` calls `qk.sync()` after
   `step(quantum_insts)` if `need_sync()` is true. Bus latency returned by `b_transport` is
   added to the hart's local time inside `tlm_access` but is only *paid* here, at the batch end.
2. **WFI**: when the retired instruction is `wfi`, `step` marks the hart parked, the batch stops
   early, and `hart_thread` does `qk.sync()` then `wait(wfi_event[i])` (or a timed wait until
   `mtimecmp` when the built-in ACLINT is on). The coroutine now consumes no host CPU until an
   interrupt pin, NMI, reset, or the timer deadline wakes it.
3. **Reset hold**: while the `reset` pin is high the thread sleeps on `reset_event_`.

The wrapper deliberately does **not** yield inside a memory callback any more. An earlier
version called `qk.sync()` inside `tlm_access` when a bus delay overran the quantum. That
deadlocked the two-hart atomics test: Whisper serialises AMO, LR, SC and `pokeMemory` with
`Memory::amoMutex_`, a `std::shared_mutex` that is held across the load *and* store callbacks of
one atomic. SystemC 2.3.3 here runs coroutines on pthreads, so when hart 0 yielded inside the
AMO's store callback with the mutex held, hart 1's AMO blocked on the pthread lock and the
kernel never got control back. The same constraint applies to the platform: **a target bound to
this cluster must not call `wait()` inside `b_transport`** (or must guarantee no other hart
will execute an atomic while it does). `prod_tb` exercises exactly this with two harts hammering
one TLM counter.

Everything else (interrupt pokes, NMI edges, reset requests) is done by `SC_METHOD`s, which
cannot `wait()` and run to completion in one shot.

### 3.3 WFI without touching Whisper's core

Whisper's `execWfi` has a default timeout of 1: it retires immediately and the PC moves past the
WFI. The wrapper does not patch this. It simply looks at `DecodedInst::instId()` after the step;
if it was `wfi` and the instruction did not trap, the hart is parked. When woken, the hart
resumes at the instruction after WFI, which is exactly the architectural behavior. If the
interrupt is enabled, Whisper takes the trap on the very next `singleStep`, and the instruction
after WFI never runs. The bench checks that.

Two refinements found by test:

- WFI completes immediately if an enabled interrupt is already pending, even with
  `mstatus.MIE = 0` (the architectural "WFI is a hint" rule). `step` therefore parks only when
  `mip & mie == 0` and no NMI is pending. Without this the hart would park with the only wake-up
  source already asserted.
- Whisper's NMI request is a *level*: `setPendingNmi` stays pending until the requester clears
  it, and the hart re-enters the handler on every instruction. The wrapper is edge triggered, so
  `step` clears the request (`clearPendingNmi`) as soon as it observes the NMI was delivered.

A parked hart is woken when the aggregated MIP becomes non-zero, an NMI edge arrives, the reset
pin rises, or (ACLINT on) `mtime` reaches `mtimecmp`. A pin going from high to low while parked
does not wake it.

### 3.4 Multiple harts

Each hart has its own coroutine, its own quantum keeper, and its own `wfi_event`. They interleave
at `qk.sync()` points in the order SystemC chooses, which is deterministic for a given build. A
single `current_hart_` index tells `tlm_access` which hart's quantum keeper to use; it is written
right before `step()` and is correct because only one coroutine runs at a time.

---

## 4. Handshaking between Whisper, the wrapper and the rest of the system

### 4.1 Memory and MMIO (Whisper → wrapper → bus)

```mermaid
sequenceDiagram
    participant W as Whisper Hart (singleStep)
    participant C as whisper_cluster (callback)
    participant B as TLM target on data/mmio socket
    W->>C: mem_read_cb(addr,size) / mem_write_cb(addr,size,data)
    alt addr fully inside fast memory or the ACLINT window
        C-->>W: served from mem_buf_ / aclint_buf_ (no bus, no time)
    else addr straddles a local/TLM boundary
        C->>C: split into single bytes, each routed on its own
    else
        C->>C: pick_socket(addr, is_fetch): fetch ? ifetch : mmio window ? mmio : data
        C->>B: b_transport(payload, delay = local time)
        B-->>C: payload.response, delay += target latency
        C->>C: qk.set(delay)   (no wait here; paid at the end of the batch)
        C-->>W: true + data on TLM_OK_RESPONSE, false otherwise
    end
```

- A `false` return does **not** become an access fault. Whisper's normal load path
  (`Hart::memRead`) logs `Hart::memRead failed` and completes the load as zero. A failed store
  hits an assertion inside Whisper. A target that wants a precise access fault has to be
  unreachable through PMA or PMP, not through a TLM error response. `test/prod_tb.cpp` checks
  the load-returns-zero behavior.
- **Fetch vs. data.** Whisper has one read callback for both (`Memory::readInst` and
  `Memory::read` call the same `readCallback_`). The wrapper tells them apart without touching
  Whisper's core: `whisper_hart::step` records the PC before `singleStep`, and a read of at
  most 4 bytes inside `[pc, pc+4)` issued during that step is the fetch of that instruction. With
  `fetch_on_ifetch` (default on) those reads go out on `ifetch`; everything else goes to
  `mmio`/`data`. Limitation: a load whose address falls inside the 4 bytes of the executing
  instruction is misclassified as a fetch. Code in fast memory never hits the bus either way.
  `prod_tb` checks that code executed out of TLM RAM arrives on socket id 2 only and that the
  one data load arrives on socket id 0 only.
- **Misaligned accesses** are allowed (`enableMisalignedData(true)`, PMA `MisalOk`). Whisper
  issues them as one callback of the requested size; the TLM target sees one transaction at the
  odd address. An access that straddles the fast-memory/TLM edge (or the ACLINT window) is split
  into bytes by the wrapper so the local half and the bus half each land in the right place.
  `prod_tb` checks an 8-byte store/load at `0x200003`, a 4-byte load at `0x200005`, and a 4-byte
  store/load at `fast_mem_hi - 2`.
- Byte lanes: sizes 1, 2, 4, 8 are packed little-endian into the payload buffer. Larger
  accesses (vector, cache-line) are rejected with `false`.

### 4.2 Interrupts (system → wrapper → Whisper)

```mermaid
sequenceDiagram
    participant P as Peripheral / testbench
    participant A as irq_aggregator[i] (SC_METHOD)
    participant H as whisper_hart
    participant T as hart_thread[i]
    P->>A: irq_sw/irq_timer/irq_ext pin changes
    A->>A: mip = MSIP<<3 | MTIP<<7 | MEIP<<11 from current pin levels
    A->>H: poke_mip(mask, mip)  → Hart::externalPokeCsr(MIP) replacing only the pin-owned bits
    alt hart was parked in WFI and mip != 0
        A->>T: wfi_event[i].notify(SC_ZERO_TIME)
        T->>H: step(...)  → Whisper takes the trap if MIE/xIE allow
    end
```

- The pins are **levels**, matching the harness (MSIP/MTIP/MEIP as inputs). By default the
  wrapper does not model a CLINT or PLIC; the parent platform provides them and drives the pins.
  When the built-in ACLINT is enabled (§4.5) MTIP belongs to it and `irq_timer` is ignored; the
  poke mask then covers MSIP and MEIP only, so an external pin change cannot clobber the MTIP
  that the ACLINT set.
- `externalPokeCsr` sets a one-instruction flag (`mipPoked_`) inside Whisper so its own timer
  bookkeeping does not immediately rewrite MIP. After that instruction Whisper owns MIP again.
  With `autoIncrementTimer(false)` and no alarm programmed, Whisper's internal timer logic has
  no reason to set or clear MSIP/MTIP/MEIP, so the poked level persists. This was checked with a
  probe: a hart busy-looping with `mstatus.MIE = 0` for 5 µs (thousands of instructions) with all
  three pins high still read `MIP = 0x888`; dropping the pins read back `MIP = 0`.
- Whether the interrupt is actually *taken* is entirely Whisper's decision based on
  `mstatus.MIE`, `mie`, delegation and privilege. The wrapper never forces a trap.

### 4.3 NMI

`nmi[i]` is edge-sensitive. On a 0→1 transition the wrapper calls
`Hart::setPendingNmi(nmi_cause)` and wakes the hart if parked. Whisper takes the NMI on the next
step: without `Smrnmi` in the ISA it saves the PC in `mepc`, writes `nmi_cause` to `mcause`, and
jumps to `nmi_vec` (`Hart::defineNmiPc`); `mret` returns. The wrapper clears the pending request
once it sees the NMI delivered (interrupt count moved), so a held-high pin fires exactly once and
a second rising edge fires again. `prod_tb` checks: edge taken, `mcause == nmi_cause`, handler
returned, held level does not retrigger, second edge taken, NMI wakes a hart parked in WFI.

### 4.4 Reset

`reset` is an active-high cluster-wide `sc_in<bool>`; it must be bound. An `SC_METHOD` on the
pin sets a per-hart request, clears the WFI park and notifies the hart threads. Each
`hart_thread` sees the request at its next loop iteration (i.e. after it finishes the batch it is
in, at most `quantum_insts` instructions later), sleeps while the pin is high, then calls
`Hart::reset(false)`, re-opens the PMA, drops any pending NMI and restarts at `reset_pc`. Memory
(fast and TLM) is untouched by design: reset is for the cores, the platform resets its own
memories. `prod_tb` checks that a counter stops while the pin is high, boot count goes 1 → 2 → 3
across two pulses, the hart resumes, `mstatus.MIE` is clear after reset, and that a hart parked
in WFI is reset too.

### 4.5 Time and the built-in ACLINT

Default (`aclint_base == 0`): Whisper's own `time_` counter is never advanced
(`autoIncrementTimer(false)`). Simulated time lives only in SystemC and the quantum keepers.
`mtime`/`mtimecmp`, if software needs them, come from a memory-mapped timer in the parent
platform, which raises `irq_timer`. This is the harness arrangement.

With `aclint_base` set, Whisper's shipped ACLINT (`Hart::configAclint`) serves the window. It is
a real device inside Whisper: `isDeviceAddr` intercepts the accesses before they reach the memory
callback, `mtimecmp` writes set the hart's alarm, `mtime` reads return `time_`, MSIP writes set
MSIP. The wrapper's part is to make `time_` mean SystemC time:

- `setAclintAdjustTimeCompare(0)`: Whisper's default adds 10 000 to every `mtimecmp` write
  because its stand-alone timer counts instructions. Here `mtime` is wall time, so no fudge.
- Before every batch `sync_mtime` pokes `mtime = (sc_time_stamp + local offset) × aclint_mtime_hz`
  through `pokeMemory`, which goes down Whisper's `deviceWrite` path and re-evaluates MTIP
  (`processTimerInterrupt`). Whisper also writes the value through to the memory callback, so the
  wrapper keeps a small `aclint_buf_` so that write has somewhere to go.
- A hart parked in WFI with an alarm armed does a timed `wait(until mtimecmp, wfi_event)`, then
  re-syncs `mtime` so Whisper raises MTIP and the hart leaves WFI. That is why one simulated
  second of an idle Zephyr costs almost no host time.
- When the guest writes `mtimecmp` in its ISR, Whisper clears MTIP in the same instruction. On
  the pin path the level only drops after the bench's timer model reacts, which is a delta cycle
  later; the Zephyr bench forces that delta from inside `b_transport`. The ACLINT path has no
  such race.

### 4.6 Can Zephyr use Whisper's shipped APLIC and ACLINT?

- **ACLINT: yes.** Zephyr's `riscv,machine-timer` driver (`CONFIG_RISCV_MACHINE_TIMER`) only
  needs `mtime`/`mtimecmp` at the `sifive,clint0` addresses in its device tree (`0x0200bff8` /
  `0x02004000` for `qemu_riscv64`). `zephyr_tb ... aclint` runs the unmodified hello image on
  Whisper's ACLINT at `0x02000000`, 100 ticks/s for one simulated second, with the bench's own
  timer model provably idle (`armed == 0`). MSWI (IPIs) would work the same way for SMP.
- **APLIC: no, not with Zephyr 4.3.0.** Whisper ships an APLIC/IMSIC model
  (`System::configAplic`), but Zephyr's only RISC-V external interrupt controller driver is
  `intc_plic.c` for the SiFive PLIC (`sifive,plic-1.0.0`), and Whisper does not ship a PLIC.
  The hello image probes the PLIC at `0x0c000000`, reads zeros from the bench, and goes on;
  nothing in that image needs external interrupts. A product platform that wants `irq_ext` from
  a UART or similar has to provide a PLIC model on the `mmio` socket and drive the pin.
- **UART: no.** Whisper's `Uart8250`/`Uartsf` write to a host pty or socket, not to a TLM
  socket, so they cannot stand in for a platform UART in a SystemC model. The bench UART stays.

---

## 5. Build and toolchain facts that matter

- Whisper's library (`build-Linux/librvcore.a`) must be built with `MEM_CALLBACKS=1` and C++20.
  This is the default in `GNUmakefile`.
- The host compiler must be GCC 13 (`source /opt/rh/gcc-toolset-13/enable`). The system GCC 8.5
  does not compile Whisper.
- System Boost 1.66 does not compile as C++20. Boost 1.84 was built into `/tmp/boost-1.84.0`.
  Do not set `BOOST_ROOT=/usr`: the makefile adds `-isystem /usr`, which hides `math.h`.
- SystemC is 3.0.2, installed at `/home/pdroy/local/systemc-3.0.2` and built as C++17. CCI is
  1.0.2, installed at `/home/pdroy/local/systemc-cci-1.0.2` and linked to that SystemC. The
  wrapper compiles as C++20 and sets `SC_CPLUSPLUS=201703L` so the SystemC ABI tag matches
  those C++17 libraries. See `README.md` for the install and the parameter list.
- `-lutil` is needed because Whisper's UART model references `openpty`.

Build and run:

```
source /opt/rh/gcc-toolset-13/enable
cd systemc && make test BOOST_ROOT=/tmp/boost-1.84.0
# Zephyr hello is separate; it needs the ELF from systemc/zephyr/build_hello.sh.
# zephyr-test runs the image twice: timer on the irq_timer pin, then on Whisper's ACLINT.
cd systemc && make zephyr-test BOOST_ROOT=/tmp/boost-1.84.0
```

---

## 6. What was tested

### 6.1 The bench (`test/cluster_tb.cpp`)

Setup: one hart, reset PC `0x1000`, fast memory `[0, 1 MiB)`, MMIO window
`[0x20_0000, 0x30_0000)`, ISA `rv64imafdc_zicsr_zifencei`, default quantum (100 instructions,
1000 ns). The `data`, `mmio` and `ifetch` sockets are all bound to one TLM RAM target that
records which socket id and address it last saw and adds 1 ns of delay. The RAM is preloaded with
`11 22 33 44` at `0x40_0000`. All IRQ and NMI pins start low.

Program (hand-assembled, loaded through `debug_write`):

| Step | Instructions | Exercises |
|---|---|---|
| 1 | `addi a0,x0,42; lui a1,0x2; sw a0,0(a1)` | Fetch through the callback, store to fast memory |
| 2 | `lui a2,0x400; lw a3,0(a2); lui a4,0x2; sw a3,4(a4)` | Load over the `data` socket, store result locally |
| 3 | `lui a5,0x200; sw a0,0(a5)` | Store routed to the `mmio` socket |
| 4 | `csrw mtvec,0x1800; csrw mie,MTIE; csrw mstatus,MIE` | CSR access, interrupt enable |
| 5 | `wfi; addi a0,x0,7; sw a0,8(a1); j .` | Park, and a store that must *not* run |
| Handler @`0x1800` | `addi a0,x0,0x99; lui a1,0x2; sw a0,0x10(a1); j .` | Trap entry via mtvec |

Checks and results (`ALL TESTS PASSED`):

| Check | Expect | Verifies |
|---|---|---|
| fast-mem store 42 | `[0x2000] == 42` | Reset, PMA re-open, fetch, fast-memory write |
| data-socket load | `[0x2004] == 0x44332211` | Read over TLM, little-endian packing, response handling |
| parked in WFI | `is_wfi(0)` true after 20 µs | WFI detection, thread parks, no busy loop |
| no store before wake | `[0x2008] == 0` | Instruction after WFI did not run while parked |
| mmio-socket store 42 | RAM bytes at `0x200000` | Routing by address window |
| last transaction on mmio socket | socket id 1 | `pick_socket` picks `mmio`, not `data` |
| last mmio address | `0x200000` | Address passes through unchanged |
| timer interrupt handler | `[0x2010] == 0x99` | Pin → MIP poke → wake → Whisper takes the trap → mtvec |
| no fall-through store after interrupt | `[0x2008] == 0` | Trap was taken before the instruction after WFI |
| left WFI | `is_wfi(0)` false | Park flag cleared on wake |

### 6.2 Defects found and fixed by the bench

- PMA cleared by `Hart::reset()` (fetch faulted at the first instruction).
- RV64 `lui` sign-extends bit 31, so test addresses at or above 2 GiB became negative and
  faulted. Addresses moved below 2 GiB.
- WFI/CSR instructions need `zicsr` in the ISA string.
- An earlier version of the bench wrote `irq_timer`, called `sc_start(SC_ZERO_TIME)`, and read
  MIP.MTIP as 0. That was a bench bug, not a wrapper bug: a signal written from `sc_main` is
  updated in the first delta cycle and the `SC_METHOD` sensitive to it runs in the *second*, so a
  zero-time `sc_start` never reached the aggregator. The bench now advances time and checks the
  architecturally meaningful outcome (the handler ran). A separate probe confirmed the poked
  level does persist while interrupts are masked (see §4.2).
- **Deadlock on two-hart atomics.** Yielding inside a memory callback while Whisper held
  `Memory::amoMutex_` across an AMO let the other hart block on the pthread mutex (§3.2). Fixed
  by paying bus delay at the batch end instead of inside the callback.
- **NMI re-entered on every instruction.** Whisper's NMI request is a level; the wrapper now
  clears it after delivery (§3.3). Before the fix the hart sat at `nmi_vec` with
  `mepc == nmi_vec`.
- **WFI with an interrupt already pending.** The wrapper parked the hart even though
  `mip & mie != 0`; now it does not (§3.3).
- **Signal with two writers.** The Zephyr bench's timer model wrote `irq_timer` both from its
  own thread and from `b_transport` (hart-thread context); SystemC raised E115 once the run was
  long enough to hit both. Bench fix: `SC_MANY_WRITERS`.

### 6.3 Production bench (`test/prod_tb.cpp`)

`make test` runs this after `cluster_tb`. Result: `PRODUCTION TESTS PASSED`.

| Check | What it proves |
|---|---|
| byte, half, word, and double load | Sizes 1, 2, 4, and 8 cross the TLM socket and come back little-endian |
| bus error load returns 0 | `TLM_ADDRESS_ERROR_RESPONSE` becomes a completed load of 0, and the next instruction runs. Whisper prints `Hart::memRead failed`. It does not set `mcause` |
| MEIP visible while masked | `irq_ext` is raised with `mstatus.MIE` clear; the hart reads MIP bit 11 as 1 |
| external interrupt taken | After `mie.MEIE` and `mstatus.MIE` are set, the handler runs |
| hart 0 and hart 1 signatures | Two harts in one cluster both retire, each writing `0x55` at `0x3000 + 4*mhartid` |
| misaligned sd/ld on TLM, lw inside the double, TLM bytes | 8-byte store/load at `0x200003` and 4-byte load at `0x200005` round-trip through the `mmio` socket; the target holds the bytes at the odd addresses |
| straddling sw/lw, fast half, TLM half | A 4-byte access at `fast_mem_hi - 2` puts two bytes in fast memory and two in the TLM target, and reads back whole |
| TLM code executed, fetches on ifetch, ifetch addresses in range | Code at `0x500000` runs; every transaction on socket id 2 is inside the code block |
| data socket saw only the data load, mmio idle | The one data load (`0x700000`) is the only transaction on socket id 0; nothing on id 1 |
| hart 0/1 finished, amoadd.w counter, lr.w/sc.w counter | Two harts each add 1000 with `amoadd.w` and 1000 with `lr.w`/`sc.w` to counters in TLM RAM; both end at exactly 2000 |
| booted once, counter running, held while high, still one boot | Reset pin high stops the hart (counter frozen for 20 µs) without re-running the boot code |
| re-booted on release, counter resumed, mstatus cleared | Falling edge restarts at `reset_pc`; boot count 1 → 2; `mstatus.MIE` reads 0 |
| parked in WFI, reset while in WFI re-boots, back in WFI | A second pulse resets a hart that is parked; boot count → 3 |
| no NMI before edge, NMI taken, mcause seen, handler returned | Rising `nmi` runs the handler at `nmi_vec = 0x1c00` once with `mcause = nmi_cause`; `mret` returns |
| held level does not retrigger, second edge taken | Edge semantics on the pin |
| NMI wakes WFI | Rising `nmi` wakes a parked hart and runs the handler |

The seven clusters in this bench (1-hart main, 2-hart signature, reset, NMI, 2-hart atomics,
misaligned, ifetch) elaborate together and run concurrently in one `sc_main`.

### 6.4 Zephyr hello (`test/zephyr_tb.cpp`)

This is our own Zephyr test. It does not run `sw/zephyr-smc`. That tree's `hello` and `poke`
apps boot on `smc-vp` and need the SMC UART, CLINT, PLIC, and the register blocks in
`smc_common.h`. This cluster does not implement that platform.

What it runs instead is upstream Zephyr 4.3.0 `samples/hello_world` for the `qemu_riscv64`
board, with two local changes in `systemc/zephyr/`:

- `ram.overlay` shrinks SRAM to 2 MiB at `0x80000000`, which is the cluster fast-memory window.
- `hello.conf` turns PMP off and turns tickless idle off, so the machine timer fires a periodic
  tick instead of programming `mtimecmp` far in the future.

The testbench is the rest of the QEMU virt platform the board expects: an ns16550 at
`0x10000000` (polling, THR write is the console) and, in `pin` mode, `mtime` at `0x0200bff8`
and `mtimecmp` at `0x02004000` advancing at 10 MHz from SystemC time with `irq_timer` raised
while `mtime >= mtimecmp`. In `aclint` mode the cluster is configured with
`aclint_base = 0x02000000` and the same addresses are served by Whisper's ACLINT (§4.5); the
bench's timer model must stay untouched for the test to pass. Unknown MMIO reads as zero, which
is enough for the PLIC probe during boot.

Build (Zephyr tree, Python 3.12 venv, `dtc`, and `gperf` are not in this repo):

```
systemc/zephyr/build_hello.sh
make -C systemc zephyr-test BOOST_ROOT=/tmp/boost-1.84.0
```

The GCC 8.1 RISC-V toolchain on this machine rejects `-march=rv64imac_zicsr_zifencei`. The
script drops those two march suffixes. CSR and `fence.i` are already in that compiler's base
ISA. The image is still Zephyr's own `rv64imac` kernel.

Observed result, both modes (`ZEPHYR TEST PASSED`), one simulated second each:

```
*** Booting Zephyr OS build v4.3.0 ***
Hello World! qemu_riscv64/qemu_virt_riscv64
  interrupts taken by the hart: 99  retired 43827          (pin)
  interrupts taken by the hart: 99  retired 43827          (aclint)
  ACLINT mtime 0x970fe3  mtimecmp 0x989680                 (aclint)
```

99 ticks is the 100 Hz tick for one second minus the first 10 ms of boot. The hart ends in
`arch_cpu_idle` (`wfi`) with `mcause = 0x8000000000000007` (machine timer interrupt), not a
fault, and the two timer paths retire the identical instruction count, so the ACLINT path is
behaviourally indistinguishable from the platform-timer path to the guest. Host time for the
whole run is about 0.1 s because an idle hart costs nothing. The pass criterion is the banner
plus at least 95 interrupts (and, in `aclint` mode, the bench timer model never written).

### 6.5 What has *not* been tested

- `irq_sw` taken as a trap (`irq_ext`, `irq_timer`, ACLINT MTIP and `nmi` have been taken).
- Pin de-assertion after the handler on `irq_ext` (the Zephyr `pin` run does exercise
  `irq_timer` dropping after each ISR).
- A parent that set the global quantum first.
- `lr`/`sc` *contention* (a store from the other hart between `lr` and `sc`). The two-hart
  test proves correctness of the result, but with 50-instruction batches the window is rarely
  hit; a directed reservation-breaking test is still missing. Fence semantics over the bus.
- Supervisor or user mode, virtual memory, and PMP (the Zephyr image disables PMP).
- A long run (10^8 instructions) for speed or host-memory growth. The Zephyr second is mostly
  idle.
- ACLINT MSWI (IPI) and a multi-hart Zephyr (SMP) image.
- The SMC Zephyr apps (`hello` on UART0 at `0xC0006100`, `mmio_poke` of I2C/I3C/DMA/WDT/…).
- Build on the harness SystemC 3.0.2 and CCI toolchain, or in CI.

---

## 7. Is this ready to release as a product?

As a **cluster wrapper**, the functional gate is now met: every item that was listed as a
blocker in the previous revision (reset pin, NMI, atomics, misaligned accesses, fetch socket,
one-second Zephyr soak) has an implementation and a passing directed test, and the bench
exposed and fixed three real wrapper defects on the way (AMO-lock deadlock, NMI level/edge,
WFI with a pending interrupt). What remains is integration work, not missing function.

### 7.1 Done since the previous revision

| Item | Where | Test |
|---|---|---|
| Reset pin | `reset` port, `reset_method`, `hart_thread` | `prod_tb` reset section (10 checks) |
| NMI | `nmi_vec`, `nmi_cause`, `inject_nmi`, delivery-based clear | `prod_tb` NMI section (8 checks) |
| Atomics from several harts | no yield inside callbacks | `prod_tb` 2-hart `amoadd.w` + `lr.w/sc.w`, exact counts |
| Misaligned accesses | `enableMisalignedData`, byte-split at local/TLM edges | `prod_tb` misaligned section (7 checks) |
| ifetch socket | PC-window fetch classification, `fetch_on_ifetch` | `prod_tb` ifetch section (7 checks) |
| Soak | one simulated second of Zephyr, two timer paths | `zephyr_tb pin` and `zephyr_tb aclint`, 99 ticks each |
| Shipped ACLINT for Zephyr | `aclint_*` config, `sync_mtime`, timed WFI wait | `zephyr_tb aclint` |

### 7.2 Still required before release

1. **CI.** The tree builds against SystemC 3.0.2 and CCI 1.0.2 locally. `make test` and
   `make zephyr-test` are not in any pipeline, and the harness CCI toolchain (if it differs
   from `/home/pdroy/local`) has not been used.
2. **Integration rule for targets.** Document for platform authors that `b_transport` on a
   socket bound to this cluster must not `wait()` while another hart may run an atomic (§3.2).
   If that cannot be guaranteed, the alternative is to serialise atomics in the wrapper, which
   would need a Whisper-side change.
3. **External interrupt controller.** Whisper has no PLIC and Zephyr has no APLIC driver (§4.6).
   A product platform needs a PLIC model on `mmio` driving `irq_ext`, or a Zephyr APLIC driver.
4. **Directed `lr`/`sc` reservation-break test**, `irq_sw` as a trap, ACLINT MSWI, and an SMP
   Zephyr image (§6.5).
5. **SMC firmware, if that is the product.** `sw/zephyr-smc` `hello` and `poke` need the SMC
   UART at `0xC0006100`, CLINT, PLIC, and the SMC register map. Those are a platform around this
   cluster, not part of it.

### 7.3 Acceptance bar

The cluster wrapper is releasable when `make test` and `make zephyr-test` pass in CI on the
harness toolchain (§7.2.1) and the target `wait()` rule is published (§7.2.2). Items 3–5 are
platform deliverables that sit on top of the cluster.
