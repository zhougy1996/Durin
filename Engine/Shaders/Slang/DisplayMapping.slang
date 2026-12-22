module DisplayMapping;

static float DisplayMapChannel(float sceneLinear, float exposureScale)
{
    const float exposed = max(sceneLinear * exposureScale, 0.0);
    const float mapped =
        (exposed * (2.51 * exposed + 0.03)) /
        (exposed * (2.43 * exposed + 0.59) + 0.14);
    return isfinite(mapped) ? saturate(mapped) : 0.0;
}

public float3 DisplayMap(float3 sceneLinear, float exposureScale)
{
    return float3(
        DisplayMapChannel(sceneLinear.r, exposureScale),
        DisplayMapChannel(sceneLinear.g, exposureScale),
        DisplayMapChannel(sceneLinear.b, exposureScale));
}
