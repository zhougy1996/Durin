module VolumetricCloudRay;

public float3 ReconstructCloudWorld(float4x4 inverseViewProjection, float2 uv, float deviceDepth)
{
    float4 world = mul(inverseViewProjection, float4(uv * 2.0 - 1.0, deviceDepth, 1.0));
    return world.xyz / world.w;
}

// Reversed Z. Layer holds the translated height bounds and maximum view distance.
public bool IntersectCloudLayer(float4x4 inverseViewProjection, float2 uv, float originZ,
    float3 layer, out float3 direction, out float nearDistance, out float farDistance)
{
    float3 nearWorld = ReconstructCloudWorld(inverseViewProjection, uv, 1.0);
    float3 farWorld = ReconstructCloudWorld(inverseViewProjection, uv, 0.0);
    direction = normalize(farWorld - nearWorld);
    nearDistance = 0.0;
    farDistance = layer.z;
    if (abs(direction.z) <= 1.0e-7)
        return originZ >= layer.x && originZ <= layer.y;
    float2 t = (layer.xy - originZ) / direction.z;
    nearDistance = max(0.0, min(t.x, t.y));
    farDistance = min(layer.z, max(t.x, t.y));
    return farDistance > nearDistance;
}
