#pragma once
#include "io_state.hpp"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
namespace io_state {
struct DiscEntry {
  std::filesystem::path path;
  FileView view;
  bool directory{};
  void stat(std::uint8_t *output) const {
    std::memset(output, 0, 88);
    std::uint32_t mode = directory ? 0x11ffU : 0x21ffU;
    std::memcpy(output, &mode, 4);
    if (!directory) {
      auto sector = std::uint32_t(view.base / sector_size);
      std::memcpy(output + 8, &view.size, 8);
      std::memcpy(output + 64, &sector, 4);
    }
  }
};
class DiscIndex {
  std::map<std::string, DiscEntry> entries;
  static std::string key(const std::filesystem::path &path) {
    auto value = path.lexically_normal().generic_string();
    for (auto &c : value)
      c = ascii_lower(c);
    while (value.size() > 1 && value.back() == '/')
      value.pop_back();
    return value;
  }

public:
  void load(const std::filesystem::path &root,
            const std::filesystem::path &file) {
    entries.clear();
    std::ifstream in(file);
    if (!in)
      return;
    entries.emplace(key(root), DiscEntry{root, {}, true});
    std::uint32_t sector, size;
    bool directory;
    while (in >> sector >> size >> directory && in.get() == '\t') {
      std::string name;
      if (!std::getline(in, name))
        break;
      auto path = root / name;
      entries.emplace(key(path),
                      DiscEntry{path, {sector * sector_size, size}, directory});
    }
  }
  const DiscEntry *find(const std::filesystem::path &path) const {
    if (entries.empty())
      return nullptr;
    auto it = entries.find(key(path));
    return it == entries.end() ? nullptr : &it->second;
  }
  std::vector<DiscEntry> children(const std::filesystem::path &path) const {
    std::vector<DiscEntry> result;
    auto prefix = key(path);
    if (!prefix.ends_with('/'))
      prefix += '/';
    for (auto it = entries.lower_bound(prefix);
         it != entries.end() && it->first.starts_with(prefix); ++it) {
      const auto relative = std::string_view(it->first).substr(prefix.size());
      if (!relative.empty() && relative.find('/') == std::string_view::npos)
        result.push_back(it->second);
    }
    return result;
  }
};
} // namespace io_state
