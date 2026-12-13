#include "Renderers/MeshPassProcessor.h"
#include "Tasks/TaskScheduler.h"
#include "PSOPrecache.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Materials/DefaultMaterialService.h"
#include "Renderers/MeshVertexFactory.h"
#include "SceneInfo.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "RDG/RDGParameters.h"
#include "Scene.h"
#include "Rendering/WaterSceneData.h"
#include "Renderers/MaterialPSOPrecacheCollector.h"

#include "DynamicRHI.h"
#include "CoreGlobals.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshRenderingCommon.h"
#include "Renderers/MeshRendererShared.h"
#include "RenderPipelineCreation.h"
#include "RenderResourcePreparation.h"
#include "RenderingThread.h"
#include "Shader/ShaderMapPreparation.h"

namespace Durin::RendererPrivate
{
	auto FMeshDrawShaderBindings::SetOnCommandList(FRHICommandList& Commands, FShaderBindingState& State, TRDGUniformBufferRef<FGPUSceneResourceParameters> Scene) const -> bool
	{
		if (!Shader) return false;
		if (State.Shader != Shader) { State.Shader = Shader; State.Parameters.clear(); }
		State.Changed.clear();
		std::shared_ptr<const FRHIShaderParameterBatch> SceneBatch;
		if (bUsesRDGScene && !SceneUniformBinding.Slots.empty())
		{
			SceneBatch = SceneUniformBinding.Prepare(Shader, Scene.GetRHI());
			if (!SceneBatch) return false;
		}
		if (SceneBatch)
		{
			// A native draw may have cached individual descriptors at the same locations.
			std::erase_if(State.Parameters, [&](const auto& Previous) {
				return std::ranges::any_of(SceneBatch->GetParameters(), [&](const auto& Bound) {
					return Previous.SetIndex == Bound.SetIndex && Previous.BindingIndex == Bound.BindingIndex;
				});
			});
			Commands.SetPreparedShaderParameters(std::move(SceneBatch));
		}
		for (const auto& Parameter : Parameters)
		{
			const auto Found = std::ranges::find_if(State.Parameters, [&](const auto& Previous) {
				return Previous.SetIndex == Parameter.SetIndex && Previous.BindingIndex == Parameter.BindingIndex
					&& Previous.ArrayElement == Parameter.ArrayElement;
			});
			if (Found != State.Parameters.end() && Found->Resource == Parameter.Resource && Found->Type == Parameter.Type
				&& Found->Offset == Parameter.Offset && Found->Size == Parameter.Size && Found->ResourceIndex == Parameter.ResourceIndex) continue;
			State.Changed.push_back(Parameter);
			if (Found == State.Parameters.end()) State.Parameters.push_back(Parameter); else *Found = Parameter;
		}
		if (!State.Changed.empty()) Commands.SetShaderParameters(Shader, State.Changed);
		return true;
	}
	auto FMeshDrawShaderBindings::operator==(const FMeshDrawShaderBindings& Other) const -> bool
	{
		return Shader == Other.Shader && bUsesRDGScene == Other.bUsesRDGScene && SceneUniformBinding == Other.SceneUniformBinding
			&& NativeInstanceIds.Buffer == Other.NativeInstanceIds.Buffer && NativeInstanceIds.Offset == Other.NativeInstanceIds.Offset && NativeInstanceIds.Size == Other.NativeInstanceIds.Size
			&& std::ranges::equal(Parameters, Other.Parameters, [](const auto& A, const auto& B) {
			return A.Resource == B.Resource && A.SetIndex == B.SetIndex && A.BindingIndex == B.BindingIndex
				&& A.ArrayElement == B.ArrayElement && A.Type == B.Type && A.Offset == B.Offset && A.Size == B.Size && A.ResourceIndex == B.ResourceIndex;
		});
	}
	// A live command owns its identity. Dynamic commands release theirs with the pass,
	// cached commands retain theirs until removal. Hash collisions always compare by value.
	auto GetPipelineStateId(FGraphicsMinimalPipelineStateInitializer Value) -> FGraphicsMinimalPipelineStateId
	{
		static std::mutex Mutex;
		static std::unordered_multimap<size_t, std::weak_ptr<const FGraphicsMinimalPipelineStateInitializer>> Entries;
		static size_t NextCleanup = 128;
		const size_t Hash = std::hash<FRHIShader*>{}(Value.VertexShader)
			^ (std::hash<FRHIShader*>{}(Value.FragmentShader) << 1)
			^ static_cast<size_t>(Value.PrimitiveTopology);
		std::lock_guard Lock(Mutex);
		const auto [First, End] = Entries.equal_range(Hash);
		for (auto It = First; It != End;)
		{
			auto Existing = It->second.lock();
			if (!Existing) It = Entries.erase(It);
			else if (*Existing == Value) return Existing;
			else ++It;
		}
		if (Entries.size() >= NextCleanup)
		{
			std::erase_if(Entries, [](const auto& Entry) { return Entry.second.expired(); });
			NextCleanup = Entries.size() * 2 + 128;
		}
		auto Identity = std::make_shared<const FGraphicsMinimalPipelineStateInitializer>(std::move(Value));
		Entries.emplace(Hash, Identity);
		return Identity;
	}
	FMeshPassShaderBindings::FMeshPassShaderBindings(EMeshPipelinePass Pass, FGraphicsMinimalPipelineStateInitializer State,
		const FMeshPassShaders& InShaders, uint8 NumColorRenderTargets)
		: FMeshMaterialShaderBindings(InShaders)
		, Key{GetPipelineStateId(std::move(State)), {InShaders.FactoryKey, InShaders.LayoutKey,
			InShaders.VertexFactoryPass, Pass, NumColorRenderTargets}}
	{}
	static auto GetMaterialBindings(const FMaterialRenderData& Material, const FRHIResource* Uniform) -> std::array<uint64, 2>
	{
		return {reinterpret_cast<uint64>(Material.UniformExpressionCache.get()),
			Uniform ? reinterpret_cast<uint64>(Uniform) : Material.Representation.GetRecordId()};
	}
	auto FCachedMeshDrawCommandStorage::MakeKey(const FPreparedStaticMeshDraw& Draw, const FPreparedStaticMeshPrimitive& Primitive,
		const FMeshPassShaderBindings& Pipeline, const FRHIResource* MaterialUniform) -> FKey
	{
		const auto& Description = *Draw.Command;
		const auto Variant = Pipeline.GetStaticVariant();
		FKey Key;
		Key.Mesh = {Primitive.StaticMeshes, Draw.StaticMeshIndex, Variant};
		Key.Bindings = GetMaterialBindings(Description.Material, MaterialUniform);
		Key.Pipeline = Pipeline.GetDrawKey();
		return Key;
	}
	FCachedMeshDrawCommandStorage::~FCachedMeshDrawCommandStorage()
	{
		if (IsInitialized()) ReleaseResource();
		Reset();
		for (auto* Source : Sources) Source->DrawLists = nullptr;
	}
	auto FCachedMeshDrawCommandStorage::Attach(FPrimitiveSceneInfo& Owner) -> void
	{
		if (Owner.DrawLists == this) return;
		if (Owner.DrawLists) Owner.DrawLists->Detach(Owner);
		Owner.DrawLists = this; Sources.insert(&Owner);
	}
	static auto AllocateCacheSlot(auto& Slots, std::vector<int32>& FreeSlots) -> int32
	{
		if (!FreeSlots.empty())
		{
			const int32 Index = FreeSlots.back();
			FreeSlots.pop_back();
			return Index;
		}
		require(Slots.size() < INT32_MAX);
		Slots.emplace_back();
		return static_cast<int32>(Slots.size() - 1);
	}
	auto FCachedMeshDrawCommandStorage::FindOrAddStateBucket(FMeshDrawCommand&& Command, const FMeshPassShaderBindings& Shaders) -> int32
	{
		const auto Hash = Command.GetDynamicInstancingHash();
		const auto& Selection = Shaders.GetDrawKey().Selection;
		const auto [First, Last] = StateBucketLookup.equal_range(Hash);
		for (auto It = First; It != Last; ++It)
		{
			auto& Bucket = *StateBuckets[It->second];
			if (Bucket.Draw.Selection == Selection && Command.MatchesForDynamicInstancing(Bucket.Draw.Command))
			{
				++Bucket.Num;
				return It->second;
			}
		}

		const int32 Id = AllocateCacheSlot(StateBuckets, FreeStateBucketIds);
		StateBuckets[Id] = std::make_unique<FStateBucket>(FStoredDraw{std::move(Command), Shaders, Selection}, Hash, 1u);
		StateBucketLookup.emplace(Hash, Id);
		return Id;
	}
	auto FCachedMeshDrawCommandStorage::ReleaseStateBucket(int32 Id) -> void
	{
		auto& Bucket = StateBuckets[Id];
		require(Bucket && Bucket->Num > 0);
		if (--Bucket->Num != 0) return;

		const auto [First, Last] = StateBucketLookup.equal_range(Bucket->Hash);
		const auto Found = std::find_if(First, Last, [Id](const auto& Pair) { return Pair.second == Id; });
		require(Found != Last);
		StateBucketLookup.erase(Found);
		Bucket.reset();
		FreeStateBucketIds.push_back(Id);
	}
	auto FCachedMeshDrawCommandStorage::RemoveEntry(size_t Index) -> void
	{
		const int32 Id = Entries[Index]->Info.StateBucketId;
		if (Id != INDEX_NONE) ReleaseStateBucket(Id);
		Entries[Index].reset();
	}
	auto FCachedMeshDrawCommandStorage::RemovePrimitive(FPrimitiveSceneInfo& Owner) -> void
	{
		const auto ReleaseIndex = [&](int32 Index) {
			require(Index >= 0 && static_cast<size_t>(Index) < Entries.size() && Entries[Index]);
			RemoveEntry(Index);
			FreeIndices.push_back(Index);
		};
		for (auto& Relevance : Owner.StaticMeshRelevances)
		{
			for (const auto& Slot : Relevance.CommandInfos) ReleaseIndex(Slot.CommandIndex);
			Relevance.CommandInfos.clear();
		}
	}
	auto FCachedMeshDrawCommandStorage::Detach(FPrimitiveSceneInfo& Owner) -> void
	{ RemovePrimitive(Owner); Sources.erase(&Owner); Owner.DrawLists = nullptr; }
	auto FCachedMeshDrawCommandStorage::Reset() -> void
	{
		MeshPreparation.Reset();
		for (auto* Source : Sources) RemovePrimitive(*Source);
		require(StateBucketLookup.empty() && FreeStateBucketIds.size() == StateBuckets.size());
		Entries.clear(); FreeIndices.clear();
		StateBuckets.clear(); FreeStateBucketIds.clear();
	}
	auto FCachedMeshDrawCommandStorage::FindStaticCommandInfo(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList& List,
		uint32 MeshIndex, FStaticMeshCommandVariant Variant, const FVertexFactoryInputBinding* Input) const
		-> FCachedMeshDrawCommandInfo
	{
		const auto* Entry = FindStaticEntry(Owner, &List, MeshIndex, Variant);
		return Entry && (!Input || Entry->Input == Input) ? Entry->Info : FCachedMeshDrawCommandInfo{};
	}
	auto FCachedMeshDrawCommandStorage::GetDraw(const FEntry& Entry) const -> const FStoredDraw&
	{
		return Entry.DirectDraw ? *Entry.DirectDraw : StateBuckets[Entry.Info.StateBucketId]->Draw;
	}
	auto FCachedMeshDrawCommandStorage::GetCommand(const FCachedMeshDrawCommandInfo& Source) const -> const FMeshDrawCommand*
	{
		const auto* Entry = GetRetainedEntry(Source);
		return Entry ? &GetDraw(*Entry).Command : nullptr;
	}
	auto FCachedMeshDrawCommandStorage::GetRetainedBindings(const FCachedMeshDrawCommandInfo& Source,
		const FRenderResourceGeneration& Current) const -> FMeshPassShaderBindings
	{
		const auto* Entry = Current == Generation ? GetRetainedEntry(Source) : nullptr;
		if (!Entry) return {};
		const auto& Draw = GetDraw(*Entry);
		return {Draw.MaterialBindings, {Draw.Command.CachedPipelineId, Draw.Selection}};
	}
	auto FCachedMeshDrawCommandStorage::GetRetainedEntry(const FCachedMeshDrawCommandInfo& Source) const -> const FEntry*
	{
		const int32 Index = Source.CommandIndex;
		if (Index < 0 || static_cast<size_t>(Index) >= Entries.size()) return nullptr;
		const auto& Entry = Entries[Index];
		return Entry && Entry->Info == Source ? Entry.get() : nullptr;
	}
	auto FCachedMeshDrawCommandStorage::FindStaticEntry(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList* List,
		uint32 MeshIndex, FStaticMeshCommandVariant Variant) const -> const FEntry*
	{
		if (!List || Owner.DrawLists != this || Owner.StaticMeshes.get() != List || MeshIndex >= Owner.StaticMeshRelevances.size())
			return nullptr;
		const int32 Index = Owner.StaticMeshRelevances[MeshIndex].GetStaticMeshCommandInfoIndex(Variant);
		if (Index < 0 || static_cast<size_t>(Index) >= Entries.size()) return nullptr;
		const auto& Entry = Entries[Index];
		if (!Entry || Entry->Info.CommandIndex != Index || Entry->Info.MeshPass != Variant.Pass)
			return nullptr;
		return Entry.get();
	}
	auto FCachedMeshDrawCommandStorage::Validate(const FEntry& Entry, const FVertexFactoryInputBinding* Binding,
		const std::array<uint64, 2>& ExpectedBindings, const FMeshDrawPipelineKey& ExpectedPipeline,
		FResolvedStaticMeshView::FMaterialUniform* OutMaterial) const -> FCachedMeshDrawCommandInfo
	{
		const auto& Draw = GetDraw(Entry);
		if ((Binding && Entry.Input != Binding) || Entry.Bindings != ExpectedBindings
			|| Draw.Command.CachedPipelineId != ExpectedPipeline.PipelineId || Draw.Selection != ExpectedPipeline.Selection) return {};
		if (OutMaterial) *OutMaterial = Entry.Material;
		return Entry.Info;
	}
	auto FCachedMeshDrawCommandStorage::FindStaticCommand(const FPrimitiveSceneInfo& Owner,
		const FPreparedStaticMeshPrimitive& Primitive, const FPreparedStaticMeshDraw& Draw, const FMeshPassShaderBindings& Pipeline,
		const FRHIResource* MaterialUniform, FResolvedStaticMeshView::FMaterialUniform* Material) const -> FCachedMeshDrawCommandInfo
	{
		if (!Primitive.CollectedBinding || !Primitive.StaticMeshes || Owner.DrawLists != this
			|| Owner.StaticMeshes != Primitive.StaticMeshes || Draw.StaticMeshIndex >= Owner.StaticMeshRelevances.size()) return {};
		const auto* Entry = FindStaticEntry(Owner, Primitive.StaticMeshes.get(), Draw.StaticMeshIndex, Pipeline.GetStaticVariant());
		if (!Entry) return {};
		return Validate(*Entry, Primitive.CollectedBinding.get(), GetMaterialBindings(Draw.Command->Material, MaterialUniform),
			Pipeline.GetDrawKey(), Material);
	}
	auto FCachedMeshDrawCommandStorage::FindCachedCommand(const FKey& Key, const FPrimitiveSceneInfo& Owner,
		FResolvedStaticMeshView::FMaterialUniform* Material, const FVertexFactoryInputBinding* Input) const -> FCachedMeshDrawCommandInfo
	{
		const auto* Entry = FindStaticEntry(Owner, Key.Mesh.List.get(), Key.Mesh.MeshIndex, Key.Mesh.Variant);
		if (!Entry || !Key.Pipeline.PipelineId) return {};
		return Validate(*Entry, Input, Key.Bindings, Key.Pipeline, Material);
	}
	auto FCachedMeshDrawCommandStorage::Publish(const FKey& Key, FMeshDrawCommand Command, FPrimitiveSceneInfo& Owner,
		const FMeshPassShaderBindings& Shaders,
		const FVertexFactoryInputBinding* Input, FResolvedStaticMeshView::FMaterialUniform Material) -> FCachedMeshDrawCommandInfo
	{
		require(Command.bFinalized && Command.bCached && Shaders
			&& Command.CachedPipelineId == Key.Pipeline.PipelineId && Shaders.GetDrawKey() == Key.Pipeline);
		const auto& Mesh = Key.Mesh;
		if (!Mesh.List || Mesh.List != Owner.StaticMeshes || Mesh.MeshIndex >= Owner.StaticMeshRelevances.size()) return {};
		Attach(Owner);
		if (IsInRenderingThread() && !IsInitialized()) InitResource(FRHICommandListImmediate::Get());
		auto& Relevance = Owner.StaticMeshRelevances[Mesh.MeshIndex];
		auto& Slots = Relevance.CommandInfos;
		const auto Slot = std::ranges::find(Slots, Mesh.Variant, &FStaticMeshBatchRelevance::FCommandSlot::Variant);
		auto& Index = Slot == Slots.end() ? Slots.emplace_back(Mesh.Variant, INDEX_NONE).CommandIndex : Slot->CommandIndex;
		if (Index == INDEX_NONE)
			Index = AllocateCacheSlot(Entries, FreeIndices);
		else
			RemoveEntry(Index);
		for (auto& Range : Material.CollectionUniforms) Range.ResourceOwner = {};
		auto Entry = std::make_unique<FEntry>();
		Entry->Info.CommandIndex = Index;
		Entry->Info.MeshPass = Shaders.GetPass();
		TraceMeshSelection(nullptr, Entry->Info.MeshPass, "static_publish");
		const auto Factory = FindMeshVertexFactory(Key.Pipeline.Selection.FactoryKey);
		const bool bShare = Factory && Factory->SupportsGPUScene()
			&& std::visit([](const auto& Args) { return Args.InstanceCount == 1; }, Command.DrawParameters)
			&& std::ranges::none_of(Command.CachedPipelineId->VertexDeclaration->GetElements(),
				[](const auto& Element) { return Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance; });
		if (bShare)
			Entry->Info.StateBucketId = FindOrAddStateBucket(std::move(Command), Shaders);
		else
			Entry->DirectDraw = std::make_unique<FStoredDraw>(std::move(Command), Shaders, Key.Pipeline.Selection);
		Entry->Bindings = Key.Bindings; Entry->Input = Input; Entry->Material = std::move(Material);
		Entries[Index] = std::move(Entry);
		return Entries[Index]->Info;
	}
	auto FCachedMeshDrawCommandStorage::ReleaseRHI() -> void { Reset(); }
	auto FCachedMeshDrawCommandStorage::ReleaseRHIForAllResources() -> void
	{
		std::vector<FCachedMeshDrawCommandStorage*> Storages;
		VisitInitializedRenderResources([&](FRenderResource& Resource) {
			if (auto* Storage = dynamic_cast<FCachedMeshDrawCommandStorage*>(&Resource)) Storages.push_back(Storage);
		});
		for (auto* Storage : Storages) Storage->ReleaseResource();
	}
	auto FCachedMeshDrawCommandStorage::InvalidateMeshPreparationForAllResources(bool bUpdateStaticMeshElements) -> void
	{
		VisitInitializedRenderResources([bUpdateStaticMeshElements](FRenderResource& Resource) {
			if (auto* Storage = dynamic_cast<FCachedMeshDrawCommandStorage*>(&Resource))
			{
				Storage->MeshPreparation.Reset();
				Storage->bNeedsStaticMeshElementUpdate |= bUpdateStaticMeshElements;
			}
		});
	}
	auto FParallelMeshDrawCommandPass::AddCachedMeshDrawCommand(const FMeshDrawCommand& Command, const FMeshPassBindings* Bindings,
		std::optional<std::array<float, 3>> Bias, uint32 InstanceIdOffset, uint32 SourceDrawIndex) -> void
	{
		require(Command.bCached && Command.bFinalized && Bindings && !bFinalized);
		auto& List = VisibleMeshDrawCommands;
		List.push_back({.Command = &Command, .Pass = Bindings, .DepthBias = Bias.value_or(Command.DepthBias),
			.PrimitiveIdBufferOffset = InstanceIdOffset,
			.SourceDrawIndex = SourceDrawIndex == INDEX_NONE_U32 ? static_cast<uint32>(List.size()) : SourceDrawIndex});
	}
	auto FParallelMeshDrawCommandPass::GetVisibleForSource(uint32 SourceDrawIndex) const -> const FVisibleMeshDrawCommand*
	{
		if (RenderFrame != GRenderFrameCounterRenderThread || SourceDrawIndex >= SourceCommandIndices.size()) return nullptr;
		const auto Index = SourceCommandIndices[SourceDrawIndex];
		if (Index == INDEX_NONE_U32) return nullptr;
		return &VisibleMeshDrawCommands[Index];
	}
	auto FCachedPassMeshDrawListContext::FinalizeCommand(const FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command,
		const FMeshPassBindings* Bindings) -> void
	{
		require(!Bindings && !Command.bFinalized && Command.bCached && Command.CachedPipelineId && Input.ShaderBindings.GetPass() == Pass);
		Command.bFinalized = true;
		const auto Owner = Input.Primitive.SceneInfo.Resolve(); require(Owner);
		CommandInfo = Storage.Publish(FCachedMeshDrawCommandStorage::MakeKey(Input.Draw, Input.Primitive, Input.ShaderBindings, Input.Material.Uniform.Buffer), std::move(Command), *Owner, Input.ShaderBindings, Input.Primitive.CollectedBinding.get(), Input.Material);
	}
	auto FDynamicPassMeshDrawListContext::AddCommand(FMeshDrawCommand& Initializer) -> FMeshDrawCommand&
	{
		require(Pass.RenderFrame == GRenderFrameCounterRenderThread);
		auto& Command = Pass.MeshDrawCommandStorage.emplace_back(Initializer);
		Command.bFinalized = false;
		return Command;
	}
	auto FDynamicPassMeshDrawListContext::FinalizeCommand(const FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command,
		const FMeshPassBindings* Bindings) -> void
	{
		require(Pass.RenderFrame == GRenderFrameCounterRenderThread);
		require(!Command.bFinalized && !Command.bCached && Command.CachedPipelineId && Input.ShaderBindings.GetPass() == Pass.GetPass());
		Command.bFinalized = true;
		require(Bindings && !Pass.bFinalized);
		Pass.VisibleMeshDrawCommands.push_back({.Command = &Command, .Pass = Bindings, .DepthBias = Command.DepthBias,
			.PrimitiveIdBufferOffset = Input.InstanceIdOffset, .SourceDrawIndex = Input.Draw.ResolvedIndex});
	}

