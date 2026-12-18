#include "host.hpp"
#include "ge/ge_framebuffer_source.hpp"
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
#include "desktop_dialogs.hpp"
#endif

#if !defined(__APPLE__)
#error "This psprism frontend requires macOS"
#endif

#include <netinet/in.h>

#import <AppKit/AppKit.h>
#import <GameController/GameController.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

constexpr std::uint32_t psp_select = 0x000001U;
constexpr std::uint32_t psp_start = 0x000008U;
constexpr std::uint32_t psp_up = 0x000010U;
constexpr std::uint32_t psp_right = 0x000020U;
constexpr std::uint32_t psp_down = 0x000040U;
constexpr std::uint32_t psp_left = 0x000080U;
constexpr std::uint32_t psp_l = 0x000100U;
constexpr std::uint32_t psp_r = 0x000200U;
constexpr std::uint32_t psp_triangle = 0x001000U;
constexpr std::uint32_t psp_circle = 0x002000U;
constexpr std::uint32_t psp_cross = 0x004000U;
constexpr std::uint32_t psp_square = 0x008000U;

std::uint32_t normalized_vram_address(std::uint32_t address) {
  if (address < 0x00200000U ||
      (address & 0x0fe00000U) == 0x04000000U)
    return 0x04000000U | (address & 0x001fffffU);
  return address;
}

float render_target_texture_scale(std::uint32_t declared_size,
                                  std::size_t target_size) {
  if (declared_size == 0U || target_size == 0U) return 1.0F;
  return static_cast<float>(declared_size) /
         static_cast<float>(target_size);
}

float render_target_geometry_scale(bool through_coordinates,
                                   std::uint32_t declared_size,
                                   std::size_t target_size) {
  return through_coordinates
             ? render_target_texture_scale(declared_size, target_size)
             : 1.0F;
}

struct RenderTargetAddressOffset {
  std::uint32_t x{};
  std::uint32_t y{};
};

std::optional<RenderTargetAddressOffset> render_target_address_offset(
    std::uint32_t texture_address, std::uint32_t target_address,
    std::uint32_t target_stride, std::size_t target_width,
    std::size_t target_height, std::uint32_t target_format,
    std::uint32_t texture_format) {
  if (target_stride == 0U || target_format != texture_format ||
      texture_address < target_address)
    return std::nullopt;
  const std::uint32_t bytes_per_pixel = target_format == 3U ? 4U : 2U;
  const auto row_bytes = target_stride * bytes_per_pixel;
  const auto byte_offset = texture_address - target_address;
  const auto x_bytes = byte_offset % row_bytes;
  if (x_bytes % bytes_per_pixel != 0U) return std::nullopt;
  const RenderTargetAddressOffset result{x_bytes / bytes_per_pixel,
                                         byte_offset / row_bytes};
  if (result.x >= target_width || result.y >= target_height)
    return std::nullopt;
  return result;
}

std::uint64_t depth_target_cache_key(std::uint32_t depth_target_address,
                                     std::uint32_t width,
                                     std::uint32_t height) {
  return (static_cast<std::uint64_t>(depth_target_address) << 32U) |
         (static_cast<std::uint64_t>(width & 0xffffU) << 16U) |
         (height & 0xffffU);
}

struct GeometryBatch {
  MTLPrimitiveType type;
  std::vector<refract::host::GeometryVertex> vertices;
  std::shared_ptr<const std::vector<std::uint8_t>> texture;
  std::uint32_t texture_width{};
  std::uint32_t texture_height{};
  refract::host::GeometryState state;
};

struct FragmentState {
  std::uint32_t color_test{};
  std::uint32_t color_function{1};
  std::uint32_t color_reference{};
  std::uint32_t color_mask{0x00ffffff};
  std::uint32_t alpha_test{};
  std::uint32_t alpha_function{1};
  std::uint32_t alpha_reference{};
  std::uint32_t alpha_mask{0xff};
  std::uint32_t texture_function{};
  std::uint32_t texture_alpha_used{1};
  std::uint32_t texture_color_double{};
  std::uint32_t texture_environment_color{};
  std::uint32_t stencil_alpha_operation{};
  std::uint32_t stencil_reference{};
};

std::uint8_t geometry_color_write_mask(
    const refract::host::GeometryState& state) {
  auto mask = state.color_write_mask;
  if (state.render_target_format != 3U ||
      (!state.stencil_test && !state.clear_stencil))
    return mask;

  const auto operation =
      state.clear_stencil ? 2U : state.stencil_depth_pass;
  if ((operation != 1U && operation != 2U) ||
      state.stencil_write_mask != 0xffU)
    mask &= static_cast<std::uint8_t>(~0x08U);
  return mask;
}

MTLBlendFactor psp_blend_factor(std::uint32_t factor,
                                std::uint32_t fixed_color, bool source) {
  if (factor >= 10U) {
    if ((fixed_color & 0x00ffffffU) == 0U)
      return MTLBlendFactorZero;
    if ((fixed_color & 0x00ffffffU) == 0x00ffffffU)
      return MTLBlendFactorOne;
    return MTLBlendFactorBlendColor;
  }
  constexpr MTLBlendFactor source_factors[] = {
      MTLBlendFactorDestinationColor,
      MTLBlendFactorOneMinusDestinationColor,
      MTLBlendFactorSourceAlpha,
      MTLBlendFactorOneMinusSourceAlpha,
      MTLBlendFactorDestinationAlpha,
      MTLBlendFactorOneMinusDestinationAlpha,
      MTLBlendFactorSourceAlpha,
      MTLBlendFactorOneMinusSourceAlpha,
      MTLBlendFactorDestinationAlpha,
      MTLBlendFactorOneMinusDestinationAlpha,
  };
  constexpr MTLBlendFactor destination_factors[] = {
      MTLBlendFactorSourceColor,
      MTLBlendFactorOneMinusSourceColor,
      MTLBlendFactorSourceAlpha,
      MTLBlendFactorOneMinusSourceAlpha,
      MTLBlendFactorDestinationAlpha,
      MTLBlendFactorOneMinusDestinationAlpha,
      MTLBlendFactorSourceAlpha,
      MTLBlendFactorOneMinusSourceAlpha,
      MTLBlendFactorDestinationAlpha,
      MTLBlendFactorOneMinusDestinationAlpha,
  };
  return source ? source_factors[factor] : destination_factors[factor];
}

MTLBlendOperation psp_blend_operation(std::uint32_t equation) {
  switch (equation) {
    case 1U: return MTLBlendOperationSubtract;
    case 2U: return MTLBlendOperationReverseSubtract;
    case 3U: return MTLBlendOperationMin;
    case 4U: return MTLBlendOperationMax;
    default: return MTLBlendOperationAdd;
  }
}

MTLCompareFunction psp_compare_function(std::uint32_t function) {
  constexpr MTLCompareFunction functions[] = {
      MTLCompareFunctionNever,        MTLCompareFunctionAlways,
      MTLCompareFunctionEqual,        MTLCompareFunctionNotEqual,
      MTLCompareFunctionLess,         MTLCompareFunctionLessEqual,
      MTLCompareFunctionGreater,      MTLCompareFunctionGreaterEqual,
  };
  return functions[std::min(function, 7U)];
}

MTLStencilOperation psp_stencil_operation(std::uint32_t operation) {
  switch (operation) {
    case 1U: return MTLStencilOperationZero;
    case 2U: return MTLStencilOperationReplace;
    case 3U: return MTLStencilOperationInvert;
    case 4U: return MTLStencilOperationIncrementClamp;
    case 5U: return MTLStencilOperationDecrementClamp;
    default: return MTLStencilOperationKeep;
  }
}

std::mutex geometry_mutex;
std::vector<GeometryBatch> building_geometry_batches;
std::vector<GeometryBatch> pending_geometry_batches;
std::vector<GeometryBatch> presented_geometry_batches;
std::mutex vertex_buffer_pool_mutex;
NSMutableArray<id<MTLBuffer>>* vertex_buffer_pool;
refract::ge::CacheMetricsAccumulator ge_cache_counters;
refract::ge::FramebufferSourceTracker framebuffer_sources;
std::atomic_uint32_t display_framebuffer_address{0x04000000U};
std::atomic_uint32_t ge_presented_frames{};
std::atomic_uint32_t keyboard_buttons{};
std::atomic_uint32_t keyboard_latched_buttons{};
std::atomic_uint32_t keyboard_analog_directions{};
std::atomic_bool verbose_logging{};
std::atomic_bool frontend_exit_requested{};
id keyboard_event_monitor;
id mouse_event_monitor;

constexpr std::uint32_t analog_left = 1U << 0U;
constexpr std::uint32_t analog_right = 1U << 1U;
constexpr std::uint32_t analog_up = 1U << 2U;
constexpr std::uint32_t analog_down = 1U << 3U;

void update_keyboard_mask(std::atomic_uint32_t& state, std::uint32_t mask,
                          bool pressed) {
  if (pressed)
    state.fetch_or(mask, std::memory_order_relaxed);
  else
    state.fetch_and(~mask, std::memory_order_relaxed);
}

void update_keyboard_button(std::uint32_t mask, bool pressed) {
  update_keyboard_mask(keyboard_buttons, mask, pressed);
  if (pressed) {
    keyboard_latched_buttons.fetch_or(mask, std::memory_order_relaxed);
  }
}

bool update_keyboard_key(unsigned short key_code, bool pressed) {
  switch (key_code) {
    case 126: update_keyboard_button(psp_up, pressed); break;
    case 124: update_keyboard_button(psp_right, pressed); break;
    case 125: update_keyboard_button(psp_down, pressed); break;
    case 123: update_keyboard_button(psp_left, pressed); break;
    case 12: update_keyboard_button(psp_l, pressed); break;
    case 14: update_keyboard_button(psp_r, pressed); break;
    case 34: update_keyboard_button(psp_triangle, pressed); break;
    case 37: update_keyboard_button(psp_circle, pressed); break;
    case 40: update_keyboard_button(psp_cross, pressed); break;
    case 38: update_keyboard_button(psp_square, pressed); break;
    case 36: update_keyboard_button(psp_start, pressed); break;
    case 60: update_keyboard_button(psp_select, pressed); break;
    case 0:
      update_keyboard_mask(keyboard_analog_directions, analog_left, pressed);
      break;
    case 2:
      update_keyboard_mask(keyboard_analog_directions, analog_right, pressed);
      break;
    case 13:
      update_keyboard_mask(keyboard_analog_directions, analog_up, pressed);
      break;
    case 1:
      update_keyboard_mask(keyboard_analog_directions, analog_down, pressed);
      break;
    default: return false;
  }
  return true;
}

