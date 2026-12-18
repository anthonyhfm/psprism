#include "geometry.hpp"
#include "host/host.hpp"

#include <3ds.h>
#include <citro3d.h>

#include <bit>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>

extern "C" const std::uint32_t psprism_3ds_shader[];
extern "C" const std::uint32_t psprism_3ds_shader_size;

namespace refract::host {
namespace {
struct Batch {
  GPU_Primitive_t primitive;
  std::vector<GeometryVertex> vertices;
  std::shared_ptr<const std::vector<std::uint8_t>> texture;
  unsigned width, height;
  GeometryState state;
};

struct UploadedTexture {
  C3D_Tex texture;
  std::size_t last_use;
  std::shared_ptr<const std::vector<std::uint8_t>> source;
};
using TextureKey =
    std::tuple<std::uint64_t, unsigned, unsigned, std::uintptr_t>;

struct Renderer {
  std::mutex mutex;
  std::vector<Batch> building, pending, presented;
  C3D_RenderTarget *target{};
  DVLB_s *shader{};
  shaderProgram_s program{};
  GeometryVertex *vertices{};
  std::uint32_t *transfer_pixels{};
  std::size_t transfer_used{};
  unsigned queued_transfers{};
  int clip_x{}, clip_y{}, clip_z{}, clip_w{}, clamp_depth{}, texture_scale{};
  bool active{};
  std::map<TextureKey, UploadedTexture> textures;
  std::size_t texture_bytes{};
  std::size_t frame_number{};
};

Renderer renderer;
constexpr unsigned vertex_capacity = 96 * 1024;
constexpr std::size_t texture_budget = 8U << 20;
constexpr std::size_t transfer_capacity = 1U << 18;
constexpr unsigned width = 400, height = 240, active_height = 226;

void clear_textures() {
  for (auto &[key, texture] : renderer.textures) {
    (void)key;
    C3D_TexDelete(&texture.texture);
  }
  renderer.textures.clear();
  renderer.texture_bytes = 0;
}

unsigned morton(unsigned x, unsigned y) {
  x = (x | (x << 2)) & 0x33;
  x = (x | (x << 1)) & 0x55;
  y = (y | (y << 2)) & 0x33;
  y = (y | (y << 1)) & 0x55;
  return x | (y << 1);
}

C3D_Tex *upload_texture(const Batch &batch) {
  if (!batch.texture || !batch.width || !batch.height || batch.width > 1024 ||
      batch.height > 1024 ||
      batch.texture->size() < batch.width * batch.height * 4)
    return nullptr;
  const auto hash = batch.state.texture_content_hash;
  const auto identity =
      hash ? 0 : reinterpret_cast<std::uintptr_t>(batch.texture.get());
  const TextureKey key{hash, batch.width, batch.height, identity};
  if (auto found = renderer.textures.find(key);
      found != renderer.textures.end()) {
    found->second.last_use = renderer.frame_number;
    return &found->second.texture;
  }
  const auto w = std::max(8U, std::bit_ceil(batch.width));
  const auto h = std::max(8U, std::bit_ceil(batch.height));
  const auto bytes = w * h * 4;
  while (renderer.texture_bytes + bytes > texture_budget) {
    auto oldest =
        std::min_element(renderer.textures.begin(), renderer.textures.end(),
                         [](const auto &left, const auto &right) {
                           return left.second.last_use < right.second.last_use;
                         });
    if (oldest == renderer.textures.end() ||
        oldest->second.last_use == renderer.frame_number)
      return nullptr;
    auto &texture = oldest->second.texture;
    renderer.texture_bytes -= std::size_t(texture.width) * texture.height * 4;
    C3D_TexDelete(&texture);
    renderer.textures.erase(oldest);
  }
  C3D_Tex texture{};
  if (!C3D_TexInit(&texture, w, h, GPU_RGBA8))
    return nullptr;
  renderer.texture_bytes += bytes;
  auto *data = static_cast<std::uint32_t *>(texture.data);
  const auto pixels = std::size_t(w) * h;
  if (renderer.transfer_pixels && w >= 32 && renderer.queued_transfers < 8 &&
      pixels <= transfer_capacity - renderer.transfer_used) {
    ++renderer.queued_transfers;
    auto *linear = renderer.transfer_pixels + renderer.transfer_used;
    renderer.transfer_used += pixels;
    for (unsigned y = 0; y < h; ++y) {
      const auto py = std::min(y, batch.height - 1);
      const auto *source = batch.texture->data() + py * batch.width * 4;
      auto *row = linear + y * w;
      for (unsigned x = 0; x < batch.width; ++x) {
        std::uint32_t rgba;
        std::memcpy(&rgba, source + x * 4, 4);
        row[x] = __builtin_bswap32(rgba);
      }
      std::fill(row + batch.width, row + w, row[batch.width - 1]);
    }
    GSPGPU_FlushDataCache(linear, bytes);
    const auto dimensions = GX_BUFFER_DIM(w, h);
    // GX takes ownership of this staging slice until the pass completes.
    C3D_SyncDisplayTransfer(linear, dimensions, data, dimensions,
                            GX_TRANSFER_FLIP_VERT(1) |
                                GX_TRANSFER_OUT_TILED(1) |
                                GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                                GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8));
  } else {
    for (unsigned y = 0; y < h; ++y) {
      for (unsigned x = 0; x < w; ++x) {
        const auto px = std::min(x, batch.width - 1);
        const auto py = std::min(h - 1 - y, batch.height - 1);
        std::uint32_t rgba;
        std::memcpy(&rgba, batch.texture->data() + (py * batch.width + px) * 4,
                    4);
        const auto tile = (y / 8) * (w / 8) + (x / 8);
        data[tile * 64 + morton(x % 8, y % 8)] = __builtin_bswap32(rgba);
      }
    }
    C3D_TexFlush(&texture);
  }
  return &renderer.textures
              .emplace(key, UploadedTexture{texture, renderer.frame_number,
                                            hash ? nullptr : batch.texture})
              .first->second.texture;
}

GPU_BLENDFACTOR factor(unsigned value, bool source, unsigned fixed) {
  switch (value) {
  case 0:
    return source ? GPU_DST_COLOR : GPU_SRC_COLOR;
  case 1:
    return source ? GPU_ONE_MINUS_DST_COLOR : GPU_ONE_MINUS_SRC_COLOR;
  case 2:
  case 6:
    return GPU_SRC_ALPHA;
  case 3:
  case 7:
    return GPU_ONE_MINUS_SRC_ALPHA;
  case 4:
  case 8:
    return GPU_DST_ALPHA;
  case 5:
  case 9:
    return GPU_ONE_MINUS_DST_ALPHA;
  case 10:
    if (!fixed)
      return GPU_ZERO;
    if (fixed == 0xffffff)
      return GPU_ONE;
    return GPU_CONSTANT_COLOR;
  default:
    return GPU_ONE;
  }
}

void set_draw_state(const Batch &batch, C3D_Tex *texture) {
  const auto &s = batch.state;
  const auto write = s.color_write_mask | (s.depth_write ? GPU_WRITE_DEPTH : 0);
  // PICA depth is inverted by the depth map applied to its [-1,0] clip Z.
  constexpr GPU_TESTFUNC depth[] = {GPU_NEVER,    GPU_ALWAYS,  GPU_EQUAL,
                                    GPU_NOTEQUAL, GPU_GREATER, GPU_GEQUAL,
                                    GPU_LESS,     GPU_LEQUAL};
  C3D_DepthTest(true, s.depth_test ? depth[s.depth_function & 7] : GPU_ALWAYS,
                static_cast<GPU_WRITEMASK>(write));
  C3D_CullFace(s.cull_face ? (s.front_face_clockwise ? GPU_CULL_FRONT_CCW
                                                     : GPU_CULL_BACK_CCW)
                           : GPU_CULL_NONE);
  C3D_StencilTest(
      s.stencil_test || s.clear_stencil,
      s.clear_stencil ? GPU_ALWAYS
                      : static_cast<GPU_TESTFUNC>(s.stencil_function & 7),
      s.stencil_reference, s.stencil_read_mask, s.stencil_write_mask);
  constexpr GPU_STENCILOP stencil[] = {GPU_STENCIL_KEEP,    GPU_STENCIL_ZERO,
                                       GPU_STENCIL_REPLACE, GPU_STENCIL_INVERT,
                                       GPU_STENCIL_INCR,    GPU_STENCIL_DECR,
                                       GPU_STENCIL_KEEP,    GPU_STENCIL_KEEP};
  C3D_StencilOp(stencil[s.stencil_fail & 7], stencil[s.stencil_depth_fail & 7],
                s.clear_stencil ? GPU_STENCIL_REPLACE
                                : stencil[s.stencil_depth_pass & 7]);
  C3D_AlphaTest(s.alpha_test, static_cast<GPU_TESTFUNC>(s.alpha_function & 7),
                s.alpha_reference & s.alpha_mask);
  const auto source =
      s.alpha_blend ? factor(s.blend_source, true, s.blend_fix_a) : GPU_ONE;
  const auto dest = s.alpha_blend
                        ? factor(s.blend_destination, false, s.blend_fix_b)
                        : GPU_ZERO;
  const auto eq = s.alpha_blend && s.blend_equation <= GPU_BLEND_MAX
                      ? static_cast<GPU_BLENDEQUATION>(s.blend_equation)
                      : GPU_BLEND_ADD;
  C3D_BlendingColor(
      (source == GPU_CONSTANT_COLOR ? s.blend_fix_a : s.blend_fix_b) |
      0xff000000);
  C3D_AlphaBlend(eq, eq, source, dest, source, dest);

  auto *env = C3D_GetTexEnv(0);
  C3D_TexEnvInit(env);
  C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR,
                GPU_PRIMARY_COLOR);
  if (!texture)
    return;
  C3D_TexSetFilter(texture, s.texture_mag_linear ? GPU_LINEAR : GPU_NEAREST,
                   s.texture_min_linear ? GPU_LINEAR : GPU_NEAREST);
  C3D_TexSetWrap(texture, s.texture_clamp_s ? GPU_CLAMP_TO_EDGE : GPU_REPEAT,
                 s.texture_clamp_t ? GPU_CLAMP_TO_EDGE : GPU_REPEAT);
  C3D_TexBind(0, texture);
  C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_TEXTURE0);
  switch (s.texture_function) {
  case 1:
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR,
                    s.texture_alpha_used ? GPU_TEVOP_RGB_SRC_ALPHA
                                         : GPU_TEVOP_RGB_SRC_COLOR);
    C3D_TexEnvFunc(env, C3D_RGB,
                   s.texture_alpha_used ? GPU_INTERPOLATE : GPU_REPLACE);
    break;
  case 2:
    C3D_TexEnvSrc(env, C3D_RGB, GPU_CONSTANT, GPU_PRIMARY_COLOR, GPU_TEXTURE0);
    C3D_TexEnvColor(env, s.texture_environment_color | 0xff000000);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_INTERPOLATE);
    break;
  case 3:
    C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);
    break;
  case 4:
    C3D_TexEnvFunc(env, C3D_RGB, GPU_ADD);
    break;
  default:
    C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
    break;
  }
  if (s.texture_alpha_used && s.texture_function != 1) {
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_PRIMARY_COLOR,
                  GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Alpha,
                   s.texture_function == 3 ? GPU_REPLACE : GPU_MODULATE);
  }
  if (s.texture_color_double)
    C3D_TexEnvScale(env, C3D_RGB, GPU_TEVSCALE_2);
}
} // namespace

