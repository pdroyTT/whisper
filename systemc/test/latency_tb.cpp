// One fast-memory loop, run for a fixed simulated time at a chosen set of
// instruction delays. Checks that each instruction class is charged its
// configured delay, then prints the resulting counts.
//
//   latency_tb NAME TIME_NS INST ALU LOAD STORE MUL DIV FP BRANCH CSR ATOMIC
//
// A class value of 0 uses INST. TIME_NS is how long to run.

#include "whisper_cluster.hpp"
#include "cci_presets.hpp"

#include <systemc>
#include <tlm>
#include <tlm_utils/multi_passthrough_target_socket.h>

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

struct quiet_ram : sc_core::sc_module
{
  tlm_utils::multi_passthrough_target_socket<quiet_ram, 64> tgt{"tgt"};

  explicit quiet_ram(sc_core::sc_module_name name)
    : sc_core::sc_module(name)
  {
    tgt.register_b_transport(this, &quiet_ram::b_transport);
  }

  void b_transport(int, tlm::tlm_generic_payload& trans, sc_core::sc_time&)
  {
    trans.set_response_status(tlm::TLM_OK_RESPONSE);
  }
};

// Loop at 0x1018. Each pass retires 8 ALU, 1 load, 1 store, 1 mul, 1 div,
// 1 FP add, 2 branches, 1 CSR, 1 atomic. Setup before the loop is 5 ALU
// and 1 CSR. Code and data stay in fast memory, so bus delay is not added.
constexpr uint64_t kResetPc = 0x1000;
constexpr uint64_t kLoopPc = 0x1018;
constexpr uint64_t kData = 0x2000;

constexpr uint32_t kImage[] = {
  0x00002237, // lui x4, 0x2          data pointer
  0x00100113, // addi x2, x0, 1       divisor
  0x00100093, // addi x1, x0, 1
  0x00100393, // addi x7, x0, 1       amo addend
  0x00002437, // lui x8, 0x2          mstatus.FS = Initial
  0x30042073, // csrrs x0, mstatus, x8
  0x00150513, // addi x10, x10, 1     \  eight ALU ops
  0x00150513, // addi x10, x10, 1     |
  0x00150513, // addi x10, x10, 1     |
  0x00150513, // addi x10, x10, 1     |
  0x00150513, // addi x10, x10, 1     |
  0x00150513, // addi x10, x10, 1     |
  0x00150513, // addi x10, x10, 1     |
  0x00150513, // addi x10, x10, 1     /
  0x00022183, // lw x3, 0(x4)
  0x00322023, // sw x3, 0(x4)
  0x021080b3, // mul x1, x1, x1
  0x0220c0b3, // div x1, x1, x2
  0x0210f0d3, // fadd.d f1, f1, f1
  0x00100463, // beq x0, x1, +8       not taken (x1 == 1)
  0xb02022f3, // csrrs x5, minstret, x0
  0x0072232f, // amoadd.w x6, x7, (x4)
  0xfc1ff06f, // jal x0, loop
};

uint64_t arg_u64(const char* text, const char* what)
{
  char* end = nullptr;
  const unsigned long long v = std::strtoull(text, &end, 10);
  if (end == text or *end != '\0')
    throw std::runtime_error(std::string("bad ") + what + ": " + text);
  return static_cast<uint64_t>(v);
}

void preset_u64(const char* name, uint64_t value)
{
  whisper_sc::preset("cpu", name, value);
}

uint64_t cls(const whisper_sc::whisper_cluster& cpu, whisper_sc::inst_class c)
{
  return cpu.class_retired(0, c);
}

}  // namespace

