#include "Profiling/Profiling.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/SceneTextures.h"
#include "GPUScene.h"
#include "SceneInfo.h"
#include "Scene.h"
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
#include "Materials/DefaultMaterialService.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MaterialBindingResolution.h"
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

		auto TrySelectStaticCommand(FResolvedStaticMeshView& Resolved, const FPreparedStaticMeshPrimitive& Primitive,
			const FPreparedStaticMeshDraw& Draw, const FMeshPassProcessor& Processor, const FMeshPassProcessorBatch& Batch) -> bool
		{
			if (!CanSelectStaticCommand(Primitive, Draw)) return false;
			const auto* Owner = Primitive.SceneInfo.Resolve();
			const auto* Storage = Owner ? Owner->GetCachedMeshDrawCommandStorage() : nullptr;
			if (!Storage) return false;

			const auto Pass = Processor.GetPass();
			const auto& Key = Draw.Command->PipelineKey;
			const auto Description = Processor.DescribeMeshDraw(Batch.PipelineState, Key.Topology,
				Draw.Command->Material.PlanningPassIdentity.ShaderMap.BlendMode, Batch.bReversedZ);
			const FStaticMeshCommandVariant Variant{Pass, Description.Depth.CompareOp, Description.RenderTargets.NumColorRenderTargets};
			const auto Source = Storage->FindStaticCommandInfo(*Owner, *Primitive.StaticMeshes, Draw.StaticMeshIndex, Variant,
				Primitive.CollectedBinding.get());
			if (!Source) return false;
			auto Pipeline = Storage->GetRetainedBindings(Source);
			if (!Pipeline || !Pipeline.GetState().Matches(Description)
				|| Pipeline.GetDrawKey().Selection.FactoryKey != Key.FactoryKey || Pipeline.GetDrawKey().Selection.LayoutKey != Key.LayoutKey
				|| !Pipeline.MaterialShaders || Pipeline.MaterialShaders.GetIdentity() != Draw.Command->Material.PlanningPassIdentity.ShaderMap
				|| !Pipeline.MatchesVertexDeclaration(Primitive.CollectedBinding->Declaration)) return false;

			// Carry the source index, never a borrowed command, across material updates.
			Resolved.Draws[Draw.ResolvedIndex].AddPass(std::move(Pipeline), Source);
			if (Pass == EMeshPipelinePass::ShadowDepth) ++Resolved.SelectedShadowCommands;
			TraceMeshSelection(&Resolved, Pass, "retained_pipeline");
			return true;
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

		auto FinalizeResourcePreparation(
			FResolvedStaticMeshView& ResolvedView
		) -> FGeometryResolutionResult
		{
			auto& Observations = ResolvedView.Observations;
			Observations.ResourcePreparationRejectedDraws =
				Observations.ResourcePreparationAttemptedDraws
				- Observations.ResourcePreparationSuccessfulDraws;
			check(
				Observations.ResourcePreparationAttemptedDraws
				== Observations.ResourcePreparationSuccessfulDraws
					   + Observations.ResourcePreparationRejectedDraws
			);
			return {
				.Status = Observations.ResourcePreparationRejectedDraws == 0
					? EGeometryResolutionStatus::Complete
					: EGeometryResolutionStatus::Partial,
				.AttemptedDraws = Observations.ResourcePreparationAttemptedDraws,
				.ResolvedDraws = Observations.ResourcePreparationSuccessfulDraws,
				.RejectedDraws = Observations.ResourcePreparationRejectedDraws
			};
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

	FStaticMeshRenderer::FStaticMeshRenderer(FRendererResourceCoordinator& InCoordinator,
		FSurfaceMaterialResources& InSurfaceMaterials)
		: Coordinator(InCoordinator)
		, SurfaceMaterials(InSurfaceMaterials)
	{
	}

	auto FStaticMeshRenderer::PrepareResources_RenderThread(FRHICommandListImmediate& CommandList,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView) -> FGeometryResolutionResult
	{
		check(IsInRenderingThread());
		checkf(!CommandList.IsInsideRenderPass(), "StaticMesh resource preparation must occur before the scene render pass.");
		TraceMeshView(&ResolvedView, "receiver");
		ResolvedView.SelectedShadowCommands = 0;
		ResolvedView.Draws.clear();
		ResolvedView.Draws.resize(PreparedView.GetNumSections());
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.Observations.PrimitiveUniformUploads = 0;
		ResolvedView.Observations.ResourcePreparationAttemptedDraws =
			PreparedView.GetNumSections();
		ForEachBasePassBucket(PreparedView, [this, &PreparedView, &ResolvedView](const auto& Bucket, EMeshBasePass) {
			for (const FPreparedStaticMeshDraw& Item : Bucket)
			{
				auto& Record = ResolvedView.Draws[Item.ResolvedIndex];
				const auto Pass = Item.Command->PipelinePass;
				const bool bDepthReady = Pass == EMeshPipelinePass::SingleLayerWater &&
					PrepareSectionResources_RenderThread(PreparedView, ResolvedView, Item, EMeshPipelinePass::SingleLayerWaterDepth);
				const bool bReady = PrepareSectionResources_RenderThread(PreparedView, ResolvedView, Item, Pass) || bDepthReady;
				Record.bReady = bReady;
				ResolvedView.Observations.ResourcePreparationSuccessfulDraws +=
					bReady ? 1u : 0u;
			}
		});
		return FinalizeResourcePreparation(ResolvedView);
	}

	auto FStaticMeshRenderer::PrepareShadowResources_RenderThread(FRHICommandListImmediate& CommandList,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView) -> FGeometryResolutionResult
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		check(PreparedView.Translucent.empty());
		TraceMeshView(&ResolvedView, "cascade");
		ResolvedView.SelectedShadowCommands = 0;
		ResolvedView.Draws.clear();
		ResolvedView.Draws.resize(PreparedView.GetNumSections());
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.Observations.PrimitiveUniformUploads = 0;
		ResolvedView.Observations.ResourcePreparationAttemptedDraws =
			PreparedView.GetNumSections();
		ForEachShadowBucket(PreparedView, [this, &PreparedView, &ResolvedView](const auto& Bucket) {
			for (const FPreparedStaticMeshDraw& Draw : Bucket)
			{
				auto& Record = ResolvedView.Draws[Draw.ResolvedIndex];
				const bool bReady = PrepareSectionResources_RenderThread(
					PreparedView, ResolvedView, Draw, EMeshPipelinePass::ShadowDepth);
				Record.bReady = bReady;
				ResolvedView.Observations.ResourcePreparationSuccessfulDraws +=
					bReady ? 1u : 0u;
			}
		});
		return FinalizeResourcePreparation(ResolvedView);
	}

	auto FStaticMeshRenderer::PrepareSectionResources_RenderThread(const FPreparedStaticMeshView& Prepared,
		FResolvedStaticMeshView& Resolved, const FPreparedStaticMeshDraw& Draw, EMeshPipelinePass Pass) -> bool
	{
		TraceMeshSelection(&Resolved, Pass, "section");
		const auto* Primitive = Prepared.GetPrimitive(Draw);
		if (!Primitive || !Primitive->CollectedBinding) return false;
		const auto& Material = Draw.Command->Material;
		// GBuffer selection must wait for the view's attachment layout.
		if (Pass == EMeshPipelinePass::GBuffer) return IsPreparedMaterialReady(Material, "StaticMeshMaterialBinding");

		const auto& Key = Draw.Command->PipelineKey;
		const auto Factory = FindMeshVertexFactory(Key.FactoryKey);
		if (!Factory || Factory->GetLayoutKey() != Key.LayoutKey) return false;
		const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
		const FMeshPassProcessorBatch Batch{Material.PlanningPassIdentity, *Factory,
			{Key.Rasterizer, Key.Depth, Key.ColorBlend}, Key.Topology, {}, Draw.Command->bSupportsGBuffer,
			Key.Depth.CompareOp == ERHIDepthCompareOp::GreaterOrEqual};
		if (!Processor.ShouldDrawBatch(Batch)) return true;
		if (!IsPreparedMaterialReady(Material, Pass == EMeshPipelinePass::ShadowDepth
			? "StaticMeshShadowMaterialBinding" : "StaticMeshMaterialBinding")) return false;
		if (TrySelectStaticCommand(Resolved, *Primitive, Draw, Processor, Batch)) return true;

		TraceMeshSelection(&Resolved, Pass, "section_fallback");
		auto Pipeline = Processor.ResolvePipeline(Batch, Material.ShaderMap, Primitive->CollectedBinding->Declaration);
		if (!Pipeline) return false;
		Resolved.Draws[Draw.ResolvedIndex].AddPass(std::move(Pipeline));
		return true;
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
				const FMaterialRenderProxy* DefaultProxy = nullptr;
				std::optional<FMaterialRenderData> Default;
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

				auto GetLiveOwner() const -> FPrimitiveSceneInfo*
				{
					auto* Info = Owner.Resolve();
					return Info && Info->GetId() == Id && Info->GetStaticMeshes() == List
						&& Info->GetStaticMeshCommandRevision() == Revision ? Info : nullptr;
				}
			};
			struct FEntry
			{
				const FPrimitive* Primitive;
				FCachedMeshDrawCommandStorage::FKey Key;
				FMeshMaterialShaderBindings Shaders;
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
			const auto CaptureMaterial = [&](const FMaterialRenderData& Material) {
				const auto& Cache = Material.UniformExpressionCache;
				if (!Cache || !Cache->IsUpToDate(Material.Representation) || Inputs->Uniforms.contains(Cache.get())) return;
				FResolvedStaticMeshView::FMaterialUniform Uniforms;
				Uniforms.Uniform = Cache->GetRetainedUniformRange();
				if (!FSurfaceMaterialResources::ResolveCollectionUniforms_RenderThread(&Scene, Material, Uniforms.CollectionUniforms)) return;
				Inputs->Uniforms.emplace(Cache.get(), std::move(Uniforms));
			};
			if (auto* Default = GetFallbackMaterialRenderProxy_RenderThread(nullptr))
			{
				Inputs->DefaultProxy = Default;
				if (const auto* Ready = Default->GetMaterialNoFallback())
				{
					Inputs->Default = *Ready;
					CaptureMaterial(*Ready);
				}
			}
			CaptureMaterial(GetErrorMaterialRenderData());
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
					CaptureMaterial(Frozen.StaticInputs->Material);
				}
			}
			return Ranges;
		}

		auto FCachedPassMeshDrawListContextDeferred::Build() -> size_t
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.BuildStaticMeshCommandRange");
			require(Context->Inputs && !Context->bBuilt);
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
			Context->Entries.emplace_back(Context->Current, FCachedMeshDrawCommandStorage::MakeKey(
				Input.Draw, Input.Primitive, Input.ShaderBindings, Input.Material.Uniform.Buffer),
				Input.ShaderBindings, &Input.Material, std::move(Command));
		}

		void FCachedPassMeshDrawListContextDeferred::DeferredFinalizeMeshDrawCommands(FContexts& Contexts,
			FCachedMeshDrawCommandStorage& Storage)
		{
			CheckRenderingThread();
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PublishStaticMeshCommands");
			for (auto& Range : Contexts)
			{
				auto& Work = *Range.Context;
				require(Work.bBuilt);
				if (Storage.Generation != Work.Inputs->Generation) continue;
				for (auto& Entry : Work.Entries)
				{
					const auto& Source = *Entry.Primitive;
					auto* Owner = Source.GetLiveOwner();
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
					Storage.Publish(Key, std::move(Entry.Command), *Owner, {Entry.Shaders, Key.Pipeline}, Binding, *Entry.Uniforms);
				}
			}
			Contexts.clear();
		}
	}

	auto FPrimitiveSceneInfo::CacheMeshDrawCommands(FScene* Scene, std::vector<FPrimitiveSceneInfo*> SceneInfos,
		const FSceneRenderPreparationConfig& Config) -> void
	{
		if (SceneInfos.empty()) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CacheStaticMeshDrawCommands");
		auto& Storage = *Scene->FindCachedMeshDrawCommands();
		using FDeferred = FCachedPassMeshDrawListContextDeferred;
		auto Ranges = FDeferred::Capture(*Scene, SceneInfos, Config, Storage.Generation);
		for (auto& Range : Ranges) Range.Build();
		FDeferred::DeferredFinalizeMeshDrawCommands(Ranges, Storage);
	}

	auto FMeshPassProcessor::AddMeshBatch(FStaticMeshCommandBuildContext& Context, const FMeshBatch& MeshBatch,
		uint64 BatchElementMask, int32 StaticMeshId) -> void
	{
		if (MeshBatch.bUseForMaterial)
			ProcessStaticMeshBatch(Context, MeshBatch, BatchElementMask, StaticMeshId, EMeshCollectionPurpose::Receiver);
	}

	auto FMeshPassProcessor::ProcessStaticMeshBatch(FStaticMeshCommandBuildContext& Context, const FMeshBatch& MeshBatch,
		uint64 BatchElementMask, int32 StaticMeshId, EMeshCollectionPurpose Purpose) const -> void
	{
		const auto& Source = *Context.Current;
		const auto& Inputs = *Context.Inputs;
		const auto& Batch = MeshBatch;
		const bool bShadow = Purpose == EMeshCollectionPurpose::Shadow;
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
		const auto* Fallback = Inputs.Default && Batch.MaterialRenderProxy.GetReference() != Inputs.DefaultProxy ? &*Inputs.Default : nullptr;
		const auto* Selected = SelectMaterial(Element.Material, Fallback, *Factory, Inputs.Config.FeatureLevel, bSupportsGBuffer);
		if (!Selected || !IsMeshRelevant(Selected->PlanningPassIdentity, Source.Participation, bSupportsGBuffer)
			|| !std::isfinite(Selected->PlanningPassIdentity.ShaderMap.OpacityMaskThreshold)) return;
		const auto& Material = *Selected;
		FPreparedStaticMeshPrimitive Primitive{.CustomPrimitiveData = Batch.CustomPrimitiveData, .CustomInstanceData = Batch.CustomInstanceData,
			.PrimitiveId = Batch.PrimitiveId, .BatchId = Batch.BatchId, .PrimitiveIdMode = Batch.PrimitiveIdMode,
			.PersistentPrimitiveIndex = Source.Owner.Handle.PersistentPrimitiveIndex, .InstanceSceneDataId = Batch.InstanceSceneDataId,
			.RequestedLODIndex = Batch.RequestedLOD, .SelectedLODIndex = Batch.SelectedLOD, .CollectedBinding = Binding,
			.GeometryRecord = Batch.GeometryRecord, .WorldBounds = Batch.WorldBounds, .LocalToWorld = Batch.LocalToWorld,
			.NormalToWorld = Transform.NormalToWorld, .WorldToLocal = Transform.WorldToLocal, .BoundsCenter = Batch.WorldBounds.GetCenter(),
			.StaticMeshes = Source.List, .SceneInfo = Source.Owner};
		FMeshDrawDescription Description;
		Description.Material = Material;
		Description.PipelinePass = GetPass();
		Description.GeometryOwner = Batch.GeometryRecord;
		Description.SectionIndex = Element.ElementId;
		Description.Geometry = Element.Draw;
		Description.Vertices = Element.Vertices;
		Description.Indices = Element.Indices;
		Description.MaterialSlotIndex = Element.MaterialSlotIndex;
		Description.bSupportsGBuffer = bSupportsGBuffer;
		auto& PipelineKey = Description.PipelineKey;
		PipelineKey.Material = Material.PlanningPassIdentity;
		PipelineKey.FactoryKey = Batch.FactoryKey;
		PipelineKey.LayoutKey = Batch.LayoutKey;
		PipelineKey.VertexDeclaration = Binding->Declaration;
		PipelineKey.Topology = Element.Draw.Topology;
		const auto Found = Inputs.Uniforms.find(Material.UniformExpressionCache.get());
		if (Found == Inputs.Uniforms.end()) return;
		const auto& Uniforms = Found->second;
		if (!Factory->SupportsGPUScene())
		{
			Primitive.PrimitiveUniform = Source.Uniform;
			if (!Primitive.PrimitiveUniform.Buffer) return;
		}

		// Shader types depend on the material, factory and pass, not depth or MRT count.
		FMeshPassProcessorBatch PassBatch{Material.PlanningPassIdentity, *Factory, {},
			Element.Draw.Topology, Source.Participation, bSupportsGBuffer};
		FMeshPassShaders Shaders;
		if (!PrepareShaders(PassBatch, Material.ShaderMap, Shaders, Batch.MaterialRenderProxy.GetReference())) return;
		for (const bool bReversedZ : {false, true})
		{
			if (bShadow && bReversedZ) break;
			PassBatch.bReversedZ = bReversedZ;
			auto& State = PassBatch.PipelineState;
			State = MakeMeshPipelineState(Material.PlanningPassIdentity, {.bReverseCulling = Transform.Determinant < 0, .bReversedZ = bReversedZ});
			PipelineKey.Rasterizer = State.Rasterizer;
			PipelineKey.Depth = State.Depth;
			PipelineKey.ColorBlend = State.ColorBlend;
			FPreparedStaticMeshDraw Draw{.Command = std::make_shared<const FMeshDrawDescription>(Description),
				.StaticMeshIndex = static_cast<uint32>(StaticMeshId)};
			for (const bool bModelData : {false, true})
			{
				if (bModelData && !(bGBuffer && Inputs.bSupportsModelData)) break;
				if (bGBuffer && !bModelData && !IsGBufferLayoutSupported(Material.PlanningPassIdentity, false)) continue;
				State.bGBufferModelData = bModelData;
				FMeshPassShaderBindings Pipeline;
				if (!PreparePipeline(PassBatch, Shaders, Binding->Declaration, Pipeline)) continue;
				const FMeshDrawCommandBuildInput Input{Primitive, Draw, Pipeline, Uniforms};
				if (const auto Result = BuildMeshDrawCommands(PassBatch, Input); !Result)
					DURIN_ERROR("Static mesh command build failed: pass={}, error={}", static_cast<uint8>(GetPass()), Result.Error);
			}
		}
	}

	auto FStaticMeshRenderer::BindDrawCommands_RenderThread(FRHICommandListImmediate& Commands, FScene* Scene,
		const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved,
		const FGPUSceneDynamicContext& ExpectedContext) -> FCommandPreparationResult
	{
		if (Resolved.GPUScenePrimitives.Records.size() != Prepared.Primitives.size()
			|| !Resolved.GPUScenePrimitives.MatchesSubmission(ExpectedContext)) return {EUniformPreparation::Failed, false};
		TraceMeshView(&Resolved, "bind");
		const auto Uniforms = PrepareUniforms_RenderThread(Commands, Scene, Prepared, Resolved);
		return {Uniforms, Uniforms != EUniformPreparation::Failed
			&& BindDrawPasses_RenderThread(Scene, Prepared, Resolved)};
	}

	auto FStaticMeshRenderer::PrepareUniforms_RenderThread(FRHICommandListImmediate& CommandList,
		FScene* Scene, const FPreparedStaticMeshView& PreparedView,
		FResolvedStaticMeshView& ResolvedView) -> EUniformPreparation
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareMeshUniformGroups");
		TraceMeshView(&ResolvedView, "groups", PreparedView.MaterialUniformGroups.size());
		check(!CommandList.IsInsideRenderPass());
		if (Scene) ResolvedView.GPUScene = Scene->GPUScene.get();
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.MaterialUniforms.resize(PreparedView.MaterialUniformGroups.size());
		if (PreparedView.RenderFrame != GRenderFrameCounterRenderThread) return EUniformPreparation::Failed;
		std::vector<bool> Requests(PreparedView.MaterialUniformGroups.size());
		ForEachBasePassBucket(PreparedView, [&](const auto& Bucket, EMeshBasePass) {
			for (const auto& Draw : Bucket)
			{
				if (ResolvedView.IsReady(Draw) && !ResolvedView.Draws[Draw.ResolvedIndex].Passes.View().empty())
					Requests[Draw.MaterialUniformIndex] = true;
			}
		});
		auto Result = EUniformPreparation::Complete;
		auto RejectGroup = [&](uint32 Group) {
			Result = EUniformPreparation::Partial;
			for (uint32 Index = 0; Index < PreparedView.GetNumSections(); ++Index)
			{
				const auto& Draw = PreparedView.GetDraw(Index);
				if (Draw.MaterialUniformIndex == Group) ResolvedView.Draws[Draw.ResolvedIndex].bReady = false;
			}
		};
		for (uint32 Group = 0; Group < Requests.size(); ++Group)
		{
			if (!Requests[Group]) continue;
			const auto& Material = PreparedView.GetDraw(PreparedView.MaterialUniformGroups[Group].RepresentativeDraw).Command->Material;
			const auto& Cache = Material.UniformExpressionCache;
			if (!IsPreparedMaterialReady(Material, "StaticMeshUniform") || !Cache->IsUpToDate(Material.Representation)
				|| !SurfaceMaterials.ResolveCollectionUniforms_RenderThread(Scene, Material, ResolvedView.MaterialUniforms[Group].CollectionUniforms))
			{
				RejectGroup(Group);
				continue;
			}
			ResolvedView.MaterialUniforms[Group].Uniform = Cache->GetRetainedUniformRange();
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
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView) -> bool
	{
		check(IsInRenderingThread());
		const auto* DrawLists = Scene ? Scene->FindCachedMeshDrawCommands() : nullptr;
		if (DrawLists && DrawLists->Generation != Coordinator.GetGeneration_RenderThread()) return false;
		ResolvedView.MeshDrawCommandPasses = {};
		if (ResolvedView.SelectedShadowCommands)
			ResolvedView.GetMeshDrawCommandPass(EMeshPipelinePass::ShadowDepth)
				.ReserveCachedCommands(ResolvedView.SelectedShadowCommands);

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
		bool AllReady = true;
		for (uint32 Index = 0; Index < PreparedView.GetNumSections(); ++Index)
		{
			const auto& Draw = PreparedView.GetDraw(Index);
			if (!ResolvedView.IsReady(Draw)) continue;
			auto& Record = ResolvedView.Draws[Draw.ResolvedIndex];
			const auto* Primitive = PreparedView.GetPrimitive(Draw);
			const auto Factory = FindMeshVertexFactory(Draw.Command->PipelineKey.FactoryKey);
			if (!Primitive || !Primitive->CollectedBinding || !Factory) { Record.bReady = false; AllReady = false; continue; }
			const auto* Owner = Primitive->SceneInfo.Resolve();
			if (ResolvedView.GPUScene && Factory->SupportsGPUScene()
				&& Primitive->PrimitiveIdMode == EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo)
			{
				const auto Index = Primitive->PersistentPrimitiveIndex;
				const auto* SceneOwner = ResolvedView.GPUScene->GetPrimitiveSceneInfo(Index);
				if (!SceneOwner || (Primitive->SceneInfo.IsSceneBound() && Owner != SceneOwner)
					|| !ResolvedView.GPUScene->FindInstanceId(Index, Primitive->InstanceSceneDataId))
					return false;
			}
			bool AllHit = !Record.Passes.View().empty();
			for (auto& Entry : Record.Passes.View())
			{
				auto& Pipeline = Entry.ShaderBindings;
				const auto PassType = Pipeline.GetPass();
				const auto& Material = ResolvedView.MaterialUniforms[Draw.MaterialUniformIndex];
				auto PreparePass = [&]() -> FShaderCompletion {
					if (!Material.Uniform.Buffer) return FShaderCompletion::Failure("Missing prepared material uniform.");

					const auto* Selected = Entry.Source && DrawLists && Owner
						? DrawLists->GetValidatedCommand(Entry.Source, *Owner, *Primitive, Draw, Pipeline, Material.Uniform.Buffer)
						: nullptr;
					if (Selected)
					{
						TraceMeshSelection(&ResolvedView, PassType, "static_hit");
						ResolvedView.GetMeshDrawCommandPass(PassType).AddCachedMeshDrawCommand(*Selected,
							PassType == EMeshPipelinePass::ShadowDepth ? Draw.RasterBias : std::nullopt, INDEX_NONE_U32, Draw.ResolvedIndex);
						return {};
					}

					AllHit = false;
					TraceMeshSelection(&ResolvedView, PassType, "dynamic_build");
					if (!Pipeline.GetState().IsBound() || !Pipeline.VertexShader || !Pipeline.VertexShader->GetReflection())
						return FShaderCompletion::Failure("Mesh shaders or pipeline initializer unavailable.");
					auto& Dynamic = DynamicPasses[static_cast<size_t>(PassType)];
					if (!Dynamic) Dynamic.emplace(ResolvedView.GetMeshDrawCommandPass(PassType));
					FMeshDrawCommandBuildInput Input{*Primitive, Draw, Pipeline, Material};
					return Dynamic->Processor->BuildMeshDrawCommands(MakeMeshPassProcessorBatch(Input, *Factory), Input);
				};
				if (const auto Result = PreparePass(); !Result)
				{
					DURIN_ERROR("Mesh pass preparation failed: pass={}, error={}", static_cast<uint8>(PassType), Result.Error);
					if (PassType == EMeshPipelinePass::SingleLayerWaterDepth || PassType == EMeshPipelinePass::SingleLayerWater)
					{
						Pipeline = {};
						continue;
					}
					Record.bReady = false; AllReady = false; break;
				}
			}
			if (AllHit) ++ResolvedView.Observations.PersistentCommandHits;
			else ++ResolvedView.Observations.PersistentCommandMisses;
		}
		return AllReady;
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

	auto FStaticMeshRenderer::PrepareGBufferPipelines_RenderThread(const FPreparedStaticMeshView& PreparedView,
		FResolvedStaticMeshView& ResolvedView) -> bool
	{
		const bool bModelData = PreparedView.GBufferLayout == EGBufferLayout::WithModelData;
		const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
		bool Ready = true;
		ForEachShadowBucket(PreparedView, [&](const auto& Bucket) {
			for (const auto& Item : Bucket)
			{
				// An independently requested isolated pass can also capture Forward receivers.
				if (Item.Command->PipelinePass != EMeshPipelinePass::GBuffer && Item.Command->PipelinePass != EMeshPipelinePass::Forward) continue;
				const auto Factory = FindMeshVertexFactory(Item.Command->PipelineKey.FactoryKey);
				if (Factory && !Processor.ShouldDrawBatch(Item.Command->Material.PlanningPassIdentity, *Factory, {}, Item.Command->bSupportsGBuffer)) continue;
				const auto* Primitive = PreparedView.GetPrimitive(Item);
				if (!Primitive) { ResolvedView.Draws[Item.ResolvedIndex].bReady = false; Ready = false; continue; }
				const auto& Key = Item.Command->PipelineKey;
				const auto Declaration = ResolveMeshVertexDeclaration(*Primitive, Item);
				if (Factory && Factory->GetLayoutKey() == Key.LayoutKey && Key.Material == Item.Command->Material.PlanningPassIdentity
					&& IsGBufferLayoutSupported(Key.Material, bModelData) && Declaration)
				{
					const FMeshPassProcessorBatch Batch{Key.Material, *Factory, {Key.Rasterizer, Key.Depth, {}, bModelData},
						Key.Topology, {}, Item.Command->bSupportsGBuffer};
					if (TrySelectStaticCommand(ResolvedView, *Primitive, Item, Processor, Batch)) continue;
				}
				TraceMeshSelection(&ResolvedView, EMeshPipelinePass::GBuffer, "gbuffer_resolve");
				auto Pipeline = ResolveGBufferPipeline(*Item.Command, Declaration, bModelData);
				ResolvedView.Draws[Item.ResolvedIndex].bReady = ResolvedView.IsReady(Item) && bool(Pipeline);
				Ready = Pipeline && Ready;
				if (Pipeline) ResolvedView.Draws[Item.ResolvedIndex].AddPass(std::move(Pipeline));
			}
		});
		return Ready;
	}

} // namespace Durin
