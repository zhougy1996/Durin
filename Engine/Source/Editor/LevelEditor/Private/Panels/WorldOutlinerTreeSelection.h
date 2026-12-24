#pragma once

#include "Panels/WorldOutlinerHierarchy.h"
#include "Panels/WorldOutlinerRangeSelection.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "Workspace/LevelEditorContext.h"
#include "Templates/GuardValue.h"
#include "Widgets/MTreeView.h"

namespace Durin::LevelEditor
{
	// Commands flow from gestures to the editor. Tree membership is a projection only.
	class FWorldOutlinerTreeSelection
	{
	public:
		// The host owns the bridge for the lifetime of the editing context and view.
		[[nodiscard]] static auto Bind(MTreeView& Tree, FLevelEditorContext& Context, FWorldOutlinerHierarchy& Hierarchy,
			std::function<bool()> BeforeSelection = {})
			-> std::shared_ptr<FWorldOutlinerTreeSelection>
		{
			if (!Tree.SetSelectionMode(EMonaSelectionMode::Multi)) return {};
			auto Bridge = std::make_shared<FWorldOutlinerTreeSelection>(Context.GetMutableSelectionSet(), Hierarchy);
			const std::weak_ptr Weak = Bridge;
			Tree.SetOnSelectionIntent([Weak, &Tree, &Context, Before = std::move(BeforeSelection)](auto Intent, auto Item, auto Mods) {
				if (Before)
				{
					if (auto Owner = Weak.lock(); !Owner || !Owner->Current(Tree, Context)) return MListView::EPressResult::Reject;
					if (!Before()) return MListView::EPressResult::Reject;
				}
				auto Owner = Weak.lock();
				if (!Owner || !Owner->Current(Tree, Context)) return MListView::EPressResult::Reject;
				return Owner->Input(Tree, Intent, Item, Mods);
			});
			Tree.SetOnItemsProjected([Weak, &Tree] {
				if (auto Owner = Weak.lock()) Owner->Synchronize(Tree);
			});
			Tree.SetOnExpansionChanged([Weak, &Hierarchy, &Tree](FMonaListItemId Item, bool Expanded) {
				if (!Weak.expired()) Hierarchy.RecordExpansion(Tree, Item.Value, Expanded);
			}, [Weak, &Tree, &Context] {
				auto Owner = Weak.lock();
				return Owner && Owner->Current(Tree, Context) && Owner->Hierarchy.GetModel().GetFilter().empty();
			});
			Bridge->Synchronize(Tree);
			return Bridge;
		}

		auto SelectContext(MTreeView& Tree, FMonaListItemId Item) -> bool
		{
			if (!Current(Tree) || !Tree.GetItemsSource()->FindIndex(Item)) return false;
			if (auto* Actor = Hierarchy.Resolve(Item.Value); Actor && Selection.IsActorSelected(Actor)) return true;
			return Input(Tree, MListView::ESelectionIntent::Press, Item, {}) == MListView::EPressResult::Handle;
		}

		auto GetRowSelection() -> FWorldOutlinerRowSelection& { return Rows; }

		auto Current(const MTreeView& Tree, const FLevelEditorContext& Context) const -> bool
		{
			return Current(Tree) && Context.IsCurrentLevel(Hierarchy.GetLevelKey().ResolveObjectPtr());
		}

		enum class EGesture { Replace, Toggle, Range, SelectAll, Clear };

		FWorldOutlinerTreeSelection(FLevelEditorSelectionSet& InSelection, const FWorldOutlinerHierarchy& InHierarchy)
			: Selection(InSelection), Hierarchy(InHierarchy), Range(Selection), Rows(Selection), Cursor(Selection.GetPrimarySelectedActor()), Reveal(Cursor)
		{
			Handle = Selection.OnActorSelectionApplied.AddLambda([this](AActor* Actor) {
				ProjectedActorCount.reset();
				Deferred = {};
				Cursor = Actor ? TObjectKey<AActor>(Actor) : TObjectKey<AActor>{};
				Reveal = !bApplying && Actor && Selection.IsActorSelected(Actor) ? TObjectKey<AActor>(Actor) : TObjectKey<AActor>{};
			});
		}
		~FWorldOutlinerTreeSelection() { Selection.OnActorSelectionApplied.Remove(Handle); }
		FWorldOutlinerTreeSelection(const FWorldOutlinerTreeSelection&) = delete;
		auto operator=(const FWorldOutlinerTreeSelection&) -> FWorldOutlinerTreeSelection& = delete;

		// Call from an input action, never from a membership notification (including refresh).
		auto Apply(const MTreeView& Tree, EGesture Gesture, FMonaListItemId Item = {}) -> bool
		{
			if (!Current(Tree)) return false;
			const auto Source = Tree.GetItemsSource();
			auto* Actor = Hierarchy.Resolve(Item.Value);
			if (Gesture != EGesture::SelectAll && Gesture != EGesture::Clear
				&& (!Source->IsSelectable(Item) || !Selection.CanSelectActor(Actor))) return false;

			const TGuardValue Guard(bApplying, true);
			switch (Gesture)
			{
			case EGesture::Clear: Selection.ClearSelection(); break;
			case EGesture::Replace: Selection.SelectActor(Actor); break;
			case EGesture::Toggle: Selection.ToggleActorSelection(Actor); break;
			case EGesture::SelectAll:
			case EGesture::Range:
			{
				std::vector<AActor*> Visible;
				Visible.reserve(Source->GetItems().size());
				for (auto Id : Source->GetItems())
					if (Source->IsSelectable(Id))
						if (auto* Entry = Hierarchy.Resolve(Id.Value)) Visible.push_back(Entry);
				if (Gesture == EGesture::SelectAll) Selection.SetSelectedActors(Visible);
				else
				{
					Range.RequestRange(Actor);
					Range.ApplyPendingRange(Visible);
				}
				break;
			}
			}
			return true;
		}

