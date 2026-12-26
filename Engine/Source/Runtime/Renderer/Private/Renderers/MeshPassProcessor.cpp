#include "Renderers/MeshPassProcessor.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "Materials/MaterialShaderMap.h"
#include "Logging/LogMacros.h"
#include "Math/Operations.h"
#include "Rendering/MeshBatch.h"
#include "RDG/RDG.h"
#include "Tasks/TaskScheduler.h"
#include "PSOPrecache.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Rendering/MeshGeometryRecord.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "RDG/RDGParameters.h"

#include "DynamicRHI.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Renderers/DirectionalShadowView.h"
#include "RHIStaticStates.h"
#include "Renderers/MeshRendererShared.h"
#include "RenderingThread.h"

namespace Durin::RendererPrivate
{
	auto FMeshDrawInstance::SetTranslucentSortDepth(const FSceneView& View, FVector3 WorldCenter,
		const FMatrix& LocalToWorld, const std::optional<FVector3>& LocalCenter) -> bool
	{
		if (LocalCenter)
		{
			const auto World = LocalToWorld * FVector4(*LocalCenter, 1.0);
			if (Math::IsFinite(World)) WorldCenter = FVector3(World);
		}
		SortDepth = ComputeTranslucentSortDepth(View, WorldCenter);
		return std::isfinite(SortDepth);
	}

	auto GetMeshInstanceSource(const FMeshBatch& Mesh) -> EMeshInstanceSource
	{
		if (Mesh.bFetchInstanceCountFromScene || Mesh.InstanceRuns) return EMeshInstanceSource::SceneRange;
		return Mesh.InstanceSceneDataId.IsValid() ? EMeshInstanceSource::SceneRow : EMeshInstanceSource::Primitive;
	}

	auto FMeshDrawCommandMetadata::Build(const FGeometryDrawRange& Draw, const FVertexDeclarationElementList& Elements,
		EMaterialBlendMode Blend, EMeshInstanceSource Source, bool bSpline) -> FMeshDrawCommandMetadata
	{
		FMeshDrawCommandMetadata Result;
		Result.InstanceCount = Draw.InstanceCount;
		Result.BasePass = Blend == EMaterialBlendMode::Translucent ? EMeshBasePass::Translucent
			: Blend == EMaterialBlendMode::Masked ? EMeshBasePass::Masked : EMeshBasePass::Opaque;
		Result.bSpline = bSpline;
		if (Source == EMeshInstanceSource::SceneRange)
		{
			// Dense and sparse ranges supply their own instance count; never merge their source draws.
			if (Draw.bIndexed) Result.Culling = EMeshInstanceCulling::Required;
			return Result;
		}
		Result.bSupportsDynamicInstancing = Result.BasePass != EMeshBasePass::Translucent && !bSpline
			&& HasSingleInstanceGeometry(Draw.InstanceCount, Elements);
		if (Draw.bIndexed && Source == EMeshInstanceSource::SceneRow && Result.bSupportsDynamicInstancing)
			Result.Culling = EMeshInstanceCulling::Optional;
		return Result;
	}

