#pragma once

// Test helper. A platform does the same thing: register one global CCI
// broker, then set preset values named "<instance>.<parameter>" before
// constructing whisper_cluster.

#include <cci_configuration>

#include <string>

namespace whisper_sc {

inline void register_global_broker()
{
  cci::cci_register_broker(new cci_utils::broker("whisper_global_broker"));
}

template <typename T>
void preset(const std::string& inst, const char* name, const T& value)
{
  cci::cci_get_global_broker(cci::cci_originator("sc_main"))
      .set_preset_cci_value(inst + "." + name, cci::cci_value(value));
}

}  // namespace whisper_sc
