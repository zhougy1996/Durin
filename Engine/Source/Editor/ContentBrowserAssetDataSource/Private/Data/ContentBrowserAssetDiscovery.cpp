#include "ContentBrowserAssetDataSource.h"
#include "Misc/PackageFilePath.h"
#include "Data/ContentBrowserNativeDescription.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/Package.h"
#include "Asset/RegistryOperations.h"
#include "Misc/MountPaths.h"
#include "Misc/ContentFilesystem.h"
#include "AssetRegistry/ContentChangeScopes.h"
#include "Misc/ContentMountPaths.h"
#include <cwctype>
namespace Durin::ContentBrowser::AssetDataSource::Private
{
	struct FContentBrowserPackageItems
	{
		std::filesystem::path PhysicalDirectory;
		std::vector<FContentBrowserItemData> Items;
	};
	using ContentStorage::Filesystem::NormalizePath;
	// Match the platform's lexical path comparison while retaining the display spelling.
	auto DirectoryKey(const std::filesystem::path& Path) -> std::filesystem::path
	{
#ifdef _WIN32
		auto Key = Path.native();
		std::ranges::transform(Key, Key.begin(), [](wchar_t C) { return static_cast<wchar_t>(std::towlower(C)); });
		return Key;
#else
		return Path;
#endif
	}
	struct FContentBrowserAssetDirectory
	{
		std::filesystem::path PhysicalPath;
		std::unordered_map<FPackagePath, std::shared_ptr<const FContentBrowserPackageItems>> Packages;
		std::unordered_map<std::filesystem::path, std::shared_ptr<FContentBrowserAssetDirectory>> Children;
	};

