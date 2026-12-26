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
#include "Renderers/MeshVertexFactory.h"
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
		struct FStaticMeshCommandInputs
		{
			FSceneRenderPreparationConfig Config;
			const FMaterialRenderProxy* DefaultProxy = nullptr;
			std::shared_ptr<const FMaterial> Default;
			std::unordered_map<const FMaterialRenderProxy*, FMeshMaterialUniforms> Uniforms;
		};

		struct FStaticMeshPrimitive
		{
			const FStaticMeshCommandInputs& Inputs;
			FPrimitiveSceneInfo& Owner;
			FPrimitiveRenderParticipation Participation;
			int8 Winding;
			FMeshDeformationRasterState Deformation;
		};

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

			std::shared_ptr<const FStaticMeshCommandInputs> Inputs;
			std::vector<FStaticMeshPrimitive> Primitives;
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

		auto FCachedPassMeshDrawListContextDeferred::Capture(FScene& Scene, std::span<FPrimitiveSceneInfo* const> Primitives,
			const FSceneRenderPreparationConfig& Config) -> FContexts
		{
			CheckRenderingThread();
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CaptureStaticMeshPrimitives");
			auto Inputs = std::make_shared<FStaticMeshCommandInputs>();
			Inputs->Config = Config;
			const auto CaptureMaterial = [&](const FMaterial& Material, const FMaterialRenderProxy& Proxy) {
				const auto& Cache = Proxy.GetUniformExpressionCache();
				const auto& Map = Material.GetRenderingThreadShaderMap();
				if (Inputs->Uniforms.contains(&Proxy) || !Cache.IsUpToDate(Map.get())) return;
				FMeshMaterialUniforms Uniforms;
				Uniforms.Uniform = Cache.GetRetainedUniformRange();
				if (!FSurfaceMaterialResources::ResolveCollectionUniforms_RenderThread(&Scene, *Map, Uniforms.CollectionUniforms)) return;
				Inputs->Uniforms.emplace(&Proxy, std::move(Uniforms));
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
				require(Info->StaticMeshCommandInfos.empty());
				if (Ranges.empty() || Ranges.back().Context->Primitives.size() == BatchSize)
					Ranges.emplace_back().Context->Inputs = Inputs;
				const auto& Proxy = Info->GetProxy();
				const auto Deformation = Info->GetKind() == EPrimitiveSceneProxyKind::SplineMesh
					? Info->GetSplineMeshProxy().GetDeformationRaster() : FMeshDeformationRasterState{};
				Ranges.back().Context->Primitives.emplace_back(*Inputs, *Info, Proxy.GetRenderParticipation(),
					Proxy.GetWinding(), Deformation);
				for (size_t Index = 0; Index < List->Meshes.size(); ++Index)
				{
					const auto& Mesh = List->Meshes[Index];
					if (!ValidateMeshBatchValues(Info->GetWorldBounds(), Mesh.CustomPrimitiveData, Mesh.CustomInstanceData)) continue;
					const auto* Selected = Materials.ResolveMaterial(Mesh.RequestedMaterial);
					const auto* Material = Selected ? Selected->GetMaterialNoFallback(Selected->GetFeatureLevel()) : nullptr;
					if (!Material) continue;
					auto& Relevance = Info->StaticMeshRelevances[Index];
					Relevance.Material = Material->shared_from_this();
					Relevance.MaterialRenderProxy = Selected;
					if (Mesh.IsCacheEligible()) CaptureMaterial(*Material, *Selected);
				}
			}
			return Ranges;
		}

		auto FCachedPassMeshDrawListContextDeferred::Build() -> void
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.BuildStaticMeshCommandRange");
			require(Context->Inputs);
			struct FCandidate
			{
				const FStaticMeshPrimitive& Primitive;
				uint32 MeshIndex;
			};
			// Each primitive belongs to one range. Visibility waits for ordered publication.
			std::vector<FCandidate> Candidates;
			for (const auto& Primitive : Context->Primitives)
			{
				auto& Owner = Primitive.Owner;
				const auto& Meshes = Owner.GetStaticMeshes()->Meshes;
				const bool Spline = Owner.GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
				for (uint32 Index = 0; Index < Meshes.size(); ++Index)
				{
					const auto& Mesh = Meshes[Index];
					auto& Relevance = Owner.StaticMeshRelevances[Index];
					if (!Relevance.Material) continue;
					const auto& Properties = Relevance.Material->GetRenderingThreadProperties();
					const auto& Element = Mesh.GeometryRecord->GetElements()[Mesh.SegmentIndex];
					Relevance.bRequiresIndividualRows = Mesh.bFetchInstanceCountFromScene
						&& !Element.SupportsSceneInstanceRangeFor(Properties);
					Relevance.bSky = Properties.bIsSky;
					Relevance.bWater = Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater;
					Relevance.bLit = !Properties.bIsSky && Properties.ShadingModel != EMaterialShadingModel::Unlit;
					// Frame-only published batches still need pass classification during relevance.
					if (!Mesh.VertexFactory) continue;
					const auto& Binding = *Mesh.GeometryRecord->GetBinding();
					const bool GBuffer = Mesh.VertexFactory->GetShaderType(MaterialMeshPassGBuffer) != nullptr;
					Relevance.Metadata = FMeshDrawCommandMetadata::Build(Element.Draw, Binding.DeclarationElements,
						Properties.BlendMode, GetMeshInstanceSource(Mesh), Spline, GBuffer);
					Relevance.SectionId = Element.ElementId;
					if (Element.Draw.Topology == EGeometryTopology::TriangleList)
						Relevance.Triangles = Element.Draw.ElementCount / 3;
					if (Relevance.Metadata.BasePass == EMeshBasePass::Translucent && Element.LocalBounds.bIsValid)
						Relevance.LocalSortCenter = Element.LocalBounds.GetCenter();
					if (Relevance.CanCache(Mesh) && (Mesh.bFetchInstanceCountFromScene || Primitive.Winding))
						Candidates.emplace_back(Primitive, Index);
				}
			}
			if (Candidates.empty()) return;
			const auto& Settings = Context->Inputs->Config.Settings;
			const size_t CommonVariants = size_t(Settings.bForward) + size_t(Settings.bHybrid) + 1;
			Context->Entries.reserve(Candidates.size() * CommonVariants);
			for (size_t PassIndex = 0; PassIndex < MeshPassSlotCount; ++PassIndex)
			{
				const auto Pass = static_cast<EMeshPipelinePass>(PassIndex);
				if (!EnumHasAnyFlags(FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass), EMeshPassFlags::CachedMeshCommands)) continue;
				auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass, this);
				if (!Processor->IsEnabled(Context->Inputs->Config)) continue;
				for (const auto& [Primitive, Index] : Candidates)
				{
					auto& Owner = Primitive.Owner;
					const auto& Mesh = Owner.GetStaticMeshes()->Meshes[Index];
					auto& Relevance = Owner.StaticMeshRelevances[Index];
					const auto Before = Context->Entries.size();
					Processor->AddMeshBatch(Mesh, Relevance, Primitive);
					if (Context->Entries.size() == Before) continue;
					// Cacheable meshes emit at most one command for each pass.
					auto& Entry = Context->Entries.back();
					require(Context->Entries.size() == Before + 1 && Entry.Command.bFinalized);
					Entry.Owner = &Owner;
					Entry.MeshIndex = Index;
					Entry.Pass = Pass;
					Entry.BucketHash = Entry.Command.GetStateBucketHash(Mesh.GeometryRecord->GetBinding()->DeclarationElements);
					Relevance.CommandInfosMask |= MeshPassMask(Pass);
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

		void FCachedPassMeshDrawListContextDeferred::FinalizeCommand(FMeshDrawCommand& Command, const FMeshDrawInstance*, uint64)
		{
			require(!Command.bFinalized && Command.CachedPipelineId && !Command.CachedPipelineId.IsLocal());
			Command.bCached = true;
			Command.bFinalized = true;
		}

		void FCachedPassMeshDrawListContextDeferred::DeferredFinalizeMeshDrawCommands()
		{
			for (auto& Source : Context->Primitives)
			{
				size_t Count = 0;
				for (auto& Mesh : Source.Owner.StaticMeshRelevances)
				{
					Mesh.CommandInfosBase = static_cast<uint32>(Count);
					Count += std::popcount(Mesh.CommandInfosMask);
					require(Count <= INT32_MAX);
				}
				Source.Owner.StaticMeshCommandInfos.resize(Count);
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
		auto Ranges = FDeferred::Capture(*this, Dirty, Config);
		if (Ranges.empty()) return {};
		CacheMeshDrawCommandsTask = Graph.AddSetupTask([Ranges = std::move(Ranges)]() mutable {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.CacheStaticMeshDrawCommands");
			Tasks::ParallelFor("Renderer.BuildStaticMeshCommands", Ranges.size(),
				[&Ranges](uint64 Index) { Ranges[Index].Build(); });
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PublishStaticMeshCommands");
				for (auto& Range : Ranges) Range.DeferredFinalizeMeshDrawCommands();
				Ranges.clear();
			}
		}, Prerequisites);
		return CacheMeshDrawCommandsTask;
	}

	static auto MeshRasterOptions(int8 Winding, FMeshDeformationRasterState Deformation, bool Wireframe = false) -> FMeshPipelineRasterOptions
	{
		return {.bWireframe = Wireframe,
			.bReverseCulling = (Winding < 0) != Deformation.bReverseCulling,
			.bOrientationChanging = Deformation.bOrientationChanging};
	}

	auto FMeshPassProcessor::AddMeshBatch(const FStaticMeshBatch& Mesh, const FStaticMeshBatchRelevance& Relevance,
		const FStaticMeshPrimitive& Primitive) const -> void
	{
		const bool Shadow = GetPass() == EMeshPipelinePass::ShadowDepth;
		if (Shadow ? !Mesh.CastShadow : !Mesh.bUseForMaterial) return;
		const auto& Inputs = Primitive.Inputs;
		const auto& Requested = *Relevance.Material;
		const bool bSupportsGBuffer = !Shadow && Relevance.Metadata.bSupportsGBuffer;
		if (!IsMeshRelevant(Requested.GetRenderingThreadProperties(), Primitive.Participation, bSupportsGBuffer)) return;
		const auto* Proxy = Relevance.MaterialRenderProxy;
		FMaterialShaders Shaders;
		const auto* Selected = SelectMaterial(Requested, Proxy, Inputs.Default.get(), Inputs.DefaultProxy,
			*Mesh.VertexFactory, Inputs.Config.FeatureLevel, bSupportsGBuffer, Shaders);
		if (!Selected) return;
		const auto& Material = *Selected;
		const auto Found = Inputs.Uniforms.find(Proxy);
		if (Found == Inputs.Uniforms.end()) return;
		const auto& Uniforms = Found->second;

		const auto& RasterMaterial = Shadow ? Requested : Material;
		const auto Winding = Mesh.bFetchInstanceCountFromScene ? Mesh.Winding : Primitive.Winding;
		const auto Deformation = Relevance.Metadata.bSpline ? Primitive.Deformation : Mesh.DeformationRaster;
		const auto State = GetRenderState(RasterMaterial.GetRenderingThreadProperties(), MeshRasterOptions(Winding, Deformation));
		if (!BuildMeshDrawCommands(Mesh, *Mesh.GeometryRecord->GetBinding(), State, Shaders, Uniforms))
			DURIN_ERROR("Static mesh command build failed for pass {}", static_cast<uint8>(GetPass()));
	}


	namespace RendererPrivate
	{
		// One masked batch in a pass. Geometry stays in the provider or captured static batch.
		struct FDynamicMeshCommandBuildRequest
		{
			const FMeshBatch& Mesh;
			const FVertexFactoryInputBinding& Binding;
			FMaterialShaders Shaders;
			const FMeshMaterialUniforms& Uniforms;
			FMeshDrawInstance Instance;
			FMeshPassProcessorRenderState RenderState;
			uint32 Index;
			uint64 Mask;
			size_t Source;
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

	auto FMeshPassProcessor::AddMeshBatch(const FDynamicMeshCommandBuildRequest& Request) const -> bool
	{
		if (!BuildMeshDrawCommands(Request.Mesh, Request.Binding, Request.RenderState, Request.Shaders,
			Request.Uniforms, &Request.Instance, Request.Index, Request.Mask)) return false;
		if (auto* Counts = GetMeshWorkCounts())
			++Counts->DynamicBuilds;
		return true;
	}

	auto FStaticMeshRenderer::BuildMeshPasses(FRHICommandListImmediate& Commands, FScene& Scene,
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
		FStaticMeshBatchCaptureContext Materials;
		const auto Level = View.GetFeatureLevel();
		const auto* Default = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level);
		const auto* DefaultMaterial = Default && Materials.ResolveMaterial(Default) ? Default->GetMaterialNoFallback(Level) : nullptr;
		const bool Wireframe = Receiver && View.Settings.Mode.RasterMode == ERasterMode::Wireframe;
		std::unordered_map<const FMaterialRenderProxy*, const FMeshMaterialUniforms*> Uniforms;
		Output.DynamicCommands.reset(new FDynamicMeshCommandBuildContext);
		auto& Work = *Output.DynamicCommands;
		std::array<uint32, MeshPassSlotCount> NumElements{};
		std::array<uint64, MeshPassSlotCount> NumInstances{};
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
			if (Spline) Stats.AcceptedSplineDynamicUpdates += Info->GetSplineMeshProxy().GetAcceptedDynamicUpdateCount();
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
					if (!FMeshVertexFactoryImplementation::SupportsTopology(Element.Draw.Topology)) continue;
					const bool GBuffer = !Shadow && Factory->GetShaderType(MaterialMeshPassGBuffer) != nullptr;
					const auto Metadata = FMeshDrawCommandMetadata::Build(Element.Draw, Binding->DeclarationElements,
						Props.BlendMode, GetMeshInstanceSource(Mesh), Spline, GBuffer);
					const auto Bucket = Metadata.BasePass;
					const bool Translucent = Bucket == EMeshBasePass::Translucent;
					const auto Type = SelectMeshPassForView(Mode, Deferred, Props.bIsSky, Bucket,
						Props.ShadingModel == EMaterialShadingModel::SingleLayerWater);
					auto& Processor = ProcessorFor(Type);
					if (!Processor.ShouldDrawBatch(Props, *Factory, Info->GetProxy().GetRenderParticipation(), GBuffer)) continue;
					FMeshDrawInstance Instance{.SceneData = Data, .Metadata = Metadata,
						.PrimitiveId = Info->GetId().Value};
					if (!Shadow && Translucent && !Instance.SetTranslucentSortDepth(View, Mesh.WorldBounds.GetCenter(),
						LocalToWorld, Element.LocalBounds.bIsValid ? std::optional{Element.LocalBounds.GetCenter()} : std::nullopt))
						continue;
					// Translucent elements need individual sort centers.
					uint64 Mask = 1;
					uint32 Count = 1;
					size_t Triangles = Element.Draw.Topology == EGeometryTopology::TriangleList ? Element.Draw.ElementCount / 3 : 0;
					while (!Translucent && Mesh.GeometryRecord && Count < 64 && Index + Count < Mesh.GetNumElements())
					{
						const auto Next = Mesh.GetElement(Index + Count);
						if (Next.MaterialRenderProxy != Element.MaterialRenderProxy || Next.Draw.Topology != Element.Draw.Topology
							|| Next.Draw.InstanceCount != Element.Draw.InstanceCount || Next.Draw.bIndexed != Element.Draw.bIndexed) break;
						if (Next.Draw.Topology == EGeometryTopology::TriangleList) Triangles += Next.Draw.ElementCount / 3;
						Mask |= uint64(1) << Count++;
					}
					Stats.ResourcePreparationAttemptedDraws += Count;
					Stats.PersistentCommandMisses += Count;
					const auto Queue = [&](FMeshPassProcessor& Target) {
						auto* SelectedProxy = Proxy;
						FMaterialShaders Shaders;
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
						NumInstances[Slot] += uint64(Count) * std::max({1u, Element.Draw.InstanceCount, Data.GetInstanceCountOverride()});
						const auto& Raster = Target.GetPass() == P::ShadowDepth ? *Requested : *Material;
						auto State = Target.GetRenderState(Raster.GetRenderingThreadProperties(), MeshRasterOptions(Mesh.Winding, Mesh.DeformationRaster, Wireframe));
						PassRequests[Slot].emplace_back(Mesh, *Binding, std::move(Shaders), *Ranges, Instance,
							std::move(State), Index, Mask, Work.Sources.size());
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
			if (PassRequests[Slot].empty())
			{
				if (Output.Entries[Slot]) Output.Entries[Slot]->DispatchPassSetup();
				continue;
			}
			auto& Pass = Output.Get(static_cast<P>(Slot));
			Pass.ReservePassInputs(NumElements[Slot]);
			auto Generate = [&Pass, &Work, Processor = std::move(Processors[Slot]), Inputs = std::move(PassRequests[Slot]),
				Bias] {
				DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GenerateDynamicMeshDrawCommands");
				require(Processor->GetPass() == Pass.GetPass());
				FDynamicPassMeshDrawListContext List(Pass, Bias);
				Processor->SetDrawListContext(&List);
				for (const auto& Input : Inputs)
				{
					auto& Result = Work.Sources[Input.Source];
					auto& Built = Processor->GetPass() == EMeshPipelinePass::SingleLayerWaterDepth
						? Result.bDepthBuilt : Result.bBuilt;
					Built = Processor->AddMeshBatch(Input);
				}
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
