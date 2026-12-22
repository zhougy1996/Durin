struct TileUniform
{
    float4 SourceRect;
    float4 OutputRect;
    float2 InvExtent;
    float ExposureScale;
    uint ShowBorder;
    float2 Range;
    float2 Padding;
};

ConstantBuffer<TileUniform> Tile;
Texture2D<float4> TileInput;
SamplerState TileSampler;

[shader("fragment")]
float4 VisualizeBufferPS(VSOutput input) : SV_Target
{
    float4 position = input.pos;
    float2 local = position.xy - Tile.OutputRect.xy;
    if (Tile.ShowBorder && all(Tile.OutputRect.zw >= 4) &&
        any(min(local, Tile.OutputRect.zw - local) < 1))
        return float4(0, 0, 0, 1);

    float2 pixel = Tile.SourceRect.xy + local / Tile.OutputRect.zw * Tile.SourceRect.zw;
    float2 lo = Tile.SourceRect.xy + 0.5;
    float2 hi = Tile.SourceRect.xy + Tile.SourceRect.zw - 0.5;
    if (Tile.ExposureScale > 0)
    {
        // Filter display-linear samples, matching the isolated HDR view.
        float2 base = floor(pixel - 0.5) + 0.5;
        float2 f = pixel - base;
        float3 color = 0;
        [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x)
        {
            int2 p = int2(clamp(base + float2(x, y), lo, hi));
            float weight = (x ? f.x : 1 - f.x) * (y ? f.y : 1 - f.y);
            color += weight * DisplayMap((TileInput.Load(int3(p, 0)).rgb - Tile.Range.x) / (Tile.Range.y - Tile.Range.x), Tile.ExposureScale);
        }
        return float4(color, 1);
    }
    float4 value = TileInput.SampleLevel(TileSampler, clamp(pixel, lo, hi) * Tile.InvExtent, 0);
    return float4((value.rgb - Tile.Range.x) / (Tile.Range.y - Tile.Range.x), value.a);
}
