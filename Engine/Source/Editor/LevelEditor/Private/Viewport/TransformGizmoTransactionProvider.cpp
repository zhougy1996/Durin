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
		auto* Owner = Transactor.Get();
		if (!Owner || !IsRecording()) return false;
		bool bStored = false;
		return InvokeTransformGizmoCallback("change submission", [&] {
			bStored = Owner->StoreUndo(Target, std::move(Change));
		}) && bStored;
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
			auto* Buffer = bReplay && IsRecording() ? Cast<DTransBuffer>(Transactor.Get()) : nullptr;
			if (Buffer) bReplayed = Buffer->CancelAndRestore();
			else Recording->Cancel();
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
