[[vk::binding(0, 0)]]
Texture2D<float4> LinearTexture;

[[vk::binding(1, 0)]]
Texture2D<float4> SrgbTexture;

[[vk::binding(2, 0)]]
Texture2D<float4> Bc1Texture;

[[vk::binding(3, 0)]]
Texture2D<float4> Bc3Texture;

[[vk::binding(4, 0)]]
Texture2D<float4> Bc5Texture;

[[vk::binding(5, 0)]]
Texture2D<float4> Bc7Texture;

[[vk::binding(6, 0)]]
Texture2D<float4> ScalarTexture;

[[vk::binding(7, 0)]]
Texture2D<float4> Scalar16Texture;

[[vk::binding(8, 0)]]
Texture2D<float4> VectorTexture;

[[vk::binding(9, 0)]]
Texture2D<float4> SignedTexture;

[[vk::binding(10, 0)]]
Texture2D<float4> HDRTexture;

[[vk::binding(11, 0)]]
SamplerState TextureSampler;

[[vk::binding(12, 0)]]
RWStructuredBuffer<float4> Results;

[numthreads(1, 1, 1)]
void computeMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	const float2 uv = float2(0.5, 0.5);
	for (uint mip = 0; mip < 3; ++mip)
	{
		Results[0 + mip] = LinearTexture.SampleLevel(TextureSampler, uv, mip);
		Results[3 + mip] = SrgbTexture.SampleLevel(TextureSampler, uv, mip);
		Results[6 + mip] = Bc1Texture.SampleLevel(TextureSampler, uv, mip);
		Results[9 + mip] = Bc3Texture.SampleLevel(TextureSampler, uv, mip);
		Results[12 + mip] = Bc5Texture.SampleLevel(TextureSampler, uv, mip);
		Results[15 + mip] = Bc7Texture.SampleLevel(TextureSampler, uv, mip);
		Results[18 + mip] = ScalarTexture.SampleLevel(TextureSampler, uv, mip);
		Results[21 + mip] = Scalar16Texture.SampleLevel(TextureSampler, uv, mip);
		Results[24 + mip] = VectorTexture.SampleLevel(TextureSampler, uv, mip);
		Results[27 + mip] = SignedTexture.SampleLevel(TextureSampler, uv, mip);
		Results[30 + mip] = HDRTexture.SampleLevel(TextureSampler, uv, mip);
	}
}