#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
refract::desktop::DialogFrame current_dialog_frame();
#endif

@interface PsprismRenderer : NSObject <MTKViewDelegate>
@property(nonatomic, strong) id<MTLDevice> device;
@property(nonatomic, strong) id<MTLCommandQueue> queue;
@property(nonatomic, strong) id<MTLRenderPipelineState> pipeline;
@property(nonatomic, strong) id<MTLRenderPipelineState> dialogPipeline;
@property(nonatomic, strong) id<MTLRenderPipelineState> geometryPipeline;
@property(nonatomic, strong) id<MTLRenderPipelineState> texturedGeometryPipeline;
@property(nonatomic, strong) id<MTLRenderPipelineState> framebufferGeometryPipeline;
@property(nonatomic, strong) id<MTLRenderPipelineState> blendedGeometryPipeline;
@property(nonatomic, strong) id<MTLRenderPipelineState> blendedTexturedGeometryPipeline;
@property(nonatomic, strong) id<MTLLibrary> shaderLibrary;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, id<MTLRenderPipelineState>>* blendPipelines;
@property(nonatomic, strong) id<MTLTexture> texture;
@property(nonatomic, strong) id<MTLTexture> dialogTexture;
@property(nonatomic, strong) NSArray<id<MTLDepthStencilState>>* depthStates;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, id<MTLDepthStencilState>>* stencilStates;
@property(nonatomic, strong) NSArray<id<MTLSamplerState>>* samplerStates;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, id<MTLTexture>>* renderTargets;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, NSNumber*>* renderTargetStrides;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, NSNumber*>* renderTargetFormats;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, NSNumber*>* renderTargetDepthAddresses;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, id<MTLTexture>>* cpuFramebuffers;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, id<MTLTexture>>* depthTargets;
@property(nonatomic, strong) NSMutableDictionary<NSNumber*, id<MTLTexture>>* stencilTargetViews;
@property(nonatomic, strong) NSMutableDictionary<NSString*, id<MTLTexture>>* uploadedTextures;
@property(nonatomic, strong) NSMutableDictionary<NSString*, NSNumber*>* uploadedTextureHashes;
- (id<MTLTexture>)uploadedTextureForBatch:(const GeometryBatch&)batch;
@end

