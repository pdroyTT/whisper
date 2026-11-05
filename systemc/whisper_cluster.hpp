#pragma once

// SystemC/TLM-2.0 wrapper around WdRiscv::System. One module owns the
// harts. Fast memory stays local; every other access leaves on a TLM
// initiator. Interrupts are level pins that poke MIP. WFI parks the
// hart thread until a pin changes, the reset pin asserts, or (with the
// built-in ACLINT enabled) mtime reaches mtimecmp. This matches the shape
// of smc_cpu_cluster in tt-oca-harness-model (without the SMC register file).

#include <systemc>
#include <cci_configuration>
#include <tlm>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/tlm_quantumkeeper.h>

#include "whisper_hart.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace WdRiscv {
template <typename URV>
class System;
}

namespace whisper_sc {

class whisper_cluster : public sc_core::sc_module
{
public:
  // Elaboration-time configuration. Every field is an immutable CCI
  // parameter: set a preset value on the global broker before this module
  // is constructed. The hierarchical name is "<instance>.<parameter>".
  template <typename T>
  using param = cci::cci_param<T, cci::CCI_IMMUTABLE_PARAM>;

  param<unsigned> num_harts{"num_harts", 1u, "Number of harts in the cluster (1..4)"};
  param<uint64_t> reset_pc{"reset_pc", uint64_t{0x1000}, "PC after reset"};
  param<uint64_t> nmi_vec{"nmi_vec", uint64_t{0}, "NMI handler address (defineNmiPc)"};
  param<uint64_t> nmi_cause{"nmi_cause", uint64_t{0}, "mcause value reported for the nmi pin"};
  param<uint64_t> mem_size{"mem_size", uint64_t{1} << 32, "Address space size Whisper is told about"};
  param<uint64_t> fast_mem_lo{"fast_mem_lo", uint64_t{0}, "Start of local fast memory (inclusive)"};
  param<uint64_t> fast_mem_hi{"fast_mem_hi", uint64_t{0x100000}, "End of local fast memory (exclusive)"};
  param<uint64_t> mmio_lo{"mmio_lo", uint64_t{0x80000000ull}, "Start of the mmio socket window (inclusive)"};
  param<uint64_t> mmio_hi{"mmio_hi", uint64_t{0x90000000ull}, "End of the mmio socket window (exclusive)"};
  param<std::string> isa{"isa", std::string("rv64imafdc"), "Whisper ISA string"};
  param<unsigned> quantum_insts{"quantum_insts", 100u, "Instructions retired per hart before a quantum check"};
  param<uint64_t> quantum_ns{"quantum_ns", uint64_t{1000},
                             "Global TLM quantum in ns, applied only if still unset"};
  // A class preset of 0 uses inst_latency_ns. The default is 1 ns for
  // every instruction, which is the historical flat delay.
  param<uint64_t> inst_latency_ns{"inst_latency_ns", uint64_t{1},
                                  "Default ns charged for one retired instruction"};
  param<uint64_t> latency_alu_ns{"latency_alu_ns", uint64_t{0},
                                 "ns for ALU and other unclassed instructions, or 0 for the default"};
  param<uint64_t> latency_load_ns{"latency_load_ns", uint64_t{0},
                                  "ns for loads, or 0 for the default"};
  param<uint64_t> latency_store_ns{"latency_store_ns", uint64_t{0},
                                   "ns for stores, or 0 for the default"};
  param<uint64_t> latency_mul_ns{"latency_mul_ns", uint64_t{0},
                                 "ns for integer multiply, or 0 for the default"};
  param<uint64_t> latency_div_ns{"latency_div_ns", uint64_t{0},
                                 "ns for integer divide and remainder, or 0 for the default"};
  param<uint64_t> latency_fp_ns{"latency_fp_ns", uint64_t{0},
                                "ns for floating-point arithmetic, or 0 for the default"};
  param<uint64_t> latency_branch_ns{"latency_branch_ns", uint64_t{0},
                                    "ns for branches and jumps, or 0 for the default"};
  param<uint64_t> latency_csr_ns{"latency_csr_ns", uint64_t{0},
                                 "ns for CSR instructions, or 0 for the default"};
  param<uint64_t> latency_atomic_ns{"latency_atomic_ns", uint64_t{0},
                                    "ns for amo, lr, and sc, or 0 for the default"};
  param<bool> fetch_on_ifetch{"fetch_on_ifetch", true,
                              "Route instruction fetches outside fast memory to the ifetch socket"};
  // aclint_base == 0 leaves MTIP to the irq_timer pin. Otherwise Whisper's
  // ACLINT owns MTIP and mtime follows SystemC time at aclint_mtime_hz.
  param<uint64_t> aclint_base{"aclint_base", uint64_t{0}, "ACLINT base address, or 0 to disable"};
  param<uint64_t> aclint_size{"aclint_size", uint64_t{0x10000}, "ACLINT window size"};
  param<double> aclint_mtime_hz{"aclint_mtime_hz", 10e6, "mtime ticks per SystemC second"};

