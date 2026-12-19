#if !defined(__PSP__)
void execute_ge_list(Implementation& implementation, psprecomp::State& state,
                     int list_id, std::uint32_t start_address,
                     std::uint32_t stall_address,
                     std::uint32_t callback_id) {
  using namespace refract::ge;
  const auto submission = implementation.submitted_ge_lists++;
  struct PendingCallback {
    std::uint32_t entry;
    std::uint32_t command_argument;
    std::uint32_t common_argument;
  };
  std::vector<PendingCallback> pending_callbacks;
  {
    std::lock_guard graphics_lock(implementation.graphics.mutex);
    auto& graphics = implementation.graphics;
    implementation.ge_backend->begin_frame();
    std::array<std::uint32_t, 256> commands{};
    const bool log_commands = implementation.verbose && submission < 8U;
    auto* queued_list = implementation.ge_scheduler.find(list_id);
    if (queued_list == nullptr) {
      implementation.ge_backend->end_frame();
      return;
    }
    implementation.ge_scheduler.begin(list_id);
    auto& list = *queued_list;
    auto& call_stack = list.call_stack;
    call_stack.reserve(64U);
    std::unordered_map<TextureKey, DecodedTexture, TextureKeyHash>
        texture_cache;
    texture_cache.reserve(64U);
    std::vector<std::uint32_t> vertex_indices;
    vertex_indices.reserve(4096U);
    auto program_counter = start_address;
    std::uint32_t words{};
    std::uint32_t primitives{};
    std::uint32_t submitted_primitives{};
    std::uint32_t invalid_layouts{};
    std::uint32_t invalid_indices{};
    std::uint32_t invalid_vertices{};
    std::uint32_t last_render_target{};
    bool ended{};
    bool stalled{};
    // CALLed display-list fragments count toward this guard as well. Large
    // games can legitimately execute well beyond 64K words before END.
    constexpr std::uint32_t max_ge_command_words = 1U << 20U;
#ifdef __3DS__
    const bool profiling_ge = ge::probe::active();
    graphics.texture_cache.begin_source_epoch();
    // Consecutive PRIMs cannot change matrices, textures, uniforms or targets.
    // Keep ownership here until a boundary, so the renderer only sees complete
    // immutable packets. Stalls, end-of-list and invalid commands flush too.
    std::shared_ptr<host::n3ds::RawVertexBatch> strip;
    std::uint32_t strip_address{};
    const std::uint8_t* strip_source{};
    ge::DrawPacket strip_packet;
    const auto flush_strip = [&] {
      if (strip) {
        const auto start = implementation.vertex_profile.enabled
                               ? svcGetSystemTick() : 0;
        const auto bytes = strip->source_count * strip->stride;
        strip->bytes.assign(strip_source, strip_source + bytes);
        if (start)
          implementation.vertex_profile.raw(0, svcGetSystemTick() - start);
        implementation.ge_backend->submit(std::move(strip_packet));
        strip.reset();
      }
    };
    {
    ge::probe::Scope ge_commands(ge::probe::commands, profiling_ge);
#endif
    for (; words < max_ge_command_words; ++words) {
      if (stall_address != 0U &&
          psprecomp::canonical_address(program_counter) ==
              psprecomp::canonical_address(stall_address)) {
        stalled = true;
        break;
      }
#ifdef __3DS__
      const auto decode_start = profiling_ge ? ge::probe::sample_fetch() : 0;
#endif
      const auto* pointer =
          psprecomp::mapped_address(state, program_counter, 4U);
      if (pointer == nullptr) break;
      std::uint32_t instruction{};
      std::memcpy(&instruction, pointer, sizeof(instruction));
      ge::Interpreter::record(graphics, static_cast<std::uint32_t>(list_id),
                              program_counter, instruction);
      const auto command = ge::opcode(instruction);
      const auto argument = ge::argument(instruction);
#ifdef __3DS__
      ge::probe::finish_fetch(decode_start);
#endif
      const auto next = program_counter + 4U;
      if (log_commands)
        ++commands[command];
#ifdef __3DS__
      if (strip && command != 0x04U)
        flush_strip();
      if ((command == 0xff || command == 0x2b ||
           (command >= 0x3b && command <= 0x41 && (command & 1))) &&
          !graphics.trace.enabled() && !log_commands) {
        auto limit = std::min<std::uint32_t>(32U, max_ge_command_words - words);
        if (stall_address)
          limit = std::min(limit, psprecomp::canonical_address(
                                      stall_address - program_counter) / 4U);
        if (const auto* window =
                psprecomp::mapped_address(state, program_counter, 4U * limit)) {
          if (const auto count =
                  ge::Interpreter::data_run(graphics, command, window, limit)) {
            if (profiling_ge)
              ge::probe::words += count - 1;
            words += count - 1;
            program_counter += count * 4U;
            continue;
          }
        }
      }
#endif
      const auto relative_address = [&](std::uint32_t value) {
        const auto base = (graphics.commands[0x10U] & 0x000f0000U) << 8U;
        return (graphics.offset_address + (base | value)) & 0x0fffffffU;
      };
      if (command == 0x01U) {
        graphics.vertex_address = relative_address(argument);
      } else if (command == 0x02U) {
        graphics.index_address = relative_address(argument);
      } else if (command == 0x3aU) {
        graphics.world_matrix_index = argument & 0xfU;
      } else if (command == 0x3bU) {
        if (graphics.world_matrix_index < graphics.world_matrix.size())
          graphics.world_matrix[graphics.world_matrix_index++] =
              float24(argument);
      } else if (command == 0x3cU) {
        graphics.view_matrix_index = argument & 0xfU;
      } else if (command == 0x3dU) {
        if (graphics.view_matrix_index < graphics.view_matrix.size())
          graphics.view_matrix[graphics.view_matrix_index++] =
              float24(argument);
      } else if (command == 0x3eU) {
        graphics.projection_matrix_index = argument & 0xfU;
      } else if (command == 0x3fU) {
        if (graphics.projection_matrix_index <
            graphics.projection_matrix.size())
          graphics.projection_matrix[graphics.projection_matrix_index++] =
              float24(argument);
      } else if (command == 0x40U) {
        graphics.texture_matrix_index = argument & 0xfU;
      } else if (command == 0x41U) {
        if (graphics.texture_matrix_index < graphics.texture_matrix.size())
          graphics.texture_matrix[graphics.texture_matrix_index++] =
              float24(argument);
      } else if (command == 0x2aU) {
        graphics.bone_matrix_index = argument & 0x7fU;
      } else if (command == 0x2bU) {
        if (graphics.bone_matrix_index < graphics.bone_matrices.size())
          graphics.bone_matrices[graphics.bone_matrix_index++] =
              float24(argument);
      } else if (command == 0xc4U) {
        // LOADCLUT copies palette data into GE-internal storage.  Later
        // texture draws keep using that copy even when the source address
        // changes, so decoding directly from CLUTADDR is not equivalent.
        const auto clut_address =
            (graphics.commands[0xb0U] & 0x00fffff0U) |
            ((graphics.commands[0xb1U] << 8U) & 0x0f000000U);
        const auto requested_blocks =
            (argument & 0x7fU) == 0x40U ? 0x40U : argument & 0x3fU;
        const auto clut_bytes = std::min<std::size_t>(
            requested_blocks * 32U, graphics.clut.size());
        if (const auto* source =
                psprecomp::mapped_address(state, clut_address, clut_bytes)) {
          if (!ge::same_bytes(source, graphics.clut.data(), clut_bytes)) {
            std::copy_n(source, clut_bytes, graphics.clut.begin());
            ++graphics.texture_generation;
            texture_cache.clear();
          }
        }
      } else if (command == 0x04U) {
#ifdef __3DS__
        ge::probe::Scope primitive_time(ge::probe::prim, profiling_ge);
#endif
        const auto primitive_type = (argument >> 16U) & 7U;
        const auto vertex_count = argument & 0xffffU;
        const auto vertex_type = graphics.commands[0x12U] & 0x00ffffffU;
#ifdef __3DS__
        if (profiling_ge)
          ge::probe::format(vertex_type, (graphics.commands[0x17U] & 1U) |
                            ((graphics.commands[0xc0U] & 3U) << 1U) |
                            (primitive_type << 3U), vertex_count);
        if (strip) {
          if (primitive_type == 4 && vertex_count >= 3) {
            const auto bytes = vertex_count * strip->stride;
            const auto span = (strip->source_count + vertex_count) * strip->stride;
            const auto start = implementation.vertex_profile.enabled
                                   ? svcGetSystemTick() : 0;
            if (psprecomp::mapped_address(state, strip_address, span) &&
                strip->append_strip(vertex_count)) {
              if (start)
                implementation.vertex_profile.raw(
                    vertex_count, svcGetSystemTick() - start);
              ++primitives;
              graphics.vertex_address += bytes;
              program_counter = next;
              continue;
            }
          }
          flush_strip();
        }
#endif
        if (implementation.verbose && submission < 2U &&
            primitives < 32U) {
          std::fprintf(
              stderr,
              "[psprism:ge] prim=%u type=%u count=%u vtype=%06x "
              "vaddr=%08x iaddr=%08x tex=%u texaddr=%06x "
              "texbuf=%06x texsize=%06x texfmt=%u texmode=%06x "
              "depth=%u/%u/%u blend=%u/%03x clear=%06x "
              "cull=%u/%u texfunc=%06x wrap=%06x "
              "color=%u/%u/%06x/%06x alpha=%u/%u/%02x/%02x\n",
              primitives, primitive_type, vertex_count, vertex_type,
              graphics.vertex_address, graphics.index_address,
              graphics.commands[0x1eU] & 1U,
              graphics.commands[0xa0U] & 0x00ffffffU,
              graphics.commands[0xa8U] & 0x00ffffffU,
              graphics.commands[0xb8U] & 0x00ffffffU,
              graphics.commands[0xc3U] & 0xfU,
              graphics.commands[0xc2U] & 0x00ffffffU,
              graphics.commands[0x23U] & 1U,
              (graphics.commands[0xe7U] & 1U) == 0,
              graphics.commands[0xdeU] & 7U, graphics.commands[0x21U] & 1U,
              graphics.commands[0xdfU] & 0xfffU,
              graphics.commands[0xd3U] & 0x00ffffffU,
              graphics.commands[0x1dU] & 1U, graphics.commands[0x9bU] & 1U,
              graphics.commands[0xc9U] & 0x00ffffffU,
              graphics.commands[0xc7U] & 0x00ffffffU,
              graphics.commands[0x27U] & 1U,
              graphics.commands[0xd8U] & 3U,
              graphics.commands[0xd9U] & 0x00ffffffU,
              graphics.commands[0xdaU] & 0x00ffffffU,
              graphics.commands[0x22U] & 1U,
              graphics.commands[0xdbU] & 7U,
              (graphics.commands[0xdbU] >> 8U) & 0xffU,
              (graphics.commands[0xdbU] >> 16U) & 0xffU);
        }
        const auto layout = ge::VertexDecoder::layout(vertex_type);
        const auto index_type = (vertex_type >> 11U) & 3U;
        const auto framebuffer_stride =
            graphics.commands[0x9dU] & 0x7fcU;
        const auto scissor_left = graphics.commands[0xd4U] & 0x3ffU;
        const auto scissor_top =
            (graphics.commands[0xd4U] >> 10U) & 0x3ffU;
        const auto scissor_right =
            (graphics.commands[0xd5U] & 0x3ffU) + 1U;
        const auto scissor_bottom =
            ((graphics.commands[0xd5U] >> 10U) & 0x3ffU) + 1U;
        constexpr std::uint32_t display_width = 480U;
        constexpr std::uint32_t display_height = 272U;
        // Small-stride framebuffers are normally texture-sized render
        // targets.  Games can leave the display scissor active while
        // clearing them, so the scissor must not inflate a 64x64 target to
        // 480x272 (Daxter's character-shadow mask does exactly this).
        const auto offscreen_target =
            framebuffer_stride != 0U && framebuffer_stride < display_width;
        const auto render_target_width = std::clamp<std::uint32_t>(
            offscreen_target ? framebuffer_stride
                             : std::max(framebuffer_stride, scissor_right),
            1U, 1024U);
        // A narrow scissor clips draws inside a display framebuffer; it does
        // not redefine that framebuffer's coordinate system.  Keep standard
        // PSP display targets at least 272 pixels tall while still allowing
        // genuinely smaller off-screen targets.
        const auto render_target_height = offscreen_target
                                              ? std::clamp<std::uint32_t>(scissor_bottom, 1U,
                                                           framebuffer_stride)
                                              : std::clamp<std::uint32_t>(
                                                    std::max(scissor_bottom,
                                                             display_height),
                                                    1U, 1024U);
        if (layout.stride != 0 && primitive_type <= 6U) {
          const auto index_size = ge::component_size(index_type);
          const auto index_byte_count =
              static_cast<std::size_t>(vertex_count) * index_size;
          vertex_indices.resize(vertex_count);
          bool indices_valid = true;
          std::uint32_t maximum_index{};
          if (index_type == 0) {
            for (std::uint32_t index = 0; index < vertex_count; ++index)
              vertex_indices[index] = index;
            maximum_index = vertex_count == 0 ? 0U : vertex_count - 1U;
          } else if (const auto* indices = psprecomp::mapped_address(
                         state, graphics.index_address, index_byte_count)) {
            for (std::uint32_t index = 0; index < vertex_count; ++index) {
              std::uint32_t decoded_index{};
              if (index_type == 1U) {
                decoded_index = indices[index];
              } else if (index_type == 2U) {
                std::uint16_t value{};
                std::memcpy(&value, indices + index * 2U, sizeof(value));
                decoded_index = value;
              } else {
                std::memcpy(&decoded_index, indices + index * 4U,
                            sizeof(decoded_index));
              }
              vertex_indices[index] = decoded_index;
              maximum_index = std::max(maximum_index, decoded_index);
            }
          } else {
            indices_valid = false;
          }
          const auto vertex_byte_count =
              (static_cast<std::size_t>(maximum_index) + 1U) * layout.stride;
          if (indices_valid) {
            if (const auto* source = psprecomp::mapped_address(
                    state, graphics.vertex_address, vertex_byte_count)) {
              std::vector<host::GeometryVertex> vertices;
              const auto maximum_mip =
                  (graphics.commands[0xc2U] >> 16U) & 7U;
              const auto mip_mode = graphics.commands[0xc8U] & 3U;
              const auto mip_bias = static_cast<std::int8_t>(
                  graphics.commands[0xc8U] >> 16U);
              const auto selected_mip =
                  mip_mode == 1U || mip_mode == 3U
                      ? std::min<std::uint32_t>(
                            maximum_mip,
                            static_cast<std::uint32_t>(
                                std::max<int>(mip_bias, 0) / 16))
                      : 0U;
              const TextureKey texture_key{
                  graphics.commands[0x1eU], graphics.commands[0xc2U],
                  graphics.commands[0xc3U], graphics.commands[0xc5U],
                  graphics.commands[0xc8U],
                  graphics.commands[0xa0U + selected_mip],
                  graphics.commands[0xa8U + selected_mip],
                  graphics.commands[0xb8U + selected_mip],
                  static_cast<std::uint32_t>(graphics.texture_generation),
                  static_cast<std::uint32_t>(graphics.texture_generation >>
                                             32U),
                  0U, 0U};
              auto cached_texture = texture_cache.find(texture_key);
              if (cached_texture == texture_cache.end()) {
                ge::DecodedTextureCache* persistent_cache = nullptr;
#ifdef __3DS__
                persistent_cache = &graphics.texture_cache;
#endif
                cached_texture =
                    texture_cache.emplace(
                        texture_key, decode_texture(state, graphics.commands,
                                                    graphics.clut,
                                                    persistent_cache)).first;
              }
              auto texture = cached_texture->second;
              const auto material_color =
                  (graphics.commands[0x55U] & 0x00ffffffU) |
                  ((graphics.commands[0x58U] & 0xffU) << 24U);
              const auto through = (vertex_type & (1U << 23U)) != 0;
#ifdef __3DS__
              const auto raw_start = implementation.vertex_profile.enabled
                                         ? svcGetSystemTick() : 0;
              const auto raw = implementation.use_pica_vertices
                                   ? raw_n3ds_vertices(graphics, layout, vertex_type,
                                                       primitive_type, vertex_indices, source, true)
                                   : nullptr;
              if (raw_start && raw)
                implementation.vertex_profile.raw(vertex_count,
                                                   svcGetSystemTick() - raw_start);
              // Packed vertices are always in model space, even for short
              // strips. Only the decoded path can already contain clip space.
              const bool gpu_positions =
                  raw || (primitive_type >= 3 && primitive_type <= 5 &&
                          vertex_count >= 12 &&
                          (through || (graphics.commands[0x17U] & 1U) == 0U));
#else
              constexpr bool gpu_positions = false;
#endif
#ifdef __3DS__
              if (!raw) {
                VertexProfile::Batch measured(implementation.vertex_profile,
                                              vertex_count);
#endif
              vertices.resize(vertex_count);
              for (std::uint32_t index = 0; index < vertex_count; ++index) {
#ifdef __3DS__
                VertexProfile::Vertex measured_vertex(implementation.vertex_profile);
#endif
                const auto* input =
                    source + vertex_indices[index] * layout.stride;
                const auto* position = input + layout.position_offset;
                float decoded[3]{};
                if (layout.position_type == 1U) {
                  for (std::size_t component = 0; component < 3U;
                       ++component) {
                    const auto signed_value =
                        reinterpret_cast<const std::int8_t*>(position)
                            [component];
                    decoded[component] =
                        through
                            ? static_cast<float>(component < 2U
                                                     ? signed_value
                                                     : position[component])
                            : static_cast<float>(signed_value) / 127.0F;
                  }
                } else if (layout.position_type == 2U) {
                  for (std::size_t component = 0; component < 3U;
                       ++component) {
                    if (through) {
                      if (component < 2U) {
                        std::int16_t value{};
                        std::memcpy(&value, position + component * 2U,
                                    sizeof(value));
                        decoded[component] = static_cast<float>(value);
                      } else {
                        std::uint16_t value{};
                        std::memcpy(&value, position + component * 2U,
                                    sizeof(value));
                        decoded[component] = static_cast<float>(value);
                      }
                    } else {
                      std::int16_t value{};
                      std::memcpy(&value, position + component * 2U,
                                  sizeof(value));
                      decoded[component] =
                          static_cast<float>(value) / 32767.0F;
                    }
                  }
                } else if (layout.position_type == 3U) {
                  std::memcpy(decoded, position, sizeof(decoded));
                }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::decode);
#endif
                std::array<float, 12> skin_matrix{};
                if (!through && layout.weight_type != 0U) {
                  const auto* weights = input + layout.weight_offset;
                  for (std::uint32_t bone = 0; bone < layout.weight_count;
                       ++bone) {
                    float weight{};
                    if (layout.weight_type == 1U) {
                      weight = static_cast<float>(weights[bone]) / 128.0F;
                    } else if (layout.weight_type == 2U) {
                      std::uint16_t packed{};
                      std::memcpy(&packed, weights + bone * 2U,
                                  sizeof(packed));
                      weight = static_cast<float>(packed) / 32768.0F;
                    } else {
                      std::memcpy(&weight, weights + bone * 4U,
                                  sizeof(weight));
                    }
                    for (std::size_t element = 0;
                         element < skin_matrix.size(); ++element) {
                      skin_matrix[element] +=
                          weight * graphics.bone_matrices[bone * 12U +
                                                         element];
                    }
                  }
                  float skinned[3]{};
                  transform43(skin_matrix, decoded, skinned);
                  std::copy(std::begin(skinned), std::end(skinned), decoded);
                }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::skinning);
#endif
                auto& output = vertices[index];
                float world_position[3]{};
                if (gpu_positions) {
                  std::copy_n(decoded, 3, output.position);
                  output.position[3] = 1.0F;
                } else if (through) {
                  output.position[0] =
                      decoded[0] /
                          (static_cast<float>(render_target_width) * 0.5F) -
                      1.0F;
                  output.position[1] =
                      1.0F -
                      decoded[1] /
                          (static_cast<float>(render_target_height) * 0.5F);
                  output.position[2] = decoded[2] / 65535.0F;
                  output.position[3] = 1.0F;
                } else {
                  float view[3]{};
                  transform43(graphics.world_matrix, decoded,
                              world_position);
                  transform43(graphics.view_matrix, world_position, view);
                  transform44(graphics.projection_matrix, view,
                              output.position);
                  const auto clip_w = output.position[3];
                  if (clip_w != 0.0F) {
                    const auto screen_x =
                        output.position[0] / clip_w *
                            float24(graphics.commands[0x42U]) +
                        float24(graphics.commands[0x45U]) -
                        static_cast<float>(graphics.commands[0x4cU] &
                                           0xffffU) /
                            16.0F;
                    const auto screen_y =
                        output.position[1] / clip_w *
                            float24(graphics.commands[0x43U]) +
                        float24(graphics.commands[0x46U]) -
                        static_cast<float>(graphics.commands[0x4dU] &
                                           0xffffU) /
                            16.0F;
                    const auto screen_z =
                        output.position[2] / clip_w *
                            float24(graphics.commands[0x44U]) +
                        float24(graphics.commands[0x47U]);
                    output.position[0] =
                        (screen_x /
                             (static_cast<float>(render_target_width) *
                              0.5F) -
                         1.0F) *
                        clip_w;
                    output.position[1] =
                        (1.0F -
                         screen_y /
                             (static_cast<float>(render_target_height) *
                              0.5F)) *
                        clip_w;
                    // PSP viewport depth is clamped to its 16-bit range.
                    // Floating-point reconstruction can otherwise put values
                    // just beyond the far plane (for example 1.00001), which
                    // Metal clips even when the PSP depth test is disabled.
                    output.position[2] =
                        host::normalized_viewport_depth(screen_z) * clip_w;
                  }
                }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::position);
#endif
                float model_normal[3]{0.0F, 0.0F, 1.0F};
                float world_normal[3]{0.0F, 0.0F, 1.0F};
                const auto texgen = graphics.commands[0xc0U] & 3U;
                if (!through && layout.normal_type != 0U &&
                    (!gpu_positions || texgen == 1 || texgen == 2)) {
                  const auto* normal = input + layout.normal_offset;
                  if (layout.normal_type == 1U) {
                    for (std::size_t component = 0; component < 3U;
                         ++component) {
                      model_normal[component] =
                          static_cast<float>(
                              reinterpret_cast<const std::int8_t*>(normal)
                                  [component]) /
                          128.0F;
                    }
                  } else if (layout.normal_type == 2U) {
                    for (std::size_t component = 0; component < 3U;
                         ++component) {
                      std::int16_t value{};
                      std::memcpy(&value, normal + component * 2U,
                                  sizeof(value));
                      model_normal[component] =
                          static_cast<float>(value) / 32768.0F;
                    }
                  } else {
                    std::memcpy(model_normal, normal, sizeof(model_normal));
                  }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::decode);
#endif
                  if (layout.weight_type != 0U) {
                    float skinned_normal[3]{};
                    transform_normal43(skin_matrix, model_normal,
                                       skinned_normal);
                    std::copy(std::begin(skinned_normal),
                              std::end(skinned_normal), model_normal);
                  }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::skinning);
#endif
                  if ((graphics.commands[0x51U] & 1U) != 0) {
                    for (auto& component : model_normal)
                      component = -component;
                  }
                  transform_normal43(graphics.world_matrix, model_normal,
                                     world_normal);
                  normalize3(world_normal);
                }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::lighting);
#endif
                std::uint32_t color = material_color;
                if (layout.color_type == 7U) {
                  std::memcpy(&color, input + layout.color_offset,
                              sizeof(color));
                } else if (layout.color_type >= 4U) {
                  std::uint16_t packed{};
                  std::memcpy(&packed, input + layout.color_offset,
                              sizeof(packed));
                  if (layout.color_type == 4U) {
                    color = ((packed & 31U) << 3U) |
                            (((packed >> 5U) & 63U) * 255U / 63U << 8U) |
                            (((packed >> 11U) & 31U) << 19U) | 0xff000000U;
                  } else if (layout.color_type == 5U) {
                    color = ((packed & 31U) << 3U) |
                            (((packed >> 5U) & 31U) << 11U) |
                            (((packed >> 10U) & 31U) << 19U) |
                            ((packed & 0x8000U) != 0 ? 0xff000000U : 0U);
                  } else {
                    color = ((packed & 15U) * 17U) |
                            (((packed >> 4U) & 15U) * 17U << 8U) |
                            (((packed >> 8U) & 15U) * 17U << 16U) |
                            (((packed >> 12U) & 15U) * 17U << 24U);
                  }
                }
                output.color[0] = static_cast<float>(color & 0xffU) / 255.0F;
                output.color[1] =
                    static_cast<float>((color >> 8U) & 0xffU) / 255.0F;
                output.color[2] =
                    static_cast<float>((color >> 16U) & 0xffU) / 255.0F;
                output.color[3] =
                    static_cast<float>((color >> 24U) & 0xffU) / 255.0F;
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::decode);
#endif
                if (!through && (graphics.commands[0x17U] & 1U) != 0) {
                  const auto channel = [](std::uint32_t packed,
                                          std::size_t component) {
                    return static_cast<float>((packed >> (component * 8U)) &
                                              0xffU) /
                           255.0F;
                  };
                  const auto material_update =
                      layout.color_type != 0U
                          ? graphics.commands[0x53U] & 7U
                          : 0U;
                  float ambient[4]{};
                  float diffuse[3]{};
                  for (std::size_t component = 0; component < 3U;
                       ++component) {
                    ambient[component] =
                        (material_update & 1U) != 0
                            ? output.color[component]
                            : channel(graphics.commands[0x55U], component);
                    diffuse[component] =
                        (material_update & 2U) != 0
                            ? output.color[component]
                            : channel(graphics.commands[0x56U], component);
                    output.color[component] =
                        channel(graphics.commands[0x5cU], component) *
                            ambient[component] +
                        channel(graphics.commands[0x54U], component);
                  }
                  ambient[3] = (material_update & 1U) != 0
                                   ? output.color[3]
                                   : channel(graphics.commands[0x58U], 0U);
                  output.color[3] =
                      channel(graphics.commands[0x5dU], 0U) * ambient[3];
                  for (std::uint32_t light = 0; light < 4U; ++light) {
                    if ((graphics.commands[0x18U + light] & 1U) == 0)
                      continue;
                    const auto light_type =
                        (graphics.commands[0x5fU + light] >> 8U) & 3U;
                    float to_light[3]{};
                    for (std::size_t component = 0; component < 3U;
                         ++component) {
                      to_light[component] =
                          float24(graphics.commands[0x63U + light * 3U +
                                                     component]);
                      if (light_type != 0U)
                        to_light[component] -= world_position[component];
                    }
                    const auto distance =
                        std::sqrt(to_light[0] * to_light[0] +
                                  to_light[1] * to_light[1] +
                                  to_light[2] * to_light[2]);
                    if (distance > 0.0F) {
                      to_light[0] /= distance;
                      to_light[1] /= distance;
                      to_light[2] /= distance;
                    }
                    const auto incidence = std::max(
                        0.0F, to_light[0] * world_normal[0] +
                                  to_light[1] * world_normal[1] +
                                  to_light[2] * world_normal[2]);
                    float scale = 1.0F;
                    if (light_type != 0U) {
                      const auto constant = float24(
                          graphics.commands[0x7bU + light * 3U]);
                      const auto linear = float24(
                          graphics.commands[0x7cU + light * 3U]);
                      const auto quadratic = float24(
                          graphics.commands[0x7dU + light * 3U]);
                      const auto denominator =
                          constant + linear * distance +
                          quadratic * distance * distance;
                      scale = denominator > 0.0F
                                  ? std::clamp(1.0F / denominator, 0.0F, 1.0F)
                                  : 0.0F;
                    }
                    for (std::size_t component = 0; component < 3U;
                         ++component) {
                      const auto light_ambient = channel(
                          graphics.commands[0x8fU + light * 3U], component);
                      const auto light_diffuse = channel(
                          graphics.commands[0x90U + light * 3U], component);
                      output.color[component] +=
                          (light_ambient * ambient[component] +
                           light_diffuse * diffuse[component] * incidence) *
                          scale;
                      output.color[component] =
                          std::clamp(output.color[component], 0.0F, 1.0F);
                    }
                  }
                }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::lighting);
#endif
                if (texture.width != 0 && texture.height != 0) {
                  float u{};
                  float v{};
                  if (layout.texture_type != 0U) {
                    const auto* coordinates = input + layout.texture_offset;
                    if (layout.texture_type == 1U) {
                      u = static_cast<float>(coordinates[0]);
                      v = static_cast<float>(coordinates[1]);
                      if (!through) {
                        u /= 128.0F;
                        v /= 128.0F;
                      }
                    } else if (layout.texture_type == 2U) {
                      std::uint16_t packed_u{};
                      std::uint16_t packed_v{};
                      std::memcpy(&packed_u, coordinates, sizeof(packed_u));
                      std::memcpy(&packed_v, coordinates + 2U,
                                  sizeof(packed_v));
                      u = static_cast<float>(packed_u);
                      v = static_cast<float>(packed_v);
                      if (!through) {
                        u /= 32768.0F;
                        v /= 32768.0F;
                      }
                    } else {
                      std::memcpy(&u, coordinates, sizeof(u));
                      std::memcpy(&v, coordinates + 4U, sizeof(v));
                    }
                  }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::decode);
#endif
                  const auto mapping_mode =
                      through ? 0U : graphics.commands[0xc0U] & 3U;
                  if (mapping_mode == 1U) {
                    float source_coordinates[3]{};
                    switch ((graphics.commands[0xc0U] >> 8U) & 3U) {
                    case 0U:
                      std::copy(std::begin(decoded), std::end(decoded),
                                source_coordinates);
                      break;
                    case 1U:
                      source_coordinates[0] = u;
                      source_coordinates[1] = v;
                      break;
                    case 2U:
                      std::copy(std::begin(model_normal),
                                std::end(model_normal), source_coordinates);
                      normalize3(source_coordinates);
                      break;
                    default:
                      std::copy(std::begin(model_normal),
                                std::end(model_normal), source_coordinates);
                      break;
                    }
                    float projected[3]{};
                    transform43(graphics.texture_matrix, source_coordinates,
                                projected);
                    output.texture[0] = projected[0];
                    output.texture[1] = projected[1];
                    output.texture[2] = projected[2];
                  } else if (mapping_mode == 2U) {
                    const auto shade_coordinate = [&](std::uint32_t light) {
                      float light_position[3]{};
                      for (std::size_t component = 0; component < 3U;
                           ++component) {
                        light_position[component] = float24(
                            graphics.commands[0x63U + light * 3U +
                                              component]);
                      }
                      const auto length =
                          std::sqrt(light_position[0] * light_position[0] +
                                    light_position[1] * light_position[1] +
                                    light_position[2] * light_position[2]);
                      float factor = world_normal[2];
                      if (length > 0.0F) {
                        factor = (light_position[0] * world_normal[0] +
                                  light_position[1] * world_normal[1] +
                                  light_position[2] * world_normal[2]) /
                                 length;
                      }
                      return (1.0F + factor) * 0.5F;
                    };
                    output.texture[0] =
                        shade_coordinate(graphics.commands[0xc1U] & 3U) *
                        float24(graphics.commands[0x48U]);
                    output.texture[1] = shade_coordinate(
                            (graphics.commands[0xc1U] >> 8U) & 3U) *
                        float24(graphics.commands[0x49U]);
                  } else {
                    if (through) {
                      u /= static_cast<float>(texture.width);
                      v /= static_cast<float>(texture.height);
                    } else {
                      u = u * float24(graphics.commands[0x48U]) +
                          float24(graphics.commands[0x4aU]);
                      v = v * float24(graphics.commands[0x49U]) +
                          float24(graphics.commands[0x4bU]);
                    }
                    output.texture[0] = u;
                    output.texture[1] = v;
                  }
                }
#ifdef __3DS__
                measured_vertex.mark(VertexPhase::uv);
#endif
              }
