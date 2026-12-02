#include "Viewport/TransformGizmoStateTarget.h"
#include "Viewport/TransformGizmoCallbacks.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	void DTransformGizmoStateTarget::Initialize(DTransformProxy* InProxy, FTransformGizmoTransactionProvider InTransactionProvider, std::string_view InAction)
	{
		Proxy = InProxy;
		TransactionProvider = std::move(InTransactionProvider);
		Action = InAction;
	}

	bool DTransformGizmoStateTarget::CanContinueWith(const DTransactor* Transactions) const
	{
		return TransactionProvider.Matches(Transactions) && CanContinue();
	}

	bool DTransformGizmoStateTarget::CanContinue() const
	{
		return !bCancelPending && TransactionProvider.CanContinue();
	}

	bool DTransformGizmoStateTarget::OwnsEditState() const
	{
		return Proxy && Proxy->EditStateOwner.Get() == this;
	}

	bool DTransformGizmoStateTarget::BeginUpdate()
	{
		if (!Proxy || Proxy->EditStateOwner.IsValid() || Proxy->RecordingChange || !CanContinue()) return false;
		const auto Description = Proxy->DescribeChange(Action);
		if (!TransactionProvider.BeginUndoTransaction(Description) || !CanContinue()) return false;

		bPivotEdit = Proxy->bSetPivotMode;
		Proxy->EditStateOwner = this;
		return InvokeTransformGizmoCallback("edit begin", [&] {
			if (TransactionProvider.IsRecording() && (bPivotEdit || !Proxy->RecordsComponentState()))
			{
				ChangeSource.emplace(Proxy.Get(), TransactionProvider.GetHistoryId(), Description);
				ChangeSource->BeginChange();
			}
			else
			{
				bProxySequenceOpen = true;
				if (bPivotEdit) Proxy->BeginPivotEditSequence();
				else Proxy->BeginTransformEditSequence();
			}
		}) && CanContinue();
	}

	bool DTransformGizmoStateTarget::EndUpdate()
	{
		if (!OwnsEditState() || !CanContinue()) return false;
		std::unique_ptr<FChange> FinalChange;
		if (!InvokeTransformGizmoCallback("edit end", [&] {
			if (ChangeSource) FinalChange = ChangeSource->EndChange();
			else EndProxySequence();
		}) || !CanContinue()) return false;
		if (FinalChange)
		{
			if (!TransactionProvider.EmitObjectChange(ChangeSource->GetChangeTarget(), std::move(FinalChange)) || !CanContinue())
				return false;
		}
		if (!TransactionProvider.EndUndoTransaction()) return false;
		ReleaseGesture();
		return true;
	}

	void DTransformGizmoStateTarget::CancelUpdate()
	{
		bCancelPending = true;
		bool bReplay = false;
		if (OwnsEditState() && TransactionProvider.IsRecording())
		{
			InvokeTransformGizmoCallback("cancellation validation", [&] {
				bReplay = Proxy->HasValidTargets() && TransactionProvider.IsRecording();
			});
		}
		if (TransactionProvider.CancelUndoTransaction(bReplay)) bReplayed = true;
		if (TransactionProvider.IsRecording() || (OwnsEditState() && GUndo)) return;
		if (OwnsEditState())
		{
			bool bRestored = true;
			InvokeTransformGizmoCallback("restore", [&] {
				if (bPivotEdit)
				{
					const TGuardValue PivotMode(Proxy->bSetPivotMode, true);
					Proxy->SetTransform(Proxy->InitialFrame);
				}
				else bRestored = Proxy->Restore(bReplayed);
			});
			if (!bRestored || GUndo) return;
		}
		InvokeTransformGizmoCallback("edit cancellation", [&] {
			if (ChangeSource) ChangeSource->CancelChange();
			else EndProxySequence();
		});
		ReleaseGesture();
	}

	void DTransformGizmoStateTarget::EndProxySequence()
	{
		if (!std::exchange(bProxySequenceOpen, false)) return;
		if (bPivotEdit) Proxy->EndPivotEditSequence();
		else Proxy->EndTransformEditSequence();
	}

	void DTransformGizmoStateTarget::ReleaseGesture()
	{
		ChangeSource.reset();
		bReplayed = false;
		if (OwnsEditState())
		{
			Proxy->EditStateOwner.Reset();
			Proxy->ClearEditState();
		}
		Proxy.Reset();
		TransactionProvider = {};
		bPivotEdit = false;
		bCancelPending = false;
	}
}
