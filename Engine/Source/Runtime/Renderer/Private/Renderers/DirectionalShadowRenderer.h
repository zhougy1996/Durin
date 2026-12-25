#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FRHICommandListImmediate;
	struct FViewInfo;
	struct FPreparedDirectionalShadow;
	struct FResolvedDirectionalShadow;
	struct FViewRenderTelemetry;

	// Each active shadow light needs a distinct depth array until lighting has consumed it.
	class FDirectionalShadowRenderer final
	{
	public:
		FDirectionalShadowRenderer();
		~FDirectionalShadowRenderer();

		auto PrepareResources_RenderThread(FRHICommandListImmediate& CommandList,
			size_t LightIndex, const FPreparedDirectionalShadow& Shadow, FResolvedDirectionalShadow& ResolvedShadow,
			FViewRenderTelemetry& Telemetry) -> void;
		auto Trim_RenderThread(std::span<const FViewInfo> Views) -> void;
		auto ReleaseResources_RenderThread() -> void;

	private:
		struct FSlot;
		std::vector<FSlot> Slots;
	};
}
