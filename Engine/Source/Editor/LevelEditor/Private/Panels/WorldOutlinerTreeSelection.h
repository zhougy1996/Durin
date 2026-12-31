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
		[[nodiscard]] static auto Bind(MTreeView<FOutlinerItem>& Tree, FLevelEditorContext& Context, FWorldOutlinerHierarchy& Hierarchy,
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
			Tree.SetOnSelectionChanged([Weak, &Tree, CanChange](FOutlinerItem Primary, EMonaSelectInfo Info) {
				if (Info == EMonaSelectInfo::Direct) return;
				auto Owner = Weak.lock();
				if (!Owner || !CanChange()) return;
				std::vector<AActor*> Actors;
				for (auto Id : Tree.GetSelectedItems())
					if (auto* Actor = Owner->Hierarchy.Resolve(Id)) Actors.push_back(Actor);
				Owner->Selection.SetSelectedActors(Actors, Owner->Hierarchy.Resolve(Primary));
				Owner->Reveal = {};
				Owner->UpdateLocalHighlight(Tree);
			});
			Tree.SetOnItemClicked([Weak, &Tree, CanChange](FOutlinerItem Item) {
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
			Tree.SetOnExpansionChanged([Weak, &Hierarchy](FOutlinerItem Item, bool Expanded) {
				if (!Weak.expired()) Hierarchy.RecordExpansion(Item, Expanded);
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

		auto Update(MTreeView<FOutlinerItem>& Tree) -> void
		{
			if (!Hierarchy.IsCurrent()) return;
			if (auto* Actor = std::exchange(Reveal, {}).ResolveObjectPtr(); Actor && Selection.IsActorSelected(Actor))
				if (const auto Id = Hierarchy.FindActor(Actor)) Tree.RequestRevealItem(Id);
			if (Tree.IsTreeRefreshPending())
			{
				if (LocalLevel == Hierarchy.GetLevelKey()) PendingScroll = Tree.CaptureScrollAnchor();
			}
			else if (bSelectionDirty) Synchronize(Tree);
		}

		auto SelectContext(MTreeView<FOutlinerItem>& Tree, FOutlinerItem Item) -> bool
		{
			if (!Current(Tree) || !Tree.IndexOfItem(Item)) return false;
			if (auto Folder = Hierarchy.ResolveFolder(Item))
			{
				if (Folder->IsValid()) Rows.Select(*Folder);
				else Rows.Select(FWorldOutlinerRowSelection::FLevelRoot{});
			}
			else
			{
				auto* Actor = Hierarchy.Resolve(Item);
				if (!Selection.CanSelectActor(Actor)) return false;
				if (Selection.IsActorSelected(Actor)) return true;
				Selection.SelectActor(Actor);
			}
			Synchronize(Tree);
			return true;
		}

		auto GetRowSelection() -> FWorldOutlinerRowSelection& { return Rows; }
		auto Current(const MTreeView<FOutlinerItem>& Tree, const FLevelEditorContext& Context) const -> bool
		{
			return Current(Tree) && Context.IsCurrentLevel(Hierarchy.GetLevelKey().ResolveObjectPtr());
		}

	private:
		auto Current(const MTreeView<FOutlinerItem>& Tree) const -> bool
		{
			return !Tree.IsTreeRefreshPending() && Hierarchy.IsCurrent();
		}

		auto UpdateLocalHighlight(MTreeView<FOutlinerItem>& Tree) -> void
		{
			FOutlinerItem Local{};
			if (Rows.IsLevelSelected() || Rows.GetSelectedFolder().IsValid())
			{
				Local = Hierarchy.FindFolder(Rows.GetSelectedFolder());
				if (!Local) Rows.Reset();
				if (!Tree.IndexOfItem(Local)) Local = {};
			}
			if (Highlighted == Local) return;
			if (Highlighted) Tree.SetItemHighlighted(Highlighted, false);
			Highlighted = Local;
			if (Local) Tree.SetItemHighlighted(Local, true);
		}

		auto Synchronize(MTreeView<FOutlinerItem>& Tree) -> void
		{
			if (!Current(Tree)) return;
			bSelectionDirty = false;
			if (LocalLevel != Hierarchy.GetLevelKey())
			{
				LocalLevel = Hierarchy.GetLevelKey();
				Rows.Reset();
			}

			auto* Primary = Selection.GetPrimarySelectedActor();
			std::vector<FOutlinerItem> Items;
			if (Primary) Items.push_back({Hierarchy.FindActor(Primary)});
			for (const auto& Entry : Selection.GetSelectedActors())
				if (Entry.Get() != Primary) Items.push_back({Hierarchy.FindActor(Entry.Get())});
			Tree.SetSelection(Items);
			UpdateLocalHighlight(Tree);
		}

		FLevelEditorSelectionSet& Selection;
		const FWorldOutlinerHierarchy& Hierarchy;
		FWorldOutlinerRowSelection Rows;
		std::optional<MTreeView<FOutlinerItem>::FScrollAnchor> PendingScroll;
		TObjectKey<DLevel> LocalLevel;
		FOutlinerItem Highlighted;
		FDelegateHandle Handle;
		TObjectKey<AActor> Reveal;
		bool bSelectionDirty = true;
	};
}
