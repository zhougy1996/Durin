#pragma once

#include "CoreMinimal.h"

#include "Components/SceneComponent.h"
#include "Rendering/LightComponentId.h"

#ifdef _DHT_PARSER
namespace Durin
{
	struct FLinearColor
	{
		float R, G, B, A;
	};
}
#else
#include "Math/Color.h"
#endif

#include "LightComponent.gen.h"

namespace Durin
{
	class FLightSceneProxy;
	struct FLightSceneProxyDesc;

	// Owns stable light identity and the shared game-to-render publication lifecycle.
	DCLASS(Abstract)
	class DLightComponent : public DSceneComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DLightComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto OnRegister() -> void override;
		ENGINE_API auto OnUnregister() -> void override;
		ENGINE_API auto OnOwnerVisibilityChanged() -> void override;
		ENGINE_API auto SetViewLightingChannelMask(uint8 InMask) -> void;
		auto GetLightComponentId() const -> FLightComponentId { return LightComponentId; }

	protected:
		ENGINE_API auto OnUpdateTransform() -> void override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		ENGINE_API static auto NormalizeLightColor(const FLinearColor& Color) -> FVector3f;
		ENGINE_API static auto NormalizeLightIntensity(float Intensity) -> float;
		virtual auto CreateSceneProxy(FLightSceneProxyDesc Desc) const
			-> std::unique_ptr<FLightSceneProxy> = 0;
		auto CreateRenderState() -> void;
		auto DestroyRenderState() -> void;
		auto MarkRenderStateDirty() -> void;

	private:
		ENGINE_API auto EnsureLightComponentId() -> FLightComponentId;

		DPROPERTY(Category = "Light", Edit)
		uint8 ViewLightingChannelMask = 1;

		FLightComponentId LightComponentId;
		// Non-owning token used only to retire the exact published proxy.
		FLightSceneProxy* SceneProxy = nullptr;

		friend class FScene;
	};
}
