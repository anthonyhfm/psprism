#include "allegrex/ir.hpp"
#include "decrypt.hpp"
#include "emitter.hpp"
#include "iso.hpp"
#include "native/backend.hpp"
#include "native/files.hpp"
#include "native/toolchain.hpp"
#include "project.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <sstream>

namespace psprecomp::native {
int command(int argc, char **argv) {
  if (argc < 3)
    throw std::runtime_error("missing input");
  auto start = std::chrono::steady_clock::now();
  const std::string_view mode = argv[1];
  std::string_view backend;
  fs::path input = argv[2], output, assembly, map, report, hints, dsym;
  for (int k = 3; k < argc; k += 2) {
    std::string arg = argv[k];
    if (k + 1 >= argc)
      throw std::runtime_error("missing value for " + arg);
    auto value = argv[k + 1];
    if (arg == "-o")
      output = value;
    else if (arg == "--emit-asm")
      assembly = value;
    else if (arg == "--dsym")
      dsym = value;
    else if (arg == "--code-map")
      hints = value;
    else if (arg == "--emit-map")
      map = value;
    else if (arg == "--report")
      report = value;
    else if (arg == "--backend")
      backend = value;
    else
      throw std::runtime_error("unknown option " + arg);
  }
  if (mode == "compile" && output.empty())
    throw std::runtime_error("compile requires -o");
  const bool cpp_export = backend == "cpp" && mode == "compile";
  const auto *target = cpp_export ? nullptr : &select_target(backend);
  if (!dsym.empty() && (mode != "compile" || !target ||
                        !target->toolchain.supports_debug_symbols() ||
                        assembly.empty() || fs::exists(dsym)))
    throw std::runtime_error(
        "--dsym requires a new path and native compile with --emit-asm");
  Temp temp(fs::temp_directory_path());
  auto info = inspect_source(input);
  fs::path elf = input, iso;
  if (info.kind == InputKind::iso || info.executable_encrypted) {
    std::vector<uint8_t> data;
    if (info.kind == InputKind::iso) {
      iso = input;
      data = IsoImage(input).read(info.executable_path);
    } else {
      std::ifstream in(input, std::ios::binary);
      data.assign(std::istreambuf_iterator<char>(in), {});
    }
    if (is_encrypted_psp_data(data))
      data = decrypt_psp_executable(data).bytes;
    elf = temp.dir / "game.elf";
    save(elf, {reinterpret_cast<const char *>(data.data()), data.size()});
  }
  auto image = load_elf(elf);
  auto code_map = hints.empty() ? CodeMap{} : load_code_map(hints);
  if (cpp_export) {
    if (output.extension() != ".cpp" || fs::exists(output))
      throw std::runtime_error("cpp backend requires a new .cpp output");
    emit_cpp(image, output, hints.empty() ? nullptr : &code_map);
    return 0;
  }
  const auto &emitter = target->backend;
  const auto &toolchain = target->toolchain;
  allegrex::Program p(image);
  // Add scheduling boundaries without removing any legal indirect targets.
  for (auto &entries : {&code_map.function_starts, &code_map.block_entries}) {
    for (auto offset : *entries) {
      if (auto it = p.code.find(p.base + offset); it != p.code.end())
        it->second.block = true;
    }
  }
  const auto blocks =
      std::count_if(p.code.begin(), p.code.end(),
                    [](const auto &entry) { return entry.second.block; });
  auto file = temp.dir / "guest.s";
  const auto support = temp.dir / "support";
  std::ofstream stream(file);
  stream.exceptions(std::ios::failbit | std::ios::badbit);
  auto emission = emitter.emit(p, stream, support);
  stream.close();
  std::ostringstream json;
  json << "{\"base\":" << p.base << ",\"entry\":" << p.entry
       << ",\"gp\":" << p.gp << ",\"instructions\":" << p.code.size()
       << ",\"blocks\":" << blocks
       << ",\"table_payload_bytes\":" << emission.table_payload_bytes
       << ",\"guest_bytes\":" << p.ram.size()
       << ",\"assembly_bytes\":" << fs::file_size(file)
       << ",\"relocations\":" << image.relocations.size()
       << ",\"imports\":" << image.imports.size()
       << ",\"unknown_imports\":" << p.unknown << ",\"unsupported\":{";
  bool first = true;
  for (auto &[name, count] : emission.unsupported) {
    json << (first ? "" : ",") << '"' << name << "\":" << count;
    first = false;
  }
  json << "}}\n";
  std::cout << json.str() << std::flush;
  if (!report.empty())
    save(report, json.str());
  if (mode == "benchmark")
    std::cout << "frontend_and_emission_ms="
              << std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - start)
                     .count()
              << '\n';
  if (!emission.unsupported.empty()) {
    if (mode == "analyze" || mode == "benchmark")
      return 0;
    throw std::runtime_error("unsupported native operations");
  }
  if (!assembly.empty()) {
    fs::create_directories(assembly);
    fs::copy_file(file, assembly / "guest.s");
    file = fs::absolute(assembly / "guest.s");
    if (fs::exists(support))
      fs::copy(support, assembly / "support", fs::copy_options::recursive);
  }
  if (mode == "compile") {
    const auto metadata = json.str();
    toolchain.bundle(
        {file,
         support,
         output,
         iso,
         dsym,
         {reinterpret_cast<const char *>(p.ram.data()), p.ram.size()},
         metadata,
         !p.imports.empty()});
    std::cout << "app=" << output << " build_ms="
              << std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - start)
                     .count()
              << '\n';
  }
  if (mode == "verify")
    toolchain.verify(file, support, temp.dir / "guest.o");
  if (!map.empty()) {
    std::ostringstream m;
    m << "{";
    first = true;
    for (auto &[pc, i] : p.code) {
      m << (first ? "" : ",") << '"' << pc << "\":\"" << emitter.label(pc)
        << "\"";
      first = false;
    }
    m << "}\n";
    save(map, m.str());
  }
  return 0;
}
} // namespace psprecomp::native
