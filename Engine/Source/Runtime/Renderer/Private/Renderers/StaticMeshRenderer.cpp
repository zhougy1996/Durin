#include "Profiling/Profiling.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/SceneTextures.h"
#include "GPUScene.h"
#include "SceneInfo.h"
#include "Scene.h"
#include "RDG/RDG.h"
#include "Tasks/Task.h"
#include "RenderPipelineCreation.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/MeshPassProcessor.h"

#include "RenderingThread.h"
#include "Renderers/GBufferMeshPass.h"
#include "SceneRenderPreparationConfig.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Materials/MaterialShaderMap.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialCompiledLayout.h"

#include <typeinfo>
#include "RHI.h"
#include "RHICapabilities.h"

namespace Durin
{
	using namespace RendererPrivate;
	namespace
	{

		auto CanSelectStaticCommand(const FPreparedStaticMeshPrimitive& Primitive, const FPreparedStaticMeshDraw& Draw) -> bool
		{
			const auto* Binding = Primitive.CollectedBinding.get();
			return Binding && Primitive.StaticMeshes && Primitive.VertexDomain == EVertexDeformationDomain::Local
				&& Primitive.GeometryRecord && Primitive.GeometryRecord == Draw.Command->GeometryOwner
				&& Primitive.CollectedBinding == Primitive.GeometryRecord->GetBinding()
				&& Binding->Declaration && !Binding->Streams.empty() && typeid(*Binding) == typeid(FStaticMeshBatchBinding);
		}

		auto ReduceGBufferMeshDrawCommandStats(const FMeshDrawCommandPassStats& Statistics,
			FStaticMeshRenderObservations& Observations, std::span<const uint8> Families) -> void
		{
			for (const auto& Draw : Statistics.DrawData)
			{
				require(Draw.SourceDrawIndex < Families.size());
				const bool bSpline = Families[Draw.SourceDrawIndex] != 0;
				(bSpline ? Observations.GBufferSplineAttemptedDraws : Observations.GBufferLocalAttemptedDraws) += Draw.NumSourceDraws;
				if (Draw.bSucceeded) (bSpline ? Observations.GBufferSplineSuccessfulDraws : Observations.GBufferLocalSuccessfulDraws) += Draw.NumSourceDraws;
				else (bSpline ? Observations.GBufferSplineRejectedDraws : Observations.GBufferLocalRejectedDraws) += Draw.NumSourceDraws;
				if (!bSpline && !Draw.bIndirect) Observations.GBufferLocalDirectSubmissions += Draw.NativeSubmissions;
			}
		}

		auto FinalizeExecution(
			FResolvedStaticMeshView& ResolvedView,
			size_t ExpectedDraws,
			bool bExpectAllDraws = true
		) -> void
		{
			const auto& Observations = ResolvedView.Observations;
			check(
				Observations.AttemptedDraws
				== Observations.SuccessfulDraws + Observations.RejectedDraws
			);
			check(!bExpectAllDraws || Observations.AttemptedDraws == ExpectedDraws);
		}
	}

