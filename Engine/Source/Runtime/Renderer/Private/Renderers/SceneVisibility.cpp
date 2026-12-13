#include "Renderers/SceneVisibility.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/RenderPreparationTasks.h"

#include "Renderers/ViewPreparationMath.h"

#include "Scene.h"
#include "SceneInfo.h"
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

	static auto ClassifySceneVisibility(std::vector<FPrimitiveVisibilityInput> Inputs, const FMainViewCullingPolicy& Policy,
		bool bAllowTasks) -> FSceneVisibilityClassification
	{
		using EClass = EPrimitiveVisibilityClassification;
		FSceneVisibilityClassification Result;
		Result.Primitives.resize(Inputs.size());
		const auto Classify = [&](size_t Index) {
			const auto& Input = Inputs[Index];
			EClass Classification;
			if (!Input.bVisible) Classification = EClass::Hidden;
			else if (!Policy.bEnabled) Classification = EClass::VisibleCullingDisabled;
			else if (!Policy.Frustum) Classification = EClass::VisibleInvalidViewFallback;
			else
			{
				switch (ClassifyWorldBounds(*Policy.Frustum, Input.WorldBounds))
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

	auto ClassifySceneVisibility(std::vector<FPrimitiveVisibilityInput> Inputs,
		const FSceneView& View, bool bAllowTasks) -> FSceneVisibilityClassification
	{
		return ClassifySceneVisibility(std::move(Inputs), ResolveMainViewCullingPolicy(View), bAllowTasks);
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

		std::vector<FPrimitiveVisibilityInput> Inputs;
		Inputs.reserve(SceneInfos.size());
		for (const auto* Info : SceneInfos)
			Inputs.push_back({Info ? Info->GetWorldBounds() : FBox{}, Info && Info->IsVisible()});
		const auto Classified = ClassifySceneVisibility(std::move(Inputs), Policy, true);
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
