void sceIoWrite(Implementation& implementation, psprecomp::State& state) {
#if !defined(__PSP__)
  const auto descriptor =
      implementation.descriptor(static_cast<int>(state.gpr[4]));
  const auto size = static_cast<std::size_t>(state.gpr[6]);
  if (descriptor < 0 || !psprecomp::address_ok(state, state.gpr[5], size)) {
    state.gpr[2] = io_error;
    return;
  }
  const auto* buffer = psprecomp::mapped_address(state, state.gpr[5], size);
#ifdef __3DS__
  // The lower screen belongs to Refract. Keep both guest debug streams
  // in the same log as the runtime, including writes to stdout.
  if (descriptor == 1 || descriptor == 2) {
    state.gpr[2] = static_cast<std::uint32_t>(std::fwrite(buffer, 1, size, stderr));
    return;
  }
#endif
  const auto result = host_file::write(descriptor, buffer, size);
  state.gpr[2] = result < 0 ? io_error : static_cast<std::uint32_t>(result);
  return;
#else
  (void)implementation;
  state.gpr[2] = unimplemented;
#endif
}
