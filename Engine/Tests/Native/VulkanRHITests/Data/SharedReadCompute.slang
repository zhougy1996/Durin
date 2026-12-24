[[vk::binding(0, 0)]]
Texture2D<float4> Source;

[[vk::binding(1, 0)]]
RWTexture2D<float4> Result;

[numthreads(1, 1, 1)]
void ComputeMain(uint3 id : SV_DispatchThreadID)
{
	Result[id.xy] = Source.Load(int3(id.xy, 0)).bgra;
}
