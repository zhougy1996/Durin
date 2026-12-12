#include "Profiling/Profiling.h"
#include "Renderers/RenderStageTimings.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/SceneTextures.h"
#include "GPUScene.h"
#include "SceneInfo.h"
#include "Scene.h"
#include "Renderers/SceneRenderingService.h"
#include "RenderPipelineCreation.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/StaticMeshSectionResources.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MaterialBindingResolution.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialParameterCollection.h"

#include <typeinfo>
#include "RHI.h"
#include "RHICapabilities.h"

namespace Durin
{
	using namespace RendererPrivate;
	namespace
	{

		auto CanRetainSection(const FPreparedStaticMeshPrimitive* Primitive, const FPreparedStaticMeshDraw& Draw) -> bool
		{
			const auto* Binding = Primitive ? Primitive->CollectedBinding.get() : nullptr;
			return Binding && Primitive->StaticMeshes && Primitive->VertexDomain == EVertexDeformationDomain::Local
				&& Primitive->GeometryRecord && Primitive->GeometryRecord == Draw.Command->GeometryOwner
				&& Primitive->CollectedBinding == Primitive->GeometryRecord->GetBinding()
				&& Binding->Declaration && !Binding->Streams.empty() && typeid(*Binding) == typeid(FStaticMeshBatchBinding);
		}

		auto SelectStaticPipeline(FResolvedStaticMeshView& Resolved, const FPreparedStaticMeshView& Prepared,
			const FPreparedStaticMeshDraw& Draw, EMeshPipelinePass Pass, const FRenderResourceGeneration* Generation)
			-> std::shared_ptr<const FMeshPassPipeline>
		{
			if (!Generation && !IsMeshSelectionTraceEnabled()) return {};
			const auto* Primitive = Prepared.GetPrimitive(Draw);
			if (!Primitive || !Primitive->StaticMeshes || !Primitive->CollectedBinding) return {};
			const auto* Owner = Primitive->SceneInfo.Resolve();
			if (!Owner) return {};
			const auto& Key = Draw.Command->PipelineKey;
			const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
			const auto Description = Processor.DescribeMeshDraw(
				{Key.Rasterizer, Key.Depth, Key.ColorBlend, Pass == EMeshPipelinePass::GBuffer && Prepared.GBufferLayout == EGBufferLayout::WithModelData},
				Key.Topology, Draw.Command->Material.PlanningPassIdentity.ShaderMap.BlendMode,
				Key.Depth.CompareOp == ERHIDepthCompareOp::GreaterOrEqual);
			const FStaticMeshCommandVariant Variant{Pass, Description.Depth.CompareOp, Description.RenderTargets.NumColorRenderTargets};
			const auto Source = Owner->FindStaticCommandInfo(*Primitive->StaticMeshes, Draw.StaticMeshIndex, Variant,
				Primitive->CollectedBinding.get());
			if (IsMeshSelectionTraceEnabled())
			{
				if (!Resolved.CandidateSources) Resolved.CandidateSources.emplace();
				(*Resolved.CandidateSources)[{Draw.ResolvedIndex, Pass}] = Source;
			}
			if (!Generation || !Source) return {};
			auto Pipeline = Source->Storage->GetRetainedPipeline(*Source, *Generation);
			if (!Pipeline) return {};
			const auto& Cached = Pipeline->GetInitializer();
			if (Cached.Pass != Pass || !Cached.PipelineInitializer || Cached.Description != Description
				|| Cached.FactoryKey != Key.FactoryKey || Cached.LayoutKey != Key.LayoutKey
				|| !Cached.ShaderMap || Cached.ShaderMap.GetIdentity() != Draw.Command->Material.PlanningPassIdentity.ShaderMap)
				return {};
			const auto& Declaration = Primitive->CollectedBinding->Declaration;
			if (!Pipeline->MatchesVertexDeclaration(Declaration)) return {};
			if (Cached.VertexDeclaration != Declaration)
				TraceMeshSelection(&Resolved, Pass, "equivalent_declaration");
			return Pipeline;
		}