@implementation PsprismRenderer
- (instancetype)initWithView:(MTKView*)view {
  self = [super init];
  if (self == nil) return nil;
  self.device = view.device;
  self.queue = [self.device newCommandQueue];
  self.renderTargets = [NSMutableDictionary dictionary];
  self.renderTargetStrides = [NSMutableDictionary dictionary];
  self.renderTargetFormats = [NSMutableDictionary dictionary];
  self.renderTargetDepthAddresses = [NSMutableDictionary dictionary];
  self.cpuFramebuffers = [NSMutableDictionary dictionary];
  self.depthTargets = [NSMutableDictionary dictionary];
  self.stencilTargetViews = [NSMutableDictionary dictionary];
  self.stencilStates = [NSMutableDictionary dictionary];
  self.uploadedTextures = [NSMutableDictionary dictionary];
  self.uploadedTextureHashes = [NSMutableDictionary dictionary];
  {
    std::lock_guard lock(vertex_buffer_pool_mutex);
    if (vertex_buffer_pool == nil)
      vertex_buffer_pool = [NSMutableArray array];
  }
  NSString* source = @R"METAL(
    #include <metal_stdlib>
    using namespace metal;
    struct VertexOut { float4 position [[position]]; float2 uv; };
    vertex VertexOut psprism_vertex(
        uint id [[vertex_id]], constant float2& texture_scale [[buffer(0)]]) {
      constexpr float2 positions[] = {{-1.0,-1.0},{3.0,-1.0},{-1.0,3.0}};
      constexpr float2 texcoords[] = {{0.0,1.0},{2.0,1.0},{0.0,-1.0}};
      return {float4(positions[id], 0.0, 1.0),
              texcoords[id] * texture_scale};
    }
    fragment float4 psprism_fragment(VertexOut in [[stage_in]],
                                     texture2d<float> image [[texture(0)]]) {
      constexpr sampler nearest(filter::nearest, address::clamp_to_edge);
      return image.sample(nearest, in.uv);
    }
    vertex VertexOut psprism_dialog_vertex(
        uint id [[vertex_id]], constant float2& clip_scale [[buffer(0)]]) {
      constexpr float2 positions[] = {
          {-1.0,-1.0},{1.0,-1.0},{-1.0,1.0},
          {-1.0,1.0},{1.0,-1.0},{1.0,1.0}};
      constexpr float2 texcoords[] = {
          {0.0,1.0},{1.0,1.0},{0.0,0.0},
          {0.0,0.0},{1.0,1.0},{1.0,0.0}};
      return {float4(positions[id] * clip_scale, 0.0, 1.0), texcoords[id]};
    }
    struct GeometryVertex {
      packed_float4 position;
      packed_float4 color;
      packed_float3 texture;
    };
    struct GeometryOut {
      float4 position [[position]];
      float4 color;
      float3 texture;
    };
    struct FragmentState {
      uint color_test;
      uint color_function;
      uint color_reference;
      uint color_mask;
      uint alpha_test;
      uint alpha_function;
      uint alpha_reference;
      uint alpha_mask;
      uint texture_function;
      uint texture_alpha_used;
      uint texture_color_double;
      uint texture_environment_color;
      uint stencil_alpha_operation;
      uint stencil_reference;
    };
    bool psprism_compare(uint value, uint reference, uint function) {
      switch (function) {
        case 0: return false;
        case 1: return true;
        case 2: return value == reference;
        case 3: return value != reference;
        case 4: return value < reference;
        case 5: return value <= reference;
        case 6: return value > reference;
        default: return value >= reference;
      }
    }
    float4 psprism_fragment_tests(float4 color, constant FragmentState& state) {
      uint3 rgb = uint3(round(saturate(color.rgb) * 255.0));
      uint packed_rgb = rgb.r | (rgb.g << 8) | (rgb.b << 16);
      uint masked_rgb = packed_rgb & state.color_mask & 0x00ffffff;
      uint masked_reference =
          state.color_reference & state.color_mask & 0x00ffffff;
      bool color_passes = state.color_function == 1 ||
                          (state.color_function == 2 &&
                           masked_rgb == masked_reference) ||
                          (state.color_function == 3 &&
                           masked_rgb != masked_reference);
      if (state.color_test != 0 && !color_passes)
        discard_fragment();
      uint alpha = uint(round(saturate(color.a) * 255.0)) & state.alpha_mask;
      uint reference = state.alpha_reference & state.alpha_mask;
      if (state.alpha_test != 0 &&
          !psprism_compare(alpha, reference, state.alpha_function))
        discard_fragment();
      if (state.stencil_alpha_operation == 1)
        color.a = 0.0;
      else if (state.stencil_alpha_operation == 2)
        color.a = float(state.stencil_reference) / 255.0;
      return color;
    }
    float4 psprism_texture_combine(float4 texture_color, float4 primary,
                                   constant FragmentState& state) {
      bool use_alpha = state.texture_alpha_used != 0;
      float alpha = use_alpha ? texture_color.a * primary.a : primary.a;
      switch (state.texture_function) {
        case 1:
          return float4(mix(primary.rgb, texture_color.rgb,
                            use_alpha ? texture_color.a : 1.0), primary.a);
        case 2: {
          float3 environment = float3(
              float(state.texture_environment_color & 0xff) / 255.0,
              float((state.texture_environment_color >> 8) & 0xff) / 255.0,
              float((state.texture_environment_color >> 16) & 0xff) / 255.0);
          return float4(mix(primary.rgb, environment, texture_color.rgb), alpha);
        }
        case 3:
          return float4(texture_color.rgb,
                        use_alpha ? texture_color.a : primary.a);
        case 4:
          return float4(texture_color.rgb + primary.rgb, alpha);
        default:
          return float4(texture_color.rgb * primary.rgb, alpha);
      }
    }
    vertex GeometryOut psprism_geometry_vertex(
        uint id [[vertex_id]], device const GeometryVertex* vertices [[buffer(0)]],
        constant float4& texture_transform [[buffer(1)]],
        constant float2& target_scale [[buffer(2)]]) {
      float4 position = vertices[id].position;
      position.x = position.x * target_scale.x +
                   position.w * (target_scale.x - 1.0);
      position.y = position.y * target_scale.y +
                   position.w * (1.0 - target_scale.y);
      float3 texture = vertices[id].texture;
      texture.xy = texture.xy * texture_transform.xy +
                   texture_transform.zw * texture.z;
      return {position, vertices[id].color, texture};
    }
    fragment float4 psprism_geometry_fragment(
        GeometryOut in [[stage_in]], constant FragmentState& state [[buffer(1)]]) {
      return psprism_fragment_tests(in.color, state);
    }
    fragment float4 psprism_textured_geometry_fragment(
        GeometryOut in [[stage_in]], texture2d<float> image [[texture(0)]],
        sampler texture_sampler [[sampler(0)]],
        constant FragmentState& state [[buffer(1)]]) {
      float q = in.texture.z >= 0.0
                    ? max(in.texture.z, 0.000001)
                    : min(in.texture.z, -0.000001);
      float4 color = psprism_texture_combine(
          image.sample(texture_sampler, in.texture.xy / q), in.color, state);
      if (state.texture_color_double != 0)
        color.rgb *= 2.0;
      return psprism_fragment_tests(color, state);
    }
    fragment float4 psprism_framebuffer_geometry_fragment(
        GeometryOut in [[stage_in]], texture2d<float> image [[texture(0)]],
        sampler texture_sampler [[sampler(0)]],
        constant FragmentState& state [[buffer(1)]]) {
      float q = in.texture.z >= 0.0
                    ? max(in.texture.z, 0.000001)
                    : min(in.texture.z, -0.000001);
      float2 uv = in.texture.xy / q;
      float4 texture_color = image.sample(texture_sampler, uv);
      float4 color = psprism_texture_combine(texture_color, in.color, state);
      if (state.texture_color_double != 0) color.rgb *= 2.0;
      return psprism_fragment_tests(color, state);
    }
  )METAL";
  NSError* error = nil;
  id<MTLLibrary> library = [self.device newLibraryWithSource:source
                                                    options:nil
                                                      error:&error];
  if (library == nil) {
    NSLog(@"psprism: Metal shader error: %@", error);
    return nil;
  }
  self.shaderLibrary = library;
  self.blendPipelines = [NSMutableDictionary dictionary];
  MTLRenderPipelineDescriptor* descriptor =
      [[MTLRenderPipelineDescriptor alloc] init];
  descriptor.vertexFunction = [library newFunctionWithName:@"psprism_vertex"];
  descriptor.fragmentFunction =
      [library newFunctionWithName:@"psprism_fragment"];
  descriptor.colorAttachments[0].pixelFormat = view.colorPixelFormat;
  descriptor.depthAttachmentPixelFormat = view.depthStencilPixelFormat;
  descriptor.stencilAttachmentPixelFormat = view.depthStencilPixelFormat;
  self.pipeline = [self.device newRenderPipelineStateWithDescriptor:descriptor
                                                               error:&error];
  if (self.pipeline == nil) NSLog(@"psprism: Metal pipeline error: %@", error);
  descriptor.vertexFunction = [library newFunctionWithName:@"psprism_dialog_vertex"];
  descriptor.colorAttachments[0].blendingEnabled = YES;
  descriptor.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
  descriptor.colorAttachments[0].destinationRGBBlendFactor =
      MTLBlendFactorOneMinusSourceAlpha;
  descriptor.colorAttachments[0].rgbBlendOperation = MTLBlendOperationAdd;
  descriptor.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
  descriptor.colorAttachments[0].destinationAlphaBlendFactor =
      MTLBlendFactorOneMinusSourceAlpha;
  descriptor.colorAttachments[0].alphaBlendOperation = MTLBlendOperationAdd;
  self.dialogPipeline = [self.device newRenderPipelineStateWithDescriptor:descriptor
                                                                      error:&error];
  if (self.dialogPipeline == nil)
    NSLog(@"psprism: Metal dialog pipeline error: %@", error);
  descriptor.colorAttachments[0].blendingEnabled = NO;
  descriptor.vertexFunction =
      [library newFunctionWithName:@"psprism_geometry_vertex"];
  descriptor.fragmentFunction =
      [library newFunctionWithName:@"psprism_geometry_fragment"];
  self.geometryPipeline =
      [self.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
  if (self.geometryPipeline == nil)
    NSLog(@"psprism: Metal geometry pipeline error: %@", error);
  descriptor.fragmentFunction =
      [library newFunctionWithName:@"psprism_textured_geometry_fragment"];
  self.texturedGeometryPipeline =
      [self.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
  if (self.texturedGeometryPipeline == nil)
    NSLog(@"psprism: Metal textured pipeline error: %@", error);
  descriptor.fragmentFunction =
      [library newFunctionWithName:@"psprism_framebuffer_geometry_fragment"];
  self.framebufferGeometryPipeline =
      [self.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
  if (self.framebufferGeometryPipeline == nil)
    NSLog(@"psprism: Metal framebuffer pipeline error: %@", error);
  descriptor.colorAttachments[0].blendingEnabled = YES;
  descriptor.colorAttachments[0].sourceRGBBlendFactor =
      MTLBlendFactorSourceAlpha;
  descriptor.colorAttachments[0].destinationRGBBlendFactor =
      MTLBlendFactorOneMinusSourceAlpha;
  descriptor.colorAttachments[0].rgbBlendOperation = MTLBlendOperationAdd;
  descriptor.colorAttachments[0].sourceAlphaBlendFactor =
      MTLBlendFactorSourceAlpha;
  descriptor.colorAttachments[0].destinationAlphaBlendFactor =
      MTLBlendFactorOneMinusSourceAlpha;
  descriptor.colorAttachments[0].alphaBlendOperation = MTLBlendOperationAdd;
  descriptor.fragmentFunction =
      [library newFunctionWithName:@"psprism_geometry_fragment"];
  self.blendedGeometryPipeline =
      [self.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
  if (self.blendedGeometryPipeline == nil)
    NSLog(@"psprism: Metal blended geometry pipeline error: %@", error);
  descriptor.fragmentFunction =
      [library newFunctionWithName:@"psprism_textured_geometry_fragment"];
  self.blendedTexturedGeometryPipeline =
      [self.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
  if (self.blendedTexturedGeometryPipeline == nil)
    NSLog(@"psprism: Metal blended textured pipeline error: %@", error);

  NSMutableArray<id<MTLDepthStencilState>>* depth_states =
      [NSMutableArray arrayWithCapacity:32];
  constexpr MTLCompareFunction compare_functions[] = {
      MTLCompareFunctionNever,        MTLCompareFunctionAlways,
      MTLCompareFunctionEqual,        MTLCompareFunctionNotEqual,
      MTLCompareFunctionLess,         MTLCompareFunctionLessEqual,
      MTLCompareFunctionGreater,      MTLCompareFunctionGreaterEqual,
  };
  for (NSUInteger write = 0; write < 2; ++write) {
    for (NSUInteger enabled = 0; enabled < 2; ++enabled) {
      for (NSUInteger function = 0; function < 8; ++function) {
        MTLDepthStencilDescriptor* depth_descriptor =
            [[MTLDepthStencilDescriptor alloc] init];
        depth_descriptor.depthCompareFunction =
            enabled != 0 ? compare_functions[function]
                         : MTLCompareFunctionAlways;
        depth_descriptor.depthWriteEnabled = write != 0;
        [depth_states addObject:[self.device
                                    newDepthStencilStateWithDescriptor:
                                        depth_descriptor]];
      }
    }
  }
  self.depthStates = depth_states;
  NSMutableArray<id<MTLSamplerState>>* sampler_states =
      [NSMutableArray arrayWithCapacity:16];
  for (NSUInteger min_linear = 0; min_linear < 2; ++min_linear) {
    for (NSUInteger mag_linear = 0; mag_linear < 2; ++mag_linear) {
      for (NSUInteger clamp_t = 0; clamp_t < 2; ++clamp_t) {
        for (NSUInteger clamp_s = 0; clamp_s < 2; ++clamp_s) {
          MTLSamplerDescriptor* sampler_descriptor =
              [[MTLSamplerDescriptor alloc] init];
          sampler_descriptor.minFilter =
              min_linear != 0 ? MTLSamplerMinMagFilterLinear
                              : MTLSamplerMinMagFilterNearest;
          sampler_descriptor.magFilter =
              mag_linear != 0 ? MTLSamplerMinMagFilterLinear
                              : MTLSamplerMinMagFilterNearest;
          sampler_descriptor.sAddressMode =
              clamp_s != 0 ? MTLSamplerAddressModeClampToEdge
                           : MTLSamplerAddressModeRepeat;
          sampler_descriptor.tAddressMode =
              clamp_t != 0 ? MTLSamplerAddressModeClampToEdge
                           : MTLSamplerAddressModeRepeat;
          [sampler_states
              addObject:[self.device newSamplerStateWithDescriptor:
                                         sampler_descriptor]];
        }
      }
    }
  }
  self.samplerStates = sampler_states;
  return self;
}

- (id<MTLTexture>)uploadedTextureForBatch:(const GeometryBatch&)batch {
  if (batch.texture == nullptr || batch.texture->empty() ||
      batch.texture_width == 0U || batch.texture_height == 0U)
    return nil;
  // Content changes frequently for streaming textures such as decoded video.
  // Keep only the latest upload for a stable guest texture identity instead of
  // retaining every distinct frame until the entire cache is flushed.
  NSString* texture_key = [NSString
      stringWithFormat:@"%08x:%u:%u:%u:%u:%u",
                       batch.state.texture_address, batch.texture_width,
                       batch.texture_height, batch.state.texture_format,
                       batch.state.texture_buffer_width,
                       batch.state.texture_mipmap_level];
  id<MTLTexture> texture = [self.uploadedTextures objectForKey:texture_key];
  NSNumber* cached_hash = [self.uploadedTextureHashes objectForKey:texture_key];
  const auto content_matches =
      texture != nil && cached_hash != nil &&
      cached_hash.unsignedLongLongValue == batch.state.texture_content_hash;
  ge_cache_counters.record_texture(
      content_matches,
      static_cast<std::uint64_t>(batch.texture_width) *
          batch.texture_height * 4U);
  if (content_matches) return texture;

  MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                   width:batch.texture_width
                                  height:batch.texture_height
                               mipmapped:NO];
  texture = [self.device newTextureWithDescriptor:descriptor];
  [texture replaceRegion:MTLRegionMake2D(0, 0, batch.texture_width,
                                         batch.texture_height)
              mipmapLevel:0
                withBytes:batch.texture->data()
              bytesPerRow:batch.texture_width * 4U];
  if ([self.uploadedTextures objectForKey:texture_key] == nil &&
      self.uploadedTextures.count >= 2048U) {
    [self.uploadedTextures removeAllObjects];
    [self.uploadedTextureHashes removeAllObjects];
  }
  [self.uploadedTextures setObject:texture forKey:texture_key];
  [self.uploadedTextureHashes
      setObject:@(batch.state.texture_content_hash)
        forKey:texture_key];
  return texture;
}

- (id<MTLDepthStencilState>)depthStencilStateForGeometryState:
    (const refract::host::GeometryState&)state {
  if (!state.stencil_test && !state.clear_stencil) {
    const auto index = (state.depth_write ? 16U : 0U) +
                       (state.depth_test ? 8U : 0U) +
                       std::min(state.depth_function, 7U);
    return self.depthStates[index];
  }
  std::uint64_t key = state.depth_write ? 1ULL : 0ULL;
  key |= (state.depth_test ? 1ULL : 0ULL) << 1U;
  key |= static_cast<std::uint64_t>(state.depth_function & 7U) << 2U;
  key |= (state.clear_stencil ? 1ULL : 0ULL) << 5U;
  key |= static_cast<std::uint64_t>(state.stencil_function & 7U) << 6U;
  key |= static_cast<std::uint64_t>(state.stencil_fail & 7U) << 9U;
  key |= static_cast<std::uint64_t>(state.stencil_depth_fail & 7U) << 12U;
  key |= static_cast<std::uint64_t>(state.stencil_depth_pass & 7U) << 15U;
  key |= static_cast<std::uint64_t>(state.stencil_read_mask & 0xffU) << 18U;
  key |= static_cast<std::uint64_t>(state.stencil_write_mask & 0xffU) << 26U;
  NSNumber* cache_key = @(key);
  if (id<MTLDepthStencilState> cached = self.stencilStates[cache_key])
    return cached;
  MTLDepthStencilDescriptor* descriptor =
      [[MTLDepthStencilDescriptor alloc] init];
  descriptor.depthCompareFunction =
      state.depth_test ? psp_compare_function(state.depth_function)
                       : MTLCompareFunctionAlways;
  descriptor.depthWriteEnabled = state.depth_write;
  MTLStencilDescriptor* stencil = [[MTLStencilDescriptor alloc] init];
  if (state.clear_stencil) {
    stencil.stencilCompareFunction = MTLCompareFunctionAlways;
    stencil.stencilFailureOperation = MTLStencilOperationReplace;
    stencil.depthFailureOperation = MTLStencilOperationReplace;
    stencil.depthStencilPassOperation = MTLStencilOperationReplace;
    stencil.readMask = 0xffU;
  } else {
    stencil.stencilCompareFunction =
        psp_compare_function(state.stencil_function);
    stencil.stencilFailureOperation =
        psp_stencil_operation(state.stencil_fail);
    stencil.depthFailureOperation =
        psp_stencil_operation(state.stencil_depth_fail);
    stencil.depthStencilPassOperation =
        psp_stencil_operation(state.stencil_depth_pass);
    stencil.readMask = state.stencil_read_mask & 0xffU;
  }
  stencil.writeMask = state.stencil_write_mask & 0xffU;
  descriptor.frontFaceStencil = stencil;
  descriptor.backFaceStencil = stencil;
  id<MTLDepthStencilState> result =
      [self.device newDepthStencilStateWithDescriptor:descriptor];
  self.stencilStates[cache_key] = result;
  return result;
}

- (id<MTLRenderPipelineState>)blendPipelineForView:(MTKView*)view
                                           textured:(BOOL)textured
                                         framebuffer:(BOOL)framebuffer
                                              state:(const refract::host::GeometryState&)state {
  const auto source_fixed_class = state.blend_source >= 10U
                                      ? (state.blend_fix_a == 0U ? 1U
                                         : state.blend_fix_a == 0x00ffffffU ? 2U
                                                                           : 3U)
                                      : 0U;
  const auto destination_fixed_class = state.blend_destination >= 10U
                                           ? (state.blend_fix_b == 0U ? 1U
                                              : state.blend_fix_b == 0x00ffffffU ? 2U
                                                                                : 3U)
                                           : 0U;
  const std::uint32_t key = (textured ? 1U : 0U) |
                            (framebuffer ? (1U << 21U) : 0U) |
                            ((state.blend_source & 0xfU) << 1U) |
                            ((state.blend_destination & 0xfU) << 5U) |
                            ((state.blend_equation & 7U) << 9U) |
                            (source_fixed_class << 12U) |
                            (destination_fixed_class << 14U) |
                            ((geometry_color_write_mask(state) & 0xfU) << 16U) |
                            (state.alpha_blend ? (1U << 20U) : 0U);
  if (id<MTLRenderPipelineState> cached = self.blendPipelines[@(key)]) {
    ge_cache_counters.record_pipeline(true);
    return cached;
  }
  ge_cache_counters.record_pipeline(false);
  MTLRenderPipelineDescriptor* descriptor =
      [[MTLRenderPipelineDescriptor alloc] init];
  descriptor.vertexFunction =
      [self.shaderLibrary newFunctionWithName:@"psprism_geometry_vertex"];
  descriptor.fragmentFunction = [self.shaderLibrary newFunctionWithName:
      framebuffer ? @"psprism_framebuffer_geometry_fragment"
                  : (textured ? @"psprism_textured_geometry_fragment"
                              : @"psprism_geometry_fragment")];
  descriptor.colorAttachments[0].pixelFormat = view.colorPixelFormat;
  descriptor.depthAttachmentPixelFormat = view.depthStencilPixelFormat;
  descriptor.stencilAttachmentPixelFormat = view.depthStencilPixelFormat;
  auto* attachment = descriptor.colorAttachments[0];
  const auto color_write_mask = geometry_color_write_mask(state);
  attachment.writeMask =
      ((color_write_mask & 0x1U) != 0U ? MTLColorWriteMaskRed
                                             : MTLColorWriteMaskNone) |
      ((color_write_mask & 0x2U) != 0U ? MTLColorWriteMaskGreen
                                             : MTLColorWriteMaskNone) |
      ((color_write_mask & 0x4U) != 0U ? MTLColorWriteMaskBlue
                                             : MTLColorWriteMaskNone) |
      ((color_write_mask & 0x8U) != 0U ? MTLColorWriteMaskAlpha
                                             : MTLColorWriteMaskNone);
  attachment.blendingEnabled = state.alpha_blend ? YES : NO;
  attachment.sourceRGBBlendFactor = psp_blend_factor(
      std::min(state.blend_source, 10U), state.blend_fix_a, true);
  attachment.destinationRGBBlendFactor = psp_blend_factor(
      std::min(state.blend_destination, 10U), state.blend_fix_b, false);
  attachment.rgbBlendOperation =
      psp_blend_operation(state.blend_equation);
  attachment.sourceAlphaBlendFactor = MTLBlendFactorOne;
  attachment.destinationAlphaBlendFactor = MTLBlendFactorZero;
  attachment.alphaBlendOperation = MTLBlendOperationAdd;
  NSError* error = nil;
  id<MTLRenderPipelineState> pipeline =
      [self.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
  if (pipeline == nil) {
    NSLog(@"psprism: Metal PSP blend pipeline error: %@", error);
    return textured ? self.blendedTexturedGeometryPipeline
                    : self.blendedGeometryPipeline;
  }
  self.blendPipelines[@(key)] = pipeline;
  return pipeline;
}

- (void)drawInMTKView:(MTKView*)view {
  MTLRenderPassDescriptor* display_pass = view.currentRenderPassDescriptor;
  id<CAMetalDrawable> drawable = view.currentDrawable;
  if (display_pass == nil || drawable == nil || self.pipeline == nil) return;
  id<MTLCommandBuffer> commands = [self.queue commandBuffer];
  id<MTLBuffer> frame_vertex_buffer = nil;
  std::size_t frame_vertex_offset{};
  std::vector<GeometryBatch> local_batches;
  if (self.geometryPipeline != nil) {
    {
      std::lock_guard lock(geometry_mutex);
      local_batches.swap(presented_geometry_batches);
    }
    if (!local_batches.empty()) {
      std::size_t required_vertex_bytes{};
      for (const auto& batch : local_batches) {
        required_vertex_bytes =
            (required_vertex_bytes + 255U) & ~std::size_t{255U};
        required_vertex_bytes +=
            batch.vertices.size() * sizeof(refract::host::GeometryVertex);
      }
      if (required_vertex_bytes != 0U) {
        bool reused{};
        {
          std::lock_guard pool_lock(vertex_buffer_pool_mutex);
          for (NSInteger index =
                   static_cast<NSInteger>(vertex_buffer_pool.count) - 1;
               index >= 0; --index) {
            id<MTLBuffer> candidate = vertex_buffer_pool[index];
            if (candidate.length < required_vertex_bytes) continue;
            frame_vertex_buffer = candidate;
            [vertex_buffer_pool removeObjectAtIndex:index];
            reused = true;
            break;
          }
        }
        if (frame_vertex_buffer == nil) {
          constexpr std::size_t initial_vertex_buffer_size = 4U << 20U;
          const auto allocation_size =
              std::max(required_vertex_bytes, initial_vertex_buffer_size);
          frame_vertex_buffer = [self.device
              newBufferWithLength:allocation_size
                          options:MTLResourceStorageModeShared];
        }
        ge_cache_counters.record_vertex_buffer(reused, required_vertex_bytes);
      }
      id<MTLRenderCommandEncoder> encoder = nil;
      std::uint32_t active_target = UINT32_MAX;
      id<MTLTexture> active_target_texture = nil;
      id<MTLTexture> active_depth_texture = nil;
      for (const auto& batch : local_batches) {
        if (batch.vertices.empty()) continue;
        const auto target_address =
            normalized_vram_address(batch.state.render_target_address);
        NSNumber* target_key = @(target_address);
        id<MTLTexture> target =
            [self.renderTargets objectForKey:target_key];
        const auto depth_address =
            normalized_vram_address(batch.state.depth_target_address);
        const auto depth_key_width = std::max<NSUInteger>(
            target.width, batch.state.render_target_width);
        const auto depth_key_height = std::max<NSUInteger>(
            target.height, batch.state.render_target_height);
        NSNumber* depth_key = @(depth_target_cache_key(
            depth_address, depth_key_width, depth_key_height));
        id<MTLTexture> depth = [self.depthTargets objectForKey:depth_key];
        bool created_target = false;
        if (target == nil || target.width < batch.state.render_target_width ||
            target.height < batch.state.render_target_height) {
          const auto target_width =
              std::max<NSUInteger>(target.width,
                                   batch.state.render_target_width);
          const auto target_height =
              std::max<NSUInteger>(target.height,
                                   batch.state.render_target_height);
          MTLTextureDescriptor* target_descriptor = [MTLTextureDescriptor
              texture2DDescriptorWithPixelFormat:view.colorPixelFormat
                                           width:target_width
                                          height:target_height
                                       mipmapped:NO];
          target_descriptor.usage =
              MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
          target = [self.device newTextureWithDescriptor:target_descriptor];
          [self.renderTargets setObject:target forKey:target_key];
          created_target = true;
        }
        [self.renderTargetStrides
            setObject:@(batch.state.render_target_stride)
              forKey:target_key];
        [self.renderTargetFormats
            setObject:@(batch.state.render_target_format)
              forKey:target_key];
        [self.renderTargetDepthAddresses setObject:@(depth_address)
                                             forKey:target_key];
        bool created_depth = false;
        if (depth == nil || depth.width < batch.state.render_target_width ||
            depth.height < batch.state.render_target_height) {
          const auto depth_width = std::max<NSUInteger>(
              depth.width, batch.state.render_target_width);
          const auto depth_height = std::max<NSUInteger>(
              depth.height, batch.state.render_target_height);
          MTLTextureDescriptor* depth_descriptor = [MTLTextureDescriptor
              texture2DDescriptorWithPixelFormat:view.depthStencilPixelFormat
                                           width:depth_width
                                          height:depth_height
                                       mipmapped:NO];
          depth_descriptor.usage = MTLTextureUsageRenderTarget |
                                   MTLTextureUsageShaderRead |
                                   MTLTextureUsagePixelFormatView;
          depth = [self.device newTextureWithDescriptor:depth_descriptor];
          [self.depthTargets setObject:depth forKey:depth_key];
          id<MTLTexture> stencil_view =
              [depth newTextureViewWithPixelFormat:MTLPixelFormatX32_Stencil8];
          if (stencil_view != nil)
            [self.stencilTargetViews setObject:stencil_view forKey:depth_key];
          created_depth = true;
        }
        if (encoder == nil || active_target != target_address ||
            active_target_texture != target || active_depth_texture != depth) {
          if (encoder != nil) [encoder endEncoding];
          MTLRenderPassDescriptor* target_pass =
              [MTLRenderPassDescriptor renderPassDescriptor];
          target_pass.colorAttachments[0].texture = target;
          target_pass.colorAttachments[0].loadAction =
              created_target ? MTLLoadActionClear : MTLLoadActionLoad;
          target_pass.colorAttachments[0].storeAction = MTLStoreActionStore;
          target_pass.colorAttachments[0].clearColor =
              MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
          target_pass.depthAttachment.texture = depth;
          target_pass.depthAttachment.loadAction =
              created_depth ? MTLLoadActionClear : MTLLoadActionLoad;
          target_pass.depthAttachment.storeAction = MTLStoreActionStore;
          target_pass.depthAttachment.clearDepth = 1.0;
          target_pass.stencilAttachment.texture = depth;
          target_pass.stencilAttachment.loadAction =
              created_depth ? MTLLoadActionClear : MTLLoadActionLoad;
          target_pass.stencilAttachment.storeAction = MTLStoreActionStore;
          target_pass.stencilAttachment.clearStencil = 0U;
          encoder = [commands renderCommandEncoderWithDescriptor:target_pass];
          const MTLViewport target_viewport{
              0.0, 0.0, static_cast<double>(target.width),
              static_cast<double>(target.height), 0.0, 1.0};
          [encoder setViewport:target_viewport];
          active_target = target_address;
          active_target_texture = target;
          active_depth_texture = depth;
        }
        const auto scissor_left = std::min<NSUInteger>(
            batch.state.scissor_left, target.width);
        const auto scissor_top = std::min<NSUInteger>(
            batch.state.scissor_top, target.height);
        const auto scissor_right = std::min<NSUInteger>(
            batch.state.scissor_right, target.width);
        const auto scissor_bottom = std::min<NSUInteger>(
            batch.state.scissor_bottom, target.height);
        if (scissor_right <= scissor_left || scissor_bottom <= scissor_top)
          continue;
        const MTLScissorRect scissor{
            scissor_left, scissor_top, scissor_right - scissor_left,
            scissor_bottom - scissor_top};
        [encoder setScissorRect:scissor];
        [encoder setCullMode:batch.state.cull_face ? MTLCullModeBack
                                                   : MTLCullModeNone];
        [encoder setFrontFacingWinding:batch.state.front_face_clockwise
                                           ? MTLWindingClockwise
                                           : MTLWindingCounterClockwise];
        [encoder setDepthStencilState:
                     [self depthStencilStateForGeometryState:batch.state]];
        if (batch.state.stencil_test || batch.state.clear_stencil)
          [encoder setStencilReferenceValue:batch.state.stencil_reference &
                                            0xffU];
        const FragmentState fragment_state{
            batch.state.color_test ? 1U : 0U,
            batch.state.color_function,
            batch.state.color_reference,
            batch.state.color_mask,
            batch.state.alpha_test ? 1U : 0U,
            batch.state.alpha_function,
            batch.state.alpha_reference,
            batch.state.alpha_mask,
            batch.state.texture_function,
            batch.state.texture_alpha_used ? 1U : 0U,
            batch.state.texture_color_double ? 1U : 0U,
            batch.state.texture_environment_color,
            batch.state.render_target_format == 3U &&
                    (batch.state.stencil_test || batch.state.clear_stencil) &&
                    batch.state.stencil_write_mask == 0xffU
                ? (batch.state.clear_stencil
                       ? 2U
                       : batch.state.stencil_depth_pass)
                : 0U,
            batch.state.stencil_reference & 0xffU};
        [encoder setFragmentBytes:&fragment_state
                           length:sizeof(fragment_state)
                          atIndex:1];
        id<MTLTexture> sampled_texture = nil;
        bool sampled_framebuffer = false;
        float geometry_texture_transform[4]{1.0F, 1.0F, 0.0F, 0.0F};
        const auto texture_address =
            normalized_vram_address(batch.state.texture_address);
        if (batch.state.texture_address != 0U) {
          std::uint32_t closest_offset = UINT32_MAX;
          for (NSNumber* candidate_key in self.renderTargets) {
            const auto candidate_address = candidate_key.unsignedIntValue;
            NSNumber* candidate_stride =
                [self.renderTargetStrides objectForKey:candidate_key];
            NSNumber* candidate_format =
                [self.renderTargetFormats objectForKey:candidate_key];
            id<MTLTexture> candidate =
                [self.renderTargets objectForKey:candidate_key];
            if (candidate_stride == nil || candidate_format == nil ||
                candidate == nil)
              continue;
            const auto offset = render_target_address_offset(
                texture_address, candidate_address,
                candidate_stride.unsignedIntValue, candidate.width,
                candidate.height, candidate_format.unsignedIntValue,
                batch.state.texture_format);
            const auto byte_offset = texture_address - candidate_address;
            if (!offset.has_value() || byte_offset >= closest_offset) continue;
            closest_offset = byte_offset;
            sampled_texture = candidate;
            sampled_framebuffer = true;
            geometry_texture_transform[0] = render_target_texture_scale(
                batch.texture_width, candidate.width);
            geometry_texture_transform[1] = render_target_texture_scale(
                batch.texture_height, candidate.height);
            geometry_texture_transform[2] =
                static_cast<float>(offset->x) /
                static_cast<float>(candidate.width);
            geometry_texture_transform[3] =
                static_cast<float>(offset->y) /
                static_cast<float>(candidate.height);
          }
        }
        if (sampled_texture == nil && batch.texture != nullptr &&
            !batch.texture->empty()) {
          sampled_texture = [self uploadedTextureForBatch:batch];
        }
        const auto needs_special_pipeline =
            batch.state.alpha_blend ||
            geometry_color_write_mask(batch.state) != 0x0fU;
        if (!needs_special_pipeline) ge_cache_counters.record_pipeline(true);
        if (sampled_texture == nil) {
          [encoder setRenderPipelineState:
                       needs_special_pipeline
                           ? [self blendPipelineForView:view
                                              textured:NO
                                           framebuffer:NO
                                                 state:batch.state]
                           : self.geometryPipeline];
        } else {
          [encoder setRenderPipelineState:
                       sampled_framebuffer && !needs_special_pipeline
                           ? self.framebufferGeometryPipeline
                       : needs_special_pipeline
                           ? [self blendPipelineForView:view
                                              textured:YES
                                           framebuffer:sampled_framebuffer
                                                 state:batch.state]
                           : self.texturedGeometryPipeline];
          const auto sampler_state =
              (batch.state.texture_min_linear ? 8U : 0U) +
              (batch.state.texture_mag_linear ? 4U : 0U) +
              (batch.state.texture_clamp_t ? 2U : 0U) +
              (batch.state.texture_clamp_s ? 1U : 0U);
          [encoder setFragmentSamplerState:self.samplerStates[sampler_state]
                                   atIndex:0];
          [encoder setFragmentTexture:sampled_texture atIndex:0];
        }
        if (batch.state.alpha_blend &&
            (batch.state.blend_source >= 10U ||
             batch.state.blend_destination >= 10U)) {
          const auto fixed = batch.state.blend_source >= 10U
                                 ? batch.state.blend_fix_a
                                 : batch.state.blend_fix_b;
          [encoder setBlendColorRed:static_cast<double>(fixed & 0xffU) / 255.0
                              green:static_cast<double>((fixed >> 8U) & 0xffU) / 255.0
                               blue:static_cast<double>((fixed >> 16U) & 0xffU) / 255.0
                              alpha:1.0];
        }
        const auto vertex_bytes =
            batch.vertices.size() * sizeof(refract::host::GeometryVertex);
        frame_vertex_offset = (frame_vertex_offset + 255U) & ~std::size_t{255U};
        if (frame_vertex_buffer == nil ||
            frame_vertex_offset + vertex_bytes > frame_vertex_buffer.length) {
          NSLog(@"psprism: GE vertex upload buffer exhausted (%zu bytes)",
                required_vertex_bytes);
          continue;
        }
        std::memcpy(static_cast<std::uint8_t*>(frame_vertex_buffer.contents) +
                        frame_vertex_offset,
                    batch.vertices.data(), vertex_bytes);
        [encoder setVertexBuffer:frame_vertex_buffer
                          offset:frame_vertex_offset
                         atIndex:0];
        frame_vertex_offset += vertex_bytes;
        [encoder setVertexBytes:geometry_texture_transform
                         length:sizeof(geometry_texture_transform)
                        atIndex:1];
        const float geometry_target_scale[2]{
            render_target_geometry_scale(batch.state.through_coordinates,
                                         batch.state.render_target_width,
                                         target.width),
            render_target_geometry_scale(batch.state.through_coordinates,
                                         batch.state.render_target_height,
                                         target.height)};
        [encoder setVertexBytes:geometry_target_scale
                         length:sizeof(geometry_target_scale)
                        atIndex:2];
        [encoder drawPrimitives:batch.type
                    vertexStart:0
                    vertexCount:batch.vertices.size()];
      }
      if (encoder != nil) [encoder endEncoding];
    }
  }

  const auto display_address =
      normalized_vram_address(display_framebuffer_address.load());
  id<MTLTexture> display_texture =
      framebuffer_sources.cpu_is_latest(display_address)
          ? [self.cpuFramebuffers objectForKey:@(display_address)]
          : [self.renderTargets objectForKey:@(display_address)];
  if (display_texture == nil) display_texture = self.texture;
  id<MTLRenderCommandEncoder> display_encoder =
      [commands renderCommandEncoderWithDescriptor:display_pass];
  [display_encoder setRenderPipelineState:self.pipeline];
  [display_encoder setDepthStencilState:self.depthStates[0]];
  const double view_w = static_cast<double>(view.drawableSize.width);
  const double view_h = static_cast<double>(view.drawableSize.height);
  const double target_aspect = 480.0 / 272.0;
  double vp_w = view_w;
  double vp_h = view_w / target_aspect;
  if (vp_h > view_h) {
    vp_h = view_h;
    vp_w = view_h * target_aspect;
  }
  const double vp_x = (view_w - vp_w) * 0.5;
  const double vp_y = (view_h - vp_h) * 0.5;
  const MTLViewport display_viewport{vp_x, vp_y, vp_w, vp_h, 0.0, 1.0};
  [display_encoder setViewport:display_viewport];
  if (display_texture != nil) {
    const float texture_scale[2]{
        std::min(1.0F, 480.0F / static_cast<float>(display_texture.width)),
        std::min(1.0F, 272.0F / static_cast<float>(display_texture.height))};
    [display_encoder setVertexBytes:texture_scale
                            length:sizeof(texture_scale)
                           atIndex:0];
    [display_encoder setFragmentTexture:display_texture atIndex:0];
    [display_encoder drawPrimitives:MTLPrimitiveTypeTriangle
                        vertexStart:0
                        vertexCount:3];
  }
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
  const auto dialog_frame = current_dialog_frame();
  if (!dialog_frame.pixels.empty() && self.dialogPipeline != nil) {
    if (self.dialogTexture == nil || self.dialogTexture.width != dialog_frame.width ||
        self.dialogTexture.height != dialog_frame.height) {
      MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
          texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                       width:dialog_frame.width
                                      height:dialog_frame.height
                                   mipmapped:NO];
      self.dialogTexture = [self.device newTextureWithDescriptor:descriptor];
    }
    [self.dialogTexture replaceRegion:MTLRegionMake2D(0, 0, dialog_frame.width,
                                                        dialog_frame.height)
                         mipmapLevel:0
                           withBytes:dialog_frame.pixels.data()
                         bytesPerRow:dialog_frame.width * 4U];
    constexpr float dialog_scale[2]{1.0F, 1.0F};
    [display_encoder setRenderPipelineState:self.dialogPipeline];
    [display_encoder setVertexBytes:dialog_scale length:sizeof(dialog_scale) atIndex:0];
    [display_encoder setFragmentTexture:self.dialogTexture atIndex:0];
    [display_encoder drawPrimitives:MTLPrimitiveTypeTriangle
                        vertexStart:0
                        vertexCount:6];
  }
#endif
  [display_encoder endEncoding];
  [commands presentDrawable:drawable];
  [commands addCompletedHandler:^(id<MTLCommandBuffer> buffer) {
    if (frame_vertex_buffer != nil) {
      std::lock_guard lock(vertex_buffer_pool_mutex);
      if (vertex_buffer_pool.count < 8U)
        [vertex_buffer_pool addObject:frame_vertex_buffer];
    }
    if (buffer.error != nil)
      NSLog(@"psprism: Metal command buffer error: %@", buffer.error);
  }];
  [commands commit];
}

- (void)mtkView:(MTKView*)view drawableSizeWillChange:(CGSize)size {
  static_cast<void>(view);
  static_cast<void>(size);
}
@end

void stop_frontend_event_loop() {
  frontend_exit_requested.store(true, std::memory_order_relaxed);
  NSEvent* wake_event =
      [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                         location:NSZeroPoint
                    modifierFlags:0
                        timestamp:0
                     windowNumber:0
                          context:nil
                          subtype:0
                            data1:0
                            data2:0];
  [NSApp postEvent:wake_event atStart:NO];
}

@interface PsprismApplicationDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

@implementation PsprismApplicationDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
  static_cast<void>(sender);
  return NO;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:
    (NSApplication*)sender {
  static_cast<void>(sender);
  stop_frontend_event_loop();
  return NSTerminateCancel;
}

- (void)windowWillClose:(NSNotification*)notification {
  static_cast<void>(notification);
  stop_frontend_event_loop();
}
@end

#if !defined(REFRACT_HAS_DESKTOP_DIALOGS)
static std::mutex sheet_mutex;
static std::optional<refract::host::DialogResult> sheet_result;
static std::atomic<std::uint64_t> sheet_id{};
static NSAlert* active_sheet;
#endif
NSWindow* window;
MTKView* metal_view;
PsprismRenderer* renderer;
PsprismApplicationDelegate* application_delegate;
GCController* active_controller;
std::once_flag frontend_once;
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
std::unique_ptr<refract::desktop::DialogFrontend> desktop_dialogs;
NSTimer* dialog_timer;
std::uint32_t previous_dialog_buttons{};
bool dialog_controller_armed{};

refract::desktop::DialogFrame current_dialog_frame() {
  const auto scale = window != nil ? window.backingScaleFactor : 1.0;
  const auto size = metal_view != nil ? metal_view.bounds.size : CGSizeZero;
  return desktop_dialogs != nullptr
             ? desktop_dialogs->rendered_frame(
                   scale, static_cast<std::uint32_t>(std::ceil(size.width)),
                   static_cast<std::uint32_t>(std::ceil(size.height)))
             : refract::desktop::DialogFrame{};
}
#endif

std::uint32_t gamepad_buttons(GCExtendedGamepad* pad) {
  if (pad == nil) return 0U;
  std::uint32_t result{};
  if (pad.dpad.up.isPressed) result |= psp_up;
  if (pad.dpad.right.isPressed) result |= psp_right;
  if (pad.dpad.down.isPressed) result |= psp_down;
  if (pad.dpad.left.isPressed) result |= psp_left;
  if (pad.leftShoulder.isPressed) result |= psp_l;
  if (pad.rightShoulder.isPressed) result |= psp_r;
  if (pad.buttonA.isPressed) result |= psp_cross;
  if (pad.buttonB.isPressed) result |= psp_circle;
  if (pad.buttonX.isPressed) result |= psp_square;
  if (pad.buttonY.isPressed) result |= psp_triangle;
  if (pad.buttonMenu.isPressed) result |= psp_start;
  if ([pad respondsToSelector:@selector(buttonOptions)] &&
      pad.buttonOptions.isPressed)
    result |= psp_select;
  return result;
}

#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
std::u16string event_text(NSEvent* event) {
  NSString* characters = event.characters;
  std::u16string result(characters.length, u'\0');
  if (!result.empty())
    [characters getCharacters:reinterpret_cast<unichar*>(result.data())
                        range:NSMakeRange(0, characters.length)];
  return result;
}
#endif

std::uint8_t expand4(std::uint32_t value) {
  return static_cast<std::uint8_t>((value << 4U) | value);
}

std::uint8_t expand5(std::uint32_t value) {
  return static_cast<std::uint8_t>((value << 3U) | (value >> 2U));
}

std::vector<std::uint8_t> convert_frame(const std::uint8_t* source,
                                        std::uint32_t stride,
                                        std::uint32_t width,
                                        std::uint32_t height,
                                        std::uint32_t format) {
  std::vector<std::uint8_t> output(static_cast<std::size_t>(width) * height * 4U);
  const auto bytes_per_pixel = format == 3U ? 4U : 2U;
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const auto source_offset =
          (static_cast<std::size_t>(y) * stride + x) * bytes_per_pixel;
      const auto destination = (static_cast<std::size_t>(y) * width + x) * 4U;
      std::uint8_t red{};
      std::uint8_t green{};
      std::uint8_t blue{};
      std::uint8_t alpha{255};
      if (format == 3U) {
        red = source[source_offset];
        green = source[source_offset + 1U];
        blue = source[source_offset + 2U];
        alpha = source[source_offset + 3U];
      } else {
        const auto packed = static_cast<std::uint16_t>(source[source_offset]) |
                            static_cast<std::uint16_t>(source[source_offset + 1U]) << 8U;
        if (format == 0U) {
          red = expand5(packed & 31U);
          green = static_cast<std::uint8_t>(((packed >> 5U) & 63U) * 255U / 63U);
          blue = expand5((packed >> 11U) & 31U);
        } else if (format == 1U) {
          red = expand5(packed & 31U);
          green = expand5((packed >> 5U) & 31U);
          blue = expand5((packed >> 10U) & 31U);
          alpha = (packed & 0x8000U) != 0 ? 255 : 0;
        } else {
          red = expand4(packed & 15U);
          green = expand4((packed >> 4U) & 15U);
          blue = expand4((packed >> 8U) & 15U);
          alpha = expand4((packed >> 12U) & 15U);
        }
      }
      output[destination] = red;
      output[destination + 1U] = green;
      output[destination + 2U] = blue;
      output[destination + 3U] = alpha;
    }
  }
  return output;
}

std::uint8_t axis_to_byte(float value) {
  const auto scaled = std::lround((std::clamp(value, -1.0F, 1.0F) + 1.0F) * 127.5F);
  return static_cast<std::uint8_t>(std::clamp<long>(scaled, 0, 255));
}

namespace refract::host {

void set_verbose_logging(bool enabled) {
  verbose_logging.store(enabled, std::memory_order_relaxed);
}

void initialize_frontend() {
  std::call_once(frontend_once, [] {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    application_delegate = [[PsprismApplicationDelegate alloc] init];
    NSApp.delegate = application_delegate;
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (device == nil) {
      std::fprintf(stderr, "psprism: Metal is unavailable\n");
      return;
    }
    const NSRect frame = NSMakeRect(0, 0, 960, 544);
    window = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable |
                            NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    NSString *window_title =
        [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleDisplayName"];
    if (window_title.length == 0) {
      window_title =
          [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleName"];
    }
    window.title = window_title.length > 0 ? window_title : @"psprism";
    window.contentAspectRatio = NSMakeSize(480, 272);
    window.delegate = application_delegate;
    window.acceptsMouseMovedEvents = YES;
    metal_view = [[MTKView alloc] initWithFrame:frame device:device];
    metal_view.colorPixelFormat = MTLPixelFormatBGRA8Unorm;
    metal_view.depthStencilPixelFormat =
        MTLPixelFormatDepth32Float_Stencil8;
    metal_view.clearDepth = 1.0;
    metal_view.clearColor = MTLClearColorMake(0.02, 0.02, 0.025, 1.0);
    metal_view.paused = YES;
    metal_view.enableSetNeedsDisplay = YES;
    renderer = [[PsprismRenderer alloc] initWithView:metal_view];
    metal_view.delegate = renderer;
    window.contentView = metal_view;
    [window center];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];

    [[NSNotificationCenter defaultCenter]
        addObserverForName:GCControllerDidConnectNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification* notification) {
                  active_controller = notification.object;
                  if (verbose_logging.load(std::memory_order_relaxed))
                    std::fprintf(
                        stderr, "[psprism:controller] connected: %s\n",
                        active_controller.vendorName.UTF8String);
                }];
    if (GCController.controllers.count != 0)
      active_controller = GCController.controllers.firstObject;
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
    dialog_timer = [NSTimer
        scheduledTimerWithTimeInterval:1.0 / 60.0
                                repeats:YES
                                  block:^(NSTimer* timer) {
                                    static_cast<void>(timer);
                                    refract::desktop::process_desktop_dialog_events();
                                    if (desktop_dialogs == nullptr ||
                                        !desktop_dialogs->visible()) {
                                      previous_dialog_buttons = 0;
                                      dialog_controller_armed = false;
                                      return;
                                    }
                                    ControllerState physical_controller;
                                    physical_controller.buttons = gamepad_buttons(
                                        active_controller.extendedGamepad);
                                    const auto buttons =
                                        physical_controller.buttons;
                                    if (!dialog_controller_armed) {
                                      previous_dialog_buttons = buttons;
                                      dialog_controller_armed = buttons == 0U;
                                    } else {
                                      const auto pressed =
                                          buttons & ~previous_dialog_buttons;
                                      previous_dialog_buttons = buttons;
                                      if (pressed != 0U)
                                        desktop_dialogs->handle_buttons(pressed);
                                    }
                                  }];
#endif
    keyboard_event_monitor = [NSEvent
        addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown |
                                              NSEventMaskKeyUp
                                    handler:^NSEvent*(NSEvent* event) {
                                      const auto pressed =
                                          event.type == NSEventTypeKeyDown;
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
                                      if (desktop_dialogs != nullptr &&
                                          desktop_dialogs->visible()) {
                                        if (!pressed) return nil;
                                        switch (event.keyCode) {
                                          case 53:
                                            desktop_dialogs->cancel();
                                            break;
                                          case 36:
                                          case 76:
                                            desktop_dialogs->accept();
                                            break;
                                          case 51:
                                            desktop_dialogs->handle_backspace();
                                            break;
                                          case 123:
                                            desktop_dialogs->handle_buttons(psp_left);
                                            break;
                                          case 124:
                                            desktop_dialogs->handle_buttons(psp_right);
                                            break;
                                          case 125:
                                            desktop_dialogs->handle_buttons(psp_down);
                                            break;
                                          case 126:
                                            desktop_dialogs->handle_buttons(psp_up);
                                            break;
                                          case 40:
                                            desktop_dialogs->handle_buttons(psp_cross);
                                            break;
                                          case 37:
                                            desktop_dialogs->handle_buttons(psp_circle);
                                            break;
                                          case 38:
                                            desktop_dialogs->handle_buttons(psp_square);
                                            break;
                                          default:
                                            desktop_dialogs->handle_text(
                                                event_text(event));
                                            break;
                                        }
                                        return nil;
                                      }
#endif
#if !defined(REFRACT_HAS_DESKTOP_DIALOGS)
                                      if (sheet_id.load() != 0) return event;
#endif
                                      const auto handled = update_keyboard_key(
                                          event.keyCode, pressed);
                                      if (handled && pressed &&
                                          !event.isARepeat &&
                                          verbose_logging.load(
                                              std::memory_order_relaxed))
                                        std::fprintf(
                                            stderr,
                                            "[psprism:keyboard] key=%hu\n",
                                            event.keyCode);
                                      return handled ? nil : event;
                                    }];
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
    mouse_event_monitor = [NSEvent
        addLocalMonitorForEventsMatchingMask:NSEventMaskLeftMouseDown |
                                              NSEventMaskLeftMouseUp |
                                              NSEventMaskMouseMoved |
                                              NSEventMaskLeftMouseDragged
                                    handler:^NSEvent*(NSEvent* event) {
                                      if (desktop_dialogs == nullptr ||
                                          !desktop_dialogs->visible() ||
                                          event.window != window)
                                        return event;
                                      const NSPoint point = [metal_view
                                          convertPoint:event.locationInWindow
                                             fromView:nil];
                                      if (!NSPointInRect(point, metal_view.bounds))
                                        return event;
                                      const auto x = static_cast<double>(point.x);
                                      const auto y = static_cast<double>(
                                          NSMaxY(metal_view.bounds) - point.y);
                                      switch (event.type) {
                                        case NSEventTypeLeftMouseDown:
                                          desktop_dialogs->handle_mouse_press(x, y);
                                          break;
                                        case NSEventTypeLeftMouseUp:
                                          desktop_dialogs->handle_mouse_release(x, y);
                                          break;
                                        default:
                                          desktop_dialogs->handle_mouse_move(x, y);
                                          break;
                                      }
                                      [metal_view setNeedsDisplay:YES];
                                      return nil;
                                    }];
#endif
  });
}

void run_event_loop() {
  initialize_frontend();
  [NSApp finishLaunching];
  while (!frontend_exit_requested.load(std::memory_order_relaxed)) {
    @autoreleasepool {
      NSEvent* event =
          [NSApp nextEventMatchingMask:NSEventMaskAny
                             untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]
                                inMode:NSDefaultRunLoopMode
                               dequeue:YES];
      if (event != nil) [NSApp sendEvent:event];
      [NSApp updateWindows];
    }
  }
}

void request_frontend_exit() {
  dispatch_async(dispatch_get_main_queue(), ^{
    [window close];
    stop_frontend_event_loop();
  });
}

void present_frame(const std::uint8_t* pixels, std::uint32_t stride,
                   std::uint32_t width, std::uint32_t height,
                   std::uint32_t format, std::uint32_t address) {
  if (pixels == nullptr || width == 0 || height == 0) return;
  // Sample guest presentation times only in explicitly requested diagnostics.
  static const bool trace_frames = std::getenv("REFRACT_TRACE_FRAMES") != nullptr;
  if (trace_frames)
    std::fprintf(stderr, "[psprism:present] %llu\n",
                 static_cast<unsigned long long>(monotonic_microseconds()));
  const auto framebuffer_address = normalized_vram_address(address);
  display_framebuffer_address.store(framebuffer_address);
  auto converted = std::make_shared<std::vector<std::uint8_t>>(
      convert_frame(pixels, stride, width, height, format));
  const auto upload_cpu_frame =
      framebuffer_sources.record_cpu_frame(framebuffer_address, *converted);
  dispatch_async(dispatch_get_main_queue(), ^{
    if (renderer == nil) return;
    NSNumber* framebuffer_key = @(framebuffer_address);
    id<MTLTexture> cpu_texture =
        [renderer.cpuFramebuffers objectForKey:framebuffer_key];
    if (upload_cpu_frame || cpu_texture == nil || cpu_texture.width != width ||
        cpu_texture.height != height) {
      if (cpu_texture == nil || cpu_texture.width != width ||
          cpu_texture.height != height) {
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                         width:width
                                        height:height
                                     mipmapped:NO];
        cpu_texture = [renderer.device newTextureWithDescriptor:descriptor];
        [renderer.cpuFramebuffers setObject:cpu_texture forKey:framebuffer_key];
      }
      const MTLRegion region = MTLRegionMake2D(0, 0, width, height);
      [cpu_texture replaceRegion:region
                     mipmapLevel:0
                       withBytes:converted->data()
                     bytesPerRow:static_cast<NSUInteger>(width) * 4U];
    }
    renderer.texture = cpu_texture;
    [metal_view setNeedsDisplay:YES];
  });
  present_ge_frame();
}

