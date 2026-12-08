#pragma once
// HLSL prepended to every shader XenosRecomp translates for the runtime (its "shader common
// header"). It matches the generic interface of XenosRecomp's microcode containers
// (tools/XenosRecomp/XenosRecomp/microcode_container.h) and the root signature the RHI
// backend builds for them (docs/phase2-render.md):
//   b0 space4  VertexShaderConstants  float4 C[256], the vertex half of the ALU constants
//   b1 space4  PixelShaderConstants   float4 C[256], the pixel half
//   b2 space4  SharedConstants        texture/sampler descriptor indices for s0-s15 (c0-c15),
//                                     then the values below (c16-c19)
//   t0 space0-2, s0 space3            bindless 2D / 3D / cube textures and samplers

constexpr char kXenosShaderCommon[] = R"HLSL(
#define SPEC_CONSTANT_R11G11B10_NORMAL (1 << 0)
#define SPEC_CONSTANT_ALPHA_TEST       (1 << 1)

#define FLT_MIN asfloat(0xff7fffff)
#define FLT_MAX asfloat(0x7f7fffff)

// c16-c19 of SharedConstants.
//   g_SpecConstantsValue  SPEC_CONSTANT_* bits for this draw
//   g_NdcScale/Offset     Xenos viewport transform folded into clip space (xyz)
//   g_VteFlags            PA_CL_VTE_CNTL formats: 1 = xy not divided by w, 2 = z not divided
//                         by w, 4 = w holds 1/w
#define DEFINE_SHARED_CONSTANTS() \
    uint g_Booleans : packoffset(c16.x); \
    uint g_SwappedTexcoords : packoffset(c16.y); \
    float2 g_HalfPixelOffset : packoffset(c16.z); \
    float g_AlphaThreshold : packoffset(c17.x); \
    uint g_SpecConstantsValue : packoffset(c17.y); \
    uint g_VteFlags : packoffset(c17.z); \
    float4 g_NdcScale : packoffset(c18); \
    float4 g_NdcOffset : packoffset(c19);

#define g_SpecConstants() g_SpecConstantsValue

float4 xenosPosition(float4 p, float4 scale, float4 offset, uint flags)
{
    // PA_CL_VTE_CNTL.vtx_w0_fmt (flag 4) set: W is as written; clear: the shader wrote 1/W.
    // vtx_xy_fmt / vtx_z_fmt (flags 1, 2) set: XY / Z were already divided by W (Xenia's
    // kSysFlag_WNotReciprocal / XYDividedByW / ZDividedByW).
    float w = (flags & 4) != 0 ? p.w : rcp(p.w);
    float2 xy = (flags & 1) != 0 ? p.xy * w : p.xy;
    float z = (flags & 2) != 0 ? p.z * w : p.z;
    return float4(xy * scale.xy + offset.xy * w, z * scale.z + offset.z * w, w);
}

#define XENOS_VS_EPILOGUE(pos) pos = xenosPosition(pos, g_NdcScale, g_NdcOffset, g_VteFlags)

Texture2D<float4> g_Texture2DDescriptorHeap[] : register(t0, space0);
Texture3D<float4> g_Texture3DDescriptorHeap[] : register(t0, space1);
TextureCube<float4> g_TextureCubeDescriptorHeap[] : register(t0, space2);
SamplerState g_SamplerDescriptorHeap[] : register(s0, space3);

uint2 getTexture2DDimensions(Texture2D<float4> texture)
{
    uint2 dimensions;
    texture.GetDimensions(dimensions.x, dimensions.y);
    return dimensions;
}

// Texel coordinates (tex_coord_denorm) to normalised ones.
float2 xenosDenormalize2D(uint resourceDescriptorIndex, float2 texCoord)
{
    return texCoord / float2(getTexture2DDimensions(g_Texture2DDescriptorHeap[resourceDescriptorIndex]));
}

float3 xenosDenormalize3D(uint resourceDescriptorIndex, float3 texCoord)
{
    uint3 dimensions;
    g_Texture3DDescriptorHeap[resourceDescriptorIndex].GetDimensions(dimensions.x, dimensions.y, dimensions.z);
    return texCoord / float3(dimensions);
}
float4 tfetch2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    return texture.Sample(g_SamplerDescriptorHeap[samplerDescriptorIndex], texCoord + offset / getTexture2DDimensions(texture));
}

float2 getWeights2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    return select(isnan(texCoord), 0.0, frac(texCoord * getTexture2DDimensions(texture) + offset - 0.5));
}

float4 tfetch3D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord)
{
    return g_Texture3DDescriptorHeap[resourceDescriptorIndex].Sample(g_SamplerDescriptorHeap[samplerDescriptorIndex], texCoord);
}

struct CubeMapData
{
    float3 cubeMapDirections[2];
    uint cubeMapIndex;
};

float4 tfetchCube(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, inout CubeMapData cubeMapData)
{
    return g_TextureCubeDescriptorHeap[resourceDescriptorIndex].Sample(g_SamplerDescriptorHeap[samplerDescriptorIndex], cubeMapData.cubeMapDirections[texCoord.z]);
}

// Only used for NORMAL/TANGENT/BINORMAL inputs, which microcode containers never declare
// (every vertex input is a TEXCOORDn whose format the input layout converts).
float4 tfetchR11G11B10(uint4 value)
{
    return asfloat(value);
}

float4 tfetchTexcoord(uint swappedTexcoords, float4 value, uint semanticIndex)
{
    return (swappedTexcoords & (1u << semanticIndex)) != 0 ? value.yxwz : value;
}

float4 cube(float4 value, inout CubeMapData cubeMapData)
{
    uint index = cubeMapData.cubeMapIndex;
    cubeMapData.cubeMapDirections[index] = value.xyz;
    ++cubeMapData.cubeMapIndex;
    return float4(0.0, 0.0, 0.0, index);
}

float4 dst(float4 src0, float4 src1)
{
    float4 dest;
    dest.x = 1.0;
    dest.y = src0.y * src1.y;
    dest.z = src0.z;
    dest.w = src1.w;
    return dest;
}

float4 max4(float4 src0)
{
    return max(max(src0.x, src0.y), max(src0.z, src0.w));
}
)HLSL";
