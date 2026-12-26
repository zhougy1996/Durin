#include "Lighting/SkyCubeDirection.inl"

TextureCube<float4> Source;
SamplerState SourceSampler;
static const float Pi = 3.141592653589793;

// One group projects the sphere. Each lane integrates the same texel positions
// on all six faces, with the cube projection's solid-angle Jacobian.
RWByteAddressBuffer OutSkySH;
groupshared float4 SkyRows[7][64];

[shader("compute")]
[numthreads(8, 8, 1)]
void ProjectSkySH(uint3 tid : SV_GroupThreadID, uint lane : SV_GroupIndex)
{
    uint width, height;
    Source.GetDimensions(width, height);
    const uint resolution = 32;
    float lod = max(0.0, log2(float(width) / resolution));
    float4 rows[7];
    [unroll] for (uint row = 0; row < 7; ++row) rows[row] = 0.0;
    for (uint y = tid.y; y < resolution; y += 8)
    for (uint x = tid.x; x < resolution; x += 8)
    {
        float2 uv = (float2(x, y) + 0.5) / resolution;
        float2 p = uv * 2.0 - 1.0;
        float weight = pow(1.0 + dot(p, p), -1.5);
        for (uint face = 0; face < 6; ++face)
        {
            float3 d = SkyCubeDirection(face, uv);
            float3 radiance = Source.SampleLevel(SourceSampler, d, lod).rgb * weight;
            // The three cosine-convolved bands give 1 + 2t + 5/8 (3t² - 1),
            // t = dot(d, normal). Pack this polynomial for seven float4 loads.
            float zonal = (5.0 / 16.0) * (3.0 * d.z * d.z - 1.0);
            float4 a = float4(2.0 * d, 1.0 - zonal);
            float4 b = float4(3.75 * d.x * d.y, 3.75 * d.y * d.z, 3.0 * zonal, 3.75 * d.z * d.x);
            [unroll] for (uint c = 0; c < 3; ++c)
            {
                rows[c] += a * radiance[c];
                rows[3 + c] += b * radiance[c];
            }
            rows[6] += float4(radiance * ((15.0 / 16.0) * (d.x * d.x - d.y * d.y)), weight);
        }
    }
    [unroll] for (uint row = 0; row < 7; ++row) SkyRows[row][lane] = rows[row];
    for (uint stride = 32; stride > 0; stride >>= 1)
    {
        GroupMemoryBarrierWithGroupSync();
        if (lane < stride)
            [unroll] for (uint row = 0; row < 7; ++row) SkyRows[row][lane] += SkyRows[row][lane + stride];
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < 7)
    {
        float4 value = SkyRows[lane][0] * (Pi / SkyRows[6][0].w);
        if (lane == 6) value.w = 0.0;
        OutSkySH.Store4(16 * lane, asuint(value));
    }
}
