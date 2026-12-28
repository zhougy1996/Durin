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
#include "Renderers/InstanceCullingContext.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/MeshPassTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialCompiledLayout.h"

#include "RHI.h"

namespace Durin
{
	using namespace RendererPrivate;

	static auto GetMeshBasePass(EMaterialBlendMode Blend) -> EMeshBasePass
	{
		if (Blend == EMaterialBlendMode::Translucent) return EMeshBasePass::Translucent;
		return Blend == EMaterialBlendMode::Masked ? EMeshBasePass::Masked : EMeshBasePass::Opaque;
	}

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
						&& !Element.SupportsSceneInstanceRangeFor(Mesh.Binding->GetInput(), Properties);
					Relevance.bSky = Properties.bIsSky;
					Relevance.bWater = Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater;
					Relevance.bLit = !Properties.bIsSky && Properties.ShadingModel != EMaterialShadingModel::Unlit;
					Relevance.BasePass = GetMeshBasePass(Properties.BlendMode);
					Relevance.SectionId = Element.ElementId;
					if (Mesh.GetTopology() == EGeometryTopology::TriangleList)
						Relevance.Triangles = Element.Draw.ElementCount / 3;
					if (Relevance.BasePass == EMeshBasePass::Translucent && Element.LocalBounds.bIsValid)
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
					if (Entry.Command.HasSingleInstance())
						Entry.BucketHash = Entry.Command.GetDynamicInstancingHash();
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
			std::vector<FDynamicPassMeshDrawListContext::FSource> Sources;
		};
	}

	void FMeshDrawCommandPassSet::FMeshPassDeleter::operator()(FDynamicMeshCommandBuildContext* Work) const
	{
		delete Work;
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
		const auto Queue = [&](FDynamicPassMeshDrawListContext::FSource Source, size_t Triangles, bool Lit) {
			const auto PassMask = Source.PassMask;
			const bool Spline = Source.bSpline;
			const auto Count = static_cast<uint32>(std::popcount(Source.ElementMask));
			const auto Instances = Source.SceneData.GetInstanceCountOverride();
			for (auto Bits = PassMask; Bits; Bits &= Bits - 1)
			{
				const auto Slot = std::countr_zero(Bits);
				++Stats.DynamicBuilds;
				NumElements[Slot] += Count;
			}
			if (Receiver && Lit) Output.LitMeshPassMask |= PassMask;
			// Water depth and shading consume the same selection.
			Triangles *= std::max(1u, Instances);
			Stats.SelectedSections += Count;
			Stats.SelectedTriangles += Triangles;
			if (!Shadow && !(PassMask & MeshPassMask(P::GBuffer)))
				(Spline ? Stats.GBufferSplineSkippedDraws : Stats.GBufferLocalSkippedDraws) += Count;
			if (Spline) { Stats.PreparedSplineSections += Count; Stats.PreparedSplineTriangles += Triangles; }
			switch (Source.BasePass)
			{
			case EMeshBasePass::Opaque: Stats.OpaqueSections += Count; Stats.OpaqueTriangles += Triangles; break;
			case EMeshBasePass::Masked: Stats.MaskedSections += Count; Stats.MaskedTriangles += Triangles; break;
			case EMeshBasePass::Translucent: Stats.TranslucentSections += Count; Stats.TranslucentTriangles += Triangles; break;
			}
			Work.Sources.push_back(std::move(Source));
		};

		for (const auto& Request : std::exchange(Selection.BuildRequests, {}))
		{
			const auto* Info = Request.Info;
			auto* Item = Request.Relevance;
			const bool Spline = Info->GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
			const auto& Participation = Info->GetProxy().GetRenderParticipation();
			const bool Participates = Shadow ? Participation.bCastShadow : Participation.bRenderInMainPass;
			if (Item->Dynamic)
			{
				for (const auto& Mesh : Item->Dynamic->GetBatches())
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
					if (!Participates || !Mesh.Winding) continue;
					const auto* Proxy = Mesh.GetMaterialRenderProxy(Level);
					if (!Proxy) continue;
					const FMaterialRenderProxy* Selected = nullptr;
					const auto& Props = Proxy->GetMaterialWithFallback(Level, Selected).GetEffectiveProperties();
					const auto Bucket = GetMeshBasePass(Props.BlendMode);
					const auto PassMask = SelectMeshPassMaskForView(Mode, Deferred, Props.bIsSky, Bucket,
						Props.ShadingModel == EMaterialShadingModel::SingleLayerWater);
					if (!PassMask) continue;
					const bool Translucent = Bucket == EMeshBasePass::Translucent;
					const bool TriangleList = Mesh.GetTopology() == EGeometryTopology::TriangleList;
					const bool Lit = !Props.bIsSky && Props.ShadingModel != EMaterialShadingModel::Unlit;
					const auto FirstSource = Work.Sources.size();
					for (uint32 Index = 0; Index < Mesh.GetNumElements();)
					{
						const auto& Element = Mesh.GetElement(Index);
						uint64 Mask = uint64{1} << Index++;
						const double Depth = !Shadow && Translucent ? GetMeshSortDepth(View, Mesh.WorldBounds.GetCenter(),
							Mesh.LocalToWorld, Element.LocalBounds.bIsValid ? std::optional{Element.LocalBounds.GetCenter()} : std::nullopt) : 0;
						if (!std::isfinite(Depth)) continue;
						size_t NumTriangles = TriangleList ? Element.Draw.ElementCount / 3 : 0;
						// Translucent elements need individual sort centers.
						while (!Translucent && Index < Mesh.GetNumElements())
						{
							const auto& Next = Mesh.GetElement(Index);
							if (TriangleList) NumTriangles += Next.Draw.ElementCount / 3;
							Mask |= uint64{1} << Index++;
						}
						Queue({.Mesh = Mesh, .ElementMask = Mask, .PassMask = PassMask, .SceneData = Data,
							.BasePass = Bucket, .bSpline = Spline, .SortDepth = Depth, .PrimitiveId = Info->GetId().Value},
							NumTriangles, Lit);
					}
					if (Work.Sources.size() != FirstSource) Stats.ResourceFallbacks += Mesh.SelectedLOD != Mesh.RequestedLOD;
				}
				Output.DynamicCollectors.push_back(std::move(Item->Dynamic));
			}
			if (Participates && !Item->UncachedMeshes.empty())
			{
				const auto& List = Info->GetStaticMeshes();
				if (auto* Counts = GetMeshWorkCounts()) Counts->UncachedStaticMeshes += Item->UncachedMeshes.size();
				for (const auto& [Index, Passes, Expand] : Item->UncachedMeshes)
				{
					auto Batch = List->Meshes.at(Index).CaptureMeshBatch(*Info);
					Batch.RequestedLOD = Item->ViewFact.LOD->Requested;
					const auto& Facts = Info->GetStaticMeshRelevance(Index);
					const auto Submit = [&](const FMatrix& LocalToWorld) {
						const auto Data = Output.GPUSceneView.GetPersistentInstance(*Info, Batch);
						if (!Data) return Data.error() == EInstanceSelectionError::Empty;
						if (!Batch.Winding) return true;
						const double Depth = !Shadow && Facts.BasePass == EMeshBasePass::Translucent
							? GetMeshSortDepth(View, Batch.WorldBounds.GetCenter(), LocalToWorld, Facts.LocalSortCenter) : 0;
						if (!std::isfinite(Depth)) return true;
						Stats.ResourceFallbacks += Batch.SelectedLOD != Batch.RequestedLOD;
						const auto& Mesh = Expand ? Work.Uncached.emplace_back(Batch) : Work.Uncached.emplace_back(std::move(Batch));
						Queue({.Mesh = Mesh, .ElementMask = 1, .PassMask = Passes, .SceneData = *Data,
							.BasePass = Facts.BasePass, .bSpline = Spline, .SortDepth = Depth, .PrimitiveId = Info->GetId().Value},
							Facts.Triangles, Facts.bLit);
						return true;
					};
					if (!Expand)
					{
						if (!Submit(Info->GetProxy().GetLocalToWorld())) return false;
						continue;
					}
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
						if (!Submit(World.LocalToWorld)) return false;
					}
				}
			}
		}
		if (Output.GPUSceneView.NumDynamicInstances != NumDynamic) return false;
		if (auto* Counts = GetMeshWorkCounts()) Counts->DynamicBuilds += Stats.DynamicBuilds;

		for (size_t Slot = 0; Slot < MeshPassSlotCount; ++Slot)
		{
			if (!NumElements[Slot])
			{
				if (Output.Entries[Slot]) Output.Entries[Slot]->DispatchPassSetup();
				continue;
			}
			auto& Pass = Output.Get(static_cast<P>(Slot));
			Pass.ReservePassInputs(NumElements[Slot]);
			auto Generate = [&Pass, &Work = std::as_const(Work), &Scene, Bias, Wireframe] {
				DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GenerateDynamicMeshDrawCommands");
				auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass.GetPass(), nullptr, &Scene, Wireframe);
				const auto PassBit = MeshPassMask(Pass.GetPass());
				for (const auto& Source : Work.Sources)
				{
					if (!(Source.PassMask & PassBit)) continue;
					FDynamicPassMeshDrawListContext List(Pass, Source, Bias);
					Processor->SetDrawListContext(&List);
					Processor->AddMeshBatch(Source.Mesh, Source.ElementMask);
					Processor->SetDrawListContext(nullptr);
				}
			};
			Pass.DispatchPassSetup(NumElements[Slot], std::move(Generate));
		}
		return true;
	}

	auto FStaticMeshRenderer::ExecutePass_RenderThread(FRHICommandListImmediate& CommandList,
		FMeshDrawCommandPassSet& ResolvedView, EMeshPipelinePass PassType, EMeshBasePass Bucket, const FSceneView& View, const FInstanceCullingDrawParams* PassParameters) -> bool
	{
		check(IsInRenderingThread()); check(CommandList.IsInsideRenderPass());
		const auto& Pass = std::as_const(ResolvedView).Get(PassType);
		const auto Range = Pass.GetBasePassRange(Bucket);
		if (!Range.NumCommands) return true;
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
		return Result.bComplete;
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
