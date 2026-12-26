[shader("vertex")]
float4 VertexMain(uint VertexIndex : SV_VertexID) : SV_Position
{
	static const float2 Positions[3] = {
		float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0)};
	return float4(Positions[VertexIndex], 0.0, 1.0);
}

struct FragmentOutput
{
	float4 Color0 : SV_Target0;
	float4 Color1 : SV_Target1;
};

[[vk::binding(0, 0)]] Texture2D<float4> Source;
[[vk::binding(1, 0)]] SamplerState Filters[2];

[shader("fragment")]
float4 FragmentMain() : SV_Target
{
	return 0.5 * (Source.SampleLevel(Filters[0], float2(0.25, 0.25), 0.0)
		+ Source.SampleLevel(Filters[1], float2(0.75, 0.75), 0.0));
}

[shader("fragment")]
FragmentOutput FragmentMrtMain()
{
	FragmentOutput Output;
	Output.Color0 = float4(0.25, 0.5, 0.75, 1.0);
	Output.Color1 = Output.Color0;
	return Output;
}

struct DynamicColor { float4 Color; };
[[vk::binding(5, 2)]] ConstantBuffer<DynamicColor> DynamicColors[2];

[shader("fragment")]
float4 FragmentDynamicMain() : SV_Target
{
	return 0.5 * (DynamicColors[0].Color + DynamicColors[1].Color);
}

[[vk::binding(3, 0)]] ConstantBuffer<DynamicColor> FrequencyPass;
[[vk::binding(7, 2)]] ConstantBuffer<DynamicColor> FrequencyMaterial;

[shader("fragment")]
float4 FragmentFrequencyMain() : SV_Target
{
    return FrequencyPass.Color * FrequencyMaterial.Color;
}

[shader("fragment")]
float4 FragmentFrequencyAlternateMain() : SV_Target
{
    return FrequencyMaterial.Color * FrequencyPass.Color;
}
