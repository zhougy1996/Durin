#include "Panels/WorldOutlinerHierarchy.h"
#include "Actors/ActorHierarchyQuery.h"

#include "DObject/Class.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"

namespace Durin::LevelEditor
{
	FWorldOutlinerHierarchy::FWorldOutlinerHierarchy()
	{
		Handle = FEditorSupportDelegates::ActorHierarchyChanged.AddLambda([this](DLevel& Level, FActorHierarchyChange Change) {
			if (bFullRefresh || LevelKey != TObjectKey<DLevel>(&Level)) return;
			const bool bNeedsParents = Change.Type == EActorHierarchyChange::Added && bHasMissingParent;
			if (!Change.Actor || Change.Type == EActorHierarchyChange::FullRefresh || bNeedsParents)
			{
				bFullRefresh = true;
				PendingOperations = {};
				return;
			}
			PendingOperations.Actors.emplace(Change.Actor);
			CheckBatchSize();
		});
		FolderHandle = FEditorSupportDelegates::ActorFolderChanged.AddLambda([this](DLevel& Level, EActorFolderChange Change, FGuid Id) {
			if (bFullRefresh || LevelKey != TObjectKey<DLevel>(&Level)) return;
			if (Change == EActorFolderChange::Restored) PendingOperations.bReconcileFolders = true;
			else PendingOperations.Folders.insert(Id);
			CheckBatchSize();
		});
	}

	auto FWorldOutlinerHierarchy::CheckBatchSize() -> void
	{
		// Bound insertion work for wide sibling lists.
		if (PendingOperations.Actors.size() + PendingOperations.Folders.size() <= MaxIncrementalItems) return;
		bFullRefresh = true;
		PendingOperations = {};
	}

	FWorldOutlinerHierarchy::~FWorldOutlinerHierarchy()
	{
		FEditorSupportDelegates::ActorHierarchyChanged.Remove(Handle);
		FEditorSupportDelegates::ActorFolderChanged.Remove(FolderHandle);
	}

	auto FWorldOutlinerHierarchy::FindActor(const AActor* Actor) const -> FOutlinerItem
	{
		return Actor ? Find(FActorKey(Actor)) : nullptr;
	}

	auto FWorldOutlinerHierarchy::Resolve(const FOutlinerItem& Item) -> AActor*
	{
		if (!Item) return nullptr;
		const auto* Key = std::get_if<FActorKey>(&Item->Key);
		return Key ? Key->ResolveObjectPtr() : nullptr;
	}

	auto FWorldOutlinerHierarchy::Describe(AActor& Actor) -> FWorldOutlinerHierarchyModel::FInput
	{
		using FKey = FWorldOutlinerHierarchyModel::FKey;
		FKey Parent = FWorldOutlinerHierarchyModel::LevelRootKey;
		if (const auto* Attached = ActorHierarchy::GetParent(Actor))
		{
			if (LevelKey.ResolveObjectPtr()->ContainsActor(Attached)) Parent = FActorKey(Attached);
			// An attached actor can outlive removal of its parent from the level.
			if (Parent == FWorldOutlinerHierarchyModel::LevelRootKey) bHasMissingParent = true;
		}
		else if (Actor.GetFolderId().IsValid()) Parent = Actor.GetFolderId();
		return {.Key = FActorKey(&Actor), .ParentKey = Parent, .Name = Actor.GetActorLabel(),
			.TypeLabel = Actor.GetClass()->GetDisplayName()};
	}

	auto FWorldOutlinerHierarchy::DescribeFolder(const FActorFolder& Folder) -> FWorldOutlinerHierarchyModel::FInput
	{
		using FModel = FWorldOutlinerHierarchyModel;
		const auto Parent = Folder.ParentId.IsValid() ? FModel::FKey{Folder.ParentId} : FModel::LevelRootKey;
		return {.Key = Folder.Id, .ParentKey = Parent, .Name = Folder.Name, .TypeLabel = "Folder"};
	}

	auto FWorldOutlinerHierarchy::Rebuild(DLevel& Level) -> void
	{
		std::vector<FWorldOutlinerHierarchyModel::FInput> Inputs;
		bHasMissingParent = false;
		const auto Count = Level.GetActors().size() + Level.GetActorFolders().size();
		Inputs.reserve(Count);
		for (const auto& Folder : Level.GetActorFolders()) Inputs.push_back(DescribeFolder(Folder));
		for (const auto& Actor : Level.GetActors())
			if (Actor) Inputs.push_back(Describe(*Actor.Get()));
		Model.Rebuild(Inputs);
	}

	auto FWorldOutlinerHierarchy::Refresh(DLevel* Level) -> ERefresh
	{
		const TObjectKey<DLevel> Current(Level);
		if (Current != LevelKey)
		{
			LevelKey = Current;
			PendingOperations = {};
			Roots.clear();
			if (Level) Roots.push_back(std::make_shared<FWorldOutlinerHierarchyModel::FNode>());
			bRestoreExpansion = true;
			Model.ResetForLevel();
			bFullRefresh = Level != nullptr;
			if (!Level) return ERefresh::Full;
		}
		if (!Level || (!bFullRefresh && PendingOperations.IsEmpty())) return ERefresh::None;
		const auto Result = Drain(*Level);
		if (Result == ERefresh::Incremental || Result == ERefresh::Full) bRestoreExpansion = true;
		return Result;
	}

