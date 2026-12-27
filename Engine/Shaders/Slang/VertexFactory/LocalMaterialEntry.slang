#if DURIN_GENERATED_MATERIAL && DURIN_MATERIAL_VERTEX_STAGE
[shader("vertex")]
VSOutput VertexMain(FLocalVertexFactoryInput input)
{
    return EvaluateGeneratedGeometry(GetLocalVertexFactoryIntermediates(input), input.sceneInstanceId);
}

#endif
