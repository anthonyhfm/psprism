#include "geometry.hpp"
#include "frame_profile.hpp"
#include "ge/ge_list_probe.hpp"
#include "host/host.hpp"
#include "raw_geometry.hpp"

#include <3ds.h>
#include <citro3d.h>

#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <tuple>
#include <utility>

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

struct DisplayTarget {
  std::uint32_t address, stride, format;
  bool operator==(const DisplayTarget &) const = default;
};

struct Renderer {
  std::mutex mutex;
  // The GE producer owns building/pending under the guest graphics lock.
  // The display thread owns drawing. Only the exchange uses this mutex.
  std::vector<Batch> building, pending, presented, drawing;
  std::optional<DisplayTarget> last_target;
  C3D_RenderTarget *target{};
  DVLB_s *shader{};
  shaderProgram_s program{};
  std::uint8_t *vertices{};
  std::uint32_t *transfer_pixels{};
  std::size_t transfer_used{};
  unsigned queued_transfers{};
  int clip_x{}, clip_y{}, clip_z{}, clip_w{}, clamp_depth{}, texture_scale{};
  struct {
    int raw_vertex{}, packed_color{}, signed_uv{}, signed_weights{};
    int skin{}, lighting{}, lights{}, bone_loop{}, light_loop{};
    int project_uv{}, shade_uv{}, from_uv{}, from_normal{}, unit_normal{};
    int normal_needed{}, world_needed{};
    int scales{}, uv{}, color_divisor{}, color_period{}, color_reciprocal{};
    int color_factor{}, color_material{}, mat_ambient{}, mat_diffuse{};
    int model_ambient{}, emission{};
    std::array<int, 3> bone_rows{}, world{}, texture_rows{};
    int light_position{}, light_attenuation{}, light_ambient{}, light_diffuse{};
  } raw;
  std::atomic<bool> active{};
  std::map<TextureKey, UploadedTexture> textures;
  std::size_t texture_bytes{};
  std::size_t frame_number{};
};

Renderer renderer;
static_assert(sizeof(GeometryVertex) == 44);
constexpr std::size_t texture_budget = 8U << 20;
constexpr std::size_t transfer_capacity = 1U << 18;
constexpr unsigned width = 400, height = 240, active_height = 226;

bool same_raw_layout(const n3ds::RawVertexBatch &a,
                     const n3ds::RawVertexBatch &b) {
  return a.stride == b.stride && a.attribute_count == b.attribute_count &&
         a.attributes == b.attributes &&
         (a.material == b.material ||
          std::any_of(a.attributes.begin(),
                      a.attributes.begin() + a.attribute_count,
                      [](const auto &attr) { return attr.reg == 1; }));
}

struct RawUniformCache {
  std::array<std::optional<n3ds::VertexUniform>, C3D_FVUNIF_COUNT> floats;
  std::array<int, C3D_IVUNIF_COUNT> loop_counts{-1, -1, -1, -1};
  std::array<int, 16> booleans{};

  RawUniformCache() { booleans.fill(-1); }

  void set(int uniform, const n3ds::VertexUniform &v) {
    auto &previous = floats[uniform];
    if (previous != v) {
      previous = v;
      C3D_FVUnifSet(GPU_VERTEX_SHADER, uniform, v[0], v[1], v[2], v[3]);
    }
  }

  void set_bool(int uniform, bool value) {
    auto &previous = booleans[uniform - 0x68];
    if (previous != value) {
      previous = value;
      C3D_BoolUnifSet(GPU_VERTEX_SHADER, uniform, value);
    }
  }

  void set_loop(int uniform, int count) {
    auto &previous = loop_counts[uniform - 0x60];
    if (previous != count) {
      previous = count;
      C3D_IVUnifSet(GPU_VERTEX_SHADER, uniform, count - 1, 0, 1, 0);
    }
  }
};