void present_ge_frame() {
  keyboard_latched_buttons.store(0U, std::memory_order_relaxed);
  bool has_geometry = false;
  {
    std::lock_guard lock(geometry_mutex);
    has_geometry = !pending_geometry_batches.empty();
    // The GE can finish frames much faster than the main thread can submit
    // them to Metal.  Keeping every unpresented frame makes latency and the
    // vertex upload grow without bound.  A newly completed frame supersedes
    // an older one that the display thread has not consumed yet.
    if (has_geometry)
      presented_geometry_batches = std::move(pending_geometry_batches);
  }
  const auto frame = ge_presented_frames.fetch_add(1U,
                                                    std::memory_order_relaxed);
  static std::atomic<std::uint64_t> next_metrics_log{};
  const auto now = monotonic_microseconds();
  auto next_log = next_metrics_log.load(std::memory_order_relaxed);
  if (verbose_logging.load(std::memory_order_relaxed) && frame != 0U &&
      now >= next_log && next_metrics_log.compare_exchange_strong(
                             next_log, now + 5000000U,
                             std::memory_order_relaxed)) {
    const auto metrics = ge_cache_counters.snapshot();
    const auto audio = audio_telemetry();
    std::fprintf(
        stderr,
        "[psprism:ge-cache] texture=%llu/%llu upload=%llu "
        "pipeline=%llu/%llu vertex=%llu/%llu upload=%llu "
        "audio(queue/peak)=%llu/%llu underrun=%llu/%llu overrun=%llu\n",
        static_cast<unsigned long long>(metrics.texture_hits),
        static_cast<unsigned long long>(metrics.texture_misses),
        static_cast<unsigned long long>(metrics.texture_upload_bytes),
        static_cast<unsigned long long>(metrics.pipeline_hits),
        static_cast<unsigned long long>(metrics.pipeline_misses),
        static_cast<unsigned long long>(metrics.vertex_buffer_reuses),
        static_cast<unsigned long long>(metrics.vertex_buffer_allocations),
        static_cast<unsigned long long>(metrics.vertex_upload_bytes),
        static_cast<unsigned long long>(audio.queued_frames),
        static_cast<unsigned long long>(audio.peak_queued_frames),
        static_cast<unsigned long long>(audio.underrun_callbacks),
        static_cast<unsigned long long>(audio.underrun_frames),
        static_cast<unsigned long long>(audio.overrun_submissions));
  }
  if (has_geometry)
    dispatch_async(dispatch_get_main_queue(), ^{ [metal_view setNeedsDisplay:YES]; });
}

