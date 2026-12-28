// Shared D3D11/D3D12 translation helpers for the RHI (internal header).
#pragma once

#include <d3dcommon.h>
#include <dxgi.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "mikudancestudio/rhi/rhi.hpp"

namespace mikudancestudio::rhi::detail {

// Name of a device-removed reason (GetDeviceRemovedReason / Present).
inline std::string RemovedReasonName(HRESULT hr) {
    const char* name = hr == DXGI_ERROR_DEVICE_HUNG ? "DXGI_ERROR_DEVICE_HUNG (the GPU stopped responding: TDR)"
                       : hr == DXGI_ERROR_DEVICE_REMOVED
                           ? "DXGI_ERROR_DEVICE_REMOVED (driver update / crash or the GPU was removed)"
                       : hr == DXGI_ERROR_DEVICE_RESET ? "DXGI_ERROR_DEVICE_RESET (an invalid GPU command)"
                       : hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR ? "DXGI_ERROR_DRIVER_INTERNAL_ERROR"
                       : hr == DXGI_ERROR_INVALID_CALL ? "DXGI_ERROR_INVALID_CALL"
                                                       : "unknown";
    char text[160];
    std::snprintf(text, sizeof(text), "%s [0x%08lX]", name, static_cast<unsigned long>(hr));
    return text;
}

inline bool IsDeviceLostResult(HRESULT hr) {
    return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
           hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

inline DXGI_FORMAT ToDxgi(Format format) {
    switch (format) {
    case Format::RGBA8_UNorm:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case Format::BGRA8_UNorm:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case Format::RGBA8_UInt:
        return DXGI_FORMAT_R8G8B8A8_UINT;
    case Format::R32_Float:
        return DXGI_FORMAT_R32_FLOAT;
    case Format::RG32_Float:
        return DXGI_FORMAT_R32G32_FLOAT;
    case Format::RGB32_Float:
        return DXGI_FORMAT_R32G32B32_FLOAT;
    case Format::RGBA32_Float:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case Format::RGBA16_Float:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case Format::D24_UNorm_S8_UInt:
        return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case Format::D32_Float:
        return DXGI_FORMAT_D32_FLOAT;
    case Format::R16_UInt:
        return DXGI_FORMAT_R16_UINT;
    case Format::R32_UInt:
        return DXGI_FORMAT_R32_UINT;
    case Format::R8_UNorm:
        return DXGI_FORMAT_R8_UNORM;
    case Format::RG16_Float:
        return DXGI_FORMAT_R16G16_FLOAT;
    case Format::D16_UNorm:
        return DXGI_FORMAT_D16_UNORM;
    case Format::BC1_UNorm:
        return DXGI_FORMAT_BC1_UNORM;
    case Format::BC2_UNorm:
        return DXGI_FORMAT_BC2_UNORM;
    case Format::BC3_UNorm:
        return DXGI_FORMAT_BC3_UNORM;
    case Format::RG16_SInt:
        return DXGI_FORMAT_R16G16_SINT;
    case Format::RGBA16_SInt:
        return DXGI_FORMAT_R16G16B16A16_SINT;
    case Format::RG16_SNorm:
        return DXGI_FORMAT_R16G16_SNORM;
    case Format::RGBA16_SNorm:
        return DXGI_FORMAT_R16G16B16A16_SNORM;
    case Format::RG16_UNorm:
        return DXGI_FORMAT_R16G16_UNORM;
    case Format::RGBA16_UNorm:
        return DXGI_FORMAT_R16G16B16A16_UNORM;
    case Format::R32_SInt:
        return DXGI_FORMAT_R32_SINT;
    case Format::RG32_UInt:
        return DXGI_FORMAT_R32G32_UINT;
    case Format::RG32_SInt:
        return DXGI_FORMAT_R32G32_SINT;
    case Format::RGBA32_UInt:
        return DXGI_FORMAT_R32G32B32A32_UINT;
    case Format::RGBA32_SInt:
        return DXGI_FORMAT_R32G32B32A32_SINT;
    case Format::R16_Float:
        return DXGI_FORMAT_R16_FLOAT;
    case Format::R16_UNorm:
        return DXGI_FORMAT_R16_UNORM;
    case Format::RGB10A2_UNorm:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case Format::Unknown:
        break;
    }
    return DXGI_FORMAT_UNKNOWN;
}

inline bool IsDepthFormat(Format format) {
    return format == Format::D24_UNorm_S8_UInt || format == Format::D32_Float ||
           format == Format::D16_UNorm;
}

// D3D9 drivers (seen on NVIDIA) average the samples of an 8-bit target as sRGB
// values: outlines and edges come out lighter than with a plain average.  An
// sRGB resolve needs typeless resources on both sides.  UNKNOWN: plain average.
inline DXGI_FORMAT ResolveFormat(Format format) {
    return format == Format::BGRA8_UNorm   ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
           : format == Format::RGBA8_UNorm ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                                           : DXGI_FORMAT_UNKNOWN;
}
inline DXGI_FORMAT ResolveStorage(Format format) {
    return format == Format::BGRA8_UNorm   ? DXGI_FORMAT_B8G8R8A8_TYPELESS
           : format == Format::RGBA8_UNorm ? DXGI_FORMAT_R8G8B8A8_TYPELESS
                                           : ToDxgi(format);
}

// Typeless storage so a depth texture can also be sampled (shadow maps).
inline DXGI_FORMAT ToDxgiTypeless(Format format) {
    switch (format) {
    case Format::D24_UNorm_S8_UInt:
        return DXGI_FORMAT_R24G8_TYPELESS;
    case Format::D32_Float:
        return DXGI_FORMAT_R32_TYPELESS;
    case Format::D16_UNorm:
        return DXGI_FORMAT_R16_TYPELESS;
    default:
        return ToDxgi(format);
    }
}

inline DXGI_FORMAT ToDxgiShaderView(Format format) {
    switch (format) {
    case Format::D24_UNorm_S8_UInt:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case Format::D32_Float:
        return DXGI_FORMAT_R32_FLOAT;
    case Format::D16_UNorm:
        return DXGI_FORMAT_R16_UNORM;
    default:
        return ToDxgi(format);
    }
}

inline D3D_PRIMITIVE_TOPOLOGY ToD3DTopology(Topology topology) {
    switch (topology) {
    case Topology::PointList:
        return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
    case Topology::LineList:
        return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
    case Topology::LineStrip:
        return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case Topology::TriangleStrip:
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    case Topology::TriangleListAdj:
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ;
    case Topology::PatchList3:
        return D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;
    case Topology::TriangleList:
        break;
    }
    return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
}

// D3D11_BLEND / D3D12_BLEND share numeric values with D3DBLEND for the
// subset the RHI exposes (1..11, 14, 15), and so do the blend-op, compare,
// stencil-op and fill/cull enums with small offsets handled below.
inline int ToBlendValue(Blend blend) {
    return static_cast<int>(blend);
}
inline int ToBlendOpValue(BlendOp op) {
    return static_cast<int>(op);
}
inline int ToCompareValue(Compare compare) {
    return static_cast<int>(compare);
}
inline int ToStencilOpValue(StencilOp op) {
    return static_cast<int>(op);
}

// FNV-1a over a POD object, used to key state/pipeline caches.
template <typename T> std::uint64_t HashBytes(const T& value, std::uint64_t seed = 1469598103934665603ull) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
    std::uint64_t hash = seed;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

// Field-wise hash/compare: SamplerDesc has padding bytes that are not
// guaranteed to be zero, so it must not be hashed as raw memory.
inline std::uint64_t HashSampler(const SamplerDesc& d, std::uint64_t seed = 1469598103934665603ull) {
    std::uint64_t h = seed;
    const auto mix = [&h](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    mix(static_cast<std::uint64_t>(d.minFilter));
    mix(static_cast<std::uint64_t>(d.magFilter));
    mix(static_cast<std::uint64_t>(d.mipFilter));
    mix(d.mipmaps ? 1 : 0);
    mix(static_cast<std::uint64_t>(d.addressU));
    mix(static_cast<std::uint64_t>(d.addressV));
    mix(static_cast<std::uint64_t>(d.addressW));
    mix(d.maxAnisotropy);
    std::uint32_t bits;
    std::memcpy(&bits, &d.mipLodBias, 4);
    mix(bits);
    for (float c : d.borderColor) {
        std::memcpy(&bits, &c, 4);
        mix(bits);
    }
    mix(d.comparisonEnable ? 1 : 0);
    mix(static_cast<std::uint64_t>(d.comparison));
    return h;
}

inline bool SameSampler(const SamplerDesc& a, const SamplerDesc& b) {
    return a.minFilter == b.minFilter && a.magFilter == b.magFilter &&
           a.mipFilter == b.mipFilter && a.mipmaps == b.mipmaps && a.addressU == b.addressU &&
           a.addressV == b.addressV && a.addressW == b.addressW &&
           a.maxAnisotropy == b.maxAnisotropy && a.mipLodBias == b.mipLodBias &&
           std::memcmp(a.borderColor, b.borderColor, sizeof(a.borderColor)) == 0 &&
           a.comparisonEnable == b.comparisonEnable && a.comparison == b.comparison;
}

inline std::uint64_t HashString(const char* text, std::uint64_t seed) {
    std::uint64_t hash = seed;
    for (; text != nullptr && *text != '\0'; ++text) {
        hash ^= static_cast<unsigned char>(*text);
        hash *= 1099511628211ull;
    }
    return hash;
}

} // namespace mikudancestudio::rhi::detail
