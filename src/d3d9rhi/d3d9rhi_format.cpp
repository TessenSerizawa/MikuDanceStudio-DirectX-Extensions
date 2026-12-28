// D3D9 format / vertex declaration translation for the D3D9-on-RHI emulation.
#include "d3d9rhi_internal.hpp"

#include <cstring>

namespace mikudancestudio::d3d9rhi {

namespace {
constexpr D3DFORMAT FourCC(char a, char b, char c, char d) {
    return static_cast<D3DFORMAT>(static_cast<DWORD>(a) | (static_cast<DWORD>(b) << 8) |
                                  (static_cast<DWORD>(c) << 16) | (static_cast<DWORD>(d) << 24));
}
} // namespace

bool LookupFormat(D3DFORMAT format, FormatInfo* info) {
    FormatInfo i;
    i.format = format;
    using F = rhi::Format;
    switch (format) {
    case D3DFMT_A8R8G8B8:
        i = {format, F::BGRA8_UNorm, 4, false, false, false};
        break;
    case D3DFMT_X8R8G8B8:
        i = {format, F::BGRA8_UNorm, 4, false, false, true}; // alpha forced to 1
        break;
    case D3DFMT_A8B8G8R8:
        i = {format, F::RGBA8_UNorm, 4, false, false, false};
        break;
    case D3DFMT_X8B8G8R8:
        i = {format, F::RGBA8_UNorm, 4, false, false, true};
        break;
    case D3DFMT_R8G8B8:
        i = {format, F::BGRA8_UNorm, 3, false, false, true};
        break;
    case D3DFMT_R5G6B5:
    case D3DFMT_X1R5G5B5:
    case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4:
    case D3DFMT_X4R4G4B4:
    case D3DFMT_A8L8:
        i = {format, F::BGRA8_UNorm, 2, false, false, true};
        break;
    case D3DFMT_A8:
    case D3DFMT_L8:
    case D3DFMT_A4L4:
        i = {format, F::BGRA8_UNorm, 1, false, false, true};
        break;
    case D3DFMT_R32F:
        i = {format, F::R32_Float, 4, false, false, false};
        break;
    case D3DFMT_G32R32F:
        i = {format, F::RG32_Float, 8, false, false, false};
        break;
    case D3DFMT_A32B32G32R32F:
        i = {format, F::RGBA32_Float, 16, false, false, false};
        break;
    case D3DFMT_A16B16G16R16F:
        i = {format, F::RGBA16_Float, 8, false, false, false};
        break;
    case D3DFMT_G16R16F:
        i = {format, F::RG16_Float, 4, false, false, false};
        break;
    // Formats MME effects use for render targets (HDR / depth / normal maps).
    // D3D9's channel order matches DXGI's for all of these except
    // A2R10G10B10, whose red and blue are swapped; that one only matters
    // for CPU access, so it is mapped as-is like a GPU-only target.
    case D3DFMT_A16B16G16R16:
        i = {format, F::RGBA16_UNorm, 8, false, false, false};
        break;
    case D3DFMT_G16R16:
        i = {format, F::RG16_UNorm, 4, false, false, false};
        break;
    case D3DFMT_R16F:
        i = {format, F::R16_Float, 2, false, false, false};
        break;
    case D3DFMT_A2B10G10R10:
    case D3DFMT_A2R10G10B10:
        i = {format, F::RGB10A2_UNorm, 4, false, false, false};
        break;
    case D3DFMT_D24S8:
    case D3DFMT_D24X8:
    case D3DFMT_D24X4S4:
    case D3DFMT_D24FS8:
        i = {format, F::D24_UNorm_S8_UInt, 4, false, true, false};
        break;
    case D3DFMT_D16:
    case D3DFMT_D16_LOCKABLE:
        i = {format, F::D16_UNorm, 2, false, true, false};
        break;
    case D3DFMT_D32:
    case D3DFMT_D32F_LOCKABLE:
        i = {format, F::D32_Float, 4, false, true, false};
        break;
    default:
        // Vendor depth formats that can be sampled (raw depth in .r).
        if (format == FourCC('I', 'N', 'T', 'Z') || format == FourCC('D', 'F', '2', '4') ||
            format == FourCC('R', 'A', 'W', 'Z'))
            i = {format, F::D24_UNorm_S8_UInt, 4, false, true, false};
        else if (format == FourCC('D', 'F', '1', '6'))
            i = {format, F::D16_UNorm, 2, false, true, false};
        else if (format == FourCC('D', 'X', 'T', '1'))
            i = {format, F::BC1_UNorm, 8, true, false, false};
        else if (format == FourCC('D', 'X', 'T', '2') || format == FourCC('D', 'X', 'T', '3'))
            i = {format, F::BC2_UNorm, 16, true, false, false};
        else if (format == FourCC('D', 'X', 'T', '4') || format == FourCC('D', 'X', 'T', '5'))
            i = {format, F::BC3_UNorm, 16, true, false, false};
        else
            return false;
        break;
    }
    *info = i;
    return true;
}

std::uint32_t D3D9Pitch(const FormatInfo& info, std::uint32_t width) {
    if (info.compressed)
        return ((width + 3) / 4) * info.bytesPerPixel;
    return ((width * info.bytesPerPixel) + 3) & ~3u; // D3D9 pitches are DWORD aligned
}

std::uint32_t D3D9Rows(const FormatInfo& info, std::uint32_t height) {
    return info.compressed ? (height + 3) / 4 : height;
}

namespace {
inline std::uint8_t Expand(std::uint32_t value, int bits) {
    const std::uint32_t max = (1u << bits) - 1;
    return static_cast<std::uint8_t>((value * 255 + max / 2) / max);
}
} // namespace

void ConvertToRhi(const FormatInfo& info, const std::uint8_t* src, std::uint32_t srcPitch,
                  std::uint8_t* dst, std::uint32_t dstPitch, std::uint32_t width,
                  std::uint32_t rows) {
    for (std::uint32_t y = 0; y < rows; ++y) {
        const std::uint8_t* s = src + static_cast<std::size_t>(y) * srcPitch;
        std::uint8_t* d = dst + static_cast<std::size_t>(y) * dstPitch;
        if (!info.convert) {
            std::memcpy(d, s, (std::min)(srcPitch, dstPitch));
            continue;
        }
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint8_t b = 0, g = 0, r = 0, a = 255;
            switch (info.format) {
            case D3DFMT_X8R8G8B8:
            case D3DFMT_X8B8G8R8:
                std::memcpy(d + x * 4, s + x * 4, 3);
                d[x * 4 + 3] = 255;
                continue;
            case D3DFMT_R8G8B8:
                b = s[x * 3];
                g = s[x * 3 + 1];
                r = s[x * 3 + 2];
                break;
            case D3DFMT_R5G6B5: {
                const std::uint16_t v = static_cast<std::uint16_t>(s[x * 2] | (s[x * 2 + 1] << 8));
                r = Expand(v >> 11, 5);
                g = Expand((v >> 5) & 63, 6);
                b = Expand(v & 31, 5);
                break;
            }
            case D3DFMT_X1R5G5B5:
            case D3DFMT_A1R5G5B5: {
                const std::uint16_t v = static_cast<std::uint16_t>(s[x * 2] | (s[x * 2 + 1] << 8));
                r = Expand((v >> 10) & 31, 5);
                g = Expand((v >> 5) & 31, 5);
                b = Expand(v & 31, 5);
                a = info.format == D3DFMT_A1R5G5B5 ? ((v & 0x8000) ? 255 : 0) : 255;
                break;
            }
            case D3DFMT_A4R4G4B4:
            case D3DFMT_X4R4G4B4: {
                const std::uint16_t v = static_cast<std::uint16_t>(s[x * 2] | (s[x * 2 + 1] << 8));
                a = info.format == D3DFMT_A4R4G4B4 ? Expand(v >> 12, 4) : 255;
                r = Expand((v >> 8) & 15, 4);
                g = Expand((v >> 4) & 15, 4);
                b = Expand(v & 15, 4);
                break;
            }
            case D3DFMT_A8L8:
                r = g = b = s[x * 2];
                a = s[x * 2 + 1];
                break;
            case D3DFMT_L8:
                r = g = b = s[x];
                break;
            case D3DFMT_A8:
                r = g = b = 0;
                a = s[x];
                break;
            case D3DFMT_A4L4:
                r = g = b = Expand(s[x] & 15, 4);
                a = Expand(s[x] >> 4, 4);
                break;
            default:
                break;
            }
            d[x * 4] = b; // BGRA8
            d[x * 4 + 1] = g;
            d[x * 4 + 2] = r;
            d[x * 4 + 3] = a;
        }
    }
}

