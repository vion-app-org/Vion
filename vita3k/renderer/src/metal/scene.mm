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

// Scenes: contexts, render targets, programs, surfaces, pipelines and the draw path of the Metal renderer.

#include "impl.h"
#include "translate.h"

#include <renderer/functions.h>
#include <renderer/shaders.h>
#include <renderer/vulkan/triangle_fan.h>

#include <config/state.h>
#include <gxm/functions.h>
#include <util/align.h>
#include <util/log.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace renderer::vulkan {
// shared with the Vulkan renderer: moves the attributes of a stream the GPU can't fetch to an aligned layout
bool get_repacked_stream_layout(const SceGxmVertexProgram &program, uint32_t stream_index, std::vector<uint32_t> &offsets, uint32_t &stride);
} // namespace renderer::vulkan

namespace renderer::metal {

// ---------------------------------------------------------------------------------------------------------------------
// Buffer arena
// ---------------------------------------------------------------------------------------------------------------------

ArenaChunk MetalImpl::acquire_chunk(size_t min_size) {
    {
        std::lock_guard<std::mutex> lock(pool_mutex);
        for (auto it = free_chunks.begin(); it != free_chunks.end(); ++it) {
            if (it->size >= min_size) {
                ArenaChunk chunk = *it;
                free_chunks.erase(it);
                return chunk;
            }
        }
    }

    ArenaChunk chunk;
    chunk.size = std::max(min_size, ARENA_CHUNK_SIZE);
    chunk.buffer = [device newBufferWithLength:chunk.size options:MTLResourceStorageModeShared];
    return chunk;
}

void MetalImpl::recycle_chunks(std::vector<ArenaChunk> &&chunks) {
    std::lock_guard<std::mutex> lock(pool_mutex);
    for (ArenaChunk &chunk : chunks) {
        // chunks made for one big request are not worth keeping
        if (chunk.size == ARENA_CHUNK_SIZE && free_chunks.size() < 16)
            free_chunks.push_back(chunk);
    }
}

ArenaAlloc BufferArena::allocate(MetalImpl &impl, size_t size, size_t alignment) {
    size = std::max<size_t>(size, 16);
    size_t aligned = align(offset, alignment);
    if (chunks.empty() || aligned + size > chunks.back().size) {
        chunks.push_back(impl.acquire_chunk(size));
        aligned = 0;
    }

    ArenaChunk &chunk = chunks.back();
    offset = aligned + size;

    ArenaAlloc result;
    result.buffer = chunk.buffer;
    result.offset = aligned;
    result.ptr = static_cast<uint8_t *>(chunk.buffer.contents) + aligned;
    return result;
}

std::vector<ArenaChunk> BufferArena::release() {
    offset = 0;
    return std::move(chunks);
}

// ---------------------------------------------------------------------------------------------------------------------
// Surfaces
// ---------------------------------------------------------------------------------------------------------------------

SurfaceEntry *MetalImpl::retrieve_color_surface(const SceGxmColorSurface &gxm_surface, float res_multiplier) {
    const Address address = gxm_surface.data.address();
    const uint32_t width = std::max<uint32_t>(1, static_cast<uint32_t>(gxm_surface.width * res_multiplier));
    const uint32_t height = std::max<uint32_t>(1, static_cast<uint32_t>(gxm_surface.height * res_multiplier));
    const SceGxmColorBaseFormat base_format = gxm::get_base_format(gxm_surface.colorFormat);

    SurfaceEntry &entry = color_surfaces[address];
    entry.last_use = ++use_counter;
    if (entry.texture && entry.width == width && entry.height == height && entry.base_format == base_format)
        return &entry;

    MTLPixelFormat format = to_mtl_format(vulkan::color::translate_surface_format(base_format, false, false));
    if (format == MTLPixelFormatInvalid)
        format = MTLPixelFormatRGBA8Unorm;

    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModePrivate;

    entry = SurfaceEntry{};
    entry.texture = [device newTextureWithDescriptor:desc];
    entry.width = width;
    entry.height = height;
    entry.stride_in_pixels = gxm_surface.strideInPixels;
    entry.base_format = base_format;
    entry.format = format;
    entry.last_use = use_counter;
    if (!entry.texture) {
        LOG_ERROR("Could not create a {}x{} Metal color surface", width, height);
        color_surfaces.erase(address);
        return nullptr;
    }
    return &entry;
}

SurfaceEntry *MetalImpl::find_color_surface(Address address, uint32_t width, uint32_t height) {
    const auto it = color_surfaces.find(address);
    if (it == color_surfaces.end() || !it->second.texture)
        return nullptr;
    if (it->second.width != width || it->second.height != height)
        return nullptr;
    it->second.last_use = ++use_counter;
    return &it->second;
}

DepthEntry *MetalImpl::retrieve_depth_surface(uint64_t key, uint32_t width, uint32_t height) {
    DepthEntry &entry = depth_surfaces[key];
    entry.last_use = ++use_counter;
    if (entry.texture && entry.width == width && entry.height == height)
        return &entry;

    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float_Stencil8 width:width height:height mipmapped:NO];
    desc.usage = MTLTextureUsageRenderTarget;
    desc.storageMode = MTLStorageModePrivate;

    entry = DepthEntry{};
    entry.texture = [device newTextureWithDescriptor:desc];
    entry.width = width;
    entry.height = height;
    entry.last_use = use_counter;
    if (!entry.texture) {
        LOG_ERROR("Could not create a {}x{} Metal depth surface", width, height);
        depth_surfaces.erase(key);
        return nullptr;
    }
    return &entry;
}

id<MTLTexture> MetalImpl::surface_view(SurfaceEntry &surface, const MTLTextureSwizzleChannels &swizzle) {
    const uint32_t key = static_cast<uint32_t>(swizzle.red) | (static_cast<uint32_t>(swizzle.green) << 8)
        | (static_cast<uint32_t>(swizzle.blue) << 16) | (static_cast<uint32_t>(swizzle.alpha) << 24);
    const auto it = surface.views.find(key);
    if (it != surface.views.end())
        return it->second;

    id<MTLTexture> view = [surface.texture newTextureViewWithPixelFormat:surface.texture.pixelFormat
                                                             textureType:MTLTextureType2D
                                                                  levels:NSMakeRange(0, 1)
                                                                  slices:NSMakeRange(0, 1)
                                                                 swizzle:swizzle];
    surface.views[key] = view ? view : surface.texture;
    return surface.views[key];
}

