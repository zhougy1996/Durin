// Both passes bind these textures and pack coverage and erosion in Density.xy.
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
