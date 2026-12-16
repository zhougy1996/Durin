#include "Renderers/MeshPassProcessor.h"
#include "RDG/RDG.h"
#include "Tasks/TaskScheduler.h"
#include "PSOPrecache.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Renderers/MeshVertexFactory.h"
#include "SceneInfo.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "RDG/RDGParameters.h"
#include "Scene.h"

#include "DynamicRHI.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Materials/Material.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshRenderingCommon.h"
#include "Renderers/MeshRendererShared.h"
#include "RenderPipelineCreation.h"
#include "RenderResourcePreparation.h"
#include "RenderingThread.h"

namespace Durin::RendererPrivate
{
	auto FMeshDrawShaderBindings::SetOnCommandList(FRHICommandList& Commands, FShaderBindingState& State) const -> bool
	{
		if (!Shader) return false;
		if (State.Shader != Shader) { State.Shader = Shader; State.Parameters.clear(); }
		State.Changed.clear();
		for (const auto& Binding : StaticBindings)
		{
			const auto& Uniform = Commands.GetStaticUniformBuffer(Binding.Slot).Uniform;
			if (!Uniform) return false;
			if ((Binding.Slot == ERHIUniformBufferStaticSlot::Scene || Binding.Slot == ERHIUniformBufferStaticSlot::SingleLayerWater)
				&& Uniform->GetLayout().StaticSlot != Binding.Slot) return false;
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
		for (const auto& Binding : StaticBindings)
		{
			auto* Uniform = Commands.GetStaticUniformBuffer(Binding.Slot).Uniform.GetReference();
			Bind({Uniform, Binding.SetIndex, Binding.BindingIndex, 0, Binding.Type, 0,
				Binding.ResourceIndex == INDEX_NONE_U32 ? Uniform->GetSize() : 0, Binding.ResourceIndex});
		}
		if (!State.Changed.empty()) Commands.SetShaderParameters(Shader, State.Changed);
		return true;
	}
	auto FMeshDrawShaderBindings::operator==(const FMeshDrawShaderBindings& Other) const -> bool
	{
		return Shader == Other.Shader && StaticBindings == Other.StaticBindings
			&& std::ranges::equal(Parameters, Other.Parameters, [](const auto& A, const auto& B) {
			return A.Resource == B.Resource && A.SetIndex == B.SetIndex && A.BindingIndex == B.BindingIndex
				&& A.ArrayElement == B.ArrayElement && A.Type == B.Type && A.Offset == B.Offset && A.Size == B.Size && A.ResourceIndex == B.ResourceIndex;
		});
	}
	auto GetMinimalPipelineStateHash(const FGraphicsMinimalPipelineStateInitializer& State) -> size_t
	{
		return std::hash<FRHIShader*>{}(State.VertexShader)
			^ (std::hash<FRHIShader*>{}(State.FragmentShader) << 1)
			^ static_cast<size_t>(State.PrimitiveTopology);
	}

	auto MatchesPipelineState(const FGraphicsMinimalPipelineStateId& A, const FGraphicsMinimalPipelineStateId& B) -> bool
	{
		// Cached and dynamic commands in the same draw range can come from different tables.
		return A == B || (A && B && *A == *B);
	}

	static auto MakePipelineStateId(FGraphicsMinimalPipelineStateInitializer Value) -> FGraphicsMinimalPipelineStateId
	{
		// Native PSO keys use the canonical RHI state objects.
		if (Value.RasterizerState) Value.RasterizerState = RHICreateRasterizerState(Value.RasterizerState->GetInitializer());
		if (Value.DepthStencilState) Value.DepthStencilState = RHICreateDepthStencilState(Value.DepthStencilState->GetInitializer());
		if (Value.BlendState) Value.BlendState = RHICreateBlendState(Value.BlendState->GetInitializer());
		return std::make_shared<const FGraphicsMinimalPipelineStateInitializer>(std::move(Value));
	}

	static auto GetPipelineStateId(FGraphicsMinimalPipelineStateInitializer Value,
		FGraphicsMinimalPipelineStateSet& PassSet) -> FGraphicsMinimalPipelineStateId
	{
		const auto Hash = GetMinimalPipelineStateHash(Value);
		const auto [First, End] = PassSet.equal_range(Hash);
		for (auto It = First; It != End; ++It)
			if (*It->second == Value) return It->second;
		return PassSet.emplace(Hash, MakePipelineStateId(std::move(Value)))->second;
	}

	auto GetPersistentPipelineStateId(FGraphicsMinimalPipelineStateInitializer Value) -> FGraphicsMinimalPipelineStateId
	{
		static std::mutex Mutex;
		static std::unordered_multimap<size_t, std::weak_ptr<const FGraphicsMinimalPipelineStateInitializer>> Entries;
		static size_t NextCleanup = 128;
		const auto Hash = GetMinimalPipelineStateHash(Value);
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
		auto Identity = MakePipelineStateId(std::move(Value));
		Entries.emplace(Hash, Identity);
		return Identity;
	}
	FMeshPassShaderBindings::FMeshPassShaderBindings(FStaticMeshCommandVariant Variant, FGraphicsMinimalPipelineStateInitializer State,
		const FMeshPassShaders& InShaders)
		: MaterialShaders(InShaders.MaterialShaders)
		, Key{GetPersistentPipelineStateId(std::move(State)), {InShaders.FactoryKey, InShaders.LayoutKey,
			InShaders.VertexFactoryPass, Variant}}
	{}
	static auto GetMaterialBindings(const FMaterialRenderProxy* Proxy, const FRHIResource* Uniform) -> std::array<uint64, 2>
	{
		return {reinterpret_cast<uint64>(Proxy),
			Uniform ? reinterpret_cast<uint64>(Uniform) : Proxy ? Proxy->GetUniformExpressionCache().Representation.GetRecordId() : 0};
	}
	auto FCachedMeshDrawCommandStorage::MakeKey(const FPreparedStaticMeshDraw& Draw, const FPreparedStaticMeshPrimitive& Primitive,
		const FMeshPassShaderBindings& Pipeline, const FRHIResource* MaterialUniform) -> FKey
	{
		const auto& Description = *Draw.Command;
		FKey Key;
		Key.Mesh = {Primitive.StaticMeshes, Draw.StaticMeshIndex};
		Key.Bindings = GetMaterialBindings(Description.MaterialRenderProxy.GetReference(), MaterialUniform);
		Key.Pipeline = Pipeline.GetDrawKey();
		return Key;
	}
	FCachedMeshDrawCommandStorage::~FCachedMeshDrawCommandStorage()
	{
		WaitForCacheMeshDrawCommandsTask();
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
	auto FCachedMeshDrawCommandStorage::FindOrAddStateBucket(FMeshDrawCommand&& Command, const FMeshDrawSelection& Selection) -> int32
	{
		const auto Hash = Command.GetDynamicInstancingHash();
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
		StateBuckets[Id] = std::make_unique<FStateBucket>(FStoredDraw{std::move(Command), Selection}, Hash, 1u);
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
		for (const int32 Index : Owner.StaticMeshCommandInfos)
		{
			if (Index == INDEX_NONE) continue;
			RemoveEntry(Index);
			FreeIndices.push_back(Index);
		}
		Owner.StaticMeshCommandInfos.clear();
		std::ranges::fill(Owner.StaticMeshRelevances, FStaticMeshBatchRelevance{});
	}
	auto FCachedMeshDrawCommandStorage::BeginPublication(FPrimitiveSceneInfo& Owner,
		std::vector<FStaticMeshBatchRelevance>&& Relevances) -> void
	{
		Attach(Owner);
		if (!Owner.StaticMeshCommandInfos.empty()) RemovePrimitive(Owner);
		size_t Count = 0;
		for (auto& Mesh : Relevances)
		{
			Mesh.CommandInfosBase = static_cast<uint32>(Count);
			Count += std::popcount(Mesh.CommandInfosMask);
			require(Count <= INT32_MAX);
		}
		Owner.StaticMeshRelevances = std::move(Relevances);
		Owner.StaticMeshCommandInfos.assign(Count, INDEX_NONE);
	}
	auto FCachedMeshDrawCommandStorage::Detach(FPrimitiveSceneInfo& Owner) -> void
	{ RemovePrimitive(Owner); Sources.erase(&Owner); Owner.DrawLists = nullptr; }
	auto FCachedMeshDrawCommandStorage::Reset() -> void
	{
		WaitForCacheMeshDrawCommandsTask();
		MeshPreparation.Reset();
		for (auto* Source : Sources) RemovePrimitive(*Source);
		require(StateBucketLookup.empty() && FreeStateBucketIds.size() == StateBuckets.size());
		Entries.clear(); FreeIndices.clear();
		StateBuckets.clear(); FreeStateBucketIds.clear();
	}
	auto FCachedMeshDrawCommandStorage::SelectStaticCommand(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList& List,
		uint32 MeshIndex, FStaticMeshCommandVariant Variant, const FVertexFactoryInputBinding* Input) const
		-> FSelectedCommand
	{
		const auto* Entry = FindStaticEntry(Owner, &List, MeshIndex, Variant);
		if (!Entry)
		{
			const bool Excluded = Owner.DrawLists == this && Owner.StaticMeshes.get() == &List
				&& MeshIndex < Owner.StaticMeshRelevances.size() && (!Input || List.Meshes[MeshIndex].Binding.get() == Input)
				&& Owner.StaticMeshRelevances[MeshIndex].Excludes(Variant.Pass);
			return {.bExcluded = Excluded};
		}
		if (Input && Entry->Input != Input) return {};
		return {Entry->Info, &GetDraw(*Entry).Command, &Entry->Bindings};
	}
	auto FCachedMeshDrawCommandStorage::FSelectedCommand::MatchesMaterial(const FMaterialRenderProxy* Proxy,
		const FRHIResource* Uniform) const -> bool
	{
		return Bindings && *Bindings == GetMaterialBindings(Proxy, Uniform);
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
		const int32 Offset = Owner.StaticMeshRelevances[MeshIndex].GetStaticMeshCommandInfoIndex(Variant);
		if (Offset == INDEX_NONE) return nullptr;
		const int32 Index = Owner.StaticMeshCommandInfos[Offset];
		if (Index < 0 || static_cast<size_t>(Index) >= Entries.size()) return nullptr;
		const auto& Entry = Entries[Index];
		if (!Entry || Entry->Info.CommandIndex != Index || Entry->Info.MeshPass != Variant.Pass)
			return nullptr;
		return Entry.get();
	}
	auto FCachedMeshDrawCommandStorage::Validate(const FEntry& Entry, const FVertexFactoryInputBinding* Binding,
		const std::array<uint64, 2>& ExpectedBindings, const FMeshDrawPipelineKey& ExpectedPipeline) const -> FCachedMeshDrawCommandInfo
	{
		const auto& Draw = GetDraw(Entry);
		if ((Binding && Entry.Input != Binding) || Entry.Bindings != ExpectedBindings
			|| Draw.Command.CachedPipelineId != ExpectedPipeline.PipelineId || Draw.Selection != ExpectedPipeline.Selection) return {};
		return Entry.Info;
	}
	auto FCachedMeshDrawCommandStorage::FindCachedCommand(const FKey& Key, const FPrimitiveSceneInfo& Owner,
		const FVertexFactoryInputBinding* Input) const -> FCachedMeshDrawCommandInfo
	{
		const auto* Entry = FindStaticEntry(Owner, Key.Mesh.List.get(), Key.Mesh.MeshIndex, Key.Pipeline.Selection.Variant);
		if (!Entry || !Key.Pipeline.PipelineId) return {};
		return Validate(*Entry, Input, Key.Bindings, Key.Pipeline);
	}
	auto FCachedMeshDrawCommandStorage::Publish(const FKey& Key, FMeshDrawCommand Command, FPrimitiveSceneInfo& Owner,
		const FVertexFactoryInputBinding* Input, FResolvedStaticMeshView::FMaterialUniform Material) -> FCachedMeshDrawCommandInfo
	{
		require(Command.bFinalized && Command.bCached && Command.CachedPipelineId
			&& Command.CachedPipelineId == Key.Pipeline.PipelineId);
		const auto& Mesh = Key.Mesh;
		if (!Mesh.List || Mesh.List != Owner.StaticMeshes || Mesh.MeshIndex >= Owner.StaticMeshRelevances.size()) return {};
		Attach(Owner);
		if (IsInRenderingThread() && !IsInitialized()) InitResource(FRHICommandListImmediate::Get());
		auto& Relevance = Owner.StaticMeshRelevances[Mesh.MeshIndex];
		const auto Variant = Key.Pipeline.Selection.Variant;
		auto Offset = Relevance.GetStaticMeshCommandInfoIndex(Variant);
		if (Offset == INDEX_NONE)
		{
			// Single-command insertions outside a full range publication.
			Relevance.CommandInfosMask |= Variant.Mask();
			Offset = Relevance.GetStaticMeshCommandInfoIndex(Variant);
			Owner.StaticMeshCommandInfos.insert(Owner.StaticMeshCommandInfos.begin() + Offset, INDEX_NONE);
			for (size_t Next = Mesh.MeshIndex + 1; Next < Owner.StaticMeshRelevances.size(); ++Next)
				++Owner.StaticMeshRelevances[Next].CommandInfosBase;
		}
		auto& Index = Owner.StaticMeshCommandInfos[Offset];
		if (Index == INDEX_NONE)
			Index = AllocateCacheSlot(Entries, FreeIndices);
		else
			RemoveEntry(Index);
		auto Entry = std::make_unique<FEntry>();
		Entry->Info.CommandIndex = Index;
		Entry->Info.MeshPass = Key.Pipeline.Selection.Variant.Pass;
		TraceMeshSelection(nullptr, Entry->Info.MeshPass, "static_publish");
		const auto Factory = FindMeshVertexFactory(Key.Pipeline.Selection.FactoryKey);
		const bool bShare = Factory && Factory->SupportsGPUScene()
			&& std::visit([](const auto& Args) { return Args.InstanceCount == 1; }, Command.DrawParameters)
			&& std::ranges::none_of(Command.CachedPipelineId->VertexDeclaration->GetElements(),
				[](const auto& Element) { return Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance; });
		if (bShare)
			Entry->Info.StateBucketId = FindOrAddStateBucket(std::move(Command), Key.Pipeline.Selection);
		else
			Entry->DirectDraw = std::make_unique<FStoredDraw>(std::move(Command), Key.Pipeline.Selection);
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
				Storage->WaitForCacheMeshDrawCommandsTask();
				Storage->MeshPreparation.Reset();
				Storage->bNeedsStaticMeshElementUpdate |= bUpdateStaticMeshElements;
			}
		});
	}
	auto FParallelMeshDrawCommandPass::AddCachedMeshDrawCommand(const FMeshDrawCommand& Command,
		std::optional<std::array<float, 3>> Bias, uint32 InstanceIdOffset, uint32 SourceDrawIndex) -> void
	{
		require(Command.bCached && Command.bFinalized && !SetupTask.IsValid() && !bFinalized);
		auto& List = VisibleMeshDrawCommands;
		List.push_back({.Command = &Command, .DepthBias = Bias.value_or(Command.DepthBias),
			.PrimitiveIdBufferOffset = InstanceIdOffset,
			.SourceDrawIndex = SourceDrawIndex == INDEX_NONE_U32 ? static_cast<uint32>(List.size()) : SourceDrawIndex});
	}
	auto FParallelMeshDrawCommandPass::GetVisibleForSource(uint32 SourceDrawIndex) const -> const FVisibleMeshDrawCommand*
	{
		WaitForSetupTask();
		if (RenderFrame != GRenderFrameCounterRenderThread || SourceDrawIndex >= SourceCommandIndices.size()) return nullptr;
		const auto Index = SourceCommandIndices[SourceDrawIndex];
		if (Index == INDEX_NONE_U32) return nullptr;
		return &VisibleMeshDrawCommands[Index];
	}
	auto FDynamicPassMeshDrawListContext::AddCommand(FMeshDrawCommand& Initializer) -> FMeshDrawCommand&
	{
		require(Pass.RenderFrame == GRenderFrameCounterRenderThread);
		auto& Command = Pass.MeshDrawCommandStorage.emplace_back(Initializer);
		Command.bFinalized = false;
		return Command;
	}
	auto FDynamicPassMeshDrawListContext::FinalizeCommand(const FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command) -> void
	{
		require(Pass.RenderFrame == GRenderFrameCounterRenderThread);
		require(!Command.bFinalized && !Command.bCached && Command.CachedPipelineId && Input.ShaderBindings.GetPass() == Pass.GetPass());
		Command.bFinalized = true;
		require(!Pass.bFinalized);
		Pass.VisibleMeshDrawCommands.push_back({.Command = &Command, .DepthBias = Command.DepthBias,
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

	auto FMeshDrawCommand::SubmitVisible(FRHICommandList& Commands,
		const std::array<float, 3>& Bias,
		FMeshDrawCommandStateCache* StateCache, const FMeshDrawCommandSceneArgs& SceneArgs) const -> bool
	{
		if (!bFinalized || !Commands.IsInsideRenderPass() || !CachedPipelineId
			|| !std::ranges::all_of(Bias, [](float Value) { return std::isfinite(Value); })) return false;
		FMeshDrawCommandStateCache Local;
		auto& Cache = StateCache ? *StateCache : Local;
		const auto& State = *CachedPipelineId;
		if (!State.IsBound() || !VertexBindings) return false;
		if (Cache.CommandList != &Commands || !Cache.RenderPass || &Cache.RenderPass->Info.RenderTargetLayout != Commands.GetActiveRenderTargetLayout())
		{
			Cache = {.DrawCalls = Cache.DrawCalls, .CommandList = &Commands, .RenderPass = Commands.GetActiveRenderPass()};
		}
		const bool bBind = !MatchesPipelineState(Cache.PipelineId, CachedPipelineId);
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
		if (Commands.UsesGraphicsStaticSlot(Slot))
		{
			if (!SceneArgs.InstanceIdUniform.operator->() || !Cache.SelectInstanceIdUniform(Commands, SceneArgs.InstanceIdUniform)) return false;
			const auto* View = SceneArgs.InstanceIdUniform->GPUSceneInstanceIds;
			const auto Count = SceneArgs.NumInstances ? SceneArgs.NumInstances
				: std::visit([](const auto& Draw) { return Draw.InstanceCount; }, DrawParameters);
			if (!View || SceneArgs.InstanceIdByteOffset % sizeof(uint32) || SceneArgs.InstanceIdByteOffset >= View->Size
				|| uint64(Count) * sizeof(uint32) > View->Size - SceneArgs.InstanceIdByteOffset) return false;
			Commands.SetUniformBufferDynamicOffset(ERHIUniformBufferStaticSlot::InstanceCulling, SceneArgs.InstanceIdByteOffset);
		}
		if (!VertexBindings.SetOnCommandList(Commands, Cache.Vertex)) return false;
		if (FragmentBindings && !FragmentBindings.SetOnCommandList(Commands, Cache.Fragment)) return false;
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

	static auto CanUseDefaultForShadow(EMeshPipelinePass Pass, const FMaterialStaticProperties& Identity,
		const FMaterialShaderMap& Map) -> bool
	{
		return Pass == EMeshPipelinePass::ShadowDepth && !Identity.bIsSky
			&& Identity.BlendMode == EMaterialBlendMode::Opaque
			&& Identity.ShadingModel != EMaterialShadingModel::SingleLayerWater
			&& !Map.MaterialModifiesMeshPosition();
	}

	auto FMeshPassProcessor::SelectPassMaterial(const FPassMaterial& Requested, const FPassMaterial* Fallback,
		const FMeshVertexFactoryImplementation& Factory, ERHIFeatureLevel FeatureLevel, bool bSupportsGBuffer) const -> const FPassMaterial*
	{
		if (!IsMeshRelevant(Requested.Properties, {}, bSupportsGBuffer)) return nullptr;
		const auto HasShaders = [&](const FPassMaterial& Material) {
			const auto& Program = Material.Map;
			if (!Program || !Material.Complete || Program->GetCompilationOutput().Domain != EMaterialDomain::Surface
				|| Program->GetCompilationOutput().FeatureLevel != FeatureLevel) return false;
			const auto Pass = GetVertexFactoryPass();
			const auto* Vertex = Factory.GetShaderType(Pass);
			const auto Fragment = GetFragmentShader(Material.Properties.BlendMode);
			return Vertex && Fragment.Type && Program->FindShaderIndex(*Fragment.Type, &Factory.GetType(), Fragment.PermutationId)
				&& Program->FindShaderIndex(*Vertex, &Factory.GetType(), Factory.GetShaderPermutationId(Pass));
		};
		if (Fallback && Requested.Map && CanUseDefaultForShadow(GetPass(), Requested.Properties, *Requested.Map)
			&& HasShaders(*Fallback)) return Fallback;
		if (HasShaders(Requested)) return &Requested;
		// Never turn a masked or displaced caster into a solid silhouette.
		if (!Fallback || (GetPass() == EMeshPipelinePass::ShadowDepth && Requested.Map)
			|| !IsMeshRelevant(Fallback->Properties, {}, bSupportsGBuffer) || !HasShaders(*Fallback)) return nullptr;
		return Fallback;
	}

	auto FMeshPassProcessor::SelectMaterial(const FMaterial& Requested, const FMaterialRenderProxy*& InOutProxy,
			const FMaterial* Fallback, const FMaterialRenderProxy* FallbackProxy,
		const FMeshVertexFactoryImplementation& Factory, ERHIFeatureLevel FeatureLevel, bool bSupportsGBuffer) const -> const FMaterial*
	{
		const auto Installed = [](const FMaterial& Material) {
			return FPassMaterial{Material.GetRenderingThreadProperties(), Material.GetRenderingThreadShaderMap(),
				Material.IsRenderingThreadShaderMapComplete()};
		};
		const auto Input = Installed(Requested);
		const auto Default = Fallback && FallbackProxy && FallbackProxy != InOutProxy ? std::optional{Installed(*Fallback)} : std::nullopt;
		const auto* Selected = SelectPassMaterial(Input, Default ? &*Default : nullptr, Factory, FeatureLevel, bSupportsGBuffer);
		if (!Selected) return nullptr;
		if (Selected == &Input) return &Requested;
		InOutProxy = FallbackProxy;
		return Fallback;
	}

	auto FMeshPassProcessor::ShouldDrawBatch(const FMaterialStaticProperties& Material, const FMeshVertexFactoryImplementation& Factory,
		const FPrimitiveRenderParticipation& Participation, bool bSupportsGBuffer) const -> bool
	{
		return SupportsVertexFactory(Factory) && IsMeshRelevant(Material, Participation,
			bSupportsGBuffer && Factory.GetShaderType(MaterialMeshPassGBuffer) != nullptr);
	}
	auto FMeshPassProcessor::SelectMeshPass(const FMeshPassProcessorBatch& Batch, FSelection& Out, std::string& Error) const -> bool
	{
		const auto MeshPass = GetVertexFactoryPass();
		const auto* Vertex = Batch.Factory.GetShaderType(MeshPass);
		if (!Vertex || Vertex->GetFrequency() != EShaderFrequency::Vertex)
		{
			Error = "Missing vertex shader for the selected mesh pass.";
			return false;
		}
		const auto Fragment = GetFragmentShader(Batch.Material.BlendMode);
		if (!Fragment.Type || Fragment.Type->GetFrequency() != EShaderFrequency::Fragment)
		{
			Error = "Unsupported mesh pass fragment shader.";
			return false;
		}
		FMaterialShaderTypes Types;
		Types.AddShaderType(Vertex, Batch.Factory.GetShaderPermutationId(MeshPass));
		Types.AddShaderType(Fragment.Type, Fragment.PermutationId);
		Out = {MeshPass, Types, DescribeMeshDraw(Batch.PipelineState, Batch.Topology,
			Batch.Material.BlendMode, Batch.bReversedZ)};
		return true;
	}
	auto FMeshPassProcessor::MatchesBatch(const FMeshPassProcessorBatch& Batch, const FMeshDrawDescription& Draw,
		const FVertexFactoryInputBinding& Input) const -> bool
	{
		const auto& Key = Draw.PipelineKey;
		return Draw.Material && Draw.Material->GetRenderingThreadProperties() == Batch.Material
			&& Key.FactoryKey == Batch.Factory.GetType().GetStableKey() && Key.LayoutKey == Batch.Factory.GetLayoutKey()
			&& Input.GetFactoryKey() == Key.FactoryKey && Input.GetLayoutKey() == Key.LayoutKey
			&& Key.Topology == Batch.Topology && Key.Rasterizer == Batch.PipelineState.Rasterizer
			&& Key.Depth == Batch.PipelineState.Depth && Key.ColorBlend == Batch.PipelineState.ColorBlend;
	}
	auto FDynamicMeshCommandBuildRequest::TryAppend(const FPreparedStaticMeshDraw& Draw) -> bool
	{
		const auto& First = Elements.front();
		// Requests borrow consecutive entries of a sorted bucket until admission.
		if (Elements.data() + Elements.size() != &Draw || First.Command->Pass != Draw.Command->Pass
			|| First.PrimitiveIndex != Draw.PrimitiveIndex || First.SortKey.BatchId != Draw.SortKey.BatchId
			|| First.StaticMeshIndex != Draw.StaticMeshIndex || First.BatchElementIndex / 64 != Draw.BatchElementIndex / 64
			|| (BatchElementMask & Draw.GetBatchElementBit()) || First.MaterialUniformIndex != Draw.MaterialUniformIndex
			|| First.Command->Material != Draw.Command->Material || First.Command->MaterialRenderProxy != Draw.Command->MaterialRenderProxy
			|| First.Command->bSupportsGBuffer != Draw.Command->bSupportsGBuffer || First.Command->PipelineKey != Draw.Command->PipelineKey)
			return false;
		Elements = {&First, Elements.size() + 1};
		BatchElementMask |= Draw.GetBatchElementBit();
		return true;
	}

	auto FMeshPassProcessor::BuildMeshDrawCommands(const FMeshPassProcessorBatch& Batch, const FMeshDrawCommandBuildInput& Input,
		std::span<const FPreparedStaticMeshDraw> Elements, uint64 BatchElementMask) const -> FShaderCompletion
	{
		if (!BatchElementMask || !ShouldDrawBatch(Batch)) return {};
		if (!DrawListContext) return FShaderCompletion::Failure("Mesh command build requires a local draw-list context.");
		FSelection Selection;
		std::string Error;
		if (!SelectMeshPass(Batch, Selection, Error)) return FShaderCompletion::Failure(std::move(Error));
		const bool bCached = !DrawListContext->GetDynamicPass();
		const auto MeshPass = Selection.MeshPass;
		const auto& Description = Selection.Description;
		const auto& Draw = Input.Draw;
		const auto& Primitive = Input.Primitive;
		const auto& Pipeline = Input.ShaderBindings;
		if (!Draw.Command || !Primitive.CollectedBinding || !Pipeline)
		{ return FShaderCompletion::Failure("Mesh bindings require an admitted draw and prepared pipeline."); }
		const auto& Key = Draw.Command->PipelineKey;
		if (!MatchesBatch(Batch, *Draw.Command, *Primitive.CollectedBinding)
			|| Pipeline.GetPass() != GetPass()
			|| !Pipeline.GetState().Matches(Description)
			|| !Draw.Command->Material->GetRenderingThreadShaderMap() || !Draw.Command->Material->GetRenderingThreadShaderMap()->OwnsShaders(Pipeline.MaterialShaders)
			|| Pipeline.GetDrawKey().Selection.VertexFactoryPass != MeshPass || !Pipeline.MaterialShaders.MatchesShaderTypes(Selection.Types)
			|| Pipeline.GetDrawKey().Selection.FactoryKey != Key.FactoryKey || Pipeline.GetDrawKey().Selection.LayoutKey != Key.LayoutKey
			|| (bCached && (!Primitive.StaticMeshes || Input.HitProxy.Buffer)))
		{ return FShaderCompletion::Failure("Mesh command binding context does not match the selected pass and admitted batch."); }
		const auto* Vertex = Pipeline.MaterialShaders.GetMeshShader(EShaderFrequency::Vertex);
		const auto* Fragment = Pipeline.MaterialShaders.GetMeshShader(EShaderFrequency::Fragment);
		if (!Vertex || !Fragment || (!Batch.Factory.SupportsGPUScene() && !Primitive.PrimitiveUniform.Buffer))
		{ return FShaderCompletion::Failure("Mesh command binding requires prepared native resources."); }
		if (Elements.empty()) Elements = {&Draw, 1};
		if (bCached && Elements.size() != 1)
			return FShaderCompletion::Failure("A persistent command slot requires one element.");
		FMeshDrawCommand Shared;
		Shared.CachedPipelineId = Pipeline.GetPipelineId();
#if MESH_DRAW_COMMAND_DEBUG_DATA
		Shared.DebugData = {.VertexFactoryType = &Batch.Factory.GetType(), .PSOCollectorIndex = PSOCollectorIndex};
#endif
		Shared.bCached = bCached;
		const auto Raster = GetPass() == EMeshPipelinePass::ShadowDepth
			? MakeShadowRasterizerState(Batch.PipelineState.Rasterizer) : Pipeline.GetState().RasterizerState->GetInitializer();
		Shared.DepthBias = {Raster.DepthBiasConstantFactor, Raster.DepthBiasSlopeFactor, Raster.DepthBiasClamp};
		FMeshDrawShaderBindings VertexBindings;
		VertexBindings.Shader = Pipeline.GetState().VertexShader;
		Shared.VertexBindings = PrepareMeshVertexMaterial(Vertex->GetMaterialBindingLayout(), std::move(VertexBindings),
			Input.Material.Uniform, Input.Material.CollectionUniforms);
		if (!Shared.VertexBindings) return FShaderCompletion::Failure("Mesh stable vertex binding collection failed.");
		const auto& FragmentLayout = Fragment->GetMaterialBindingLayout();
		if (!FragmentLayout.GetEntries().empty() && !PrepareCompiledSurfaceMaterial(Pipeline.GetState().FragmentShader,
			FragmentLayout, Input.Material.Uniform,
			{}, Input.HitProxy, {}, Primitive.PrimitiveUniform, Input.Material.CollectionUniforms, Shared.FragmentBindings, ESurfaceBindingMode::MeshDrawCommand))
			return FShaderCompletion::Failure("Mesh stable fragment binding collection failed.");

		for (const auto& Element : Elements)
		{
			if (!(BatchElementMask & Element.GetBatchElementBit())) continue;
			if (Element.BatchElementIndex / 64 != Draw.BatchElementIndex / 64)
				return FShaderCompletion::Failure("Mesh elements must belong to one mask window.");
			auto& Command = DrawListContext->AddCommand(Shared);
			if (!Command.SetDrawParameters(Primitive, Element))
				return FShaderCompletion::Failure("Mesh command geometry finalization failed.");
			if (!bCached && GetPass() == EMeshPipelinePass::ShadowDepth && Element.RasterBias) Command.DepthBias = *Element.RasterBias;
			if (!Vertex->GetElementShaderBindings(Primitive.PrimitiveUniform, *Primitive.CollectedBinding, Command.VertexBindings.Parameters))
				return FShaderCompletion::Failure("Mesh vertex factory element binding failed.");
			if (!Fragment->GetElementShaderBindings(Primitive.PrimitiveUniform, *Primitive.CollectedBinding, Command.FragmentBindings.Parameters))
				return FShaderCompletion::Failure("Mesh fragment factory element binding failed.");
			if (!Command.FragmentBindings.Parameters.empty()) Command.FragmentBindings.Shader = Pipeline.GetState().FragmentShader;
			DrawListContext->FinalizeCommand({Primitive, Element, Pipeline, Input.Material, Input.HitProxy, Input.InstanceIdOffset}, Command);
		}
		return {};
	}

	auto FMeshPassProcessor::PrepareShaders(const FMeshPassProcessorBatch& Batch,
		const std::shared_ptr<const FMaterialShaderMap>& Program, FMeshPassShaders& Out) const -> FShaderOperationResult
	{
		FSelection Selection;
		std::string Error;
		Out = {};
		if (!SelectMeshPass(Batch, Selection, Error)) return std::unexpected(std::move(Error));
		const auto& Factory = Batch.Factory;
		FMeshPassShaders Candidate;
		if (!Program) return std::unexpected("Mesh pass requires a material shader map.");
		const auto& Properties = Program->GetCompilationOutput().StaticProperties;
		if (Properties.BlendMode != Batch.Material.BlendMode || Properties.ShadingModel != Batch.Material.ShadingModel)
			return std::unexpected("Mesh pass properties do not match the selected material.");
		auto Result = Program->TryGetShaders(Selection.Types, &Factory.GetType(), Candidate.MaterialShaders);
		if (!Result) return Result;

		Candidate.VertexFactoryPass = Selection.MeshPass;
		Candidate.FactoryKey = Factory.GetType().GetStableKey();
		Candidate.LayoutKey = Factory.GetLayoutKey();
		Out = std::move(Candidate);
		return {};
	}

	auto FMeshPassProcessor::BuildPSOInitializer(const FMeshPassProcessorBatch& Batch, const FMeshPassShaders& Shaders,
		FRHIVertexDeclaration* Declaration, FGraphicsPipelineStateInitializer& Out) const -> FShaderCompletion
	{
		FSelection Selection;
		FBoundShaders Bound;
		auto Layout = ResolvePipelineShaders(Batch, Shaders, Declaration, Selection, Bound);
		if (!Layout) return FShaderCompletion::Failure(std::move(Layout.error()));
		Out = Selection.Description.MakeInitializer(Bound.VertexShader, Bound.FragmentShader,
			Declaration, **Layout);
		return {};
	}
	auto FMeshPassProcessor::ResolvePipelineShaders(const FMeshPassProcessorBatch& Batch, const FMeshPassShaders& Shaders,
		FRHIVertexDeclaration* Declaration, FSelection& Selection, FBoundShaders& Bound) const
		-> std::expected<std::shared_ptr<const FPipelineLayoutDesc>, std::string>
	{
		std::string Error;
		if (!SelectMeshPass(Batch, Selection, Error)) return std::unexpected(std::move(Error));
		const auto& Factory = Batch.Factory;
		const auto MeshPass = Selection.MeshPass;
		if (!Declaration || !Shaders.MaterialShaders
			|| Shaders.FactoryKey != Factory.GetType().GetStableKey() || Shaders.LayoutKey != Factory.GetLayoutKey()
			|| Shaders.VertexFactoryPass != MeshPass || !Shaders.MaterialShaders.MatchesShaderTypes(Selection.Types))
			return std::unexpected("Mesh pipeline preparation does not match the selected pass shaders.");
		auto* Vertex = Shaders.MaterialShaders.GetShader(EShaderFrequency::Vertex);
		auto* Fragment = Shaders.MaterialShaders.GetShader(EShaderFrequency::Fragment);
		auto Layout = Fragment->GetBindingLayout().GetGraphicsPipelineLayout(Vertex->GetBindingLayout());
		if (!Layout) return Layout;
		Bound.VertexShader = Vertex->GetOrCreateRHIShader(false);
		Bound.FragmentShader = Fragment->GetOrCreateRHIShader(false);
		if (!Bound.VertexShader || !Bound.FragmentShader)
			return std::unexpected("Mesh pipeline could not create the selected RHI shaders.");
		return Layout;
	}
	auto FMeshPassProcessor::ResolvePipeline(const FMeshPassProcessorBatch& Batch,
		const std::shared_ptr<const FMaterialShaderMap>& Program, FRHIVertexDeclaration* Declaration) const -> FMeshPassShaderBindings
	{
		// The caller retains the published map and vertex input through pass setup.
		FMeshPassShaders Shaders;
		if (!Declaration || !PrepareShaders(Batch, Program, Shaders)) return {};
		FMeshPassShaderBindings Pipeline;
		if (!PreparePipeline(Batch, Shaders, Declaration, Pipeline)) return {};
		return Pipeline;
	}
	auto FMeshPassProcessor::PreparePipeline(const FMeshPassProcessorBatch& Batch,
		const FMeshPassShaders& Shaders, FRHIVertexDeclaration* Declaration, FMeshPassShaderBindings& Out) const -> FShaderCompletion
	{
		FSelection Selection;
		FBoundShaders Bound;
		auto Layout = ResolvePipelineShaders(Batch, Shaders, Declaration, Selection, Bound);
		if (!Layout) return FShaderCompletion::Failure(std::move(Layout.error()));
		auto State = Selection.Description.MakeMinimalInitializer(Bound.VertexShader, Bound.FragmentShader, Declaration, std::move(*Layout));
		FGraphicsMinimalPipelineStateId Id;
		if (auto* Pass = DrawListContext ? DrawListContext->GetDynamicPass() : nullptr)
			Id = GetPipelineStateId(std::move(State), Pass->MinimalPipelineStatePassSet);
		else if (DrawListContext)
			// Cache workers defer persistent identity to ordered publication.
			Id = std::make_shared<const FGraphicsMinimalPipelineStateInitializer>(std::move(State));
		else
			Id = GetPersistentPipelineStateId(std::move(State));
		Out = FMeshPassShaderBindings(Shaders, {std::move(Id), {Shaders.FactoryKey, Shaders.LayoutKey,
			Shaders.VertexFactoryPass, {GetPass(), Batch.PipelineState.Depth.CompareOp == ERHIDepthCompareOp::GreaterOrEqual,
				Batch.PipelineState.bGBufferModelData}}});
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

	FMeshPassProcessor::FMeshPassProcessor(int32 InPSOCollectorIndex) : IPSOCollector(InPSOCollectorIndex) {}
	FMeshPassProcessor::~FMeshPassProcessor() = default;
	auto FMeshPassProcessor::IsMeshRelevant(const FMaterialStaticProperties& Material,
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
	auto FMeshPassProcessor::CollectPSOInitializers(const FMaterialPSOPrecacheParams& Input,
		FPSOPrecacheDataArray& Out) -> FPSOCollectorResult
	{
		CheckGameThread();
		const auto& Config = Input.PreparationConfig;
		if (!Input.Material || Input.Material->Configuration.FeatureLevel != Input.FeatureLevel || Config.FeatureLevel != Input.FeatureLevel)
			return std::unexpected("Mesh PSO collection requires a matching resource.");
		const auto& Params = Input.PrecachePSOParams;
		const auto& VertexFactoryData = Input.VertexFactoryData;
		const auto* Type = VertexFactoryData.VertexFactoryType;
		const auto Factory = Type ? FindMeshVertexFactory(Type->GetStableKey()) : nullptr;
		if (!Factory || &Factory->GetType() != Type || !IsEnabled(Config)
			|| !ShouldDrawBatch(Input.Material->GetEffectiveProperties(), *Factory, Params.Participation, true)) return {};
		// Cooked maps omit picking shaders even when the renderer enables picking.
		const auto& Map = Input.Material->GetGameThreadShaderMap();
		if (GetPass() == EMeshPipelinePass::HitProxy && Map && !Map->GetCompilationOutput().bIncludeEditorPasses) return {};
		const auto Variants = GetPSOPrecacheVariants(Config, Params);
		if (Variants.empty()) return {};

		const auto& Material = *Input.Material;
		const auto* Asset = DMaterial::GetDefaultMaterial();
		const auto* Default = Asset ? Asset->GetMaterialResource(Input.FeatureLevel, Material.Configuration.Quality) : nullptr;
		const auto Accepted = [](const FMaterial& Resource) {
			const auto& Map = Resource.GetGameThreadShaderMap();
			return FPassMaterial{Resource.GetEffectiveProperties(), Map, Map != nullptr};
		};
		const auto Requested = Accepted(Material);
		const auto Fallback = Default && Default != &Material && Default->Configuration == Material.Configuration
			? std::optional{Accepted(*Default)} : std::nullopt;
		const auto* Selected = SelectPassMaterial(Requested, Fallback ? &*Fallback : nullptr, *Factory, Input.FeatureLevel, true);
		if (!Selected) return std::unexpected("No compatible material shaders for the requested mesh pass.");
		const auto& Properties = Selected->Properties;
		const auto& Raster = GetPass() == EMeshPipelinePass::ShadowDepth ? Requested.Properties : Properties;
		if (Selected != &Requested && !ShouldDrawBatch(Properties, *Factory, Params.Participation, true)) return {};
		if (!GDynamicRHI || !IsTaskSchedulerRunning())
			return std::unexpected("Mesh PSO collection requires RHI and the task scheduler.");
		const FMeshPassProcessorBatch Base{Properties, *Factory, {}, Params.Topology, Params.Participation};
		FMeshPassShaders Shaders;
		if (auto Result = PrepareShaders(Base, Selected->Map, Shaders); !Result) return std::unexpected(Result.error());
		const auto Elements = VertexFactoryData.GetVertexElements();
		if (!Elements) return std::unexpected("Invalid precache vertex elements.");
		FVertexDeclarationRHIRef Declaration = GDynamicRHI->RHICreateVertexDeclaration(*Elements);
		if (!Declaration) return std::unexpected("Precache vertex declaration creation failed.");
		for (const auto& Variant : Variants)
		{
			auto PipelineState = MakeMeshPipelineState(Raster, Variant.Raster);
			PipelineState.bGBufferModelData = GetPass() == EMeshPipelinePass::GBuffer
											  && (Variant.bGBufferModelData || Properties.ShadingModel == EMaterialShadingModel::ClearCoat);
			if (GetPass() == EMeshPipelinePass::GBuffer && Properties.ShadingModel == EMaterialShadingModel::ClearCoat && !Variant.bGBufferModelData) continue;
			const FMeshPassProcessorBatch Batch{Properties, *Factory, PipelineState, Params.Topology, Params.Participation, true, Variant.Raster.bReversedZ};
			FGraphicsPipelineStateInitializer Initializer;
			if (auto Result = BuildPSOInitializer(Batch, Shaders, Declaration, Initializer); !Result)
				return std::unexpected(std::move(Result.Error));
			const bool bRequired = Variant.bRequired && (GetPass() != EMeshPipelinePass::GBuffer || Properties.ShadingModel == EMaterialShadingModel::ClearCoat || !Variant.bGBufferModelData);
			Out.emplace_back(std::move(Initializer), bRequired);
			Out.back().PSOCollectorIndex = PSOCollectorIndex;
			Out.back().VertexFactoryType = VertexFactoryData.VertexFactoryType;
		}
		return {};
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
	auto FResolvedStaticMeshView::CanPublishGBufferFeedback(FRDGBuilder& Graph) const -> bool
	{
		Graph.WaitForDispatchPasses();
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
	auto FPrimitiveSceneInfo::RemoveCachedMeshDrawCommands() -> void
	{
		if (Scene) Scene->WaitForCacheMeshDrawCommandsTask();
		++StaticMeshCommandRevision;
		if (DrawLists) DrawLists->RemovePrimitive(*this);
	}

}
