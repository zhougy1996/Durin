module VolumetricCloud;

import VolumetricCloudRay;

#include "VolumetricCloudVertex.inl"

struct VolumetricCloudUniform
{
    float4x4 InverseViewProjection;
    float4 Layer;       // min Z, max Z, max distance, extinction
    float4 Density;     // coverage, erosion, light extinction, ambient
    float4 Sampling;    // primary samples, light samples, cutoff, reserved
    float4 BaseFrequency;
    float4 DetailFrequency;
    float4 BasePhase;
    float4 DetailPhase;
    float4 Weather;     // frequency.xy, offset.zw
    float4 LightDirection;
    float4 LightColor;
    float4 AmbientColor;
    float4 CameraPosition;
    float4 Viewport;    // inverse cloud viewport extent.xy, cloud origin.zw
    float4 OutputViewport; // full-resolution origin.xy and extent.zw
    float4 Target;      // cloud extent.xy, output extent.zw
    float4 Jitter;      // subpixel cloud-target jitter.xy
};

Texture3D<float> BaseDensity;
Texture3D<float> DetailDensity;
Texture2D<float> WeatherTexture;
Texture2D<float> SceneDepth;
SamplerState DensitySampler;
ConstantBuffer<VolumetricCloudUniform> Params;
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> CloudOutput;

#include "VolumetricCloudDensity.inl"

float4 IntegrateCloud(int2 pixel)
{
    float2 localUV = (float2(pixel) + 0.5 + Params.Jitter.xy
        - Params.Viewport.zw)
        * Params.Viewport.xy;
    float3 origin = Params.CameraPosition.xyz;
    float3 direction;
    float nearDistance, farDistance;
    if (!IntersectCloudLayer(Params.InverseViewProjection, localUV, origin.z,
        Params.Layer.xyz, direction, nearDistance, farDistance))
        return float4(0.0, 0.0, 0.0, 1.0);

    int2 outputPixel = int2(clamp(
        floor(Params.OutputViewport.xy + localUV * Params.OutputViewport.zw),
        float2(0.0), Params.Target.zw - 1.0));
    float deviceDepth = SceneDepth.Load(int3(outputPixel, 0));
    bool sceneValid = deviceDepth > 0.001;
    if (sceneValid)
    {
        float3 opaqueWorld = ReconstructCloudWorld(Params.InverseViewProjection, localUV, deviceDepth);
        farDistance = min(farDistance, length(opaqueWorld - origin));
    }
    if (farDistance <= nearDistance)
        return float4(0.0, 0.0, 0.0, 1.0);

    int primaryCount = clamp((int)round(Params.Sampling.x), 1, 32);
    int lightCount = clamp((int)round(Params.Sampling.y), 0, 4);
    float stepDistance = (farDistance - nearDistance) / (float)primaryCount;
    float lightStep = (Params.Layer.y - Params.Layer.x)
        / (float)max(lightCount, 1);
    float3 toLight = normalize(Params.LightDirection.xyz);
    float3 radiance = 0.0;
    float transmittance = 1.0;
    for (int sampleIndex = 0; sampleIndex < primaryCount; ++sampleIndex)
    {
        float distance = nearDistance
            + ((float)sampleIndex + 0.5) * stepDistance;
        float3 position = origin + direction * distance;
        float density = SampleDensity(position);
        if (density <= 0.0)
            continue;
        float lightOpticalDepth = 0.0;
        for (int lightIndex = 0; lightIndex < lightCount; ++lightIndex)
        {
            float3 lightPosition = position + toLight
                * ((float)lightIndex + 0.5) * lightStep;
            lightOpticalDepth += SampleDensity(lightPosition)
                * Params.Density.z * lightStep;
        }
        float lightTransmittance = exp(-lightOpticalDepth);
        float stepTransmittance = exp(
            -density * Params.Layer.w * stepDistance);
        float scattered = 1.0 - stepTransmittance;
        const float anisotropy = 0.35;
        float cosTheta = clamp(dot(direction, toLight), -1.0, 1.0);
        float phase = (1.0 - anisotropy * anisotropy) / max(pow(
            1.0 + anisotropy * anisotropy
                - 2.0 * anisotropy * cosTheta, 1.5), 1.0e-4);
        float3 lighting = Params.Density.w * Params.AmbientColor.xyz
            + phase * lightTransmittance * Params.LightColor.xyz;
        radiance += transmittance * scattered * lighting;
        transmittance *= stepTransmittance;
        if (transmittance <= Params.Sampling.z)
        {
            transmittance = 0.0;
            break;
        }
    }
    return float4(radiance, transmittance);
}

[shader("fragment")]
float4 CloudFragmentMain(VSOutput input) : SV_Target0
{
    return IntegrateCloud(int2(input.pos.xy));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CloudComputeMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    uint targetWidth;
    uint targetHeight;
    CloudOutput.GetDimensions(targetWidth, targetHeight);
    if (dispatchThreadId.x >= targetWidth || dispatchThreadId.y >= targetHeight)
        return;
    int2 pixel = int2(dispatchThreadId.xy);
    int2 viewportOrigin = int2(Params.Viewport.zw);
    int2 viewportSize = max(int2(round(rcp(Params.Viewport.xy))), int2(1));
    bool insideViewport = all(pixel >= viewportOrigin)
        && all(pixel < viewportOrigin + viewportSize);
    CloudOutput[pixel] = insideViewport
        ? IntegrateCloud(pixel) : float4(0.0, 0.0, 0.0, 1.0);
}
