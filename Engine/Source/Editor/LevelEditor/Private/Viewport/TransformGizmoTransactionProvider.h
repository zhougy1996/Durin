#pragma once

#include "DObject/WeakObjectPtr.h"
#include "LevelEditorAPI.h"
#include "Transactions/Transactor.h"

namespace Durin
{
	// Adapts the editor transactor to one gizmo gesture.
	class FTransformGizmoTransactionProvider
	{
	public:
		FTransformGizmoTransactionProvider() = default;
		explicit FTransformGizmoTransactionProvider(DTransactor* InTransactor) : Transactor(InTransactor) {}

		LEVELEDITOR_API bool BeginUndoTransaction(std::string_view Description);
		LEVELEDITOR_API bool EmitObjectChange(DObject* Target, std::unique_ptr<FChange> Change);
		LEVELEDITOR_API bool EndUndoTransaction();
		LEVELEDITOR_API bool CancelUndoTransaction(bool bReplay);

		bool Matches(const DTransactor* Transactions) const { return Transactor.Get() == Transactions; }
		LEVELEDITOR_API bool CanContinue() const;
		LEVELEDITOR_API bool IsRecording() const;
		LEVELEDITOR_API uint64 GetHistoryId() const;

	private:
		TWeakObjectPtr<DTransactor> Transactor;
		std::unique_ptr<FScopedTransaction> Recording;
	};
}