  tlm_utils::simple_initiator_socket<whisper_cluster, 64> data{"data"};
  tlm_utils::simple_initiator_socket<whisper_cluster, 64> mmio{"mmio"};
  tlm_utils::simple_initiator_socket<whisper_cluster, 64> ifetch{"ifetch"};

  // Active-high cluster reset. While high every hart is held; on the
  // falling edge each hart restarts at reset_pc with architectural state
  // cleared. Memory (fast and TLM) is not touched.
  sc_core::sc_in<bool> reset{"reset"};

  sc_core::sc_vector<sc_core::sc_in<bool>> irq_sw{"irq_sw"};
  sc_core::sc_vector<sc_core::sc_in<bool>> irq_timer{"irq_timer"};
  sc_core::sc_vector<sc_core::sc_in<bool>> irq_ext{"irq_ext"};
  sc_core::sc_vector<sc_core::sc_in<bool>> nmi{"nmi"};

  explicit whisper_cluster(sc_core::sc_module_name name);
  ~whisper_cluster() override;

  // Backdoor used by a testbench before or during simulation. Fast-memory
  // addresses never call b_transport, so this is safe before sc_start.
  bool debug_read(uint64_t addr, unsigned size, uint64_t& data);
  bool debug_write(uint64_t addr, unsigned size, uint64_t data);

  uint64_t read_csr(unsigned hart, uint32_t csr) const;
  uint64_t pc(unsigned hart) const;
  bool is_wfi(unsigned hart) const;
  uint64_t interrupt_count(unsigned hart) const;
  uint64_t retired_count(unsigned hart) const;
  // Instructions retired in one timing class, and the sum of the delays charged for them.
  uint64_t class_retired(unsigned hart, inst_class cls) const;
  uint64_t charged_ns(unsigned hart) const;
  uint64_t mtime(unsigned hart) const;
  uint64_t mtimecmp(unsigned hart) const;

private:
  void hart_thread(unsigned i);
  void irq_aggregator(unsigned i);
  void nmi_method(unsigned i);
  void reset_method();

  bool mem_read_cb(uint64_t addr, unsigned size, uint64_t& data);
  bool mem_write_cb(uint64_t addr, unsigned size, uint64_t data);
  bool tlm_access(tlm::tlm_command cmd, uint64_t addr, unsigned size, uint64_t& data,
                  bool is_fetch);

  tlm_utils::simple_initiator_socket<whisper_cluster, 64>* pick_socket(uint64_t addr,
                                                                       bool is_fetch);

  // Local (non-TLM) storage: fast memory and the ACLINT register backing.
  std::vector<uint8_t>* local_window(uint64_t addr, unsigned size, size_t& off);
  bool overlaps_local(uint64_t addr, unsigned size) const;
  bool is_fetch(uint64_t addr, unsigned size) const;

  uint64_t mtime_ticks(const sc_core::sc_time& t) const;
  sc_core::sc_time ticks_to_time(uint64_t ticks) const;
  void sync_mtime(unsigned i);
  void load_params();
  uint64_t latency_of(inst_class cls) const;

  // Copy of the CCI parameters taken once in the constructor. The
  // parameters are immutable, so this does not drift from the broker.
  struct values
  {
    unsigned num_harts = 1;
    uint64_t reset_pc = 0x1000;
    uint64_t nmi_vec = 0;
    uint64_t nmi_cause = 0;
    uint64_t mem_size = 1ull << 32;
    uint64_t fast_mem_lo = 0;
    uint64_t fast_mem_hi = 0x100000;
    uint64_t mmio_lo = 0x80000000ull;
    uint64_t mmio_hi = 0x90000000ull;
    std::string isa = "rv64imafdc";
    unsigned quantum_insts = 100;
    uint64_t quantum_ns = 1000;
    uint64_t inst_latency_ns = 1;
    uint64_t latency_alu_ns = 0;
    uint64_t latency_load_ns = 0;
    uint64_t latency_store_ns = 0;
    uint64_t latency_mul_ns = 0;
    uint64_t latency_div_ns = 0;
    uint64_t latency_fp_ns = 0;
    uint64_t latency_branch_ns = 0;
    uint64_t latency_csr_ns = 0;
    uint64_t latency_atomic_ns = 0;
    bool fetch_on_ifetch = true;
    uint64_t aclint_base = 0;
    uint64_t aclint_size = 0x10000;
    double aclint_mtime_hz = 10e6;
  };

  values cfg_;
  std::unique_ptr<WdRiscv::System<uint64_t>> whisper_sys_;
  std::vector<std::unique_ptr<whisper_hart>> harts_;
  sc_core::sc_vector<sc_core::sc_event> wfi_event_{"wfi_event"};
  sc_core::sc_event reset_event_;
  std::vector<tlm_utils::tlm_quantumkeeper> qk_;
  std::vector<uint8_t> mem_buf_;
  std::vector<uint8_t> aclint_buf_;
  std::vector<bool> nmi_prev_;
  std::vector<bool> reset_req_;
  std::vector<std::array<uint64_t, static_cast<unsigned>(inst_class::count)>> class_retired_;
  std::vector<uint64_t> charged_ns_;
  unsigned current_hart_ = 0;
  bool in_step_ = false;
};

}  // namespace whisper_sc
