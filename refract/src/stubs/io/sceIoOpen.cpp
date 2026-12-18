static void open_guest_file(Implementation &implementation,
                            psprecomp::State &state, bool async) {
#if !defined(__PSP__)
  const auto *path = guest_string(state, state.gpr[4]);
  if (path == nullptr)
    return;
  const std::string_view psp_path(path);
  if (psp_path.empty()) {
    state.gpr[2] = io_error;
    return;
  }
  auto raw_disc = io_state::is_raw_disc_path(psp_path);
  const auto whole_disc = io_state::is_whole_disc_path(psp_path);
  auto raw_disc_view = io_state::parse_raw_disc_view(psp_path);
  if (raw_disc && !raw_disc_view) {
    state.gpr[2] = io_error;
    return;
  }
  auto resolved = raw_disc || whole_disc ? implementation.disc_image
                                         : implementation.resolve_path(path);
  const auto *indexed = implementation.disc_index.find(resolved);
  if (indexed) {
    if (indexed->directory) {
      state.gpr[2] = io_error;
      return;
    }
    raw_disc = true;
    raw_disc_view = indexed->view;
    resolved = implementation.disc_image;
  }
  if ((raw_disc || whole_disc) && host_open_flags(state.gpr[5]) != O_RDONLY) {
    state.gpr[2] = io_error;
    return;
  }
  if ((state.gpr[5] & 0x0200U) != 0) {
    std::error_code ignored;
    std::filesystem::create_directories(resolved.parent_path(), ignored);
  }
  auto descriptor = host_file::open(resolved, host_open_flags(state.gpr[5]),
                                    static_cast<int>(state.gpr[6]));
  if (descriptor >= 0 && raw_disc) {
    if (!indexed && raw_disc_view && raw_disc_view->size == 0) {
      const auto end = host_file::seek(descriptor, 0, SEEK_END);
      raw_disc_view =
          end < 0 ? std::nullopt
                  : io_state::complete_file_view(
                        *raw_disc_view, static_cast<std::uint64_t>(end));
    }
    const auto position = raw_disc_view
                              ? host_file::seek(descriptor,
                                  static_cast<host_file::Offset>(raw_disc_view->base),
                                  SEEK_SET)
                              : -1;
    if (position < 0) {
      host_file::close(descriptor);
      descriptor = -1;
    }
  }
  if (descriptor < 0) {
    state.gpr[2] = io_state::error_from_errno(errno);
  } else {
    std::lock_guard lock(implementation.io_mutex);
    const auto psp_descriptor = implementation.next_file++;
    implementation.files.emplace(psp_descriptor, descriptor);
    if (raw_disc)
      implementation.file_views.emplace(psp_descriptor, *raw_disc_view);
    if (whole_disc)
      implementation.sector_files.emplace(psp_descriptor);
    if (async)
      implementation.async_results.emplace(psp_descriptor, psp_descriptor);
    state.gpr[2] = static_cast<std::uint32_t>(psp_descriptor);
  }
  return;
#else
  (void)implementation;
  (void)async;
  state.gpr[2] = unimplemented;
#endif
}

void sceIoOpen(Implementation &implementation, psprecomp::State &state) {
  open_guest_file(implementation, state, false);
}
