#include "Profiling/Profiling.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/SceneVisibility.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "Rendering/StaticMeshBatchBinding.h"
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
#include "Renderers/MeshPipelineDescription.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialCompiledLayout.h"

#include "RHI.h"
#include "RHITextureReference.h"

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
			struct FInputs
			{
				FSceneRenderPreparationConfig Config;
				const FMaterialRenderProxy* DefaultProxy = nullptr;
				std::shared_ptr<const FMaterial> Default;
				std::unordered_map<const FUniformExpressionCache*, FMeshMaterialUniforms> Uniforms;
			};
			struct FPrimitive
			{
				FPrimitiveSceneInfoRef Owner;
				FPrimitiveComponentId Id;
				uint64 Revision;
				std::shared_ptr<const FStaticMeshBatchList> List;
				FPrimitiveRenderParticipation Participation;
				bool bSpline;
				std::vector<FMeshBatch> Meshes;
				struct FElementSupport
				{
					std::shared_ptr<const FMeshVertexFactoryImplementation> Factory;
					std::shared_ptr<const FVertexFactoryInputBinding> Binding;
					std::array<std::optional<bool>, MaterialMeshPassShadow + 1> Passes;
				};
				std::vector<FElementSupport> Support;
				std::vector<FStaticMeshBatchRelevance> Relevances;
				FPrimitiveSceneInfo* Destination = nullptr;

				auto GetLiveOwner(const FScene& Scene) const -> FPrimitiveSceneInfo*
				{
					// Scene mutation joins this task before changing persistent slots.
					const auto GPU = Owner.GPUScene.lock();
					if (!GPU || GPU != Scene.GPUScene) return nullptr;
					auto* Info = GPU->FindPrimitiveByHandle(Owner.Handle);
					return Info && Info->GetScene() == &Scene && Info->GetId() == Id && Info->GetStaticMeshes() == List
						&& Info->GetStaticMeshCommandRevision() == Revision ? Info : nullptr;
				}
			};
			struct FEntry
			{
				const FPrimitive* Primitive;
				uint32 MeshIndex;
				FMeshDrawSelection Selection;
				FGraphicsMinimalPipelineStateInitializer Pipeline;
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
			const FSceneRenderPreparationConfig& Config) -> FContexts
		{
			CheckRenderingThread();
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CaptureStaticMeshPrimitives");
			auto Inputs = std::make_shared<FStaticMeshCommandBuildContext::FInputs>();
			Inputs->Config = Config;
			const auto CaptureMaterial = [&](const FMaterial& Material, const FMaterialRenderProxy& Proxy) {
				const auto& Cache = Proxy.GetUniformExpressionCache();
				const auto& Map = Material.GetRenderingThreadShaderMap();
				if (Inputs->Uniforms.contains(&Cache) || !Cache.IsUpToDate(Map.get())) return;
				FMeshMaterialUniforms Uniforms;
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
					Info->GetStaticMeshCommandRevision(), List,
					Proxy.GetRenderParticipation(), Info->GetKind() == EPrimitiveSceneProxyKind::SplineMesh);
				Source.Meshes.reserve(List->Meshes.size());
				for (const auto& Mesh : List->Meshes)
				{
					const auto& Frozen = Source.Meshes.emplace_back(Mesh.CaptureMeshBatch(*Info, Materials));
					const auto& Material = Frozen.StaticInputs->Material;
					if (!Material || !Mesh.IsCacheEligible()) continue;
					CaptureMaterial(*Material, *Frozen.StaticInputs->MaterialRenderProxy);
				}
			}
			return Ranges;
		}

		auto FCachedPassMeshDrawListContextDeferred::Build() -> size_t
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.BuildStaticMeshCommandRange");
			require(Context->Inputs && !Context->bBuilt);
			size_t MeshCount = 0;
			for (auto& Primitive : Context->Primitives)
			{
				MeshCount += Primitive.Meshes.size();
				Primitive.Relevances.resize(Primitive.Meshes.size());
				Primitive.Support.resize(Primitive.Meshes.size());
				for (size_t Index = 0; Index < Primitive.Meshes.size(); ++Index)
				{
					const auto& Mesh = Primitive.Meshes[Index];
					if (!Mesh.StaticInputs || !Mesh.StaticInputs->Material) continue;
					const auto& Properties = Mesh.StaticInputs->Material->GetRenderingThreadProperties();
					auto& Relevance = Primitive.Relevances[Index];
					Relevance.bSky = Properties.bIsSky;
					Relevance.bWater = Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater;
					Relevance.bLit = !Properties.bIsSky && Properties.ShadingModel != EMaterialShadingModel::Unlit;
					// Frame-only published batches still need pass classification during relevance.
					auto& Support = Primitive.Support[Index];
					Support.Binding = std::dynamic_pointer_cast<const FVertexFactoryInputBinding>(Mesh.Binding);
					Support.Factory = FindMeshVertexFactory(Mesh.FactoryKey);
					if (!Support.Binding || !Support.Factory || Support.Factory->GetLayoutKey() != Mesh.LayoutKey) continue;
					const auto Element = Mesh.GetElement(0);
					const bool GBuffer = Support.Factory->Supports(MaterialMeshPassGBuffer, Element.Draw);
					Support.Passes.at(MaterialMeshPassGBuffer) = GBuffer;
					Relevance.Metadata = FMeshDrawCommandMetadata::Build(Element.Draw, Support.Binding->DeclarationElements,
						Properties.BlendMode, GetMeshInstanceSource(Mesh), Primitive.bSpline, GBuffer);
					Relevance.SectionId = Element.ElementId;
					if (Element.Draw.Topology == EGeometryTopology::TriangleList)
						Relevance.Triangles = Element.Draw.ElementCount / 3;
					if (Relevance.Metadata.BasePass == EMeshBasePass::Translucent && Element.LocalBounds.bIsValid)
						Relevance.LocalSortCenter = Element.LocalBounds.GetCenter();
				}
			}
			const auto& Settings = Context->Inputs->Config.Settings;
			const size_t CommonVariants = size_t(Settings.bForward) + size_t(Settings.bHybrid) + 1;
			Context->Entries.reserve(MeshCount * CommonVariants);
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
						if (Primitive.Relevances[Index].CanCache(Primitive.List->Meshes[Index]))
							Processor->AddMeshBatch(*Context, Primitive.Meshes[Index], ~uint64(0), Index);
				}
			}
			Context->Current = nullptr;
			Context->bBuilt = true;
			return Context->Entries.size();
		}

		void FCachedPassMeshDrawListContextDeferred::FinalizeCommand(const FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command)
		{
			require(Context->Current && !Command.bFinalized && Command.bCached && !Command.CachedPipelineId);
			Command.bFinalized = true;
			auto& Mask = Context->Current->Relevances[Input.StaticMeshIndex].CommandInfosMask;
			const auto Bit = MeshPassMask(Input.ShaderBindings.GetSelection().Pass);
			require(!(Mask & Bit));
			Mask |= Bit;
			Context->Entries.emplace_back(Context->Current, Input.StaticMeshIndex, Input.ShaderBindings.GetSelection(),
				Input.ShaderBindings.GetInitializer(), std::move(Command));
		}

		void FCachedPassMeshDrawListContextDeferred::DeferredFinalizeMeshDrawCommands(FContexts& Contexts, FScene& Scene)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PublishStaticMeshCommands");
			// Preparing a later range can retire the last source of a previous draw.
			// Pin each pass's last match until it is replaced or this merge finishes.
			std::array<FGraphicsMinimalPipelineStateRef, MeshPassSlotCount> LastPipelines{};
			for (auto& Range : Contexts)
			{
				auto& Work = *Range.Context;
				require(Work.bBuilt);
				for (auto& Source : Work.Primitives)
				{
					Source.Destination = Source.GetLiveOwner(Scene);
					if (Source.Destination) Source.Destination->PrepareStaticMeshCommandInfos(std::move(Source.Relevances));
				}
				for (auto& Entry : Work.Entries)
				{
					const auto& Source = *Entry.Primitive;
					auto* Owner = Source.Destination;
					if (!Owner) continue;
					const auto Index = Entry.MeshIndex;
					const auto& Mesh = Source.Meshes[Index];
					const auto* Binding = static_cast<const FVertexFactoryInputBinding*>(Mesh.Binding.get());
					if (Source.List->Meshes[Index].Binding != Mesh.Binding || Entry.Selection.LayoutKey != Binding->GetLayoutKey()
						|| Entry.Selection.FactoryKey != Binding->GetFactoryKey()) continue;
					auto& Last = LastPipelines[static_cast<size_t>(Entry.Selection.Pass)];
					if (!Last || !Last->Matches(Entry.Pipeline)) Last = AcquirePersistentPipelineState(Entry.Pipeline);
					StoreCommand(*Owner, Index, Last, Entry.Selection, std::move(Entry.Command));
				}
			}
			Contexts.clear();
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
		auto Ranges = FDeferred::Capture(*this, Dirty, Config);
		if (Ranges.empty()) return {};
		CacheMeshDrawCommandsTask = Graph.AddSetupTask([this, Ranges = std::move(Ranges)]() mutable {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CacheStaticMeshDrawCommands");
			Tasks::ParallelFor("Renderer.BuildStaticMeshCommands", Ranges.size(),
				[&Ranges](uint64 Index) { Ranges[Index].Build(); });
			FDeferred::DeferredFinalizeMeshDrawCommands(Ranges, *this);
		}, Prerequisites);
		return CacheMeshDrawCommandsTask;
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
		auto& Source = *Context.Current;
		const auto& Inputs = *Context.Inputs;
		const auto& Batch = MeshBatch;
		const bool bGBuffer = GetVertexFactoryPass() == MaterialMeshPassGBuffer;
		if (!(BatchElementMask & 1)) return;
		if (FMeshBatchCollector(Purpose).Validate(Batch) != EGeometrySubmissionOutcome::Submitted) return;
		const auto Element = Batch.GetElement(0);
		auto& Support = Source.Support[StaticMeshId];
		const auto& Binding = Support.Binding;
		const auto& Factory = Support.Factory;
		if (!Binding || !Binding->Declaration || Binding->Streams.empty() || !Factory || Factory->GetLayoutKey() != Batch.LayoutKey) return;
		const auto Supports = [&](uint32 Pass) {
			auto& Result = Support.Passes.at(Pass);
			if (!Result) Result = Factory->Supports(Pass, Element.Draw);
			return *Result;
		};
		if (!Supports(GetVertexFactoryPass())) return;
		const bool bSupportsGBuffer = bGBuffer || (Purpose == EMeshCollectionPurpose::Receiver && Supports(MaterialMeshPassGBuffer));
		const auto& Requested = Batch.StaticInputs->Material;
		if (!Requested) return;
		if (!IsMeshRelevant(Requested->GetRenderingThreadProperties(), Source.Participation, bSupportsGBuffer)) return;
		const auto* Proxy = Element.MaterialRenderProxy;
		FMeshPassShaders Shaders;
		const auto* Selected = SelectMaterial(*Requested, Proxy, Inputs.Default.get(), Inputs.DefaultProxy,
			*Factory, Inputs.Config.FeatureLevel, bSupportsGBuffer, Shaders);
		if (!Selected) return;
		const auto& Material = *Selected;
		const auto Found = Inputs.Uniforms.find(&Proxy->GetUniformExpressionCache());
		if (Found == Inputs.Uniforms.end()) return;
		const auto& Uniforms = Found->second;

		const auto& RasterMaterial = GetPass() == EMeshPipelinePass::ShadowDepth ? *Requested : Material;
		const auto State = MakeMeshPipelineState(RasterMaterial.GetRenderingThreadProperties(), {.bReverseCulling = Batch.Winding < 0});
		const FMeshPassProcessorBatch PassBatch{Material.GetRenderingThreadProperties(), *Factory, State,
			Element.Draw.Topology, Source.Participation, bSupportsGBuffer};
		FMeshPassShaderBindings Pipeline;
		if (!PreparePipeline(PassBatch, Shaders, Binding->Declaration, Pipeline)) return;
		const FMeshDrawCommandBuildInput Input{.Binding = Binding.get(), .Mesh = Batch, .ShaderMap = Material.GetRenderingThreadShaderMap().get(),
			.ShaderBindings = Pipeline, .Material = Uniforms, .StaticMeshIndex = static_cast<uint32>(StaticMeshId)};
		if (const auto Result = BuildMeshDrawCommands(PassBatch, Input); !Result)
			DURIN_ERROR("Static mesh command build failed: pass={}, error={}", static_cast<uint8>(GetPass()), Result.Error);
	}


	namespace RendererPrivate
	{
		// One masked batch in a pass. Geometry stays in the provider or captured static batch.
		struct FDynamicMeshCommandBuildRequest
		{
			const FMeshBatch& Mesh;
			const FVertexFactoryInputBinding& Binding;
			std::shared_ptr<const FMeshVertexFactoryImplementation> Factory;
			const FMaterial& Requested;
			const FMaterial& Material;
			FMeshPassShaders Shaders;
			const FMaterialRenderProxy* Proxy;
			const FMeshMaterialUniforms& Uniforms;
			FMeshDrawInstance Instance;
			uint32 Index;
			uint64 Mask;
			size_t Source;
			bool bWireframe;
		};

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
			// One result per selected mask. Water passes write separate scalar objects.
			struct FSource
			{
				const FMeshBatch& Mesh;
				size_t Triangles;
				uint32 Count;
				EMeshBasePass Bucket;
				EMeshPipelinePass Type;
				bool bBuilt = false;
				bool bDepthBuilt = false;
			};
			std::vector<FPrimitive> Primitives;
			std::vector<FSource> Sources;
		};
	}

	void FMeshDrawCommandPassSet::FMeshPassDeleter::operator()(FDynamicMeshCommandBuildContext* Work) const
	{
		delete Work;
	}

	auto FMeshPassProcessor::AddMeshBatch(const FDynamicMeshCommandBuildRequest& Request, std::optional<std::array<float, 3>> Bias,
		FHitProxyPassBindings* Picking, FRHICommandListImmediate* Commands, double MaterialTimeSeconds) const -> bool
	{
		const auto& Mesh = Request.Mesh;
		const auto& Binding = Request.Binding;
		const auto& Instance = Request.Instance;
		const auto Index = Request.Index;
		auto Mask = Request.Mask;
		const auto Element = Mesh.GetElement(Index);
		const auto& Program = Request.Material.GetRenderingThreadShaderMap();
		bool Reverse = Mesh.Winding < 0, ChangesOrientation = false;
		if (const auto* Spline = dynamic_cast<const FSplineMeshBatchBinding*>(&Binding))
		{
			const auto& Params = Spline->DynamicData.Params;
			for (size_t Axis = 0; Axis < 2; ++Axis)
			{
				const double Start = Params.StartScale[Axis], End = Params.EndScale[Axis];
				ChangesOrientation |= Start == 0 || End == 0 || (Start < 0) != (End < 0);
				Reverse ^= Start < 0;
			}
		}
		const auto& Raster = GetPass() == EMeshPipelinePass::ShadowDepth ? Request.Requested : Request.Material;
		const auto State = MakeMeshPipelineState(Raster.GetRenderingThreadProperties(), {
			.bWireframe = Request.bWireframe, .bReverseCulling = Reverse, .bOrientationChanging = ChangesOrientation});
		const FMeshPassProcessorBatch Batch{Request.Material.GetRenderingThreadProperties(), *Request.Factory, State,
			Element.Draw.Topology, {}, Instance.Metadata.bSupportsGBuffer};
		FMeshPassShaderBindings Pipeline;
		if (!Program || !Program->OwnsShaders(Request.Shaders.GetMaterialShaders())
			|| !PreparePipeline(Batch, Request.Shaders, Binding.Declaration, Pipeline)) return false;
		FMeshDrawCommandBuildInput Input{.Binding = &Binding, .Mesh = Mesh, .ShaderMap = Program.get(),
			.ShaderBindings = Pipeline, .Material = Request.Uniforms, .ElementIndex = Index, .RasterBias = Bias};
		const auto Count = Instance.Metadata.InstanceCount;
		if (Picking)
		{
			if (Instance.SceneData.GetInstanceCountOverride() || uint64(Picking->DirectIds.size()) + Count > UINT32_MAX / sizeof(uint32)) return false;
			for (const auto& Texture : Request.Proxy->GetUniformExpressionCache().Representation.GetResources())
				if (Texture.Reference)
					Picking->bFrameDependent |= EnumHasAnyFlags(Texture.Reference->GetReferencedTexture_RenderThread()->GetFlags(),
						ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::Storage);
			Picking->bFrameDependent |= MaterialTimeSeconds < 0 && Pipeline.GetMaterialShaders().UsesMaterialView();
			const auto It = Picking->Ids.find(Instance.PrimitiveId);
			struct FIdUniform { std::array<uint32, 4> Id; FVector4f ViewOrigin; };
			const FIdUniform Id{{It == Picking->Ids.end() ? 0u : It->second, 0, 0, 0}, FVector4f(0.f)};
			Input.HitProxy = Picking->IdUniforms.emplace_back(Commands->CreateUniformBufferRange(&Id, sizeof(Id)));
			Input.InstanceIdOffset = static_cast<uint32>(Picking->DirectIds.size());
			Picking->DirectIds.insert(Picking->DirectIds.end(), Count, Instance.SceneData.InstanceId);
		}
		else Input.FirstInstanceInput = static_cast<uint32>(DrawListContext->GetDynamicPass()->Instances.size());
		if (!BuildMeshDrawCommands(Batch, Input, Mask)) return false;
		if (!Picking)
		{
			auto Source = Instance;
			for (; Mask; Mask &= Mask - 1)
			{
				Source.SectionId = Mesh.GetElement(Index + std::countr_zero(Mask)).ElementId;
				DrawListContext->GetDynamicPass()->AddInstance(Source);
			}
		}
		if (auto* Counts = GetMeshWorkCounts())
		{
			++Counts->DynamicBuilds;
			TraceMeshSelection(nullptr, GetPass(), "dynamic_build");
		}
		return true;
	}

	auto FStaticMeshRenderer::BuildMeshPasses(FRHICommandListImmediate& Commands, FScene& Scene,
		const FSceneView& View, FSceneVisibilityResult& Selection, FGPUSceneDynamicContext& Dynamic,
		FMeshDrawCommandPassSet& Output, ERenderPreparationMode Mode, std::optional<std::array<float, 3>> Bias,
		FHitProxyPassBindings* Picking) -> bool
	{
		using P = EMeshPipelinePass;
		const bool Receiver = Mode == ERenderPreparationMode::Full;
		const bool Shadow = Mode == ERenderPreparationMode::ShadowDepth;
		const bool Deferred = Receiver && View.Settings.Mode.UsesDeferredSceneColor();
		check(bool(Picking) == (Mode == ERenderPreparationMode::HitProxy));
		const auto NumDynamic = Selection.NumDynamicPrimitives;
		if (!Selection.AppendStaticCommands(Scene, Dynamic, Output, Bias)) return false;
		auto& Stats = Output.Observations;
		if (!Receiver && !Shadow && Stats.ResourcePreparationRejectedDraws) return false;

		if (Selection.BuildRequests.empty())
		{
			if (Receiver || Shadow) DispatchPassSetup(Output);
			return true;
		}
		FStaticMeshBatchCaptureContext Materials;
		const auto Level = View.GetFeatureLevel();
		const auto* Default = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level);
		const auto* DefaultMaterial = Default && Materials.ResolveMaterial(Default) ? Default->GetMaterialNoFallback(Level) : nullptr;
		const bool Wireframe = Receiver && View.Settings.Mode.RasterMode == ERasterMode::Wireframe;
		std::unordered_map<const FMaterialRenderProxy*, const FMeshMaterialUniforms*> Uniforms;
		Output.DynamicCommands.reset(new FDynamicMeshCommandBuildContext);
		auto& Work = *Output.DynamicCommands;
		std::array<uint32, MeshPassSlotCount> NumElements{};
		std::array<std::vector<FDynamicMeshCommandBuildRequest>, MeshPassSlotCount> PassRequests;
		std::array<std::unique_ptr<FMeshPassProcessor>, MeshPassSlotCount> Processors;
		auto ProcessorFor = [&](P Type) -> FMeshPassProcessor& {
			auto& Processor = Processors[static_cast<size_t>(Type)];
			if (!Processor) Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Type);
			return *Processor;
		};
		Work.Primitives.reserve(Selection.BuildRequests.size());
		for (const auto& Request : std::exchange(Selection.BuildRequests, {}))
		{
			const auto* Info = Request.Info;
			auto* Item = Request.Relevance;
			const bool Spline = Info->GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
			++(Spline ? Stats.VisibleSplineCandidates : Stats.VisibleLocalCandidates);
			Stats.ProjectedSizeFallbacks += Item->ViewFact.Projected.Status != EProjectedScreenSizeStatus::Valid;
			bool Missing = Item->Dynamic && Item->Dynamic->bResourceFailure;
			auto Submit = [&](const FMeshBatch& Mesh, const FMatrix& LocalToWorld, const FGPUScenePrimitiveData& Data,
				uint64 RequestedPasses = UINT64_MAX) {
				const auto* Binding = dynamic_cast<const FVertexFactoryInputBinding*>(Mesh.Binding.get());
				const auto Factory = FindMeshVertexFactory(Mesh.FactoryKey);
				if (!Data.HasInstanceId() || !Binding || !Binding->Declaration || Binding->Streams.empty()
					|| !Factory || Factory->GetLayoutKey() != Mesh.LayoutKey || !Mesh.Winding)
				{
					Missing = true;
					return;
				}
				for (uint32 Index = 0; Index < Mesh.GetNumElements(); ++Index)
				{
					const auto Element = Mesh.GetElement(Index);
					const auto* Proxy = Materials.ResolveMaterial(Element.MaterialRenderProxy);
					const auto* Requested = Proxy ? Proxy->GetMaterialNoFallback(Level) : nullptr;
					if (!Requested) { Missing = true; continue; }
					const auto& Props = Requested->GetRenderingThreadProperties();
					if (Mode == ERenderPreparationMode::SkyCapture && !Props.bIsSky) continue;
					const bool GBuffer = !Shadow && Factory->Supports(MaterialMeshPassGBuffer, Element.Draw);
					const auto Metadata = FMeshDrawCommandMetadata::Build(Element.Draw, Binding->DeclarationElements,
						Props.BlendMode, Mesh.bFetchInstanceCountFromScene && !Data.GetInstanceCountOverride()
							? EMeshInstanceSource::SceneRow : GetMeshInstanceSource(Mesh), Spline, GBuffer);
					const auto Bucket = Metadata.BasePass;
					const bool Translucent = Bucket == EMeshBasePass::Translucent;
					const auto Type = SelectMeshPassForView(Mode, Deferred, Props.bIsSky, Bucket,
						Props.ShadingModel == EMaterialShadingModel::SingleLayerWater);
					auto& Processor = ProcessorFor(Type);
					if (!Factory->Supports(Processor.GetVertexFactoryPass(), Element.Draw)
						|| !Processor.ShouldDrawBatch(Props, *Factory, Info->GetProxy().GetRenderParticipation(), GBuffer)) continue;
					FMeshDrawInstance Instance{.SceneData = Data, .Metadata = Metadata,
						.PrimitiveId = Info->GetId().Value, .SectionId = Element.ElementId};
					if (!Shadow && Translucent && !Instance.SetTranslucentSortDepth(View, Mesh.WorldBounds.GetCenter(),
						LocalToWorld, Element.LocalBounds.bIsValid ? std::optional{Element.LocalBounds.GetCenter()} : std::nullopt))
						continue;
					// Translucent elements need individual sort centers and picking needs individual ID ranges.
					uint64 Mask = 1;
					uint32 Count = 1;
					size_t Triangles = Element.Draw.Topology == EGeometryTopology::TriangleList ? Element.Draw.ElementCount / 3 : 0;
					while (!Picking && !Translucent && Mesh.GeometryRecord && Count < 64 && Index + Count < Mesh.GetNumElements())
					{
						const auto Next = Mesh.GetElement(Index + Count);
						if (Next.MaterialRenderProxy != Element.MaterialRenderProxy || Next.Draw.Topology != Element.Draw.Topology
							|| Next.Draw.InstanceCount != Element.Draw.InstanceCount || Next.Draw.bIndexed != Element.Draw.bIndexed
							|| !Factory->Supports(Processor.GetVertexFactoryPass(), Next.Draw)
							|| (!Shadow && Factory->Supports(MaterialMeshPassGBuffer, Next.Draw) != GBuffer)) break;
						if (Next.Draw.Topology == EGeometryTopology::TriangleList) Triangles += Next.Draw.ElementCount / 3;
						Mask |= uint64(1) << Count++;
					}
					Stats.ResourcePreparationAttemptedDraws += Count;
					if (IsMeshSelectionTraceEnabled())
						TraceMeshSelection(&View, Type, !Item->Dynamic ? "published_rebuild" : Spline ? "spline"
							: Mesh.PrimitiveIdMode == EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData ? "dynamic_row"
							: Mesh.InstanceRuns ? "runs" : Mesh.bFetchInstanceCountFromScene ? "dense"
							: Mesh.InstanceSceneDataId.IsValid() ? "row" : "provider", Count);
					Stats.PersistentCommandMisses += Count;
					const auto Queue = [&](FMeshPassProcessor& Target) {
						auto* SelectedProxy = Proxy;
						FMeshPassShaders Shaders;
						const auto* Material = Target.SelectMaterial(*Requested, SelectedProxy, DefaultMaterial, Default,
							*Factory, Level, GBuffer, Shaders);
						if (!Material) return false;
						auto& Ranges = Uniforms[SelectedProxy];
						if (!Ranges)
						{
							if (auto* Counts = GetMeshWorkCounts()) ++Counts->MaterialChecks;
							const auto& Cache = SelectedProxy->GetUniformExpressionCache();
							const auto& Program = Material->GetRenderingThreadShaderMap();
							if (!Cache.IsUpToDate(Program.get())) SurfaceMaterials.UpdateDeferredMaterials(Commands);
							FMeshMaterialUniforms Captured;
							if (!Cache.IsUpToDate(Program.get()) ||
								!SurfaceMaterials.ResolveCollectionUniforms_RenderThread(&Scene, *Program, Captured.CollectionUniforms)) return false;
							Captured.Uniform = Cache.GetRetainedUniformRange();
							Ranges = &Output.MaterialUniforms.emplace_back(std::move(Captured));
						}
						const auto Slot = static_cast<size_t>(Target.GetPass());
						NumElements[Slot] += Count;
						PassRequests[Slot].emplace_back(Mesh, *Binding, Factory, *Requested, *Material, std::move(Shaders), SelectedProxy,
							*Ranges, Instance, Index, Mask, Work.Sources.size(), Wireframe);
						return true;
					};
					bool Queued = (RequestedPasses & MeshPassMask(Type)) && Queue(Processor);
					if (Type == P::SingleLayerWater && (RequestedPasses & MeshPassMask(P::SingleLayerWaterDepth)))
						Queued |= Queue(ProcessorFor(P::SingleLayerWaterDepth));
					if (Queued)
					{
						// Lighting needs pass relevance before asynchronous generation reports success.
						if (Receiver && !Props.bIsSky && Props.ShadingModel != EMaterialShadingModel::Unlit)
							Output.LitMeshPassMask |= MeshPassMask(Type);
						Work.Sources.push_back({Mesh, Triangles * std::max(1u, Data.GetInstanceCountOverride()), Count, Bucket, Type});
					}
					else { Missing = true; Stats.ResourcePreparationRejectedDraws += Count; }
					Index += Count - 1;
				}
			};
			if (Item->Dynamic)
			{
				for (const auto& Mesh : Item->Dynamic->Batches)
				{
					if (Mesh.PrimitiveIdMode == EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData)
					{
						const auto Data = Output.GPUSceneView.WriteDynamicPrimitive(Mesh);
						if (!Data.HasInstanceId()) return false;
						Submit(Mesh, Mesh.LocalToWorld, Data);
					}
					else
					{
						const auto Data = Output.GPUSceneView.GetPersistentInstance(*Info, Mesh);
						if (Data) Submit(Mesh, Mesh.LocalToWorld, *Data);
						else if (Data.error() != EInstanceSelectionError::Empty) return false;
					}
				}
				Output.DynamicMeshes.push_back(std::move(Item->Dynamic));
			}
			if (!Item->UncachedMeshes.empty())
			{
				const auto& List = Info->GetStaticMeshes();
				if (auto* Counts = GetMeshWorkCounts()) Counts->UncachedStaticMeshes += Item->UncachedMeshes.size();
				for (const auto& [Index, Passes] : Item->UncachedMeshes)
				{
					const auto& Mesh = Work.Uncached.emplace_back(List->Meshes.at(Index).CaptureMeshBatch(*Info, Materials));
					const auto Data = Output.GPUSceneView.GetPersistentInstance(*Info, Mesh);
					if (!Data)
					{
						if (Data.error() == EInstanceSelectionError::Empty) continue;
						return false;
					}
					if (Mesh.bFetchInstanceCountFromScene && (Picking || Info->GetStaticMeshRelevance(Index).RequiresIndividualRows(Mesh)))
					{
						const auto* Rows = Info->GetProxy().GetInstanceSceneDataBuffers();
						if (!Rows) return false;
						Data->ForEachInstanceRange([&](uint32 First, uint32 Count) {
							for (uint32 Row = First; Row < First + Count; ++Row)
							{
								const auto& World = Rows->GetWorldByRelativeId(Row - Data->InstanceId);
								Submit(Mesh, World.LocalToWorld, {Row}, Passes);
							}
						});
					}
					else Submit(Mesh, Info->GetProxy().GetLocalToWorld(), *Data, Passes);
				}
			}
			Work.Primitives.push_back({Work.Sources.size(), Spline, Missing, Item->bHasCachedCommands});
		}
		if (Output.GPUSceneView.NumDynamicInstances != NumDynamic) return false;

		for (size_t Slot = 0; Slot < MeshPassSlotCount; ++Slot)
		{
			if (PassRequests[Slot].empty())
			{
				if ((Receiver || Shadow) && Output.Entries[Slot]) Output.Entries[Slot]->DispatchPassSetup();
				continue;
			}
			auto& Pass = Output.Get(static_cast<P>(Slot));
			Pass.ReservePassInputs(NumElements[Slot]);
			auto Generate = [&Pass, &Work, Processor = std::move(Processors[Slot]), Inputs = std::move(PassRequests[Slot]),
				Bias, Picking, Cmd = Picking ? &Commands : nullptr, Time = View.MaterialTimeSeconds] {
				DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GenerateDynamicMeshDrawCommands");
				FDynamicPassMeshDrawListContext List(Pass);
				Processor->SetDrawListContext(&List);
				for (const auto& Input : Inputs)
				{
					auto& Result = Work.Sources[Input.Source];
					auto& Built = Processor->GetPass() == EMeshPipelinePass::SingleLayerWaterDepth
						? Result.bDepthBuilt : Result.bBuilt;
					Built = Processor->AddMeshBatch(Input, Bias, Picking, Cmd, Time);
				}
			};
			if (Receiver || Shadow) Pass.DispatchPassSetup(NumElements[Slot], std::move(Generate));
			else Generate();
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
		size_t Current = 0;
		for (const auto& [End, Spline, Failed, HasCachedCommands] : Work->Primitives)
		{
			const auto Before = Stats.SelectedSections;
			bool Missing = Failed;
			const FMeshBatch* Accepted = nullptr;
			while (Current < End)
			{
				const auto& Source = Work->Sources[Current++];
				const auto& Mesh = Source.Mesh;
				const auto Built = Source.bBuilt + Source.bDepthBuilt;
				const auto Count = Source.Count;
				if (!Built) { Missing = true; Stats.ResourcePreparationRejectedDraws += Count; continue; }
				Stats.DynamicBuilds += Built;
				if (Accepted != &Mesh)
				{
					Accepted = &Mesh;
					Stats.ResourceFallbacks += Mesh.SelectedLOD != Mesh.RequestedLOD;
					Stats.AcceptedSplineDynamicUpdates += Mesh.AcceptedDynamicUpdates;
				}
				const auto Triangles = Source.Triangles;
				Stats.ResourcePreparationSuccessfulDraws += Count;
				Stats.SelectedSections += Count;
				const auto Bucket = Source.Bucket;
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