// Surfaces nothing refers to anymore are released, the GPU keeps what the command buffers in flight still use.
void MetalImpl::trim_surfaces() {
    constexpr size_t max_surfaces = 48;
    constexpr uint64_t max_age = 600;

    for (auto it = color_surfaces.begin(); color_surfaces.size() > max_surfaces && it != color_surfaces.end();) {
        if (use_counter - it->second.last_use > max_age)
            it = color_surfaces.erase(it);
        else
            ++it;
    }
    for (auto it = depth_surfaces.begin(); depth_surfaces.size() > max_surfaces && it != depth_surfaces.end();) {
        if (use_counter - it->second.last_use > max_age)
            it = depth_surfaces.erase(it);
        else
            ++it;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Contexts and render targets
// ---------------------------------------------------------------------------------------------------------------------

struct TargetImpl {
    // bound when a scene has no color surface, the pipelines always have a color attachment
    id<MTLTexture> dummy_color = nil;
    uint32_t dummy_width = 0;
    uint32_t dummy_height = 0;
};

struct ContextImpl {
    // what the scene renders in
    SurfaceEntry *color = nullptr;
    DepthEntry *depth = nullptr;
    bool depth_load = false;
    bool depth_store = false;
    float clear_depth = 1.0f;
    uint8_t clear_stencil = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    MTLPixelFormat color_format = MTLPixelFormatRGBA8Unorm;
    bool scene_open = false;

    // recording
    id<MTLCommandBuffer> command_buffer = nil;
    id<MTLRenderCommandEncoder> encoder = nil;
    BufferArena arena;
    bool new_encoder = true;

    // dynamic state
    MTLViewport viewport{};
    // the vertex shader is translated with its y flipped, see sync_viewport_real
    bool flip_y = true;
    MTLScissorRect scissor{};
    bool scissor_empty = false;
    bool viewport_valid = false;
    bool depth_bias_dirty = true;
    bool stencil_ref_dirty = true;
    bool clip_mode_unclamped = false;

    // the pipeline in use
    id<MTLRenderPipelineState> pipeline = nil;
    id<MTLDepthStencilState> depth_stencil = nil;
    bool refresh_pipeline = true;
    bool refresh_depth_stencil = true;
    bool refresh_raster = true;
    SceGxmPrimitiveType last_primitive = SCE_GXM_PRIMITIVE_TRIANGLES;

    // uniforms: the packed gxm uniform buffers of the program, and the shader info blocks
    std::vector<uint8_t> vertex_storage;
    std::vector<uint8_t> fragment_storage;
    bool vertex_storage_dirty = true;
    bool fragment_storage_dirty = true;
    bool info_blocks_stale = true;
    shader::RenderVertUniformBlock prev_vert_block{};
    shader::RenderFragUniformBlock prev_frag_block{};
    ArenaAlloc vertex_info{};
    ArenaAlloc fragment_info{};
    ArenaAlloc vertex_uniforms{};
    ArenaAlloc fragment_uniforms{};
    std::vector<uint8_t> info_temp = std::vector<uint8_t>(256);

    // textures
    std::array<id<MTLTexture>, SCE_GXM_MAX_TEXTURE_UNITS> vertex_textures{};
    std::array<id<MTLSamplerState>, SCE_GXM_MAX_TEXTURE_UNITS> vertex_samplers{};
    std::array<id<MTLTexture>, SCE_GXM_MAX_TEXTURE_UNITS> fragment_textures{};
    std::array<id<MTLSamplerState>, SCE_GXM_MAX_TEXTURE_UNITS> fragment_samplers{};
    bool textures_dirty = true;

    std::vector<uint8_t> index_temp;
};

MetalContext::MetalContext(MetalState &state)
    : state(state)
    , impl(std::make_unique<ContextImpl>()) {
    curr_vert_ublock.base_block = {};
    curr_frag_ublock.base_block = {};
}

MetalContext::~MetalContext() {
    // an encoder still open must be ended before it is released
    if (impl && impl->encoder) {
        [impl->encoder endEncoding];
        impl->encoder = nil;
    }
}

MetalRenderTarget::~MetalRenderTarget() = default;

bool create(MetalState &state, std::unique_ptr<Context> &context) {
    context = std::make_unique<MetalContext>(state);
    return true;
}

bool create(MetalState &state, std::unique_ptr<RenderTarget> &rt, const SceGxmRenderTargetParams &params, const FeatureState &) {
    auto target = std::make_unique<MetalRenderTarget>();
    target->width = static_cast<uint32_t>(params.width * state.res_multiplier);
    target->height = static_cast<uint32_t>(params.height * state.res_multiplier);
    target->impl = std::make_unique<TargetImpl>();
    rt = std::move(target);
    return true;
}

void destroy(MetalState &, std::unique_ptr<RenderTarget> &) {
    // the textures go away with the target, the GPU keeps what is still in flight
}

bool create(std::unique_ptr<VertexProgram> &vp, MetalState &, const SceGxmProgram &) {
    vp = std::make_unique<MetalVertexProgram>();
    return true;
}

bool create(std::unique_ptr<FragmentProgram> &fp, MetalState &, const SceGxmProgram &program, const SceGxmBlendInfo *blend) {
    auto metal_fp = std::make_unique<MetalFragmentProgram>();

    // programs using native color can't use traditional blending
    if (blend != nullptr && !program.is_native_color()) {
        metal_fp->color_mask = static_cast<uint8_t>(blend->colorMask);
        metal_fp->blend_enabled = (blend->colorFunc != SCE_GXM_BLEND_FUNC_NONE) || (blend->alphaFunc != SCE_GXM_BLEND_FUNC_NONE);
        metal_fp->color_func = blend->colorFunc;
        metal_fp->alpha_func = blend->alphaFunc;
        metal_fp->color_src = blend->colorSrc;
        metal_fp->color_dst = blend->colorDst;
        metal_fp->alpha_src = blend->alphaSrc;
        metal_fp->alpha_dst = blend->alphaDst;
    } else {
        metal_fp->blend_enabled = false;
        metal_fp->color_mask = SCE_GXM_COLOR_MASK_ALL;
    }

    fp = std::move(metal_fp);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------------------------------------------------

static id<MTLTexture> dummy_color_for(MetalImpl &impl, MetalRenderTarget &rt, uint32_t width, uint32_t height) {
    TargetImpl &target = *rt.impl;
    if (target.dummy_color && target.dummy_width == width && target.dummy_height == height)
        return target.dummy_color;

    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height mipmapped:NO];
    desc.usage = MTLTextureUsageRenderTarget;
    // nothing ever reads it: on a tiled GPU it never has to exist in memory
    desc.storageMode = impl.apple_gpu ? MTLStorageModeMemoryless : MTLStorageModePrivate;
    target.dummy_color = [impl.device newTextureWithDescriptor:desc];
    target.dummy_width = width;
    target.dummy_height = height;
    return target.dummy_color;
}

static void apply_viewport_and_scissor(ContextImpl &ci) {
    if (!ci.encoder)
        return;

    if (ci.viewport_valid)
        [ci.encoder setViewport:ci.viewport];

    // Metal requires the scissor to be inside the attachments
    MTLScissorRect scissor = ci.scissor;
    scissor.x = std::min<NSUInteger>(scissor.x, ci.width);
    scissor.y = std::min<NSUInteger>(scissor.y, ci.height);
    scissor.width = std::min<NSUInteger>(scissor.width, ci.width - scissor.x);
    scissor.height = std::min<NSUInteger>(scissor.height, ci.height - scissor.y);
    if (scissor.width == 0 || scissor.height == 0) {
        ci.scissor_empty = true;
        scissor = MTLScissorRect{ 0, 0, 1, 1 };
    } else {
        ci.scissor_empty = false;
    }
    [ci.encoder setScissorRect:scissor];
}

static bool begin_encoder(MetalContext &context) {
    MetalImpl &impl = *context.state.impl;
    ContextImpl &ci = *context.impl;
    MetalRenderTarget *rt = static_cast<MetalRenderTarget *>(context.current_render_target);
    if (!rt || !ci.scene_open)
        return false;

    id<MTLTexture> color_texture = ci.color ? ci.color->texture : dummy_color_for(impl, *rt, ci.width, ci.height);
    if (!color_texture)
        return false;

    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    MTLRenderPassColorAttachmentDescriptor *color = pass.colorAttachments[0];
    color.texture = color_texture;
    if (ci.color) {
        // a surface starts with nothing in it, a later scene continues from what was drawn
        color.loadAction = ci.color->initialized ? MTLLoadActionLoad : MTLLoadActionClear;
        color.clearColor = MTLClearColorMake(0, 0, 0, 0);
        color.storeAction = MTLStoreActionStore;
        ci.color->initialized = true;
    } else {
        color.loadAction = MTLLoadActionDontCare;
        color.storeAction = MTLStoreActionDontCare;
    }

    if (ci.depth) {
        const MTLLoadAction load = ci.depth_load ? MTLLoadActionLoad : MTLLoadActionClear;
        const MTLStoreAction store = ci.depth_store ? MTLStoreActionStore : MTLStoreActionDontCare;
        pass.depthAttachment.texture = ci.depth->texture;
        pass.depthAttachment.loadAction = load;
        pass.depthAttachment.storeAction = store;
        pass.depthAttachment.clearDepth = ci.clear_depth;
        pass.stencilAttachment.texture = ci.depth->texture;
        pass.stencilAttachment.loadAction = load;
        pass.stencilAttachment.storeAction = store;
        pass.stencilAttachment.clearStencil = ci.clear_stencil;
    }

    dispatch_semaphore_wait(impl.command_buffers_in_flight, NO_TIMEOUT);
    ci.command_buffer = [impl.queue commandBuffer];
    ci.encoder = [ci.command_buffer renderCommandEncoderWithDescriptor:pass];
    if (!ci.encoder) {
        dispatch_semaphore_signal(impl.command_buffers_in_flight);
        ci.command_buffer = nil;
        return false;
    }

    ci.new_encoder = true;
    ci.pipeline = nil;
    ci.refresh_pipeline = true;
    ci.refresh_depth_stencil = true;
    ci.refresh_raster = true;
    ci.depth_bias_dirty = true;
    ci.stencil_ref_dirty = true;
    ci.info_blocks_stale = true;
    ci.vertex_storage_dirty = true;
    ci.fragment_storage_dirty = true;
    ci.textures_dirty = true;
    ci.clip_mode_unclamped = false;

    [ci.encoder setFrontFacingWinding:MTLWindingClockwise];
    apply_viewport_and_scissor(ci);
    return true;
}

static void finish_encoder(MetalContext &context) {
    MetalImpl &impl = *context.state.impl;
    ContextImpl &ci = *context.impl;
    if (!ci.encoder)
        return;

    [ci.encoder endEncoding];
    ci.encoder = nil;

    __block std::vector<ArenaChunk> chunks = ci.arena.release();
    MetalImpl *impl_ptr = &impl;
    dispatch_semaphore_t semaphore = impl.command_buffers_in_flight;
    [ci.command_buffer addCompletedHandler:^(id<MTLCommandBuffer> buffer) {
        if (buffer.error)
            LOG_ERROR("A Metal command buffer failed: {}", buffer.error.localizedDescription.UTF8String);
        impl_ptr->recycle_chunks(std::move(chunks));
        dispatch_semaphore_signal(semaphore);
    }];
    [ci.command_buffer commit];
    ci.command_buffer = nil;

    // the allocations belonged to the arena that was just handed over
    ci.vertex_info = {};
    ci.fragment_info = {};
    ci.vertex_uniforms = {};
    ci.fragment_uniforms = {};
    ci.pipeline = nil;
}

void set_context(MetalContext &context, MemState &, MetalRenderTarget *rt, const FeatureState &) {
    MetalImpl &impl = *context.state.impl;
    ContextImpl &ci = *context.impl;

    // a scene that was not closed
    finish_encoder(context);
    ci.scene_open = false;
    if (!rt)
        return;

    const GxmRecordState &record = context.record;
    ci.color = nullptr;
    ci.depth = nullptr;
    ci.width = rt->width;
    ci.height = rt->height;

    if (record.color_surface.data) {
        ci.color = impl.retrieve_color_surface(record.color_surface, context.state.res_multiplier);
        if (!ci.color)
            return;
        ci.width = ci.color->width;
        ci.height = ci.color->height;
        ci.color_format = ci.color->format;
    } else {
        ci.color_format = MTLPixelFormatRGBA8Unorm;
    }

    const SceGxmDepthStencilSurface &depth_surface = record.depth_stencil_surface;
    if (!depth_surface.disabled()) {
        uint64_t key = depth_surface.depth_data.address();
        if (!key)
            key = depth_surface.stencil_data.address();
        if (!key)
            key = (1ULL << 32) | (reinterpret_cast<uintptr_t>(rt) & 0xFFFFFFFFULL);

        ci.depth = impl.retrieve_depth_surface(key, ci.width, ci.height);
        if (ci.depth) {
            ci.depth_load = resolve_depth_stencil_load(ci.depth->has_stored_data, depth_surface);
            ci.depth_store = depth_surface.force_store;
            ci.clear_depth = depth_surface.background_depth;
            ci.clear_stencil = static_cast<uint8_t>(depth_surface.stencil);
        }
    }

    ci.scene_open = true;
    ci.refresh_pipeline = true;
    ci.refresh_depth_stencil = true;
    ci.refresh_raster = true;
    impl.trim_surfaces();
}

void end_scene(MetalContext &context) {
    finish_encoder(context);
    context.impl->scene_open = false;
}

void refresh_pipeline(MetalContext &context) {
    context.impl->refresh_pipeline = true;
    context.impl->refresh_depth_stencil = true;
    context.impl->refresh_raster = true;
}

// ---------------------------------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------------------------------

void sync_clipping(MetalContext &context) {
    ContextImpl &ci = *context.impl;
    if (!context.current_render_target)
        return;
    MetalRenderTarget &rt = *static_cast<MetalRenderTarget *>(context.current_render_target);

    const float res_multiplier = context.state.res_multiplier;
    const int scissor_x = context.record.region_clip_min.x;
    const int scissor_y = context.record.region_clip_min.y;
    const int scissor_w = std::max(context.record.region_clip_max.x - context.record.region_clip_min.x + 1, 0);
    const int scissor_h = std::max(context.record.region_clip_max.y - context.record.region_clip_min.y + 1, 0);

    int x = 0, y = 0, w = static_cast<int>(rt.width), h = static_cast<int>(rt.height);
    switch (context.record.region_clip_mode) {
    case SCE_GXM_REGION_CLIP_NONE:
        break;
    case SCE_GXM_REGION_CLIP_ALL:
        w = 0;
        h = 0;
        break;
    case SCE_GXM_REGION_CLIP_OUTSIDE:
        x = static_cast<int>(scissor_x * res_multiplier);
        y = static_cast<int>(scissor_y * res_multiplier);
        w = static_cast<int>(scissor_w * res_multiplier);
        h = static_cast<int>(scissor_h * res_multiplier);
        break;
    case SCE_GXM_REGION_CLIP_INSIDE:
        // TODO: Implement SCE_GXM_REGION_CLIP_INSIDE
        LOG_WARN_ONCE("STUB SCE_GXM_REGION_CLIP_INSIDE");
        break;
    }

    // the offset can't be negative
    if (x < 0) {
        w = std::max(w + x, 0);
        x = 0;
    }
    if (y < 0) {
        h = std::max(h + y, 0);
        y = 0;
    }

    ci.scissor = MTLScissorRect{ static_cast<NSUInteger>(x), static_cast<NSUInteger>(y), static_cast<NSUInteger>(w), static_cast<NSUInteger>(h) };
    apply_viewport_and_scissor(ci);
}

void sync_stencil_func(MetalContext &context, bool) {
    context.impl->refresh_depth_stencil = true;
    context.impl->stencil_ref_dirty = true;
}

void sync_depth_bias(MetalContext &context) {
    context.impl->depth_bias_dirty = true;
}

void sync_point_line_width(MetalContext &, bool) {
    // Metal has no line width
}

// GXM maps the clip space to the window with x_window = x_offset + x_scale * x_ndc (and the same for y).
// The shaders output the clip space the way Vulkan expects it, and Metal has a different y axis, so the viewport
// is set up to land the vertices on the same pixels as the Vulkan renderer:
// - a negative y scale (the usual one) is a viewport with its origin at the top and no flip,
// - a positive one needs the vertex shader to flip y, which is another translation of the shader (flip_y).
void sync_viewport_real(MetalContext &context, const float xOffset, const float yOffset, const float, const float xScale, const float yScale, const float) {
    ContextImpl &ci = *context.impl;
    if (xScale < 0)
        LOG_ERROR("Game is using a viewport with negative width!");

    const float res_multiplier = context.state.res_multiplier;
    const float width = std::abs(2 * xScale);
    const float x = xOffset - std::abs(xScale);

    float y, height;
    if (yScale < 0) {
        y = yOffset + yScale;
        height = -2 * yScale;
        ci.flip_y = false;
    } else {
        y = yOffset - yScale;
        height = 2 * yScale;
        ci.flip_y = true;
    }

    ci.viewport = MTLViewport{ x * res_multiplier, y * res_multiplier, width * res_multiplier, height * res_multiplier, 0.0, 1.0 };
    ci.viewport_valid = true;
    ci.refresh_pipeline = true;
    apply_viewport_and_scissor(ci);
}

void sync_viewport_flat(MetalContext &context) {
    ContextImpl &ci = *context.impl;
    if (!context.current_render_target)
        return;
    MetalRenderTarget &rt = *static_cast<MetalRenderTarget *>(context.current_render_target);

    ci.viewport = MTLViewport{ 0.0, 0.0, static_cast<double>(rt.width), static_cast<double>(rt.height), 0.0, 1.0 };
    ci.viewport_valid = true;
    // the window coordinates of the shader are converted with the y axis of Vulkan
    ci.flip_y = true;
    ci.refresh_pipeline = true;
    apply_viewport_and_scissor(ci);
}

void sync_visibility_buffer(MetalContext &, Ptr<uint32_t>, uint32_t) {
    // occlusion queries are not emulated, SceGxm reports everything as visible
}

void sync_visibility_index(MetalContext &, bool, uint32_t, bool) {
}

void set_uniform_buffer(MetalContext &context, MemState &mem, const ShaderProgram *program, const bool vertex_shader, const int block_num, const int size, Ptr<uint8_t> data) {
    const auto offset = program->uniform_buffer_data_offsets.at(block_num);
    if (offset == static_cast<std::uint32_t>(-1))
        return;

    ContextImpl &ci = *context.impl;
    const uint32_t data_size_upload = std::min<uint32_t>(size, program->uniform_buffer_sizes.at(block_num) * 4);
    std::vector<uint8_t> &storage = vertex_shader ? ci.vertex_storage : ci.fragment_storage;
    const size_t needed = std::max<size_t>(program->max_total_uniform_buffer_storage * 4, static_cast<size_t>(offset) * 4 + data_size_upload);
    if (storage.size() < needed)
        storage.resize(needed, 0);

    memcpy(storage.data() + static_cast<size_t>(offset) * 4, data.get(mem), data_size_upload);
    (vertex_shader ? ci.vertex_storage_dirty : ci.fragment_storage_dirty) = true;
}

void sync_texture(MetalContext &context, MemState &mem, size_t index, SceGxmTexture texture, const Config &) {
    MetalImpl &impl = *context.state.impl;
    ContextImpl &ci = *context.impl;

    const bool is_vertex = index >= SCE_GXM_MAX_TEXTURE_UNITS;
    const size_t slot = is_vertex ? index - SCE_GXM_MAX_TEXTURE_UNITS : index;

    const SceGxmTextureFormat format = gxm::get_format(texture);
    const SceGxmTextureBaseFormat base_format = gxm::get_base_format(format);
    if (gxm::is_paletted_format(base_format) && texture.palette_addr == 0) {
        LOG_WARN("Ignoring null palette texture");
        return;
    }

    if (is_vertex)
        context.shader_hints.vertex_textures[slot] = format;
    else
        context.shader_hints.fragment_textures[slot] = format;

    // linear strided textures use the mag filter as the min filter too
    const bool point_sampled = (texture.mag_filter == SCE_GXM_TEXTURE_FILTER_POINT)
        && ((texture.texture_type() == SCE_GXM_TEXTURE_LINEAR_STRIDED) || (texture.min_filter == SCE_GXM_TEXTURE_FILTER_POINT));
    (void)point_sampled;

    MetalTextureCache &cache = *impl.texture_cache;
    id<MTLTexture> bound = nil;

    // a texture can be a surface a scene rendered in. Only a surface of the size of the texture is found.
    SceGxmColorBaseFormat surface_format;
    if (renderer::texture::convert_base_texture_format_to_base_color_format(base_format, surface_format)) {
        const uint32_t width = static_cast<uint32_t>(gxm::get_width(texture) * context.state.res_multiplier);
        const uint32_t height = static_cast<uint32_t>(gxm::get_height(texture) * context.state.res_multiplier);
        if (SurfaceEntry *surface = impl.find_color_surface(texture.data_addr << 2, width, height)) {
            bound = impl.surface_view(*surface, to_mtl_swizzle(vulkan::texture::translate_swizzle(format)));
            // surfaces have a single level
            cache.cache_and_bind_sampler(texture, false, false);
        }
    }

    if (!bound) {
        cache.cache_and_bind_texture(texture, mem);
        bound = cache.current_texture ? cache.current_texture->view : nil;
    }

    id<MTLSamplerState> sampler = cache.retrieved_sampler();
    if (is_vertex) {
        ci.vertex_textures[slot] = bound;
        ci.vertex_samplers[slot] = sampler;
    } else {
        ci.fragment_textures[slot] = bound;
        ci.fragment_samplers[slot] = sampler;
    }
    ci.textures_dirty = true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Vertex input
// ---------------------------------------------------------------------------------------------------------------------

namespace {

template <typename T>
void append(std::string &key, const T &value) {
    key.append(reinterpret_cast<const char *>(&value), sizeof(T));
}

uint32_t attribute_byte_size(const SceGxmVertexAttribute &attribute) {
    return gxm::attribute_format_size(static_cast<SceGxmAttributeFormat>(attribute.format)) * attribute.componentCount;
}

// the size of one component as the pipeline fetches it, see build_vertex_descriptor
uint32_t attribute_component_size(const SceGxmVertexAttribute &attribute, const shader::usse::AttributeInformation &info) {
    if (!info.regformat)
        return gxm::attribute_format_size(static_cast<SceGxmAttributeFormat>(attribute.format));

    switch (info.gxm_type) {
    case SCE_GXM_PARAMETER_TYPE_U8:
    case SCE_GXM_PARAMETER_TYPE_S8:
    case SCE_GXM_PARAMETER_TYPE_C10:
        return 1;
    case SCE_GXM_PARAMETER_TYPE_U16:
    case SCE_GXM_PARAMETER_TYPE_S16:
    case SCE_GXM_PARAMETER_TYPE_F16:
        return 2;
    default:
        return 4;
    }
}

// the bytes of a vertex the pipeline reads for an attribute: a matrix input is fetched as several vec4
uint32_t attribute_fetch_size(const SceGxmVertexAttribute &attribute, const shader::usse::AttributeInformation &info) {
    uint32_t size = attribute_byte_size(attribute);
    if (info.regformat) {
        uint32_t component_count = info.component_count;
        if (info.gxm_type == SCE_GXM_PARAMETER_TYPE_C10)
            component_count = (component_count * 10 + 7) / 8;
        const uint32_t component_size = attribute_component_size(attribute, info);
        const uint32_t fetched = component_count > 4 ? (component_count + 3) / 4 * 4 * component_size : component_count * component_size;
        size = std::max(size, fetched);
    }
    return size;
}

std::vector<uint8_t> repack_stream(const SceGxmVertexProgram &program, uint32_t stream_index, const uint8_t *src, uint32_t src_size, const std::vector<uint32_t> &offsets, uint32_t stride) {
    const VertexProgram *vertex_program = program.renderer_data.get();
    const uint32_t src_stride = program.streams[stream_index].stride;
    const uint32_t vertex_count = (src_size + src_stride - 1) / src_stride;

    std::vector<uint8_t> dst(static_cast<size_t>(vertex_count) * stride, 0);
    for (size_t i = 0; i < program.attributes.size(); i++) {
        const SceGxmVertexAttribute &attribute = program.attributes[i];
        if (attribute.streamIndex != stream_index || !vertex_program->attribute_infos.contains(attribute.regIndex))
            continue;
        const uint32_t size = attribute_fetch_size(attribute, vertex_program->attribute_infos.at(attribute.regIndex));
        for (uint32_t v = 0; v < vertex_count; v++) {
            const uint32_t src_offset = v * src_stride + attribute.offset;
            if (src_offset >= src_size)
                break;
            memcpy(&dst[static_cast<size_t>(v) * stride + offsets[i]], src + src_offset, std::min(size, src_size - src_offset));
        }
    }
    return dst;
}

// Same attribute layout as the Vulkan renderer (see PipelineCache::get_vertex_input_state).
// The key gets everything that makes the descriptor different.
MTLVertexDescriptor *build_vertex_descriptor(const SceGxmVertexProgram &vertex_program, std::string &key) {
    const VertexProgram *vertex_data = vertex_program.renderer_data.get();
    MTLVertexDescriptor *descriptor = [MTLVertexDescriptor vertexDescriptor];

    uint32_t used_streams = 0;
    uint32_t repacked_streams = 0;
    std::array<std::vector<uint32_t>, SCE_GXM_MAX_VERTEX_STREAMS> repacked_offsets;
    std::array<uint32_t, SCE_GXM_MAX_VERTEX_STREAMS> repacked_strides{};
    for (uint32_t stream_index = 0; stream_index < vertex_program.streams.size() && stream_index < SCE_GXM_MAX_VERTEX_STREAMS; stream_index++) {
        if (vulkan::get_repacked_stream_layout(vertex_program, stream_index, repacked_offsets[stream_index], repacked_strides[stream_index]))
            repacked_streams |= (1 << stream_index);
    }

    for (const SceGxmVertexAttribute &attribute : vertex_program.attributes) {
        if (!vertex_data->attribute_infos.contains(attribute.regIndex))
            continue;

        used_streams |= (1 << attribute.streamIndex);

        SceGxmAttributeFormat attribute_format = attribute.format;
        const shader::usse::AttributeInformation &info = vertex_data->attribute_infos.at(attribute.regIndex);

        uint8_t component_count = attribute.componentCount;
        // these 2 values are only used when a matrix is used as a vertex attribute
        uint32_t array_size = 1;
        uint32_t array_element_size = 0;
        bool is_integer = info.is_integer;
        bool is_signed = info.is_signed;
        if (info.regformat) {
            // use the data from the shader itself
            component_count = info.component_count;
            switch (info.gxm_type) {
            case SCE_GXM_PARAMETER_TYPE_U8:
            case SCE_GXM_PARAMETER_TYPE_S8:
            case SCE_GXM_PARAMETER_TYPE_C10:
                attribute_format = SCE_GXM_ATTRIBUTE_FORMAT_U8;
                break;
            case SCE_GXM_PARAMETER_TYPE_U16:
            case SCE_GXM_PARAMETER_TYPE_S16:
            case SCE_GXM_PARAMETER_TYPE_F16:
                attribute_format = SCE_GXM_ATTRIBUTE_FORMAT_U16;
                break;
            default:
                // U32 format
                attribute_format = SCE_GXM_ATTRIBUTE_FORMAT_UNTYPED;
                break;
            }

            if (info.gxm_type == SCE_GXM_PARAMETER_TYPE_C10)
                // this is 10-bit and not 8-bit
                component_count = (component_count * 10 + 7) / 8;

            if (component_count > 4) {
                // a matrix is used as an attribute, pack everything into an array of vec4
                array_size = (component_count + 3) / 4;
                array_element_size = 4 * gxm::attribute_format_size(attribute_format);
                component_count = 4;
            }

            // regformat attributes are int32
            is_integer = true;
            is_signed = false;
        }

        const MTLVertexFormat format = to_mtl_vertex_format(attribute_format, component_count, is_integer, is_signed);

        uint32_t offset = attribute.offset;
        if (repacked_streams & (1 << attribute.streamIndex))
            offset = repacked_offsets[attribute.streamIndex][&attribute - vertex_program.attributes.data()];
        for (uint32_t i = 0; i < array_size; i++) {
            const uint32_t location = info.location + i;
            MTLVertexAttributeDescriptor *attr = descriptor.attributes[location];
            attr.format = format;
            attr.offset = offset + i * array_element_size;
            attr.bufferIndex = VERTEX_STREAM_BUFFER_BASE + attribute.streamIndex;
            append(key, location);
            append(key, static_cast<uint32_t>(format));
            append(key, static_cast<uint32_t>(attr.offset));
            append(key, static_cast<uint32_t>(attr.bufferIndex));
        }
    }

    for (uint32_t stream_index = 0; stream_index < SCE_GXM_MAX_VERTEX_STREAMS; stream_index++) {
        if (!(used_streams & (1 << stream_index)))
            continue;

        const SceGxmVertexStream &stream = vertex_program.streams[stream_index];
        const bool is_instanced = gxm::is_stream_instancing(static_cast<SceGxmIndexSource>(stream.indexSource));

        // Metal only allows multiples of 4. The streams that are read were repacked to such a layout
        uint32_t stride = align(static_cast<uint32_t>(stream.stride), 4);
        if (repacked_streams & (1 << stream_index))
            stride = repacked_strides[stream_index];

        MTLVertexBufferLayoutDescriptor *layout = descriptor.layouts[VERTEX_STREAM_BUFFER_BASE + stream_index];
        layout.stride = stride;
        if (stride == 0) {
            // every vertex reads the first element
            layout.stepFunction = MTLVertexStepFunctionConstant;
            layout.stepRate = 0;
        } else if (is_instanced) {
            layout.stepFunction = MTLVertexStepFunctionPerInstance;
            layout.stepRate = 1;
        } else {
            layout.stepFunction = MTLVertexStepFunctionPerVertex;
            layout.stepRate = 1;
        }
        append(key, stream_index);
        append(key, stride);
        append(key, static_cast<uint32_t>(layout.stepFunction));
    }

    return descriptor;
}

MTLColorWriteMask to_mtl_color_mask(uint8_t gxm_mask) {
    MTLColorWriteMask mask = MTLColorWriteMaskNone;
    if (gxm_mask & SCE_GXM_COLOR_MASK_R)
        mask |= MTLColorWriteMaskRed;
    if (gxm_mask & SCE_GXM_COLOR_MASK_G)
        mask |= MTLColorWriteMaskGreen;
    if (gxm_mask & SCE_GXM_COLOR_MASK_B)
        mask |= MTLColorWriteMaskBlue;
    if (gxm_mask & SCE_GXM_COLOR_MASK_A)
        mask |= MTLColorWriteMaskAlpha;
    return mask;
}

bool is_fragment_disabled(const GxmRecordState &record, const SceGxmProgram &fragment_program) {
    return record.front_side_fragment_program_mode == SCE_GXM_FRAGMENT_PROGRAM_DISABLED || fragment_program.has_no_effect();
}

// ---------------------------------------------------------------------------------------------------------------------
// Pipelines
// ---------------------------------------------------------------------------------------------------------------------

id<MTLRenderPipelineState> retrieve_pipeline(MetalContext &context, SceGxmPrimitiveType type, MemState &mem) {
    MetalImpl &impl = *context.state.impl;
    ContextImpl &ci = *context.impl;
    GxmRecordState &record = context.record;

    const SceGxmVertexProgram &vertex_gxm = *record.vertex_program.get(mem);
    const SceGxmFragmentProgram &fragment_gxm = *record.fragment_program.get(mem);
    const VertexProgram &vertex_program = *vertex_gxm.renderer_data;
    const MetalFragmentProgram &fragment_program = static_cast<const MetalFragmentProgram &>(*fragment_gxm.renderer_data);
    const SceGxmProgram &fragment_gxp = *fragment_gxm.program.get(mem);

    const bool fragment_disabled = is_fragment_disabled(record, fragment_gxp);
    const bool frag_has_no_output = static_cast<bool>(fragment_gxp.program_flags & SCE_GXM_PROGRAM_FLAG_OUTPUT_UNDEFINED);
    // The write mask must be empty as the lack of a fragment shader results in undefined values
    // (or nothing can observe the color, in which case the fragment shader can be skipped)
    const bool write_color = !(fragment_disabled || frag_has_no_output || record.skip_color_output);
    const bool gamma = record.is_gamma_corrected;
    const MTLPixelFormat depth_format = ci.depth ? MTLPixelFormatDepth32Float_Stencil8 : MTLPixelFormatInvalid;

    // the shader hints, see PipelineCache::retrieve_pipeline
    context.shader_hints.color_format = record.color_surface.colorFormat;
    context.shader_hints.attributes = &vertex_gxm.attributes;

    std::string key;
    key.reserve(256);
    append(key, vertex_program.hash);
    append(key, fragment_disabled ? Sha256Hash{} : fragment_program.hash);
    append(key, ci.flip_y);
    append(key, gamma);
    append(key, write_color);
    append(key, static_cast<uint32_t>(ci.color_format));
    append(key, static_cast<uint32_t>(depth_format));
    append(key, static_cast<uint32_t>(to_mtl_topology_class(type)));
    if (write_color) {
        append(key, fragment_program.blend_enabled);
        append(key, fragment_program.color_mask);
        append(key, fragment_program.color_func);
        append(key, fragment_program.alpha_func);
        append(key, fragment_program.color_src);
        append(key, fragment_program.color_dst);
        append(key, fragment_program.alpha_src);
        append(key, fragment_program.alpha_dst);
    }

    // the vertex descriptor goes in the key too, it is computed before the shaders are retrieved in case symbols are stripped
    MTLVertexDescriptor *vertex_descriptor = build_vertex_descriptor(vertex_gxm, key);

    const auto cached = impl.pipelines.find(key);
    if (cached != impl.pipelines.end())
        return cached->second;

    id<MTLFunction> vertex_function = retrieve_vertex_function(impl, *vertex_gxm.program.get(mem), vertex_program.hash, context.shader_hints, ci.flip_y);
    if (!vertex_function)
        return nil;

    id<MTLFunction> fragment_function = nil;
    if (!fragment_disabled) {
        fragment_function = retrieve_fragment_function(impl, fragment_gxp, fragment_program.hash, context.shader_hints, false, gamma);
        if (!fragment_function)
            return nil;
    }

    MTLRenderPipelineDescriptor *descriptor = [[MTLRenderPipelineDescriptor alloc] init];
    descriptor.vertexFunction = vertex_function;
    descriptor.fragmentFunction = fragment_function;
    descriptor.vertexDescriptor = vertex_descriptor;
    descriptor.inputPrimitiveTopology = to_mtl_topology_class(type);
    descriptor.rasterSampleCount = 1;
    descriptor.depthAttachmentPixelFormat = depth_format;
    descriptor.stencilAttachmentPixelFormat = depth_format;

    MTLRenderPipelineColorAttachmentDescriptor *color = descriptor.colorAttachments[0];
    color.pixelFormat = ci.color_format;
    if (write_color) {
        color.writeMask = to_mtl_color_mask(fragment_program.color_mask);
        color.blendingEnabled = fragment_program.blend_enabled;
        if (fragment_program.blend_enabled) {
            color.sourceRGBBlendFactor = to_mtl_blend_factor(fragment_program.color_src);
            color.destinationRGBBlendFactor = to_mtl_blend_factor(fragment_program.color_dst);
            color.rgbBlendOperation = to_mtl_blend_op(fragment_program.color_func);
            color.sourceAlphaBlendFactor = to_mtl_blend_factor(fragment_program.alpha_src);
            color.destinationAlphaBlendFactor = to_mtl_blend_factor(fragment_program.alpha_dst);
            color.alphaBlendOperation = to_mtl_blend_op(fragment_program.alpha_func);
        }
    } else {
        color.writeMask = MTLColorWriteMaskNone;
        color.blendingEnabled = NO;
    }

    NSError *error = nil;
    id<MTLRenderPipelineState> pipeline = [impl.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
    if (!pipeline) {
        LOG_CRITICAL("Failed to create the Metal pipeline: {}", error ? error.localizedDescription.UTF8String : "unknown error");
        // remember it, the same failure should not be paid for every draw
    } else {
        impl.owner.shaders_count_compiled++;
    }
    impl.pipelines[key] = pipeline;
    return pipeline;
}

MTLStencilDescriptor *make_stencil(const GxmStencilStateOp &op, const GxmStencilStateValues &values) {
    MTLStencilDescriptor *stencil = [[MTLStencilDescriptor alloc] init];
    stencil.stencilCompareFunction = to_mtl_stencil_func(op.func);
    stencil.stencilFailureOperation = to_mtl_stencil_op(op.stencil_fail);
    stencil.depthFailureOperation = to_mtl_stencil_op(op.depth_fail);
    stencil.depthStencilPassOperation = to_mtl_stencil_op(op.depth_pass);
    stencil.readMask = values.compare_mask;
    stencil.writeMask = values.write_mask;
    return stencil;
}

// depth and stencil tests are always enabled on the ps vita as there is almost no cost in doing so on a tiled renderer
id<MTLDepthStencilState> retrieve_depth_stencil(MetalContext &context) {
    MetalImpl &impl = *context.state.impl;
    const GxmRecordState &record = context.record;
    const bool two_sided = (record.two_sided == SCE_GXM_TWO_SIDED_ENABLED);

    const GxmStencilStateOp &front_op = record.front_stencil_state_op;
    const GxmStencilStateValues &front_values = record.front_stencil_state_values;
    const GxmStencilStateOp &back_op = two_sided ? record.back_stencil_state_op : record.front_stencil_state_op;
    const GxmStencilStateValues &back_values = two_sided ? record.back_stencil_state_values : record.front_stencil_state_values;

    std::string key;
    append(key, record.front_depth_func);
    append(key, record.front_depth_write_mode);
    for (const auto *op : { &front_op, &back_op })
        append(key, *op);
    append(key, front_values.compare_mask);
    append(key, front_values.write_mask);
    append(key, back_values.compare_mask);
    append(key, back_values.write_mask);

    const auto cached = impl.depth_stencil_states.find(key);
    if (cached != impl.depth_stencil_states.end())
        return cached->second;

    MTLDepthStencilDescriptor *descriptor = [[MTLDepthStencilDescriptor alloc] init];
    descriptor.depthCompareFunction = to_mtl_depth_func(record.front_depth_func);
    descriptor.depthWriteEnabled = (record.front_depth_write_mode == SCE_GXM_DEPTH_WRITE_ENABLED);
    descriptor.frontFaceStencil = make_stencil(front_op, front_values);
    descriptor.backFaceStencil = make_stencil(back_op, back_values);

    id<MTLDepthStencilState> state = [impl.device newDepthStencilStateWithDescriptor:descriptor];
    impl.depth_stencil_states[key] = state;
    return state;
}

// ---------------------------------------------------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------------------------------------------------

void discard_streams(GxmRecordState &record) {
    for (auto &stream : record.vertex_streams) {
        stream.data = nullptr;
        stream.size = 0;
    }
}

} // namespace

void draw(MetalContext &context, SceGxmPrimitiveType type, SceGxmIndexFormat format,
    Ptr<void> indices, size_t count, uint32_t instance_count, MemState &mem, const Config &, int32_t base_vertex) {
    MetalImpl &impl = *context.state.impl;
    ContextImpl &ci = *context.impl;
    GxmRecordState &record = context.record;

    const SceGxmFragmentProgram &fragment_gxm = *record.fragment_program.get(mem);
    const SceGxmVertexProgram &vertex_gxm = *record.vertex_program.get(mem);
    const SceGxmProgram &fragment_gxp = *fragment_gxm.program.get(mem);

    // The mask bit is not emulated: the draws that only update it are dropped
    if (fragment_gxm.is_maskupdate || count == 0 || instance_count == 0 || !ci.scene_open) {
        discard_streams(record);
        return;
    }

    if (!ci.encoder && !begin_encoder(context)) {
        discard_streams(record);
        return;
    }
    id<MTLRenderCommandEncoder> encoder = ci.encoder;

    if (ci.scissor_empty) {
        discard_streams(record);
        return;
    }

    // a draw whose color nothing observes and which leaves depth, stencil and guest memory untouched has no effect
    if (record.skip_color_output && !may_write_depth_stencil(record) && !may_store_to_memory(record, mem)) {
        discard_streams(record);
        return;
    }

    const bool fragment_disabled = is_fragment_disabled(record, fragment_gxp);

    // the depth is not clamped to [0, 1] when the guest writes window space depth to a float depth buffer
    const bool unclamped_depth = record.viewport_flat && gxm::is_float_depth_format(record.depth_stencil_surface.get_format());
    record.unclamped_depth = unclamped_depth;
    if (ci.new_encoder || ci.clip_mode_unclamped != unclamped_depth) {
        [encoder setDepthClipMode:unclamped_depth ? MTLDepthClipModeClamp : MTLDepthClipModeClip];
        ci.clip_mode_unclamped = unclamped_depth;
    }

    // Metal has no triangle fans: they are expanded to lists
    const uint8_t *indices_ptr = indices.cast<uint8_t>().get(mem);
    const size_t index_size = (format == SCE_GXM_INDEX_FORMAT_U16) ? 2 : 4;
    std::vector<uint16_t> fan_u16;
    std::vector<uint32_t> fan_u32;
    if (type == SCE_GXM_PRIMITIVE_TRIANGLE_FAN && count >= 3) {
        if (format == SCE_GXM_INDEX_FORMAT_U16) {
            fan_u16 = vulkan::triangle_fan_to_list(reinterpret_cast<const uint16_t *>(indices_ptr), count);
            indices_ptr = reinterpret_cast<const uint8_t *>(fan_u16.data());
            count = fan_u16.size();
        } else {
            fan_u32 = vulkan::triangle_fan_to_list(reinterpret_cast<const uint32_t *>(indices_ptr), count);
            indices_ptr = reinterpret_cast<const uint8_t *>(fan_u32.data());
            count = fan_u32.size();
        }
        type = SCE_GXM_PRIMITIVE_TRIANGLES;
    }

    // pipeline
    bool pipeline_changed = false;
    if (ci.refresh_pipeline || type != ci.last_primitive || !ci.pipeline) {
        ci.refresh_pipeline = false;
        ci.last_primitive = type;
        id<MTLRenderPipelineState> pipeline = retrieve_pipeline(context, type, mem);
        if (!pipeline) {
            discard_streams(record);
            return;
        }
        if (pipeline != ci.pipeline) {
            ci.pipeline = pipeline;
            [encoder setRenderPipelineState:pipeline];
        }
        pipeline_changed = true;
    }

    if (ci.refresh_raster || ci.new_encoder) {
        ci.refresh_raster = false;
        [encoder setCullMode:to_mtl_cull_mode(record.cull_mode)];
        [encoder setTriangleFillMode:record.front_polygon_mode == SCE_GXM_POLYGON_MODE_LINE ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
    }

    if (ci.refresh_depth_stencil || ci.new_encoder) {
        ci.refresh_depth_stencil = false;
        ci.depth_stencil = retrieve_depth_stencil(context);
        [encoder setDepthStencilState:ci.depth_stencil];
    }

    if (ci.stencil_ref_dirty || ci.new_encoder) {
        ci.stencil_ref_dirty = false;
        const bool two_sided = (record.two_sided == SCE_GXM_TWO_SIDED_ENABLED);
        const uint32_t front = record.front_stencil_state_values.ref;
        const uint32_t back = two_sided ? record.back_stencil_state_values.ref : front;
        [encoder setStencilFrontReferenceValue:front backReferenceValue:back];
    }

    if (ci.depth_bias_dirty || ci.new_encoder) {
        ci.depth_bias_dirty = false;
        [encoder setDepthBias:static_cast<float>(record.depth_bias_unit) slopeScale:static_cast<float>(record.depth_bias_slope) clamp:0.0f];
    }

    // shader info blocks
    VertexProgram &vertex_program = *vertex_gxm.renderer_data;
    FragmentProgram &fragment_program = *fragment_gxm.renderer_data;

    shader::RenderVertUniformBlock &vert_block = context.curr_vert_ublock.base_block;
    vert_block.viewport_flip = record.viewport_flip;
    vert_block.viewport_flag = record.viewport_flat ? 0.0f : 1.0f;
    vert_block.z_offset = record.z_offset;
    vert_block.z_scale = record.z_scale;
    vert_block.unclamped_depth = record.unclamped_depth ? 1.0f : 0.0f;
    vert_block.screen_width = context.current_render_target ? static_cast<MetalRenderTarget *>(context.current_render_target)->width / context.state.res_multiplier : 0.0f;
    vert_block.screen_height = context.current_render_target ? static_cast<MetalRenderTarget *>(context.current_render_target)->height / context.state.res_multiplier : 0.0f;

    if (ci.info_blocks_stale || !ci.vertex_info.buffer || memcmp(&ci.prev_vert_block, &vert_block, sizeof(vert_block)) != 0) {
        context.curr_vert_ublock.copy_to(ci.info_temp.data());
        ci.vertex_info = ci.arena.allocate(impl, context.curr_vert_ublock.get_size());
        memcpy(ci.vertex_info.ptr, ci.info_temp.data(), context.curr_vert_ublock.get_size());
        ci.prev_vert_block = vert_block;
        [encoder setVertexBuffer:ci.vertex_info.buffer offset:ci.vertex_info.offset atIndex:INFO_BUFFER_INDEX];
    }

    shader::RenderFragUniformBlock &frag_block = context.curr_frag_ublock.base_block;
    frag_block.writing_mask = record.writing_mask;
    frag_block.res_multiplier = context.state.res_multiplier;
    frag_block.surface_lod = std::log2(context.state.res_multiplier);
    const bool has_msaa = context.current_render_target->multisample_mode;
    const bool has_downscale = record.color_surface.downscale;
    if (has_msaa && !has_downscale)
        frag_block.res_multiplier *= 2;
    else if (!has_msaa && has_downscale)
        frag_block.res_multiplier /= 2;

    if (!fragment_disabled && (ci.info_blocks_stale || !ci.fragment_info.buffer || memcmp(&ci.prev_frag_block, &frag_block, sizeof(frag_block)) != 0)) {
        context.curr_frag_ublock.copy_to(ci.info_temp.data());
        ci.fragment_info = ci.arena.allocate(impl, context.curr_frag_ublock.get_size());
        memcpy(ci.fragment_info.ptr, ci.info_temp.data(), context.curr_frag_ublock.get_size());
        ci.prev_frag_block = frag_block;
        [encoder setFragmentBuffer:ci.fragment_info.buffer offset:ci.fragment_info.offset atIndex:INFO_BUFFER_INDEX];
    }
    ci.info_blocks_stale = false;

    // the gxm uniform buffers
    if (ci.vertex_storage_dirty || pipeline_changed) {
        const size_t size = std::max<size_t>(ci.vertex_storage.size(), vertex_program.max_total_uniform_buffer_storage * 4);
        ci.vertex_uniforms = ci.arena.allocate(impl, size);
        memset(ci.vertex_uniforms.ptr, 0, size);
        memcpy(ci.vertex_uniforms.ptr, ci.vertex_storage.data(), ci.vertex_storage.size());
        ci.vertex_storage_dirty = false;
        [encoder setVertexBuffer:ci.vertex_uniforms.buffer offset:ci.vertex_uniforms.offset atIndex:UNIFORM_BUFFER_INDEX];
    }
    if (!fragment_disabled && (ci.fragment_storage_dirty || pipeline_changed)) {
        const size_t size = std::max<size_t>(ci.fragment_storage.size(), fragment_program.max_total_uniform_buffer_storage * 4);
        ci.fragment_uniforms = ci.arena.allocate(impl, size);
        memset(ci.fragment_uniforms.ptr, 0, size);
        memcpy(ci.fragment_uniforms.ptr, ci.fragment_storage.data(), ci.fragment_storage.size());
        ci.fragment_storage_dirty = false;
        [encoder setFragmentBuffer:ci.fragment_uniforms.buffer offset:ci.fragment_uniforms.offset atIndex:UNIFORM_BUFFER_INDEX];
    }

    // textures
    if (ci.textures_dirty || pipeline_changed) {
        ci.textures_dirty = false;
        for (uint32_t i = 0; i < vertex_program.texture_count && i < SCE_GXM_MAX_TEXTURE_UNITS; i++) {
            [encoder setVertexTexture:ci.vertex_textures[i] ?: impl.default_texture atIndex:i];
            [encoder setVertexSamplerState:ci.vertex_samplers[i] ?: impl.default_sampler atIndex:i];
        }
        if (!fragment_disabled) {
            for (uint32_t i = 0; i < fragment_program.texture_count && i < SCE_GXM_MAX_TEXTURE_UNITS; i++) {
                [encoder setFragmentTexture:ci.fragment_textures[i] ?: impl.default_texture atIndex:i];
                [encoder setFragmentSamplerState:ci.fragment_samplers[i] ?: impl.default_sampler atIndex:i];
            }
        }
    }

    // indices. They are rebased on the smallest one, so the vertex streams are copied from that vertex instead of
    // vertex 0. The shader reads the original index when it uses the INDEX semantic, so the indices are left as they are then.
    const bool index_used = vertex_gxm.program.get(mem)->program_flags & SCE_GXM_PROGRAM_FLAG_INDEX_USED;
    uint32_t min_index = 0;
    if (instance_count == 1 && !index_used) {
        min_index = UINT32_MAX;
        if (format == SCE_GXM_INDEX_FORMAT_U16) {
            const uint16_t *data = reinterpret_cast<const uint16_t *>(indices_ptr);
            for (size_t i = 0; i < count; i++)
                min_index = std::min<uint32_t>(min_index, data[i]);
        } else {
            const uint32_t *data = reinterpret_cast<const uint32_t *>(indices_ptr);
            for (size_t i = 0; i < count; i++)
                min_index = std::min<uint32_t>(min_index, data[i]);
        }
    }

    const ArenaAlloc index_buffer = ci.arena.allocate(impl, index_size * count, 16);
    if (min_index == 0) {
        memcpy(index_buffer.ptr, indices_ptr, index_size * count);
    } else if (format == SCE_GXM_INDEX_FORMAT_U16) {
        const uint16_t *data = reinterpret_cast<const uint16_t *>(indices_ptr);
        uint16_t *out = reinterpret_cast<uint16_t *>(index_buffer.ptr);
        for (size_t i = 0; i < count; i++)
            out[i] = static_cast<uint16_t>(data[i] - min_index);
    } else {
        const uint32_t *data = reinterpret_cast<const uint32_t *>(indices_ptr);
        uint32_t *out = reinterpret_cast<uint32_t *>(index_buffer.ptr);
        for (size_t i = 0; i < count; i++)
            out[i] = data[i] - min_index;
    }

    // vertex streams
    uint32_t used_streams = 0;
    int max_stream_idx = -1;
    for (const SceGxmVertexAttribute &attribute : vertex_gxm.attributes) {
        if (!vertex_program.attribute_infos.contains(attribute.regIndex))
            continue;
        used_streams |= 1u << attribute.streamIndex;
        max_stream_idx = std::max<int>(max_stream_idx, attribute.streamIndex);
    }

    for (int i = 0; i <= max_stream_idx; i++) {
        if (!(used_streams & (1u << i)))
            continue;

        id<MTLBuffer> buffer = impl.zero_buffer;
        size_t offset = 0;

        const GXMStreamInfo &info = record.vertex_streams[i];
        if (info.data && info.size) {
            const uint8_t *stream = info.data.get(mem);
            uint32_t stream_size = static_cast<uint32_t>(info.size);
            if (min_index != 0 && !gxm::is_stream_instancing(static_cast<SceGxmIndexSource>(vertex_gxm.streams[i].indexSource))) {
                const uint32_t skip = static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(min_index) * vertex_gxm.streams[i].stride, stream_size));
                stream += skip;
                stream_size -= skip;
            }

            // attributes that are not aligned for the GPU are moved to an aligned layout
            std::vector<uint8_t> repacked;
            std::vector<uint32_t> repacked_offsets;
            uint32_t repacked_stride;
            if (vulkan::get_repacked_stream_layout(vertex_gxm, i, repacked_offsets, repacked_stride)) {
                repacked = repack_stream(vertex_gxm, i, stream, stream_size, repacked_offsets, repacked_stride);
                stream = repacked.data();
                stream_size = static_cast<uint32_t>(repacked.size());
            }

            if (stream_size) {
                const ArenaAlloc upload = ci.arena.allocate(impl, stream_size, 16);
                memcpy(upload.ptr, stream, stream_size);
                buffer = upload.buffer;
                offset = upload.offset;
            }
        }
        [encoder setVertexBuffer:buffer offset:offset atIndex:VERTEX_STREAM_BUFFER_BASE + i];
    }
    discard_streams(record);

    [encoder drawIndexedPrimitives:to_mtl_primitive(type)
                        indexCount:count
                         indexType:format == SCE_GXM_INDEX_FORMAT_U16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32
                       indexBuffer:index_buffer.buffer
                 indexBufferOffset:index_buffer.offset
                     instanceCount:instance_count
                        baseVertex:base_vertex
                      baseInstance:0];

    ci.new_encoder = false;
}

} // namespace renderer::metal
