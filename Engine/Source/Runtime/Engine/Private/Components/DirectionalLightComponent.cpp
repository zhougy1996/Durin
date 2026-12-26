#include "Components/DirectionalLightComponent.h"
#include "DObject/ObjectDelegates.h"

#include "Rendering/LightSceneProxy.h"
#include "Math/Operations.h"

namespace Durin
{
	namespace
	{
		auto NormalizeCloudStrength(float Value) -> float
		{
			return std::isfinite(Value) ? std::clamp(Value, 0.0f, 1.0f) : 1.0f;
		}

		auto NormalizeShadowBias(float Value, float Default) -> float
		{
			return std::isfinite(Value) ? std::clamp(Value, 0.0f, 4.0f) : Default;
		}
	}

	auto DDirectionalLightComponent::GetSceneData() const -> FDirectionalLightSceneData
	{
		FDirectionalLightSceneData Result;
		Result.Direction = Math::RotateVector(GetWorldRotation(), FVectorConstants::Forward);
		Result.Color = NormalizeLightColor(Color);
		Result.Intensity = NormalizeLightIntensity(Intensity);
		Result.AmbientIntensity = FMath::Max(0.0f, AmbientIntensity);
		Result.RimLightIntensity = FMath::Max(0.0f, RimLightIntensity);
		Result.ForwardShadingPriority = ForwardShadingPriority;
		Result.bCastShadows = bCastShadows;
		Result.CascadeCount = DirectionalShadow::ClampCascades(CascadeCount);
		Result.CascadeDistributionExponent = DirectionalShadow::NormalizeDistribution(CascadeDistributionExponent);
		Result.CascadeTransitionFraction = DirectionalShadow::NormalizeTransition(CascadeTransitionFraction);
		Result.ShadowDistance = DirectionalShadow::NormalizeDistance(ShadowDistance);
		Result.ContactShadowLength = DirectionalShadow::NormalizeContactLength(ContactShadowLength);
		Result.bAtmosphereSunLight = bAtmosphereSunLight;
		Result.AtmosphereSunLightIndex = std::clamp(AtmosphereSunLightIndex, 0, 1);
		Result.bCastCloudShadows = bCastCloudShadows;
		Result.CloudShadowStrength = NormalizeCloudStrength(CloudShadowStrength);
		Result.CloudShadowOnSurfaceStrength = NormalizeCloudStrength(CloudShadowOnSurfaceStrength);
		Result.ShadowBias = {
			NormalizeShadowBias(ShadowDepthBias, 1.0f),
			NormalizeShadowBias(ShadowSlopeBias, 1.0f),
			NormalizeShadowBias(ShadowNormalBias, 0.0f)};
		return Result;
	}

	auto DDirectionalLightComponent::SetIntensity(float InIntensity) -> void
	{
		Intensity = NormalizeLightIntensity(InIntensity);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetForwardShadingPriority(int32 InPriority) -> void
	{
		InPriority = FMath::Max(0, InPriority);
		if (ForwardShadingPriority != InPriority)
		{
			ForwardShadingPriority = InPriority;
			MarkRenderStateDirty();
		}
	}

	auto DDirectionalLightComponent::SetAtmosphereSunLight(bool bEnabled, int32 Index) -> void
	{
		if (std::exchange(bAtmosphereSunLight, bEnabled) != bEnabled) InvalidatePropertyEditState();
		AtmosphereSunLightIndex = std::clamp(Index, 0, 1);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetCastCloudShadows(bool bEnabled) -> void
	{
		if (std::exchange(bCastCloudShadows, bEnabled) != bEnabled) InvalidatePropertyEditState();
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetCloudShadowStrength(float Strength, float SurfaceStrength) -> void
	{
		CloudShadowStrength = NormalizeCloudStrength(Strength);
		CloudShadowOnSurfaceStrength = NormalizeCloudStrength(SurfaceStrength);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetAmbientIntensity(float InIntensity) -> void
	{
		AmbientIntensity = FMath::Max(0.0f, InIntensity);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetRimLightIntensity(float InIntensity) -> void
	{
		RimLightIntensity = FMath::Max(0.0f, InIntensity);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetCastShadows(bool bInCastShadows) -> void
	{
		bCastShadows = bInCastShadows;
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetCascadeCount(uint32 Count) -> void
	{
		CascadeCount = DirectionalShadow::ClampCascades(Count);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetCascadeDistributionExponent(float Ratio) -> void
	{
		CascadeDistributionExponent = DirectionalShadow::NormalizeDistribution(Ratio);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetCascadeTransitionFraction(float Fraction) -> void
	{
		CascadeTransitionFraction = DirectionalShadow::NormalizeTransition(Fraction);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetShadowDistance(double Distance) -> void
	{
		ShadowDistance = DirectionalShadow::NormalizeDistance(Distance);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetContactShadowLength(float Length) -> void
	{
		ContactShadowLength = DirectionalShadow::NormalizeContactLength(Length);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::SetShadowBias(
		float InDepthBias, float InSlopeBias, float InNormalBias) -> void
	{
		ShadowDepthBias = NormalizeShadowBias(InDepthBias, 1.0f);
		ShadowSlopeBias = NormalizeShadowBias(InSlopeBias, 1.0f);
		ShadowNormalBias = NormalizeShadowBias(InNormalBias, 0.0f);
		MarkRenderStateDirty();
	}

	auto DDirectionalLightComponent::CreateSceneProxy(
		FLightSceneProxyDesc Desc) const
		-> std::unique_ptr<FLightSceneProxy>
	{
		return std::make_unique<FDirectionalLightSceneProxy>(
			std::move(Desc), GetSceneData());
	}
}
