[[vk::binding(0, 0)]]
Texture2D<float4> Source;

[[vk::binding(1, 0)]]
RWTexture2D<float4> Result;

[shader("vertex")]
float4 VertexMain(uint index : SV_VertexID) : SV_Position
{
	return float4(index == 1 ? 3.0 : -1.0, index == 2 ? 3.0 : -1.0, 0.0, 1.0);
}

// Identical dependent integer work and bit-exact UNORM output on both queues.
float4 Evaluate(uint2 pixel)
{
	uint value = uint(Source.Load(int3(pixel, 0)).r) + pixel.x + 4096u * pixel.y;
	[loop]
	for (uint i = 0; i < 1024; ++i)
		value = (value ^ (value >> 13)) * 1664525u + 1013904223u;
	return float4(value & 255u, (value >> 8) & 255u, value >> 24, 255u) / 255.0;
}

[shader("fragment")]
float4 FragmentMain(float4 position : SV_Position) : SV_Target
{
	return Evaluate(uint2(position.xy));
}

[numthreads(8, 8, 1)]
void ComputeMain(uint3 id : SV_DispatchThreadID)
{
	Result[id.xy] = Evaluate(id.xy);
}
