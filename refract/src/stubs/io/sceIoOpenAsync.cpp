void sceIoOpenAsync(Implementation& implementation, psprecomp::State& state) {
  open_guest_file(implementation, state, true);
}
