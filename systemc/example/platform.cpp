// One hart, a bus, a RAM, and a peripheral.
//
// Fast memory is [0, 0x100000). The peripheral window is
// [0x200000, 0x201000) and leaves on mmio. RAM is [0x400000, 0x410000)
// and leaves on data. The three ranges do not overlap.
//
// The bus is an example interconnect. data and ifetch can bind straight
// to the RAM target, and mmio straight to the peripheral.

#include "whisper_cluster.hpp"

#include <cci_configuration>
#include <systemc>
#include <tlm>
#include <tlm_utils/multi_passthrough_target_socket.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

constexpr uint64_t ram_base = 0x00400000;
constexpr uint64_t ram_size = 0x00010000;
constexpr uint64_t peripheral_base = 0x00200000;
constexpr uint64_t peripheral_size = 0x00001000;

struct memory : sc_core::sc_module
{
  tlm_utils::simple_target_socket<memory, 64> target{"target"};
  std::array<uint8_t, ram_size> bytes{};

  explicit memory(sc_core::sc_module_name name) : sc_core::sc_module(name)
  {
    target.register_b_transport(this, &memory::b_transport);
  }

  void b_transport(tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
  {
    const auto address = trans.get_address();
    const auto length = trans.get_data_length();
    auto* data = trans.get_data_ptr();
    if (data == nullptr or length == 0 or address < ram_base or length > ram_size or
        address - ram_base > ram_size - length) {
      trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
      return;
    }

    const auto offset = address - ram_base;
    if (trans.is_write()) {
      for (unsigned i = 0; i < length; ++i)
        bytes[offset + i] = data[i];
    } else if (trans.is_read()) {
      for (unsigned i = 0; i < length; ++i)
        data[i] = bytes[offset + i];
    } else {
      trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
      return;
    }
    delay += sc_core::sc_time(10, sc_core::SC_NS);
    trans.set_response_status(tlm::TLM_OK_RESPONSE);
  }

  uint32_t read32(uint64_t address) const
  {
    const auto offset = address - ram_base;
    return uint32_t{bytes[offset]} | (uint32_t{bytes[offset + 1]} << 8) |
           (uint32_t{bytes[offset + 2]} << 16) | (uint32_t{bytes[offset + 3]} << 24);
  }
};

struct peripheral : sc_core::sc_module
{
  tlm_utils::simple_target_socket<peripheral, 64> target{"target"};
  uint32_t value = 0;

  explicit peripheral(sc_core::sc_module_name name) : sc_core::sc_module(name)
  {
    target.register_b_transport(this, &peripheral::b_transport);
  }

  void b_transport(tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
  {
    auto* data = trans.get_data_ptr();
    if (trans.get_address() != peripheral_base or trans.get_data_length() != 4 or data == nullptr) {
      trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
      return;
    }
    if (trans.is_write()) {
      value = uint32_t{data[0]} | (uint32_t{data[1]} << 8) | (uint32_t{data[2]} << 16) |
              (uint32_t{data[3]} << 24);
    } else if (trans.is_read()) {
      data[0] = static_cast<uint8_t>(value);
      data[1] = static_cast<uint8_t>(value >> 8);
      data[2] = static_cast<uint8_t>(value >> 16);
      data[3] = static_cast<uint8_t>(value >> 24);
    } else {
      trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
      return;
    }
    delay += sc_core::sc_time(10, sc_core::SC_NS);
    trans.set_response_status(tlm::TLM_OK_RESPONSE);
  }
};

struct bus : sc_core::sc_module
{
  tlm_utils::multi_passthrough_target_socket<bus, 64> target{"target"};
  tlm_utils::simple_initiator_socket<bus, 64> ram{"ram"};
  tlm_utils::simple_initiator_socket<bus, 64> device{"device"};

  explicit bus(sc_core::sc_module_name name) : sc_core::sc_module(name)
  {
    target.register_b_transport(this, &bus::b_transport);
  }

