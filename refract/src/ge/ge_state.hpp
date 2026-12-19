#pragma once

#include "ge_trace.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

namespace refract::ge {

inline constexpr std::size_t context_word_count = 512U;

struct DecodedTexture {
  std::shared_ptr<std::vector<std::uint8_t>> pixels;
  std::uint32_t width{};
  std::uint32_t height{};
  std::uint32_t address{};
  std::uint32_t buffer_width{};
  std::uint32_t format{};
  std::uint32_t mipmap_level{};
  std::uint64_t content_hash{};
};

using TextureKey = std::array<std::uint32_t, 12>;

#ifdef __3DS__
extern "C" bool psprism_arm11_equal(const void*, const void*, std::size_t);
#endif

inline bool same_bytes(const std::uint8_t* a, const std::uint8_t* b, std::size_t size) {
#ifdef __3DS__
  return psprism_arm11_equal(a, b, size);
#else
  return !size || std::memcmp(a, b, size) == 0;
#endif
}

// CLUT loads can be shorter than the full palette. Only indices reachable
// from this texel format can invalidate an otherwise unchanged texture.
inline std::span<const std::uint8_t> texture_palette_bytes(
    const std::array<std::uint8_t, 1024>& clut, std::uint32_t format,
    std::uint32_t mode) {
  if (format < 4 || format > 7)
    return {};
  constexpr std::uint32_t max_texel[]{15, 255, 65535, 0xffffffffU};
  const auto stride = (mode & 3U) == 3U ? 4U : 2U;
  const auto limit = 1024U / stride - 1U;
  const auto shift = (mode >> 2) & 31U;
  const auto mask = (mode >> 8) & 255U;
  const auto first = ((mode >> 16) << 4) & limit;
  const auto last = first | ((max_texel[format - 4] >> shift) & mask);
  return {clut.data() + first * stride, (last - first + 1U) * stride};
}

struct TextureKeyHash {
  std::size_t operator()(const TextureKey& key) const noexcept {
    // Keep the table hash native-sized on ARM11. Equality uses all 12 words.
    std::size_t hash = sizeof(std::size_t) == 4 ? 0x811c9dc5U : 0xcbf29ce484222325ULL;
    constexpr std::size_t prime = sizeof(std::size_t) == 4 ? 0x01000193U : 0x100000001b3ULL;
    for (const auto value : key) {
      hash ^= value;
      hash *= prime;
    }
    return static_cast<std::size_t>(hash);
  }
};

class DecodedTextureCache {
  struct Entry {
    DecodedTexture texture;
    std::vector<std::uint8_t> source;
    std::vector<std::uint8_t> palette;
    std::uint64_t last_used{};
    std::uint64_t checked_in{};

    std::size_t cost() const {
      return texture.pixels->size() + source.size() + palette.size();
    }
  };

  static constexpr std::size_t byte_limit = 4U << 20;
  static constexpr std::size_t entry_limit = 128;
  std::unordered_map<TextureKey, Entry, TextureKeyHash> entries_;
  std::size_t bytes_{};
  std::uint64_t clock_{};
  std::uint64_t source_epoch_{};

public:
  // Only the synchronous GE interpreter opts in. A LOADCLUT can change the
  // active palette without modifying texture RAM. Revalidate the source at
  // every list entry (including stall resumes) and after GE block transfers.
  void begin_source_epoch() { ++source_epoch_; }

  const DecodedTexture* find(const TextureKey& key,
                             std::span<const std::uint8_t> source,
                             std::span<const std::uint8_t> palette) {
    auto entry = entries_.find(key);
    if (entry == entries_.end() ||
        source.size() != entry->second.source.size() ||
        ((!source_epoch_ || entry->second.checked_in != source_epoch_) &&
         !same_bytes(source.data(), entry->second.source.data(), source.size())) ||
        palette.size() != entry->second.palette.size() ||
        !same_bytes(palette.data(), entry->second.palette.data(), palette.size()))
      return nullptr;
    entry->second.last_used = ++clock_;
    entry->second.checked_in = source_epoch_;
    return &entry->second.texture;
  }

  void insert(const TextureKey& key, const DecodedTexture& texture,
              std::span<const std::uint8_t> source,
              std::span<const std::uint8_t> palette) {
    const auto cost = texture.pixels->size() + source.size() + palette.size();
    if (cost > byte_limit)
      return;
    if (auto old = entries_.find(key); old != entries_.end()) {
      bytes_ -= old->second.cost();
      entries_.erase(old);
    }
    while (entries_.size() >= entry_limit || bytes_ + cost > byte_limit) {
      auto oldest = std::min_element(entries_.begin(), entries_.end(),
                                    [](const auto& a, const auto& b) {
                                      return a.second.last_used < b.second.last_used;
                                    });
      bytes_ -= oldest->second.cost();
      entries_.erase(oldest);
    }
    entries_.emplace(key, Entry{texture, {source.begin(), source.end()},
                                {palette.begin(), palette.end()}, ++clock_, source_epoch_});
    bytes_ += cost;
  }

