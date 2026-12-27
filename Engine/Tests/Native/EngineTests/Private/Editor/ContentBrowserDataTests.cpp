#include "NativeTaskEnvironment.h"
#include "Misc/PackageWriter.h"
#include "ObjectTools.h"
#include "Tasks/TaskScheduler.h"
#include "Misc/FeedbackContext.h"
#include "ContentBrowserAssetProviderSubsystem.h"
#include "ContentBrowserFileProviderSubsystem.h"
#include "Editor/ContentBrowserStorageFixture.h"
#include "BulkPackageTestSupport.h"
#include "DObject/PackageBulkStorage.h"
#include "ContentBrowserDataSubsystem.h"
#include "ContentBrowserAssetDataSource.h"
#include "ContentBrowserFileDataSource.h"
#include "Editor/EditorEngine.h"
#include "Editor/EditorEngineTestSupport.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/FileHelper.h"
#include "AssetTools/IAssetTools.h"
#include "AssetTools/ContentMutation.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Redirector.h"
#include "Asset/Load.h"
#include "PackageTools.h"
#include <gtest/gtest.h>

namespace Durin
{
	struct FContentBrowserAssetSourceTestAccess
	{
		static auto CachedPackage(const DContentBrowserAssetDataSource& Source, const FPackagePath& Path) { return Source.DiscoveryCatalog->Packages.at(Path); }
	};
	class FProbeContentSource : public DContentBrowserDataSource
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FProbeContentSource, DContentBrowserDataSource, FProbeContentSource::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FProbeContentSource)
	public:
		explicit FProbeContentSource(const FObjectInitializer& I = FObjectInitializer::Get())
			: Super(I)
		{
		}
		mutable int MetadataReads = 0;
		FPrimaryAssetId PrimaryId;
		auto GetPrimaryAssetId() const -> FPrimaryAssetId override
		{
			++MetadataReads;
			return PrimaryId;
		}
		int Copies = 0;
		int CreatedFolders = 0;
		auto CanCreateFolder(std::string_view Path, std::string*) const -> bool override
		{
			return IsActive() && Path.starts_with("/ProbeFolders/");
		}
		auto CreateFolder(std::string_view Path, ContentBrowser::FContentBrowserItemDataTemporaryContext& Out, const ContentBrowser::FContentBrowserOperationContext&) -> bool override
		{
			using namespace ContentBrowser;
			if (!CanCreateFolder(Path, nullptr)) return false;
			FContentBrowserItemData Item(*this, EContentBrowserItemFlags::Type_Folder | EContentBrowserItemFlags::Temporary_Creation, std::string(Path), "", "", {});
			auto Validate = [Item](std::string_view Name, std::string*) {
				return Item.GetOwnerDataSource() && !Name.empty() && Name != "." && Name != ".." && Name.find_first_of("/\\") == std::string_view::npos;
			};
			Out = {Item, Validate, [Item, Validate](std::string_view Name, FContentBrowserItemData& Result) {
				if (!Validate(Name, nullptr)) return false;
				auto* Source = static_cast<FProbeContentSource*>(Item.GetOwnerDataSource());
				Result = FContentBrowserItemData(*Source, EContentBrowserItemFlags::Type_Folder, "/ProbeFolders/" + std::string(Name), "", "", {});
				++Source->CreatedFolders;
				return true;
			}};
			return true;
		}
		std::function<void()> BeforeAttribute;
		auto GetItemAttribute(const ContentBrowser::FContentBrowserItemData& Item, bool IncludeMetaData, std::string_view Key, ContentBrowser::FContentBrowserItemDataAttributeValue& Out) const -> bool override
		{
			Out={};
			if (Item.GetOwnerDataSource()!=this) return false;
			if (BeforeAttribute) BeforeAttribute();
			if (Key=="ProbeCounter") Out=ContentBrowser::FContentBrowserItemDataAttributeValue(std::numeric_limits<uint64>::max()-1);
			else if (Key==ContentBrowser::ContentBrowserItemAttributes::ItemTypeDisplayName) Out=ContentBrowser::FContentBrowserItemDataAttributeValue("Memory object");
			else return false;
			if (IncludeMetaData) Out.SetMetaData({.DisplayName="Counter"});
			return true;
		}
		auto GetItemAttributes(const ContentBrowser::FContentBrowserItemData& Item, bool IncludeMetaData, ContentBrowser::FContentBrowserItemDataAttributeValues& Out) const -> bool override
		{
			Out.clear();
			ContentBrowser::FContentBrowserItemDataAttributeValue Value;
			if (!GetItemAttribute(Item, IncludeMetaData, "ProbeCounter", Value)) return false;
			Out.emplace("ProbeCounter", std::move(Value)); return true;
		}
		bool bEditable = false;
		int Edits = 0;
		int Duplications = 0;
		auto CanEditItem(const ContentBrowser::FContentBrowserItemData& Item, std::string*) const -> bool override { return bEditable && Item.GetOwnerDataSource() == this; }
		auto CanDuplicateItem(const ContentBrowser::FContentBrowserItemData& Item, std::string*) const -> bool override { return bEditable && Item.GetOwnerDataSource() == this; }
		auto EditItem(const ContentBrowser::FContentBrowserItemData& Item) -> bool override { ++Edits; return bEditable && Item.GetOwnerDataSource() == this; }
		auto DuplicateItem(const ContentBrowser::FContentBrowserItemData& Item, ContentBrowser::FContentBrowserItemData& Out) -> bool override
		{
			++Duplications;
			if (!bEditable || Item.GetOwnerDataSource() != this) return false;
			Out = ContentBrowser::FContentBrowserItemData(*this, ContentBrowser::EContentBrowserItemFlags::Type_File, Item.GetVirtualPath() + "_Copy", "", "", {});
			return true;
		}
		int Saves = 0;
		std::function<void()> BeforeSave;
		auto CanSaveItem(const ContentBrowser::FContentBrowserItemData& Item, ContentBrowser::EContentBrowserItemSaveFlags, std::string*) const -> bool override { return Item.GetOwnerDataSource() == this; }
		auto SaveItem(const ContentBrowser::FContentBrowserItemData& Item, ContentBrowser::EContentBrowserItemSaveFlags) -> bool override
		{
			++Saves;
			if (BeforeSave) BeforeSave();
			return Item.GetOwnerDataSource() == this;
		}
		std::string Name = "Probe";
		std::string ItemPath = "/Probe/Item";
		ContentBrowser::EContentBrowserItemKind Kind = ContentBrowser::EContentBrowserItemKind::File;
		int Ticks = 0;
		auto Tick(float) -> void override { ++Ticks; }
		auto GetDataSourceName() const -> FName override { return FName(Name); }
		auto CanCopyItem(const ContentBrowser::FContentBrowserItemData& Item, std::string_view Destination, std::string*) const -> bool override
		{
			CapabilityDestinations.emplace_back(Destination);
			if (BeforeCopyCheck) BeforeCopyCheck();
			return Item.GetOwnerDataSource() == this;
		}
		mutable std::vector<std::string> CapabilityDestinations;
		std::function<void()> BeforeCopyCheck;
		std::string LastCopyDestination;
		bool UseSingleItemCopy = false;
		int SingleCopies = 0;
		auto CopyItem(const ContentBrowser::FContentBrowserItemData& Item, std::string_view Destination) -> bool override
		{
			++SingleCopies; LastCopyDestination = Destination;
			return Item.GetOwnerDataSource() == this;
		}
		auto BulkCopyItems(std::span<const ContentBrowser::FContentBrowserItemData> Items, std::string_view Destination) -> bool override
		{
			LastCopyDestination = Destination;
			if (UseSingleItemCopy) return Super::BulkCopyItems(Items, Destination);
			++Copies;
			return !Items.empty();
		}


		auto EnumerateItemsMatchingFilter(const ContentBrowser::FContentBrowserDataCompiledFilter&, const std::function<bool(ContentBrowser::FContentBrowserItemData&&)>& Callback) -> void override
		{
			Callback(ContentBrowser::FContentBrowserItemData(*this, Kind == ContentBrowser::EContentBrowserItemKind::Folder ? ContentBrowser::EContentBrowserItemFlags::Type_Folder : ContentBrowser::EContentBrowserItemFlags::Type_File, ItemPath, "", "", nullptr));
		}
	};
	auto FProbeContentSource::GetPrivateStaticClass() -> DClass*
	{
		static DClass* Class = nullptr;
		if (!Class) GetPrivateStaticClassBody("", "FProbeContentSource", Class, nullptr, sizeof(FProbeContentSource), alignof(FProbeContentSource), EClassFlags::None, InternalConstructor<FProbeContentSource>, &DContentBrowserDataSource::StaticClass);
		return Class;
	}
} // namespace Durin
namespace
{
	using namespace Durin;
	using namespace Durin::ContentBrowser;
	class FNamedAssetSource final : public DContentBrowserAssetDataSource
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FNamedAssetSource, DContentBrowserAssetDataSource, FNamedAssetSource::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FNamedAssetSource)
	public:
		explicit FNamedAssetSource(const FObjectInitializer& I) : Super(I) {}
		auto GetDataSourceName() const -> FName override { return FName("Packages"); }
		mutable int CompileCount = 0;
		auto CompileFilter(std::string_view Path, const FContentBrowserDataFilter& Filter, FContentBrowserDataCompiledFilter& Out) const -> void override
		{
			++CompileCount;
			Super::CompileFilter(Path, Filter, Out);
		}
	};
	auto FNamedAssetSource::GetPrivateStaticClass() -> DClass*
	{
		static DClass* Class = nullptr;
		if (!Class) GetPrivateStaticClassBody("", "FNamedAssetSource", Class, nullptr, sizeof(FNamedAssetSource), alignof(FNamedAssetSource), EClassFlags::None, InternalConstructor<FNamedAssetSource>, &DContentBrowserAssetDataSource::StaticClass);
		return Class;
	}
	class FNamedFileSource final : public DContentBrowserFileDataSource
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FNamedFileSource, DContentBrowserFileDataSource, FNamedFileSource::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FNamedFileSource)
	public:
		explicit FNamedFileSource(const FObjectInitializer& I) : Super(I) {}
		auto GetDataSourceName() const -> FName override { return FName("LooseFiles"); }
		mutable int CompileCount = 0;
		auto CompileFilter(std::string_view Path, const FContentBrowserDataFilter& Filter, FContentBrowserDataCompiledFilter& Out) const -> void override
		{
			++CompileCount;
			Super::CompileFilter(Path, Filter, Out);
		}
		int BulkCalls = 0;
		auto BulkCopyItems(std::span<const ContentBrowser::FContentBrowserItemData> Items, std::string_view Destination) -> bool override
		{ ++BulkCalls; return Super::BulkCopyItems(Items, Destination); }

	};
	auto FNamedFileSource::GetPrivateStaticClass() -> DClass*
	{
		static DClass* Class = nullptr;
		if (!Class) GetPrivateStaticClassBody("", "FNamedFileSource", Class, nullptr, sizeof(FNamedFileSource), alignof(FNamedFileSource), EClassFlags::None, InternalConstructor<FNamedFileSource>, &DContentBrowserFileDataSource::StaticClass);
		return Class;
	}
	class FContentBrowserDataTests : public Testing::TTaskTest<2, true>
	{
	protected:
		TStrongObjectPtr<DEditorEngine> Editor;
		DContentBrowserDataSubsystem* Data = nullptr;
		std::vector<FContentBrowserItemDataUpdate> PublishedUpdates;
		std::unique_ptr<Testing::FScopedMountRegistryFixture> Mounts;
		std::vector<TStrongObjectPtr<DContentBrowserDataSource>> Extras;
		std::filesystem::path Root;
		auto SetUp() -> void override
		{
			Testing::InitializeDObjectSystemForTests();
			ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return true; });
			for (auto Name : {"ContentBrowserData", "ContentBrowserAssetDataSource", "ContentBrowserFileDataSource"}) FModuleManager::Get().LoadModuleChecked(Name);
			Editor = TStrongObjectPtr<DEditorEngine>(NewObject<DEditorEngine>());
			FEditorEngineTestAccess::StartEditor(*Editor);
			Data = Editor->GetEditorSubsystem<DContentBrowserDataSubsystem>();
			ASSERT_NE(nullptr, Data);
			Data->OnItemDataUpdated().AddLambda([this](auto Updates) { PublishedUpdates.assign(Updates.begin(), Updates.end()); });
			EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded(FName("ContentBrowser")));
			Root = Testing::GetTestWorkDirectory() / "BrowserProviders" / testing::UnitTest::GetInstance()->current_test_info()->name();
			std::error_code Error;
			Testing::RemoveTestWorkDirectory(Root, Error);
			std::filesystem::create_directories(Root / "Sub");
			std::filesystem::create_directories(Root / "Target");
			std::ofstream(Root / "source.txt") << "original";
			Mounts = std::make_unique<Testing::FScopedMountRegistryFixture>();
			Testing::RegisterMountPointForTests("/ProviderTests/", Root.generic_string() + "/");
		}
		auto TearDown() -> void override
		{
			ObjectTools::SetDeletePrompt({});
			for (const auto& Source : Extras)
				Source->Shutdown();
			if (Editor.Get()) Editor->PreExit();
			Data = nullptr;
			Extras.clear();
			Editor.Reset();
			// The next test reuses the mount names with a different directory.
			// Unload live assets and redirectors while their destinations still resolve.
			std::vector<DPackage*> Packages;
			for (auto* Package : GetLiveAssetPackages())
			{
				const auto& Path = Package->GetPackagePath();
				if (Path.starts_with("/ProviderTests/") || Path.starts_with("/OtherProviderTests/"))
					Packages.push_back(Package);
			}
			if (!Packages.empty())
			{
				std::string Errors;
				EXPECT_TRUE(DPackageTools::UnloadPackages(Packages, Errors, true)) << Errors;
			}
			Mounts.reset();
		}
		auto Enumerate() -> std::vector<FContentBrowserItem>
		{
			std::vector<FContentBrowserItem> Items;
			Data->EnumerateItemsUnderPath("/ProviderTests/", {}, [&](FContentBrowserItem&& Item) { Items.push_back(std::move(Item)); return true; });
			return Items;
		}
		static auto CreateTestAsset(std::string_view Path) -> DObject*
		{
			FScopedFeedbackContext Scope(FFeedbackContext::Get());
			const auto Slash = Path.find_last_of('/');
			return IAssetTools::Get().CreateAsset(Path.substr(Slash + 1), Path.substr(0, Slash), DObject::StaticClass(), nullptr);
		}

		template<typename T>
		static auto Attribute(const FContentBrowserItem& Item, std::string_view Key) -> std::optional<T>
		{
			FContentBrowserItemDataAttributeValue Value;
			if (!Item.GetItemAttribute(Key, Value)) return std::nullopt;
			if (const auto* Typed = Value.GetValue<T>()) return *Typed;
			ADD_FAILURE() << "Unexpected attribute type for " << Key;
			return std::nullopt;
		}

		auto DirectoryDestinations(const FTopLevelAssetPath& Export) -> std::vector<std::string>
		{
			std::vector<std::string> Rows;
			for (const auto& Item : Enumerate())
			{
				if (Item.GetVirtualPath() != Export.ToString()) continue;
				const auto Destination = Attribute<std::string>(Item, ContentBrowserItemAttributes::RedirectDestination);
				EXPECT_TRUE(Destination.has_value());
				if (Destination) Rows.push_back(*Destination);
			}
			return Rows;
		}

		auto ItemAt(std::string_view Path, const FContentBrowserOperationContext& Host = {}) -> FContentBrowserItem
		{
			FContentBrowserItem Result;
			Data->EnumerateItemsAtPath(Path, [&](FContentBrowserItem&& Item) {
				Result = std::move(Item);
				return false;
			}, Host);
			EXPECT_NE(Result.GetPrimaryInternalItem(), nullptr) << Path;
			return Result;
		}

		auto File() -> FContentBrowserItemData
		{
			const auto Item = ItemAt("/ProviderTests/source.txt");
			const auto* FileData = Item.GetPrimaryInternalItem();
			return FileData ? *FileData : FContentBrowserItemData{};
		}

		auto ItemsAt(std::initializer_list<std::string_view> Paths, const FContentBrowserOperationContext& Host = {})
			-> std::vector<FContentBrowserItemData>
		{
			std::vector<FContentBrowserItemData> Items;
			for (const auto Path : Paths)
			{
				const auto Item = ItemAt(Path, Host);
				Items.insert(Items.end(), Item.InternalItems.begin(), Item.InternalItems.end());
			}
			return Items;
		}
	};

	TEST_F(FContentBrowserDataTests, DuplicateKeepsDirtyOutputWhenNotificationWithdrawsProvider)
	{
		auto* Asset = CreateTestAsset("/ProviderTests/Original");
		ASSERT_NE(Asset, nullptr);
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		std::ofstream(Root / "Original1.dasset") << "occupied";
		int Notifications = 0;
		FContentChangeBatch Published;
		const auto Item = ItemAt(Asset->GetObjectPath(), {.NotifyContentMutation = [&](FContentChangeBatch Batch) {
			++Notifications;
			Published = std::move(Batch);
			EXPECT_TRUE(Data->DeactivateDataSource(FName("Asset")));
		}});
		ASSERT_TRUE(Item.CanDuplicate());
		ASSERT_NE(Item.GetPrimaryInternalItem(), nullptr);
		auto* Owner = Item.GetPrimaryInternalItem()->GetOwnerDataSource();
		FContentBrowserItem Copy;
		ASSERT_TRUE(Item.Duplicate(Copy));
		ASSERT_NE(Copy.GetPrimaryInternalItem(), nullptr);
		EXPECT_EQ(Copy.GetPrimaryInternalItem()->GetOwnerDataSource(), Owner);
		EXPECT_EQ(Copy.GetVirtualPath(), "/ProviderTests/Original2.Original2");
		EXPECT_EQ(Notifications, 1);
		ASSERT_EQ(Published.Changes.size(), 1u);
		EXPECT_EQ(Published.Changes.front().NewAssetPath, Copy.GetVirtualPath());
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Original2", Path));
		ASSERT_NE(FindResidentPackage(Path), nullptr);
		EXPECT_TRUE(FindResidentPackage(Path)->IsDirty());
		EXPECT_FALSE(std::filesystem::exists(Root / "Original2.dasset"));
	}

	TEST_F(FContentBrowserDataTests, UnsavedRenameReturnsLiveIdentityAndIdentityOperationsStaySilent)
	{
		auto* Asset = CreateTestAsset("/ProviderTests/Unsaved");
		ASSERT_NE(Asset, nullptr);
		std::vector<FContentChangeBatch> Batches;
		const auto Item = ItemAt(Asset->GetObjectPath(), {.NotifyContentMutation = [&](FContentChangeBatch Batch) {
			Batches.push_back(std::move(Batch));
		}});
		EXPECT_TRUE(Item.CanMove("/ProviderTests/Target"));
		EXPECT_FALSE(Item.Move("/ProviderTests"));
		FContentBrowserItem Renamed;
		ASSERT_TRUE(Item.Rename("Unsaved", Renamed));
		EXPECT_EQ(Renamed.GetVirtualPath(), Asset->GetObjectPath());
		EXPECT_TRUE(Batches.empty());
		ASSERT_TRUE(Item.CanRename("Changed"));
		ASSERT_TRUE(Item.Rename("Changed", Renamed));
		EXPECT_EQ(Renamed.GetVirtualPath(), "/ProviderTests/Changed.Changed");
		EXPECT_EQ(Renamed.GetVirtualPath(), Asset->GetObjectPath());
		ASSERT_EQ(Batches.size(), 1u);
		ASSERT_EQ(Batches.front().Changes.size(), 1u);
		EXPECT_EQ(Batches.front().Changes.front().NewAssetPath, Renamed.GetVirtualPath());
	}

	TEST_F(FContentBrowserDataTests, RenameResultSupportsCaseOnlyFollowupWithoutMovingSibling)
	{
		auto* Asset = CreateTestAsset("/ProviderTests/MultiRename");
		ASSERT_NE(Asset, nullptr);
		auto* Sibling = NewObject<DObject>(Asset->GetPackage(), "Sibling", EObjectFlags::Public | EObjectFlags::Standalone);
		ASSERT_NE(Sibling, nullptr);
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto SiblingPath = Sibling->GetObjectPath();
		FContentBrowserItem Renamed, Lowercase;
		ASSERT_TRUE(ItemAt(Asset->GetObjectPath()).Rename("Chosen", Renamed));
		std::string Reason;
		ASSERT_TRUE(Renamed.CanRename("chosen", &Reason)) << Reason;
		ASSERT_TRUE(Renamed.Rename("chosen", Lowercase));
		EXPECT_EQ(Lowercase.GetVirtualPath(), "/ProviderTests/chosen.chosen");
		EXPECT_EQ(Asset->GetObjectPath(), Lowercase.GetVirtualPath());
		EXPECT_EQ(Sibling->GetObjectPath(), SiblingPath);
		EXPECT_TRUE(std::ranges::any_of(std::filesystem::directory_iterator(Root), [](const auto& Entry) {
			return Entry.path().filename().generic_string() == "chosen.dasset";
		}));
	}

	TEST_F(FContentBrowserDataTests, CrossMountMoveBatchesAssetsAndLeavesOrdinaryFileInPlace)
	{
		Testing::RegisterMountPointForTests("/OtherProviderTests/", (Root / "Target").generic_string() + "/");
		auto* First = CreateTestAsset("/ProviderTests/MoveFirst");
		auto* Second = CreateTestAsset("/ProviderTests/MoveSecond");
		ASSERT_NE(First, nullptr);
		ASSERT_NE(Second, nullptr);
		ASSERT_TRUE(SavePackage(First->GetPackage()));
		ASSERT_TRUE(SavePackage(Second->GetPackage()));
		const auto Items = ItemsAt({First->GetObjectPath(), Second->GetObjectPath()});
		const auto FileItem = ItemAt("/ProviderTests/source.txt");
		EXPECT_FALSE(FileItem.CanMove("/OtherProviderTests"));
		EXPECT_FALSE(FileItem.Move("/OtherProviderTests"));
		EXPECT_TRUE(std::filesystem::exists(Root / "source.txt"));
		int Batches = 0;
		auto& PostRename = IAssetTools::Get().OnAssetPostRename();
		const auto Handle = PostRename.AddLambda([&](std::span<const FAssetRenameData> Batch) {
			++Batches;
			EXPECT_EQ(Batch.size(), 2u);
		});
		const bool Moved = Data->BulkMoveItems(Items, "/OtherProviderTests");
		PostRename.Remove(Handle);
		ASSERT_TRUE(Moved);
		EXPECT_EQ(Batches, 1);
		EXPECT_EQ(First->GetObjectPath(), "/OtherProviderTests/MoveFirst.MoveFirst");
		EXPECT_EQ(Second->GetObjectPath(), "/OtherProviderTests/MoveSecond.MoveSecond");
	}

	TEST_F(FContentBrowserDataTests, MixedMovePublishesEachProvidersCommittedDestination)
	{
		auto* Asset = CreateTestAsset("/ProviderTests/SharedMove");
		ASSERT_NE(Asset, nullptr);
		Asset->Rename("AssetObject");
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		std::vector<std::string> Destinations;
		const auto Items = ItemsAt({Asset->GetObjectPath(), "/ProviderTests/source.txt"},
			{.NotifyContentMutation = [&](FContentChangeBatch Batch) {
				ASSERT_EQ(Batch.Changes.size(), 1u);
				Destinations.push_back(Batch.Changes.front().NewPhysicalPath);
			}});
		ASSERT_TRUE(Data->BulkMoveItems(Items, "/ProviderTests/Target"));
		EXPECT_EQ(Asset->GetObjectPath(), "/ProviderTests/Target/AssetObject.AssetObject");
		ASSERT_EQ(Destinations.size(), 2u);
		EXPECT_EQ(std::ranges::count(Destinations, (Root / "Target/source.txt").generic_string()), 1);
		EXPECT_EQ(std::ranges::count(Destinations, (Root / "Target/AssetObject.dasset").generic_string()), 1);
	}

	TEST_F(FContentBrowserDataTests, MixedFolderMoveKeepsFileCommitOnAssetCollision)
	{
		for (const auto Path : {"/ProviderTests/Sub/Blocked", "/ProviderTests/Target/Sub/Blocked"})
		{
			auto* Asset = CreateTestAsset(Path);
			ASSERT_NE(Asset, nullptr);
			ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		}
		std::ofstream(Root / "Sub/notes.txt") << "notes";
		bool Reported = false;
		const auto Folder = ItemAt("/ProviderTests/Sub", {.ReportDiagnostic = [&](ELogLevel Level, std::string_view) {
			if (Level >= ELogLevel::Error) Reported = true;
		}});
		ASSERT_EQ(Folder.GetInternalItems().size(), 2u);
		EXPECT_TRUE(Data->BulkMoveItems(Folder.GetInternalItems(), "/ProviderTests/Target"));
		EXPECT_TRUE(Reported);
		EXPECT_FALSE(std::filesystem::exists(Root / "Sub/notes.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/Sub/notes.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Sub/Blocked.dasset"));
	}

	TEST_F(FContentBrowserDataTests, MixedFolderCopyOnlyWritesBulkThroughAssetSave)
	{
		FPackagePath Path, Copy;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Sub/PayloadAsset", Path));
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Target/Sub/PayloadAsset", Copy));
		DBulkPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		ASSERT_TRUE(Asset->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x31})));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		ASSERT_TRUE(std::filesystem::exists(Root / "Sub/PayloadAsset.dbulk"));
		std::ofstream(Root / "Sub/notes.txt") << "notes";
		const auto Folder = ItemAt("/ProviderTests/Sub");
		ASSERT_TRUE(Data->BulkCopyItems(Folder.GetInternalItems(), "/ProviderTests/Target"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/Sub/notes.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/Sub/PayloadAsset.dbulk"));
		auto* Package = FindResidentPackage(Copy);
		ASSERT_NE(Package, nullptr);
		EXPECT_TRUE(Package->IsDirty());
		auto* CopiedAsset = Cast<DBulkPackageAssetForTest>(Package->FindTopLevelAsset("PayloadAsset"));
		ASSERT_NE(CopiedAsset, nullptr);
		EXPECT_EQ(CopiedAsset->Payload.GetPayloadId(), Asset->Payload.GetPayloadId());
		ASSERT_TRUE(SavePackage(Package));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/Sub/PayloadAsset.dbulk"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Sub/PayloadAsset.dbulk"));
	}

	TEST_F(FContentBrowserDataTests, FileRenameRechecksCollisionAndPreservesExtension)
	{
		auto* Asset = CreateTestAsset("/ProviderTests/source");
		ASSERT_NE(Asset, nullptr);
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		int Notifications = 0;
		const auto Item = ItemAt("/ProviderTests/source.txt", {.NotifyContentMutation = [&](FContentChangeBatch) {
			++Notifications;
		}});
		const auto Target = Root / "renamed.txt";
		ASSERT_TRUE(Item.CanRename("renamed"));
		std::ofstream(Target) << "occupied";
		FContentBrowserItem Renamed;
		EXPECT_FALSE(Item.Rename("renamed", Renamed));
		EXPECT_EQ(Notifications, 0);
		ASSERT_TRUE(std::filesystem::remove(Target));
		ASSERT_TRUE(Item.Rename("renamed", Renamed));
		EXPECT_EQ(Renamed.GetVirtualPath(), "/ProviderTests/renamed.txt");
		EXPECT_EQ(Attribute<std::string>(Renamed, ContentBrowserItemAttributes::Extension), ".txt");
		EXPECT_EQ(Notifications, 1);
		EXPECT_TRUE(std::filesystem::exists(Target));
		EXPECT_TRUE(std::filesystem::exists(Root / "source.dasset"));
	}

	TEST_F(FContentBrowserDataTests, FolderTransfersCollapseDescendantsAndPreserveEmptyDirectories)
	{
		std::filesystem::create_directories(Root / "Sub/Empty/Nested");
		std::ofstream(Root / "Sub/notes.txt") << "notes";
		std::filesystem::create_directory(Root / "Moved");
		const auto Items = ItemsAt({"/ProviderTests/Sub", "/ProviderTests/Sub/notes.txt", "/ProviderTests/Sub/Empty"});
		EXPECT_FALSE(Data->BulkCopyItems(Items, "/ProviderTests/Sub/Empty"));
		EXPECT_FALSE(Data->BulkMoveItems(Items, "/ProviderTests/Sub"));
		ASSERT_TRUE(Data->BulkCopyItems(Items, "/ProviderTests/Target"));
		ASSERT_TRUE(Data->BulkMoveItems(Items, "/ProviderTests/Moved"));
		for (const auto& Destination : {Root / "Target", Root / "Moved"})
		{
			EXPECT_TRUE(std::filesystem::is_directory(Destination / "Sub/Empty/Nested"));
			EXPECT_TRUE(std::filesystem::exists(Destination / "Sub/notes.txt"));
			EXPECT_FALSE(std::filesystem::exists(Destination / "notes.txt"));
			EXPECT_FALSE(std::filesystem::exists(Destination / "Empty"));
		}
		EXPECT_FALSE(std::filesystem::exists(Root / "Sub"));
	}

	TEST_F(FContentBrowserDataTests, CopyFeedbackWithdrawalPreservesOnlyTheFirstCommit)
	{
		// File transfers visit source paths in lexical order. Trigger the collision before the last file.
		std::ofstream(Root / "Sub/repeated.txt") << "original";
		std::ofstream(Root / "repeated.txt") << "collision";
		std::ofstream(Root / "z-last.txt") << "later";
		bool Allowed = true;
		std::vector<FContentChangeBatch> Published;
		const auto Items = ItemsAt({"/ProviderTests/Sub/repeated.txt", "/ProviderTests/repeated.txt", "/ProviderTests/z-last.txt"}, {
			.NotifyContentMutation = [&](FContentChangeBatch Batch) { Published.push_back(std::move(Batch)); },
			.CanMutateContent = [&] { return Allowed; },
			.ReportDiagnostic = [&](ELogLevel Level, std::string_view) {
				if (Level >= ELogLevel::Error) Allowed = false;
			}});
		EXPECT_TRUE(Data->BulkCopyItems(Items, "/ProviderTests/Target"));
		EXPECT_FALSE(Allowed);
		ASSERT_EQ(Published.size(), 1u);
		ASSERT_EQ(Published.front().Changes.size(), 1u);
		EXPECT_EQ(Published.front().Changes.front().NewPhysicalPath, (Root / "Target/repeated.txt").generic_string());
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/z-last.txt"));
		std::string Bytes;
		std::ifstream(Root / "Target/repeated.txt") >> Bytes;
		EXPECT_EQ(Bytes, "original");
	}

	TEST_F(FContentBrowserDataTests, RedirectorFixupOnlyPublishesCommittedChanges)
	{
		auto* Asset = CreateTestAsset("/ProviderTests/Sub/FixUpSource");
		ASSERT_NE(Asset, nullptr);
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Asset), "/ProviderTests/Target", "FixUpTarget"};
		ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
		Asset->MarkPackageDirty();
		auto* Source = Cast<DContentBrowserAssetDataSource>(Data->GetActiveDataSource(FName("Asset")));
		ASSERT_NE(Source, nullptr);
		std::vector<FContentChangeBatch> Updates;
		bool Reported = false;
		const FContentBrowserOperationContext Host{
			.NotifyContentMutation = [&](FContentChangeBatch Batch) { Updates.push_back(std::move(Batch)); },
			.ReportDiagnostic = [&](ELogLevel Level, std::string_view) { if (Level >= ELogLevel::Error) Reported = true; }};
		{
			auto Access = FPackageFileAccess::TryReadPackage(Root / "Target/FixUpTarget.dasset");
			ASSERT_TRUE(Access);
			EXPECT_TRUE(Source->FixUpRedirectorsInFolder("/ProviderTests/Sub/", Host));
		}
		EXPECT_TRUE(Reported);
		EXPECT_TRUE(Updates.empty());
		EXPECT_TRUE(std::filesystem::exists(Root / "Sub/FixUpSource.dasset"));
		ASSERT_TRUE(Source->FixUpRedirectorsInFolder("/ProviderTests/Sub/", Host));
		ASSERT_EQ(Updates.size(), 1u);
		EXPECT_FALSE(Updates.front().bFullRefresh);
		EXPECT_TRUE(std::ranges::any_of(Updates.front().Changes, [](const auto& Change) {
			return Change.Kind == EContentChangeKind::Removed && Change.OldAssetPath == "/ProviderTests/Sub/FixUpSource";
		}));
		EXPECT_FALSE(std::filesystem::exists(Root / "Sub/FixUpSource.dasset"));
	}

	TEST_F(FContentBrowserDataTests, BulkSaveDeduplicatesExportsOfOnePackage)
	{
		auto* Asset = CreateTestAsset("/ProviderTests/SharedSave");
		ASSERT_NE(Asset, nullptr);
		auto* Sibling = NewObject<DObject>(Asset->GetPackage(), "Sibling", EObjectFlags::Public);
		ASSERT_NE(Sibling, nullptr);
		std::vector<FContentChangeBatch> Updates;
		const auto Items = ItemsAt({Asset->GetObjectPath(), Sibling->GetObjectPath(), Sibling->GetObjectPath()},
			{.NotifyContentMutation = [&](FContentChangeBatch Batch) { Updates.push_back(std::move(Batch)); }});
		ASSERT_TRUE(Data->BulkSaveItems(Items, EContentBrowserItemSaveFlags::SaveOnlyIfDirty));
		ASSERT_EQ(Updates.size(), 1u);
		EXPECT_EQ(Updates.front().Changes.size(), 1u);
		EXPECT_FALSE(Asset->GetPackage()->IsDirty());
		EXPECT_TRUE(std::filesystem::exists(Root / "SharedSave.dasset"));
	}

	TEST_F(FContentBrowserDataTests, SameFrameDirectoryEnumerationAfterDirtyCreateAndRemove)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/CacheProbe", Path));
		auto* Package = CreatePackage(Path);
		auto* Existing = NewObject<DObject>(Package, "Existing");
		Package->ClearDirty();
		ASSERT_FALSE(Package->IsDirty());
		FPackagePath Background;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Unrelated", Background));
		auto* Unrelated = NewObject<FProbeContentSource>(CreatePackage(Background), "Unrelated");
		auto OpenDirectory = [&] {
			std::vector<std::string> Names;
			for (const auto& Item : Enumerate())
				if (Attribute<std::string>(Item, ContentBrowserItemAttributes::PackagePath) == Path.GetView()) Names.push_back(Item.GetVirtualPath());
			std::ranges::sort(Names);
			return Names;
		};
		auto* Source = Cast<DContentBrowserAssetDataSource>(Data->GetActiveDataSource("Asset"));
		ASSERT_NE(Source, nullptr);
		const std::vector<std::string> Initial{Existing->GetObjectPath()};
		EXPECT_EQ(OpenDirectory(), Initial);
		const auto WarmPackage = FContentBrowserAssetSourceTestAccess::CachedPackage(*Source, Path);
		ASSERT_TRUE(WarmPackage);
		ASSERT_GT(Unrelated->MetadataReads, 0);
		Unrelated->MetadataReads = 0;
		EXPECT_EQ(OpenDirectory(), Initial);
		Existing->MarkPackageDirty();
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_EQ(OpenDirectory(), Initial);
		EXPECT_EQ(FContentBrowserAssetSourceTestAccess::CachedPackage(*Source, Path), WarmPackage);
		FContentBrowserDataCompiledFilter OriginalFilter;
		Source->CompileFilter("/ProviderTests/", {}, OriginalFilter);
		auto* Added = NewObject<DObject>(Package, "Sibling");
		EXPECT_EQ(OpenDirectory(), (std::vector<std::string>{Existing->GetObjectPath(), Added->GetObjectPath()}));
		const auto OriginalRows = OriginalFilter.CompiledFilters.at(Source)->Capture({}).Items;
		EXPECT_TRUE(std::ranges::any_of(OriginalRows, [&](const auto& Item) { return Item.GetVirtualPath() == Existing->GetObjectPath(); }));
		EXPECT_FALSE(std::ranges::any_of(OriginalRows, [&](const auto& Item) { return Item.GetVirtualPath() == Added->GetObjectPath(); }));
		const auto CreatedPackage = FContentBrowserAssetSourceTestAccess::CachedPackage(*Source, Path);
		EXPECT_NE(CreatedPackage, WarmPackage);
		MarkObjectHierarchyAsGarbage(Added);
		EXPECT_EQ(OpenDirectory(), Initial);
		EXPECT_NE(FContentBrowserAssetSourceTestAccess::CachedPackage(*Source, Path), CreatedPackage);
		MarkObjectHierarchyAsGarbage(Existing);
		EXPECT_TRUE(OpenDirectory().empty());
		EXPECT_EQ(Unrelated->MetadataReads, 0);
	}
	TEST_F(FContentBrowserDataTests, SinglePackageSaveRefreshesDiskMetadataAndKeepsResidentDirectoryRow)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/SaveProjection", Path));
		auto* Package = CreatePackage(Path);
		auto* Target = NewObject<DObject>(Package, "Target");
		auto* Alias = NewObject<DAssetRedirector>(Package, "Alias");
		auto* FirstTarget = NewObject<DObject>(Package, "FirstTarget");
		Alias->SetDestinationObject(FirstTarget);
		FTopLevelAssetPath Export;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Alias", Export));
		FPackagePath BackgroundPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/SaveProbe", BackgroundPath));
		TStrongObjectPtr<FProbeContentSource> Background(NewObject<FProbeContentSource>(CreatePackage(BackgroundPath), "Probe"));
		const std::vector<std::string> EmptyTarget{""};
		EXPECT_EQ(DirectoryDestinations(Export), std::vector<std::string>{FirstTarget->GetObjectPath()});
		ASSERT_GT(Background->MetadataReads, 0);
		Background->MetadataReads = 0;
		ASSERT_TRUE(SavePackage(Package));
		EXPECT_EQ(DirectoryDestinations(Export), std::vector<std::string>{FirstTarget->GetObjectPath()});
		Alias->SetDestinationObject(Target);
		const std::vector<std::string> Saved{Target->GetObjectPath()};
		EXPECT_EQ(DirectoryDestinations(Export), Saved);
		ASSERT_TRUE(SavePackage(Package));
		EXPECT_EQ(DirectoryDestinations(Export), Saved);
		Alias->SetDestinationObject(FirstTarget);
		ASSERT_TRUE(SavePackage(Package));
		Alias->SetDestinationObject(nullptr);
		EXPECT_EQ(DirectoryDestinations(Export), EmptyTarget);
		const auto Merged = FindAssetExact(Export);
		ASSERT_TRUE(Merged);
		ASSERT_TRUE(Merged.Package);
		EXPECT_TRUE(Merged->RedirectDestination.ToString().empty());
		const auto SavedAlias = std::ranges::find(Merged.Package->TopLevelAssets, Export, &FAssetData::AssetPath);
		ASSERT_NE(SavedAlias, Merged.Package->TopLevelAssets.end());
		EXPECT_EQ(SavedAlias->RedirectDestination.ToString(), FirstTarget->GetObjectPath());
		const auto Disk = FindAssetExact(Export, EAssetQuerySource::OnDisk);
		ASSERT_TRUE(Disk);
		EXPECT_EQ(Disk->RedirectDestination.ToString(), FirstTarget->GetObjectPath());
		EXPECT_EQ(Background->MetadataReads, 0);
	}

	TEST_F(FContentBrowserDataTests, RescannedAssetUpdatesPreserveResidentMetadata)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/UpdateProjection", Path));
		auto* Package = CreatePackage(Path);
		auto* First = NewObject<DObject>(Package, "First");
		auto* Second = NewObject<DObject>(Package, "Second");
		auto* Alias = NewObject<DAssetRedirector>(Package, "Alias");
		Alias->SetDestinationObject(First);
		ASSERT_TRUE(SavePackage(Package));
		auto* Assets = Data->GetActiveDataSource("Asset");
		ASSERT_NE(Assets, nullptr);
		FTopLevelAssetPath Export;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Alias->GetObjectPath(), Export));
		auto Publish = [&] {
			FlushAssetQueryChanges();
			PublishedUpdates.clear();
			Data->Tick(0);
		};
		Publish();
		auto Check = [&] {
			Publish();
			const auto Disk = FindAssetExact(Export, EAssetQuerySource::OnDisk);
			ASSERT_TRUE(Disk);
			ASSERT_TRUE(Disk.Package);
			EXPECT_EQ(Disk->RedirectDestination.ToString(), First->GetObjectPath());
			auto CheckItem = [&](const FContentBrowserItem& Item) {
				EXPECT_EQ(Attribute<std::string>(Item, ContentBrowserItemAttributes::RedirectDestination), Second->GetObjectPath());
				EXPECT_EQ(Attribute<uint64>(Item, ContentBrowserItemAttributes::PackageFileSize), Disk.Package->FileSize);
				EXPECT_EQ(Attribute<int64>(Item, ContentBrowserItemAttributes::LastWriteTime), Disk.Package->LastWriteTime.time_since_epoch().count());
			};
			int Count = 0;
			for (const auto& Update : PublishedUpdates)
			{
				const auto& Row = Update.GetItemData();
				if (Row.GetOwnerDataSource() != Assets || Row.GetVirtualPath() != Export.ToString()) continue;
				EXPECT_EQ(Update.GetUpdateType(), EContentBrowserItemUpdateType::Modified);
				CheckItem(FContentBrowserItem{.InternalItems = {Row}});
				++Count;
			}
			EXPECT_EQ(Count, 1);
			auto Rows = Enumerate();
			auto Found = std::ranges::find(Rows, Export.ToString(), &FContentBrowserItem::GetVirtualPath);
			ASSERT_NE(Found, Rows.end());
			CheckItem(*Found);
		};
		Alias->SetDestinationObject(Second);
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		Check(); // Overlapping merged and disk events.
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		Check(); // Only the disk notification, with a different resident row.
	}

	TEST_F(FContentBrowserDataTests, ConsecutivePackageSavesUseOneDiskRevisionInDirectory)
	{
		std::array<FPackagePath, 2> Paths;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/JointA", Paths[0]));
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/JointB", Paths[1]));
		std::array<DPackage*, 2> Packages{CreatePackage(Paths[0]), CreatePackage(Paths[1])};
		std::array<FTopLevelAssetPath, 2> Exports;
		for (size_t Index = 0; Index < Packages.size(); ++Index)
		{
			ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Paths[Index], "Target", Exports[Index]));
			NewObject<DObject>(Packages[Index], "Target");
			NewObject<DObject>(Packages[Index], "Sibling");
		}
		NewObject<DObject>(Packages[1], "Third");
		FPackagePath BackgroundPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/JointProbe", BackgroundPath));
		TStrongObjectPtr<FProbeContentSource> Background(NewObject<FProbeContentSource>(CreatePackage(BackgroundPath), "Probe"));
		auto* Source = Cast<DContentBrowserAssetDataSource>(Data->GetActiveDataSource("Asset"));
		ASSERT_NE(Source, nullptr);
		auto SaveAndOpen = [&] {
			(void)Enumerate();
			auto Cached = [&](const auto& Path) { return FContentBrowserAssetSourceTestAccess::CachedPackage(*Source, Path); };
			const auto BackgroundBefore = Cached(BackgroundPath);
			const std::array Before{Cached(Paths[0]), Cached(Paths[1])};
			const auto PreviousReads = Background->MetadataReads;
			ASSERT_GT(PreviousReads, 0);
			ASSERT_TRUE(SavePackage(Packages[0]));
			const auto FirstRevision = GetAssetCatalogRevision();
			ASSERT_TRUE(SavePackage(Packages[1]));
			const auto FinalRevision = GetAssetCatalogRevision();
			ASSERT_GT(FinalRevision, FirstRevision);
			const auto Rows = Enumerate();
			EXPECT_EQ(BackgroundBefore, Cached(BackgroundPath));
			for (size_t Index = 0; Index < Paths.size(); ++Index) EXPECT_NE(Before[Index], Cached(Paths[Index]));
			EXPECT_EQ(Background->MetadataReads, PreviousReads);
			for (size_t Index = 0; Index < Packages.size(); ++Index)
			{
				const auto Merged = FindAssetExact(Exports[Index]);
				const auto Disk = FindPackageExact(Paths[Index]);
				ASSERT_TRUE(Merged.Package);
				ASSERT_TRUE(Disk);
				EXPECT_EQ(Merged.Revision, FinalRevision);
				EXPECT_EQ(Disk.Revision, FinalRevision);
				EXPECT_EQ(*Merged.Package, *Disk);
				EXPECT_EQ(Disk->TopLevelAssets.size(), Packages[Index]->GetTopLevelAssets().size());
				for (const auto& Export : Disk->TopLevelAssets)
					EXPECT_EQ(std::ranges::count_if(Rows, [&](const auto& Row) { return Row.GetVirtualPath() == Export.AssetPath.ToString(); }), 1);
			}
		};
		SaveAndOpen();
		for (auto* Package : Packages) NewObject<DObject>(Package, "Extra");
		SaveAndOpen();
	}

	TEST_F(FContentBrowserDataTests, NarrowDirectoryCaptureAfterConsecutivePackageSaves)
	{
		const std::string Directory = "/ProviderTests/Narrow";
		auto MakePackage = [](const std::string& Name) {
			FPackagePath Path;
			EXPECT_TRUE(FPackagePath::TryCreate(Name, Path));
			return CreatePackage(Path);
		};
		auto* Direct = MakePackage(Directory + "/JointA");
		auto* Nested = MakePackage(Directory + "/Child/JointB");
		std::vector<std::string> DirectRows{Directory + "/Child"}, NestedRows;
		auto Add = [](DPackage* Package, const char* Name, auto& Rows) {
			Rows.push_back(NewObject<DObject>(Package, Name)->GetObjectPath());
		};
		for (const auto* Name : {"Target", "Sibling"})
		{
			Add(Direct, Name, DirectRows);
			Add(Nested, Name, NestedRows);
		}
		Add(Nested, "Third", NestedRows);
		for (int Index = 0; Index < 32; ++Index)
		{
			auto* Background = MakePackage(Directory + "Other/Background" + std::to_string(Index));
			for (const auto* Name : {"One", "Two", "Three", "Four"}) NewObject<DObject>(Background, Name);
		}
		auto* Source = Cast<DContentBrowserAssetDataSource>(Data->GetActiveDataSource("Asset"));
		ASSERT_NE(Source, nullptr);
		auto Compile = [&](bool Recursive) {
			FContentBrowserDataCompiledFilter Filter;
			Source->CompileFilter(Directory, {.bRecursive = Recursive}, Filter);
			return Filter.CompiledFilters.at(Source);
		};
		auto CheckRows = [](const auto& Filter, std::vector<std::string> Expected) {
			const auto Capture = Filter->Capture({});
			std::vector<std::string> Actual;
			for (const auto& Item : Capture.Items) Actual.push_back(Item.GetVirtualPath());
			std::ranges::sort(Actual);
			std::ranges::sort(Expected);
			EXPECT_EQ(Actual, Expected);
		};
		auto AllRows = [&] {
			auto Rows = DirectRows;
			Rows.insert(Rows.end(), NestedRows.begin(), NestedRows.end());
			return Rows;
		};
		const auto OldDirectRows = DirectRows;
		const auto OldRecursiveRows = AllRows();
		const auto BeforeSave = Compile(true);
		ASSERT_TRUE(SavePackage(Direct));
		ASSERT_TRUE(SavePackage(Nested));
		const auto OldDirect = Compile(false);
		const auto OldRecursive = Compile(true);
		CheckRows(OldDirect, OldDirectRows);
		CheckRows(OldRecursive, OldRecursiveRows);
		Add(Direct, "Extra", DirectRows);
		Add(Nested, "Extra", NestedRows);
		ASSERT_TRUE(SavePackage(Direct));
		ASSERT_TRUE(SavePackage(Nested));
		CheckRows(Compile(false), DirectRows);
		CheckRows(Compile(true), AllRows());
		CheckRows(OldDirect, OldDirectRows);
		CheckRows(OldRecursive, OldRecursiveRows);
		CheckRows(BeforeSave, OldRecursiveRows);

		FContentBrowserDataCompiledFilter BeforeRemoval;
		Source->CompileFilter(Directory, {}, BeforeRemoval);
		const auto Exports = Nested->GetTopLevelAssets();
		const std::vector<DObject*> ToRemove(Exports.begin(), Exports.end());
		for (auto* Export : ToRemove) MarkObjectHierarchyAsGarbage(Export);
		FContentBrowserDataCompiledFilter AfterRemoval;
		Source->CompileFilter(Directory, {}, AfterRemoval);
		auto HasChild = [&](const auto& Filter) {
			const auto Capture = Filter.CompiledFilters.at(Source)->Capture({});
			return std::ranges::any_of(Capture.Items, [&](const auto& Item) { return Item.GetVirtualPath() == Directory + "/Child"; });
		};
		EXPECT_FALSE(HasChild(AfterRemoval));
		EXPECT_TRUE(HasChild(BeforeRemoval));
	}

	TEST_F(FContentBrowserDataTests, RetainedDirectoryAfterSavingOnePackageAmongSiblings)
	{
		const std::string Directory = "/ProviderTests/SameDirectory";
		auto MakePackage = [&](const std::string& Relative) {
			FPackagePath Path;
			EXPECT_TRUE(FPackagePath::TryCreate(Directory + "/" + Relative, Path));
			return CreatePackage(Path);
		};
		auto* Target = MakePackage("JointA");
		auto* Nested = MakePackage("Child/JointB");
		std::vector<std::string> DirectRows{Directory + "/Child"}, NestedRows;
		for (auto Name : {"Target", "Sibling"})
			DirectRows.push_back(NewObject<DObject>(Target, Name)->GetObjectPath());
		for (auto Name : {"Target", "Sibling", "Third"})
			NestedRows.push_back(NewObject<DObject>(Nested, Name)->GetObjectPath());
		for (int Index = 0; Index < 32; ++Index)
		{
			auto* Background = MakePackage("Background" + std::to_string(Index));
			for (auto Name : {"One", "Two", "Three", "Four"})
				DirectRows.push_back(NewObject<DObject>(Background, Name)->GetObjectPath());
		}
		auto* Source = Cast<DContentBrowserAssetDataSource>(Data->GetActiveDataSource("Asset"));
		ASSERT_NE(Source, nullptr);
		auto Compile = [&](bool Recursive) {
			FContentBrowserDataCompiledFilter Filter;
			Source->CompileFilter(Directory, {.bRecursive = Recursive}, Filter);
			return Filter.CompiledFilters.at(Source);
		};
		const auto OldDirect = Compile(false);
		const auto OldRecursive = Compile(true);
		auto Check = [](const auto& Filter, auto Expected) {
			std::vector<std::string> Actual;
			for (const auto& Item : Filter->Capture({}).Items) Actual.push_back(Item.GetVirtualPath());
			std::ranges::sort(Actual);
			std::ranges::sort(Expected);
			EXPECT_EQ(Actual, Expected);
		};
		ASSERT_TRUE(SavePackage(Target));
		const auto FirstSave = Compile(false);
		Check(FirstSave, DirectRows);

		const auto Extra = NewObject<DObject>(Target, "Extra")->GetObjectPath();
		ASSERT_TRUE(SavePackage(Target));
		const auto NewDirect = Compile(false);
		auto NewRows = DirectRows;
		NewRows.push_back(Extra);
		Check(OldDirect, DirectRows);
		Check(NewDirect, NewRows);
		auto WithNested = [&](auto Rows) {
			Rows.insert(Rows.end(), NestedRows.begin(), NestedRows.end());
			return Rows;
		};
		Check(OldRecursive, WithNested(DirectRows));
		Check(Compile(true), WithNested(NewRows));
		for (bool Recursive : {false, true})
		{
			std::vector<std::string> Actual;
			Data->EnumerateItemsUnderPath(Directory, {.bRecursive = Recursive}, [&](FContentBrowserItem&& Item) {
				Actual.push_back(Item.GetVirtualPath());
				return true;
			});
			auto Expected = Recursive ? WithNested(NewRows) : NewRows;
			std::ranges::sort(Actual);
			std::ranges::sort(Expected);
			EXPECT_EQ(Actual, Expected);
		}

		// The same logical child now also has a physical directory from the File source.
		std::filesystem::create_directories(Root / "SameDirectory" / "Child");
		auto* FileSource = Data->GetActiveDataSource("File");
		ASSERT_NE(FileSource, nullptr);
		std::vector<FContentBrowserItem> Children;
		Data->EnumerateItemsUnderPath(Directory, {}, [&](FContentBrowserItem&& Item) {
			if (Item.GetVirtualPath() == Directory + "/Child") Children.push_back(std::move(Item));
			return true;
		});
		ASSERT_EQ(Children.size(), 1u);
		const auto& Contributions = Children.front().GetInternalItems();
		ASSERT_EQ(Contributions.size(), 2u);
		EXPECT_EQ(Contributions.front().GetItemKey(), Contributions.back().GetItemKey());
		EXPECT_NE(Contributions.front().GetContributionKey(), Contributions.back().GetContributionKey());
		for (auto* Owner : std::array<DContentBrowserDataSource*, 2>{Source, FileSource})
			EXPECT_EQ(std::ranges::count_if(Contributions, [&](const auto& Item) { return Item.GetOwnerDataSource() == Owner; }), 1);

		// Removing and restoring the target package preserves its siblings and retained filters.
		const auto Exports = Target->GetTopLevelAssets();
		const std::vector<DObject*> ToRemove(Exports.begin(), Exports.end());
		for (auto* Export : ToRemove)
		{
			std::erase(DirectRows, Export->GetObjectPath());
			MarkObjectHierarchyAsGarbage(Export);
		}
		Check(Compile(false), DirectRows);
		DirectRows.push_back(NewObject<DObject>(Target, "Replacement")->GetObjectPath());
		Check(Compile(false), DirectRows);
		Check(NewDirect, NewRows);
	}

	TEST_F(FContentBrowserDataTests, CapturedAssetMetadataIsSharedByDefaultBinding)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Bindings/Package", Path));
		auto* Package = CreatePackage(Path);
		auto* Target = NewObject<DObject>(Package, "Target");
		auto* Alias = NewObject<DAssetRedirector>(Package, "Alias");
		Alias->SetDestinationObject(Target);
		ASSERT_TRUE(SavePackage(Package));
		auto* Source = Data->GetActiveDataSource("Asset");
		ASSERT_NE(Source, nullptr);
		FContentBrowserDataCompiledFilter Filter;
		Source->CompileFilter("/ProviderTests/Bindings", {}, Filter);
		const auto Items = Filter.CompiledFilters.at(Source)->Capture({}).Items;
		ASSERT_EQ(Items.size(), 2u);
		std::vector<FContentBrowserItemData> Bound;
		Source->EnumerateItemsUnderPath("/ProviderTests/Bindings", {}, [&](FContentBrowserItemData&& Item) {
			Bound.push_back(std::move(Item));
			return true;
		});
		ASSERT_EQ(Bound.size(), Items.size());
		for (const auto& Description : Items)
		{
			const auto Found = std::ranges::find(Bound, Description.GetVirtualPath(), &FContentBrowserItemData::GetVirtualPath);
			ASSERT_NE(Found, Bound.end());
			EXPECT_EQ(Description.GetOwnerKey(), FObjectKey{});
			EXPECT_EQ(Found->GetOwnerDataSource(), Source);
			EXPECT_EQ(Found->GetPayload(), Description.GetPayload());
			EXPECT_EQ(Found->GetItemName(), Description.GetItemName());
			EXPECT_EQ(Found->GetDisplayName(), Description.GetDisplayName());
			FTopLevelAssetPath Export;
			ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Description.GetVirtualPath(), Export));
			const auto Asset = FindAssetExact(Export);
			ASSERT_TRUE(Asset);
			ASSERT_TRUE(Asset.Package);
			const FContentBrowserItem Item{.InternalItems = {*Found}};
			EXPECT_EQ(Attribute<std::string>(Item, ContentBrowserItemAttributes::PackagePath), Path.GetView());
			EXPECT_EQ(Attribute<std::string>(Item, ContentBrowserItemAttributes::Class), Asset->AssetClassName);
			EXPECT_EQ(Attribute<std::string>(Item, ContentBrowserItemAttributes::Extension), ".dasset");
			std::string PhysicalPath;
			ASSERT_TRUE(Item.GetItemPhysicalPath(PhysicalPath));
			EXPECT_EQ(std::filesystem::path(PhysicalPath), std::filesystem::path(Asset.Package->PhysicalPath));
			EXPECT_EQ(Attribute<uint64>(Item, ContentBrowserItemAttributes::PackageFileSize), Asset.Package->FileSize);
			EXPECT_EQ(Attribute<uint64>(Item, ContentBrowserItemAttributes::BulkFileSize), Asset.Package->BulkSegmentExtent);
			EXPECT_EQ(Attribute<uint64>(Item, ContentBrowserItemAttributes::ItemDiskSize), Asset.Package->FileSize + Asset.Package->BulkSegmentExtent);
			EXPECT_EQ(Attribute<int64>(Item, ContentBrowserItemAttributes::LastWriteTime), Asset.Package->LastWriteTime.time_since_epoch().count());
			EXPECT_EQ(Item.IsRedirector(), Asset->IsRedirector());
			const auto Destination = Attribute<std::string>(Item, ContentBrowserItemAttributes::RedirectDestination);
			if (Asset->IsRedirector()) EXPECT_EQ(Destination, Asset->RedirectDestination.ToString());
			else EXPECT_FALSE(Destination.has_value());
		}
	}

	TEST_F(FContentBrowserDataTests, SamePathExportTracksPackageLoadAndUnloadInDirectory)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Residency", Path));
		auto* Package = CreatePackage(Path);
		auto* Target = NewObject<DObject>(Package, "Target");
		auto* Alias = NewObject<DAssetRedirector>(Package, "Alias");
		Alias->SetDestinationObject(Target);
		ASSERT_TRUE(SavePackage(Package));
		const auto SavedDestination = Target->GetObjectPath();
		FTopLevelAssetPath Export;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Alias", Export));
		ASSERT_TRUE(DPackageTools::UnloadPackages(std::array{Package}));

		FPackagePath BackgroundPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/ResidencyProbe", BackgroundPath));
		TStrongObjectPtr<FProbeContentSource> Background(NewObject<FProbeContentSource>(CreatePackage(BackgroundPath), "Probe"));
		const std::vector<std::string> Saved{SavedDestination};
		EXPECT_EQ(DirectoryDestinations(Export), Saved);
		ASSERT_GT(Background->MetadataReads, 0);
		Background->MetadataReads = 0;
		ASSERT_FALSE(FindAssetExact(Export, EAssetQuerySource::InMemory));
		Package = LoadPackage(Path);
		ASSERT_NE(Package, nullptr);
		EXPECT_EQ(DirectoryDestinations(Export), Saved);
		ASSERT_TRUE(FindAssetExact(Export, EAssetQuerySource::InMemory));
		Alias = Cast<DAssetRedirector>(Package->FindTopLevelAsset("Alias"));
		ASSERT_NE(Alias, nullptr);
		Alias->SetDestinationObject(nullptr);
		EXPECT_EQ(DirectoryDestinations(Export), std::vector<std::string>{""});
		const auto Disk = FindAssetExact(Export, EAssetQuerySource::OnDisk);
		ASSERT_TRUE(Disk);
		EXPECT_EQ(Disk->RedirectDestination.ToString(), SavedDestination);
		std::string Errors;
		ASSERT_TRUE(DPackageTools::UnloadPackages(std::array{Package}, Errors, true)) << Errors;
		EXPECT_EQ(DirectoryDestinations(Export), Saved);
		ASSERT_FALSE(FindAssetExact(Export, EAssetQuerySource::InMemory));
		EXPECT_EQ(Background->MetadataReads, 0);
	}
	TEST_F(FContentBrowserDataTests, EmptyResidentPackageHidesSavedExportUntilPackageUnloads)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/SavedExport", Path));
		auto* Package = CreatePackage(Path);
		auto* Asset = NewObject<DObject>(Package, "SavedExport");
		ASSERT_TRUE(SavePackage(Package));
		FTopLevelAssetPath Export;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "SavedExport", Export));
		auto VisibleInDirectory = [&] {
			return std::ranges::any_of(Enumerate(), [&](const auto& Item) { return Item.GetVirtualPath() == Export.ToString(); });
		};
		ASSERT_TRUE(VisibleInDirectory());
		ASSERT_TRUE(FindAssetExact(Export, EAssetQuerySource::OnDisk));

		MarkObjectHierarchyAsGarbage(Asset);
		EXPECT_FALSE(VisibleInDirectory());
		EXPECT_FALSE(FindAssetExact(Export));
		EXPECT_FALSE(FindAssetExact(Export, EAssetQuerySource::InMemory));
		EXPECT_TRUE(FindAssetExact(Export, EAssetQuerySource::OnDisk));

		MarkObjectHierarchyAsGarbage(Package);
		EXPECT_TRUE(VisibleInDirectory());
		EXPECT_TRUE(FindAssetExact(Export));
		EXPECT_FALSE(FindAssetExact(Export, EAssetQuerySource::InMemory));
		EXPECT_TRUE(FindAssetExact(Export, EAssetQuerySource::OnDisk));
	}
	TEST_F(FContentBrowserDataTests, DirectoryReadCoalescesDirtyEditsAndReadsOnlyEditedPackageMetadata)
	{
		FPackagePath EditedPath, OtherPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Edited", EditedPath));
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Other", OtherPath));
		auto* Edited = NewObject<FProbeContentSource>(CreatePackage(EditedPath), "Edited");
		auto* Other = NewObject<FProbeContentSource>(CreatePackage(OtherPath), "Other");
		(void)Enumerate();
		ASSERT_GT(Edited->MetadataReads, 0);
		ASSERT_GT(Other->MetadataReads, 0);
		Edited->MetadataReads = Other->MetadataReads = 0;

		Edited->PrimaryId = {FPrimaryAssetType(FName("Probe")), FName("Updated")};
		Edited->MarkPackageDirty();
		Edited->MarkPackageDirty();
		(void)Enumerate();
		FTopLevelAssetPath AssetPath;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(EditedPath, "Edited", AssetPath));
		const auto Row = FindAssetExact(AssetPath);
		ASSERT_TRUE(Row);
		EXPECT_EQ(Row->PrimaryAssetId, Edited->PrimaryId);
		EXPECT_EQ(Edited->MetadataReads, 1);
		EXPECT_EQ(Other->MetadataReads, 0);
	}

	TEST_F(FContentBrowserDataTests, RenamingNestedDestinationUpdatesRedirectorInOtherPackage)
	{
		FPackagePath AliasPath, TargetPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Alias", AliasPath));
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Target", TargetPath));
		auto* Alias = NewObject<DAssetRedirector>(CreatePackage(AliasPath), "Alias");
		auto* Target = NewObject<DObject>(CreatePackage(TargetPath), "Target");
		auto* Nested = NewObject<DObject>(Target, "Nested");
		Alias->SetDestinationObject(Nested);
		FTopLevelAssetPath AliasAssetPath;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(AliasPath, "Alias", AliasAssetPath));
		const auto Before = FindAssetExact(AliasAssetPath);
		ASSERT_TRUE(Before);
		EXPECT_EQ(Before->RedirectDestination.ToString(), Nested->GetObjectPath());
		ASSERT_TRUE(Nested->Rename(FName("Renamed")));
		(void)Enumerate();
		const auto After = FindAssetExact(AliasAssetPath);
		ASSERT_TRUE(After);
		EXPECT_EQ(After->RedirectDestination.ToString(), Nested->GetObjectPath());
	}

	TEST_F(FContentBrowserDataTests, RenamedNativeProvidersPublishOnlyTheirOwnDirectoryContributions)
	{
		Editor->RemoveEditorSubsystem(DContentBrowserAssetProviderSubsystem::StaticClass());
		Editor->RemoveEditorSubsystem(DContentBrowserFileProviderSubsystem::StaticClass());
		auto* Assets = NewObject<FNamedAssetSource>(Data, {});
		auto* Files = NewObject<FNamedFileSource>(Data, {});
		Extras.emplace_back(Assets); Extras.emplace_back(Files);
		Assets->Initialize(); Files->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Packages")));
		ASSERT_TRUE(Data->ActivateDataSource(FName("LooseFiles")));
		Assets->CompileCount = Files->CompileCount = 0;
		(void)Enumerate();
		EXPECT_EQ(Assets->CompileCount, 1);
		EXPECT_EQ(Files->CompileCount, 1);
		struct FOtherServiceScope
		{
			TStrongObjectPtr<DEditorEngine> Editor{NewObject<DEditorEngine>()};
			FSubsystemCollection Collection{*Editor, DEditorSubsystem::StaticClass()};
			TStrongObjectPtr<DContentBrowserDataSubsystem> Data;
			TStrongObjectPtr<FNamedFileSource> Source;
			FOtherServiceScope()
			{
				Collection.Initialize({{.Type = DContentBrowserDataSubsystem::StaticClass()}});
				Data = TStrongObjectPtr<DContentBrowserDataSubsystem>(static_cast<DContentBrowserDataSubsystem*>(Collection.Find(DContentBrowserDataSubsystem::StaticClass())));
				Source = TStrongObjectPtr<FNamedFileSource>(NewObject<FNamedFileSource>(Data.Get(), {}));
				Source->Initialize();
				require(Data->ActivateDataSource(FName("LooseFiles")));
			}
			~FOtherServiceScope() { Source->Shutdown(); Collection.Deinitialize(); }
		} Other;
		for (auto* Creator : std::array<DContentBrowserDataSource*, 2>{Assets, Files})
		{
			const auto Name = Creator == Assets ? "AssetCreated" : "FileCreated";
			const auto Virtual = std::string("/ProviderTests/") + Name;
			FContentBrowserItemDataTemporaryContext Pending;
			ASSERT_TRUE(Creator->CreateFolder(Virtual, Pending));
			FContentBrowserItemData Created;
			ASSERT_TRUE(Pending.FinalizeItem(Name, Created));
			// Native command notifications belong to their data owner. Other services
			// reconcile the shared disk through their own registry/discovery streams.
			EXPECT_FALSE(Other.Data->HasPendingItemDataUpdates());
			(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
			for (auto* Owner : std::array<DContentBrowserDataSource*, 2>{Assets, Files})
				EXPECT_EQ(1, std::ranges::count_if(PublishedUpdates, [&](const auto& Update) {
					return Update.GetUpdateType() == EContentBrowserItemUpdateType::Added
						&& Update.GetItemData().GetVirtualPath() == Virtual
						&& Update.GetItemData().GetOwnerDataSource() == Owner;
				}));
		}
		Files->Shutdown();
		FContentBrowserItemDataTemporaryContext Pending;
		ASSERT_TRUE(Assets->CreateFolder("/ProviderTests/AfterWithdrawal", Pending));
		FContentBrowserItemData Created;
		ASSERT_TRUE(Pending.FinalizeItem("AfterWithdrawal", Created));
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
		EXPECT_TRUE(std::ranges::all_of(PublishedUpdates, [&](const auto& Update) {
			return Update.GetItemData().GetOwnerDataSource() == Assets;
		}));
	}
	TEST_F(FContentBrowserDataTests, EditorOwnedNativeProviderUpdatesServiceOwnedContributions)
	{
		auto* Assets = NewObject<FNamedAssetSource>(Editor.Get(), {});
		Extras.emplace_back(Assets); Assets->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Packages")));
		FContentBrowserItemDataTemporaryContext Pending;
		ASSERT_TRUE(Assets->CreateFolder("/ProviderTests/EditorOwned", Pending));
		FContentBrowserItemData Created;
		ASSERT_TRUE(Pending.FinalizeItem("EditorOwned", Created));
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
		EXPECT_EQ(1, std::ranges::count_if(PublishedUpdates, [&](const auto& Update) {
			return Update.GetUpdateType() == EContentBrowserItemUpdateType::Added
				&& Update.GetItemData().GetVirtualPath() == "/ProviderTests/EditorOwned"
				&& Update.GetItemData().GetOwnerDataSource() == Data->GetActiveDataSource(FName("File"));
		}));
	}
	TEST_F(FContentBrowserDataTests, InterruptedNativeInitializationDoesNotLeakSubscriptions)
	{
		Editor->RemoveEditorSubsystem(DContentBrowserAssetProviderSubsystem::StaticClass());
		Editor->RemoveEditorSubsystem(DContentBrowserFileProviderSubsystem::StaticClass());
		for (const bool AssetReceiver : {true, false})
		{
			SCOPED_TRACE(AssetReceiver ? "Asset" : "File");
			auto* Receiver = AssetReceiver
				? static_cast<DContentBrowserDataSource*>(NewObject<FNamedAssetSource>(Data, {}))
				: static_cast<DContentBrowserDataSource*>(NewObject<FNamedFileSource>(Data, {}));
			auto* Creator = AssetReceiver
				? static_cast<DContentBrowserDataSource*>(NewObject<DContentBrowserFileDataSource>(Data, {}))
				: static_cast<DContentBrowserDataSource*>(NewObject<DContentBrowserAssetDataSource>(Data, {}));
			Extras.emplace_back(Receiver); Extras.emplace_back(Creator);
			Creator->Initialize();
			ASSERT_TRUE(Data->ActivateDataSource(Creator->GetDataSourceName()));
			bool Interrupted = false;
			const auto Handle = DContentBrowserDataSource::OnDataSourceMembershipChanged().AddLambda([&] {
				if (!Interrupted && Receiver->IsInitialized()) { Interrupted = true; Receiver->Shutdown(); }
			});
			Receiver->Initialize();
			DContentBrowserDataSource::OnDataSourceMembershipChanged().Remove(Handle);
			ASSERT_TRUE(Interrupted);
			EXPECT_FALSE(Receiver->IsInitialized());
			Receiver->Initialize();
			ASSERT_TRUE(Data->ActivateDataSource(Receiver->GetDataSourceName()));
			const auto Name = AssetReceiver ? "OnceAsset" : "OnceFile";
			const auto Path = std::string("/ProviderTests/") + Name;
			FContentBrowserItemDataTemporaryContext Pending;
			ASSERT_TRUE(Creator->CreateFolder(Path, Pending));
			FContentBrowserItemData Created;
			ASSERT_TRUE(Pending.FinalizeItem(Name, Created));
			(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
			EXPECT_EQ(1, std::ranges::count_if(PublishedUpdates, [&](const auto& Update) {
				return Update.GetUpdateType() == EContentBrowserItemUpdateType::Added
					&& Update.GetItemData().GetVirtualPath() == Path
					&& Update.GetItemData().GetOwnerDataSource() == Receiver;
			}));
			Receiver->Shutdown(); Creator->Shutdown();
		}
	}
	TEST_F(FContentBrowserDataTests, MultipleFileProvidersSettleAndContinueDiscoveringChanges)
	{
		auto* Other = NewObject<FNamedFileSource>(Data, {});
		Extras.emplace_back(Other); Other->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("LooseFiles")));
		auto Pump = [&] {
			for (int I = 0; I < 100; ++I) { (PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.5f)); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
		};
		Pump();
		int Events = 0;
		const auto Changed = Data->OnItemDataUpdated().AddLambda([&](auto) { ++Events; });
		Pump();
		EXPECT_EQ(0, Events);
		Data->OnItemDataUpdated().Remove(Changed);
		std::ofstream(Root / "after-settle.txt") << "external change";
		bool DefaultObserved = false, OtherObserved = false;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do
		{
			(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.5f));
			for (const auto& Update : PublishedUpdates)
				if (Update.GetUpdateType() == EContentBrowserItemUpdateType::Added
					&& Update.GetItemData().GetVirtualPath() == "/ProviderTests/after-settle.txt")
				{
					DefaultObserved |= Update.GetItemData().GetOwnerDataSource() == Data->GetActiveDataSource(FName("File"));
					OtherObserved |= Update.GetItemData().GetOwnerDataSource() == Other;
				}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		} while ((!DefaultObserved || !OtherObserved) && std::chrono::steady_clock::now() < Deadline);
		EXPECT_TRUE(DefaultObserved); EXPECT_TRUE(OtherObserved);
	}
	TEST_F(FContentBrowserDataTests, StructuredMutationNotificationPreservesFullAndScopedEffects)
	{
		auto* Source = NewObject<FProbeContentSource>(Data, {});
		Extras.emplace_back(Source); Source->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		std::vector<FContentChangeBatch> Published;
		int Projections = 0;
		auto Policy = ScopeOperationContext(*Source,
			{.NotifyContentMutation = [&](FContentChangeBatch Batch) { Published.push_back(std::move(Batch)); }},
			[&](DContentBrowserDataSource&, const FContentChangeBatch&) { ++Projections; });
		Policy.NotifyContentMutation({.bFullRefresh = true});
		Policy.NotifyContentMutation({.Changes = {{EContentChangeKind::Added, {}, (Root / "new.txt").generic_string()}}});
		ASSERT_EQ(2u, Published.size());
		EXPECT_TRUE(Published[0].bFullRefresh);
		EXPECT_FALSE(Published[1].bFullRefresh);
		ASSERT_EQ(1u, Published[1].Changes.size());
		EXPECT_EQ(EContentChangeKind::Added, Published[1].Changes.front().Kind);
		EXPECT_EQ(2, Projections);
		Source->Shutdown();
		Policy.NotifyContentMutation({.bFullRefresh = true});
		EXPECT_EQ(2, Projections);
		EXPECT_EQ(3u, Published.size());
	}
	TEST_F(FContentBrowserDataTests, PublicCopyOverridesAndSingleItemFallbackNeedNoPlanner)
	{
		auto* Source = NewObject<FProbeContentSource>(Data, {});
		Extras.emplace_back(Source); Source->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		FContentBrowserItemData A(*Source, EContentBrowserItemFlags::Type_File, "/Probe/A", "A", {}, {});
		FContentBrowserItemData B(*Source, EContentBrowserItemFlags::Type_File, "/Probe/B", "B", {}, {});
		FContentBrowserItem Item{.InternalItems = {A}};
		EXPECT_TRUE(Item.Copy("/Probe/Target"));
		EXPECT_TRUE(Data->BulkCopyItems(std::array{A, B}, "/Probe/Target"));
		EXPECT_EQ(1, Source->Copies);
		Source->UseSingleItemCopy = true;
		EXPECT_TRUE(Source->BulkCopyItems(std::array{A, B}, "/Probe/Target"));
		EXPECT_EQ(3, Source->SingleCopies);
		Source->UnregisterDataSource();
		EXPECT_FALSE(Data->BulkCopyItems(std::array{A, B}, "/Probe/Target"));
		EXPECT_EQ(3, Source->SingleCopies);
	}
	TEST_F(FContentBrowserDataTests, EditAndDuplicateDispatchToEveryContributionAndPermitAliasedOutput)
	{
		auto* First = NewObject<FProbeContentSource>(Data, {});
		auto* Second = NewObject<FProbeContentSource>(Data, {});
		Extras.emplace_back(First); Extras.emplace_back(Second);
		First->Name = "First"; Second->Name = "Second";
		First->Initialize(); Second->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("First")));
		ASSERT_TRUE(Data->ActivateDataSource(FName("Second")));
		Second->bEditable = true;
		FContentBrowserItem Item{.InternalItems = {
			FContentBrowserItemData(*First, EContentBrowserItemFlags::Type_File, "/Shared/A", "A", {}, {}),
			FContentBrowserItemData(*Second, EContentBrowserItemFlags::Type_File, "/Shared/A", "A", {}, {})}};
		EXPECT_TRUE(Item.CanEdit()); EXPECT_TRUE(Item.CanDuplicate());
		EXPECT_TRUE(Item.Edit());
		EXPECT_EQ(1, First->Edits); EXPECT_EQ(1, Second->Edits);
		EXPECT_TRUE(Item.Duplicate(Item));
		EXPECT_EQ(1, First->Duplications); EXPECT_EQ(1, Second->Duplications);
		ASSERT_EQ(1u, Item.InternalItems.size());
		EXPECT_EQ(Second, Item.InternalItems.front().GetOwnerDataSource());
		EXPECT_EQ("/Shared/A_Copy", Item.InternalItems.front().GetVirtualPath());
	}
	TEST_F(FContentBrowserDataTests, PublicOperationDoesNotInvokeCapabilityCallbacks)
	{
		auto* Source = NewObject<FProbeContentSource>(Data, {});
		Extras.emplace_back(Source); Source->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		FContentBrowserItem Item{.InternalItems = {FContentBrowserItemData(*Source, EContentBrowserItemFlags::Type_File, "/Probe/A", "A", {}, {})}};
		std::string Target = "/Probe/Original";
		Source->BeforeCopyCheck = [&] { Target = "/Probe/ChangedByCallback"; };
		ASSERT_TRUE(Item.Copy(Target));
		EXPECT_EQ("/Probe/Original", Target);
		EXPECT_EQ("/Probe/Original", Source->LastCopyDestination);
	}
	TEST_F(FContentBrowserDataTests, CapabilityQueryRetainsContributionsAndTargetAcrossReentry)
	{
		auto* Source = NewObject<FProbeContentSource>(Data, {});
		Extras.emplace_back(Source); Source->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		FContentBrowserItem Item{.InternalItems = {
			FContentBrowserItemData(*Source, EContentBrowserItemFlags::Type_File, "/Probe/A", "A", {}, {}),
			FContentBrowserItemData(*Source, EContentBrowserItemFlags::Type_File, "/Probe/B", "B", {}, {})}};
		std::string Target = "/Probe/Original";
		Source->BeforeCopyCheck = [&] { Item.InternalItems.clear(); Target = "/Probe/Changed"; };
		EXPECT_TRUE(Item.CanCopy(Target));
		EXPECT_TRUE(Item.InternalItems.empty());
		ASSERT_EQ(2u, Source->CapabilityDestinations.size());
		for (const auto& Destination : Source->CapabilityDestinations) EXPECT_EQ("/Probe/Original", Destination);
	}
	TEST_F(FContentBrowserDataTests, NativePublicOverrideReceivesOrdinaryBulkDispatch)
	{
		auto* Source = NewObject<FNamedFileSource>(Data, {});
		Extras.emplace_back(Source); Source->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("LooseFiles")));
		const auto Description = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::File,
			.VirtualPath = "/ProviderTests/source.txt", .PhysicalPath = (Root / "source.txt").generic_string()}, false);
		std::ofstream(Root / "second.txt") << "second";
		const auto Second = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::File,
			.VirtualPath = "/ProviderTests/second.txt", .PhysicalPath = (Root / "second.txt").generic_string()}, false);
		const std::array Items{Source->BindItemData(*Description.GetPrimaryInternalItem()), Source->BindItemData(*Second.GetPrimaryInternalItem())};
		ASSERT_TRUE(Data->BulkCopyItems(Items, "/ProviderTests/Target"));
		EXPECT_EQ(1, Source->BulkCalls);
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/source.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/second.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Unexpected"));
	}
	TEST_F(FContentBrowserDataTests, FileCapabilitiesRejectSelectedPackageAndBulkFiles)
	{
		auto* Source = Data->GetActiveDataSource(FName("File"));
		for (const auto Name : {"package.dasset", "orphan.DBULK"})
		{
			std::ofstream(Root / Name) << "not an ordinary file";
			const auto Description = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::File,
				.VirtualPath = "/ProviderTests/" + std::string(Name), .PhysicalPath = (Root / Name).generic_string()}, false);
			const auto Item = Source->BindItemData(*Description.GetPrimaryInternalItem());
			ASSERT_EQ(Source, Item.GetOwnerDataSource());
			std::string Error;
			EXPECT_FALSE(Source->CanCopyItem(Item, "/ProviderTests/Target", &Error)); EXPECT_FALSE(Error.empty());
			EXPECT_FALSE(Source->CanMoveItem(Item, "/ProviderTests/Target", &Error)); EXPECT_FALSE(Error.empty());
			EXPECT_FALSE(Source->CanRenameItem(Item, std::nullopt, &Error)); EXPECT_FALSE(Error.empty());
			EXPECT_FALSE(Source->CanDeleteItem(Item, &Error)); EXPECT_FALSE(Error.empty());
			FContentBrowserItemData Renamed;
			EXPECT_FALSE(Source->RenameItem(Item, "other", Renamed));
			EXPECT_FALSE(Source->CopyItem(Item, "/ProviderTests/Target"));
			EXPECT_FALSE(Source->MoveItem(Item, "/ProviderTests/Target"));
			EXPECT_FALSE(Source->DeleteItem(Item));
			EXPECT_TRUE(std::filesystem::exists(Root / Name));
			EXPECT_FALSE(std::filesystem::exists(Root / "Target" / Name));
		}
		EXPECT_TRUE(Source->CanCopyItem(File(), "/ProviderTests/Target"));
	}
	TEST_F(FContentBrowserDataTests, TransferCapabilitiesRespectFinalTargetMountWithinWritableDirectory)
	{
		std::filesystem::create_directory(Root / "Tree");
		std::ofstream(Root / "Tree/plain.txt") << "source bytes";
		std::filesystem::create_directory(Root / "Target/Tree");
		Testing::RegisterMountPointForTests("/LockedTarget/", (Root / "Target/Tree").generic_string() + "/", true, false);
		for (const auto Name : {FName("Asset"), FName("File")})
		{
			auto* Source = Data->GetActiveDataSource(Name);
			const auto Description = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::Folder,
				.VirtualPath = "/ProviderTests/Tree", .PhysicalPath = (Root / "Tree").generic_string()}, Name == FName("Asset"));
			const auto Item = Source->BindItemData(*Description.GetPrimaryInternalItem());
			std::string Error;
			EXPECT_FALSE(Source->CanCopyItem(Item, "/ProviderTests/Target", &Error)); EXPECT_FALSE(Error.empty());
			EXPECT_FALSE(Source->CanMoveItem(Item, "/ProviderTests/Target", &Error)); EXPECT_FALSE(Error.empty());
		}
		EXPECT_TRUE(std::filesystem::is_empty(Root / "Target/Tree"));
		// A writable nested mount is a valid copy target; File still cannot move
		// across that boundary, even when the destination parent is in its mount.
		Testing::RegisterMountPointForTests("/LockedTarget/", (Root / "Target/Tree").generic_string() + "/", true, true);
		auto* FileSource = Data->GetActiveDataSource(FName("File"));
		const auto Description = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::Folder,
			.VirtualPath = "/ProviderTests/Tree", .PhysicalPath = (Root / "Tree").generic_string()}, false);
		const auto Item = FileSource->BindItemData(*Description.GetPrimaryInternalItem());
		EXPECT_TRUE(FileSource->CanCopyItem(Item, "/ProviderTests/Target"));
		EXPECT_FALSE(FileSource->CanMoveItem(Item, "/ProviderTests/Target"));
		const std::array Inputs{Item};
		EXPECT_FALSE(FileSource->BulkMoveItems(Inputs, "/ProviderTests/Target"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Tree/plain.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/Tree/plain.txt"));
	}
	TEST_F(FContentBrowserDataTests, BindingSharesMetadataAndConjoinsRestrictions)
	{
		for (const auto Name : {FName("Asset"), FName("File")})
		{
			auto* Source = Data->GetActiveDataSource(Name);
			const auto Description = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::Folder,
				.VirtualPath = "/ProviderTests/Sub", .PhysicalPath = (Root / "Sub").generic_string()}, Name == FName("Asset"));
			const auto Item = Source->BindItemData(*Description.GetPrimaryInternalItem(), {.CanMutateContent = [] { return false; }});
			const auto Shared = Source->BindItemData(Item);
			EXPECT_EQ(Item.GetPayload(), Shared.GetPayload());
			EXPECT_EQ(Item.GetContributionKey(), Shared.GetContributionKey());
			EXPECT_FALSE(Source->CanRenameItem(Shared));
			int Reports = 0;
			const auto FeedbackOnly = Source->BindItemData(Item, {.ReportDiagnostic = [&](ELogLevel, std::string_view) { ++Reports; }});
			EXPECT_FALSE(Source->CanRenameItem(FeedbackOnly));
			EXPECT_FALSE(Source->CopyItem(FeedbackOnly, "/ProviderTests/Target"));
			EXPECT_GT(Reports, 0);
			const auto Replaced = Source->BindItemData(Item, {.CanMutateContent = [] { return true; }});
			EXPECT_NE(Item.GetPayload(), Replaced.GetPayload());
			EXPECT_FALSE(Source->CanRenameItem(Replaced));
			EXPECT_FALSE(Source->CanRenameItem(Item));
			FContentBrowserDataCompiledFilter Filter; Source->CompileFilter("/", {}, Filter);
			int Count = 0;
			Source->EnumerateItemsMatchingFilter(Filter, [&](FContentBrowserItemData&& Row) {
				EXPECT_EQ(Row.GetPayload(), Source->BindItemData(Row).GetPayload()); ++Count; return false;
			});
			EXPECT_EQ(1, Count);
			ASSERT_TRUE(Data->DeactivateDataSource(Name));
			ASSERT_TRUE(Data->ActivateDataSource(Name));
			EXPECT_EQ(Source, Source->BindItemData(Item).GetOwnerDataSource());
		}
	}
	TEST_F(FContentBrowserDataTests, RenameCapabilitySeparatesPermissionFromProposedName)
	{
		auto* Source = Data->GetActiveDataSource(FName("File"));
		const auto Writable = File();
		EXPECT_TRUE(Source->CanRenameItem(Writable));
		EXPECT_FALSE(Source->CanRenameItem(Writable, "../invalid"));
		EXPECT_TRUE(Source->CanRenameItem(Writable, "renamed.txt"));
		std::filesystem::create_directory(Root / "ReadOnly");
		std::ofstream(Root / "ReadOnly/same.txt") << "readonly";
		Testing::RegisterMountPointForTests("/ReadOnlyProviderTests/", (Root / "ReadOnly").generic_string() + "/", true, false);
		const auto Description = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::File,
			.VirtualPath = "/ReadOnlyProviderTests/same.txt", .PhysicalPath = (Root / "ReadOnly/same.txt").generic_string()}, false);
		const auto ReadOnly = Source->BindItemData(*Description.GetPrimaryInternalItem());
		ASSERT_EQ(Source, ReadOnly.GetOwnerDataSource());
		EXPECT_FALSE(Source->CanRenameItem(ReadOnly));
		EXPECT_FALSE(Source->CanRenameItem(ReadOnly, "same.txt"));
		EXPECT_FALSE(Source->MoveItem(ReadOnly, "/ProviderTests/Target"));
		FContentBrowserItemData Out;
		// A no-op performs no write, but is not a capability grant for entering rename.
		EXPECT_TRUE(Source->RenameItem(ReadOnly, "same.txt", Out));
		EXPECT_FALSE(Source->RenameItem(ReadOnly, "other.txt", Out));
		EXPECT_TRUE(std::filesystem::exists(Root / "ReadOnly/same.txt"));
		const auto RootDescription = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::Folder,
			.VirtualPath = "/ReadOnlyProviderTests", .PhysicalPath = (Root / "ReadOnly").generic_string()}, false);
		EXPECT_FALSE(Source->CanRenameItem(Source->BindItemData(*RootDescription.GetPrimaryInternalItem())));
	}
	TEST_F(FContentBrowserDataTests, TransferCapabilitiesDeferRecursiveValidationUntilExecution)
	{
		std::filesystem::create_directory(Root / "Tree");
		std::ofstream(Root / "Tree/unregistered.dasset") << "not a registered package";
		auto* Source = Data->GetActiveDataSource(FName("File"));
		const auto Description = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::Folder,
			.VirtualPath = "/ProviderTests/Tree", .PhysicalPath = (Root / "Tree").generic_string()}, false);
		const auto Folder = Source->BindItemData(*Description.GetPrimaryInternalItem());
		ASSERT_TRUE(Source->CanCopyItem(Folder, "/ProviderTests/Target"));
		ASSERT_TRUE(Source->CanMoveItem(Folder, "/ProviderTests/Target"));
		const std::array Inputs{Folder};
		EXPECT_FALSE(Data->BulkCopyItems(Inputs, "/ProviderTests/Target"));
		EXPECT_FALSE(Data->BulkMoveItems(Inputs, "/ProviderTests/Target"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Tree/unregistered.dasset"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/Tree"));
	}
	TEST_F(FContentBrowserDataTests, ProviderEnumerationReturnsOwnedContributionsAndHonorsEarlyStop)
	{
		const auto FileItem = File();
		ASSERT_NE(nullptr, FileItem.GetOwnerDataSource());
		EXPECT_EQ(FName("File"), FileItem.GetOwnerDataSource()->GetDataSourceName());
		EXPECT_NE(nullptr, FileItem.GetPayload());
		auto CheckFolder = [&](size_t ExpectedOwners) {
			const auto Items = Enumerate();
			const auto Folder = std::ranges::find(Items, "/ProviderTests/Sub", &FContentBrowserItem::GetVirtualPath);
			ASSERT_NE(Folder, Items.end());
			EXPECT_EQ(ExpectedOwners, Folder->GetInternalItems().size());
		};
		CheckFolder(1);
		auto* Probe = NewObject<FProbeContentSource>(Data, {});
		Extras.emplace_back(Probe); Probe->Kind = EContentBrowserItemKind::Folder;
		Probe->ItemPath = "/ProviderTests/Sub"; Probe->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		EXPECT_EQ(nullptr, Probe->BindItemData(FileItem).GetOwnerDataSource());
		for (const auto Name : {FName("Asset"), FName("File")})
		{
			auto* Source = Data->GetActiveDataSource(Name);
			FContentBrowserDataCompiledFilter Filter;
			Source->CompileFilter("/", {}, Filter);
			int Count = 0;
			Source->EnumerateItemsMatchingFilter(Filter, [&](FContentBrowserItemData&& Item) {
				EXPECT_EQ(Source, Item.GetOwnerDataSource());
				EXPECT_FALSE(Item.GetVirtualPath().empty());
				++Count;
				return false;
			});
			EXPECT_EQ(1, Count);
		}
		CheckFolder(2);
	}
	TEST_F(FContentBrowserDataTests, ShutdownReleasesRegistrationAndSubsystemPins)
	{
		auto* Source = NewObject<FProbeContentSource>(Data, {});
		Source->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		const FObjectKey Key(Source);
		Source->Shutdown();
		MarkAsGarbage(Source);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST_F(FContentBrowserDataTests, WithdrawalStopsDispatchUntilProviderIsActive)
	{
		auto Item = File();
		auto* Owner = Item.GetOwnerDataSource();
		ASSERT_NE(nullptr, Owner);
		ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
		EXPECT_EQ(Owner, Item.GetOwnerDataSource());
		EXPECT_FALSE(Data->BulkCopyItems(std::array{Item}, "/ProviderTests/Target/"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/source.txt"));
		ASSERT_TRUE(Data->ActivateDataSource(FName("File")));
		EXPECT_EQ(Owner, Owner->BindItemData(Item).GetOwnerDataSource());
		Owner->UnregisterDataSource();
		EXPECT_FALSE(Owner->IsActive());
		EXPECT_FALSE(Data->BulkCopyItems(std::array{Item}, "/ProviderTests/Target/"));
	}
	TEST_F(FContentBrowserDataTests, RoutesCopyAndRenameToTheOwningProvider)
	{
		auto Item = File();
		ASSERT_NE(nullptr, Item.GetOwnerDataSource());
		const std::array Items{Item};
		EXPECT_TRUE(Data->BulkCopyItems(Items, "/ProviderTests/Target/"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/source.txt"));
		FContentBrowserItemData Renamed;
		EXPECT_TRUE(Item.GetOwnerDataSource()->RenameItem(Item, "renamed.txt", Renamed));
		EXPECT_TRUE(std::filesystem::exists(Root / "renamed.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "source.txt"));
		EXPECT_EQ(Item.GetOwnerDataSource(), Renamed.GetOwnerDataSource());
	}
	TEST_F(FContentBrowserDataTests, ConfirmedDeleteRejectsStaleScopeAndSupportsRetry)
	{
		auto Item = File();
		auto* Owner = Item.GetOwnerDataSource();
		ASSERT_NE(nullptr, Owner);
		const std::array Items{Item};
		EXPECT_FALSE(Data->BulkDeleteItems({}));
		ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return false; });
		EXPECT_FALSE(Owner->BulkDeleteItems(Items));
		ASSERT_TRUE(std::filesystem::exists(Root / "source.txt"));
		ObjectTools::SetDeletePrompt([&](auto*, auto, auto) {
			const auto Path = Root / "source.txt";
			const auto Time = std::filesystem::last_write_time(Path);
			std::ofstream(Path, std::ios::trunc) << "modified";
			std::filesystem::last_write_time(Path, Time);
			return true;
		});
		EXPECT_FALSE(Data->BulkDeleteItems(Items));
		EXPECT_TRUE(std::filesystem::exists(Root / "source.txt"));
		ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return true; });
		EXPECT_TRUE(Data->BulkDeleteItems(Items));
		EXPECT_FALSE(std::filesystem::exists(Root / "source.txt"));
	}
#ifdef _WIN32
	TEST_F(FContentBrowserDataTests, FileDeleteRechecksReadAccessAfterConfirmation)
	{
		const auto Item = File();
		auto* Source = Item.GetOwnerDataSource();
		ASSERT_NE(Source, nullptr);
		const auto Path = Root / "source.txt";
		HANDLE Lock = INVALID_HANDLE_VALUE;
		ObjectTools::SetDeletePrompt([&](auto*, auto, auto) {
			Lock = CreateFileW(Path.c_str(), GENERIC_READ, FILE_SHARE_DELETE,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			return Lock != INVALID_HANDLE_VALUE;
		});
		EXPECT_FALSE(Source->DeleteItem(Item));
		ASSERT_NE(Lock, INVALID_HANDLE_VALUE);
		CloseHandle(Lock);
		ASSERT_TRUE(std::filesystem::exists(Path));
		ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return true; });
		EXPECT_TRUE(Source->DeleteItem(Item));
		EXPECT_FALSE(std::filesystem::exists(Path));
	}
#endif

	TEST_F(FContentBrowserDataTests, FileDeleteCommitsUnchangedPeersAndRetriesTheSurvivor)
	{
		std::ofstream(Root / "unchanged.txt") << "peer";
		const auto Rows = Enumerate();
		const auto Peer = std::ranges::find(Rows, "/ProviderTests/unchanged.txt", &FContentBrowserItem::GetVirtualPath);
		ASSERT_NE(Peer, Rows.end());
		const auto Survivor = File();
		const std::array Selection{Survivor, Peer->InternalItems.front()};
		ObjectTools::SetDeletePrompt([&](auto*, auto, auto) {
			std::ofstream(Root / "source.txt", std::ios::app) << "changed";
			return true;
		});
		auto* Source = Survivor.GetOwnerDataSource();
		ASSERT_NE(Source, nullptr);
		EXPECT_TRUE(Source->BulkDeleteItems(Selection));
		EXPECT_FALSE(std::filesystem::exists(Root / "unchanged.txt"));
		ASSERT_TRUE(std::filesystem::exists(Root / "source.txt"));
		ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return true; });
		EXPECT_TRUE(Source->DeleteItem(Survivor));
		EXPECT_FALSE(std::filesystem::exists(Root / "source.txt"));
	}

	TEST_F(FContentBrowserDataTests, ShutdownRejectsDirectProviderOperations)
	{
		auto Item = File();
		auto* Source = Item.GetOwnerDataSource();
		ASSERT_NE(nullptr, Source);
		Editor->RequestShutdown();
		EXPECT_EQ(Source, Item.GetOwnerDataSource());
		FContentBrowserItemData Out;
		EXPECT_FALSE(Source->RenameItem(Item, "other.txt", Out));
		EXPECT_TRUE(std::filesystem::exists(Root / "source.txt"));
	}
	TEST_F(FContentBrowserDataTests, AdditionalProviderWorksWithoutBuiltinDispatchChanges)
	{
		TStrongObjectPtr<FProbeContentSource> Probe(NewObject<FProbeContentSource>(Editor.Get(), {}));
		Extras.emplace_back(Probe.Get());
		Probe->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		std::vector<FContentBrowserItem> Items;
		Data->EnumerateItemsUnderPath("/Probe/", {}, [&](FContentBrowserItem&& Item) {
			if (Item.GetVirtualPath() == "/Probe/Item") Items.push_back(std::move(Item));
			return true;
		});
		ASSERT_EQ(1u, Items.size());
		EXPECT_TRUE(Data->BulkCopyItems(Items.front().InternalItems, "/unused"));
		EXPECT_EQ(1, Probe->Copies);
		auto FileItem = File();
		std::array Mixed{Items.front().InternalItems.front(), FileItem};
		EXPECT_TRUE(Data->BulkCopyItems(Mixed, "/unused"));
		EXPECT_EQ(2, Probe->Copies);
		Probe->Shutdown();
	}
	TEST_F(FContentBrowserDataTests, SingleItemScopeMatchesVirtualDirectoryBoundaries)
	{
		auto* Source = Data->GetActiveDataSource("Asset");
		ASSERT_NE(Source, nullptr);
		struct FCase { const char* Scope; const char* Path; bool Direct; bool Recursive; };
		for (const FCase Case : {
			FCase{"/", "/Root", true, true}, {"/", "/Root/Child", false, true}, {"/", "/", false, false},
			{"/Game/", "/Game/Child/", true, true}, {"/Game", "/Game", false, false},
			{"/Game", "/Game/Sub/A.A", false, true}, {"/Game", "/GameOther/A.A", false, false},
			{"/Game", "/game/A.A", false, false}, {"/Game", "/Game/Sub/../A.A", true, true},
			{"/Game", "/Game/../Else/A.A", false, false}, {"/Game/./", "/Game//A.A", true, true}})
		{
			SCOPED_TRACE(std::string(Case.Scope) + " -> " + Case.Path);
			FContentBrowserItemData Item(*Source, EContentBrowserItemFlags::Type_File, Case.Path, "test", {}, {});
			FContentBrowserDataCompiledFilter Filter;
			Source->CompileFilter(Case.Scope, {}, Filter);
			EXPECT_EQ(Source->DoesItemPassFilter(Item, Filter), Case.Direct);
			Filter.Filter.bRecursive = true;
			EXPECT_EQ(Source->DoesItemPassFilter(Item, Filter), Case.Recursive);
		}
	}

	TEST_F(FContentBrowserDataTests, AssetDirectoryEnumerationUsesVirtualScopeAcrossNestedMounts)
	{
		const std::string Scope = "/ProviderTests/ScopeAliases";
		const auto Nested = Root / "ScopeAliases" / "Nested";
		std::filesystem::create_directories(Nested);
		Testing::RegisterMountPointForTests("/ScopeAlias/", Nested.generic_string() + "/");
		auto MakeAsset = [](const std::string& Name) {
			FPackagePath Path;
			EXPECT_TRUE(FPackagePath::TryCreate(Name, Path));
			return NewObject<DObject>(CreatePackage(Path), "Asset")->GetObjectPath();
		};
		const auto Direct = MakeAsset(Scope + "/Direct");
		const auto Child = MakeAsset(Scope + "/Child/Inside");
		const auto Foreign = MakeAsset("/ScopeAlias/Outside");
		auto* Source = Data->GetActiveDataSource("Asset");
		ASSERT_NE(Source, nullptr);
		FContentBrowserDataCompiledFilter Filter;
		Source->CompileFilter(Scope, {.bRecursive = true}, Filter);
		const auto PhysicalRows = Filter.CompiledFilters.at(Source)->Capture({}).Items;
		ASSERT_TRUE(std::ranges::any_of(PhysicalRows, [&](const auto& Row) { return Row.GetVirtualPath() == Foreign; }));
		for (bool Recursive : {false, true})
		{
			std::vector<std::string> Rows;
			Source->EnumerateItemsUnderPath(Scope, {.bRecursive = Recursive}, [&](FContentBrowserItemData&& Item) {
				if (Item.GetItemType() == EContentBrowserItemFlags::Type_File) Rows.push_back(Item.GetVirtualPath());
				return true;
			});
			std::vector<std::string> Expected{Direct};
			if (Recursive) Expected.push_back(Child);
			std::ranges::sort(Expected);
			std::ranges::sort(Rows);
			EXPECT_EQ(Rows, Expected);
		}
	}

	TEST_F(FContentBrowserDataTests, FileCaptureHonorsCancellationAndToleratesRemovedDirectories)
	{
		auto* Source = Data->GetActiveDataSource("File");
		ASSERT_NE(Source, nullptr);
		Tasks::FCancellationToken Canceled;
		Canceled.Cancel();
		for (bool Recursive : {false, true})
		{
			const auto Directory = Root / "Transient";
			std::filesystem::create_directory(Directory);
			std::ofstream(Directory / "entry.txt") << "entry";
			FContentBrowserDataCompiledFilter Filter;
			Source->CompileFilter("/ProviderTests/Transient", {.bRecursive = Recursive}, Filter);
			const auto& Capture = Filter.CompiledFilters.at(Source);
			ASSERT_FALSE(Capture->Capture({}).Items.empty());
			EXPECT_TRUE(Capture->Capture(Canceled).Items.empty());
			std::filesystem::remove(Directory / "entry.txt");
			std::filesystem::remove(Directory);
			const auto Missing = Capture->Capture({});
			EXPECT_TRUE(Missing.Items.empty());
			EXPECT_TRUE(Missing.Diagnostics.empty());

			std::ofstream(Directory) << "no longer a directory";
			const auto Invalid = Capture->Capture({});
			EXPECT_TRUE(Invalid.Items.empty());
			ASSERT_FALSE(Invalid.Diagnostics.empty());
			EXPECT_EQ(Invalid.Diagnostics.front().Kind, EEnumerationDiagnosticKind::Traversal);
			std::filesystem::remove(Directory);
		}
	}

	TEST_F(FContentBrowserDataTests, RetainedNativeFiltersDistinguishCaptureFromLiveEnumeration)
	{
		const std::string Scope = "/ProviderTests/Visibility";
		std::filesystem::create_directories(Root / "Visibility");
		std::ofstream(Root / "Visibility/first.txt") << "first";
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Scope + "/Package", Path));
		auto* Package = CreatePackage(Path);
		auto* First = NewObject<DObject>(Package, "First");
		const std::string FirstPath = First->GetObjectPath();
		FContentBrowserDataCompiledFilter Old;
		Data->CompileFilter(Scope, {}, Old);
		auto* Asset = Data->GetActiveDataSource("Asset");
		auto* File = Data->GetActiveDataSource("File");
		ASSERT_NE(Asset, nullptr);
		ASSERT_NE(File, nullptr);
		auto Captured = [&](auto* Source) {
			std::vector<std::string> Rows;
			for (const auto& Item : Old.CompiledFilters.at(Source)->Capture({}).Items) Rows.push_back(Item.GetVirtualPath());
			return Rows;
		};
		auto Live = [&](auto* Source) {
			std::vector<std::string> Rows;
			Source->EnumerateItemsMatchingFilter(Old, [&](FContentBrowserItemData&& Item) { Rows.push_back(Item.GetVirtualPath()); return true; });
			return Rows;
		};
		std::filesystem::rename(Root / "Visibility/first.txt", Root / "Visibility/second.txt");
		const auto SecondPath = NewObject<DObject>(Package, "Second")->GetObjectPath();
		MarkObjectHierarchyAsGarbage(First);
		EXPECT_EQ(Captured(Asset), std::vector<std::string>{FirstPath});
		EXPECT_EQ(Live(Asset), std::vector<std::string>{SecondPath});
		const std::vector<std::string> CurrentFile{Scope + "/second.txt"};
		EXPECT_EQ(Captured(File), CurrentFile);
		EXPECT_EQ(Live(File), CurrentFile);
		{
			Testing::FScopedMountRegistryFixture Replacement;
			Testing::RegisterMountPointForTests("/ProviderTests/", (Root / "Target").generic_string() + "/");
			std::filesystem::create_directories(Root / "Target/Visibility");
			std::ofstream(Root / "Target/Visibility/remounted.txt") << "replacement";
			EXPECT_EQ(Captured(File), CurrentFile);
			EXPECT_EQ(Live(File), std::vector<std::string>{Scope + "/remounted.txt"});
		}
	}

	TEST_F(FContentBrowserDataTests, CompiledScopesFollowCurrentMountsAfterReplacementAndRestoration)
	{
		FContentBrowserDataCompiledFilter Filter;
		Data->CompileFilter("/ProviderTests/", {}, Filter);
		int Rows = 0;
		auto Collect = [&](FContentBrowserItem&&) { ++Rows; return true; };
		{
			Testing::FScopedMountRegistryFixture Temporary;
			Data->EnumerateItemsMatchingFilter(Filter, Collect);
			EXPECT_EQ(0, Rows);
		}
		Data->EnumerateItemsMatchingFilter(Filter, Collect);
		EXPECT_GT(Rows, 0);
	}
	TEST_F(FContentBrowserDataTests, InvalidatedPayloadReleasesWhenItsLastSnapshotIsReleased)
	{
		struct FPayload final : IContentBrowserItemDataPayload
		{
		};
		auto Payload = std::make_shared<FPayload>();
		std::weak_ptr<FPayload> Weak = Payload;
		auto* Source = Data->GetActiveDataSource(FName("File"));
		ASSERT_NE(nullptr, Source);
		FContentBrowserItemData Item(*Source, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Misc, "/opaque", {}, {}, Payload);
		Payload.reset();
		EXPECT_FALSE(Weak.expired());
		Data->DeactivateDataSource(FName("File"));
		EXPECT_EQ(Source, Item.GetOwnerDataSource());
		Item = {};
		EXPECT_TRUE(Weak.expired());
	}
	TEST_F(FContentBrowserDataTests, RetirementInMutationPolicyCannotAuthorizeFileWrites)
	{
		auto* Source = Data->GetActiveDataSource(FName("File"));
		ASSERT_NE(nullptr, Source);
		FContentBrowserItem Item = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::File, .VirtualPath = "/ProviderTests/source.txt", .PhysicalPath = (Root / "source.txt").generic_string()};
		FContentBrowserOperationContext Host;
		Host.CanMutateContent = [&] { Data->DeactivateDataSource(FName("File")); return true; };
		auto Handle = Source->BindItemData(*Item.GetPrimaryInternalItem(), Host);
		FContentBrowserItemData Out;
		EXPECT_FALSE(Source->RenameItem(Handle, "retired.txt", Out));
		EXPECT_TRUE(std::filesystem::exists(Root / "source.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "retired.txt"));
	}
	TEST_F(FContentBrowserDataTests, LogicalFoldersMergeContributorsWithDifferentPhysicalPayloads)
	{
		TStrongObjectPtr<FProbeContentSource> Probe(NewObject<FProbeContentSource>(Editor.Get(), {}));
		Extras.emplace_back(Probe.Get());
		Probe->Kind = EContentBrowserItemKind::Folder;
		Probe->ItemPath = "/ProviderTests/Sub";
		Probe->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		auto Items = Enumerate();
		const auto Folder = std::ranges::find_if(Items, [](const auto& Item) { return Item.GetVirtualPath() == "/ProviderTests/Sub"; });
		ASSERT_NE(Items.end(), Folder);
		EXPECT_EQ(2u, Folder->InternalItems.size());
	}
	TEST_F(FContentBrowserDataTests, ItemFacadeRejectsInPlaceCopyAndExactPathQueriesReturnOnlyTheirTarget)
	{
		std::vector<FContentBrowserItem> Exact;
		Data->EnumerateItemsAtPath("/ProviderTests/source.txt", [&](FContentBrowserItem&& Item) { Exact.push_back(std::move(Item)); return true; });
		ASSERT_EQ(1u, Exact.size());
		EXPECT_EQ("/ProviderTests/source.txt", Exact.front().InternalItems.front().GetVirtualPath());
		EXPECT_FALSE(Exact.front().CanCopy("/ProviderTests/"));
		EXPECT_FALSE(Exact.front().Copy("/ProviderTests/"));
		size_t Files = 0;
		for (const auto& Entry : std::filesystem::directory_iterator(Root))
			if (Entry.path().extension() == ".txt") ++Files;
		EXPECT_EQ(1u, Files);
		FContentBrowserItem Renamed;
		EXPECT_TRUE(Exact.front().Rename("facade.txt", Renamed));
		EXPECT_EQ("/ProviderTests/facade.txt", Renamed.GetVirtualPath());
		EXPECT_TRUE(Renamed.Move("/ProviderTests/Target/"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/facade.txt"));
	}
	TEST_F(FContentBrowserDataTests, HostMutationPolicyIsRevalidatedAfterCapabilityQueries)
	{
		auto* Source = Data->GetActiveDataSource(FName("File"));
		ASSERT_NE(nullptr, Source);
		FContentBrowserItem Item = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::File, .PhysicalPath = (Root / "source.txt").generic_string()};
		bool Allowed = true;
		FContentBrowserOperationContext Host;
		Host.CanMutateContent = [&] { return Allowed; };
		auto Handle = Source->BindItemData(*Item.GetPrimaryInternalItem(), Host);
		EXPECT_TRUE(Source->CanRenameItem(Handle, "changed.txt"));
		Allowed = false;
		FContentBrowserItemData Out;
		EXPECT_FALSE(Source->RenameItem(Handle, "changed.txt", Out));
		EXPECT_TRUE(std::filesystem::exists(Root / "source.txt"));
	}
	TEST_F(FContentBrowserDataTests, OneProviderBatchesDifferentCapturesAndRechecksEveryMutationPolicy)
	{
		std::ofstream(Root / "second.txt") << "second";
		auto* Source = Data->GetActiveDataSource(FName("File"));
		ASSERT_NE(nullptr, Source);
		bool Allowed = true;
		FContentBrowserOperationContext Host;
		Host.CanMutateContent = [&] { return Allowed; };
		FContentBrowserItem First = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::File, .PhysicalPath = (Root / "source.txt").generic_string()};
		FContentBrowserItem Second = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::File, .PhysicalPath = (Root / "second.txt").generic_string()};
		const std::array Handles{Source->BindItemData(*First.GetPrimaryInternalItem()), Source->BindItemData(*Second.GetPrimaryInternalItem(), Host)};
		Allowed = false;
		EXPECT_FALSE(Data->BulkCopyItems(Handles, "/ProviderTests/Target/"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/source.txt"));
		Allowed = true;
		EXPECT_TRUE(Data->BulkCopyItems(Handles, "/ProviderTests/Target/"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/source.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/second.txt"));
	}
	TEST_F(FContentBrowserDataTests, DuplicateSourceNamesCannotReplaceAnActiveProvider)
	{
		auto* Original = Data->GetActiveDataSource(FName("File"));
		ASSERT_NE(nullptr, Original);
		TStrongObjectPtr<FProbeContentSource> Duplicate(NewObject<FProbeContentSource>(Editor.Get(), {}));
		Extras.emplace_back(Duplicate.Get());
		Duplicate->Name = "File";
		Duplicate->Initialize();
		EXPECT_FALSE(Data->ActivateDataSource(FName("File")));
		EXPECT_EQ(Original, Data->GetActiveDataSource(FName("File")));
		Duplicate->Shutdown();
		EXPECT_TRUE(Data->ActivateDataSource(FName("File")));
	}
	TEST_F(FContentBrowserDataTests, DirectAssetToolsPublishExactRowsOnceWithoutBrowserCommandReplay)
	{
		auto Flush = [&] {
			PublishedUpdates.clear();
			(void)CaptureAssetQuerySnapshot();
			ProcessThreadUntilIdle();
			Data->Tick(0.f);
		};
		auto Count = [&](EContentBrowserItemUpdateType Kind, std::string_view Path) {
			return std::ranges::count_if(PublishedUpdates, [&](const auto& Update) {
				return Update.GetUpdateType() == Kind && Update.GetItemData().GetVirtualPath() == Path;
			});
		};
		Flush();
		auto* Asset = IAssetTools::Get().CreateAsset("Direct", "/ProviderTests", DObject::StaticClass(), nullptr);
		ASSERT_NE(nullptr, Asset);
		const std::string Original = Asset->GetObjectPath();
		Flush();
		EXPECT_EQ(1, Count(EContentBrowserItemUpdateType::Added, Original));
		auto* Copy = IAssetTools::Get().DuplicateAsset("DirectCopy", "/ProviderTests", Asset);
		ASSERT_NE(nullptr, Copy);
		Flush();
		EXPECT_EQ(1, Count(EContentBrowserItemUpdateType::Added, Copy->GetObjectPath()));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		Flush();
		const FAssetRenameData Rename(TWeakObjectPtr<DObject>(Asset), "/ProviderTests", "DirectRenamed");
		ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
		Flush();
		EXPECT_EQ(1, Count(EContentBrowserItemUpdateType::Moved, Asset->GetObjectPath()));
		EXPECT_EQ(0, Count(EContentBrowserItemUpdateType::Added, Asset->GetObjectPath()));
		EXPECT_TRUE(std::ranges::any_of(PublishedUpdates, [&](const auto& Update) {
			return Update.GetUpdateType() == EContentBrowserItemUpdateType::Moved && Update.GetPreviousVirtualPath() == Original;
		}));
		Flush();
		EXPECT_TRUE(PublishedUpdates.empty());
		bool Refreshed = false;
		FTopLevelAssetPath OriginalPath;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Original, OriginalPath));
		ASSERT_TRUE(FindAssetExact(OriginalPath));
		const auto RefreshHandle = Data->OnItemDataRefreshed().AddLambda([&] { Refreshed = true; });
		struct FUnsubscribe { DContentBrowserDataSubsystem* Data; FDelegateHandle Handle; ~FUnsubscribe() { Data->OnItemDataRefreshed().Remove(Handle); } } Subscription{Data, RefreshHandle};
		auto* Source = Cast<DContentBrowserAssetDataSource>(Data->GetActiveDataSource(FName("Asset")));
		ASSERT_NE(Source, nullptr);
		ASSERT_TRUE(Source->FixUpRedirectorsInFolder("/ProviderTests/", {}));
		Flush();
		EXPECT_FALSE(Refreshed);
		EXPECT_EQ(1, Count(EContentBrowserItemUpdateType::Removed, Original));
		EXPECT_FALSE(FindAssetExact(OriginalPath));
		Flush();
		EXPECT_TRUE(PublishedUpdates.empty());
	}

	TEST_F(FContentBrowserDataTests, CommittedOperationsPublishIncrementalUpdatesAndFailuresPublishNothing)
	{
		auto Handle = File();
		auto* Source = Handle.GetOwnerDataSource();
		ASSERT_NE(nullptr, Source);
		const std::array Items{Handle};
		EXPECT_TRUE(Data->BulkCopyItems(Items, "/ProviderTests/Target/"));
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
		EXPECT_TRUE(std::ranges::any_of(PublishedUpdates, [](const auto& Update) {
			return Update.GetUpdateType() == EContentBrowserItemUpdateType::Added
				   && Update.GetItemData().GetVirtualPath() == "/ProviderTests/Target/source.txt";
		}));
		FContentBrowserItemData Out;
		EXPECT_TRUE(Source->RenameItem(Handle, "delta.txt", Out));
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
		EXPECT_TRUE(std::ranges::any_of(PublishedUpdates, [](const auto& Update) {
			return Update.GetUpdateType() == EContentBrowserItemUpdateType::Moved
				   && Update.GetPreviousVirtualPath() == "/ProviderTests/source.txt"
				   && Update.GetItemData().GetVirtualPath() == "/ProviderTests/delta.txt";
		}));
		// Successful writes restart the independent filesystem baseline. Wait for
		// that publication before attributing later notifications to a rejected write.
		for (int I = 0; I < 100; ++I) { (PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.5f)); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
		int Events = 0;
		const auto Changed = Data->OnItemDataUpdated().AddLambda([&](auto) { ++Events; });
		FContentBrowserItemData Invalid;
		EXPECT_FALSE(Source->RenameItem(Out, "", Invalid));
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
		EXPECT_EQ(0, Events);
		Data->OnItemDataUpdated().Remove(Changed);
		EXPECT_TRUE(PublishedUpdates.empty());
	}
	TEST_F(FContentBrowserDataTests, RetiringAProviderDropsUndeliveredCapturedItems)
	{
		std::ofstream(Root / "second.txt") << "second";
		size_t Files = 0;
		Data->EnumerateItemsUnderPath("/ProviderTests/", {}, [&](FContentBrowserItem&& Item) {
			if (!Item.IsFolder() && !Item.IsAsset())
			{
				++Files;
				Data->DeactivateDataSource(FName("File"));
			}
			return true;
		});
		EXPECT_EQ(1u, Files);
	}
	TEST_F(FContentBrowserDataTests, BatchDispatchRechecksWithdrawalAfterAnotherProviderCallback)
	{
		TStrongObjectPtr<FProbeContentSource> A(NewObject<FProbeContentSource>(Editor.Get(), {}));
		TStrongObjectPtr<FProbeContentSource> B(NewObject<FProbeContentSource>(Editor.Get(), {}));
		Extras.emplace_back(A.Get());
		Extras.emplace_back(B.Get());
		A->Name = "SaveA";
		B->Name = "SaveB";
		A->Initialize();
		B->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("SaveA")));
		ASSERT_TRUE(Data->ActivateDataSource(FName("SaveB")));
		A->BeforeSave = [&] { Data->DeactivateDataSource(FName("SaveB")); };
		B->BeforeSave = [&] { Data->DeactivateDataSource(FName("SaveA")); };
		const std::array Handles{
			FContentBrowserItemData(*A, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Misc, "/SaveA/Item", {}, {}, nullptr),
			FContentBrowserItemData(*B, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Misc, "/SaveB/Item", {}, {}, nullptr)
		};
		const auto Result = Data->BulkSaveItems(Handles, EContentBrowserItemSaveFlags::None);
		EXPECT_TRUE(Result);
		EXPECT_EQ(1, A->Saves);
		EXPECT_EQ(0, B->Saves);
		A->BeforeSave = {};
		B->BeforeSave = {};
	}
	TEST_F(FContentBrowserDataTests, RegistrationRetainsAnInstanceUntilWithdrawalAndMembershipRelease)
	{
		auto* Source = NewObject<FProbeContentSource>(Editor.Get(), {});
		TWeakObjectPtr<FProbeContentSource> Weak(Source);
		Source->Initialize();
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_NE(nullptr, Weak.Get());
		EXPECT_TRUE(Data->ActivateDataSource(FName("Probe")));
		Source->Shutdown();
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(nullptr, Weak.Get());
	}
	TEST_F(FContentBrowserDataTests, AssetSaveFlagsUseTheExistingPackagePolicy)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/SaveAsset", Path));
		auto* Asset = CreateTestAsset(Path.GetView());
		ASSERT_NE(nullptr, Asset);
		auto* Source = Data->GetActiveDataSource(FName("Asset"));
		ASSERT_NE(nullptr, Source);
		FContentBrowserItem Item = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::Asset, .VirtualPath = Asset->GetObjectPath(), .PackagePath = Path};
		const auto Handle = Source->BindItemData(*Item.GetPrimaryInternalItem());
		const std::array Items{Handle};
		EXPECT_TRUE(Source->CanSaveItem(Handle, EContentBrowserItemSaveFlags::SaveOnlyIfDirty));
		EXPECT_TRUE(Source->SaveItem(Handle, EContentBrowserItemSaveFlags::SaveOnlyIfDirty));
		Asset->MarkPackageDirty();
		EXPECT_TRUE(Data->BulkSaveItems(Items, EContentBrowserItemSaveFlags::SaveOnlyIfDirty | EContentBrowserItemSaveFlags::SaveOnlyIfLoaded));
		EXPECT_FALSE(Asset->GetPackage()->IsDirty());
		EXPECT_TRUE(std::filesystem::exists(Root / "SaveAsset.dasset"));
		EXPECT_TRUE(Source->CanSaveItem(Handle, EContentBrowserItemSaveFlags::SaveOnlyIfLoaded));
		EXPECT_TRUE(Data->BulkSaveItems(Items, EContentBrowserItemSaveFlags::SaveOnlyIfLoaded));
		EXPECT_FALSE(Source->CanSaveItem(Handle, static_cast<EContentBrowserItemSaveFlags>(4)));
		EXPECT_TRUE(Data->BulkSaveItems(Items, EContentBrowserItemSaveFlags::None));
		Asset->MarkPackageDirty();
		Testing::RegisterMountPointForTests("/ProviderTests/", Root.generic_string() + "/", true, false);
		EXPECT_FALSE(Source->CanSaveItem(Handle, EContentBrowserItemSaveFlags::None));
		EXPECT_FALSE(Data->BulkSaveItems(Items, EContentBrowserItemSaveFlags::SaveOnlyIfDirty));
		EXPECT_TRUE(Asset->GetPackage()->IsDirty());
	}
	TEST_F(FContentBrowserDataTests, AssetBulkSaveKeepsCommittedPackagesAndContinuesMissingPackage)
	{
		auto* Source = Data->GetActiveDataSource(FName("Asset"));
		ASSERT_NE(nullptr, Source);
		std::vector<FContentBrowserItemData> Items;
		std::vector<FContentChangeBatch> Outer, Inner;
		auto* Nested = CreateTestAsset("/ProviderTests/NestedSave");
		ASSERT_NE(Nested, nullptr);
		const auto NestedItem = ItemAt(Nested->GetObjectPath(), {
			.NotifyContentMutation = [&](FContentChangeBatch Batch) { Inner.push_back(std::move(Batch)); }});
		FContentBrowserOperationContext Host;
		Host.NotifyContentMutation = [&](FContentChangeBatch Batch) { Outer.push_back(std::move(Batch)); };
		Host.ReportDiagnostic = [&](ELogLevel Level, std::string_view Message) {
			if (Level < ELogLevel::Error) return;
			EXPECT_TRUE(Message.contains("/ProviderTests/10Missing"));
			EXPECT_TRUE(NestedItem.Save(EContentBrowserItemSaveFlags::SaveOnlyIfDirty));
		};
		for (const auto* Name : {"20Last", "10Missing", "00First"})
		{
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/" + std::string(Name), Path));
			std::string VirtualPath = Path.ToString() + "." + Name;
			if (std::string_view(Name) != "10Missing")
			{
				auto* Asset = CreateTestAsset(Path.GetView());
				ASSERT_NE(nullptr, Asset);
				VirtualPath = Asset->GetObjectPath();
			}
			FContentBrowserItem Description = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::Asset, .VirtualPath = VirtualPath, .PackagePath = Path};
			Items.push_back(Source->BindItemData(*Description.GetPrimaryInternalItem(), Host));
		}
		const auto Result = Data->BulkSaveItems(Items, EContentBrowserItemSaveFlags::SaveOnlyIfDirty);
		EXPECT_TRUE(Result);
		ASSERT_EQ(Inner.size(), 1u);
		ASSERT_EQ(Inner.front().Changes.size(), 1u);
		EXPECT_EQ(Inner.front().Changes.front().NewAssetPath, "/ProviderTests/NestedSave");
		ASSERT_EQ(Outer.size(), 1u);
		EXPECT_EQ(Outer.front().Changes.size(), 2u);
		EXPECT_TRUE(std::filesystem::exists(Root / "00First.dasset"));
		EXPECT_TRUE(std::filesystem::exists(Root / "20Last.dasset"));
		EXPECT_FALSE(std::filesystem::exists(Root / "10Missing.dasset"));
		const auto FileData = File();
		EXPECT_FALSE(FileData.GetOwnerDataSource()->CanSaveItem(FileData, EContentBrowserItemSaveFlags::None));
		EXPECT_FALSE(FileData.GetOwnerDataSource()->CanDuplicateItem(FileData));
	}
	TEST_F(FContentBrowserDataTests, BulkSavePreservesIndependentCommitsAroundWriteConflict)
	{
		auto* Source = Data->GetActiveDataSource(FName("Asset"));
		ASSERT_NE(nullptr, Source);
		std::vector<FContentBrowserItemData> Items;
		for (const auto* Name : {"00Committed", "10Fault", "20Independent"})
		{
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/" + std::string(Name), Path));
			auto* Asset = CreateTestAsset(Path.GetView());
			ASSERT_NE(nullptr, Asset);
			FContentBrowserItem Description = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::Asset, .VirtualPath = Asset->GetObjectPath(), .PackagePath = Path};
			Items.push_back(Source->BindItemData(*Description.GetPrimaryInternalItem()));
		}
		auto Access = FPackageFileAccess::TryReadPackage(Root / "10Fault.dasset");
		ASSERT_TRUE(Access);
		const auto Result = Data->BulkSaveItems(Items, EContentBrowserItemSaveFlags::SaveOnlyIfDirty);
		EXPECT_TRUE(Result);
		EXPECT_TRUE(std::filesystem::exists(Root / "00Committed.dasset"));
		EXPECT_TRUE(std::filesystem::exists(Root / "20Independent.dasset"));
		EXPECT_FALSE(std::filesystem::exists(Root / "10Fault.dasset"));
	}
	TEST_F(FContentBrowserDataTests, CopyRetainsEarlierFileCommitAndRetriesOnlyFailedInput)
	{
		std::ofstream(Root / "source.txt", std::ios::binary).write("hello\0world", 11);
		std::ofstream(Root / "second.txt") << "second";
		std::ofstream(Root / "Target/second.txt") << "occupied";
		const auto Inputs = ItemsAt({"/ProviderTests/source.txt", "/ProviderTests/second.txt"});
		ASSERT_EQ(2u, Inputs.size());
		const auto Result = Data->BulkCopyItems(Inputs, "/ProviderTests/Target/");
		EXPECT_TRUE(Result);
		std::ifstream Copied(Root / "Target/source.txt", std::ios::binary);
		EXPECT_EQ(std::string(std::istreambuf_iterator<char>(Copied), {}), std::string("hello\0world", 11));
		EXPECT_TRUE(std::filesystem::exists(Root / "source.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/second_Copy.txt"));
		std::string Existing;
		std::ifstream(Root / "Target/second.txt") >> Existing;
		EXPECT_EQ(Existing, "occupied");
		std::filesystem::remove(Root / "Target/second.txt");
		EXPECT_TRUE(Data->BulkCopyItems(std::span{Inputs}.last(1), "/ProviderTests/Target/"));
	}
	TEST_F(FContentBrowserDataTests, MoveRetainsEarlierCommitAndLeavesConflictingSource)
	{
		std::ofstream(Root / "a.txt") << "a";
		std::ofstream(Root / "b.txt") << "b";
		std::ofstream(Root / "Target/b.txt") << "occupied";
		const auto Inputs = ItemsAt({"/ProviderTests/a.txt", "/ProviderTests/b.txt"});
		const auto Result = Data->BulkMoveItems(Inputs, "/ProviderTests/Target/");
		EXPECT_TRUE(Result);
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/a.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "a.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "b.txt"));
	}
	TEST_F(FContentBrowserDataTests, FileSourceLeavesNonemptyFolderAndItsContentsIntact)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/FileOwnerFolder/Owned", Path));
		auto* Asset = CreateTestAsset(Path.GetView());
		ASSERT_NE(nullptr, Asset);
		auto* AssetSource = Data->GetActiveDataSource(FName("Asset"));
		FContentBrowserItem Description = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::Asset, .VirtualPath = Asset->GetObjectPath(), .PackagePath = Path};
		const auto AssetData = AssetSource->BindItemData(*Description.GetPrimaryInternalItem());
		ASSERT_TRUE(Data->BulkSaveItems(std::span{&AssetData, 1}, EContentBrowserItemSaveFlags::SaveOnlyIfDirty));
		std::ofstream(Root / "FileOwnerFolder/note.txt") << "ordinary";
		const auto Rows = Enumerate();
		const auto Folder = std::ranges::find_if(Rows, [](const auto& Row) { return Row.GetVirtualPath() == "/ProviderTests/FileOwnerFolder"; });
		ASSERT_NE(Rows.end(), Folder);
		const auto FileOwner = std::ranges::find_if(Folder->InternalItems, [](const auto& Item) { return Item.GetOwnerDataSource()->GetDataSourceName() == FName("File"); });
		ASSERT_NE(Folder->InternalItems.end(), FileOwner);
		auto* FileSource = FileOwner->GetOwnerDataSource();
		const auto Result = FileSource->BulkDeleteItems(std::span{&*FileOwner, 1});
		EXPECT_FALSE(Result);
		EXPECT_TRUE(std::filesystem::exists(Root / "FileOwnerFolder/note.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "FileOwnerFolder/Owned.dasset"));
	}
	TEST_F(FContentBrowserDataTests, FileSourceDeletesSelectedEmptyFolderWithoutAssetModel)
	{
		std::filesystem::create_directory(Root / "EmptyDelete");
		const auto Rows = Enumerate();
		const auto Folder = std::ranges::find_if(Rows, [](const auto& Row) { return Row.GetVirtualPath() == "/ProviderTests/EmptyDelete"; });
		ASSERT_NE(Folder, Rows.end());
		const auto Items = Folder->GetInternalItems();
		const auto FileItem = std::ranges::find_if(Items, [](const auto& Item) { return Item.GetOwnerDataSource()->GetDataSourceName() == FName("File"); });
		ASSERT_NE(FileItem, Items.end());
		ObjectTools::SetDeletePrompt([](auto* Model, auto Paths, auto) { return !Model && Paths.size() == 1; });
		ASSERT_TRUE(FileItem->GetOwnerDataSource()->DeleteItem(*FileItem));
		EXPECT_FALSE(std::filesystem::exists(Root / "EmptyDelete"));
	}
	TEST_F(FContentBrowserDataTests, NativeAssetAndFileBatchConfirmsEachProviderSeparately)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/MixedAsset", Path));
		auto* Asset = CreateTestAsset(Path.GetView());
		ASSERT_NE(nullptr, Asset);
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto Batch = ItemsAt({"/ProviderTests/source.txt", Asset->GetObjectPath()});
		ASSERT_EQ(2u, Batch.size());
		EXPECT_NE(Batch[0].GetOwnerDataSource(), Batch[1].GetOwnerDataSource());
		ASSERT_TRUE(Data->BulkCopyItems(Batch, "/ProviderTests/Target/"));
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
		EXPECT_TRUE(std::ranges::any_of(PublishedUpdates, [](const auto& Update) {
			auto* Owner = Update.GetItemData().GetOwnerDataSource();
			return (static_cast<uint16>(Update.GetItemData().GetItemFlags()) & static_cast<uint16>(EContentBrowserItemFlags::Category_Asset)) != 0 && Owner && Owner->GetDataSourceName() == FName("Asset");
		}));
		EXPECT_TRUE(std::filesystem::exists(Root / "Target/source.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/MixedAsset.dasset"));
		FPackagePath CopiedPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Target/MixedAsset", CopiedPath));
		ASSERT_NE(FindResidentPackage(CopiedPath), nullptr);
		EXPECT_TRUE(FindResidentPackage(CopiedPath)->IsDirty());
		auto* CopiedObject = FindResidentPackage(CopiedPath)->FindTopLevelAsset(FName("MixedAsset"));
		ASSERT_NE(CopiedObject, nullptr);
		bool OpenedCopy = false;
		const auto CopyRow = ItemAt(CopiedObject->GetObjectPath(), {
			.OpenAsset = [&](const std::string& ObjectPath, const std::string& ClassName) {
				OpenedCopy = ObjectPath == CopiedObject->GetObjectPath() && ClassName == CopiedObject->GetClass()->GetQualifiedName().ToString();
				return OpenedCopy;
			}});
		EXPECT_TRUE(CopyRow.Edit());
		EXPECT_TRUE(OpenedCopy);
		EXPECT_TRUE(FindResidentPackage(CopiedPath)->IsDirty());
		EXPECT_FALSE(std::filesystem::exists(Root / "Target/MixedAsset.dasset"));
		int Assets = 0, Files = 0;
		ObjectTools::SetDeletePrompt([&](auto* Model, auto Paths, auto) {
			if (Model) { ++Assets; EXPECT_TRUE(Paths.empty()); return false; }
			++Files;
			EXPECT_EQ(Paths.size(), 1u);
			return true;
		});
		EXPECT_TRUE(Data->BulkDeleteItems(Batch));
		EXPECT_EQ(Assets, 1);
		EXPECT_EQ(Files, 1);
		EXPECT_FALSE(std::filesystem::exists(Root / "source.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "MixedAsset.dasset"));
	}
	TEST_F(FContentBrowserDataTests, NativeFolderTemporaryContextValidatesNamesAndStopsAfterWithdrawal)
	{
		FContentBrowserItemDataTemporaryContext Pending;
		bool Allowed = true;
		int Notifications = 0;
		FContentBrowserOperationContext Host;
		Host.NotifyContentMutation = [&](FContentChangeBatch) { ++Notifications; };
		Host.CanMutateContent = [&] { return Allowed; };
		ASSERT_TRUE(Data->CreateFolder("/ProviderTests/New Folder", Pending, Host));
		EXPECT_EQ("/ProviderTests/New Folder", Pending.GetItemData().GetVirtualPath());
		EXPECT_NE(static_cast<uint16>(Pending.GetItemData().GetItemFlags()) & static_cast<uint16>(EContentBrowserItemFlags::Temporary_Creation), 0);
		EXPECT_FALSE(std::filesystem::exists(Root / "New Folder"));
		EXPECT_FALSE(Pending.ValidateItem("../escape"));
		FContentBrowserItemData Created;
		EXPECT_FALSE(Pending.FinalizeItem("../escape", Created));
		Allowed = false;
		EXPECT_FALSE(Pending.FinalizeItem("Chosen", Created));
		EXPECT_FALSE(std::filesystem::exists(Root / "Chosen"));
		EXPECT_EQ(Notifications, 0);
		Allowed = true;
		ASSERT_TRUE(Pending.FinalizeItem("Chosen", Created));
		EXPECT_EQ(Notifications, 1);
		EXPECT_EQ("/ProviderTests/Chosen", Created.GetVirtualPath());
		EXPECT_NE(nullptr, Created.GetOwnerDataSource());
		EXPECT_EQ(static_cast<uint16>(Created.GetItemFlags()) & static_cast<uint16>(EContentBrowserItemFlags::Temporary_MASK), 0);
		EXPECT_TRUE(std::filesystem::is_directory(Root / "Chosen"));
		EXPECT_FALSE(Pending.FinalizeItem("Again", Created));
		ASSERT_TRUE(Data->CreateFolder("/ProviderTests/Another", Pending));
		ASSERT_TRUE(Data->DeactivateDataSource(FName("Asset")));
		EXPECT_FALSE(Pending.ValidateItem("Late"));
		EXPECT_FALSE(Pending.FinalizeItem("Late", Created));
		EXPECT_FALSE(std::filesystem::exists(Root / "Late"));
	}
	TEST_F(FContentBrowserDataTests, NativeFolderTemporaryContextRetriesNameConflicts)
	{
		FContentBrowserItemDataTemporaryContext Pending;
		ASSERT_TRUE(Data->CreateFolder("/ProviderTests/New Folder", Pending));
		std::filesystem::create_directory(Root / "Taken");
		FContentBrowserItemData Created;
		EXPECT_FALSE(Pending.FinalizeItem("Taken", Created));
		ASSERT_TRUE(Pending.FinalizeItem("Available", Created));
		EXPECT_TRUE(std::filesystem::is_directory(Root / "Available"));

	}
	TEST_F(FContentBrowserDataTests, NonphysicalSourceCreatesItemDataThroughTemporaryContext)
	{
		auto* Source = NewObject<FProbeContentSource>(Editor.Get(), {});
		Extras.emplace_back(Source);
		Source->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		FContentBrowserItemDataTemporaryContext Pending;
		ASSERT_TRUE(Data->CanCreateFolder("/ProbeFolders/New"));
		ASSERT_TRUE(Data->CreateFolder("/ProbeFolders/New", Pending));
		EXPECT_EQ(Source, Pending.GetItemData().GetOwnerDataSource());
		EXPECT_EQ(0, Source->CreatedFolders);
		FContentBrowserItemData Created;
		EXPECT_FALSE(Pending.FinalizeItem("../escape", Created));
		ASSERT_TRUE(Pending.FinalizeItem("Chosen", Created));
		EXPECT_EQ(1, Source->CreatedFolders);
		EXPECT_EQ(Source, Created.GetOwnerDataSource());
		EXPECT_EQ("/ProbeFolders/Chosen", Created.GetVirtualPath());
		std::string Physical;
		EXPECT_FALSE(Created.GetItemPhysicalPath(Physical));
		EXPECT_FALSE(Pending.ValidateItem("Again"));
		EXPECT_FALSE(Pending.FinalizeItem("Again", Created));
		EXPECT_EQ(1, Source->CreatedFolders);
	}

} // namespace

namespace
{
TEST_F(FContentBrowserDataTests, CompiledFiltersKeepSourcePartitionsAndRespectActiveProviders)
{
	std::ofstream(Root / "Sub/nested.txt") << "nested";
	FContentBrowserDataCompiledFilter Compiled;
	Data->CompileFilter("/ProviderTests/", {.Kind = EContentBrowserItemKind::File}, Compiled);
	ASSERT_EQ(Compiled.CompiledFilters.size(), 2u);
	for (const auto &[Source, Filter] : Compiled.CompiledFilters)
		EXPECT_NE(Filter, nullptr);
	std::vector<FContentBrowserItem> Items;
	auto Enumerate = [&]
	{
		Items.clear();
		Data->EnumerateItemsMatchingFilter(Compiled,
										   [&](FContentBrowserItem &&Item)
										   {
											   Items.push_back(std::move(Item));
											   return true;
										   });
	};
	Enumerate();
	ASSERT_EQ(Items.size(), 1u);
	EXPECT_EQ(Items.front().GetItemName(), "source.txt");
	ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
	Enumerate(); EXPECT_TRUE(Items.empty());
	ASSERT_TRUE(Data->ActivateDataSource(FName("File")));
	Enumerate(); EXPECT_EQ(1u, Items.size());
	Data->CompileFilter("/ProviderTests/", {.bRecursive = true, .Kind = EContentBrowserItemKind::File}, Compiled);
	Enumerate();
	ASSERT_EQ(Items.size(), 2u);
	EXPECT_TRUE(std::ranges::all_of(Items, [](const auto &Item) { return !Item.IsFolder() && !Item.IsAsset(); }));
}
} // namespace

namespace
{
	TEST_F(FContentBrowserDataTests, LogicalAndContributionKeysUseVirtualTypeAndSource)
	{
		auto* Asset=Data->GetActiveDataSource(FName("Asset"));
		auto* File=Data->GetActiveDataSource(FName("File"));
		ASSERT_NE(Asset, nullptr);
		ASSERT_NE(File, nullptr);
		FContentBrowserItemData AssetFolder(*Asset, EContentBrowserItemFlags::Type_Folder | EContentBrowserItemFlags::Category_Asset, "/ProviderTests/Sub/", "", "", {});
		FContentBrowserItemData FileFolder(*File, EContentBrowserItemFlags::Type_Folder | EContentBrowserItemFlags::Category_Misc, "/ProviderTests/./Sub", "", "", {});
		EXPECT_EQ(AssetFolder.GetItemKey(), FileFolder.GetItemKey());
		EXPECT_EQ(AssetFolder.GetItemKey().GetHash(), FileFolder.GetItemKey().GetHash());
		EXPECT_NE(AssetFolder.GetContributionKey(), FileFolder.GetContributionKey());
		FContentBrowserItemData First(*Asset, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Asset, "/ProviderTests/Shared", {}, {}, {});
		FContentBrowserItemData Same(*Asset, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Asset, "/ProviderTests/Shared", {}, {}, {});
		FContentBrowserItemData Other(*File, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Misc, "/ProviderTests/Shared", {}, {}, {});
		EXPECT_EQ(First.GetItemKey(), Same.GetItemKey());
		EXPECT_NE(First.GetItemKey(), Other.GetItemKey());
		EXPECT_NE(First.GetItemKey(), FContentBrowserItemKey(EContentBrowserItemFlags::Type_Folder, "/ProviderTests/Shared", {}));
		EXPECT_EQ(FContentBrowserItemDataKey(EContentBrowserItemFlags::Type_Folder, "/ProviderTests/Sub"),
			FContentBrowserItemDataKey(EContentBrowserItemFlags::Type_Folder | EContentBrowserItemFlags::Category_Asset | EContentBrowserItemFlags::Temporary_Creation, "/ProviderTests/Sub/"));
		EXPECT_NE(FContentBrowserItemDataKey(EContentBrowserItemFlags::Type_Folder, "/ProviderTests/Sub"),
			FContentBrowserItemDataKey(EContentBrowserItemFlags::Type_Folder, "/ProviderTests/sub"));
		const auto Logical=FileFolder.GetItemKey();
		const auto Captured=FileFolder.GetContributionKey();
		ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
		ASSERT_TRUE(Data->ActivateDataSource(FName("File")));
		EXPECT_EQ(FileFolder.GetItemKey(), Logical);
		EXPECT_EQ(FileFolder.GetContributionKey(), Captured);
		EXPECT_EQ(FileFolder.GetOwnerDataSource(), File);
		EXPECT_EQ(FContentBrowserItemData(*File, EContentBrowserItemFlags::Type_Folder | EContentBrowserItemFlags::Category_Misc, "/ProviderTests/Sub", "", "", {}).GetItemKey(), Logical);
		EXPECT_EQ(FContentBrowserItemData(*File, EContentBrowserItemFlags::Type_Folder | EContentBrowserItemFlags::Category_Misc, "/ProviderTests/Sub", "", "", {}).GetContributionKey(), Captured);
		std::unordered_set<FContentBrowserItemKey, FContentBrowserItemKeyHash> Keys{First.GetItemKey(), Same.GetItemKey(), Other.GetItemKey()};
		EXPECT_EQ(Keys.size(), 2u);
	}
}

namespace
{
	TEST_F(FContentBrowserDataTests, NativeAttributesPreservePrecisionAndMetadataAcrossDeactivation)
	{
		auto Item=File();
		FContentBrowserItemDataAttributeValue Value;
		ASSERT_TRUE(Item.GetItemAttribute(ContentBrowserItemAttributes::ItemDiskSize, Value));
		ASSERT_NE(Value.GetValue<uint64>(), nullptr);
		EXPECT_EQ(*Value.GetValue<uint64>(), std::filesystem::file_size(Root/"source.txt"));
		EXPECT_FALSE(Value.GetMetaData().has_value());
		ASSERT_TRUE(Item.GetItemAttribute(ContentBrowserItemAttributes::ItemDiskSize, Value, true));
		ASSERT_TRUE(Value.GetMetaData().has_value());
		EXPECT_EQ(Value.GetMetaData()->Suffix, "bytes");
		FContentBrowserItemDataAttributeValues Values;
		ASSERT_TRUE(Item.GetItemAttributes(Values));
		EXPECT_TRUE(Values.contains(std::string(ContentBrowserItemAttributes::LastWriteTime)));
		std::string Physical;
		ASSERT_TRUE(Item.GetItemPhysicalPath(Physical));
		EXPECT_EQ(Physical, (Root/"source.txt").generic_string());
		EXPECT_FALSE(Item.GetItemAttribute("Missing", Value));
		EXPECT_FALSE(Value.IsValid());
		ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
		Value=FContentBrowserItemDataAttributeValue("stale"); Physical="stale";
		EXPECT_TRUE(Item.GetItemAttribute(ContentBrowserItemAttributes::ItemDiskSize, Value));
		EXPECT_TRUE(Value.IsValid());
		EXPECT_TRUE(Item.GetItemAttributes(Values)); EXPECT_FALSE(Values.empty());
		EXPECT_TRUE(Item.GetItemPhysicalPath(Physical)); EXPECT_EQ((Root / "source.txt").generic_string(), Physical);
	}
	TEST_F(FContentBrowserDataTests, NonphysicalAttributesForwardTypedMetadata)
	{
		auto* Source=NewObject<FProbeContentSource>(Editor.Get(), {});
		Extras.emplace_back(Source); Source->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		FContentBrowserItem Item;
		Item.InternalItems.emplace_back(*Source, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Misc, "/Probe/Item", std::string{}, std::string{}, nullptr);
		FContentBrowserItemDataAttributeValue Value;
		ASSERT_TRUE(Item.GetItemAttribute("ProbeCounter", Value, true));
		ASSERT_NE(Value.GetValue<uint64>(), nullptr);
		EXPECT_EQ(*Value.GetValue<uint64>(), std::numeric_limits<uint64>::max()-1);
		ASSERT_TRUE(Value.GetMetaData().has_value());
		FContentBrowserItemDataAttributeValues Values;
		ASSERT_TRUE(Item.GetItemAttributes(Values));
		EXPECT_EQ(Values.size(), 1u);
		std::string Physical="stale";
		EXPECT_FALSE(Item.GetItemPhysicalPath(Physical)); EXPECT_TRUE(Physical.empty());
	}
}

namespace
{
	TEST_F(FContentBrowserDataTests, AttributeValuesKeepScalarTypesAndTreatNullTextAsAbsent)
	{
		FContentBrowserItemDataAttributeValue Signed(-7), Unsigned(7u), Boolean(true), Text("text"), Absent(static_cast<const char*>(nullptr));
		ASSERT_NE(Signed.GetValue<int64>(), nullptr); EXPECT_EQ(*Signed.GetValue<int64>(), -7);
		ASSERT_NE(Unsigned.GetValue<uint64>(), nullptr); EXPECT_EQ(*Unsigned.GetValue<uint64>(), 7u);
		ASSERT_NE(Boolean.GetValue<bool>(), nullptr); EXPECT_TRUE(*Boolean.GetValue<bool>());
		ASSERT_NE(Text.GetValue<std::string>(), nullptr); EXPECT_EQ(*Text.GetValue<std::string>(), "text");
		EXPECT_EQ(Text.GetValue<bool>(), nullptr); EXPECT_FALSE(Absent.IsValid());
	}
}

namespace
{
	TEST_F(FContentBrowserDataTests, ItemDataOwnsNamesFlagsAndDescriptionAfterWithdrawal)
	{
		auto* Source=Data->GetActiveDataSource(FName("File")); ASSERT_NE(Source, nullptr);
		FContentBrowserItemData Description(*Source, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Misc | EContentBrowserItemFlags::Temporary_Creation, "/ProviderTests/StorageName", "InternalName", "Visible name", nullptr);
		FContentBrowserItemData Folder(*Source, EContentBrowserItemFlags::Type_Folder | EContentBrowserItemFlags::Category_Misc, "/ProviderTests/Sub/", std::string{}, std::string{}, nullptr);
		EXPECT_EQ(Folder.GetItemType(), EContentBrowserItemFlags::Type_Folder); EXPECT_EQ(Folder.GetItemName(), "Sub");
		EXPECT_EQ(Description.GetItemName(), "InternalName"); EXPECT_EQ(Description.GetDisplayName(), "Visible name");
		EXPECT_NE(static_cast<uint16>(Description.GetItemFlags()) & static_cast<uint16>(EContentBrowserItemFlags::Temporary_MASK), 0);
		EXPECT_EQ(Description.GetItemType(), EContentBrowserItemFlags::Type_File);
		FContentBrowserItem Item; Item.InternalItems.push_back(Description);
		EXPECT_EQ(Item.GetItemName(), "InternalName"); EXPECT_EQ(Item.GetDisplayName(), "Visible name");
		EXPECT_EQ(Item.GetVirtualPath(), "/ProviderTests/StorageName");
		EXPECT_EQ(FContentBrowserItemKey(Item), FContentBrowserItemKey(Description));
		ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
		EXPECT_EQ(Description.GetOwnerDataSource(), Source); EXPECT_EQ(Description.GetDisplayName(), "Visible name");
	}
}

namespace
{
	TEST_F(FContentBrowserDataTests, MergedNativeFolderRenamesThroughBothOwnersAndRetainsRedirectors)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/Sub/Example", Path));
		auto* Asset = CreateTestAsset(Path.GetView());
		ASSERT_NE(Asset, nullptr);
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		std::ofstream(Root / "Sub/plain.txt") << "ordinary";
		const auto Folder = ItemAt("/ProviderTests/Sub");
		ASSERT_EQ(Folder.GetInternalItems().size(), 2u);
		EXPECT_NE(Folder.GetInternalItems()[0].GetContributionKey(), Folder.GetInternalItems()[1].GetContributionKey());
		EXPECT_EQ(Folder.GetInternalItems()[0].GetItemKey(), Folder.GetInternalItems()[1].GetItemKey());
		ASSERT_TRUE(Folder.CanRename("Relocated"));
		FContentBrowserItem Renamed;
		ASSERT_TRUE(Folder.Rename("Relocated", Renamed));
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0));
		EXPECT_TRUE(std::ranges::any_of(PublishedUpdates, [](const auto& Update) {
			const auto* Owner = Update.GetItemData().GetOwnerDataSource();
			return Owner && Owner->GetDataSourceName() == FName("File") && Update.GetUpdateType() == EContentBrowserItemUpdateType::Added;
		}));
		EXPECT_TRUE(std::filesystem::exists(Root / "Relocated/Example.dasset"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Relocated/plain.txt"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Sub/plain.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Sub/Example.dasset"));
		EXPECT_EQ(ItemAt("/ProviderTests/Relocated").GetInternalItems().size(), 2u);
	}
	TEST_F(FContentBrowserDataTests, AssetDeletionSharesObjectToolsGuardAndRechecksAdmissionAfterConfirmation)
	{
		auto* Object = IAssetTools::Get().CreateAsset("DeleteOuter", "/ProviderTests", DObject::StaticClass(), nullptr);
		auto* Peer = IAssetTools::Get().CreateAsset("DeletePeer", "/ProviderTests", DObject::StaticClass(), nullptr);
		ASSERT_TRUE(Object && Peer);
		auto* Source = Data->GetActiveDataSource(FName("Asset"));
		ASSERT_NE(Source, nullptr);
		FContentBrowserItem Description = Durin::ContentBrowser::Private::FStorageItemFixture{
			.Kind = EContentBrowserItemKind::Asset, .VirtualPath = Object->GetObjectPath(),
			.PackagePath = Object->GetPackage()->GetPackagePathIdentity(),
			.PhysicalPath = (Root / "DeleteOuter.dasset").generic_string()};
		bool Allowed = true, Withdraw = true;
		const auto Item = Source->BindItemData(*Description.GetPrimaryInternalItem(), {.CanMutateContent = [&] { return Allowed; }});
		int Prompts = 0;
		ObjectTools::SetDeletePrompt([&](auto*, auto, auto) {
			++Prompts;
			EXPECT_EQ(ObjectTools::DeleteObjects(std::array<DObject*, 1>{Peer}, false), 0);
			if (Withdraw) Allowed = false;
			return true;
		});
		EXPECT_FALSE(Data->BulkDeleteItems(std::array{Item}));
		EXPECT_TRUE(IsValid(Object));
		Allowed = true; Withdraw = false;
		EXPECT_TRUE(Data->BulkDeleteItems(std::array{Item}));
		EXPECT_EQ(Prompts, 2);
		EXPECT_FALSE(IsValid(Object));
		EXPECT_TRUE(IsValid(Peer));
		ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return true; });
	}

	TEST_F(FContentBrowserDataTests, MixedFolderDeletePreservesUnselectedFilesUntilExplicitlyDeleted)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/MixedFolder/MixedDelete", Path));
		auto* Asset = CreateTestAsset(Path.GetView());
		ASSERT_NE(nullptr, Asset);
		auto* Source = Data->GetActiveDataSource(FName("Asset"));
		FContentBrowserItem Item = Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::Asset, .VirtualPath = Asset->GetObjectPath(), .PackagePath = Path};
		auto Handle = Source->BindItemData(*Item.GetPrimaryInternalItem());
		ASSERT_TRUE(Data->BulkSaveItems(std::array{Handle}, EContentBrowserItemSaveFlags::SaveOnlyIfDirty));
		std::ofstream(Root / "MixedFolder/delete.txt") << "ordinary bytes";
		const auto Rows = Enumerate();
		const auto Folder = std::ranges::find_if(Rows, [](const auto& Row) { return Row.GetVirtualPath() == "/ProviderTests/MixedFolder"; });
		ASSERT_NE(Folder, Rows.end());
		ASSERT_EQ(2u, Folder->GetInternalItems().size());
		const auto Result = Data->BulkDeleteItems(Folder->GetInternalItems());
		ASSERT_TRUE(Result);
		EXPECT_FALSE(std::filesystem::exists(Root / "MixedFolder/MixedDelete.dasset"));
		ASSERT_TRUE(std::filesystem::exists(Root / "MixedFolder/delete.txt"));
		FContentBrowserItem File;
		Data->EnumerateItemsAtPath("/ProviderTests/MixedFolder/delete.txt", [&](FContentBrowserItem&& Row) { File = std::move(Row); return false; });
		ASSERT_NE(File.GetPrimaryInternalItem(), nullptr);
		const auto Items = Folder->GetInternalItems();
		std::vector<FContentBrowserItemData> Selection(Items.begin(), Items.end());
		Selection.push_back(*File.GetPrimaryInternalItem());
		EXPECT_TRUE(Data->BulkDeleteItems(Selection));
		EXPECT_FALSE(std::filesystem::exists(Root / "MixedFolder"));
	}

	TEST_F(FContentBrowserDataTests, EditorTicksServiceWithoutViewsAndQueriesNeverTickProviders)
	{
		TStrongObjectPtr<FProbeContentSource> Probe(NewObject<FProbeContentSource>(Editor.Get(), {}));
		Extras.emplace_back(Probe.Get()); Probe->Initialize();
		ASSERT_TRUE(Data->ActivateDataSource(FName("Probe")));
		FEditorEngineTestAccess::SetStartupState(*Editor, EHostStartupState::Ready);
		ASSERT_EQ(nullptr, Editor->GetWorld());
		for (int I = 0; I < 3; ++I) { (void)Enumerate(); (void)Enumerate(); }
		EXPECT_EQ(0, Probe->Ticks);
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false));
		EXPECT_EQ(1, Probe->Ticks);
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, true));
		EXPECT_EQ(2, Probe->Ticks);
		Editor->PreExit();
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false));
		EXPECT_EQ(2, Probe->Ticks);
	}
	TEST_F(FContentBrowserDataTests, ProviderBootstrapCanRetireAndRecreateWithoutRetiringDataService)
	{
		auto Handle = File();
		auto* Original = Handle.GetOwnerDataSource();
		ASSERT_NE(nullptr, Original);
		Editor->RemoveEditorSubsystem(DContentBrowserFileProviderSubsystem::StaticClass());
		EXPECT_EQ(nullptr, Data->GetActiveDataSource(FName("File")));
		EXPECT_EQ(Original, Handle.GetOwnerDataSource());
		EXPECT_TRUE(Data->IsActive());
		ASSERT_NE(nullptr, Editor->AddEditorSubsystem(DContentBrowserFileProviderSubsystem::StaticClass()));
		EXPECT_NE(Original, Data->GetActiveDataSource(FName("File")));
		EXPECT_NE(nullptr, File().GetOwnerDataSource());
		EXPECT_EQ(Original, Handle.GetOwnerDataSource());
	}
	TEST_F(FContentBrowserDataTests, SingleItemFiltersMatchEnumerationAndRejectForeignContributions)
	{
		const auto Folder = ContentBrowser::Private::MakeFixtureItem({.Kind = EContentBrowserItemKind::Folder,
			.Name = "Sub", .VirtualPath = "/ProviderTests/Sub", .PhysicalPath = (Root / "Sub").generic_string()}, true);
		auto* AssetSource = Data->GetActiveDataSource(FName("Asset"));
		const auto EmptyAssetFolder = AssetSource->BindItemData(*Folder.GetPrimaryInternalItem());
		FContentBrowserDataCompiledFilter AllKinds;
		Data->CompileFilter("/ProviderTests/", {}, AllKinds);
		EXPECT_FALSE(AssetSource->DoesItemPassFilter(EmptyAssetFolder, AllKinds));
		std::ofstream(Root / "Sub/nested.txt") << "nested";
		FContentBrowserDataCompiledFilter Compiled;
		Data->CompileFilter("/ProviderTests/", {.Kind = EContentBrowserItemKind::File}, Compiled);
		std::vector<FContentBrowserItem> Items;
		Data->EnumerateItemsUnderPath("/ProviderTests/", {.bRecursive = true}, [&](FContentBrowserItem&& Item) {
			Items.push_back(std::move(Item)); return true;
		});
		for (const auto& Item : Items)
			for (const auto& Contribution : Item.GetInternalItems())
			{
				auto* Owner = Contribution.GetOwnerDataSource();
				ASSERT_NE(Owner, nullptr);
				const bool Expected = Item.GetVirtualPath() == "/ProviderTests/source.txt";
				EXPECT_EQ(Owner->DoesItemPassFilter(Contribution, Compiled), Expected);
				for (const auto& [Other, Filter] : Compiled.CompiledFilters)
					if (Other != Owner) EXPECT_FALSE(Other->DoesItemPassFilter(Contribution, Compiled));
			}
		Data->CompileFilter("/ProviderTests/", {.bRecursive = true, .Kind = EContentBrowserItemKind::File}, Compiled);
		for (const auto& Item : Items)
			for (const auto& Contribution : Item.GetInternalItems())
				EXPECT_EQ(Contribution.GetOwnerDataSource()->DoesItemPassFilter(Contribution, Compiled), !Item.IsFolder() && !Item.IsAsset());
	}

	TEST_F(FContentBrowserDataTests, AssetEventsPublishWithoutViewsAndWithoutReplayingCommittedUpdates)
	{
		FEditorEngineTestAccess::SetStartupState(*Editor, EHostStartupState::Ready);
		FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/NoBrowser", Path));
		auto* Asset = CreateTestAsset(Path.GetView());
		ASSERT_NE(nullptr, Asset);
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false));
		const auto Count = std::ranges::count_if(PublishedUpdates, [&](const auto& Update) { return Update.GetItemData().GetVirtualPath() == Asset->GetObjectPath() && Update.GetUpdateType() == EContentBrowserItemUpdateType::Added; });
		EXPECT_EQ(1, Count);
		const auto Added = std::ranges::find_if(PublishedUpdates, [&](const auto& Update) { return Update.GetItemData().GetVirtualPath() == Asset->GetObjectPath(); });
		ASSERT_NE(Added, PublishedUpdates.end());
		EXPECT_EQ(Added->GetItemData().GetItemName(), "NoBrowser");
		FContentBrowserItemDataAttributeValue Class;
		ASSERT_TRUE(Added->GetItemData().GetItemAttribute(ContentBrowserItemAttributes::Class, Class));
		ASSERT_NE(Class.GetValue<std::string>(), nullptr);
		EXPECT_EQ(*Class.GetValue<std::string>(), "Durin::DObject");
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false));
		EXPECT_FALSE(std::ranges::any_of(PublishedUpdates, [&](const auto& Update) { return Update.GetItemData().GetVirtualPath() == Asset->GetObjectPath() && Update.GetUpdateType() == EContentBrowserItemUpdateType::Added; }));
		const auto Rows = Enumerate();
		EXPECT_TRUE(std::ranges::any_of(Rows, [&](const auto& Item) { return Item.GetVirtualPath() == Asset->GetObjectPath(); }));
		auto* Source = Data->GetActiveDataSource(FName("Asset"));
		FContentBrowserItem Native = ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::Asset, .VirtualPath = Asset->GetObjectPath(), .PackagePath = Path};
		auto Handle = Source->BindItemData(*Native.GetPrimaryInternalItem());
		ASSERT_TRUE(Data->BulkSaveItems(std::array{Handle}, EContentBrowserItemSaveFlags::SaveOnlyIfDirty));
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false));
		EXPECT_FALSE(std::ranges::any_of(PublishedUpdates, [&](const auto& Update) { return Update.GetItemData().GetVirtualPath() == Asset->GetObjectPath() && Update.GetUpdateType() == EContentBrowserItemUpdateType::Added; }));
	}
	TEST_F(FContentBrowserDataTests, AssetEventsPublishParentFolderContributionsOnlyOnMembershipTransitions)
	{
		FEditorEngineTestAccess::SetStartupState(*Editor, EHostStartupState::Ready);
		FPackagePath FirstPath, SecondPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/NewParent/First", FirstPath));
		ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/NewParent/Second", SecondPath));
		auto* First = IAssetTools::Get().CreateAsset(FirstPath.GetPackageName(), "/ProviderTests/NewParent", DObject::StaticClass(), nullptr);
		ASSERT_NE(First, nullptr);
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false));
		auto HasFolder = [&](const auto& Update) {
			return Update.GetItemData().GetItemType() == EContentBrowserItemFlags::Type_Folder
				&& Update.GetItemData().GetVirtualPath() == "/ProviderTests/NewParent";
		};
		const auto Folder = std::ranges::find_if(PublishedUpdates, HasFolder);
		ASSERT_NE(Folder, PublishedUpdates.end());
		EXPECT_EQ(Folder->GetUpdateType(), EContentBrowserItemUpdateType::Added);
		EXPECT_EQ(Folder->GetItemData().GetItemName(), "NewParent");
		const auto FolderData = Folder->GetItemData();
		auto* Source = Data->GetActiveDataSource(FName("Asset"));
		FContentBrowserDataCompiledFilter Filter;
		Source->CompileFilter("/ProviderTests/", {}, Filter);
		EXPECT_TRUE(Source->DoesItemPassFilter(Folder->GetItemData(), Filter));
		auto* Second = IAssetTools::Get().CreateAsset(SecondPath.GetPackageName(), "/ProviderTests/NewParent", DObject::StaticClass(), nullptr);
		ASSERT_NE(Second, nullptr);
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false));
		EXPECT_FALSE(std::ranges::any_of(PublishedUpdates, HasFolder));
		ASSERT_NE(NewObject<DObject>(First->GetPackage(), "Sibling"), nullptr);
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false));
		const auto Sibling = std::ranges::find_if(PublishedUpdates, [](const auto& Update) {
			return Update.GetItemData().GetVirtualPath() == "/ProviderTests/NewParent/First.Sibling";
		});
		ASSERT_NE(Sibling, PublishedUpdates.end());
		EXPECT_EQ(Sibling->GetItemData().GetItemName(), "Sibling");
		EXPECT_FALSE(std::ranges::any_of(PublishedUpdates, HasFolder));
		PublishedUpdates.clear();
		MarkObjectHierarchyAsGarbage(First->GetPackage());
		MarkObjectHierarchyAsGarbage(Second->GetPackage());
		CollectGarbage(EObjectFlags::Standalone);
		(void)CaptureAssetQuerySnapshot();
		ProcessThreadUntilIdle(); Editor->Tick(0.0f, false);
		const auto Removed = std::ranges::find_if(PublishedUpdates, HasFolder);
		ASSERT_NE(Removed, PublishedUpdates.end());
		EXPECT_EQ(Removed->GetUpdateType(), EContentBrowserItemUpdateType::Removed);
		EXPECT_FALSE(Source->DoesItemPassFilter(FolderData, Filter));
	}
	TEST_F(FContentBrowserDataTests, FilesystemChangesPublishWithoutViewsAndLaterQueriesSeeCurrentState)
	{
		FEditorEngineTestAccess::SetStartupState(*Editor, EHostStartupState::Ready);
		auto PumpUntil = [&](const auto& Predicate) {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			do { (PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.5f, false)); if (Predicate()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(2)); } while (std::chrono::steady_clock::now() < Deadline);
			return false;
		};
		auto* FileSource = Data->GetActiveDataSource(FName("File"));
		ASSERT_NE(nullptr, FileSource);
		// Wait for File's own baseline, not a projected peer-source refresh.
		bool BaselinePublished = false;
		const auto BaselineHandle = ContentStorage::OnContentDirectoriesChanged().AddLambda(
			[&](const FContentChangeBatch&, const DObject* Origin, ContentStorage::EContentDirectoryChangeReason Reason) {
				if (Origin == FileSource && Reason == ContentStorage::EContentDirectoryChangeReason::Discovery) BaselinePublished = true;
			});
		struct FUnsubscribe { FDelegateHandle Handle; ~FUnsubscribe() { ContentStorage::OnContentDirectoriesChanged().Remove(Handle); } } Subscription{BaselineHandle};
		ASSERT_TRUE(PumpUntil([&] { return BaselinePublished; }));
		const auto Path = Root / "external.txt";
		std::ofstream(Path) << "external bytes";
		auto HasUpdate = [&](auto Type) { return std::ranges::any_of(PublishedUpdates, [&](const auto& Update) { return Update.GetItemData().GetVirtualPath() == "/ProviderTests/external.txt" && Update.GetUpdateType() == Type; }); };
		ASSERT_TRUE(PumpUntil([&] { return HasUpdate(EContentBrowserItemUpdateType::Added); }));
		const auto Added = std::ranges::find_if(PublishedUpdates, [](const auto& Update) { return Update.GetItemData().GetVirtualPath() == "/ProviderTests/external.txt"; });
		ASSERT_NE(Added, PublishedUpdates.end());
		EXPECT_EQ(Added->GetItemData().GetItemName(), "external.txt");
		FContentBrowserItemDataAttributeValue Size, Extension;
		ASSERT_TRUE(Added->GetItemData().GetItemAttribute(ContentBrowserItemAttributes::ItemDiskSize, Size));
		ASSERT_TRUE(Added->GetItemData().GetItemAttribute(ContentBrowserItemAttributes::Extension, Extension));
		ASSERT_NE(Size.GetValue<uint64>(), nullptr);
		EXPECT_EQ(*Size.GetValue<uint64>(), std::filesystem::file_size(Path));
		ASSERT_NE(Extension.GetValue<std::string>(), nullptr);
		EXPECT_EQ(*Extension.GetValue<std::string>(), ".txt");
		auto Rows = Enumerate();
		EXPECT_TRUE(std::ranges::any_of(Rows, [](const auto& Item) { return Item.GetVirtualPath() == "/ProviderTests/external.txt"; }));
		std::ofstream(Path) << "changed external bytes";
		ASSERT_TRUE(PumpUntil([&] { return HasUpdate(EContentBrowserItemUpdateType::Modified); }));
		ASSERT_TRUE(std::filesystem::remove(Path));
		ASSERT_TRUE(PumpUntil([&] { return HasUpdate(EContentBrowserItemUpdateType::Removed); }));
		Rows = Enumerate();
		EXPECT_FALSE(std::ranges::any_of(Rows, [](const auto& Item) { return Item.GetVirtualPath() == "/ProviderTests/external.txt"; }));
	}

	TEST_F(FContentBrowserDataTests, MountChangesCancelInFlightFilesystemDiscovery)
	{
		FEditorEngineTestAccess::SetStartupState(*Editor, EHostStartupState::Ready);
		bool Refreshed = false;
		const auto Handle = Data->OnItemDataRefreshed().AddLambda([&] { Refreshed = true; });
		struct FUnsubscribe { DContentBrowserDataSubsystem* Data; FDelegateHandle Handle; ~FUnsubscribe() { Data->OnItemDataRefreshed().Remove(Handle); } } Subscription{Data, Handle};
		auto PumpUntilUpdates = [&] {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			do { (Refreshed = false, PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.0f, false)); if (Refreshed || !PublishedUpdates.empty()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(2)); } while (std::chrono::steady_clock::now() < Deadline);
			return false;
		};
		ASSERT_TRUE(PumpUntilUpdates());
		auto Old = File();
		std::ofstream(Root / "old-only.txt") << "old activation";
		(PublishedUpdates.clear(), ProcessThreadUntilIdle(), Editor->Tick(0.5f, false)); // Launch, without publishing the worker result.
		Testing::RegisterMountPointForTests("/OtherDiscovery/", (Root / "Sub").generic_string() + "/");
		ASSERT_TRUE(std::filesystem::remove(Root / "old-only.txt"));
		ASSERT_TRUE(PumpUntilUpdates());
		EXPECT_FALSE(std::ranges::any_of(PublishedUpdates, [](const auto& Update) { return Update.GetItemData().GetVirtualPath() == "/ProviderTests/old-only.txt"; }));
		EXPECT_NE(nullptr, File().GetOwnerDataSource());
	}
	TEST_F(FContentBrowserDataTests, WithdrawnAssetSubscriptionCannotPublishUntilFreshActivation)
	{
		ASSERT_TRUE(Data->DeactivateDataSource(FName("Asset")));
		FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/ProviderTests/InactiveAsset", Path));
		auto* Asset = CreateTestAsset(Path.GetView());
		ASSERT_NE(nullptr, Asset);
		(void)CaptureAssetQuerySnapshot(); (PublishedUpdates.clear(), ProcessThreadUntilIdle(), Data->Tick(0.0f));
		EXPECT_FALSE(std::ranges::any_of(PublishedUpdates, [&](const auto& Update) { return Update.GetItemData().GetVirtualPath() == Asset->GetObjectPath(); }));
		ASSERT_TRUE(Data->ActivateDataSource(FName("Asset")));
		const auto Rows = Enumerate();
		EXPECT_TRUE(std::ranges::any_of(Rows, [&](const auto& Item) { return Item.GetVirtualPath() == Asset->GetObjectPath(); }));
	}

	TEST_F(FContentBrowserDataTests, FolderDeletionIncludesUnsavedLiveAssets)
	{
		auto* Object = IAssetTools::Get().CreateAsset("Pending", "/ProviderTests/Transient", DObject::StaticClass(), nullptr);
		ASSERT_NE(Object, nullptr);
		ASSERT_TRUE(Object->GetPackage()->IsDirty());
		ASSERT_FALSE(std::filesystem::exists(Root / "Transient"));
		const auto Rows = Enumerate();
		const auto Folder = std::ranges::find_if(Rows, [](const auto& Row) { return Row.GetVirtualPath() == "/ProviderTests/Transient"; });
		ASSERT_NE(Folder, Rows.end());
		ObjectTools::SetDeletePrompt([&](auto* Model, auto, auto) {
			EXPECT_NE(Model, nullptr);
			EXPECT_TRUE(IsValid(Object));
			EXPECT_EQ(ObjectTools::DeleteObjects(std::array<DObject*, 1>{Object}, false), 0);
			return false;
		});
		EXPECT_FALSE(Data->BulkDeleteItems(Folder->GetInternalItems()));
		EXPECT_TRUE(IsValid(Object));
		ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return true; });
		ASSERT_TRUE(Data->BulkDeleteItems(Folder->GetInternalItems()));
		EXPECT_FALSE(IsValid(Object));
		EXPECT_FALSE(std::filesystem::exists(Root / "Transient"));
	}

}
