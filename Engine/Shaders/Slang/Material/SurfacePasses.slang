// Pass execution owns lighting, attachments and geometry entry bodies.
// Included after generated evaluation functions; the environment includes this
// file without instantiation so its exact bytes participate in dependency identity.
#if !DURIN_GENERATED_MATERIAL
#define DURIN_MATERIAL_PARAMETER(Owner, Name, Type, Reflected, Runtime, Optional, Usage)
#include "SkyParameters.inl"
#include "HitProxyParameters.inl"
#undef DURIN_MATERIAL_PARAMETER
#endif
#if DURIN_GENERATED_MATERIAL
#if DURIN_MATERIAL_PIXEL_STAGE

#if DURIN_MATERIAL_SHADING_MODEL == 1
import ProceduralSky;

struct MaterialSkyUniform
{
    FProceduralSkyUniform ProceduralSky;
    float4 RayBasis[3];
    float4 Viewport;
};
#define DURIN_MATERIAL_PARAMETER(Owner, Name, Type, Reflected, Runtime, Optional, Usage) Type Name;
#include "SkyParameters.inl"
#undef DURIN_MATERIAL_PARAMETER

// The cube direction is homogeneous. Its unnormalized camera ray is affine in
// screen space, so its footprint is independent of framebuffer quad alignment.
float4 SampleSkyViewRay(TextureCube<float4> texture, SamplerState samplerState, float2 pixel)
{
    float2 uv = (pixel - MaterialSky.Viewport.xy) * MaterialSky.Viewport.zw;
    float2 ndc = uv * 2.0 - 1.0;
    float3 ray = MaterialSky.RayBasis[2].xyz + ndc.x * MaterialSky.RayBasis[0].xyz + ndc.y * MaterialSky.RayBasis[1].xyz;
    return texture.SampleGrad(samplerState, ray, 2.0 * MaterialSky.Viewport.z * MaterialSky.RayBasis[0].xyz,
        2.0 * MaterialSky.Viewport.w * MaterialSky.RayBasis[1].xyz);
}

[shader("fragment")]
float4 SkydomeMain(float4 position : SV_Position, float3 localDirection : TEXCOORD0, float2 uv : TEXCOORD1) : SV_Target0
{
    float3 direction = normalize(localDirection);
    VSOutput input = (VSOutput)0;
    input.pos = position;
    input.worldPosition = direction;
    input.worldNormal = direction;
    input.uv0 = uv;
    input.color = float4(1);
#if DURIN_MATERIAL_PROCEDURAL_SKY
    float3 radiance = MaterialSky.ProceduralSky.ToSunEnabled.w > 0.5
        ? EvaluateProceduralSky(MaterialSky.ProceduralSky, direction) : float3(0);
    return float4(EvaluateGeneratedMaterial(input, radiance).emissive, 1);
#else
    return float4(EvaluateGeneratedMaterial(input).emissive, 1);
#endif
}
#endif

struct FResolvedGeneratedSurfaceShading
{
    FMaterialNormalFrame normalFrame;
    float effectiveRoughness;
};
FResolvedGeneratedSurfaceShading ResolveGeneratedSurfaceShading(
    VSOutput input, FMaterialSurface surface, bool isFrontFace)
{
    FResolvedGeneratedSurfaceShading result;
    result.normalFrame = EvaluateMaterialNormalFrame(input.worldNormal,
        input.worldTangent, surface.tangentNormal, isFrontFace);
    result.effectiveRoughness = FilterSpecularRoughness(surface.roughness,
        result.normalFrame.shadingNormal, MaterialView.Parameters.w > 0.5);
    return result;
}
struct HitProxyUniform { uint4 Id; float4 ViewOrigin; };
#define DURIN_MATERIAL_PARAMETER(Owner, Name, Type, Reflected, Runtime, Optional, Usage) Type Name;
#include "HitProxyParameters.inl"
#undef DURIN_MATERIAL_PARAMETER