		void TraceCandidate(FResolvedStaticMeshView& Resolved, uint32 Index, EMeshPipelinePass Pass,
			const FCachedMeshDrawCommand& Existing)
		{
			const char* Event = "candidate_unobserved";
			if (const auto& Sources = Resolved.CandidateSources)
			{
				const auto Found = Sources->find({Index, Pass});
				if (Found != Sources->end())
					Event = Existing ? (Found->second == Existing.Info ? "candidate_match" : "candidate_mismatch")
						: (Found->second ? "candidate_rejected" : "candidate_absent");
			}
			TraceMeshSelection(&Resolved, Pass, Event);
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



	struct FStaticMeshRenderer::FState
	{

		uint64 ReleaseEpoch = 0;

		bool bPersistentDraws = true;
		bool bUseRetainedPipelines = false;
		FState()
		{
			const char* Setting = std::getenv("DURIN_MESH_DRAW_CACHE");
			bPersistentDraws = !Setting || std::string_view(Setting) != "off";
#if !DURIN_BUILD_SHIPPING
			bUseRetainedPipelines = Setting && std::string_view(Setting) == "early";
#endif
		}
		static auto VisitDrawPasses(FRHICommandListImmediate& Commands, FMeshDrawCommandBindingCache& BindingCache,
			const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView, auto&& Visit) -> bool;
		static auto MaterialPass(const FMeshPassPipeline& Pipeline) -> ESurfaceMaterialPass
		{ return Pipeline.GetInitializer().Pass == EMeshPipelinePass::ShadowDepth ? ESurfaceMaterialPass::MaskedShadow
			: Pipeline.GetInitializer().Pass == EMeshPipelinePass::GBuffer ? ESurfaceMaterialPass::GBuffer : ESurfaceMaterialPass::Forward; }
		struct FDrawCommandRelevancePacket
		{
			FResolvedStaticMeshView& Resolved;
			const FCachedMeshDrawCommandStorage* DrawLists;
			FSurfaceMaterialResources& Surfaces;
			const std::vector<FRHIUniformBufferRange>& GroupUniforms;
			const std::vector<std::vector<FRHIUniformBufferRange>>& GroupCollections;
			bool bSolid;
			bool bDirectStaticLookup;
			std::vector<std::pair<uint32, FMeshPassKey>> ProviderBuildRequests;

			// A static miss schedules scene publication. Only providers build into this view.
			auto AddCommandsForMesh(uint32 Index, const FPreparedStaticMeshDraw& Draw,
				const FPreparedStaticMeshPrimitive* Primitive) -> bool
			{
				auto& Record = Resolved.Draws[Draw.ResolvedIndex];
				Record.SelectedCachedCommands.clear();
				Record.bReusedAllCommands = false;
				const auto Owner = Primitive ? Primitive->SceneInfo.Resolve() : nullptr;
				if (!Resolved.IsReady(Draw) || !DrawLists || !Owner || !Primitive->GeometryRecord
					|| Primitive->VertexDomain != EVertexDeformationDomain::Local)
				{
					if (IsMeshSelectionTraceEnabled())
					{
						const char* Reason = !Resolved.IsReady(Draw) ? "unready" : !Primitive ? "no_primitive"
							: !DrawLists ? "no_scene" : "ineligible";
						for (const auto& [Key, Pipeline] : Record.Pipelines)
							TraceMeshSelection(&Resolved, Key.Pass, Reason);
					}
					return true;
				}

				const auto& Uniform = GroupUniforms[Draw.MaterialUniformIndex];
				bool AllHit = true;
				for (const auto& [Key, Pipeline] : Record.Pipelines)
				{
					if (!Pipeline) continue;
					const auto Pass = MaterialPass(*Pipeline);
					auto& Material = Resolved.MaterialUniforms[Draw.MaterialUniformIndex][Pass];
					FResolvedStaticMeshView::FMaterialUniform CachedMaterial;
					auto* OutMaterial = Material ? nullptr : &CachedMaterial;
					const bool Direct = bDirectStaticLookup && Primitive->StaticMeshes;
					const auto Existing = Direct
						? DrawLists->FindStaticCommand(*Owner, *Primitive, Draw, *Pipeline, Uniform.Buffer, OutMaterial)
						: DrawLists->FindCachedCommand(FCachedMeshDrawCommandStorage::MakeKey(Draw, *Primitive, *Pipeline, Uniform.Buffer),
							*Owner, OutMaterial, Primitive->CollectedBinding.get());
					if (Primitive->StaticMeshes && IsMeshSelectionTraceEnabled())
					{
						TraceMeshSelection(&Resolved, Key.Pass, Direct ? "static_direct" : "static_key");
						TraceCandidate(Resolved, Draw.ResolvedIndex, Key.Pass, Existing);
					}
					if (!Existing)
					{
						TraceMeshSelection(&Resolved, Key.Pass, Primitive->StaticMeshes ? "static_miss" : "provider_miss");
						if (!Primitive->StaticMeshes) ProviderBuildRequests.emplace_back(Index, Key);
						else if (bSolid && Uniform.Buffer) Owner->RequestStaticMeshUpdate();
						AllHit = false;
						continue;
					}
					Record.SelectedCachedCommands.emplace(Key, Existing);
					TraceMeshSelection(&Resolved, Key.Pass, Primitive->StaticMeshes ? "static_hit" : "provider_hit");
					if (Key.Pass == EMeshPipelinePass::ShadowDepth) ++Resolved.SelectedShadowCommands;
					if (Material) continue;
					TraceMeshSelection(&Resolved, Key.Pass, "group_refresh");
					Material = std::move(CachedMaterial);
					Material->CollectionUniforms = GroupCollections[Draw.MaterialUniformIndex];
					if (Uniform.Buffer) Material->Uniform = Uniform;
					if (!Surfaces.RefreshPassResources_RenderThread(Pass, Resolved.Environment,
						Resolved.DirectionalShadowTexture, Resolved.DirectionalShadowSampler, Material->Surface))
						return false;
				}
				Record.bReusedAllCommands = AllHit && !Record.SelectedCachedCommands.empty();
				return true;
			}
		};

		using FShaderMapPayload = FCachedMeshPassShaders;

		TRendererResourceSlotCache<
			FMeshShaderMapKey,
			FShaderMapPayload, FMaterialResourceCacheKeyHash>
			ShaderMaps{ERenderResourceGenerationDependency::Shader};
		TRendererResourceSlotCache<
			FMeshShaderMapKey,
			FShaderMapPayload, FMaterialResourceCacheKeyHash>
			ShadowShaderMaps{ERenderResourceGenerationDependency::Shader};
	};
	FStaticMeshRenderer::FStaticMeshRenderer(
		FRendererResourceCoordinator& InCoordinator,
		RendererPrivate::FSurfaceMaterialResources& InSurfaceMaterials
	)
		: Coordinator(InCoordinator)
		, SurfaceMaterials(InSurfaceMaterials)
		, State(std::make_unique<FState>())
	{
	}

	FStaticMeshRenderer::~FStaticMeshRenderer() = default;

	auto FStaticMeshRenderer::EnsureMaterialSamplers_RenderThread(
		const FMaterialRenderData& Material
	) -> bool
	{
		return SurfaceMaterials.Ensure_RenderThread(
			Material, ESurfaceMaterialPass::GBuffer);
	}

	auto FStaticMeshRenderer::PrepareResources_RenderThread(FRHICommandListImmediate& CommandList,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView,
		FStaticMeshSectionResourceContext* ResourceContext) -> FGeometryResolutionResult
	{
		check(IsInRenderingThread());
		checkf(!CommandList.IsInsideRenderPass(), "StaticMesh resource preparation must occur before the scene render pass.");
		TraceMeshView(&ResolvedView, "receiver");
		ResolvedView.CandidateSources.reset();
		ResolvedView.Draws.assign(PreparedView.GetNumSections(), {});
		ResolvedView.FallbackPrimitiveUniforms.clear();
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.ViewUniforms = {};
		ResolvedView.Observations.PrimitiveUniformUploads = 0;
		ResolvedView.Observations.MaterialUniformUploads = 0;
		ResolvedView.Observations.ResourcePreparationAttemptedDraws =
			PreparedView.GetNumSections();
		ForEachBasePassBucket(PreparedView, [this, &PreparedView, &ResolvedView,
												ResourceContext](const auto& Bucket, EMeshBasePass) {
			for (const FPreparedStaticMeshDraw& Item : Bucket)
			{
				auto& Record = ResolvedView.Draws[Item.ResolvedIndex];
				const auto Pass = Item.Command->PipelinePass;
				const bool bDepthReady = Pass == EMeshPipelinePass::SingleLayerWater &&
					PrepareSectionResources_RenderThread(PreparedView, ResolvedView, Item, EMeshPipelinePass::SingleLayerWaterDepth, ResourceContext);
				const bool bReady = PrepareSectionResources_RenderThread(PreparedView, ResolvedView, Item, Pass, ResourceContext) || bDepthReady;
				Record.bReady = bReady;
				ResolvedView.Observations.ResourcePreparationSuccessfulDraws +=
					bReady ? 1u : 0u;
			}
		});
		return FinalizeResourcePreparation(ResolvedView);
	}

	auto FStaticMeshRenderer::PrepareShadowResources_RenderThread(FRHICommandListImmediate& CommandList,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView,
		FStaticMeshSectionResourceContext* ResourceContext) -> FGeometryResolutionResult
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		check(PreparedView.Translucent.empty());
		TraceMeshView(&ResolvedView, "cascade");
		ResolvedView.CandidateSources.reset();
		ResolvedView.Draws.assign(PreparedView.GetNumSections(), {});
		ResolvedView.FallbackPrimitiveUniforms.clear();
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.ViewUniforms = {};
		ResolvedView.Observations.PrimitiveUniformUploads = 0;
		ResolvedView.Observations.MaterialUniformUploads = 0;
		ResolvedView.Observations.ResourcePreparationAttemptedDraws =
			PreparedView.GetNumSections();
		ForEachShadowBucket(PreparedView, [this, &PreparedView, &ResolvedView, ResourceContext](const auto& Bucket) {
			for (const FPreparedStaticMeshDraw& Draw : Bucket)
			{
				auto& Record = ResolvedView.Draws[Draw.ResolvedIndex];
				const bool bReady = PrepareSectionResources_RenderThread(
					PreparedView, ResolvedView, Draw, EMeshPipelinePass::ShadowDepth, ResourceContext);
				Record.bReady = bReady;
				ResolvedView.Observations.ResourcePreparationSuccessfulDraws +=
					bReady ? 1u : 0u;
			}
		});
		return FinalizeResourcePreparation(ResolvedView);
	}

	// Only renderer-owned ordinary StaticMesh capture may reuse stable resources.
	// Published local geometry alone does not opt dynamic providers into this path.
	auto FStaticMeshRenderer::PrepareSectionResources_RenderThread(const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved,
		const FPreparedStaticMeshDraw& Draw, EMeshPipelinePass Pass,
		FStaticMeshSectionResourceContext* ResourceContext) -> bool
	{
		TraceMeshSelection(&Resolved, Pass, "section");
		auto& Record = Resolved.Draws[Draw.ResolvedIndex];
		const auto* Primitive = Prepared.GetPrimitive(Draw);
		const bool bRetained = ResourceContext && CanRetainSection(Primitive, Draw);
		FStaticMeshSectionResourceContext::FKey Key{};
		FRenderResourceGeneration Generation;
		if (bRetained) Generation = Coordinator.GetGeneration_RenderThread();
		std::shared_ptr<const FMeshPassPipeline> Pipeline;
		if (Pass != EMeshPipelinePass::GBuffer)
			Pipeline = SelectStaticPipeline(Resolved, Prepared, Draw, Pass,
				bRetained && State->bUseRetainedPipelines ? &Generation : nullptr);
		uint64 ReleaseEpoch = 0;
		if (bRetained)
		{
			ReleaseEpoch = State->ReleaseEpoch;
			ResourceContext->Synchronize(
				this, Generation, ReleaseEpoch, SurfaceMaterials.GetResourceRevision_RenderThread());
			Key = {Draw.Command.get(), Pass};
			if (const auto Found = ResourceContext->Entries.find(Key); Found != ResourceContext->Entries.end())
			{
				if (Found->second.Pipeline) Record.Pipelines[Found->second.Pipeline->GetPassKey()] = Found->second.Pipeline;
				return true;
			}
		}
		if (!Primitive) return false;
		if (Pass == EMeshPipelinePass::GBuffer)
		{
			// The GBuffer pipeline also needs the attachment layout selected for the view.
			if (!IsPreparedMaterialReady(Draw.Command->Material, "StaticMeshMaterialBinding")
				|| !EnsureMaterialSamplers_RenderThread(Draw.Command->Material)) return false;
		}
		else
		{
			const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
			TraceMeshSelection(&Resolved, Pass, Pipeline ? "retained_pipeline" : "section_fallback");
			if (!EnsureSectionResources_RenderThread(*Primitive, Draw, Pipeline, Processor)) return false;
			if (Pipeline) Record.Pipelines[{Pass}] = Pipeline;
		}

		if (bRetained && Generation == Coordinator.GetGeneration_RenderThread() && ReleaseEpoch == State->ReleaseEpoch)
		{
			// Ensure may have created a sampler or evicted another material's slot.
			ResourceContext->Synchronize(
				this, Generation, ReleaseEpoch, SurfaceMaterials.GetResourceRevision_RenderThread());
			ResourceContext->Entries.emplace(Key, FStaticMeshSectionResourceContext::FEntry{Draw.Command, std::move(Pipeline)});
		}
		return true;
	}

