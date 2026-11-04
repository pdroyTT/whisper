// Self-checking bench for whisper_cluster.
// One RV64 hart:
//   stores 42 to fast memory,
//   loads a word from the data socket and stores it,
//   stores a marker through the mmio socket,
//   enables MTIE/MIE, executes WFI and stays there until irq_timer rises,
//   then takes the timer interrupt and stores 0x99 from the handler.

#include "whisper_cluster.hpp"
#include "cci_presets.hpp"

#include <systemc>
#include <tlm>
#include <tlm_utils/multi_passthrough_target_socket.h>

#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_map>

namespace {

struct bus_ram : sc_core::sc_module
{
  tlm_utils::multi_passthrough_target_socket<bus_ram, 64> tgt{"tgt"};
  std::unordered_map<uint64_t, uint8_t> mem;
  int last_id = -1;
  uint64_t last_addr = 0;

  explicit bus_ram(sc_core::sc_module_name name)
    : sc_core::sc_module(name)
  {
    tgt.register_b_transport(this, &bus_ram::b_transport);
  }

  void b_transport(int id, tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
  {
    last_id = id;
    last_addr = trans.get_address();
    auto* ptr = trans.get_data_ptr();
    const auto len = trans.get_data_length();
    const auto addr = trans.get_address();
    if (ptr == nullptr or len == 0) {
      trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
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
};

bool
expect(const char* name, uint64_t got, uint64_t want)
{
  if (got == want) {
    std::cout << "  [PASS] " << name << "\n";
    return true;
  }
  std::cout << "  [FAIL] " << name << " got 0x" << std::hex << got
            << " want 0x" << want << std::dec << "\n";
  return false;
}

void
store32(whisper_sc::whisper_cluster& cluster, uint64_t addr, uint32_t word)
{
  if (not cluster.debug_write(addr, 4, word))
    throw std::runtime_error("failed to write instruction image");
}

}  // namespace

int
sc_main(int argc, char* argv[])
{
  (void)argc;
  (void)argv;

  std::cout << "==== whisper_cluster TB ====\n";
  bool ok = true;

  whisper_sc::register_global_broker();
  whisper_sc::preset("cluster", "reset_pc", uint64_t{0x1000});
  whisper_sc::preset("cluster", "fast_mem_lo", uint64_t{0});
  whisper_sc::preset("cluster", "fast_mem_hi", uint64_t{0x100000});
  whisper_sc::preset("cluster", "mmio_lo", uint64_t{0x200000});
  whisper_sc::preset("cluster", "mmio_hi", uint64_t{0x300000});
  whisper_sc::preset("cluster", "isa", std::string("rv64imafdc_zicsr_zifencei"));
  whisper_sc::preset("cluster", "quantum_ns", uint64_t{1000});

  whisper_sc::whisper_cluster cluster("cluster");
  bus_ram ram("ram");
  sc_core::sc_signal<bool> irq_sw{"irq_sw"};
  sc_core::sc_signal<bool> irq_timer{"irq_timer"};
  sc_core::sc_signal<bool> irq_ext{"irq_ext"};
  sc_core::sc_signal<bool> nmi{"nmi"};
  sc_core::sc_signal<bool> reset{"reset"};
  irq_sw.write(false);
  irq_timer.write(false);
  irq_ext.write(false);
  nmi.write(false);
  reset.write(false);

  cluster.data.bind(ram.tgt);
  cluster.mmio.bind(ram.tgt);
  cluster.ifetch.bind(ram.tgt);
  cluster.reset.bind(reset);
  cluster.irq_sw[0].bind(irq_sw);
  cluster.irq_timer[0].bind(irq_timer);
  cluster.irq_ext[0].bind(irq_ext);
  cluster.nmi[0].bind(nmi);

  // Word the data-socket load should observe.
  ram.mem[0x400000] = 0x11;
  ram.mem[0x400001] = 0x22;
  ram.mem[0x400002] = 0x33;
  ram.mem[0x400003] = 0x44;

  uint64_t pc = 0x1000;
  const auto emit = [&](uint32_t word) {
    store32(cluster, pc, word);
    pc += 4;
  };

  // addi a0, x0, 42
  emit(0x02a00513);
  // lui a1, 0x2 ; sw a0, 0(a1)     -> fast mem 0x2000
  emit(0x000025b7);
  emit(0x00a5a023);
  // lui a2, 0x400 ; lw a3, 0(a2) ; lui a4, 0x2 ; sw a3, 4(a4)
  emit(0x00400637);
  emit(0x00062683);
  emit(0x00002737);
  emit(0x00d72223);
  // lui a5, 0x200 ; sw a0, 0(a5) -> mmio 0x200000
  emit(0x002007b7);
  emit(0x00a7a023);
  // mtvec = 0x1800, mie.MTIP, mstatus.MIE
  emit(0x000022b7);  // lui t0, 2          -> 0x2000
  emit(0x80028293);  // addi t0, t0, -2048 -> 0x1800
  emit(0x30529073);  // csrw mtvec, t0
  emit(0x08000313);  // addi t1, x0, 0x80
  emit(0x30431073);  // csrw mie, t1
  emit(0x00800313);  // addi t1, x0, 8
  emit(0x30031073);  // csrw mstatus, t1
  // wfi. The following store runs only if the timer interrupt is not taken.
  emit(0x10500073);
  emit(0x00700513);
  emit(0x00a5a423);
  emit(0x0000006f);

  // Handler at 0x1800: store 0x99 to 0x2010 and spin.
  pc = 0x1800;
  emit(0x09900513);
  emit(0x000025b7);
  emit(0x00a5a823);
  emit(0x0000006f);

  sc_core::sc_start(sc_core::sc_time(20, sc_core::SC_US));

  uint64_t fast = 0;
  uint64_t loaded = 0;
  uint64_t after_wfi = 0;
  ok &= cluster.debug_read(0x2000, 4, fast) && expect("fast-mem store 42", fast, 42);
  ok &= cluster.debug_read(0x2004, 4, loaded)
        && expect("data-socket load", loaded, 0x44332211ull);
  ok &= expect("parked in WFI", cluster.is_wfi(0) ? 1 : 0, 1);
  ok &= cluster.debug_read(0x2008, 4, after_wfi) && expect("no store before wake", after_wfi, 0);

  const uint8_t b0 = ram.mem[0x200000];
  const uint8_t b1 = ram.mem[0x200001];
  const uint8_t b2 = ram.mem[0x200002];
  const uint8_t b3 = ram.mem[0x200003];
  const uint64_t mmio_word = b0 | (uint64_t{b1} << 8) | (uint64_t{b2} << 16) | (uint64_t{b3} << 24);
  ok &= expect("mmio-socket store 42", mmio_word, 42);
  // Bind order is data, mmio, ifetch. The last bus access is the mmio store.
  ok &= expect("last transaction on mmio socket", static_cast<uint64_t>(ram.last_id), 1);
  ok &= expect("last mmio address", ram.last_addr, 0x200000);

  irq_timer.write(true);
  sc_core::sc_start(sc_core::sc_time(20, sc_core::SC_US));
  uint64_t handler = 0;
  ok &= cluster.debug_read(0x2010, 4, handler) && expect("timer interrupt handler", handler, 0x99);
  ok &= cluster.debug_read(0x2008, 4, after_wfi) && expect("no fall-through store after interrupt", after_wfi, 0);
  ok &= expect("left WFI", cluster.is_wfi(0) ? 1 : 0, 0);

  std::cout << (ok ? "ALL TESTS PASSED\n" : "TESTS FAILED\n");
  return ok ? 0 : 1;
}
