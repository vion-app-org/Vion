// Vita3K emulator project
// Copyright (C) 2026 Vita3K team
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

// The Metal renderer state: device, presentation and what the renderer interface asks for.

#include "impl.h"
#include "translate.h"

#include <config/state.h>
#include <display/state.h>
#include <gxm/functions.h>
#include <renderer/functions.h>
#include <renderer/shaders.h>
#include <util/log.h>

#include <fmt/format.h>

#import <Foundation/Foundation.h>

#include <TargetConditionals.h>

#include <algorithm>
#include <cstring>

namespace renderer::metal {

namespace {

void *g_view = nullptr;

// Draws the frame in the drawable: a triangle covering the viewport, sampling the frame
NSString *const PRESENT_SHADER = @R"(
#include <metal_stdlib>
using namespace metal;

struct PresentParams {
    float2 uv_scale;
    float2 uv_offset;
};

struct PresentOut {
    float4 position [[position]];
    float2 uv;
};

vertex PresentOut present_vertex(uint vid [[vertex_id]], constant PresentParams &params [[buffer(0)]]) {
    float2 pos = float2((vid << 1) & 2, vid & 2);
    PresentOut out;
    out.position = float4(pos * 2.0 - 1.0, 0.0, 1.0);
    out.uv = float2(pos.x, 1.0 - pos.y) * params.uv_scale + params.uv_offset;
    return out;
}

fragment float4 present_fragment(PresentOut in [[stage_in]], texture2d<float> frame [[texture(0)]], sampler frame_sampler [[sampler(0)]]) {
    return float4(frame.sample(frame_sampler, in.uv).rgb, 1.0);
}
)";

struct PresentParams {
    float uv_scale[2];
    float uv_offset[2];
};

} // namespace

void set_view(void *view) {
    g_view = view;
}

void *get_view() {
    return g_view;
}

MetalImpl::MetalImpl(MetalState &owner)
    : owner(owner) {}

bool MetalImpl::create_device() {
    void *handle = g_view;
    if (!handle && owner.frame)
        handle = owner.frame->metal_view();
    if (!handle) {
        LOG_ERROR("The Metal renderer needs a MTKView, none was given (see renderer::metal::set_view)");
        return false;
    }

    id object = (__bridge id)handle;
    if ([object isKindOfClass:[MTKView class]]) {
        mtk_view = (MTKView *)object;
        layer = (CAMetalLayer *)mtk_view.layer;
        device = mtk_view.device;
    } else if ([object isKindOfClass:[CAMetalLayer class]]) {
        layer = (CAMetalLayer *)object;
        device = layer.device;
    } else if ([object respondsToSelector:@selector(layer)] && [[object layer] isKindOfClass:[CAMetalLayer class]]) {
        // a view with a Metal layer, like the one SDL makes
        layer = (CAMetalLayer *)[object layer];
        device = layer.device;
    } else {
        LOG_ERROR("The view given to the Metal renderer is neither a MTKView nor backed by a CAMetalLayer");
        return false;
    }

    if (!device)
        device = MTLCreateSystemDefaultDevice();
    if (!device) {
        LOG_ERROR("No Metal device is available");
        return false;
    }

    // the renderer decides when a frame is drawn
    if (mtk_view) {
        mtk_view.device = device;
        mtk_view.paused = YES;
        mtk_view.enableSetNeedsDisplay = NO;
        mtk_view.colorPixelFormat = MTLPixelFormatBGRA8Unorm;
        mtk_view.framebufferOnly = YES;
    }
    layer.device = device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;
    layer.maximumDrawableCount = 3;

    queue = [device newCommandQueue];
    if (!queue) {
        LOG_ERROR("Could not create the Metal command queue");
        return false;
    }

    apple_gpu = [device supportsFamily:MTLGPUFamilyApple1];
#if TARGET_OS_OSX
    unified_memory = device.hasUnifiedMemory;
#else
    unified_memory = true;
#endif
    gpu_name = device.name.UTF8String;
    command_buffers_in_flight = dispatch_semaphore_create(MAX_COMMAND_BUFFERS_IN_FLIGHT);

    zero_buffer = [device newBufferWithLength:1024 * 1024 options:MTLResourceStorageModeShared];
    memset(zero_buffer.contents, 0, zero_buffer.length);

    MTLTextureDescriptor *default_desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
    default_desc.usage = MTLTextureUsageShaderRead;
    default_texture = [device newTextureWithDescriptor:default_desc];
    const uint8_t white[4] = { 255, 255, 255, 255 };
    [default_texture replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:white bytesPerRow:4];

    MTLSamplerDescriptor *sampler_desc = [[MTLSamplerDescriptor alloc] init];
    sampler_desc.minFilter = MTLSamplerMinMagFilterNearest;
    sampler_desc.magFilter = MTLSamplerMinMagFilterNearest;
    sampler_desc.sAddressMode = MTLSamplerAddressModeClampToEdge;
    sampler_desc.tAddressMode = MTLSamplerAddressModeClampToEdge;
    default_sampler = [device newSamplerStateWithDescriptor:sampler_desc];
    present_nearest = default_sampler;
    sampler_desc.minFilter = MTLSamplerMinMagFilterLinear;
    sampler_desc.magFilter = MTLSamplerMinMagFilterLinear;
    present_linear = [device newSamplerStateWithDescriptor:sampler_desc];

    LOG_INFO("Metal device: {} (Apple GPU: {}, unified memory: {})", gpu_name, apple_gpu, unified_memory);
    return create_present_pipeline();
}

