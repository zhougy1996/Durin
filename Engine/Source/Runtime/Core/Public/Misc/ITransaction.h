#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Misc/Transaction.h"

namespace Durin
{
	class DObject;
	class FProperty;

	// The operation describes the impending edit. Replay performs its inverse.
	enum class ETransactionArrayOperation : int8 { Remove = -1, Replace = 0, Insert = 1 };
	struct FTransactionArrayCapture
	{
		DObject* Object = nullptr;
		const FProperty* Member = nullptr;
		size_t Index = 0;
		size_t Count = 0;
		ETransactionArrayOperation Operation = ETransactionArrayOperation::Replace;
		// Reflected struct ancestors from the owner to the array's container.
		std::span<const FProperty* const> StructPath;
		uint32 MemberIndex = 0;
		// Optional owner policy for detecting foreign changes to element identity.
		uint64 (*ReadTopologyRevision)(const DObject&, uint64 HistoryId) noexcept = nullptr;
		// An ordered range replacement invalidates element identities like a splice.
		bool bChangesOrder = false;
		// Optional sibling field committed with the range before replay notifications.
		const FProperty* Companion = nullptr;
	};

	// Runtime object capture boundary. Editor owns the current recording's lifetime.
	class ITransaction
	{
	public:
		virtual ~ITransaction() = default;
		virtual auto SaveObject(DObject* Object) -> void = 0;
		virtual auto SaveArray(const FTransactionArrayCapture& Capture) -> FTransactionCaptureResult = 0;
		virtual auto SnapshotObject(DObject* Object, std::span<const FProperty* const> Properties = {}) -> void = 0;
		virtual auto ContainsObject(const DObject* Object, bool bWholeObjectOnly = false) const -> bool = 0;
		virtual auto GetContext() const -> FTransactionContext = 0;
		virtual auto SetPrimaryObject(DObject* Object) -> void = 0;
		virtual auto BeginOperation() -> FTransactionCaptureResult = 0;
		virtual auto EndOperation() -> FTransactionCaptureResult = 0;
		virtual auto Apply() -> void = 0;
		virtual auto Finalize() -> void = 0;
		// Store an already-applied command. Its explicit target suppresses later Modify() snapshots.
		// Call Modify() before the first write to keep a whole-object baseline alongside the command.
		virtual auto StoreUndo(DObject* Target, std::unique_ptr<FChange> Change) -> FTransactionCaptureResult = 0;
		// Unsupported inspection must be reported, never interpreted as no PIE references.
		virtual auto ContainsPieObjects() const -> std::expected<bool, std::string> = 0;
	};
}