void begin_ge_frame() {
  std::lock_guard lock(geometry_mutex);
  building_geometry_batches.clear();
  if (building_geometry_batches.capacity() < 4096U)
    building_geometry_batches.reserve(4096U);
}

void end_ge_frame() {
  {
    std::lock_guard lock(geometry_mutex);
    pending_geometry_batches.reserve(pending_geometry_batches.size() +
                                      building_geometry_batches.size());
    pending_geometry_batches.insert(
        pending_geometry_batches.end(),
        std::make_move_iterator(building_geometry_batches.begin()),
        std::make_move_iterator(building_geometry_batches.end()));
    building_geometry_batches.clear();
  }
}

void submit_ge_primitive(std::uint32_t type,
                         std::vector<GeometryVertex> vertices,
                         std::shared_ptr<const std::vector<std::uint8_t>>
                             texture,
                         std::uint32_t texture_width,
                         std::uint32_t texture_height,
                         GeometryState graphics_state) {
  MTLPrimitiveType metal_type;
  switch (type) {
    case 0:
      metal_type = MTLPrimitiveTypePoint;
      break;
    case 1:
      metal_type = MTLPrimitiveTypeLine;
      break;
    case 2:
      metal_type = MTLPrimitiveTypeLineStrip;
      break;
    case 3:
      metal_type = MTLPrimitiveTypeTriangle;
      break;
    case 4:
      metal_type = MTLPrimitiveTypeTriangleStrip;
      break;
    default:
      return;
  }
  framebuffer_sources.record_ge_write(
      normalized_vram_address(graphics_state.render_target_address));
  {
    std::lock_guard lock(geometry_mutex);
    building_geometry_batches.push_back(
        {metal_type, std::move(vertices), std::move(texture), texture_width,
         texture_height, graphics_state});
  }
}

