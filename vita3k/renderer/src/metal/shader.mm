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

// GXP -> SPIR-V (shared with the Vulkan renderer) -> MSL (SPIRV-Cross) -> MTLLibrary

#include "impl.h"

#include <renderer/shaders.h>
#include <shader/spirv_recompiler.h>

#include <spirv_msl.hpp>

#include <util/log.h>

#include <fmt/format.h>

#include <TargetConditionals.h>

namespace renderer::metal {

namespace {

constexpr uint32_t MAX_TEXTURE_BINDINGS = SCE_GXM_MAX_TEXTURE_UNITS;

// The descriptor sets of the SPIR-V (see shader/src/spirv_recompiler.cpp) become Metal argument table slots:
// set 0: the shader info uniform block (binding 0 vertex, 1 fragment) and the packed uniform buffers (binding 2 vertex, 3 fragment)
// set 1: attachments read by the fragment shader
// set 2: vertex textures, set 3: fragment textures. The binding is the texture unit.
bool translate_to_msl(const std::vector<uint32_t> &spirv, bool is_vertex, bool flip_y, bool framebuffer_fetch, std::string &msl_source, std::string &entry_name) {
    try {
        spirv_cross::CompilerMSL compiler(spirv);

        spirv_cross::CompilerMSL::Options options;
#if TARGET_OS_OSX
        options.platform = spirv_cross::CompilerMSL::Options::macOS;
#else
        options.platform = spirv_cross::CompilerMSL::Options::iOS;
#endif
        // MSL 2.3: macOS 11 / iOS 14, the first with framebuffer fetch on Apple silicon Macs
        options.set_msl_version(2, 3);
        options.argument_buffers = false;
        options.enable_decoration_binding = false;
        options.use_framebuffer_fetch_subpasses = framebuffer_fetch;
        compiler.set_msl_options(options);

        // the vertex shader outputs Vulkan clip space, flip it when the viewport needs it (see sync_viewport_real)
        spirv_cross::CompilerGLSL::Options common_options = compiler.get_common_options();
        common_options.vertex.flip_vert_y = is_vertex && flip_y;
        compiler.set_common_options(common_options);

        const spv::ExecutionModel stage = is_vertex ? spv::ExecutionModelVertex : spv::ExecutionModelFragment;
        const auto bind = [&](uint32_t set, uint32_t binding, uint32_t buffer, uint32_t texture, uint32_t sampler) {
            spirv_cross::MSLResourceBinding resource{};
            resource.stage = stage;
            resource.desc_set = set;
            resource.binding = binding;
            resource.msl_buffer = buffer;
            resource.msl_texture = texture;
            resource.msl_sampler = sampler;
            compiler.add_msl_resource_binding(resource);
        };

        if (is_vertex) {
            bind(0, 0, INFO_BUFFER_INDEX, 0, 0);
            bind(0, 2, UNIFORM_BUFFER_INDEX, 0, 0);
            for (uint32_t i = 0; i < MAX_TEXTURE_BINDINGS; i++)
                bind(2, i, 0, i, i);
        } else {
            bind(0, 1, INFO_BUFFER_INDEX, 0, 0);
            bind(0, 3, UNIFORM_BUFFER_INDEX, 0, 0);
            for (uint32_t i = 0; i < MAX_TEXTURE_BINDINGS; i++)
                bind(3, i, 0, i, i);
            for (uint32_t i = 0; i < 4; i++)
                bind(1, i, 0, ATTACHMENT_TEXTURE_BASE + i, ATTACHMENT_TEXTURE_BASE + i);
        }

        msl_source = compiler.compile();

        const auto entry_points = compiler.get_entry_points_and_stages();
        for (const auto &entry : entry_points) {
            if (entry.execution_model == stage) {
                entry_name = compiler.get_cleansed_entry_point_name(entry.name, entry.execution_model);
                return true;
            }
        }
        LOG_ERROR("The translated shader has no {} entry point", is_vertex ? "vertex" : "fragment");
        return false;
    } catch (const spirv_cross::CompilerError &error) {
        LOG_ERROR("SPIRV-Cross could not translate the shader to MSL: {}", error.what());
        return false;
    }
}

id<MTLLibrary> compile_msl(MetalImpl &impl, const std::string &source) {
    MTLCompileOptions *options = [[MTLCompileOptions alloc] init];
    options.languageVersion = MTLLanguageVersion2_3;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    // gxp shaders rely on IEEE behavior (NaN and infinity handling)
    options.fastMathEnabled = NO;
#pragma clang diagnostic pop

    NSError *error = nil;
    id<MTLLibrary> library = [impl.device newLibraryWithSource:[NSString stringWithUTF8String:source.c_str()] options:options error:&error];
    if (!library) {
        LOG_ERROR("Could not compile the Metal shader: {}", error ? error.localizedDescription.UTF8String : "unknown error");
        return nil;
    }
    if (error)
        LOG_DEBUG("Metal shader warnings: {}", error.localizedDescription.UTF8String);
    return library;
}

std::string shader_version(const MetalImpl &impl) {
    const FeatureState &features = impl.owner.features;
    // everything that changes the SPIR-V is in the name, the cache never has to be invalidated by hand
    const uint32_t mask = impl.owner.get_features_mask();
    return fmt::format("mtl{}f{:x}{}", shader::CURRENT_VERSION, mask, features.direct_fragcolor ? "fb" : "");
}

ShaderEntry &translate_shader(MetalImpl &impl, std::map<Sha256Hash, ShaderEntry> &cache, const SceGxmProgram &program, const Sha256Hash &hash, const shader::Hints &hints, bool is_vertex, bool maskupdate, bool flip_y) {
    ShaderEntry &entry = cache[hash];
    if (entry.failed)
        return entry;

    const int variant = flip_y ? 1 : 0;
    if (entry.library[variant])
        return entry;

    const FeatureState &features = impl.owner.features;
    const std::vector<uint32_t> spirv = load_spirv_shader(program, features, true, hints, maskupdate,
        impl.owner.shaders_path, impl.owner.shaders_log_path, shader_version(impl), true);
    if (spirv.empty()) {
        entry.failed = true;
        return entry;
    }

    std::string source;
    std::string entry_name;
    if (!translate_to_msl(spirv, is_vertex, flip_y, features.direct_fragcolor, source, entry_name)) {
        entry.failed = true;
        return entry;
    }

    entry.library[variant] = compile_msl(impl, source);
    if (!entry.library[variant]) {
        entry.failed = true;
        return entry;
    }
    entry.entry_name = std::move(entry_name);
    return entry;
}

} // namespace

id<MTLFunction> retrieve_vertex_function(MetalImpl &impl, const SceGxmProgram &program, const Sha256Hash &hash, const shader::Hints &hints, bool flip_y) {
    std::lock_guard<std::mutex> lock(impl.shaders_mutex);
    ShaderEntry &entry = translate_shader(impl, impl.vertex_shaders, program, hash, hints, true, false, flip_y);
    if (entry.failed)
        return nil;
    return [entry.library[flip_y ? 1 : 0] newFunctionWithName:[NSString stringWithUTF8String:entry.entry_name.c_str()]];
}

id<MTLFunction> retrieve_fragment_function(MetalImpl &impl, const SceGxmProgram &program, const Sha256Hash &hash, const shader::Hints &hints, bool maskupdate, bool gamma_correct) {
    std::lock_guard<std::mutex> lock(impl.shaders_mutex);
    ShaderEntry &entry = translate_shader(impl, impl.fragment_shaders, program, hash, hints, false, maskupdate, false);
    if (entry.failed)
        return nil;

    NSString *name = [NSString stringWithUTF8String:entry.entry_name.c_str()];
    if (!gamma_correct)
        return [entry.library[0] newFunctionWithName:name];

    // the gamma correction is a specialization constant (shader::GAMMA_CORRECTION_SPECIALIZATION_ID)
    MTLFunctionConstantValues *constants = [[MTLFunctionConstantValues alloc] init];
    const bool enabled = true;
    [constants setConstantValue:&enabled type:MTLDataTypeBool atIndex:shader::GAMMA_CORRECTION_SPECIALIZATION_ID];
    NSError *error = nil;
    id<MTLFunction> function = [entry.library[0] newFunctionWithName:name constantValues:constants error:&error];
    if (!function) {
        // the shader does not have the constant
        return [entry.library[0] newFunctionWithName:name];
    }
    return function;
}

} // namespace renderer::metal
