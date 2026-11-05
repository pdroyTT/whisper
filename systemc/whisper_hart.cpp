#include "whisper_hart.hpp"

#include <stdexcept>

#include "CsRegs.hpp"
#include "DecodedInst.hpp"
#include "Hart.hpp"
#include "InstId.hpp"
#include "PmaManager.hpp"
#include "System.hpp"

namespace whisper_sc {

whisper_hart::whisper_hart(WdRiscv::System<uint64_t>& sys, const hart_config& cfg)
  : sys_(sys)
  , cfg_(cfg)
{
  hart_ = sys_.ithHart(cfg_.hart_index);
  if (not hart_)
    throw std::runtime_error("whisper_hart: hart index out of range");

  if (not hart_->configIsa(cfg_.isa, /*updateMisa*/ true))
    throw std::runtime_error("whisper_hart: ISA configuration failed: " + cfg_.isa);

  hart_->defineResetPc(cfg_.reset_pc);
  hart_->defineNmiPc(cfg_.nmi_vec);
  hart_->autoIncrementTimer(false);
  hart_->enableMisalignedData(true);
  open_pma();

  di_ = std::make_unique<WdRiscv::DecodedInst>();
}

whisper_hart::~whisper_hart() = default;

void
whisper_hart::open_pma()
{
  // Open the map so fetch, load, store, and atomics reach the memory callback.
  // Cacheable keeps Whisper on the MEM_CALLBACKS path. Default includes
  // Read|Write|Exec|Amo|Rsrv|MisalOk.
  WdRiscv::Pma pma;
  pma.enable(WdRiscv::Pma::Attrib::Default);
  pma.enable(WdRiscv::Pma::Attrib::Cacheable);
  if (not hart_->definePmaRegion(0, 0, cfg_.mem_size - 1, pma))
    throw std::runtime_error("whisper_hart: PMA region rejected");
}

void
whisper_hart::configure_aclint(const aclint_config& cfg,
                               std::function<WdRiscv::Hart<uint64_t>*(unsigned)> index_to_hart)
{
  aclint_ = cfg;
  if (aclint_.base == 0)
    return;
  hart_->configAclint(aclint_.base, aclint_.size,
                      aclint_.base + aclint_.mswi_offset, /*hasMswi*/ true,
                      aclint_.base + aclint_.mtimecmp_offset,
                      aclint_.base + aclint_.mtime_offset, /*hasMtimer*/ true,
                      /*softwareInterruptOnReset*/ false, /*deliverInterrupts*/ true,
                      std::move(index_to_hart));
  // Whisper adds 10000 to every mtimecmp write to slow its instruction-count
  // timer down for Linux. Our mtime is real SystemC time, so no adjustment.
  hart_->setAclintAdjustTimeCompare(0);
}

uint64_t
whisper_hart::aclint_alarm() const
{
  return hart_->getAclintAlarm();
}

void
whisper_hart::set_mtime(uint64_t ticks)
{
  // A poke at the mtime address goes through Whisper's deviceWrite path,
  // which stores time_ and re-evaluates MTIP against mtimecmp.
  hart_->pokeMemory(aclint_.base + aclint_.mtime_offset, ticks, /*usePma*/ false);
}

uint64_t
whisper_hart::mtime() const
{
  return hart_->getTime();
}

void
whisper_hart::reset()
{
  hart_->reset(/*resetMemoryMappedRegisters*/ false);

  // reset() rebuilds PMA from PMACFG and clears the default to no-access.
  // Re-open the map afterwards so fetch and data reach the memory callback.
  open_pma();

  hart_->clearPendingNmi();
  nmi_armed_ = false;
  wfi_active_ = false;
}

bool
whisper_hart::step()
{
  if (wfi_active_)
    return true;

  fetch_pc_ = hart_->peekPc();
  const uint64_t irqs_before = hart_->getInterruptCount();
  hart_->singleStep(*di_);

  // Whisper models the NMI request as a level: setPendingNmi keeps it
  // pending until the requester clears it, and the hart would re-enter the
  // handler on every instruction. The wrapper is edge triggered, so drop
  // the request as soon as it has been delivered (NMI has priority over
  // ordinary interrupts in processExternalInterrupt).
  if (nmi_armed_ and hart_->getInterruptCount() > irqs_before) {
    hart_->clearPendingNmi(nmi_cause_);
    nmi_armed_ = false;
  }

  // Default wfiTimeout is 1, so WFI retires and the PC moves. Park here
  // until an IRQ or NMI notifies the SystemC thread. A trap clears the park.
  const bool retired_wfi = di_->instId() == WdRiscv::InstId::wfi;
  if (hart_->lastInstructionTrapped())
    wfi_active_ = false;
  else if (retired_wfi) {
    // WFI completes immediately if an enabled interrupt is already pending
    // (even with mstatus.MIE clear), so only park when nothing is pending.
    const uint64_t mip = hart_->peekCsr(WdRiscv::CsrNumber::MIP, true);
    const uint64_t mie = hart_->peekCsr(WdRiscv::CsrNumber::MIE, true);
    wfi_active_ = (mip & mie) == 0 and not hart_->hasNmiPending();
  }
  return true;
}

inst_class
whisper_hart::last_inst_class() const
{
  if (not di_)
    return inst_class::alu;
  // Order matters: lr/sc are both atomic and load/store, and a
  // floating-point load is both a load and an FP instruction.
  if (di_->isAtomic())
    return inst_class::atomic;
  if (di_->isLoad() or di_->isVectorLoad())
    return inst_class::load;
  if (di_->isStore() or di_->isVectorStore())
    return inst_class::store;
  if (di_->isDivide())
    return inst_class::div;
  if (di_->isMultiply())
    return inst_class::mul;
  if (di_->isFp() or di_->isVectorFp())
    return inst_class::fp;
  if (di_->isBranch() or di_->isBranchToRegister())
    return inst_class::branch;
  if (di_->isCsr())
    return inst_class::csr;
  return inst_class::alu;
}

unsigned
whisper_hart::step(unsigned n)
{
  unsigned retired = 0;
  for (unsigned k = 0; k < n; ++k) {
    if (wfi_active_)
      break;
    if (not step())
      break;
    ++retired;
  }
  return retired;
}

void
whisper_hart::poke_mip(uint64_t mask, uint64_t value)
{
  const uint64_t cur = hart_->peekCsr(WdRiscv::CsrNumber::MIP, /*quiet*/ true);
  const uint64_t mip = (cur & ~mask) | (value & mask);
  // externalPokeCsr keeps Whisper from rebuilding MIP on the next step.
  hart_->externalPokeCsr(WdRiscv::CsrNumber::MIP, mip, /*virtMode*/ false);
  if ((value & mask) != 0)
    wfi_active_ = false;
}

void
whisper_hart::inject_nmi(uint64_t cause)
{
  hart_->setPendingNmi(cause);
  nmi_cause_ = cause;
  nmi_armed_ = true;
  wfi_active_ = false;
}

uint64_t
whisper_hart::read_csr(uint32_t csr) const
{
  return hart_->peekCsr(static_cast<WdRiscv::CsrNumber>(csr), /*quiet*/ true);
}

uint64_t
whisper_hart::pc() const
{
  return hart_->peekPc();
}

uint8_t
whisper_hart::priv() const
{
  return static_cast<uint8_t>(hart_->privilegeMode());
}

uint64_t
whisper_hart::interrupt_count() const
{
  return hart_->getInterruptCount();
}

uint64_t
whisper_hart::retired_count() const
{
  return hart_->getInstructionCount();
}

bool
whisper_hart::mem_read(uint64_t addr, unsigned size, uint64_t& data) const
{
  switch (size) {
  case 1: {
    uint8_t v = 0;
    bool ok = hart_->peekMemory(addr, v, /*usePma*/ false);
    data = v;
    return ok;
  }
  case 2: {
    uint16_t v = 0;
    bool ok = hart_->peekMemory(addr, v, false);
    data = v;
    return ok;
  }
  case 4: {
    uint32_t v = 0;
    bool ok = hart_->peekMemory(addr, v, false);
    data = v;
    return ok;
  }
  case 8: {
    uint64_t v = 0;
    bool ok = hart_->peekMemory(addr, v, false);
    data = v;
    return ok;
  }
  default:
    return false;
  }
}

bool
whisper_hart::mem_write(uint64_t addr, unsigned size, uint64_t data)
{
  switch (size) {
  case 1: return hart_->pokeMemory(addr, static_cast<uint8_t>(data), false);
  case 2: return hart_->pokeMemory(addr, static_cast<uint16_t>(data), false);
  case 4: return hart_->pokeMemory(addr, static_cast<uint32_t>(data), false);
  case 8: return hart_->pokeMemory(addr, data, false);
  default: return false;
  }
}

}  // namespace whisper_sc