	auto FMeshDrawShaderBindings::SetOnCommandList(FRHICommandList& Commands, FShaderBindingState& State,
		const FRHIUniformBufferRange* DrawUniform) const -> bool
	{
		if (!State.Shader) return false;
		State.Changed.clear();
		for (const auto& Binding : LateBindings)
		{
			if (const auto* Draw = std::get_if<FDrawUniform>(&Binding.Source))
			{
				if (!DrawUniform || !DrawUniform->Buffer || !DrawUniform->Size || DrawUniform->Size < Draw->MinimumSize) return false;
				continue;
			}
			const auto Slot = std::get<ERHIUniformBufferStaticSlot>(Binding.Source);
			const auto& Uniform = Commands.GetStaticUniformBuffer(Slot).Uniform;
			if (!Uniform) return false;
			if ((Slot == ERHIUniformBufferStaticSlot::Scene || Slot == ERHIUniformBufferStaticSlot::SingleLayerWater)
				&& Uniform->GetLayout().StaticSlot != Slot) return false;
		}

		auto Bind = [&](const FRHIShaderParameterResource& Parameter) {
			const auto Found = std::ranges::find_if(State.Parameters, [&](const auto& Previous) {
				return Previous.SetIndex == Parameter.SetIndex && Previous.BindingIndex == Parameter.BindingIndex
					&& Previous.ArrayElement == Parameter.ArrayElement;
			});
			if (Found != State.Parameters.end() && Found->Resource == Parameter.Resource && Found->Type == Parameter.Type
				&& Found->Offset == Parameter.Offset && Found->Size == Parameter.Size && Found->ResourceIndex == Parameter.ResourceIndex) return;
			State.Changed.push_back(Parameter);
			if (Found == State.Parameters.end()) State.Parameters.push_back(Parameter); else *Found = Parameter;
		};
		for (const auto& Parameter : Parameters) Bind(Parameter);
		for (const auto& Binding : LateBindings)
		{
			const auto* Slot = std::get_if<ERHIUniformBufferStaticSlot>(&Binding.Source);
			if (!Slot)
			{
				Bind({DrawUniform->Buffer, Binding.SetIndex, Binding.BindingIndex, 0, Binding.Type,
					DrawUniform->Offset, DrawUniform->Size});
				continue;
			}
			auto* Uniform = Commands.GetStaticUniformBuffer(*Slot).Uniform.GetReference();
			Bind({Uniform, Binding.SetIndex, Binding.BindingIndex, 0, Binding.Type, 0,
				Binding.ResourceIndex == INDEX_NONE_U32 ? Uniform->GetSize() : 0, Binding.ResourceIndex});
		}
		if (!State.Changed.empty()) Commands.SetShaderParameters(State.Shader, State.Changed);
		return true;
	}
	auto FMeshDrawShaderBindings::operator==(const FMeshDrawShaderBindings& Other) const -> bool
	{
		return LateBindings == Other.LateBindings
			&& std::ranges::equal(Parameters, Other.Parameters, [](const auto& A, const auto& B) {
			return A.Resource == B.Resource && A.SetIndex == B.SetIndex && A.BindingIndex == B.BindingIndex
				&& A.ArrayElement == B.ArrayElement && A.Type == B.Type && A.Offset == B.Offset && A.Size == B.Size && A.ResourceIndex == B.ResourceIndex;
		});
	}

	auto FParallelMeshDrawCommandPass::GetPipelineStateId(const FGraphicsMinimalPipelineStateInitializer& Value) & -> FGraphicsMinimalPipelineStateId
	{
		require(!bFinalized && RenderFrame == GRenderFrameCounterRenderThread);
		return MinimalPipelineStatePassSet.FindOrAdd(Value);
	}

	auto FParallelMeshDrawCommandPass::AddCachedMeshDrawCommand(const FMeshDrawCommand& Command,
		std::optional<std::array<float, 3>> Bias, uint32 FirstInstanceInput, int32 StateBucketId) -> void
	{
		require(Command.bCached && Command.bFinalized && !Command.CachedPipelineId.IsLocal() && !SetupTask.IsValid() && !bFinalized);
		VisibleMeshDrawCommands.push_back({.Command = &Command, .DepthBias = Bias.value_or(Command.DepthBias),
			.StateBucketId = StateBucketId, .FirstInstanceInput = FirstInstanceInput});
	}
	auto FDynamicPassMeshDrawListContext::AddCommand(FMeshDrawCommand& Initializer,
		const FGraphicsMinimalPipelineStateInitializer& State) -> FMeshDrawCommand&
	{
		require(Pass.RenderFrame == GRenderFrameCounterRenderThread);
		// Each validated batch has one initializer, shared by all selected elements.
		if (!Initializer.CachedPipelineId) Initializer.CachedPipelineId = Pass.GetPipelineStateId(State);
		return Pass.MeshDrawCommandStorage.emplace_back(Initializer);
	}
	auto FDynamicPassMeshDrawListContext::FinalizeCommand(FMeshDrawCommand& Command, uint64 SectionId) -> void
	{
		require(Pass.RenderFrame == GRenderFrameCounterRenderThread);
		require(!Command.bFinalized && !Command.bCached && Command.CachedPipelineId.IsLocal());
		check(Command.CachedPipelineId.Resolve(&Pass.GetPipelineStateSet()));
		require(!Pass.bFinalized);
		if (Pass.GetPass() == EMeshPipelinePass::ShadowDepth && RasterBias) Command.DepthBias = *RasterBias;
		Command.bFinalized = true;
		auto Source = Instance;
		Source.SectionId = SectionId;
		const auto Index = Pass.AddInstance(std::move(Source));
		Pass.VisibleMeshDrawCommands.push_back({.Command = &Command, .DepthBias = Command.DepthBias,
			.FirstInstanceInput = Index});
	}


