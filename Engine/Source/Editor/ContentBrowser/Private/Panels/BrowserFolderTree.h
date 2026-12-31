#pragma once

#include "Panels/ContentBrowserModel.h"
#include "Misc/MountPaths.h"
#include "Misc/StringHelper.h"

namespace Durin::ContentBrowser::Private
{
	struct FBrowserFolder
	{
		std::string Path;
		bool Root = false;
		bool Favorite = false;
		bool Hidden = false;
		bool NeedsChildLists = false;
		std::weak_ptr<FBrowserFolder> Parent;
		std::vector<std::shared_ptr<FBrowserFolder>> Children;
	};

	// Physical directories keep their identity across child-list publications.
	// Shortcuts are separate rows and never participate in the path index.
	class FBrowserFolderTree
	{
	public:
		using FFolder = std::shared_ptr<FBrowserFolder>;
		std::vector<FFolder> Roots;
		const FFolder FavoritesGroup = std::make_shared<FBrowserFolder>();

		static auto FolderName(std::string_view Path) -> std::string
		{
			while (Path.ends_with('/')) Path.remove_suffix(1);
			return std::string(Path.substr(Path.rfind('/') + 1));
		}

		auto Find(const std::string& Path) const -> FFolder
		{
			auto It = ByPath.find(Path);
			return It == ByPath.end() ? nullptr : It->second;
		}

		auto DirectoryChanged(const std::string& Path) -> void
		{
			if (Path.empty())
			{
				Reset = true;
				Pending.clear();
				Pending.insert("/");
			}
			else Pending.insert(Path);
		}

		auto ExpansionChanged(const FFolder& Node, bool Open) -> bool
		{
			if (Node == FavoritesGroup) ExpandFavorites = Open;
			else if (Open)
			{
				Expanded.insert(Node->Path);
				LoadChildren(Node);
			}
			else Expanded.erase(Node->Path);
			return !Pending.empty();
		}

		auto ClearExpansion() -> void
		{
			ExpandFavorites = false;
			Expanded.clear();
		}

		auto GetChildren(const FFolder& Node, std::vector<FFolder>& Out) const -> void
		{
			if (!Filter.empty()) return;
			for (const auto& Child : Node->Children)
				if (ShowHidden || !Child->Hidden) Out.push_back(Child);
		}

		auto OpenItems() const -> std::vector<FFolder>
		{
			std::vector<FFolder> Open;
			if (!Filter.empty()) return Open;
			if (ExpandFavorites && !Favorites.empty()) Open.push_back(FavoritesGroup);
			for (const auto& Path : Expanded)
				if (auto Node = Find(Path); Node && !Node->Children.empty()) Open.push_back(Node);
			return Open;
		}

		auto IsFiltered() const -> bool { return !Filter.empty(); }
		auto SetFavorites(const std::vector<std::string>& Saved) -> bool
		{
			if (Saved == Favorites) return false;
			if (Saved.size() > Favorites.size()) ExpandFavorites = true;
			Favorites = Saved;
			FavoritesGroup->Children.clear();
			for (const auto& Path : Favorites)
			{
				auto Node = std::make_shared<FBrowserFolder>();
				Node->Path = Path;
				Node->Favorite = true;
				Node->Parent = FavoritesGroup;
				FavoritesGroup->Children.push_back(std::move(Node));
			}
			return true;
		}

		enum class EChange { None, Refresh, Restore };

		auto Refresh(FContentBrowserModel& Model, std::string_view Query, bool FavoritesChanged,
			const std::string& Reveal, bool Locate) -> EChange
		{
			bool Restore = FavoritesChanged || Filter != Query || ShowHidden != Model.IsShowingHiddenFiles();
			if (!Restore && !Locate && Pending.empty()) return EChange::None;
			if (Filter != Query) Filter = Query;
			if (std::exchange(Reset, false))
			{
				ByPath.clear();
				Mounts.clear();
				Restore = true;
			}
			if (ShowHidden != Model.IsShowingHiddenFiles())
			{
				ShowHidden = Model.IsShowingHiddenFiles();
				if (ShowHidden)
				{
					for (const auto& Node : Mounts)
						if (Node->Hidden) Pending.insert(Node->Path);
					for (const auto& Path : Expanded)
						if (auto Node = Find(Path)) LoadChildren(Node);
				}
			}
			// Navigation may enter a path that has never been opened in this view.
			if (Locate && !Reveal.empty() && !Find(Reveal))
			{
				auto Path = std::filesystem::path(Reveal).parent_path();
				while (!Path.empty() && Path != Path.root_path())
				{
					if (auto Node = Find(Path.generic_string()))
					{
						Pending.insert(Node->Path);
						break;
					}
					Path = Path.parent_path();
				}
			}
			bool Changed = false;
			while (!Pending.empty())
			{
				auto Path = std::move(Pending.extract(Pending.begin()).value());
				auto Parent = Find(Path);
				if (!Parent && Path != "/") continue;
				const auto* Snapshot = Model.GetDirectorySnapshot(Path);
				if (!Snapshot)
				{
					Model.RequestDirectoryChildrenSnapshot(Path);
					continue;
				}
				const bool Reopen = Parent && Parent->Children.empty() && Expanded.contains(Path);
				if (!UpdateBranch(Model, Parent, Snapshot->Children, Reveal)) continue;
				Changed = true;
				if (!Parent || Reopen) Restore = true;
			}
			if (Restore || (Changed && IsFiltered())) ProjectRoots(Model);
			if (Restore) return EChange::Restore;
			return Changed ? EChange::Refresh : EChange::None;
		}

