#include "vfpu.hpp"
#include <psprecomp/allegrex_decoder.hpp>
#include <psprecomp/vfpu.hpp>

#include <ostream>
#include <string_view>

namespace psprecomp::n3ds {
namespace {
using U = std::uint32_t;

U lane_offset(U reg, int size, int lane) {
  return 268 + 4 * vfpu_index(reg, size, lane);
}

// Matrix rows use the same lane mapping as a vector. Increment only the
// two-bit column field, leaving the transpose and starting row intact.
U row(U reg, int index) { return (reg & ~3U) | ((reg + index) & 3); }

void matrix_product(std::ostream &out, U vd, U vs, U vt, int size,
                    bool matrix) {
  // Keep the entire product in s0..s15 until every input has been read.
  // VMLA on VFPv2 rounds the product before the add, like the C++ helper.
  const int rows = matrix ? size : 1;
  const int lhs = matrix ? 16 : 4;
  const int rhs = lhs + size;
  if (matrix)
    out << "vpush {d8-d11}\n";
  for (int dest = 0; dest < rows * size; ++dest)
    out << "vmov s" << dest << ",ip\n"; // zero from the prefix guard
  for (int k = 0; k < size; ++k) {
    for (int c = 0; c < size; ++c)
      out << "vldr s" << lhs + c << ",[r0,#" << lane_offset(row(vs, c), size, k)
          << "]\n";
    for (int r = 0; r < rows; ++r) {
      out << "vldr s" << rhs << ",[r0,#" << lane_offset(row(vt, r), size, k)
          << "]\n";
      for (int c = 0; c < size; ++c)
        out << "vmla.f32 s" << r * size + c << ",s" << lhs + c << ",s" << rhs
            << "\n";
    }
  }
  for (int r = 0; r < rows; ++r)
    for (int c = 0; c < size; ++c)
      out << "vstr s" << r * size + c << ",[r0,#"
          << lane_offset(row(vd, r), size, c) << "]\n";
  if (matrix)
    out << "vpop {d8-d11}\n";
}

void compare(std::ostream &out, U cond, U vs, U vt, int size) {
  // For ordered comparisons, MI/LS exclude unordered operands. GE and GT
  // also exclude them because VCMP sets C and V together for a NaN.
  static constexpr std::string_view codes[] = {"",   "eq", "mi", "ls", "",
                                               "ne", "ge", "gt", "eq"};
  const auto lanes = (1U << size) - 1;
  out << "ldr r1,[r0,#792]\nbic r1,r1,#" << (lanes | 0x30U) << "\n";
  if (cond == 4) {
    out << "orr r1,r1,#" << (lanes | 0x30U) << "\n";
  } else if (cond) {
    for (int k = 0; k < size; ++k) {
      out << "vldr s0,[r0,#" << lane_offset(vs, size, k) << "]\n";
      if (cond == 8 || cond == 12)
        out << "vcmp.f32 s0,#0\n";
      else
        out << "vldr s1,[r0,#" << lane_offset(vt, size, k)
            << "]\nvcmp.f32 s0,s1\n";
      out << "vmrs APSR_nzcv,fpscr\norr" << (cond == 12 ? "ne" : codes[cond])
          << " r1,r1,#" << (size == 1 ? 0x31U : 1U << k) << "\n";
    }
    if (size > 1)
      out << "ands ip,r1,#" << lanes << "\norrne r1,r1,#16\n"
          << "cmp ip,#" << lanes << "\norreq r1,r1,#32\n";
  }
  out << "str r1,[r0,#792]\n";
}
} // namespace

bool lower_vector(const DecodedInstruction &d, U pc, U previous,
                  std::ostream &out, std::set<U> &slow) {
  if (!d.valid())
    return false;
  const auto word = d.word;
  const auto type = (word >> 23) & 7;
  if (d.op == 0x37 && type < 6) {
    const auto index = (word >> 24) & 3;
    const auto bits = word & (index == 2 ? 0xfffU : 0xfffffU);
    out << "mov r1,#" << (bits & 255) << "\n";
    for (auto mask : {0xff00U, 0xf0000U})
      if (bits & mask)
        out << "orr r1,r1,#" << (bits & mask) << "\n";
    out << "str r1,[r0,#" << 780 + 4 * index << "]\n";
    return true;
  }
  const auto op = vfpu_static_operation(word);
  const bool dot = op == VfpuStaticOperation::dot;
  const bool move = op == VfpuStaticOperation::move;
  const bool scale = d.op == 0x19 && type == 2;
  const int size = vfpu_size(word);
  const bool matrix = d.op == 0x3c && d.rs <= 3 && size >= 2;
  const bool transform =
      (d.op == 0x3c && d.rs >= 12 && d.rs <= 15 && size == 4) ||
      (word & 0xff808080U) == 0xf1008000U;
  const bool unary = d.op == 0x34 && !d.rs &&
                     (d.rt == 1 || d.rt == 2 || d.rt == 6 || d.rt == 7 ||
                      d.rt == 16 || d.rt == 17 || d.rt == 22);
  const bool minmax = d.op == 0x1b && (type == 2 || type == 3);
  const auto cond = word & 15;
  const bool cmp = d.op == 0x1b && type == 0 && (cond <= 8 || cond == 12);
  if (!scale && !cmp && !matrix && !transform && !unary && !minmax &&
      op == VfpuStaticOperation::none)
    return false;

  // A preceding VPFXS is a specialization hint only. The guard is also
  // required when arriving here by an indirect jump or after a delay slot.
  const auto swizzle =
      move && (previous & 0xffffff00U) == 0xdc000000U ? previous & 255 : 0xe4U;
  slow.insert(pc);
  out << "ldr r1,[r0,#780]\ncmp r1,#" << swizzle
      << "\nldreq ip,[r0,#784]\ncmpeq ip,#228\n"
         "ldreq ip,[r0,#788]\ncmpeq ip,#0\nbne .Lslow"
      << pc << "\n";
  const auto vs = (word >> 8) & 127;
  const auto vt = (word >> 16) & 127;
  const auto vd = word & 127;
  if (matrix || transform) {
    matrix_product(out, vd, vs, vt, size, matrix);
    return true;
  }
  if (cmp) {
    compare(out, cond, vs, vt, size);
    return true;
  }

  // Read every input before writing any lane. The guest permits overlapping
  // row/column vectors. Only caller-saved single registers are used here.
  if (dot)
    out << "vmov s8,ip\n"; // The guard established that ip == 0.
  if (scale)
    out << "vldr s4,[r0,#" << lane_offset(vt, 1, 0) << "]\n";
  if (unary && (d.rt == 7 || d.rt == 16 || d.rt == 17))
    out << "mov r1,#0x3f800000\nvmov s4,r1\n";
  for (int k = 0; k < size; ++k) {
    if (unary && (d.rt == 6 || d.rt == 7)) {
      if (d.rt == 6)
        out << "vmov s" << k << ",ip\n";
      else
        out << "vmov.f32 s" << k << ",s4\n";
      continue;
    }
    const auto source = static_cast<int>((swizzle >> (2 * k)) & 3);
    if (source < size)
      out << "vldr s" << k << ",[r0,#" << lane_offset(vs, size, source)
          << "]\n";
    else
      out << "vmov s" << k << ",ip\n";
    if (move)
      continue;
    if (unary) {
      if (d.rt == 1 || d.rt == 2)
        out << (d.rt == 1 ? "vabs" : "vneg") << ".f32 s" << k << ",s" << k
            << "\n";
      if (d.rt == 17 || d.rt == 22)
        out << "vsqrt.f32 s" << k << ",s" << k << "\n";
      if (d.rt == 16 || d.rt == 17)
        out << "vdiv.f32 s" << k << ",s4,s" << k << "\n";
      continue;
    }
    if (!scale)
      out << "vldr s4,[r0,#" << lane_offset(vt, size, k) << "]\n";
    if (minmax) {
      // std::min/max keep the first argument on equality and unordered.
      out << "vcmp.f32 s" << k << ",s4\nvmrs APSR_nzcv,fpscr\nvmov"
          << (type == 2 ? "gt" : "mi") << ".f32 s" << k << ",s4\n";
    } else if (dot) {
      out << "vmla.f32 s8,s" << k << ",s4\n";
    } else {
      const auto name = op == VfpuStaticOperation::add        ? "vadd"
                        : op == VfpuStaticOperation::subtract ? "vsub"
                                                              : "vmul";
      out << name << ".f32 s" << k << ",s" << k << ",s4\n";
    }
  }
  if (dot) {
    out << "vstr s8,[r0,#" << lane_offset(vd, 1, 0) << "]\n";
  } else {
    for (int k = 0; k < size; ++k)
      out << "vstr s" << k << ",[r0,#" << lane_offset(vd, size, k) << "]\n";
  }
  if (swizzle != 0xe4U)
    out << "mov r1,#228\nstr r1,[r0,#780]\n";
  return true;
}
} // namespace psprecomp::n3ds
