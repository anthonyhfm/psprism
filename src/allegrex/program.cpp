#include "ir.hpp"
#include "nids.hpp"
#include <psprecomp/relocation.hpp>
#include <set>
#include <stdexcept>
namespace psprecomp::allegrex {
Program::Program(const ElfImage &image)
    : base(image.preferred_base ? image.preferred_base : 0x08800000),
      entry(base + image.entry), gp(0), image_size(0) {
  if (base >= 0x0a000000 || image.memory_size() > 0x0a000000 - base)
    throw std::runtime_error("image exceeds PSP RAM");
  image_size = static_cast<U>(image.memory_size());
  ram = image.memory_image();
  std::vector<PspLoadSegment> segments;
  std::vector<PspRelocationRecord> records;
  for (auto &s : image.load_segments)
    segments.push_back({s.address, s.memory_size, s.program_index});
  for (auto &r : image.relocations)
    records.push_back({r.offset, r.type, r.patch_segment, r.target_segment, 0});
  if (apply_psp_relocations(ram.data(), ram.size(), base, segments.data(),
                            segments.size(), records.data(),
                            records.size()) != RelocationResult::success)
    throw std::runtime_error("PSP relocation failed");
  if (image.gp_pointer_offset != 0xffffffff) {
    if (size_t(image.gp_pointer_offset) + 4 > ram.size())
      throw std::runtime_error("invalid gp offset");
    gp = detail::read_u32(ram.data(), image.gp_pointer_offset);
  }
  for (auto &s : image.executable_sections) {
    if (s.bytes.empty())
      continue;
    if (s.address + s.bytes.size() > ram.size() ||
        (s.address | s.bytes.size()) % 4)
      throw std::runtime_error("invalid executable section");
    U start = base + s.address;

    for (U off = s.address; off < s.address + s.bytes.size(); off += 4) {
      U pc = base + off;
      auto d = decode_allegrex(detail::read_u32(ram.data(), off));
      prefix |=
          (d.op == 55 && ((d.word >> 23) & 7) < 6) ||
          (d.op == 18 && d.rs == 7 && (d.word & 128) && (d.word & 15) < 3);
      linked |= d.op == 48;
      U target = (d.op == 2 || d.op == 3)
                     ? ((pc + 4) & 0xf0000000) | ((d.word & 0x3ffffff) << 2)
                     : pc + 4 + 4 * std::int16_t(d.word);
      if (!code.emplace(pc,
                        Instruction{pc, d, target,
                                    d.has_flag(instruction_dynamic_target) ||
                                        pc == start || pc == entry ||
                                        pc % 1024 == 0})
               .second)
        throw std::runtime_error("overlapping executable sections");
    }
  }
  for (auto &[pc, i] : code) {
    if (ranges.empty() || ranges.back().end != pc)
      ranges.push_back({pc, pc + 4});
    else
      ranges.back().end = pc + 4;
  }
  static const std::set<std::string_view> services = {
#define PSPSDK_STUB(name) #name,
#include <refract/psp_sdk_stubs.inc>
#undef PSPSDK_STUB
  };
  for (auto &imp : image.imports) {
    U pc = base + imp.stub_address;
    if (!code.contains(pc))
      throw std::runtime_error("import outside executable sections");
    auto name = resolve_psp_nid(imp.library, imp.nid);
    if (name.empty())
      name = resolve_psp_nid(imp.nid);
    if (!services.contains(name)) {
      name = "unknown";
      ++unknown;
    }
    imports.emplace(pc, name);
    code.at(pc).block = true;
  }
  if (!code.contains(entry))
    throw std::runtime_error("entry outside executable sections");
  for (auto &[pc, i] : code)
    if (i.d.has_flag(instruction_delayed_branch)) {
      if (!i.d.has_flag(instruction_dynamic_target) && code.contains(i.target))
        code.at(i.target).block = true;
      if (code.contains(pc + 8))
        code.at(pc + 8).block = true;
    }
  while (!ram.empty() && !ram.back())
    ram.pop_back();
  while (data_offset < ram.size() && !ram[data_offset])
    ++data_offset;
  ram.erase(ram.begin(), ram.begin() + data_offset);
}
} // namespace psprecomp::allegrex
