#pragma once

#include "ge_command.hpp"
#include "ge_state.hpp"

#include <bit>
#include <cstdint>
#include <cstring>

namespace refract::ge {

struct DecodedCommand {
  std::uint32_t program_counter{};
  std::uint32_t instruction{};
  std::uint8_t opcode{};
  std::uint32_t argument{};
  CommandMetadata metadata{};
};

class CommandDecoder {
public:
  static constexpr DecodedCommand decode(std::uint32_t program_counter,
                                         std::uint32_t instruction) {
    const auto decoded_opcode = ge::opcode(instruction);
    return {program_counter, instruction, decoded_opcode,
            ge::argument(instruction), command_metadata(decoded_opcode)};
  }
};

// All commands enter through this small front door.  State-specific handlers
// remain separable from decoding and render submission while the legacy
// renderer is migrated incrementally.
class Interpreter {
public:
  static void record(State& state, std::uint32_t list_id,
                     std::uint32_t program_counter, std::uint32_t instruction) {
    state.commands[opcode(instruction)] = instruction;
    state.trace.record(list_id, program_counter, instruction);
  }

  static DecodedCommand accept(State& state, std::uint32_t list_id,
                               std::uint32_t program_counter,
                               std::uint32_t instruction) {
    record(state, list_id, program_counter, instruction);
    return CommandDecoder::decode(program_counter, instruction);
  }

  // The caller supplies a mapped window bounded by the stall and command
  // budget. Inspect every live word and stop before the first other opcode.
  // Traced lists must keep recording individual PCs through record().
  static unsigned data_run(State& state, std::uint8_t command,
                           const std::uint8_t* bytes, unsigned limit) {
    unsigned count = 0;
    std::uint32_t last{};
    const auto consume = [&](float* matrix, unsigned size, std::uint32_t& index) {
      for (; count < limit; ++count) {
        std::uint32_t word;
        std::memcpy(&word, bytes + 4 * count, sizeof(word));
        if (opcode(word) != command)
          break;
        if (index < size)
          matrix[index++] = std::bit_cast<float>(word << 8);
        last = word;
      }
    };
    switch (command) {
    case 0xff: {
      std::uint32_t unused{};
      consume(nullptr, 0, unused);
      break;
    }
    case 0x2b:
      consume(state.bone_matrices.data(), state.bone_matrices.size(),
              state.bone_matrix_index);
      break;
    case 0x3b:
      consume(state.world_matrix.data(), state.world_matrix.size(),
              state.world_matrix_index);
      break;
    case 0x3d:
      consume(state.view_matrix.data(), state.view_matrix.size(),
              state.view_matrix_index);
      break;
    case 0x3f:
      consume(state.projection_matrix.data(), state.projection_matrix.size(),
              state.projection_matrix_index);
      break;
    case 0x41:
      consume(state.texture_matrix.data(), state.texture_matrix.size(),
              state.texture_matrix_index);
      break;
    }
    if (count)
      state.commands[command] = last;
    return count;
  }
};

} // namespace refract::ge