#ifdef __3DS__
              }
#endif
              host::GeometryState render_state;
              render_state.render_target_address =
                  0x04000000U |
                  (graphics.commands[0x9cU] & 0x001ffff0U);
              render_state.render_target_stride = framebuffer_stride;
              render_state.render_target_format =
                  graphics.commands[0xd2U] & 3U;
              last_render_target = render_state.render_target_address;
              render_state.render_target_width = render_target_width;
              render_state.render_target_height = render_target_height;
              render_state.depth_target_address =
                  0x04000000U |
                  (graphics.commands[0x9eU] & 0x001ffff0U);
              render_state.depth_target_stride =
                  graphics.commands[0x9fU] & 0x7fcU;
              render_state.scissor_left = scissor_left;
              render_state.scissor_top = scissor_top;
              render_state.scissor_right = scissor_right;
              render_state.scissor_bottom = scissor_bottom;
              render_state.texture_address = texture.address;
              render_state.texture_format = texture.format;
              render_state.texture_buffer_width = texture.buffer_width;
              render_state.texture_mipmap_level = texture.mipmap_level;
              render_state.texture_max_mipmap_level =
                  (graphics.commands[0xc2U] >> 16U) & 7U;
              render_state.texture_lod_bias = static_cast<std::int8_t>(
                  graphics.commands[0xc8U] >> 16U);
              render_state.texture_generation =
                  graphics.texture_generation;
              render_state.texture_content_hash = texture.content_hash;
              render_state.through_coordinates = through;