	auto FMeshDrawCommand::SetDrawParameters(const FVertexFactoryInputBinding& Binding,
		const FMeshBatchElementView& Description) -> void
	{
		require(!bFinalized);
		VertexStreams.clear();
		for (const auto& Stream : Binding.Streams) VertexStreams.push_back({Stream.StreamIndex, Stream.VertexBuffer.GetReference(), Stream.Offset, Stream.Stride});
		IndexBuffer = Description.Draw.bIndexed ? Description.Indices.Buffer.GetReference() : nullptr;
		IndexBufferOffset = IndexBuffer ? static_cast<uint32>(Description.Indices.Range.ByteOffset) : 0;
		if (IndexBuffer) DrawParameters = Description.Draw.GetIndexedDrawArguments();
		else DrawParameters = Description.Draw.GetDrawArguments();
		IndirectArgs = {}; IndirectArgsOffset = 0;
	}

	auto FMeshDrawCommand::SubmitVisible(FRHICommandList& Commands, const FGraphicsMinimalPipelineStateSet& Pipelines,
		const std::array<float, 3>& Bias,
		FMeshDrawCommandStateCache* StateCache, const FMeshDrawCommandSceneArgs& SceneArgs) const -> bool
	{
		if (!bFinalized || !Commands.IsInsideRenderPass() || !CachedPipelineId
			|| !std::ranges::all_of(Bias, [](float Value) { return std::isfinite(Value); })) return false;
		FMeshDrawCommandStateCache Local;
		auto& Cache = StateCache ? *StateCache : Local;
		if (Cache.CommandList != &Commands || !Cache.RenderPass || &Cache.RenderPass->Info.RenderTargetLayout != Commands.GetActiveRenderTargetLayout())
		{
			Cache = {.DrawCalls = Cache.DrawCalls, .CommandList = &Commands, .RenderPass = Commands.GetActiveRenderPass()};
		}
		// A recording span can visit independent passes with identical local indices.
		const auto* LocalSet = CachedPipelineId.IsLocal() ? &Pipelines : nullptr;
		const bool bBind = Cache.PipelineId != CachedPipelineId || Cache.LocalPipelineSet != LocalSet;
#if PSO_PRECACHING_VALIDATE
		const bool bValidate = PSOPrecacheValidation::IsEnabled();
#else
		constexpr bool bValidate = false;
#endif
		std::optional<FGraphicsPipelineStateInitializer> Initializer;
		const bool bNeedInitializer = bBind || bValidate;
		// A live source pins the persistent slot throughout the recording span.
		// A local draw must still prove it belongs to the supplied set on cache hits.
		if (bNeedInitializer || CachedPipelineId.IsLocal())
		{
			const auto* State = CachedPipelineId.Resolve(&Pipelines);
			if (!State) return false;
			if (bNeedInitializer)
			{
				Initializer = State->AsGraphicsPipelineStateInitializer();
				if (!Initializer) return false;
				Commands.ApplyCachedRenderTargets(*Initializer);
			}
		}
		if (bBind)
		{
			SetGraphicsPipelineState(Commands, *Initializer);
			Cache.PipelineId = CachedPipelineId;
			Cache.LocalPipelineSet = LocalSet;
			Cache.bDepthBiasEnabled = Initializer->RasterizerState->GetInitializer().bEnableDepthBias;
			Cache.Vertex.Shader = Initializer->BoundShaders.VertexShader;
			Cache.Fragment.Shader = Initializer->BoundShaders.FragmentShader;
			Cache.Vertex.Parameters.clear(); Cache.Fragment.Parameters.clear();
			Cache.DepthBias.reset();
		}
		if (!SceneArgs.VertexPushConstants.empty())
			Commands.PushConstants(EShaderStageFlags::Vertex, 0, static_cast<uint32>(SceneArgs.VertexPushConstants.size()), SceneArgs.VertexPushConstants.data());
		constexpr auto Slot = ERHIUniformBufferStaticSlot::InstanceCulling;
		const bool bStaticSlot = Commands.UsesGraphicsStaticSlot(Slot);
		if (bStaticSlot)
		{
			if (!SceneArgs.InstanceIdUniform.operator->() || !Cache.SelectInstanceIdUniform(Commands, SceneArgs.InstanceIdUniform)) return false;
			const auto* View = SceneArgs.InstanceIdUniform->GPUSceneInstanceIds;
			const auto Count = SceneArgs.NumInstances ? SceneArgs.NumInstances
				: std::visit([](const auto& Draw) { return Draw.InstanceCount; }, DrawParameters);
			if (!View || SceneArgs.InstanceIdByteOffset % sizeof(uint32)) return false;
			const auto Size = View->GetRange().Size;
			if (SceneArgs.InstanceIdByteOffset >= Size || uint64(Count) * sizeof(uint32) > Size - SceneArgs.InstanceIdByteOffset)
				return false;
			Commands.SetUniformBufferDynamicOffset(ERHIUniformBufferStaticSlot::InstanceCulling, SceneArgs.InstanceIdByteOffset);
		}
		if (!VertexBindings.SetOnCommandList(Commands, Cache.Vertex)) return false;
		if (!FragmentBindings.SetOnCommandList(Commands, Cache.Fragment, SceneArgs.DrawUniform)) return false;
		for (const auto& Stream : VertexStreams)
		{
			const auto Found = std::ranges::find(Cache.VertexStreams, Stream.StreamIndex, &FMeshDrawVertexStream::StreamIndex);
			if (Found != Cache.VertexStreams.end() && *Found == Stream) continue;
			Commands.BindVertexBuffer(Stream.StreamIndex, Stream.VertexBuffer, Stream.Offset);
			if (Found == Cache.VertexStreams.end()) Cache.VertexStreams.push_back(Stream); else *Found = Stream;
		}
		if (IndexBuffer && (Cache.IndexBuffer != IndexBuffer || Cache.IndexBufferOffset != IndexBufferOffset))
		{
			Commands.BindIndexBuffer(IndexBuffer, IndexBufferOffset);
			Cache.IndexBuffer = IndexBuffer; Cache.IndexBufferOffset = IndexBufferOffset;
		}
		if (Cache.bDepthBiasEnabled && Cache.DepthBias != Bias)
		{ Commands.SetDepthBias(Bias[0], Bias[2], Bias[1]); Cache.DepthBias = Bias; }
		const auto& Geometry = *this;
		const auto ArgsBuffer = SceneArgs.IndirectArgsBuffer ? SceneArgs.IndirectArgsBuffer : IndirectArgs;
		const auto ArgsOffset = SceneArgs.IndirectArgsBuffer ? SceneArgs.IndirectArgsByteOffset : IndirectArgsOffset;
		if (ArgsBuffer)
		{
			if (Geometry.IndexBuffer) Commands.DrawIndexedIndirect(ArgsBuffer, ArgsOffset);
			else Commands.DrawIndirect(ArgsBuffer, ArgsOffset);
		}
		else std::visit([&](auto Args) {
			// The static slot already selects the scene IDs. FirstInstance addresses the geometry stream.
			if (!bStaticSlot && SceneArgs.PrimitiveIdOffset != INDEX_NONE_U32) Args.FirstInstance = SceneArgs.PrimitiveIdOffset;
			if (SceneArgs.NumInstances) Args.InstanceCount = SceneArgs.NumInstances;
			if constexpr (std::is_same_v<decltype(Args), FRHIDrawIndexedArguments>) Commands.DrawIndexed(Args);
			else Commands.Draw(Args);
		}, Geometry.DrawParameters);
		++Cache.DrawCalls;
#if PSO_PRECACHING_VALIDATE
		if (bValidate)
		{
#if MESH_DRAW_COMMAND_DEBUG_DATA
			PSOPrecacheValidation::RecordUse(*Initializer, DebugData.PSOCollectorIndex, DebugData.VertexFactoryType);
#else
			PSOPrecacheValidation::RecordUse(*Initializer, INDEX_NONE, nullptr);
#endif
		}
#endif
		return true;
	}