int
sc_main(int argc, char* argv[])
{
  if (argc != 13) {
    std::cerr << "usage: latency_tb NAME TIME_NS INST ALU LOAD STORE MUL DIV FP BRANCH CSR ATOMIC\n";
    return 1;
  }

  const std::string name = argv[1];
  const uint64_t time_ns = arg_u64(argv[2], "TIME_NS");
  const uint64_t inst = arg_u64(argv[3], "INST");
  const uint64_t by_class[9] = {
    arg_u64(argv[4], "ALU"),
    arg_u64(argv[5], "LOAD"),
    arg_u64(argv[6], "STORE"),
    arg_u64(argv[7], "MUL"),
    arg_u64(argv[8], "DIV"),
    arg_u64(argv[9], "FP"),
    arg_u64(argv[10], "BRANCH"),
    arg_u64(argv[11], "CSR"),
    arg_u64(argv[12], "ATOMIC"),
  };

  std::cout << "==== latency " << name << " ====\n";
  whisper_sc::register_global_broker();
  preset_u64("reset_pc", kResetPc);
  preset_u64("fast_mem_lo", 0);
  preset_u64("fast_mem_hi", 0x100000);
  preset_u64("mmio_lo", 0x200000);
  preset_u64("mmio_hi", 0x300000);
  whisper_sc::preset("cpu", "isa", std::string("rv64imafdc_zicsr_zifencei"));
  whisper_sc::preset("cpu", "quantum_insts", 100u);
  preset_u64("quantum_ns", 1000);
  preset_u64("inst_latency_ns", inst);
  preset_u64("latency_alu_ns", by_class[0]);
  preset_u64("latency_load_ns", by_class[1]);
  preset_u64("latency_store_ns", by_class[2]);
  preset_u64("latency_mul_ns", by_class[3]);
  preset_u64("latency_div_ns", by_class[4]);
  preset_u64("latency_fp_ns", by_class[5]);
  preset_u64("latency_branch_ns", by_class[6]);
  preset_u64("latency_csr_ns", by_class[7]);
  preset_u64("latency_atomic_ns", by_class[8]);

  whisper_sc::whisper_cluster cpu("cpu");
  quiet_ram ram("ram");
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
  cpu.data.bind(ram.tgt);
  cpu.mmio.bind(ram.tgt);
  cpu.ifetch.bind(ram.tgt);
  cpu.reset.bind(reset);
  cpu.irq_sw[0].bind(irq_sw);
  cpu.irq_timer[0].bind(irq_timer);
  cpu.irq_ext[0].bind(irq_ext);
  cpu.nmi[0].bind(nmi);

  for (unsigned i = 0; i < sizeof kImage / sizeof kImage[0]; ++i)
    if (not cpu.debug_write(kResetPc + 4ull * i, 4, kImage[i]))
      throw std::runtime_error("failed to load the latency program");

  sc_core::sc_start(sc_core::sc_time(static_cast<double>(time_ns), sc_core::SC_NS));

  const uint64_t alu = cls(cpu, whisper_sc::inst_class::alu);
  const uint64_t load = cls(cpu, whisper_sc::inst_class::load);
  const uint64_t store = cls(cpu, whisper_sc::inst_class::store);
  const uint64_t mul = cls(cpu, whisper_sc::inst_class::mul);
  const uint64_t div = cls(cpu, whisper_sc::inst_class::div);
  const uint64_t fp = cls(cpu, whisper_sc::inst_class::fp);
  const uint64_t branch = cls(cpu, whisper_sc::inst_class::branch);
  const uint64_t csr = cls(cpu, whisper_sc::inst_class::csr);
  const uint64_t atomic = cls(cpu, whisper_sc::inst_class::atomic);
  const uint64_t retired = cpu.retired_count(0);
  const uint64_t charged = cpu.charged_ns(0);
  const uint64_t pc = cpu.pc(0);

  auto use = [inst](uint64_t over) { return over == 0 ? inst : over; };
  const uint64_t eff[9] = {
    use(by_class[0]), use(by_class[1]), use(by_class[2]), use(by_class[3]), use(by_class[4]),
    use(by_class[5]), use(by_class[6]), use(by_class[7]), use(by_class[8])
  };
  const uint64_t counts[9] = {alu, load, store, mul, div, fp, branch, csr, atomic};
  uint64_t dot = 0;
  uint64_t max_lat = eff[0];
  for (unsigned i = 0; i < 9; ++i) {
    dot += counts[i] * eff[i];
    if (eff[i] > max_lat)
      max_lat = eff[i];
  }
  // One loop: 8 alu + load + store + mul + div + fp + beq + jal + csr + amo.
  const uint64_t loop_ns = 8 * eff[0] + eff[1] + eff[2] + eff[3] + eff[4] + eff[5]
                           + 2 * eff[6] + eff[7] + eff[8];

  uint64_t word = 0;
  const bool read_ok = cpu.debug_read(kData, 4, word);

  bool ok = true;
  auto fail = [&](const std::string& msg) {
    std::cout << "  [FAIL] " << msg << "\n";
    ok = false;
  };

  if (not read_ok)
    fail("debug_read of the atomic counter failed");
  if (word != atomic)
    fail("atomic counter " + std::to_string(word) + " != atomic retires " + std::to_string(atomic));
  if (atomic < 100)
    fail("too few loop iterations: " + std::to_string(atomic));
  if (pc < kLoopPc or pc > kResetPc + 4ull * (sizeof kImage / sizeof kImage[0] - 1))
    fail("pc left the loop: " + std::to_string(pc));
  if (retired != alu + load + store + mul + div + fp + branch + csr + atomic)
    fail("class counts do not add up to retired");
  if (charged != dot)
    fail("charged_ns " + std::to_string(charged) + " != class delays " + std::to_string(dot));
  if (charged < time_ns or charged > time_ns + 1000 + max_lat)
    fail("charged_ns " + std::to_string(charged) + " is outside the run of "
         + std::to_string(time_ns) + " ns");

  auto apart = [](uint64_t a, uint64_t b) {
    return a > b ? a - b : b - a;
  };
  if (apart(load, atomic) > 1 or apart(store, atomic) > 1 or apart(mul, atomic) > 1
      or apart(div, atomic) > 1 or apart(fp, atomic) > 1)
    fail("load/store/mul/div/fp drifted from the atomic count");
  if (branch + 1 < 2 * atomic or branch > 2 * atomic + 1)
    fail("branch count " + std::to_string(branch) + " is not two per loop");
  if (csr < atomic + 1 or csr > atomic + 2)
    fail("csr count " + std::to_string(csr) + " is not one per loop plus setup");
  if (alu < 5 + 8 * atomic or alu > 5 + 8 * atomic + 8)
    fail("alu count " + std::to_string(alu) + " is not eight per loop plus setup");

  const double ns_per = retired == 0 ? 0.0 : static_cast<double>(charged) / static_cast<double>(retired);
  std::cout << "RESULT " << name
            << " sim_ns=" << time_ns
            << " charged_ns=" << charged
            << " retired=" << retired
            << " ns_per_inst=" << ns_per
            << " loop_ns=" << loop_ns
            << " alu=" << alu
            << " load=" << load
            << " store=" << store
            << " mul=" << mul
            << " div=" << div
            << " fp=" << fp
            << " branch=" << branch
            << " csr=" << csr
            << " atomic=" << atomic
            << "\n";

  if (not ok)
    return 1;
  std::cout << "LATENCY PASSED\n";
  return 0;
}