	// Descend from the owning root so that a retained ancestor protects its entire subtree.
	// Erasing the last package prunes empty directories on the way back up.
	auto UpdateDirectory(auto& Siblings, const std::filesystem::path& Physical,
						 std::filesystem::path::const_iterator Component, const std::filesystem::path& Parent,
						 const FPackagePath& Package, const std::shared_ptr<const FContentBrowserPackageItems>& Rows) -> void
	{
		const auto Name = *Component;
		const auto Current = Parent / Name;
		const auto Key = DirectoryKey(Name);
		auto& Node = Siblings[Key];
		if (!Node)
			Node = std::make_shared<FContentBrowserAssetDirectory>(FContentBrowserAssetDirectory{.PhysicalPath = Current});
		else if (Node.use_count() > 1)
			Node = std::make_shared<FContentBrowserAssetDirectory>(*Node);
		if (++Component != Physical.end())
			UpdateDirectory(Node->Children, Physical, Component, Current, Package, Rows);
		else if (Rows)
			Node->Packages.insert_or_assign(Package, Rows);
		else
			Node->Packages.erase(Package);
		if (Node->Packages.empty() && Node->Children.empty()) Siblings.erase(Key);
	}
	auto FContentBrowserAssetCatalog::FindDirectory(const std::filesystem::path& Physical) const -> std::shared_ptr<const FContentBrowserAssetDirectory>
	{
		const auto* Children = &Roots;
		std::shared_ptr<const FContentBrowserAssetDirectory> Node;
		for (const auto& Name : Physical)
		{
			if (Name.empty()) continue;
			const auto It = Children->find(DirectoryKey(Name));
			if (It == Children->end()) return {};
			Node = It->second;
			Children = &Node->Children;
		}
		return Node;
	}
	auto FContentBrowserAssetCatalog::SetPackage(const FPackagePath& Path, FContentBrowserPackageItems Items) -> void
	{
		const auto Previous = Packages.find(Path);
		if (Previous != Packages.end() && Previous->second->PhysicalDirectory != Items.PhysicalDirectory)
			RemovePackage(Path);
		auto Rows = std::make_shared<const FContentBrowserPackageItems>(std::move(Items));
		UpdateDirectory(Roots, Rows->PhysicalDirectory, Rows->PhysicalDirectory.begin(), {}, Path, Rows);
		Packages.insert_or_assign(Path, std::move(Rows));
	}
	auto FContentBrowserAssetCatalog::RemovePackage(const FPackagePath& Path) -> void
	{
		const auto Package = Packages.find(Path);
		if (Package == Packages.end()) return;
		const auto& Physical = Package->second->PhysicalDirectory;
		UpdateDirectory(Roots, Physical, Physical.begin(), {}, Path, {});
		Packages.erase(Package);
	}
	auto CaptureContentBrowserAssets(const FAssetQuerySnapshot& Query, const DContentBrowserAssetDataSource* Source,
									 FContentBrowserAssetCatalog& Result, const std::unordered_set<FPackagePath>& Changed = {}) -> void
	{
		std::unordered_map<FPackagePath, size_t> PackageAssetCounts;
		if (!Source)
			for (const auto& Entry : Query.Assets) ++PackageAssetCounts[Entry.first.GetPackagePath()];
		std::unordered_map<FPackagePath, FContentBrowserPackageItems> Groups;
		for (const auto& [Path, Asset] : Query.Assets)
		{
			const auto PackagePath = Path.GetPackagePath();
			const auto* Disk = Query.FindPackageExact(PackagePath);
			const auto Resolved = FMountPaths::ResolveAssetPath(PackagePath.GetView());
			if (!Disk && !Resolved)
				continue;
			auto Payload = std::make_shared<FContentBrowserAssetFileItemDataPayload>();
			Payload->Location.PhysicalPath = NormalizePath(Disk ? Disk->PhysicalPath : PackageFiles::Destination(Resolved->PhysicalPath,
				LivePackageExtension(PackagePath)).generic_string());
			Payload->AssetPath = Path;
			Payload->PackagePath = PackagePath;
			Payload->AssetClassName = Asset.AssetClassName;
			Payload->Extension = std::filesystem::path(Payload->Location.PhysicalPath).extension().generic_string();
			Payload->RedirectDestination = Asset.RedirectDestination;
			Payload->bRedirector = Asset.IsRedirector();
			if (Disk)
			{
				Payload->PackageFileSize = Disk->FileSize;
				Payload->BulkFileSize = Disk->BulkSegmentExtent;
				Payload->FileSize = Payload->PackageFileSize + Payload->BulkFileSize;
				Payload->LastWriteTime = Disk->LastWriteTime;
			}
			auto& Group = Groups[PackagePath];
			if (Group.Items.empty()) Group.PhysicalDirectory = std::filesystem::path(Payload->Location.PhysicalPath).parent_path();
			auto Name = Source ? Source->GetAssetDisplayName(Path) : std::string(PackageAssetCounts.at(PackagePath) > 1 ? Path.GetAssetName() : PackagePath.GetPackageName());
			Group.Items.emplace_back(EContentBrowserItemFlags::Type_File | EContentBrowserItemFlags::Category_Asset,
									 Path.ToString(), std::move(Name), std::string{}, std::move(Payload));
		}
		for (const auto& Path : Changed)
			if (!Groups.contains(Path)) Result.RemovePackage(Path);
		for (auto& [Path, Items] : Groups)
			Result.SetPackage(Path, std::move(Items));
	}
	auto CaptureRoots(std::string_view Path) -> std::vector<FContentBrowserNativeItem>
	{
		if (Path != "/")
			return {};
		std::vector<FContentBrowserNativeItem> Roots;
		for (const auto& Mount : ContentStorage::FContentMountPaths::CaptureMounts())
		{
			auto Virtual = Mount.VirtualRoot;
			while (Virtual.size() > 1 && Virtual.back() == '/')
				Virtual.pop_back();
			Roots.push_back({.Kind = EContentBrowserItemKind::Folder,
							 .Name = std::filesystem::path(Virtual).filename().generic_string(),
							 .VirtualPath = std::move(Virtual),
							 .PhysicalPath = Mount.PhysicalRoot});
		}
		return Roots;
	}
	class FAssetCompiledFilter final : public IContentBrowserDataCompiledFilter
	{
	  public:
		using FScope = std::pair<std::shared_ptr<const FContentBrowserAssetDirectory>, std::filesystem::path>;
		std::vector<FScope> Scopes;
		std::vector<FContentBrowserNativeItem> Roots;
		bool Recursive = false;
		auto Capture(const Tasks::FCancellationToken& Cancellation, const FEntryStatusQuery&) const -> FContentBrowserDataCapture override
		{
			FContentBrowserDataCapture Result;
			for (const auto& Root : Roots) Result.Items.push_back(MakeNativeItemDescription(Root));
			using FDirectoryVisit = std::pair<const FContentBrowserAssetDirectory*, std::filesystem::path>;
			std::vector<FDirectoryVisit> Pending;
			for (const auto& [Node, Virtual] : Scopes) Pending.emplace_back(Node.get(), Virtual);
			while (!Pending.empty())
			{
				auto [Node, VirtualPath] = std::move(Pending.back());
				Pending.pop_back();
				for (const auto& [Path, Package] : Node->Packages)
				{
					for (const auto& Item : Package->Items)
					{
						if (Cancellation.IsCanceled()) return Result;
						Result.Items.push_back(Item);
					}
				}
				for (const auto& [Name, Child] : Node->Children)
				{
					if (Cancellation.IsCanceled()) return Result;
					const auto& Folder = Child->PhysicalPath;
					const auto VirtualFolder = VirtualPath / Folder.filename();
					Result.Items.push_back(MakeNativeItemDescription({
						.Kind = EContentBrowserItemKind::Folder, .Name = Folder.filename().generic_string(),
						.VirtualPath = VirtualFolder.generic_string(),
						.PhysicalPath = Folder.generic_string()}));
					if (Recursive) Pending.emplace_back(Child.get(), VirtualFolder);
				}
			}
			return Result;
		}
	};
}
namespace Durin
{
	using namespace ContentBrowser;
	using namespace ContentBrowser::AssetDataSource::Private;
	auto DContentBrowserAssetDataSource::ClearCachedFilterData() const -> void
	{
		DiscoveryCatalog.reset();
		PendingDiscoveryPackages.clear();
		if (!IsActive()) ModifiedAssets.clear();
	}
	auto DContentBrowserAssetDataSource::GetAssetDisplayName(const FTopLevelAssetPath& Path) const -> std::string
	{
		const auto It = PackageAssets.find(Path.GetPackagePath());
		return It != PackageAssets.end() && It->second.size() > 1
			? std::string(Path.GetAssetName()) : std::string(Path.GetPackagePath().GetPackageName());
	}
	auto DContentBrowserAssetDataSource::DoesItemPassFilter(const FContentBrowserItemData& Item, const FContentBrowserDataCompiledFilter& Filter) const -> bool
	{
		if (!Super::DoesItemPassFilter(Item, Filter)) return false;
		if (Item.GetItemType() != EContentBrowserItemFlags::Type_Folder) return true;
		const auto Path = Item.GetItemDataKey().GetVirtualPath();
		if (AssetFolderCounts.contains(Path)) return true;
		return std::ranges::any_of(ContentStorage::FContentMountPaths::CaptureMounts(), [&](const auto& Mount) {
			return FContentBrowserItemDataKey(EContentBrowserItemFlags::Type_Folder, Mount.VirtualRoot).GetVirtualPath() == Path;
		});
	}
	auto DContentBrowserAssetDataSource::CompileFilter(std::string_view Path, const FContentBrowserDataFilter& Filter,
													   FContentBrowserDataCompiledFilter& Out) const -> void
	{
		Super::CompileFilter(Path, Filter, Out);
		if (!IsActive())
			return;
		const bool bChangesDelivered = FlushAssetQueryChanges();
		if (!IsActive()) return;
		std::shared_ptr<FContentBrowserAssetCatalog> Catalog;
		if (bChangesDelivered)
		{
			while (DiscoveryCatalog && !PendingDiscoveryPackages.empty())
			{
				const auto Paths = std::exchange(PendingDiscoveryPackages, {});
				const auto Query = CaptureAssetQuerySnapshotForPackages(Paths);
				if (!IsActive()) return;
				// Synchronization can deliver a full refresh or enqueue more package changes.
				if (!DiscoveryCatalog) break;
				CaptureContentBrowserAssets(Query, this, *DiscoveryCatalog, Paths);
			}
			if (!DiscoveryCatalog)
			{
				const auto Query = CaptureAssetQuerySnapshot();
				if (!IsActive()) return;
				Catalog = std::make_shared<FContentBrowserAssetCatalog>();
				CaptureContentBrowserAssets(Query, this, *Catalog);
				DiscoveryCatalog = Catalog;
			}
			Catalog = DiscoveryCatalog;
		}
		else
		{
			// A listener can open a directory before this source receives the batch.
			Catalog = std::make_shared<FContentBrowserAssetCatalog>();
			CaptureContentBrowserAssets(CaptureAssetQuerySnapshot(), nullptr, *Catalog);
		}
		auto Data = std::make_shared<FAssetCompiledFilter>();
		Data->Roots = CaptureRoots(Path);
		Data->Recursive = Filter.bRecursive;
		auto AddScope = [&](const std::string& Physical, std::string_view Virtual) {
			if (auto Node = Catalog->FindDirectory(Physical)) Data->Scopes.emplace_back(std::move(Node), Virtual);
		};
		if (Path != "/")
			AddScope(ContentStorage::FContentMountPaths::VirtualToPhysical(Path), Path);
		else if (Filter.bRecursive)
			for (const auto& Root : Data->Roots) AddScope(Root.PhysicalPath, Root.VirtualPath);
		Out.CompiledFilters[this] = std::move(Data);
	}

} // namespace Durin
