// ===========================================================================
// MikuDanceStudio D3D9 emulation - fixed-function pipeline as generated HLSL
// ===========================================================================
// The D3D9 fixed-function state that matters for MikuMikuDance (transforms,
// up to 8 lights, material and colour sources, texture-coordinate generation
// and transforms, the texture stage cascade, alpha test) is reduced to a key;
// each distinct key compiles one vertex and one pixel shader.  Pure C++.
//
// While fixed function is active the application has no shader constants,
// so the FFP uses c0..c127 (layout below); c276/c277 keep the meaning they
// have for translated shaders (half-pixel offset, alpha test).
// ===========================================================================
#pragma once

#include <cstdint>
#include <string>

namespace mikudancestudio::d3d9rhi {

// FFP constant registers (float4 each)
constexpr int kFfpWorldView = 0;      // 4 rows
constexpr int kFfpWorldViewProj = 4;  // 4 rows
constexpr int kFfpNormalMatrix = 8;   // 3 rows (inverse transpose of WorldView)
constexpr int kFfpMaterial = 16;      // diffuse, ambient, specular, emissive, (power)
constexpr int kFfpGlobalAmbient = 21;
constexpr int kFfpLights = 24;        // 8 lights x 7 registers
constexpr int kFfpLightStride = 7;    // diffuse, specular, ambient, pos(view, w=range),
                                      // dir(view), atten(0,1,2), spot(cos theta/2, cos phi/2, falloff)
constexpr int kFfpTextureMatrix = 80; // 8 stages x 4 rows
constexpr int kFfpTextureFactor = 112;
constexpr int kFfpStageConstant = 113; // 8 stages (D3DTSS_CONSTANT)
constexpr int kFfpViewport = 121;      // x, y, width, height

struct FfpVertexKey {
    bool positionT = false; // D3DFVF_XYZRHW / D3DDECLUSAGE_POSITIONT
    bool hasNormal = false;
    bool hasColor0 = false;
    bool hasColor1 = false;
    std::uint8_t texCoordSize[8] = {}; // components per vertex texcoord set (0 = absent)
    bool lighting = false;
    bool normalizeNormals = false;
    bool localViewer = true;
    bool specularEnable = false;
    bool colorVertex = true;
    std::uint8_t diffuseSource = 1;  // D3DMCS_MATERIAL 0 / COLOR1 1 / COLOR2 2
    std::uint8_t ambientSource = 0;
    std::uint8_t specularSource = 2;
    std::uint8_t emissiveSource = 0;
    std::uint8_t lightType[8] = {};  // 0 = disabled, D3DLIGHTTYPE otherwise (1 point, 2 spot, 3 dir)
    std::uint32_t texCoordIndex[8] = {}; // D3DTSS_TEXCOORDINDEX (index | D3DTSS_TCI_*)
    std::uint8_t textureTransform[8] = {}; // D3DTSS_TEXTURETRANSFORMFLAGS (count | projected)
    int stageCount = 1; // stages whose coordinates are needed

    std::string Serialize() const;
};

struct FfpStage {
    std::uint8_t colorOp = 1; // D3DTOP_DISABLE
    std::uint8_t colorArg0 = 1, colorArg1 = 2, colorArg2 = 1;
    std::uint8_t alphaOp = 1;
    std::uint8_t alphaArg0 = 1, alphaArg1 = 2, alphaArg2 = 1;
    std::uint8_t resultArg = 1; // D3DTA_CURRENT / D3DTA_TEMP
    bool textured = false;      // a texture is bound to this stage
    std::uint8_t projected = 0; // component count when D3DTTFF_PROJECTED, else 0
};

struct FfpPixelKey {
    FfpStage stages[8];
    bool specularEnable = false;

    std::string Serialize() const;
};

std::string BuildFfpVertexHlsl(const FfpVertexKey& key);
std::string BuildFfpPixelHlsl(const FfpPixelKey& key);

} // namespace mikudancestudio::d3d9rhi