  void clear() {
    entries_.clear();
    bytes_ = 0;
    clock_ = 0;
    source_epoch_ = 0;
  }
};

struct State {
  std::mutex mutex;
  std::array<std::uint32_t, 256> commands{};
  std::uint32_t vertex_address{};
  std::uint32_t index_address{};
  std::uint32_t offset_address{};
  std::array<float, 12> world_matrix{};
  std::array<float, 12> view_matrix{};
  std::array<float, 16> projection_matrix{};
  std::array<float, 12> texture_matrix{};
  std::array<float, 96> bone_matrices{};
  std::array<std::uint8_t, 1024> clut{};
  std::uint32_t world_matrix_index{};
  std::uint32_t view_matrix_index{};
  std::uint32_t projection_matrix_index{};
  std::uint32_t texture_matrix_index{};
  std::uint32_t bone_matrix_index{};
  std::uint32_t address_translation_width{};
  std::uint64_t texture_generation{};
  DecodedTextureCache texture_cache;
  Trace trace;

  void reset() {
    commands.fill(0U);
    vertex_address = 0U;
    index_address = 0U;
    offset_address = 0U;
    world_matrix.fill(0.0F);
    view_matrix.fill(0.0F);
    projection_matrix.fill(0.0F);
    texture_matrix.fill(0.0F);
    bone_matrices.fill(0.0F);
    clut.fill(0U);
    world_matrix_index = 0U;
    view_matrix_index = 0U;
    projection_matrix_index = 0U;
    texture_matrix_index = 0U;
    bone_matrix_index = 0U;
    address_translation_width = 0U;
    texture_generation = 0U;
    texture_cache.clear();
    trace.clear();
  }

  std::uint32_t read_command(std::uint32_t command) const {
    if (command >= commands.size()) return 0U;
    auto value = commands[command];
    switch (command) {
    case 0x2bU:
    case 0x3bU:
    case 0x3dU:
    case 0x3fU: value &= 0xff000000U; break;
    case 0x41U: value &= 0xff000000U; break;
    case 0x2aU: value &= 0xff00007fU; break;
    case 0x3aU:
    case 0x3cU:
    case 0x3eU: value &= 0xff00000fU; break;
    case 0x40U: value &= 0xff00000fU; break;
    default: break;
    }
    return value;
  }

  void save(std::span<std::uint32_t, context_word_count> output) const {
    std::fill(output.begin(), output.end(), 0U);
    std::copy(commands.begin(), commands.end(), output.begin());
    auto cursor = output.begin() + commands.size();
    auto store_floats = [&](const auto& values) {
      for (const auto value : values) *cursor++ = std::bit_cast<std::uint32_t>(value);
    };
    store_floats(world_matrix);
    store_floats(view_matrix);
    store_floats(projection_matrix);
    store_floats(texture_matrix);
    store_floats(bone_matrices);
    *cursor++ = vertex_address;
    *cursor++ = index_address;
    *cursor++ = offset_address;
    *cursor++ = world_matrix_index;
    *cursor++ = view_matrix_index;
    *cursor++ = projection_matrix_index;
    *cursor++ = texture_matrix_index;
    *cursor++ = bone_matrix_index;
    *cursor = address_translation_width;
  }

  void restore(std::span<const std::uint32_t, context_word_count> input) {
    std::copy_n(input.begin(), commands.size(), commands.begin());
    auto cursor = input.begin() + commands.size();
    auto load_floats = [&](auto& values) {
      for (auto& value : values) value = std::bit_cast<float>(*cursor++);
    };
    load_floats(world_matrix);
    load_floats(view_matrix);
    load_floats(projection_matrix);
    load_floats(texture_matrix);
    load_floats(bone_matrices);
    vertex_address = *cursor++;
    index_address = *cursor++;
    offset_address = *cursor++;
    world_matrix_index = *cursor++;
    view_matrix_index = *cursor++;
    projection_matrix_index = *cursor++;
    texture_matrix_index = *cursor++;
    bone_matrix_index = *cursor++;
    address_translation_width = *cursor;
    ++texture_generation;
    texture_cache.clear();
  }
};

} // namespace refract::ge
