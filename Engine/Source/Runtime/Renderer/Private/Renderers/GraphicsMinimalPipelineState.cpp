#include "Renderers/GraphicsMinimalPipelineState.h"

namespace Durin::RendererPrivate
{
	FGraphicsMinimalPipelineState::FGraphicsMinimalPipelineState(const FGraphicsMinimalPipelineStateInitializer& Value)
		: FMinimalPipelineResources(Value)
		, RasterizerState(RHICreateRasterizerState(Value.Rasterizer))
		, DepthStencilState(RHICreateDepthStencilState(Value.Depth))
		, BlendState(RHICreateBlendState(Value.ColorBlends))
	{
		require(RasterizerState && DepthStencilState && BlendState);
	}

	auto FGraphicsMinimalPipelineState::AsGraphicsPipelineStateInitializer() const -> FGraphicsPipelineStateInitializer
	{
		check(PipelineLayout);
		return {.BoundShaders = {VertexShader, FragmentShader}, .VertexDeclaration = VertexDeclaration,
			.PipelineLayout = *PipelineLayout, .RasterizerState = RasterizerState,
			.MultisampleState = {.bEnableAlphaToCoverage = bEnableAlphaToCoverage},
			.DepthStencilState = DepthStencilState, .BlendState = BlendState, .PrimitiveTopology = PrimitiveTopology};
	}

	auto FMinimalPipelineResources::MatchesResources(const FMinimalPipelineResources& Other) const -> bool
	{
		return VertexShader == Other.VertexShader && FragmentShader == Other.FragmentShader
			&& PrimitiveTopology == Other.PrimitiveTopology && bEnableAlphaToCoverage == Other.bEnableAlphaToCoverage
			&& (PipelineLayout == Other.PipelineLayout
				|| (PipelineLayout && Other.PipelineLayout && *PipelineLayout == *Other.PipelineLayout))
			&& (VertexDeclaration == Other.VertexDeclaration || (VertexDeclaration && Other.VertexDeclaration
				&& VertexDeclaration->GetElements() == Other.VertexDeclaration->GetElements()));
	}

	static auto GetMinimalPipelineStateHash(const FMinimalPipelineResources& State) -> size_t
	{
		return std::hash<FRHIShader*>{}(State.VertexShader)
			^ (std::hash<FRHIShader*>{}(State.FragmentShader) << 1)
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
			FGraphicsMinimalPipelineState State;
			FGraphicsMinimalPipelineStateId Id;
			uint32 References = 1;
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

		static void Retain(FEntry& Entry)
		{
			if (Entry.References == UINT32_MAX) throw std::overflow_error("Mesh pipeline reference overflow");
			++Entry.References;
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
			std::unique_lock Lock(Mutex);
			const auto [First, End] = Lookup.equal_range(Hash);
			for (auto It = First; It != End; ++It)
			{
				auto& Entry = *Entries.Find(It->second);
				if (!Entry.State.Matches(Value)) continue;
				Retain(Entry);
				return FGraphicsMinimalPipelineStateRef(Entry.Id);
			}
			if (Entries.size() >= FGraphicsMinimalPipelineStateId::MaxSlots) throw std::length_error("Persistent mesh pipeline table full");
			const int32 Index = Entries.Emplace(Value);
			auto& Entry = *Entries.Find(Index);
			Entry.Id = {Index, nullptr};
			PublishSlot(Entries, Lookup, Hash, Index);
			return FGraphicsMinimalPipelineStateRef(Entry.Id);
		}

		auto Resolve(FGraphicsMinimalPipelineStateId Id) -> const FGraphicsMinimalPipelineState*
		{
			// Protect the page directory during lookup. The live source pins the slot afterwards.
			std::shared_lock Lock(Mutex);
			const auto* Entry = Find(Id);
			return Entry ? &Entry->State : nullptr;
		}

		void AddRef(FGraphicsMinimalPipelineStateId Id)
		{
			std::unique_lock Lock(Mutex);
			auto* Entry = Find(Id);
			require(Entry);
			Retain(*Entry);
		}

		void Release(FGraphicsMinimalPipelineStateId Id)
		{
			require(Id && !Id.IsLocal());
			std::unique_lock Lock(Mutex);
			auto* Entry = Find(Id);
			require(Entry && Entry->References);
			if (--Entry->References) return;
			const auto [First, End] = Lookup.equal_range(GetMinimalPipelineStateHash(Entry->State));
			const auto It = std::find_if(First, End, [Id](const auto& Pair) { return Pair.second == Id.GetIndex(); });
			require(It != End);
			Lookup.erase(It);
			Entries.Erase(Id.GetIndex());
		}
	};

	auto FGraphicsMinimalPipelineStateId::Resolve(const FGraphicsMinimalPipelineStateSet* Local) const
		-> const FGraphicsMinimalPipelineState*
	{
		if (!*this) return nullptr;
		if (!IsLocal()) return FPersistentPipelineTable::Get().Resolve(*this);
		if (!Local) return nullptr;
#if DURIN_BUILD_DEBUG
		if (DebugSalt != Local->DebugSalt) return nullptr;
#endif
		return Local->States.Find(GetIndex());
	}

	FGraphicsMinimalPipelineStateRef::FGraphicsMinimalPipelineStateRef(const FGraphicsMinimalPipelineStateRef& Other)
		: Id(Other.Id)
	{
		if (Id) FPersistentPipelineTable::Get().AddRef(Id);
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
