#pragma once

#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <vector>

extern char **environ;

namespace psprecomp::native {
inline void run(std::vector<std::string> args,
                std::filesystem::path output = {}) {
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
    error = posix_spawnp(&pid, argv.front(), &actions, nullptr, argv.data(),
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
} // namespace psprecomp::native
