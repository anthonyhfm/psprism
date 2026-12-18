#include "native/toolchain.hpp"
#include "arm64/backend.hpp"
#include "n3ds/target.hpp"
#include "native/disc.hpp"
#include "native/files.hpp"
#include "native/process.hpp"
#include "project.hpp"
#include <fstream>
#include <future>
#include <map>
#include <vector>
namespace psprecomp::macos {
using native::run;
using native::save;
using native::Temp;
namespace fs = std::filesystem;
namespace {
// Follow absolute Homebrew install names transitively. Only modify the
// staged copies, then re-sign them before sealing the application.
void bundle_libraries(const fs::path &exe, const fs::path &temp,
                      const std::string &architecture) {
  auto frameworks = exe.parent_path().parent_path() / "Frameworks";
  auto listing = temp / "dependencies";
  std::vector<fs::path> queue{exe};
  std::map<fs::path, fs::path> originals;
  std::vector<std::future<void>> pending;
  for (size_t n = 0; n < queue.size(); n++) {
    auto binary = queue[n];
    run({"/usr/bin/otool", "-arch", architecture, "-L", binary}, listing);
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
class AppleToolchain final : public native::Toolchain {
public:
  AppleToolchain(std::string architecture, fs::path runtime)
      : architecture_(std::move(architecture)), runtime_(std::move(runtime)) {}

  void assemble(const fs::path &assembly, const fs::path &object,
                bool debug) const override;
  void bundle(const native::Application &request) const override;
  bool supports_debug_symbols() const override { return true; }

private:
  std::string architecture_;
  fs::path runtime_;
};

void AppleToolchain::assemble(const fs::path &assembly, const fs::path &object,
                              bool debug) const {
  std::vector<std::string> arguments{
      "/usr/bin/xcrun", "clang", "-arch", architecture_, "-c",
      assembly,         "-o",    object};
  if (debug)
    arguments.emplace_back("-g");
  run(std::move(arguments));
}

void AppleToolchain::bundle(const native::Application &request) const {
  auto output = request.output, assembly = request.assembly;
  const auto &iso = request.disc, &dsym = request.debug_symbols;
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
    assemble(assembly, object, true);
    assembly = object;
  }
  std::vector<std::string> link{"/usr/bin/xcrun",
                                "clang++",
                                "-arch",
                                architecture_,
                                "-Oz",
                                "-Wl,-dead_strip",
                                assembly,
                                runtime_,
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
  if (request.uses_refract)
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
  if (request.uses_refract)
    bundle_libraries(exe, stage.dir, architecture_);
  save(resources / "guest.bin", request.guest_image);
  save(resources / "game.json", request.report);
  if (!iso.empty()) {
    copy.get();
    native::write_disc_index(resources / "disc.iso",
                             resources / "disc-index.tsv");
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
const native::Target &default_target() {
  static const AppleToolchain toolchain("arm64", PSPRISM_RUNTIME);
  static const native::Target target{"arm64", arm64::macho_backend(),
                                     toolchain};
  return target;
}
} // namespace psprecomp::macos

namespace psprecomp::native {
const Target &select_target(std::string_view name) {
  const auto &target = macos::default_target();
  if (name.empty() || name == target.name)
    return target;
  if (name == "n3ds")
    return n3ds::target();
  throw std::runtime_error("backend unavailable: " + std::string(name));
}
} // namespace psprecomp::native