ge::CacheMetrics ge_cache_metrics() { return ge_cache_counters.snapshot(); }

void reset_ge_cache_metrics() { ge_cache_counters.reset(); }

ControllerState controller_state() {
  ControllerState result;
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
  if (desktop_dialogs != nullptr && desktop_dialogs->visible()) return result;
#else
  if (sheet_id.load() != 0) return result;
#endif
  result.buttons = keyboard_buttons.load(std::memory_order_relaxed) |
                   keyboard_latched_buttons.load(std::memory_order_relaxed);
  const auto directions =
      keyboard_analog_directions.load(std::memory_order_relaxed);
  const auto horizontal = ((directions & analog_right) != 0 ? 1 : 0) -
                          ((directions & analog_left) != 0 ? 1 : 0);
  const auto vertical = ((directions & analog_down) != 0 ? 1 : 0) -
                        ((directions & analog_up) != 0 ? 1 : 0);
  result.analog_x = static_cast<std::uint8_t>(128 + horizontal * 127);
  result.analog_y = static_cast<std::uint8_t>(128 + vertical * 127);
  GCExtendedGamepad* pad = active_controller.extendedGamepad;
  if (pad == nil) return result;
  result.buttons |= gamepad_buttons(pad);
  if (directions == 0) {
    result.analog_x = axis_to_byte(pad.leftThumbstick.xAxis.value);
    result.analog_y = axis_to_byte(-pad.leftThumbstick.yAxis.value);
  }
  return result;
}

