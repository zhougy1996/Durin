#include "Profiling/Profiling.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/SceneVisibility.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "Math/Operations.h"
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
	namespace
	{
		auto FinalizeExecution(
			FMeshDrawCommandPassSet& ResolvedView,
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
		check(Observations.AttemptedDraws == Observations.SuccessfulDraws + Observations.RejectedDraws);
	}
	namespace RendererPrivate
	{
		struct FStaticMeshCommandBuildContext
		{
			using FUniforms = FMeshMaterialUniforms;
			struct FInputs
			{
				FSceneRenderPreparationConfig Config;
				FRenderResourceGeneration Generation;
				const FMaterialRenderProxy* DefaultProxy = nullptr;
				std::shared_ptr<const FMaterial> Default;
				std::unordered_map<const FUniformExpressionCache*, FUniforms> Uniforms;
			};
			struct FPrimitive
			{
				FPrimitiveSceneInfoRef Owner;
				FPrimitiveComponentId Id;
				uint64 Revision;
				std::shared_ptr<const FStaticMeshBatchList> List;
				FPrimitiveRenderParticipation Participation;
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
					Proxy.GetRenderParticipation());
				Source.Meshes.reserve(List->Meshes.size());
				for (const auto& Mesh : List->Meshes)
				{
					const auto& Frozen = Source.Meshes.emplace_back(Mesh.CaptureMeshBatch(*Info, Materials));
					const auto& Material = Frozen.StaticInputs->Material;
					if (!Material || !Mesh.bSupportsCachingMeshDrawCommands) continue;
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
					Relevance.BasePass = Properties.BlendMode == EMaterialBlendMode::Masked ? EMeshBasePass::Masked
						: Properties.BlendMode == EMaterialBlendMode::Translucent ? EMeshBasePass::Translucent : EMeshBasePass::Opaque;
					const auto Element = Mesh.GetElement(0);
					Relevance.SectionId = Element.ElementId;
					Relevance.InstanceCount = Element.Draw.InstanceCount;
					if (Element.Draw.Topology == EGeometryTopology::TriangleList)
						Relevance.Triangles = Element.Draw.ElementCount / 3;
					if (Relevance.BasePass == EMeshBasePass::Translucent && Element.LocalBounds.bIsValid)
						Relevance.LocalSortCenter = Element.LocalBounds.GetCenter();
					Relevance.bSky = Properties.bIsSky;
					Relevance.bWater = Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater;
					Relevance.bLit = !Properties.bIsSky && Properties.ShadingModel != EMaterialShadingModel::Unlit;
					const auto* Binding = dynamic_cast<const FVertexFactoryInputBinding*>(Mesh.Binding.get());
					Relevance.bCanInstance = Binding && Relevance.BasePass != EMeshBasePass::Translucent
						&& Relevance.InstanceCount == 1
						&& std::ranges::none_of(Binding->DeclarationElements, [](const auto& Element) {
							return Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance;
						});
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
						if (Primitive.List->Meshes[Index].bSupportsCachingMeshDrawCommands)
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
			Context->Current->Relevances[Input.StaticMeshIndex].CommandInfosMask |= MeshPassMask(Input.ShaderBindings.GetDrawKey().Selection.Pass);
			Context->Entries.emplace_back(Context->Current, FCachedMeshDrawCommandStorage::MakeKey(
				{Context->Current->List, Input.StaticMeshIndex}, Input.Proxy,
				Input.ShaderBindings, Input.Material.Uniform.Buffer),
				&Input.Material, std::move(Command));
		}

		void FCachedPassMeshDrawListContextDeferred::DeferredFinalizeMeshDrawCommands(FContexts& Contexts,
			FCachedMeshDrawCommandStorage& Storage)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PublishStaticMeshCommands");
			// Neighboring primitives often share a pipeline. A variant is only a
			// lookup hint. Reuse still requires the complete initializer to match.
			std::array<FGraphicsMinimalPipelineStateId, MeshPassSlotCount> LastPipelines{};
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
					auto& Last = LastPipelines[static_cast<size_t>(Key.Pipeline.Selection.Pass)];
					const auto& State = *Entry.Command.CachedPipelineId;
					if (!Last || *Last != State) Last = GetPersistentPipelineStateId(State);
					Key.Pipeline.PipelineId = Last;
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
		if (!Support.Factory)
		{
			Support.Binding = std::dynamic_pointer_cast<const FVertexFactoryInputBinding>(Batch.Binding);
			Support.Factory = FindMeshVertexFactory(Batch.FactoryKey);
		}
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
		const auto* Selected = SelectMaterial(*Requested, Proxy, Inputs.Default.get(), Inputs.DefaultProxy,
			*Factory, Inputs.Config.FeatureLevel, bSupportsGBuffer);
		if (!Selected) return;
		const auto& Material = *Selected;
		const auto Found = Inputs.Uniforms.find(&Proxy->GetUniformExpressionCache());
		if (Found == Inputs.Uniforms.end()) return;
		const auto& Uniforms = Found->second;

		// Shader types depend on the material, factory and pass, not depth or MRT count.
		FMeshPassProcessorBatch PassBatch{Material.GetRenderingThreadProperties(), *Factory, {},
			Element.Draw.Topology, Source.Participation, bSupportsGBuffer};
		FMeshPassShaders Shaders;
		if (!PrepareShaders(PassBatch, Material.GetRenderingThreadShaderMap(), Shaders)) return;
		auto& State = PassBatch.PipelineState;
		const auto& RasterMaterial = GetPass() == EMeshPipelinePass::ShadowDepth ? *Requested : Material;
		State = MakeMeshPipelineState(RasterMaterial.GetRenderingThreadProperties(), {.bReverseCulling = Batch.Winding < 0});
		FMeshPassShaderBindings Pipeline;
		if (!PreparePipeline(PassBatch, Shaders, Binding->Declaration, Pipeline)) return;
		const FMeshDrawCommandBuildInput Input{.Binding = Binding.get(), .Mesh = Batch, .ShaderMap = Material.GetRenderingThreadShaderMap().get(), .Proxy = Proxy,
			.ShaderBindings = Pipeline, .Material = Uniforms, .StaticMeshIndex = static_cast<uint32>(StaticMeshId)};
		if (const auto Result = BuildMeshDrawCommands(PassBatch, Input); !Result)
			DURIN_ERROR("Static mesh command build failed: pass={}, error={}", static_cast<uint8>(GetPass()), Result.Error);
	}


	namespace RendererPrivate
	{
		// Owner-thread services borrowed for the duration of AddMeshBatch.
		struct FFrameMeshCommandBuildContext
		{
			FRHICommandListImmediate& Commands;
			FScene& Scene;
			const FSceneView& View;
			FSurfaceMaterialResources& Materials;
			FMeshDrawCommandPassSet& Output;
			FHitProxyPassBindings* Picking;
			std::optional<std::array<float, 3>> Bias;
			const FMaterialRenderProxy* DefaultProxy;
			const FMaterial* Default;
			bool bWireframe;
			std::unordered_map<const FMaterialRenderProxy*, const FMeshMaterialUniforms*> Uniforms;
		};
	}

	auto FMeshPassProcessor::AddMeshBatch(FFrameMeshCommandBuildContext& Context, const FMeshBatch& Mesh, uint32 Index, uint64 Mask,
		const FVertexFactoryInputBinding& Binding, const FMeshVertexFactoryImplementation& Factory,
		const FMaterial& Requested, const FMaterialRenderProxy* Proxy, const FMeshDrawInstance& Instance) const -> bool
	{
		const auto Element = Mesh.GetElement(Index);
		const auto Level = Context.View.GetFeatureLevel();
		const auto* Material = SelectMaterial(Requested, Proxy, Context.Default, Context.DefaultProxy,
			Factory, Level, Instance.bSupportsGBuffer);
		if (!Material) return false;
		const auto& Program = Material->GetRenderingThreadShaderMap();
		const auto& Cache = Proxy->GetUniformExpressionCache();
		auto& Uniforms = Context.Uniforms[Proxy];
		if (!Uniforms)
		{
			if (auto* Counts = GetMeshWorkCounts()) ++Counts->MaterialChecks;
			if (!Cache.IsUpToDate(Program.get())) Context.Materials.UpdateDeferredMaterials(Context.Commands);
			FMeshMaterialUniforms Ranges;
			if (!Cache.IsUpToDate(Program.get()) ||
				!Context.Materials.ResolveCollectionUniforms_RenderThread(&Context.Scene, *Program, Ranges.CollectionUniforms)) return false;
			Ranges.Uniform = Cache.GetRetainedUniformRange();
			Uniforms = &Context.Output.MaterialUniforms.emplace_back(std::move(Ranges));
		}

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
		const auto& Raster = GetPass() == EMeshPipelinePass::ShadowDepth ? Requested : *Material;
		const auto State = MakeMeshPipelineState(Raster.GetRenderingThreadProperties(), {
			.bWireframe = Context.bWireframe, .bReverseCulling = Reverse, .bOrientationChanging = ChangesOrientation});
		const FMeshPassProcessorBatch Batch{Material->GetRenderingThreadProperties(), Factory, State,
			Element.Draw.Topology, {}, Instance.bSupportsGBuffer};
		FMeshPassShaders Shaders;
		FMeshPassShaderBindings Pipeline;
		if (!PrepareShaders(Batch, Program, Shaders) || !PreparePipeline(Batch, Shaders, Binding.Declaration, Pipeline)) return false;
		FMeshDrawCommandBuildInput Input{.Binding = &Binding, .Mesh = Mesh, .ShaderMap = Program.get(),
			.Proxy = Proxy, .ShaderBindings = Pipeline, .Material = *Uniforms, .ElementIndex = Index, .RasterBias = Context.Bias};
		auto* Picking = Context.Picking;
		const auto Count = Instance.InstanceCount;
		if (Picking)
		{
			if (Mesh.InstanceRuns || uint64(Picking->DirectIds.size()) + Count > UINT32_MAX / sizeof(uint32)) return false;
			for (const auto& Texture : Cache.Representation.GetResources())
				if (Texture.Reference)
					Picking->bFrameDependent |= EnumHasAnyFlags(Texture.Reference->GetReferencedTexture_RenderThread()->GetFlags(),
						ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::Storage);
			Picking->bFrameDependent |= Context.View.MaterialTimeSeconds < 0 && Shaders.MaterialShaders.UsesMaterialView();
			const auto It = Picking->Ids.find(Instance.PrimitiveId);
			struct FIdUniform { std::array<uint32, 4> Id; FVector4f ViewOrigin; };
			const FIdUniform Id{{It == Picking->Ids.end() ? 0u : It->second, 0, 0, 0}, FVector4f(0.f)};
			Input.HitProxy = Picking->IdUniforms.emplace_back(Context.Commands.CreateUniformBufferRange(&Id, sizeof(Id)));
			Input.InstanceIdOffset = static_cast<uint32>(Picking->DirectIds.size());
			Picking->DirectIds.insert(Picking->DirectIds.end(), Count, Instance.SceneData.InstanceId);
		}
		else Input.FirstInstanceInput = static_cast<uint32>(DrawListContext->GetDynamicPass()->GetInstances().size());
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
		if (auto* Counts = GetMeshWorkCounts()) ++Counts->DynamicBuilds;
		++Context.Output.Observations.DynamicBuilds;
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
		if (!Selection.AppendStaticCommands(Scene, Output, Bias)) return false;
		auto& Stats = Output.Observations;
		if (!Receiver && !Shadow && Stats.ResourcePreparationRejectedDraws) return false;

		std::vector<FDynamicPrimitiveShaderData> Rows;
		for (const auto& [Info, Item] : Selection.BuildRequests)
		{
			if (Info->GetScene() != &Scene) return false;
			if (!Item->Dynamic) continue;
			for (const auto& Batch : Item->Dynamic->Batches)
				if (Batch.PrimitiveIdMode == EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData)
					Rows.push_back({Batch.LocalToWorld, Batch.WorldBounds, Batch.CustomPrimitiveData, Batch.CustomInstanceData});
		}
		if (!Output.GPUSceneView.Bind(Dynamic, Selection.PersistentRevision, Rows)) return false;
		if (Selection.BuildRequests.empty()) return true;
		uint32 NextDynamic = Output.GPUSceneView.FirstDynamicInstance;
		FStaticMeshBatchCaptureContext Materials;
		const auto Level = View.GetFeatureLevel();
		const auto* Default = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level);
		FFrameMeshCommandBuildContext Context{Commands, Scene, View, SurfaceMaterials, Output, Picking, Bias, Default,
			Default && Materials.ResolveMaterial(Default) ? Default->GetMaterialNoFallback(Level) : nullptr,
			Receiver && View.Settings.Mode.RasterMode == ERasterMode::Wireframe};
		std::array<std::optional<FDynamicPassMeshDrawListContext>, MeshPassSlotCount> Lists;
		std::array<std::unique_ptr<FMeshPassProcessor>, MeshPassSlotCount> Processors;
		auto ProcessorFor = [&](P Type) -> FMeshPassProcessor& {
			const auto Slot = static_cast<size_t>(Type);
			if (!Processors[Slot])
			{
				auto& Pass = Output.Get(Type);
				Pass.ReservePassInputs(Selection.BuildRequests.size());
				Processors[Slot] = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Type, &Lists[Slot].emplace(Pass));
			}
			return *Processors[Slot];
		};
		for (auto& [Info, Item] : Selection.BuildRequests)
		{
			const bool Spline = Info->GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
			++(Spline ? Stats.VisibleSplineCandidates : Stats.VisibleLocalCandidates);
			Stats.ProjectedSizeFallbacks += Item->ViewFact.Projected.Status != EProjectedScreenSizeStatus::Valid;
			const auto Before = Stats.SelectedSections;
			bool Missing = Item->Dynamic && Item->Dynamic->bResourceFailure;
			auto Submit = [&](const FMeshBatch& Mesh, const FMatrix& LocalToWorld) {
				const auto Data = Mesh.PrimitiveIdMode == EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData
					? FGPUScenePrimitiveData{NextDynamic++} : Output.GPUSceneView.GetPersistentInstance(*Info, Mesh);
				const auto* Binding = dynamic_cast<const FVertexFactoryInputBinding*>(Mesh.Binding.get());
				const auto Factory = FindMeshVertexFactory(Mesh.FactoryKey);
				if (!Data.HasInstanceId() || !Binding || !Binding->Declaration || Binding->Streams.empty()
					|| !Factory || Factory->GetLayoutKey() != Mesh.LayoutKey || !Mesh.Winding)
				{
					Missing = true;
					return;
				}
				const auto First = Stats.SelectedSections;
				for (uint32 Index = 0; Index < Mesh.GetNumElements(); ++Index)
				{
					const auto Element = Mesh.GetElement(Index);
					if (!Mesh.GeometryRecord)
					{
						if (auto* Counts = GetMeshWorkCounts()) ++Counts->InputChecks;
						if (ValidateMeshGeometryInputs(*Binding, Element.Draw, Element.Vertices, Element.InstanceStreams)
							!= EGeometrySubmissionOutcome::Submitted) { Missing = true; continue; }
					}
					const auto* Proxy = Materials.ResolveMaterial(Element.MaterialRenderProxy);
					const auto* Requested = Proxy ? Proxy->GetMaterialNoFallback(Level) : nullptr;
					if (!Requested) { Missing = true; continue; }
					const auto& Props = Requested->GetRenderingThreadProperties();
					if (Mode == ERenderPreparationMode::SkyCapture && !Props.bIsSky) continue;
					const bool Translucent = Props.BlendMode == EMaterialBlendMode::Translucent;
					const auto Bucket = Translucent ? EMeshBasePass::Translucent :
						Props.BlendMode == EMaterialBlendMode::Masked ? EMeshBasePass::Masked : EMeshBasePass::Opaque;
					const auto Type = SelectMeshPassForView(Mode, Deferred, Props.bIsSky, Bucket,
						Props.ShadingModel == EMaterialShadingModel::SingleLayerWater);
					const bool GBuffer = !Shadow && Factory->Supports(MaterialMeshPassGBuffer, Element.Draw);
					auto& Processor = ProcessorFor(Type);
					if (!Factory->Supports(Processor.GetVertexFactoryPass(), Element.Draw)
						|| !Processor.ShouldDrawBatch(Props, *Factory, Info->GetProxy().GetRenderParticipation(), GBuffer)) continue;
					double Depth = 0;
					if (Translucent)
					{
						auto Center = Mesh.WorldBounds.GetCenter();
						if (Element.LocalBounds.bIsValid)
						{
							const auto World = LocalToWorld * FVector4(Element.LocalBounds.GetCenter(), 1.0);
							if (Math::IsFinite(World)) Center = FVector3(World);
						}
						Depth = ComputeTranslucentSortDepth(View, Center);
						if (!std::isfinite(Depth)) continue;
					}
					const bool CanInstance = !Translucent && !Spline && Element.Draw.InstanceCount == 1
						&& std::ranges::none_of(Binding->DeclarationElements, [](const auto& E) {
							return E.InputRate == FRHIVertexElementIdentity::EInputRate::Instance;
						});
					const FMeshDrawInstance Instance{.SceneData = Data, .InstanceCount = Element.Draw.InstanceCount,
						.BasePass = Bucket, .bSpline = Spline, .bSupportsGBuffer = GBuffer,
						.bSupportsDynamicInstancing = CanInstance && !Mesh.InstanceRuns,
						.bSupportsInstanceCulling = Element.Draw.bIndexed && (Mesh.InstanceRuns || (CanInstance && Mesh.InstanceSceneDataId.IsValid())),
						.bForceCulling = bool(Mesh.InstanceRuns), .SortDepth = Depth,
						.PrimitiveId = Info->GetId().Value, .SectionId = Element.ElementId};
					// Only published geometry can skip further stream validation. Translucent
					// elements need individual sort centers and picking needs individual ID ranges.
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
					Stats.PersistentCommandMisses += Count;
					bool Built = Processor.AddMeshBatch(Context, Mesh, Index, Mask, *Binding, *Factory, *Requested, Proxy, Instance);
					if (Type == P::SingleLayerWater)
						Built |= ProcessorFor(P::SingleLayerWaterDepth).AddMeshBatch(Context, Mesh, Index, Mask, *Binding, *Factory, *Requested, Proxy, Instance);
					Index += Count - 1;
					if (!Built) { Missing = true; Stats.ResourcePreparationRejectedDraws += Count; continue; }
					Stats.ResourcePreparationSuccessfulDraws += Count;
					Stats.SelectedSections += Count;
					if (Type != P::GBuffer) Output.GBufferSkippedSources[Spline] += Count;
					const bool Lit = !Props.bIsSky && Props.ShadingModel != EMaterialShadingModel::Unlit;
					Selection.bDeferredLit |= Lit && Type == P::GBuffer;
					Selection.bForwardLit |= Lit && (Type == P::Forward || Type == P::SortedTranslucency);
					Stats.SelectedTriangles += Triangles;
					if (Spline) { Stats.PreparedSplineSections += Count; Stats.PreparedSplineTriangles += Triangles; }
					switch (Bucket)
					{
					case EMeshBasePass::Opaque: Stats.OpaqueSections += Count; Stats.OpaqueTriangles += Triangles; break;
					case EMeshBasePass::Masked: Stats.MaskedSections += Count; Stats.MaskedTriangles += Triangles; break;
					case EMeshBasePass::Translucent: Stats.TranslucentSections += Count; Stats.TranslucentTriangles += Triangles; break;
					}
				}
				if (Stats.SelectedSections != First)
				{
					Stats.ResourceFallbacks += Mesh.SelectedLOD != Mesh.RequestedLOD;
					Stats.AcceptedSplineDynamicUpdates += Mesh.AcceptedDynamicUpdates;
				}
			};
			if (Item->Dynamic)
			{
				for (const auto& Mesh : Item->Dynamic->Batches) Submit(Mesh, Mesh.LocalToWorld);
				Output.DynamicMeshes.push_back(std::move(Item->Dynamic));
			}
			else
			{
				const auto& List = Info->GetStaticMeshes();
				if (!List) return false;
				if (auto* Counts = GetMeshWorkCounts()) Counts->UncachedStaticMeshes += Item->UncachedMeshes.size();
				for (const auto Index : Item->UncachedMeshes)
					Submit(List->Meshes.at(Index).CaptureMeshBatch(*Info, Materials), Info->GetProxy().GetLocalToWorld());
			}
			if (Missing)
			{
				if (!Receiver && !Shadow) return false;
				++Stats.Withheld;
			}
			if (Stats.SelectedSections != Before) ++(Spline ? Stats.PreparedSplinePrimitives : Stats.PreparedLocalPrimitives);
			else { ++Stats.RejectedPrimitives; Stats.RejectedSplinePrimitives += Spline; }
		}
		Selection.BuildRequests.clear();
		return true;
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
			CommandList, Range.FirstCommand, Range.NumCommands, {.PassParameters = PassParameters});
		ResolvedView.Observations.AttemptedDraws += Result.Attempted;
		ResolvedView.Observations.SuccessfulDraws += Result.Successful;
		ResolvedView.Observations.RejectedDraws += Result.Rejected;
		ResolvedView.Observations.NativeDrawSubmissions += Result.NativeSubmissions;
	}

	auto FStaticMeshRenderer::FinalizeExecution_RenderThread(
		FMeshDrawCommandPassSet& ResolvedView
	) -> void
	{
		check(IsInRenderingThread());
		FinalizeExecution(ResolvedView, ResolvedView.Observations.AttemptedDraws);
	}
} // namespace Durin
