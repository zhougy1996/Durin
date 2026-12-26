[[vk::binding(0,0)]] TextureCube<float4> Faces;
[[vk::binding(1,0)]] Texture3D<float4> Voxels;
[[vk::binding(2,0)]] SamplerState Point;
[[vk::binding(3,0)]] RWTexture2D<float4> Out;
[shader("compute")]
[numthreads(1,1,1)]
void ComputeMain(uint3 id : SV_DispatchThreadID)
{
	uint i = id.x;
	if (i < 42) {
		uint f = i / 7, slot = i % 7;
		float u = (slot & 1) ? 0.5 : -0.5;
		float v = (slot & 2) ? 0.5 : -0.5;
		float3 d = f == 0 ? float3(1,-v,-u) : f == 1 ? float3(-1,-v,u)
			: f == 2 ? float3(u,1,v) : f == 3 ? float3(u,-1,-v)
			: f == 4 ? float3(u,-v,1) : float3(-u,-v,-1);
		Out[id.xy] = Faces.SampleLevel(Point, d, slot < 4 ? 0 : slot - 3);
	} else {
		i -= 42;
		float z = i < 5 ? (i + 0.5) / 5 : i < 7 ? (i - 4.5) / 2 : 0.5;
		Out[id.xy] = Voxels.SampleLevel(Point, float3(0.5,0.5,z), i < 5 ? 0 : i < 7 ? 1 : 2);
	}
}
