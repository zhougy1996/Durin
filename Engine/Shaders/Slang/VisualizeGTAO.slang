module VisualizeGTAO;

#include "DeferredSurface.inl"

// Matches EGroundTruthAmbientOcclusionDebugMode.
static const uint AmbientOcclusionDebugRaw = 1u;
static const uint AmbientOcclusionDebugConfidence = 2u;
static const uint AmbientOcclusionDebugFiltered = 3u;

struct FGTAOVisualization
{
    uint Mode;
    uint DownsampleFactor;
};
ConstantBuffer<FGTAOVisualization> Visualization;
Texture2D<float> GroundTruthAmbientOcclusionRaw;
Texture2D<float> GroundTruthAmbientOcclusionFiltered;
Texture2D<float> GroundTruthAmbientOcclusionResolved;
Texture2D<float> GroundTruthAmbientOcclusionSelector;

[shader("fragment")]
FDeferredLightingOutput FragmentMain(VSOutput input)
{
    int2 pixel = int2(input.pos.xy);
    FGBufferRecord record = LoadDeferredRecord(pixel);
    if ((record.flags & GBufferLitModelMask) == 0u)
        return MakeDeferredLightingOutput(float4(0.0, 0.0, 0.0, 1.0));

    float3 viewPosition, worldPosition;
    if (!ReconstructDeferredPosition(input, pixel, viewPosition, worldPosition))
        return MakeDeferredLightingOutput(View.ClearColor);

    int2 viewportOrigin = int2(View.Viewport.xy);
    int2 viewportEnd = viewportOrigin + int2(View.Viewport.zw);
    uint aoDiagnostic = Visualization.Mode;
    int2 aoNativePixel = pixel / int(Visualization.DownsampleFactor);
    if (aoDiagnostic == AmbientOcclusionDebugRaw)
        return MakeDeferredLightingOutput(float4(GroundTruthAmbientOcclusionRaw.Load(int3(aoNativePixel, 0)).xxx, 1.0));
	if (aoDiagnostic == AmbientOcclusionDebugConfidence)
	{
		if (Visualization.DownsampleFactor == 2)
		{
			float2 halfCoordinate = (float2(pixel) + 0.5) * 0.5 - 0.5;
			int2 halfBase = int2(floor(halfCoordinate));
			uint halfWidth;
			uint halfHeight;
			GroundTruthAmbientOcclusionSelector.GetDimensions(
				halfWidth, halfHeight);
			uint acceptedCount = 0u;
			bool rejectedDepth = false;
			bool rejectedNormal = false;
			[unroll]
			for (uint index = 0u; index < 4u; ++index)
			{
				int2 offset = int2(index & 1u, index >> 1u);
				int2 halfPixel = halfBase + offset;
				if (any(halfPixel < int2(0, 0))
					|| any(halfPixel >= int2(halfWidth, halfHeight)))
					continue;
				uint selector = (uint)round(saturate(
					GroundTruthAmbientOcclusionSelector.Load(
						int3(halfPixel, 0))) * 255.0);
				if (selector < 1u || selector > 4u)
					continue;
				uint local = selector - 1u;
				int2 representativePixel = halfPixel * 2
					+ int2(local & 1u, local >> 1u);
				if (any(representativePixel < viewportOrigin)
					|| any(representativePixel
						>= viewportEnd))
					continue;
				FGBufferRecord representativeRecord = DecodeGBuffer(
					GBufferMaterial.Load(int3(representativePixel, 0)),
					GBufferNormals.Load(int3(representativePixel, 0)),
					GBufferSurface.Load(int3(representativePixel, 0)));
				float2 representativeUv =
					(float2(representativePixel) + 0.5 - viewportOrigin)
					* View.ReciprocalViewport.xy;
				float3 representativePosition;
				if (!ReconstructViewPositionAnalytic(
						View.ViewToClip[0], View.ViewToClip[1],
						View.ViewToClip[2], View.ViewToClip[3],
						representativeUv * 2.0 - 1.0,
						SceneDepth.Load(int3(representativePixel, 0)),
						representativePosition)
					|| abs(representativePosition.x - viewPosition.x)
						> abs(viewPosition.x) * 0.01 + 0.01)
				{
					rejectedDepth = true;
					continue;
				}
				if (dot(record.geometricNormal,
						representativeRecord.geometricNormal) < 0.90)
				{
					rejectedNormal = true;
					continue;
				}
				++acceptedCount;
			}
			float3 confidence = acceptedCount > 0u
				? float3(0.0, float(acceptedCount) * 0.25, 0.0)
				: rejectedDepth && rejectedNormal ? float3(1.0, 0.0, 1.0)
				: rejectedDepth ? float3(1.0, 0.0, 0.0)
				: rejectedNormal ? float3(0.0, 0.25, 1.0)
				: float3(1.0);
			return MakeDeferredLightingOutput(
				float4(confidence, 1.0));
		}
		bool acceptedNeighbor = false;
		bool rejectedEdge = false;
		static const int2 offsets[4] = {
			int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
		float3 centerNormal = record.geometricNormal;
		[unroll]
		for (uint index = 0u; index < 4u; ++index)
		{
			int2 neighbor = pixel + offsets[index];
			if (any(neighbor < viewportOrigin)
				|| any(neighbor >= viewportEnd))
			{
				rejectedEdge = true;
				continue;
			}
			FGBufferRecord neighborRecord = DecodeGBuffer(
				GBufferMaterial.Load(int3(neighbor, 0)),
				GBufferNormals.Load(int3(neighbor, 0)),
				GBufferSurface.Load(int3(neighbor, 0)));
			if ((neighborRecord.flags & GBufferLitModelMask) == 0u
				|| dot(centerNormal, neighborRecord.geometricNormal) < 0.90)
				rejectedEdge = true;
			else
				acceptedNeighbor = true;
		}
		float3 confidence = rejectedEdge ? float3(1.0, 0.75, 0.0)
			: acceptedNeighbor ? float3(0.0, 1.0, 0.0)
			: float3(0.0, 0.25, 1.0);
		return MakeDeferredLightingOutput(float4(confidence, 1.0));
	}
    if (aoDiagnostic == AmbientOcclusionDebugFiltered)
        return MakeDeferredLightingOutput(float4(GroundTruthAmbientOcclusionFiltered.Load(int3(aoNativePixel, 0)).xxx, 1.0));
    float factor = record.ambientOcclusion * GroundTruthAmbientOcclusionResolved.Load(int3(pixel, 0));
    return MakeDeferredLightingOutput(float4(factor.xxx, 1.0));
}
