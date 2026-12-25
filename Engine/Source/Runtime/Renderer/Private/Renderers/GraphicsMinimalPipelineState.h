#pragma once

#include "CoreMinimal.h"
#include "Containers/PagedSparseArray.h"
#include "Misc/Build.h"
#include "RendererAPI.h"
#include "RHIResources.h"

namespace Durin::RendererPrivate
{
	// Shared draw inputs. Attachments and sample count come from the consuming pass.
	struct FMinimalPipelineResources
	{
		FShaderRHIRef VertexShader, FragmentShader;
		FVertexDeclarationRHIRef VertexDeclaration;
		std::shared_ptr<const FPipelineLayoutDesc> PipelineLayout;
		FGraphicsPipelineStateInitializer::EPrimitiveTopology PrimitiveTopology{};
		bool bEnableAlphaToCoverage = false;

		auto IsBound() const -> bool { return VertexShader && FragmentShader && VertexDeclaration && PipelineLayout; }
		auto MatchesResources(const FMinimalPipelineResources& Other) const -> bool;
	};

	// A lookup or deferred publication owns its inputs without acquiring RHI fixed states.
	struct FGraphicsMinimalPipelineStateInitializer : FMinimalPipelineResources
	{
		FRasterizerStateInitializerRHI Rasterizer;
		FDepthStencilStateInitializerRHI Depth;
		FBlendStateInitializerRHI ColorBlends{};
		auto FixedState() const { return std::tie(Rasterizer, Depth, ColorBlends); }
	};

	struct FGraphicsMinimalPipelineState : FMinimalPipelineResources
	{
		FRasterizerStateRHIRef RasterizerState;
		FDepthStencilStateRHIRef DepthStencilState;
		FBlendStateRHIRef BlendState;

		explicit FGraphicsMinimalPipelineState(const FGraphicsMinimalPipelineStateInitializer& Value);
		auto FixedState() const
		{
			return std::tie(RasterizerState->GetInitializer(), DepthStencilState->GetInitializer(), BlendState->GetInitializer());
		}
		auto Matches(const auto& Other) const -> bool
		{
			return MatchesResources(Other) && FixedState() == Other.FixedState();
		}
		RENDERER_API auto AsGraphicsPipelineStateInitializer() const -> FGraphicsPipelineStateInitializer;
	};

	class FGraphicsMinimalPipelineStateSet;
	class FPersistentPipelineTable;

	// Compare local IDs only within one destination pass. Persistent IDs require a live source.
	class FGraphicsMinimalPipelineStateId
	{
	public:
		FGraphicsMinimalPipelineStateId() = default;
		auto operator==(const FGraphicsMinimalPipelineStateId& Other) const -> bool { return PackedId == Other.PackedId; }
		explicit operator bool() const { return (PackedId & ValidBit) != 0; }
		auto IsLocal() const -> bool { return (PackedId & LocalBit) != 0; }
		auto GetIndex() const -> int32 { return static_cast<int32>(PackedId & (MaxSlots - 1)); }
		auto GetHash() const -> size_t { return PackedId; }

		// The caller keeps the source, explicit reference or pass alive through use.
		[[nodiscard]] RENDERER_API auto Resolve(const FGraphicsMinimalPipelineStateSet* Local = nullptr) const
			-> const FGraphicsMinimalPipelineState*;

	private:
		friend class FGraphicsMinimalPipelineStateSet;
		friend class FPersistentPipelineTable;
		static constexpr uint32 MaxSlots = 1u << 30;
		static constexpr uint32 LocalBit = 1u << 30;
		static constexpr uint32 ValidBit = 1u << 31;
		FGraphicsMinimalPipelineStateId(int32 Index, const FGraphicsMinimalPipelineStateSet* Local);
		uint32 PackedId = 0;
#if DURIN_BUILD_DEBUG
		uint32 DebugSalt = 0;
#endif
	};
	static_assert(sizeof(FGraphicsMinimalPipelineStateId) == (DURIN_BUILD_DEBUG ? 8 : 4));

	// One setup writer, immutable during recording. No local erasure or slot reuse.
	class FGraphicsMinimalPipelineStateSet
	{
	public:
		[[nodiscard]] auto FindOrAdd(const FGraphicsMinimalPipelineStateInitializer& Value) & -> FGraphicsMinimalPipelineStateId;

	private:
		friend class FGraphicsMinimalPipelineStateId;
#if DURIN_BUILD_DEBUG
		uint32 DebugSalt = 0;
#endif
		TPagedSparseArray<FGraphicsMinimalPipelineState> States;
		std::unordered_multimap<size_t, int32> Lookup;
	};

	// One counted reference for a pending publication, merge hint or detached draw.
	// A committed source assumes its reference and releases it via its destination.
	class FGraphicsMinimalPipelineStateRef
	{
	public:
		FGraphicsMinimalPipelineStateRef() = default;
		RENDERER_API FGraphicsMinimalPipelineStateRef(const FGraphicsMinimalPipelineStateRef& Other);
		FGraphicsMinimalPipelineStateRef(FGraphicsMinimalPipelineStateRef&& Other) noexcept : Id(Other.Detach()) {}
		auto operator=(FGraphicsMinimalPipelineStateRef Other) noexcept -> FGraphicsMinimalPipelineStateRef&
		{
			std::swap(Id, Other.Id);
			return *this;
		}
		RENDERER_API ~FGraphicsMinimalPipelineStateRef();
		explicit operator bool() const { return bool(Id); }
		auto operator==(const FGraphicsMinimalPipelineStateRef&) const -> bool = default;
		auto operator->() const -> const FGraphicsMinimalPipelineState* { return Id.Resolve(); }
		auto GetId() const -> FGraphicsMinimalPipelineStateId { return Id; }
		[[nodiscard]] auto Detach() -> FGraphicsMinimalPipelineStateId { return std::exchange(Id, {}); }

	private:
		friend class FPersistentPipelineTable;
		explicit FGraphicsMinimalPipelineStateRef(FGraphicsMinimalPipelineStateId InId) : Id(InId) {}
		FGraphicsMinimalPipelineStateId Id;
	};

	void ReleasePersistentPipelineState(FGraphicsMinimalPipelineStateId Id);
	void ShutdownPersistentPipelineTable();
	[[nodiscard]] RENDERER_API auto AcquirePersistentPipelineState(const FGraphicsMinimalPipelineStateInitializer& State)
		-> FGraphicsMinimalPipelineStateRef;
}