void bind_raw_vertices(const n3ds::RawVertexBatch &mesh,
                       const std::uint8_t *buffer) {
  constexpr GPU_FORMATS formats[] = {GPU_BYTE, GPU_UNSIGNED_BYTE, GPU_SHORT,
                                     GPU_FLOAT};
  C3D_AttrInfo attrs;
  AttrInfo_Init(&attrs);
  unsigned inputs = 0;
  u64 permutation = 0;
  for (unsigned i = 0; i < mesh.attribute_count; ++i) {
    const auto &attribute = mesh.attributes[i];
    const auto slot = AttrInfo_AddLoader(
        &attrs, attribute.reg, formats[static_cast<unsigned>(attribute.format)],
        attribute.components);
    permutation |= static_cast<u64>(slot) << (i * 4);
    inputs |= 1U << attribute.reg;
  }
  for (unsigned reg = 1; reg < 6; ++reg) {
    if (inputs & (1U << reg))
      continue;
    const auto slot = AttrInfo_AddFixed(&attrs, reg);
    if (reg == 1) {
      const auto &m = mesh.material;
      C3D_FixedAttribSet(slot, m[0] * 255, m[1] * 255, m[2] * 255, m[3] * 255);
    } else {
      C3D_FixedAttribSet(slot, 0, 0, 0, 0);
    }
  }
  C3D_SetAttrInfo(&attrs);
  C3D_BufInfo buffers;
  BufInfo_Init(&buffers);
  BufInfo_Add(&buffers, buffer, mesh.stride, mesh.attribute_count, permutation);
  C3D_SetBufInfo(&buffers);
}
void set_raw_uniforms(const n3ds::RawVertexBatch &mesh,
                      RawUniformCache &cache) {
  const auto &u = renderer.raw;
  cache.set_bool(u.raw_vertex, true);
  cache.set_bool(u.packed_color, mesh.packed_color);
  cache.set_bool(u.signed_uv, mesh.signed_uv);
  cache.set_bool(u.signed_weights, mesh.signed_weights);
  cache.set_bool(u.skin, mesh.weight_count != 0);
  cache.set_bool(u.lighting, mesh.lighting);
  cache.set_bool(u.lights, mesh.light_count != 0);
  cache.set_bool(u.normal_needed, mesh.needs_normal());
  cache.set_bool(u.world_needed, mesh.needs_world_normal());
  cache.set_bool(u.project_uv, mesh.mapping == 1);
  cache.set_bool(u.shade_uv, mesh.mapping == 2);
  if (mesh.mapping) {
    cache.set(u.texture_rows[0], mesh.texture_rows[0]);
    cache.set(u.texture_rows[1], mesh.texture_rows[1]);
    if (mesh.mapping == 1) {
      cache.set(u.texture_rows[2], mesh.texture_rows[2]);
      cache.set_bool(u.from_uv, mesh.projection_source == 1);
      cache.set_bool(u.from_normal, mesh.projection_source >= 2);
      cache.set_bool(u.unit_normal, mesh.projection_source == 2);
    }
  }
  cache.set(u.scales, mesh.scales);
  cache.set(u.uv, mesh.uv);
  if (mesh.packed_color) {
    cache.set(u.color_divisor, mesh.color_divisor);
    cache.set(u.color_period, mesh.color_period);
    cache.set(u.color_factor, mesh.color_factor);
    const auto &p = mesh.color_period;
    cache.set(u.color_reciprocal, {1 / p[0], 1 / p[1], 1 / p[2], 1 / p[3]});
  }
  if (mesh.weight_count) {
    cache.set_loop(u.bone_loop, mesh.weight_count);
    for (unsigned row = 0; row < 3; ++row)
      for (unsigned bone = 0; bone < mesh.weight_count; ++bone)
        cache.set(u.bone_rows[row] + bone, mesh.bone_rows[row][bone]);
  }
  if (mesh.needs_world_normal())
    for (unsigned row = 0; row < 3; ++row)
      cache.set(u.world[row], mesh.world[row]);
  if (mesh.lighting || mesh.needs_normal())
    cache.set(u.color_material, mesh.color_material);
  if (mesh.lighting) {
    cache.set(u.mat_ambient, mesh.material_ambient);
    cache.set(u.mat_diffuse, mesh.material_diffuse);
    cache.set(u.model_ambient, mesh.light_model_ambient);
    cache.set(u.emission, mesh.emission);
    if (mesh.light_count) {
      cache.set_loop(u.light_loop, mesh.light_count);
      for (unsigned i = 0; i < mesh.light_count; ++i) {
        const auto &light = mesh.lights[i];
        cache.set(u.light_position + i, light.position);
        cache.set(u.light_attenuation + i, light.attenuation);
        cache.set(u.light_ambient + i, light.ambient);
        cache.set(u.light_diffuse + i, light.diffuse);
      }
    }
  }
}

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
  renderer.vertices =
      static_cast<std::uint8_t *>(linearAlloc(vertex_buffer_bytes));
  renderer.shader = DVLB_ParseFile(
      const_cast<std::uint32_t *>(psprism_3ds_shader), psprism_3ds_shader_size);
  if (!renderer.target || !renderer.vertices || !renderer.shader) {
    shutdown_geometry();
    return false;
  }
  if (!renderer.shader->numDVLE ||
      R_FAILED(shaderProgramInit(&renderer.program)) ||
      R_FAILED(
          shaderProgramSetVsh(&renderer.program, &renderer.shader->DVLE[0])) ||
      !renderer.program.vertexShader) {
    shutdown_geometry();
    return false;
  }
  // Validate shader bindings once before indexing the uniform caches in the
  // draw loop. Integer and boolean locations include the PICA register base.
  bool valid = true;
  const auto lookup = [&](const char *name, int first, int size, int count) {
    const int id =
        shaderInstanceGetUniformLocation(renderer.program.vertexShader, name);
    if (id < first || id > first + size - count) {
      std::fprintf(stderr, "[psprism:display] invalid uniform %s (%d)\n", name,
                   id);
      valid = false;
    }
    return id;
  };
  const auto loc = [&](const char *name, int count = 1) {
    return lookup(name, 0, C3D_FVUNIF_COUNT, count);
  };
  const auto integer = [&](const char *name) {
    return lookup(name, 0x60, C3D_IVUNIF_COUNT, 1);
  };
  const auto boolean = [&](const char *name) {
    return lookup(name, 0x68, 16, 1);
  };
  renderer.clip_x = loc("clip_x");
  renderer.clip_y = loc("clip_y");
  renderer.clip_z = loc("clip_z");
  renderer.clip_w = loc("clip_w");
  renderer.clamp_depth = boolean("clamp_depth");
  renderer.texture_scale = loc("texture_scale");
  renderer.raw = {
      .raw_vertex = boolean("raw_vertex"),
      .packed_color = boolean("packed_color"),
      .signed_uv = boolean("signed_uv"),
      .signed_weights = boolean("signed_weights"),
      .skin = boolean("skin"),
      .lighting = boolean("lighting"),
      .lights = boolean("lights"),
      .bone_loop = integer("bone_loop"),
      .light_loop = integer("light_loop"),
      .project_uv = boolean("project_uv"),
      .shade_uv = boolean("shade_uv"),
      .from_uv = boolean("from_uv"),
      .from_normal = boolean("from_normal"),
      .unit_normal = boolean("unit_normal"),
      .normal_needed = boolean("normal_needed"),
      .world_needed = boolean("world_needed"),
      .scales = loc("raw_scale"),
      .uv = loc("raw_uv"),
      .color_divisor = loc("color_divisor"),
      .color_period = loc("color_period"),
      .color_reciprocal = loc("color_reciprocal"),
      .color_factor = loc("color_factor"),
      .color_material = loc("color_material"),
      .mat_ambient = loc("mat_ambient"),
      .mat_diffuse = loc("mat_diffuse"),
      .model_ambient = loc("model_ambient"),
      .emission = loc("emission"),
      .bone_rows = {loc("bone_x", 8), loc("bone_y", 8), loc("bone_z", 8)},
      .world = {loc("world_x"), loc("world_y"), loc("world_z")},
      .texture_rows = {loc("tex_u"), loc("tex_v"), loc("tex_q")},
      .light_position = loc("light_position", 4),
      .light_attenuation = loc("light_attenuation", 4),
      .light_ambient = loc("light_ambient", 4),
      .light_diffuse = loc("light_diffuse", 4),
  };
  if (!valid) {
    shutdown_geometry();
    return false;
  }
  renderer.transfer_pixels = static_cast<std::uint32_t *>(
      linearAlloc(transfer_capacity * sizeof(std::uint32_t)));
  return true;
}

