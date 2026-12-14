#include "Renderers/SceneVisibility.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/RenderPreparationTasks.h"

#include "Renderers/ViewPreparationMath.h"

#include "Scene.h"
#include "SceneInfo.h"
#include "Math/Operations.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	static bool IntersectsLightSphere(const FViewFrustum& Frustum, const FVector4& Sphere)
	{
		const double Scale = std::max({1.0, std::abs(Sphere.x), std::abs(Sphere.y), std::abs(Sphere.z), Sphere.w});
		const double Limit = -Sphere.w - PlaneTouchRelativeEpsilon * Scale;
		return std::ranges::none_of(Frustum.Planes, [&](const FVector4& Plane) {
			return glm::dot(Plane, FVector4(FVector3(Sphere), 1.0)) < Limit;
		});
	}

	auto FLightSceneInfo::ShouldRenderLight(const FViewInfo& View) const -> bool
	{
		return View.VisibleLightInfos[GetSceneIndex()].bVisible;
	}

	namespace
	{
		auto IsValidColor(const FVector3f& Color) -> bool
		{
			return Math::IsFinite(Color) && Color.x >= 0.0f
				&& Color.y >= 0.0f && Color.z >= 0.0f;
		}

		auto IsValidDirection(const FVector3& Direction) -> bool
		{
			return Math::IsFinite(Direction)
				&& Math::LengthSquared(Direction) > 1.0e-8;
		}

		auto IsEnabled(float Intensity) -> bool
		{
			return std::isfinite(Intensity) && Intensity > 0.0f;
		}
	}

	static bool IsValidLight(const FLightSceneInfo& Info)
	{
		const auto IsValidLocal = [](const auto& Data) {
			return Math::IsFinite(Data.Position) && IsValidColor(Data.Color) && IsEnabled(Data.Intensity)
				&& std::isfinite(Data.Range) && Data.Range > 0.0f;
		};
		switch (Info.GetKind())
		{
		case ELightSceneProxyKind::Directional:
		{
			const auto& Data = Info.GetDirectionalProxy().GetData();
			return IsValidDirection(Data.Direction) && IsValidColor(Data.Color) && IsEnabled(Data.Intensity);
		}
		case ELightSceneProxyKind::Point:
			return IsValidLocal(Info.GetPointProxy().GetData());
		case ELightSceneProxyKind::Spot:
		{
			const auto& Data = Info.GetSpotProxy().GetData();
			return IsValidLocal(Data) && IsValidDirection(Data.Direction)
				&& std::isfinite(Data.InnerConeAngle) && std::isfinite(Data.OuterConeAngle)
				&& Data.InnerConeAngle >= 0.0f && Data.InnerConeAngle <= Data.OuterConeAngle && Data.OuterConeAngle < 90.0f;
		}
		}
		return false;
	}

	void FSceneRenderer::GatherAndSortLights(FSortedLightSetSceneInfo& Result) const
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GatherAndSortLights");
		Result = {};
		for (const auto* Info : Scene->GetLightSceneInfos())
		{
			if (std::ranges::any_of(Views, [Info](const FViewInfo& View) { return Info->ShouldRenderLight(View); })
				&& IsValidLight(*Info))
				Result.SortedLights.emplace_back(Info);
		}
		Result.SortLights();
	}

	FSortedLightSceneInfo::FSortedLightSceneInfo(const FLightSceneInfo* InLightSceneInfo)
		: LightSceneInfo(InLightSceneInfo)
	{
		switch (LightSceneInfo->GetKind())
		{
		case ELightSceneProxyKind::Point: SortKey = ESortKey::Point; break;
		case ELightSceneProxyKind::Spot: SortKey = ESortKey::Spot; break;
		case ELightSceneProxyKind::Directional:
			SortKey = ESortKey::Directional;
			bClusteredDeferredNotSupported = true;
			break;
		}
	}

	void FSortedLightSetSceneInfo::SortLights()
	{
		std::ranges::sort(SortedLights, [](const auto& A, const auto& B) {
			if (A.bClusteredDeferredNotSupported != B.bClusteredDeferredNotSupported)
				return !A.bClusteredDeferredNotSupported;
			if (A.SortKey != B.SortKey) return A.SortKey < B.SortKey;
			return A.LightSceneInfo->GetId().Value < B.LightSceneInfo->GetId().Value;
		});
		const auto FirstStandard = std::ranges::partition_point(SortedLights,
			[](const auto& Light) { return !Light.bClusteredDeferredNotSupported; });
		const auto FirstDirectional = std::ranges::partition_point(SortedLights,
			[](const auto& Light) { return Light.SortKey != FSortedLightSceneInfo::ESortKey::Directional; });
		ClusteredSupportedEnd = static_cast<size_t>(FirstStandard - SortedLights.begin());
		LocalLightsEnd = static_cast<size_t>(FirstDirectional - SortedLights.begin());
	}

	void FViewInfo::UpdateLocalLightCounts(const FSortedLightSetSceneInfo& SortedLightSet)
	{
		const auto LocalLights = SortedLightSet.GetLocalLights();
		NumVisibleLocalLights = LocalLights.size();
		StandardDeferredStart = SortedLightSet.ClusteredSupportedEnd;
		for (size_t Index = 0; Index < LocalLights.size(); ++Index)
		{
			if (LocalLights[Index].LightSceneInfo->ShouldRenderLight(*this)) continue;
			--NumVisibleLocalLights;
			if (Index < SortedLightSet.ClusteredSupportedEnd) --StandardDeferredStart;
		}
	}

	auto FViewInfo::SelectDirectionalLights(const FSortedLightSetSceneInfo& Lights) -> void
	{
		VisibleDirectionalLights.clear();
		MainDirectionalLight = nullptr;
		AtmosphereLights.fill(nullptr);
		std::array<double, 2> Luminance{};
		std::pair<int32, double> SelectedRank{};
		for (const auto& Entry : Lights.GetDirectionalLights())
		{
			if (!Entry.LightSceneInfo->ShouldRenderLight(*this)) continue;
			const auto& Light = Entry.LightSceneInfo->GetDirectionalProxy();
			const auto& Data = Light.GetData();
			const auto Rank = std::pair{Data.ForwardShadingPriority,
				Math::LengthSquared(FVector3(Data.Color) * static_cast<double>(Data.Intensity))};
			if (!MainDirectionalLight || Rank > SelectedRank)
			{
				MainDirectionalLight = &Light;
				SelectedRank = Rank;
			}
			VisibleDirectionalLights.push_back(&Light);
			const auto Slot = static_cast<size_t>(Data.AtmosphereSunLightIndex);
			if (Data.bAtmosphereSunLight && Slot < AtmosphereLights.size())
			{
				const double Brightness = Math::Dot(FVector3(Data.Color), FVector3(0.2126, 0.7152, 0.0722)) * Data.Intensity;
				if (!AtmosphereLights[Slot] || Brightness > Luminance[Slot])
				{
					AtmosphereLights[Slot] = &Light;
					Luminance[Slot] = Brightness;
				}
			}
		}
	}

	void FSceneRenderer::ComputeLightVisibility()
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComputeLightVisibility");
		for (auto& View : Views) View.ComputeLightVisibility(Scene->GetLightSceneInfos());
	}

	void FViewInfo::ComputeLightVisibility(std::span<const FLightSceneInfo* const> Lights)
	{
		const auto& Requirements = Logical.Requirements;
		const auto& Frustum = Requirements.MainViewCulling.Frustum;
		VisibleLightInfos.resize(Lights.size());
		for (const auto* Light : Lights)
		{
			const bool bDirectional = Light->GetKind() == ELightSceneProxyKind::Directional;
			auto& Visibility = VisibleLightInfos[Light->GetSceneIndex()];
			Visibility.bVisible = (Light->GetProxy().GetViewLightingChannelMask() & ViewLightingChannelMask)
				&& (bDirectional || (Requirements.bSelectLocalLights &&
					(!Frustum || IntersectsLightSphere(*Frustum, Light->GetBoundingSphere()))));
		}
	}

	auto ResolveMainViewCullingPolicy(const FSceneView& View) -> FMainViewCullingPolicy
	{
		FMainViewCullingPolicy Policy;
		Policy.bEnabled = View.Settings.Mode.VisibilityMode == EViewVisibilityMode::Normal;
		FViewFrustum Frustum;
		if (Policy.bEnabled && TryBuildViewFrustum(View, Frustum))
			Policy.Frustum = Frustum;
		return Policy;
	}

	static auto ClassifySceneVisibility(std::span<const FPrimitiveBounds> Inputs,
		std::span<const FPrimitiveFlagsCompact> Flags, const FMainViewCullingPolicy& Policy,
		bool bAllowTasks) -> FSceneVisibilityClassification
	{
		check(Inputs.size() == Flags.size());
		using EClass = EPrimitiveVisibilityClassification;
		FSceneVisibilityClassification Result;
		Result.Primitives.resize(Inputs.size());
		const auto Classify = [&](size_t Index) {
			const auto& Input = Inputs[Index];
			EClass Classification;
			if (!Flags[Index].bVisible) Classification = EClass::Hidden;
			else if (!Policy.bEnabled) Classification = EClass::VisibleCullingDisabled;
			else if (!Policy.Frustum) Classification = EClass::VisibleInvalidViewFallback;
			else
			{
				switch (ClassifyPrimitiveBounds(*Policy.Frustum, Input.BoxSphereBounds))
				{
				case EViewBoundsClassification::Inside: Classification = EClass::VisibleInside; break;
				case EViewBoundsClassification::Intersecting: Classification = EClass::VisibleIntersecting; break;
				case EViewBoundsClassification::Outside: Classification = EClass::FrustumCulled; break;
				case EViewBoundsClassification::InvalidBounds: Classification = EClass::VisibleInvalidBoundsFallback; break;
				default: Classification = EClass::VisibleInvalidBoundsFallback; break;
				}
			}
			Result.Primitives[Index] = Classification;
		};
		Result.TaskCount = RendererPrivate::RunPreparationRanges("Renderer.ClassifyVisibility", Inputs.size(), 512,
			bAllowTasks && Inputs.size() >= 1024, Classify);
		return Result;
	}

	auto ClassifySceneVisibility(std::span<const FPrimitiveBounds> Inputs,
		std::span<const FPrimitiveFlagsCompact> Flags,
		const FSceneView& View, bool bAllowTasks) -> FSceneVisibilityClassification
	{
		return ClassifySceneVisibility(Inputs, Flags, ResolveMainViewCullingPolicy(View), bAllowTasks);
	}

	auto PrepareSceneVisibility(
		const FScene& Scene,
		const FMainViewCullingPolicy& Policy,
		FSceneVisibilityResult& Result,
		bool bCollectPrimitiveRecords) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareVisibility");
		Result.Counts = {};
		Result.PrimitiveRecords.clear();
		Result.SceneInfos.clear();
		const auto& SceneInfos = Scene.GetPrimitiveSceneInfos();
		if (bCollectPrimitiveRecords)
			Result.PrimitiveRecords.reserve(SceneInfos.size());

		const auto Bounds = Scene.GetPrimitiveBounds();
		check(Bounds.size() == SceneInfos.size());
		const auto Classified = ClassifySceneVisibility(Bounds, Scene.GetPrimitiveFlagsCompact(), Policy, true);
		for (size_t Index = 0; Index < SceneInfos.size(); ++Index)
		{
			const auto* SceneInfo = SceneInfos[Index];
			check(SceneInfo != nullptr);
			if (!SceneInfo) continue;
			++Result.Counts.SubmittedPrimitives;
			const auto Classification = Classified.Primitives[Index];
			const bool bVisible = Classification != EPrimitiveVisibilityClassification::Hidden
				&& Classification != EPrimitiveVisibilityClassification::FrustumCulled;
			Result.Counts.HiddenPrimitives += Classification == EPrimitiveVisibilityClassification::Hidden;
			Result.Counts.FrustumCulledPrimitives += Classification == EPrimitiveVisibilityClassification::FrustumCulled;
			Result.Counts.InvalidViewFallbacks += Classification == EPrimitiveVisibilityClassification::VisibleInvalidViewFallback;
			Result.Counts.InvalidBoundsFallbacks += Classification == EPrimitiveVisibilityClassification::VisibleInvalidBoundsFallback;
			const bool bClassificationValid = Classification
				!= EPrimitiveVisibilityClassification::Invalid;
			checkf(bClassificationValid,
				"Every submitted primitive requires a known visibility classification.");
			if (bCollectPrimitiveRecords)
				Result.PrimitiveRecords.push_back({SceneInfo, Classification});
			if (!bVisible)
			{
				continue;
			}
			Result.SceneInfos.push_back(SceneInfo);
		}

		const bool bCountersConserved = Result.Counts.SubmittedPrimitives
			== Result.Counts.HiddenPrimitives + Result.Counts.FrustumCulledPrimitives
				+ Result.SceneInfos.size();
		check(bCountersConserved);
		const bool bRecordCountMatches =
			!bCollectPrimitiveRecords
			|| Result.PrimitiveRecords.size() == Result.Counts.SubmittedPrimitives;
		check(bRecordCountMatches);
	}

	auto PrepareSceneVisibility(
		const FScene& Scene,
		const FSceneView& View,
		FSceneVisibilityResult& Result,
		bool bCollectPrimitiveRecords) -> void
	{
		PrepareSceneVisibility(Scene, ResolveMainViewCullingPolicy(View), Result, bCollectPrimitiveRecords);
	}

	auto PrepareSceneVisibility(
		const FScene& Scene,
		const FSceneView& View) -> FSceneVisibilityResult
	{
		FSceneVisibilityResult Result;
		PrepareSceneVisibility(Scene, View, Result);
		return Result;
	}
} // namespace Durin
