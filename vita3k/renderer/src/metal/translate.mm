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

#include "translate.h"

#include <util/log.h>

#include <TargetConditionals.h>

#include <algorithm>

namespace renderer::metal {

MTLPixelFormat to_mtl_format(vk::Format format) {
    switch (format) {
    case vk::Format::eR8Unorm:
        return MTLPixelFormatR8Unorm;
    case vk::Format::eR8Snorm:
        return MTLPixelFormatR8Snorm;
    case vk::Format::eR8Uint:
        return MTLPixelFormatR8Uint;
    case vk::Format::eR8Sint:
        return MTLPixelFormatR8Sint;
    case vk::Format::eR8G8Unorm:
        return MTLPixelFormatRG8Unorm;
    case vk::Format::eR8G8Snorm:
        return MTLPixelFormatRG8Snorm;
    case vk::Format::eR8G8Uint:
        return MTLPixelFormatRG8Uint;
    case vk::Format::eR8G8Sint:
        return MTLPixelFormatRG8Sint;
    case vk::Format::eR8G8B8A8Unorm:
        return MTLPixelFormatRGBA8Unorm;
    case vk::Format::eR8G8B8A8Snorm:
        return MTLPixelFormatRGBA8Snorm;
    case vk::Format::eR8G8B8A8Uint:
        return MTLPixelFormatRGBA8Uint;
    case vk::Format::eR8G8B8A8Sint:
        return MTLPixelFormatRGBA8Sint;
    case vk::Format::eR8G8B8A8Srgb:
        return MTLPixelFormatRGBA8Unorm_sRGB;
    case vk::Format::eR8Srgb:
        return MTLPixelFormatR8Unorm_sRGB;
    case vk::Format::eR8G8Srgb:
        return MTLPixelFormatRG8Unorm_sRGB;
    case vk::Format::eR16Unorm:
        return MTLPixelFormatR16Unorm;
    case vk::Format::eR16Snorm:
        return MTLPixelFormatR16Snorm;
    case vk::Format::eR16Uint:
        return MTLPixelFormatR16Uint;
    case vk::Format::eR16Sint:
        return MTLPixelFormatR16Sint;
    case vk::Format::eR16Sfloat:
        return MTLPixelFormatR16Float;
    case vk::Format::eR16G16Unorm:
        return MTLPixelFormatRG16Unorm;
    case vk::Format::eR16G16Snorm:
        return MTLPixelFormatRG16Snorm;
    case vk::Format::eR16G16Uint:
        return MTLPixelFormatRG16Uint;
    case vk::Format::eR16G16Sint:
        return MTLPixelFormatRG16Sint;
    case vk::Format::eR16G16Sfloat:
        return MTLPixelFormatRG16Float;
    case vk::Format::eR16G16B16A16Unorm:
        return MTLPixelFormatRGBA16Unorm;
    case vk::Format::eR16G16B16A16Snorm:
        return MTLPixelFormatRGBA16Snorm;
    case vk::Format::eR16G16B16A16Uint:
        return MTLPixelFormatRGBA16Uint;
    case vk::Format::eR16G16B16A16Sint:
        return MTLPixelFormatRGBA16Sint;
    case vk::Format::eR16G16B16A16Sfloat:
        return MTLPixelFormatRGBA16Float;
    case vk::Format::eR32Uint:
        return MTLPixelFormatR32Uint;
    case vk::Format::eR32Sint:
        return MTLPixelFormatR32Sint;
    case vk::Format::eR32Sfloat:
        return MTLPixelFormatR32Float;
    case vk::Format::eR32G32Uint:
        return MTLPixelFormatRG32Uint;
    case vk::Format::eR32G32Sint:
        return MTLPixelFormatRG32Sint;
    case vk::Format::eR32G32Sfloat:
        return MTLPixelFormatRG32Float;
    case vk::Format::eR32G32B32A32Uint:
        return MTLPixelFormatRGBA32Uint;
    case vk::Format::eR32G32B32A32Sint:
        return MTLPixelFormatRGBA32Sint;
    case vk::Format::eR32G32B32A32Sfloat:
        return MTLPixelFormatRGBA32Float;
    case vk::Format::eB10G11R11UfloatPack32:
        return MTLPixelFormatRG11B10Float;
    case vk::Format::eE5B9G9R9UfloatPack32:
        return MTLPixelFormatRGB9E5Float;
    case vk::Format::eA2R10G10B10UnormPack32:
        return MTLPixelFormatBGR10A2Unorm;
    case vk::Format::eA2B10G10R10UnormPack32:
        return MTLPixelFormatRGB10A2Unorm;
#if defined(__aarch64__) || TARGET_OS_IPHONE
    // packed 16 bit formats only exist on Apple GPUs
    case vk::Format::eR5G6B5UnormPack16:
        return MTLPixelFormatB5G6R5Unorm;
    case vk::Format::eA1R5G5B5UnormPack16:
        return MTLPixelFormatA1BGR5Unorm;
    case vk::Format::eR4G4B4A4UnormPack16:
        return MTLPixelFormatABGR4Unorm;
#endif
#if TARGET_OS_OSX
    case vk::Format::eBc1RgbaUnormBlock:
        return MTLPixelFormatBC1_RGBA;
    case vk::Format::eBc1RgbaSrgbBlock:
        return MTLPixelFormatBC1_RGBA_sRGB;
    case vk::Format::eBc2UnormBlock:
        return MTLPixelFormatBC2_RGBA;
    case vk::Format::eBc2SrgbBlock:
        return MTLPixelFormatBC2_RGBA_sRGB;
    case vk::Format::eBc3UnormBlock:
        return MTLPixelFormatBC3_RGBA;
    case vk::Format::eBc3SrgbBlock:
        return MTLPixelFormatBC3_RGBA_sRGB;
    case vk::Format::eBc4UnormBlock:
        return MTLPixelFormatBC4_RUnorm;
    case vk::Format::eBc4SnormBlock:
        return MTLPixelFormatBC4_RSnorm;
    case vk::Format::eBc5UnormBlock:
        return MTLPixelFormatBC5_RGUnorm;
    case vk::Format::eBc5SnormBlock:
        return MTLPixelFormatBC5_RGSnorm;
    case vk::Format::eBc6HUfloatBlock:
        return MTLPixelFormatBC6H_RGBUfloat;
    case vk::Format::eBc6HSfloatBlock:
        return MTLPixelFormatBC6H_RGBFloat;
    case vk::Format::eBc7UnormBlock:
        return MTLPixelFormatBC7_RGBAUnorm;
    case vk::Format::eBc7SrgbBlock:
        return MTLPixelFormatBC7_RGBAUnorm_sRGB;
#endif
#if TARGET_OS_IPHONE || defined(__aarch64__)
    case vk::Format::eEtc2R8G8B8UnormBlock:
        return MTLPixelFormatETC2_RGB8;
    case vk::Format::eEtc2R8G8B8SrgbBlock:
        return MTLPixelFormatETC2_RGB8_sRGB;
#endif
    default:
        return MTLPixelFormatInvalid;
    }
}

MTLPixelFormat to_srgb_format(MTLPixelFormat format) {
    switch (format) {
    case MTLPixelFormatR8Unorm:
        return MTLPixelFormatR8Unorm_sRGB;
    case MTLPixelFormatRG8Unorm:
        return MTLPixelFormatRG8Unorm_sRGB;
    case MTLPixelFormatRGBA8Unorm:
        return MTLPixelFormatRGBA8Unorm_sRGB;
#if TARGET_OS_OSX
    case MTLPixelFormatBC1_RGBA:
        return MTLPixelFormatBC1_RGBA_sRGB;
    case MTLPixelFormatBC2_RGBA:
        return MTLPixelFormatBC2_RGBA_sRGB;
    case MTLPixelFormatBC3_RGBA:
        return MTLPixelFormatBC3_RGBA_sRGB;
    case MTLPixelFormatBC7_RGBAUnorm:
        return MTLPixelFormatBC7_RGBAUnorm_sRGB;
#endif
#if TARGET_OS_IPHONE || defined(__aarch64__)
    case MTLPixelFormatETC2_RGB8:
        return MTLPixelFormatETC2_RGB8_sRGB;
#endif
    default:
        return format;
    }
}

static MTLTextureSwizzle to_mtl_channel(vk::ComponentSwizzle swizzle, MTLTextureSwizzle identity) {
    switch (swizzle) {
    case vk::ComponentSwizzle::eZero:
        return MTLTextureSwizzleZero;
    case vk::ComponentSwizzle::eOne:
        return MTLTextureSwizzleOne;
    case vk::ComponentSwizzle::eR:
        return MTLTextureSwizzleRed;
    case vk::ComponentSwizzle::eG:
        return MTLTextureSwizzleGreen;
    case vk::ComponentSwizzle::eB:
        return MTLTextureSwizzleBlue;
    case vk::ComponentSwizzle::eA:
        return MTLTextureSwizzleAlpha;
    default:
        return identity;
    }
}

MTLTextureSwizzleChannels to_mtl_swizzle(const vk::ComponentMapping &mapping) {
    return MTLTextureSwizzleChannelsMake(
        to_mtl_channel(mapping.r, MTLTextureSwizzleRed),
        to_mtl_channel(mapping.g, MTLTextureSwizzleGreen),
        to_mtl_channel(mapping.b, MTLTextureSwizzleBlue),
        to_mtl_channel(mapping.a, MTLTextureSwizzleAlpha));
}

MTLSamplerAddressMode to_mtl_address_mode(vk::SamplerAddressMode mode) {
    switch (mode) {
    case vk::SamplerAddressMode::eRepeat:
        return MTLSamplerAddressModeRepeat;
    case vk::SamplerAddressMode::eMirroredRepeat:
        return MTLSamplerAddressModeMirrorRepeat;
    case vk::SamplerAddressMode::eClampToEdge:
        return MTLSamplerAddressModeClampToEdge;
#if TARGET_OS_OSX
    case vk::SamplerAddressMode::eMirrorClampToEdge:
        return MTLSamplerAddressModeMirrorClampToEdge;
    case vk::SamplerAddressMode::eClampToBorder:
        return MTLSamplerAddressModeClampToBorderColor;
#else
    case vk::SamplerAddressMode::eMirrorClampToEdge:
    case vk::SamplerAddressMode::eClampToBorder:
        return MTLSamplerAddressModeClampToEdge;
#endif
    default:
        return MTLSamplerAddressModeRepeat;
    }
}

MTLVertexFormat to_mtl_vertex_format(SceGxmAttributeFormat format, unsigned int component_count, bool is_integer, bool is_signed) {
    if (component_count == 0 || component_count > 4) {
        LOG_ERROR("Unsupported attribute component count {}", component_count);
        component_count = std::clamp(component_count, 1u, 4u);
    }
    const unsigned int i = component_count - 1;

    // Metal converts to the type the shader declares (float or integer), so scaled and integer attributes share a format
    static constexpr MTLVertexFormat u8[] = { MTLVertexFormatUChar, MTLVertexFormatUChar2, MTLVertexFormatUChar3, MTLVertexFormatUChar4 };
    static constexpr MTLVertexFormat s8[] = { MTLVertexFormatChar, MTLVertexFormatChar2, MTLVertexFormatChar3, MTLVertexFormatChar4 };
    static constexpr MTLVertexFormat u16[] = { MTLVertexFormatUShort, MTLVertexFormatUShort2, MTLVertexFormatUShort3, MTLVertexFormatUShort4 };
    static constexpr MTLVertexFormat s16[] = { MTLVertexFormatShort, MTLVertexFormatShort2, MTLVertexFormatShort3, MTLVertexFormatShort4 };
    static constexpr MTLVertexFormat u8n[] = { MTLVertexFormatUCharNormalized, MTLVertexFormatUChar2Normalized, MTLVertexFormatUChar3Normalized, MTLVertexFormatUChar4Normalized };
    static constexpr MTLVertexFormat s8n[] = { MTLVertexFormatCharNormalized, MTLVertexFormatChar2Normalized, MTLVertexFormatChar3Normalized, MTLVertexFormatChar4Normalized };
    static constexpr MTLVertexFormat u16n[] = { MTLVertexFormatUShortNormalized, MTLVertexFormatUShort2Normalized, MTLVertexFormatUShort3Normalized, MTLVertexFormatUShort4Normalized };
    static constexpr MTLVertexFormat s16n[] = { MTLVertexFormatShortNormalized, MTLVertexFormatShort2Normalized, MTLVertexFormatShort3Normalized, MTLVertexFormatShort4Normalized };
    static constexpr MTLVertexFormat f16[] = { MTLVertexFormatHalf, MTLVertexFormatHalf2, MTLVertexFormatHalf3, MTLVertexFormatHalf4 };
    static constexpr MTLVertexFormat f32[] = { MTLVertexFormatFloat, MTLVertexFormatFloat2, MTLVertexFormatFloat3, MTLVertexFormatFloat4 };
    static constexpr MTLVertexFormat u32[] = { MTLVertexFormatUInt, MTLVertexFormatUInt2, MTLVertexFormatUInt3, MTLVertexFormatUInt4 };
    static constexpr MTLVertexFormat s32[] = { MTLVertexFormatInt, MTLVertexFormatInt2, MTLVertexFormatInt3, MTLVertexFormatInt4 };

    (void)is_integer;
    switch (format) {
    case SCE_GXM_ATTRIBUTE_FORMAT_U8:
        return u8[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_S8:
        return s8[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_U16:
        return u16[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_S16:
        return s16[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_U8N:
        return u8n[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_S8N:
        return s8n[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_U16N:
        return u16n[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_S16N:
        return s16n[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_F16:
        return f16[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_F32:
        return f32[i];
    case SCE_GXM_ATTRIBUTE_FORMAT_UNTYPED:
        return is_signed ? s32[i] : u32[i];
    default:
        LOG_ERROR("Unsupported attribute format {}", static_cast<int>(format));
        return f32[i];
    }
}

MTLBlendFactor to_mtl_blend_factor(uint32_t gxm_factor) {
    switch (gxm_factor) {
    case SCE_GXM_BLEND_FACTOR_ZERO:
        return MTLBlendFactorZero;
    case SCE_GXM_BLEND_FACTOR_ONE:
        return MTLBlendFactorOne;
    case SCE_GXM_BLEND_FACTOR_SRC_COLOR:
        return MTLBlendFactorSourceColor;
    case SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR:
        return MTLBlendFactorOneMinusSourceColor;
    case SCE_GXM_BLEND_FACTOR_SRC_ALPHA:
        return MTLBlendFactorSourceAlpha;
    case SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:
        return MTLBlendFactorOneMinusSourceAlpha;
    case SCE_GXM_BLEND_FACTOR_DST_COLOR:
        return MTLBlendFactorDestinationColor;
    case SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR:
        return MTLBlendFactorOneMinusDestinationColor;
    case SCE_GXM_BLEND_FACTOR_DST_ALPHA:
        return MTLBlendFactorDestinationAlpha;
    case SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA:
        return MTLBlendFactorOneMinusDestinationAlpha;
    case SCE_GXM_BLEND_FACTOR_SRC_ALPHA_SATURATE:
        return MTLBlendFactorSourceAlphaSaturated;
    case SCE_GXM_BLEND_FACTOR_DST_ALPHA_SATURATE:
        // there is no such factor in Metal, this is the closest
        return MTLBlendFactorDestinationAlpha;
    default:
        return MTLBlendFactorOne;
    }
}

MTLBlendOperation to_mtl_blend_op(uint32_t gxm_func) {
    switch (gxm_func) {
    case SCE_GXM_BLEND_FUNC_SUBTRACT:
        return MTLBlendOperationSubtract;
    case SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT:
        return MTLBlendOperationReverseSubtract;
    case SCE_GXM_BLEND_FUNC_MIN:
        return MTLBlendOperationMin;
    case SCE_GXM_BLEND_FUNC_MAX:
        return MTLBlendOperationMax;
    case SCE_GXM_BLEND_FUNC_ADD:
    default:
        return MTLBlendOperationAdd;
    }
}

MTLCompareFunction to_mtl_depth_func(SceGxmDepthFunc func) {
    switch (func) {
    case SCE_GXM_DEPTH_FUNC_NEVER:
        return MTLCompareFunctionNever;
    case SCE_GXM_DEPTH_FUNC_LESS:
        return MTLCompareFunctionLess;
    case SCE_GXM_DEPTH_FUNC_EQUAL:
        return MTLCompareFunctionEqual;
    case SCE_GXM_DEPTH_FUNC_LESS_EQUAL:
        return MTLCompareFunctionLessEqual;
    case SCE_GXM_DEPTH_FUNC_GREATER:
        return MTLCompareFunctionGreater;
    case SCE_GXM_DEPTH_FUNC_NOT_EQUAL:
        return MTLCompareFunctionNotEqual;
    case SCE_GXM_DEPTH_FUNC_GREATER_EQUAL:
        return MTLCompareFunctionGreaterEqual;
    case SCE_GXM_DEPTH_FUNC_ALWAYS:
    default:
        return MTLCompareFunctionAlways;
    }
}

MTLCompareFunction to_mtl_stencil_func(SceGxmStencilFunc func) {
    switch (func) {
    case SCE_GXM_STENCIL_FUNC_NEVER:
        return MTLCompareFunctionNever;
    case SCE_GXM_STENCIL_FUNC_LESS:
        return MTLCompareFunctionLess;
    case SCE_GXM_STENCIL_FUNC_EQUAL:
        return MTLCompareFunctionEqual;
    case SCE_GXM_STENCIL_FUNC_LESS_EQUAL:
        return MTLCompareFunctionLessEqual;
    case SCE_GXM_STENCIL_FUNC_GREATER:
        return MTLCompareFunctionGreater;
    case SCE_GXM_STENCIL_FUNC_NOT_EQUAL:
        return MTLCompareFunctionNotEqual;
    case SCE_GXM_STENCIL_FUNC_GREATER_EQUAL:
        return MTLCompareFunctionGreaterEqual;
    case SCE_GXM_STENCIL_FUNC_ALWAYS:
    default:
        return MTLCompareFunctionAlways;
    }
}

MTLStencilOperation to_mtl_stencil_op(SceGxmStencilOp op) {
    switch (op) {
    case SCE_GXM_STENCIL_OP_ZERO:
        return MTLStencilOperationZero;
    case SCE_GXM_STENCIL_OP_REPLACE:
        return MTLStencilOperationReplace;
    case SCE_GXM_STENCIL_OP_INCR:
        return MTLStencilOperationIncrementClamp;
    case SCE_GXM_STENCIL_OP_DECR:
        return MTLStencilOperationDecrementClamp;
    case SCE_GXM_STENCIL_OP_INVERT:
        return MTLStencilOperationInvert;
    case SCE_GXM_STENCIL_OP_INCR_WRAP:
        return MTLStencilOperationIncrementWrap;
    case SCE_GXM_STENCIL_OP_DECR_WRAP:
        return MTLStencilOperationDecrementWrap;
    case SCE_GXM_STENCIL_OP_KEEP:
    default:
        return MTLStencilOperationKeep;
    }
}

MTLCullMode to_mtl_cull_mode(SceGxmCullMode mode) {
    switch (mode) {
    case SCE_GXM_CULL_CW:
        return MTLCullModeFront;
    case SCE_GXM_CULL_CCW:
        return MTLCullModeBack;
    case SCE_GXM_CULL_NONE:
    default:
        return MTLCullModeNone;
    }
}

MTLPrimitiveType to_mtl_primitive(SceGxmPrimitiveType type) {
    switch (type) {
    case SCE_GXM_PRIMITIVE_TRIANGLE_STRIP:
        return MTLPrimitiveTypeTriangleStrip;
    case SCE_GXM_PRIMITIVE_LINES:
        return MTLPrimitiveTypeLine;
    case SCE_GXM_PRIMITIVE_POINTS:
        return MTLPrimitiveTypePoint;
    // fans are expanded to lists by the caller, edges are not emulated
    case SCE_GXM_PRIMITIVE_TRIANGLES:
    case SCE_GXM_PRIMITIVE_TRIANGLE_FAN:
    case SCE_GXM_PRIMITIVE_TRIANGLE_EDGES:
    default:
        return MTLPrimitiveTypeTriangle;
    }
}

MTLPrimitiveTopologyClass to_mtl_topology_class(SceGxmPrimitiveType type) {
    switch (type) {
    case SCE_GXM_PRIMITIVE_LINES:
        return MTLPrimitiveTopologyClassLine;
    case SCE_GXM_PRIMITIVE_POINTS:
        return MTLPrimitiveTopologyClassPoint;
    default:
        return MTLPrimitiveTopologyClassTriangle;
    }
}

} // namespace renderer::metal
