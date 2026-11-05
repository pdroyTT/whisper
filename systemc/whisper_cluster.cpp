#include "whisper_cluster.hpp"

#include "whisper_hart.hpp"

#include <sysc/kernel/sc_spawn.h>

#include <algorithm>
#include <stdexcept>

#include "Hart.hpp"
#include "System.hpp"

namespace whisper_sc {

namespace {

bool
in_window(uint64_t addr, unsigned size, uint64_t lo, uint64_t hi)
{
  return addr >= lo and addr < hi and static_cast<uint64_t>(size) <= (hi - addr);
}

bool
touches_window(uint64_t addr, unsigned size, uint64_t lo, uint64_t hi)
{
  return addr < hi and (addr + size) > lo;
}

constexpr uint64_t kMsip = 1ULL << 3;
constexpr uint64_t kMtip = 1ULL << 7;
constexpr uint64_t kMeip = 1ULL << 11;
constexpr uint64_t kNoAlarm = ~uint64_t(0);

}  // namespace

void
whisper_cluster::load_params()
{
  cfg_.num_harts = num_harts.get_value();
  cfg_.reset_pc = reset_pc.get_value();
  cfg_.nmi_vec = nmi_vec.get_value();
  cfg_.nmi_cause = nmi_cause.get_value();
  cfg_.mem_size = mem_size.get_value();
  cfg_.fast_mem_lo = fast_mem_lo.get_value();
  cfg_.fast_mem_hi = fast_mem_hi.get_value();
  cfg_.mmio_lo = mmio_lo.get_value();
  cfg_.mmio_hi = mmio_hi.get_value();
  cfg_.isa = isa.get_value();
  cfg_.quantum_insts = quantum_insts.get_value();
  cfg_.quantum_ns = quantum_ns.get_value();
  cfg_.inst_latency_ns = inst_latency_ns.get_value();
  cfg_.latency_alu_ns = latency_alu_ns.get_value();
  cfg_.latency_load_ns = latency_load_ns.get_value();
  cfg_.latency_store_ns = latency_store_ns.get_value();
  cfg_.latency_mul_ns = latency_mul_ns.get_value();
  cfg_.latency_div_ns = latency_div_ns.get_value();
  cfg_.latency_fp_ns = latency_fp_ns.get_value();
  cfg_.latency_branch_ns = latency_branch_ns.get_value();
  cfg_.latency_csr_ns = latency_csr_ns.get_value();
  cfg_.latency_atomic_ns = latency_atomic_ns.get_value();
  cfg_.fetch_on_ifetch = fetch_on_ifetch.get_value();
  cfg_.aclint_base = aclint_base.get_value();
  cfg_.aclint_size = aclint_size.get_value();
  cfg_.aclint_mtime_hz = aclint_mtime_hz.get_value();
}

whisper_cluster::whisper_cluster(sc_core::sc_module_name name)
  : sc_core::sc_module(name)
{
  load_params();
  if (cfg_.num_harts < 1 or cfg_.num_harts > 4)
    throw std::runtime_error("whisper_cluster: num_harts must be 1..4");
  if (cfg_.inst_latency_ns < 1)
    throw std::runtime_error("whisper_cluster: inst_latency_ns must be at least 1");
  if (cfg_.fast_mem_hi <= cfg_.fast_mem_lo)
    throw std::runtime_error("whisper_cluster: empty fast-memory window");
  if (cfg_.aclint_base != 0 and
      touches_window(cfg_.aclint_base, cfg_.aclint_size, cfg_.fast_mem_lo, cfg_.fast_mem_hi))
    throw std::runtime_error("whisper_cluster: ACLINT overlaps fast memory");

  const unsigned nh = cfg_.num_harts;
  irq_sw.init(nh);
  irq_timer.init(nh);
  irq_ext.init(nh);
  nmi.init(nh);
  wfi_event_.init(nh);
  qk_.resize(nh);
  nmi_prev_.assign(nh, false);
  reset_req_.assign(nh, false);
  class_retired_.assign(nh, {});
  charged_ns_.assign(nh, 0);
  mem_buf_.assign(static_cast<size_t>(cfg_.fast_mem_hi - cfg_.fast_mem_lo), 0);
  if (cfg_.aclint_base != 0)
    aclint_buf_.assign(static_cast<size_t>(cfg_.aclint_size), 0);

  whisper_sys_ = std::make_unique<WdRiscv::System<uint64_t>>(
    /*coreCount*/ 1u,
    /*hartsPerCore*/ nh,
    /*hartIdOffset*/ nh,
    /*memSize*/ cfg_.mem_size,
    /*pageSize*/ size_t{4096});

  // Replace SparseMem before any hart backend or image load.
  whisper_sys_->defineReadMemoryCallback(
    [this](uint64_t addr, unsigned size, uint64_t& data) {
      return this->mem_read_cb(addr, size, data);
    });
  whisper_sys_->defineWriteMemoryCallback(
    [this](uint64_t addr, unsigned size, uint64_t data) {
      return this->mem_write_cb(addr, size, data);
    });

  if (tlm_utils::tlm_quantumkeeper::get_global_quantum() == sc_core::SC_ZERO_TIME) {
    tlm_utils::tlm_quantumkeeper::set_global_quantum(
      sc_core::sc_time(static_cast<double>(cfg_.quantum_ns), sc_core::SC_NS));
  }
  for (auto& qk : qk_)
    qk.reset();

  harts_.reserve(nh);
  for (unsigned i = 0; i < nh; ++i) {
    hart_config hcfg;
    hcfg.hart_index = i;
    hcfg.reset_pc = cfg_.reset_pc;
    hcfg.nmi_vec = cfg_.nmi_vec;
    hcfg.nmi_cause = cfg_.nmi_cause;
    hcfg.isa = cfg_.isa;
    hcfg.mem_size = cfg_.mem_size;
    harts_.emplace_back(std::make_unique<whisper_hart>(*whisper_sys_, hcfg));
  }

  if (cfg_.aclint_base != 0) {
    aclint_config acfg;
    acfg.base = cfg_.aclint_base;
    acfg.size = cfg_.aclint_size;
    acfg.mtime_hz = cfg_.aclint_mtime_hz;
    auto index_to_hart = [this](unsigned ix) -> WdRiscv::Hart<uint64_t>* {
      return this->whisper_sys_->ithHart(ix).get();
    };
    for (auto& h : harts_)
      h->configure_aclint(acfg, index_to_hart);
  }

  for (unsigned i = 0; i < nh; ++i) {
    sc_core::sc_spawn(
      [this, i] { this->hart_thread(i); },
      sc_core::sc_gen_unique_name("hart_thread"));

    sc_core::sc_spawn_options opts;
    opts.spawn_method();
    opts.dont_initialize();
    opts.set_sensitivity(&irq_sw[i]);
    opts.set_sensitivity(&irq_timer[i]);
    opts.set_sensitivity(&irq_ext[i]);
    sc_core::sc_spawn(
      [this, i] { this->irq_aggregator(i); },
      sc_core::sc_gen_unique_name("irq_agg"),
      &opts);

    sc_core::sc_spawn_options nmi_opts;
    nmi_opts.spawn_method();
    nmi_opts.dont_initialize();
    nmi_opts.set_sensitivity(&nmi[i]);
    sc_core::sc_spawn(
      [this, i] { this->nmi_method(i); },
      sc_core::sc_gen_unique_name("nmi"),
      &nmi_opts);
  }

  sc_core::sc_spawn_options rst_opts;
  rst_opts.spawn_method();
  rst_opts.dont_initialize();
  rst_opts.set_sensitivity(&reset);
  sc_core::sc_spawn([this] { this->reset_method(); }, "reset_method", &rst_opts);
}

whisper_cluster::~whisper_cluster() = default;

bool
whisper_cluster::debug_read(uint64_t addr, unsigned size, uint64_t& data)
{
  return mem_read_cb(addr, size, data);
}

bool
whisper_cluster::debug_write(uint64_t addr, unsigned size, uint64_t data)
{
  return mem_write_cb(addr, size, data);
}

uint64_t
whisper_cluster::read_csr(unsigned hart, uint32_t csr) const
{
  return harts_.at(hart)->read_csr(csr);
}

uint64_t
whisper_cluster::pc(unsigned hart) const
{
  return harts_.at(hart)->pc();
}

bool
whisper_cluster::is_wfi(unsigned hart) const
{
  return harts_.at(hart)->is_wfi();
}

uint64_t
whisper_cluster::interrupt_count(unsigned hart) const
{
  return harts_.at(hart)->interrupt_count();
}

uint64_t
whisper_cluster::retired_count(unsigned hart) const
{
  return harts_.at(hart)->retired_count();
}

uint64_t
whisper_cluster::class_retired(unsigned hart, inst_class cls) const
{
  return class_retired_.at(hart).at(static_cast<unsigned>(cls));
}

uint64_t
whisper_cluster::charged_ns(unsigned hart) const
{
  return charged_ns_.at(hart);
}

uint64_t
whisper_cluster::latency_of(inst_class cls) const
{
  uint64_t ns = 0;
  switch (cls) {
  case inst_class::alu:    ns = cfg_.latency_alu_ns; break;
  case inst_class::load:   ns = cfg_.latency_load_ns; break;
  case inst_class::store:  ns = cfg_.latency_store_ns; break;
  case inst_class::mul:    ns = cfg_.latency_mul_ns; break;
  case inst_class::div:    ns = cfg_.latency_div_ns; break;
  case inst_class::fp:     ns = cfg_.latency_fp_ns; break;
  case inst_class::branch: ns = cfg_.latency_branch_ns; break;
  case inst_class::csr:    ns = cfg_.latency_csr_ns; break;
  case inst_class::atomic: ns = cfg_.latency_atomic_ns; break;
  case inst_class::count:  break;
  }
  return ns == 0 ? cfg_.inst_latency_ns : ns;
}

uint64_t
whisper_cluster::mtime(unsigned hart) const
{
  return harts_.at(hart)->mtime();
}

uint64_t
whisper_cluster::mtimecmp(unsigned hart) const
{
  return harts_.at(hart)->aclint_alarm();
}

uint64_t
whisper_cluster::mtime_ticks(const sc_core::sc_time& t) const
{
  return static_cast<uint64_t>(t.to_seconds() * cfg_.aclint_mtime_hz);
}

sc_core::sc_time
whisper_cluster::ticks_to_time(uint64_t ticks) const
{
  return sc_core::sc_time(static_cast<double>(ticks) / cfg_.aclint_mtime_hz, sc_core::SC_SEC);
}

void
whisper_cluster::sync_mtime(unsigned i)
{
  // mtime follows SystemC time (plus the hart's local quantum offset). The
  // poke goes through Whisper's device path, which also re-evaluates MTIP.
  current_hart_ = i;
  harts_[i]->set_mtime(mtime_ticks(sc_core::sc_time_stamp() + qk_[i].get_local_time()));
}

void
whisper_cluster::hart_thread(unsigned i)
{
  auto& hart = *harts_[i];
  auto& qk = qk_[i];
  hart.reset();

  while (true) {
    if (reset_req_[i]) {
      // Hold while the pin is high, then restart at reset_pc.
      while (reset.read())
        sc_core::wait(reset_event_);
      hart.reset();
      reset_req_[i] = false;
      continue;
    }

    if (hart.is_wfi()) {
      qk.sync();
      if (hart.has_aclint() and hart.aclint_alarm() != kNoAlarm) {
        // Sleep until mtimecmp (or until a pin/NMI/reset wakes us).
        const uint64_t alarm = hart.aclint_alarm();
        const sc_core::sc_time now = sc_core::sc_time_stamp();
        const sc_core::sc_time target = ticks_to_time(alarm + 1);
        if (target > now)
          sc_core::wait(target - now, wfi_event_[i]);
        sync_mtime(i);
        if (mtime_ticks(sc_core::sc_time_stamp()) >= alarm)
          hart.clear_wfi();
      } else {
        sc_core::wait(wfi_event_[i]);
      }
      continue;
    }

    current_hart_ = i;
    if (hart.has_aclint())
      sync_mtime(i);

    // Charge each instruction as it retires. Sync between instructions,
    // never inside the memory callback: Whisper holds its atomic lock
    // across that callback.
    unsigned retired = 0;
    for (unsigned k = 0; k < cfg_.quantum_insts; ++k) {
      if (hart.is_wfi())
        break;
      current_hart_ = i;
      in_step_ = true;
      const bool ok = hart.step();
      in_step_ = false;
      if (not ok)
        break;
      const inst_class cls = hart.last_inst_class();
      const uint64_t ns = latency_of(cls);
      class_retired_[i][static_cast<unsigned>(cls)] += 1;
      charged_ns_[i] += ns;
      qk.inc(sc_core::sc_time(static_cast<double>(ns), sc_core::SC_NS));
      ++retired;
      if (qk.need_sync()) {
        qk.sync();
        break;
      }
    }
    if (retired == 0) {
      qk.inc(sc_core::sc_time(1, sc_core::SC_NS));
      if (qk.need_sync())
        qk.sync();
    }
  }
}

void
whisper_cluster::irq_aggregator(unsigned i)
{
  uint64_t mask = kMsip | kMeip;
  uint64_t mip = 0;
  if (irq_sw[i].read())
    mip |= kMsip;
  if (irq_ext[i].read())
    mip |= kMeip;
  // With the built-in ACLINT enabled MTIP belongs to mtime/mtimecmp.
  if (not harts_[i]->has_aclint()) {
    mask |= kMtip;
    if (irq_timer[i].read())
      mip |= kMtip;
  }

  const bool was_wfi = harts_[i]->is_wfi();
  harts_[i]->poke_mip(mask, mip);
  if (mip != 0 and was_wfi) {
    harts_[i]->clear_wfi();
    wfi_event_[i].notify(sc_core::SC_ZERO_TIME);
  }
}

void
whisper_cluster::nmi_method(unsigned i)
{
  const bool now = nmi[i].read();
  if (now and not nmi_prev_[i]) {
    harts_[i]->inject_nmi(cfg_.nmi_cause);
    wfi_event_[i].notify(sc_core::SC_ZERO_TIME);
  }
  nmi_prev_[i] = now;
}

void
whisper_cluster::reset_method()
{
  if (reset.read()) {
    for (unsigned i = 0; i < cfg_.num_harts; ++i) {
      reset_req_[i] = true;
      harts_[i]->clear_wfi();      // leave the WFI park so the thread sees the request
      wfi_event_[i].notify(sc_core::SC_ZERO_TIME);
    }
  }
  reset_event_.notify(sc_core::SC_ZERO_TIME);
}

std::vector<uint8_t>*
whisper_cluster::local_window(uint64_t addr, unsigned size, size_t& off)
{
  if (in_window(addr, size, cfg_.fast_mem_lo, cfg_.fast_mem_hi)) {
    off = static_cast<size_t>(addr - cfg_.fast_mem_lo);
    return &mem_buf_;
  }
  if (cfg_.aclint_base != 0 and
      in_window(addr, size, cfg_.aclint_base, cfg_.aclint_base + cfg_.aclint_size)) {
    off = static_cast<size_t>(addr - cfg_.aclint_base);
    return &aclint_buf_;
  }
  return nullptr;
}

bool
whisper_cluster::overlaps_local(uint64_t addr, unsigned size) const
{
  if (touches_window(addr, size, cfg_.fast_mem_lo, cfg_.fast_mem_hi))
    return true;
  return cfg_.aclint_base != 0 and
         touches_window(addr, size, cfg_.aclint_base, cfg_.aclint_base + cfg_.aclint_size);
}

bool
whisper_cluster::is_fetch(uint64_t addr, unsigned size) const
{
  // Whisper uses one read callback for fetch and data. The hart records the
  // PC of the instruction it is executing; a read of up to 4 bytes inside
  // [pc, pc+4) during step() is the fetch of that instruction.
  if (not in_step_ or size > 4)
    return false;
  const uint64_t pc = harts_[current_hart_]->fetch_pc();
  return addr >= pc and addr < pc + 4;
}

bool
whisper_cluster::mem_read_cb(uint64_t addr, unsigned size, uint64_t& data)
{
  if (size == 0 or size > 8)
    return false;
  size_t off = 0;
  if (auto* buf = local_window(addr, size, off)) {
    data = 0;
    for (unsigned k = 0; k < size; ++k)
      data |= uint64_t{(*buf)[off + k]} << (8 * k);
    return true;
  }
  if (overlaps_local(addr, size)) {
    // Straddles a local/TLM boundary: split into bytes.
    data = 0;
    for (unsigned k = 0; k < size; ++k) {
      uint64_t b = 0;
      if (not mem_read_cb(addr + k, 1, b))
        return false;
      data |= (b & 0xFF) << (8 * k);
    }
    return true;
  }
  return tlm_access(tlm::TLM_READ_COMMAND, addr, size, data, is_fetch(addr, size));
}

bool
whisper_cluster::mem_write_cb(uint64_t addr, unsigned size, uint64_t data)
{
  if (size == 0 or size > 8)
    return false;
  size_t off = 0;
  if (auto* buf = local_window(addr, size, off)) {
    for (unsigned k = 0; k < size; ++k)
      (*buf)[off + k] = static_cast<uint8_t>((data >> (8 * k)) & 0xFF);
    return true;
  }
  if (overlaps_local(addr, size)) {
    for (unsigned k = 0; k < size; ++k)
      if (not mem_write_cb(addr + k, 1, (data >> (8 * k)) & 0xFF))
        return false;
    return true;
  }
  uint64_t d = data;
  return tlm_access(tlm::TLM_WRITE_COMMAND, addr, size, d, false);
}

tlm_utils::simple_initiator_socket<whisper_cluster, 64>*
whisper_cluster::pick_socket(uint64_t addr, bool is_fetch)
{
  if (is_fetch and cfg_.fetch_on_ifetch)
    return &ifetch;
  if (cfg_.mmio_lo < cfg_.mmio_hi and addr >= cfg_.mmio_lo and addr < cfg_.mmio_hi)
    return &mmio;
  return &data;
}

bool
whisper_cluster::tlm_access(tlm::tlm_command cmd, uint64_t addr, unsigned size, uint64_t& data,
                            bool is_fetch)
{
  uint8_t buf[8] = {};
  if (cmd == tlm::TLM_WRITE_COMMAND) {
    for (unsigned i = 0; i < size; ++i)
      buf[i] = static_cast<uint8_t>((data >> (8 * i)) & 0xFF);
  }

  tlm::tlm_generic_payload trans;
  trans.set_command(cmd);
  trans.set_address(addr);
  trans.set_data_ptr(buf);
  trans.set_data_length(size);
  trans.set_streaming_width(size);
  trans.set_byte_enable_ptr(nullptr);
  trans.set_dmi_allowed(false);
  trans.set_response_status(tlm::TLM_INCOMPLETE_RESPONSE);

  auto* sock = pick_socket(addr, is_fetch);
  auto& qk = qk_[current_hart_];
  sc_core::sc_time delay = qk.get_local_time();
  (*sock)->b_transport(trans, delay);
  // Only record the delay here; the hart thread syncs between instructions.
  // Whisper holds memory_.amoMutex_ (a pthread lock) across the load and
  // store callbacks of an AMO / LR / SC / poke. Yielding to the kernel
  // while that lock is held lets another hart's thread block on the mutex
  // and deadlocks the simulation. The same applies to targets: b_transport
  // on a socket bound to this cluster must not call wait().
  qk.set(delay);

  if (trans.get_response_status() != tlm::TLM_OK_RESPONSE)
    return false;

  if (cmd == tlm::TLM_READ_COMMAND) {
    data = 0;
    for (unsigned i = 0; i < size; ++i)
      data |= uint64_t{buf[i]} << (8 * i);
  }
  return true;
}

}  // namespace whisper_sc