#ifdef __3DS__
              render_state.raw_vertices = raw;
              if (gpu_positions)
                render_state.position_transform =
                    ge_position_transform(graphics, render_target_width,
                                          render_target_height, through);
#endif
              const auto clear_mode =
                  (graphics.commands[0xd3U] & 1U) != 0;
              if (clear_mode) {
                // PSP clear-mode draws ignore the currently bound texture and
                // fixed-function tests.  Letting those states leak into the
                // clear rectangle leaves stale color/depth targets behind.
                texture = {};
                render_state.texture_address = 0U;
              }
              render_state.cull_face =
                  !clear_mode && (graphics.commands[0x1dU] & 1U) != 0;
              render_state.front_face_clockwise =
                  (graphics.commands[0x9bU] & 1U) != 0;
              render_state.depth_test =
                  !clear_mode && (graphics.commands[0x23U] & 1U) != 0;
              render_state.depth_write =
                  clear_mode
                      ? (graphics.commands[0xd3U] & 0x400U) != 0
                      : (graphics.commands[0xe7U] & 1U) == 0;
              render_state.depth_function = graphics.commands[0xdeU] & 7U;
              render_state.stencil_test =
                  !clear_mode && (graphics.commands[0x24U] & 1U) != 0;
              render_state.stencil_function = graphics.commands[0xdcU] & 7U;
              render_state.stencil_reference =
                  (graphics.commands[0xdcU] >> 8U) & 0xffU;
              render_state.stencil_read_mask =
                  (graphics.commands[0xdcU] >> 16U) & 0xffU;
              render_state.stencil_write_mask =
                  (~graphics.commands[0xe9U]) & 0xffU;
              render_state.stencil_fail = graphics.commands[0xddU] & 7U;
              render_state.stencil_depth_fail =
                  (graphics.commands[0xddU] >> 8U) & 7U;
              render_state.stencil_depth_pass =
                  (graphics.commands[0xddU] >> 16U) & 7U;
              render_state.clear_stencil =
                  clear_mode && (graphics.commands[0xd3U] & 0x200U) != 0;
              if (render_state.clear_stencil) {
                render_state.stencil_reference =
                    vertices.empty()
                        ? 0xffU
                        : static_cast<std::uint32_t>(std::lround(
                              std::clamp(vertices.back().color[3], 0.0F,
                                         1.0F) *
                              255.0F));
              }
              render_state.alpha_blend =
                  !clear_mode && (graphics.commands[0x21U] & 1U) != 0;
              render_state.color_write_mask = host::color_write_mask(
                  graphics.commands[0xe8U], graphics.commands[0xe9U]);
              if (clear_mode) {
                render_state.color_write_mask &=
                    host::clear_color_write_mask(graphics.commands[0xd3U]);
              }
              render_state.blend_source = graphics.commands[0xdfU] & 0xfU;
              render_state.blend_destination =
                  (graphics.commands[0xdfU] >> 4U) & 0xfU;
              render_state.blend_equation =
                  (graphics.commands[0xdfU] >> 8U) & 7U;
              render_state.blend_fix_a =
                  graphics.commands[0xe0U] & 0x00ffffffU;
              render_state.blend_fix_b =
                  graphics.commands[0xe1U] & 0x00ffffffU;
              render_state.color_test =
                  !clear_mode && (graphics.commands[0x27U] & 1U) != 0;
              render_state.color_function = graphics.commands[0xd8U] & 3U;
              render_state.color_reference =
                  graphics.commands[0xd9U] & 0x00ffffffU;
              render_state.color_mask =
                  graphics.commands[0xdaU] & 0x00ffffffU;
              render_state.alpha_test =
                  !clear_mode && (graphics.commands[0x22U] & 1U) != 0;
              render_state.alpha_function = graphics.commands[0xdbU] & 7U;
              render_state.alpha_reference =
                  (graphics.commands[0xdbU] >> 8U) & 0xffU;
              render_state.alpha_mask =
                  (graphics.commands[0xdbU] >> 16U) & 0xffU;
              render_state.texture_clamp_s =
                  (graphics.commands[0xc7U] & 1U) != 0;
              render_state.texture_clamp_t =
                  (graphics.commands[0xc7U] & 0x100U) != 0;
              render_state.texture_linear_filter =
                  (graphics.commands[0xc6U] & 1U) != 0 ||
                  (graphics.commands[0xc6U] & 0x100U) != 0;
              render_state.texture_min_linear =
                  (graphics.commands[0xc6U] & 1U) != 0;
              render_state.texture_mag_linear =
                  (graphics.commands[0xc6U] & 0x100U) != 0;
              render_state.texture_mipmap_enabled =
                  (graphics.commands[0xc6U] & 4U) != 0 &&
                  render_state.texture_max_mipmap_level != 0U;
              render_state.texture_mipmap_linear =
                  (graphics.commands[0xc6U] & 2U) != 0;
              render_state.texture_function = graphics.commands[0xc9U] & 7U;
              render_state.texture_alpha_used =
                  (graphics.commands[0xc9U] & 0x100U) != 0;
              render_state.texture_color_double =
                  host::texture_color_doubling_enabled(
                      graphics.commands[0xc9U]);
              render_state.texture_environment_color =
                  graphics.commands[0xcaU] & 0x00ffffffU;
              auto submitted_type = primitive_type;
              if (primitive_type == 5U && vertices.size() >= 3U) {
                std::vector<host::GeometryVertex> triangles;
                triangles.reserve((vertices.size() - 2U) * 3U);
                for (std::size_t fan = 1U; fan + 1U < vertices.size();
                     ++fan) {
                  triangles.push_back(vertices[0]);
                  triangles.push_back(vertices[fan]);
                  triangles.push_back(vertices[fan + 1U]);
                }
                vertices = std::move(triangles);
                submitted_type = 3U;
              } else if (primitive_type == 6U && vertices.size() >= 2U) {
                std::vector<host::GeometryVertex> triangles;
                triangles.reserve((vertices.size() / 2U) * 6U);
                for (std::size_t rectangle = 0U;
                     rectangle + 1U < vertices.size(); rectangle += 2U) {
                  const auto& source_top_left = vertices[rectangle];
                  const auto& source_bottom_right = vertices[rectangle + 1U];
                  const auto ndc = [](const host::GeometryVertex& vertex,
                                      std::size_t component) {
                    return vertex.position[3] != 0.0F
                               ? vertex.position[component] /
                                     vertex.position[3]
                               : vertex.position[component];
                  };
                  const auto left = ndc(source_top_left, 0U);
                  const auto top = ndc(source_top_left, 1U);
                  const auto right = ndc(source_bottom_right, 0U);
                  const auto bottom = ndc(source_bottom_right, 1U);
  
                  // PSP sprites take color, depth and W from the second
                  // vertex.  Only the screen-space corner and UV differ.
                  auto bottom_right = source_bottom_right;
                  auto top_right = source_bottom_right;
                  auto top_left = source_bottom_right;
                  auto bottom_left = source_bottom_right;
                  top_right.position[1] = top * top_right.position[3];
                  top_left.position[0] = left * top_left.position[3];
                  top_left.position[1] = top * top_left.position[3];
                  bottom_left.position[0] = left * bottom_left.position[3];
                  top_right.texture[1] = source_top_left.texture[1];
                  top_left.texture[0] = source_top_left.texture[0];
                  top_left.texture[1] = source_top_left.texture[1];
                  bottom_left.texture[0] = source_top_left.texture[0];
  
                  // The GE rotates sprite UVs when the two supplied
                  // corners describe opposing axes.  Metal's Y axis is
                  // inverted relative to PSP screen coordinates, hence
                  // the same-direction comparison in NDC space.
                  if ((left < right && top < bottom) ||
                      (left > right && top > bottom)) {
                    std::swap(top_right.texture[0], bottom_left.texture[0]);
                    std::swap(top_right.texture[1], bottom_left.texture[1]);
                  }
  
                  triangles.push_back(bottom_right);
                  triangles.push_back(top_right);
                  triangles.push_back(top_left);
                  triangles.push_back(bottom_left);
                  triangles.push_back(bottom_right);
                  triangles.push_back(top_left);
                }
                vertices = std::move(triangles);
                submitted_type = 3U;
                render_state.cull_face = false;
              }
              ge::DrawPacket packet{submitted_type, std::move(vertices),
                                    std::move(texture.pixels), texture.width,
                                    texture.height, std::move(render_state)};
