module SurfaceLighting;

import Lighting.PBRLighting;
import Lighting.ViewLightingUniform;

public struct FSurfaceLightingFrame
{
    public float3 normal;
    public float3 toView;
    public float NoV;
    public float3 reflectionDirection;
};

public FSurfaceLightingFrame BuildSurfaceLightingFrameFromViewVector(float3 shadingNormal, float3 viewVector)
{
    FSurfaceLightingFrame result;
    result.normal = shadingNormal;
    float viewLengthSquared = dot(viewVector, viewVector);
    result.toView = viewLengthSquared > 1.0e-8
        ? viewVector * rsqrt(viewLengthSquared)
        : float3(0.0);
    result.NoV = saturate(dot(result.normal, result.toView));
    result.reflectionDirection = reflect(-result.toView, result.normal);
    return result;
}

public FSurfaceLightingFrame BuildSurfaceLightingFrame(
    float3 worldPosition, float3 shadingNormal, float3 viewPosition)
{
    return BuildSurfaceLightingFrameFromViewVector(shadingNormal, viewPosition - worldPosition);
}

public float3 EvaluateSurfaceDirectionalLighting(
    float3 baseColor,
    float metallic,
    float specular,
    float roughness,
    FSurfaceLightingFrame frame,
    float3 toLight,
    float3 radiance,
    float shadowAttenuation, float clearCoat = 0.0, float clearCoatRoughness = 0.1, float diffuseWeight = 1.0)
{
    return EvaluatePBRDirectLighting(
        baseColor, metallic, specular, roughness, frame.normal,
        toLight, frame.toView, radiance, clearCoat, clearCoatRoughness, diffuseWeight) * shadowAttenuation;
}

public float3 EvaluateSurfaceLocalLighting(
    float3 baseColor,
    float metallic,
    float specular,
    float roughness,
    float3 worldPosition,
    FSurfaceLightingFrame frame,
    FForwardLocalLightUniform light, float clearCoat = 0.0, float clearCoatRoughness = 0.1)
{
    float3 lightVector = light.PositionInverseRange.xyz - worldPosition;
    float distanceSquared = dot(lightVector, lightVector);
    float3 toLight = distanceSquared > 1.0e-8
        ? lightVector * rsqrt(distanceSquared) : float3(0.0);
    float normalizedDistance = sqrt(max(distanceSquared, 0.0))
        * light.PositionInverseRange.w;
    float rangeBase = 1.0 - saturate(
        normalizedDistance * normalizedDistance);
    float rangeAttenuation = rangeBase * rangeBase;
    float inverseSquare = 1.0 / max(distanceSquared, 0.0025);
    float coneAttenuation = 1.0;
    if (light.DirectionType.w > 0.5)
    {
        float angleCosine = dot(light.DirectionType.xyz, -toLight);
        if (light.SpotCone.w > 0.5)
            coneAttenuation = angleCosine > light.SpotCone.y ? 1.0 : 0.0;
        else
        {
            float coneValue = saturate(
                (angleCosine - light.SpotCone.y) * light.SpotCone.z);
            coneAttenuation = coneValue * coneValue
                * (3.0 - 2.0 * coneValue);
        }
    }
    float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a
        * inverseSquare * rangeAttenuation * coneAttenuation;
    return EvaluatePBRDirectLighting(
        baseColor, metallic, specular, roughness, frame.normal,
        toLight, frame.toView, radiance, clearCoat, clearCoatRoughness);
}

