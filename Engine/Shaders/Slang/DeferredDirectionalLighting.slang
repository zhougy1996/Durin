module DeferredDirectionalLighting;

#include "DeferredSurface.inl"

Texture2DArray<float> DirectionalShadowTexture;
SamplerComparisonState DirectionalShadowSampler;
ConstantBuffer<FDirectionalLightUniform> Directional;
Texture2D<float> ContactVisibility;
Texture2D<float4> VolumetricCloudVisibility;

float CloudTransmission(int2 texel, float receiverKm)
{
    float3 data = VolumetricCloudVisibility.Load(int3(texel, 0)).xyz;
    float distanceKm = max(data.x - receiverKm, 0.0);
    return exp(-min(data.z, data.y * distanceKm));
}

float SampleCloudShadow(float3 position, float3 toLight)
{
    float4 u = Directional.CloudAxisU;
    float4 v = Directional.CloudAxisV;
    float4 layer = Directional.CloudLayer;
    float2 plane = float2(dot(position, u.xyz) - u.w, dot(position, v.xyz) - v.w);
    float2 uv = plane * layer.w + 0.5;
    float edge = min(0.5 - abs(uv.x - 0.5), 0.5 - abs(uv.y - 0.5));
    if (edge <= 0.0)
        return 1.0;

    // Decode before filtering so empty texels cannot shift the cloud front.
    float receiverKm = dot(position, toLight) * 0.001;
    uint width, height;
    VolumetricCloudVisibility.GetDimensions(width, height);
    float2 texel = uv * float2(width, height) - 0.5;
    int2 p = int2(floor(texel));
    int2 lo = max(p, int2(0));
    int2 hi = min(p + 1, int2(width, height) - 1);
    float2 f = frac(texel);
    float a = lerp(CloudTransmission(lo, receiverKm), CloudTransmission(int2(hi.x, lo.y), receiverKm), f.x);
    float b = lerp(CloudTransmission(int2(lo.x, hi.y), receiverKm), CloudTransmission(hi, receiverKm), f.x);
    return lerp(1.0, lerp(a, b, f.y), saturate(edge * 20.0));
}

[shader("fragment")]
FDeferredLightingOutput DirectionalLightMain(VSOutput input)
{
    int2 pixel = int2(input.pos.xy);
    FGBufferRecord record = LoadDeferredRecord(pixel);
    if ((record.flags & GBufferLitModelMask) == 0u)
        discard;
    float3 viewPosition, worldPosition;
    if (!ReconstructDeferredPosition(input, pixel, viewPosition, worldPosition))
        discard;
    FSurfaceLightingFrame frame = BuildSurfaceLightingFrame(
        worldPosition, record.shadingNormal, Lighting.ViewPosition.xyz);
    float3 toLight = normalize(-Directional.Direction.xyz);
    float attenuation = 1.0;
    if (Directional.DirectionalShadowEnabled != 0)
    {
        // Normal maps can face the light even when the geometric normal does not.
        bool diagnostic = Lighting.DirectionalShadowControl.y > 0.5;
        if (diagnostic || dot(frame.normal, toLight) > 0.0)
        {
            FDirectionalShadowSample shadow = EvaluateDirectionalShadow(
                worldPosition,
                record.geometricNormal,
                Lighting.DirectionalShadowControl,
                Lighting.DirectionalShadowViewDepthTransform,
                Lighting.DirectionalShadowSplitDepths,
                Lighting.DirectionalShadowLightTransition,
                Lighting.DirectionalShadowCascades,
                DirectionalShadowTexture,
                DirectionalShadowSampler);
            if (diagnostic)
                return MakeDeferredLightingOutput(float4(shadow.diagnosticColor, record.effectiveOpacity));
            attenuation = shadow.attenuation;
        }
    }
    if (Directional.ContactVisibilityDebug != 0)
    {
        float visibility = ContactVisibility.Load(int3(pixel, 0));
        return MakeDeferredLightingOutput(float4(1.0 - visibility, 0.0, 0.0, 1.0));
    }
    if (Directional.ContactVisibilityEnabled != 0)
        attenuation *= ContactVisibility.Load(int3(pixel, 0));
    if (Directional.CloudShadowStrength > 0.0)
        attenuation *= lerp(1.0, SampleCloudShadow(worldPosition, toLight), Directional.CloudShadowStrength);
    float3 direct = EvaluateSurfaceDirectionalLighting(
        record.baseColor, record.metallic, record.specular, record.roughness,
        frame, toLight, Directional.ColorIntensity.rgb * Directional.ColorIntensity.a, attenuation,
        record.clearCoat, record.clearCoatRoughness);
    return MakeDeferredLightingOutput(float4(direct, 0.0));
}
