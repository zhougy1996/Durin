#include "Renderers/SceneVisibility.h"
#include "Renderers/SceneOcclusion.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/ViewInfo.h"
#include "Tasks/TaskScheduler.h"

#include "Renderers/ViewPreparationMath.h"

#include "Scene.h"
#include "SceneInfo.h"
#include "Rendering/ParallelMeshBatchProvider.h"
#include "StaticMesh/StaticMeshLODSelection.h"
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

	void FViewInfo::ComputeLightVisibility(std::span<const FLightSceneInfo* const> Lights)
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComputeLightVisibility");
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

	static auto ClassifyPrimitive(const FPrimitiveBounds& Input, const FPrimitiveFlagsCompact& Flags,
		const FMainViewCullingPolicy& Policy) -> EPrimitiveVisibilityClassification
	{
		using EClass = EPrimitiveVisibilityClassification;
		if (!Flags.bVisible) return EClass::Hidden;
		if (!Policy.bEnabled) return EClass::VisibleCullingDisabled;
		if (!Policy.Frustum) return EClass::VisibleInvalidViewFallback;
		switch (ClassifyPrimitiveBounds(*Policy.Frustum, Input.BoxSphereBounds))
		{
		case EViewBoundsClassification::Inside: return EClass::VisibleInside;
		case EViewBoundsClassification::Intersecting: return EClass::VisibleIntersecting;
		case EViewBoundsClassification::Outside: return EClass::FrustumCulled;
		default: return EClass::VisibleInvalidBoundsFallback;
		}
	}

	void FMeshViewPreparationFact::SelectLOD(std::span<const FMeshLODSelectionEntry> LODs, bool bForceLOD0)
	{
		const uint32 Requested = bForceLOD0 ? 0u : SelectStaticMeshLOD(Projected.NormalizedScreenSize, LODs);
		LOD = FPreparedMeshLODSelection{Requested, ResolveAvailableStaticMeshLOD(Requested, LODs)};
	}

	static auto FinalizeSceneVisibility(std::span<const FPrimitiveFlagsCompact> Flags, FSceneVisibilityResult& Result, bool bOcclusionEnabled) -> void;

	// The scene and view storage stay fixed through Finish. Only the reduction
	// reads other ranges' counts. No worker calls back into the render thread.
	struct FFrustumWork
	{
		struct FRange
		{
			FSceneViewVisibilityStatistics Counts;
			std::vector<uint32> DynamicIndices;
			std::vector<FStaticMeshReference> StaticReferences;
			std::vector<uint32> StaticIndices;
			bool bReferencesReady = false;
			bool bComplete = false;
		};

		std::span<const FPrimitiveBounds> Inputs;
		std::span<const FPrimitiveFlagsCompact> Flags;
		std::span<FPrimitiveSceneInfo* const> Infos;
		std::span<EPrimitiveVisibilityClassification> Diagnostics;
		FMainViewCullingPolicy Policy;
		FSceneVisibilityResult* Result = nullptr;
		static constexpr size_t MaxRanges = 8;
		std::array<FRange, MaxRanges> Ranges{};
		std::array<FHZBRange, MaxRanges> OcclusionRanges;
		const FSceneView* View = nullptr;
		size_t RangeCount = 0;
		size_t WordsPerRange = 0;
		Tasks::FTask Ready;
		Tasks::FTask RelevanceReady;
		bool bLaunched = false;
		bool bDrained = false;
		std::array<Tasks::FTask, MaxRanges> TasksByRange;
		Tasks::FTask Publication;
		std::array<Tasks::FTask, MaxRanges> ReferencesReady;
		bool bAllowInstanceRanges = false;
		bool bSucceeded = false;

		void ComputeRelevance(FRange& Range, uint32 Index, const FBoxScreenSizeProjection& Projection)
		{
			const auto& Input = Flags[Index];
			auto& Output = Result->PrimitiveViewRelevanceMap[Index];
			Output = {};
			Output.bRenderInMainPass = Output.bDrawRelevance = Input.bRenderInMainPass;
			Output.bShadowRelevance = Input.bCastShadow;
			Output.bStaticRelevance = Input.bHasStaticMeshes;
			Output.bDynamicRelevance = !Input.bHasStaticMeshes;
			if (!Input.bRenderInMainPass) return;
			const auto& Info = *Infos[Index];
			auto& Fact = Output.ViewFact;
			Fact.Projected = Projection.Project(Info.GetWorldBounds());
			const bool Force = View->Settings.Mode.LODMode == EViewLODMode::ForceLOD0;
			if (const auto& Static = Info.GetStaticMeshes())
			{
				Fact.SelectLOD(Static->LODs, Force);
				Range.StaticIndices.push_back(Index);
				Output.FirstReference = static_cast<uint32>(Range.StaticReferences.size());
				for (const auto& Section : Static->Sections)
					if (Section.LOD == Fact.LOD->Selected)
						for (uint32 Offset = 0; Offset < Section.Count; ++Offset)
							Range.StaticReferences.push_back({Section.First + Offset, UINT64_MAX});
				Output.NumReferences = static_cast<uint32>(Range.StaticReferences.size()) - Output.FirstReference;
			}
			else if (const auto* Parallel = dynamic_cast<const FParallelMeshBatchProvider*>(&Info.GetProxy()))
			{
				if (const auto LODs = Parallel->GetParallelLODs(); !LODs.empty()) Fact.SelectLOD(LODs, Force);
				GatherDynamicMeshElements(Info, *View, Output, bAllowInstanceRanges);
			}
			else Range.DynamicIndices.push_back(Index);
		}

		void ResolveStaticReferences(size_t Index)
		{
			auto& Range = Ranges[Index];
			if (!Range.bComplete) return;
			for (const auto Primitive : Range.StaticIndices)
			{
				const auto& Output = Result->PrimitiveViewRelevanceMap[Primitive];
				for (auto& Ref : std::span(Range.StaticReferences).subspan(Output.FirstReference, Output.NumReferences))
				{
					const auto Published = Infos[Primitive]->GetPublishedMeshRelevance(Ref.MeshIndex);
					// Preserve definitive exclusions for the binding-aware lookup at admission.
					Ref.CommandVariants = Published.CommandInfosMask;
					for (auto Mask = Published.ExcludedPasses; Mask; Mask &= Mask - 1)
						Ref.CommandVariants |= uint64{15} << (4 * std::countr_zero(Mask));
				}
			}
			Range.bReferencesReady = true;
		}

		void ClassifyRange(size_t Index)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ClassifyVisibility");
			using EClass = EPrimitiveVisibilityClassification;
			const size_t First = Index * WordsPerRange;
			const size_t End = std::min(First + WordsPerRange, Result->FrustumVisibilityMap.size());
			FSceneViewVisibilityStatistics Local{};
			auto& Range = Ranges[Index];
			Range = {};
			std::optional<FBoxScreenSizeProjection> Projection;
			if (View) Projection.emplace(*View);
			auto& Queries = OcclusionRanges[Index];
			Queries.Tests.clear();
			Queries.HistoryHits = 0;
			Queries.bUntrustedDepth = false;
			for (size_t Word = First; Word < End; ++Word)
			{
				uint64 Mask = 0, Occluded = 0, Definite = 0;
				const size_t Base = Word * 64;
				const size_t Limit = std::min(Base + 64, Inputs.size());
				for (size_t Primitive = Base; Primitive < Limit; ++Primitive)
				{
					const auto Class = ClassifyPrimitive(Inputs[Primitive], Flags[Primitive], Policy);
					if (!Diagnostics.empty()) Diagnostics[Primitive] = Class;
					if (!Result->PrimitiveRecords.empty()) Result->PrimitiveRecords[Primitive] = {Infos[Primitive], Class};
					if (Class == EClass::Hidden) ++Local.HiddenPrimitives;
					else if (Class == EClass::FrustumCulled) ++Local.FrustumCulledPrimitives;
					else
					{
						const uint64 Bit = uint64{1} << (Primitive - Base);
						Mask |= Bit;
						if (Result->Occlusion)
						{
							const auto Hit = Result->Occlusion->Test(*View, *Infos[Primitive], Flags[Primitive], Queries);
							if (Hit == EOcclusionResult::Occluded) Occluded |= Bit;
							if (Hit == EOcclusionResult::Visible) Definite |= Bit;
						}
						Local.InvalidViewFallbacks += Class == EClass::VisibleInvalidViewFallback;
						Local.InvalidBoundsFallbacks += Class == EClass::VisibleInvalidBoundsFallback;
					}
				}
				Result->FrustumVisibilityMap[Word] = Mask;
				Result->PrimitiveVisibilityMap[Word] = Mask & ~Occluded;
				Result->PrimitiveDefinitelyUnoccludedMap[Word] = Definite;
				if (View)
					for (uint64 Bits = Mask & ~Occluded; Bits; Bits &= Bits - 1)
						ComputeRelevance(Range, static_cast<uint32>(Base + std::countr_zero(Bits)), *Projection);
			}
			Range.Counts = Local;
			Range.bComplete = true;
		}

		void Reduce()
		{
			auto& Counts = Result->Counts;
			Counts = {.SubmittedPrimitives = Inputs.size()};
			for (const auto& Range : std::span(Ranges).first(RangeCount))
			{
				if (!Range.bComplete) return;
				Counts.HiddenPrimitives += Range.Counts.HiddenPrimitives;
				Counts.FrustumCulledPrimitives += Range.Counts.FrustumCulledPrimitives;
				Counts.InvalidBoundsFallbacks += Range.Counts.InvalidBoundsFallbacks;
				Counts.InvalidViewFallbacks += Range.Counts.InvalidViewFallbacks;
			}
			Counts.FrustumVisiblePrimitives = Inputs.size() - Counts.HiddenPrimitives - Counts.FrustumCulledPrimitives;
			if (Result->Occlusion)
			{
				Result->PendingTests = Result->Occlusion->BuildBatch(std::span(OcclusionRanges).first(RangeCount));
				if (!Result->PendingTests)
				{
					Result->PrimitiveVisibilityMap = Result->FrustumVisibilityMap;
					std::ranges::fill(Result->PrimitiveDefinitelyUnoccludedMap, 0);
				}
			}
			bSucceeded = true;
		}

		void Launch(bool bParallel)
		{
			check(Inputs.size() == Flags.size());
			const size_t Words = (Inputs.size() + 63) / 64;
			Result->FrustumVisibilityMap.resize(Words);
			Result->PrimitiveVisibilityMap.resize(Words);
			Result->PrimitiveDefinitelyUnoccludedMap.resize(Words);
			Result->PendingTests.reset();
			Result->bHasReceiverPackets = View != nullptr;
			Result->StaticReferences.clear();
			Result->PrimitiveViewRelevanceMap.assign(Infos.size(), {});
			WordsPerRange = bParallel ? std::max(size_t{8}, (Words + Ranges.size() - 1) / Ranges.size()) : std::max(size_t{1}, Words);
			RangeCount = (Words + WordsPerRange - 1) / WordsPerRange;
			if (!bParallel || !RangeCount)
			{
				if (RangeCount)
				{
					ClassifyRange(0);
					if (View && !Publication.IsCompleted())
						ReferencesReady[0] = Tasks::Launch("Renderer.StaticReferences", [this] { ResolveStaticReferences(0); },
							Tasks::Prerequisites(Publication));
					else if (View) ResolveStaticReferences(0);
				}
				RelevanceReady = ReferencesReady[0];
				bLaunched = true;
				Reduce();
				return;
			}

			const bool bResolveInRange = View && Publication.IsCompleted();
			for (size_t Index = 0; Index < RangeCount; ++Index)
			{
				TasksByRange[Index] = Tasks::Launch("Renderer.FrustumCull", [this, Index, bResolveInRange] {
					try
					{
						ClassifyRange(Index);
						if (bResolveInRange) ResolveStaticReferences(Index);
					}
					catch (...) { /* Leave this range incomplete for the owner to retry. */ }
				});
				if (bResolveInRange) ReferencesReady[Index] = TasksByRange[Index];
				else if (View)
					ReferencesReady[Index] = Tasks::Launch("Renderer.StaticReferences",
						[this, Index] { ResolveStaticReferences(Index); }, Tasks::Prerequisites(TasksByRange[Index], Publication));
			}
			Ready = Tasks::Launch("Renderer.ReduceVisibility", [this] {
				try { Reduce(); }
				catch (...) { /* Retry reduction on the owner. */ }
			},
				std::span(TasksByRange).first(RangeCount));
			if (View && !bResolveInRange)
			{
				Tasks::FTaskEvent Join("Renderer.RelevanceReady");
				Join.AddPrerequisites(Ready);
				Join.AddPrerequisites(std::span(ReferencesReady).first(RangeCount));
				Join.Trigger();
				RelevanceReady = Join;
			}
			else RelevanceReady = Ready;
			bLaunched = true;
		}

		void StartView(const FScene& Scene, const FMainViewCullingPolicy& Culling,
			FSceneVisibilityResult& Output, bool bParallel, bool bCollectRecords = false)
		{
			Inputs = Scene.GetPrimitiveBounds();
			Flags = Scene.GetPrimitiveFlagsCompact();
			Infos = Scene.GetPrimitiveSceneInfos();
			check(Inputs.size() == Infos.size());
			Policy = Culling;
			Result = &Output;
			Output.PrimitiveRecords.resize(bCollectRecords ? Infos.size() : 0);
			Launch(bParallel);
		}

		void Drain()
		{
			if (bDrained) return;
			if (!RelevanceReady.IsCompleted()) require(RelevanceReady.Wait());
			if (!bLaunched)
			{
				if (!Ready.IsCompleted()) require(Ready.Wait());
				// A failed launch can leave ranges without a covering continuation.
				for (size_t Index = 0; Index < RangeCount; ++Index)
				{
					const auto& Tail = ReferencesReady[Index].IsValid() ? ReferencesReady[Index] : TasksByRange[Index];
					if (!Tail.IsCompleted()) require(Tail.Wait());
				}
			}
			bDrained = true;
		}
		~FFrustumWork() { Drain(); }

		auto Complete() -> bool
		{
			Drain();
			if (bSucceeded) return true;
			try
			{
				for (size_t Index = 0; Index < RangeCount; ++Index)
					if (!Ranges[Index].bComplete)
					{
						ClassifyRange(Index);
						if (View) ResolveStaticReferences(Index);
					}
				Reduce();
			}
			catch (...) { return false; }
			return bSucceeded;
		}

		void FinishGatherDynamicMeshElements(FRange& Range)
		{
			for (const auto Index : Range.DynamicIndices)
			{
				auto& Relevance = Result->PrimitiveViewRelevanceMap[Index];
				const auto& Info = *Infos[Index];
				if (const auto LODs = Info.GetProxy().CaptureLODSelection_RenderThread())
					Relevance.ViewFact.SelectLOD(*LODs, View->Settings.Mode.LODMode == EViewLODMode::ForceLOD0);
				GatherDynamicMeshElements(Info, *View, Relevance, bAllowInstanceRanges);
			}
		}

		auto FinalizeRelevance() -> bool
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareVisibility");
			if (!Complete()) return false;
			if (View)
			{
				// A depth writer in another range may have invalidated provisional culling.
				if (Result->Occlusion && !Result->PendingTests && RangeCount)
				{
					const FBoxScreenSizeProjection Projection(*View);
					for (size_t Word = 0; Word < Result->PrimitiveVisibilityMap.size(); ++Word)
						for (uint64 Bits = Result->PrimitiveVisibilityMap[Word]; Bits; Bits &= Bits - 1)
						{
							const uint32 Index = static_cast<uint32>(Word * 64 + std::countr_zero(Bits));
							const auto& Relevance = Result->PrimitiveViewRelevanceMap[Index];
							if (!Relevance.bStaticRelevance && !Relevance.bDynamicRelevance)
								ComputeRelevance(Ranges[Word / WordsPerRange], Index, Projection);
						}
				}
				const auto ActiveRanges = std::span(Ranges).first(RangeCount);
				if (RangeCount > 1)
				{
					size_t Total = 0;
					for (const auto& Range : ActiveRanges) Total += Range.StaticReferences.size();
					Result->StaticReferences.reserve(Total);
				}
				for (auto& Range : ActiveRanges)
				{
					check(Range.bReferencesReady);
					FinishGatherDynamicMeshElements(Range);
					if (RangeCount == 1)
					{
						Result->StaticReferences = std::move(Range.StaticReferences);
						continue;
					}
					for (const auto Index : Range.StaticIndices)
						Result->PrimitiveViewRelevanceMap[Index].FirstReference += static_cast<uint32>(Result->StaticReferences.size());
					Result->StaticReferences.insert(Result->StaticReferences.end(), Range.StaticReferences.begin(), Range.StaticReferences.end());
				}
			}
			Result->SceneInfos.clear();
			Result->SceneInfos.reserve(Result->Counts.FrustumVisiblePrimitives);
			for (size_t Word = 0; Word < Result->PrimitiveVisibilityMap.size(); ++Word)
				for (uint64 Bits = Result->PrimitiveVisibilityMap[Word]; Bits; Bits &= Bits - 1)
				{
					const auto* Info = Infos[Word * 64 + std::countr_zero(Bits)];
					check(Info);
					Result->SceneInfos.push_back(Info);
				}
			FinalizeSceneVisibility(Flags, *Result, bool(Result->Occlusion));
			return true;
		}
	};

	struct FVisibilityTaskData::FViewPacket
	{
		FFrustumWork Frustum;
		Tasks::FTask Lights;
		bool bLightsReady = false;
	};

	FVisibilityTaskData::FVisibilityTaskData(Tasks::FTask InPublication, bool bInAllowInstanceRanges)
		: Publication(std::move(InPublication)), bAllowInstanceRanges(bInAllowInstanceRanges) {}
	FVisibilityTaskData::~FVisibilityTaskData() { Finish(); }

	void FVisibilityTaskData::LaunchVisibilityTasks(const FScene& Scene, std::span<FViewInfo> Views, bool bAllowTasks)
	{
		check(!Packets);
		Packets = std::make_unique<FViewPacket[]>(Views.size());
		NumViews = Views.size();
		const bool bSchedule = bAllowTasks && IsTaskSchedulerRunning();
		const bool bParallel = bSchedule && (NumViews > 1 || Scene.GetPrimitiveBounds().size() >= 1024);
		const auto Lights = Scene.GetLightSceneInfos();
		for (size_t Index = 0; Index < NumViews; ++Index)
		{
			auto& Packet = Packets[Index];
			auto& View = Views[Index];
			Packet.Frustum.View = &View;
			Packet.Frustum.Publication = Publication;
			Packet.Frustum.bAllowInstanceRanges = bAllowInstanceRanges;
			Packet.Frustum.StartView(Scene, View.Logical.Requirements.MainViewCulling, View.Logical.Visibility, bParallel);
			auto Compute = [Output = &Packet, Target = &View, Lights] {
				try
				{
					Target->ComputeLightVisibility(Lights);
					Output->bLightsReady = true;
				}
				catch (...) { Output->bLightsReady = false; }
			};
			if (bSchedule && !Lights.empty() && (bParallel || Lights.size() >= 256))
				Packet.Lights = Tasks::Launch("Renderer.LightVisibility", Compute);
			else Compute();
		}
	}

	auto FVisibilityTaskData::FinishLightVisibility() -> bool
	{
		for (size_t Index = 0; Index < NumViews; ++Index)
		{
			auto& Packet = Packets[Index];
			if (!Packet.Lights.IsCompleted()) require(Packet.Lights.Wait());
			if (!Packet.bLightsReady) return false;
		}
		return true;
	}

	auto FVisibilityTaskData::GetFrustumTask(size_t ViewIndex) const -> Tasks::FTask
	{
		check(ViewIndex < NumViews);
		return Packets[ViewIndex].Frustum.Ready;
	}

	auto FVisibilityTaskData::GetRelevanceTask(size_t ViewIndex, size_t RangeIndex) const -> Tasks::FTask
	{
		check(ViewIndex < NumViews && RangeIndex < Packets[ViewIndex].Frustum.RangeCount);
		return Packets[ViewIndex].Frustum.ReferencesReady[RangeIndex];
	}

	auto FVisibilityTaskData::ProcessRenderThreadTasks(size_t ViewIndex) -> bool
	{
		check(ViewIndex < NumViews);
		return Packets[ViewIndex].Frustum.FinalizeRelevance();
	}

	void FVisibilityTaskData::Finish()
	{
		for (size_t Index = 0; Index < NumViews; ++Index)
		{
			auto& Packet = Packets[Index];
			if (!Packet.Lights.IsCompleted()) require(Packet.Lights.Wait());
			Packet.Frustum.Drain();
		}
		Packets.reset();
		NumViews = 0;
	}

	auto ClassifySceneVisibility(std::span<const FPrimitiveBounds> Inputs,
		std::span<const FPrimitiveFlagsCompact> Flags,
		const FSceneView& View, bool bAllowTasks) -> FSceneVisibilityClassification
	{
		FSceneVisibilityClassification Result;
		Result.Primitives.resize(Inputs.size());
		FSceneVisibilityResult Visibility;
		auto Work = std::make_unique<FFrustumWork>();
		Work->Inputs = Inputs;
		Work->Flags = Flags;
		Work->Diagnostics = Result.Primitives;
		Work->Policy = ResolveMainViewCullingPolicy(View);
		Work->Result = &Visibility;
		Work->Launch(bAllowTasks && Inputs.size() >= 1024 && IsTaskSchedulerRunning());
		require(Work->Complete());
		Result.TaskCount = Work->Ready.IsValid() ? Work->RangeCount : 0;
		return Result;
	}

	static auto FinalizeSceneVisibility(std::span<const FPrimitiveFlagsCompact> Flags, FSceneVisibilityResult& Result, bool bOcclusionEnabled) -> void
	{
		auto& Counts = Result.Counts;
		check(Flags.size() == Counts.SubmittedPrimitives);
		Counts.VisiblePrimitives = Result.SceneInfos.size();
		check(Counts.VisiblePrimitives <= Counts.FrustumVisiblePrimitives);
		Counts.OcclusionCulledPrimitives = Counts.FrustumVisiblePrimitives - Counts.VisiblePrimitives;
		Counts.DrawRelevantPrimitives = 0;
		size_t MeshCount = 0;
		for (const auto* Info : Result.SceneInfos)
		{
			const size_t Index = Info->GetIndex();
			check(Index < Flags.size());
			const uint64 Bit = uint64{1} << (Index % 64);
			check((Result.FrustumVisibilityMap[Index / 64] & Bit) && (Result.PrimitiveVisibilityMap[Index / 64] & Bit));
			const auto& Input = Flags[Index];
			auto& Relevance = Result.PrimitiveViewRelevanceMap[Index];
			if (!Result.bHasReceiverPackets)
			{
				Relevance.bRenderInMainPass = Relevance.bDrawRelevance = Input.bRenderInMainPass;
				Relevance.bShadowRelevance = Input.bCastShadow;
				Relevance.bStaticRelevance = Input.bHasStaticMeshes;
				Relevance.bDynamicRelevance = !Input.bHasStaticMeshes;
			}
			if (Relevance.bDrawRelevance && Relevance.bStaticRelevance)
			{
				require(MeshCount < INDEX_NONE_U32);
				Relevance.FirstStaticMesh = static_cast<uint32>(MeshCount);
				MeshCount += Info->GetStaticMeshes()->Meshes.size();
			}
			Counts.DrawRelevantPrimitives += Relevance.bDrawRelevance;
		}
		Result.StaticMeshVisibilityMap.assign((MeshCount + 63) / 64, 0);
		if (!bOcclusionEnabled) Result.PrimitiveDefinitelyUnoccludedMap = Result.PrimitiveVisibilityMap;
		check(Counts.SubmittedPrimitives == Counts.HiddenPrimitives + Counts.FrustumCulledPrimitives
			+ Counts.OcclusionCulledPrimitives + Counts.VisiblePrimitives);
		check(Counts.DrawRelevantPrimitives <= Counts.VisiblePrimitives);
	}

	auto PrepareSceneVisibility(
		const FScene& Scene,
		const FSceneView& View,
		FSceneVisibilityResult& Result,
		bool bCollectPrimitiveRecords) -> void
	{
		auto Work = std::make_unique<FFrustumWork>();
		Result.Occlusion.reset();
		Work->StartView(Scene, ResolveMainViewCullingPolicy(View), Result,
			Scene.GetPrimitiveBounds().size() >= 1024 && IsTaskSchedulerRunning(), bCollectPrimitiveRecords);
		require(Work->FinalizeRelevance());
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