namespace n3ds {
bool initialize_geometry() {
  if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4))
    return false;
  renderer.active = true;
  renderer.target = C3D_RenderTargetCreate(height, width, GPU_RB_RGBA8,
                                           GPU_RB_DEPTH24_STENCIL8);
  renderer.vertices = static_cast<GeometryVertex *>(
      linearAlloc(vertex_capacity * sizeof(GeometryVertex)));
  renderer.shader = DVLB_ParseFile(
      const_cast<std::uint32_t *>(psprism_3ds_shader), psprism_3ds_shader_size);
  if (!renderer.target || !renderer.vertices || !renderer.shader) {
    shutdown_geometry();
    return false;
  }
  shaderProgramInit(&renderer.program);
  shaderProgramSetVsh(&renderer.program, &renderer.shader->DVLE[0]);
  auto *shader = renderer.program.vertexShader;
  renderer.clip_x = shaderInstanceGetUniformLocation(shader, "clip_x");
  renderer.clip_y = shaderInstanceGetUniformLocation(shader, "clip_y");
  renderer.clip_z = shaderInstanceGetUniformLocation(shader, "clip_z");
  renderer.clip_w = shaderInstanceGetUniformLocation(shader, "clip_w");
  renderer.clamp_depth =
      shaderInstanceGetUniformLocation(shader, "clamp_depth");
  renderer.texture_scale =
      shaderInstanceGetUniformLocation(shader, "texture_scale");
  renderer.transfer_pixels = static_cast<std::uint32_t *>(
      linearAlloc(transfer_capacity * sizeof(std::uint32_t)));
  C3D_RenderTargetSetOutput(renderer.target, GFX_TOP, GFX_LEFT,
                            GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                                GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8));
  return true;
}