#ifdef __3DS__
              if (raw && primitive_type == 4 && index_type == 0) {
                strip = raw;
                strip_address = graphics.vertex_address;
                strip_source = source;
                strip_packet = std::move(packet);
              } else
#endif
                implementation.ge_backend->submit(std::move(packet));
              ++submitted_primitives;
            } else {
              ++invalid_vertices;
            }
          } else {
            ++invalid_indices;
          }
          if (index_type == 0)
            graphics.vertex_address += static_cast<std::uint32_t>(
                static_cast<std::size_t>(vertex_count) * layout.stride);
          else
            graphics.index_address +=
                static_cast<std::uint32_t>(index_byte_count);
        } else {
          ++invalid_layouts;
        }
        ++primitives;
      } else if (command == 0x07U) {
        const auto count = argument & 0xffffU;
        list.bounding_box_visible = count != 0U;
        if (count != 0U) {
          const auto vertex_type = graphics.commands[0x12U] & 0x00ffffffU;
          const auto layout = ge::VertexDecoder::layout(vertex_type);
          const auto index_type = (vertex_type >> 11U) & 3U;
          if (index_type == 0U)
            graphics.vertex_address += static_cast<std::uint32_t>(
                static_cast<std::size_t>(count) * layout.stride);
          else
            graphics.index_address += static_cast<std::uint32_t>(
                static_cast<std::size_t>(count) *
                ge::component_size(index_type));
        }
      } else if (command == 0x08U) {
        program_counter = relative_address(argument & 0x00fffffcU);
        continue;
      } else if (command == 0x09U && !list.bounding_box_visible) {
        program_counter = relative_address(argument & 0x00fffffcU);
        continue;
      } else if (command == 0x0aU) {
        // Hardware ignores a CALL when the display-list stack is full.
        if (call_stack.size() < 64U) {
          call_stack.push_back({next, graphics.offset_address});
          program_counter = relative_address(argument & 0x00fffffcU);
          if (implementation.verbose && submission == 0U)
            std::fprintf(stderr,
                         "[psprism:ge] call from=%08x target=%08x "
                         "return=%08x\n",
                         next - 4U, program_counter, next);
          continue;
        }
      } else if (command == 0x0bU) {
        // RET with an empty stack is ignored by the GE and execution
        // continues with the following top-level display-list fragment.
        if (!call_stack.empty()) {
          const auto frame = call_stack.back();
          call_stack.pop_back();
          program_counter = frame.return_address;
          graphics.offset_address = frame.offset_address;
          if (implementation.verbose && submission == 0U)
            std::fprintf(stderr, "[psprism:ge] return target=%08x\n",
                         program_counter);
          continue;
        }
      } else if (command == 0x0eU || command == 0x0fU) {
        const auto active_callback_id = static_cast<int>(callback_id);
        std::lock_guard callback_lock(implementation.objects_mutex);
        const auto callback =
            implementation.ge_callbacks.find(active_callback_id);
        if (callback != implementation.ge_callbacks.end()) {
          const auto signal = command == 0x0eU;
          const auto entry = signal ? callback->second.signal_entry
                                    : callback->second.finish_entry;
          const auto common_argument =
              signal ? callback->second.signal_argument
                     : callback->second.finish_argument;
          if (entry != 0U)
            pending_callbacks.push_back({entry, argument, common_argument});
        }
      } else if (command == 0x13U) {
        graphics.offset_address = argument << 8U;
      } else if (command == 0x14U) {
        graphics.offset_address = program_counter;
      } else if (command == 0xeaU) {
        // A GE block transfer can modify a texture without changing any
        // texture-state command, so cached decodes are no longer valid.
        texture_cache.clear();
#ifdef __3DS__
        graphics.texture_cache.begin_source_epoch();
#endif
        ++graphics.texture_generation;
        const auto source_address =
            (graphics.commands[0xb2U] & 0x00fffff0U) |
            ((graphics.commands[0xb3U] & 0x00ff0000U) << 8U);
        const auto destination_address =
            (graphics.commands[0xb4U] & 0x00fffff0U) |
            ((graphics.commands[0xb5U] & 0x00ff0000U) << 8U);
        const auto source_stride = graphics.commands[0xb3U] & 0x7f8U;
        const auto destination_stride = graphics.commands[0xb5U] & 0x7f8U;
        const auto source_x = graphics.commands[0xebU] & 0x3ffU;
        const auto source_y = (graphics.commands[0xebU] >> 10U) & 0x3ffU;
        const auto destination_x = graphics.commands[0xecU] & 0x3ffU;
        const auto destination_y = (graphics.commands[0xecU] >> 10U) & 0x3ffU;
        const auto width = (graphics.commands[0xeeU] & 0x3ffU) + 1U;
        const auto height = ((graphics.commands[0xeeU] >> 10U) & 0x3ffU) + 1U;
        const auto bytes_per_pixel = (argument & 1U) != 0 ? 4U : 2U;
        for (std::uint32_t row = 0; row < height; ++row) {
          const auto source =
              source_address +
              ((source_y + row) * source_stride + source_x) * bytes_per_pixel;
          const auto destination =
              destination_address +
              ((destination_y + row) * destination_stride + destination_x) *
                  bytes_per_pixel;
          const auto row_size =
              static_cast<std::size_t>(width) * bytes_per_pixel;
          const auto* input =
              psprecomp::mapped_address(state, source, row_size);
          auto* output =
              psprecomp::mapped_address(state, destination, row_size);
          if (input == nullptr || output == nullptr)
            break;
          std::memmove(output, input, row_size);
        }
      }
      if (command == 0x0cU) {
        ++words;
        ended = true;
        break;
      }
      program_counter = next;
    }