		// Input and tree publication synchronize directly. Only pruning can change membership silently.
		auto SynchronizeIfNeeded(MTreeView& Tree) -> void
		{
			if (ProjectedActorCount != Selection.GetSelectedActors().size()) Synchronize(Tree);
		}

		auto Synchronize(MTreeView& Tree) -> void
		{
			if (!Current(Tree)) return;
			if (LocalLevel != Hierarchy.GetLevelKey())
			{
				LocalLevel = Hierarchy.GetLevelKey();
				Rows.Reset();
			}
			const TGuardValue Guard(bApplying, true);
			if (auto* Actor = std::exchange(Reveal, {}).ResolveObjectPtr(); Actor && Selection.IsActorSelected(Actor))
				if (const auto Id = Hierarchy.FindId(Actor)) Tree.RequestRevealItem({Id});

			const auto Source = Tree.GetItemsSource();
			std::vector<FMonaListItemId> Visible;
			Visible.reserve(Selection.GetSelectedActors().size());
			for (const auto& Entry : Selection.GetSelectedActors())
			{
				const FMonaListItemId Id{Hierarchy.FindId(Entry.Get())};
				if (!Source->IsSelectable(Id)) continue;
				Visible.push_back(Id);
			}
			FMonaListItemId Local{};
			if (Rows.IsLevelSelected() || Rows.GetSelectedFolder().IsValid())
			{
				Local = {Hierarchy.FindFolderId(Rows.GetSelectedFolder())};
				if (!Local.Value) Rows.Reset();
				if (!Source->FindIndex(Local)) Local = {};
			}
			auto* Actor = Cursor.ResolveObjectPtr();
			auto Id = Actor ? Hierarchy.FindId(Actor) : 0;
			// Silent pruning can retire the cursor without a selection gesture.
			if (!Id && Selection.GetPrimarySelectedActor())
			{
				Cursor = TObjectKey<AActor>(Selection.GetPrimarySelectedActor());
				Id = Hierarchy.FindId(Selection.GetPrimarySelectedActor());
			}
			// A selection callback during publication can invalidate this projection again.
			ProjectedActorCount = Selection.GetSelectedActors().size();
			Tree.SetSelectionProjection(Visible, {Id}, Local);
		}

	private:
		auto Current(const MTreeView& Tree) const -> bool
		{
			return !bApplying && !Tree.IsTreeRefreshPending() && Hierarchy.IsCurrent(Tree.GetTreeItemsSource())
				&& Tree.GetSelection().GetMode() == EMonaSelectionMode::Multi;
		}

		auto Input(MTreeView& Tree, MListView::ESelectionIntent Intent, FMonaListItemId Item, EKeyModFlags Mods)
			-> MListView::EPressResult
		{
			using EIntent = MListView::ESelectionIntent;
			using EResult = MListView::EPressResult;
			const auto Pending = std::exchange(Deferred, {});
			const bool Shift = (Mods & EKeyModFlags::Shift) != EKeyModFlags::None;
			const bool Control = (Mods & EKeyModFlags::Control) != EKeyModFlags::None;
			if (Intent == EIntent::Press && Tree.GetItemsSource()->FindIndex(Item))
			{
				if (auto Folder = Hierarchy.ResolveFolder(Item.Value))
				{
					{
						const TGuardValue Guard(bApplying, true);
						LocalLevel = Hierarchy.GetLevelKey();
						if (Folder->IsValid()) Rows.Select(*Folder);
						else Rows.Select(FWorldOutlinerRowSelection::FLevelRoot{});
					}
					Synchronize(Tree);
					return EResult::Handle;
				}
				// Hidden selected actors still participate in the drag.
				if (!Shift && !Control && Selection.GetSelectedActors().size() > 1
					&& Selection.IsActorSelected(Hierarchy.Resolve(Item.Value)))
				{
					Deferred = Item;
					return EResult::Defer;
				}
			}

			EGesture Gesture = EGesture::Replace;
			if (Intent == EIntent::Clear) Gesture = EGesture::Clear;
			else if (Intent == EIntent::SelectAll) Gesture = EGesture::SelectAll;
			else if (Intent == EIntent::Release)
			{
				if (Pending != Item || Shift || Control) return EResult::Reject;
			}
			else if (Shift) Gesture = EGesture::Range;
			else if ((Control && Intent == EIntent::Navigate) || (!Control && Intent == EIntent::Activate))
			{
				// Additive keyboard navigation never toggles a selected member off.
				auto* Actor = Hierarchy.Resolve(Item.Value);
				if (!Selection.CanSelectActor(Actor)) return EResult::Reject;
				if (Selection.IsActorSelected(Actor))
				{
					Cursor = TObjectKey<AActor>(Actor);
					Synchronize(Tree);
					return EResult::Handle;
				}
				Gesture = EGesture::Toggle;
			}
			else if (Control) Gesture = EGesture::Toggle;
			if (!Apply(Tree, Gesture, Item)) return EResult::Reject;
			Synchronize(Tree);
			return EResult::Handle;
		}

		FLevelEditorSelectionSet& Selection;
		const FWorldOutlinerHierarchy& Hierarchy;
		FWorldOutlinerRangeSelection Range;
		FWorldOutlinerRowSelection Rows;
		std::optional<size_t> ProjectedActorCount;
		TObjectKey<DLevel> LocalLevel;
		TObjectKey<AActor> Cursor;
		FMonaListItemId Deferred;
		FDelegateHandle Handle;
		TObjectKey<AActor> Reveal;
		bool bApplying = false;
	};
}
