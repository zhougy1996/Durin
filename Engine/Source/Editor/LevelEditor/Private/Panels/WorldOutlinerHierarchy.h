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
		auto GetRoots() const -> const std::vector<FOutlinerItem>& { return Roots; }
		auto GetChildren(const FOutlinerItem& Item, std::vector<FOutlinerItem>& Out) const -> void;
		auto GetParent(const FOutlinerItem& Item) const -> FOutlinerItem;
		auto RequestTreeRefresh(MTreeView<FOutlinerItem>& Tree) -> void;
		auto RecordExpansion(const FOutlinerItem& Item, bool Expanded) -> void;
		auto IsCurrent() const -> bool { return !bRestoreExpansion && !bFullRefresh && PendingOperations.IsEmpty(); }
		auto NeedsProjection() const -> bool { return bRestoreExpansion; }
		auto GetModel() const -> const FWorldOutlinerHierarchyModel& { return Model; }
		static auto Resolve(const FOutlinerItem& Item) -> AActor*;
		static auto ResolveFolder(const FOutlinerItem& Item) -> std::optional<FGuid>
		{
			if (!Item) return {};
			if (Item->Key == FWorldOutlinerHierarchyModel::LevelRootKey) return FGuid{};
			if (const auto* Folder = std::get_if<FGuid>(&Item->Key)) return *Folder;
			return {};
		}
		auto Find(const FWorldOutlinerHierarchyModel::FKey& Key) const -> FOutlinerItem
		{
			const auto Index = Model.FindIndex(Key);
			return Index == Model.InvalidNodeIndex ? nullptr : Model.GetNodes()[Index];
		}
		auto FindFolder(FGuid Folder) const -> FOutlinerItem
		{
			return Folder.IsValid() ? Find(Folder) : Roots.empty() ? nullptr : Roots.front();
		}
		auto FindActor(const AActor* Actor) const -> FOutlinerItem;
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
		auto Describe(AActor& Actor) -> FWorldOutlinerHierarchyModel::FInput;
		auto Rebuild(DLevel& Level) -> void;
		auto Drain(DLevel& Level) -> ERefresh;
		FWorldOutlinerHierarchyModel Model;
		TObjectKey<DLevel> LevelKey;
		FDelegateHandle Handle;
		FDelegateHandle FolderHandle;
		bool bFullRefresh = false;
		bool bHasMissingParent = false;
		FPendingOperations PendingOperations;
		bool bRestoreExpansion = true;
		std::vector<FOutlinerItem> Roots;
	};
}