	auto FStaticMeshRenderer::RecordShadow(FRHICommandList& CommandList,
		FResolvedStaticMeshView& ResolvedView, const FInstanceCullingDrawParams* PassParameters) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RecordShadow");
		check(CommandList.IsInsideRenderPass());
		FMeshDrawCommandStateCache BindingGroup;
		auto& Observations = ResolvedView.Observations;
		Observations.bRecordedOnWorker = !IsInRenderingThread();
		const auto& Pass = std::as_const(ResolvedView).GetMeshDrawCommandPass({EMeshPipelinePass::ShadowDepth});
		const auto Result = Pass.Draw(CommandList, {.PassParameters = PassParameters}, &BindingGroup);
		Observations.AttemptedDraws += Result.Attempted;
		Observations.SuccessfulDraws += Result.Successful;
		Observations.RejectedDraws += Result.Rejected;
		Observations.NativeDrawSubmissions = Result.NativeSubmissions;
		check(Observations.AttemptedDraws == Observations.SuccessfulDraws + Observations.RejectedDraws);
	}
	auto FStaticMeshRenderer::EnsureSectionResources_RenderThread(
		const FPreparedStaticMeshPrimitive& Primitive,
		const FPreparedStaticMeshDraw& Item,
		std::shared_ptr<const FMeshPassPipeline>& InOutPipeline,
		const FMeshPassProcessor& Processor
	) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.EnsureSectionResources");
		const auto Pass = Processor.GetPass();
		const bool bShadowDepth = Pass == EMeshPipelinePass::ShadowDepth;
		RendererPrivate::FRenderStageTimings Timings(false, bShadowDepth ? "ShadowSection" : "MeshSection",
			bShadowDepth && GRenderFrameCounterRenderThread <= 5 ? 0.25 : 20.0);
		auto Pipeline = std::move(InOutPipeline);
		check(IsInRenderingThread());
		if (Primitive.CollectedBinding == nullptr)
		{
			return false;
		}
		const FMaterialRenderData& Material = Item.Command->Material;
		const FVertexFactoryInputBinding& VertexFactory = *Primitive.CollectedBinding;
		const auto Factory = FindMeshVertexFactory(Item.Command->PipelineKey.FactoryKey);
		if (!Factory || Factory->GetLayoutKey() != Item.Command->PipelineKey.LayoutKey) return false;
		const FMeshPassProcessorBatch Batch{Material.PlanningPassIdentity, *Factory,
			{Item.Command->PipelineKey.Rasterizer, Item.Command->PipelineKey.Depth, Item.Command->PipelineKey.ColorBlend},
			Item.Command->PipelineKey.Topology, {}, Item.Command->bSupportsGBuffer,
			Item.Command->PipelineKey.Depth.CompareOp == ERHIDepthCompareOp::GreaterOrEqual};

		if (!Processor.ShouldDrawBatch(Batch)) return true;
		if (!IsPreparedMaterialReady(Material, bShadowDepth ? "StaticMeshShadowMaterialBinding" : "StaticMeshMaterialBinding")) return false;