bool draw_geometry() {
  if (!renderer.active)
    return false;
  std::vector<Batch> list;
  {
    std::lock_guard lock(renderer.mutex);
    list.swap(renderer.presented);
  }
  if (list.empty())
    return false;

  if (!C3D_FrameBegin(C3D_FRAME_SYNCDRAW))
    return false;
  ++renderer.frame_number;
  renderer.transfer_used = 0;
  renderer.queued_transfers = 0;
  C3D_RenderTargetClear(renderer.target, C3D_CLEAR_ALL, 0x000000ff, 0);
  const auto bind_target = [] {
    C3D_FrameDrawOn(renderer.target);
    C3D_SetViewport((height - active_height) / 2, 0, active_height, width);
  };
  bind_target();
  C3D_BindProgram(&renderer.program);
  C3D_AttrInfo attrs;
  AttrInfo_Init(&attrs);
  AttrInfo_AddLoader(&attrs, 0, GPU_FLOAT, 4);
  AttrInfo_AddLoader(&attrs, 1, GPU_FLOAT, 4);
  AttrInfo_AddLoader(&attrs, 2, GPU_FLOAT, 3);
  C3D_SetAttrInfo(&attrs);
  C3D_BufInfo buffers;
  BufInfo_Init(&buffers);
  BufInfo_Add(&buffers, renderer.vertices, sizeof(GeometryVertex), 3, 0x210);
  C3D_SetBufInfo(&buffers);

  std::size_t vertex_count = 0;
  const auto end_pass = [&] {
    if (vertex_count)
      GSPGPU_FlushDataCache(renderer.vertices,
                            vertex_count * sizeof(GeometryVertex));
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
  };
  for (const auto &batch : list) {
    // Off-screen PSP render targets need their own render passes.
    const auto &s = batch.state;
    const auto count = batch.vertices.size();
    if (s.render_target_stride < 400 || s.render_target_height < 240 ||
        count > vertex_capacity)
      continue;
    u32 capacity, used;
    GPUCMD_GetBuffer(nullptr, &capacity, &used);
    // Leave room for state changes, the draw and command-list finalization.
    if (vertex_count + count > vertex_capacity || capacity - used < 4096) {
      end_pass();
      if (!C3D_FrameBegin(0))
        return true;
      vertex_count = 0;
      renderer.transfer_used = 0;
      renderer.queued_transfers = 0;
      bind_target();
    }
    auto *texture = upload_texture(batch);
    const auto scale_u = texture ? float(batch.width) / texture->width : 1.0f;
    const auto scale_v = texture ? float(batch.height) / texture->height : 1.0f;
    const auto crop_x = float(s.render_target_width) / 480.0f;
    const auto crop_y = float(s.render_target_height) / 272.0f;
    if (s.position_transform) {
      const auto &transform = *s.position_transform;
      const auto &m = transform.rows;
      const auto set_row = [](int uniform, const float *row, const float *w,
                              float scale, float bias) {
        C3D_FVUnifSet(GPU_VERTEX_SHADER, uniform, row[0] * scale + w[0] * bias,
                      row[1] * scale + w[1] * bias,
                      row[2] * scale + w[2] * bias,
                      row[3] * scale + w[3] * bias);
      };
      set_row(renderer.clip_x, m.data() + 4, m.data() + 12, crop_y, 1 - crop_y);
      set_row(renderer.clip_y, m.data(), m.data() + 12, -crop_x, 1 - crop_x);
      set_row(renderer.clip_z, m.data() + 8, m.data() + 12, 1,
              transform.clamp_depth ? 0 : -1);
      set_row(renderer.clip_w, m.data() + 12, m.data() + 12, 1, 0);
      C3D_BoolUnifSet(GPU_VERTEX_SHADER, renderer.clamp_depth,
                      transform.clamp_depth);
    } else {
      C3D_FVUnifSet(GPU_VERTEX_SHADER, renderer.clip_x, 0, crop_y, 0,
                    1 - crop_y);
      C3D_FVUnifSet(GPU_VERTEX_SHADER, renderer.clip_y, -crop_x, 0, 0,
                    1 - crop_x);
      C3D_FVUnifSet(GPU_VERTEX_SHADER, renderer.clip_z, 0, 0, 1, -1);
      C3D_FVUnifSet(GPU_VERTEX_SHADER, renderer.clip_w, 0, 0, 0, 1);
      C3D_BoolUnifSet(GPU_VERTEX_SHADER, renderer.clamp_depth, false);
    }
    C3D_FVUnifSet(GPU_VERTEX_SHADER, renderer.texture_scale, scale_u, scale_v,
                  0, 0);
    std::memcpy(renderer.vertices + vertex_count, batch.vertices.data(),
                count * sizeof(GeometryVertex));
    set_draw_state(batch, texture);
    C3D_DrawArrays(batch.primitive, vertex_count, count);
    vertex_count += count;
  }
  end_pass();
  return true;
}

