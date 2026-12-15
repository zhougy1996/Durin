#include "Profiling/Profiling.h"
#include "Renderers/RenderStageTimings.h"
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
#include "Renderers/StaticMeshSectionResources.h"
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

		auto CanRetainSection(const FPreparedStaticMeshPrimitive* Primitive, const FPreparedStaticMeshDraw& Draw) -> bool
		{
			const auto* Binding = Primitive ? Primitive->CollectedBinding.get() : nullptr;
			return Binding && Primitive->StaticMeshes && Primitive->VertexDomain == EVertexDeformationDomain::Local
				&& Primitive->GeometryRecord && Primitive->GeometryRecord == Draw.Command->GeometryOwner
				&& Primitive->CollectedBinding == Primitive->GeometryRecord->GetBinding()
				&& Binding->Declaration && !Binding->Streams.empty() && typeid(*Binding) == typeid(FStaticMeshBatchBinding);
		}

		auto SelectStaticPipeline(FResolvedStaticMeshView& Resolved, const FPreparedStaticMeshView& Prepared,
			const FPreparedStaticMeshDraw& Draw, EMeshPipelinePass Pass, const FRenderResourceGeneration* Generation, bool bEarly)
			-> FMeshPassShaderBindings
		{
			if (!bEarly || !Generation) return {};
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
			const auto* Storage = Owner->GetCachedMeshDrawCommandStorage();
			if (!Storage) return {};
			const auto Source = Storage->FindStaticCommandInfo(*Owner, *Primitive->StaticMeshes, Draw.StaticMeshIndex, Variant,
				Primitive->CollectedBinding.get());
			if (!Source) return {};
			auto Pipeline = Storage->GetRetainedBindings(Source, *Generation);
			if (!Pipeline) return {};
			const auto& Cached = Pipeline.GetState();
			if (!Cached.Matches(Description) || Pipeline.GetStaticVariant() != Variant
				|| Pipeline.GetDrawKey().Selection.FactoryKey != Key.FactoryKey || Pipeline.GetDrawKey().Selection.LayoutKey != Key.LayoutKey
				|| !Pipeline.MaterialShaders || Pipeline.MaterialShaders.GetIdentity() != Draw.Command->Material.PlanningPassIdentity.ShaderMap)
				return {};
			const auto& Declaration = Primitive->CollectedBinding->Declaration;
			if (!Pipeline.MatchesVertexDeclaration(Declaration)) return {};
			if (Cached.VertexDeclaration != Declaration)
				TraceMeshSelection(&Resolved, Pass, "equivalent_declaration");
			return Pipeline;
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
		struct FDrawCommandRelevancePacket
		{
			FResolvedStaticMeshView& Resolved;
			const FCachedMeshDrawCommandStorage* DrawLists;
			bool bSolid;
			bool bDirectStaticLookup;

			auto AddCommandsForMesh(const FPreparedStaticMeshDraw& Draw,
				const FPreparedStaticMeshPrimitive* Primitive) -> void
			{
				auto& Record = Resolved.Draws[Draw.ResolvedIndex];
				Record.bReusedAllCommands = false;
				const auto Owner = Primitive ? Primitive->SceneInfo.Resolve() : nullptr;
				if (!Resolved.IsReady(Draw) || !DrawLists || !Owner || !Primitive->StaticMeshes || !Primitive->GeometryRecord
					|| Primitive->VertexDomain != EVertexDeformationDomain::Local)
				{
					if (IsMeshSelectionTraceEnabled())
					{
						const char* Reason = !Resolved.IsReady(Draw) ? "unready" : !Primitive ? "no_primitive"
							: !DrawLists ? "no_scene" : "ineligible";
						for (const auto& Entry : Record.Passes.View())
							TraceMeshSelection(&Resolved, Entry.GetPass(), Reason);
					}
					return;
				}

				const auto& Uniform = Resolved.MaterialUniforms[Draw.MaterialUniformIndex].Uniform;
				bool AllHit = !Record.Passes.View().empty();
				for (auto& Entry : Record.Passes.View())
				{
					const auto& Pipeline = Entry.ShaderBindings;
					const auto PassType = Pipeline.GetPass();
					const auto Existing = bDirectStaticLookup
						? DrawLists->FindStaticCommand(*Owner, *Primitive, Draw, Pipeline, Uniform.Buffer)
						: DrawLists->FindCachedCommand(FCachedMeshDrawCommandStorage::MakeKey(Draw, *Primitive, Pipeline, Uniform.Buffer),
							*Owner, Primitive->CollectedBinding.get());
					TraceMeshSelection(&Resolved, PassType, bDirectStaticLookup ? "static_direct" : "static_key");
					if (!Existing)
					{
						TraceMeshSelection(&Resolved, PassType, "static_miss");
						if (bSolid && Uniform.Buffer) Owner->RequestStaticMeshUpdate();
						AllHit = false;
						continue;
					}
					require(Existing.MeshPass == PassType);
					Entry.Selected = DrawLists->GetCommand(Existing);
					require(Entry.Selected);
					TraceMeshSelection(&Resolved, PassType, "static_hit");
					if (PassType == EMeshPipelinePass::ShadowDepth) ++Resolved.SelectedShadowCommands;
				}
				Record.bReusedAllCommands = AllHit;
			}
		};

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

	auto FStaticMeshRenderer::PrepareResources_RenderThread(FRHICommandListImmediate& CommandList,
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView,
		FStaticMeshSectionResourceContext* ResourceContext) -> FGeometryResolutionResult
	{
		check(IsInRenderingThread());
		checkf(!CommandList.IsInsideRenderPass(), "StaticMesh resource preparation must occur before the scene render pass.");
		TraceMeshView(&ResolvedView, "receiver");
		ResolvedView.Draws.clear();
		ResolvedView.Draws.resize(PreparedView.GetNumSections());
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.Observations.PrimitiveUniformUploads = 0;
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
		ResolvedView.Draws.clear();
		ResolvedView.Draws.resize(PreparedView.GetNumSections());
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.Observations.PrimitiveUniformUploads = 0;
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
		FMeshPassShaderBindings Pipeline;
		if (Pass != EMeshPipelinePass::GBuffer)
			Pipeline = SelectStaticPipeline(Resolved, Prepared, Draw, Pass,
				bRetained ? &Generation : nullptr, State->bUseRetainedPipelines);
		uint64 ReleaseEpoch = 0;
		if (bRetained)
		{
			ReleaseEpoch = State->ReleaseEpoch;
			ResourceContext->Synchronize(this, Generation, ReleaseEpoch);
			Key = {Draw.Command.get(), Pass};
			if (const auto Found = ResourceContext->Entries.find(Key); Found != ResourceContext->Entries.end())
			{
				if (Found->second.ShaderBindings) Record.AddPass(Found->second.ShaderBindings);
				return true;
			}
		}
		if (!Primitive) return false;
		if (Pass == EMeshPipelinePass::GBuffer)
		{
			// The GBuffer pipeline also needs the attachment layout selected for the view.
			if (!IsPreparedMaterialReady(Draw.Command->Material, "StaticMeshMaterialBinding")) return false;
		}
		else
		{
			const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
			TraceMeshSelection(&Resolved, Pass, Pipeline ? "retained_pipeline" : "section_fallback");
			if (!EnsureSectionResources_RenderThread(*Primitive, Draw, Pipeline, Processor)) return false;
		}

		if (bRetained && Generation == Coordinator.GetGeneration_RenderThread() && ReleaseEpoch == State->ReleaseEpoch)
		{
			ResourceContext->Entries.emplace(Key, FStaticMeshSectionResourceContext::FEntry{Draw.Command, Pipeline});
		}
		if (Pipeline) Record.AddPass(std::move(Pipeline));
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
	auto FStaticMeshRenderer::EnsureSectionResources_RenderThread(
		const FPreparedStaticMeshPrimitive& Primitive,
		const FPreparedStaticMeshDraw& Item,
		FMeshPassShaderBindings& InOutPipeline,
		const FMeshPassProcessor& Processor
	) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.EnsureSectionResources");
		const auto Pass = Processor.GetPass();
		const bool bShadowDepth = Pass == EMeshPipelinePass::ShadowDepth;
		RendererPrivate::FRenderStageTimings Timings(bShadowDepth ? "ShadowSection" : "MeshSection",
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

		if (!Pipeline)
		{
			Timings.Next("PreparePipeline");
			Pipeline = Processor.ResolvePipeline(Batch, Material.ShaderMap,
				Coordinator.GetGeneration_RenderThread(), VertexFactory.Declaration);
			if (!Pipeline) return false;
		}

		InOutPipeline = std::move(Pipeline);
		return true;
	}

	auto FStaticMeshRenderer::SupportsPersistentDraws() const -> bool { return State->bPersistentDraws; }

	namespace RendererPrivate
	{
		struct FStaticMeshCommandBuildContext
		{
			using FUniforms = FResolvedStaticMeshView::FMaterialUniform;
			using FProgram = std::shared_ptr<const FMaterialShaderMap>;
			struct FInputs
			{
				FSceneRenderPreparationConfig Config;
				FRenderResourceGeneration Generation;
				bool bSupportsModelData = false;
				const FMaterialRenderProxy* DefaultProxy = nullptr;
				std::optional<FMaterialRenderData> Default;
				std::unordered_map<const FUniformExpressionCache*, FUniforms> Uniforms;
				std::unordered_map<FProgram, std::vector<std::pair<FMaterialShaderQuery, FMaterialShaders>>> Programs;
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
				std::vector<std::pair<FProgram, FMaterialShaderQuery>> Missing;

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

			auto FindShaders(const FProgram& Program, const FMaterialShaderQuery& Query) -> const FMaterialShaders*
			{
				const auto& Ready = Inputs->Programs.at(Program);
				for (const auto& [Key, Shaders] : Ready)
					if (Key == Query) return &Shaders;
				auto& Missing = Current->Missing;
				if (std::ranges::none_of(Missing, [&](const auto& Pair) { return Pair.first == Program && Pair.second == Query; }))
					Missing.emplace_back(Program, Query);
				return nullptr;
			}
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
				if (!Inputs->Programs.contains(Material.ShaderMap))
					Inputs->Programs.emplace(Material.ShaderMap, FMaterialShaderMap::GetPublishedShaders(Material.ShaderMap, Generation));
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
			FRenderResourceAttemptState Attempt;
			FRenderPipelinePreparationScope SceneBatch(Attempt, {});
			std::unordered_map<const FMaterialShaderMap*, std::vector<std::pair<FMaterialShaderQuery, bool>>> Requests;
			for (auto& Range : Contexts)
			{
				auto& Work = *Range.Context;
				require(Work.bBuilt);
				if (Storage.Generation != Work.Inputs->Generation) continue;
				for (const auto& Source : Work.Primitives)
				{
					if (Source.Missing.empty()) continue;
					auto* Owner = Source.GetLiveOwner();
					if (!Owner) continue;
					for (const auto& [Program, Query] : Source.Missing)
					{
						auto& Queries = Requests[Program.get()];
						auto It = std::ranges::find_if(Queries, [&](const auto& Pair) { return Pair.first == Query; });
						if (It == Queries.end())
						{
							FMaterialShaders Shaders;
							const auto Result = FMaterialShaderMap::RequestShaders(Program, Query, Storage.Generation, Shaders);
							It = Queries.emplace(Queries.end(), Query, Result || Result.Status == ERenderResourceAvailability::Pending);
						}
						if (It->second) Owner->RequestStaticMeshUpdate();
					}
				}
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
		FStaticMeshRenderer& StaticMeshes, const FSceneRenderPreparationConfig& Config) -> void
	{
		if (SceneInfos.empty() || !StaticMeshes.SupportsPersistentDraws()) return;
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
		FSelection Selection;
		std::string Error;
		if (!SelectMeshPass(PassBatch, Selection, Error)) return;
		const auto* Published = Context.FindShaders(Material.ShaderMap, Selection.GetShaderQuery(PassBatch, Material.ShaderMap.get()));
		if (!Published || !*Published) return;
		FMeshPassShaders Shaders;
		Shaders.MaterialShaders = *Published;
		if (!BindShaders(*Factory, Selection, Shaders)) return;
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
		const FSceneView& View, const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved,
		const FGPUSceneDynamicContext& ExpectedContext) -> FCommandPreparationResult
	{
		if (Resolved.GPUScenePrimitives.Records.size() != Prepared.Primitives.size()
			|| !Resolved.GPUScenePrimitives.MatchesSubmission(ExpectedContext)) return {EUniformPreparation::Failed, false};
		TraceMeshView(&Resolved, "bind");
		const auto Uniforms = PrepareUniforms_RenderThread(Commands, Scene, View, Prepared, Resolved);
		return {Uniforms, Uniforms != EUniformPreparation::Failed
			&& BindDrawPasses_RenderThread(Prepared, Resolved)};
	}

	auto FStaticMeshRenderer::PrepareUniforms_RenderThread(FRHICommandListImmediate& CommandList,
		FScene* Scene, const FSceneView& View, const FPreparedStaticMeshView& PreparedView,
		FResolvedStaticMeshView& ResolvedView) -> EUniformPreparation
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareMeshUniformGroups");
		TraceMeshView(&ResolvedView, "groups", PreparedView.MaterialUniformGroups.size());
		check(!CommandList.IsInsideRenderPass());
		const auto Generation = Coordinator.GetGeneration_RenderThread();
		const FCachedMeshDrawCommandStorage* CachedDrawLists = nullptr;
		if (Scene)
		{
			ResolvedView.GPUScene = Scene->GPUScene.get();
			CachedDrawLists = Scene->FindCachedMeshDrawCommands();
			if (CachedDrawLists && CachedDrawLists->Generation != Generation) CachedDrawLists = nullptr;
		}
		ResolvedView.SelectedShadowCommands = 0;
		ResolvedView.MaterialUniforms.clear();
		ResolvedView.MaterialUniforms.resize(PreparedView.MaterialUniformGroups.size());
		if (PreparedView.RenderFrame != GRenderFrameCounterRenderThread) return EUniformPreparation::Failed;
		std::vector<bool> Requests(PreparedView.MaterialUniformGroups.size());
		ForEachBasePassBucket(PreparedView, [&](const auto& Bucket, EMeshBasePass) {
			for (const auto& Draw : Bucket)
			{
				if (!ResolvedView.IsReady(Draw)) continue;
				for (auto& Entry : ResolvedView.Draws[Draw.ResolvedIndex].Passes.View())
				{
					Entry.Selected = nullptr;
					Requests[Draw.MaterialUniformIndex] = true;
				}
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
		FState::FDrawCommandRelevancePacket Packet{ResolvedView, State->bPersistentDraws ? CachedDrawLists : nullptr,
			View.Settings.Mode.RasterMode == ERasterMode::Solid,
			State->bUseRetainedPipelines};
		for (uint32 Index = 0; Index < PreparedView.GetNumSections(); ++Index)
		{
			const auto& Draw = PreparedView.GetDraw(Index);
			Packet.AddCommandsForMesh(Draw, PreparedView.GetPrimitive(Draw));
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

	auto FStaticMeshRenderer::BindDrawPasses_RenderThread(
		const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView) -> bool
	{
		check(IsInRenderingThread());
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
		const auto BindPass = [&](FMeshDrawCommandBuildInput& Input, const FMeshVertexFactoryImplementation& Factory,
			EMeshPipelinePass PassType, const FMeshDrawCommand* Cached) -> FShaderCompletion {
			const auto& Draw = Input.Draw;
			auto& MeshPass = ResolvedView.GetMeshDrawCommandPass(PassType);

			if (!Cached)
			{
				TraceMeshSelection(&ResolvedView, PassType, "dynamic_build");
				auto& Dynamic = DynamicPasses[static_cast<size_t>(PassType)];
				if (!Dynamic) Dynamic.emplace(MeshPass);
				return Dynamic->Processor->BuildMeshDrawCommands(MakeMeshPassProcessorBatch(Input, Factory), Input);
			}
			MeshPass.AddCachedMeshDrawCommand(*Cached,
				PassType == EMeshPipelinePass::ShadowDepth ? Draw.RasterBias : std::nullopt, INDEX_NONE_U32, Draw.ResolvedIndex);
			return {};
		};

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
			for (auto& Entry : Record.Passes.View())
			{
				auto& Pipeline = Entry.ShaderBindings;
				const auto PassType = Pipeline.GetPass();
				const auto& Material = ResolvedView.MaterialUniforms[Draw.MaterialUniformIndex];
				auto PreparePass = [&]() -> FShaderCompletion {
					if (!Material.Uniform.Buffer) return FShaderCompletion::Failure("Missing prepared material uniform.");

					auto Selected = std::exchange(Entry.Selected, nullptr);
					if (!Pipeline.GetState().IsBound() || !Pipeline.VertexShader || !Pipeline.VertexShader->GetReflection())
						return FShaderCompletion::Failure("Mesh shaders or pipeline initializer unavailable.");
					FMeshDrawCommandBuildInput Input{*Primitive, Draw, Pipeline, Material};
					return BindPass(Input, *Factory, PassType, Selected);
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
					&& IsGBufferLayoutSupported(Key.Material, bModelData) && ResolveMeshVertexDeclaration(*Primitive, Item);
				auto Pipeline = SelectStaticPipeline(ResolvedView, PreparedView, Item, EMeshPipelinePass::GBuffer,
					CanReuse ? &Generation : nullptr, State->bUseRetainedPipelines);
				if (Pipeline)
				{
					TraceMeshSelection(&ResolvedView, EMeshPipelinePass::GBuffer, "retained_pipeline");
				}
				else
				{
					TraceMeshSelection(&ResolvedView, EMeshPipelinePass::GBuffer, "gbuffer_resolve");
					Pipeline = ResolveGBufferPipeline(*Item.Command, ResolveMeshVertexDeclaration(*Primitive, Item), bModelData, Generation);
				}
				ResolvedView.Draws[Item.ResolvedIndex].bReady = ResolvedView.IsReady(Item) && bool(Pipeline);
				Ready = Pipeline && Ready;
				if (Pipeline) ResolvedView.Draws[Item.ResolvedIndex].AddPass(std::move(Pipeline));
			}
		});
		return Ready;
	}

	auto FStaticMeshRenderer::ReleaseResources_RenderThread() -> void
	{
		++State->ReleaseEpoch;
		check(IsInRenderingThread());
	}

} // namespace Durin
