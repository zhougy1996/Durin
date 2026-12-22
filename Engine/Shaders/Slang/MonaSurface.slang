struct Vertex
{
    float2 position : POSITION;
    float2 uv : TEXCOORD;
    float4 color : COLOR;
};

struct Pixel
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
    float4 color : COLOR;
};

[shader("vertex")]
Pixel VertexMain(Vertex input)
{
    Pixel result;
    result.position = float4(input.position, 0, 1);
    result.uv = input.uv;
    result.color = input.color;
    return result;
}

Texture2D<float4> Image;
SamplerState ImageSampler;

[shader("fragment")]
float4 FragmentMain(Pixel input) : SV_Target
{
    return input.color * Image.Sample(ImageSampler, input.uv);
}