bool MetalImpl::create_present_pipeline() {
    NSError *error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:PRESENT_SHADER options:nil error:&error];
    if (!library) {
        LOG_ERROR("Could not compile the Metal present shader: {}", error.localizedDescription.UTF8String);
        return false;
    }

    MTLRenderPipelineDescriptor *descriptor = [[MTLRenderPipelineDescriptor alloc] init];
    descriptor.vertexFunction = [library newFunctionWithName:@"present_vertex"];
    descriptor.fragmentFunction = [library newFunctionWithName:@"present_fragment"];
    descriptor.colorAttachments[0].pixelFormat = layer.pixelFormat;
    present_pipeline = [device newRenderPipelineStateWithDescriptor:descriptor error:&error];
    if (!present_pipeline) {
        LOG_ERROR("Could not create the Metal present pipeline: {}", error.localizedDescription.UTF8String);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// MetalState
// ---------------------------------------------------------------------------------------------------------------------

MetalState::MetalState()
    : impl(std::make_unique<MetalImpl>(*this)) {
    current_backend = Backend::Metal;
}

MetalState::~MetalState() = default;

bool MetalState::init() {
    shader_version = fmt::format("mtl{}", shader::CURRENT_VERSION);

    // The shaders are the ones of the Vulkan renderer (SPIR-V, translated to MSL), these are the features Metal gives them
    features.spirv_shader = true;
    features.use_mask_bit = false;
    features.enable_memory_mapping = false;
    features.use_texture_viewport = false;
    features.support_rgb_attributes = true;
    features.support_scaled_attribute_formats = true;
    features.support_shader_interlock = false;
    features.support_texture_barrier = false;

    if (!impl->create_device())
        return false;

    // programmable blending reads the color attachment of the pixel: this is framebuffer fetch, only Apple GPUs have it
    features.direct_fragcolor = impl->apple_gpu;
    if (!impl->apple_gpu)
        LOG_WARN("This GPU has no framebuffer fetch: the games that blend in their shaders will not render correctly");

    impl->texture_cache = std::make_unique<MetalTextureCache>(*impl);
    return true;
}

bool create(std::unique_ptr<renderer::State> &state, const Config &) {
    auto *metal_state = static_cast<MetalState *>(state.get());
    // init needs the frame host and the paths, which the caller has set
    return metal_state->init();
}

void MetalState::cleanup() {
    if (impl->queue) {
        // everything submitted must be done before the resources go away
        id<MTLCommandBuffer> fence = [impl->queue commandBuffer];
        [fence commit];
        [fence waitUntilCompleted];
    }

    context = nullptr;
    if (impl->texture_cache)
        impl->texture_cache->cleanup();
    impl->pipelines.clear();
    impl->depth_stencil_states.clear();
    impl->color_surfaces.clear();
    impl->depth_surfaces.clear();
    impl->vertex_shaders.clear();
    impl->fragment_shaders.clear();
    impl->frame_texture = nil;
    impl->last_frame = nil;

    gxp_ptr_map.clear();
    shaders_cache_hashs.clear();
    shaders_count_compiled = 0;
    programs_count_pre_compiled = 0;
    should_display = false;
    render_abort = false;
}

void MetalState::late_init(const Config &, const std::string_view game_id, MemState &) {
    mapping_method = MappingMethod::Disabled;
    features.enable_memory_mapping = false;
    impl->texture_cache->init(true, texture_folder(), game_id);
}

TextureCache *MetalState::get_texture_cache() {
    return impl->texture_cache.get();
}

uint32_t MetalState::get_features_mask() {
    // what changes the shaders that are generated
    return (features.direct_fragcolor ? 1u : 0u) | (features.support_rgb_attributes ? 2u : 0u) | (features.use_mask_bit ? 4u : 0u);
}

int MetalState::get_supported_filters() {
    return static_cast<int>(Filter::NEAREST) | static_cast<int>(Filter::BILINEAR);
}

void MetalState::set_screen_filter(const std::string_view &filter) {
    // the filters that need their own passes (FXAA, SMAA, FSR, bicubic) are not available: they show as bilinear
    impl->linear_filter = filter != "Nearest";
}

int MetalState::get_max_anisotropic_filtering() {
    return 16;
}

void MetalState::set_anisotropic_filtering(int anisotropic_filtering) {
    if (!impl->texture_cache)
        return;
    impl->texture_cache->anisotropic_filtering = anisotropic_filtering;
}

int MetalState::get_max_2d_texture_width() {
    return impl->max_texture_size;
}

std::string_view MetalState::get_gpu_name() {
    return impl->gpu_name;
}

void MetalState::precompile_shader(const ShadersHash &, const Config &) {
    // the pipelines are created when a game first draws with them
}

void MetalState::preclose_action() {
}

void MetalState::swap_window() {
    // the frame is presented as soon as it is rendered
}

// ---------------------------------------------------------------------------------------------------------------------
// Presentation
// ---------------------------------------------------------------------------------------------------------------------

void MetalState::render_frame(DisplayState &display, const GxmState &, MemState &mem) {
    // we are displaying this frame, wait for a new one
    should_display = false;

    DisplayFrameInfo frame;
    {
        std::lock_guard<std::mutex> guard(display.display_info_mutex);
        frame = display.next_rendered_frame;
    }

    update_overlays();

    if (!frame.base)
        return;

    const int vsync_request = pending_vsync.exchange(-1, std::memory_order_relaxed);
    if (vsync_request >= 0) {
        impl->vsync = vsync_request != 0;
#if TARGET_OS_OSX
        impl->layer.displaySyncEnabled = impl->vsync;
#endif
    }

    // the size of the drawable follows the view (a MTKView updates it itself)
    CGSize drawable_size = impl->mtk_view ? impl->mtk_view.drawableSize : impl->layer.drawableSize;
    const uint32_t drawable_w = static_cast<uint32_t>(drawable_size.width);
    const uint32_t drawable_h = static_cast<uint32_t>(drawable_size.height);
    if (drawable_w == 0 || drawable_h == 0)
        return;

    // store viewport for touch
    const DisplayRect rect = display_rect(display_aspect_ratio(frame.image_size.x, frame.image_size.y), drawable_w, drawable_h);
    {
        std::lock_guard<std::mutex> guard(display.display_info_mutex);
        display.viewport_frame_size = frame.image_size;
        display.viewport_drawable_w = static_cast<int>(drawable_w);
        display.viewport_drawable_h = static_cast<int>(drawable_h);
        display.viewport_x = rect.x;
        display.viewport_y = rect.y;
        display.viewport_w = rect.w;
        display.viewport_h = rect.h;
    }

    const uint32_t frame_w = static_cast<uint32_t>(frame.image_size.x);
    const uint32_t frame_h = static_cast<uint32_t>(frame.image_size.y);
    if (frame_w == 0 || frame_h == 0 || frame_w > static_cast<uint32_t>(impl->max_texture_size) || frame_h > static_cast<uint32_t>(impl->max_texture_size))
        return;

    // the frame is what a scene rendered, or else what the guest wrote to memory
    id<MTLTexture> source = nil;
    uint32_t source_w = 0, source_h = 0;
    uint32_t region_w = frame_w, region_h = frame_h;
    const auto surface = impl->color_surfaces.find(frame.base.address());
    if (surface != impl->color_surfaces.end() && surface->second.texture) {
        const uint32_t scaled_w = static_cast<uint32_t>(frame_w * res_multiplier);
        const uint32_t scaled_h = static_cast<uint32_t>(frame_h * res_multiplier);
        if (surface->second.width >= scaled_w && surface->second.height >= scaled_h) {
            source = surface->second.texture;
            source_w = surface->second.width;
            source_h = surface->second.height;
            region_w = scaled_w;
            region_h = scaled_h;
        }
    }

    if (!source) {
        if (!impl->frame_texture || impl->frame_texture.width != frame_w || impl->frame_texture.height != frame_h) {
            MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:frame_w height:frame_h mipmapped:NO];
            desc.usage = MTLTextureUsageShaderRead;
            impl->frame_texture = [impl->device newTextureWithDescriptor:desc];
        }
        const uint8_t *pixels = static_cast<const uint8_t *>(frame.base.get(mem));
        if (!pixels || !impl->frame_texture)
            return;
        [impl->frame_texture replaceRegion:MTLRegionMake2D(0, 0, frame_w, frame_h)
                               mipmapLevel:0
                                 withBytes:pixels
                               bytesPerRow:static_cast<NSUInteger>(frame.pitch) * 4];
        source = impl->frame_texture;
        source_w = frame_w;
        source_h = frame_h;
    }

    id<CAMetalDrawable> drawable = [impl->layer nextDrawable];
    if (!drawable)
        return;

    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = drawable.texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;

    dispatch_semaphore_wait(impl->command_buffers_in_flight, NO_TIMEOUT);
    id<MTLCommandBuffer> command_buffer = [impl->queue commandBuffer];
    id<MTLRenderCommandEncoder> encoder = [command_buffer renderCommandEncoderWithDescriptor:pass];

    const MTLViewport viewport = { rect.x, rect.y, rect.w, rect.h, 0.0, 1.0 };
    [encoder setViewport:viewport];
    [encoder setRenderPipelineState:impl->present_pipeline];
    PresentParams params = {
        { static_cast<float>(region_w) / source_w, static_cast<float>(region_h) / source_h },
        { 0.0f, 0.0f }
    };
    [encoder setVertexBytes:&params length:sizeof(params) atIndex:0];
    [encoder setFragmentTexture:source atIndex:0];
    [encoder setFragmentSamplerState:impl->linear_filter ? impl->present_linear : impl->present_nearest atIndex:0];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];

    dispatch_semaphore_t semaphore = impl->command_buffers_in_flight;
    [command_buffer addCompletedHandler:^(id<MTLCommandBuffer>) {
        dispatch_semaphore_signal(semaphore);
    }];
    [command_buffer presentDrawable:drawable];
    [command_buffer commit];

    impl->last_frame = source;
    impl->last_frame_width = region_w;
    impl->last_frame_height = region_h;
}