	auto FMeshPassProcessor::GetFeatureLevel() const -> ERHIFeatureLevel
	{
		return Scene ? Scene->GetFeatureLevel() : FSceneInterface::GetDefaultFeatureLevel();
	}

	auto FMeshPassProcessor::AddMeshBatch(const FMeshBatch& Mesh, uint64 Mask, const FPrimitiveSceneInfo* StaticOwner) const -> void
	{
		const auto Level = GetFeatureLevel();
		for (const auto* Proxy = Mesh.GetMaterialRenderProxy(Level); Proxy; Proxy = Proxy->GetFallback(Level))
		{
			const auto* Material = Proxy->GetMaterialNoFallback(Level);
			if (Material && Material->IsRenderingThreadShaderMapComplete()
				&& TryAddMeshBatch(Mesh, Mask, StaticOwner, *Proxy, *Material)) break;
		}
	}

	auto FMeshPassProcessor::Process(const FMeshBatch& Mesh, uint64 Mask,
		const FMaterialRenderProxy& Proxy, const FMaterial& Material, const FMeshMaterialShaderType& Fragment,
		const FMeshPassProcessorRenderState& State) const -> bool
	{
		const auto& Factory = Mesh.Binding->GetType();
		if (!Fragment.SupportsVertexFactory(Factory)) return true;
		FMaterialShaders Shaders;
		if (!TryGetMeshShaders(Material, Factory, Fragment, Shaders)) return false;

		// Uniform publication belongs to the render thread. Binding failures never retry another material.
		const auto& Cache = Proxy.GetUniformExpressionCache();
		const auto* Map = Material.GetShaderMapToUse();
		if (auto* Counts = GetMeshWorkCounts()) ++Counts->MaterialChecks;
		if (!Cache.IsUpToDate(Map)) return true;
		std::vector<FRHIUniformBufferRange> Collections;
		if (!FSurfaceMaterialResources::ResolveCollectionUniforms(Scene, *Map, Collections)) return true;
		if (!BuildMeshDrawCommands(Mesh, Mask, State, Shaders, Cache.GetRetainedUniformRange(), Collections))
			DURIN_ERROR("Mesh command build failed for pass {}", static_cast<uint8>(GetPass()));
		return true;
	}

