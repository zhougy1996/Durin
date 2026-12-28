#pragma once

#include "CoreMinimal.h"
#include "Widgets/MTreeView.h"

namespace Durin
{
	// For trees whose owner publishes selection from a separate model.
	struct FMonaTreeSelection
	{
		enum class EGesture { Replace, Toggle, Add, Range, AddRange, SelectAll, Clear };
		using FApply = std::function<bool(EGesture, FMonaListItemId)>;
		using FGroupMember = std::function<bool(FMonaListItemId)>;

		// A host that rebuilds its tree on selection omits GroupMember to defer every click.
		static auto Bind(MTreeView& Tree, FApply Apply, FGroupMember GroupMember = {}) -> bool
		{
			if (!Apply || !Tree.SetSelectionMode(EMonaSelectionMode::Multi)) return false;
			// List dispatch copies callbacks. Keep the pending click local to this binding.
			struct FClick { FMonaListItemId Item; EGesture Gesture; };
			Tree.SetOnSelectionIntent([&Tree, Apply = std::move(Apply), GroupMember = std::move(GroupMember),
				Pending = std::make_shared<FClick>()](MListView::ESelectionIntent Intent, FMonaListItemId Item, EKeyModFlags Mods) {
				using EIntent = MListView::ESelectionIntent;
				using EResult = MListView::EPressResult;
				if (Tree.IsTreeRefreshPending()) return EResult::Reject;
				EGesture Gesture = EGesture::Replace;
				if (Intent == EIntent::Release)
				{
					// Mouse-up may omit modifiers. A drag cancels Release in MTableRowBase.
					if (std::exchange(Pending->Item, {}) != Item) return EResult::Reject;
					Gesture = Pending->Gesture;
				}
				else if (Intent == EIntent::Clear) Gesture = EGesture::Clear;
				else if (Intent == EIntent::SelectAll) Gesture = EGesture::SelectAll;
				else
				{
					const bool Control = (Mods & EKeyModFlags::Control) != EKeyModFlags::None;
					if ((Mods & EKeyModFlags::Shift) != EKeyModFlags::None)
						Gesture = Control ? EGesture::AddRange : EGesture::Range;
					else if ((Control && Intent == EIntent::Navigate) || (!Control && Intent == EIntent::Activate))
						Gesture = EGesture::Add;
					else if (Control) Gesture = EGesture::Toggle;
					if (Intent == EIntent::Press && (!GroupMember || (Gesture == EGesture::Replace && GroupMember(Item))))
					{
						*Pending = {Item, Gesture};
						return EResult::Defer;
					}
				}
				return Apply(Gesture, Item) ? EResult::Handle : EResult::Reject;
			});
			return true;
		}

		// A hidden anchor makes the target the start of a new range.
		static auto Range(const FMonaListItemsSource& Source, FMonaListItemId Anchor, FMonaListItemId Target)
			-> std::span<const FMonaListItemId>
		{
			auto End = Source.FindIndex(Target);
			if (!End) return {};
			auto Start = Source.FindIndex(Anchor).value_or(*End);
			if (Start > *End) std::swap(Start, *End);
			return std::span(Source.GetItems()).subspan(Start, *End - Start + 1);
		}
	};
}
