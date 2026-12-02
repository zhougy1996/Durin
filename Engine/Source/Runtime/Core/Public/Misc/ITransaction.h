#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Misc/Transaction.h"

namespace Durin
{
	class DObject;
	class FProperty;

	// Runtime object capture boundary. Editor owns the current recording's lifetime.
	class ITransaction
	{
	public:
		virtual ~ITransaction() = default;
		// Whether the recorder currently accepts whole-object captures.
		virtual auto CanSaveObject() const -> bool = 0;
		// Baseline and snapshot capture callbacks, including serializers, annotation factories
		// and snapshot observers, must not edit objects or re-enter transaction operations.
		virtual auto SaveObject(DObject* Object) -> void = 0;
		virtual auto SnapshotObject(DObject* Object, std::span<const FProperty* const> Properties = {}) -> void = 0;
		virtual auto ContainsObject(const DObject* Object) const -> bool = 0;
		virtual auto GetContext() const -> FTransactionContext = 0;
		virtual auto SetPrimaryObject(DObject* Object) -> void = 0;
		virtual auto BeginOperation() -> FTransactionCaptureResult = 0;
		virtual auto EndOperation() -> FTransactionCaptureResult = 0;
		// Applies the next undo or redo. Replay callbacks must not re-enter replay or change the operation.
		virtual auto Apply() -> void = 0;
		// Final capture and object notification callbacks must not re-enter transaction operations.
		virtual auto Finalize() -> void = 0;
		virtual auto IsTransient() const -> bool = 0;
		// Store an already-applied command. Its explicit target suppresses later Modify() snapshots.
		// Call Modify() before the first write to keep a whole-object baseline alongside the command.
		virtual auto StoreUndo(DObject* Target, std::unique_ptr<FChange> Change) -> void = 0;
		// Checks record targets and both captured object reference tables.
		virtual auto ContainsPieObjects() const -> bool = 0;
	};
}