[shader("fragment")]
uint2 HitProxyFragmentMain(VSOutput input) : SV_Target0
{
#if DURIN_MATERIAL_BLEND_MODE == 1
    float mask = EvaluateGeneratedMaterial(input).opacityMask;
    if (mask < asfloat(uint(DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS))) discard;
#endif
    return uint2(HitProxy.Id.x, asuint(length(input.worldPosition - HitProxy.ViewOrigin.xyz)));
}
[shader("fragment")]
void ShadowFragmentMain(VSOutput input)
{
#if DURIN_MATERIAL_BLEND_MODE == 1
        float mask = EvaluateGeneratedMaterial(input).opacityMask;
    if (mask < asfloat(uint(DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS)))
        discard;
#endif
}
[shader("fragment")]
float4 FragmentMain(
    VSOutput input, bool isFrontFace : SV_IsFrontFace) : SV_Target0
{
    FMaterialSurface s = EvaluateGeneratedMaterial(input);
    FResolvedGeneratedSurfaceShading shading;
#if DURIN_MATERIAL_SHADING_MODEL != 1
    shading = ResolveGeneratedSurfaceShading(input, s, isFrontFace);
#endif
#if DURIN_MATERIAL_BLEND_MODE == 1
    if (RejectMaterialMask(s.opacityMask, asfloat(uint(
            DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS))))
        discard;
#endif
#if DURIN_MATERIAL_SHADING_MODEL == 1
    return float4(s.emissive, s.opacity);
#else
    if (MaterialView.Parameters.z < 0.5) return float4(s.baseColor + s.emissive, s.opacity);
    FSurfaceLightingFrame lightingFrame = BuildSurfaceLightingFrame(
        input.worldPosition, shading.normalFrame.shadingNormal,
        Lighting.ViewPosition.xyz);
    float3 direct = float3(0.0);
    if (Lighting.Counts.x > 0u)
    {
        float3 toLight = SafeSurfaceNormal(-Lighting.DirectionalDirection.xyz);
        float3 radiance = Lighting.DirectionalColorIntensity.rgb
            * Lighting.DirectionalColorIntensity.a;
        FDirectionalShadowSample shadow;
        shadow.attenuation = 1.0;
        shadow.diagnosticColor = float3(1.0);
        // Match the BRDF's mapped shading normal, preserving diagnostic output.
        if (Lighting.DirectionalShadowControl.y > 0.5
            || dot(lightingFrame.normal, toLight) > 0.0)
            shadow = EvaluateDirectionalShadow(
                input.worldPosition, shading.normalFrame.geometricNormal,
                Lighting.DirectionalShadowControl,
                Lighting.DirectionalShadowViewDepthTransform,
                Lighting.DirectionalShadowSplitDepths,
                Lighting.DirectionalShadowLightTransition,
                Lighting.DirectionalShadowCascades,
                DirectionalShadowTexture, DirectionalShadowSampler);
        if (Lighting.DirectionalShadowControl.y > 0.5)
            return float4(shadow.diagnosticColor, s.opacity);
        direct += EvaluateSurfaceDirectionalLighting(s.baseColor, s.metallic, s.specular,
            shading.effectiveRoughness, lightingFrame, toLight, radiance,
            shadow.attenuation, s.clearCoat, s.clearCoatRoughness);
    }
    direct = AccumulateViewLocalLights(direct, s.baseColor, s.metallic, s.specular, shading.effectiveRoughness,
        input.worldPosition, lightingFrame, LocalLights, Lighting.Counts.y, s.clearCoat, s.clearCoatRoughness);
    float3 environment = EvaluateSurfaceEnvironmentLighting(s.baseColor,
        s.metallic, s.specular, shading.effectiveRoughness, s.ambientOcclusion,
        lightingFrame, EnvironmentIrradiance, EnvironmentPrefiltered,
        EnvironmentBrdfLut, EnvironmentSampler, Lighting.EnvironmentRotation, Lighting.EnvironmentControl, s.clearCoat, s.clearCoatRoughness);
    return ComposeSurfaceLighting(direct, environment, s.emissive, s.opacity);
#endif
}

#endif
#endif
