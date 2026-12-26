#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Shader/MaterialShader.h"
#include "Shader/Shader.h"

namespace Durin::RendererPrivate
{
	auto FGraphicsMinimalPipelineStateInitializer::SetupBoundShaderState(FRHIVertexDeclaration* Declaration,
		const FMeshMaterialShader* Vertex, const FMeshMaterialShader* Fragment) -> bool
	{
		if (!Declaration || !Vertex || !Fragment) return false;
		check(Vertex->GetShaderMap() == Fragment->GetShaderMap());
		auto Layout = Fragment->GetBindingLayout().GetGraphicsPipelineLayout(Vertex->GetBindingLayout());
		if (!Layout)
		{
			DURIN_ERROR("Mesh pipeline layout merge failed: {}", Layout.error());
			return false;
		}
		ShaderResource = Vertex->GetShaderMap()->GetResourceRef();
		VertexIndex = Vertex->GetResourceIndex();
		FragmentIndex = Fragment->GetResourceIndex();
		VertexDeclaration = Declaration;
		PipelineLayout = std::move(*Layout);
		return true;
	}

	auto FGraphicsMinimalPipelineStateInitializer::AsGraphicsPipelineStateInitializer() const
		-> std::optional<FGraphicsPipelineStateInitializer>
	{
		if (!ShaderResource || !PipelineLayout || !VertexDeclaration) return {};
		auto* Vertex = ShaderResource->GetShader(VertexIndex, false);
		auto* Fragment = ShaderResource->GetShader(FragmentIndex, false);
		if (!Vertex || !Fragment) return {};
		return FGraphicsPipelineStateInitializer{.BoundShaders = {Vertex, Fragment}, .VertexDeclaration = VertexDeclaration,
			.PipelineLayout = *PipelineLayout, .RasterizerState = RenderState.RasterizerState,
			.DepthStencilState = RenderState.DepthStencilState, .BlendState = RenderState.BlendState, .PrimitiveTopology = PrimitiveTopology};
	}

	auto FGraphicsMinimalPipelineStateInitializer::Matches(const FGraphicsMinimalPipelineStateInitializer& Other) const -> bool
	{
		return ShaderResource == Other.ShaderResource && VertexIndex == Other.VertexIndex && FragmentIndex == Other.FragmentIndex
			&& PrimitiveTopology == Other.PrimitiveTopology && RenderState == Other.RenderState
			&& (PipelineLayout == Other.PipelineLayout
				|| (PipelineLayout && Other.PipelineLayout && *PipelineLayout == *Other.PipelineLayout))
			&& (VertexDeclaration == Other.VertexDeclaration || (VertexDeclaration && Other.VertexDeclaration
				&& VertexDeclaration->GetElements() == Other.VertexDeclaration->GetElements()));
	}

	static auto GetMinimalPipelineStateHash(const FGraphicsMinimalPipelineStateInitializer& State) -> size_t
	{
		return std::hash<std::shared_ptr<const FShaderMapResource>>{}(State.ShaderResource)
			^ (size_t(State.VertexIndex) << 1) ^ (size_t(State.FragmentIndex) << 9)
			^ static_cast<size_t>(State.PrimitiveTopology);
	}

#if DURIN_BUILD_DEBUG
	static auto NewDebugSalt() -> uint32
	{
		static std::atomic<uint32> Next{1};
		return Next.fetch_add(1, std::memory_order_relaxed);
	}
#endif

	FGraphicsMinimalPipelineStateId::FGraphicsMinimalPipelineStateId(int32 Index, const FGraphicsMinimalPipelineStateSet* Local)
		: PackedId(ValidBit | (Local ? LocalBit : 0) | uint32(Index))
#if DURIN_BUILD_DEBUG
		, DebugSalt(Local ? Local->DebugSalt : NewDebugSalt())
#endif
	{}

	// Lookup insertion can allocate after construction. Never leave an unindexed slot.
	static void PublishSlot(auto& States, auto& Lookup, size_t Hash, int32 Index)
	{
		try
		{
			Lookup.emplace(Hash, Index);
		}
		catch (...)
		{
			States.Erase(Index);
			throw;
		}
	}

	auto FGraphicsMinimalPipelineStateSet::FindOrAdd(const FGraphicsMinimalPipelineStateInitializer& Value) & -> FGraphicsMinimalPipelineStateId
	{
		const auto Hash = GetMinimalPipelineStateHash(Value);
		const auto [First, End] = Lookup.equal_range(Hash);
		for (auto It = First; It != End; ++It)
			if (States.Find(It->second)->Matches(Value)) return {It->second, this};
		if (States.size() >= FGraphicsMinimalPipelineStateId::MaxSlots) throw std::length_error("Local mesh pipeline table full");
#if DURIN_BUILD_DEBUG
		if (States.size() == 0) DebugSalt = NewDebugSalt();
#endif
		const auto Index = States.Emplace(Value);
		PublishSlot(States, Lookup, Hash, Index);
		return {Index, this};
	}