	auto FMeshDrawCommand::SetDrawParameters(const FPreparedStaticMeshPrimitive& Primitive,
		const FPreparedStaticMeshDraw& Draw) -> bool
	{
		require(!bFinalized);
		if (!Draw.Command || !Primitive.CollectedBinding || !Primitive.CollectedBinding->Declaration
			|| (CachedPipelineId && Draw.Command->Geometry.Topology != CachedPipelineId->PrimitiveTopology)
			|| !Draw.Command->Vertices.IsValid()
			|| (Draw.Command->Geometry.bIndexed && (!Draw.Command->Indices.IsValid()
				|| Draw.Command->Indices.Range.ByteOffset > std::numeric_limits<uint32>::max()))
			|| Draw.Command->Geometry.Validate(Draw.Command->Vertices.Range, Draw.Command->Indices.Range) != EGeometrySubmissionOutcome::Submitted
			|| Primitive.CollectedBinding->ValidateInputs(Draw.Command->Geometry) != EGeometrySubmissionOutcome::Submitted) return false;
		VertexStreams.clear();
		for (const auto& Stream : Primitive.CollectedBinding->Streams) VertexStreams.push_back({Stream.StreamIndex, Stream.VertexBuffer.GetReference(), Stream.Offset, Stream.Stride});
		IndexBuffer = Draw.Command->Geometry.bIndexed ? Draw.Command->Indices.Buffer.GetReference() : nullptr;
		IndexBufferOffset = IndexBuffer ? static_cast<uint32>(Draw.Command->Indices.Range.ByteOffset) : 0;
		if (IndexBuffer) DrawParameters = Draw.Command->Geometry.GetIndexedDrawArguments();
		else DrawParameters = Draw.Command->Geometry.GetDrawArguments();
		IndirectArgs = {}; IndirectArgsOffset = 0;
		return true;
	}

