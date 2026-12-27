
#include "DeferredSurface.inl"

ByteAddressBuffer SkyIrradianceSH;
TextureCube<float4> EnvironmentPrefiltered;
Texture2D<float4> EnvironmentBrdfLut;
SamplerState EnvironmentSampler;
ConstantBuffer<FDeferredLightingUniform> Deferred;
ByteAddressBuffer LocalLights;
Texture2D<float> GroundTruthAmbientOcclusionResolved;

[shader("fragment")]
FDeferredLightingOutput ProductionFragmentMain(VSOutput input)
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
    float3 local = AccumulateViewLocalLights(float3(0.0), record.baseColor, record.metallic, record.specular, record.roughness,
        worldPosition, frame, LocalLights, min(Deferred.StandardDeferredStart, Lighting.NumGridLights), uint2(input.pos.xy), record.clearCoat, record.clearCoatRoughness);

    FIncidentReflections incident = {float3(0), float3(0), 1.0};
#if LOCAL_REFLECTIONS
    incident = CompositeSphereCaptures(worldPosition, frame.reflectionDirection,
        record.roughness, record.clearCoat, record.clearCoatRoughness, EnvironmentSampler);
#endif
    float3 environment = EvaluateSurfaceEnvironmentLighting(
        record.baseColor,
        record.metallic,
        record.specular,
        record.roughness,
		record.ambientOcclusion * (Deferred.AmbientOcclusionEnabled != 0
			? GroundTruthAmbientOcclusionResolved.Load(int3(pixel, 0)) : 1.0),
        frame,
        SkyIrradianceSH,
        EnvironmentPrefiltered,
        EnvironmentBrdfLut,
        EnvironmentSampler, Lighting.EnvironmentRotation, Lighting.EnvironmentControl, record.clearCoat, record.clearCoatRoughness, incident);
    return MakeDeferredLightingOutput(ComposeSurfaceLighting(
        local, environment, float3(0.0), record.effectiveOpacity));
}
