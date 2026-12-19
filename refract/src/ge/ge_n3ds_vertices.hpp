#pragma once

#include "ge_state.hpp"
#include "ge_vertex_decoder.hpp"
#include "host/n3ds/raw_geometry.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace refract::ge {

inline std::shared_ptr<host::n3ds::RawVertexBatch>
raw_n3ds_vertices(const State& graphics, const VertexLayout& layout,
                  std::uint32_t vertex_type, std::uint32_t primitive_type,
                  std::span<const std::uint32_t> indices,
                  const std::uint8_t* source, bool defer_strips = false) {
  using Batch = host::n3ds::RawVertexBatch;
  using Format = Batch::Format;
  using Vec = host::n3ds::VertexUniform;
  const auto& c = graphics.commands;
  if ((primitive_type != 3 && primitive_type != 4) || indices.size() < 3 ||
      indices.size() * layout.stride > host::n3ds::vertex_buffer_bytes ||
      layout.position_type == 0 || (vertex_type & 0x009c0000U) != 0 ||
      (c[0xd3] & 1U) != 0 || ((c[0x1e] & 1U) && (c[0xc0] & 3U) == 3))
    return {};

  const auto as_float = [](std::uint32_t value) {
    return std::bit_cast<float>(value << 8);
  };
  const auto rgba = [](std::uint32_t color, unsigned alpha = 255) {
    return Vec{
        float(color & 255U) / 255.0F, float((color >> 8) & 255U) / 255.0F,
        float((color >> 16) & 255U) / 255.0F, float(alpha & 255U) / 255.0F};
  };
  const auto format = [](unsigned guest_type, bool is_unsigned) {
    if (guest_type == 1)
      return is_unsigned ? Format::unsigned_byte : Format::signed_byte;
    return guest_type == 2 ? Format::signed_short : Format::floating;
  };
  const auto scale = [](unsigned type, float byte, float half) {
    return type == 1 ? byte : type == 2 ? half : 1.0F;
  };

  auto batch = std::make_shared_for_overwrite<Batch>();
  batch->stride = layout.stride;
  batch->vertex_count = indices.size();
  std::size_t next_offset = 0;
  bool layout_matches = true;
  const auto add = [&](unsigned reg, unsigned count, Format fmt,
                       std::size_t expected_offset) {
    const auto bytes = fmt == Format::floating       ? 4U
                       : fmt == Format::signed_short ? 2U
                                                     : 1U;
    next_offset = align_offset(next_offset, bytes);
    layout_matches &= next_offset == expected_offset;
    next_offset += count * bytes;
    batch->attributes[batch->attribute_count++] = {reg, count, fmt};
  };
  if (layout.weight_type) {
    batch->weight_count = layout.weight_count;
    const auto weight_format = format(layout.weight_type, true);
    add(4, std::min<std::uint32_t>(layout.weight_count, 4U), weight_format,
        layout.weight_offset);
    if (layout.weight_count > 4)
      add(5, layout.weight_count - 4, weight_format,
          layout.weight_offset + 4 * component_size(layout.weight_type));
  }
  if (layout.texture_type)
    add(2, 2, format(layout.texture_type, true), layout.texture_offset);
  if (layout.color_type >= 4) {
    batch->packed_color = layout.color_type != 7;
    add(1, batch->packed_color ? 1 : 4,
        batch->packed_color ? Format::signed_short : Format::unsigned_byte,
        layout.color_offset);
  }
  if (layout.normal_type)
    add(3, 3, format(layout.normal_type, false), layout.normal_offset);
  add(0, 3, format(layout.position_type, false), layout.position_offset);
  if (!layout_matches)
    return {};

  batch->signed_uv = layout.texture_type == 2;
  batch->signed_weights = layout.weight_type == 2;
  batch->scales = {scale(layout.position_type, 1.0F / 127, 1.0F / 32767),
                   scale(layout.normal_type, 1.0F / 128, 1.0F / 32768),
                   scale(layout.weight_type, 1.0F / 128, 1.0F / 32768),
                   scale(layout.texture_type, 1.0F / 128, 1.0F / 32768)};
  batch->uv = {as_float(c[0x48]), as_float(c[0x49]), as_float(c[0x4a]),
               as_float(c[0x4b])};
  batch->mapping = (c[0x1e] & 1U) ? c[0xc0] & 3U : 0U;
  if (batch->mapping == 1) {
    batch->projection_source = (c[0xc0] >> 8) & 3;
    const auto& m = graphics.texture_matrix;
    for (unsigned row = 0; row < 3; ++row)
      batch->texture_rows[row] = {m[row], m[3 + row], m[6 + row], m[9 + row]};
  } else if (batch->mapping == 2) {
    // The shade map uses the light direction even when the light is
    // disabled. Fold the direction normalization and UV scale into two rows.
    for (unsigned row = 0; row < 2; ++row) {
      const auto light = (c[0xc1] >> (8 * row)) & 3;
      const auto offset = 0x63 + 3 * light;
      const float x = as_float(c[offset]), y = as_float(c[offset + 1]),
                  z = as_float(c[offset + 2]);
      const float length = std::sqrt(x * x + y * y + z * z);
      const float bias = batch->uv[row] * 0.5F;
      if (length > 0) {
        const auto scale = bias / length;
        batch->texture_rows[row] = {x * scale, y * scale, z * scale, bias};
      } else {
        batch->texture_rows[row] = {0, 0, bias, bias};
      }
    }
  }
  batch->material = rgba(c[0x55], c[0x58]);
  constexpr Vec packed_divisor[] = {{1, 1.F / 32, 1.F / 2048, 0},
                                    {1, 1.F / 32, 1.F / 1024, 1.F / 32768},
                                    {1, 1.F / 16, 1.F / 256, 1.F / 4096}};
  constexpr Vec packed_period[] = {
      {32, 64, 32, 1}, {32, 32, 32, 2}, {16, 16, 16, 16}};
  constexpr Vec packed_factor[] = {
      {8, 255.F / 63, 8, 0}, {8, 8, 8, 255}, {17, 17, 17, 17}};
  if (batch->packed_color) {
    const auto type = layout.color_type - 4;
    batch->color_divisor = packed_divisor[type];
    batch->color_period = packed_period[type];
    batch->color_factor = packed_factor[type];
  }

  batch->lighting = (c[0x17] & 1U) != 0;
  if (batch->lighting || batch->needs_normal()) {
    const auto flips_normal = (c[0x51] & 1U) != 0;
    for (unsigned row = 0; row < 3; ++row) {
      const auto& world = graphics.world_matrix;
      batch->world[row] = {world[row], world[3 + row], world[6 + row],
                           world[9 + row]};
    }
    const auto flags = layout.color_type ? c[0x53] : 0U;
    batch->color_material = {float(flags & 1U), float((flags >> 1) & 1U),
                             flips_normal ? -1.0F : 1.0F,
                             layout.normal_type ? 1.0F : 0.0F};
  }
  if (batch->lighting) {
    batch->material_ambient = batch->material;
    batch->material_diffuse = rgba(c[0x56]);
    batch->light_model_ambient = rgba(c[0x5c], c[0x5d]);
    batch->emission = rgba(c[0x54], 0);
    for (unsigned light = 0; light < 4; ++light) {
      if (!(c[0x18 + light] & 1U))
        continue;
      const auto directional = ((c[0x5f + light] >> 8) & 3U) == 0;
      const auto first = light * 3;
      auto& dst = batch->lights[batch->light_count++];
      dst.position = {as_float(c[0x63 + first]), as_float(c[0x64 + first]),
                      as_float(c[0x65 + first]), directional ? 0.0F : 1.0F};
      dst.attenuation = directional ? Vec{1, 0, 0, 0}
                                    : Vec{as_float(c[0x7b + first]),
                                          as_float(c[0x7c + first]),
                                          as_float(c[0x7d + first]), 0};
      dst.ambient = rgba(c[0x8f + first], 0);
      dst.diffuse = rgba(c[0x90 + first], 0);
    }
  }

  for (unsigned bone = 0; bone < batch->weight_count; ++bone) {
    const auto* src = graphics.bone_matrices.data() + bone * 12;
    for (unsigned row = 0; row < 3; ++row)
      batch->bone_rows[row][bone] = {src[row], src[3 + row], src[6 + row],
                                     src[9 + row]};
  }
  if (defer_strips && primitive_type == 4 && (vertex_type & 0x1800U) == 0) {
    batch->vertex_count = 0;
    if (!batch->append_strip(indices.size()))
      return {};
  } else if ((vertex_type & 0x1800U) == 0) {
    batch->bytes.assign(source, source + indices.size() * layout.stride);
  } else {
    batch->bytes.resize(indices.size() * layout.stride);
    auto* out = batch->bytes.data();
    for (const auto index : indices) {
      std::memcpy(out, source + index * layout.stride, layout.stride);
      out += layout.stride;
    }
  }
  return batch;
}

} // namespace refract::ge