	auto FStaticMeshRenderer::RecordShadow(FRHICommandList& CommandList,
		FResolvedStaticMeshView& ResolvedView, const FInstanceCullingDrawParams& PassParameters) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RecordShadow");
		check(CommandList.IsInsideRenderPass());
		FMeshDrawCommandStateCache BindingGroup;
		auto& Observations = ResolvedView.Observations;
		const auto& Pass = std::as_const(ResolvedView).GetMeshDrawCommandPass(EMeshPipelinePass::ShadowDepth);
		const auto Result = Pass.Draw(CommandList, GetMeshDrawCommandOverrideArgs(PassParameters), &BindingGroup);
		Observations.AttemptedDraws += Result.Attempted;
		Observations.SuccessfulDraws += Result.Successful;
		Observations.RejectedDraws += Result.Rejected;
		Observations.NativeDrawSubmissions = Result.NativeSubmissions;
		check(Observations.AttemptedDraws == Observations.SuccessfulDraws + Observations.RejectedDraws);
	}
	namespace RendererPrivate
	{
		struct FStaticMeshCommandBuildContext
		{
			using FUniforms = FResolvedStaticMeshView::FMaterialUniform;
			struct FInputs
			{
				FSceneRenderPreparationConfig Config;
				FRenderResourceGeneration Generation;
				bool bSupportsModelData = false;
				TRefCountPtr<const FMaterialRenderProxy> DefaultProxy;
				std::shared_ptr<const FMaterial> Default;
				std::unordered_map<const FUniformExpressionCache*, FUniforms> Uniforms;
			};
			struct FPrimitive
			{
				FPrimitiveSceneInfoRef Owner;
				FPrimitiveComponentId Id;
				uint64 Revision;
				std::shared_ptr<const FStaticMeshBatchList> List;
				FPrimitiveSceneTransform Transform;
				FPrimitiveRenderParticipation Participation;
				FRHIUniformBufferRange Uniform;
				std::vector<FMeshBatch> Meshes;
				std::vector<FStaticMeshBatchRelevance> Relevances;
				FPrimitiveSceneInfo* Destination = nullptr;

				auto GetLiveOwner() const -> FPrimitiveSceneInfo*
				{
					// Scene mutation joins this task before changing persistent slots.
					const auto GPU = Owner.GPUScene.lock();
					auto* Info = GPU ? GPU->FindPrimitiveByHandle(Owner.Handle) : nullptr;
					return Info && Info->GetId() == Id && Info->GetStaticMeshes() == List
						&& Info->GetStaticMeshCommandRevision() == Revision ? Info : nullptr;
				}
			};
			struct FEntry
			{
				const FPrimitive* Primitive;
				FCachedMeshDrawCommandStorage::FKey Key;
				const FUniforms* Uniforms;
				FMeshDrawCommand Command;
			};

			std::shared_ptr<const FInputs> Inputs;
			std::vector<FPrimitive> Primitives;
			FPrimitive* Current = nullptr;
			std::vector<FEntry> Entries;
			bool bBuilt = false;

		};

		FCachedPassMeshDrawListContextDeferred::FCachedPassMeshDrawListContextDeferred()
			: Context(std::make_unique<FStaticMeshCommandBuildContext>()) {}
		FCachedPassMeshDrawListContextDeferred::~FCachedPassMeshDrawListContextDeferred() = default;

		auto FCachedPassMeshDrawListContextDeferred::Capture(FScene& Scene, std::span<FPrimitiveSceneInfo* const> Primitives,
			const FSceneRenderPreparationConfig& Config, FRenderResourceGeneration Generation) -> FContexts
		{
			CheckRenderingThread();
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CaptureStaticMeshPrimitives");
			auto Inputs = std::make_shared<FStaticMeshCommandBuildContext::FInputs>();
			Inputs->Config = Config;
			Inputs->Generation = Generation;
			const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
			Inputs->bSupportsModelData = Caps && Caps->MaxColorAttachments >= 5;
			const auto CaptureMaterial = [&](const FMaterial& Material, const FMaterialRenderProxy& Proxy) {
				const auto& Cache = Proxy.GetUniformExpressionCache();
				const auto& Map = Material.GetRenderingThreadShaderMap();
				if (Inputs->Uniforms.contains(&Cache) || !Cache.IsUpToDate(Map.get())) return;
				FResolvedStaticMeshView::FMaterialUniform Uniforms;
				Uniforms.Uniform = Cache.GetRetainedUniformRange();
				if (!FSurfaceMaterialResources::ResolveCollectionUniforms_RenderThread(&Scene, *Map, Uniforms.CollectionUniforms)) return;
				Inputs->Uniforms.emplace(&Cache, std::move(Uniforms));
			};
			if (auto* Default = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Config.FeatureLevel))
			{
				const FMaterialRenderProxy* Proxy = nullptr;
				const auto& Material = Default->GetMaterialWithFallback(Config.FeatureLevel, Proxy);
				Inputs->DefaultProxy = Proxy;
				Inputs->Default = Material.shared_from_this();
				CaptureMaterial(Material, *Proxy);
			}
			constexpr size_t BatchSize = DURIN_WITH_EDITOR ? 1 : 12;
			FStaticMeshBatchCaptureContext Materials;
			FContexts Ranges;
			for (auto* Info : Primitives)
			{
				const auto& List = Info->GetStaticMeshes();
				if (!List || List->Meshes.empty()) continue;
				if (Ranges.empty() || Ranges.back().Context->Primitives.size() == BatchSize)
					Ranges.emplace_back().Context->Inputs = Inputs;
				const auto& Proxy = Info->GetProxy();
				auto& Source = Ranges.back().Context->Primitives.emplace_back(Info->GetSceneInfoRef(), Info->GetId(),
					Info->GetStaticMeshCommandRevision(), List, Proxy.GetPrimitiveSceneTransform(),
					Proxy.GetRenderParticipation(), Info->GetPrimitiveUniformBuffer());
				Source.Meshes.reserve(List->Meshes.size());
				for (const auto& Mesh : List->Meshes)
				{
					const auto& Frozen = Source.Meshes.emplace_back(Mesh.CaptureMeshBatch(*Info, Materials));
					if (Frozen.StaticInputs->Material) CaptureMaterial(*Frozen.StaticInputs->Material, *Frozen.StaticInputs->MaterialRenderProxy);
				}
			}
			return Ranges;
		}

		auto FCachedPassMeshDrawListContextDeferred::Build() -> size_t
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.BuildStaticMeshCommandRange");
			require(Context->Inputs && !Context->bBuilt);
			for (auto& Primitive : Context->Primitives) Primitive.Relevances.resize(Primitive.Meshes.size());
			for (const auto Pass : FPassProcessorManager::GetRegisteredPasses(EShadingPath::Deferred))
			{
				if (!EnumHasAnyFlags(FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass), EMeshPassFlags::CachedMeshCommands)) continue;
				auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass, this);
				if (!Processor->IsEnabled(Context->Inputs->Config)) continue;
				for (auto& Primitive : Context->Primitives)
				{
					Context->Current = &Primitive;
					require(Primitive.Meshes.size() <= INT32_MAX);
					for (int32 Index = 0; Index < static_cast<int32>(Primitive.Meshes.size()); ++Index)
						Processor->AddMeshBatch(*Context, Primitive.Meshes[Index], ~uint64(0), Index);
				}
			}
			Context->Current = nullptr;
			Context->bBuilt = true;
			return Context->Entries.size();
		}

		void FCachedPassMeshDrawListContextDeferred::FinalizeCommand(const FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command)
		{
			require(Context->Current && !Command.bFinalized && Command.bCached && Command.CachedPipelineId);
			Command.bFinalized = true;
			Context->Current->Relevances[Input.Draw.StaticMeshIndex].CommandInfosMask |= Input.ShaderBindings.GetDrawKey().Selection.Variant.Mask();
			Context->Entries.emplace_back(Context->Current, FCachedMeshDrawCommandStorage::MakeKey(
				Input.Draw, Input.Primitive, Input.ShaderBindings, Input.Material.Uniform.Buffer),
				&Input.Material, std::move(Command));
		}

		void FCachedPassMeshDrawListContextDeferred::DeferredFinalizeMeshDrawCommands(FContexts& Contexts,
			FCachedMeshDrawCommandStorage& Storage)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PublishStaticMeshCommands");
			for (auto& Range : Contexts)
			{
				auto& Work = *Range.Context;
				require(Work.bBuilt);
				if (Storage.Generation != Work.Inputs->Generation) continue;
				for (auto& Source : Work.Primitives)
				{
					Source.Destination = Source.GetLiveOwner();
					if (Source.Destination) Storage.BeginPublication(*Source.Destination, std::move(Source.Relevances));
				}
				for (auto& Entry : Work.Entries)
				{
					const auto& Source = *Entry.Primitive;
					auto* Owner = Source.Destination;
					if (!Owner) continue;
					auto& Key = Entry.Key;
					const auto Index = Key.Mesh.MeshIndex;
					const auto& Mesh = Source.Meshes[Index];
					const auto* Binding = static_cast<const FVertexFactoryInputBinding*>(Mesh.Binding.get());
					if (Source.List->Meshes[Index].Binding != Mesh.Binding || Key.Pipeline.Selection.LayoutKey != Binding->GetLayoutKey()
						|| Key.Pipeline.Selection.FactoryKey != Binding->GetFactoryKey()) continue;
					Key.Pipeline.PipelineId = GetPipelineStateId(*Entry.Command.CachedPipelineId);
					if (Storage.FindCachedCommand(Key, *Owner, Binding)) continue;
					Entry.Command.CachedPipelineId = Key.Pipeline.PipelineId;
					Storage.Publish(Key, std::move(Entry.Command), *Owner, Binding, *Entry.Uniforms);
				}
			}
			Contexts.clear();
		}
	}

	auto FCachedMeshDrawCommandStorage::CacheMeshDrawCommands(FRDGBuilder& Graph, FScene& Scene,
		std::span<FPrimitiveSceneInfo* const> Dirty, const FSceneRenderPreparationConfig& Config,
		std::span<const Tasks::FTask> Prerequisites) -> Tasks::FTask
	{
		CheckRenderingThread();
		WaitForCacheMeshDrawCommandsTask();
		if (Dirty.empty()) return {};
		using FDeferred = FCachedPassMeshDrawListContextDeferred;
		auto Ranges = FDeferred::Capture(Scene, Dirty, Config, Generation);
		if (Ranges.empty()) return {};
		require(IsInitialized());
		CacheTask = Graph.AddSetupTask([this, Ranges = std::move(Ranges)]() mutable {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CacheStaticMeshDrawCommands");
			Tasks::ParallelFor("Renderer.BuildStaticMeshCommands", Ranges.size(),
				[&Ranges](uint64 Index) { Ranges[Index].Build(); });
			FDeferred::DeferredFinalizeMeshDrawCommands(Ranges, *this);
		}, Prerequisites);
		return CacheTask;
	}

	auto FMeshPassProcessor::AddMeshBatch(FStaticMeshCommandBuildContext& Context, const FMeshBatch& MeshBatch,
		uint64 BatchElementMask, int32 StaticMeshId) -> void
	{
		if (MeshBatch.bUseForMaterial)
			ProcessStaticMeshBatch(Context, MeshBatch, BatchElementMask, StaticMeshId, EMeshCollectionPurpose::Receiver);
		else
			Context.Current->Relevances[StaticMeshId].ExcludedPasses |= uint16(1u << static_cast<uint32>(GetPass()));
	}

	auto FMeshPassProcessor::ProcessStaticMeshBatch(FStaticMeshCommandBuildContext& Context, const FMeshBatch& MeshBatch,
		uint64 BatchElementMask, int32 StaticMeshId, EMeshCollectionPurpose Purpose) const -> void
	{
		auto& Source = *Context.Current;
		const auto& Inputs = *Context.Inputs;
		const auto& Batch = MeshBatch;
		const bool bGBuffer = GetVertexFactoryPass() == MaterialMeshPassGBuffer;
		if (!(BatchElementMask & 1) || !Source.Participation.IsRelevant(Purpose)) return;
		const auto& Transform = Source.Transform;
		if (!Transform.bValid || FMeshBatchCollector(Purpose).Validate(Batch, &Transform) != EGeometrySubmissionOutcome::Submitted) return;
		const auto Element = Batch.GetElement(0);
		const auto Binding = std::dynamic_pointer_cast<const FVertexFactoryInputBinding>(Batch.Binding);
		const auto Factory = FindMeshVertexFactory(Batch.FactoryKey);
		if (!Binding || !Binding->Declaration || Binding->Streams.empty() || !Factory || Factory->GetLayoutKey() != Batch.LayoutKey
			|| !SupportsVertexFactory(*Factory) || !Factory->Supports(GetVertexFactoryPass(), Element.Draw)) return;
		const bool bSupportsGBuffer = Factory->Supports(MaterialMeshPassGBuffer, Element.Draw) && Factory->GetShaderType(MaterialMeshPassGBuffer);
		const auto& Requested = Batch.StaticInputs->Material;
		if (!Requested) return;
		if (!IsMeshRelevant(Requested->GetRenderingThreadProperties(), Source.Participation, bSupportsGBuffer))
		{
			Source.Relevances[StaticMeshId].ExcludedPasses |= uint16(1u << static_cast<uint32>(GetPass()));
			return;
		}
		const auto* Proxy = Element.MaterialRenderProxy;
		const auto* Selected = SelectMaterial(*Requested, Proxy, Inputs.Default.get(), Inputs.DefaultProxy.GetReference(),
			*Factory, Inputs.Config.FeatureLevel, bSupportsGBuffer);
		if (!Selected || !IsMeshRelevant(Selected->GetRenderingThreadProperties(), Source.Participation, bSupportsGBuffer)) return;
		const auto& Material = *Selected;
		FPreparedStaticMeshPrimitive Primitive{.CustomPrimitiveData = Batch.CustomPrimitiveData, .CustomInstanceData = Batch.CustomInstanceData,
			.PrimitiveId = Batch.PrimitiveId, .BatchId = Batch.BatchId, .PrimitiveIdMode = Batch.PrimitiveIdMode,
			.PersistentPrimitiveIndex = Source.Owner.Handle.PersistentPrimitiveIndex, .InstanceSceneDataId = Batch.InstanceSceneDataId,
			.RequestedLODIndex = Batch.RequestedLOD, .SelectedLODIndex = Batch.SelectedLOD, .CollectedBinding = Binding,
			.GeometryRecord = Batch.GeometryRecord, .WorldBounds = Batch.WorldBounds, .LocalToWorld = Batch.LocalToWorld,
			.NormalToWorld = Transform.NormalToWorld, .WorldToLocal = Transform.WorldToLocal, .BoundsCenter = Batch.WorldBounds.GetCenter(),
			.StaticMeshes = Source.List, .SceneInfo = Source.Owner};
		FMeshDrawDescription Description;
		Description.Material = Proxy == Element.MaterialRenderProxy ? Requested : Inputs.Default;
		Description.MaterialRenderProxy = Proxy;
		Description.PipelinePass = GetPass();
		Description.GeometryOwner = Batch.GeometryRecord;
		Description.SectionIndex = Element.ElementId;
		Description.Geometry = Element.Draw;
		Description.Vertices = Element.Vertices;
		Description.Indices = Element.Indices;
		Description.MaterialSlotIndex = Element.MaterialSlotIndex;
		Description.bSupportsGBuffer = bSupportsGBuffer;
		auto& PipelineKey = Description.PipelineKey;
		PipelineKey.FactoryKey = Batch.FactoryKey;
		PipelineKey.LayoutKey = Batch.LayoutKey;
		PipelineKey.VertexDeclaration = Binding->Declaration;
		PipelineKey.Topology = Element.Draw.Topology;
		const auto Found = Inputs.Uniforms.find(&Description.MaterialRenderProxy->GetUniformExpressionCache());
		if (Found == Inputs.Uniforms.end()) return;
		const auto& Uniforms = Found->second;
		if (!Factory->SupportsGPUScene())
		{
			Primitive.PrimitiveUniform = Source.Uniform;
			if (!Primitive.PrimitiveUniform.Buffer) return;
		}

		// Shader types depend on the material, factory and pass, not depth or MRT count.
		FMeshPassProcessorBatch PassBatch{Material.GetRenderingThreadProperties(), *Factory, {},
			Element.Draw.Topology, Source.Participation, bSupportsGBuffer};
		FMeshPassShaders Shaders;
		if (!PrepareShaders(PassBatch, Material.GetRenderingThreadShaderMap(), Shaders)) return;
		for (const bool bReversedZ : {false, true})
		{
			if (bReversedZ && !FStaticMeshCommandVariant::UsesViewDepth(GetPass())) break;
			PassBatch.bReversedZ = bReversedZ;
			auto& State = PassBatch.PipelineState;
			const auto& RasterMaterial = GetPass() == EMeshPipelinePass::ShadowDepth ? *Requested : Material;
			State = MakeMeshPipelineState(RasterMaterial.GetRenderingThreadProperties(), {.bReverseCulling = Transform.Determinant < 0, .bReversedZ = bReversedZ});
			PipelineKey.Rasterizer = State.Rasterizer;
			PipelineKey.Depth = State.Depth;
			PipelineKey.ColorBlend = State.ColorBlend;
			FPreparedStaticMeshDraw Draw{.Command = std::make_shared<const FMeshDrawDescription>(Description),
				.StaticMeshIndex = static_cast<uint32>(StaticMeshId)};
			for (const bool bModelData : {false, true})
			{
				if (bModelData && !(bGBuffer && Inputs.bSupportsModelData)) break;
				if (bGBuffer && !bModelData && !IsGBufferLayoutSupported(Material.GetRenderingThreadProperties(), false)) continue;
				State.bGBufferModelData = bModelData;
				FMeshPassShaderBindings Pipeline;
				if (!PreparePipeline(PassBatch, Shaders, Binding->Declaration, Pipeline)) continue;
				const FMeshDrawCommandBuildInput Input{Primitive, Draw, Pipeline, Uniforms};
				if (const auto Result = BuildMeshDrawCommands(PassBatch, Input); !Result)
					DURIN_ERROR("Static mesh command build failed: pass={}, error={}", static_cast<uint8>(GetPass()), Result.Error);
			}
		}
	}

	auto FStaticMeshRenderer::PrepareDrawCommands_RenderThread(FRHICommandListImmediate& Commands, FScene* Scene,
		const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved,
		const FGPUSceneDynamicContext& ExpectedContext, EViewPasses Passes) -> FCommandPreparationResult
	{
		if (Resolved.GPUScenePrimitives.Records.size() != Prepared.Primitives.size()
			|| !Resolved.GPUScenePrimitives.MatchesSubmission(ExpectedContext)) return {EUniformPreparation::Failed, false};
		check(IsInRenderingThread() && !Commands.IsInsideRenderPass());
		const bool bShadow = Passes == EViewPasses::Shadow;
		TraceMeshView(&Resolved, bShadow ? "cascade" : "receiver");
		Resolved.Draws.assign(Prepared.GetNumSections(), {});
		Resolved.MeshDrawCommandPasses = {};
		if (bShadow && Prepared.GetNumSections())
			Resolved.GetMeshDrawCommandPass(EMeshPipelinePass::ShadowDepth).ReserveCachedCommands(Prepared.GetNumSections());

		// Collect group requests alongside pass relevance. No command is borrowed across uniform updates.
		std::vector<EMaterialGroup> Groups(Prepared.MaterialUniformGroups.size());
		for (uint32 Index = 0; Index < Prepared.GetNumSections(); ++Index)
		{
			const auto& Draw = Prepared.GetDraw(Index);
			auto& Record = Resolved.Draws[Draw.ResolvedIndex];
			const auto Pass = bShadow ? EMeshPipelinePass::ShadowDepth : Draw.Command->PipelinePass;
			Record.bReady = Draw.Command->Material && Draw.Command->Material->IsRenderingThreadShaderMapComplete();
			if (!Record.bReady) continue;
			if (Pass != EMeshPipelinePass::GBuffer) Record.AddPass(Pass);
			if (Pass == EMeshPipelinePass::SingleLayerWater) Record.AddPass(EMeshPipelinePass::SingleLayerWaterDepth);
			if (Passes == EViewPasses::ReceiverWithGBuffer && (Pass == EMeshPipelinePass::GBuffer || Pass == EMeshPipelinePass::Forward))
				Record.AddPass(EMeshPipelinePass::GBuffer);
			if (Record.PassMask) Groups[Draw.MaterialUniformIndex] = EMaterialGroup::Requested;
		}
		auto& Stats = Resolved.Observations;
		Stats.ResourcePreparationAttemptedDraws = Resolved.Draws.size();
		Stats.ResourcePreparationSuccessfulDraws = 0;
		const auto Uniforms = PrepareUniforms_RenderThread(Scene, Prepared, Resolved, Groups);
		const bool Ready = Uniforms != EUniformPreparation::Failed && BindDrawPasses_RenderThread(Scene, Prepared, Resolved, Groups);
		Stats.ResourcePreparationRejectedDraws = Stats.ResourcePreparationAttemptedDraws - Stats.ResourcePreparationSuccessfulDraws;
		return {Uniforms, Ready && !Stats.ResourcePreparationRejectedDraws};
	}

	auto FStaticMeshRenderer::PrepareUniforms_RenderThread(FScene* Scene,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView, std::span<EMaterialGroup> Groups) -> EUniformPreparation
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareMeshUniformGroups");
		TraceMeshView(&ResolvedView, "groups", PreparedView.MaterialUniformGroups.size());
		if (Scene) ResolvedView.GPUScene = Scene->GPUScene.get();
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.MaterialUniforms.resize(PreparedView.MaterialUniformGroups.size());
		if (PreparedView.RenderFrame != GRenderFrameCounterRenderThread) return EUniformPreparation::Failed;
		auto Result = EUniformPreparation::Complete;
		for (uint32 Group = 0; Group < Groups.size(); ++Group)
		{
			if (Groups[Group] != EMaterialGroup::Requested) continue;
			const auto& Command = *PreparedView.GetDraw(PreparedView.MaterialUniformGroups[Group].RepresentativeDraw).Command;
			const auto& Cache = Command.MaterialRenderProxy->GetUniformExpressionCache();
			const auto& Map = Command.Material->GetRenderingThreadShaderMap();
			if (!Cache.IsUpToDate(Map.get())
				|| !SurfaceMaterials.ResolveCollectionUniforms_RenderThread(Scene, *Map, ResolvedView.MaterialUniforms[Group].CollectionUniforms))
			{
				Groups[Group] = EMaterialGroup::Failed;
				Result = EUniformPreparation::Partial;
				continue;
			}
			ResolvedView.MaterialUniforms[Group].Uniform = Cache.GetRetainedUniformRange();
		}
		for (const auto& Primitive : PreparedView.Primitives)
		{
			if (!Primitive.PrimitiveUniform.Buffer) continue;
			if (Primitive.StaticMeshes) ++ResolvedView.Observations.PrimitiveUniformReuses;
			else ++ResolvedView.Observations.PrimitiveUniformUploads;
		}
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("primitives={} material_groups={} primitive_uploads={}",
			PreparedView.Primitives.size(), PreparedView.MaterialUniformGroups.size(), ResolvedView.Observations.PrimitiveUniformUploads));
		return Result;
	}

	auto FStaticMeshRenderer::BindDrawPasses_RenderThread(FScene* Scene,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView,
		std::span<const EMaterialGroup> Groups) -> bool
	{
		check(IsInRenderingThread());
		const auto* DrawLists = Scene ? Scene->FindCachedMeshDrawCommands() : nullptr;
		ResolvedView.DirectInstanceIds = nullptr;
		struct FDynamicPass
		{
			explicit FDynamicPass(FParallelMeshDrawCommandPass& Pass)
				: Context(Pass), Processor(FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass.GetPass(), &Context)) {}
			FDynamicPassMeshDrawListContext Context;
			std::unique_ptr<FMeshPassProcessor> Processor;
		};
		// Each processor borrows its in-place context until this view finishes building commands.
		std::array<std::optional<FDynamicPass>, MeshPassSlotCount> DynamicPasses;
		auto& Successful = ResolvedView.Observations.ResourcePreparationSuccessfulDraws;
		for (uint32 Index = 0; Index < PreparedView.GetNumSections(); ++Index)
		{
			const auto& Draw = PreparedView.GetDraw(Index);
			auto& Record = ResolvedView.Draws[Draw.ResolvedIndex];
			if (!Record.bReady) continue;
			const auto* Primitive = PreparedView.GetPrimitive(Draw);
			if (Groups[Draw.MaterialUniformIndex] == EMaterialGroup::Failed || !Primitive || !Primitive->CollectedBinding)
			{
				Record.bReady = false;
				continue;
			}
			const auto* Owner = Primitive->SceneInfo.Resolve();
			if (ResolvedView.GPUScene && ResolvedView.GPUScenePrimitives.Records[Draw.PrimitiveIndex].HasInstanceId()
				&& Primitive->PrimitiveIdMode == EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo)
			{
				const auto Index = Primitive->PersistentPrimitiveIndex;
				const auto* SceneOwner = ResolvedView.GPUScene->GetPrimitiveSceneInfo(Index);
				if (!SceneOwner || (Primitive->SceneInfo.IsSceneBound() && Owner != SceneOwner)
					|| !ResolvedView.GPUScene->FindInstanceId(Index, Primitive->InstanceSceneDataId))
					return false;
			}
			const auto Requested = std::exchange(Record.PassMask, uint16{0});
			if (!Requested) { ++Successful; continue; }
			const bool CanBorrow = Owner && DrawLists && CanSelectStaticCommand(*Primitive, Draw);
			const auto& Key = Draw.Command->PipelineKey;
			const auto& Material = ResolvedView.MaterialUniforms[Draw.MaterialUniformIndex];
			bool AllHit = true;
			for (auto Mask = Requested; Mask; Mask &= Mask - 1)
			{
				const auto PassType = static_cast<EMeshPipelinePass>(std::countr_zero(Mask));
				const bool bGBuffer = PassType == EMeshPipelinePass::GBuffer;
				const bool bModelData = bGBuffer && PreparedView.GBufferLayout == EGBufferLayout::WithModelData;
				const bool bReversedZ = Key.Depth.CompareOp == ERHIDepthCompareOp::GreaterOrEqual;
				if (CanBorrow && (PassType == EMeshPipelinePass::ShadowDepth || Key.Rasterizer.PolygonMode == ERHIPolygonMode::Fill))
				{
					const auto Selected = DrawLists->SelectStaticCommand(*Owner, *Primitive->StaticMeshes, Draw.StaticMeshIndex,
						{PassType, bReversedZ, bModelData}, Primitive->CollectedBinding.get());
					if (Selected.bExcluded) continue;
					if (Selected.MatchesMaterial(Draw.Command->MaterialRenderProxy.GetReference(), Material.Uniform.Buffer))
					{
						TraceMeshSelection(&ResolvedView, PassType, "static_hit");
						ResolvedView.GetMeshDrawCommandPass(PassType).AddCachedMeshDrawCommand(*Selected.Command,
							PassType == EMeshPipelinePass::ShadowDepth ? Draw.RasterBias : std::nullopt, INDEX_NONE_U32, Draw.ResolvedIndex);
						Record.AddPass(PassType);
						continue;
					}
				}

				const auto Factory = FindMeshVertexFactory(Key.FactoryKey);
				if (!Factory) { Record.bReady = false; AllHit = false; break; }
				const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, PassType);
				const FMeshPassProcessorBatch Batch{Draw.Command->Material->GetRenderingThreadProperties(), *Factory,
					{Key.Rasterizer, Key.Depth, Key.ColorBlend, bModelData}, Key.Topology, {}, Draw.Command->bSupportsGBuffer, bReversedZ};
				if (!Processor.ShouldDrawBatch(Batch)) continue;
				AllHit = false;
				TraceMeshSelection(&ResolvedView, PassType, "dynamic_build");
				auto Build = [&]() -> bool {
					if (!Material.Uniform.Buffer || Factory->GetLayoutKey() != Key.LayoutKey) return false;
					const auto Declaration = ResolveMeshVertexDeclaration(*Primitive, Draw);
					if (!Declaration) return false;
					const auto Pipeline = bGBuffer ? ResolveGBufferPipeline(*Draw.Command, Declaration, bModelData)
						: Processor.ResolvePipeline(Batch, Draw.Command->Material->GetRenderingThreadShaderMap(), Declaration);
					if (!Pipeline || !Pipeline.GetState().IsBound() || !Pipeline.MaterialShaders.GetMeshShader(EShaderFrequency::Vertex)) return false;
					auto& Dynamic = DynamicPasses[static_cast<size_t>(PassType)];
					if (!Dynamic) Dynamic.emplace(ResolvedView.GetMeshDrawCommandPass(PassType));
					FMeshDrawCommandBuildInput Input{*Primitive, Draw, Pipeline, Material};
					const auto Result = Dynamic->Processor->BuildMeshDrawCommands(Batch, Input);
					if (!Result) DURIN_ERROR("Mesh pass preparation failed: pass={}, error={}", static_cast<uint8>(PassType), Result.Error);
					return bool(Result);
				};
				if (Build()) Record.AddPass(PassType);
				else if (PassType != EMeshPipelinePass::SingleLayerWaterDepth && PassType != EMeshPipelinePass::SingleLayerWater)
				{
					Record.bReady = false;
					break;
				}
			}
			if (!Record.PassMask) { Record.bReady = false; AllHit = false; }
			if (Record.bReady) ++Successful;
			if (AllHit) ++ResolvedView.Observations.PersistentCommandHits;
			else ++ResolvedView.Observations.PersistentCommandMisses;
		}
		return true;
	}

	auto FStaticMeshRenderer::ExecutePreparedDraw_RenderThread(
		FRHICommandListImmediate& CommandList, const FPreparedStaticMeshDraw& Item, FResolvedStaticMeshView& ResolvedView, EMeshPipelinePass Pass, FMeshDrawCommandStateCache* BindingGroup, const FInstanceCullingDrawParams* PassParameters
	) -> void
	{
		check(IsInRenderingThread());
		check(CommandList.IsInsideRenderPass());
		FMeshDrawCommandStateCache LocalCache;
		auto* Cache = BindingGroup ? BindingGroup : &LocalCache;
		const uint32 Before = Cache->DrawCalls;
		++ResolvedView.Observations.AttemptedDraws;
		const auto* Visible = ResolvedView.GetVisibleMeshDrawCommand(Item, Pass);
		if (Visible && (Visible->SourceDrawIndex != Item.ResolvedIndex || Visible->SubmitDraw(CommandList, Cache, {.PassParameters = PassParameters})))
			++ResolvedView.Observations.SuccessfulDraws;
		else ++ResolvedView.Observations.RejectedDraws;
		ResolvedView.Observations.NativeDrawSubmissions += Cache->DrawCalls - Before;
	}

	auto FStaticMeshRenderer::ExecutePass_RenderThread(FRHICommandListImmediate& CommandList,
		FResolvedStaticMeshView& ResolvedView, EMeshPipelinePass PassType, EMeshBasePass Bucket, const FSceneView& View, const FInstanceCullingDrawParams* PassParameters) -> void
	{
		check(IsInRenderingThread()); check(CommandList.IsInsideRenderPass());
		const auto& Pass = std::as_const(ResolvedView).GetMeshDrawCommandPass(PassType);
		const auto Range = Pass.GetBasePassRange(Bucket);
		if (!Range.NumCommands) return;
		FParallelCommandListSet ParallelCommandLists(View, CommandList);
		if (PassType == EMeshPipelinePass::HybridSky)
		{
			// Only fill pixels at clear depth, regardless of the authored mesh's distance.
			const float FarDepth = View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.0f : 1.0f;
			ParallelCommandLists.MinDepth = ParallelCommandLists.MaxDepth = FarDepth;
			CommandList.SetViewport(float(View.ViewRect.X), float(View.ViewRect.Y), FarDepth,
				float(View.ViewRect.X + View.ViewRect.Width), float(View.ViewRect.Y + View.ViewRect.Height), FarDepth);
		}
		const auto Result = Pass.DispatchDraw(&ParallelCommandLists, CommandList, Range.FirstCommand, Range.NumCommands, {.PassParameters = PassParameters});
		ResolvedView.Observations.AttemptedDraws += Result.Attempted;
		ResolvedView.Observations.SuccessfulDraws += Result.Successful;
		ResolvedView.Observations.RejectedDraws += Result.Rejected;
		ResolvedView.Observations.NativeDrawSubmissions += Result.NativeSubmissions;
	}

	auto FStaticMeshRenderer::FinalizeExecution_RenderThread(
		FResolvedStaticMeshView& ResolvedView
	) -> void
	{
		check(IsInRenderingThread());
		FinalizeExecution(ResolvedView, ResolvedView.Observations.AttemptedDraws);
	}

	auto FStaticMeshRenderer::ExecuteGBuffer_RenderThread(
		FRHICommandListImmediate& CommandList,
		FResolvedStaticMeshView& ResolvedView,
		const FSceneView& View,
		FRHIParallelRenderPassRef CompletePass,
		const FMeshDrawCommandOverrideArgs& OverrideArgs
	) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ExecuteGBuffer");
		check(IsInRenderingThread()); check(CommandList.IsInsideRenderPass() != bool(CompletePass));
		const auto& Pass = std::as_const(ResolvedView).GetMeshDrawCommandPass(EMeshPipelinePass::GBuffer);
		auto& O = ResolvedView.Observations;
		auto* Statistics = ResolvedView.GBufferPassStats;
		if (Statistics) Statistics->DrawData.clear();
		FParallelCommandListSet ParallelCommandLists(View, CommandList, std::move(CompletePass));
		const auto Result = Pass.DispatchDraw(&ParallelCommandLists, CommandList, OverrideArgs, Statistics);
		if (Statistics) ReduceGBufferMeshDrawCommandStats(*Statistics, O, ResolvedView.GBufferSourceFamilies);
		O.GBufferAttemptedDraws += Result.Attempted; O.GBufferSuccessfulDraws += Result.Successful; O.GBufferRejectedDraws += Result.Rejected;
		O.NativeDrawSubmissions += Result.NativeSubmissions; O.GBufferIndirectSubmissions += Result.IndirectSubmissions;
		O.GBufferLocalSkippedDraws += ResolvedView.GBufferSkippedSources[0]; O.GBufferSplineSkippedDraws += ResolvedView.GBufferSkippedSources[1];
		O.GBufferSkippedDraws += ResolvedView.GBufferSkippedSources[0] + ResolvedView.GBufferSkippedSources[1];
		check(O.GBufferAttemptedDraws == O.GBufferSuccessfulDraws + O.GBufferRejectedDraws);
	}

} // namespace Durin
