#include "Profiling/Profiling.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/SceneVisibility.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "Rendering/InstanceSceneDataBuffers.h"
#include "Renderers/SceneTextures.h"
#include "GPUScene.h"
#include "SceneInfo.h"
#include "Scene.h"
#include "RDG/RDG.h"
#include "Tasks/Task.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshPassProcessor.h"

#include "RenderingThread.h"
#include "SceneRenderPreparationConfig.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshPassTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialCompiledLayout.h"

#include "RHI.h"

namespace Durin
{
	using namespace RendererPrivate;

	auto FStaticMeshRenderer::RecordShadow(FRHICommandList& CommandList,
		FMeshDrawCommandPassSet& ResolvedView, const FInstanceCullingDrawParams& PassParameters) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RecordShadow");
		check(CommandList.IsInsideRenderPass());
		FMeshDrawCommandStateCache BindingGroup;
		auto& Observations = ResolvedView.Observations;
		const auto& Pass = std::as_const(ResolvedView).Get(EMeshPipelinePass::ShadowDepth);
		const auto Result = Pass.Draw(CommandList, GetMeshDrawCommandOverrideArgs(PassParameters), &BindingGroup);
		Observations.AttemptedDraws += Result.Attempted;
		Observations.SuccessfulDraws += Result.Successful;
		Observations.RejectedDraws += Result.Rejected;
		Observations.NativeDrawSubmissions = Result.NativeSubmissions;
		Observations.IndirectSubmissions = Result.IndirectSubmissions;
		check(Observations.AttemptedDraws == Observations.SuccessfulDraws + Observations.RejectedDraws);
	}
	namespace RendererPrivate
	{
		struct FStaticMeshCommandBuildContext
		{
			struct FEntry
			{
				FPrimitiveSceneInfo* Owner;
				uint32 MeshIndex;
				EMeshPipelinePass Pass;
				std::optional<uint32> BucketHash;
				FMeshDrawCommand Command;
			};

			std::vector<FPrimitiveSceneInfo*> Primitives;
			std::vector<FEntry> Entries;

			~FStaticMeshCommandBuildContext()
			{
				// On failure only uncommitted entries still own an ID.
				for (const auto& Entry : Entries)
					if (Entry.Command.CachedPipelineId) ReleasePersistentPipelineState(Entry.Command.CachedPipelineId);
			}
		};

		FCachedPassMeshDrawListContextDeferred::FCachedPassMeshDrawListContextDeferred()
			: Context(std::make_unique<FStaticMeshCommandBuildContext>()) {}
		FCachedPassMeshDrawListContextDeferred::~FCachedPassMeshDrawListContextDeferred() = default;

		auto FCachedPassMeshDrawListContextDeferred::Capture(std::span<FPrimitiveSceneInfo* const> Primitives) -> FContexts
		{
			CheckRenderingThread();
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CaptureStaticMeshPrimitives");
			constexpr size_t BatchSize = DURIN_WITH_EDITOR ? 1 : 12;
			FContexts Ranges;
			for (auto* Info : Primitives)
			{
				const auto& List = Info->GetStaticMeshes();
				if (!List || List->Meshes.empty()) continue;
				require(Info->StaticMeshCommandInfos.empty());
				if (Ranges.empty() || Ranges.back().Context->Primitives.size() == BatchSize)
					Ranges.emplace_back();
				Ranges.back().Context->Primitives.push_back(Info);
			}
			return Ranges;
		}

		auto FCachedPassMeshDrawListContextDeferred::Build(const FScene& Scene, const FSceneRenderPreparationConfig& Config) -> void
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.BuildStaticMeshCommandRange");
			struct FCandidate
			{
				FPrimitiveSceneInfo& Owner;
				uint32 MeshIndex;
			};
			// Each primitive belongs to one range. Visibility waits for ordered publication.
			std::vector<FCandidate> Candidates;
			for (auto* Primitive : Context->Primitives)
			{
				auto& Owner = *Primitive;
				const auto& Meshes = Owner.GetStaticMeshes()->Meshes;
				const bool Spline = Owner.GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
				for (uint32 Index = 0; Index < Meshes.size(); ++Index)
				{
					const auto& Mesh = Meshes[Index];
					auto& Relevance = Owner.StaticMeshRelevances[Index];
					if (!ValidateMeshBatchValues(Owner.GetWorldBounds(), Mesh.CustomPrimitiveData, Mesh.CustomInstanceData)) continue;
					const auto* Proxy = Mesh.GetMaterialRenderProxy(Config.FeatureLevel);
					if (!Proxy) continue;
					const FMaterialRenderProxy* Selected = nullptr;
					const auto& Material = Proxy->GetMaterialWithFallback(Config.FeatureLevel, Selected);
					const auto& Properties = Material.GetEffectiveProperties();
					const auto& Element = Mesh.GeometryRecord->GetElements()[Mesh.SegmentIndex];
					Relevance.bRequiresIndividualRows = Mesh.bFetchInstanceCountFromScene
						&& !Element.SupportsSceneInstanceRangeFor(Properties);
					Relevance.bSky = Properties.bIsSky;
					Relevance.bWater = Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater;
					Relevance.bLit = !Properties.bIsSky && Properties.ShadingModel != EMaterialShadingModel::Unlit;
					const auto& Binding = *Mesh.GeometryRecord->GetBinding();
					Relevance.Metadata = FMeshDrawCommandMetadata::Build(Element.Draw, Binding.DeclarationElements,
						Properties.BlendMode, GetMeshInstanceSource(Mesh), Spline);
					Relevance.SectionId = Element.ElementId;
					if (Element.Draw.Topology == EGeometryTopology::TriangleList)
						Relevance.Triangles = Element.Draw.ElementCount / 3;
					if (Relevance.Metadata.BasePass == EMeshBasePass::Translucent && Element.LocalBounds.bIsValid)
						Relevance.LocalSortCenter = Element.LocalBounds.GetCenter();
					if (Relevance.CanCache(Mesh) && Owner.GetMeshWinding(Mesh))
						Candidates.push_back({Owner, Index});
				}
			}
			if (Candidates.empty()) return;
			const auto& Settings = Config.Settings;
			const size_t CommonVariants = size_t(Settings.bForward) + size_t(Settings.bHybrid) + 1;
			Context->Entries.reserve(Candidates.size() * CommonVariants);
			for (size_t PassIndex = 0; PassIndex < MeshPassSlotCount; ++PassIndex)
			{
				const auto Pass = static_cast<EMeshPipelinePass>(PassIndex);
				if (!EnumHasAnyFlags(FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass), EMeshPassFlags::CachedMeshCommands)) continue;
				auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass, this, &Scene);
				if (!Processor->IsEnabled(Config)) continue;
				const bool Shadow = Pass == EMeshPipelinePass::ShadowDepth;
				for (const auto& [Owner, Index] : Candidates)
				{
					const auto& Participation = Owner.GetProxy().GetRenderParticipation();
					const auto& Mesh = Owner.GetStaticMeshes()->Meshes[Index];
					if (Shadow ? !Mesh.CastShadow || !Participation.bCastShadow
						: !Mesh.bUseForMaterial || !Participation.bRenderInMainPass) continue;
					const auto Before = Context->Entries.size();
					Processor->AddMeshBatch(Mesh, 1, &Owner);
					if (Context->Entries.size() == Before) continue;
					// Cacheable meshes emit at most one command for each pass.
					auto& Entry = Context->Entries.back();
					require(Context->Entries.size() == Before + 1 && Entry.Command.bFinalized);
					Entry.Owner = &Owner;
					Entry.MeshIndex = Index;
					Entry.Pass = Pass;
					Entry.BucketHash = Entry.Command.GetStateBucketHash(Mesh.Binding->DeclarationElements);
					Owner.StaticMeshRelevances[Index].CommandInfosMask |= MeshPassMask(Pass);
				}
			}
		}

		auto FCachedPassMeshDrawListContextDeferred::AddCommand(FMeshDrawCommand& Initializer,
			const FGraphicsMinimalPipelineStateInitializer& State) -> FMeshDrawCommand&
		{
			auto Pipeline = AcquirePersistentPipelineState(State);
			auto& Entry = Context->Entries.emplace_back(nullptr, INDEX_NONE_U32, EMeshPipelinePass::Num,
				std::nullopt, std::move(Initializer));
			Entry.Command.CachedPipelineId = Pipeline.Detach();
			return Entry.Command;
		}

		void FCachedPassMeshDrawListContextDeferred::FinalizeCommand(FMeshDrawCommand& Command, uint64)
		{
			require(!Command.bFinalized && Command.CachedPipelineId && !Command.CachedPipelineId.IsLocal());
			Command.bCached = true;
			Command.bFinalized = true;
		}

		void FCachedPassMeshDrawListContextDeferred::DeferredFinalizeMeshDrawCommands()
		{
			for (auto* Owner : Context->Primitives)
			{
				size_t Count = 0;
				for (auto& Mesh : Owner->StaticMeshRelevances)
				{
					Mesh.CommandInfosBase = static_cast<uint32>(Count);
					Count += std::popcount(Mesh.CommandInfosMask);
					require(Count <= INT32_MAX);
				}
				Owner->StaticMeshCommandInfos.resize(Count);
			}
			for (auto& Entry : Context->Entries)
			{
				auto& Owner = *Entry.Owner;
				auto& Scene = *Owner.GetScene();
				const auto Index = Owner.GetStaticMeshRelevance(Entry.MeshIndex).GetStaticMeshCommandInfoIndex(Entry.Pass);
				require(Index != INDEX_NONE);
				auto& Info = Owner.StaticMeshCommandInfos[Index];
				require(!Info);

				const auto Slot = static_cast<size_t>(Entry.Pass);
				if (Entry.BucketHash)
					Info.StateBucketId = Scene.CachedMeshDrawCommandStateBuckets[Slot].Acquire(std::move(Entry.Command), *Entry.BucketHash);
				else
					Info.CommandIndex = Scene.CachedDrawLists[Slot].Commands.Emplace(std::move(Entry.Command));

				Info.MeshPass = Entry.Pass;
				Entry.Command.CachedPipelineId = {};
			}
			Context->Entries.clear();
		}
	}

	auto FScene::CacheMeshDrawCommands(FRDGBuilder& Graph,
		std::span<FPrimitiveSceneInfo* const> Dirty, const FSceneRenderPreparationConfig& Config,
		std::span<const Tasks::FTask> Prerequisites) -> Tasks::FTask
	{
		CheckRenderingThread();
		WaitForCacheMeshDrawCommandsTask();
		if (Dirty.empty()) return {};
		using FDeferred = FCachedPassMeshDrawListContextDeferred;
		auto Ranges = FDeferred::Capture(Dirty);
		if (Ranges.empty()) return {};
		CacheMeshDrawCommandsTask = Graph.AddSetupTask([this, Config, Ranges = std::move(Ranges)]() mutable {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CacheStaticMeshDrawCommands");
			Tasks::ParallelFor("Renderer.BuildStaticMeshCommands", Ranges.size(),
				[this, &Config, &Ranges](uint64 Index) { Ranges[Index].Build(*this, Config); });
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PublishStaticMeshCommands");
				for (auto& Range : Ranges) Range.DeferredFinalizeMeshDrawCommands();
				Ranges.clear();
			}
		}, Prerequisites);
		return CacheMeshDrawCommandsTask;
	}

	namespace RendererPrivate
	{
		struct FDynamicMeshCommandBuildContext
		{
			std::deque<FMeshBatch> Uncached;
			struct FPrimitive
			{
				size_t End;
				bool bSpline;
				bool bMissing;
				bool bHasCachedCommands;
			};
			struct FSource
			{
				const FMeshBatch& Mesh;
				uint64 Mask;
				FMeshDrawInstance Instance;
				size_t Triangles;
				EMeshPipelinePass Type;
				bool Submitted = false;
			};
			// Each setup task compacts its own list to the sources that emitted commands.
			std::array<std::vector<size_t>, MeshPassSlotCount> PassSources;
			std::vector<FPrimitive> Primitives;
			std::vector<FSource> Sources;
		};
	}

	void FMeshDrawCommandPassSet::FMeshPassDeleter::operator()(FDynamicMeshCommandBuildContext* Work) const
	{
		delete Work;
	}

	// Resolve GPUScene once per submission. Each draw batch has its own absolute element mask.
	static auto GetDrawBatches(FDynamicMeshBatch& Mesh, FMeshDrawCommandPassSet& Output) -> std::span<const FDynamicMeshBatch>
	{
		constexpr size_t Capacity = std::numeric_limits<uint64>::digits;
		const auto Total = Mesh.GetNumElements();
		if (Total <= Capacity) return {&Mesh, 1};

		// Commands borrow index buffers through recording, beyond pass setup.
		auto Slices = std::make_shared<FDynamicMeshElements>();
		Slices->Batches.reserve((Total + Capacity - 1) / Capacity);
		auto Elements = std::exchange(Mesh.Elements, {});
		for (size_t Start = 0; Start < Total; Start += Capacity)
		{
			auto& Batch = Slices->Batches.emplace_back(Mesh);
			const auto Count = std::min(Capacity, Total - Start);
			if (Mesh.GeometryRecord)
			{
				Batch.SegmentIndex = (Mesh.SegmentIndex == INDEX_NONE_U32 ? 0 : Mesh.SegmentIndex) + uint32(Start);
				Batch.SegmentCount = uint32(Count);
			}
			else
			{
				Batch.Elements.assign(std::make_move_iterator(Elements.begin() + Start),
					std::make_move_iterator(Elements.begin() + Start + Count));
			}
		}
		return Output.DynamicMeshes.emplace_back(std::move(Slices))->Batches;
	}

	auto FStaticMeshRenderer::BuildMeshPasses(FScene& Scene,
		const FSceneView& View, FSceneVisibilityResult& Selection, FGPUSceneDynamicContext& Dynamic,
		FMeshDrawCommandPassSet& Output, ERenderPreparationMode Mode, std::optional<std::array<float, 3>> Bias) -> bool
	{
		using P = EMeshPipelinePass;
		const bool Receiver = Mode == ERenderPreparationMode::Full;
		const bool Shadow = Mode == ERenderPreparationMode::ShadowDepth;
		const bool Deferred = Receiver && View.Settings.Mode.UsesDeferredSceneColor();
		const auto NumDynamic = Selection.NumDynamicPrimitives;
		if (!Selection.AppendStaticCommands(Scene, Dynamic, Output, Bias)) return false;
		auto& Stats = Output.Observations;
		if (!Receiver && !Shadow && Stats.ResourcePreparationRejectedDraws) return false;

		if (Selection.BuildRequests.empty())
		{
			DispatchPassSetup(Output);
			return true;
		}
		const auto Level = View.GetFeatureLevel();
		const bool Wireframe = Receiver && View.Settings.Mode.RasterMode == ERasterMode::Wireframe;
		Output.DynamicCommands.reset(new FDynamicMeshCommandBuildContext);
		auto& Work = *Output.DynamicCommands;
		std::array<uint32, MeshPassSlotCount> NumElements{};
		std::array<uint64, MeshPassSlotCount> NumInstances{};
		Work.Primitives.reserve(Selection.BuildRequests.size());
		for (const auto& Request : std::exchange(Selection.BuildRequests, {}))
		{
			const auto* Info = Request.Info;
			auto* Item = Request.Relevance;
			const bool Spline = Info->GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
			++(Spline ? Stats.VisibleSplineCandidates : Stats.VisibleLocalCandidates);
			if (Spline) Stats.AcceptedSplineDynamicUpdates += Info->GetSplineMeshProxy().GetAcceptedDynamicUpdateCount();
			Stats.ProjectedSizeFallbacks += Item->ViewFact.Projected.Status != EProjectedScreenSizeStatus::Valid;
			bool Missing = Item->Dynamic && Item->Dynamic->bResourceFailure;
			auto Submit = [&](const FMeshBatch& Mesh, const FMatrix& LocalToWorld, const FGPUScenePrimitiveData& Data,
				uint64 RequestedPasses = UINT64_MAX) {
				const auto& Binding = Mesh.Binding;
				if (!Data.HasInstanceId() || !Binding || !Binding->Declaration || Binding->Streams.empty()
					|| !Mesh.Winding)
				{
					Missing = true;
					return;
				}
				const auto Participation = Info->GetProxy().GetRenderParticipation();
				if (Shadow ? !Participation.bCastShadow : !Participation.bRenderInMainPass) return;
				const auto* Proxy = Mesh.GetMaterialRenderProxy(Level);
				if (!Proxy) { Missing = true; return; }
				const FMaterialRenderProxy* Selected = nullptr;
				const auto& Material = Proxy->GetMaterialWithFallback(Level, Selected);
				const auto& Props = Material.GetEffectiveProperties();
				if (Mode == ERenderPreparationMode::SkyCapture && !Props.bIsSky) return;
				for (uint32 Index = 0; Index < Mesh.GetNumElements(); ++Index)
				{
					const auto Element = Mesh.GetElement(Index);
					const auto Metadata = FMeshDrawCommandMetadata::Build(Element.Draw, Binding->DeclarationElements,
						Props.BlendMode, GetMeshInstanceSource(Mesh), Spline);
					const auto Bucket = Metadata.BasePass;
					const bool Translucent = Bucket == EMeshBasePass::Translucent;
					const auto Type = SelectMeshPassForView(Mode, Deferred, Props.bIsSky, Bucket,
						Props.ShadingModel == EMaterialShadingModel::SingleLayerWater);
					const bool Main = (RequestedPasses & MeshPassMask(Type)) != 0;
					const bool WaterDepth = Type == P::SingleLayerWater && (RequestedPasses & MeshPassMask(P::SingleLayerWaterDepth));
					if (!Main && !WaterDepth) continue;
					FMeshDrawInstance Instance{.SceneData = Data, .Metadata = Metadata,
						.PrimitiveId = Info->GetId().Value};
					if (!Shadow && Translucent && !Instance.SetTranslucentSortDepth(View, Mesh.WorldBounds.GetCenter(),
						LocalToWorld, Element.LocalBounds.bIsValid ? std::optional{Element.LocalBounds.GetCenter()} : std::nullopt))
						continue;
					// Translucent elements need individual sort centers.
					uint64 Mask = uint64(1) << Index;
					uint32 Count = 1;
					size_t Triangles = Element.Draw.Topology == EGeometryTopology::TriangleList ? Element.Draw.ElementCount / 3 : 0;
					while (!Translucent && Mesh.GeometryRecord && Index + Count < Mesh.GetNumElements())
					{
						const auto Next = Mesh.GetElement(Index + Count);
						if (Next.Draw.Topology != Element.Draw.Topology
							|| Next.Draw.InstanceCount != Element.Draw.InstanceCount || Next.Draw.bIndexed != Element.Draw.bIndexed) break;
						if (Next.Draw.Topology == EGeometryTopology::TriangleList) Triangles += Next.Draw.ElementCount / 3;
						Mask |= uint64(1) << (Index + Count);
						++Count;
					}
					if (Receiver && !Props.bIsSky && Props.ShadingModel != EMaterialShadingModel::Unlit)
						Output.LitMeshPassMask |= MeshPassMask(Type);
					const auto Queue = [&](P Pass) {
						const auto Slot = static_cast<size_t>(Pass);
						NumElements[Slot] += Count;
						NumInstances[Slot] += uint64(Count) * std::max({1u, Element.Draw.InstanceCount, Data.GetInstanceCountOverride()});
						Work.PassSources[Slot].push_back(Work.Sources.size());
					};
					if (Main) Queue(Type);
					if (WaterDepth) Queue(P::SingleLayerWaterDepth);
					Work.Sources.push_back({Mesh, Mask,
						Instance, Triangles * std::max(1u, Data.GetInstanceCountOverride()), Type});
					Index += Count - 1;
				}
			};
			if (Item->Dynamic)
			{
				for (auto& Mesh : Item->Dynamic->Batches)
				{
					FGPUScenePrimitiveData Data;
					if (Mesh.PrimitiveIdMode == EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData)
					{
						Data = Output.GPUSceneView.WriteDynamicPrimitive(Mesh);
						if (!Data.HasInstanceId()) return false;
					}
					else
					{
						const auto Persistent = Output.GPUSceneView.GetPersistentInstance(*Info, Mesh);
						if (!Persistent)
						{
							if (Persistent.error() == EInstanceSelectionError::Empty) continue;
							return false;
						}
						Data = *Persistent;
					}
					for (const auto& Batch : GetDrawBatches(Mesh, Output))
						Submit(Batch, Batch.LocalToWorld, Data);
				}
				Output.DynamicMeshes.push_back(std::move(Item->Dynamic));
			}
			if (!Item->UncachedMeshes.empty())
			{
				const auto& List = Info->GetStaticMeshes();
				if (auto* Counts = GetMeshWorkCounts()) Counts->UncachedStaticMeshes += Item->UncachedMeshes.size();
				for (const auto& [Index, Passes, Expand] : Item->UncachedMeshes)
				{
					auto Batch = List->Meshes.at(Index).CaptureMeshBatch(*Info);
					Batch.RequestedLOD = Item->ViewFact.LOD->Requested;
					if (Expand)
					{
						const auto* Rows = Info->GetProxy().GetInstanceSceneDataBuffers();
						if (!Rows) return false;
						Batch.bFetchInstanceCountFromScene = false;
						for (size_t I = 0; I < Rows->GetInstances().size(); ++I)
						{
							const auto& Row = Rows->GetInstances()[I];
							const auto& World = Rows->GetWorldByIndex(I);
							Batch.InstanceSceneDataId = Row.Id;
							Batch.BatchId = Row.Id.Id;
							Batch.Winding = World.Winding;
							Batch.WorldBounds = World.Bounds;
							const auto Data = Output.GPUSceneView.GetPersistentInstance(*Info, Batch);
							if (Data) Submit(Work.Uncached.emplace_back(Batch), World.LocalToWorld, *Data, Passes);
							else if (Data.error() != EInstanceSelectionError::Empty) return false;
						}
						continue;
					}
					const auto Data = Output.GPUSceneView.GetPersistentInstance(*Info, Batch);
					if (Data) Submit(Work.Uncached.emplace_back(std::move(Batch)), Info->GetProxy().GetLocalToWorld(), *Data, Passes);
					else if (Data.error() != EInstanceSelectionError::Empty) return false;
				}
			}
			Work.Primitives.push_back({Work.Sources.size(), Spline, Missing, Item->bHasCachedCommands});
		}
		if (Output.GPUSceneView.NumDynamicInstances != NumDynamic) return false;

		for (size_t Slot = 0; Slot < MeshPassSlotCount; ++Slot)
		{
			if (Work.PassSources[Slot].empty())
			{
				if (Output.Entries[Slot]) Output.Entries[Slot]->DispatchPassSetup();
				continue;
			}
			auto& Pass = Output.Get(static_cast<P>(Slot));
			Pass.ReservePassInputs(NumElements[Slot]);
			auto Generate = [&Pass, &Work, &Scene, Slot, Bias, Wireframe] {
				DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GenerateDynamicMeshDrawCommands");
				auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass.GetPass(), nullptr, &Scene, Wireframe);
				auto& Sources = Work.PassSources[Slot];
				size_t Written = 0;
				for (const auto Index : Sources)
				{
					const auto& Source = Work.Sources[Index];
					FDynamicPassMeshDrawListContext List(Pass, Source.Instance, Bias);
					Processor->SetDrawListContext(&List);
					const auto Before = List.NumCommands();
					Processor->AddMeshBatch(Source.Mesh, Source.Mask);
					Processor->SetDrawListContext(nullptr);
					if (List.NumCommands() != Before) Sources[Written++] = Index;
				}
				Sources.resize(Written);
				if (auto* Counts = GetMeshWorkCounts()) Counts->DynamicBuilds += Written;
			};
			Pass.DispatchPassSetup(NumElements[Slot], std::move(Generate), NumInstances[Slot]);
		}
		if (Receiver || Shadow) return true;
		Output.ReduceDynamicMeshStats();
		return !Stats.Withheld;
	}

	void FMeshDrawCommandPassSet::ReduceDynamicMeshStats()
	{
		using P = EMeshPipelinePass;
		auto Work = std::move(DynamicCommands);
		if (!Work) return;
		// A pass without recorded draws may still own a generation task.
		for (const auto& Pass : Entries)
			if (Pass) Pass->WaitForSetupTask();
		auto& Stats = Observations;
		for (const auto& Sources : Work->PassSources)
		{
			Stats.DynamicBuilds += Sources.size();
			for (const auto Index : Sources) Work->Sources[Index].Submitted = true;
		}
		size_t Current = 0;
		for (const auto& [End, Spline, Failed, HasCachedCommands] : Work->Primitives)
		{
			const auto Before = Stats.SelectedSections;
			bool Missing = Failed;
			const FMeshBatch* Accepted = nullptr;
			while (Current < End)
			{
				const auto& Source = Work->Sources[Current++];
				if (!Source.Submitted) continue;
				const auto& Mesh = Source.Mesh;
				const auto Count = static_cast<uint32>(std::popcount(Source.Mask));
				Stats.ResourcePreparationAttemptedDraws += Count;
				Stats.PersistentCommandMisses += Count;
				if (Accepted != &Mesh)
				{
					Accepted = &Mesh;
					Stats.ResourceFallbacks += Mesh.SelectedLOD != Mesh.RequestedLOD;
				}
				const auto Triangles = Source.Triangles;
				Stats.ResourcePreparationSuccessfulDraws += Count;
				Stats.SelectedSections += Count;
				const auto Bucket = Source.Instance.Metadata.BasePass;
				const auto Type = Source.Type;
				if (Type != P::GBuffer) (Spline ? Stats.GBufferSplineSkippedDraws : Stats.GBufferLocalSkippedDraws) += Count;
				Stats.SelectedTriangles += Triangles;
				if (Spline) { Stats.PreparedSplineSections += Count; Stats.PreparedSplineTriangles += Triangles; }
				switch (Bucket)
				{
				case EMeshBasePass::Opaque: Stats.OpaqueSections += Count; Stats.OpaqueTriangles += Triangles; break;
				case EMeshBasePass::Masked: Stats.MaskedSections += Count; Stats.MaskedTriangles += Triangles; break;
				case EMeshBasePass::Translucent: Stats.TranslucentSections += Count; Stats.TranslucentTriangles += Triangles; break;
				}
			}
			if (Missing) ++Stats.Withheld;
			if (HasCachedCommands || Stats.SelectedSections != Before) ++(Spline ? Stats.PreparedSplinePrimitives : Stats.PreparedLocalPrimitives);
			else { ++Stats.RejectedPrimitives; Stats.RejectedSplinePrimitives += Spline; }
		}
	}

	auto FStaticMeshRenderer::ExecutePass_RenderThread(FRHICommandListImmediate& CommandList,
		FMeshDrawCommandPassSet& ResolvedView, EMeshPipelinePass PassType, EMeshBasePass Bucket, const FSceneView& View, const FInstanceCullingDrawParams* PassParameters) -> void
	{
		check(IsInRenderingThread()); check(CommandList.IsInsideRenderPass());
		const auto& Pass = std::as_const(ResolvedView).Get(PassType);
		const auto Range = Pass.GetBasePassRange(Bucket);
		if (!Range.NumCommands) return;
		FParallelCommandListSet ParallelCommandLists(View, CommandList);
		if (PassType == EMeshPipelinePass::HybridSky)
		{
			// Only fill pixels at clear depth, regardless of the authored mesh's distance.
			const float FarDepth = SceneDepthFar;
			ParallelCommandLists.MinDepth = ParallelCommandLists.MaxDepth = FarDepth;
			CommandList.SetViewport(float(View.ViewRect.X), float(View.ViewRect.Y), FarDepth,
				float(View.ViewRect.X + View.ViewRect.Width), float(View.ViewRect.Y + View.ViewRect.Height), FarDepth);
		}
		const auto Result = Pass.DispatchDraw(Bucket == EMeshBasePass::Translucent ? nullptr : &ParallelCommandLists,
			CommandList, Range.FirstCommand, Range.NumCommands, PassParameters ? GetMeshDrawCommandOverrideArgs(*PassParameters) : FMeshDrawCommandOverrideArgs{});
		ResolvedView.Observations.AttemptedDraws += Result.Attempted;
		ResolvedView.Observations.SuccessfulDraws += Result.Successful;
		ResolvedView.Observations.RejectedDraws += Result.Rejected;
		ResolvedView.Observations.NativeDrawSubmissions += Result.NativeSubmissions;
		ResolvedView.Observations.IndirectSubmissions += Result.IndirectSubmissions;
	}

	auto FStaticMeshRenderer::FinalizeExecution_RenderThread(
		FMeshDrawCommandPassSet& ResolvedView
	) -> void
	{
		check(IsInRenderingThread());
		const auto& Observations = ResolvedView.Observations;
		check(Observations.AttemptedDraws == Observations.SuccessfulDraws + Observations.RejectedDraws);
	}
} // namespace Durin
