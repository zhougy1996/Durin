#include "Renderers/ForwardLighting.h"

#include "Renderers/SceneRenderer.h"
#include "Profiling/Profiling.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/DirectionalShadowView.h"

#include "Math/Operations.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "SceneView.h"

namespace Durin
{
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

	static auto UsesLocalLights(const FSceneViewRequirements& Requirements) -> bool
	{
		return Requirements.bForwardLocalLights || Requirements.bDeferredLocalLights;
	}

	static auto IsLightVisible(const FSceneViewRequirements& Requirements, const FBox& Bounds) -> bool
	{
		const auto& Frustum = Requirements.MainViewCulling.Frustum;
		return !Frustum || ClassifyWorldBounds(*Frustum, Bounds) != EViewBoundsClassification::Outside;
	}

	void FSceneRenderer::GatherAndSortLights(FSortedLightSetSceneInfo& Result) const
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GatherAndSortLights");
		Result = {};
		Result.SubmittedDirectional = Scene->GetDirectionalLightSceneInfos().size();
		for (const FLightSceneInfo* Info : Scene->GetDirectionalLightSceneInfos())
		{
			const auto& Data = Info->GetDirectionalProxy().GetData();
			if (!IsValidDirection(Data.Direction) || !IsValidColor(Data.Color)
				|| !IsEnabled(Data.Intensity) || !std::ranges::any_of(Views, [&](const FViewInfo& View) {
					return Info->GetProxy().GetViewLightingChannelMask() & View.ViewLightingChannelMask;
				}))
			{
				++Result.RejectedDirectional;
				continue;
			}
			Result.SortedLights.emplace_back(Info);
		}
		check(Result.SortedLights.size() + Result.RejectedDirectional == Result.SubmittedDirectional);

		auto PrepareLocal = [&](const FLightSceneInfo& Info, FLocalLightGatherCounts& Counts) {
			const auto IsValidLocal = [](const auto& Data) {
				return Math::IsFinite(Data.Position) && IsValidColor(Data.Color) && IsEnabled(Data.Intensity)
					&& std::isfinite(Data.Range) && Data.Range > 0.0f;
			};
			const auto IsValidSpot = [&](const FSpotLightSceneData& Data) {
				return IsValidLocal(Data) && IsValidDirection(Data.Direction)
					&& std::isfinite(Data.InnerConeAngle) && std::isfinite(Data.OuterConeAngle)
					&& Data.InnerConeAngle >= 0.0f && Data.InnerConeAngle <= Data.OuterConeAngle && Data.OuterConeAngle < 90.0f;
			};
			const bool bValid = Info.GetKind() == ELightSceneProxyKind::Point
				? IsValidLocal(Info.GetPointProxy().GetData()) : IsValidSpot(Info.GetSpotProxy().GetData());
			if (!bValid)
			{
				++Counts.Rejected;
				return;
			}
			const auto& Bounds = Info.GetInfluenceBounds();
			bool bChannelMatched = false;
			for (const auto& View : Views)
			{
				if (!UsesLocalLights(View.Logical.Requirements)
					|| !(Info.GetProxy().GetViewLightingChannelMask() & View.ViewLightingChannelMask)) continue;
				bChannelMatched = true;
				if (IsLightVisible(View.Logical.Requirements, Bounds))
				{
					Result.SortedLights.emplace_back(&Info);
					return;
				}
			}
			if (bChannelMatched) ++Counts.FrustumCulled;
			else ++Counts.Rejected;
		};