void shutdown_geometry() {
  if (!renderer.active)
    return;
  C3D_FrameSync();
  clear_textures();
  if (renderer.shader) {
    shaderProgramFree(&renderer.program);
    DVLB_Free(renderer.shader);
  }
  if (renderer.vertices)
    linearFree(renderer.vertices);
  if (renderer.transfer_pixels)
    linearFree(renderer.transfer_pixels);
  if (renderer.target)
    C3D_RenderTargetDelete(renderer.target);
  C3D_Fini();
  renderer.active = false;
}
} // namespace n3ds

void begin_ge_frame() {
  std::lock_guard lock(renderer.mutex);
  renderer.building.clear();
}

void end_ge_frame() {
  std::lock_guard lock(renderer.mutex);
  renderer.pending.insert(renderer.pending.end(),
                          std::make_move_iterator(renderer.building.begin()),
                          std::make_move_iterator(renderer.building.end()));
  renderer.building.clear();
}

void present_ge_frame() {
  std::lock_guard lock(renderer.mutex);
  if (!renderer.pending.empty())
    renderer.presented = std::move(renderer.pending);
}

void submit_ge_primitive(
    std::uint32_t type, std::vector<GeometryVertex> vertices,
    std::shared_ptr<const std::vector<std::uint8_t>> texture, std::uint32_t w,
    std::uint32_t h, GeometryState state) {
  if (vertices.empty() || (type != 3 && type != 4))
    return;
  std::lock_guard lock(renderer.mutex);
  renderer.building.push_back({type == 3 ? GPU_TRIANGLES : GPU_TRIANGLE_STRIP,
                               std::move(vertices), std::move(texture), w, h,
                               state});
}

ge::CacheMetrics ge_cache_metrics() { return {}; }
void reset_ge_cache_metrics() {}
} // namespace refract::host