void ConvertFromRhi(const FormatInfo& info, const std::uint8_t* src, std::uint32_t srcPitch,
                    std::uint8_t* dst, std::uint32_t dstPitch, std::uint32_t width,
                    std::uint32_t rows) {
    for (std::uint32_t y = 0; y < rows; ++y) {
        const std::uint8_t* s = src + static_cast<std::size_t>(y) * srcPitch;
        std::uint8_t* d = dst + static_cast<std::size_t>(y) * dstPitch;
        if (!info.convert || info.bytesPerPixel == 4) {
            std::memcpy(d, s, std::min<std::size_t>(width * info.bytesPerPixel, srcPitch));
            continue;
        }
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint8_t b = s[x * 4], g = s[x * 4 + 1], r = s[x * 4 + 2], a = s[x * 4 + 3];
            switch (info.format) {
            case D3DFMT_R8G8B8:
                d[x * 3] = b;
                d[x * 3 + 1] = g;
                d[x * 3 + 2] = r;
                break;
            case D3DFMT_R5G6B5: {
                const std::uint16_t v =
                    static_cast<std::uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
                d[x * 2] = static_cast<std::uint8_t>(v);
                d[x * 2 + 1] = static_cast<std::uint8_t>(v >> 8);
                break;
            }
            case D3DFMT_A8:
                d[x] = a;
                break;
            case D3DFMT_L8:
                d[x] = r;
                break;
            default: // other 16-bit formats: rarely read back; keep luminance/alpha
                if (info.bytesPerPixel == 2) {
                    d[x * 2] = r;
                    d[x * 2 + 1] = a;
                } else {
                    d[x] = r;
                }
                break;
            }
        }
    }
}