		if (Pipeline)
		{
			// Load preparation still owns native PSO completion for retained pipelines.
			if (!Processor.PrecachePipelineIfRequested(*Pipeline->GetInitializer().PipelineInitializer)) return false;
		}
		else
		{
			using FShaderMapResult =
				TRenderResourceCreateResult<FState::FShaderMapPayload>;
			const FMeshShaderMapKey ShaderMapKey{
				.Material = Material.PlanningPassIdentity.ShaderMap,
				.VertexDomain = Primitive.VertexDomain,
				.FactoryKey = Item.Command->PipelineKey.FactoryKey, .LayoutKey = Item.Command->PipelineKey.LayoutKey,
				.FragmentPass = Pass == EMeshPipelinePass::SingleLayerWater || Pass == EMeshPipelinePass::SingleLayerWaterDepth
					? Pass : EMeshPipelinePass::Forward
			};
			Timings.Next("ShaderMapCache");
			auto& ShaderMapCache = bShadowDepth ? State->ShadowShaderMaps : State->ShaderMaps;
			auto& ShaderMapEntry = ShaderMapCache.FindOrAddBounded(
				ShaderMapKey, MaterialShaderMapCacheEntryBudget, MaterialShaderMapCacheByteBudget);
			Timings.Next("PrepareShaders");
			FState::FShaderMapPayload* ShaderMapPayload =
				ShaderMapEntry.Slot.Resolve(
					Coordinator.GetGeneration_RenderThread(),
					[this, &Material, &Processor, &Batch, bShadowDepth]() -> FShaderMapResult {
						FState::FShaderMapPayload Candidate;
						FShaderCompileOptions Options;

						const auto Result = Processor.PrepareShaders(Batch, Material.ShaderMap, Options, Candidate);
						if (Profiling::AreStartupDiagnosticsEnabled() && bShadowDepth && GRenderFrameCounterRenderThread <= 5)
							DURIN_DEBUG("Shadow shader preparation: frame={} | program={} | status={}",
								GRenderFrameCounterRenderThread, Material.PlanningPassIdentity.ShaderMap.ProgramIdentity.ToString(),
								static_cast<uint32>(Result.Status));
						if (Result.Status == ERenderResourceAvailability::Pending) return FShaderMapResult::Pending();
						if (Result.Status == ERenderResourceAvailability::Canceled) return FShaderMapResult::Canceled();
						if (!Result) return FShaderMapResult::Failure(MakeRendererResourceCreateError(
							Result, "StaticMeshShaderMap",
							GetIdentityText(Material.PlanningPassIdentity.ShaderMap)));
						return FShaderMapResult::Success(std::move(Candidate));
					},
					ReportRendererResourceCreateDiagnostic
				);
			if (ShaderMapPayload == nullptr)
			{
				return false;
			}

			Timings.Next("PreparePipeline");
			Pipeline = Processor.ResolvePipeline(Batch, *ShaderMapPayload, VertexFactory.Declaration);
			if (!Pipeline) return false;
		}
		Timings.Next("SurfaceMaterial");
		const ESurfaceMaterialPass SurfacePass = bShadowDepth
			? (Item.Command->PipelineKey.Material.ShaderMap.BlendMode
					== EMaterialBlendMode::Masked
				? ESurfaceMaterialPass::MaskedShadow
				: ESurfaceMaterialPass::OpaqueShadow)
			: ESurfaceMaterialPass::Forward;
		if (!SurfaceMaterials.Ensure_RenderThread(Material, SurfacePass)) return false;
		InOutPipeline = std::move(Pipeline);
		return true;
	}

	auto FStaticMeshRenderer::SupportsPersistentDraws() const -> bool { return State->bPersistentDraws; }

	namespace
	{
		auto PrepareCollectionUniforms(FRHICommandListImmediate& CommandList, FScene* Scene, const FMaterialRenderData& Material,
			std::map<const FUniformBuffer*, FRHIUniformBufferRange>& CollectionUniforms, std::vector<FRHIUniformBufferRange>& Ranges) -> bool
		{
			const auto& Program = Material.ShaderMap;
			if (!Program) return true;
			for (const auto& Required : Material.GetActiveCollections())
			{
				const auto Snapshot = Scene ? Scene->GetMaterialParameterCollection_RenderThread(Required.CollectionId) : nullptr;
				if (Snapshot && !Snapshot->Layout.HasCompatibleSchema(Required)) return false;
				const FByteView Payload = Snapshot ? FByteView(Snapshot->Payload) : FByteView(Required.DefaultPayload);
				if (Payload.size() != Required.UniformLayout.UniformPayloadSize) return false;
				const auto& Cache = Material.UniformExpressionCache;
				FUniformBuffer* Buffer;
				if (Snapshot)
				{
					auto& Owned = Scene->ParameterCollectionUniformBuffers[Required.CollectionId];
					if (!Owned) Owned = FUniformBuffer::Create();
					Buffer = Owned.get();
				}
				else Buffer = &Cache->GetParameterCollectionUniformBuffer(Material.CollectionBindings, Required.CollectionId);
				auto Local = CollectionUniforms.find(Buffer);
				if (Local == CollectionUniforms.end())
				{
					const bool Uniform = Buffer->Update(CommandList, Payload);
					if (!Uniform) return false;
					Local = CollectionUniforms.emplace(Buffer, Buffer->GetRange()).first;
				}
				Ranges.push_back(Local->second);
			}
			return true;
		}

		auto GetGBufferPipeline(FGBufferRenderer& GBuffer, const FPreparedStaticMeshPrimitive& Primitive,
			const FPreparedStaticMeshDraw& Draw, bool bModelData) -> std::shared_ptr<const FMeshPassPipeline>
		{
			const auto Declaration = ResolveMeshVertexDeclaration(Primitive, Draw);
			if (!Declaration) return {};
			const auto& Key = Draw.Command->PipelineKey;
			return GBuffer.EnsurePipeline_RenderThread({.Material = Key.Material, .ShaderMap = Draw.Command->Material.ShaderMap,
				.Rasterizer = Key.Rasterizer, .Depth = Key.Depth, .VertexDeclaration = Declaration, .FactoryKey = Key.FactoryKey,
				.LayoutKey = Key.LayoutKey, .Topology = Key.Topology, .bModelData = bModelData});
		}
	}

	namespace RendererPrivate
	{
		struct FStaticMeshCommandBuildContext
		{
			struct FMaterialGroup
			{
				uint32 Index;
				FResolvedStaticMeshView::FMaterialUniform Uniforms;
				bool bPrepared = false;
			};
			using FMaterialKey = std::tuple<uint64, const FUniformExpressionCache*, const FMaterialShaderMap*>;
			std::map<FMaterialKey, FMaterialGroup> MaterialGroups;
			FRHICommandListImmediate& Commands;
			FScene& Scene;
			FStaticMeshRenderer& Renderer;
			FGBufferRenderer& GBuffer;
			FCachedMeshDrawCommandStorage& Storage;
			FStaticMeshBatchCaptureContext& MaterialCapture;
			std::map<const FUniformBuffer*, FRHIUniformBufferRange> CollectionUniforms;
			FPrimitiveSceneInfo* Primitive = nullptr;
			uint32 NextBindingIndex = 0;

			auto GetMaterialGroup(const FMaterialRenderData& Material,
				FSurfaceMaterialResources& Surfaces) -> FMaterialGroup*
			{
				const auto& Cache = Material.UniformExpressionCache;
				const FMaterialKey Key{Material.Representation.GetRecordId(), Cache.get(), Material.ShaderMap.get()};
				if (const auto It = MaterialGroups.find(Key); It != MaterialGroups.end()) return &It->second;

				FMaterialGroup Group{static_cast<uint32>(MaterialGroups.size())};
				auto& Ranges = Group.Uniforms.CollectionUniforms;
				if (!PrepareCollectionUniforms(Commands, &Scene, Material, CollectionUniforms, Ranges)) return nullptr;
				if (!Material.Representation.GetUniformPayload().empty())
				{
					if (!Surfaces.UpdateUniformExpressionCache_RenderThread(Commands, Material, Ranges)) return nullptr;
					Group.Uniforms.Uniform = Cache->GetRetainedUniformRange();
				}
				return &MaterialGroups.emplace(Key, std::move(Group)).first->second;
			}
		};
	}

	auto FPrimitiveSceneInfo::CacheMeshDrawCommands(FScene* Scene, std::span<FPrimitiveSceneInfo* const> SceneInfos,
		FSceneRenderingService& Service) -> void
	{
		if (SceneInfos.empty() || !Service.StaticMeshRenderer.SupportsPersistentDraws()) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CacheStaticMeshDrawCommands");
		auto& Commands = FRHICommandListImmediate::Get();
		const auto Config = Service.GetPreparationConfig_RenderThread(Scene->GetFeatureLevel());
		// Hidden primitives may enqueue shader work without blocking the current view.
		FRenderPipelinePreparationBatch SceneBatch(false);
		FStaticMeshBatchCaptureContext MaterialCapture;
		auto& Storage = Scene->GetCachedMeshDrawCommands(Commands, Service.StaticMeshRenderer.Coordinator.GetGeneration_RenderThread());
		for (const auto Pass : FPassProcessorManager::GetRegisteredPasses(EShadingPath::Deferred))
		{
			if (!EnumHasAnyFlags(FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass), EMeshPassFlags::CachedMeshCommands)) continue;
			FStaticMeshCommandBuildContext BuildContext{.Commands = Commands, .Scene = *Scene, .Renderer = Service.StaticMeshRenderer,
				.GBuffer = Service.GBufferRenderer, .Storage = Storage, .MaterialCapture = MaterialCapture};
			FMeshDrawCommandBindingCache Bindings;
			FCachedPassMeshDrawListContext DrawListContext(Storage, {Pass}, Bindings, &BuildContext);
			auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass, &DrawListContext);
			if (!Processor->IsEnabled(Config)) continue;
			for (auto* Primitive : SceneInfos)
			{
				const auto& List = Primitive->GetStaticMeshes();
				if (!List) continue;
				BuildContext.Primitive = Primitive;
				require(List->Meshes.size() <= INT32_MAX);
				for (int32 MeshIndex = 0; MeshIndex < static_cast<int32>(List->Meshes.size()); ++MeshIndex)
					Processor->AddMeshBatch(List->Meshes[MeshIndex], ~uint64(0), &Primitive->GetProxy(), MeshIndex);
			}
		}
		if (SceneBatch.HasPending())
			for (auto* Primitive : SceneInfos) Primitive->RequestStaticMeshUpdate();
	}

	auto FMeshPassProcessor::AddMeshBatch(const FMeshBatch& MeshBatch, uint64 BatchElementMask,
		const FPrimitiveSceneProxy* PrimitiveSceneProxy, int32 StaticMeshId) -> void
	{
		if (MeshBatch.bUseForMaterial)
			ProcessStaticMeshBatch(MeshBatch, BatchElementMask, PrimitiveSceneProxy, StaticMeshId, EMeshCollectionPurpose::Receiver);
	}

	auto FMeshPassProcessor::ProcessStaticMeshBatch(const FMeshBatch& MeshBatch, uint64 BatchElementMask,
		const FPrimitiveSceneProxy* PrimitiveSceneProxy, int32 StaticMeshId, EMeshCollectionPurpose Purpose) const -> void
	{
		check(DrawListContext && DrawListContext->StaticContext);
		auto& Context = *DrawListContext->StaticContext;
		auto& Owner = *Context.Primitive;
		const auto& List = Owner.GetStaticMeshes();
		check(PrimitiveSceneProxy == &Owner.GetProxy() && List);
		if (StaticMeshId == INDEX_NONE)
		{
			const auto Mesh = std::ranges::find_if(List->Meshes, [&](const FStaticMeshBatch& Entry) { return &Entry == &MeshBatch; });
			if (Mesh == List->Meshes.end()) return;
			StaticMeshId = static_cast<int32>(Mesh - List->Meshes.begin());
		}
		check(StaticMeshId >= 0 && &List->Meshes.at(StaticMeshId) == &MeshBatch);
		const bool bShadow = Purpose == EMeshCollectionPurpose::Shadow;
		const bool bGBuffer = GetVertexFactoryPass() == MaterialMeshPassGBuffer;
		// Retained sections and the unified shadow batch each expose one local element.
		if (!(BatchElementMask & 1) || !PrimitiveSceneProxy->GetRenderParticipation().IsRelevant(Purpose)) return;
		const auto& Transform = PrimitiveSceneProxy->GetPrimitiveSceneTransform();
		const auto Batch = List->Meshes[StaticMeshId].CaptureMeshBatch(Owner, Context.MaterialCapture);
		if (!Transform.bValid || FMeshBatchCollector(Purpose).Validate(Batch, &Transform) != EGeometrySubmissionOutcome::Submitted) return;
		const auto Element = Batch.GetElement(0);
		const auto Binding = std::dynamic_pointer_cast<const FVertexFactoryInputBinding>(Batch.Binding);
		const auto Factory = FindMeshVertexFactory(Batch.FactoryKey);
		if (!Binding || !Binding->Declaration || Binding->Streams.empty() || !Factory || Factory->GetLayoutKey() != Batch.LayoutKey
			|| !SupportsVertexFactory(*Factory) || !Factory->Supports(GetVertexFactoryPass(), Element.Draw)) return;
		const bool bSupportsGBuffer = Factory->Supports(MaterialMeshPassGBuffer, Element.Draw) && Factory->GetShaderType(MaterialMeshPassGBuffer);
		const auto* Selected = SelectMaterial(Element.Material, Batch.MaterialRenderProxy.GetReference(), *Factory,
			PrimitiveSceneProxy->GetFeatureLevel(), bSupportsGBuffer);
		if (!Selected || !IsMeshRelevant(Selected->PlanningPassIdentity, PrimitiveSceneProxy->GetRenderParticipation(), bSupportsGBuffer)
			|| !std::isfinite(Selected->PlanningPassIdentity.ShaderMap.OpacityMaskThreshold)) return;
		const auto& Material = *Selected;

		auto& Renderer = Context.Renderer;
		FPreparedStaticMeshPrimitive Primitive{.CustomPrimitiveData = Batch.CustomPrimitiveData, .CustomInstanceData = Batch.CustomInstanceData,
			.PrimitiveId = Batch.PrimitiveId, .BatchId = Batch.BatchId, .PrimitiveIdMode = Batch.PrimitiveIdMode,
			.PersistentPrimitiveIndex = Owner.GetPersistentIndex(), .InstanceSceneDataId = Batch.InstanceSceneDataId,
			.RequestedLODIndex = Batch.RequestedLOD, .SelectedLODIndex = Batch.SelectedLOD, .CollectedBinding = Binding,
			.GeometryRecord = Batch.GeometryRecord, .WorldBounds = Batch.WorldBounds, .LocalToWorld = Batch.LocalToWorld,
			.NormalToWorld = Transform.NormalToWorld, .WorldToLocal = Transform.WorldToLocal, .BoundsCenter = Batch.WorldBounds.GetCenter(),
			.StaticMeshes = List, .SceneInfo = Owner.GetSceneInfoRef()};
		auto Description = std::make_shared<FMeshDrawDescription>();
		Description->Material = Material;
		Description->PipelinePass = GetPass();
		Description->GeometryOwner = Batch.GeometryRecord;
		Description->SectionIndex = Element.ElementId;
		Description->Geometry = Element.Draw;
		Description->Vertices = Element.Vertices;
		Description->Indices = Element.Indices;
		Description->MaterialSlotIndex = Element.MaterialSlotIndex;
		Description->bSupportsGBuffer = bSupportsGBuffer;
		auto& PipelineKey = Description->PipelineKey;
		PipelineKey.Material = Material.PlanningPassIdentity;
		PipelineKey.FactoryKey = Batch.FactoryKey;
		PipelineKey.LayoutKey = Batch.LayoutKey;
		PipelineKey.VertexDeclaration = Binding->Declaration;
		PipelineKey.Topology = Element.Draw.Topology;
		auto* Group = Context.GetMaterialGroup(Material, Renderer.SurfaceMaterials);
		if (!Group) return;
		auto& Uniforms = Group->Uniforms;
		FPreparedStaticMeshDraw Draw{.Command = Description, .StaticMeshIndex = static_cast<uint32>(StaticMeshId),
			.PrimitiveIndex = Context.NextBindingIndex++, .MaterialUniformIndex = Group->Index};
		FRHIUniformBufferRange PrimitiveUniform;
		if (!Factory->SupportsGPUScene())
		{
			const auto Parameters = BuildFallbackPrimitiveUniform(Primitive);
			auto& Buffer = Owner.GetPrimitiveUniformBuffer(Batch.BatchId);
			if (!Buffer.Update(Context.Commands, std::as_bytes(std::span(&Parameters, 1)))) return;
			PrimitiveUniform = Buffer.GetRange();
		}
		if (bGBuffer && !Renderer.EnsureMaterialSamplers_RenderThread(Material)) return;
		const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		const bool bSupportsModelData = bGBuffer && Caps && Caps->MaxColorAttachments >= 5;
		for (const bool bReversedZ : {false, true})
		{
			if (bShadow && bReversedZ) break;
			const auto State = MakeMeshPipelineState(Material.PlanningPassIdentity, {.bReverseCulling = Transform.Determinant < 0, .bReversedZ = bReversedZ});
			PipelineKey.Rasterizer = State.Rasterizer;
			PipelineKey.Depth = State.Depth;
			PipelineKey.ColorBlend = State.ColorBlend;
			for (const bool bModelData : {false, true})
			{
				if (bModelData && !bSupportsModelData) break;
				std::shared_ptr<const FMeshPassPipeline> Pipeline;
				if (bGBuffer) Pipeline = GetGBufferPipeline(Context.GBuffer, Primitive, Draw, bModelData);
				else Renderer.EnsureSectionResources_RenderThread(Primitive, Draw, Pipeline, *this);
				if (!Pipeline) continue;
				if (Context.Storage.FindCachedCommand(FCachedMeshDrawCommandStorage::MakeKey(Draw, Primitive, *Pipeline, Uniforms.Uniform.Buffer), Owner, nullptr, Binding.get())) continue;
				if (!Group->bPrepared)
				{
					FPreparedSurfaceMaterial Surface;
					if (!Renderer.SurfaceMaterials.Prepare_RenderThread(Context.Commands, Material, FStaticMeshRenderer::FState::MaterialPass(*Pipeline),
						{}, nullptr, nullptr, Surface, Uniforms.Uniform) || !Uniforms.Uniform.Buffer) return;
					Group->bPrepared = true;
					Uniforms.Surface = std::move(Surface.Surface);
					Uniforms.Uniform = Surface.Uniform;
				}
				FMeshDrawCommandBuildInput Input{Context.Commands, Primitive, Draw, Pipeline, Uniforms, PrimitiveUniform};
				const auto Built = BuildMeshDrawCommands(MakeMeshPassProcessorBatch(Input, *Factory), Input);
				if (!Built && Built.Status == EShaderBuildStatus::Error)
					DURIN_ERROR("Static mesh command cache build failed: pass={}, error={}", static_cast<uint8>(GetPass()), Built.Error);
			}
		}
	}

	auto FStaticMeshRenderer::CheckDrawCommands_RenderThread(FRHICommandListImmediate& Commands, FScene* Scene,
		const FSceneView& View, const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved) -> FCommandPreparationResult
	{
		TraceMeshView(&Resolved, "check");
		FMeshDrawCommandBindingCache BindingCache;
		const auto Uniforms = PrepareUniforms_RenderThread(Commands, Scene, View, Prepared, Resolved, BindingCache);
		return {Uniforms, Uniforms != EUniformPreparation::Failed
			&& CheckDrawResources_RenderThread(Commands, BindingCache, Prepared, Resolved)};
	}

	auto FStaticMeshRenderer::BindDrawCommands_RenderThread(FRHICommandListImmediate& Commands, FScene* Scene,
		const FSceneView& View, const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved, EGPUSceneBindingSource BindingSource, const FRHIUniformBufferRange& Lighting, FRHIStorageBufferRange LocalLights) -> FCommandPreparationResult
	{
		TraceMeshView(&Resolved, "bind");
		FMeshDrawCommandBindingCache BindingCache;
		const auto Uniforms = PrepareUniforms_RenderThread(Commands, Scene, View, Prepared, Resolved, BindingCache);
		return {Uniforms, Uniforms != EUniformPreparation::Failed
			&& BindDrawPasses_RenderThread(Commands, BindingCache, Prepared, Resolved, BindingSource, Lighting, LocalLights)};
	}

	auto FStaticMeshRenderer::PrepareUniforms_RenderThread(FRHICommandListImmediate& CommandList,
		FScene* Scene, const FSceneView& View, const FPreparedStaticMeshView& PreparedView,
		FResolvedStaticMeshView& ResolvedView, FMeshDrawCommandBindingCache& BindingCache) -> EUniformPreparation
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareMeshUniformGroups");
		TraceMeshView(&ResolvedView, "groups", PreparedView.MaterialUniformGroups.size());
		check(!CommandList.IsInsideRenderPass());
		const auto Generation = Coordinator.GetGeneration_RenderThread();
		const FCachedMeshDrawCommandStorage* CachedDrawLists = nullptr;
		if (Scene)
		{
			Scene->GPUScene->UpdateCPUData();
			ResolvedView.GPUScene = Scene->GPUScene.get();
			CachedDrawLists = &Scene->GetCachedMeshDrawCommands(CommandList, Generation);
		}
		ResolvedView.FallbackPrimitiveUniforms.clear();
		ResolvedView.SelectedShadowCommands = 0;
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.MaterialUniforms.resize(PreparedView.MaterialUniformGroups.size());
		if (PreparedView.RenderFrame != GRenderFrameCounterRenderThread) return EUniformPreparation::Failed;
		ResolvedView.Observations.SurfaceMaterialPreparations = 0;
		constexpr std::array MaterialPasses{ESurfaceMaterialPass::Forward, ESurfaceMaterialPass::GBuffer, ESurfaceMaterialPass::MaskedShadow};
		constexpr auto PassBit = [](ESurfaceMaterialPass Pass) { return 1u << static_cast<uint32>(Pass); };
		std::vector<uint32> Requests(PreparedView.MaterialUniformGroups.size());
		std::vector<std::vector<FRHIUniformBufferRange>> GroupCollections(PreparedView.MaterialUniformGroups.size());
		std::map<const FUniformBuffer*, FRHIUniformBufferRange> CollectionUniforms;
		ForEachBasePassBucket(PreparedView, [&](const auto& Bucket, EMeshBasePass) {
			for (const auto& Draw : Bucket)
			{
				if (!ResolvedView.IsReady(Draw)) continue;
				auto& Required = Requests[Draw.MaterialUniformIndex];
				for (const auto& [Key, Pipeline] : ResolvedView.Draws[Draw.ResolvedIndex].Pipelines)
					if (Pipeline) Required |= PassBit(FState::MaterialPass(*Pipeline));
			}
		});
		auto Result = EUniformPreparation::Complete;
		auto RejectGroup = [&](uint32 Group) {
			Result = EUniformPreparation::Partial;
			Requests[Group] = 0;
			for (uint32 Index = 0; Index < PreparedView.GetNumSections(); ++Index)
			{
				const auto& Draw = PreparedView.GetDraw(Index);
				if (Draw.MaterialUniformIndex == Group) ResolvedView.Draws[Draw.ResolvedIndex].bReady = false;
			}
		};
		// Resolve world values and program defaults before selecting cached commands.
		for (uint32 Group = 0; Group < Requests.size(); ++Group)
		{
			if (!Requests[Group]) continue;
			const auto& Draw = PreparedView.GetDraw(PreparedView.MaterialUniformGroups[Group].RepresentativeDraw);
			const auto Program = Draw.Command->Material.ShaderMap;
			if (!Program) continue;
			if (!PrepareCollectionUniforms(CommandList, Scene, Draw.Command->Material, CollectionUniforms, GroupCollections[Group]))
			{
				DURIN_ERROR("Material collection uniform preparation failed for group {}", Group);
				RejectGroup(Group);
			}
		}
		std::vector<FRHIUniformBufferRange> GroupUniforms(Requests.size());
		for (uint32 Group = 0; Group < Requests.size(); ++Group)
		{
			if (!Requests[Group]) continue;
			const auto& Material = PreparedView.GetDraw(PreparedView.MaterialUniformGroups[Group].RepresentativeDraw).Command->Material;
			if (Material.Representation.GetUniformPayload().empty()) continue;
			const auto& Cache = Material.UniformExpressionCache;
			// A current representation has identical bytes, but collection buffers may still change.
			const bool Changed = !Cache->IsUpToDate(Material.Representation) && (!Cache->UniformBuffer
				|| !std::ranges::equal(Cache->UniformBuffer->GetData(), Material.Representation.GetUniformPayload()));
			if (!IsPreparedMaterialReady(Material, "StaticMeshUniform") || !SurfaceMaterials.UpdateUniformExpressionCache_RenderThread(CommandList, Material, GroupCollections[Group]))
			{
				RejectGroup(Group);
				continue;
			}
			if (Changed) ++ResolvedView.Observations.MaterialUniformUploads;
			GroupUniforms[Group] = Cache->GetRetainedUniformRange();
		}
		FState::FDrawCommandRelevancePacket Packet{ResolvedView, State->bPersistentDraws ? CachedDrawLists : nullptr,
			SurfaceMaterials, GroupUniforms, GroupCollections, View.Settings.Mode.RasterMode == ERasterMode::Solid,
			State->bUseRetainedPipelines, {}};
		for (uint32 Index = 0; Index < PreparedView.GetNumSections(); ++Index)
		{
			const auto& Draw = PreparedView.GetDraw(Index);
			if (!Packet.AddCommandsForMesh(Index, Draw, PreparedView.GetPrimitive(Draw)))
				RejectGroup(Draw.MaterialUniformIndex);
		}
		std::vector<bool> NeededPrimitives(PreparedView.Primitives.size());
		for (uint32 DrawIndex = 0; DrawIndex < PreparedView.GetNumSections(); ++DrawIndex)
		{
			const auto& Draw = PreparedView.GetDraw(DrawIndex);
			if (!ResolvedView.IsReady(Draw) || !Draw.Command) continue;
			const auto Factory = FindMeshVertexFactory(Draw.Command->PipelineKey.FactoryKey);
			if (!Factory || !Factory->SupportsGPUScene()) NeededPrimitives[Draw.PrimitiveIndex] = true;
		}
		for (uint32 Index = 0; Index < PreparedView.Primitives.size(); ++Index)
		{
			if (!NeededPrimitives[Index]) continue;
			const auto& Primitive = PreparedView.Primitives[Index];
			const auto Uniform = BuildFallbackPrimitiveUniform(Primitive);
			FRHIUniformBufferRange Range;
			if (State->bPersistentDraws && Primitive.SceneInfo.Resolve())
			{
				auto& Buffer = Primitive.SceneInfo.Resolve()->GetPrimitiveUniformBuffer(Primitive.BatchId);
				const bool Changed = !std::ranges::equal(Buffer.GetData(), std::as_bytes(std::span(&Uniform, 1)));
				if (Buffer.Update(CommandList, std::as_bytes(std::span(&Uniform, 1))))
				{
					if (Changed) ++ResolvedView.Observations.PrimitiveUniformUploads;
					else ++ResolvedView.Observations.PrimitiveUniformReuses;
					Range = Buffer.GetRange();
				}
			}
			else
			{
				Range = CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
				++ResolvedView.Observations.PrimitiveUniformUploads;
			}
			if (!Range.Buffer)
			{
				DURIN_ERROR("Primitive uniform allocation failed for component {}", Primitive.PrimitiveId.Value);
				Result = EUniformPreparation::Partial;
				for (uint32 DrawIndex = 0; DrawIndex < PreparedView.GetNumSections(); ++DrawIndex)
				{
					const auto& Draw = PreparedView.GetDraw(DrawIndex);
					if (Draw.PrimitiveIndex == Index) ResolvedView.Draws[Draw.ResolvedIndex].bReady = false;
				}
				continue;
			}
			ResolvedView.FallbackPrimitiveUniforms.emplace(Index, std::move(Range));
		}
		uint32 ViewRequests = 0;
		for (const auto Required : Requests) ViewRequests |= Required;
		for (const auto Pass : MaterialPasses)
		{
			if (!(ViewRequests & PassBit(Pass))) continue;
			ResolvedView.ViewUniforms[Pass] = PrepareMeshViewUniform(CommandList, View,
				Pass == ESurfaceMaterialPass::GBuffer || (Pass == ESurfaceMaterialPass::Forward && View.Settings.Mode.RenderMode == ERenderMode::Lit));
			if (!ResolvedView.ViewUniforms[Pass].Buffer) return EUniformPreparation::Failed;
		}
		for (uint32 Group = 0; Group < Requests.size(); ++Group)
		{
			if (!Requests[Group]) continue;
			FRHIUniformBufferRange FallbackUniform;
			for (const auto Pass : MaterialPasses)
			{
				if (!(Requests[Group] & PassBit(Pass)) || ResolvedView.MaterialUniforms[Group][Pass]) continue;
				const auto& Draw = PreparedView.GetDraw(PreparedView.MaterialUniformGroups[Group].RepresentativeDraw);
				const auto& SharedMaterialUniform = GroupUniforms[Group].Buffer ? GroupUniforms[Group] : FallbackUniform;
				FPreparedSurfaceMaterial Material;
				++ResolvedView.Observations.SurfaceMaterialPreparations;
				TraceMeshView(&ResolvedView, "surface_prepare");
				if (!SurfaceMaterials.Prepare_RenderThread(CommandList, Draw.Command->Material, Pass, ResolvedView.Environment,
						Pass == ESurfaceMaterialPass::Forward ? ResolvedView.DirectionalShadowTexture : nullptr,
						Pass == ESurfaceMaterialPass::Forward ? ResolvedView.DirectionalShadowSampler : nullptr, Material, SharedMaterialUniform)) {
						RejectGroup(Group);
						break;
					}
				if (!SharedMaterialUniform.Buffer)
				{
					FallbackUniform = Material.Uniform;
					++ResolvedView.Observations.MaterialUniformUploads;
				}
				ResolvedView.MaterialUniforms[Group][Pass] = FResolvedStaticMeshView::FMaterialUniform{
					std::move(Material.Surface), Material.Uniform, GroupCollections[Group]};
			}
		}
		if (!Packet.ProviderBuildRequests.empty())
		{
			std::vector<FStaticMeshCommandBuildRequest> CacheRequests;
			CacheRequests.reserve(Packet.ProviderBuildRequests.size());
			for (const auto& [Index, Key] : Packet.ProviderBuildRequests)
			{
				const auto& Draw = PreparedView.GetDraw(Index);
				if (!ResolvedView.IsReady(Draw)) continue;
				auto& Record = ResolvedView.Draws[Draw.ResolvedIndex];
				const auto& Pipeline = Record.Pipelines.at(Key);
				const auto& Material = ResolvedView.MaterialUniforms[Draw.MaterialUniformIndex][FState::MaterialPass(*Pipeline)];
				// Scene commands can outlive the preparation that owns a single-frame uniform.
				if (!Material || !GroupUniforms[Draw.MaterialUniformIndex].Buffer) continue;
				CacheRequests.push_back({{CommandList, *PreparedView.GetPrimitive(Draw), Draw, Pipeline, *Material,
					ResolvedView.GetFallbackPrimitiveUniform(Draw.PrimitiveIndex)}, Record.SelectedCachedCommands[Key]});
			}
			if (!CacheRequests.empty()) FPrimitiveSceneInfo::BuildCachedMeshDrawCommands(*Scene, CacheRequests, BindingCache);
		}
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("primitives={} material_groups={} primitive_uploads={} material_uploads={}",
			PreparedView.Primitives.size(), PreparedView.MaterialUniformGroups.size(),
			ResolvedView.Observations.PrimitiveUniformUploads, ResolvedView.Observations.MaterialUniformUploads));
		return Result;
	}

	auto FStaticMeshRenderer::FState::VisitDrawPasses(FRHICommandListImmediate& Commands, FMeshDrawCommandBindingCache& BindingCache,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView, auto&& Visit) -> bool
	{
		check(IsInRenderingThread());
		bool AllReady = true;
		for (uint32 Index = 0; Index < PreparedView.GetNumSections(); ++Index)
		{
			const auto& Draw = PreparedView.GetDraw(Index);
			if (!ResolvedView.IsReady(Draw)) continue;
			auto& Record = ResolvedView.Draws[Draw.ResolvedIndex];
			const auto* Primitive = PreparedView.GetPrimitive(Draw);
			const auto Factory = FindMeshVertexFactory(Draw.Command->PipelineKey.FactoryKey);
			if (!Primitive || !Primitive->CollectedBinding || !Factory) { Record.bReady = false; AllReady = false; continue; }
			if (ResolvedView.GPUScene && Factory->SupportsGPUScene()
				&& Primitive->PrimitiveIdMode == EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo)
			{
				const auto Index = Primitive->PersistentPrimitiveIndex;
				const auto* Owner = ResolvedView.GPUScene->GetPrimitiveSceneInfo(Index);
				if (!Owner || (Primitive->SceneInfo.IsSceneBound() && Primitive->SceneInfo.Resolve() != Owner)
					|| !ResolvedView.GPUScene->FindInstanceId(Index, Primitive->InstanceSceneDataId))
					return false;
			}
			if (Record.bReusedAllCommands) ++ResolvedView.Observations.PersistentCommandHits;
			else ++ResolvedView.Observations.PersistentCommandMisses;
			for (auto& [PassKey, Pipeline] : Record.Pipelines)
			{
				if (!Pipeline) continue;
				const auto Pass = FState::MaterialPass(*Pipeline);
				const auto& Material = ResolvedView.MaterialUniforms[Draw.MaterialUniformIndex][Pass];
				auto PreparePass = [&]() -> FShaderCompletion {
					if (!Material) return FShaderCompletion::Failure("Missing prepared material uniform.");

					const auto Selected = Record.SelectedCachedCommands.find(PassKey);
					const bool Cacheable = Selected != Record.SelectedCachedCommands.end();
					if (Cacheable && (!Selected->second || Selected->second.Info->CommandIndex == INDEX_NONE))
						return FShaderCompletion::Failure("Scene did not publish a current static mesh command.");
					const auto& Shaders = Pipeline->GetInitializer();
					if (!Shaders.PipelineInitializer || !Shaders.VertexShader || !Shaders.VertexShader->GetReflection() || !Shaders.FragmentShader)
						return FShaderCompletion::Failure("Mesh shaders or pipeline initializer unavailable.");
					FMeshDrawCommandBuildInput Input{Commands, *Primitive, Draw, Pipeline, *Material,
						ResolvedView.GetFallbackPrimitiveUniform(Draw.PrimitiveIndex), ResolvedView.ViewUniforms[Pass]};
					return Visit(Input, *Factory, PassKey, Cacheable ? &Selected->second : nullptr);
				};
				if (const auto Result = PreparePass(); !Result)
				{
					DURIN_ERROR("Mesh pass preparation failed: pass={}, error={}", static_cast<uint8>(PassKey.Pass), Result.Error);
					if (PassKey.Pass == EMeshPipelinePass::SingleLayerWaterDepth || PassKey.Pass == EMeshPipelinePass::SingleLayerWater)
					{
						Pipeline.reset();
						continue;
					}
					Record.bReady = false; AllReady = false; break;
				}
			}
		}
		for (auto& Record : ResolvedView.Draws) Record.SelectedCachedCommands.clear();
		ResolvedView.Observations.PreparedSurfaceBindingBatches = BindingCache.PreparedSurfaceBindingBatches;
		ResolvedView.Observations.SurfaceBindingBatchReuses = BindingCache.SurfaceBindingBatchReuses;
		return AllReady;
	}

	auto FStaticMeshRenderer::CheckDrawResources_RenderThread(FRHICommandListImmediate& Commands, FMeshDrawCommandBindingCache& BindingCache,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView) -> bool
	{
		return FState::VisitDrawPasses(Commands, BindingCache, PreparedView, ResolvedView,
			[&](const FMeshDrawCommandBuildInput& Input, const FMeshVertexFactoryImplementation& Factory,
				FMeshPassKey PassKey, const FCachedMeshDrawCommand* Cached) -> FShaderCompletion {
				if (Cached) return {};
				return FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, PassKey.Pass)
					.CheckMeshDrawResources(MakeMeshPassProcessorBatch(Input, Factory), Input, BindingCache);
			});
	}

	auto FStaticMeshRenderer::BindDrawPasses_RenderThread(FRHICommandListImmediate& Commands, FMeshDrawCommandBindingCache& BindingCache,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView,
		EGPUSceneBindingSource BindingSource, const FRHIUniformBufferRange& Lighting, FRHIStorageBufferRange LocalLights) -> bool
	{
		check(IsInRenderingThread());
		if (!ResolvedView.GPUSceneDynamicContext || ResolvedView.GPUScenePrimitives.size() != PreparedView.Primitives.size()) return false;
		for (const auto& Primitive : ResolvedView.GPUScenePrimitives)
			if (const auto& Buffers = Primitive.Buffers; Buffers
				&& (Buffers->DynamicContext != ResolvedView.GPUSceneDynamicContext
					|| !Buffers->InstanceIds || (BindingSource == EGPUSceneBindingSource::Native
						&& (!Buffers->SceneData[0] || !Buffers->SceneData[1])))) return false;
		ResolvedView.MeshDrawCommandPasses.clear();
		if (ResolvedView.SelectedShadowCommands)
			ResolvedView.GetMeshDrawCommandPass({EMeshPipelinePass::ShadowDepth})
				.ReserveCachedCommands(ResolvedView.SelectedShadowCommands);
		ResolvedView.DrawCommandStorage = std::make_shared<FDynamicMeshDrawCommandStorage>();
		TraceMeshView(&ResolvedView, "storage_alloc");

		ResolvedView.DynamicInstancingInstanceIds = {};
		struct FDynamicPass
		{
			FDynamicPass(FDynamicMeshDrawCommandStorage& Storage, FParallelMeshDrawCommandPass& Pass, FMeshDrawCommandBindingCache& Cache)
				: Context(Storage, Pass, Cache), Processor(FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass.GetPass().Pass, &Context)) {}
			FDynamicPassMeshDrawListContext Context;
			std::unique_ptr<FMeshPassProcessor> Processor;
		};
		std::map<FMeshPassKey, FDynamicPass> DynamicPasses;
		return FState::VisitDrawPasses(Commands, BindingCache, PreparedView, ResolvedView,
			[&](FMeshDrawCommandBuildInput& Input, const FMeshVertexFactoryImplementation& Factory,
				FMeshPassKey PassKey, FCachedMeshDrawCommand* Cached) -> FShaderCompletion {
				const auto& Draw = Input.Draw;
				auto& MeshPass = ResolvedView.GetMeshDrawCommandPass(PassKey);
				const auto& SceneData = ResolvedView.GPUScenePrimitives[Draw.PrimitiveIndex];
				const auto* Buffers = Factory.SupportsGPUScene() ? SceneData.Buffers.get() : nullptr;
				const uint32 InstanceOffset = Buffers ? SceneData.InstanceIdOffset : INDEX_NONE_U32;
				const auto& Shaders = Input.Pipeline->GetInitializer();
				const FMeshDrawCommandBindingCache::FPassGroupKey GroupKey{PassKey.Pass, Shaders.VertexShader.get(),
					Shaders.FragmentLayout, Buffers && BindingSource == EGPUSceneBindingSource::Native ? Buffers->InstanceIds.GetReference() : nullptr};
				auto Group = Cached ? BindingCache.PassGroups.find(GroupKey) : BindingCache.PassGroups.end();

				if (!Cached || Group == BindingCache.PassGroups.end())
				{
					Input.Lighting = Lighting;
					Input.LocalLights = LocalLights;
					if (Buffers)
					{
						if (BindingSource == EGPUSceneBindingSource::RenderGraph)
							Input.GPUScene = FRDGMeshGPUSceneBinding{};
						else
							Input.GPUScene = Buffers->GetShaderParameters();
					}
					Input.InstanceIdOffset = InstanceOffset;

					if (!Cached)
					{
						TraceMeshSelection(&ResolvedView, PassKey.Pass, "dynamic_build");
						auto& Dynamic = DynamicPasses.try_emplace(PassKey, *ResolvedView.DrawCommandStorage, MeshPass, BindingCache).first->second;
						return Dynamic.Processor->BuildMeshDrawCommands(MakeMeshPassProcessorBatch(Input, Factory), Input);
					}
					auto Bindings = std::make_shared<FMeshPassBindings>();
					TraceMeshSelection(&ResolvedView, PassKey.Pass, "pass_binding_alloc");
					const auto Built = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, PassKey.Pass).PreparePassBindings(Input, BindingCache, *Bindings);
					if (!Built) return Built;
					Group = BindingCache.PassGroups.emplace(GroupKey, std::move(Bindings)).first;
				}
				const auto Bias = PassKey.Pass == EMeshPipelinePass::ShadowDepth && Draw.RasterBias ? *Draw.RasterBias : Cached->Command->DepthBias;
				MeshPass.AddCachedMeshDrawCommand(std::move(*Cached), Group->second, Bias, InstanceOffset, Draw.ResolvedIndex);
				return {};
			});
	}

	auto FStaticMeshRenderer::ExecutePreparedDraw_RenderThread(
		FRHICommandListImmediate& CommandList, const FPreparedStaticMeshDraw& Item, FResolvedStaticMeshView& ResolvedView, FMeshPassKey Pass, FMeshDrawCommandStateCache* BindingGroup, const FInstanceCullingDrawParams* PassParameters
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
		FResolvedStaticMeshView& ResolvedView, FMeshPassKey PassKey, EMeshBasePass Bucket, const FSceneView& View, const FInstanceCullingDrawParams* PassParameters) -> void
	{
		check(IsInRenderingThread()); check(CommandList.IsInsideRenderPass());
		const auto& Pass = std::as_const(ResolvedView).GetMeshDrawCommandPass(PassKey);
		const auto Range = Pass.GetBasePassRange(Bucket);
		if (!Range.NumCommands) return;
		FParallelCommandListSet ParallelCommandLists(View, CommandList);
		if (PassKey.Pass == EMeshPipelinePass::HybridSky)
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
		const auto& Pass = std::as_const(ResolvedView).GetMeshDrawCommandPass({EMeshPipelinePass::GBuffer});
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

	auto FStaticMeshRenderer::PrepareGBufferPipelines_RenderThread(FGBufferRenderer& GBuffer, const FPreparedStaticMeshView& PreparedView,
		FResolvedStaticMeshView& ResolvedView) -> bool
	{
		for (auto& Record : ResolvedView.Draws)
		{
			Record.Pipelines.erase({EMeshPipelinePass::GBuffer});
		}
		const bool bModelData = PreparedView.GBufferLayout == EGBufferLayout::WithModelData;
		const auto Generation = Coordinator.GetGeneration_RenderThread();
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
				const bool CanReuse = State->bUseRetainedPipelines && CanRetainSection(Primitive, Item)
					&& Factory && Factory->GetLayoutKey() == Key.LayoutKey && Key.Material == Item.Command->Material.PlanningPassIdentity
					&& FGBufferRenderer::IsLayoutSupported(Key.Material, bModelData) && ResolveMeshVertexDeclaration(*Primitive, Item);
				auto Pipeline = SelectStaticPipeline(ResolvedView, PreparedView, Item, EMeshPipelinePass::GBuffer,
					CanReuse ? &Generation : nullptr);
				if (Pipeline)
				{
					TraceMeshSelection(&ResolvedView, EMeshPipelinePass::GBuffer, "retained_pipeline");
					if (!Processor.PrecachePipelineIfRequested(*Pipeline->GetInitializer().PipelineInitializer)) Pipeline.reset();
				}
				else
				{
					TraceMeshSelection(&ResolvedView, EMeshPipelinePass::GBuffer, "gbuffer_resolve");
					Pipeline = GetGBufferPipeline(GBuffer, *Primitive, Item, bModelData);
				}
				ResolvedView.Draws[Item.ResolvedIndex].bReady = ResolvedView.IsReady(Item) && Pipeline != nullptr;
				Ready = Pipeline && Ready;
				ResolvedView.Draws[Item.ResolvedIndex].Pipelines[{EMeshPipelinePass::GBuffer}] = Pipeline;

			}
		});
		return Ready;
	}

	auto FStaticMeshRenderer::ReleaseResources_RenderThread() -> void
	{
		++State->ReleaseEpoch;
		check(IsInRenderingThread());
		State->ShaderMaps.Reset();
		State->ShadowShaderMaps.Reset();
	}

} // namespace Durin