public float3 AccumulateViewLocalLights(float3 result, float3 baseColor, float metallic, float specular, float roughness,
    float3 worldPosition, FSurfaceLightingFrame frame, ByteAddressBuffer records, uint count, uint2 pixel, float clearCoat = 0.0, float clearCoatRoughness = 0.1)
{
    if (count == 0) return result;
    uint4 grid = records.Load4(0);
    uint4 layout = records.Load4(16);
    float3 zParams = asfloat(records.Load3(32));
    float depth = dot(float4(worldPosition, 1), asfloat(records.Load4(48)));
    uint z = uint(clamp(log2(max(1.0, depth * zParams.x + zParams.y)) * zParams.z, 0.0, float(layout.y - 1)));
    uint2 tile = min((max(pixel, grid.xy) - grid.xy) >> layout.x, grid.zw - 1);
    uint cell = (z * grid.w + tile.y) * grid.z + tile.x;
    uint2 list = records.Load2(records.Load(68) + cell * 8);
    for (uint i = 0; i < list.y; ++i)
    {
        uint index = records.Load(layout.w + (list.x + i) * 4);
        // LightGridInjection emits indices in record order, even for a shared forward grid.
        if (index >= count) break;
        uint offset = 80 + index * 64;
        FForwardLocalLightUniform light;
        light.PositionInverseRange = asfloat(records.Load4(offset));
        light.DirectionType = asfloat(records.Load4(offset + 16));
        light.ColorIntensity = asfloat(records.Load4(offset + 32));
        light.SpotCone = asfloat(records.Load4(offset + 48));
        result += EvaluateSurfaceLocalLighting(baseColor, metallic, specular, roughness, worldPosition, frame, light, clearCoat, clearCoatRoughness);
    }
    return result;
}

// The cosine kernel is folded into the seven rows during sky projection.
public float3 EvaluateSkyIrradianceSH(ByteAddressBuffer sh, float3 n)
{
    float4 linear = float4(n, 1.0);
    float4 quadratic = n.xyzz * n.yzzx;
    float3 result = float3(dot(asfloat(sh.Load4(0)), linear),
        dot(asfloat(sh.Load4(16)), linear), dot(asfloat(sh.Load4(32)), linear));
    result += float3(dot(asfloat(sh.Load4(48)), quadratic),
        dot(asfloat(sh.Load4(64)), quadratic), dot(asfloat(sh.Load4(80)), quadratic));
    result += asfloat(sh.Load4(96)).xyz * (n.x * n.x - n.y * n.y);
    return max(result, 0.0);
}

public float3 EvaluateSurfaceEnvironmentLighting(
    float3 baseColor,
    float metallic,
    float specular,
    float roughness,
    float ambientOcclusion,
    FSurfaceLightingFrame frame,
    ByteAddressBuffer irradianceSH,
    TextureCube<float4> prefilteredTexture,
    Texture2D<float4> brdfLutTexture,
    SamplerState environmentSampler,
    float4 environmentRotation, float4 environmentControl, float clearCoat = 0.0, float clearCoatRoughness = 0.1)
{
    float3 normal = frame.normal + 2.0 * cross(environmentRotation.xyz,
        cross(environmentRotation.xyz, frame.normal) + environmentRotation.w * frame.normal);
    float3 reflection = frame.reflectionDirection + 2.0 * cross(environmentRotation.xyz,
        cross(environmentRotation.xyz, frame.reflectionDirection) + environmentRotation.w * frame.reflectionDirection);
    float3 irradiance = EvaluateSkyIrradianceSH(irradianceSH, normal) * environmentControl.x;
    float3 prefiltered = prefilteredTexture.SampleLevel(
        environmentSampler, reflection,
        roughness * environmentControl.y).rgb * environmentControl.x;
    float2 environmentBrdf = brdfLutTexture.Sample(
        environmentSampler, float2(frame.NoV, roughness)).rg;
    float3 base = EvaluatePBREnvironmentLighting(
        baseColor, metallic, specular, roughness, ambientOcclusion,
        frame.NoV, irradiance, prefiltered, environmentBrdf);
    float c = saturate(clearCoat);
    if (c == 0.0) return base;
    float rc = clamp(clearCoatRoughness, 0.045, 1.0);
    float3 coatPrefiltered = prefilteredTexture.SampleLevel(environmentSampler, reflection,
        rc * environmentControl.y).rgb * environmentControl.x;
    float2 coatBrdf = brdfLutTexture.Sample(environmentSampler, float2(frame.NoV, rc)).rg;
    float Fc = 0.04 + 0.96 * pow(1.0 - frame.NoV, 5.0);
    float attenuation = 1.0 - c * Fc;
    return attenuation * attenuation * base
        + c * coatPrefiltered * (0.04 * coatBrdf.x + coatBrdf.y) * ambientOcclusion;
}

public float4 ComposeSurfaceLighting(
    float3 direct,
    float3 environment,
    float3 emissive,
    float effectiveOpacity)
{
    return float4(
        direct + environment + emissive,
        effectiveOpacity);
}
