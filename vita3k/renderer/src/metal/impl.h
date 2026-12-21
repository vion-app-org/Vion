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

#pragma once

// Private to the Metal renderer. Objective-C++ only (compiled with ARC).

#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>
#import <QuartzCore/CAMetalLayer.h>
#include <dispatch/dispatch.h>

#include <renderer/metal/state.h>
#include <renderer/texture_cache.h>
#include <util/hash.h>

#include <array>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace renderer::metal {

// Metal argument table layout shared by the shaders (see the resource bindings given to SPIRV-Cross in shader.mm)
inline constexpr uint32_t INFO_BUFFER_INDEX = 0; // RenderVertUniformBlock / RenderFragUniformBlock
inline constexpr uint32_t UNIFORM_BUFFER_INDEX = 1; // the packed gxm uniform buffers
inline constexpr uint32_t VERTEX_STREAM_BUFFER_BASE = 16; // vertex stream i is bound at VERTEX_STREAM_BUFFER_BASE + i
inline constexpr uint32_t ATTACHMENT_TEXTURE_BASE = 16; // fragment textures of descriptor set 1 (color attachment, mask)

inline constexpr size_t ARENA_CHUNK_SIZE = 8 * 1024 * 1024;
inline constexpr dispatch_time_t NO_TIMEOUT = DISPATCH_TIME_FOREVER;
// command buffers in flight before the render thread waits for the GPU
inline constexpr long MAX_COMMAND_BUFFERS_IN_FLIGHT = 6;

struct ArenaChunk {
    id<MTLBuffer> buffer = nil;
    size_t size = 0;
};

struct ArenaAlloc {
    id<MTLBuffer> buffer = nil;
    size_t offset = 0;
    uint8_t *ptr = nullptr;
};

// Linear allocator for the data a scene uploads (vertices, indices, uniforms). The chunks go back to the pool
// of the renderer once the GPU is done with the command buffer that used them.
class BufferArena {
public:
    ArenaAlloc allocate(MetalImpl &impl, size_t size, size_t alignment = 16);
    // gives the chunks used so far away, the arena starts again from nothing
    std::vector<ArenaChunk> release();

private:
    std::vector<ArenaChunk> chunks;
    size_t offset = 0;
};

struct SurfaceEntry {
    id<MTLTexture> texture = nil;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride_in_pixels = 0;
    SceGxmColorBaseFormat base_format = SCE_GXM_COLOR_BASE_FORMAT_U8U8U8U8;
    MTLPixelFormat format = MTLPixelFormatInvalid;
    // false until the first scene rendered in it: it starts cleared, a later scene loads what is there
    bool initialized = false;
    uint64_t last_use = 0;
    // the texture as sampled by a shader, by gxm swizzle
    std::map<uint32_t, id<MTLTexture>> views;
};

struct DepthEntry {
    id<MTLTexture> texture = nil;
    uint32_t width = 0;
    uint32_t height = 0;
    // see resolve_depth_stencil_load
    bool has_stored_data = false;
    uint64_t last_use = 0;
};

struct ShaderEntry {
    // [0]: as translated, [1]: the vertex shader with its y output flipped
    id<MTLLibrary> library[2] = { nil, nil };
    std::string entry_name;
    bool failed = false;
};

struct MetalTexture {
    id<MTLTexture> texture = nil; // the texture as uploaded
    id<MTLTexture> view = nil; // the texture seen with its gxm swizzle, what shaders sample
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t mip_count = 1;
    bool is_cube = false;
    MTLPixelFormat format = MTLPixelFormatInvalid;
};

struct MetalTextureCache : TextureCache {
    explicit MetalTextureCache(MetalImpl &impl);

    MetalImpl &impl;
    std::array<MetalTexture, TextureCacheSize> textures;
    std::vector<id<MTLSamplerState>> samplers;
    MetalTexture *current_texture = nullptr;

    bool init(const bool hashless_texture_cache, const fs::path &texture_folder, const std::string_view game_id);
    void cleanup();

