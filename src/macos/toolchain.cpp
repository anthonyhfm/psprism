#include "allegrex/ir.hpp"
#include "decrypt.hpp"
#include "emitter.hpp"
#include "iso.hpp"
#include "project.hpp"
#include <chrono>
#include <fcntl.h>
#include <fstream>
#include <future>
#include <iostream>
#include <spawn.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
namespace psprecomp::arm64 {
namespace fs = std::filesystem;
namespace {
struct Temp {
  fs::path dir;
  explicit Temp(fs::path parent) {
    auto name = (parent / "psprism-XXXXXX").string();
    if (!mkdtemp(name.data()))
      throw std::runtime_error("cannot create temporary directory");
    dir = name;
  }
  ~Temp() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};
void run(std::vector<std::string> args, fs::path output = {}) {
  std::vector<char *> argv;
  for (auto &a : args)
    argv.push_back(a.data());
  argv.push_back(nullptr);
  pid_t pid;
  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions))
    throw std::runtime_error("spawn init failed");
  int error = 0;
  if (!output.empty())
    error = posix_spawn_file_actions_addopen(
        &actions, STDOUT_FILENO, output.c_str(), O_WRONLY | O_CREAT | O_TRUNC,
        0600);
  if (!error)
    error = posix_spawn(&pid, argv.front(), &actions, nullptr, argv.data(),
                        environ);
  posix_spawn_file_actions_destroy(&actions);
  if (error)
    throw std::runtime_error("cannot launch " + args.front());
  int status;
  while (waitpid(pid, &status, 0) < 0)
    if (errno != EINTR)
      throw std::runtime_error("waitpid failed");
  if (!WIFEXITED(status) || WEXITSTATUS(status))
    throw std::runtime_error(args.front() + " failed");
}
void save(fs::path path, std::string_view bytes) {
  if (path.has_parent_path())
    fs::create_directories(path.parent_path());
  if (fs::exists(path))
    throw std::runtime_error("output already exists: " + path.string());
  std::ofstream out(path, std::ios::binary);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out << bytes;
  out.close();
}
// Follow absolute Homebrew install names transitively. Only modify the
// staged copies, then re-sign them before sealing the application.
void bundle_libraries(const fs::path &exe, const fs::path &temp) {
  auto frameworks = exe.parent_path().parent_path() / "Frameworks";
  auto listing = temp / "dependencies";
  std::vector<fs::path> queue{exe};
  std::map<fs::path, fs::path> originals;
  std::vector<std::future<void>> pending;
  for (size_t n = 0; n < queue.size(); n++) {
    auto binary = queue[n];
    run({"/usr/bin/otool", "-arch", "arm64", "-L", binary}, listing);
    std::ifstream in(listing);
    std::string line;
    std::vector<std::string> changes{"/usr/bin/install_name_tool"};
    if (n)
      changes.insert(changes.end(),
                     {"-id", "@rpath/" + binary.filename().string()});
    while (std::getline(in, line)) {
      if (!line.starts_with("\t"))
        continue;
      auto end = line.find(" (compatibility version");
      if (end == std::string::npos)
        throw std::runtime_error("unexpected otool output");
      auto path = line.substr(1, end - 1);
      if (path.starts_with("/System/") || path.starts_with("/usr/lib/"))
        continue;
      fs::path lib(path);
      if (!lib.is_absolute())
        throw std::runtime_error("unresolved library " + path);
      auto name = lib.filename();
      if (n && name == binary.filename())
        continue;
      auto copy = frameworks / name;
      auto [it, added] = originals.emplace(name, lib);
      if (added) {
        fs::create_directories(frameworks);
        fs::copy_file(lib, copy);
        fs::permissions(copy, fs::perms::owner_write, fs::perm_options::add);
        queue.push_back(copy);
      } else if (!fs::equivalent(it->second, lib))
        throw std::runtime_error("conflicting library " + path);
      changes.insert(changes.end(), {"-change", path,
                                     (n ? "@loader_path/"
                                        : "@executable_path/../Frameworks/") +
                                         name.string()});
    }
    if (changes.size() > 1) {
      changes.push_back(binary);
      // Each binary is staged once. Its install names and signature can
      // be updated while the next dependency is being inspected.
      if (pending.size() == 4) {
        pending.front().get();
        pending.erase(pending.begin());
      }
      pending.push_back(std::async(
          std::launch::async, [binary, n, changes = std::move(changes)] {
            run(changes);
            if (n)
              run({"/usr/bin/codesign", "--force", "--sign", "-", binary});
          }));
    }
  }
  for (auto &task : pending)
    task.get();
}
void bundle(const Program &p, fs::path assembly, fs::path output, fs::path iso,
            std::string report, const fs::path &dsym) {
  if (output.extension() != ".app" || fs::exists(output))
    throw std::runtime_error("choose a new .app output");
  output = fs::absolute(output);
  fs::create_directories(output.parent_path());
  Temp stage(output.parent_path());
  auto app = stage.dir / output.filename(), contents = app / "Contents",
       resources = contents / "Resources";
  auto name = project_slug(output.stem().string());
  auto exe = contents / "MacOS" / name;
  fs::create_directories(exe.parent_path());
  fs::create_directories(resources);
  // The staged copy is independent of assembly and linking. The future
  // joins before stage is destroyed, including when a tool fails.
  std::future<void> copy;
  if (!iso.empty())
    copy = std::async(std::launch::async, [iso, resources] {
      fs::copy_file(iso, resources / "disc.iso");
    });
  if (!dsym.empty()) {
    auto object = stage.dir / "guest.o";
    run({"/usr/bin/xcrun", "clang", "-arch", "arm64", "-g", "-c", assembly,
         "-o", object});
    assembly = object;
  }
  std::vector<std::string> link{"/usr/bin/xcrun",
                                "clang++",
                                "-arch",
                                "arm64",
                                "-Oz",
                                "-Wl,-dead_strip",
                                assembly,
                                PSPRISM_RUNTIME,
                                "-framework",
                                "AppKit",
                                "-framework",
                                "AudioToolbox",
                                "-framework",
                                "GameController",
                                "-framework",
                                "Metal",
                                "-framework",
                                "MetalKit",
                                "-Wl,-headerpad_max_install_names",
                                "-o",
                                exe};
#ifdef PSPRISM_AVCODEC
  if (!p.imports.empty())
    link.insert(link.end(), {PSPRISM_AVCODEC, PSPRISM_AVUTIL, PSPRISM_SWSCALE});
#endif
  if (dsym.empty())
    link.push_back("-Wl,-S");
  run(link);
  if (!dsym.empty()) {
    if (dsym.has_parent_path())
      fs::create_directories(dsym.parent_path());
    run({"/usr/bin/xcrun", "dsymutil", exe, "-o", dsym});
    run({"/usr/bin/xcrun", "strip", "-S", exe});
  }
  if (!p.imports.empty())
    bundle_libraries(exe, stage.dir);
  save(resources / "guest.bin",
       {reinterpret_cast<const char *>(p.ram.data()), p.ram.size()});
  save(resources / "game.json", report);
  if (!iso.empty()) {
    copy.get();
    IsoImage disc(resources / "disc.iso");
    std::ostringstream index;
    for (auto &e : disc.entries()) {
      auto path = e.path.generic_string();
      if (path.find_first_of("\r\n\t") != std::string::npos)
        throw std::runtime_error("invalid ISO path");
      index << e.extent << " " << e.size << " " << e.directory << '\t' << path
            << '\n';
    }
    save(resources / "disc-index.tsv", index.str());
  }
  save(contents / "Info.plist",
       "<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist "
       "version=\"1.0\"><dict><key>CFBundleExecutable</key><string>" +
           name +
           "</string><key>CFBundleIdentifier</key><string>org.psprism.native." +
           name +
           "</"
           "string><key>CFBundlePackageType</key><string>APPL</string></dict></"
           "plist>");
  run({"/usr/bin/codesign", "--force", "--sign", "-", app});
  run({"/usr/bin/codesign", "--verify", "--deep", "--strict", app});
  fs::rename(app, output);
}
} // namespace
int command(int argc, char **argv) {
  if (argc < 3)
    throw std::runtime_error("missing input");
  auto start = std::chrono::steady_clock::now();
  std::string mode = argv[1], backend = "arm64";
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
  if (!dsym.empty() && (mode != "compile" || backend != "arm64" ||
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
  if (backend == "cpp" && mode == "compile") {
    if (output.extension() != ".cpp" || fs::exists(output))
      throw std::runtime_error("cpp backend requires a new .cpp output");
    emit_cpp(image, output, hints.empty() ? nullptr : &code_map);
    return 0;
  }
  if (backend != "arm64")
    throw std::runtime_error("invalid backend");
  Program p(image);
  // Add scheduling boundaries without removing any legal indirect targets.
  for (auto &entries : {&code_map.function_starts, &code_map.block_entries}) {
    for (auto offset : *entries) {
      if (auto it = p.code.find(p.base + offset); it != p.code.end())
        it->second.block = true;
    }
  }
  size_t tables = 2 * p.code.size(), blocks = 0;
  for (auto r : p.ranges)
    tables += 4 * ((r.end - r.begin + 127) / 128);
  for (auto &[pc, i] : p.code)
    blocks += i.block;
  auto file = temp.dir / "guest.s";
  std::ofstream stream(file);
  stream.exceptions(std::ios::failbit | std::ios::badbit);
  auto errors = emit(p, stream);
  stream << ".const\n.p2align 2\n.globl _psprism_image\n_psprism_image:\n.long "
         << p.base << "," << p.entry << "," << p.gp << "," << p.data_offset
         << "," << p.ram.size() << "\n";
  stream << ".text\n.p2align 2\n.globl _psprism_start\n_psprism_start:\n";
  if (!p.imports.empty())
    stream << "movz w2,#" << (image.memory_size() & 65535) << "\nmovk w2,#"
           << (image.memory_size() >> 16) << ",lsl #16\nb _refract_start\n";
  else
    stream << "mov w0,#-1\nret\n";
  stream.close();
  std::ostringstream json;
  json << "{\"base\":" << p.base << ",\"entry\":" << p.entry
       << ",\"gp\":" << p.gp << ",\"instructions\":" << p.code.size()
       << ",\"blocks\":" << blocks << ",\"table_payload_bytes\":" << tables
       << ",\"guest_bytes\":" << p.ram.size()
       << ",\"assembly_bytes\":" << fs::file_size(file)
       << ",\"relocations\":" << image.relocations.size()
       << ",\"imports\":" << image.imports.size()
       << ",\"unknown_imports\":" << p.unknown << ",\"unsupported\":{";
  bool first = true;
  for (auto &[name, count] : errors) {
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
  if (!errors.empty()) {
    if (mode == "analyze" || mode == "benchmark")
      return 0;
    throw std::runtime_error("unsupported native operations");
  }
  if (!assembly.empty()) {
    fs::create_directories(assembly);
    fs::copy_file(file, assembly / "guest.s");
    file = fs::absolute(assembly / "guest.s");
  }
  if (mode == "compile") {
    bundle(p, file, output, iso, json.str(), dsym);
    std::cout << "app=" << output << " build_ms="
              << std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - start)
                     .count()
              << '\n';
  }
  if (mode == "verify")
    run({"/usr/bin/xcrun", "clang", "-arch", "arm64", "-c", file, "-o",
         temp.dir / "guest.o"});
  if (!map.empty()) {
    std::ostringstream m;
    m << "{";
    first = true;
    for (auto &[pc, i] : p.code) {
      m << (first ? "" : ",") << '"' << pc << "\":\"Lpc" << pc << "\"";
      first = false;
    }
    m << "}\n";
    save(map, m.str());
  }
  return 0;
}
} // namespace psprecomp::arm64