bool DeclTypeToRhi(BYTE type, rhi::Format* format, InputKind* kind, std::uint8_t* components) {
    using F = rhi::Format;
    *kind = InputKind::Float;
    switch (type) {
    case D3DDECLTYPE_FLOAT1:
        *format = F::R32_Float;
        *components = 1;
        return true;
    case D3DDECLTYPE_FLOAT2:
        *format = F::RG32_Float;
        *components = 2;
        return true;
    case D3DDECLTYPE_FLOAT3:
        *format = F::RGB32_Float;
        *components = 3;
        return true;
    case D3DDECLTYPE_FLOAT4:
        *format = F::RGBA32_Float;
        *components = 4;
        return true;
    case D3DDECLTYPE_D3DCOLOR: // BGRA in memory, read as RGBA
        *format = F::BGRA8_UNorm;
        *components = 4;
        return true;
    case D3DDECLTYPE_UBYTE4:
        *format = F::RGBA8_UInt;
        *kind = InputKind::UInt;
        *components = 4;
        return true;
    case D3DDECLTYPE_SHORT2:
        *format = F::RG16_SInt;
        *kind = InputKind::SInt;
        *components = 2;
        return true;
    case D3DDECLTYPE_SHORT4:
        *format = F::RGBA16_SInt;
        *kind = InputKind::SInt;
        *components = 4;
        return true;
    case D3DDECLTYPE_UBYTE4N:
        *format = F::RGBA8_UNorm;
        *components = 4;
        return true;
    case D3DDECLTYPE_SHORT2N:
        *format = F::RG16_SNorm;
        *components = 2;
        return true;
    case D3DDECLTYPE_SHORT4N:
        *format = F::RGBA16_SNorm;
        *components = 4;
        return true;
    case D3DDECLTYPE_USHORT2N:
        *format = F::RG16_UNorm;
        *components = 2;
        return true;
    case D3DDECLTYPE_USHORT4N:
        *format = F::RGBA16_UNorm;
        *components = 4;
        return true;
    case D3DDECLTYPE_FLOAT16_2:
        *format = F::RG16_Float;
        *components = 2;
        return true;
    case D3DDECLTYPE_FLOAT16_4:
        *format = F::RGBA16_Float;
        *components = 4;
        return true;
    default: // UDEC3 / DEC3N have no DXGI vertex format
        return false;
    }
}

