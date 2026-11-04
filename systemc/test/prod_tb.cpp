// Production checks the Zephyr hello image does not cover:
//   byte/half/word/double accesses on the TLM socket,
//   a target error response, which Whisper turns into a completed load of 0
//   (it does not raise an access fault; a failed store would abort),
//   an external IRQ level that stays pending while masked and is then taken,
//   two harts retiring at the same time,
//   the reset pin (hold, restart at reset_pc, reset out of WFI),
//   the NMI pin (edge triggered, vectors to nmi_vec, wakes WFI),
//   atomics (amoadd / lr+sc) from two harts on one TLM counter,
//   misaligned loads and stores on TLM memory and across the
//   fast-memory/TLM boundary,
//   instruction fetches from TLM memory arriving on the ifetch socket.

#include "whisper_cluster.hpp"
#include "cci_presets.hpp"

#include <systemc>
#include <tlm>
#include <tlm_utils/multi_passthrough_target_socket.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <unordered_map>

namespace {

struct asmbuf
{
  whisper_sc::whisper_cluster& cluster;
  uint64_t pc;

  void w(uint32_t inst)
  {
    if (!cluster.debug_write(pc, 4, inst))
      throw std::runtime_error("emit failed");
    pc += 4;
  }
  void patch(uint64_t at, uint32_t inst) { cluster.debug_write(at, 4, inst); }

  void addi(int rd, int rs1, int imm) { w((imm & 0xfff) << 20 | rs1 << 15 | rd << 7 | 0x13); }
  void andi(int rd, int rs1, int imm) { w((imm & 0xfff) << 20 | rs1 << 15 | 7 << 12 | rd << 7 | 0x13); }
  void slli(int rd, int rs1, int sh) { w((sh & 0x3f) << 20 | rs1 << 15 | 1 << 12 | rd << 7 | 0x13); }
  void srli(int rd, int rs1, int sh) { w((sh & 0x3f) << 20 | rs1 << 15 | 5 << 12 | rd << 7 | 0x13); }
  void lui(int rd, int imm20) { w((imm20 & 0xfffff) << 12 | rd << 7 | 0x37); }
  void add(int rd, int rs1, int rs2) { w(rs2 << 20 | rs1 << 15 | rd << 7 | 0x33); }
  void load(int f3, int rd, int rs1, int imm)
  { w((imm & 0xfff) << 20 | rs1 << 15 | f3 << 12 | rd << 7 | 0x03); }
  void store(int f3, int rs2, int rs1, int imm)
  {
    w((((imm >> 5) & 0x7f) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) |
      ((imm & 0x1f) << 7) | 0x23);
  }
  void csrr(int rd, int csr) { w((csr & 0xfff) << 20 | 2 << 12 | rd << 7 | 0x73); }
  void csrw(int csr, int rs1) { w((csr & 0xfff) << 20 | rs1 << 15 | 1 << 12 | 0x73); }
  void branch(int f3, int rs1, int rs2, int off)
  {
    const uint32_t i = static_cast<uint32_t>(off);
    w(((i >> 12) & 1) << 31 | ((i >> 5) & 0x3f) << 25 | rs2 << 20 | rs1 << 15 |
      f3 << 12 | ((i >> 1) & 0xf) << 8 | ((i >> 11) & 1) << 7 | 0x63);
  }
  void beq(int rs1, int rs2, int off) { branch(0, rs1, rs2, off); }
  void bne(int rs1, int rs2, int off) { branch(1, rs1, rs2, off); }
  void blt(int rs1, int rs2, int off) { branch(4, rs1, rs2, off); }
  void jalr(int rd, int rs1, int imm) { w((imm & 0xfff) << 20 | rs1 << 15 | rd << 7 | 0x67); }
  void jal(int rd, int off)
  {
    const uint32_t i = static_cast<uint32_t>(off);
    w(((i >> 20) & 1) << 31 | ((i >> 1) & 0x3ff) << 21 | ((i >> 11) & 1) << 20 |
      ((i >> 12) & 0xff) << 12 | rd << 7 | 0x6f);
  }
  // A extension, 32-bit variants, aq/rl clear.
  void amoadd_w(int rd, int rs2, int rs1) { w(0x00 << 27 | rs2 << 20 | rs1 << 15 | 2 << 12 | rd << 7 | 0x2f); }
  void lr_w(int rd, int rs1) { w(0x02 << 27 | rs1 << 15 | 2 << 12 | rd << 7 | 0x2f); }
  void sc_w(int rd, int rs2, int rs1) { w(0x03 << 27 | rs2 << 20 | rs1 << 15 | 2 << 12 | rd << 7 | 0x2f); }
  void mret() { w(0x30200073); }
  void wfi() { w(0x10500073); }
  void jal0() { w(0x0000006f); }
};

constexpr int kT0 = 5, kT1 = 6, kT2 = 7, kT3 = 28, kA0 = 10, kA1 = 11, kA2 = 12, kA3 = 13,
              kA4 = 14, kA5 = 15, kA6 = 16, kA7 = 17;

// Byte-addressed RAM with an error-responding word at 0x300000 and
// per-socket access statistics (socket ids: 0 data, 1 mmio, 2 ifetch).
struct ram_target : sc_core::sc_module
{
  tlm_utils::multi_passthrough_target_socket<ram_target, 64> tgt{"tgt"};
  std::unordered_map<uint64_t, uint8_t> mem;
  struct stats { uint64_t count = 0, lo = ~uint64_t{0}, hi = 0; };
  std::array<stats, 3> per_socket{};

