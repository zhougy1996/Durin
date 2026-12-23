struct Vertex
{
    float2 position : POSITION;
    float2 uv : TEXCOORD;
    float4 color : COLOR;
    float isText : TEXCOORD1;
};

struct Pixel
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
    float4 color : COLOR;
    float isText : TEXCOORD1;
};

[shader("vertex")]
Pixel VertexMain(Vertex input)
{
    Pixel result;
    result.position = float4(input.position, 0, 1);
    result.uv = input.uv;
    result.color = input.color;
    result.isText = input.isText;
    return result;
}

Texture2D<float4> Image;
SamplerState ImageSampler;

[shader("fragment")]
float4 FragmentMain(Pixel input) : SV_Target
{
    float4 texel = Image.Sample(ImageSampler, input.uv);
    return input.color * (input.isText > 0.5 ? float4(1, 1, 1, texel.r) : texel);
}
