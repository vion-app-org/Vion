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

// Used where the Metal renderer is not built (VITA3K_RENDERER_METAL=OFF, or a platform without Metal).
// The shared renderer code dispatches to these without any #ifdef, creating the renderer fails with a clear error.

#include <renderer/metal/state.h>

#include <util/log.h>

namespace renderer::metal {

namespace {
void *g_view = nullptr;
}

struct MetalImpl {
};
struct ContextImpl {
};
struct TargetImpl {
};

void set_view(void *view) {
    g_view = view;
}

void *get_view() {
    return g_view;
}

MetalState::MetalState()
    : impl(std::make_unique<MetalImpl>()) {
    current_backend = Backend::Metal;
}

MetalState::~MetalState() = default;

bool MetalState::init() {
    return false;
}

void MetalState::cleanup() {}
void MetalState::late_init(const Config &, const std::string_view, MemState &) {}

TextureCache *MetalState::get_texture_cache() {
    return nullptr;
}

void MetalState::render_frame(DisplayState &, const GxmState &, MemState &) {}
void MetalState::swap_window() {}

std::vector<uint32_t> MetalState::dump_frame(DisplayState &, uint32_t &width, uint32_t &height) {
    width = 0;
    height = 0;
    return {};
}

uint32_t MetalState::get_features_mask() {
    return 0;
}

int MetalState::get_supported_filters() {
    return 0;
}

void MetalState::set_screen_filter(const std::string_view &) {}

int MetalState::get_max_anisotropic_filtering() {
    return 1;
}

void MetalState::set_anisotropic_filtering(int) {}

int MetalState::get_max_2d_texture_width() {
    return 0;
}

std::string_view MetalState::get_gpu_name() {
    return {};
}

void MetalState::precompile_shader(const ShadersHash &, const Config &) {}
void MetalState::preclose_action() {}

MetalRenderTarget::~MetalRenderTarget() = default;

MetalContext::MetalContext(MetalState &state)
    : state(state) {}

MetalContext::~MetalContext() = default;

bool create(std::unique_ptr<renderer::State> &, const Config &) {
    LOG_ERROR("This build has no Metal renderer, configure with -DVITA3K_RENDERER_METAL=ON on an Apple platform");
    return false;
}

bool create(MetalState &, std::unique_ptr<Context> &) {
    return false;
}

bool create(MetalState &, std::unique_ptr<RenderTarget> &, const SceGxmRenderTargetParams &, const FeatureState &) {
    return false;
}

void destroy(MetalState &, std::unique_ptr<RenderTarget> &) {}

bool create(std::unique_ptr<VertexProgram> &, MetalState &, const SceGxmProgram &) {
    return false;
}

bool create(std::unique_ptr<FragmentProgram> &, MetalState &, const SceGxmProgram &, const SceGxmBlendInfo *) {
    return false;
}

void set_context(MetalContext &, MemState &, MetalRenderTarget *, const FeatureState &) {}
void end_scene(MetalContext &) {}
void refresh_pipeline(MetalContext &) {}
void sync_clipping(MetalContext &) {}
void sync_viewport_real(MetalContext &, float, float, float, float, float, float) {}
void sync_viewport_flat(MetalContext &) {}
void sync_depth_bias(MetalContext &) {}
void sync_stencil_func(MetalContext &, bool) {}
void sync_point_line_width(MetalContext &, bool) {}
void sync_texture(MetalContext &, MemState &, size_t, SceGxmTexture, const Config &) {}
void set_uniform_buffer(MetalContext &, MemState &, const ShaderProgram *, bool, int, int, Ptr<uint8_t>) {}
void sync_visibility_buffer(MetalContext &, Ptr<uint32_t>, uint32_t) {}
void sync_visibility_index(MetalContext &, bool, uint32_t, bool) {}
void draw(MetalContext &, SceGxmPrimitiveType, SceGxmIndexFormat, Ptr<void>, size_t, uint32_t, MemState &, const Config &, int32_t) {}

} // namespace renderer::metal