  explicit ram_target(sc_core::sc_module_name name) : sc_core::sc_module(name)
  {
    tgt.register_b_transport(this, &ram_target::b_transport);
  }
  void b_transport(int id, tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
  {
    const uint64_t addr = trans.get_address();
    const unsigned len = trans.get_data_length();
    auto* ptr = trans.get_data_ptr();
    if (id >= 0 && id < 3) {
      auto& s = per_socket[static_cast<size_t>(id)];
      ++s.count;
      s.lo = std::min(s.lo, addr);
      s.hi = std::max(s.hi, addr + len);
    }
    if (ptr == nullptr || len == 0) {
      trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
      return;
    }
    if (addr == 0x300000) {
      trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
      return;
    }
    if (trans.get_command() == tlm::TLM_WRITE_COMMAND) {
      for (unsigned i = 0; i < len; ++i)
        mem[addr + i] = ptr[i];
    } else if (trans.get_command() == tlm::TLM_READ_COMMAND) {
      for (unsigned i = 0; i < len; ++i) {
        const auto it = mem.find(addr + i);
        ptr[i] = it == mem.end() ? 0 : it->second;
      }
    } else {
      trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
      return;
    }
    delay += sc_core::sc_time(1, sc_core::SC_NS);
    trans.set_response_status(tlm::TLM_OK_RESPONSE);
  }
  uint64_t read(uint64_t addr, unsigned size) const
  {
    uint64_t v = 0;
    for (unsigned i = 0; i < size; ++i) {
      const auto it = mem.find(addr + i);
      v |= uint64_t{it == mem.end() ? uint8_t{0} : it->second} << (8 * i);
    }
    return v;
  }
};

bool expect(const char* name, uint64_t got, uint64_t want)
{
  if (got == want) {
    std::cout << "  [PASS] " << name << "\n";
    return true;
  }
  std::cout << "  [FAIL] " << name << " got 0x" << std::hex << got
            << " want 0x" << want << std::dec << "\n";
  return false;
}

bool expect_true(const char* name, bool cond)
{
  std::cout << (cond ? "  [PASS] " : "  [FAIL] ") << name << "\n";
  return cond;
}

uint64_t mem(whisper_sc::whisper_cluster& c, uint64_t addr, unsigned size)
{
  uint64_t v = 0;
  c.debug_read(addr, size, v);
  return v;
}

void run(double us)
{
  sc_core::sc_start(sc_core::sc_time(us, sc_core::SC_US));
}

// One cluster with its own RAM and pins.
struct rig
{
  whisper_sc::whisper_cluster c;
  ram_target ram;
  sc_core::sc_signal<bool> sw, timer, ext, nmi, reset;

