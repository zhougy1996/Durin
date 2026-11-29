#include "Viewport/TransformGizmoTransactionProvider.h"
#include "Viewport/TransformGizmoCallbacks.h"

namespace Durin
{
	bool FTransformGizmoTransactionProvider::BeginUndoTransaction(std::string_view Description)
	{
		if (Recording || GUndo) return false;
		auto* Owner = Transactor.Get();
		if (!Owner) return true;
		return InvokeTransformGizmoCallback("transaction begin", [&] {
			Recording = std::make_unique<FScopedTransaction>(*Owner, "TransformGizmo", Description);
		}) && IsRecording();
	}

	bool FTransformGizmoTransactionProvider::EmitObjectChange(DObject* Target, std::unique_ptr<FChange> Change)
	{
		if (!IsRecording()) return false;
		return InvokeTransformGizmoCallback("change submission", [&] {
			GUndo->StoreUndo(Target, std::move(Change));
		});
	}

	bool FTransformGizmoTransactionProvider::EndUndoTransaction()
	{
		if (!CanContinue()) return false;
		Recording.reset();
		return true;
	}

	bool FTransformGizmoTransactionProvider::CancelUndoTransaction(bool bReplay)
	{
		if (!Recording) return false;
		bool bReplayed = false;
		InvokeTransformGizmoCallback("transaction cancellation", [&] {
			if (bReplay && IsRecording() && Transactor.Get()->CanTransact())
			{
				GUndo->Apply();
				bReplayed = true;
			}
			Recording->Cancel();
		});
		if (!IsRecording()) Recording.reset();
		return bReplayed;
	}

	bool FTransformGizmoTransactionProvider::CanContinue() const
	{
		return Recording ? IsRecording() : !GUndo;
	}

	bool FTransformGizmoTransactionProvider::IsRecording() const
	{
		return Recording && Recording->IsRecording();
	}

	uint64 FTransformGizmoTransactionProvider::GetHistoryId() const
	{
		const auto* Owner = Transactor.Get();
		return Owner ? Owner->GetHistoryId() : 0;
	}
}