	auto FMeshPassProcessor::TryGetMeshShaders(const FMaterial& Material, const FVertexFactoryType& Factory,
		const FMeshMaterialShaderType& Fragment, FMaterialShaders& Shaders) -> bool
	{
		if (auto* Counts = GetMeshWorkCounts()) ++Counts->ShaderSelections;
		FMaterialShaderTypes Types;
		Types.AddShaderType(Factory.GetVertexShader());
		Types.AddShaderType(&Fragment, Fragment.GetMaterialEntryDescriptor()->PermutationId);
		return Material.TryGetShaders(Types, &Factory, Shaders);
	}

	template<ERHIPolygonMode Fill, bool Bias = false>
	static auto MeshRasterizer(bool TwoSided, bool Reversed) -> const FRasterizerStateRHIRef&
	{
		if (TwoSided)
			return Reversed ? GetStaticRasterizerState<Fill, ERHICullMode::None, ERHIFrontFace::CounterClockwise, Bias>()
				: GetStaticRasterizerState<Fill, ERHICullMode::None, ERHIFrontFace::Clockwise, Bias>();
		return Reversed ? GetStaticRasterizerState<Fill, ERHICullMode::Back, ERHIFrontFace::CounterClockwise, Bias>()
			: GetStaticRasterizerState<Fill, ERHICullMode::Back, ERHIFrontFace::Clockwise, Bias>();
	}

	auto FMeshPassProcessor::ComputeMeshOverrideSettings(const FMeshBatch& Mesh,
		const FPrimitiveSceneInfo* StaticOwner) const -> FMeshDrawingPolicyOverrideSettings
	{
		const auto Winding = StaticOwner ? StaticOwner->GetMeshWinding(Mesh) : Mesh.Winding;
		const auto Deformation = StaticOwner ? StaticOwner->GetMeshDeformation(Mesh) : Mesh.DeformationRaster;
		return {.bWireframe = bWireframe,
			.bReverseCulling = Deformation.IsReverseCulling(Winding < 0),
			.bDisableBackFaceCulling = Deformation.bOrientationChanging};
	}