bool draw_geometry() {
  if (!renderer.active)
    return false;
  auto &list = renderer.drawing;
  list.clear();
  {
    std::lock_guard lock(renderer.mutex);
    list.swap(renderer.presented);
  }
  if (list.empty())
    return false;

  const bool measure = ge::probe::active();
  {
    ge::probe::Scope timer(ge::probe::begin_pass, measure);
    // The frontend already wakes us on VBlank. Wait for the previous GPU
    // queue here, without waiting for another refresh.
    if (!C3D_FrameBegin(0))
      return false;
  }
  if (measure)
    ge::probe::presented.fetch_add(1, std::memory_order_relaxed);
  ++renderer.frame_number;
  renderer.transfer_used = 0;
  renderer.queued_transfers = 0;
  C3D_RenderTargetClear(renderer.target, C3D_CLEAR_ALL, 0x000000ff, 0);
  const auto bind_target = [] {
    C3D_FrameDrawOn(renderer.target);
    C3D_SetViewport((height - active_height) / 2, 0, active_height, width);
  };
  const auto bind_decoded = [] {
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
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, renderer.raw.raw_vertex, false);
  };
  {
    ge::probe::Scope timer(ge::probe::setup, measure);
    bind_target();
    C3D_BindProgram(&renderer.program);
    bind_decoded();
  }
  const n3ds::RawVertexBatch *bound_raw = nullptr;
  std::size_t raw_base = 0;
  RawUniformCache raw_uniforms;
  std::size_t vertex_bytes = 0;
  const auto end_pass = [&](bool present) {
    ge::probe::Scope timer(ge::probe::end_pass, measure);
    if (vertex_bytes)
      GSPGPU_FlushDataCache(renderer.vertices, vertex_bytes);
    // FrameEnd transfers every linked target that was drawn on. A full
    // command or vertex buffer only ends a pass. Keep the accumulated color
    // and depth in VRAM and swap the screen once the entire list is drawn.
    C3D_RenderTargetSetOutput(present ? renderer.target : nullptr, GFX_TOP,
                              GFX_LEFT,
                              GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                                  GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8));
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    if (frame_profile.enabled)
      frame_profile.passes.fetch_add(1, std::memory_order_relaxed);
  };
  for (const auto &batch : list) {
    // Off-screen PSP render targets need their own render passes.
    const auto &s = batch.state;
    const auto *raw = s.raw_vertices.get();
    const auto count = raw ? raw->vertex_count : batch.vertices.size();
    const auto bytes = count * (raw ? raw->stride : sizeof(GeometryVertex));
    const auto alignment = raw ? 16 : sizeof(GeometryVertex);
    auto reuse_raw_layout =
        raw && bound_raw && same_raw_layout(*raw, *bound_raw);
    if (s.render_target_stride < 400 || s.render_target_height < 240 ||
        bytes > vertex_buffer_bytes)
      continue;
    u32 capacity, used;
    GPUCMD_GetBuffer(nullptr, &capacity, &used);
    // Leave room for state changes, the draw and command-list finalization.
    auto offset =
        reuse_raw_layout
            ? vertex_bytes
            : ((vertex_bytes + alignment - 1) / alignment) * alignment;
    if (offset + bytes > vertex_buffer_bytes || capacity - used < 4096) {
      end_pass(false);
      if (!C3D_FrameBegin(0))
        return true;
      vertex_bytes = 0;
      offset = 0;
      reuse_raw_layout = false;
      renderer.transfer_used = 0;
      renderer.queued_transfers = 0;
      bind_target();
    }
    C3D_Tex *texture;
    {
      ge::probe::Scope timer(ge::probe::staging, measure);
      texture = upload_texture(batch);
    }
    {
      ge::probe::Scope timer(ge::probe::draw, measure);
      const auto scale_u = texture ? float(batch.width) / texture->width : 1.0f;
      const auto scale_v =
          texture ? float(batch.height) / texture->height : 1.0f;
      const auto crop_x = float(s.render_target_width) / 480.0f;
      const auto crop_y = float(s.render_target_height) / 272.0f;
      if (s.position_transform) {
        const auto &transform = *s.position_transform;
        const auto &m = transform.rows;
        const auto set_row = [](int uniform, const float *row, const float *w,
                                float scale, float bias) {
          C3D_FVUnifSet(
              GPU_VERTEX_SHADER, uniform, row[0] * scale + w[0] * bias,
              row[1] * scale + w[1] * bias, row[2] * scale + w[2] * bias,
              row[3] * scale + w[3] * bias);
        };
        set_row(renderer.clip_x, m.data() + 4, m.data() + 12, crop_y,
                1 - crop_y);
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
    }
    {
      ge::probe::Scope timer(ge::probe::staging, measure);
      if (raw)
        raw->stage(renderer.vertices + offset);
      else
        std::memcpy(renderer.vertices + offset, batch.vertices.data(), bytes);
    }
    {
      ge::probe::Scope timer(ge::probe::draw, measure);
      if (raw) {
        if (!reuse_raw_layout) {
          bind_raw_vertices(*raw, renderer.vertices + offset);
          raw_base = offset;
        }
        set_raw_uniforms(*raw, raw_uniforms);
      } else if (bound_raw) {
        bind_decoded();
        raw_uniforms.set_bool(renderer.raw.raw_vertex, false);
      }
      bound_raw = raw;
      set_draw_state(batch, texture);
      const auto first = raw ? (offset - raw_base) / raw->stride
                             : offset / sizeof(GeometryVertex);
      C3D_DrawArrays(batch.primitive, first, count);
    }
    vertex_bytes = offset + bytes;
  }
  end_pass(true);
  if (frame_profile.enabled)
    frame_profile.renders.fetch_add(1, std::memory_order_relaxed);
  return true;
}