std::vector<D3DVERTEXELEMENT9> FvfToDeclaration(DWORD fvf) {
    std::vector<D3DVERTEXELEMENT9> e;
    WORD offset = 0;
    const auto add = [&](BYTE type, BYTE usage, BYTE index, WORD size) {
        e.push_back({0, offset, type, D3DDECLMETHOD_DEFAULT, usage, index});
        offset = static_cast<WORD>(offset + size);
    };
    const DWORD position = fvf & D3DFVF_POSITION_MASK;
    switch (position) {
    case D3DFVF_XYZ:
        add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0, 12);
        break;
    case D3DFVF_XYZRHW:
        add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT, 0, 16);
        break;
    case D3DFVF_XYZW:
        add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION, 0, 16);
        break;
    default:
        if (position >= D3DFVF_XYZB1 && position <= D3DFVF_XYZB5) {
            add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0, 12);
            int weights = static_cast<int>((position - D3DFVF_XYZB1) / 2) + 1;
            const bool lastBeta = (fvf & (D3DFVF_LASTBETA_UBYTE4 | D3DFVF_LASTBETA_D3DCOLOR)) != 0;
            if (lastBeta)
                --weights;
            if (weights > 0)
                add(static_cast<BYTE>(D3DDECLTYPE_FLOAT1 + weights - 1), D3DDECLUSAGE_BLENDWEIGHT,
                    0, static_cast<WORD>(weights * 4));
            if (lastBeta)
                add((fvf & D3DFVF_LASTBETA_UBYTE4) ? D3DDECLTYPE_UBYTE4 : D3DDECLTYPE_D3DCOLOR,
                    D3DDECLUSAGE_BLENDINDICES, 0, 4);
        }
        break;
    }
    if (fvf & D3DFVF_NORMAL)
        add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL, 0, 12);
    if (fvf & D3DFVF_PSIZE)
        add(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_PSIZE, 0, 4);
    if (fvf & D3DFVF_DIFFUSE)
        add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 0, 4);
    if (fvf & D3DFVF_SPECULAR)
        add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1, 4);
    const DWORD texCount = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (DWORD i = 0; i < texCount && i < 8; ++i) {
        const DWORD format = (fvf >> (i * 2 + 16)) & 3;
        static const BYTE kTypes[4] = {D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4,
                                       D3DDECLTYPE_FLOAT1};
        static const WORD kSizes[4] = {8, 12, 16, 4};
        add(kTypes[format], D3DDECLUSAGE_TEXCOORD, static_cast<BYTE>(i), kSizes[format]);
    }
    e.push_back(D3DDECL_END());
    return e;
}

UINT FvfStride(DWORD fvf) {
    UINT stride = 0;
    for (const auto& e : FvfToDeclaration(fvf)) {
        if (e.Stream == 0xFF)
            break;
        static const UINT kSizes[] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8};
        stride = std::max<UINT>(stride, e.Offset + (e.Type < 17 ? kSizes[e.Type] : 0));
    }
    return stride;
}

} // namespace mikudancestudio::d3d9rhi