	auto FMeshPassProcessor::GetMeshRasterizerState(const FMaterialStaticProperties& Material,
		const FMeshDrawingPolicyOverrideSettings& Raster, bool DepthBias) -> const FRasterizerStateRHIRef&
	{
		const bool TwoSided = Material.bTwoSided || Raster.bDisableBackFaceCulling;
		if (DepthBias) return MeshRasterizer<ERHIPolygonMode::Fill, true>(TwoSided, Raster.bReverseCulling);
		if (Raster.bWireframe) return MeshRasterizer<ERHIPolygonMode::Line>(TwoSided, Raster.bReverseCulling);
		return MeshRasterizer<ERHIPolygonMode::Fill>(TwoSided, Raster.bReverseCulling);
	}

	auto FMeshPassProcessor::BuildMeshDrawCommands(const FMeshBatch& Mesh, uint64 BatchElementMask, const FMeshPassProcessorRenderState& RenderState,
		const FMaterialShaders& Shaders, const FRHIUniformBufferRange& Uniform,
		std::span<const FRHIUniformBufferRange> Collections) const -> bool
	{
		const auto& Binding = *Mesh.Binding;
		require(DrawListContext && BatchElementMask);
		if (size_t(std::bit_width(BatchElementMask)) > Mesh.GetNumElements())
			return false;
		if (auto* Counts = GetMeshWorkCounts()) ++Counts->Pipelines;
		auto* Vertex = Shaders.GetMeshShader(EShaderFrequency::Vertex);
		auto* Fragment = Shaders.GetMeshShader(EShaderFrequency::Fragment);
		const auto Element = Mesh.GetElement(std::countr_zero(BatchElementMask));
		FGraphicsMinimalPipelineStateInitializer State{.PrimitiveTopology = Element.Draw.Topology, .RenderState = RenderState};
		if (!State.SetupBoundShaderState(Binding.Declaration, Vertex, Fragment)) return false;
		FMeshDrawCommand Shared;
#if MESH_DRAW_COMMAND_DEBUG_DATA
		Shared.DebugData = {.VertexFactoryType = Vertex->GetVertexFactoryType(), .PSOCollectorIndex = PSOCollectorIndex};
#endif
#if DURIN_WITH_EDITOR
		Shared.bUsesMaterialView = Shaders.UsesMaterialView();
#endif
		if (GetPass() == EMeshPipelinePass::ShadowDepth)
			Shared.DepthBias = {DirectionalShadowDepthBiasConstant, DirectionalShadowDepthBiasSlope, DirectionalShadowDepthBiasClamp};
		const auto& VertexLayout = Vertex->GetMaterialBindingLayout();
		if (auto* Counts = GetMeshWorkCounts()) Counts->RecordBinding(&VertexLayout);
		if (!PrepareCompiledSurfaceMaterial(VertexLayout, Uniform, {}, {}, Collections,
			Shared.VertexBindings, ESurfaceBindingMode::MeshDrawCommand)) return false;
		const auto& FragmentLayout = Fragment->GetMaterialBindingLayout();
		if (!FragmentLayout.GetEntries().empty() && !PrepareCompiledSurfaceMaterial(FragmentLayout, Uniform, {}, {}, Collections,
			Shared.FragmentBindings, ESurfaceBindingMode::MeshDrawCommand)) return false;

		// Validate the complete mask before either context allocates a command.
		for (auto Mask = BatchElementMask; Mask; Mask &= Mask - 1)
		{
			const auto Item = Mesh.GetElement(std::countr_zero(Mask));
			if (Item.Draw.Topology != Element.Draw.Topology)
				return false;
			// Published records own immutable, validated elements and their binding.
			if (Mesh.GeometryRecord) continue;
			if (auto* Counts = GetMeshWorkCounts()) ++Counts->InputChecks;
			if (ValidateMeshGeometryElement(Item.Draw, Item.Vertices, Item.Indices, Item.InstanceStreams) != EGeometrySubmissionOutcome::Submitted
				|| ValidateMeshGeometryInputs(Binding, Item.Draw, Item.Vertices, Item.InstanceStreams) != EGeometrySubmissionOutcome::Submitted)
				return false;
		}
		if (!Vertex->GetElementShaderBindings(Binding, Shared.VertexBindings.Parameters))
			return false;
		if (!Fragment->GetElementShaderBindings(Binding, Shared.FragmentBindings.Parameters))
			return false;
		for (auto Mask = BatchElementMask; Mask; Mask &= Mask - 1)
		{
			const auto Item = Mesh.GetElement(std::countr_zero(Mask));
			auto& Command = DrawListContext->AddCommand(Shared, State);
			Command.SetDrawParameters(Binding, Item);
			DrawListContext->FinalizeCommand(Command, Item.ElementId);
		}
		return true;
	}