  void b_transport(int, tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
  {
    const auto address = trans.get_address();
    if (address >= ram_base and address < ram_base + ram_size)
      ram->b_transport(trans, delay);
    else if (address >= peripheral_base and address < peripheral_base + peripheral_size)
      device->b_transport(trans, delay);
    else
      trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
  }
};

template <typename T>
void preset(const char* name, const T& value)
{
  cci::cci_get_global_broker(cci::cci_originator("sc_main"))
      .set_preset_cci_value(std::string("cpu.") + name, cci::cci_value(value));
}

void store_instruction(whisper_sc::whisper_cluster& cpu, uint64_t address, uint32_t word)
{
  if (not cpu.debug_write(address, 4, word))
    throw std::runtime_error("could not load instruction image");
}

bool expect(const char* name, uint64_t got, uint64_t want)
{
  if (got == want) {
    std::cout << "  [PASS] " << name << "\n";
    return true;
  }
  std::cout << "  [FAIL] " << name << " got 0x" << std::hex << got << " want 0x" << want
            << std::dec << "\n";
  return false;
}

}  // namespace

int sc_main(int, char**)
{
  cci::cci_register_broker(new cci_utils::broker("global"));
  preset("reset_pc", uint64_t{0x1000});
  preset("fast_mem_lo", uint64_t{0});
  preset("fast_mem_hi", uint64_t{0x100000});
  preset("mmio_lo", peripheral_base);
  preset("mmio_hi", peripheral_base + peripheral_size);
  preset("isa", std::string("rv64imafdc_zicsr_zifencei"));

  whisper_sc::whisper_cluster cpu("cpu");
  bus interconnect("bus");
  memory ram("memory");
  peripheral device("peripheral");
  sc_core::sc_signal<bool> reset{"reset"};
  sc_core::sc_vector<sc_core::sc_signal<bool>> irq_sw{"irq_sw", 1};
  sc_core::sc_vector<sc_core::sc_signal<bool>> irq_timer{"irq_timer", 1};
  sc_core::sc_vector<sc_core::sc_signal<bool>> irq_ext{"irq_ext", 1};
  sc_core::sc_vector<sc_core::sc_signal<bool>> nmi{"nmi", 1};

  reset.write(false);
  irq_sw[0].write(false);
  irq_timer[0].write(false);
  irq_ext[0].write(false);
  nmi[0].write(false);

  cpu.data.bind(interconnect.target);
  cpu.mmio.bind(interconnect.target);
  cpu.ifetch.bind(interconnect.target);
  interconnect.ram.bind(ram.target);
  interconnect.device.bind(device.target);
  cpu.reset.bind(reset);
  cpu.irq_sw[0].bind(irq_sw[0]);
  cpu.irq_timer[0].bind(irq_timer[0]);
  cpu.irq_ext[0].bind(irq_ext[0]);
  cpu.nmi[0].bind(nmi[0]);

  uint64_t pc = 0x1000;
  const auto emit = [&](uint32_t instruction) {
    store_instruction(cpu, pc, instruction);
    pc += 4;
  };
  emit(0x02a00513);  // addi a0, x0, 42
  emit(0x004005b7);  // lui a1, 0x400          RAM at 0x00400000
  emit(0x00a5a023);  // sw a0, 0(a1)           store 42 through data
  emit(0x0005a603);  // lw a2, 0(a1)           load it back through data
  emit(0x002006b7);  // lui a3, 0x200          peripheral at 0x00200000
  emit(0x00c6a023);  // sw a2, 0(a3)           store the loaded word through mmio
  emit(0x00002737);  // lui a4, 0x2            fast memory at 0x2000
  emit(0x00c72023);  // sw a2, 0(a4)
  emit(0x0000006f);  // jal x0, 0

  sc_core::sc_start(sc_core::sc_time(10, sc_core::SC_US));

  uint64_t fast_result = 0;
  const bool ok = cpu.debug_read(0x2000, 4, fast_result) and
                  expect("RAM holds 42", ram.read32(ram_base), 42) and
                  expect("load returned 42", fast_result, 42) and
                  expect("peripheral holds 42", device.value, 42);
  std::cout << (ok ? "PLATFORM EXAMPLE PASSED\n" : "PLATFORM EXAMPLE FAILED\n");
  return ok ? 0 : 1;
}
