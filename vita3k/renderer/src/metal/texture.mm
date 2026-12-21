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

#include "impl.h"
#include "translate.h"

#include <gxm/functions.h>
#include <renderer/functions.h>
#include <util/align.h>
#include <util/log.h>

#include <TargetConditionals.h>

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace renderer::metal {

namespace {

// the texture is decompressed on the CPU when the GPU can't read its format
vk::Format bcn_to_rgba8(vk::Format format) {
    switch (format) {
    case vk::Format::eBc4UnormBlock:
        return vk::Format::eR8Unorm;
    case vk::Format::eBc4SnormBlock:
        return vk::Format::eR8Snorm;
    case vk::Format::eBc5UnormBlock:
        return vk::Format::eR8G8Unorm;
    case vk::Format::eBc5SnormBlock:
        return vk::Format::eR8G8Snorm;
    default:
        return vk::Format::eR8G8B8A8Unorm;
    }
}

id<MTLTexture> make_texture(MetalImpl &impl, MTLPixelFormat format, uint32_t width, uint32_t height, uint32_t mip_count, bool is_cube) {
    MTLTextureDescriptor *desc = [[MTLTextureDescriptor alloc] init];
    desc.textureType = is_cube ? MTLTextureTypeCube : MTLTextureType2D;
    desc.pixelFormat = format;
    desc.width = width;
    desc.height = is_cube ? width : height;
    desc.depth = 1;
    const uint32_t max_mips = 1 + static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(std::max(width, height)))));
    desc.mipmapLevelCount = std::clamp<uint32_t>(mip_count, 1, max_mips);
    desc.arrayLength = 1;
    desc.usage = MTLTextureUsageShaderRead;
#if TARGET_OS_OSX
    desc.storageMode = impl.unified_memory ? MTLStorageModeShared : MTLStorageModeManaged;
#else
    desc.storageMode = MTLStorageModeShared;
#endif
    return [impl.device newTextureWithDescriptor:desc];
}

bool is_identity(const MTLTextureSwizzleChannels &s) {
    return s.red == MTLTextureSwizzleRed && s.green == MTLTextureSwizzleGreen && s.blue == MTLTextureSwizzleBlue && s.alpha == MTLTextureSwizzleAlpha;
}

void make_view(MetalTexture &texture, const MTLTextureSwizzleChannels &swizzle) {
    texture.view = texture.texture;
    if (!texture.texture || is_identity(swizzle))
        return;

    const NSUInteger slices = texture.is_cube ? 6 : 1;
    id<MTLTexture> view = [texture.texture newTextureViewWithPixelFormat:texture.texture.pixelFormat
                                                             textureType:texture.texture.textureType
                                                                  levels:NSMakeRange(0, texture.texture.mipmapLevelCount)
                                                                  slices:NSMakeRange(0, slices)
                                                                 swizzle:swizzle];
    if (view)
        texture.view = view;
}

} // namespace

MetalTextureCache::MetalTextureCache(MetalImpl &impl)
    : impl(impl) {}

bool MetalTextureCache::init(const bool hashless_texture_cache, const fs::path &texture_folder, const std::string_view game_id) {
    // Metal has no limit that matters on the number of samplers, but their descriptors are not free either
    constexpr size_t max_sampler_used = 512;
    samplers.assign(max_sampler_used, nil);

    TextureCache::init(hashless_texture_cache, texture_folder, game_id, max_sampler_used);
    // texels are decoded the way the Vulkan renderer needs them: top left origin, no component flipping
    backend = Backend::Vulkan;

    support_dxt = false;
#if TARGET_OS_OSX
    if (@available(macOS 11.0, *))
        support_dxt = impl.device.supportsBCTextureCompression;
#endif
    support_etc = impl.apple_gpu;
    support_astc = false;
    support_pvrt = false;
    support_depth_linear_filtering = true;
    support_x8d24 = false;
    support_e5rgb9 = true;
    support_a2rgb10 = true;
    return true;
}

void MetalTextureCache::cleanup() {
    for (MetalTexture &entry : textures)
        entry = MetalTexture{};
    for (size_t i = 0; i < samplers.size(); i++)
        samplers[i] = nil;
    current_texture = nullptr;
}

void MetalTextureCache::select(size_t index, const SceGxmTexture &) {
    current_texture = &textures[index];
}

