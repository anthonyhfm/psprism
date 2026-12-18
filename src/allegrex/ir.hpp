#pragma once
#include "elf.hpp"
#include <map>
#include <ostream>
#include <psprecomp/allegrex_decoder.hpp>
namespace psprecomp::arm64 {
using U = std::uint32_t;
struct Instruction {
  U pc;
  DecodedInstruction d;
  U target;
  bool block;
};
struct Program {
  std::map<U, std::string> imports;
  size_t unknown{};
  bool prefix{}, linked{};
  U base, entry, gp, data_offset{};
  std::vector<std::uint8_t> ram;
  std::map<U, Instruction> code;
  std::vector<AddressRange> ranges;
  explicit Program(const ElfImage &);
};
std::map<std::string, size_t> emit(const Program &, std::ostream &);
int command(int, char **);
} // namespace psprecomp::arm64
