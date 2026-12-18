#pragma once

#include <filesystem>
#include <string_view>

namespace psprecomp::native {
class Backend;
struct Application {
  std::filesystem::path assembly;
  std::filesystem::path support;
  std::filesystem::path output;
  std::filesystem::path disc;
  std::filesystem::path debug_symbols;
  std::string_view guest_image;
  std::string_view report;
  bool uses_refract;
};

// An implementation is configured for the same target as its emitter and
// runtime archive. It owns assembler invocation, linking and packaging.
class Toolchain {
public:
  virtual ~Toolchain() = default;
  virtual void assemble(const std::filesystem::path &assembly,
                        const std::filesystem::path &object,
                        bool debug = false) const = 0;
  virtual void verify(const std::filesystem::path &assembly,
                      const std::filesystem::path &,
                      const std::filesystem::path &object) const {
    assemble(assembly, object);
  }
  virtual void bundle(const Application &app) const = 0;
  virtual bool supports_debug_symbols() const = 0;
};

struct Target {
  std::string_view name;
  const Backend &backend;
  const Toolchain &toolchain;
};

// Defined by the platform build. A target pairs compatible code generation
// and packaging with a runtime archive for the same host ABI.
const Target &select_target(std::string_view name);
int command(int argc, char **argv);
} // namespace psprecomp::native
