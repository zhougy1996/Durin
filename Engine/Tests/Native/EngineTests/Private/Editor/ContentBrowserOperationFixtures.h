#pragma once
#include "CoreMinimal.h"
#include "Editor/ContentBrowserQueryTestSupport.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "FileHelpers.h"
#include "Misc/FeedbackContext.h"
#include "AssetRegistry/Catalog.h"
namespace Durin::ContentBrowser::Private
{
	using namespace ContentStorage;
	class FOperationFixture
	{
	public:
		explicit FOperationFixture(FContentBrowserOperationContext Policy = {}) : Host(std::move(Policy)) {}
		auto SetDiagnosticSink(FFeedbackContext::FMessageSink Sink) -> void { Host.ReportDiagnostic = std::move(Sink); }
	protected:
		auto Report(std::string_view Error) -> void { if (Host.ReportDiagnostic && !Error.empty()) Host.ReportDiagnostic(ELogLevel::Error, Error); }
		auto Bind(FStorageItemFixture Item) -> FContentBrowserItem
		{
			for (const auto& [Path, Package] : CaptureAssetCatalogSnapshot().Assets)
				if ((!Item.PhysicalPath.empty() && std::filesystem::path(Item.PhysicalPath).lexically_normal() == std::filesystem::path(Package.PhysicalPath).lexically_normal()) || (Item.Kind == EContentBrowserItemKind::Asset && Item.PackagePath == Path))
				{
					Item.Kind = EContentBrowserItemKind::Asset;
					Item.PackagePath = Path;
					Item.PhysicalPath = Package.PhysicalPath;
					if (Item.VirtualPath.empty() && !Package.TopLevelAssets.empty()) Item.VirtualPath = Package.TopLevelAssets.front().AssetPath.ToString();
					break;
				}
			return Query.BindContributionsForTesting(Item, Host);
		}
		static auto Describe(const FContentBrowserItem& Item, FStorageItemFixture& Out) -> void
		{
			Out = {};
			if (Item.GetInternalItems().empty()) return;
			Out.Kind=Item.IsFolder() ? EContentBrowserItemKind::Folder : Item.IsRedirector() ? EContentBrowserItemKind::Redirector : Item.IsAsset() ? EContentBrowserItemKind::Asset : EContentBrowserItemKind::File;
			Out.Name = Item.GetItemName();
			Out.VirtualPath = Item.GetVirtualPath();
			Out.PhysicalPath = ItemAttributes::PhysicalPath(Item);
			Out.PackagePath = ItemAttributes::PackagePath(Item);
			Out.AssetClassName = ItemAttributes::String(Item, ContentBrowserItemAttributes::Class);
			Out.Extension = ItemAttributes::String(Item, ContentBrowserItemAttributes::Extension);
		}
		FProviderQueryFixture Query;
		FContentBrowserOperationContext Host;
	};
	class FProviderFolderFixture : public FOperationFixture
	{
	public:
		using FOperationFixture::FOperationFixture;
		auto CanCreateFolder(std::string_view Directory, std::string_view Name, std::string* Error=nullptr) -> bool
		{
			const auto Virtual=FContentMountPaths::PhysicalToVirtualDirectory(Directory); if (Virtual.empty()) { if (Error) *Error="Folders require an automatically scanned content mount."; return false; }
			return Query.FindSourceForTesting(FName("Asset"))->CanCreateFolder((std::filesystem::path(Virtual)/Name).generic_string(),Error);
		}
		auto CreateFolder(std::string_view Directory, std::string_view Name, FStorageItemFixture& Out) -> bool
		{
			Out={}; std::string Error; if (!CanCreateFolder(Directory,Name,&Error)) { Report(Error); return false; }
			FContentBrowserItemDataTemporaryContext Pending;
			const auto Virtual=FContentMountPaths::PhysicalToVirtualDirectory(Directory);
			auto* Source=Query.FindSourceForTesting(FName("Asset"));
			if (!Source->CreateFolder((std::filesystem::path(Virtual)/Name).generic_string(),Pending,Host)) return false;
			FContentBrowserItemData Data; const bool Done=Pending.FinalizeItem(Name,Data); if (Data.GetOwnerDataSource()) Describe(FContentBrowserItem{.InternalItems={std::move(Data)}},Out); return Done;
		}
	};
	class FProviderAssetActionFixture : public FOperationFixture
	{
	public:
		using FOperationFixture::FOperationFixture;
		auto CanDuplicateItem(const FStorageItemFixture& Item) -> bool { return Bind(Item).CanDuplicate(); }
		auto DuplicateItem(const FStorageItemFixture& Item, FStorageItemFixture& Out) -> bool { auto Bound=Bind(Item); FContentBrowserItem New; const bool Done=Bound.Duplicate(New); Describe(New,Out); return Done; }
		auto CopyToFolder(const FStorageItemFixture& Item, std::string_view Directory, FStorageItemFixture& Out) -> bool
		{
			auto Bound=Bind(Item); Out={};
			if (Bound.GetInternalItems().empty()) { Report("No provider contribution to copy."); return false; }
			const auto Virtual=FContentMountPaths::PhysicalToVirtualDirectory(Directory); const auto Result=Bound.Copy(Virtual);
			if (Result)
			{
				const auto Target = (std::filesystem::path(Virtual) / std::filesystem::path(Item.VirtualPath).filename()).generic_string();
				Query.FindSourceForTesting(FName("Asset"))->EnumerateItemsAtPath(Target, [&](FContentBrowserItemData&& New) { Describe(FContentBrowserItem{.InternalItems = {std::move(New)}}, Out); return false; });
			}
			return Result;
		}
		auto FixUpRedirectorsInFolder(std::string_view Path) -> bool { return static_cast<DContentBrowserAssetDataSource*>(Query.FindSourceForTesting(FName("Asset")))->FixUpRedirectorsInFolder(Path,Host); }
	};
	class FProviderSaveFixture : public FOperationFixture
	{
	public:
		using FOperationFixture::FOperationFixture;
		auto CanSaveItem(const FStorageItemFixture& Item, bool Mode=false, std::string* Error=nullptr) -> bool
		{
			auto Bound=Bind(Item); const auto* Data=Bound.GetPrimaryInternalItem(); return Data && Data->GetOwnerDataSource() && Data->GetOwnerDataSource()->CanSaveItem(*Data,Mode==true ? EContentBrowserItemSaveFlags::None : EContentBrowserItemSaveFlags::SaveOnlyIfDirty,Error);
		}
		auto BulkSaveItems(std::span<const FStorageItemFixture> Items, bool Mode=false) -> bool
		{
			FContentBrowserItem Batch; for (const auto& Item : Items) { auto Bound=Bind(Item); Batch.InternalItems.insert(Batch.InternalItems.end(),Bound.InternalItems.begin(),Bound.InternalItems.end()); }
			return Batch.Save(Mode==true ? EContentBrowserItemSaveFlags::None : EContentBrowserItemSaveFlags::SaveOnlyIfDirty);
		}
	};
}