#ifdef __3DS__
    flush_strip();
    }
#endif
    if (log_commands) {
      std::fprintf(stderr,
                   "[psprism:ge] list=%u address=%08x stall=%08x words=%u "
                   "prims=%u submitted=%u invalid=%u/%u/%u target=%08x "
                   "ended=%u commands=",
                   submission, start_address, stall_address, words, primitives,
                   submitted_primitives, invalid_layouts, invalid_indices,
                   invalid_vertices, last_render_target, ended ? 1U : 0U);
      bool first = true;
      for (std::size_t command = 0; command < commands.size(); ++command) {
        if (commands[command] == 0)
          continue;
        std::fprintf(stderr, "%s%02zx:%u", first ? "" : ",", command,
                     commands[command]);
        first = false;
      }
      std::fputc('\n', stderr);
    }
    if (stalled)
      implementation.ge_scheduler.stall(list_id, program_counter,
                                        stall_address);
    else
      implementation.ge_scheduler.finish(list_id);
    implementation.ge_backend->end_frame();
    if (ended)
      implementation.ge_backend->present_frame();
  }
  for (const auto& callback : pending_callbacks) {
    dispatch_guest_callback(implementation, state, callback.entry,
                            callback.command_argument,
                            callback.common_argument);
  }
}
#endif

void sceGeListEnQueue(Implementation& implementation, psprecomp::State& state) {
#if !defined(__PSP__)
  int list_id{};
  {
    std::lock_guard graphics_lock(implementation.graphics.mutex);
    list_id = implementation.ge_scheduler.enqueue(
        state.gpr[4], state.gpr[5], state.gpr[6], false);
  }
  execute_ge_list(implementation, state, list_id, state.gpr[4], state.gpr[5],
                  state.gpr[6]);
  state.gpr[2] = static_cast<std::uint32_t>(list_id);
#else
  (void)implementation;
  state.gpr[2] = unimplemented;
#endif
}
