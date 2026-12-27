#if !DURIN_GENERATED_MATERIAL
#define MATERIAL_PARAMETER(Owner, Name, Type, BindingType, Optional, Usage)
#include "../Material/SplineParameters.inl"
#undef MATERIAL_PARAMETER
#endif
#if DURIN_GENERATED_MATERIAL && DURIN_MATERIAL_VERTEX_STAGE
#define MATERIAL_PARAMETER(Owner, Name, Type, BindingType, Optional, Usage) Type Name;
#include "../Material/SplineParameters.inl"
#undef MATERIAL_PARAMETER

[shader("vertex")]
VSOutput SplineVertexMain(FLocalVertexFactoryInput input)
{
    return EvaluateGeneratedGeometry(GetSplineMeshVertexFactoryIntermediates(input, SplineMesh), input.sceneInstanceId);
}


#endif
