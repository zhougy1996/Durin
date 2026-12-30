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

	auto FWorldOutlinerHierarchy::Register(FActorKey Key, uint64 PreviousId) -> void
	{
		const uint64 Id = PreviousId ? PreviousId : NextId;
		if (!Ids.try_emplace(Key, Id).second) return;
		Rows.emplace(Id, Key);
		if (!PreviousId) ++NextId;
	}

	auto FWorldOutlinerHierarchy::FindId(const AActor* Actor) const -> uint64
	{
		const auto It = Ids.find(FActorKey(Actor));
		return It == Ids.end() ? 0 : It->second;
	}

	auto FWorldOutlinerHierarchy::Resolve(uint64 Id) const -> AActor*
	{
		const auto It = Rows.find(Id);
		if (It == Rows.end()) return nullptr;
		const auto* Key = std::get_if<FActorKey>(&It->second);
		return Key ? Key->ResolveObjectPtr() : nullptr;
	}

	auto FWorldOutlinerHierarchy::Describe(AActor& Actor) -> FWorldOutlinerHierarchyModel::FInput
	{
		using FKey = FWorldOutlinerHierarchyModel::FKey;
		FKey Parent = FWorldOutlinerHierarchyModel::LevelRootKey;
		if (const auto* Attached = ActorHierarchy::GetParent(Actor))
		{
			Parent = FindId(Attached);
			// An attached actor can outlive removal of its parent from the level.
			if (Parent == FWorldOutlinerHierarchyModel::LevelRootKey) bHasMissingParent = true;
		}
		else if (Actor.GetFolderId().IsValid()) Parent = Actor.GetFolderId();
		return {.Key = FindId(&Actor), .ParentKey = Parent, .Name = Actor.GetActorLabel(),
			.TypeLabel = Actor.GetClass()->GetDisplayName()};
	}

	auto FWorldOutlinerHierarchy::DescribeFolder(const FActorFolder& Folder) -> FWorldOutlinerHierarchyModel::FInput
	{
		using FModel = FWorldOutlinerHierarchyModel;
		const auto [It, Added] = FolderIds.try_emplace(Folder.Id, NextId);
		if (Added) ++NextId;
		Rows.emplace(It->second, Folder.Id);
		const auto Parent = Folder.ParentId.IsValid() ? FModel::FKey{Folder.ParentId} : FModel::LevelRootKey;
		return {.Key = Folder.Id, .ParentKey = Parent, .Name = Folder.Name, .TypeLabel = "Folder"};
	}

	auto FWorldOutlinerHierarchy::Rebuild(DLevel& Level) -> void
	{
		std::vector<FWorldOutlinerHierarchyModel::FInput> Inputs;
		bHasMissingParent = false;
		const auto Count = Level.GetActors().size() + Level.GetActorFolders().size();
		Inputs.reserve(Count);
		Rows.clear();
		Rows.reserve(Count);
		for (const auto& Folder : Level.GetActorFolders()) Inputs.push_back(DescribeFolder(Folder));

		auto Previous = std::exchange(Ids, {});
		Ids.reserve(Level.GetActors().size());
		for (const auto& Actor : Level.GetActors())
		{
			if (!Actor) continue;
			const FActorKey Key(Actor.Get());
			const auto Existing = Previous.find(Key);
			Register(Key, Existing == Previous.end() ? 0 : Existing->second);
		}
		for (const auto& Actor : Level.GetActors())
			if (Actor) Inputs.push_back(Describe(*Actor.Get()));
		Model.Rebuild(Inputs);
		std::erase_if(FolderIds, [this](const auto& Pair) { return !Model.Contains(Pair.first); });
	}

	auto FWorldOutlinerHierarchy::Refresh(DLevel* Level) -> ERefresh
	{
		const TObjectKey<DLevel> Current(Level);
		if (Current != LevelKey)
		{
			LevelKey = Current;
			PendingOperations = {};
			Ids.clear();
			Rows.clear();
			FolderIds.clear();
			LevelId = Level ? NextId++ : 0;
			RevokeSource();
			Model.ResetForLevel();
			bFullRefresh = Level != nullptr;
			if (!Level) return ERefresh::Full;
		}
		if (!Level || (!bFullRefresh && PendingOperations.IsEmpty())) return ERefresh::None;
		const auto Result = Drain(*Level);
		if (Result == ERefresh::Incremental || Result == ERefresh::Full) RevokeSource();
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
			for (const auto& [Id, Row] : FolderIds) Batch.Folders.insert(Id);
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
					const auto& Node = Model.GetNodes()[Index];
					const auto Parent = Node.Parent == FWorldOutlinerHierarchyModel::InvalidNodeIndex
						? FWorldOutlinerHierarchyModel::LevelRootKey : Model.GetNodes()[Node.Parent].Key;
					if (Node.Name == Input.Name && Parent == Input.ParentKey) continue;
				}
				Changed.push_back(std::move(Input));
			}
			for (const auto& Id : Batch.Folders)
			{
				auto It = FolderIds.find(Id);
				if (It == FolderIds.end()) continue;
				Removed.emplace_back(Id);
				Rows.erase(It->second);
				FolderIds.erase(It);
			}
		}
		for (const auto& Key : Batch.Actors)
		{
			if (auto* Actor = Key.ResolveObjectPtr(); Actor && Level.ContainsActor(Actor))
				Live.push_back(Key);
			else if (auto It = Ids.find(Key); It != Ids.end())
			{
				Removed.emplace_back(It->second);
				Rows.erase(It->second);
				Ids.erase(It);
			}
		}
		if (Removed.empty() && Changed.empty() && Live.empty()) return ERefresh::None;
		// Replay can discover more edits than were explicitly queued.
		if (Removed.size() + Changed.size() + Live.size() > MaxIncrementalItems)
		{
			Rebuild(Level);
			return ERefresh::Full;
		}
		// Assign ids deterministically, including when a parent arrives after its children.
		std::ranges::sort(Live);
		for (const auto& Key : Live) Register(Key);
		for (const auto& Key : Live) Changed.push_back(Describe(*Key.ResolveObjectPtr()));
		// Compare just the edited slots while indices are stable. No old forest is needed.
		std::vector<std::pair<uint32, uint32>> Before;
		if (Published && Removed.empty() && Model.GetFilter().empty())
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
		RevokeSource();
	}

	auto FWorldOutlinerHierarchy::RequestTreeRefresh(MTreeView& Tree) -> bool
	{
		if (bFullRefresh || !PendingOperations.IsEmpty()) return false;
		auto Source = GetTreeSource();
		if (!Source) return false;
		if (!bRestoreExpansion && !Tree.IsTreeRefreshPending() && Tree.GetTreeItemsSource() == Source) return true;
		std::vector<FMonaListItemId> Expanded;
		if (LevelId && Model.IsExpanded(FWorldOutlinerHierarchyModel::LevelRootKey)) Expanded.push_back({LevelId});
		if (!Model.GetFilter().empty())
		{
			for (auto Index : Model.GetFilterBranches())
				Expanded.push_back({RowId(Model.GetNodes()[Index].Key)});
		}
		else if (Model.GetExpansionOverrides().size() >= Model.GetNodes().size())
		{
			// Expand-all records leaf intent for future attachments. Only current branches need restoration.
			for (const auto& Node : Model.GetNodes())
				if (!Node.Children.empty() && Model.IsExpanded(Node.Key)) Expanded.push_back({RowId(Node.Key)});
		}
		else
		{
			for (const auto& [Key, Open] : Model.GetExpansionOverrides())
				if (Open && Key != FWorldOutlinerHierarchyModel::LevelRootKey && std::holds_alternative<uint64>(Key))
					Expanded.push_back({RowId(Key)});
			for (const auto& [Folder, Id] : FolderIds)
				if (Model.IsExpanded(Folder)) Expanded.push_back({Id});
		}
		if (!Tree.SetTreeItemsSource(std::move(Source))) return false;
		Tree.SetExpandedItems(std::move(Expanded));
		bRestoreExpansion = false;
		return true;
	}

	auto FWorldOutlinerHierarchy::RecordExpansion(const MTreeView& Tree, uint64 Id, bool Expanded) -> void
	{
		if (!Model.GetFilter().empty() || Tree.IsTreeRefreshPending() || !IsCurrent(Tree.GetTreeItemsSource())) return;
		if (Id == LevelId) Model.SetExpanded(FWorldOutlinerHierarchyModel::LevelRootKey, Expanded);
		else if (const auto It = Rows.find(Id); It != Rows.end())
		{
			if (const auto* Folder = std::get_if<FGuid>(&It->second)) Model.SetExpanded(*Folder, Expanded);
			else Model.SetExpanded(Id, Expanded);
		}
	}

	auto FWorldOutlinerHierarchy::RowId(const FWorldOutlinerHierarchyModel::FKey& Key) const -> uint64
	{
		if (const auto* Folder = std::get_if<FGuid>(&Key)) return FolderIds.at(*Folder);
		return std::get<uint64>(Key);
	}

	auto FWorldOutlinerHierarchy::RevokeSource() -> void
	{
		Provider.reset();
		Published.reset();
	}

	auto FWorldOutlinerHierarchy::ModelIndex(uint64 Id) const -> uint32
	{
		const auto It = Rows.find(Id);
		if (It == Rows.end()) return FWorldOutlinerHierarchyModel::InvalidNodeIndex;
		if (const auto* Folder = std::get_if<FGuid>(&It->second)) return Model.FindIndex(*Folder);
		return Model.FindIndex(Id);
	}

	auto FWorldOutlinerHierarchy::ChildIndices(uint64 Id) const -> std::span<const uint32>
	{
		if (Id == LevelId) return Model.GetRootNodeIndices();
		const auto Index = ModelIndex(Id);
		if (!Model.IsNodeVisible(Index)) return {};
		return Model.GetNodes()[Index].Children;
	}

	auto FWorldOutlinerHierarchy::ItemInfo(uint64 Id) const -> std::optional<FMonaTreeItemsSource::FInfo>
	{
		using FInfo = FMonaTreeItemsSource::FInfo;
		if (Id == LevelId)
		{
			const auto& Roots = Model.GetRootNodeIndices();
			return FInfo{{}, false, std::ranges::any_of(Roots, [this](uint32 I) { return Model.IsNodeVisible(I); })};
		}
		const auto Index = ModelIndex(Id);
		if (!Model.IsNodeVisible(Index)) return {};
		const auto& Node = Model.GetNodes()[Index];
		const auto Parent = Node.Parent == FWorldOutlinerHierarchyModel::InvalidNodeIndex
			? LevelId : RowId(Model.GetNodes()[Node.Parent].Key);
		return FInfo{{Parent}, std::holds_alternative<uint64>(Node.Key), Model.HasVisibleChildren(Index)};
	}

	auto FWorldOutlinerHierarchy::GetTreeSource() -> std::shared_ptr<const FMonaTreeItemsSource>
	{
		if (Published) return Published;
		if (!LevelId) return Published = FMonaTreeItemsSource::Create({});
		// Only this view owns the callbacks. Retained sources cannot extend the model's lifetime.
		auto Access = std::make_shared<FMonaTreeItemsSource::FProvider>();
		Access->OnGetItem = [this](FMonaListItemId Id) { return ItemInfo(Id.Value); };
		Access->OnGetChildren = [this](FMonaListItemId Id, std::vector<FMonaTreeItemsSource::FChild>& Out) {
			for (auto Index : ChildIndices(Id.Value))
			{
				if (!Model.IsNodeVisible(Index)) continue;
				const auto& Node = Model.GetNodes()[Index];
				Out.push_back({{RowId(Node.Key)}, std::holds_alternative<uint64>(Node.Key), Model.HasVisibleChildren(Index)});
			}
		};
		Provider = std::move(Access);
		const FMonaListItemId Root{LevelId};
		Published = FMonaTreeItemsSource::Bind(std::span(&Root, 1), Provider, Model.GetNodes().size() + 1);
		return Published;
	}
}
