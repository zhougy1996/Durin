#pragma once

#include "DObject/ObjectKey.h"
#include "EditorSupportDelegates.h"
#include "Panels/WorldOutlinerHierarchyModel.h"
#include "Widgets/MTreeView.h"

namespace Durin { struct FActorFolder; }

namespace Durin::LevelEditor
{
	// Game-thread source for one view. Events never mutate rows during traversal.
	class FWorldOutlinerHierarchy
	{
	public:
		enum class ERefresh { None, Presentation, Incremental, Full };
		FWorldOutlinerHierarchy();
		~FWorldOutlinerHierarchy();
		FWorldOutlinerHierarchy(const FWorldOutlinerHierarchy&) = delete;
		auto operator=(const FWorldOutlinerHierarchy&) -> FWorldOutlinerHierarchy& = delete;

		auto Refresh(DLevel* Level) -> ERefresh;
		auto SetFilter(std::string_view Filter) -> void;
		auto SetExpanded(const FWorldOutlinerHierarchyModel::FKey& Key, bool Expanded) -> void { Model.SetExpanded(Key, Expanded); bRestoreExpansion = true; }
		auto SetAllExpanded(bool Expanded) -> void { Model.SetAllExpanded(Expanded); bRestoreExpansion = true; }
		auto GetTreeSource() -> std::shared_ptr<const FMonaTreeItemsSource>;
		auto RequestTreeRefresh(MTreeView& Tree) -> bool;
		auto RecordExpansion(const MTreeView& Tree, uint64 Id, bool Expanded) -> void;
		auto IsCurrent(const std::shared_ptr<const FMonaTreeItemsSource>& Source) const -> bool
		{
			return Source && Source == Published && !bFullRefresh && PendingOperations.IsEmpty();
		}
		auto GetModel() const -> const FWorldOutlinerHierarchyModel& { return Model; }
		auto Resolve(uint64 Id) const -> AActor*;
		// An invalid GUID denotes the level root. Actor and retired IDs have no folder destination.
		auto ResolveFolder(uint64 Id) const -> std::optional<FGuid>
		{
			if (Id && Id == LevelId) return FGuid{};
			const auto It = Rows.find(Id);
			if (It != Rows.end())
				if (const auto* Folder = std::get_if<FGuid>(&It->second)) return *Folder;
			return {};
		}
		auto FindFolderId(FGuid Folder) const -> uint64
		{
			if (!Folder.IsValid()) return LevelId;
			const auto It = FolderIds.find(Folder);
			return It == FolderIds.end() ? 0 : It->second;
		}
		auto FindId(const AActor* Actor) const -> uint64;
		auto GetLevelKey() const -> TObjectKey<DLevel> { return LevelKey; }

	private:
		using FActorKey = TObjectKey<AActor>;
		static constexpr size_t MaxIncrementalItems = 256;
		struct FPendingOperations
		{
			std::unordered_set<FActorKey> Actors;
			std::unordered_set<FGuid> Folders;
			bool bReconcileFolders = false;
			auto IsEmpty() const -> bool { return Actors.empty() && Folders.empty() && !bReconcileFolders; }
		};

		auto CheckBatchSize() -> void;
		auto DescribeFolder(const FActorFolder& Folder) -> FWorldOutlinerHierarchyModel::FInput;
		auto Register(FActorKey Key, uint64 PreviousId = 0) -> void;
		auto Describe(AActor& Actor) -> FWorldOutlinerHierarchyModel::FInput;
		auto Rebuild(DLevel& Level) -> void;
		auto Drain(DLevel& Level) -> ERefresh;
		auto RowId(const FWorldOutlinerHierarchyModel::FKey& Key) const -> uint64;
		auto ModelIndex(uint64 Id) const -> uint32;
		auto ChildIndices(uint64 Id) const -> std::span<const uint32>;
		auto ItemInfo(uint64 Id) const -> std::optional<FMonaTreeItemsSource::FInfo>;
		auto RevokeSource() -> void;

		FWorldOutlinerHierarchyModel Model;
		TObjectKey<DLevel> LevelKey;
		FDelegateHandle Handle;
		FDelegateHandle FolderHandle;
		bool bFullRefresh = false;
		bool bHasMissingParent = false;
		FPendingOperations PendingOperations;
		std::unordered_map<FActorKey, uint64> Ids;
		std::unordered_map<uint64, std::variant<FActorKey, FGuid>> Rows;
		bool bRestoreExpansion = true;
		std::unordered_map<FGuid, uint64> FolderIds;
		uint64 LevelId = 0;
		uint64 NextId = 1;
		std::shared_ptr<const FMonaTreeItemsSource::FProvider> Provider;
		std::shared_ptr<const FMonaTreeItemsSource> Published;
	};
}