  explicit rig(const char* name)
    : c(name)
    , ram((std::string(name) + "_ram").c_str())
    , sw((std::string(name) + "_sw").c_str())
    , timer((std::string(name) + "_timer").c_str())
    , ext((std::string(name) + "_ext").c_str())
    , nmi((std::string(name) + "_nmi").c_str())
    , reset((std::string(name) + "_reset").c_str())
  {
    sw.write(false); timer.write(false); ext.write(false); nmi.write(false); reset.write(false);
    c.data.bind(ram.tgt);    // id 0
    c.mmio.bind(ram.tgt);    // id 1
    c.ifetch.bind(ram.tgt);  // id 2
    c.reset(reset);
    for (unsigned i = 0; i < c.num_harts.get_value(); ++i) {
      c.irq_sw[i](sw);
      c.irq_timer[i](timer);
      c.irq_ext[i](ext);
      c.nmi[i](nmi);
    }
  }
};

void preset_base(const std::string& name, unsigned harts)
{
  whisper_sc::preset(name, "num_harts", harts);
  whisper_sc::preset(name, "reset_pc", uint64_t{0x1000});
  whisper_sc::preset(name, "isa", std::string("rv64imafdc_zicsr_zifencei"));
  whisper_sc::preset(name, "fast_mem_lo", uint64_t{0});
  whisper_sc::preset(name, "fast_mem_hi", uint64_t{0x100000});
  whisper_sc::preset(name, "mmio_lo", uint64_t{0x200000});
  whisper_sc::preset(name, "mmio_hi", uint64_t{0x400000});
  whisper_sc::preset(name, "quantum_insts", 50u);
}

void build_const(asmbuf& a, int rd, uint64_t value)
{
  a.addi(rd, 0, static_cast<int>((value >> 56) & 0xff));
  for (int s = 48; s >= 0; s -= 8) {
    a.slli(rd, rd, 8);
    a.addi(rd, rd, static_cast<int>((value >> s) & 0xff));
  }
}

// ---------------------------------------------------------------- sizes / bus error / MEIP

void emit_main(whisper_sc::whisper_cluster& c)
{
  asmbuf a{c, 0x1000};
  a.lui(kA3, 0x2);
  a.lui(kA1, 0x200);

  a.addi(kA0, 0, 0x11);
  a.store(0, kA0, kA1, 0);
  a.load(0, kA2, kA1, 0);
  a.store(2, kA2, kA3, 0);

  build_const(a, kA0, 0x2233);
  a.store(1, kA0, kA1, 2);
  a.load(1, kA2, kA1, 2);
  a.store(2, kA2, kA3, 4);

  build_const(a, kA0, 0x44556677);
  a.store(2, kA0, kA1, 4);
  a.load(2, kA2, kA1, 4);
  a.store(2, kA2, kA3, 8);

  build_const(a, kA0, 0x8899aabbccddeeffull);
  a.store(3, kA0, kA1, 8);
  a.load(3, kA2, kA1, 8);
  a.store(3, kA2, kA3, 16);

  a.lui(kT0, 0x2);
  a.addi(kT0, kT0, -2048);
  a.csrw(0x305, kT0);

  a.lui(kA1, 0x300);
  a.load(2, kA0, kA1, 0);      // target returns an error; Whisper completes the load as 0
  a.store(2, kA0, kA3, 48);
  a.addi(kA0, 0, 0x42);
  a.store(2, kA0, kA3, 24);

  a.addi(kA0, 0, 1);
  a.store(2, kA0, kA3, 32);
  const uint64_t spin = a.pc;
  a.csrr(kT0, 0x344);
  a.srli(kT0, kT0, 11);
  a.andi(kT0, kT0, 1);
  a.beq(kT0, 0, static_cast<int>(spin - a.pc));
  a.store(2, kT0, kA3, 36);    // masked MEIP observed

  a.addi(kT0, 0, 1);
  a.slli(kT0, kT0, 11);
  a.csrw(0x304, kT0);          // mie.MEIE
  a.addi(kT0, 0, 8);
  a.csrw(0x300, kT0);          // mstatus.MIE
  a.wfi();
  a.addi(kA0, 0, 0x7f);
  a.store(2, kA0, kA3, 40);
  a.jal0();
}

void emit_handler(whisper_sc::whisper_cluster& c)
{
  asmbuf a{c, 0x1800};
  a.csrr(kT0, 0x342);          // mcause
  const uint64_t br = a.pc;
  a.blt(kT0, 0, 0);            // patched
  a.store(3, kT0, kA3, 48);    // exception mcause
  a.csrr(kT1, 0x341);          // mepc
  a.addi(kT1, kT1, 4);
  a.csrw(0x341, kT1);
  a.mret();
  const uint64_t irq = a.pc;
  asmbuf patch{c, br};
  patch.blt(kT0, 0, static_cast<int>(irq - br));
  a.addi(kT0, 0, 0x11);
  a.store(2, kT0, kA3, 44);
  a.mret();
}

void emit_harts(whisper_sc::whisper_cluster& c)
{
  asmbuf a{c, 0x1000};
  a.csrr(kA0, 0xf14);          // mhartid
  a.slli(kA0, kA0, 2);
  a.lui(kA1, 0x3);             // 0x3000
  a.add(kA1, kA1, kA0);
  a.addi(kA2, 0, 0x55);
  a.store(2, kA2, kA1, 0);
  a.jal0();
}

// ---------------------------------------------------------------- reset pin
//
//   0x2000  free-running counter
//   0x2004  boot count (incremented once per pass through reset_pc)
//   0x2008  when non-zero the loop parks in WFI

void emit_reset_prog(whisper_sc::whisper_cluster& c)
{
  asmbuf a{c, 0x1000};
  a.lui(kA3, 0x2);
  a.load(2, kT0, kA3, 4);
  a.addi(kT0, kT0, 1);
  a.store(2, kT0, kA3, 4);
  const uint64_t loop = a.pc;
  a.load(2, kT1, kA3, 0);
  a.addi(kT1, kT1, 1);
  a.store(2, kT1, kA3, 0);
  a.load(2, kT2, kA3, 8);
  a.beq(kT2, 0, static_cast<int>(loop - a.pc));
  a.wfi();
  a.jal(0, static_cast<int>(loop - a.pc));
}

bool test_reset(rig& r)
{
  bool ok = true;
  std::cout << "-- reset pin\n";
  run(50);
  ok &= expect("booted once", mem(r.c, 0x2004, 4), 1);
  ok &= expect_true("counter running", mem(r.c, 0x2000, 4) > 0);

  r.reset.write(true);
  run(10);
  const uint64_t held = mem(r.c, 0x2000, 4);
  run(20);
  ok &= expect("hart held while reset high", mem(r.c, 0x2000, 4), held);
  ok &= expect("still one boot while held", mem(r.c, 0x2004, 4), 1);

  r.reset.write(false);
  run(50);
  ok &= expect("re-booted on reset release", mem(r.c, 0x2004, 4), 2);
  ok &= expect_true("counter resumed", mem(r.c, 0x2000, 4) > held);
  ok &= expect("mstatus cleared by reset", r.c.read_csr(0, 0x300) & 0x8, 0);

  // Park in WFI, then reset out of it.
  r.c.debug_write(0x2008, 4, 1);
  for (int n = 0; n < 20 && !r.c.is_wfi(0); ++n)
    run(10);
  ok &= expect_true("parked in WFI", r.c.is_wfi(0));
  r.reset.write(true);
  run(1);
  r.reset.write(false);
  run(50);
  ok &= expect("reset while in WFI re-boots", mem(r.c, 0x2004, 4), 3);
  ok &= expect_true("back in WFI after re-boot", r.c.is_wfi(0));
  return ok;
}

// ---------------------------------------------------------------- NMI pin
//
//   0x2024  NMI count   0x2028  go-to-WFI flag   0x2030  mcause seen in handler
//   nmi_vec = 0x1c00

void emit_nmi_prog(whisper_sc::whisper_cluster& c)
{
  asmbuf a{c, 0x1000};
  a.lui(kA3, 0x2);
  const uint64_t loop = a.pc;
  a.load(2, kT2, kA3, 0x28);
  a.beq(kT2, 0, static_cast<int>(loop - a.pc));
  a.wfi();
  a.jal(0, static_cast<int>(loop - a.pc));

  asmbuf h{c, 0x1c00};
  h.load(2, kT0, kA3, 0x24);
  h.addi(kT0, kT0, 1);
  h.store(2, kT0, kA3, 0x24);
  h.csrr(kT1, 0x342);
  h.store(3, kT1, kA3, 0x30);
  h.mret();
}

bool test_nmi(rig& r)
{
  bool ok = true;
  std::cout << "-- NMI pin\n";
  run(20);
  ok &= expect("no NMI before edge", mem(r.c, 0x2024, 4), 0);

  r.nmi.write(true);
  run(20);
  ok &= expect("NMI taken on rising edge", mem(r.c, 0x2024, 4), 1);
  ok &= expect("mcause seen by NMI handler", mem(r.c, 0x2030, 8), 0x8000000000000f00ull);
  ok &= expect_true("handler returned (pc back in loop)", r.c.pc(0) < 0x1c00);
  run(50);
  ok &= expect("held level does not retrigger", mem(r.c, 0x2024, 4), 1);

  r.nmi.write(false);
  run(5);
  r.nmi.write(true);
  run(20);
  ok &= expect("second edge taken", mem(r.c, 0x2024, 4), 2);
  r.nmi.write(false);

  r.c.debug_write(0x2028, 4, 1);
  for (int n = 0; n < 20 && !r.c.is_wfi(0); ++n)
    run(10);
  ok &= expect_true("parked in WFI", r.c.is_wfi(0));
  r.nmi.write(true);
  run(20);
  ok &= expect("NMI wakes WFI", mem(r.c, 0x2024, 4), 3);
  r.nmi.write(false);
  return ok;
}

// ---------------------------------------------------------------- atomics, two harts
//
// Each hart adds 1 to [0x600000] 1000 times with amoadd.w and to
// [0x600008] 1000 times with lr.w/sc.w, then flags 0x3000 + 4*hartid.

constexpr int kIters = 1000;

void emit_atomic_prog(whisper_sc::whisper_cluster& c)
{
  asmbuf a{c, 0x1000};
  a.lui(kA1, 0x600);
  a.addi(kA2, kA1, 8);
  a.addi(kT0, 0, 1);

  a.addi(kT3, 0, kIters);
  const uint64_t l1 = a.pc;
  a.amoadd_w(0, kT0, kA1);
  a.addi(kT3, kT3, -1);
  a.bne(kT3, 0, static_cast<int>(l1 - a.pc));

  a.addi(kT3, 0, kIters);
  const uint64_t l2 = a.pc;
  a.lr_w(kT1, kA2);
  a.addi(kT1, kT1, 1);
  a.sc_w(kT2, kT1, kA2);
  a.bne(kT2, 0, static_cast<int>(l2 - a.pc));
  a.addi(kT3, kT3, -1);
  a.bne(kT3, 0, static_cast<int>(l2 - a.pc));

  a.csrr(kA0, 0xf14);
  a.slli(kA0, kA0, 2);
  a.lui(kA4, 0x3);
  a.add(kA4, kA4, kA0);
  a.addi(kT0, 0, 1);
  a.store(2, kT0, kA4, 0);
  a.jal0();
}

bool test_atomics(rig& r)
{
  bool ok = true;
  std::cout << "-- atomics from two harts\n";
  for (int n = 0; n < 200 && (mem(r.c, 0x3000, 4) != 1 || mem(r.c, 0x3004, 4) != 1); ++n)
    run(100);
  ok &= expect("hart 0 finished", mem(r.c, 0x3000, 4), 1);
  ok &= expect("hart 1 finished", mem(r.c, 0x3004, 4), 1);
  ok &= expect("amoadd.w counter", r.ram.read(0x600000, 4), 2 * kIters);
  ok &= expect("lr.w/sc.w counter", r.ram.read(0x600008, 4), 2 * kIters);
  return ok;
}

// ---------------------------------------------------------------- misaligned
//
//   sd/ld at 0x200003 (TLM, mmio window), lw at 0x200005,
//   sw/lw at 0xffffe (two bytes fast memory, two bytes TLM).
//   Results at 0x2000 (ld), 0x2008 (lw), 0x200c (straddle lw), 0x2020 done.

void emit_misaligned_prog(whisper_sc::whisper_cluster& c)
{
  asmbuf a{c, 0x1000};
  a.lui(kA3, 0x2);
  a.lui(kA1, 0x200);
  build_const(a, kA0, 0x1122334455667788ull);
  a.store(3, kA0, kA1, 3);
  a.load(3, kA2, kA1, 3);
  a.store(3, kA2, kA3, 0);
  a.load(2, kA2, kA1, 5);
  a.store(2, kA2, kA3, 8);

  a.lui(kA4, 0x100);
  a.addi(kA4, kA4, -2);
  build_const(a, kA0, 0xaabbccddull);
  a.store(2, kA0, kA4, 0);
  a.load(2, kA2, kA4, 0);
  a.store(2, kA2, kA3, 12);

  a.addi(kT0, 0, 1);
  a.store(2, kT0, kA3, 32);
  a.jal0();
}

bool test_misaligned(rig& r)
{
  bool ok = true;
  std::cout << "-- misaligned accesses\n";
  for (int n = 0; n < 50 && mem(r.c, 0x2020, 4) != 1; ++n)
    run(10);
  ok &= expect("program finished", mem(r.c, 0x2020, 4), 1);
  ok &= expect("misaligned sd/ld on TLM", mem(r.c, 0x2000, 8), 0x1122334455667788ull);
  ok &= expect("misaligned lw inside the stored double", mem(r.c, 0x2008, 4), 0x33445566);
  ok &= expect("TLM bytes of misaligned sd", r.ram.read(0x200003, 8), 0x1122334455667788ull);
  ok &= expect("straddling sw/lw roundtrip", mem(r.c, 0x200c, 4), 0xaabbccdd);
  ok &= expect("straddle: fast-memory half", mem(r.c, 0xffffe, 2), 0xccdd);
  ok &= expect("straddle: TLM half", r.ram.read(0x100000, 2), 0xaabb);
  return ok;
}

// ---------------------------------------------------------------- ifetch socket
//
// Jump to code in TLM RAM at 0x500000, which stores a marker, loads a
// word from TLM 0x700000 and jumps back to a WFI park in fast memory.

constexpr uint64_t kTlmCode = 0x500000;
constexpr uint64_t kTlmData = 0x700000;

void emit_ifetch_prog(rig& r)
{
  asmbuf a{r.c, 0x1000};
  a.lui(kA3, 0x2);
  a.lui(kA5, static_cast<int>(kTlmCode >> 12));
  a.jalr(0, kA5, 0);
  const uint64_t park = a.pc;
  a.wfi();
  a.jal(0, static_cast<int>(park - a.pc));

  // Encode into a scratch fast-memory area, then copy the bytes to TLM RAM.
  const uint64_t scratch = 0x8000;
  asmbuf t{r.c, scratch};
  t.addi(kA0, 0, 0x5a);
  t.store(2, kA0, kA3, 0);
  t.lui(kA6, static_cast<int>(kTlmData >> 12));
  t.load(2, kA7, kA6, 0);
  t.store(2, kA7, kA3, 4);
  t.lui(kA5, 0x1);
  t.jalr(0, kA5, static_cast<int>(park - 0x1000));
  for (uint64_t off = 0; off < t.pc - scratch; ++off)
    r.ram.mem[kTlmCode + off] = static_cast<uint8_t>(mem(r.c, scratch + off, 1));
  r.ram.mem[kTlmData] = 0x77;
}

bool test_ifetch(rig& r)
{
  bool ok = true;
  std::cout << "-- ifetch socket\n";
  for (int n = 0; n < 50 && !r.c.is_wfi(0); ++n)
    run(10);
  const auto& d = r.ram.per_socket[0];
  const auto& m = r.ram.per_socket[1];
  const auto& f = r.ram.per_socket[2];
  ok &= expect("TLM code executed", mem(r.c, 0x2000, 4), 0x5a);
  ok &= expect("data load from TLM", mem(r.c, 0x2004, 4), 0x77);
  ok &= expect_true("fetches arrived on ifetch", f.count >= 7);
  ok &= expect_true("ifetch addresses within TLM code",
                    f.lo >= kTlmCode && f.hi <= kTlmCode + 0x40);
  ok &= expect("data socket saw only the data load", d.count, 1);
  ok &= expect("data socket address", d.lo, kTlmData);
  ok &= expect("mmio socket idle", m.count, 0);
  return ok;
}

}  // namespace

int sc_main(int argc, char* argv[])
{
  (void)argc;
  (void)argv;
  std::cout << "==== production TB ====\n";
  bool ok = true;

  whisper_sc::register_global_broker();
  preset_base("main_c", 1);
  preset_base("harts", 2);
  preset_base("reset_c", 1);
  preset_base("nmi_c", 1);
  whisper_sc::preset("nmi_c", "nmi_vec", uint64_t{0x1c00});
  whisper_sc::preset("nmi_c", "nmi_cause", uint64_t{0x8000000000000f00ull});
  preset_base("atomic_c", 2);
  preset_base("misal_c", 1);
  preset_base("ifetch_c", 1);

  rig main_r("main_c");
  rig harts_r("harts");
  rig reset_r("reset_c");
  rig nmi_r("nmi_c");
  rig atomic_r("atomic_c");
  rig misal_r("misal_c");
  rig ifetch_r("ifetch_c");

  emit_main(main_r.c);
  emit_handler(main_r.c);
  emit_harts(harts_r.c);
  emit_reset_prog(reset_r.c);
  emit_nmi_prog(nmi_r.c);
  emit_atomic_prog(atomic_r.c);
  emit_misaligned_prog(misal_r.c);
  emit_ifetch_prog(ifetch_r);

  std::cout << "-- access sizes, bus error, two harts\n";
  for (int n = 0; n < 20 && mem(main_r.c, 0x2020, 4) != 1; ++n)
    run(100);

  ok &= expect("byte load", mem(main_r.c, 0x2000, 4), 0x11);
  ok &= expect("half load", mem(main_r.c, 0x2004, 4), 0x2233);
  ok &= expect("word load", mem(main_r.c, 0x2008, 4), 0x44556677);
  ok &= expect("double load", mem(main_r.c, 0x2010, 8), 0x8899aabbccddeeffull);
  ok &= expect("bus error load returns 0", mem(main_r.c, 0x2030, 8), 0);
  ok &= expect("continued after bus error", mem(main_r.c, 0x2018, 4), 0x42);
  ok &= expect("armed for external irq", mem(main_r.c, 0x2020, 4), 1);
  ok &= expect("hart 0 signature", mem(harts_r.c, 0x3000, 4), 0x55);
  ok &= expect("hart 1 signature", mem(harts_r.c, 0x3004, 4), 0x55);

  main_r.ext.write(true);
  for (int n = 0; n < 20 && mem(main_r.c, 0x202c, 4) != 0x11; ++n)
    run(100);

  ok &= expect("MEIP visible while masked", mem(main_r.c, 0x2024, 4), 1);
  ok &= expect("external interrupt taken", mem(main_r.c, 0x202c, 4), 0x11);

  // The rigs below all ran concurrently with the above; their checks are
  // either end-state or drive their own stimulus.
  ok &= test_misaligned(misal_r);
  ok &= test_ifetch(ifetch_r);
  ok &= test_atomics(atomic_r);
  ok &= test_reset(reset_r);
  ok &= test_nmi(nmi_r);

  std::cout << (ok ? "PRODUCTION TESTS PASSED\n" : "PRODUCTION TESTS FAILED\n");
  return ok ? 0 : 1;
}
