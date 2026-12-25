#include "Rendering/StaticMeshBatchPublication.h"
#include "RenderingThread.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshSelectionDiagnostics.h"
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
		const bool bLit = Settings.Mode.RenderMode == ERenderMode::Lit;
		const auto& Frustum = Logical.MainViewCulling.Frustum;
		VisibleLightInfos.resize(Lights.size());
		for (const auto* Light : Lights)
		{
			const bool bDirectional = Light->GetKind() == ELightSceneProxyKind::Directional;
			auto& Visibility = VisibleLightInfos[Light->GetSceneIndex()];
			Visibility.bVisible = (Light->GetProxy().GetViewLightingChannelMask() & ViewLightingChannelMask)
				&& (bDirectional || (bLit &&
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

	// The scene and view storage stay fixed through Finish. Only the reduction
	// reads other ranges' counts. No worker calls back into the render thread.
	// Relevance workers write disjoint pass lists. Only the render owner touches pass storage.
	struct FDrawCommandRelevancePacket
	{
		struct FDraw
		{
			const RendererPrivate::FMeshDrawCommand* Command;
			RendererPrivate::FMeshDrawInstance Instance;
			int32 StateBucketId;
			FGPUScenePrimitiveHandle Owner;
			uint32 MeshIndex;
		};
		std::array<std::vector<FDraw>, RendererPrivate::MeshPassSlotCount> Commands;
		std::weak_ptr<FGPUScene> GPUScene;
		uint64 Serial = 0;
		std::array<size_t, 3> Sections{}, Triangles{};
		struct FGeometryCounts
		{
			size_t Candidates = 0, Accepted = 0, SkippedGBuffer = 0;
		};
		FGeometryCounts Local, Spline;
		size_t SplineSections = 0, SplineTriangles = 0, SplineUpdates = 0;
		size_t Fallbacks = 0, ProjectionFallbacks = 0;
		size_t Hits = 0, Misses = 0;
		uint64 LitMeshPassMask = 0;
		uint32 Withheld = 0;
	};

	auto FSceneVisibilityResult::AppendStaticCommands(FScene& Scene, FGPUSceneDynamicContext& Submission, FMeshDrawCommandPassSet& View,
		std::optional<std::array<float, 3>> Bias) -> bool
	{
		using namespace RendererPrivate;
		if (&Submission.GetGPUScene() != Scene.GPUScene.get()
			|| (PersistentRevision && PersistentRevision != Scene.GPUScene->GetPersistentRevision())) return false;
		if (!CommandPackets.empty()) Scene.WaitForCacheMeshDrawCommandsTask();
		for (const auto& [Info, Item, Owner] : BuildRequests)
		{
			if (!Info || Owner.Resolve() != Info || Info->GetScene() != &Scene) return false;
			if (!Item->UncachedMeshes.empty() && (!Info->GetStaticMeshes()
				|| Item->PublicationRevision != Info->GetStaticMeshCommandRevision())) return false;
		}
		std::array<size_t, MeshPassSlotCount> Counts{};
		for (const auto& Range : CommandPackets)
		{
			if (Range->Hits && (Range->GPUScene.lock() != Scene.GPUScene
				|| Range->Serial != Scene.GetCachedMeshDrawCommandRemovalSerial())) return false;
			for (size_t Slot = 0; Slot < Counts.size(); ++Slot)
			{
				for (const auto& Draw : Range->Commands[Slot])
					if (!Scene.GPUScene->ResolvePrimitive(Draw.Owner)) return false;
				Counts[Slot] += Range->Commands[Slot].size();
			}
		}
		if (!View.GPUSceneView.Bind(Submission, PersistentRevision, NumDynamicPrimitives)) return false;
		NumDynamicPrimitives = 0;
		for (size_t Slot = 0; Slot < Counts.size(); ++Slot)
		{
			if (!Counts[Slot]) continue;
			View.Get(static_cast<EMeshPipelinePass>(Slot)).ReservePassInputs(Counts[Slot]);
			if (auto* Work = GetMeshWorkCounts()) Work->StaticHits += Counts[Slot];
		}

		auto& Stats = View.Observations;
		for (auto& Range : CommandPackets)
		{
			const auto& P = *Range;
			Stats.VisibleLocalCandidates += P.Local.Candidates;
			Stats.VisibleSplineCandidates += P.Spline.Candidates;
			Stats.RejectedSplinePrimitives += P.Spline.Candidates - P.Spline.Accepted;
			Stats.RejectedPrimitives += P.Local.Candidates - P.Local.Accepted + P.Spline.Candidates - P.Spline.Accepted;
			Stats.ProjectedSizeFallbacks += P.ProjectionFallbacks;
			Stats.ResourceFallbacks += P.Fallbacks;
			Stats.SelectedSections += P.Sections[0] + P.Sections[1] + P.Sections[2];
			Stats.OpaqueSections += P.Sections[0];
			Stats.MaskedSections += P.Sections[1];
			Stats.TranslucentSections += P.Sections[2];
			Stats.OpaqueTriangles += P.Triangles[0];
			Stats.MaskedTriangles += P.Triangles[1];
			Stats.TranslucentTriangles += P.Triangles[2];
			View.LitMeshPassMask |= P.LitMeshPassMask;
			Stats.PreparedLocalPrimitives += P.Local.Accepted;
			Stats.PreparedSplinePrimitives += P.Spline.Accepted;
			Stats.PreparedSplineSections += P.SplineSections;
			Stats.PreparedSplineTriangles += P.SplineTriangles;
			Stats.AcceptedSplineDynamicUpdates += P.SplineUpdates;
			Stats.SelectedTriangles += Range->Triangles[0] + Range->Triangles[1] + Range->Triangles[2];
			Stats.Withheld += Range->Withheld;
			Stats.ResourcePreparationAttemptedDraws += Range->Hits + Range->Misses;
			Stats.ResourcePreparationSuccessfulDraws += Range->Hits;
			Stats.ResourcePreparationRejectedDraws += Range->Misses;
			Stats.PersistentCommandHits += Range->Hits;
			Stats.PersistentCommandMisses += Range->Misses;
			Stats.GBufferLocalSkippedDraws += P.Local.SkippedGBuffer;
			Stats.GBufferSplineSkippedDraws += P.Spline.SkippedGBuffer;
			for (size_t Slot = 0; Slot < Range->Commands.size(); ++Slot)
			{
				auto& Selected = Range->Commands[Slot];
				if (Selected.empty()) continue;
				const auto Type = static_cast<EMeshPipelinePass>(Slot);
				auto& Pass = View.Get(Type);
				for (auto& Draw : Selected)
				{
					const auto& Info = *Scene.GPUScene->ResolvePrimitive(Draw.Owner);
					const auto& Mesh = Info.GetStaticMeshes()->Meshes.at(Draw.MeshIndex);
					auto Data = View.GPUSceneView.GetPersistentInstance(Info, Mesh);
					if (!Data) return false;
					Draw.Instance.SceneData = std::move(*Data);
					Pass.AddCachedMeshDrawCommand(*Draw.Command, Bias, Pass.AddInstance(std::move(Draw.Instance)), Draw.StateBucketId);
				}
			}
		}
		CommandPackets.clear();
		return true;
	}

	// View queries may run concurrently. Only immutable providers opt in to worker collection.
	static void PrepareMeshWork(const FPrimitiveSceneInfo& Info, const FSceneView& View,
		FPrimitiveViewWork& Item, EMeshCollectionPurpose Purpose, bool AllowRanges, size_t& NumDynamic)
	{
		Item.bAllowInstanceRanges = AllowRanges;
		const bool Force = View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0;
		if (Item.Flags.bStaticRelevance && Info.GetStaticMeshes())
			Item.ViewFact.SelectLOD(Info.GetStaticMeshes()->LODs, Force);
		if (!Item.Flags.bDynamicRelevance) return;
		if (const auto* Provider = dynamic_cast<const FParallelMeshBatchProvider*>(&Info.GetProxy()))
		{
			if (!Item.ViewFact.LOD)
				if (const auto LODs = Provider->GetParallelLODs(); !LODs.empty()) Item.ViewFact.SelectLOD(LODs, Force);
			NumDynamic += GatherDynamicMeshElements(Info, View, Item, Purpose);
		}
	}

	static size_t FinishMeshCollection(const FPrimitiveSceneInfo& Info, const FSceneView& View,
		FPrimitiveViewWork& Item, EMeshCollectionPurpose Purpose)
	{
		if (!Item.Flags.bDynamicRelevance || Item.Dynamic) return 0;
		check(IsInRenderingThread());
		if (!Item.ViewFact.LOD)
			if (const auto LODs = Info.GetProxy().CaptureLODSelection_RenderThread())
				Item.ViewFact.SelectLOD(*LODs, View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0);
		return GatherDynamicMeshElements(Info, View, Item, Purpose);
	}

	static void SelectStaticCommands(FDrawCommandRelevancePacket& Packet, const FPrimitiveSceneInfo& Info,
		const FSceneView& View, FPrimitiveViewWork& Output, ERenderPreparationMode Mode, uint16 CachedPasses)
	{
		using namespace RendererPrivate;
		const bool Shadow = Mode == ERenderPreparationMode::ShadowDepth;
		const bool Capture = Mode == ERenderPreparationMode::SkyCapture;
		const auto& List = *Info.GetStaticMeshes();
		const auto LOD = *Output.ViewFact.LOD;
		const bool Deferred = View.Settings.Mode.UsesDeferredSceneColor();
		const auto& Scene = *Info.GetScene();
		const bool Spline = Info.GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
		auto& Counts = Spline ? Packet.Spline : Packet.Local;
		const auto Before = Packet.Hits;
		const auto MissesBefore = Packet.Misses;
		using P = EMeshPipelinePass;
		bool Found = false;
		for (const auto& Section : List.Sections)
		{
			if (Section.LOD != LOD.Selected) continue;
			Found = true;
			for (uint32 Index = Section.First; Index < Section.First + Section.Count; ++Index)
			{
				const auto& Mesh = List.Meshes[Index];
				if (Shadow ? !Mesh.CastShadow : !Mesh.bUseForMaterial) continue;
				const auto& Facts = Info.GetStaticMeshRelevance(Index);
				const bool Expand = Facts.bRequiresIndividualRows || (Mesh.bFetchInstanceCountFromScene && !Output.bAllowInstanceRanges);
				// Both signs describe one logical section. Ordered fallback visits authored rows once.
				if (Expand && Mesh.Winding < 0) continue;
				const auto Count = Expand ? Info.GetInstanceRangeCount(1) + Info.GetInstanceRangeCount(-1)
					: Mesh.bFetchInstanceCountFromScene ? Info.GetInstanceRangeCount(Mesh.Winding) : 1u;
				if (!Count) continue;
				if (Capture && !Facts.bSky) continue;
				const auto Pass = SelectMeshPassForView(Mode, Deferred, Facts.bSky, Facts.Metadata.BasePass, Facts.bWater);
				const auto Destinations = MeshPassMask(Pass) |
					(Pass == P::SingleLayerWater ? MeshPassMask(P::SingleLayerWaterDepth) : 0);
				const bool RasterOverride = Mode == ERenderPreparationMode::Full && View.Settings.Mode.RasterMode != ERasterMode::Solid;
				const auto Cached = !Expand && !RasterOverride && Facts.CanCache(Mesh) ? Destinations & CachedPasses : 0;
				if (const auto Build = Destinations & ~Cached)
				{
					Output.PublicationRevision = Info.GetStaticMeshCommandRevision();
					Output.UncachedMeshes.push_back({Index, Build, Expand});
				}
				if (!Cached) continue;

				// Publication owns pending slots. Never rebuild a missing cached variant in the view.
				if (!Info.NumInstanceSceneDataEntries || (!Mesh.bFetchInstanceCountFromScene && Info.bHasInactiveInstances))
				{
					++Packet.Misses;
					continue;
				}
				FMeshDrawInstance Instance{.Metadata = Facts.Metadata,
					.PrimitiveId = Info.GetId().Value, .SectionId = Facts.SectionId};
				if (!Shadow && Facts.Metadata.BasePass == EMeshBasePass::Translucent
					&& !Instance.SetTranslucentSortDepth(View, Info.GetWorldBounds().GetCenter(),
						Info.GetProxy().GetLocalToWorld(), Facts.LocalSortCenter)) continue;
				const auto AddCommandsForMesh = [&](P Type) {
					if (!(Cached & MeshPassMask(Type))) return false;
					const auto Selected = Scene.SelectStaticCommand(Info, List, Index, Type);
					if (!Selected.Command)
					{
						if (!Shadow || Facts.Metadata.BasePass != EMeshBasePass::Translucent) ++Packet.Misses;
						return false;
					}
					if (!Packet.Hits)
					{
						Packet.GPUScene = Scene.GPUScene;
						Packet.Serial = Scene.GetCachedMeshDrawCommandRemovalSerial();
					}
					Packet.Commands[static_cast<size_t>(Type)].push_back({Selected.Command, Instance, Selected.Source.StateBucketId, Info.GPUSceneHandle, Index});
					return true;
				};
				bool Selected = AddCommandsForMesh(Pass);
				if (Pass == P::SingleLayerWater) Selected |= AddCommandsForMesh(P::SingleLayerWaterDepth);
				if (!Selected) continue;
				++Packet.Hits;
				// A partial water bypass accounts for the logical section in the frame build.
				if (Cached != Destinations) continue;
				Counts.SkippedGBuffer += !Shadow && Pass != P::GBuffer;
				if (Facts.bLit) Packet.LitMeshPassMask |= MeshPassMask(Pass);
				const auto Bucket = static_cast<size_t>(Facts.Metadata.BasePass);
				++Packet.Sections[Bucket];
				const auto Triangles = size_t(Facts.Triangles) * Count;
				Packet.Triangles[Bucket] += Triangles;
				if (Spline) { ++Packet.SplineSections; Packet.SplineTriangles += Triangles; }
			}
		}
		if (!Found || Packet.Misses != MissesBefore) ++Packet.Withheld;
		Output.bHasCachedCommands = Packet.Hits != Before;
		if (!Output.Flags.bDynamicRelevance && Output.UncachedMeshes.empty())
		{
			if (Spline) Packet.SplineUpdates += Info.GetSplineMeshProxy().GetAcceptedDynamicUpdateCount();
			++Counts.Candidates;
			Counts.Accepted += Output.bHasCachedCommands;
			Packet.Fallbacks += LOD.Selected != LOD.Requested;
			Packet.ProjectionFallbacks += Output.ViewFact.Projected.Status != EProjectedScreenSizeStatus::Valid;
		}
	}

	static bool SelectMeshWork(std::shared_ptr<FDrawCommandRelevancePacket>& Packet,
		const FPrimitiveSceneInfo& Info, const FSceneView& View, FPrimitiveViewWork& Item,
		ERenderPreparationMode Mode, uint16 CachedPasses)
	{
		if (Item.Flags.bStaticRelevance && Info.GetStaticMeshes())
		{
			if (!Packet) Packet = std::make_shared<FDrawCommandRelevancePacket>();
			SelectStaticCommands(*Packet, Info, View, Item, Mode, CachedPasses);
		}
		return Item.Flags.bDynamicRelevance || !Item.UncachedMeshes.empty();
	}

	struct FFrustumWork
	{
		struct FRange
		{
			FSceneViewVisibilityStatistics Counts;
			std::vector<FMeshBuildRequest> BuildRequests;
			size_t NumDynamicPrimitives = 0;
			std::shared_ptr<FDrawCommandRelevancePacket> Packet;
			std::vector<uint32> PendingRelevance;
			bool bHasThreadBound = false;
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
		std::array<Tasks::FTask, MaxRanges> CommandsReady;
		bool bAllowInstanceRanges = false;
		bool bSucceeded = false;

		ERenderPreparationMode Mode = ERenderPreparationMode::Full;
		uint16 CachedPasses = 0;

		void GatherViewFacts(FRange& Range, uint32 Index,
			const std::optional<FBoxScreenSizeProjection>& Projection, bool bPublished)
		{
			const auto& Input = Flags[Index];
			auto& Output = Result->PrimitiveViewRelevanceMap[Index];
			Output = {};
			++Range.Counts.VisiblePrimitives;
			if (!View)
			{
				Output.Flags.bRenderInMainPass = Output.Flags.bDrawRelevance = Input.bRenderInMainPass;
				Output.Flags.bShadowRelevance = Input.bCastShadow;
				Range.Counts.DrawRelevantPrimitives += Input.bRenderInMainPass;
				return;
			}
			const auto& Info = *Infos[Index];
			Output.Flags = Info.GetProxy().GetViewRelevance(*View);
			if (!Output.Flags.bDrawRelevance || !Output.Flags.bRenderInMainPass) return;
			++Range.Counts.DrawRelevantPrimitives;
			Output.ViewFact.Projected = Projection->Project(Info.GetWorldBounds());
			PrepareMeshWork(Info, *View, Output, EMeshCollectionPurpose::Receiver, bAllowInstanceRanges, Range.NumDynamicPrimitives);
			Range.bHasThreadBound |= Output.Flags.bDynamicRelevance && !Output.Dynamic;

			// Once a static command needs publication, defer the rest of the range in packed order.
			if (!bPublished && (Output.Flags.bStaticRelevance || !Range.PendingRelevance.empty()))
				Range.PendingRelevance.push_back(Index);
			else ComputeRelevance(Range, Index);
		}

		void ComputeRelevance(FRange& Range, uint32 Primitive)
		{
			auto& Item = Result->PrimitiveViewRelevanceMap[Primitive];
			const auto* Info = Infos[Primitive];
			if (SelectMeshWork(Range.Packet, *Info, *View, Item, Mode, CachedPasses))
				Range.BuildRequests.push_back({Info, &Item, Info->GetSceneInfoRef()});
		}

		void ComputeRangeRelevance(size_t Index)
		{
			auto& Range = Ranges[Index];
			if (!Range.bComplete) return;
			for (const auto Primitive : Range.PendingRelevance) ComputeRelevance(Range, Primitive);
			Range.PendingRelevance.clear();
		}

		void ClassifyRange(size_t Index)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ClassifyVisibility");
			using EClass = EPrimitiveVisibilityClassification;
			const size_t First = Index * WordsPerRange;
			const size_t End = std::min(First + WordsPerRange, Result->FrustumVisibilityMap.size());
			auto& Range = Ranges[Index];
			Range = {};
			auto& Local = Range.Counts;
			const bool bPublished = Publication.IsCompleted();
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
						if (Occluded & Bit) ++Local.OcclusionCulledPrimitives;
						else if (!Infos.empty()) GatherViewFacts(Range, static_cast<uint32>(Primitive), Projection, bPublished);
					}
				}
				Result->FrustumVisibilityMap[Word] = Mask;
				Result->PrimitiveVisibilityMap[Word] = Mask & ~Occluded;
				Result->PrimitiveDefinitelyUnoccludedMap[Word] = Result->Occlusion ? Definite : Mask;
			}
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
				if (!Result->PendingTests) std::ranges::fill(Result->PrimitiveDefinitelyUnoccludedMap, 0);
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
			Result->SceneInfos.clear();
			Result->BuildRequests.clear();
			Result->NumDynamicPrimitives = 0;
			Result->CommandPackets.clear();
			if (View) CachedPasses = RendererPrivate::FPassProcessorManager::GetCachedPassMask(EShadingPath::Deferred);
			Result->PrimitiveViewRelevanceMap.assign(Infos.size(), {});
			WordsPerRange = bParallel ? std::max(size_t{8}, (Words + Ranges.size() - 1) / Ranges.size()) : std::max(size_t{1}, Words);
			RangeCount = (Words + WordsPerRange - 1) / WordsPerRange;
			if (!bParallel || !RangeCount)
			{
				if (RangeCount)
				{
					ClassifyRange(0);
					if (View && !Publication.IsCompleted())
						CommandsReady[0] = Tasks::Launch("Renderer.ComputeRelevance", [this] { ComputeRangeRelevance(0); },
							Tasks::Prerequisites(Publication));
					else if (View) ComputeRangeRelevance(0);
				}
				RelevanceReady = CommandsReady[0];
				bLaunched = true;
				Reduce();
				return;
			}

			const bool bResolveInRange = View && Publication.IsCompleted();
			for (size_t Index = 0; Index < RangeCount; ++Index)
			{
				TasksByRange[Index] = Tasks::Launch("Renderer.FrustumCull", [this, Index] {
					try { ClassifyRange(Index); }
					catch (...) { /* Leave this range incomplete for the owner to retry. */ }
				});
				if (bResolveInRange) CommandsReady[Index] = TasksByRange[Index];
				else if (View)
					CommandsReady[Index] = Tasks::Launch("Renderer.ComputeRelevance",
						[this, Index] { ComputeRangeRelevance(Index); }, Tasks::Prerequisites(TasksByRange[Index], Publication));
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
				Join.AddPrerequisites(std::span(CommandsReady).first(RangeCount));
				Join.Trigger();
				RelevanceReady = Join;
			}
			else RelevanceReady = Ready;
			bLaunched = true;
		}

		void InitView(const FScene& Scene, const FMainViewCullingPolicy& Culling,
			FSceneVisibilityResult& Output, bool bCollectRecords = false)
		{
			Output.PersistentRevision = Scene.GPUScene->GetPersistentRevision();
			Inputs = Scene.GetPrimitiveBounds();
			Flags = Scene.GetPrimitiveFlagsCompact();
			Infos = Scene.GetPrimitiveSceneInfos();
			check(Inputs.size() == Infos.size());
			Policy = Culling;
			Result = &Output;
			Output.PrimitiveRecords.resize(bCollectRecords ? Infos.size() : 0);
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
					const auto& Tail = CommandsReady[Index].IsValid() ? CommandsReady[Index] : TasksByRange[Index];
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
						ClassifyRange(Index);
				Reduce();
			}
			catch (...) { return false; }
			return bSucceeded;
		}

		void RestoreOccluded(size_t Index)
		{
			auto& Range = Ranges[Index];
			const auto Previous = Range.BuildRequests.size();
			const std::optional<FBoxScreenSizeProjection> Projection(std::in_place, *View);
			const size_t First = Index * WordsPerRange;
			const size_t End = std::min(First + WordsPerRange, Result->FrustumVisibilityMap.size());
			for (size_t Word = First; Word < End; ++Word)
			{
				const auto Mask = Result->FrustumVisibilityMap[Word];
				const auto Visible = std::exchange(Result->PrimitiveVisibilityMap[Word], Mask);
				for (uint64 Bits = Mask & ~Visible; Bits; Bits &= Bits - 1)
					GatherViewFacts(Range, static_cast<uint32>(Word * 64 + std::countr_zero(Bits)), Projection, true);
			}
			if (Previous && Previous != Range.BuildRequests.size())
				std::ranges::sort(Range.BuildRequests, {}, [](const auto& Request) { return Request.Info->GetIndex(); });
		}

		void FinishGatherDynamicMeshElements(FRange& Range)
		{
			for (const auto& Request : Range.BuildRequests)
			{
				Range.NumDynamicPrimitives += FinishMeshCollection(*Request.Info, *View, *Request.Relevance,
					EMeshCollectionPurpose::Receiver);
			}
		}

		auto FinalizeRelevance() -> bool
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareVisibility");
			if (!Complete()) return false;
			auto& Counts = Result->Counts;
			auto& Requests = Result->BuildRequests;
			size_t NumRequests = 0;
			FRange* LastWithRequests = nullptr;
			for (size_t Index = 0; Index < RangeCount; ++Index)
			{
				auto& Range = Ranges[Index];
				if (!Range.PendingRelevance.empty()) return false;
				if (Range.Counts.OcclusionCulledPrimitives && !Result->PendingTests) RestoreOccluded(Index);
				if (Range.bHasThreadBound) FinishGatherDynamicMeshElements(Range);
				Counts.VisiblePrimitives += Range.Counts.VisiblePrimitives;
				Counts.DrawRelevantPrimitives += Range.Counts.DrawRelevantPrimitives;
				if (!Range.BuildRequests.empty()) LastWithRequests = &Range;
				NumRequests += Range.BuildRequests.size();
				Result->NumDynamicPrimitives += Range.NumDynamicPrimitives;
				if (Range.Packet && (Range.Packet->Local.Candidates || Range.Packet->Spline.Candidates || Range.Packet->Hits || Range.Packet->Misses))
					Result->CommandPackets.push_back(std::move(Range.Packet));
			}
			if (LastWithRequests && LastWithRequests->BuildRequests.size() == NumRequests)
				Requests = std::move(LastWithRequests->BuildRequests);
			else if (NumRequests)
			{
				Requests.reserve(NumRequests);
				for (auto& Range : std::span(Ranges).first(RangeCount))
					Requests.append_range(std::exchange(Range.BuildRequests, {}));
			}
			check(Counts.VisiblePrimitives <= Counts.FrustumVisiblePrimitives);
			Counts.OcclusionCulledPrimitives = Counts.FrustumVisiblePrimitives - Counts.VisiblePrimitives;
			check(Counts.SubmittedPrimitives == Counts.HiddenPrimitives + Counts.FrustumCulledPrimitives
				+ Counts.OcclusionCulledPrimitives + Counts.VisiblePrimitives);
			return true;
		}
	};

	struct FVisibilityTaskData::FViewPacket
	{
		FFrustumWork Frustum;
		Tasks::FTask Lights;
		bool bLightsReady = false;
	};

	FVisibilityTaskData::FVisibilityTaskData(Tasks::FTask InPublication)
		: Publication(std::move(InPublication)) {}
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
		for (size_t Index = 0; Index < NumViews; ++Index)
		{
			auto& Packet = Packets[Index];
			auto& View = Views[Index];
			Packet.Frustum.View = &View;
			Packet.Frustum.Publication = Publication;
			Packet.Frustum.bAllowInstanceRanges = View.Logical.bAllowInstanceRanges;
			Packet.Frustum.InitView(Scene, View.Logical.MainViewCulling, View.Logical.Visibility);
			if (bParallel) Packet.Frustum.Launch(true);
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
		return Packets[ViewIndex].Frustum.CommandsReady[RangeIndex];
	}

	auto FVisibilityTaskData::ProcessRenderThreadTasks(size_t ViewIndex) -> bool
	{
		check(ViewIndex < NumViews);
		// Leave inline receiver work until light selection has launched the shadow gather.
		auto& Frustum = Packets[ViewIndex].Frustum;
		if (!Frustum.bLaunched) Frustum.Launch(false);
		return Frustum.FinalizeRelevance();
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

	auto GatherAuxiliaryView(const FScene& Scene, const FSceneView& View, ERenderPreparationMode Mode,
		Tasks::FTask Publication)
		-> FSceneVisibilityResult
	{
		check(Mode == ERenderPreparationMode::SkyCapture || Mode == ERenderPreparationMode::HitProxy);
		FSceneVisibilityResult Result;
		auto Work = std::make_unique<FFrustumWork>();
		Work->View = &View;
		Work->Mode = Mode;
		Work->Publication = std::move(Publication);
		Work->bAllowInstanceRanges = true;
		Work->InitView(Scene, ResolveMainViewCullingPolicy(View), Result);
		Work->Launch(Scene.GetPrimitiveBounds().size() >= 1024 && IsTaskSchedulerRunning());
		require(Work->FinalizeRelevance());
		return Result;
	}

	auto PrepareSceneVisibility(
		const FScene& Scene,
		const FSceneView& View,
		FSceneVisibilityResult& Result,
		bool bCollectPrimitiveRecords) -> void
	{
		auto Work = std::make_unique<FFrustumWork>();
		Result.Occlusion.reset();
		Work->InitView(Scene, ResolveMainViewCullingPolicy(View), Result, bCollectPrimitiveRecords);
		Work->Launch(Scene.GetPrimitiveBounds().size() >= 1024 && IsTaskSchedulerRunning());
		require(Work->FinalizeRelevance());
		Result.SceneInfos.reserve(Result.Counts.VisiblePrimitives);
		for (size_t Word = 0; Word < Result.PrimitiveVisibilityMap.size(); ++Word)
			for (uint64 Bits = Result.PrimitiveVisibilityMap[Word]; Bits; Bits &= Bits - 1)
				Result.SceneInfos.push_back(Work->Infos[Word * 64 + std::countr_zero(Bits)]);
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

namespace Durin
{
	auto GatherDynamicMeshElements(const FPrimitiveSceneInfo& Info, const FSceneView& View,
		FPrimitiveViewWork& Relevance, EMeshCollectionPurpose Purpose) -> size_t
	{
		FMeshBatchCollector Collector(Purpose);
		FMeshCollectionContext Context;
		const auto& ProjectedSize = Relevance.ViewFact.Projected;
		Context.PreparedLOD = Relevance.ViewFact.LOD;
		Context.PrimitiveId = Info.GetId();
		Context.CustomPrimitiveData = Info.GetProxy().GetCustomPrimitiveData();
		Context.CustomInstanceData = Info.GetProxy().GetDefaultInstanceCustomData();
		Context.LocalToWorld = Info.GetProxy().GetLocalToWorld();
		Context.Winding = Info.GetProxy().GetWinding();
		Context.WorldBounds = Info.GetWorldBounds();
		Context.NormalizedScreenSize = ProjectedSize.NormalizedScreenSize;
		switch (ProjectedSize.Status)
		{
		case EProjectedScreenSizeStatus::Valid: Context.ProjectionStatus = EMeshCollectionProjectionStatus::Valid; break;
		case EProjectedScreenSizeStatus::NearPlaneOrCameraCrossing: Context.ProjectionStatus = EMeshCollectionProjectionStatus::NearPlaneOrCameraCrossing; break;
		case EProjectedScreenSizeStatus::InvalidBounds: Context.ProjectionStatus = EMeshCollectionProjectionStatus::InvalidBounds; break;
		case EProjectedScreenSizeStatus::InvalidView: Context.ProjectionStatus = EMeshCollectionProjectionStatus::InvalidView; break;
		}
		Context.bForceLOD0 = View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0;
		Context.Purpose = Purpose;
		Context.bAllowInstanceRanges = Relevance.bAllowInstanceRanges;
		Context.InstanceGroups = Info.InstanceGroups;
		Context.bFetchInstanceCountFromScene = Info.DenseInstanceWinding != 0;
		Info.GetProxy().CollectMeshBatches(Context, Collector);
		Relevance.Dynamic = std::make_shared<FDynamicMeshElements>();
		Relevance.Dynamic->bResourceFailure = Collector.GetOutcomeCount(EGeometrySubmissionOutcome::ResourceFailure) != 0;
		const auto Count = Collector.GetNumDynamicPrimitives();
		Relevance.Dynamic->Batches = std::move(Collector).TakeBatches();
		return Count;
	}

	void FShadowCasterPacket::AddPrimitive(const FPrimitiveSceneInfo& Info, const FSceneView& View,
		FProjectedScreenSizeResult Projected, uint16 CachedPasses, bool bAllowInstanceRanges)
	{
		FPrimitiveViewWork Item;
		Item.Flags = Info.GetProxy().GetViewRelevance(View);
		if (!Item.Flags.bShadowRelevance) return;
		if (!Members && Info.GetScene())
		{
			GPUScene = Info.GetScene()->GPUScene;
			PersistentRevision = Info.GetScene()->GPUScene->GetPersistentRevision();
		}
		++Members;
		Item.ViewFact.Projected = Projected;
		PrepareMeshWork(Info, View, Item, EMeshCollectionPurpose::Shadow, bAllowInstanceRanges, NumDynamicPrimitives);
		if (SelectMeshWork(Commands, Info, View, Item, ERenderPreparationMode::ShadowDepth, CachedPasses))
			Builds.emplace_back(&Info, std::move(Item));
	}

	bool FShadowCasterPacket::AppendToSelection(const FSceneView& View, FSceneVisibilityResult& Selection)
	{
		check(IsInRenderingThread());
		if (!Members) return true;
		const auto Scene = GPUScene.lock();
		if (!Scene || Scene->GetPersistentRevision() != PersistentRevision
			|| (Selection.PersistentRevision && Selection.PersistentRevision != PersistentRevision)) return false;
		Selection.PersistentRevision = PersistentRevision;
		Selection.NumDynamicPrimitives += NumDynamicPrimitives;
		if (Commands) Selection.CommandPackets.push_back(std::move(Commands));
		for (auto& [Info, Item] : Builds)
		{
			Selection.NumDynamicPrimitives += FinishMeshCollection(*Info, View, Item, EMeshCollectionPurpose::Shadow);
			Selection.BuildRequests.push_back({Info, &Item, Info->GetSceneInfoRef()});
		}
		return true;
	}

}
