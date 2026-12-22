#include "Viewport/TransformGizmoStateTarget.h"
#include "Viewport/TransformGizmoCallbacks.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	void DTransformGizmoStateTarget::Initialize(DTransformProxy* InProxy, FTransformGizmoTransactionProvider InTransactionProvider, std::string_view InAction)
	{
		Proxy.Reset(InProxy);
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

	bool DTransformGizmoStateTarget::BeginUpdate(const std::function<void()>& StartTracking)
	{
		if (!Proxy || Proxy->EditStateOwner.IsValid() || Proxy->RecordingChange || !CanContinue()) return false;
		const auto Description = Proxy->DescribeChange(Action);
		if (!TransactionProvider.BeginUndoTransaction(Description) || !CanContinue()) return false;

		if (StartTracking)
			return InvokeTransformGizmoCallback("tracking start", StartTracking) && CanContinue();
		return BeginProxyEdit();
	}

	bool DTransformGizmoStateTarget::BeginProxyEdit()
	{
		if (!CanContinue()) return false;
		if (OwnsEditState()) return true;
		if (Proxy->EditStateOwner.IsValid() || Proxy->RecordingChange) return false;

		bPivotEdit = Proxy->bSetPivotMode;
		Proxy->EditStateOwner = this;
		return InvokeTransformGizmoCallback("edit begin", [&] {
			if (TransactionProvider.IsRecording() && (bPivotEdit || !Proxy->RecordsComponentState()))
			{
				ChangeSource.emplace(Proxy.Get(), TransactionProvider.GetHistoryId(), Proxy->DescribeChange(Action));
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

	bool DTransformGizmoStateTarget::ApplyProxyDelta(const LevelEditor::FViewportTransformDelta& Delta)
	{
		if (!BeginProxyEdit()) return false;
		const auto Frame = Delta.ApplyTo(Proxy->GetTransform());
		if (!CanContinue()) return false;
		bProxyWritePending = true;
		Proxy->SetTransform(Frame);
		if (!CanContinue()) return false;
		if (ChangeSource)
		{
			// Insert the command before the next input callback can append another edit.
			auto Change = ChangeSource->TakeInteractiveChange();
			ChangeSource.reset();
			bProxySequenceOpen = true;
			if (!TransactionProvider.EmitObjectChange(Proxy.Get(), std::move(Change))) return false;
		}
		bProxyWritePending = false;
		return true;
	}

	bool DTransformGizmoStateTarget::FinishProxyEdit()
	{
		if (!CanContinue()) return false;
		if (!OwnsEditState()) return true;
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
		return true;
	}

	bool DTransformGizmoStateTarget::RebindProxy(DTransformProxy* Replacement)
	{
		if (!FinishProxyEdit()) return false;
		if (OwnsEditState())
		{
			ChangeSource.reset();
			PreviousProxyEdits.push_back(Proxy);
		}
		Proxy.Reset(Replacement);
		return true;
	}

	bool DTransformGizmoStateTarget::EndUpdate()
	{
		if (!OwnsEditState() && !Interaction) return false;
		if (!FinishProxyEdit() || !TransactionProvider.EndUndoTransaction()) return false;
		if (Interaction) InvokeTransformGizmoCallback("tracking end", [&] { Interaction->TrackingStopped(*Viewport, LevelEditor::EVisualizerTrackingEnd::Committed); });
		ReleaseGesture();
		return true;
	}

	void DTransformGizmoStateTarget::CancelUpdate()
	{
		bCancelPending = true;
		bool bReplay = Interaction != nullptr;
		if (!Interaction && OwnsEditState() && TransactionProvider.IsRecording())
		{
			InvokeTransformGizmoCallback("cancellation validation", [&] {
				bReplay = Proxy->HasValidTargets() && TransactionProvider.IsRecording();
			});
		}
		if (TransactionProvider.CancelUndoTransaction(bReplay && !bReplayed)) bReplayed = true;
		if (TransactionProvider.IsRecording() || ((Interaction || OwnsEditState()) && GUndo)) return;
		const auto Restore = [&](DTransformProxy& EditProxy, bool bPivot, bool bWritePending) {
			// A replayed interactive command already restored its place in the gesture.
			if (Interaction && bReplayed && !bWritePending && EditProxy.HasValidTargets()) return true;
			if (!bPivot) return EditProxy.Restore(bReplayed);
			const TGuardValue PivotMode(EditProxy.bSetPivotMode, true);
			EditProxy.SetTransform(EditProxy.InitialFrame);
			return true;
		};
		bool bRestored = true;
		if (!InvokeTransformGizmoCallback("restore", [&] {
			if (OwnsEditState()) bRestored = Restore(*Proxy, bPivotEdit, bProxyWritePending);
			for (const auto& Previous : PreviousProxyEdits | std::views::reverse)
			{
				if (!bRestored || GUndo) break;
				bRestored = Restore(*Previous, Previous->bSetPivotMode, false);
			}
		}) || !bRestored || GUndo) return;
		if (Interaction && !InvokeTransformGizmoCallback("tracking cancellation", [&] {
			Interaction->TrackingStopped(*Viewport, bReplayed ? LevelEditor::EVisualizerTrackingEnd::CanceledWithReplay
				: LevelEditor::EVisualizerTrackingEnd::CanceledWithoutReplay);
		})) return;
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
		for (const auto& Previous : PreviousProxyEdits)
		{
			Previous->EditStateOwner.Reset();
			Previous->ClearEditState();
		}
		PreviousProxyEdits.clear();
		Interaction.reset();
		Viewport = nullptr;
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
		bProxySequenceOpen = false;
		bProxyWritePending = false;
		bCancelPending = false;
	}
}