	private:
		auto LoadChildren(const FFolder& Node) -> void
		{
			if (!std::exchange(Node->NeedsChildLists, false)) return;
			for (const auto& Child : Node->Children)
			{
				if (Child->Hidden && !ShowHidden) Node->NeedsChildLists = true;
				else if (Child->Children.empty()) Pending.insert(Child->Path);
			}
		}

		auto UpdateBranch(FContentBrowserModel& Model, const FFolder& Parent,
			const std::vector<std::filesystem::path>& Paths, const std::string& Reveal) -> bool
		{
			auto& Children = Parent ? Parent->Children : Mounts;
			std::vector<FFolder> Next;
			Next.reserve(Paths.size());
			for (const auto& Child : Paths)
			{
				auto Path = FContentBrowserModel::DirectoryKey(Child.generic_string());
				if (Path.empty() || Path == "/") continue;
				auto [It, Added] = ByPath.try_emplace(Path);
				auto& Node = It->second;
				if (Added)
				{
					Node = std::make_shared<FBrowserFolder>();
					Node->Path = std::move(Path);
					Node->Parent = Parent;
					Node->Root = !Parent;
					Node->Hidden = Child.filename().generic_string().starts_with('.');
				}
				else if (Node->Parent.lock() != Parent) continue;
				Next.push_back(Node);
				if (!Added) continue;
				const bool OnPath = Reveal.size() > Node->Path.size() && Reveal.starts_with(Node->Path)
					&& Reveal[Node->Path.size()] == '/';
				if ((ShowHidden || !Node->Hidden) && (!Parent || Expanded.contains(Parent->Path) || Expanded.contains(Node->Path) || OnPath))
					Pending.insert(Node->Path);
				else if (Parent) Parent->NeedsChildLists = true;
			}
			if (!Parent)
			{
				auto Project = std::ranges::find_if(Next, [&](const FFolder& Node) {
					return Model.PhysicalToVirtualDirectory(Node->Path) == FMountPaths::ProjectContentMountRoot;
				});
				if (Project != Next.end()) std::rotate(Next.begin(), Project, std::next(Project));
			}
			if (Children == Next) return false;
			if (!Children.empty())
			{
				std::unordered_set<FFolder> Keep(Next.begin(), Next.end());
				std::vector<FFolder> Removed;
				for (const auto& Node : Children)
					if (!Keep.contains(Node)) Removed.push_back(Node);
				while (!Removed.empty())
				{
					auto Node = std::move(Removed.back());
					Removed.pop_back();
					Expanded.erase(Node->Path);
					ByPath.erase(Node->Path);
					Removed.insert(Removed.end(), Node->Children.begin(), Node->Children.end());
				}
			}
			Children = std::move(Next);
			return true;
		}

		auto ProjectRoots(FContentBrowserModel& Model) -> void
		{
			Roots.clear();
			if (Filter.empty() && !Favorites.empty()) Roots.push_back(FavoritesGroup);
			for (const auto& Mount : Mounts)
				if (ShowHidden || !Mount->Hidden) Roots.push_back(Mount);
			if (Filter.empty()) return;

			// A flat search result borrows nodes without editing the directory links.
			auto Loaded = std::move(Roots);
			Roots.clear();
			for (size_t I = 0; I < Loaded.size(); ++I)
			{
				auto Node = Loaded[I];
				auto Label = Node->Root ? Model.PhysicalToVirtualDirectory(Node->Path) : std::string{};
				if (StringUtils::ContainsInsensitive(FolderName(Label.empty() ? Node->Path : Label), Filter))
					Roots.push_back(Node);
				for (const auto& Child : Node->Children)
					if (ShowHidden || !Child->Hidden) Loaded.push_back(Child);
			}
		}

		std::unordered_map<std::string, FFolder> ByPath;
		std::vector<FFolder> Mounts;
		std::unordered_set<std::string> Pending{"/"};
		std::unordered_set<std::string> Expanded;
		std::vector<std::string> Favorites;
		std::string Filter;
		bool ExpandFavorites = true;
		bool ShowHidden = false;
		bool Reset = false;
	};
}
