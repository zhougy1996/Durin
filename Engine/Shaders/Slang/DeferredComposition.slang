module DeferredComposition;

#include "DeferredSurface.inl"

#ifndef DURIN_DEFERRED_PRODUCTION
#define DURIN_DEFERRED_PRODUCTION 0
#endif

// Numeric values match EDeferredDirectionalDebugMode in SceneView.h.
// These constants describe the existing CPU uniform encoding.
static const uint DeferredDebugDisabled = 0u;
static const uint DeferredDebugDecodedMaterial = 1u;
static const uint DeferredDebugDirectional = 2u;
static const uint DeferredDebugLocal = 3u;
static const uint DeferredDebugEnvironment = 4u;
static const uint DeferredDebugEmissive = 5u;
static const uint DeferredDebugAlpha = 6u;
static const uint DeferredDebugFinal = 7u;

// Numeric values match EGroundTruthAmbientOcclusionDebugMode in SceneView.h.
// These constants describe the existing CPU uniform encoding.
static const uint AmbientOcclusionDebugDisabled = 0u;
static const uint AmbientOcclusionDebugRaw = 1u;
static const uint AmbientOcclusionDebugConfidence = 2u;
static const uint AmbientOcclusionDebugFiltered = 3u;
static const uint AmbientOcclusionDebugFinalFactor = 4u;

#if !DURIN_DEFERRED_PRODUCTION
Texture2D<float4> BasePassColor;
#endif
TextureCube<float4> EnvironmentIrradiance;
TextureCube<float4> EnvironmentPrefiltered;
Texture2D<float4> EnvironmentBrdfLut;
SamplerState EnvironmentSampler;
ConstantBuffer<FDeferredLightingUniform> Deferred;
ByteAddressBuffer LocalLights;
Texture2D<float> GroundTruthAmbientOcclusionRaw;
Texture2D<float> GroundTruthAmbientOcclusionFiltered;
Texture2D<float> GroundTruthAmbientOcclusionResolved;
Texture2D<float> GroundTruthAmbientOcclusionSelector;

FDeferredLightingOutput EvaluateComposition(VSOutput input, bool isolated)
{
    int2 pixel = int2(input.pos.xy);
    FGBufferRecord record = LoadDeferredRecord(pixel);
    uint aoDiagnostic = Deferred.AmbientOcclusionDebugMode;
    bool gtaoEnabled = Deferred.AmbientOcclusionDownsampleFactor != 0;
    int2 aoNativePixel = Deferred.AmbientOcclusionDownsampleFactor == 2 ? pixel / 2 : pixel;
    if ((record.flags & GBufferLitModelMask) == 0u)
    {
		if (aoDiagnostic != AmbientOcclusionDebugDisabled)
			return MakeDeferredLightingOutput(float4(0.0, 0.0, 0.0, 1.0));
        if (!isolated)
            discard;
        return MakeDeferredLightingOutput(View.ClearColor);
    }

    float3 viewPosition, worldPosition;
    if (!ReconstructDeferredPosition(input, pixel, viewPosition, worldPosition))
    {
        if (!isolated)
            discard;
        return MakeDeferredLightingOutput(View.ClearColor);
    }
    int2 viewportOrigin = int2(View.Viewport.xy);
    int2 viewportEnd = viewportOrigin + int2(View.Viewport.zw);
    FSurfaceLightingFrame frame = BuildSurfaceLightingFrame(
        worldPosition, record.shadingNormal, Lighting.ViewPosition.xyz);
    if (aoDiagnostic == AmbientOcclusionDebugDisabled && Deferred.DiagnosticMode == DeferredDebugDirectional)
        return MakeDeferredLightingOutput(float4(0.0, 0.0, 0.0, record.effectiveOpacity));

    float3 local = AccumulateViewLocalLights(float3(0.0), record.baseColor, record.metallic, record.specular, record.roughness,
        worldPosition, frame, LocalLights, min(Deferred.StandardDeferredStart, Lighting.NumGridLights), uint2(input.pos.xy), record.clearCoat, record.clearCoatRoughness);

    float3 environment = EvaluateSurfaceEnvironmentLighting(
        record.baseColor,
        record.metallic,
        record.specular,
        record.roughness,
		record.ambientOcclusion * (gtaoEnabled
			? GroundTruthAmbientOcclusionResolved.Load(int3(pixel, 0)) : 1.0),
        frame,
        EnvironmentIrradiance,
        EnvironmentPrefiltered,
        EnvironmentBrdfLut,
        EnvironmentSampler, Lighting.EnvironmentRotation, Lighting.EnvironmentControl, record.clearCoat, record.clearCoatRoughness);
#if DURIN_DEFERRED_PRODUCTION
    float3 emissive = float3(0.0);
#else
    float3 emissive = isolated ? BasePassColor.Load(int3(pixel, 0)).rgb : float3(0.0);
#endif
    float4 composed = ComposeSurfaceLighting(
        local,
        environment,
        emissive,
        record.effectiveOpacity);
    uint diagnostic = Deferred.DiagnosticMode;
	if (aoDiagnostic == AmbientOcclusionDebugRaw)
	{
		float visibility = gtaoEnabled
			? GroundTruthAmbientOcclusionRaw.Load(int3(aoNativePixel, 0)) : 1.0;
		return MakeDeferredLightingOutput(
			float4(visibility.xxx, 1.0));
	}
	if (aoDiagnostic == AmbientOcclusionDebugConfidence)
	{
		if (Deferred.AmbientOcclusionDownsampleFactor == 2)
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
	{
		float visibility = gtaoEnabled
			? GroundTruthAmbientOcclusionFiltered.Load(int3(aoNativePixel, 0)) : 1.0;
		return MakeDeferredLightingOutput(
			float4(visibility.xxx, 1.0));
	}
	if (aoDiagnostic == AmbientOcclusionDebugFinalFactor)
	{
		float factor = record.ambientOcclusion * (gtaoEnabled
			? GroundTruthAmbientOcclusionResolved.Load(int3(pixel, 0)) : 1.0);
		return MakeDeferredLightingOutput(float4(factor.xxx, 1.0));
	}
    if (diagnostic == DeferredDebugDecodedMaterial)
        return MakeDeferredLightingOutput(
            float4(record.baseColor, record.metallic));

    if (diagnostic == DeferredDebugLocal)
        return MakeDeferredLightingOutput(
            float4(local, record.effectiveOpacity));
    if (diagnostic == DeferredDebugEnvironment)
        return MakeDeferredLightingOutput(
            float4(environment, record.effectiveOpacity));
    if (diagnostic == DeferredDebugEmissive)
        return MakeDeferredLightingOutput(
            float4(emissive, record.effectiveOpacity));
    if (diagnostic == DeferredDebugAlpha)
        return MakeDeferredLightingOutput(
            float4(record.effectiveOpacity.xxx, record.effectiveOpacity));
    // DeferredDebugDisabled and DeferredDebugFinal both use the composed output.
    return MakeDeferredLightingOutput(composed);
}

[shader("fragment")]
float4 FragmentMain(VSOutput input) : SV_Target0
{
    return EvaluateComposition(input, true).Color;
}

[shader("fragment")]
FDeferredLightingOutput ProductionFragmentMain(VSOutput input)
{
    return EvaluateComposition(input, false);
}