	namespace
	{
		struct FPassProcessorEntry
		{
			int32 PSOCollectorIndex = -1;
			EMeshPassFlags Flags = EMeshPassFlags::None;
			PassProcessorCreateFunction Create = nullptr;
		};

		constinit FPassProcessorEntry Passes[static_cast<size_t>(EShadingPath::Num)][MeshPassSlotCount]{};

		auto PassEntry(EShadingPath Path, EMeshPipelinePass Pass) -> FPassProcessorEntry&
		{
			require(Path < EShadingPath::Num && Pass < EMeshPipelinePass::Num);
			return Passes[static_cast<size_t>(Path)][static_cast<size_t>(Pass)];
		}
	}

	FRegisterPassProcessorCreateFunction::FRegisterPassProcessorCreateFunction(
		PassProcessorCreateFunction Create, EShadingPath InShadingPath, EMeshPipelinePass InPass, EMeshPassFlags Flags, int32 PSOCollectorIndex)
		: ShadingPath(InShadingPath), Pass(InPass)
	{
		auto& Entry = PassEntry(ShadingPath, Pass);
		require(Create && !Entry.Create);
		Entry = {PSOCollectorIndex, Flags, Create};
	}

	FRegisterPassProcessorCreateFunction::~FRegisterPassProcessorCreateFunction()
	{
		PassEntry(ShadingPath, Pass) = {};
	}

	auto FPassProcessorManager::GetCachedPassMask(EShadingPath ShadingPath) -> uint16
	{
		static_assert(MeshPassSlotCount <= 16);
		uint16 Mask = 0;
		for (size_t Index = 0; Index < MeshPassSlotCount; ++Index)
		{
			const auto Pass = static_cast<EMeshPipelinePass>(Index);
			if (EnumHasAnyFlags(GetPassFlags(ShadingPath, Pass), EMeshPassFlags::CachedMeshCommands))
				Mask |= MeshPassMask(Pass);
		}
		return Mask;
	}

