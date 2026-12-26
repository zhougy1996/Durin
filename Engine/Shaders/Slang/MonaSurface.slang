struct Quad
{
    float4 bounds : POSITION;
    float4 uv : TEXCOORD;
    float4 color : COLOR;
    float source : TEXCOORD1;
    float2 halfExtent : TEXCOORD2;
    float2 shape : TEXCOORD3;
    float4 outline : COLOR1;
};

struct Pixel
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
    nointerpolation float4 color : COLOR;
    nointerpolation float source : TEXCOORD1;
    float2 local : TEXCOORD2;
    nointerpolation float4 box : TEXCOORD3;
    nointerpolation float4 outline : COLOR1;
};

[shader("vertex")]
Pixel VertexMain(Quad input, uint index : SV_VertexID)
{
    // Select shared endpoints exactly, including adjacent nine-slice edges.
    bool right = index == 1 || index == 2 || index == 4;
    bool bottom = index == 2 || index >= 4;
    Pixel result;
    result.position = float4(right ? input.bounds.z : input.bounds.x,
                             bottom ? input.bounds.w : input.bounds.y, 0, 1);
    result.uv = float2(right ? input.uv.z : input.uv.x, bottom ? input.uv.w : input.uv.y);
    result.color = input.color;
    result.source = input.source;
    result.local = float2(right ? 1 : -1, bottom ? 1 : -1) * input.halfExtent;
    result.box = float4(input.halfExtent, input.shape);
    result.outline = input.outline;
    return result;
}

Texture2D<float4> Image;
Texture2D<float4> Mask;
SamplerState ImageSampler;

float coverage(float2 point, float2 extent, float radius, float pixel)
{
    float2 q = abs(point) - extent + radius;
    float distance = length(max(q, 0)) + min(max(q.x, q.y), 0) - radius;
    return saturate(0.5 - distance / pixel);
}

[shader("fragment")]
float4 FragmentMain(Pixel input) : SV_Target
{
    float radius = input.box.z;
    float width = input.box.w;
    if (radius > 0 || width > 0)
    {
        float2 footprint = fwidth(input.local);
        float pixel = max(max(footprint.x, footprint.y), 1e-6);
        float2 extent = input.box.xy;
        float outer = coverage(input.local, extent, radius, pixel);
        float inner = outer;
        if (width > 0)
            inner = width >= min(extent.x, extent.y) ? 0 :
                min(outer, coverage(input.local, extent - width, max(0, radius - width), pixel));

        // Partition coverage once, then return straight alpha to the shared blend state.
        float fill = inner * input.color.a;
        float stroke = (outer - inner) * input.outline.a;
        float alpha = fill + stroke;
        return float4((input.color.rgb * fill + input.outline.rgb * stroke) / max(alpha, 1e-6), alpha);
    }
    // FMonaQuadInstance selects solid, coverage or color per instance.
    if (input.source < 0.5) return input.color;
    if (input.source < 1.5)
        return input.color * float4(1, 1, 1, Mask.SampleLevel(ImageSampler, input.uv, 0).r);
    return input.color * Image.SampleLevel(ImageSampler, input.uv, 0);
}
