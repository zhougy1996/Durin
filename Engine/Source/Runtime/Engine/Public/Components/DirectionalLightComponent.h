#pragma once

#include "CoreMinimal.h"
#include "Rendering/DirectionalShadowSettings.h"

#include "Components/LightComponent.h"

#include "DirectionalLightComponent.gen.h"

namespace Durin
{
	struct FDirectionalLightSceneData;

	// Publishes one directional light's color and intensity into the render scene.
	DCLASS()
	class DDirectionalLightComponent : public DLightComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API auto GetSceneData() const -> FDirectionalLightSceneData;
		ENGINE_API auto SetIntensity(float InIntensity) -> void;
		ENGINE_API auto SetForwardShadingPriority(int32 InPriority) -> void;
		ENGINE_API auto SetAtmosphereSunLight(bool bEnabled, int32 Index) -> void;
		ENGINE_API auto SetCastCloudShadows(bool bEnabled) -> void;
		ENGINE_API auto SetCloudShadowStrength(float Strength, float SurfaceStrength) -> void;
		ENGINE_API auto SetAmbientIntensity(float InIntensity) -> void;
		ENGINE_API auto SetRimLightIntensity(float InIntensity) -> void;
		ENGINE_API auto SetCastShadows(bool bInCastShadows) -> void;
		ENGINE_API auto SetCascadeCount(uint32 Count) -> void;
		ENGINE_API auto SetCascadeDistributionExponent(float Ratio) -> void;
		ENGINE_API auto SetCascadeTransitionFraction(float Fraction) -> void;
		ENGINE_API auto SetShadowDistance(double Distance) -> void;
		ENGINE_API auto SetContactShadowLength(float Length) -> void;
		// Finite strengths are clamped to [0,4]; non-finite values restore defaults.
		ENGINE_API auto SetShadowBias(float InDepthBias, float InSlopeBias, float InNormalBias) -> void;

	protected:
		auto CreateSceneProxy(FLightSceneProxyDesc Desc) const
			-> std::unique_ptr<FLightSceneProxy> override;

	private:
		DPROPERTY(Category = "Light", Edit, MetaData="HideAlpha")
		FLinearColor Color{1.0f, 1.0f, 1.0f, 1.0f};

		DPROPERTY(Category = "Light", Edit)
		float Intensity = 1.0f;

		DPROPERTY(Category = "Light", Edit, ClampMin = "0")
		int32 ForwardShadingPriority = 0;

		DPROPERTY(Category = "Light", Edit)
		float AmbientIntensity = 0.08f;

		DPROPERTY(Edit, Category = "Atmosphere")
		bool bAtmosphereSunLight = true;

		DPROPERTY(Edit, Category = "Atmosphere", ClampMin = "0", ClampMax = "1", MetaData = "AdvancedDisplay=true;EditCondition=bAtmosphereSunLight")
		int32 AtmosphereSunLightIndex = 0;

		DPROPERTY(Edit, Category = "Atmosphere")
		bool bCastCloudShadows = false;

		DPROPERTY(Edit, Category = "Atmosphere", ClampMin = "0", ClampMax = "1", MetaData = "AdvancedDisplay=true;EditCondition=bCastCloudShadows;EditConditionHides")
		float CloudShadowStrength = 1.0f;

		DPROPERTY(Edit, Category = "Atmosphere", ClampMin = "0", ClampMax = "1", MetaData = "AdvancedDisplay=true;EditCondition=bCastCloudShadows;EditConditionHides")
		float CloudShadowOnSurfaceStrength = 1.0f;

		DPROPERTY(Edit, Category = "Shadows")
		bool bCastShadows = true;

		DPROPERTY(Edit, Category = "Shadows", DisplayName = "Cascade Count", ClampMin = "1", ClampMax = "3")
		uint32 CascadeCount = DirectionalShadow::MaxCascades;

		DPROPERTY(Edit, Category = "Cascaded Shadow Maps", DisplayName = "Cascade Distribution Exponent",
			ClampMin = "1", ClampMax = "4", Step = "0.05", Precision = 2,
			ToolTip = "Ratio of successive perspective cascade lengths. 1 splits evenly. Larger values favor nearby receivers.")
		float CascadeDistributionExponent = DirectionalShadow::DefaultDistribution;

		DPROPERTY(Edit, Category = "Cascaded Shadow Maps", DisplayName = "Cascade Transition Fraction",
			ClampMin = "0", ClampMax = "0.3", Step = "0.01", Precision = 2,
			ToolTip = "Fraction of each cascade blended into the next at its far end. Zero switches without blending.")
		float CascadeTransitionFraction = DirectionalShadow::DefaultTransition;

		DPROPERTY(Edit, Category = "Shadows", DisplayName = "Shadow Distance", ClampMin = "1", ClampMax = "4096",
			ToolTip = "Camera depth covered by directional shadows before view quality scaling, in world units.")
		double ShadowDistance = DirectionalShadow::DefaultDistance;

		DPROPERTY(Edit, Category = "Shadows", DisplayName = "Contact Shadow Length", ClampMin = "0", Step = "0.01",
			ToolTip = "Screen-space contact ray length in world units. Zero disables contact shadows.")
		float ContactShadowLength = 0.0f;

		DPROPERTY(Edit, Category = "Shadows", DisplayName = "Depth Bias",
			ClampMin = "0", ClampMax = "4", Step = "0.01", Precision = 2,
			ToolTip = "Scales constant raster and receiver depth bias. 1 preserves the default; lower values reduce shadow separation but can reveal acne.")
		float ShadowDepthBias = 1.0f;

		DPROPERTY(Edit, Category = "Shadows", DisplayName = "Slope Bias",
			ClampMin = "0", ClampMax = "4", Step = "0.01", Precision = 2,
			ToolTip = "Scales slope-dependent raster depth bias. Lower values tighten contact on grazing surfaces but can reveal acne.")
		float ShadowSlopeBias = 1.0f;

		DPROPERTY(Edit, Category = "Shadows", DisplayName = "Normal Bias",
			ClampMin = "0", ClampMax = "4", Step = "0.01", Precision = 2,
			ToolTip = "Receiver offset in shadow texels along the geometric normal, increasing at grazing angles. 0 disables it; displacement is bounded.")
		float ShadowNormalBias = 0.0f;

		// Editor preview assistance. Runtime directional lights leave this disabled.
		float RimLightIntensity = 0.0f;
	};
}