void MetalTextureCache::configure_texture(const SceGxmTexture &gxm_texture) {
    const SceGxmTextureFormat format = gxm::get_format(gxm_texture);
    const SceGxmTextureBaseFormat base_format = gxm::get_base_format(format);

    const bool is_cube = (gxm_texture.texture_type() == SCE_GXM_TEXTURE_CUBE || gxm_texture.texture_type() == SCE_GXM_TEXTURE_CUBE_ARBITRARY);
    const uint32_t width = gxm::get_width(gxm_texture);
    const uint32_t height = gxm::get_height(gxm_texture);
    const uint16_t mip_count = renderer::texture::get_upload_mip(gxm_texture.true_mip_count(), width, height);

    vk::Format vk_format = vulkan::texture::translate_format(base_format);
    if (gxm::is_bcn_format(base_format) && !support_dxt)
        vk_format = bcn_to_rgba8(vk_format);
    if (gxm::is_etc_format(base_format) && !support_etc)
        vk_format = vk::Format::eR8G8B8A8Unorm;

    MTLPixelFormat pixel_format = to_mtl_format(vk_format);
    if (gxm_texture.gamma_mode)
        pixel_format = to_srgb_format(pixel_format);

    *current_texture = MetalTexture{};
    if (pixel_format == MTLPixelFormatInvalid) {
        LOG_ERROR_ONCE("The texture format {} has no Metal equivalent on this GPU, the texture is left empty", static_cast<int>(base_format));
        return;
    }

    current_texture->width = width;
    current_texture->height = height;
    current_texture->mip_count = mip_count;
    current_texture->is_cube = is_cube;
    current_texture->format = pixel_format;
    current_texture->texture = make_texture(impl, pixel_format, width, height, mip_count, is_cube);
    if (!current_texture->texture) {
        LOG_ERROR("Could not create a {}x{} Metal texture", width, height);
        return;
    }

    make_view(*current_texture, to_mtl_swizzle(vulkan::texture::translate_swizzle(format)));

    if (!gxm_texture.normalize_mode)
        LOG_ERROR("Unhandled unnormalized texture, please report it to the developers");
}

// add an alpha channel to u8u8u8 textures
static const void *add_alpha_channel(const void *pixels, const uint32_t width, const uint32_t height, std::vector<uint8_t> &data) {
    data.resize(static_cast<size_t>(width) * height * 4);

    const uint8_t *src = static_cast<const uint8_t *>(pixels);
    uint8_t *dst = data.data();
    for (size_t i = 0; i < static_cast<size_t>(width) * height; i++) {
        dst[0] = src[0];
        dst[1] = src[1];
        dst[2] = src[2];
        // set 1.0 as the alpha channel
        dst[3] = 255;

        src += 3;
        dst += 4;
    }

    return data.data();
}

void MetalTextureCache::upload_texture_impl(SceGxmTextureBaseFormat base_format, uint32_t width, uint32_t height,
    uint32_t mip_index, const void *pixels, int face, uint32_t pixels_per_stride) {
    if (!current_texture || !current_texture->texture)
        return;

    if (face > 0)
        face--;
    if (!current_texture->is_cube)
        face = 0;

    if (pixels_per_stride == 0)
        pixels_per_stride = width;

    const void *text_data = pixels;
    std::vector<uint8_t> temp_data;
    if (base_format == SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8 || base_format == SCE_GXM_TEXTURE_BASE_FORMAT_S8S8S8) {
        text_data = add_alpha_channel(pixels, pixels_per_stride, height, temp_data);
        base_format = (base_format == SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8) ? SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8U8 : SCE_GXM_TEXTURE_BASE_FORMAT_S8S8S8S8;
    }

    size_t bytes_per_row;
    if (gxm::is_bcn_format(base_format) || (gxm::is_etc_format(base_format) && support_etc)) {
        // the size of a row of blocks
        bytes_per_row = renderer::texture::get_compressed_size(base_format, align(pixels_per_stride, 4), 4);
    } else {
        const size_t bpp = gxm::bits_per_pixel(base_format);
        bytes_per_row = static_cast<size_t>(pixels_per_stride) * ((bpp + 7) >> 3);
    }

    if (mip_index >= current_texture->texture.mipmapLevelCount)
        return;

    [current_texture->texture replaceRegion:MTLRegionMake2D(0, 0, width, height)
                                mipmapLevel:mip_index
                                      slice:static_cast<NSUInteger>(face)
                                  withBytes:text_data
                                bytesPerRow:bytes_per_row
                              bytesPerImage:0];
}

