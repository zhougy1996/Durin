#include "PropertyEditor/PropertyEditSession.h"

#include "Editor/EditorEngine.h"
#include "Misc/AssertionMacros.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyEditor/PropertyValueDraft.h"
#include "PropertyEditor/PropertyHandleImpl.h"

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
		auto Restore = [&](const FResolvedPropertyValue& Destination) -> std::expected<void, std::string> {
			if (auto Result = RestorePropertyValue(Destination.Property, Destination.Container, Destination.ArrayIndex, Original); !Result)
				return std::unexpected(ToString(Result.error()));
			return {};
		};
		auto Write = Draft.AssignLeaf(Target, Leaf, Restore);
		if (!Write) return std::unexpected(Write.error());
		auto Result = Handle.SetValueFromDraft(Draft, EPropertyValueSetFlags::NotTransactable);
		if (!Result) return std::unexpected(Handle.GetLastError());
		if (!Owner.IsValid()) return std::unexpected("The property edit target is unavailable.");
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

	auto FPropertyEditSession::CanEditNow(const IPropertyHandle& Handle) -> bool
	{
		// Sessions can edit snapshots for which there is no typed control.
		if (Handle.PerObject.empty()) return Handle.ResolveTarget().GetEditState() == EPropertyEditState::Editable;
		return std::ranges::all_of(Handle.PerObject, [](const auto& Item) { return CanEditNow(*Item); });
	}

	auto FPropertyEditSession::Begin(std::shared_ptr<IPropertyHandle> Handle, bool bShouldTransact,
		bool bPreview, std::string* OutError) -> bool
	{
		if (IsActive() || bFinishing || !Handle) return Report(OutError, "The property edit session is unavailable or already active.");
		const auto Target = Handle->ResolveTarget();
		if (!Target.Object && Target.MemberProperty) return Report(OutError, "The reflected-property edit target is no longer live.");
		if (const auto Valid = Target.Validate(); !Valid) return Report(OutError, FormatPropertyEditPathError(Valid.error()));
		if (!CanEditNow(*Handle)) return Report(OutError, "The property is not editable.");
		std::vector<TStrongObjectPtr<DObject>> Targets;
		if (Handle->PerObject.empty()) Targets.emplace_back(Target.Object);
		else for (const auto& H : Handle->PerObject) Targets.emplace_back(H->ResolveTarget().Object);
		for (const auto& Owner : Targets)
			if (!Owner) return Report(OutError, "The reflected-property edit target is no longer live.");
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
		Owners = std::move(Targets);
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
		const bool bCapture = PreviewBaseline && PreviewBaseline->empty();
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
				std::vector<FPropertyValueSnapshot> Values(Owners.size());
				for (size_t I = 0; I < Values.size(); ++I)
				{
					const auto& H = Owners.size() == 1 ? ActiveHandle : ActiveHandle->PerObject[I];
					if (auto Result = CaptureLeafValue(H->ResolveTarget(), Values[I]); !Result)
						return Report(OutError, Result.error());
				}
				*PreviewBaseline = std::move(Values);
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
		auto Targets = std::exchange(Owners, {});
		auto Baseline = std::exchange(PreviewBaseline, {});
		if (!IsCurrent())
		{
			CloseRecording(false);
			Report(OutError, "The property transaction is no longer active.");
			return EFinishResult::Failed;
		}
		auto Status = EFinishResult::Closed;
		const bool bRestore = bRestorePreview && Baseline && !Baseline->empty();
		if (bRestore)
		{
			const TGuardValue WriteScope(CurrentWriter(), this);
			auto Restore = [&]() -> std::expected<bool, std::string> {
				if (Targets.size() == 1) return RestorePreview(*Handle, Baseline->front());
				size_t Index = 0;
				return static_cast<FPropertyHandleBase&>(*Handle).WriteSelection(EPropertyValueSetFlags::NotTransactable,
					[&](IPropertyHandle& H) { return RestorePreview(H, (*Baseline)[Index++]); });
			};
			const auto Result = Restore();
			if (OutChanged) *OutChanged |= Result.value_or(false);
			if (!Result)
			{
				Report(OutError, Result.error());
				Status = EFinishResult::Failed;
			}
			// Only discard the recording once every normalized leaf matches its original.
			for (size_t I = 0; Result && I < Targets.size(); ++I)
			{
				const auto& H = Targets.size() == 1 ? Handle : Handle->PerObject[I];
				FPropertyValueSnapshot Restored;
				if (!IsValid(Targets[I].Get()) || !CaptureLeafValue(H->ResolveTarget(), Restored) || Restored != (*Baseline)[I])
				{
					Report(OutError, "The property preview could not restore the original value.");
					Status = EFinishResult::Failed;
					break;
				}
			}
		}
		else if (std::ranges::any_of(Targets, [](const auto& Owner) { return !IsValid(Owner.Get()); }) || !Handle->ResolveTarget().Object)
		{
			Report(OutError, "The property edit target is unavailable.");
			Status = EFinishResult::Failed;
		}
		else if (!CanEditNow(*Handle))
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
