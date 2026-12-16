#if !DURIN_GENERATED_MATERIAL
module QualificationMaterialEntry;
import Material.MeshUniforms;
#include "../Material/MaterialVertexOutput.slang"
ConstantBuffer<MaterialViewUniform> MaterialView;
#endif

#if !DURIN_GENERATED_MATERIAL || DURIN_MATERIAL_VERTEX_STAGE
struct Input {
 float3 position: POSITION; float4 normal: NORMAL; float4 tangent: TANGENT;
 float2 uv0:TEXCOORD0; float2 uv1:TEXCOORD1; float2 uv2:TEXCOORD2; float2 uv3:TEXCOORD3; float4 color:COLOR; float4 instanceOffset:TEXCOORD4;
};
struct DeformationData { float4 displacementScale; };
ConstantBuffer<MaterialPrimitiveUniform> Transform;
ConstantBuffer<DeformationData> Deformation;
[shader("vertex")]
VSOutput VertexMain(Input input) {
 float3 p = input.position * Deformation.displacementScale.w + Deformation.displacementScale.xyz + input.instanceOffset.xyz;
#ifdef QUALIFICATION_SHIFT_VERTEX
 p.x += 0.25;
#endif
 MaterialPrimitiveUniform primitive = TranslateMaterialPrimitive(Transform, MaterialView);
 VSOutput o = (VSOutput)0; o.pos=mul(MaterialView.WorldToClip,mul(primitive.LocalToWorld,float4(p,1))); o.color=input.color;
 o.worldPosition=mul(primitive.LocalToWorld,float4(p,1)).xyz;
 o.worldNormal=mul(Transform.NormalToWorld,float4(input.normal.xyz,0)).xyz;
 o.worldTangent=float4(mul(Transform.LocalToWorld,float4(input.tangent.xyz,0)).xyz,input.tangent.w*Transform.TransformParams.x);
 o.uv0=input.uv0; o.uv1=input.uv1; o.uv2=input.uv2; o.uv3=input.uv3;
#if DURIN_GENERATED_MATERIAL
 float3 offset;
 VSOutput output = EvaluateGeneratedVertex(o, primitive, offset);
 output.pos += mul(MaterialView.WorldToClip, float4(offset, 0.0));
 return output;
#else
 return o;
#endif
}
#endif
