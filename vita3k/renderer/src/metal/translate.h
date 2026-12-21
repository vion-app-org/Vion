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

// GXM / Vulkan-side descriptions to Metal. Objective-C++ only.

#import <Metal/Metal.h>

#include <gxm/types.h>
#include <renderer/vulkan/gxm_to_vulkan.h>

namespace renderer::metal {

// Maps what the Vulkan translation tables return, so that both backends agree on formats and swizzles.
// MTLPixelFormatInvalid is returned for formats Metal has no equivalent of.
MTLPixelFormat to_mtl_format(vk::Format format);
MTLPixelFormat to_srgb_format(MTLPixelFormat format);
MTLTextureSwizzleChannels to_mtl_swizzle(const vk::ComponentMapping &mapping);
MTLSamplerAddressMode to_mtl_address_mode(vk::SamplerAddressMode mode);

MTLVertexFormat to_mtl_vertex_format(SceGxmAttributeFormat format, unsigned int component_count, bool is_integer, bool is_signed);

MTLBlendFactor to_mtl_blend_factor(uint32_t gxm_factor);
MTLBlendOperation to_mtl_blend_op(uint32_t gxm_func);
MTLCompareFunction to_mtl_depth_func(SceGxmDepthFunc func);
MTLCompareFunction to_mtl_stencil_func(SceGxmStencilFunc func);
MTLStencilOperation to_mtl_stencil_op(SceGxmStencilOp op);
MTLCullMode to_mtl_cull_mode(SceGxmCullMode mode);
MTLPrimitiveType to_mtl_primitive(SceGxmPrimitiveType type);
MTLPrimitiveTopologyClass to_mtl_topology_class(SceGxmPrimitiveType type);

} // namespace renderer::metal
