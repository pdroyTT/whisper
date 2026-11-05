#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace WdRiscv {
template <typename URV>
class Hart;
template <typename URV>
class System;
class DecodedInst;
}

namespace whisper_sc {

// Timing class of one retired instruction. The cluster charges a
// configurable delay for the class; see whisper_cluster.
enum class inst_class : unsigned
{
  alu = 0,
  load,
  store,
  mul,
  div,
  fp,
  branch,
  csr,
  atomic,
  count
};

struct hart_config
{
  unsigned hart_index = 0;
  uint64_t reset_pc = 0x1000;
  uint64_t nmi_vec = 0;
  uint64_t nmi_cause = 0;
  std::string isa = "rv64imafdc";
  uint64_t mem_size = 1ull << 32;
};

// Whisper's built-in ACLINT (MSWI + MTIMER). Offsets follow the SiFive
// CLINT layout that Zephyr's riscv,machine-timer driver expects.
struct aclint_config
{
  uint64_t base = 0;        // 0 disables the ACLINT
  uint64_t size = 0x10000;
  uint64_t mswi_offset = 0x0;
  uint64_t mtimecmp_offset = 0x4000;
  uint64_t mtime_offset = 0xbff8;
  double mtime_hz = 10e6;
};

// One Whisper hart. Whisper headers stay in the .cpp file.
class whisper_hart
{
public:
  whisper_hart(WdRiscv::System<uint64_t>& sys, const hart_config& cfg);
  ~whisper_hart();

  // Enable the built-in ACLINT. index_to_hart maps a hart index to the
  // Whisper hart so MSWI/MTIMECMP writes reach the right hart.
  void configure_aclint(const aclint_config& cfg,
                        std::function<WdRiscv::Hart<uint64_t>*(unsigned)> index_to_hart);
  bool has_aclint() const { return aclint_.base != 0; }
  uint64_t aclint_alarm() const;            // mtimecmp of this hart
  void set_mtime(uint64_t ticks);           // drive mtime from SystemC time
  uint64_t mtime() const;

  void reset();
  // Retire one instruction. Returns false on a fatal ISS error.
  bool step();
  // Retire up to n instructions, stopping if the hart parks on WFI.
  unsigned step(unsigned n);

  // Class of the instruction retired by the latest successful step().
  inst_class last_inst_class() const;

  bool is_wfi() const { return wfi_active_; }
  void clear_wfi() { wfi_active_ = false; }

  // PC of the instruction currently being executed by step(). The memory
  // callback uses it to tell an instruction fetch from a data access.
  uint64_t fetch_pc() const { return fetch_pc_; }

  // Replace the MIP bits in `mask` with the bits in `value`.
  void poke_mip(uint64_t mask, uint64_t value);
  void inject_nmi(uint64_t cause);
  uint64_t read_csr(uint32_t csr) const;
  uint64_t pc() const;
  uint8_t priv() const;
  uint64_t interrupt_count() const;
  uint64_t retired_count() const;

  bool mem_read(uint64_t addr, unsigned size, uint64_t& data) const;
  bool mem_write(uint64_t addr, unsigned size, uint64_t data);

private:
  void open_pma();

  WdRiscv::System<uint64_t>& sys_;
  std::shared_ptr<WdRiscv::Hart<uint64_t>> hart_;
  std::unique_ptr<WdRiscv::DecodedInst> di_;
  hart_config cfg_;
  aclint_config aclint_;
  bool wfi_active_ = false;
  bool nmi_armed_ = false;
  uint64_t nmi_cause_ = 0;
  uint64_t fetch_pc_ = 0;
};

}  // namespace whisper_sc
