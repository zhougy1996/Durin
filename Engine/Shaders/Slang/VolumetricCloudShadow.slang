module VolumetricCloudShadow;

struct VSInput { float2 pos : POSITION; float2 uv : TEXCOORD; };
struct VSOutput { float4 pos : SV_Position; float2 uv : TEXCOORD; };

struct CloudShadowUniform
{
    float4 AxisU;
    float4 AxisV;
    float4 Layer; // translated min/max Z, map span, inverse span
    float4 Density; // coverage, erosion, sample count, light extinction
    float4 BaseFrequency;
    float4 DetailFrequency;
    float4 BasePhase;
    float4 DetailPhase;
    float4 Weather;
    float4 LightDirection;
    float4 MapSize; // inverse map dimensions
};

Texture3D<float> BaseDensity;
Texture3D<float> DetailDensity;
Texture2D<float> WeatherTexture;
SamplerState DensitySampler;
ConstantBuffer<CloudShadowUniform> Params;
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> CloudVisibilityOutput;

[shader("vertex")]
VSOutput VertexMain(VSInput input)
{
    VSOutput output;
    output.pos = float4(input.pos, 0.0, 1.0);
    output.uv = input.uv;
    return output;
}

float SampleDensity(float3 position)
{
    float layerHeight = max(Params.Layer.y - Params.Layer.x, 1.0e-4);
    float height = saturate((position.z - Params.Layer.x) / layerHeight);
    float heightProfile = saturate(min(height / 0.15, (1.0 - height) / 0.20));
    float base = saturate(BaseDensity.SampleLevel(DensitySampler,
        frac(position * Params.BaseFrequency.xyz + Params.BasePhase.xyz), 0.0));
    float detail = saturate(DetailDensity.SampleLevel(DensitySampler,
        frac(position * Params.DetailFrequency.xyz
            + Params.DetailPhase.xyz), 0.0));
    float weather = saturate(WeatherTexture.SampleLevel(DensitySampler,
        frac(position.xy * Params.Weather.xy + Params.Weather.zw), 0.0));
    float coverage = saturate(Params.Density.x * weather);
    float shape = coverage > 0.0
        ? saturate((base - (1.0 - coverage)) / max(coverage, 1.0e-4)) : 0.0;
    return saturate(shape - detail * Params.Density.y) * heightProfile;
}

float4 TraceCloudShadow(int2 pixel)
{
    float2 plane = ((float2(pixel) + 0.5) * Params.MapSize.xy - 0.5) * Params.Layer.z;
    float3 origin = Params.AxisU.xyz * (plane.x + Params.AxisU.w)
                  + Params.AxisV.xyz * (plane.y + Params.AxisV.w);
    float3 toLight = Params.LightDirection.xyz;
    // Clip the orthographic ray to the slab and bound grazing rays.
    float nearDistance = -Params.Layer.z;
    float farDistance = Params.Layer.z;
    if (abs(toLight.z) > 1.0e-6)
    {
        float2 t = (Params.Layer.xy - origin.z) / toLight.z;
        nearDistance = max(nearDistance, min(t.x, t.y));
        farDistance = min(farDistance, max(t.x, t.y));
    }
    else if (origin.z <= Params.Layer.x || origin.z >= Params.Layer.y)
        return float4(0.0);
    if (farDistance <= nearDistance)
        return float4(0.0);
    int sampleCount = clamp((int)round(Params.Density.z), 1, 8);
    float stepDistance = (farDistance - nearDistance) / (float)sampleCount;
    // March from the light toward receivers. Positive distances point toward the light.
    float front = nearDistance;
    float back = farDistance;
    float opticalDepth = 0.0;
    for (int sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex)
    {
        float end = farDistance - float(sampleIndex) * stepDistance;
        float density = SampleDensity(origin + toLight * (end - 0.5 * stepDistance));
        if (density > 0.0)
        {
            front = max(front, end);
            back = end - stepDistance;
            opticalDepth += density * stepDistance * Params.Density.w;
        }
    }
    if (opticalDepth <= 0.0)
        return float4(0.0);
    // Signed front in km, mean extinction per km, maximum optical depth.
    float mean = opticalDepth * 1000.0 / max(front - back, 1.0e-5);
    return float4(front * 0.001, min(mean, 65504.0), min(opticalDepth, 65504.0), 0.0);
}

[shader("fragment")]
float4 CloudVisibilityFragmentMain(VSOutput input) : SV_Target0
{
    return TraceCloudShadow(int2(input.pos.xy));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CloudVisibilityComputeMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    uint width;
    uint height;
    CloudVisibilityOutput.GetDimensions(width, height);
    if (dispatchThreadId.x >= width || dispatchThreadId.y >= height)
        return;
    int2 pixel = int2(dispatchThreadId.xy);
    CloudVisibilityOutput[pixel] = TraceCloudShadow(pixel);
}