	auto FMeshDrawCommand::SubmitVisible(FRHICommandList& Commands, const FMeshDrawShaderBindings& VertexPass, const FMeshDrawShaderBindings& FragmentPass,
		const std::array<float, 3>& Bias,
		FMeshDrawCommandStateCache* StateCache, const FMeshDrawCommandSceneArgs& SceneArgs) const -> bool
	{
		if (!bFinalized || !Commands.IsInsideRenderPass() || !CachedPipelineId
			|| !std::ranges::all_of(Bias, [](float Value) { return std::isfinite(Value); })) return false;
		FMeshDrawCommandStateCache Local;
		auto& Cache = StateCache ? *StateCache : Local;
		const auto& State = *CachedPipelineId;
		if (!State.IsBound() || !VertexBindings || !VertexPass
			|| bool(FragmentBindings) != bool(FragmentPass)) return false;
		if (Cache.CommandList != &Commands || !Cache.RenderPass || &Cache.RenderPass->Info.RenderTargetLayout != Commands.GetActiveRenderTargetLayout())
		{
			Cache = {.DrawCalls = Cache.DrawCalls, .CommandList = &Commands, .RenderPass = Commands.GetActiveRenderPass()};
		}
		const bool bBind = Cache.PipelineId != CachedPipelineId;
#if PSO_PRECACHING_VALIDATE
		const bool bValidate = PSOPrecacheValidation::IsEnabled();
#else
		constexpr bool bValidate = false;
#endif
		std::optional<FGraphicsPipelineStateInitializer> Initializer;
		if (bBind || bValidate)
		{
			Initializer.emplace(State.AsGraphicsPipelineStateInitializer());
			Commands.ApplyCachedRenderTargets(*Initializer);
		}
		if (bBind)
		{
			SetGraphicsPipelineState(Commands, *Initializer);
			Cache.PipelineId = CachedPipelineId;
			Cache.Vertex.Shader = Cache.Fragment.Shader = nullptr;
			Cache.Vertex.Parameters.clear(); Cache.Fragment.Parameters.clear();
			Cache.DepthBias.reset();
		}
		if (!SceneArgs.VertexPushConstants.empty())
			Commands.PushConstants(EShaderStageFlags::Vertex, 0, static_cast<uint32>(SceneArgs.VertexPushConstants.size()), SceneArgs.VertexPushConstants.data());
		constexpr auto Slot = ERHIUniformBufferStaticSlot::InstanceCulling;
		if ((VertexPass.bUsesRDGScene || FragmentPass.bUsesRDGScene) && Commands.UsesGraphicsStaticSlot(Slot))
		{
			if (!Cache.SelectInstanceIdUniform(Commands, SceneArgs.Uniforms.InstanceIds)) return false;
			const auto* View = SceneArgs.Uniforms.InstanceIds->GPUSceneInstanceIds;
			const auto Count = SceneArgs.NumInstances ? SceneArgs.NumInstances
				: std::visit([](const auto& Draw) { return Draw.InstanceCount; }, DrawParameters);
			if (!View || SceneArgs.InstanceIdByteOffset % sizeof(uint32) || SceneArgs.InstanceIdByteOffset >= View->Size
				|| uint64(Count) * sizeof(uint32) > View->Size - SceneArgs.InstanceIdByteOffset) return false;
			Commands.SetUniformBufferDynamicOffset(ERHIUniformBufferStaticSlot::InstanceCulling, SceneArgs.InstanceIdByteOffset);
		}
		else if (Commands.UsesGraphicsStaticSlot(Slot))
		{
			auto Range = SceneArgs.InstanceIds;
			if (!Range.Buffer) Range = VertexPass.NativeInstanceIds.Buffer ? VertexPass.NativeInstanceIds : FragmentPass.NativeInstanceIds;
			if (!Range.Buffer) Range = VertexBindings.NativeInstanceIds.Buffer ? VertexBindings.NativeInstanceIds : FragmentBindings.NativeInstanceIds;
			if (!Commands.SetStaticUniformBufferNativeView(Slot, Range)) return false;
		}
		VertexBindings.SetOnCommandList(Commands, Cache.Vertex);
		if (VertexPass && !VertexPass.SetOnCommandList(Commands, Cache.Vertex, SceneArgs.Uniforms.Scene)) return false;
		if (FragmentBindings) FragmentBindings.SetOnCommandList(Commands, Cache.Fragment);
		if (FragmentPass && !FragmentPass.SetOnCommandList(Commands, Cache.Fragment, SceneArgs.Uniforms.Scene)) return false;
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
		if (State.RasterizerState->GetInitializer().bEnableDepthBias && Cache.DepthBias != Bias)
		{ Commands.SetDepthBias(Bias[0], Bias[2], Bias[1]); Cache.DepthBias = Bias; }
		const auto& Geometry = *this;
		const auto ArgsBuffer = SceneArgs.IndirectArgsBuffer ? SceneArgs.IndirectArgsBuffer : IndirectArgs;
		const auto ArgsOffset = SceneArgs.IndirectArgsBuffer ? SceneArgs.IndirectArgsByteOffset : IndirectArgsOffset;
		if (ArgsBuffer)
		{
			if (Geometry.IndexBuffer) Commands.DrawIndexedIndirect(ArgsBuffer, ArgsOffset);
			else Commands.DrawIndirect(ArgsBuffer, ArgsOffset);
		}
		else if (const auto* Indexed = std::get_if<FRHIDrawIndexedArguments>(&Geometry.DrawParameters))
		{ auto Args = *Indexed; if (SceneArgs.PrimitiveIdOffset != INDEX_NONE_U32) Args.FirstInstance = SceneArgs.PrimitiveIdOffset; if (SceneArgs.NumInstances) Args.InstanceCount = SceneArgs.NumInstances; Commands.DrawIndexed(Args); }
		else { auto Args = std::get<FRHIDrawArguments>(Geometry.DrawParameters); if (SceneArgs.PrimitiveIdOffset != INDEX_NONE_U32) Args.FirstInstance = SceneArgs.PrimitiveIdOffset; if (SceneArgs.NumInstances) Args.InstanceCount = SceneArgs.NumInstances; Commands.Draw(Args); }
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

	auto FMeshPassProcessor::SelectMaterial(const FMaterialRenderData& Requested, FMaterialRenderProxy* Proxy,
		const FMeshVertexFactoryImplementation& Factory, ERHIFeatureLevel FeatureLevel, bool bSupportsGBuffer) const -> const FMaterialRenderData*
	{
		const auto Pass = GetVertexFactoryPass();
		const auto* Vertex = Factory.GetShaderType(Pass);
		if (!Vertex) return nullptr;
		const auto CanDraw = [&](const FMaterialRenderData& Material) {
			if (!Material.IsReadyForRendering()) return false;
			const auto& Program = Material.ShaderMap;
			if (!Program) return true; // Fixed shaders for the built-in error material and procedural publications.
			if (Program->GetCompilationOutput().FeatureLevel != FeatureLevel) return false;
			const auto& Map = *Program;
			const auto Fragment = GetFragmentShader(Material.PlanningPassIdentity.ShaderMap.BlendMode);
			return Fragment.Type && Map.FindShaderIndex(*Fragment.Type, &Factory.GetType(), Fragment.PermutationId)
				&& (!Factory.UsesGeneratedMaterialVertexStage(Pass)
					|| Map.FindShaderIndex(*Vertex, &Factory.GetType(), Factory.GetShaderPermutationId(Pass)));
		};
		if (!IsMeshRelevant(Requested.PlanningPassIdentity, {}, bSupportsGBuffer)) return nullptr;
		if (CanDraw(Requested)) return &Requested;
		if (auto* Default = GetFallbackMaterialRenderProxy_RenderThread(Proxy))
		{
			if (const auto* Material = Default->GetMaterialNoFallback())
			{
				if (!IsMeshRelevant(Material->PlanningPassIdentity, {}, bSupportsGBuffer)) return nullptr;
				if (CanDraw(*Material)) return Material;
			}
		}
		const auto& Error = GetErrorMaterialRenderData();
		return IsMeshRelevant(Error.PlanningPassIdentity, {}, bSupportsGBuffer) ? &Error : nullptr;
	}

	auto FMeshPassProcessor::ShouldDrawBatch(const FMaterialPlanningPassIdentity& Material, const FMeshVertexFactoryImplementation& Factory,
		const FPrimitiveRenderParticipation& Participation, bool bSupportsGBuffer) const -> bool
	{
		return SupportsVertexFactory(Factory) && IsMeshRelevant(Material, Participation,
			bSupportsGBuffer && Factory.GetShaderType(MaterialMeshPassGBuffer) != nullptr);
	}
	auto FMeshPassProcessor::SelectMeshPass(const FMeshPassProcessorBatch& Batch, FSelection& Out, std::string& Error) const -> bool
	{
		CheckRenderingThread();
		const auto MeshPass = GetVertexFactoryPass();
		const auto* Vertex = Batch.Factory.GetShaderType(MeshPass);
		if (!Vertex || Vertex->GetFrequency() != EShaderFrequency::Vertex)
		{
			Error = "Missing vertex shader for the selected mesh pass.";
			return false;
		}
		const auto Fragment = GetFragmentShader(Batch.Material.ShaderMap.BlendMode);
		if (!Fragment.Type || Fragment.Type->GetFrequency() != EShaderFrequency::Fragment)
		{
			Error = "Unsupported mesh pass fragment shader.";
			return false;
		}
		FMaterialShaderTypes Types;
		Types.AddShaderType(Vertex, Batch.Factory.GetShaderPermutationId(MeshPass));
		Types.AddShaderType(Fragment.Type, Fragment.PermutationId);
		Out = {MeshPass, Types, Fragment.FixedRequest, DescribeMeshDraw(Batch.PipelineState, Batch.Topology,
			Batch.Material.ShaderMap.BlendMode, Batch.bReversedZ)};
		return true;
	}
	auto FMeshPassProcessor::MatchesBatch(const FMeshPassProcessorBatch& Batch, const FMeshDrawDescription& Draw,
		const FVertexFactoryInputBinding& Input) const -> bool
	{
		const auto& Key = Draw.PipelineKey;
		return Draw.Material.PlanningPassIdentity == Batch.Material && Key.Material == Batch.Material
			&& Key.FactoryKey == Batch.Factory.GetType().GetStableKey() && Key.LayoutKey == Batch.Factory.GetLayoutKey()
			&& Input.GetFactoryKey() == Key.FactoryKey && Input.GetLayoutKey() == Key.LayoutKey
			&& Key.Topology == Batch.Topology && Key.Rasterizer == Batch.PipelineState.Rasterizer
			&& Key.Depth == Batch.PipelineState.Depth && Key.ColorBlend == Batch.PipelineState.ColorBlend;
	}
	auto MakeMeshPassProcessorBatch(const FMeshDrawCommandBuildInput& Input,
		const FMeshVertexFactoryImplementation& Factory) -> FMeshPassProcessorBatch
	{
		const auto& Draw = *Input.Draw.Command;
		const auto& Key = Draw.PipelineKey;
		const auto& Pipeline = Input.ShaderBindings.GetDrawKey().Selection;
		const bool bModelData = Pipeline.Pass == EMeshPipelinePass::GBuffer && Pipeline.NumColorRenderTargets == 5;
		return {Draw.Material.PlanningPassIdentity, Factory, {Key.Rasterizer, Key.Depth, Key.ColorBlend, bModelData},
			Key.Topology, {}, Draw.bSupportsGBuffer, Key.Depth.CompareOp == ERHIDepthCompareOp::GreaterOrEqual};
	}
	auto FMeshPassProcessor::BuildMeshDrawCommands(const FMeshPassProcessorBatch& Batch, const FMeshDrawCommandBuildInput& Input) const -> FShaderCompletion
	{
		if (!ShouldDrawBatch(Batch)) return {};
		if (!DrawListContext) return FShaderCompletion::Failure("Mesh command build requires a local draw-list context.");
		return PrepareMeshDrawCommand(Batch, Input, DrawListContext->Cache, DrawListContext);
	}
	auto FMeshPassProcessor::CheckMeshDrawResources(const FMeshPassProcessorBatch& Batch, const FMeshDrawCommandBuildInput& Input,
		FMeshDrawCommandBindingCache& Cache) const -> FShaderCompletion
	{
		if (!ShouldDrawBatch(Batch)) return {};
		return PrepareMeshDrawCommand(Batch, Input, Cache, nullptr);
	}
	auto FMeshPassProcessor::PrepareMeshDrawCommand(const FMeshPassProcessorBatch& Batch, const FMeshDrawCommandBuildInput& Input,
		FMeshDrawCommandBindingCache& Cache, FMeshPassDrawListContext* Context) const -> FShaderCompletion
	{
		FSelection Selection;
		std::string Error;
		if (!SelectMeshPass(Batch, Selection, Error)) return FShaderCompletion::Failure(std::move(Error));
		auto* DynamicPass = Context ? Context->GetDynamicPass() : nullptr;
		const bool bCached = Context && !DynamicPass;
		const auto MeshPass = Selection.MeshPass;
		const auto& Description = Selection.Description;
		const auto& Draw = Input.Draw;
		const auto& Primitive = Input.Primitive;
		const auto& Pipeline = Input.ShaderBindings;
		// Compatible base-pass routes share material/pass packets; variant shaders
		// still distinguish vertex bindings. HitProxy keeps its request-local domain.
		const auto BindingPass = GetPass() == EMeshPipelinePass::SortedTranslucency
			? EMeshPipelinePass::Forward : GetPass();
		if (!Draw.Command || !Primitive.CollectedBinding || !Pipeline || Input.Commands.IsInsideRenderPass())
		{ return FShaderCompletion::Failure("Mesh bindings require an admitted draw and an outside-pass preparation context."); }
		const auto& Key = Draw.Command->PipelineKey;
		if (!MatchesBatch(Batch, *Draw.Command, *Primitive.CollectedBinding)
			|| Pipeline.GetPass() != GetPass()
			|| !Pipeline.GetState().Matches(Description)
			|| !Pipeline.MaterialShaders || Pipeline.MaterialShaders.GetIdentity() != Batch.Material.ShaderMap
			|| Pipeline.GetDrawKey().Selection.VertexFactoryPass != MeshPass || !Pipeline.MaterialShaders.MatchesShaderTypes(Selection.Types)
			|| Pipeline.GetDrawKey().Selection.FactoryKey != Key.FactoryKey || Pipeline.GetDrawKey().Selection.LayoutKey != Key.LayoutKey
			|| (bCached && (!Primitive.StaticMeshes || Input.HitProxy.Buffer)))
		{ return FShaderCompletion::Failure("Mesh command binding context does not match the selected pass and admitted batch."); }
		if (!Pipeline.VertexShader)
		{ return FShaderCompletion::Failure("Mesh command binding requires prepared native resources."); }
		FMeshDrawCommand Initializer;
		auto* Command = Context ? &Context->AddCommand(Initializer) : &Initializer;
		Command->CachedPipelineId = Pipeline.GetPipelineId();
#if MESH_DRAW_COMMAND_DEBUG_DATA
		Command->DebugData = {.VertexFactoryType = &Batch.Factory.GetType(), .PSOCollectorIndex = PSOCollectorIndex};
#endif
		Command->bCached = bCached;
		if (!Command->SetDrawParameters(Primitive, Draw))
		{ return FShaderCompletion::Failure("Mesh command geometry finalization failed."); }
		const auto Raster = GetPass() == EMeshPipelinePass::ShadowDepth
			? MakeShadowRasterizerState(Batch.PipelineState.Rasterizer) : Pipeline.GetState().RasterizerState->GetInitializer();
		Command->DepthBias = {Raster.DepthBiasConstantFactor, Raster.DepthBiasSlopeFactor, Raster.DepthBiasClamp};
		if (!Command->bCached && GetPass() == EMeshPipelinePass::ShadowDepth && Draw.RasterBias) Command->DepthBias = *Draw.RasterBias;
		{
			const auto& Vertex = Pipeline.VertexShader;
			const auto VertexKey = std::make_tuple(Draw.PrimitiveIndex, Draw.MaterialUniformIndex, BindingPass, Vertex->GetRHIShader(false));
			if (const auto Found = Cache.Vertices.find(VertexKey); Found != Cache.Vertices.end()) Command->VertexBindings = Found->second;
			else
			{
				Command->VertexBindings = PrepareMeshVertexMaterial(*Vertex, Vertex->Prepare(Input.Commands, Input.PrimitiveUniform, *Primitive.CollectedBinding),
					Input.Material.Surface, Input.Material.Uniform, {}, Input.Material.CollectionUniforms, true);
				if (!Command->VertexBindings) { return FShaderCompletion::Failure("Mesh stable vertex binding collection failed."); }
				Cache.Vertices.emplace(VertexKey, Command->VertexBindings);
			}
		}
		if (Pipeline.FragmentLayout)
		{
			const auto& Layout = *Pipeline.FragmentLayout;
			const bool UsesPrimitive = std::ranges::any_of(Layout.GetEntries(), [](const auto& Entry) { return Entry.OwnerName == "Primitive"; });
			const auto FragmentKey = std::make_tuple(Draw.MaterialUniformIndex, BindingPass,
				UsesPrimitive ? Draw.PrimitiveIndex : std::numeric_limits<uint32>::max(), Pipeline.GetState().FragmentShader.GetReference());
			if (const auto Found = Cache.Fragments.find(FragmentKey); !Input.HitProxy.Buffer && Found != Cache.Fragments.end())
			{ Command->FragmentBindings = Found->second; ++Cache.SurfaceBindingBatchReuses; }
			else
			{
				FMeshDrawShaderBindings Bindings;
				if (!PrepareCompiledSurfaceMaterial(Pipeline.GetState().FragmentShader, Layout.ForMaterialParameters(true), Input.Material.Surface,
					Input.Material.Uniform, {}, Input.HitProxy, {}, Input.PrimitiveUniform, Input.Material.CollectionUniforms, Bindings))
				{ return FShaderCompletion::Failure("Mesh stable fragment binding collection failed."); }
				Command->FragmentBindings = std::move(Bindings);
				if (!Input.HitProxy.Buffer) Cache.Fragments.emplace(FragmentKey, Command->FragmentBindings);
				++Cache.PreparedSurfaceBindingBatches;
			}
		}
		if (!Context) return {};
		const FMeshPassBindings* Bindings = nullptr;
		if (DynamicPass)
		{
			const auto Result = DynamicPass->PreparePassBindings(Input, Cache, Bindings);
			if (!Result) return Result;
		}
		Context->FinalizeCommand(Input, *Command, Bindings);
		return {};
	}
	auto FParallelMeshDrawCommandPass::PreparePassBindings(const FMeshDrawCommandBuildInput& Input,
		FMeshDrawCommandBindingCache& Cache, const FMeshPassBindings*& Out) -> FShaderCompletion
	{
		const auto& Pipeline = Input.ShaderBindings;
		require(!bFinalized && Pipeline.GetPass() == Pass);
		const auto BindingPass = Pass == EMeshPipelinePass::SortedTranslucency
			? EMeshPipelinePass::Forward : Pass;
		const auto* GraphScene = std::get_if<FRDGMeshGPUSceneBinding>(&Input.GPUScene);
		auto* InstanceIds = GraphScene ? nullptr : std::get<FGPUSceneShaderParameters>(Input.GPUScene).GPUSceneInstanceIds.Buffer;
		const FPassGroupKey GroupKey{Pipeline.VertexShader.get(),
			Pipeline.FragmentLayout, InstanceIds, GraphScene != nullptr};
		if (!Input.HitProxy.Buffer)
		{
			if (const auto Found = PassGroups.find(GroupKey); Found != PassGroups.end())
			{
				Out = &Found->second;
				return {};
			}
		}
		const auto MakeKey = [&](FRHIShader* Shader) -> FMeshDrawCommandBindingCache::FPassKey {
			return {BindingPass, Shader, InstanceIds, GraphScene != nullptr};
		};
		auto Collect = [&](FRHIShader* Shader, const FCompiledSurfaceBindingLayout& Layout,
			FMeshDrawShaderBindings& Bindings) -> bool {
			const auto Key = MakeKey(Shader);
			if (!Input.HitProxy.Buffer)
				if (const auto Found = Cache.Passes.find(Key); Found != Cache.Passes.end()) { Bindings = Found->second; return true; }
			FMeshDrawShaderBindings Prepared;
			auto PassLayout = Layout.ForMaterialParameters(false);
			if (Pass == EMeshPipelinePass::SingleLayerWater) PassLayout = PassLayout.WithoutWaterInputs();
			FBufferRHIRef WaterData;
			if (std::ranges::any_of(PassLayout.GetEntries(), [](const auto& Entry) { return Entry.Name == "WaterData"; }))
			{
				const auto* Info = Input.Primitive.SceneInfo.Resolve();
				if (Info && Info->GetScene())
					if (auto Data = Info->GetScene()->GetWaterData_RenderThread()) WaterData = Data->GetBuffer();
				// Previews can render a water material without a registered Water Zone.
				if (!WaterData)
				{
					const FVector4f Empty(0.f);
					auto Desc = FRHIBufferCreateDesc::Create("View.EmptyWaterData", sizeof(Empty), sizeof(Empty),
						EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::Static);
					Desc.InitialData = {&Empty, sizeof(Empty)};
					WaterData = GDynamicRHI->RHICreateBuffer(Input.Commands, Desc);
					if (!WaterData) return false;
				}
			}
			if (!PrepareCompiledSurfaceMaterial(Shader, PassLayout, Input.Material.Surface, {}, Input.Lighting,
				Input.HitProxy, Input.ViewUniform, {}, {}, Prepared, Input.LocalLights, Input.GPUScene, {}, WaterData)) return false;
			Bindings = std::move(Prepared);
			if (!Input.HitProxy.Buffer) Cache.Passes.emplace(Key, Bindings);
			return true;
		};
		FMeshPassBindings Group;
		{
			const auto& Vertex = Pipeline.VertexShader;
			const auto Found = Cache.Passes.find(MakeKey(Vertex->GetRHIShader(false)));
			if (!Input.HitProxy.Buffer && Found != Cache.Passes.end()) Group.Vertex = Found->second;
			else
			{
				if (!Vertex->GetReflection()) return FShaderCompletion::Failure("Mesh vertex reflection is unavailable.");
				if (!Collect(Vertex->GetRHIShader(false), FCompiledSurfaceBindingLayout(Vertex->GetAcceptedParameterBindings()), Group.Vertex))
					return FShaderCompletion::Failure("Mesh view vertex binding collection failed.");
			}
		}
		Group.FragmentLayout = Pipeline.FragmentLayout;
		if (Group.FragmentLayout && !Collect(Pipeline.GetState().FragmentShader, *Group.FragmentLayout, Group.Fragment))
			return FShaderCompletion::Failure("Mesh view fragment binding collection failed.");
		Out = Input.HitProxy.Buffer ? StoreUniqueBindings(std::move(Group))
			: &PassGroups.emplace(GroupKey, std::move(Group)).first->second;
		return FShaderCompletion{};
	}
	auto FMeshPassProcessor::FSelection::GetShaderQuery(const FMeshPassProcessorBatch& Batch,
		const FMaterialShaderMap* Program) const -> FMaterialShaderQuery
	{
		FMaterialShaderQuery Query{.Types = Types, .Identity = Batch.Material.ShaderMap,
			.VertexFactoryType = &Batch.Factory.GetType(), .MeshPassKey = MeshPass};
		if (!Program || !Batch.Factory.UsesGeneratedMaterialVertexStage(MeshPass))
			Query.FixedVertexRuntimeRequest = Batch.Factory.GetRuntimeRequestName(MeshPass);
		if (FixedFragmentRequest) Query.FixedFragmentRuntimeRequest = FixedFragmentRequest;
		return Query;
	}

	auto FMeshPassProcessor::PrepareShaders(const FMeshPassProcessorBatch& Batch,
		const std::shared_ptr<const FMaterialShaderMap>& Program, const FShaderCompileOptions& Options, FMeshPassShaders& Out) const -> FShaderMapQueryResult
	{
		FSelection Selection;
		std::string Error;
		if (!SelectMeshPass(Batch, Selection, Error)) return {ERenderResourceCreateErrorCategory::InvalidConfiguration, std::move(Error)};
		const auto& Factory = Batch.Factory;
		FMeshPassShaders Candidate;
		auto Result = FMeshMaterialShaderMap::TryCompile(Program, Selection.GetShaderQuery(Batch, Program.get()),
			Options, Candidate.MaterialShaders);
		if (!Result) return Result;

		if (auto Bound = BindShaders(Factory, Selection, Candidate); !Bound) return Bound;
		Out = std::move(Candidate);
		return {};
	}

	auto FMeshPassProcessor::BindShaders(const FMeshVertexFactoryImplementation& Factory, const FSelection& Selection,
		FMeshPassShaders& Candidate) -> FShaderMapQueryResult
	{
		const auto MeshPass = Selection.MeshPass;
		const auto* Fragment = Selection.Types.GetShaderType(EShaderFrequency::Fragment);
		Candidate.VertexShader = Factory.Resolve(Candidate.MaterialShaders, MeshPass);
		auto* Pixel = Candidate.MaterialShaders.GetShader(EShaderFrequency::Fragment);
		if (!Pixel || Pixel->GetType() != Fragment)
			return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Mesh pass fragment shader type mismatch."};
		Candidate.FragmentShader = Pixel->GetOrCreateRHIShader(false);
		if (!Candidate.VertexShader)
			return {ERenderResourceCreateErrorCategory::InvalidConfiguration,
				std::format("Mesh pass has no vertex binding for '{}'.", Selection.Types.GetShaderType(EShaderFrequency::Vertex)->GetName())};
		if (!Candidate.VertexShader->GetRHIShader(false))
			return {ERenderResourceCreateErrorCategory::RHIResource,
				std::format("Mesh pass could not resolve the prepared RHI vertex shader '{}'.", Selection.Types.GetShaderType(EShaderFrequency::Vertex)->GetName())};
		if (!Candidate.FragmentShader)
			return {ERenderResourceCreateErrorCategory::RHIResource,
				std::format("Mesh pass could not resolve the prepared RHI fragment shader '{}'.", Fragment->GetName())};
		const auto* Surface = dynamic_cast<const FCompiledSurfaceMaterialShader*>(Pixel);
		Candidate.FragmentLayout = Surface ? &Surface->GetSurfaceLayout() : nullptr;
		Candidate.VertexFactoryPass = MeshPass;
		Candidate.FactoryKey = Factory.GetType().GetStableKey();
		Candidate.LayoutKey = Factory.GetLayoutKey();
		return {};
	}

	auto FMeshPassProcessor::BuildPSOInitializer(const FMeshPassProcessorBatch& Batch, const FMeshPassShaders& Shaders,
		FRHIVertexDeclaration* Declaration, FGraphicsPipelineStateInitializer& Out) const -> FShaderCompletion
	{
		FSelection Selection;
		if (auto Result = ValidatePipeline(Batch, Shaders, Declaration, Selection); !Result) return Result;
		Out = Selection.Description.MakeInitializer(Shaders.VertexShader->GetRHIShader(false), Shaders.FragmentShader,
			Declaration, Shaders.MaterialShaders.GetPipelineLayout());
		return {};
	}
	auto FMeshPassProcessor::ValidatePipeline(const FMeshPassProcessorBatch& Batch, const FMeshPassShaders& Shaders,
		FRHIVertexDeclaration* Declaration, FSelection& Selection) const -> FShaderCompletion
	{
		std::string Error;
		if (!SelectMeshPass(Batch, Selection, Error)) return FShaderCompletion::Failure(std::move(Error));
		const auto& Factory = Batch.Factory;
		const auto MeshPass = Selection.MeshPass;
		if (!Declaration || !Shaders.MaterialShaders || Shaders.MaterialShaders.GetIdentity() != Batch.Material.ShaderMap
			|| Shaders.FactoryKey != Factory.GetType().GetStableKey() || Shaders.LayoutKey != Factory.GetLayoutKey()
			|| Shaders.VertexFactoryPass != MeshPass || !Shaders.MaterialShaders.MatchesShaderTypes(Selection.Types)
			|| !Shaders.VertexShader || !Shaders.FragmentShader || !Shaders.VertexShader->GetRHIShader(false))
			return FShaderCompletion::Failure("Mesh pipeline preparation does not match the selected pass shaders.");
		return {};
	}
	auto FMeshPassProcessor::PrecachePipelineIfRequested(const FGraphicsMinimalPipelineStateInitializer& State,
		const FRHIRenderTargetLayout& Targets) -> FShaderCompletion
	{
		if (!FRenderPipelinePreparationBatch::ShouldPrecachePipelines()) return {};
		auto Initializer = State.AsGraphicsPipelineStateInitializer();
		Initializer.SetRenderTargets(Targets);
		if (!FRenderPipelinePreparationBatch::PrecacheGraphicsPipeline(Initializer))
			return FShaderCompletion::Failure("Mesh pipeline precache did not complete successfully.");
		return {};
	}
	auto FMeshPassProcessor::ResolvePipeline(const FMeshPassProcessorBatch& Batch,
		const std::shared_ptr<const FMaterialShaderMap>& Program, const FRenderResourceGeneration& Generation,
		FRHIVertexDeclaration* Declaration) const -> FMeshPassShaderBindings
	{
		FSelection Selection;
		std::string Error;
		if (!Declaration || !SelectMeshPass(Batch, Selection, Error)) return {};
		const auto& Factory = Batch.Factory;
		const auto Query = Selection.GetShaderQuery(Batch, Program.get());
		FMeshPassShaders Shaders;
		if (!FMaterialShaderMap::TryGetShaders(Program, Query, Generation, Shaders.MaterialShaders))
			return {};
		if (!BindShaders(Factory, Selection, Shaders)) return {};
		FMeshPassShaderBindings Pipeline;
		if (!PreparePipeline(Batch, Shaders, Declaration, Pipeline)) return {};
		return Pipeline;
	}
	auto FMeshPassProcessor::PreparePipeline(const FMeshPassProcessorBatch& Batch,
		const FMeshPassShaders& Shaders, FRHIVertexDeclaration* Declaration, FMeshPassShaderBindings& Out) const -> FShaderCompletion
	{
		FSelection Selection;
		if (auto Result = ValidatePipeline(Batch, Shaders, Declaration, Selection); !Result) return Result;
		auto State = Selection.Description.MakeMinimalInitializer(Shaders.VertexShader->GetRHIShader(false),
			Shaders.FragmentShader, Declaration, Shaders.MaterialShaders.GetPipelineLayout());
		FMeshPassShaderBindings Pipeline(GetPass(), std::move(State), Shaders,
			Selection.Description.RenderTargets.NumColorRenderTargets);
		if (auto Result = PrecachePipelineIfRequested(Pipeline.GetState(), Selection.Description.RenderTargets); !Result) return Result;
		Out = std::move(Pipeline);
		return FShaderCompletion{};
	}

	namespace
	{
		struct FPassProcessorEntry
		{
			int32 PSOCollectorIndex = -1;
			EMeshPassFlags Flags = EMeshPassFlags::None;
			PassProcessorCreateFunction Create = nullptr;
			std::unique_ptr<FMeshPassProcessor> Prototype;
		};
		struct FPassProcessorRegistry
		{
			std::mutex Mutex;
			std::array<std::array<FPassProcessorEntry, MeshPassSlotCount>, static_cast<size_t>(EShadingPath::Num)> Entries;
		};
		auto PassProcessorRegistry() -> FPassProcessorRegistry&
		{
			static FPassProcessorRegistry Registry;
			return Registry;
		}
		auto IsValidMeshPass(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> bool
		{ return ShadingPath < EShadingPath::Num && static_cast<size_t>(Pass) < MeshPassSlotCount; }
	}

	FRegisterPassProcessorCreateFunction::FRegisterPassProcessorCreateFunction(
		PassProcessorCreateFunction InCreateFunction, EShadingPath InShadingPath, EMeshPipelinePass InPass, EMeshPassFlags Flags, int32 PSOCollectorIndex)
		: CreateFunction(InCreateFunction), ShadingPath(InShadingPath), Pass(InPass)
	{
		if (!CreateFunction || !IsValidMeshPass(ShadingPath, Pass)) return;
		auto& Registry = PassProcessorRegistry();
		std::lock_guard Lock(Registry.Mutex);
		auto& Entry = Registry.Entries[static_cast<size_t>(ShadingPath)][static_cast<size_t>(Pass)];
		if (Entry.Create) return;
		Entry.Flags = Flags;
		Entry.PSOCollectorIndex = PSOCollectorIndex;
		Entry.Create = CreateFunction;
		bRegistered = true;
	}
	FRegisterPassProcessorCreateFunction::~FRegisterPassProcessorCreateFunction()
	{
		if (!bRegistered) return;
		std::unique_ptr<FMeshPassProcessor> Retired;
		{
			auto& Registry = PassProcessorRegistry();
			std::lock_guard Lock(Registry.Mutex);
			auto& Entry = Registry.Entries[static_cast<size_t>(ShadingPath)][static_cast<size_t>(Pass)];
			if (Entry.Create != CreateFunction) return;
			Retired = std::move(Entry.Prototype);
			Entry.Create = nullptr;
			Entry.Flags = EMeshPassFlags::None;
			Entry.PSOCollectorIndex = -1;
		}
	}
	auto FPassProcessorManager::GetPassFlags(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> EMeshPassFlags
	{
		if (!IsValidMeshPass(ShadingPath, Pass)) return EMeshPassFlags::None;
		auto& Registry = PassProcessorRegistry();
		std::lock_guard Lock(Registry.Mutex);
		return Registry.Entries[static_cast<size_t>(ShadingPath)][static_cast<size_t>(Pass)].Flags;
	}
	auto FPassProcessorManager::GetPSOCollectorIndex(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> int32
	{
		if (!IsValidMeshPass(ShadingPath, Pass)) return -1;
		auto& Registry = PassProcessorRegistry();
		std::lock_guard Lock(Registry.Mutex);
		return Registry.Entries[static_cast<size_t>(ShadingPath)][static_cast<size_t>(Pass)].PSOCollectorIndex;
	}
	auto FPassProcessorManager::IsRegistered(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> bool
	{
		if (!IsValidMeshPass(ShadingPath, Pass)) return false;
		auto& Registry = PassProcessorRegistry();
		std::lock_guard Lock(Registry.Mutex);
		return Registry.Entries[static_cast<size_t>(ShadingPath)][static_cast<size_t>(Pass)].Create != nullptr;
	}
	auto FPassProcessorManager::GetRegisteredPasses(EShadingPath ShadingPath) -> std::vector<EMeshPipelinePass>
	{
		auto& Registry = PassProcessorRegistry();
		std::lock_guard Lock(Registry.Mutex);
		std::vector<EMeshPipelinePass> Passes;
		if (ShadingPath >= EShadingPath::Num) return Passes;
		for (size_t Index = 0; Index < MeshPassSlotCount; ++Index)
			if (Registry.Entries[static_cast<size_t>(ShadingPath)][Index].Create) Passes.push_back(static_cast<EMeshPipelinePass>(Index));
		return Passes;
	}
	auto FPassProcessorManager::CreateMeshPassProcessor(EShadingPath ShadingPath, EMeshPipelinePass Pass, FMeshPassDrawListContext* Context)
		-> std::unique_ptr<FMeshPassProcessor>
	{
		if (!IsValidMeshPass(ShadingPath, Pass)) return {};
		PassProcessorCreateFunction Create = nullptr;
		int32 PSOCollectorIndex = -1;
		{
			auto& Registry = PassProcessorRegistry();
			std::lock_guard Lock(Registry.Mutex);
			const auto& Entry = Registry.Entries[static_cast<size_t>(ShadingPath)][static_cast<size_t>(Pass)];
			Create = Entry.Create;
			PSOCollectorIndex = Entry.PSOCollectorIndex;
		}
		// Factories can query other passes; never invoke them under the registry lock.
		auto Processor = Create ? Create(PSOCollectorIndex) : nullptr;
		if (Processor && Processor->GetPass() != Pass) return {};
		if (Processor) Processor->SetDrawListContext(Context);
		return Processor;
	}
	auto FPassProcessorManager::GetMeshPassProcessor(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> const FMeshPassProcessor&
	{
		requiref(IsValidMeshPass(ShadingPath, Pass), "Invalid mesh pass processor index.");
		auto& Registry = PassProcessorRegistry();
		PassProcessorCreateFunction Create = nullptr;
		int32 PSOCollectorIndex = -1;
		{
			std::lock_guard Lock(Registry.Mutex);
			const auto& Entry = Registry.Entries[static_cast<size_t>(ShadingPath)][static_cast<size_t>(Pass)];
			if (Entry.Prototype) return *Entry.Prototype;
			Create = Entry.Create;
			PSOCollectorIndex = Entry.PSOCollectorIndex;
		}
		requiref(Create != nullptr, "Unregistered mesh pass processor.");
		auto Prototype = Create(PSOCollectorIndex);
		requiref(Prototype && Prototype->GetPass() == Pass, "Mesh pass factory returned an incompatible processor.");
		std::lock_guard Lock(Registry.Mutex);
		auto& Entry = Registry.Entries[static_cast<size_t>(ShadingPath)][static_cast<size_t>(Pass)];
		requiref(Entry.Create == Create, "Mesh pass registration changed during lookup.");
		if (!Entry.Prototype) Entry.Prototype = std::move(Prototype);
		return *Entry.Prototype;
	}

	auto FMeshPassProcessor::RasterVariants(const FSceneRenderPreparationConfig& Config, const FPSOPrecacheParams& Params,
		uint8 Count, bool bShadow, bool bPicking) -> std::vector<FMeshPSOPrecacheVariant>
	{
		std::vector<FMeshPSOPrecacheVariant> Result;
		for (uint8 Variant = 0; Variant < Count; ++Variant)
		{
			const FMeshPipelineRasterOptions Raster{(Variant & 4) != 0, (Variant & 1) != 0,
				Params.bOrientationChanging, (Variant & 2) != 0};
			if (Raster.bWireframe && !Config.bSupportsWireframe) continue;
			Result.push_back({Raster, bShadow || (!bPicking
				&& Raster.bWireframe == Params.bWireframe && Raster.bReversedZ == Params.bReversedZ)});
		}
		return Result;
	}

	struct FMeshPassProcessor::FPSOResources
	{
		FMeshMaterialShaderMapIdentity Identity;
		std::shared_ptr<const FMaterialShaderMap> Program;
		FPSOPrecacheVertexFactoryData VertexFactoryData;
		FRenderResourceGeneration Generation;
		FShaderMapPreparation FixedShaders;
		FMeshPassShaders Shaders;
		FVertexDeclarationRHIRef Declaration;

		~FPSOResources() { CheckRenderingThread(); }
	};

	FMeshPassProcessor::FMeshPassProcessor(int32 InPSOCollectorIndex) : IPSOCollector(InPSOCollectorIndex) {}
	FMeshPassProcessor::~FMeshPassProcessor() = default;
	auto FMeshPassProcessor::IsMeshRelevant(const FMaterialPlanningPassIdentity& Material,
		const FPrimitiveRenderParticipation& Participation, bool bSupportsGBuffer) const -> bool
	{
		const bool bSkyPass = GetPass() == EMeshPipelinePass::Sky || GetPass() == EMeshPipelinePass::HybridSky;
		if (GetPass() != EMeshPipelinePass::HitProxy && Material.bIsSky != bSkyPass) return false;
		const auto Purpose = GetPass() == EMeshPipelinePass::ShadowDepth ? EMeshCollectionPurpose::Shadow : EMeshCollectionPurpose::Receiver;
		return Participation.IsRelevant(Purpose) && IsMaterialRelevant(Material, bSupportsGBuffer);
	}
	auto FMeshPassProcessor::SupportsVertexFactory(const FMeshVertexFactoryImplementation& Factory) const -> bool
	{
		// Receivers are collected through Forward before GBuffer routing; shadows
		// have their own admission and must not reject otherwise valid receivers.
		return Factory.GetShaderType(GetVertexFactoryPass())
			&& (GetPass() == EMeshPipelinePass::ShadowDepth || Factory.GetShaderType(MaterialMeshPassForward));
	}
	auto FMeshPassProcessor::GetPSOPrecacheFactory(const FMaterialPSOPrecacheParams& Params) const
		-> std::shared_ptr<const FMeshVertexFactoryImplementation>
	{
		const auto* Type = Params.VertexFactoryData.VertexFactoryType;
		const auto Factory = Type ? FindMeshVertexFactory(Type->GetStableKey()) : nullptr;
		if (!Factory || &Factory->GetType() != Type || !IsEnabled(Params.PreparationConfig)
			|| !ShouldDrawBatch(Params.Material, *Factory, Params.PrecachePSOParams.Participation, true)
			|| GetPSOPrecacheVariants(Params.PreparationConfig, Params.PrecachePSOParams).empty()) return {};
		return Factory;
	}
	auto FMeshPassProcessor::PreparePSOResources(const FMaterialPSOPrecacheParams& Params,
		const FRenderResourceGeneration& Generation) -> std::optional<FPSOCollectorResult>
	{
		CheckRenderingThread();
		const auto Factory = GetPSOPrecacheFactory(Params);
		if (!Factory) return std::nullopt;
		const auto& Program = Params.GetGameThreadShaderMap();
		if (!Program || Program->GetCompilationOutput().FeatureLevel != Params.FeatureLevel
			|| Params.PreparationConfig.FeatureLevel != Params.FeatureLevel)
			return FPSOCollectorResult{EPSOCollectorPreparation::Failed, "Mesh PSO preparation requires a matching accepted program."};

		if (!PSOResources || PSOResources->Identity != Params.Material.ShaderMap || PSOResources->Program != Program
			|| PSOResources->VertexFactoryData != Params.VertexFactoryData || PSOResources->Generation != Generation)
		{
			const auto Fragment = GetFragmentShader(Params.Material.ShaderMap.BlendMode);
			if (!Fragment.Type)
				return FPSOCollectorResult{EPSOCollectorPreparation::Failed, "Unsupported mesh pass fragment shader."};
			auto Resources = std::make_unique<FPSOResources>();
			Resources->Identity = Params.Material.ShaderMap;
			Resources->Program = Program;
			Resources->VertexFactoryData = Params.VertexFactoryData;
			Resources->Generation = Generation;
			const auto Pass = GetVertexFactoryPass();
			if (!Factory->UsesGeneratedMaterialVertexStage(Pass))
				Resources->FixedShaders.Add("MeshVertexFactory", {Factory->GetRuntimeRequestName(Pass)});
			if (Fragment.FixedModule) Resources->FixedShaders.Add(Fragment.FixedModule, {Fragment.FixedRequest});
			PSOResources = std::move(Resources);
		}

		auto& Resources = *PSOResources;
		if (Resources.Declaration) return FPSOCollectorResult{EPSOCollectorPreparation::Ready};
		const auto Fixed = Resources.FixedShaders.Poll();
		if (!Fixed) return GetPSOShaderPreparationResult(Fixed);
		if (!GDynamicRHI || !IsTaskSchedulerRunning())
			return FPSOCollectorResult{EPSOCollectorPreparation::Failed, "Mesh PSO collection requires RHI and the task scheduler."};

		FPreparedShaderMapScope Prepared;
		const auto& P = Params.PrecachePSOParams;
		const FMeshPassProcessorBatch Batch{Params.Material, *Factory, {}, P.Topology, P.Participation};
		const auto Completion = PrepareShaders(Batch, Program, {}, Resources.Shaders);
		if (!Completion) return GetPSOShaderPreparationResult(Completion);
		const auto Elements = Params.VertexFactoryData.GetVertexElements();
		if (!Elements) return FPSOCollectorResult{EPSOCollectorPreparation::Failed, "Invalid precache vertex elements."};
		Resources.Declaration = GDynamicRHI->RHICreateVertexDeclaration(*Elements);
		if (!Resources.Declaration) return FPSOCollectorResult{EPSOCollectorPreparation::Failed, "Precache vertex declaration creation failed."};
		return FPSOCollectorResult{EPSOCollectorPreparation::Ready};
	}
	auto FMeshPassProcessor::CollectPSOInitializers(const FSceneRenderPreparationConfig& Config,
		const FMaterialShaderMap& Program, const FMaterialStaticProperties& Properties, const FPSOPrecacheVertexFactoryData& VertexFactoryData,
		const FPSOPrecacheParams& Params, FPSOPrecacheDataArray& Out) -> void
	{
		CheckRenderingThread();
		const auto& Map = Program;
		const FMaterialPlanningPassIdentity Identity{
			.ShaderMap = {.RenderLayout = Map.GetUniformExpressionSet().Layout.Identity, .ProgramIdentity = Map.ShaderMapId,
				.BlendMode = Properties.BlendMode, .ShadingModel = Properties.ShadingModel,
				.OpacityMaskThreshold = Properties.OpacityMaskThreshold},
			.bTwoSided = Properties.bTwoSided, .bIsSky = Properties.bIsSky, .DepthWritePolicy = Properties.DepthWritePolicy};
		const auto* Type = VertexFactoryData.VertexFactoryType;
		const auto Factory = Type ? FindMeshVertexFactory(Type->GetStableKey()) : nullptr;
		if (!Factory || &Factory->GetType() != Type || !IsEnabled(Config)
			|| !ShouldDrawBatch(Identity, *Factory, Params.Participation, true)) return;
		for (const auto& Variant : GetPSOPrecacheVariants(Config, Params))
		{
			auto PipelineState = MakeMeshPipelineState(Identity, Variant.Raster);
			PipelineState.bGBufferModelData = GetPass() == EMeshPipelinePass::GBuffer
											  && (Variant.bGBufferModelData || Properties.ShadingModel == EMaterialShadingModel::ClearCoat);
			if (GetPass() == EMeshPipelinePass::GBuffer && Properties.ShadingModel == EMaterialShadingModel::ClearCoat && !Variant.bGBufferModelData) continue;
			const FMeshPassProcessorBatch Batch{Identity, *Factory, PipelineState, Params.Topology, Params.Participation, true, Variant.Raster.bReversedZ};
			FGraphicsPipelineStateInitializer Initializer;
			require(PSOResources && PSOResources->Declaration);
			if (!BuildPSOInitializer(Batch, PSOResources->Shaders, PSOResources->Declaration, Initializer))
			{ requiref(false, "Prepared mesh resources do not match the append inputs."); }
			const bool bRequired = Variant.bRequired && (GetPass() != EMeshPipelinePass::GBuffer || Properties.ShadingModel == EMaterialShadingModel::ClearCoat || !Variant.bGBufferModelData);
			Out.emplace_back(Initializer, bRequired);
			Out.back().PSOCollectorIndex = PSOCollectorIndex;
			Out.back().VertexFactoryType = VertexFactoryData.VertexFactoryType;
		}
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
	auto FResolvedStaticMeshView::CanPublishGBufferFeedback() const -> bool
	{
		if (!Observations.GBufferSuccessfulDraws || Observations.GBufferRejectedDraws) return false;
		size_t Expected = 0;
		for (const auto& Draw : GetMeshDrawCommandPass(EMeshPipelinePass::GBuffer).GetMeshDrawCommands())
			Expected += Draw.NumSourceDraws;
		return Expected == Observations.GBufferSuccessfulDraws;
	}

	auto FResolvedStaticMeshView::FMeshPassDeleter::operator()(FParallelMeshDrawCommandPass* Pass) const -> void
	{
		delete Pass;
	}
	auto FResolvedStaticMeshView::GetMeshDrawCommandPass(EMeshPipelinePass Pass) -> FParallelMeshDrawCommandPass&
	{
		require(Pass < EMeshPipelinePass::Num);
		auto& Entry = MeshDrawCommandPasses[static_cast<size_t>(Pass)];
		if (!Entry) Entry.reset(new FParallelMeshDrawCommandPass(Pass));
		return *Entry;
	}
	auto FResolvedStaticMeshView::GetMeshDrawCommandPass(EMeshPipelinePass Pass) const -> const FParallelMeshDrawCommandPass&
	{
		require(Pass < EMeshPipelinePass::Num);
		const auto& Entry = MeshDrawCommandPasses[static_cast<size_t>(Pass)];
		static const FParallelMeshDrawCommandPass Empty;
		return Entry ? *Entry : Empty;
	}
	auto FResolvedStaticMeshView::GetVisibleMeshDrawCommand(const FPreparedStaticMeshDraw& Draw, RendererPrivate::EMeshPipelinePass Pass) const
		-> const RendererPrivate::FVisibleMeshDrawCommand*
	{
		if (Draw.ResolvedIndex >= Draws.size()) return nullptr;
		return GetMeshDrawCommandPass(Pass).GetVisibleForSource(Draw.ResolvedIndex);
	}

}

namespace Durin
{
	auto FPrimitiveSceneInfo::RemoveCachedMeshDrawCommands() -> void { if (DrawLists) DrawLists->RemovePrimitive(*this); }
	auto FPrimitiveSceneInfo::GetPrimitiveUniformBuffer(uint64 Batch) -> FUniformBuffer&
	{
		auto& Buffer = PrimitiveUniformBuffers[Batch];
		if (!Buffer) Buffer = FUniformBuffer::Create();
		return *Buffer;
	}
	auto FPrimitiveSceneInfo::RetainPrimitiveUniformBuffers(std::span<const uint64> Batches) -> void
	{
		CheckRenderingThread();
		const std::unordered_set<uint64> Live(Batches.begin(), Batches.end());
		if (std::ranges::any_of(PrimitiveUniformBuffers, [&](const auto& Entry) { return !Live.contains(Entry.first); })) RemoveCachedMeshDrawCommands();
		std::erase_if(PrimitiveUniformBuffers, [&](const auto& Entry) { return !Live.contains(Entry.first); });
	}
}
