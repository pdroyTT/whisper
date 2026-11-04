// Boot Zephyr samples/hello_world on whisper_cluster.
//
// The image is the upstream qemu_riscv64 board (see systemc/zephyr/).
// RAM is the fast-memory window. The UART is a small TLM target in this
// file. The machine timer comes in two flavours, selected by argv[2]:
//   pin     (default) mtime/mtimecmp live in the TLM target and the tick
//           is delivered on the cluster irq_timer pin.
//   aclint  Whisper's shipped ACLINT at 0x2000000 serves mtime/mtimecmp
//           and raises MTIP itself; the wrapper drives mtime from
//           SystemC time. No TLM timer model is involved.
// Either way the kernel must print the banner and take >= 100 ticks
// (CONFIG_SYS_CLOCK_TICKS_PER_SEC=100) in one simulated second.

#include "whisper_cluster.hpp"
#include "cci_presets.hpp"

#include <systemc>
#include <tlm>
#include <tlm_utils/multi_passthrough_target_socket.h>

#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr uint64_t kRamLo = 0x80000000ull;
constexpr uint64_t kRamHi = 0x80200000ull;
constexpr uint64_t kUart = 0x10000000ull;
constexpr uint64_t kMtime = 0x0200bff8ull;
constexpr uint64_t kMtimecmp = 0x02004000ull;
constexpr double kHz = 10000000.0;  // matches SYS_CLOCK_HW_CYCLES_PER_SEC

uint64_t rd64(const uint8_t* p)
{
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i)
    v |= uint64_t{p[i]} << (8 * i);
  return v;
}