	class FPersistentPipelineTable
	{
		struct FEntry
		{
			explicit FEntry(const FGraphicsMinimalPipelineStateInitializer& Value) : State(Value) {}
			FGraphicsMinimalPipelineStateInitializer State;
			FGraphicsMinimalPipelineStateId Id;
			std::atomic<uint32> References{1};
		};

		std::shared_mutex Mutex;
		TPagedSparseArray<FEntry> Entries;
		std::unordered_multimap<size_t, int32> Lookup;

		auto Find(FGraphicsMinimalPipelineStateId Id) -> FEntry*
		{
			auto* Entry = Entries.Find(Id.GetIndex());
#if DURIN_BUILD_DEBUG
			if (Entry && Entry->Id.DebugSalt != Id.DebugSalt) return nullptr;
#endif
			return Entry;
		}

		auto FindAndRetain(size_t Hash, const FGraphicsMinimalPipelineStateInitializer& Value)
			-> FGraphicsMinimalPipelineStateRef
		{
			const auto [First, End] = Lookup.equal_range(Hash);
			for (auto It = First; It != End; ++It)
			{
				auto& Entry = *Entries.Find(It->second);
				if (!Entry.State.Matches(Value)) continue;
				// A shared lock excludes removal while other readers retain the same slot.
				auto Count = Entry.References.load(std::memory_order_relaxed);
				do
				{
					if (Count == UINT32_MAX) throw std::overflow_error("Mesh pipeline reference overflow");
				}
				while (!Entry.References.compare_exchange_weak(Count, Count + 1, std::memory_order_relaxed));
				return FGraphicsMinimalPipelineStateRef(Entry.Id);
			}
			return {};
		}

	public:
		static auto Get() -> FPersistentPipelineTable&
		{
			static FPersistentPipelineTable Table;
			return Table;
		}

		void Shutdown()
		{
			std::unique_lock Lock(Mutex);
			requiref(Entries.size() == 0 && Lookup.empty(), "Mesh pipeline references survived renderer shutdown.");
			Entries.Reset();
			Lookup.rehash(0);
		}

		auto Acquire(const FGraphicsMinimalPipelineStateInitializer& Value) -> FGraphicsMinimalPipelineStateRef
		{
			const auto Hash = GetMinimalPipelineStateHash(Value);
			{
				std::shared_lock Read(Mutex);
				if (auto Hit = FindAndRetain(Hash, Value)) return Hit;
			}
			std::unique_lock Write(Mutex);
			if (auto Hit = FindAndRetain(Hash, Value)) return Hit;
			if (Entries.size() >= FGraphicsMinimalPipelineStateId::MaxSlots) throw std::length_error("Persistent mesh pipeline table full");
			const int32 Index = Entries.Emplace(Value);
			auto& Entry = *Entries.Find(Index);
			Entry.Id = {Index, nullptr};
			PublishSlot(Entries, Lookup, Hash, Index);
			return FGraphicsMinimalPipelineStateRef(Entry.Id);
		}

		auto Resolve(FGraphicsMinimalPipelineStateId Id) -> const FGraphicsMinimalPipelineStateInitializer*
		{
			// Protect the page directory during lookup. The live source pins the slot afterwards.
			std::shared_lock Lock(Mutex);
			const auto* Entry = Find(Id);
			return Entry ? &Entry->State : nullptr;
		}

		void Release(FGraphicsMinimalPipelineStateId Id)
		{
			require(Id && !Id.IsLocal());
			std::unique_lock Lock(Mutex);
			auto* Entry = Find(Id);
			require(Entry && Entry->References.load(std::memory_order_relaxed));
			if (Entry->References.fetch_sub(1, std::memory_order_relaxed) != 1) return;
			const auto [First, End] = Lookup.equal_range(GetMinimalPipelineStateHash(Entry->State));
			const auto It = std::find_if(First, End, [Id](const auto& Pair) { return Pair.second == Id.GetIndex(); });
			require(It != End);
			Lookup.erase(It);
			Entries.Erase(Id.GetIndex());
		}
	};

	auto FGraphicsMinimalPipelineStateId::Resolve(const FGraphicsMinimalPipelineStateSet* Local) const
		-> const FGraphicsMinimalPipelineStateInitializer*
	{
		if (!*this) return nullptr;
		if (!IsLocal()) return FPersistentPipelineTable::Get().Resolve(*this);
		if (!Local) return nullptr;
#if DURIN_BUILD_DEBUG
		if (DebugSalt != Local->DebugSalt) return nullptr;
#endif
		return Local->States.Find(GetIndex());
	}

	FGraphicsMinimalPipelineStateRef::~FGraphicsMinimalPipelineStateRef()
	{
		if (Id) ReleasePersistentPipelineState(Id);
	}

	auto AcquirePersistentPipelineState(const FGraphicsMinimalPipelineStateInitializer& Value) -> FGraphicsMinimalPipelineStateRef
	{
		return FPersistentPipelineTable::Get().Acquire(Value);
	}

	void ReleasePersistentPipelineState(FGraphicsMinimalPipelineStateId Id)
	{
		FPersistentPipelineTable::Get().Release(Id);
	}

	void ShutdownPersistentPipelineTable()
	{
		FPersistentPipelineTable::Get().Shutdown();
	}
}