std::vector<uint32_t> MetalState::dump_frame(DisplayState &, uint32_t &width, uint32_t &height) {
    width = 0;
    height = 0;

    id<MTLTexture> source = impl->last_frame;
    if (!source || impl->last_frame_width == 0 || impl->last_frame_height == 0)
        return {};
    if (source.pixelFormat != MTLPixelFormatRGBA8Unorm && source.pixelFormat != MTLPixelFormatRGBA8Unorm_sRGB)
        return {};

    const uint32_t w = impl->last_frame_width;
    const uint32_t h = impl->last_frame_height;
    const NSUInteger bytes = static_cast<NSUInteger>(w) * h * 4;
    id<MTLBuffer> buffer = [impl->device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if (!buffer)
        return {};

    id<MTLCommandBuffer> command_buffer = [impl->queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [command_buffer blitCommandEncoder];
    [blit copyFromTexture:source
              sourceSlice:0
              sourceLevel:0
             sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake(w, h, 1)
                 toBuffer:buffer
        destinationOffset:0
   destinationBytesPerRow:static_cast<NSUInteger>(w) * 4
 destinationBytesPerImage:bytes];
    [blit endEncoding];
    [command_buffer commit];
    [command_buffer waitUntilCompleted];

    std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
    memcpy(pixels.data(), buffer.contents, bytes);
    width = w;
    height = h;
    return pixels;
}

} // namespace renderer::metal
