import Lighting.DirectionalShadow;
import Material.MeshUniforms;
import Lighting.DeferredView;
import Lighting.ViewLightingUniform;
import Lighting.PBRLighting;
import Lighting.SurfaceLighting;
import Material.GBufferDecode;

struct VSInput
{
    float2 pos : POSITION;
    float2 uv : TEXCOORD;
};

struct VSOutput
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD;
};

struct FDeferredLightingOutput
{
    float4 Color : SV_Target0;
};

FDeferredLightingOutput MakeDeferredLightingOutput(float4 color)
{
    FDeferredLightingOutput output;
    output.Color = color;
    return output;
}

Texture2D<float4> GBufferModelData;
Texture2D<float4> GBufferMaterial;
Texture2D<float4> GBufferNormals;
Texture2D<float4> GBufferSurface;
Texture2D<float> SceneDepth;
ConstantBuffer<MaterialViewUniform> View;
ConstantBuffer<FViewLightingUniform> Lighting;

[shader("vertex")]
VSOutput VertexMain(VSInput input)
{
    VSOutput output;
    output.pos = float4(input.pos, 0.0, 1.0);
    output.uv = input.uv;
    return output;
}

FGBufferRecord LoadDeferredRecord(int2 pixel)
{
    return DecodeGBuffer(
        GBufferMaterial.Load(int3(pixel, 0)),
        GBufferNormals.Load(int3(pixel, 0)),
        GBufferSurface.Load(int3(pixel, 0)), GBufferModelData.Load(int3(pixel, 0)));
}

bool ReconstructDeferredPosition(VSOutput input, int2 pixel, out float3 viewPosition, out float3 worldPosition)
{
    worldPosition = float3(0.0);
    float depth = SceneDepth.Load(int3(pixel, 0));
    if (!ReconstructViewPositionAnalytic(
            View.ViewToClip[0],
            View.ViewToClip[1],
            View.ViewToClip[2],
            View.ViewToClip[3],
            input.uv * 2.0 - 1.0,
            depth,
            viewPosition))
        return false;
    float4 worldPositionH = mul(
        View.ViewToWorld, float4(viewPosition, 1.0));
    if (!all(isfinite(worldPositionH)) || abs(worldPositionH.w) <= 1.0e-8)
        return false;
    worldPosition = worldPositionH.xyz / worldPositionH.w;
    return true;
}
