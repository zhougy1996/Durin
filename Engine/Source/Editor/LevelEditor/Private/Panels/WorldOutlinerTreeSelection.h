#pragma once

#include "Panels/WorldOutlinerHierarchy.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "Workspace/LevelEditorContext.h"
#include "Widgets/MTreeView.h"

namespace Durin::LevelEditor
{
	// The tree owns gestures. The editor owns actors, including those hidden by search or collapse.
	class FWorldOutlinerTreeSelection
	{
	public:
		[[nodiscard]] static auto Bind(MTreeView& Tree, FLevelEditorContext& Context, FWorldOutlinerHierarchy& Hierarchy,
			std::function<bool()> BeforeSelection = {}) -> std::shared_ptr<FWorldOutlinerTreeSelection>
		{
			auto Bridge = std::make_shared<FWorldOutlinerTreeSelection>(Context.GetMutableSelectionSet(), Hierarchy);
			const std::weak_ptr Weak = Bridge;
			Tree.SetSelectionMode(EMonaSelectionMode::Multi);
			auto CanChange = [Weak, &Tree, &Context, Before = std::move(BeforeSelection)] {
				auto Owner = Weak.lock();
				if (!Owner || !Owner->Current(Tree, Context)) return false;
				if (Before && !Before())
				{
					Owner->Synchronize(Tree);
					return false;
				}
				return Owner->Current(Tree, Context);
			};
			Tree.SetOnSelectionChanged([Weak, &Tree, CanChange](FMonaListItemId Primary, EMonaSelectInfo Info) {
				if (Info == EMonaSelectInfo::Direct) return;
				auto Owner = Weak.lock();
				if (!Owner || !CanChange()) return;
				std::vector<AActor*> Actors;
				for (auto Id : Tree.GetSelectedItems())
					if (auto* Actor = Owner->Hierarchy.Resolve(Id.Value)) Actors.push_back(Actor);
				Owner->Selection.SetSelectedActors(Actors, Owner->Hierarchy.Resolve(Primary.Value));
				Owner->Reveal = {};
				Owner->UpdateLocalHighlight(Tree);
			});
			Tree.SetOnItemClicked([Weak, &Tree, CanChange](FMonaListItemId Item) {
				auto Owner = Weak.lock();
				if (Owner && !Tree.IsItemSelectable(Item) && CanChange()) Owner->SelectContext(Tree, Item);
			});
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
			return Bridge;
		}

		FWorldOutlinerTreeSelection(FLevelEditorSelectionSet& InSelection, const FWorldOutlinerHierarchy& InHierarchy)
			: Selection(InSelection), Hierarchy(InHierarchy), Rows(Selection), Reveal(Selection.GetPrimarySelectedActor())
		{
			Handle = Selection.OnActorSelectionApplied.AddLambda([this](AActor* Actor) {
				bSelectionDirty = true;
				Reveal = TObjectKey<AActor>(Actor);
			});
		}
		~FWorldOutlinerTreeSelection() { Selection.OnActorSelectionApplied.Remove(Handle); }
		FWorldOutlinerTreeSelection(const FWorldOutlinerTreeSelection&) = delete;
		auto operator=(const FWorldOutlinerTreeSelection&) -> FWorldOutlinerTreeSelection& = delete;

		auto Update(MTreeView& Tree) -> void
		{
			if (Tree.IsTreeRefreshPending())
			{
				if (LocalLevel == Hierarchy.GetLevelKey()) PendingScroll = Tree.CaptureScrollAnchor();
			}
			else if (bSelectionDirty) Synchronize(Tree);
		}

		auto SelectContext(MTreeView& Tree, FMonaListItemId Item) -> bool
		{
			if (!Current(Tree) || !Tree.IndexOfItem(Item)) return false;
			if (auto Folder = Hierarchy.ResolveFolder(Item.Value))
			{
				if (Folder->IsValid()) Rows.Select(*Folder);
				else Rows.Select(FWorldOutlinerRowSelection::FLevelRoot{});
			}
			else
			{
				auto* Actor = Hierarchy.Resolve(Item.Value);
				if (!Selection.CanSelectActor(Actor)) return false;
				if (Selection.IsActorSelected(Actor)) return true;
				Selection.SelectActor(Actor);
			}
			Synchronize(Tree);
			return true;
		}

		auto GetRowSelection() -> FWorldOutlinerRowSelection& { return Rows; }
		auto Current(const MTreeView& Tree, const FLevelEditorContext& Context) const -> bool
		{
			return Current(Tree) && Context.IsCurrentLevel(Hierarchy.GetLevelKey().ResolveObjectPtr());
		}

	private:
		auto Current(const MTreeView& Tree) const -> bool
		{
			return !Tree.IsTreeRefreshPending() && Hierarchy.IsCurrent(Tree.GetTreeItemsSource());
		}

		auto UpdateLocalHighlight(MTreeView& Tree) -> void
		{
			FMonaListItemId Local{};
			if (Rows.IsLevelSelected() || Rows.GetSelectedFolder().IsValid())
			{
				Local = {Hierarchy.FindFolderId(Rows.GetSelectedFolder())};
				if (!Local.Value) Rows.Reset();
				if (!Tree.IndexOfItem(Local)) Local = {};
			}
			if (Highlighted == Local) return;
			if (Highlighted.Value) Tree.SetItemHighlighted(Highlighted, false);
			Highlighted = Local;
			if (Local.Value) Tree.SetItemHighlighted(Local, true);
		}

		auto Synchronize(MTreeView& Tree) -> void
		{
			if (!Current(Tree)) return;
			bSelectionDirty = false;
			if (LocalLevel != Hierarchy.GetLevelKey())
			{
				LocalLevel = Hierarchy.GetLevelKey();
				Rows.Reset();
			}
			if (auto* Actor = std::exchange(Reveal, {}).ResolveObjectPtr(); Actor && Selection.IsActorSelected(Actor))
				if (const auto Id = Hierarchy.FindId(Actor)) Tree.RequestRevealItem({Id});

			auto* Primary = Selection.GetPrimarySelectedActor();
			std::vector<FMonaListItemId> Items;
			if (Primary) Items.push_back({Hierarchy.FindId(Primary)});
			for (const auto& Entry : Selection.GetSelectedActors())
				if (Entry.Get() != Primary) Items.push_back({Hierarchy.FindId(Entry.Get())});
			Tree.SetSelection(Items);
			UpdateLocalHighlight(Tree);
		}

		FLevelEditorSelectionSet& Selection;
		const FWorldOutlinerHierarchy& Hierarchy;
		FWorldOutlinerRowSelection Rows;
		std::optional<MTreeView::FScrollAnchor> PendingScroll;
		TObjectKey<DLevel> LocalLevel;
		FMonaListItemId Highlighted;
		FDelegateHandle Handle;
		TObjectKey<AActor> Reveal;
		bool bSelectionDirty = true;
	};
}
