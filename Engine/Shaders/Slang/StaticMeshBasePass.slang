module StaticMeshBasePass;

import VertexFactory.LocalVertexFactory;
#if DURIN_SPLINE_MESH
import VertexFactory.SplineMeshVertexFactory;
#endif
import Material.MeshUniforms;
import SceneData;

#include "Material/MaterialVertexOutput.slang"

#define MATERIAL_PARAMETER(Owner, Name, Type, Reflected, Runtime, Optional, Usage) Type Name;
#include "Material/ViewParameters.inl"
#undef MATERIAL_PARAMETER

#if DURIN_SPLINE_MESH
#define MATERIAL_PARAMETER(Owner, Name, Type, Reflected, Runtime, Optional, Usage) Type Name;
#include "Material/SplineParameters.inl"
#undef MATERIAL_PARAMETER

#endif

VSOutput EvaluateMeshGeometry(FLocalVertexFactoryInput input, uint instanceId)
{
#if DURIN_SPLINE_MESH
    FLocalVertexFactoryIntermediates vertex =
        GetSplineMeshVertexFactoryIntermediates(input, SplineMesh);
#else
    FLocalVertexFactoryIntermediates vertex =
        GetLocalVertexFactoryIntermediates(input);
#endif
    VSOutput output;
    const MaterialPrimitiveUniform selectedMaterialPrimitive = TranslateMaterialPrimitive(GetMaterialPrimitiveData(instanceId), MaterialView);
    output.pos = mul(MaterialView.WorldToClip,
        mul(selectedMaterialPrimitive.LocalToWorld, float4(vertex.localPosition, 1.0)));
    output.color = vertex.color;
    output.worldPosition = mul(selectedMaterialPrimitive.LocalToWorld, float4(vertex.localPosition, 1.0)).xyz;
    output.worldNormal = mul(selectedMaterialPrimitive.NormalToWorld, float4(vertex.localNormal, 0.0)).xyz;
    float3 worldTangent = mul(selectedMaterialPrimitive.LocalToWorld, float4(vertex.localTangent.xyz, 0.0)).xyz;
    output.worldTangent = float4(worldTangent, vertex.localTangent.w * selectedMaterialPrimitive.TransformParams.x);
    output.uv0 = vertex.texCoords[0];
    output.uv1 = vertex.texCoords[1];
    output.uv2 = vertex.texCoords[2];
    output.uv3 = vertex.texCoords[3];

    output.pos = ApplyShadowNearClamp(output.pos, MaterialView.Parameters.y);
    return output;
}

#if DURIN_SPLINE_MESH
[shader("vertex")]
VSOutput SplineVertexMain(FLocalVertexFactoryInput input, uint instanceId : SV_InstanceID, uint firstInstance : SV_StartInstanceLocation)
{
    return EvaluateMeshGeometry(input, ResolveSceneInstanceId(instanceId, firstInstance));
}
#endif

[shader("vertex")]
VSOutput VertexMain(FLocalVertexFactoryInput input, uint instanceId : SV_InstanceID, uint firstInstance : SV_StartInstanceLocation)
{
    return EvaluateMeshGeometry(input, ResolveSceneInstanceId(instanceId, firstInstance));
}
