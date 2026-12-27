#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "SphereReflectionCaptureComponent.gen.h"

namespace Durin
{
	class DTextureCube;
	struct FReflectionCaptureProxy;

	DCLASS(DisplayName = "Sphere Reflection Capture")
	class DSphereReflectionCaptureComponent final : public DSceneComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DSphereReflectionCaptureComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto OnRegister() -> void override;
		ENGINE_API auto OnUnregister() -> void override;
		ENGINE_API auto OnOwnerVisibilityChanged() -> void override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		auto RefreshReloadedAssetBindings() -> void { Publish(); }
		ENGINE_API auto SetSource(DTextureCube* Cube) -> void;
		ENGINE_API auto SetInfluenceRadius(float Radius) -> void;
		ENGINE_API auto SetBrightness(float Value) -> void;
	protected:
		ENGINE_API auto OnUpdateTransform() -> void override;
	private:
		auto Publish() -> void;
		DPROPERTY(Category = "Reflection", Edit)
		TObjectPtr<DTextureCube> TextureCube;
		DPROPERTY(Category = "Reflection", Edit)
		float InfluenceRadius = 10.f;
		DPROPERTY(Category = "Reflection", Edit)
		float Brightness = 1.f;
		const FReflectionCaptureProxy* Proxy = nullptr;
	};
}
