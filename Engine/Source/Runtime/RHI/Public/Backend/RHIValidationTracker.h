#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"
#include "RHITransition.h"

#if ENABLE_RHI_VALIDATION
namespace Durin::RHIValidation
{
	struct FDiagnostic
	{
		const char* Operation = nullptr; // Static command name.
		FName Pass;
	};

	// Resolve once during translation. Replay must never follow a renamed logical handle.
	struct FResourceIdentity
	{
		struct FBuffer
		{
			TRefCountPtr<const FRHIBuffer> Backing;
			uint64 Offset, Size;
		};
		struct FTexture
		{
			TRefCountPtr<const FRHITexture> Image;
			std::shared_ptr<FTextureState> State;
			FRHITextureSubresourceRange Range;
		};
		std::variant<FBuffer, FTexture> Resource;

		RHI_API FResourceIdentity(const FRHIBuffer* Buffer, uint64 Offset, uint64 Size);
		RHI_API FResourceIdentity(const FRHITexture* Texture, FRHITextureSubresourceRange Range);
		RHI_API explicit FResourceIdentity(const FRHIResourceRange& Range);
		RHI_API auto Validate(ERHIAccess Access, ERHIPipeline Pipeline, EAccessCheck Mode = EAccessCheck::Exact) const
			-> std::expected<void, std::string>;
		void Apply(ERHIAccess Access, ERHIPipeline Pipeline) const;
	};

	struct FAssert
	{
		FResourceIdentity Identity;
		ERHIAccess Access;
		ERHIPipeline Pipeline;
		EAccessCheck Mode = EAccessCheck::Exact;
		uint32 CopyRegion = UINT32_MAX;
		FDiagnostic Diagnostic{};
		RHI_API void Replay() const;
	};

	enum class ETransitionPhase : uint8 { Full, Begin, End };
	struct FTransition
	{
		struct FEntry
		{
			FResourceIdentity Identity;
			ERHIAccess Before, After;
			bool bDiscardContents;
		};
		std::vector<FEntry> Entries;
		ERHIPipeline Pipeline;
		ETransitionPhase Phase;
		RHI_API static auto Capture(std::span<const FRHITransitionInfo> Infos, ERHIPipeline Pipeline,
			ETransitionPhase Phase = ETransitionPhase::Full) -> FTransition;
		[[nodiscard]] RHI_API auto TryReplay() const -> std::expected<void, std::string>;
	};

	struct FSetTrackedAccess
	{
		FResourceIdentity Identity;
		FRHITrackedAccess Published;
	};
	struct FAliasingOverlap
	{
		std::optional<FResourceIdentity> Before;
		FResourceIdentity After;
	};

	// Logical ordering only. Native GPU completion is independent.
	struct FFence { bool bSignaled = false; };
	struct FSignal { std::shared_ptr<FFence> Fence; };
	struct FWait { std::shared_ptr<FFence> Fence; };

	using FOperation = std::variant<FAssert, FTransition, FSetTrackedAccess, FAliasingOverlap, FSignal, FWait>;

	class FOperationList
	{
	public:
		FOperationList() = default;
		FOperationList(FOperationList&&) noexcept = default;
		auto operator=(FOperationList&&) noexcept -> FOperationList& = default;

		bool empty() const { return Operations.empty(); }
		auto size() const { return Operations.size(); }
		// A blocked wait leaves the unconsumed suffix available for the next queue advance.
		RHI_API bool TryReplay();
		RHI_API void Replay();

	private:
		friend class FTracker;
		std::vector<FOperation> Operations;
	};

	class FTracker
	{
	public:
		void AddOp(FOperation Op) { Current.Operations.push_back(std::move(Op)); }
		RHI_API void Transition(std::span<const FRHITransitionInfo> Infos, ERHIPipeline Pipeline,
			ETransitionPhase Phase = ETransitionPhase::Full);
		void Append(FOperationList List)
		{
			Current.Operations.append_range(std::move(List.Operations) | std::views::as_rvalue);
		}
		auto Finalize() -> FOperationList { return std::exchange(Current, {}); }

	private:
		FOperationList Current;
	};
}
#endif
