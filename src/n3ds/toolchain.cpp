#include "native/toolchain.hpp"
#include "backend.hpp"
#include "native/disc.hpp"
#include "native/process.hpp"
#include "project.hpp"
#include "target.hpp"

#include <cstdlib>

namespace psprecomp::n3ds {
namespace {
namespace fs = std::filesystem;
using native::run;
using native::save;

fs::path sdk_path(const char *variable) {
  const auto *value = std::getenv(variable);
  if (!value || !*value)
    throw std::runtime_error(std::string("set ") + variable +
                             " to use the n3ds backend");
  return fs::absolute(value);
}

std::vector<std::string> cross_make(const fs::path &project,
                                    const fs::path &sdk, const fs::path &arm,
                                    const fs::path &temp,
                                    const fs::path &support) {
  return {"make",
          "-j10",
          "-f",
          project / "refract/n3ds.mk",
          "-C",
          project,
          "DEVKITPRO=" + sdk.string(),
          "DEVKITARM=" + arm.string(),
          "SUPPORT=" + support.string(),
          "OBJDIR=" + (temp / "runtime").string()};
}

class ThreeDsToolchain final : public native::Toolchain {
public:
  void assemble(const fs::path &assembly, const fs::path &object,
                bool debug) const override {
    std::vector<std::string> command{sdk_path("DEVKITARM") /
                                         "bin/arm-none-eabi-gcc",
                                     "-march=armv6k",
                                     "-mtune=mpcore",
                                     "-mfloat-abi=hard",
                                     "-c",
                                     assembly,
                                     "-o",
                                     object};
    if (debug)
      command.emplace_back("-g");
    run(std::move(command));
  }

  void verify(const fs::path &assembly, const fs::path &support,
              const fs::path &object) const override {
    assemble(assembly, object, false);
    const auto project = fs::path(REFRACT_REFRACT_DIR).parent_path();
    auto command =
        cross_make(project, sdk_path("DEVKITPRO"), sdk_path("DEVKITARM"),
                   object.parent_path(), support);
    command.insert(command.end(),
                   {"OUT=" + object.string() + ".elf", "verify-guest"});
    run(std::move(command));
  }

  bool supports_debug_symbols() const override { return false; }
  void bundle(const native::Application &request) const override {
    const auto sdk = sdk_path("DEVKITPRO");
    const auto arm = sdk_path("DEVKITARM");
    const fs::path project = fs::path(REFRACT_REFRACT_DIR).parent_path();
    const auto output = fs::absolute(request.output).lexically_normal();
    const auto name = project_slug(output.filename().string());
    if (name != output.filename().string() || fs::exists(output))
      throw std::runtime_error(
          "choose a new output directory with a lowercase game slug");

    fs::create_directories(output.parent_path());
    const native::Temp stage(output.parent_path());
    const native::Temp temp(fs::temp_directory_path());
    const auto package = stage.dir / name;
    const auto romfs = temp.dir / "romfs";
    const auto guest = temp.dir / "guest.o";
    const auto elf = temp.dir / "game.elf";
    fs::create_directory(package);
    fs::create_directory(romfs);
    save(romfs / "guest.bin", request.guest_image);
    save(package / "game.json", request.report);
    save(temp.dir / "name.s", ".section .rodata\n.global psprism_3ds_name\n"
                              "psprism_3ds_name: .asciz \"" +
                                  name + "\"\n");
    assemble(request.assembly, guest, false);
    auto command = cross_make(project, sdk, arm, temp.dir, request.support);
    command.insert(command.end(),
                   {"OUT=" + elf.string(), "GUEST=" + guest.string(),
                    "NAME_ASM=" + (temp.dir / "name.s").string()});
    run(std::move(command));
    const auto executable = package / (name + ".3dsx");
    const auto smdh = temp.dir / "game.smdh";
    run({sdk / "tools/bin/smdhtool", "--create", name, "PSPRISM", "PSPRISM",
         sdk / "libctru/default_icon.png", smdh});
    run({sdk / "tools/bin/3dsxtool", elf, executable, "--smdh=" + smdh.string(),
         "--romfs=" + romfs.string()});
    if (!request.disc.empty()) {
      native::write_disc_index(request.disc, package / "disc-index.tsv");
      fs::copy_file(request.disc, package / "disc.iso");
    }
    fs::rename(package, output);
  }
};
} // namespace

const native::Target &target() {
  static const ThreeDsToolchain toolchain;
  static const native::Target result{"n3ds", arm11_backend(), toolchain};
  return result;
}
} // namespace psprecomp::n3ds
