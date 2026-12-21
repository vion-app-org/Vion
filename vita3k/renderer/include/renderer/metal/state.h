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

// Native Metal renderer. Everything in this header is plain C++ so that the shared renderer code can include it:
// the Objective-C objects live behind the *Impl types, which only the .mm files of src/metal can see.

#include <renderer/state.h>
#include <renderer/types.h>
#include <shader/uniform_block.h>

#include <memory>
#include <string_view>

struct Config;
struct SceGxmProgram;
struct SceGxmBlendInfo;
struct SceGxmRenderTargetParams;

namespace renderer::metal {

struct MetalImpl;
struct ContextImpl;
struct TargetImpl;
struct MetalTextureCache;

// Hands the renderer the view it draws in. `view` is a (retained by the caller) MTKView*; a UIView/NSView whose layer is
// a CAMetalLayer, or a CAMetalLayer itself, are accepted too. This is the only thing a host has to provide.
// It must be called before the renderer is created. Passing nullptr clears it again.
void set_view(void *view);
void *get_view();

struct MetalState : renderer::State {
    MetalState();
    ~MetalState() override;

    std::unique_ptr<MetalImpl> impl;

    bool init() override;
    void cleanup() override;
    void late_init(const Config &cfg, const std::string_view game_id, MemState &mem) override;
    TextureCache *get_texture_cache() override;

    void render_frame(DisplayState &display, const GxmState &gxm, MemState &mem) override;
    void swap_window() override;
    std::vector<uint32_t> dump_frame(DisplayState &display, uint32_t &width, uint32_t &height) override;
    uint32_t get_features_mask() override;
    int get_supported_filters() override;
    void set_screen_filter(const std::string_view &filter) override;
    int get_max_anisotropic_filtering() override;
    void set_anisotropic_filtering(int anisotropic_filtering) override;
    int get_max_2d_texture_width() override;
    std::string_view get_gpu_name() override;
    void precompile_shader(const ShadersHash &hash, const Config &cfg) override;
    void preclose_action() override;
};

struct MetalRenderTarget : renderer::RenderTarget {
    ~MetalRenderTarget() override;

    uint32_t width = 0;
    uint32_t height = 0;
    std::unique_ptr<TargetImpl> impl;
};

struct MetalContext : renderer::Context {
    explicit MetalContext(MetalState &state);
    ~MetalContext() override;

    MetalState &state;
    std::unique_ptr<ContextImpl> impl;

    // uniform block of the shader info, same layout as the Vulkan one (see shader/uniform_block.h)
    shader::RenderVertUniformBlockExtended curr_vert_ublock;
    shader::RenderFragUniformBlockExtended curr_frag_ublock;
};

struct MetalFragmentProgram : renderer::FragmentProgram {
    // programs using native color can't use traditional blending
    bool blend_enabled = false;
    uint8_t color_mask = 0xF;
    uint8_t color_func = 0, alpha_func = 0;
    uint8_t color_src = 0, color_dst = 0, alpha_src = 0, alpha_dst = 0;
};

struct MetalVertexProgram : renderer::VertexProgram {
};

// creation.cpp
bool create(std::unique_ptr<renderer::State> &state, const Config &config);
bool create(MetalState &state, std::unique_ptr<Context> &context);
bool create(MetalState &state, std::unique_ptr<RenderTarget> &rt, const SceGxmRenderTargetParams &params, const FeatureState &features);
void destroy(MetalState &state, std::unique_ptr<RenderTarget> &rt);
bool create(std::unique_ptr<VertexProgram> &vp, MetalState &state, const SceGxmProgram &program);
bool create(std::unique_ptr<FragmentProgram> &fp, MetalState &state, const SceGxmProgram &program, const SceGxmBlendInfo *blend);

// scene.mm
void set_context(MetalContext &context, MemState &mem, MetalRenderTarget *rt, const FeatureState &features);
// the scene is over: the work is submitted and the notifications are signaled once the GPU is done with it
void end_scene(MetalContext &context);
void refresh_pipeline(MetalContext &context);
void sync_clipping(MetalContext &context);
void sync_viewport_real(MetalContext &context, float xOffset, float yOffset, float zOffset, float xScale, float yScale, float zScale);
void sync_viewport_flat(MetalContext &context);
void sync_depth_bias(MetalContext &context);
void sync_stencil_func(MetalContext &context, bool is_back);
void sync_point_line_width(MetalContext &context, bool is_front);
void sync_texture(MetalContext &context, MemState &mem, size_t index, SceGxmTexture texture, const Config &config);
void set_uniform_buffer(MetalContext &context, MemState &mem, const ShaderProgram *program, bool vertex_shader, int block_num, int size, Ptr<uint8_t> data);
void sync_visibility_buffer(MetalContext &context, Ptr<uint32_t> buffer, uint32_t stride);
void sync_visibility_index(MetalContext &context, bool enable, uint32_t index, bool is_increment);
void draw(MetalContext &context, SceGxmPrimitiveType type, SceGxmIndexFormat format, Ptr<void> indices, size_t count, uint32_t instance_count, MemState &mem, const Config &config, int32_t base_vertex);

} // namespace renderer::metal
