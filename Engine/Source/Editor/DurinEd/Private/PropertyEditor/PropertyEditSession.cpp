#include "PropertyEditor/PropertyEditSession.h"

#include "Editor/EditorEngine.h"
#include "Misc/AssertionMacros.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyEditor/PropertyValueDraft.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		// An unrelated setter must not join an open property drag between updates.
		thread_local const FScopedTransaction* ActiveDrag = nullptr;

		auto Report(std::string* OutError, std::string Message) -> bool
		{
			if (OutError) *OutError = std::move(Message);
			return false;
		}

		auto CaptureLeafValue(const FPropertyEditTarget& Target, FPropertyValueSnapshot& Snapshot) -> std::expected<void, std::string>
		{
			FResolvedPropertyValue Leaf;
			if (auto Path = ResolveReflectedPropertyValue(Target, Leaf); !Path)
				return std::unexpected(FormatPropertyEditPathError(Path.error()));
			if (auto Captured = CapturePropertyValue(Leaf.Property, Leaf.Container, Leaf.ArrayIndex, Snapshot); !Captured)
				return std::unexpected(ToString(Captured.error()));
			return {};
		}
	}

	// Resolve against the live root so restoring a nested value preserves sibling edits.
	auto FPropertyEditSession::RestorePreview(IPropertyHandle& Handle, const FPropertyValueSnapshot& Original)
		-> std::expected<bool, std::string>
	{
		const auto Target = Handle.ResolveTarget();
		if (!Target.Object) return std::unexpected("The property edit target is unavailable.");
		const TWeakObjectPtr<DObject> Owner(Target.Object);
		FPropertyValueDraft Draft(Target);
		FResolvedPropertyValue Leaf;
		if (auto Path = Draft.Resolve(Target, Leaf.Property, Leaf.Container, Leaf.ArrayIndex); !Path)
			return std::unexpected(FormatPropertyValueDraftError(Path.error()));
		if (auto Restored = RestorePropertyValue(Leaf.Property, Leaf.Container, Leaf.ArrayIndex, Original); !Restored)
			return std::unexpected(ToString(Restored.error()));
		auto Result = Handle.SetValueFromDraft(Draft, EPropertyValueSetFlags::NotTransactable);
		if (!Result) return std::unexpected(Handle.GetLastError());
		if (!Owner.IsValid()) return std::unexpected("The property edit target is unavailable.");
		FPropertyValueSnapshot Restored;
		if (auto Capture = CaptureLeafValue(Handle.ResolveTarget(), Restored); !Capture) return std::unexpected(Capture.error());
		if (Restored != Original) return std::unexpected("The property preview could not restore the original value.");
		return *Result;
	}

	FPropertyEditSession::~FPropertyEditSession() { Finish(false); }

	auto FPropertyEditSession::CurrentWriter() -> FPropertyEditSession*&
	{
		thread_local FPropertyEditSession* Writer = nullptr;
		return Writer;
	}

	auto FPropertyEditSession::CanBegin() -> bool
	{
		return !ActiveDrag || !ActiveDrag->IsRecording() || GetTransactionCallback().has_value();
	}

	auto FPropertyEditSession::CanPublish() -> bool
	{
		const auto* Writer = CurrentWriter();
		return Writer ? Writer->IsCurrent() : CanBegin();
	}

	auto FPropertyEditSession::IsCurrent() const -> bool
	{
		if (!Binding) return !GUndo;
		const auto* History = Binding->GetTransactor();
		if (!History || !GEditor || GEditor->GetTransactor() != History) return false;
		if (Callback && Callback != GetTransactionCallback()) return false;
		if (Owned) return Owned->IsRecording();
		return Binding->HasOperation() ? Binding->IsRecording() : !GUndo;
	}

	auto FPropertyEditSession::CloseRecording(bool bDiscard) -> bool
	{
		const bool bLive = IsCurrent();
		if (Owned)
		{
			if (ActiveDrag == &*Owned) ActiveDrag = nullptr;
			if (bLive && bDiscard) Owned->Cancel();
			Owned.reset();
		}
		Binding.reset();
		Callback.reset();
		return bLive;
	}

	auto FPropertyEditSession::Begin(std::shared_ptr<IPropertyHandle> Handle, bool bShouldTransact,
		bool bPreview, std::string* OutError) -> bool
	{
		if (IsActive() || bFinishing || !Handle) return Report(OutError, "The property edit session is unavailable or already active.");
		const auto Target = Handle->ResolveTarget();
		if (!Target.Object && Target.MemberProperty) return Report(OutError, "The reflected-property edit target is no longer live.");
		if (const auto Valid = Target.Validate(); !Valid) return Report(OutError, FormatPropertyEditPathError(Valid.error()));
		if (Target.GetEditState() != EPropertyEditState::Editable) return Report(OutError, "The property is not editable.");
		TStrongObjectPtr<DObject> TargetOwner(Target.Object);
		if (!TargetOwner) return Report(OutError, "The reflected-property edit target is no longer live.");
		if (GEditor && GEditor->IsShutdownRequested()) return Report(OutError, "The editor is shutting down.");
		const bool bStartHistory = bShouldTransact && !Target.SnapshotProperty->HasAnyPropertyFlags(EPropertyFlags::NonTransactional);
		const auto Resolved = ResolveEditorTransactor(bStartHistory);
		if (!Resolved) return Report(OutError, Resolved.error());
		if (auto* History = *Resolved)
		{
			if (!GEditor || History != GEditor->GetTransactor() || !CanBegin())
				return Report(OutError, "The edit cannot join the active transaction.");
			Binding.emplace(*History);
			Callback = GetTransactionCallback();
		}
		Owner = std::move(TargetOwner);
		ActiveHandle = std::move(Handle);
		if (bPreview) PreviewBaseline.emplace();
		return true;
	}

	auto FPropertyEditSession::BeginInput(std::string* OutError) -> bool
	{
		if (!ActiveHandle) return Report(OutError, "No property edit is active.");
		if (!IsCurrent())
		{
			Commit();
			return Report(OutError, "The property transaction is no longer active.");
		}
		const bool bStart = Binding && !Owned && !Binding->HasOperation();
		const bool bCapture = PreviewBaseline && !PreviewBaseline->IsValid();
		if (bStart || bCapture)
		{
			const auto Target = ActiveHandle->ResolveTarget();
			if (!Target.Object || !Target.MemberProperty || !Target.Validate())
				return Report(OutError, "The property edit target is unavailable.");
			if (bStart)
			{
				Owned.emplace("PropertyEditor", std::format("Edit {}", Target.MemberProperty->NamePrivate), Target.Object);
				if (!Owned->IsRecording())
				{
					Owned.reset();
					return Report(OutError, "The editor transactor rejected the edit scope.");
				}
				ActiveDrag = &*Owned;
			}
			if (bCapture)
			{
				if (auto Result = CaptureLeafValue(ActiveHandle->ResolveTarget(), *PreviewBaseline); !Result)
					return Report(OutError, Result.error());
			}
		}
		return true;
	}

	auto FPropertyEditSession::EndInput(std::string* OutError) -> bool
	{
		if (InputDepth || !PendingFinish) return true;
		return Accepted(Finish(*std::exchange(PendingFinish, {}), OutError));
	}

	auto FPropertyEditSession::UpdateDraft(FPropertyValueDraft& Draft, bool* OutChanged, std::string* OutError) -> bool
	{
		return Apply([&](IPropertyHandle& Handle) {
			const auto Result = Handle.SetValueFromDraft(Draft, InteractiveFlags);
			if (OutChanged) *OutChanged = Result.value_or(false);
			return Result.has_value();
		}, OutError);
	}

	auto FPropertyEditSession::Finish(bool bRestorePreview, std::string* OutError, bool* OutChanged) -> EFinishResult
	{
		if (InputDepth)
		{
			PendingFinish = bRestorePreview;
			return EFinishResult::Deferred;
		}
		if (!ActiveHandle) return EFinishResult::Closed;
		const TGuardValue Guard(bFinishing, true);
		requiref(!Binding || !IsCurrent() || !GUndo || Binding->GetTransactor()->CanTransact(),
			"cannot finish a property gesture during a protected transaction operation");
		auto Handle = std::move(ActiveHandle);
		auto TargetOwner = std::move(Owner);
		auto Baseline = std::exchange(PreviewBaseline, {});
		if (!IsCurrent())
		{
			CloseRecording(false);
			Report(OutError, "The property transaction is no longer active.");
			return EFinishResult::Failed;
		}
		auto Status = EFinishResult::Closed;
		const bool bRestore = bRestorePreview && Baseline && Baseline->IsValid();
		if (bRestore)
		{
			const TGuardValue WriteScope(CurrentWriter(), this);
			const auto Result = IsValid(TargetOwner.Get()) ? RestorePreview(*Handle, *Baseline)
				: std::expected<bool, std::string>(std::unexpected("The property edit target is unavailable."));
			if (OutChanged) *OutChanged |= Result.value_or(false);
			if (!Result)
			{
				Report(OutError, Result.error());
				Status = EFinishResult::Failed;
			}
		}
		else if (const auto Target = Handle->ResolveTarget(); !IsValid(TargetOwner.Get()) || !Target.Object)
		{
			Report(OutError, "The property edit target is unavailable.");
			Status = EFinishResult::Failed;
		}
		else if (Target.GetEditState() != EPropertyEditState::Editable)
		{
			Report(OutError, "The property is no longer editable.");
			Status = EFinishResult::NoLongerEditable;
		}
		else Handle->FinishInteractiveChange();
		const bool bDiscard = bRestore && Status == EFinishResult::Closed;
		if (!CloseRecording(bDiscard))
		{
			Report(OutError, "The property transaction is no longer active.");
			return EFinishResult::Failed;
		}
		return Status;
	}

}
