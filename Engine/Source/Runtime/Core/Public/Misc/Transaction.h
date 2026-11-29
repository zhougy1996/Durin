#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class DObject;
	class FReferenceCollector;

	using FTransactionId = uint64;

	// Owns presentation values; PrimaryObject is borrowed from the transaction owner.
	// IDs are zero outside their corresponding transaction/operation lifetime.
	struct FTransactionContext
	{
		std::string Name;
		std::string Description;
		DObject* PrimaryObject = nullptr;
		FTransactionId TransactionId = 0;
		uint64 OperationId = 0;
		uint64 HistoryId = 0;
	};

	using FTransactionCaptureResult = std::expected<void, std::string>;

	// Owns a custom Undo/Redo record independently of any editor module.
	class FChange
	{
	public:
		enum class EChangeStyle
		{
			InPlaceSwap,
			CommandPattern,
		};

		virtual ~FChange() = default;
		virtual auto GetChangeType() -> EChangeStyle = 0;
		virtual auto Execute(DObject* Target) -> std::unique_ptr<FChange> = 0;
		virtual auto Apply(DObject* Target) -> void = 0;
		virtual auto Revert(DObject* Target) -> void = 0;
		// A missing target is passed as nullptr so the command can report expiry.
		virtual auto HasExpired(const DObject* Target) const noexcept -> bool { return false; }
		virtual auto ToString() const -> std::string = 0;
		virtual auto AddReferencedObjects(FReferenceCollector&) -> void {}
		virtual auto GetAllocatedSize() const -> size_t { return 0; }
		virtual auto GetOwningModule() const -> std::string_view { return {}; }
	};

	// Execute applies the stored operation and returns its inverse for the same target.
	class FSwapChange : public FChange
	{
	public:
		auto GetChangeType() -> EChangeStyle final { return EChangeStyle::InPlaceSwap; }
		auto Apply(DObject*) -> void final { throw std::logic_error("Swap changes replay through Execute."); }
		auto Revert(DObject*) -> void final { throw std::logic_error("Swap changes replay through Execute."); }
	};

	// A command keeps both directions in the same record through Apply and Revert.
	class FCommandChange : public FChange
	{
	public:
		auto GetChangeType() -> EChangeStyle final { return EChangeStyle::CommandPattern; }
		auto Execute(DObject*) -> std::unique_ptr<FChange> final
		{
			throw std::logic_error("Command changes replay through Apply or Revert.");
		}
	};

	// Allocates a process-wide operation identity; zero reports exhausted identity space.
	CORE_API auto AllocateTransactionOperationId() -> uint64;
}
