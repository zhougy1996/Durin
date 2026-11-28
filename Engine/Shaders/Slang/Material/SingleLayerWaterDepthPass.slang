#if DURIN_GENERATED_MATERIAL && DURIN_MATERIAL_SHADING_MODEL == 3
[shader("fragment")]
float SingleLayerWaterDepthFragmentMain(VSOutput input) : SV_Target0
{
#if DURIN_MATERIAL_BLEND_MODE == 1
    if (RejectMaterialMask(EvaluateGeneratedMaterial(input).opacityMask,
            asfloat(uint(DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS))))
        discard;
#endif
    return 1.0;
}
#endif
