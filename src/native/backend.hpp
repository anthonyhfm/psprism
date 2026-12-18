#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <string>

namespace psprecomp::allegrex {
struct Program;
}

namespace psprecomp::native {
struct Emission {
  std::map<std::string, std::size_t> unsupported;
  std::size_t table_payload_bytes{};
};

// An emitter owns the target's instruction lowering, calling convention,
// object-format directives and guest entry points.
class Backend {
public:
  virtual ~Backend() = default;
  virtual Emission emit(const allegrex::Program &program,
                        std::ostream &assembly,
                        const std::filesystem::path &support) const = 0;
  virtual std::string label(std::uint32_t guest_pc) const = 0;
};
} // namespace psprecomp::native
