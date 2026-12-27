#pragma once

#include "Panels/WorldOutlinerHierarchy.h"
#include "Widgets/MTreeSelection.h"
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
			auto Bridge = std::make_shared<FWorldOutlinerTreeSelection>(Context.GetMutableSelectionSet(), Hierarchy);
			const std::weak_ptr Weak = Bridge;
			auto Apply = [Weak, &Tree, &Context, Before = std::move(BeforeSelection)](EGesture Gesture, auto Item) {
				auto Owner = Weak.lock();
				if (!Owner || !Owner->Current(Tree, Context) || (Before && !Before())) return false;
				return Owner->Current(Tree, Context) && Owner->Input(Tree, Gesture, Item);
			};
			// Filtered or collapsed members still participate in an Actor drag.
			if (!FMonaTreeSelection::Bind(Tree, std::move(Apply), [Weak](auto Item) {
				auto Owner = Weak.lock();
				return Owner && Owner->Selection.GetSelectedActors().size() > 1
					&& Owner->Selection.IsActorSelected(Owner->Hierarchy.Resolve(Item.Value));
			})) return {};
			Tree.SetOnItemsProjected([Weak, &Tree] {
				if (auto Owner = Weak.lock())
				{
					if (auto Anchor = std::exchange(Owner->PendingScroll, {})) Tree.RestoreScrollAnchor(*Anchor);
					Owner->Synchronize(Tree);
				}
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

		auto PreserveScroll(MTreeView& Tree) -> void
		{
			if (Tree.IsTreeRefreshPending() && LocalLevel == Hierarchy.GetLevelKey())
				PendingScroll = Tree.CaptureScrollAnchor();
		}

		auto SelectContext(MTreeView& Tree, FMonaListItemId Item) -> bool
		{
			if (!Current(Tree) || !Tree.GetItemsSource()->FindIndex(Item)) return false;
			if (auto* Actor = Hierarchy.Resolve(Item.Value); Actor && Selection.IsActorSelected(Actor)) return true;
			return Input(Tree, EGesture::Replace, Item);
		}

		auto GetRowSelection() -> FWorldOutlinerRowSelection& { return Rows; }

		auto Current(const MTreeView& Tree, const FLevelEditorContext& Context) const -> bool
		{
			return Current(Tree) && Context.IsCurrentLevel(Hierarchy.GetLevelKey().ResolveObjectPtr());
		}

		using EGesture = FMonaTreeSelection::EGesture;

		FWorldOutlinerTreeSelection(FLevelEditorSelectionSet& InSelection, const FWorldOutlinerHierarchy& InHierarchy)
			: Selection(InSelection), Hierarchy(InHierarchy), Rows(Selection), Cursor(Selection.GetPrimarySelectedActor()), Anchor(Cursor), Reveal(Cursor)
		{
			Handle = Selection.OnActorSelectionApplied.AddLambda([this](AActor* Actor) {
				ProjectedActorCount.reset();
				Cursor = Actor ? TObjectKey<AActor>(Actor) : TObjectKey<AActor>{};
				Anchor = Cursor;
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
			case EGesture::Add:
				if (Selection.IsActorSelected(Actor)) Cursor = TObjectKey<AActor>(Actor);
				else Selection.ToggleActorSelection(Actor);
				break;
			case EGesture::SelectAll:
			case EGesture::AddRange:
			case EGesture::Range:
			{
				const auto Start = Anchor;
				const bool All = Gesture == EGesture::SelectAll;
				const auto Items = All ? Source->GetItems() : FMonaTreeSelection::Range(*Source,
					{Hierarchy.FindId(Start.ResolveObjectPtr())}, Item);
				std::vector<AActor*> Actors;
				if (Gesture == EGesture::AddRange)
					for (const auto& Entry : Selection.GetSelectedActors()) Actors.push_back(Entry.Get());
				for (auto Id : Items)
					if (Source->IsSelectable(Id))
						if (auto* Entry = Hierarchy.Resolve(Id.Value)) Actors.push_back(Entry);
				Selection.SetSelectedActors(Actors, All ? nullptr : Actor);
				if (!All && Items.size() > 1) Anchor = Start;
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

		auto Input(MTreeView& Tree, EGesture Gesture, FMonaListItemId Item) -> bool
		{
			if (Item.Value && Tree.GetItemsSource()->FindIndex(Item))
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
					return true;
				}
			}
			if (!Apply(Tree, Gesture, Item)) return false;
			Synchronize(Tree);
			return true;
		}

		FLevelEditorSelectionSet& Selection;
		const FWorldOutlinerHierarchy& Hierarchy;
		FWorldOutlinerRowSelection Rows;
		std::optional<MTreeView::FScrollAnchor> PendingScroll;
		std::optional<size_t> ProjectedActorCount;
		TObjectKey<DLevel> LocalLevel;
		TObjectKey<AActor> Cursor;
		TObjectKey<AActor> Anchor;
		FDelegateHandle Handle;
		TObjectKey<AActor> Reveal;
		bool bApplying = false;
	};
}
