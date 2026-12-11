import Material.SingleLayerWaterLighting;

#if !DURIN_GENERATED_MATERIAL
#define MATERIAL_PARAMETER(Owner, Name, Type, Reflected, Runtime, Optional, Usage)
#include "SingleLayerWaterParameters.inl"
#undef MATERIAL_PARAMETER
#endif

#if DURIN_GENERATED_MATERIAL && DURIN_MATERIAL_SHADING_MODEL == 3 && DURIN_NUM_GetSingleLayerWaterMaterialOutput
struct SingleLayerWaterMaterialOutput
{
    float4 sceneColor : SV_Target0;
    float4 normalAndRoughness : SV_Target1;
    float4 specularF0 : SV_Target2;
};

#define MATERIAL_PARAMETER(Owner, Name, Type, Reflected, Runtime, Optional, Usage) Type Name;
#include "SingleLayerWaterParameters.inl"
#undef MATERIAL_PARAMETER

[shader("fragment")]
SingleLayerWaterMaterialOutput SingleLayerWaterFragmentMain(VSOutput input, bool isFrontFace : SV_IsFrontFace)
{
    int3 pixel = int3(int2(input.pos.xy), 0);
    FMaterialCustomOutputs customOutputs;
    FMaterialSurface surface = EvaluateGeneratedMaterial(input, customOutputs);
    float3 scattering = max(FiniteSurfaceColor(customOutputs.GetSingleLayerWaterMaterialOutput0(), 0.0), 0.0);
    float3 absorption = max(FiniteSurfaceColor(customOutputs.GetSingleLayerWaterMaterialOutput1(), 0.0), 0.0);
    float phaseG = clamp(FiniteSurfaceValue(customOutputs.GetSingleLayerWaterMaterialOutput2(), 0.0), -1.0, 1.0);
    float3 colorScale = max(FiniteSurfaceColor(customOutputs.GetSingleLayerWaterMaterialOutput3(), 1.0), 0.0);
    FResolvedGeneratedSurfaceShading shading = ResolveGeneratedSurfaceShading(input, surface, isFrontFace);
    float3 viewForward = WaterViewForward(WaterView);
    float3 surfaceInView = mul(MaterialView.WorldToView, float4(input.worldPosition, 1.0)).xyz;
    float surfaceDepth = dot(surfaceInView, viewForward);
    float slopeTolerance = max(abs(ddx_fine(surfaceDepth)), abs(ddy_fine(surfaceDepth)));
    if (WaterCoverage.Load(pixel) < 0.5)
        discard;
#if DURIN_MATERIAL_BLEND_MODE == 1
    if (RejectMaterialMask(surface.opacityMask, asfloat(uint(DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS))))
        discard;
#endif
    float3 normal = shading.normalFrame.shadingNormal;
    float roughness = shading.effectiveRoughness;
    float3 incident = WaterIncidentDirection(WaterView, surfaceInView, viewForward);
    FSurfaceLightingFrame frame = BuildSurfaceLightingFrameFromViewVector(normal, mul((float3x3)MaterialView.ViewToWorld, -incident));
    float waterIor = WaterIor(surface.specular);
    float4 viewport = MaterialView.Viewport;
    FWaterBackground background = SampleWaterBackground(WaterBackgroundColor, WaterBackgroundDepth, WaterCoverage, WaterView,
        viewport, input.pos.xy, viewForward, surfaceDepth, slopeTolerance, DURIN_MATERIAL_REFRACTION_METHOD != 0);
    float2 offset = 0.0;
#if DURIN_MATERIAL_REFRACTION_METHOD != 0
    float3 viewNormal = normalize(mul((float3x3)MaterialView.WorldToView, normal));
#if DURIN_MATERIAL_REFRACTION_METHOD == 3
    float3 vertexNormal = normalize(mul((float3x3)MaterialView.WorldToView, shading.normalFrame.geometricNormal));
    float3 distortionNormal = vertexNormal - viewNormal;
#else
    float3 distortionNormal = viewNormal;
#endif
#if DURIN_MATERIAL_REFRACTION_METHOD == 2
    float distortionStrength = waterIor;
#else
    float distortionStrength = surface.refraction;
#endif
    if (background.valid)
    {
        float2 distortion = WaterDistortionPixels(WaterView, viewport.zw, distortionNormal, viewForward, distortionStrength,
            max(background.depth - surfaceDepth, 0.0) * 100.0,
            asfloat(uint(DURIN_MATERIAL_REFRACTION_DEPTH_BIAS_BITS)), background.open);
        float2 target = ClampWaterPixel(ClampWaterPixel(input.pos.xy, viewport) + distortion, viewport);
        if (any(distortion != 0.0))
        {
            FWaterBackground refracted = SampleWaterBackground(WaterBackgroundColor, WaterBackgroundDepth, WaterCoverage, WaterView,
                viewport, target, viewForward, surfaceDepth, slopeTolerance, true);
            if (refracted.valid)
            {
                background = refracted;
                offset = target - input.pos.xy;
            }
        }
    }
#endif
    if (!background.valid) background.depth = surfaceDepth;
    float thicknessCm = max(background.depth - surfaceDepth, 0.0) * 100.0;
    float3 extinction = scattering + absorption;
    float3 transmission = WaterTransmission(extinction, thicknessCm, background.open);
    float3 scatterWeight = WaterIntegratedScattering(scattering, extinction, transmission);
    float3 bedLight = 1.0;
    if (background.valid && !background.open)
    {
        float3 bedInView = ReconstructWaterBed(WaterView, viewport, input.pos.xy, viewForward, background.depth);
        float3 bedInWorld = mul(MaterialView.ViewToWorld, float4(bedInView, 1.0)).xyz;
        bedLight = exp(-extinction * (max(input.worldPosition.z - bedInWorld.z, 0.0) * 100.0));
    }
    float shoreline = background.open ? 1.0 : saturate(thicknessCm * 0.02);
    float3 behind = background.radiance * bedLight * lerp(1.0, colorScale, shoreline);

    float3 rotatedNormal = normal + 2.0 * cross(Lighting.EnvironmentRotation.xyz,
        cross(Lighting.EnvironmentRotation.xyz, normal) + Lighting.EnvironmentRotation.w * normal);
    float3 ambient = EnvironmentIrradiance.SampleLevel(EnvironmentSampler, rotatedNormal, 0).rgb
        * Lighting.EnvironmentControl.x * surface.ambientOcclusion;
    float3 incoming = ambient * 0.079577471546;
    float3 direct = 0.0;
    if (Lighting.Counts.x > 0u)
    {
        float3 lightDirection = SafeSurfaceNormal(Lighting.DirectionalDirection.xyz);
        float3 radiance = Lighting.DirectionalColorIntensity.rgb * Lighting.DirectionalColorIntensity.a;
        FDirectionalShadowSample shadow = EvaluateDirectionalShadow(input.worldPosition, shading.normalFrame.geometricNormal,
            Lighting.DirectionalShadowControl, Lighting.DirectionalShadowViewDepthTransform,
            Lighting.DirectionalShadowSplitDepths, Lighting.DirectionalShadowLightTransition,
            Lighting.DirectionalShadowCascades, DirectionalShadowTexture, DirectionalShadowSampler);
        float3 ray = refract(-frame.toView, normal, 1.0 / waterIor);
        if (dot(ray, ray) > 0.0)
            incoming += radiance * shadow.attenuation * WaterSchlickPhase(phaseG, dot(lightDirection, ray));
        direct = EvaluateSurfaceDirectionalLighting(surface.baseColor, surface.metallic, surface.specular, roughness,
            frame, -lightDirection, radiance, shadow.attenuation, 0.0, 0.1, surface.opacity);
    }
    float f0 = 0.08 * surface.specular;
    float2 brdf = EnvironmentBrdfLut.SampleLevel(EnvironmentSampler, float2(frame.NoV, roughness), 0).rg;
    float3 scattered = incoming * scatterWeight * (1.0 - saturate(f0 * brdf.x + brdf.y));
    SingleLayerWaterMaterialOutput result;
    float3 color = surface.emissive + direct + (1.0 - surface.opacity) * (scattered + behind * transmission);
    if (WaterView.DepthParameters.y == 1.0) color = transmission;
    if (WaterView.DepthParameters.y == 2.0) color = bedLight;
    if (WaterView.DepthParameters.y == 3.0) color = float3(offset, float(background.valid));
    if (WaterView.DepthParameters.y == 4.0) color = normal;
    if (WaterView.DepthParameters.y == 5.0) color = float3(input.worldPosition.z, input.color.a, input.color.r);
    result.sceneColor = float4(color, 0.0);
    result.normalAndRoughness = float4(EncodeOctahedralNormal(normal), roughness, 1.0);
    result.specularF0 = float4(float3(f0), 0.0);
    return result;
}
#endif