		if (std::ranges::any_of(Views, [](const FViewInfo& View) { return UsesLocalLights(View.Logical.Requirements); }))
		{
			Result.Point.Submitted = Scene->GetPointLightSceneInfos().size();
			for (const auto* Info : Scene->GetPointLightSceneInfos()) PrepareLocal(*Info, Result.Point);
			Result.Spot.Submitted = Scene->GetSpotLightSceneInfos().size();
			for (const auto* Info : Scene->GetSpotLightSceneInfos()) PrepareLocal(*Info, Result.Spot);
		}
		Result.SortLights();
		check(Result.UnbatchedLightStart == Result.Point.Visible() + Result.Spot.Visible());
	}

	FSortedLightSceneInfo::FSortedLightSceneInfo(const FLightSceneInfo* InLightSceneInfo)
		: LightSceneInfo(InLightSceneInfo)
	{
		switch (LightSceneInfo->GetKind())
		{
		case ELightSceneProxyKind::Point: SortKey = ESortKey::Point; break;
		case ELightSceneProxyKind::Spot: SortKey = ESortKey::Spot; break;
		case ELightSceneProxyKind::Directional: SortKey = ESortKey::Directional; break;
		}
	}

	void FSortedLightSetSceneInfo::SortLights()
	{
		std::ranges::sort(SortedLights, [](const auto& A, const auto& B) {
			if (A.SortKey != B.SortKey) return A.SortKey < B.SortKey;
			return A.LightSceneInfo->GetId().Value < B.LightSceneInfo->GetId().Value;
		});
		const auto FirstDirectional = std::ranges::lower_bound(SortedLights, FSortedLightSceneInfo::ESortKey::Directional,
			{}, &FSortedLightSceneInfo::SortKey);
		UnbatchedLightStart = static_cast<size_t>(FirstDirectional - SortedLights.begin());
	}

	auto FSortedLightSetSceneInfo::FindMainDirectionalLight(uint8 ViewLightingChannelMask) const -> const FDirectionalLightSceneProxy*
	{
		const FDirectionalLightSceneProxy* Selected = nullptr;
		std::pair<int32, double> SelectedRank{};
		for (const auto& Entry : GetDirectionalLights())
		{
			const auto& Light = Entry.LightSceneInfo->GetDirectionalProxy();
			if (!(Light.GetViewLightingChannelMask() & ViewLightingChannelMask)) continue;
			const auto& Data = Light.GetData();
			const auto Rank = std::pair{Data.ForwardShadingPriority,
				Math::LengthSquared(FVector3(Data.Color) * static_cast<double>(Data.Intensity))};
			if (!Selected || Rank > SelectedRank)
			{
				Selected = &Light;
				SelectedRank = Rank;
			}
		}
		return Selected;
	}

	auto BuildViewLightingUniform(
		const FDirectionalLightSceneProxy* MainDirectionalLight,
		const FSceneView& View,
		const FPreparedDirectionalShadowView* Shadow) -> FViewLightingUniform
	{
		FViewLightingUniform Result;
		Result.ViewPosition = FVector4f(0.0f);
		Result.Counts[0] = MainDirectionalLight != nullptr;
		if (MainDirectionalLight)
		{
			const auto& Light = MainDirectionalLight->GetData();
			Result.Directional.Direction = FVector4f(FVector3f(Light.Direction), 0.0f);
			Result.Directional.ColorIntensity = FVector4f(Light.Color, Light.Intensity);
		}
		if (Shadow != nullptr && Shadow->bEnabled
			&& MainDirectionalLight
			&& Shadow->LightId == MainDirectionalLight->GetDesc().Id)
		{
			Result.DirectionalShadow.Control = {
				1.0f, static_cast<float>(Shadow->DiagnosticMode),
				static_cast<float>(Shadow->CascadeCount),
				static_cast<float>(Shadow->Candidate)};
			Result.DirectionalShadow.ViewDepthTransform = FVector4f(
				FVector4(FVector3(Shadow->ViewDepthTransform),
					Shadow->ViewDepthTransform.w + Math::Dot(FVector3(Shadow->ViewDepthTransform), View.ViewLocation)));
			Result.DirectionalShadow.SplitDepths = {
				static_cast<float>(Shadow->SplitDepths[0]),
				static_cast<float>(Shadow->SplitDepths[1]),
				static_cast<float>(Shadow->SplitDepths[2]),
				static_cast<float>(Shadow->SplitDepths[3])};
			if (Shadow->CascadeCount == 1)
			{
				Result.DirectionalShadow.SplitDepths.z =
					Result.DirectionalShadow.SplitDepths.y;
				Result.DirectionalShadow.SplitDepths.w =
					Result.DirectionalShadow.SplitDepths.y;
			}
			Result.DirectionalShadow.LightTransition = {
				static_cast<float>(Shadow->LightDirection.x),
				static_cast<float>(Shadow->LightDirection.y),
				static_cast<float>(Shadow->LightDirection.z),
				static_cast<float>(DirectionalShadowTransitionFraction)};
			for (uint32 CascadeIndex = 0;
				CascadeIndex < Shadow->CascadeCount; ++CascadeIndex)
			{
				const auto& Cascade = Shadow->Cascades[CascadeIndex];
				auto& Packed = Result.DirectionalShadow.Cascades[CascadeIndex];
				const FMatrix TranslatedWorldToShadow = Cascade.WorldToShadowMatrix
					* Math::TranslationMatrix(View.ViewLocation);
				for (uint32 Column = 0; Column < 4; ++Column)
					for (uint32 Row = 0; Row < 4; ++Row)
						Packed.WorldToShadow[Column][Row] = static_cast<float>(
							TranslatedWorldToShadow[Row][Column]);
				Packed.TexelBias = {
					static_cast<float>(Cascade.TexelWorldSize.x),
					static_cast<float>(Cascade.TexelWorldSize.y),
					Cascade.Bias.ComparisonDepth, Cascade.Bias.NormalWorld};
				Packed.RasterBias = {
					Cascade.Bias.RasterConstant, Cascade.Bias.RasterSlope,
					Cascade.Bias.RasterClamp,
					Cascade.Bias.NormalizedRasterSeparation};
				Packed.Filter = {
					1.0f / static_cast<float>(Shadow->Resolution),
					1.0f / static_cast<float>(Shadow->Resolution),
					static_cast<float>(Cascade.Filter.Quality),
					Cascade.Filter.FootprintRadiusTexels};
				const float Guard = Shadow->Candidate
					== EDirectionalShadowCandidate::ThreeCascades
					? static_cast<float>(Cascade.Filter.GuardTexels)
						/ static_cast<float>(Shadow->Resolution)
					: 0.0f;
				Packed.ValidRegion = {Guard, Guard, 1.0f - Guard, 1.0f - Guard};
			}
		}
		return Result;
	}

	auto BuildLocalLightRecords(const FSortedLightSetSceneInfo& Lights, const FSceneView& View,
		uint32 MaxRecords, const FViewFrustum* ViewFrustum) -> FPackedLocalLights
	{
		FPackedLocalLights Result;
		Result.Point = Lights.Point;
		Result.Spot = Lights.Spot;
		Result.Records.reserve(std::min<size_t>(Lights.GetLocalLights().size(), MaxRecords));
		for (const auto& Entry : Lights.GetLocalLights())
		{
			const auto* Info = Entry.LightSceneInfo;
			const bool bPoint = Info->GetKind() == ELightSceneProxyKind::Point;
			auto& Counts = bPoint ? Result.Point : Result.Spot;
			if (!(Info->GetProxy().GetViewLightingChannelMask() & View.ViewLightingChannelMask))
			{
				++Counts.Rejected;
				continue;
			}
			if (ViewFrustum && ClassifyWorldBounds(*ViewFrustum, Info->GetInfluenceBounds()) == EViewBoundsClassification::Outside)
			{
				++Counts.FrustumCulled;
				continue;
			}
			if (Result.Records.size() == MaxRecords) continue;
			auto& Packed = Result.Records.emplace_back();
			const auto PackCommon = [&](const auto& Light) {
				Packed.PositionInverseRange = FVector4f(FVector3f(View.TranslateWorldPosition(Light.Position)), 1.0f / Light.Range);
				Packed.ColorIntensity = FVector4f(Light.Color, Light.Intensity);
			};
			if (bPoint)
			{
				++Result.NumPointLights;
				PackCommon(Info->GetPointProxy().GetData());
				Packed.DirectionType = FVector4f(1, 0, 0, 0);
			}
			else
			{
				const auto& Light = Info->GetSpotProxy().GetData();
				PackCommon(Light);
				Packed.DirectionType = FVector4f(FVector3f(Light.Direction), 1.0f);
				const float InnerCos = std::cos(Math::DegreesToRadians(Light.InnerConeAngle));
				const float OuterCos = std::cos(Math::DegreesToRadians(Light.OuterConeAngle));
				const float Denominator = InnerCos - OuterCos;
				Packed.SpotCone = FVector4f(
					InnerCos, OuterCos,
					Denominator > 1.0e-6f ? 1.0f / Denominator : 0.0f,
					Denominator > 1.0e-6f ? 0.0f : 1.0f);
			}
		}
		check(Result.Records.size() == std::min<size_t>(MaxRecords, Result.Point.Visible() + Result.Spot.Visible()));
		return Result;
	}
}
