#pragma once

#include "iso.hpp"
#include "native/files.hpp"
#include <sstream>

namespace psprecomp::native {
inline void write_disc_index(const fs::path &iso, const fs::path &output) {
  IsoImage disc(iso);
  std::ostringstream index;
  for (auto &e : disc.entries()) {
    auto path = e.path.generic_string();
    if (path.find_first_of("\r\n\t") != std::string::npos)
      throw std::runtime_error("invalid ISO path");
    index << e.extent << " " << e.size << " " << e.directory << '\t' << path
          << '\n';
  }
  save(output, index.str());
}
} // namespace psprecomp::native
