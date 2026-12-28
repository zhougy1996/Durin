// Logical material scene inputs are supplied by the fullscreen pass adapter.
// Texture UV conversion stays here; backend orientation is already in pass coordinates.
import Material.GBufferDecode;

struct FMaterialSceneTextureUniform
{
    float4 Input0Viewport;
    float4 Input0TextureSize;
    float4 Input2Viewport;
    float4 Input2TextureSize;
    float4 Input3Viewport;
    float4 Input3TextureSize;
    float4 DepthViewport;
    float4 DepthTextureSize;
    float4 GBufferViewport;
    float4 GBufferTextureSize;
    float4 AOViewport;
    float4 AOTextureSize;
    float4 ProjectionRow0;
    float4 ProjectionRow1;
    float4 ProjectionRow2;
    float4 ProjectionRow3;
};
#define MATERIAL_PARAMETER(Owner, Name, Type, BindingType, Optional, Usage) Type Name;
#include "SceneTexturesParameters.inl"
#undef MATERIAL_PARAMETER

float2 MaterialSceneTextureUV(float2 uv, float4 viewport, float4 size)
{
    float2 pixel = viewport.xy + saturate(uv) * viewport.zw;
    return clamp(pixel, viewport.xy + 0.5, viewport.xy + viewport.zw - 0.5) * size.zw;
}
float4 ReadMaterialInput0Linear(float2 uv)
{
    float2 textureUV = MaterialSceneTextureUV(uv, MaterialSceneTextures.Input0Viewport, MaterialSceneTextures.Input0TextureSize);
    float2 pixel = textureUV * MaterialSceneTextures.Input0TextureSize.xy;
    float2 center = floor(pixel) + 0.5;
    if (all(abs(pixel - center) < 1.0e-4))
        return PostProcessInput0.Load(int3(int2(floor(pixel)), 0));
    return PostProcessInput0.SampleLevel(MaterialSceneLinearSampler, textureUV, 0);
}
float4 ReadMaterialInput0Point(float2 uv)
{
    float2 textureUV = MaterialSceneTextureUV(uv, MaterialSceneTextures.Input0Viewport, MaterialSceneTextures.Input0TextureSize);
    float2 centerUV = (floor(textureUV * MaterialSceneTextures.Input0TextureSize.xy) + 0.5) * MaterialSceneTextures.Input0TextureSize.zw;
    return PostProcessInput0.SampleLevel(MaterialScenePointSampler, centerUV, 0);
}
float4 ReadMaterialInput2Linear(float2 uv)
{
    return PostProcessInput2.SampleLevel(MaterialSceneLinearSampler,
        MaterialSceneTextureUV(uv, MaterialSceneTextures.Input2Viewport, MaterialSceneTextures.Input2TextureSize), 0);
}
float4 ReadMaterialInput2Point(float2 uv)
{
    return PostProcessInput2.SampleLevel(MaterialScenePointSampler,
        MaterialSceneTextureUV(uv, MaterialSceneTextures.Input2Viewport, MaterialSceneTextures.Input2TextureSize), 0);
}
float4 ReadMaterialInput3Linear(float2 uv)
{
    return PostProcessInput3.SampleLevel(MaterialSceneLinearSampler,
        MaterialSceneTextureUV(uv, MaterialSceneTextures.Input3Viewport, MaterialSceneTextures.Input3TextureSize), 0);
}
float4 ReadMaterialInput3Point(float2 uv)
{
    return PostProcessInput3.SampleLevel(MaterialScenePointSampler,
        MaterialSceneTextureUV(uv, MaterialSceneTextures.Input3Viewport, MaterialSceneTextures.Input3TextureSize), 0);
}
float ReadMaterialDeviceDepth(float2 uv)
{
    float2 textureUV = MaterialSceneTextureUV(uv, MaterialSceneTextures.DepthViewport, MaterialSceneTextures.DepthTextureSize);
    float2 centerUV = (floor(textureUV * MaterialSceneTextures.DepthTextureSize.xy) + 0.5) * MaterialSceneTextures.DepthTextureSize.zw;
    return MaterialSceneDepth.SampleLevel(MaterialScenePointSampler, centerUV, 0);
}
float2 MaterialGBufferUV(float2 uv)
{
    return MaterialSceneTextureUV(uv, MaterialSceneTextures.GBufferViewport, MaterialSceneTextures.GBufferTextureSize);
}
float4 ReadGBufferMaterial(float2 uv)
{
    return MaterialGBufferMaterial.SampleLevel(MaterialScenePointSampler, MaterialGBufferUV(uv), 0);
}
float4 ReadGBufferNormals(float2 uv)
{
    return MaterialGBufferNormals.SampleLevel(MaterialScenePointSampler, MaterialGBufferUV(uv), 0);
}
FGBufferRecord ReadMaterialGBuffer(float2 uv, float4 material, float4 normals)
{
    float4 surface = MaterialGBufferSurface.SampleLevel(MaterialScenePointSampler, MaterialGBufferUV(uv), 0);
    FGBufferRecord record = DecodeGBuffer(material, normals, surface);
    if ((record.flags & GBufferLitModelMask) == 0u)
        return (FGBufferRecord)0;
    return record;
}
float ReadMaterialAmbientOcclusion(float2 uv)
{
    float2 coord = MaterialSceneTextureUV(uv, MaterialSceneTextures.AOViewport, MaterialSceneTextures.AOTextureSize);
    return MaterialAmbientOcclusion.SampleLevel(MaterialScenePointSampler, coord, 0);
}
float3 ReadMaterialSceneDepth(float2 uv)
{
    float deviceDepth = ReadMaterialDeviceDepth(uv);
    if (!isfinite(deviceDepth) || abs(deviceDepth) <= 1.0e-7)
        return float3(deviceDepth, 0, 0);
    float2 textureUV = MaterialSceneTextureUV(uv, MaterialSceneTextures.DepthViewport, MaterialSceneTextures.DepthTextureSize);
    float2 pixelCenter = floor(textureUV * MaterialSceneTextures.DepthTextureSize.xy) + 0.5;
    float2 sampleUV = (pixelCenter - MaterialSceneTextures.DepthViewport.xy) / MaterialSceneTextures.DepthViewport.zw;
    float3 viewPosition;
    bool valid = ReconstructViewPositionAnalytic(MaterialSceneTextures.ProjectionRow0,
        MaterialSceneTextures.ProjectionRow1, MaterialSceneTextures.ProjectionRow2,
        MaterialSceneTextures.ProjectionRow3, sampleUV * 2.0 - 1.0, deviceDepth, viewPosition);
    // Perspective clip W is forward depth. For orthographic views the
    // screen rows define the forward axis even with an oblique depth row.
    float4 wRow = MaterialSceneTextures.ProjectionRow3;
    float3 forward = wRow.xyz;
    if (wRow.w != 0.0)
        forward = normalize(cross(MaterialSceneTextures.ProjectionRow0.xyz,
                                  MaterialSceneTextures.ProjectionRow1.xyz));
    float depth = abs(dot(forward, viewPosition));
    valid = valid && isfinite(depth) && depth > 0;
    return float3(deviceDepth, valid ? depth : 0, valid ? 1 : 0);
}
