#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FRHICommandListImmediate;
	struct FViewInfo;
	struct FDirectionalShadow;

	// Each active shadow light needs a distinct atlas until lighting has consumed it.
	class FDirectionalShadowRenderer final
	{
	public:
		FDirectionalShadowRenderer();
		~FDirectionalShadowRenderer();

		auto PrepareResources_RenderThread(FRHICommandListImmediate& CommandList,
			FDirectionalShadow& Shadow) -> void;
		auto Trim_RenderThread(std::span<const FViewInfo> Views) -> void;
		auto ReleaseResources_RenderThread() -> void;

	private:
		struct FSlot;
		std::vector<FSlot> Slots;
	};
}
