module DeferredReflectionLighting;

import Lighting.SurfaceLighting;

struct FSphereCapture
{
    float4 CenterRadius;
    float4 SlotBrightness;
};
struct FReflectionEnvironment
{
    uint Count;
    float MaxMip;
    float2 Padding;
    FSphereCapture Captures[16];
};
ConstantBuffer<FReflectionEnvironment> ReflectionEnvironment;
TextureCubeArray<float4> ReflectionCubes;

FIncidentReflections CompositeSphereCaptures(float3 position, float3 ray, float roughness,
    float coat, float coatRoughness, SamplerState state)
{
    FIncidentReflections result = {float3(0), float3(0), 1.0};
    for (uint i = 0; i < ReflectionEnvironment.Count && result.remaining > 0; ++i)
    {
        FSphereCapture capture = ReflectionEnvironment.Captures[i];
        float3 offset = (position - capture.CenterRadius.xyz) / capture.CenterRadius.w;
        float d2 = dot(offset, offset);
        if (d2 >= 1) continue;
        // Positive intersection of the reflected ray with the unit influence sphere.
        float b = dot(ray, offset);
        float3 hit = offset + ray * (sqrt(b * b + 1 - d2) - b);
        float4 lookup = float4(hit, capture.SlotBrightness.x);
        float weight = result.remaining * (1 - smoothstep(0.6, 1.0, sqrt(d2)));
        result.remaining -= weight;
        weight *= capture.SlotBrightness.y;
        result.base += weight * ReflectionCubes.SampleLevel(state, lookup, roughness * ReflectionEnvironment.MaxMip).rgb;
        if (coat > 0)
            result.coat += weight * ReflectionCubes.SampleLevel(state, lookup, coatRoughness * ReflectionEnvironment.MaxMip).rgb;
    }
    return result;
}

#define LOCAL_REFLECTIONS 1
#include "DeferredProductionLighting.inl"