    void select(size_t index, const SceGxmTexture &texture) override;
    void configure_texture(const SceGxmTexture &texture) override;
    void upload_texture_impl(SceGxmTextureBaseFormat base_format, uint32_t width, uint32_t height, uint32_t mip_index, const void *pixels, int face, uint32_t pixels_per_stride) override;
    void configure_sampler(size_t index, const SceGxmTexture &texture, bool no_linear, bool has_mipmaps) override;
    void import_configure_impl(SceGxmTextureBaseFormat base_format, uint32_t width, uint32_t height, bool is_srgb, uint16_t nb_components, uint16_t mipcount, bool swap_rb) override;

    id<MTLSamplerState> retrieved_sampler() const {
        return samplers[last_bound_sampler_index];
    }
};

struct MetalImpl {
    explicit MetalImpl(MetalState &owner);

    MetalState &owner;

    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    MTKView *mtk_view = nil;
    CAMetalLayer *layer = nil;

    bool apple_gpu = false;
    bool unified_memory = true;
    std::string gpu_name;
    int max_texture_size = 8192;

    std::unique_ptr<MetalTextureCache> texture_cache;
    dispatch_semaphore_t command_buffers_in_flight = nullptr;

    // chunks of the buffer arenas that are free to be used again
    std::mutex pool_mutex;
    std::vector<ArenaChunk> free_chunks;
    ArenaChunk acquire_chunk(size_t min_size);
    void recycle_chunks(std::vector<ArenaChunk> &&chunks);

    // translated shaders
    std::mutex shaders_mutex;
    std::map<Sha256Hash, ShaderEntry> vertex_shaders;
    std::map<Sha256Hash, ShaderEntry> fragment_shaders;

    std::unordered_map<std::string, id<MTLRenderPipelineState>> pipelines;
    std::unordered_map<std::string, id<MTLDepthStencilState>> depth_stencil_states;

    // what scenes render in, by guest address
    std::map<Address, SurfaceEntry> color_surfaces;
    // by the address of the depth data, or a key of the render target when the surface has none
    std::map<uint64_t, DepthEntry> depth_surfaces;
    uint64_t use_counter = 0;

    id<MTLTexture> default_texture = nil;
    // read by vertex streams that have no data
    id<MTLBuffer> zero_buffer = nil;
    id<MTLSamplerState> default_sampler = nil;

    // presentation
    id<MTLRenderPipelineState> present_pipeline = nil;
    id<MTLSamplerState> present_nearest = nil;
    id<MTLSamplerState> present_linear = nil;
    id<MTLTexture> frame_texture = nil; // a frame the guest wrote with the CPU
    id<MTLTexture> last_frame = nil; // what was shown last, for screenshots
    uint32_t last_frame_width = 0;
    uint32_t last_frame_height = 0;
    bool linear_filter = true;
    bool vsync = true;

    bool create_device();
    bool create_present_pipeline();

    SurfaceEntry *retrieve_color_surface(const SceGxmColorSurface &surface, float res_multiplier);
    SurfaceEntry *find_color_surface(Address address, uint32_t min_width, uint32_t min_height);
    DepthEntry *retrieve_depth_surface(uint64_t key, uint32_t width, uint32_t height);
    id<MTLTexture> surface_view(SurfaceEntry &surface, const MTLTextureSwizzleChannels &swizzle);
    void trim_surfaces();
};

// shader.mm
// The vertex function of a program, or nil if it could not be translated. `flip_y` selects the variant with
// the y of the position flipped, see the viewport functions in scene.mm.
id<MTLFunction> retrieve_vertex_function(MetalImpl &impl, const SceGxmProgram &program, const Sha256Hash &hash, const shader::Hints &hints, bool flip_y);
// The fragment function of a program. `gamma_correct` is the specialization constant of the shader.
id<MTLFunction> retrieve_fragment_function(MetalImpl &impl, const SceGxmProgram &program, const Sha256Hash &hash, const shader::Hints &hints, bool maskupdate, bool gamma_correct);

} // namespace renderer::metal