	auto FPassProcessorManager::GetPassFlags(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> EMeshPassFlags
	{
		return PassEntry(ShadingPath, Pass).Flags;
	}

	auto FPassProcessorManager::GetPSOCollectorIndex(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> int32
	{
		return PassEntry(ShadingPath, Pass).PSOCollectorIndex;
	}

	auto FPassProcessorManager::CreateMeshPassProcessor(EShadingPath ShadingPath, EMeshPipelinePass Pass,
		FMeshPassDrawListContext* Context, const FScene* Scene, bool bWireframe)
		-> std::unique_ptr<FMeshPassProcessor>
	{
		const auto& Entry = PassEntry(ShadingPath, Pass);
		requiref(Entry.Create, "Unregistered mesh pass processor.");
		auto Processor = Entry.Create(Entry.PSOCollectorIndex);
		requiref(Processor && Processor->GetPass() == Pass, "Mesh pass factory returned an incompatible processor.");
		Processor->Scene = Scene;
		Processor->bWireframe = bWireframe;
		Processor->SetDrawListContext(Context);
		return Processor;
	}

	FMeshPassProcessor::FMeshPassProcessor(int32 InPSOCollectorIndex) : IPSOCollector(InPSOCollectorIndex) {}
	FMeshPassProcessor::~FMeshPassProcessor() = default;
	auto FMeshPassProcessor::TryGetPrecacheShaders(const FMaterialPSOPrecacheParams& Input, const FMaterial& Material,
		const FMeshMaterialShaderType& Fragment, FMaterialShaders& Shaders) const -> bool
	{
		CheckGameThread();
		const auto& Config = Input.PreparationConfig;
		const auto* Type = Input.VertexFactoryData.GetVertexFactoryType();
		return Type && Input.Material->Configuration.FeatureLevel == Input.FeatureLevel && Config.FeatureLevel == Input.FeatureLevel
			&& IsEnabled(Config) && Fragment.SupportsVertexFactory(*Type) && TryGetMeshShaders(Material, *Type, Fragment, Shaders);
	}

	auto FMeshPassProcessor::AddGraphicsPipelineStateInitializer(const FMaterialPSOPrecacheParams& Input,
		const FMaterialShaders& Shaders, const FMeshPassProcessorRenderState& RenderState,
		const FRHIRenderTargetLayout& Targets, FPSOPrecacheDataArray& Out) const -> void
	{
		const auto& Elements = Input.VertexFactoryData.GetDefaultVertexElements();
		if (!Elements || !GDynamicRHI || !IsTaskSchedulerRunning()) return;
		FVertexDeclarationRHIRef Declaration = PipelineStateCache::GetOrCreateVertexDeclaration(*Elements);
		if (!Declaration)
		{
			DURIN_WARN("Mesh pass {} could not create a vertex declaration.", static_cast<int32>(GetPass()));
			return;
		}
		FGraphicsMinimalPipelineStateInitializer State{.PrimitiveTopology = Input.PrecachePSOParams.Topology, .RenderState = RenderState};
		if (!State.SetupBoundShaderState(Declaration, Shaders.GetMeshShader(EShaderFrequency::Vertex),
			Shaders.GetMeshShader(EShaderFrequency::Fragment))) return;
		auto Initializer = State.AsGraphicsPipelineStateInitializer();
		if (!Initializer) return;
		Initializer->SetRenderTargets(Targets);
		Out.emplace_back(std::move(*Initializer));
#if PSO_PRECACHING_VALIDATE
		Out.back().PSOCollectorIndex = PSOCollectorIndex;
		Out.back().VertexFactoryType = Input.VertexFactoryData.GetVertexFactoryType();
#endif
	}

}

namespace Durin
{
	using namespace RendererPrivate;
	auto FMeshDrawCommandStateCache::SelectInstanceIdUniform(FRHICommandList& Commands, TRDGUniformBufferRef<FInstanceIdShaderParameters> Ids) -> bool
	{
		auto* Uniform = Ids.GetRHI();
		if (!Uniform) return false;
		constexpr auto Slot = ERHIUniformBufferStaticSlot::InstanceCulling;
		if (Commands.GetStaticUniformBuffer(Slot).Uniform.GetReference() != Uniform)
			Commands.SetStaticUniformBuffer(Slot, Uniform);
		return true;
	}
	// Readback observers need the whole submitted batch. Lighting needs only the attachments.
	auto FStaticMeshRenderObservations::CanPublishGBufferFeedback(FRDGBuilder& Graph) const -> bool
	{
		if (GBufferPass) Graph.WaitForPassRecording(GBufferPass);
		return HasCompleteGBufferDraws(GBufferExpectedDraws);
	}

	auto FMeshDrawCommandPassSet::FMeshPassDeleter::operator()(FParallelMeshDrawCommandPass* Pass) const -> void
	{
		delete Pass;
	}
	auto FMeshDrawCommandPassSet::Get(EMeshPipelinePass Pass) -> FParallelMeshDrawCommandPass&
	{
		require(Pass < EMeshPipelinePass::Num);
		auto& Entry = Entries[static_cast<size_t>(Pass)];
		if (!Entry) Entry.reset(new FParallelMeshDrawCommandPass(Pass));
		return *Entry;
	}
	auto FMeshDrawCommandPassSet::Get(EMeshPipelinePass Pass) const -> const FParallelMeshDrawCommandPass&
	{
		require(Pass < EMeshPipelinePass::Num);
		const auto& Entry = Entries[static_cast<size_t>(Pass)];
		static const FParallelMeshDrawCommandPass Empty;
		return Entry ? *Entry : Empty;
	}

}
