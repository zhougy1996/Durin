import Material.GBufferDecode;

#if DURIN_GENERATED_MATERIAL
struct GeometryPassFragmentOutput
{
    float4 material : SV_Target0;
    float4 normals : SV_Target1;
    float4 surface : SV_Target2;
    float4 sceneColor : SV_Target3;
#if DURIN_MATERIAL_SHADING_MODEL == 2
    float4 modelData : SV_Target4;
#endif
};
[shader("fragment")]
GeometryPassFragmentOutput GeometryFragmentMain(
    VSOutput input, bool isFrontFace : SV_IsFrontFace)
{
#if DURIN_MATERIAL_SHADING_MODEL == 1
    discard;
    GeometryPassFragmentOutput empty = (GeometryPassFragmentOutput)0;
    return empty;
#else
    FMaterialSurface s = EvaluateGeneratedMaterial(input);
    FResolvedGeneratedSurfaceShading shading =
        ResolveGeneratedSurfaceShading(input, s, isFrontFace);
#if DURIN_MATERIAL_BLEND_MODE == 1
    if (RejectMaterialMask(s.opacityMask, asfloat(uint(
            DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS))))
        discard;
#endif
    GeometryPassFragmentOutput o;
    o.material = float4(s.baseColor, s.ambientOcclusion);
    o.normals = float4(
        EncodeOctahedralNormal(shading.normalFrame.shadingNormal),
        EncodeOctahedralNormal(shading.normalFrame.geometricNormal));
    o.surface = float4(s.metallic, s.specular, shading.effectiveRoughness, float(GBufferStandardLitFlag) / 255.0);
#if DURIN_MATERIAL_SHADING_MODEL == 2
    o.modelData = float4(s.clearCoat, s.clearCoatRoughness, 0.0, 0.0);
    o.surface.a = 2.0 / 255.0;
#endif
    o.sceneColor = float4(s.emissive, 1.0);
#if DURIN_MATERIAL_AUTHORED_SPECULAR
    o.surface.a += 128.0 / 255.0;
#endif
    return o;
#endif
}
#endif
