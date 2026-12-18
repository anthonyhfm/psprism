#pragma once

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace psprecomp::native {
namespace fs = std::filesystem;
struct Temp {
  fs::path dir;
  explicit Temp(fs::path parent) {
    auto name = (parent / "psprism-XXXXXX").string();
    if (!mkdtemp(name.data()))
      throw std::runtime_error("cannot create temporary directory");
    dir = name;
  }
  ~Temp() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};
inline void save(fs::path path, std::string_view bytes) {
  if (path.has_parent_path())
    fs::create_directories(path.parent_path());
  if (fs::exists(path))
    throw std::runtime_error("output already exists: " + path.string());
  std::ofstream out(path, std::ios::binary);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out << bytes;
  out.close();
}
} // namespace psprecomp::native