uint32_t rd32(const uint8_t* p)
{
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

uint16_t rd16(const uint8_t* p)
{
  return uint16_t(p[0] | (p[1] << 8));
}

struct elf_image
{
  uint64_t entry = 0;
  struct seg { uint64_t addr; std::vector<uint8_t> bytes; };
  std::vector<seg> segs;
};

elf_image load_elf(const std::string& path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot open " + path);
  std::vector<uint8_t> f((std::istreambuf_iterator<char>(in)), {});
  if (f.size() < 64 || f[0] != 0x7f || f[1] != 'E' || f[2] != 'L' || f[3] != 'F' || f[4] != 2)
    throw std::runtime_error("not an ELF64 file: " + path);

  elf_image img;
  img.entry = rd64(&f[24]);
  const uint64_t phoff = rd64(&f[32]);
  const uint16_t phentsize = rd16(&f[54]);
  const uint16_t phnum = rd16(&f[56]);
  for (uint16_t i = 0; i < phnum; ++i) {
    const uint8_t* ph = &f.at(phoff + uint64_t{i} * phentsize);
    if (rd32(ph) != 1)
      continue;  // PT_LOAD
    const uint64_t off = rd64(ph + 8);
    const uint64_t vaddr = rd64(ph + 16);
    const uint64_t filesz = rd64(ph + 32);
    const uint64_t memsz = rd64(ph + 40);
    if (vaddr < kRamLo || vaddr + memsz > kRamHi) {
      throw std::runtime_error("ELF segment does not fit the 2 MiB fast-memory window");
    }
    elf_image::seg s;
    s.addr = vaddr;
    s.bytes.assign(memsz, 0);
    for (uint64_t b = 0; b < filesz; ++b)
      s.bytes[b] = f.at(off + b);
    img.segs.push_back(std::move(s));
  }
  if (img.segs.empty())
    throw std::runtime_error("ELF has no loadable segments");
  return img;
}

void poke_image(whisper_sc::whisper_cluster& cluster, const elf_image& img)
{
  for (const auto& s : img.segs) {
    uint64_t off = 0;
    while (off < s.bytes.size()) {
      unsigned n = 8;
      if (off + n > s.bytes.size())
        n = static_cast<unsigned>(s.bytes.size() - off);
      uint64_t word = 0;
      for (unsigned i = 0; i < n; ++i)
        word |= uint64_t{s.bytes[off + i]} << (8 * i);
      if (!cluster.debug_write(s.addr + off, n, word))
        throw std::runtime_error("failed to load ELF bytes");
      off += n;
    }
  }
}

struct virt_platform : sc_core::sc_module
{
  tlm_utils::multi_passthrough_target_socket<virt_platform, 64> tgt{"tgt"};
  // Written both by timer_thread and from b_transport (hart thread context).
  sc_core::sc_signal<bool, sc_core::SC_MANY_WRITERS> irq_timer{"irq_timer"};

  std::string uart;
  unsigned ticks = 0;
  bool hello = false;

  SC_HAS_PROCESS(virt_platform);
  explicit virt_platform(sc_core::sc_module_name name)
    : sc_core::sc_module(name)
  {
    tgt.register_b_transport(this, &virt_platform::b_transport);
    SC_THREAD(timer_thread);
  }

  uint64_t cycles(const sc_core::sc_time& delay) const
  {
    const double sec = (sc_core::sc_time_stamp() + delay).to_seconds();
    if (sec <= 0)
      return 0;
    return static_cast<uint64_t>(sec * kHz);
  }

  uint8_t load_byte(uint64_t addr, const sc_core::sc_time& delay) const
  {
    if (addr == kUart + 5)
      return 0x60;  // LSR.THRE | LSR.TEMT
    if (addr >= kMtime && addr < kMtime + 8) {
      const unsigned sh = static_cast<unsigned>(addr - kMtime) * 8;
      return static_cast<uint8_t>(cycles(delay) >> sh);
    }
    if (addr >= kMtimecmp && addr < kMtimecmp + 8) {
      const unsigned sh = static_cast<unsigned>(addr - kMtimecmp) * 8;
      return static_cast<uint8_t>(mtimecmp_ >> sh);
    }
    return 0;
  }

  void store_byte(uint64_t addr, uint8_t value)
  {
    if (addr == kUart) {
      uart.push_back(static_cast<char>(value));
      if (!hello && uart.find("Hello World!") != std::string::npos)
        hello = true;
      return;
    }
    if (addr >= kMtimecmp && addr < kMtimecmp + 8) {
      const unsigned sh = static_cast<unsigned>(addr - kMtimecmp) * 8;
      mtimecmp_ &= ~(uint64_t{0xff} << sh);
      mtimecmp_ |= uint64_t{value} << sh;
      armed_ = true;
    }
  }

  void refresh(const sc_core::sc_time& delay)
  {
    const bool want = armed_ && cycles(delay) >= mtimecmp_;
    if (want == irq_high_)
      return;
    irq_high_ = want;
    irq_timer.write(want);
    if (want)
      ++ticks;
  }

  void b_transport(int, tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
  {
    auto* ptr = trans.get_data_ptr();
    const auto len = trans.get_data_length();
    const auto addr = trans.get_address();
    if (ptr == nullptr || len == 0 || len > 8) {
      trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
      return;
    }
    const bool cmp = addr < kMtimecmp + 8 && addr + len > kMtimecmp;
    if (trans.get_command() == tlm::TLM_WRITE_COMMAND) {
      for (unsigned i = 0; i < len; ++i)
        store_byte(addr + i, ptr[i]);
    } else if (trans.get_command() == tlm::TLM_READ_COMMAND) {
      for (unsigned i = 0; i < len; ++i)
        ptr[i] = load_byte(addr + i, delay);
    } else {
      trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
      return;
    }
    trans.set_response_status(tlm::TLM_OK_RESPONSE);
    if (cmp) {
      // Re-evaluate the level right away so the hart sees mtimecmp take
      // effect before it returns from the ISR. The delta-cycle wait is a
      // bench convenience: this is a single-hart rig without atomics on
      // this socket, so blocking inside b_transport is safe here.
      const bool before = irq_high_;
      refresh(delay);
      kick_.notify(sc_core::SC_ZERO_TIME);
      if (irq_high_ != before)
        sc_core::wait(sc_core::SC_ZERO_TIME);
    }
  }

  void timer_thread()
  {
    irq_timer.write(false);
    while (true) {
      if (!armed_) {
        sc_core::wait(kick_);
        continue;
      }
      const uint64_t now = cycles(sc_core::SC_ZERO_TIME);
      if (now >= mtimecmp_) {
        refresh(sc_core::SC_ZERO_TIME);
        sc_core::wait(kick_);
      } else {
        const double ns = static_cast<double>(mtimecmp_ - now) * (1e9 / kHz);
        sc_core::wait(sc_core::sc_time(ns, sc_core::SC_NS), kick_);
      }
    }
  }

  uint64_t mtimecmp_ = ~uint64_t{0};
  bool armed_ = false;
  bool irq_high_ = false;
  sc_core::sc_event kick_;
};

}  // namespace

int sc_main(int argc, char* argv[])
{
  if (argc < 2 || argc > 3) {
    std::cerr << "usage: zephyr_tb <zephyr.elf> [pin|aclint]\n";
    return 2;
  }
  const std::string mode = argc == 3 ? argv[2] : "pin";
  if (mode != "pin" && mode != "aclint") {
    std::cerr << "unknown timer mode: " << mode << "\n";
    return 2;
  }
  const bool use_aclint = mode == "aclint";

  const elf_image img = load_elf(argv[1]);
  std::cout << "==== Zephyr on whisper_cluster (timer: " << mode << ") ====\n";
  std::cout << "  entry 0x" << std::hex << img.entry << std::dec
            << "  segments " << img.segs.size() << "\n";

  whisper_sc::register_global_broker();
  whisper_sc::preset("cluster", "num_harts", 1u);
  whisper_sc::preset("cluster", "reset_pc", img.entry);
  whisper_sc::preset("cluster", "isa", std::string("rv64imafdc_zicsr_zifencei"));
  whisper_sc::preset("cluster", "fast_mem_lo", kRamLo);
  whisper_sc::preset("cluster", "fast_mem_hi", kRamHi);
  whisper_sc::preset("cluster", "mmio_lo", uint64_t{0x02000000ull});
  whisper_sc::preset("cluster", "mmio_hi", uint64_t{0x11000000ull});
  whisper_sc::preset("cluster", "quantum_insts", 200u);
  whisper_sc::preset("cluster", "quantum_ns", uint64_t{1000});
  if (use_aclint) {
    whisper_sc::preset("cluster", "aclint_base", uint64_t{0x02000000ull});
    whisper_sc::preset("cluster", "aclint_size", uint64_t{0x10000});
    whisper_sc::preset("cluster", "aclint_mtime_hz", kHz);
  }

  whisper_sc::whisper_cluster cluster("cluster");
  virt_platform plat("plat");
  sc_core::sc_signal<bool> irq_sw{"irq_sw"};
  sc_core::sc_signal<bool> irq_ext{"irq_ext"};
  sc_core::sc_signal<bool> nmi{"nmi"};
  sc_core::sc_signal<bool> reset{"reset"};
  sc_core::sc_signal<bool> no_timer{"no_timer"};
  irq_sw.write(false);
  irq_ext.write(false);
  nmi.write(false);
  reset.write(false);
  no_timer.write(false);

  cluster.data.bind(plat.tgt);
  cluster.mmio.bind(plat.tgt);
  cluster.ifetch.bind(plat.tgt);
  cluster.reset(reset);
  cluster.irq_sw[0](irq_sw);
  if (use_aclint)
    cluster.irq_timer[0](no_timer);
  else
    cluster.irq_timer[0](plat.irq_timer);
  cluster.irq_ext[0](irq_ext);
  cluster.nmi[0](nmi);
  poke_image(cluster, img);

  // One simulated second is 100 kernel ticks. Instruction time is 1 ns
  // each; once the kernel idles in WFI the hart thread sleeps until the
  // next mtimecmp, so wall-clock cost is dominated by the boot.
  sc_core::sc_start(sc_core::sc_time(1, sc_core::SC_SEC));

  const uint64_t irqs = cluster.interrupt_count(0);
  std::cout << "---- UART ----\n" << plat.uart << "---- end ----\n";
  std::cout << "  interrupts taken by the hart: " << irqs
            << "  retired " << cluster.retired_count(0) << "\n";
  if (use_aclint) {
    std::cout << "  ACLINT mtime 0x" << std::hex << cluster.mtime(0)
              << "  mtimecmp 0x" << cluster.mtimecmp(0) << std::dec << "\n";
  } else {
    std::cout << "  pin ticks: " << plat.ticks
              << "  mtimecmp 0x" << std::hex << plat.mtimecmp_
              << std::dec << "  armed " << plat.armed_ << "\n";
  }
  std::cout << "  pc 0x" << std::hex << cluster.pc(0)
            << "  mcause 0x" << cluster.read_csr(0, 0x342)
            << "  mip 0x" << cluster.read_csr(0, 0x344)
            << "  mtval 0x" << cluster.read_csr(0, 0x343) << std::dec
            << "  wfi " << cluster.is_wfi(0) << "\n";

  // 100 Hz tick for 1 s; allow a little slack for boot time.
  bool pass = plat.hello && irqs >= 95;
  if (use_aclint) {
    // Whisper must have intercepted mtimecmp; the bench model stays idle.
    pass = pass && !plat.armed_ && cluster.mtimecmp(0) != ~uint64_t{0};
    if (plat.armed_)
      std::cout << "  bench timer model was written; ACLINT did not intercept\n";
  } else {
    pass = pass && plat.ticks >= 95;
  }
  if (!plat.hello)
    std::cout << "  banner not seen\n";
  if (irqs < 95)
    std::cout << "  expected >= 95 timer interrupts in 1 s\n";
  std::cout << (pass ? "ZEPHYR TEST PASSED\n" : "ZEPHYR TEST FAILED\n");
  return pass ? 0 : 1;
}