void MetalTextureCache::configure_sampler(size_t index, const SceGxmTexture &texture, bool no_linear, bool has_mipmaps) {
    // linear strided textures use the mag filter as the min filter too
    const bool is_linear_strided = texture.texture_type() == SCE_GXM_TEXTURE_LINEAR_STRIDED;

    const SceGxmTextureAddrMode uaddr = static_cast<SceGxmTextureAddrMode>(texture.uaddr_mode);
    const SceGxmTextureAddrMode vaddr = static_cast<SceGxmTextureAddrMode>(texture.vaddr_mode);
    SceGxmTextureFilter mag_filter = static_cast<SceGxmTextureFilter>(texture.mag_filter);
    SceGxmTextureFilter min_filter = is_linear_strided ? mag_filter : static_cast<SceGxmTextureFilter>(texture.min_filter);

    if (no_linear) {
        min_filter = SCE_GXM_TEXTURE_FILTER_POINT;
        mag_filter = SCE_GXM_TEXTURE_FILTER_POINT;
    }

    const auto to_filter = [](vk::Filter filter) {
        return filter == vk::Filter::eNearest ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
    };

    MTLSamplerDescriptor *desc = [[MTLSamplerDescriptor alloc] init];
    desc.magFilter = to_filter(vulkan::texture::translate_filter(mag_filter));
    desc.minFilter = to_filter(vulkan::texture::translate_filter(min_filter));
    desc.mipFilter = texture.mip_filter ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
    desc.sAddressMode = to_mtl_address_mode(vulkan::texture::translate_address_mode(uaddr));
    desc.tAddressMode = to_mtl_address_mode(vulkan::texture::translate_address_mode(vaddr));
    desc.rAddressMode = MTLSamplerAddressModeRepeat;
    desc.lodMinClamp = static_cast<float>(texture.true_lod_min());
    desc.lodMaxClamp = FLT_MAX;
    // textures that are point-sampled or have no mipmaps (lookup tables...) can contain data other than color
    const bool anisotropic = (anisotropic_filtering > 1) && (desc.magFilter != MTLSamplerMinMagFilterNearest || desc.minFilter != MTLSamplerMinMagFilterNearest) && has_mipmaps;
    desc.maxAnisotropy = anisotropic ? static_cast<NSUInteger>(std::min(anisotropic_filtering, 16)) : 1;
    desc.supportArgumentBuffers = NO;

    samplers[index] = [impl.device newSamplerStateWithDescriptor:desc];
}

void MetalTextureCache::import_configure_impl(SceGxmTextureBaseFormat base_format, uint32_t width, uint32_t height, bool is_srgb, uint16_t, uint16_t mipcount, bool swap_rb) {
    const bool is_cube = current_info->texture.texture_type() == SCE_GXM_TEXTURE_CUBE || current_info->texture.texture_type() == SCE_GXM_TEXTURE_CUBE_ARBITRARY;

    MTLPixelFormat pixel_format = to_mtl_format(vulkan::texture::translate_format(base_format));
    if (is_srgb)
        pixel_format = to_srgb_format(pixel_format);

    *current_texture = MetalTexture{};
    if (pixel_format == MTLPixelFormatInvalid) {
        LOG_ERROR_ONCE("The replacement texture format has no Metal equivalent on this GPU");
        return;
    }

    current_texture->width = width;
    current_texture->height = height;
    current_texture->mip_count = mipcount;
    current_texture->is_cube = is_cube;
    current_texture->format = pixel_format;
    current_texture->texture = make_texture(impl, pixel_format, width, height, mipcount, is_cube);

    const MTLTextureSwizzleChannels swizzle = swap_rb
        ? MTLTextureSwizzleChannelsMake(MTLTextureSwizzleBlue, MTLTextureSwizzleGreen, MTLTextureSwizzleRed, MTLTextureSwizzleAlpha)
        : MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed, MTLTextureSwizzleGreen, MTLTextureSwizzleBlue, MTLTextureSwizzleAlpha);
    make_view(*current_texture, swizzle);
}

} // namespace renderer::metal
