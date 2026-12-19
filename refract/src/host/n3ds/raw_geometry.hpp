#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace refract::host::n3ds {

inline constexpr std::size_t vertex_buffer_bytes = 96U * 1024U * 44U;

using VertexUniform = std::array<float, 4>;

struct RawVertexBatch {
  enum class Format { signed_byte, unsigned_byte, signed_short, floating };
  struct Attribute {
    unsigned reg, components;
    Format format;
    bool operator==(const Attribute &) const = default;
  };
  struct Light {
    VertexUniform position, attenuation, ambient, diffuse;
  };

  std::vector<std::uint8_t> bytes;
  std::array<Attribute, 6> attributes{};
  unsigned attribute_count{}, stride{}, weight_count{}, light_count{};
  unsigned vertex_count{};
  bool packed_color{}, signed_uv{}, signed_weights{};
  bool lighting{};
  unsigned mapping{}, projection_source{};
  // Fill and upload only the uniforms selected by the flags and counts.
  // Avoid clearing eight bone matrices and four lights for every tiny draw.
  std::array<VertexUniform, 3> texture_rows;
  bool needs_world_normal() const { return light_count || mapping == 2; }
  bool needs_normal() const {
    return needs_world_normal() || (mapping == 1 && projection_source >= 2);
  }
  VertexUniform scales, uv, color_divisor, color_period, color_factor;
  VertexUniform material, material_ambient, material_diffuse;
  VertexUniform light_model_ambient, emission, color_material;
  std::array<VertexUniform, 3> world;
  std::array<std::array<VertexUniform, 8>, 3> bone_rows;
  std::array<Light, 4> lights;

  // The GE thread snapshots consecutive non-indexed strips in a single copy.
  // The display thread adds the bridge vertices directly in the GPU buffer.
  std::array<std::uint16_t, 64> strips;
  unsigned strip_count{}, source_count{};

  bool append_strip(unsigned count) {
    if (count < 3 || count > 0xffff || !stride || strip_count == strips.size())
      return false;
    const unsigned bridge = strip_count ? 2 + (vertex_count & 1) : 0;
    if (std::uint64_t(vertex_count + bridge + count) * stride >
        vertex_buffer_bytes)
      return false;
    strips[strip_count++] = count;
    source_count += count;
    vertex_count += count + bridge;
    return true;
  }

  void stage(std::uint8_t *out) const {
    if (strip_count <= 1) {
      std::memcpy(out, bytes.data(), bytes.size());
      return;
    }
    const auto *src = bytes.data();
    for (unsigned i = 0; i < strip_count; ++i) {
      if (i) {
        // Degenerate triangles separate strips. Keep the first real triangle
        // at an even index so its original winding survives face culling.
        const auto repeats = 1 + (strips[i - 1] & 1);
        for (int j = 0; j < repeats; ++j, out += stride)
          std::memcpy(out, src - stride, stride);
        std::memcpy(out, src, stride);
        out += stride;
      }
      const auto size = strips[i] * stride;
      std::memcpy(out, src, size);
      src += size;
      out += size;
    }
  }
};

} // namespace refract::host::n3ds
