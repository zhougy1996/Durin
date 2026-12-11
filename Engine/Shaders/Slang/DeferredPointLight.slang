module DeferredPointLight;
import Lighting.DeferredView;
import Lighting.ViewLightingUniform;
import Lighting.SurfaceLighting;
import Material.GBufferDecode;

struct FPointVolume
{
    float4 ClipRows[4];
    float4 PositionInverseRange;
    float4 ColorIntensity;
};
ConstantBuffer<FPointVolume> Point;
ConstantBuffer<FDeferredDirectionalViewUniform> View;
Texture2D<float4> GBufferMaterial;
Texture2D<float4> GBufferNormals;
Texture2D<float4> GBufferSurface;
Texture2D<float4> GBufferModelData;
Texture2D<float> SceneDepth;

[shader("vertex")]
float4 SphereVS(float3 unitPosition : POSITION) : SV_Position
{
    float4 p = float4(unitPosition, 1);
    float4 clip = float4(dot(Point.ClipRows[0], p), dot(Point.ClipRows[1], p),
        dot(Point.ClipRows[2], p), dot(Point.ClipRows[3], p));
    return clip;
}

[shader("fragment")]
[earlydepthstencil]
float4 PointPS(float4 pos : SV_Position) : SV_Target0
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
    float3 d = (world - Point.PositionInverseRange.xyz) * Point.PositionInverseRange.w;
    if (dot(d, d) >= 1) discard;
    FForwardLocalLightUniform light = {};
    light.PositionInverseRange = Point.PositionInverseRange;
    light.ColorIntensity = Point.ColorIntensity;
    return float4(EvaluateSurfaceLocalLighting(r.baseColor, r.metallic, r.specular, r.roughness, world,
        BuildSurfaceLightingFrame(world, r.shadingNormal, float3(0)), light, r.clearCoat, r.clearCoatRoughness), 0);
}
