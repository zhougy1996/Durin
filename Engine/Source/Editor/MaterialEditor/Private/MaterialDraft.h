#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Templates/GuardValue.h"
#include "Materials/MaterialGraphChanges.h"

namespace Durin::MaterialEditor
{
	// The session or reload participant pins the observed object for this subscription.
	class FMaterialEditWatch
	{
		FOnMaterialGraphChanged& Changes;
		FDelegateHandle Handle;
		bool bChanged = false;

	public:
		explicit FMaterialEditWatch(DObject& Owner) : Changes(GetMaterialGraphChanged(Owner))
		{
			Handle = Changes.AddLambda([this](EMaterialGraphChange) { bChanged = true; });
		}
		~FMaterialEditWatch() { Changes.Remove(Handle); }
		FMaterialEditWatch(const FMaterialEditWatch&) = delete;
		auto operator=(const FMaterialEditWatch&) -> FMaterialEditWatch& = delete;
		auto HasChanged() const -> bool { return bChanged; }
		auto AcceptChanges() -> void { bChanged = false; }
	};

	template<class Asset>
	class TMaterialDraft
	{
		FDelegateHandle WorkingChangeHandle;
		std::optional<EMaterialGraphChange> PendingChange;
		bool bPublishing = false;

		auto RecordChange(EMaterialGraphChange Change) -> void
		{
			if (!PendingChange || Change == EMaterialGraphChange::Graph) PendingChange = Change;
		}

	protected:
		TStrongObjectPtr<Asset> Source;
		TStrongObjectPtr<DPackage> WorkingPackage;
		TStrongObjectPtr<Asset> Working;
		std::unique_ptr<FMaterialEditWatch> SourceWatch;

		~TMaterialDraft()
		{
			if (Working && WorkingChangeHandle.IsValid()) Working->OnGraphChanged().Remove(WorkingChangeHandle);
		}

		auto ObserveDraft() -> void
		{
			WorkingPackage->ClearDirty();
			WorkingChangeHandle = Working->OnGraphChanged().AddLambda([this](EMaterialGraphChange Change) {
				RecordChange(Change);
				// Buffer Undo/Redo restores the working package checkpoint.
				if (!GIsTransacting) WorkingPackage->MarkDirty();
			});
		}

		auto CheckSource(std::string& Error) const -> bool
		{
			if (!GetSource() || !GetWorkingObject() || !Source->GetPackage())
			{ Error = "The source asset is no longer available."; return false; }
			if (SourceWatch->HasChanged())
			{ Error = "The source asset changed outside this document. Discard or reopen before applying."; return false; }
			return true;
		}

		auto ApplyDraft(std::string& Error, auto Write) -> bool
		{
			if (bPublishing)
			{ Error = "Publication is in progress."; return false; }
			if (!CheckSource(Error)) return false;
			const TGuardValue Publishing(bPublishing, true);
			// Consume only the submitted edit. Listener edits accumulate for the next Apply.
			if (const auto Change = std::exchange(PendingChange, std::nullopt))
			{
				if (!Write(*Change))
				{
					RecordChange(*Change);
					return false;
				}
				// The committed source is this document's new baseline, regardless of notification count.
				SourceWatch->AcceptChanges();
			}
			if (!PendingChange) WorkingPackage->ClearDirty();
			return true;
		}

	public:
		auto GetSource() const -> Asset* { return IsValid(Source.Get()) ? Source.Get() : nullptr; }
		auto GetWorkingObject() const -> Asset* { return IsValid(Working.Get()) ? Working.Get() : nullptr; }
		auto GetDraftChange() const -> std::optional<EMaterialGraphChange> { return PendingChange; }
		auto HasUnappliedChanges() const -> bool { return PendingChange.has_value(); }
		auto IsPublishing() const -> bool { return bPublishing; }
		auto CanReload() const -> bool
		{ return GetWorkingObject() && !bPublishing && !PendingChange; }
		auto ReplaceReloadedSource(TStrongObjectPtr<Asset> Replacement, std::unique_ptr<FMaterialEditWatch> Watch) noexcept -> void
		{
			SourceWatch = std::move(Watch);
			Source = std::move(Replacement);
		}
	};
}