void present_dialog(DialogModel model) {
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
  auto shared = std::make_shared<DialogModel>(std::move(model));
  dispatch_async(dispatch_get_main_queue(), ^{
    if (desktop_dialogs == nullptr)
      desktop_dialogs = std::make_unique<refract::desktop::DialogFrontend>();
    keyboard_buttons.store(0, std::memory_order_relaxed);
    keyboard_latched_buttons.store(0, std::memory_order_relaxed);
    keyboard_analog_directions.store(0, std::memory_order_relaxed);
    previous_dialog_buttons = 0;
    dialog_controller_armed = false;
    desktop_dialogs->present(std::move(*shared));
  });
#else
  auto request = std::make_shared<DialogModel>(std::move(model));
  dispatch_async(dispatch_get_main_queue(), ^{
    const auto& dialog = *request;
    auto text = [](const std::string& value) {
      NSString* result = [NSString stringWithUTF8String:value.c_str()];
      return result == nil ? @"" : result;
    };
    sheet_id.store(dialog.id);
    keyboard_buttons.store(0);
    keyboard_latched_buttons.store(0);
    keyboard_analog_directions.store(0);
    NSAlert* alert = [[NSAlert alloc] init];
    active_sheet = alert;
    alert.messageText = text(dialog.title);
    alert.informativeText = text(dialog.message + "\n" + dialog.detail);
    [alert addButtonWithTitle:text(dialog.yes_no ? dialog.yes_label : dialog.accept_label)];
    if (dialog.yes_no) [alert addButtonWithTitle:text(dialog.no_label)];
    if (dialog.kind != DialogKind::message || dialog.yes_no)
      [alert addButtonWithTitle:text(dialog.cancel_label)];
    if (dialog.yes_no && dialog.default_no) {
      alert.buttons[0].keyEquivalent = @"";
      alert.buttons[1].keyEquivalent = @"\r";
    }
    NSPopUpButton* slots = nil;
    NSMutableArray<NSTextField*>* fields = [NSMutableArray array];
    if (!dialog.items.empty()) {
      slots = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0,0,320,28) pullsDown:NO];
      for (const auto& item : dialog.items) {
        [slots addItemWithTitle:[NSString stringWithFormat:@"%ld. %@ %@",
            (long)slots.numberOfItems + 1, text(item.title), text(item.subtitle)]];
      }
      if (dialog.selected_item < dialog.items.size())
        [slots selectItemAtIndex:dialog.selected_item];
      alert.accessoryView = slots;
    } else if (!dialog.fields.empty()) {
      NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0,0,320,32*dialog.fields.size())];
      for (const auto& field : dialog.fields) {
        NSTextField* input = [[NSTextField alloc] initWithFrame:
            NSMakeRect(0, view.frame.size.height - 32*(fields.count+1), 320, 26)];
        input.placeholderString = text(field.label);
        input.stringValue = [[NSString alloc] initWithCharacters:
            reinterpret_cast<const unichar*>(field.text.data()) length:field.text.size()];
        [view addSubview:input];
        [fields addObject:input];
      }
      alert.accessoryView = view;
    }
    [alert beginSheetModalForWindow:window completionHandler:^(NSModalResponse response) {
      if (sheet_id.load() != request->id) return;
      DialogResult result;
      result.id = request->id;
      result.affirmative = response == NSAlertFirstButtonReturn;
      result.cancelled = !result.affirmative &&
          !(request->yes_no && response == NSAlertSecondButtonReturn);
      if (slots != nil) result.selected_item = slots.indexOfSelectedItem;
      for (NSTextField* input in fields) {
        auto limit = request->fields[result.field_text.size()].limit;
        NSString* value = input.stringValue;
        std::u16string field(limit ? std::min<size_t>(limit, value.length) : value.length, 0);
        [value getCharacters:reinterpret_cast<unichar*>(field.data()) range:NSMakeRange(0,field.size())];
        result.field_text.push_back(std::move(field));
      }
      active_sheet = nil;
      sheet_id.store(0);
      std::lock_guard lock(sheet_mutex);
      sheet_result = std::move(result);
    }];
  });
#endif
}

std::optional<DialogResult> poll_dialog_result(std::uint64_t id) {
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
  return desktop_dialogs != nullptr ? desktop_dialogs->take_result(id)
                                    : std::nullopt;
#else
  std::lock_guard lock(sheet_mutex);
  if (!sheet_result || sheet_result->id != id) return std::nullopt;
  auto result = std::move(sheet_result);
  sheet_result.reset();
  return result;
#endif
}

void dismiss_dialog(std::uint64_t id) {
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
  dispatch_async(dispatch_get_main_queue(), ^{
    if (desktop_dialogs == nullptr) return;
    desktop_dialogs->dismiss(id);
  });
#else
  dispatch_async(dispatch_get_main_queue(), ^{
    if (sheet_id.load() != id) return;
    sheet_id.store(0);
    [window endSheet:active_sheet.window];
    active_sheet = nil;
  });
#endif
}

bool dialog_visible() {
#if defined(REFRACT_HAS_DESKTOP_DIALOGS)
  return desktop_dialogs != nullptr && desktop_dialogs->visible();
#else
  return sheet_id.load() != 0;
#endif
}

} // namespace refract::host
