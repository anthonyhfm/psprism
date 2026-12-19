#pragma once

#include <cstdint>
#include <iosfwd>
#include <set>

namespace psprecomp {
struct DecodedInstruction;
namespace n3ds {
bool lower_vector(const DecodedInstruction &d, std::uint32_t pc,
                  std::uint32_t previous, std::ostream &out,
                  std::set<std::uint32_t> &slow);
}
} // namespace psprecomp
