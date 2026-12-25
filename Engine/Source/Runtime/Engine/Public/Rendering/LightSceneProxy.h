#pragma once

#include "CoreMinimal.h"
#include "Rendering/DirectionalShadowSettings.h"

#include "EngineAPI.h"
#include "Math/Operations.h"
#include "Rendering/LightComponentId.h"

namespace Durin
{
	class FLightSceneInfo;

	// Carries stable light identity across the complete proxy-construction boundary.
	struct FLightSceneProxyDesc
	{
		FLightComponentId Id = InvalidLightComponentId;
		uint8 ViewLightingChannelMask = 1;

		auto IsValid() const -> bool { return Id != InvalidLightComponentId; }
	};

	// Scales the automatic raster/comparison policy and receiver-normal offset in texels.
	struct FDirectionalLightShadowBiasSettings
	{
		float Depth = 1.0f;
		float Slope = 1.0f;
		float Normal = 0.0f;
	};

	// Captures the renderer-facing directional-light state without retaining a component.
	struct FDirectionalLightSceneData
	{
		FVector3 Direction{-0.5, -0.5, -1.0};
		FVector3f Color{1.0f, 1.0f, 1.0f};
		float Intensity = 0.0f;
		float AmbientIntensity = 0.0f;
		float RimLightIntensity = 0.0f;
		bool bCastShadows = true;
		FDirectionalLightShadowBiasSettings ShadowBias;
		uint32 CascadeCount = DirectionalShadow::MaxCascades;
		float CascadeDistributionExponent = DirectionalShadow::DefaultDistribution;
		float CascadeTransitionFraction = DirectionalShadow::DefaultTransition;
		double ShadowDistance = DirectionalShadow::DefaultDistance;
		float ContactShadowLength = 0.0f;
		int32 ForwardShadingPriority = 0;
		bool bAtmosphereSunLight = true;
		int32 AtmosphereSunLightIndex = 0;
		bool bCastCloudShadows = false;
		float CloudShadowStrength = 1.0f;
		float CloudShadowOnSurfaceStrength = 1.0f;
	};

	// Captures renderer-facing point-light state in world space.
	struct FPointLightSceneData
	{
		FVector3 Position{0.0};
		FVector3f Color{1.0f};
		float Intensity = 0.0f;
		float Range = 1.0f;
	};

	// Captures renderer-facing spot-light state in world space and degrees.
	struct FSpotLightSceneData
	{
		FVector3 Position{0.0};
		FVector3 Direction{1.0, 0.0, 0.0};
		FVector3f Color{1.0f};
		float Intensity = 0.0f;
		float Range = 1.0f;
		float InnerConeAngle = 0.0f;
		float OuterConeAngle = 45.0f;
	};

	enum class ELightSceneProxyKind : uint8
	{
		Directional,
		Point,
		Spot,
	};

	// Owns a detached renderer-facing light value and exposes its explicit family.
	class FLightSceneProxy
	{
	public:
		explicit FLightSceneProxy(FLightSceneProxyDesc InDesc)
			: Desc(std::move(InDesc)) {}
		ENGINE_API virtual ~FLightSceneProxy() = default;
		auto GetViewLightingChannelMask() const -> uint8 { return Desc.ViewLightingChannelMask; }
		auto GetDesc() const -> const FLightSceneProxyDesc& { return Desc; }
		virtual auto GetKind() const -> ELightSceneProxyKind = 0;

	private:
		auto AttachToSceneInfo(FLightSceneInfo* InSceneInfo) -> void
		{
			check(SceneInfo == nullptr && InSceneInfo != nullptr);
			SceneInfo = InSceneInfo;
		}
		auto DetachFromSceneInfo(FLightSceneInfo* InSceneInfo) -> void
		{
			check(SceneInfo == InSceneInfo);
			SceneInfo = nullptr;
		}

		FLightSceneProxyDesc Desc;
		FLightSceneInfo* SceneInfo = nullptr;

		friend class FLightSceneInfo;
	};

	class FDirectionalLightSceneProxy final : public FLightSceneProxy
	{
	public:
		FDirectionalLightSceneProxy(FLightSceneProxyDesc InDesc,
			FDirectionalLightSceneData InData)
			: FLightSceneProxy(std::move(InDesc)), Data(std::move(InData))
		{
			Data.Direction = Math::NormalizeOr(Data.Direction, FVector3(0), 1.0e-8);
		}
		FDirectionalLightSceneProxy(FLightComponentId Id,
			FDirectionalLightSceneData InData)
			: FDirectionalLightSceneProxy(
				FLightSceneProxyDesc{Id}, std::move(InData)) {}

		auto GetKind() const -> ELightSceneProxyKind override
		{
			return ELightSceneProxyKind::Directional;
		}
		auto GetData() const -> const FDirectionalLightSceneData& { return Data; }

	private:
		FDirectionalLightSceneData Data;
	};

	class FPointLightSceneProxy final : public FLightSceneProxy
	{
	public:
		FPointLightSceneProxy(FLightSceneProxyDesc InDesc,
			FPointLightSceneData InData)
			: FLightSceneProxy(std::move(InDesc)), Data(std::move(InData)) {}
		FPointLightSceneProxy(FLightComponentId Id, FPointLightSceneData InData)
			: FPointLightSceneProxy(
				FLightSceneProxyDesc{Id}, std::move(InData)) {}

		auto GetKind() const -> ELightSceneProxyKind override
		{
			return ELightSceneProxyKind::Point;
		}
		auto GetData() const -> const FPointLightSceneData& { return Data; }

	private:
		FPointLightSceneData Data;
	};

	class FSpotLightSceneProxy final : public FLightSceneProxy
	{
	public:
		FSpotLightSceneProxy(FLightSceneProxyDesc InDesc,
			FSpotLightSceneData InData)
			: FLightSceneProxy(std::move(InDesc)), Data(std::move(InData))
		{
			Data.Direction = Math::NormalizeOr(Data.Direction, FVector3(0), 1.0e-8);
		}
		FSpotLightSceneProxy(FLightComponentId Id, FSpotLightSceneData InData)
			: FSpotLightSceneProxy(
				FLightSceneProxyDesc{Id}, std::move(InData)) {}

		auto GetKind() const -> ELightSceneProxyKind override
		{
			return ELightSceneProxyKind::Spot;
		}
		auto GetData() const -> const FSpotLightSceneData& { return Data; }

	private:
		FSpotLightSceneData Data;
	};
}
