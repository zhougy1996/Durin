struct FM15VFUniform { float4 Offset; };
#define MATERIAL_PARAMETER(Owner, Name, Type, Reflected, Runtime, Optional, Usage) Type Name;
#include "M15VFParameters.inl"
#undef MATERIAL_PARAMETER
#if DURIN_GENERATED_MATERIAL && DURIN_MATERIAL_VERTEX_STAGE
[shader("vertex")]
VSOutput VertexMain(FLocalVertexFactoryInput input, uint instanceId : SV_InstanceID, uint firstInstance : SV_StartInstanceLocation)
{
    VSOutput output = EvaluateGeneratedGeometry(GetLocalVertexFactoryIntermediates(input), ResolveSceneInstanceId(instanceId, firstInstance));
    #if DURIN_M15_VF_PROOF == 38
    output.pos.xyz -= M15Offset.Offset.xyz;
#else
    output.pos.xyz += M15Offset.Offset.xyz;
#endif
    return output;
}
#endif
