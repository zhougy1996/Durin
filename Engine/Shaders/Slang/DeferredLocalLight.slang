module DeferredLocalLight;
import Lighting.DeferredView;
import Lighting.ViewLightingUniform;
import Lighting.SurfaceLighting;
import Material.GBufferDecode;

struct FLightVolume
{
    float4 ClipRows[4];
    FForwardLocalLightUniform Light;
};
ConstantBuffer<FLightVolume> Volume;
ConstantBuffer<FDeferredDirectionalViewUniform> View;
Texture2D<float4> GBufferMaterial;
Texture2D<float4> GBufferNormals;
Texture2D<float4> GBufferSurface;
Texture2D<float4> GBufferModelData;
Texture2D<float> SceneDepth;

[shader("vertex")]
float4 VolumeVS(float4 vertex : POSITION) : SV_Position
{
    float3 local = vertex.xyz;
    if (Volume.Light.DirectionType.w > 0.5)
    {
        // Rings run from the cap pole through the outer-cone rim to the apex.
        float angle = min(vertex.w, 1.0) * acos(clamp(Volume.Light.SpotCone.y, -1.0, 1.0));
        float radial, axial;
        sincos(angle, radial, axial);
        float2 azimuth = vertex.xy / max(length(vertex.xy), 1e-8);
        local = float3(azimuth * radial, axial) * min(2.0 - vertex.w, 1.0);
    }
    float4 p = float4(local, 1);
    float4 clip = float4(dot(Volume.ClipRows[0], p), dot(Volume.ClipRows[1], p),
        dot(Volume.ClipRows[2], p), dot(Volume.ClipRows[3], p));
    return clip;
}

[shader("fragment")]
[earlydepthstencil]
float4 VolumePS(float4 pos : SV_Position) : SV_Target0
{
    int3 pixel = int3(pos.xy, 0);
    FGBufferRecord r = DecodeGBuffer(GBufferMaterial.Load(pixel), GBufferNormals.Load(pixel),
        GBufferSurface.Load(pixel), GBufferModelData.Load(pixel));
    if ((r.flags & GBufferLitModelMask) == 0) discard;
    float2 uv = (pos.xy - View.ViewOrigin) * View.Params.xy;
    float3 v;
    if (!ReconstructViewPositionAnalytic(View.ProjectionRow0, View.ProjectionRow1,
        View.ProjectionRow2, View.ProjectionRow3, 2 * uv - 1, SceneDepth.Load(pixel), v)) discard;
    float4 h = mul(View.ViewToWorld, float4(v, 1));
    if (!all(isfinite(h)) || abs(h.w) <= 1e-8) discard;
    float3 world = h.xyz / h.w;
    float3 d = (world - Volume.Light.PositionInverseRange.xyz) * Volume.Light.PositionInverseRange.w;
    if (dot(d, d) >= 1) discard;
    return float4(EvaluateSurfaceLocalLighting(r.baseColor, r.metallic, r.specular, r.roughness, world,
        BuildSurfaceLightingFrame(world, r.shadingNormal, float3(0)), Volume.Light, r.clearCoat, r.clearCoatRoughness), 0);
}
