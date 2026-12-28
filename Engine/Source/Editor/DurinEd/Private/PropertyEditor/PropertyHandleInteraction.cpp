#include "Transactions/Transactor.h"
#include "Templates/GuardValue.h"

#include "Editor/EditorEngine.h"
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
	auto FPropertyHandleBase::RestorePreview(IPropertyHandle& Handle, const FPropertyValueSnapshot& Original)
		-> std::expected<bool, std::string>
	{
		const auto Target = Handle.ResolveTarget();
		if (!Target.Object) return std::unexpected("The property edit target is unavailable.");
		FPropertyValueSnapshot Current;
		if (auto Result = CaptureLeafValue(Target, Current); !Result) return std::unexpected(Result.error());
		if (Current == Original)
		{
			if (PerObject.empty()) Handle.FinishInteractiveChange();
			return false;
		}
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


	struct FPropertyHandleBase::FInteractiveChange
	{
		std::vector<TStrongObjectPtr<DObject>> Owners;
		std::vector<FPropertyValueSnapshot> Original;
		std::optional<FTransactionToken> Binding;
		std::optional<FScopedTransaction> Owned;
		std::optional<ETransactionStateEventType> Callback;
		bool Writing = false;
		std::optional<bool> PendingCancel;
		static inline thread_local FInteractiveChange* Writer = nullptr;

		auto IsCurrent() const -> bool
		{
			if (!Binding) return !GUndo;
			const auto* History = Binding->GetTransactor();
			if (!History || !GEditor || GEditor->GetTransactor() != History) return false;
			if (Callback && Callback != GetTransactionCallback()) return false;
			if (Owned) return Owned->IsRecording();
			return Binding->HasOperation() ? Binding->IsRecording() : !GUndo;
		}

		~FInteractiveChange()
		{
			if (Owned && ActiveDrag == &*Owned) ActiveDrag = nullptr;
		}
	};

	FPropertyHandleBase::FPropertyHandleBase(FPropertyNodeBinding InBinding) : PropertyValue(std::move(InBinding)) {}
	FPropertyHandleBase::~FPropertyHandleBase() { EndChange(true); }

	auto FPropertyHandleBase::CanPublish() -> bool
	{
		if (auto* Writer = FInteractiveChange::Writer) return Writer->IsCurrent();
		return !ActiveDrag || !ActiveDrag->IsRecording() || GetTransactionCallback().has_value();
	}

	auto FPropertyHandleBase::StartChange(bool Transact) -> bool
	{
		auto Fail = [&](std::string Error) { LastError = std::move(Error); return false; };
		if (!CanApplyEditorEdit() || !CanPublish() || GetEditState() != EPropertyEditState::Editable) return Fail("The property is not editable.");
		const auto Target = ResolveTarget();
		if (!Target.Object || !Target.Validate()) return Fail("The property edit target is unavailable.");
		auto Change = std::make_unique<FInteractiveChange>();
		const auto Capture = [&](const FPropertyEditTarget& Field) {
			if (!Change->Owners.emplace_back(Field.Object)) return Fail("The property owner is unavailable.");
			auto Result = CaptureLeafValue(Field, Change->Original.emplace_back());
			return Result || Fail(Result.error());
		};
		if (PerObject.empty())
		{
			if (!Capture(Target)) return false;
		}
		else for (const auto& H : PerObject)
			if (!Capture(H->ResolveTarget())) return false;

		const auto Resolved = ResolveEditorTransactor(Transact && !Target.SnapshotProperty->HasAnyPropertyFlags(EPropertyFlags::NonTransactional));
		if (!Resolved) return Fail(Resolved.error());
		if (auto* History = *Resolved)
		{
			if (!GEditor || History != GEditor->GetTransactor()) return Fail("The editor history changed.");
			Change->Binding.emplace(*History);
			Change->Callback = GetTransactionCallback();
			if (!Change->Binding->HasOperation())
			{
				Change->Owned.emplace("PropertyEditor", std::format("Edit {}", Target.MemberProperty->NamePrivate), Target.Object);
				if (!Change->Owned->IsRecording()) return Fail("The editor transactor rejected the edit scope.");
				ActiveDrag = &*Change->Owned;
			}
		}
		Interaction = std::move(Change);
		return true;
	}

	auto FPropertyHandleBase::RunChange(EPropertyValueSetFlags::Type Flags,
		const std::function<bool()>& Write) -> bool
	{
		using namespace EPropertyValueSetFlags;
		if (Pending) return Write();
		if (!Interaction && !(Flags & InteractiveChange))
		{
			if (!CanApplyEditorEdit() || !CanPublish())
			{
				LastError = "The property edit is unavailable.";
				return false;
			}
			if (GUndo || (Flags & NotTransactable)) return Write();
			const auto Target = ResolveTarget();
			if (!Target.Object || !Target.MemberProperty || !Target.SnapshotProperty
				|| Target.SnapshotProperty->HasAnyPropertyFlags(EPropertyFlags::NonTransactional))
				return Write();
			const TStrongObjectPtr<DObject> Owner(Target.Object);
			FScopedTransaction Scope("ReflectedProperty", std::format("Edit {}", Target.MemberProperty->NamePrivate), Owner.Get());
			return Write();
		}
		if (!Interaction && !StartChange(!(Flags & NotTransactable))) return false;
		if (Interaction->Writing) { LastError = "Recursive property edit."; return false; }
		if (!Interaction->IsCurrent())
		{
			Interaction.reset();
			LastError = "The property transaction is no longer active.";
			return false;
		}

		bool Success;
		{
			const TGuardValue Guard(Interaction->Writing, true);
			const TGuardValue Scope(FInteractiveChange::Writer, Interaction.get());
			Success = Write();
		}
		if (Interaction->PendingCancel || !(Flags & InteractiveChange) || !Success)
		{
			auto Error = std::move(LastError);
			const bool Closed = EndChange(Interaction->PendingCancel.value_or(!Success));
			if (!Success && Closed) LastError = std::move(Error);
			return Closed && Success;
		}
		return true;
	}

	auto FPropertyHandleBase::EndChange(bool Cancel) -> bool
	{
		if (!Interaction) return true;
		if (Interaction->Writing)
		{
			Interaction->PendingCancel = Cancel;
			LastError = "Wait for the current property notification to finish.";
			return false;
		}
		auto Change = std::move(Interaction);
		auto Fail = [&](std::string Error) { LastError = std::move(Error); return false; };
		if (!Change->IsCurrent()) return Fail("The property transaction is no longer active.");
		if (std::ranges::any_of(Change->Owners, [](const auto& Owner) { return !IsValid(Owner.Get()); }))
			return Fail("The property owner is unavailable.");

		if (Cancel)
		{
			const TGuardValue Scope(FInteractiveChange::Writer, Change.get());
			size_t Index = 0;
			auto Restore = [&](IPropertyHandle& Handle) { return RestorePreview(Handle, Change->Original[Index++]); };
			auto Result = PerObject.empty() ? Restore(*this) : PublishSelection(EPropertyValueSetFlags::NotTransactable, Restore);
			if (!Result) return Fail(Result.error());
		}
		else
		{
			if (GetEditState() != EPropertyEditState::Editable) return Fail("The property is no longer editable.");
			FinishInteractiveChange();
		}
		if (!Change->IsCurrent()) return Fail("The property transaction is no longer active.");
		// A normalized preview can return to the original value. Never discard an enclosing batch.
		if (!Cancel && !Change->Owned) return true;
		for (size_t I = 0; I < Change->Original.size(); ++I)
		{
			FPropertyValueSnapshot Current;
			const auto Target = PerObject.empty() ? ResolveTarget() : PerObject[I]->ResolveTarget();
			if (!Target.Object || !CaptureLeafValue(Target, Current) || Current != Change->Original[I])
				return !Cancel || Fail("The property preview could not restore the original value.");
		}
		if (Change->Owned) Change->Owned->Cancel();
		return true;
	}
}