	auto FWorldOutlinerHierarchy::Drain(DLevel& Level) -> ERefresh
	{
		if (std::exchange(bFullRefresh, false))
		{
			Rebuild(Level);
			return ERefresh::Full;
		}

		auto Batch = std::exchange(PendingOperations, {});
		std::vector<FWorldOutlinerHierarchyModel::FKey> Removed;
		std::vector<FWorldOutlinerHierarchyModel::FInput> Changed;
		std::vector<FActorKey> Live;
		// History restores the level's folder array as one field. Compare only
		// folder records in that case, without collecting the level's actors.
		if (Batch.bReconcileFolders)
			for (const auto& Node : Model.GetNodes())
				if (auto* Folder = std::get_if<FGuid>(&Node->Key)) Batch.Folders.insert(*Folder);
		if (Batch.bReconcileFolders || !Batch.Folders.empty())
		{
			for (const auto& Folder : Level.GetActorFolders())
			{
				if (Batch.Folders.empty() && !Batch.bReconcileFolders) break;
				if (!Batch.Folders.erase(Folder.Id) && !Batch.bReconcileFolders) continue;
				auto Input = DescribeFolder(Folder);
				const auto Index = Model.FindIndex(Folder.Id);
				if (Index != FWorldOutlinerHierarchyModel::InvalidNodeIndex)
				{
					const auto& Node = *Model.GetNodes()[Index];
					const auto Parent = Node.Parent == FWorldOutlinerHierarchyModel::InvalidNodeIndex
						? FWorldOutlinerHierarchyModel::LevelRootKey : Model.GetNodes()[Node.Parent]->Key;
					if (Node.Name == Input.Name && Parent == Input.ParentKey) continue;
				}
				Changed.push_back(std::move(Input));
			}
			for (const auto& Id : Batch.Folders)
			{
				if (Model.Contains(Id)) Removed.emplace_back(Id);
			}
		}
		for (const auto& Key : Batch.Actors)
		{
			if (auto* Actor = Key.ResolveObjectPtr(); Actor && Level.ContainsActor(Actor))
				Live.push_back(Key);
			else if (Model.Contains(Key)) Removed.emplace_back(Key);
		}
		if (Removed.empty() && Changed.empty() && Live.empty()) return ERefresh::None;
		// Replay can discover more edits than were explicitly queued.
		if (Removed.size() + Changed.size() + Live.size() > MaxIncrementalItems)
		{
			Rebuild(Level);
			return ERefresh::Full;
		}
		for (const auto& Key : Live) Changed.push_back(Describe(*Key.ResolveObjectPtr()));
		// Compare just the edited slots while indices are stable. No old forest is needed.
		std::vector<std::pair<uint32, uint32>> Before;
		if (!bRestoreExpansion && Removed.empty() && Model.GetFilter().empty())
			for (const auto& Input : Changed) Before.push_back(Model.Position(Input.Key));
		if (Model.ApplyChanges(Removed, Changed))
		{
			for (size_t I = 0; I < Before.size(); ++I)
				if (Before[I] != Model.Position(Changed[I].Key)) return ERefresh::Incremental;
			return Before.empty() ? ERefresh::Incremental : ERefresh::Presentation;
		}
		Rebuild(Level);
		return ERefresh::Full;
	}

	auto FWorldOutlinerHierarchy::SetFilter(std::string_view Filter) -> void
	{
		if (Model.GetFilter() == Filter) return;
		Model.SetFilter(Filter);
		bRestoreExpansion = true;
	}

	auto FWorldOutlinerHierarchy::RequestTreeRefresh(MTreeView<FOutlinerItem>& Tree) -> void
	{
		if (!bRestoreExpansion || bFullRefresh || !PendingOperations.IsEmpty()) return;
		std::vector<FOutlinerItem> Open;
		Open.reserve(Model.GetExpandedKeys().size());
		for (const auto& Key : Model.GetExpandedKeys())
		{
			if (Key == Model.LevelRootKey)
			{
				if (!Roots.empty()) Open.push_back(Roots.front());
			}
			else if (auto Item = Find(Key); Item && !Item->Children.empty()) Open.push_back(std::move(Item));
		}
		Tree.SetExpandedItems(Open);
		bRestoreExpansion = false;
	}

	auto FWorldOutlinerHierarchy::RecordExpansion(const FOutlinerItem& Item, bool Expanded) -> void
	{
		if (IsCurrent() && Model.GetFilter().empty()) Model.SetExpanded(Item->Key, Expanded);
	}

	auto FWorldOutlinerHierarchy::GetChildren(const FOutlinerItem& Item, std::vector<FOutlinerItem>& Out) const -> void
	{
		const auto& Children = Item->Key == Model.LevelRootKey ? Model.GetRootNodeIndices() : Item->Children;
		for (auto Index : Children)
			if (Model.IsNodeVisible(Index)) Out.push_back(Model.GetNodes()[Index]);
	}

	auto FWorldOutlinerHierarchy::GetParent(const FOutlinerItem& Item) const -> FOutlinerItem
	{
		if (Roots.empty() || Item == Roots.front()) return {};
		return Item->Parent == Model.InvalidNodeIndex ? Roots.front() : Model.GetNodes()[Item->Parent];
	}
}
