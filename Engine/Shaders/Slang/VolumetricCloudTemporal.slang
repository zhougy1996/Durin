module VolumetricCloudTemporal;

import VolumetricCloudRay;

#include "VolumetricCloudVertex.inl"

struct VolumetricCloudTemporalUniform
{
	float4x4 InverseViewProjection;
	float4x4 PreviousViewProjection;
	float4 Layer;
	float4 CameraPosition;
	float4 Viewport; // cloud-target origin.xy and extent.zw
	float4 Target;   // target extent.xy, history weight.z, history valid.w
};

Texture2D<float4> CurrentCloud;
Texture2D<float4> PreviousCloud;
SamplerState HistorySampler;
ConstantBuffer<VolumetricCloudTemporalUniform> Params;

[shader("fragment")]
float4 FragmentMain(VSOutput input) : SV_Target0
{
	int2 pixel = int2(input.pos.xy);
	float4 current = CurrentCloud.Load(int3(pixel, 0));
	if (Params.Target.w < 0.5)
		return current;

	float2 localUV = (float2(pixel) + 0.5 - Params.Viewport.xy)
		/ Params.Viewport.zw;
	float3 direction;
	float nearDistance, farDistance;
	if (!IntersectCloudLayer(Params.InverseViewProjection, localUV, Params.CameraPosition.z,
		Params.Layer.xyz, direction, nearDistance, farDistance))
		return current;
	float3 representative = Params.CameraPosition.xyz + direction
		* (nearDistance + farDistance) * 0.5;
	float4 previousClip = mul(Params.PreviousViewProjection,
		float4(representative, 1.0));
	if (previousClip.w <= 1.0e-6)
		return current;
	float2 previousUV = previousClip.xy / previousClip.w * 0.5 + 0.5;
	if (any(previousUV < 0.0) || any(previousUV > 1.0))
		return current;
	float2 historyPixel = Params.Viewport.xy
		+ previousUV * Params.Viewport.zw;
	float2 historyUV = (historyPixel + 0.5) / Params.Target.xy;
	float4 history = PreviousCloud.SampleLevel(HistorySampler, historyUV, 0.0);

	float4 neighborhoodMin = current;
	float4 neighborhoodMax = current;
	int2 extent = int2(Params.Target.xy);
	static const int2 offsets[4] =
	{
		int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)
	};
	for (int index = 0; index < 4; ++index)
	{
		float4 sampleValue = CurrentCloud.Load(int3(
			clamp(pixel + offsets[index], int2(0), extent - 1), 0));
		neighborhoodMin = min(neighborhoodMin, sampleValue);
		neighborhoodMax = max(neighborhoodMax, sampleValue);
	}
	history = clamp(history, neighborhoodMin, neighborhoodMax);
	return lerp(current, history, saturate(Params.Target.z));
}
