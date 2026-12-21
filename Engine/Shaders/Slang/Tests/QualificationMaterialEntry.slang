#if DURIN_GENERATED_MATERIAL && DURIN_MATERIAL_VERTEX_STAGE
struct DeformationData { float4 displacementScale; };
ConstantBuffer<DeformationData> Deformation;

[shader("vertex")]
VSOutput VertexMain(FLocalVertexFactoryInput input, float4 instanceOffset : TEXCOORD4,
    uint instanceId : SV_InstanceID, uint firstInstance : SV_StartInstanceLocation)
{
    FLocalVertexFactoryIntermediates vertex = GetLocalVertexFactoryIntermediates(input);
    vertex.localPosition = vertex.localPosition * Deformation.displacementScale.w
        + Deformation.displacementScale.xyz + instanceOffset.xyz;
#ifdef QUALIFICATION_SHIFT_VERTEX
    vertex.localPosition.x += 0.25;
#endif
    return EvaluateGeneratedGeometry(vertex, ResolveSceneInstanceId(instanceId, firstInstance));
}
#endif
