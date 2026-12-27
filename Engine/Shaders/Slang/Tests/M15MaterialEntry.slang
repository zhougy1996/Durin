struct FM15VFUniform { float4 Offset; };
#define MATERIAL_PARAMETER(Owner, Name, Type, BindingType, Optional, Usage) Type Name;
#include "M15VFParameters.inl"
#undef MATERIAL_PARAMETER
#if DURIN_GENERATED_MATERIAL && DURIN_MATERIAL_VERTEX_STAGE
[shader("vertex")]
VSOutput VertexMain(FLocalVertexFactoryInput input)
{
    VSOutput output = EvaluateGeneratedGeometry(GetLocalVertexFactoryIntermediates(input), input.sceneInstanceId);
    #if DURIN_M15_VF_PROOF == 38
    output.pos.xyz -= M15Offset.Offset.xyz;
#else
    output.pos.xyz += M15Offset.Offset.xyz;
#endif
    return output;
}
#endif

#if DURIN_GENERATED_MATERIAL && DURIN_MATERIAL_PIXEL_STAGE
[shader("fragment")]
float4 M15FragmentMain(VSOutput input) : SV_Target0
{
#if M15_OMIT_OFFSET
    return float4(0, 0, 0, 1);
#else
    return M15Offset.Offset;
#endif
}
#endif
