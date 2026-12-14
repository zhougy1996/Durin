module DeferredDirectionalLighting;

#include "DeferredSurface.inl"

Texture2DArray<float> DirectionalShadowTexture;
SamplerComparisonState DirectionalShadowSampler;
ConstantBuffer<FDirectionalLightUniform> Directional;
Texture2D<float> ContactVisibility;
Texture2D<float> VolumetricCloudVisibility;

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
    if (Directional.CloudVisibilityEnabled != 0)
        attenuation *= VolumetricCloudVisibility.Load(int3(pixel, 0));
    float3 direct = EvaluateSurfaceDirectionalLighting(
        record.baseColor, record.metallic, record.specular, record.roughness,
        frame, toLight, Directional.ColorIntensity.rgb * Directional.ColorIntensity.a, attenuation,
        record.clearCoat, record.clearCoatRoughness);
    return MakeDeferredLightingOutput(float4(direct, 0.0));
}