bool consume_display_target(std::uint32_t address, std::uint32_t stride,
                            std::uint32_t format) {
  std::lock_guard lock(renderer.mutex);
  const auto target = std::exchange(renderer.last_target, std::nullopt);
  return renderer.active &&
         target == DisplayTarget{address & 0x1fffffffU, stride, format};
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

void begin_ge_frame() { renderer.building.clear(); }

void end_ge_frame() {
  if (renderer.pending.empty()) {
    renderer.pending.swap(renderer.building);
    return;
  }
  // A list can be submitted in fragments separated by stalls.
  renderer.pending.insert(renderer.pending.end(),
                          std::make_move_iterator(renderer.building.begin()),
                          std::make_move_iterator(renderer.building.end()));
  renderer.building.clear();
}

void present_ge_frame() {
  std::lock_guard lock(renderer.mutex);
  renderer.last_target.reset();
  if (!renderer.pending.empty()) {
    const auto &s = renderer.pending.back().state;
    if (s.render_target_stride >= width && s.render_target_height >= height)
      renderer.last_target =
          DisplayTarget{s.render_target_address, s.render_target_stride,
                        s.render_target_format};
    renderer.presented.swap(renderer.pending);
    renderer.pending.clear();
  }
}

void submit_ge_primitive(
    std::uint32_t type, std::vector<GeometryVertex> vertices,
    std::shared_ptr<const std::vector<std::uint8_t>> texture, std::uint32_t w,
    std::uint32_t h, GeometryState state) {
  if ((vertices.empty() && !state.raw_vertices) || (type != 3 && type != 4))
    return;
  renderer.building.emplace_back(type == 3 ? GPU_TRIANGLES : GPU_TRIANGLE_STRIP,
                                 std::move(vertices), std::move(texture), w, h,
                                 std::move(state));
}

ge::CacheMetrics ge_cache_metrics() { return {}; }
void reset_ge_cache_metrics() {}
} // namespace refract::host
