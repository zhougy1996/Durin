#include "Asset/Cook.h"
#include "AssetRegistry/References.h"
#include "Asset/RegistryOperations.h"
#include "Engine/AssetManager.h"
#include "DObject/DurinPropertyTypes.h"
#include "AssetDeleteModel.h"
#include "Misc/FeedbackContext.h"
#include "Misc/FileHelper.h"
#include "NativeCookTestSupport.h"
#include "Engine/PrimaryDataAsset.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetTools/IAssetTools.h"
#include "NativeAssetRenameTestSupport.h"
#include <gtest/gtest.h>

#include "Asset/Load.h"
#include "Asset/LoadErrors.h"
#include "Asset/Redirector.h"
#include "Asset/PackageSerialization.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Engine/Level.h"
#include "Engine/LevelPackageResolution.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/GameMapsSettings.h"
#include "Engine/World.h"

#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "Project/Project.h"
#include "NativeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "Yaml/Yaml.h"

namespace
{
	using namespace Durin;

	class DDerivedMap final : public DWorld
	{
	public:
		using DWorld::DWorld;
		static void __DefaultConstructor(const FObjectInitializer& Init) { new (Init.GetObj()) DDerivedMap(Init); }
		static auto StaticClassNoRegister() -> DClass*
		{
			static auto* Class = [] {
				auto* Result = new DClass(EC_StaticConstructor, "DDerivedMap", sizeof(DDerivedMap),
					alignof(DDerivedMap), EObjectFlags::NoFlags, EClassFlags::NoClassDefaultObject,
					EClassCastFlags::DClass, &InternalConstructor<DDerivedMap>);
				Result->SetSuperStructBase(DWorld::StaticClass());
				Result->Register(DClass::StaticClass, "", "DDerivedMap");
				return Result;
			}();
			return Class;
		}
		static auto StaticClass() -> DClass*
		{
			static const DurinCodeGen::FClassParams Params{.ClassNoRegisterFunc = &StaticClassNoRegister,
				.QualifiedClassName = "Tests::DDerivedMap", .ShortClassName = "DDerivedMap"};
			static auto* Class = DurinCodeGen::ConstructDClass(Params);
			return Class;
		}
	};

	class DPluginCookManager final : public DAssetManager
	{
	public:
		using DAssetManager::DAssetManager;
		static void __DefaultConstructor(const FObjectInitializer& Init) { new (Init.GetObj()) DPluginCookManager(Init); }
		static auto StaticClassNoRegister() -> DClass*
		{
			static auto* Class = [] {
				auto* Result = new DClass(EC_StaticConstructor, "DPluginCookManager", sizeof(DPluginCookManager),
					alignof(DPluginCookManager), EObjectFlags::NoFlags, EClassFlags::NoClassDefaultObject,
					EClassCastFlags::DClass, &InternalConstructor<DPluginCookManager>);
				Result->SetSuperStructBase(DAssetManager::StaticClass());
				Result->Register(DClass::StaticClass, "", "DPluginCookManager");
				return Result;
			}();
			return Class;
		}
		static auto StaticClass() -> DClass*
		{
			static const DurinCodeGen::FClassParams Params{.ClassNoRegisterFunc = &StaticClassNoRegister,
				.QualifiedClassName = "Tests::DPluginCookManager", .ShortClassName = "DPluginCookManager"};
			static auto* Class = DurinCodeGen::ConstructDClass(Params);
			return Class;
		}

		static inline FSoftObjectPath Selection;
		static inline int Calls = 0;

		auto ModifyCook(std::vector<FPackagePath>& Roots, std::vector<FPackagePath>& NeverCook)
			-> std::expected<void, std::string> override
		{
			++Calls;
			if (auto Result = DAssetManager::ModifyCook(Roots, NeverCook); !Result) return Result;
			const auto Asset = ResolveAssetObjectPathForOperation(Selection, {.ExpectedClass = DPrimaryDataAsset::StaticClass()});
			if (!Asset || !Asset.FinalAssetData || !Asset.FinalPath.IsTopLevelAsset())
				return std::unexpected("Invalid plugin asset: " + Selection.ToString());
			Roots.push_back(Asset.FinalPath.GetPackagePath());
			return {};
		}
	};

	auto MakePath(std::string_view Text) -> Durin::FPackagePath
	{
		Durin::FPackagePath Path;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(Text, Path));
		return Path;
	}

	auto Rename(const Durin::FPackagePath& Source, const Durin::FPackagePath& Destination) -> bool
	{ return Durin::Testing::RenamePackageLeafAssetForTesting(Source, Destination); }

	auto FixMapAlias(const Durin::FPackagePath& Path) -> void
	{
		using namespace Durin;
		auto* Package = LoadPackage(Path);
		ASSERT_NE(Package, nullptr);
		auto* Alias = Cast<DAssetRedirector>(Package->FindTopLevelAsset(Path.GetPackageName()));
		ASSERT_NE(Alias, nullptr);
		IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	}

	struct FDefaultLevelScenario
	{
		std::filesystem::path Root;
		Durin::FProjectInfo Project;
		Durin::FPackagePath OldPath;
		Durin::FPackagePath NewPath;
	};

	auto BuildScenario(std::string_view Name) -> FDefaultLevelScenario
	{
		static const bool Initialized = [] {
			Durin::Testing::InitializeAssetSystemForTests();
			(void)Durin::DWorld::StaticClass();
			return true;
		}();
		(void)Initialized;

		FDefaultLevelScenario Scenario;
		Scenario.Root = Durin::Testing::CreateTestFixtureDirectory(
			std::format("ProjectDefaultLevel{}", Name));
		std::filesystem::create_directories(Scenario.Root / "Content");
		std::filesystem::create_directories(Scenario.Root / "Configs");
		Scenario.Project = {
			.Name = std::string(Name),
			.ProjectFile = (Scenario.Root / "Test.dproject").generic_string(),
			.ProjectDir = Scenario.Root.generic_string() + "/",
			.ContentDir = (Scenario.Root / "Content").generic_string() + "/",
			.MountRoot = "/Game/"};
		return Scenario;
	}

	auto ConfigureAssets(FDefaultLevelScenario& Scenario, std::span<const Durin::FMountPoint> AdditionalMounts = {})
		-> std::unique_ptr<Durin::Testing::FScopedMountRegistryFixture>
	{
		Durin::ShutdownAssetRuntime();
		Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
		EXPECT_TRUE(Durin::InitializeAssetRuntime());
		Durin::FPaths::SetDerivedDataCacheDir(
			(Scenario.Root / "DerivedDataCache").generic_string());
		std::vector<Durin::FMountPoint> Mounts = {{
			.VirtualRoot = "/Game/",
			.Owner = Durin::EMountOwner::Test,
			.Root = Scenario.Root / "Content",
			.bAutoScan = true,
			.bContentWritable = true}};
		Mounts.insert(Mounts.end(), AdditionalMounts.begin(), AdditionalMounts.end());
		auto Fixture = std::make_unique<
			Durin::Testing::FScopedMountRegistryFixture>(Mounts);
		EXPECT_TRUE(Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation));
		Scenario.OldPath = MakePath("/Game/Levels/Old");
		Scenario.NewPath = MakePath("/Game/Levels/New");
		std::ofstream Settings(Scenario.Root / "Configs" / "Project.yaml");
		EXPECT_TRUE(Settings.is_open());
		Settings << "Game:\n"
			<< "  DefaultLevel: " << Scenario.OldPath.ToString() << "\n"
			<< "  Preserve: Keep\n"
			<< "RootValue: 17\n";
		EXPECT_TRUE(Settings.good());
		Settings.close();
		Durin::DWorld* Level = nullptr;
		EXPECT_TRUE(Durin::CreatePackageLeafAssetForTesting(Scenario.OldPath, Level));
		EXPECT_NE(Level, nullptr);
		if (Level) EXPECT_TRUE(Durin::SavePackage(Level->GetPackage()));
		EXPECT_TRUE(Rename(Scenario.OldPath, Scenario.NewPath));
		EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Scenario.OldPath));
		return Fixture;
	}

	constexpr std::string_view StartupSettings = "Game:\n  DefaultLevel: /Game/Levels/Old\n"
		"  DefaultData: /Game/Defaults.Chosen\nEditor:\n  StartupMap: /Game/Levels/Editor\n";

	auto CreateStartupAssets(Durin::DPrimaryDataAsset*& Chosen) -> void
	{
		using namespace Durin;
		const auto EditorMap = MakePath("/Game/Levels/Editor");
		auto* Map = CreatePackage(EditorMap);
		ASSERT_NE(NewObject<DWorld>(Map, "OtherWorld"), nullptr);
		ASSERT_TRUE(SavePackage(Map));
		const auto DataPath = MakePath("/Game/Defaults");
		auto* Data = CreatePackage(DataPath);
		Chosen = NewObject<DPrimaryDataAsset>(Data, "Chosen");
		ASSERT_NE(Chosen, nullptr);
		ASSERT_NE(NewObject<DPrimaryDataAsset>(Data, "Sibling"), nullptr);
		ASSERT_TRUE(SavePackage(Data));
	}

	auto LoadSettings(const FDefaultLevelScenario& Scenario) -> Durin::FYamlDocument
	{
		Durin::FYamlDocument Document;
		const auto Loaded = Document.LoadFromFile(Scenario.Root / "Configs" / "Project.yaml");
		EXPECT_TRUE(Loaded) << Loaded.error().ToString();
		return Document;
	}
}

TEST(FProjectAssetReferencesTests, FixUpRewritesYamlAndPreservesOtherSettings)
{
	FDefaultLevelScenario Scenario = BuildScenario("Rewrite");
	Durin::Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game: {}\n");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto OwnerPath = MakePath("/Game/MapReferences");
	auto* OwnerPackage = Durin::CreatePackage(OwnerPath);
	auto* Owner = Durin::NewObject<Durin::DGameMapsSettings>(OwnerPackage, "MapReferences");
	ASSERT_NE(Owner, nullptr);
	Owner->GameDefaultMap = Durin::TSoftObjectPtr<Durin::DWorld>(
		Durin::Testing::MakePackageLeafAssetObjectPathForTests(Scenario.OldPath));
	ASSERT_TRUE(Durin::SavePackage(OwnerPackage));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	auto* Package = Durin::LoadPackage(Scenario.OldPath);
	ASSERT_NE(Package, nullptr);
	auto* Alias = Durin::Cast<Durin::DAssetRedirector>(Package->FindTopLevelAsset(Scenario.OldPath.GetPackageName()));
	ASSERT_NE(Alias, nullptr);
	Durin::IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_EQ(Durin::FindPackageExact(
		Scenario.OldPath), nullptr);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	auto* Reopened = Durin::LoadPackage(OwnerPath);
	ASSERT_NE(Reopened, nullptr);
	auto* Saved = Durin::Cast<Durin::DGameMapsSettings>(Reopened->FindTopLevelAsset("MapReferences"));
	ASSERT_NE(Saved, nullptr);
	EXPECT_EQ(Saved->GameDefaultMap.ToSoftObjectPath(), Durin::Testing::MakePackageLeafAssetObjectPathForTests(Scenario.NewPath));
	const Durin::FYamlDocument Settings = LoadSettings(Scenario);
	EXPECT_EQ(Settings.GetRootView().GetView("Game")
		.GetView("DefaultLevel").GetString(), Scenario.NewPath.ToString());
	EXPECT_EQ(Settings.GetRootView().GetView("Game")
		.GetView("Preserve").GetString(), "Keep");
	EXPECT_EQ(Settings.GetRootView().GetView("RootValue").GetInt(), 17);
}

TEST(FProjectAssetReferencesTests, SharedMapFixupRetainsBackupOnReadOnlyFailureThenRetries)
{
	using namespace Durin;
	auto Scenario = BuildScenario("SharedMaps");
	Durin::Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game: {}\n");
	auto Mounts = ConfigureAssets(Scenario);
	const auto File = Scenario.Root / "Configs/Project.yaml";
	Project.Open(Scenario.Root, "Game:\n  DefaultLevel: /Game/Levels/Old\nEditor:\n  StartupMap: /Game/Levels/Old\n");
	std::ofstream(File, std::ios::app) << "UserEdit: keep\n";
	const auto AliasFile = FindPackageExact(Scenario.OldPath)->PhysicalPath;
	const auto Before = FFileHelper::LoadFileToArray(AliasFile);
	ASSERT_TRUE(Before);
	std::filesystem::path Backup;
	FFeedbackContext Feedback({}, [&](ELogLevel, std::string_view Message) {
		if (Message.starts_with("Recovery backup: ")) Backup = Message.substr(17);
	});
	FScopedFeedbackContext Scope(Feedback);
	const auto Permissions = std::filesystem::status(File).permissions();
	std::filesystem::permissions(File, std::filesystem::perms::owner_read);
	FixMapAlias(Scenario.OldPath);
	std::filesystem::permissions(File, Permissions);
	ASSERT_FALSE(Backup.empty());
	const auto Saved = FFileHelper::LoadFileToArray(Backup / "pre-00000000.tmp");
	ASSERT_TRUE(Saved);
	EXPECT_EQ(*Saved, *Before);
	const auto Current = FFileHelper::LoadFileToArray(AliasFile);
	ASSERT_TRUE(Current);
	EXPECT_EQ(*Current, *Before);
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_NE(FindPackageExact(Scenario.OldPath), nullptr);
	EXPECT_EQ(LoadSettings(Scenario).GetRootView().GetView("Game").GetView("DefaultLevel").GetString(), Scenario.OldPath.ToString());
	FixMapAlias(Scenario.OldPath);
	EXPECT_EQ(FindPackageExact(Scenario.OldPath), nullptr);
	const auto After = LoadSettings(Scenario);
	EXPECT_EQ(After.GetRootView().GetView("Game").GetView("DefaultLevel").GetString(), Scenario.NewPath.ToString());
	EXPECT_EQ(After.GetRootView().GetView("Editor").GetView("StartupMap").GetString(), Scenario.NewPath.ToString());
	EXPECT_EQ(After.GetRootView().GetView("UserEdit").GetString(), "keep");
}

TEST(FProjectAssetReferencesTests, RetryReloadsCommittedSettingsBeforeRetiringAlias)
{
	using namespace Durin;
	auto Scenario = BuildScenario("RetryReload");
	auto Mounts = ConfigureAssets(Scenario);
	Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game:\n  DefaultLevel: /Game/Levels/Old\n");
	const auto File = Scenario.Root / "Configs/Project.yaml";
	std::ofstream(File, std::ios::app) << "Collision: invalid\n";
	FixMapAlias(Scenario.OldPath);
	ASSERT_NE(FindPackageExact(Scenario.OldPath), nullptr);
	EXPECT_EQ(LoadSettings(Scenario).GetRootView().GetView("Game").GetView("DefaultLevel").GetString(), Scenario.NewPath.ToString());
	EXPECT_EQ(GetGameMapsSettings().GameDefaultMap, Scenario.OldPath);
	std::ofstream(File) << "Game:\n  DefaultLevel: /Game/Levels/New\nUserEdit: keep\n";
	FixMapAlias(Scenario.OldPath);
	EXPECT_EQ(FindPackageExact(Scenario.OldPath), nullptr);
	EXPECT_EQ(GetGameMapsSettings().GameDefaultMap, Scenario.NewPath);
	EXPECT_EQ(LoadSettings(Scenario).GetRootView().GetView("UserEdit").GetString(), "keep");
}

TEST(FProjectAssetReferencesTests, MapWarningsFollowSelectedWorldAndRecheckSettingsBeforeDeletion)
{
	using namespace Durin;
	auto Scenario = BuildScenario("MapWarnings");
	Durin::Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game: {}\n");
	auto Mounts = ConfigureAssets(Scenario);
	auto* Package = CreatePackage(MakePath("/Game/Multiple"));
	auto* World = NewObject<DWorld>(Package, "DifferentName");
	auto* Sibling = NewObject<DPrimaryDataAsset>(Package, "Sibling");
	ASSERT_TRUE(SavePackage(Package));
	const auto File = Scenario.Root / "Configs/Project.yaml";
	std::ofstream(File) << "Game:\n  DefaultLevel: /Game/Multiple\nEditor:\n  StartupMap: /Game/Multiple\n";
	auto Analyze = [](std::span<DObject* const> Selection) {
		auto Model = std::make_unique<FAssetDeleteModel>(Selection);
		while (Model->GetState() != FAssetDeleteModel::EState::Finished) Model->Tick(0);
		return Model;
	};
	DObject* Objects[] = {World, Sibling};
	EXPECT_FALSE(Analyze(std::span{Objects}.last(1))->GetProgressText().contains("StartupMap"));
	EXPECT_TRUE(Analyze(Objects)->GetProgressText().contains("2 dangling project setting"));
	auto Selected = Analyze(std::span{Objects}.first(1));
	ASSERT_TRUE(Selected->CanDelete()) << Selected->GetProgressText();
	EXPECT_TRUE(Selected->GetProgressText().contains("Editor.StartupMap, Game.DefaultLevel"));
	std::ofstream(File) << "Game:\n  DefaultLevel: /Game/Levels/Old\nEditor:\n  StartupMap: /Game/Multiple\n";
	EXPECT_FALSE(Selected->DoDelete());
	EXPECT_EQ(Package->FindTopLevelAsset("DifferentName"), World);

	Selected.reset();
	auto ChangedKey = Analyze(std::span{Objects}.first(1));
	ASSERT_TRUE(ChangedKey->CanDelete());
	std::ofstream(File) << "Game:\n  DefaultLevel: /Game/Multiple\n";
	EXPECT_FALSE(ChangedKey->DoDelete());
	EXPECT_EQ(Package->FindTopLevelAsset("DifferentName"), World);

	ChangedKey.reset();
	auto Unrelated = Analyze(std::span{Objects}.first(1));
	ASSERT_TRUE(Unrelated->CanDelete());
	const std::string Edited = "# user edit\nNewKey: keep\nGame:\n    DefaultLevel: /Game/Multiple\n"
		"    DefaultData: /Game/Multiple.Sibling\n";
	std::ofstream(File, std::ios::binary) << Edited;
	ASSERT_TRUE(Unrelated->DoDelete());
	EXPECT_EQ(Unrelated->GetDeletedObjectCount(), 1);
	EXPECT_EQ(Package->FindTopLevelAsset("Sibling"), Sibling);
	std::ifstream Saved(File, std::ios::binary);
	EXPECT_EQ(std::string(std::istreambuf_iterator<char>(Saved), {}), Edited);
}

TEST(FProjectAssetReferencesTests, WholePackageDeletionChecksExactDefaultDataAndRejectsUnreadableSettings)
{
	using namespace Durin;
	auto Scenario = BuildScenario("DataWarnings");
	Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game: {}\n");
	auto Mounts = ConfigureAssets(Scenario);
	auto* Package = CreatePackage(MakePath("/Game/Pair"));
	auto* First = NewObject<DPrimaryDataAsset>(Package, "First");
	auto* Second = NewObject<DPrimaryDataAsset>(Package, "Second");
	ASSERT_TRUE(SavePackage(Package));
	const auto File = Scenario.Root / "Configs/Project.yaml";
	DObject* Objects[] = {First, Second};
	for (const auto* Edit : {"Game:\n  DefaultData: /Game/Pair.Second\n", "Game: [invalid\n"})
	{
		std::ofstream(File) << "Game:\n  DefaultData: /Game/Pair.First\n";
		FAssetDeleteModel Model(Objects);
		while (Model.GetState() != FAssetDeleteModel::EState::Finished) Model.Tick(0);
		ASSERT_TRUE(Model.CanDelete()) << Model.GetProgressText();
		std::ofstream(File) << Edit;
		EXPECT_FALSE(Model.DoDelete());
		ASSERT_EQ(Package->FindTopLevelAsset("First"), First);
		ASSERT_EQ(Package->FindTopLevelAsset("Second"), Second);
	}
}

TEST(FProjectAssetReferencesTests, DeletionRejectsProjectSwitchWithIdenticalWarnings)
{
	using namespace Durin;
	auto Scenario = BuildScenario("SwitchBeforeDeletion");
	Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game: {}\n");
	auto Mounts = ConfigureAssets(Scenario);
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MakePath("/Game/Switch"), Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	FAssetDeleteModel Model(std::span{&Asset, 1});
	while (Model.GetState() != FAssetDeleteModel::EState::Finished) Model.Tick(0);
	ASSERT_TRUE(Model.CanDelete());
	auto Other = BuildScenario("SwitchedProject");
	Project.Open(Other.Root, "Game:\n  DefaultLevel: /Game/Levels/Old\n  Preserve: Keep\nRootValue: 17\n");
	EXPECT_FALSE(Model.DoDelete());
	EXPECT_TRUE(IsValid(Asset));
}

TEST(FProjectAssetReferencesTests, SharedFixupPreservesMixedDataAndWholeMapSettings)
{
	using namespace Durin;
	auto Scenario = BuildScenario("SharedDataAndMap");
	auto Mounts = ConfigureAssets(Scenario);
	auto* Pair = CreatePackage(MakePath("/Game/Pair"));
	auto* Chosen = NewObject<DPrimaryDataAsset>(Pair, "Chosen");
	auto* Sibling = NewObject<DGameMapsSettings>(Pair, "Sibling");
	ASSERT_TRUE(Chosen && Sibling);
	// This edge connects the mixed data alias and the whole map alias in one group.
	Sibling->GameDefaultMap = TSoftObjectPtr<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Scenario.OldPath));
	ASSERT_TRUE(SavePackage(Pair));
	const FAssetRenameData Move{TWeakObjectPtr<DObject>(Chosen), "/Game", "Moved"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Move, 1}));
	auto* Map = LoadPackage(Scenario.OldPath);
	ASSERT_NE(Map, nullptr);
	DAssetRedirector* Aliases[] = {Cast<DAssetRedirector>(Pair->FindTopLevelAsset("Chosen")),
		Cast<DAssetRedirector>(Map->FindTopLevelAsset(Scenario.OldPath.GetPackageName()))};
	ASSERT_TRUE(Aliases[0] && Aliases[1]);
	Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game:\n  DefaultLevel: /Game/Levels/Old\n  DefaultData: /Game/Pair.Chosen\n");
	IAssetTools::Get().FixupReferencers(Aliases);
	EXPECT_EQ(Pair->FindTopLevelAsset("Chosen"), nullptr);
	EXPECT_EQ(Pair->FindTopLevelAsset("Sibling"), Sibling);
	EXPECT_EQ(Sibling->GameDefaultMap.ToSoftObjectPath().GetPackagePath(), Scenario.NewPath);
	EXPECT_EQ(FindPackageExact(Scenario.OldPath), nullptr);
	EXPECT_EQ(GetGameSettings().DefaultData.ToString(), "/Game/Moved.Moved");
	EXPECT_EQ(GetGameMapsSettings().GameDefaultMap, Scenario.NewPath);
}

TEST(FProjectAssetReferencesTests, MixedAliasRetryReloadsCommittedDefaultDataBeforeDeletion)
{
	using namespace Durin;
	auto Scenario = BuildScenario("MixedRetryReload");
	auto Mounts = ConfigureAssets(Scenario);
	DPrimaryDataAsset* Chosen = nullptr;
	ASSERT_NO_FATAL_FAILURE(CreateStartupAssets(Chosen));
	auto* Source = Chosen->GetPackage();
	const FAssetRenameData Move{TWeakObjectPtr<DObject>(Chosen), "/Game", "Moved"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Move, 1}));
	auto* Alias = Cast<DAssetRedirector>(Source->FindTopLevelAsset("Chosen"));
	ASSERT_NE(Alias, nullptr);

	Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game:\n  DefaultData: /Game/Defaults.Chosen\n");
	const auto File = Scenario.Root / "Configs/Project.yaml";
	std::ofstream(File, std::ios::app) << "Collision: invalid\n";
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	ASSERT_EQ(Source->FindTopLevelAsset("Chosen"), Alias);
	ASSERT_EQ(LoadSettings(Scenario).GetRootView().GetView("Game").GetView("DefaultData").GetString(), "/Game/Moved.Moved");
	EXPECT_EQ(GetGameSettings().DefaultData.ToString(), "/Game/Defaults.Chosen");

	// The file already points to the destination. Reload must still succeed before retirement.
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	ASSERT_EQ(Source->FindTopLevelAsset("Chosen"), Alias);
	std::ofstream(File) << "Game:\n  DefaultData: /Game/Moved.Moved\nUserEdit: keep\n";
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_EQ(GetGameSettings().DefaultData.ToString(), "/Game/Moved.Moved");
	EXPECT_EQ(Source->FindTopLevelAsset("Chosen"), nullptr);
	EXPECT_NE(Source->FindTopLevelAsset("Sibling"), nullptr);
	EXPECT_EQ(LoadSettings(Scenario).GetRootView().GetView("UserEdit").GetString(), "keep");
}

TEST(FProjectAssetReferencesTests, ExactRenameAndFixupPreserveSiblingAndMalformedStartup)
{
	using namespace Durin;
	auto Scenario = BuildScenario("ExactData");
	Durin::Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game: {}\n");
	auto Mounts = ConfigureAssets(Scenario);
	auto* Package = CreatePackage(MakePath("/Game/Pair"));
	auto* Chosen = NewObject<DPrimaryDataAsset>(Package, "Chosen");
	auto* Sibling = NewObject<DPrimaryDataAsset>(Package, "Sibling");
	ASSERT_TRUE(SavePackage(Package));
	const auto File = Scenario.Root / "Configs/Project.yaml";
	std::ofstream(File) << "Game:\n  DefaultData: /Game/Pair.Chosen\nEditor:\n  StartupMap: [bad]\n";
	auto Warning = [&](DObject* Object) {
		std::string Feedback;
		FFeedbackContext Messages({}, [&](ELogLevel Level, std::string_view Message) {
			if (Level == ELogLevel::Warn) Feedback += Message;
		});
		FScopedFeedbackContext Scope(Messages);
		FAssetDeleteModel Model(std::span{&Object, 1});
		while (Model.GetState() != FAssetDeleteModel::EState::Finished) Model.Tick(0);
		EXPECT_TRUE(Model.CanDelete()) << Model.GetProgressText();
		EXPECT_EQ(Model.GetProgressText().contains("Game.DefaultData"), Feedback.contains("Game.DefaultData"));
		return Model.GetProgressText();
	};
	EXPECT_FALSE(Warning(Sibling).contains("Game.DefaultData"));
	EXPECT_TRUE(Warning(Chosen).contains("Game.DefaultData"));
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Chosen->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Pair.NewName", New));
	const FAssetRenameData Within(Old, New);
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Within, 1}));
	EXPECT_EQ(LoadSettings(Scenario).GetRootView().GetView("Game").GetView("DefaultData").GetString(), New.ToString());
	const FAssetRenameData Move{TWeakObjectPtr<DObject>(Chosen), "/Game", "Moved"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Move, 1}));
	EXPECT_EQ(LoadSettings(Scenario).GetRootView().GetView("Game").GetView("DefaultData").GetString(), Chosen->GetObjectPath());
	auto* Alias = Cast<DAssetRedirector>(Package->FindTopLevelAsset("NewName"));
	ASSERT_NE(Alias, nullptr);
	std::ofstream(File) << "Game:\n  DefaultData: " << New.ToString() << "\nEditor:\n  StartupMap: [bad]\n";
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1}, false, ERedirectFixupMode::LeaveFixedUpRedirectors);
	EXPECT_EQ(Package->FindTopLevelAsset("NewName"), Alias);
	EXPECT_EQ(LoadSettings(Scenario).GetRootView().GetView("Game").GetView("DefaultData").GetString(), Chosen->GetObjectPath());
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_EQ(Package->FindTopLevelAsset("Sibling"), Sibling);
	std::string Error;
	FSoftObjectPath Startup;
	EXPECT_FALSE(DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Startup, Error));
	EXPECT_TRUE(Error.contains("StartupMap"));
}

TEST(FProjectAssetReferencesTests, CookUsesAdmittedProjectRootsUntilReload)
{
	using namespace Durin;
	auto Scenario = BuildScenario("HostParity");
	auto Mounts = ConfigureAssets(Scenario);
	Testing::FScopedCookShaderModule ShaderModule;
	Testing::FScopedCookProject Project;
	DPrimaryDataAsset* Chosen = nullptr;
	ASSERT_NO_FATAL_FAILURE(CreateStartupAssets(Chosen));
	const FAssetRenameData RenameData{TWeakObjectPtr<DObject>(Chosen), "/Game", "Moved"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&RenameData, 1}));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const std::string Yaml(StartupSettings);
	Project.Open(Scenario.Root, Yaml);
	FCookRequest Request{.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
	Request.bDryRun = true;
	Request.ExplainPackage = Scenario.NewPath;
	auto CheckRoots = [&] {
		FCookRunResult Result;
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		ASSERT_EQ(Result.Packages.size(), 2u);
		EXPECT_EQ(Result.Packages[0].PackagePath, Scenario.NewPath);
		EXPECT_EQ(Result.Packages[1].PackagePath, MakePath("/Game/Moved"));
		ASSERT_TRUE(Result.Explanation);
		ASSERT_FALSE(Result.Explanation->Chain.empty());
		EXPECT_EQ(Result.Explanation->Chain.front().Via, "Game.DefaultLevel");
	};
	CheckRoots();
	const auto After = FFileHelper::LoadFileToString(Scenario.Root / "Configs/Project.yaml");
	ASSERT_TRUE(After);
	EXPECT_EQ(*After, Yaml);

	// Live editor bytes can diverge from the admitted snapshot until a reload.
	std::ofstream(Scenario.Root / "Configs/Project.yaml") << "Game: malformed\n";
	CheckRoots();
	Project.Open(Scenario.Root, Yaml.substr(0, Yaml.find("Editor:")) + "Editor:\n  StartupMap: [bad]\n");
	CheckRoots();
	Project.Open(Scenario.Root, Yaml.substr(0, Yaml.find("Editor:")) + "Editor:\n  StartupMap: /Game/Levels/New\n");
	CheckRoots();
}

TEST(FProjectAssetReferencesTests, RetryFixupReopenAndCook)
{
	using namespace Durin;
	auto Scenario = BuildScenario("ReopenCook");
	const auto Content = Scenario.Root / "Plugins/Extras/Content";
	std::filesystem::create_directories(Content);
	const FMountPoint Extension{.VirtualRoot = "/Extras/", .Owner = EMountOwner::Extension,
		.Root = Content, .bAutoScan = true, .bContentWritable = true};
	auto Mounts = ConfigureAssets(Scenario, std::span{&Extension, 1});
	Testing::FScopedCookShaderModule ShaderModule;
	const auto PluginPath = MakePath("/Extras/Plugin");
	ASSERT_NE(DPluginCookManager::StaticClass(), nullptr);
	{
		DPrimaryDataAsset* Chosen = nullptr;
		ASSERT_NO_FATAL_FAILURE(CreateStartupAssets(Chosen));
		auto* Plugin = CreatePackage(PluginPath);
		ASSERT_NE(NewObject<DPrimaryDataAsset>(Plugin, "Plugin"), nullptr);
		ASSERT_TRUE(SavePackage(Plugin));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		Testing::FScopedCookProject Project;
		auto* Blocked = CreatePackage(MakePath("/Extras/Blocked"));
		ASSERT_NE(NewObject<DPrimaryDataAsset>(Blocked, "Blocked"), nullptr);
		ASSERT_TRUE(SavePackage(Blocked));
		Project.Open(Scenario.Root, std::string(StartupSettings) +
			"AssetManager:\n  Class: 'Tests::DPluginCookManager'\n  AssetRules:\n"
			"    - {Id: 'DPrimaryDataAsset:Blocked', Rules: {CookRule: NeverCook}}\n");
		const auto File = Scenario.Root / "Configs/Project.yaml";
		const auto Permissions = std::filesystem::status(File).permissions();
		std::filesystem::permissions(File, std::filesystem::perms::owner_read);
		FixMapAlias(Scenario.OldPath);
		std::filesystem::permissions(File, Permissions);
		ASSERT_NE(FindPackageExact(Scenario.OldPath), nullptr);
		ASSERT_EQ(LoadSettings(Scenario).GetRootView().GetView("Game").GetView("DefaultLevel").GetString(), Scenario.OldPath.ToString());
		FixMapAlias(Scenario.OldPath);
		ASSERT_EQ(FindPackageExact(Scenario.OldPath), nullptr);
	}

	ShutdownAssetRuntime();
	CollectGarbage(EObjectFlags::NoFlags);
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	Testing::FScopedCookProject Reopened;
	Reopened.Reopen(Scenario.Root);
	ASSERT_EQ(LoadSettings(Scenario).GetRootView().GetView("Game").GetView("DefaultLevel").GetString(), Scenario.NewPath.ToString());
	EXPECT_EQ(LoadPackage(Scenario.OldPath), nullptr);
	FSoftObjectPath Game, Editor;
	std::string Error;
	ASSERT_TRUE(DGameMapsSettings::LoadGameDefaultMap(Scenario.Project, Game, Error)) << Error;
	ASSERT_TRUE(DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Editor, Error)) << Error;
	EXPECT_EQ(Game.GetPackagePath(), Scenario.NewPath);
	EXPECT_EQ(Editor.ToString(), "/Game/Levels/Editor.OtherWorld");
	const auto& Data = GetGameSettings().DefaultData;
	ASSERT_EQ(Data.ToString(), "/Game/Defaults.Chosen");
	auto* Loaded = LoadObject<DPrimaryDataAsset>(Data);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->GetObjectPath(), Data.ToString());
	auto* Sibling = Loaded->GetPackage()->FindTopLevelAsset("Sibling");
	ASSERT_NE(Sibling, nullptr);
	EXPECT_NE(Loaded, Sibling);
	EXPECT_EQ(Sibling->GetObjectPath(), "/Game/Defaults.Sibling");
	EXPECT_TRUE(GetAssetReferencers(Scenario.OldPath).empty());

	DPluginCookManager::Calls = 0;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Extras/Plugin.Plugin", DPluginCookManager::Selection));
	FCookRequest Request{.OutputRoot = Scenario.Root / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game};
	const auto CheckSelection = [&](const FCookRunResult& Result) {
		ASSERT_EQ(Result.Packages.size(), 3u);
		EXPECT_EQ(Result.Packages[0].PackagePath, PluginPath);
		EXPECT_EQ(Result.Packages[1].PackagePath, Data.GetPackagePath());
		EXPECT_EQ(Result.Packages[2].PackagePath, Scenario.NewPath);
	};
	FByteBuffer Manifest;
	for (auto Status : {ECookPackageStatus::Captured, ECookPackageStatus::CookHit})
	{
		FCookRunResult Result;
		const auto Calls = DPluginCookManager::Calls;
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		EXPECT_EQ(DPluginCookManager::Calls, Calls + 1);
		CheckSelection(Result);
		for (const auto& Package : Result.Packages) EXPECT_EQ(Package.Status, Status);
		auto Bytes = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
		ASSERT_TRUE(Bytes);
		if (Status == ECookPackageStatus::Captured)
		{
			Manifest = std::move(*Bytes);
			Request.ExplainPackage = PluginPath;
		}
		else
		{
			EXPECT_EQ(Manifest, *Bytes);
			ASSERT_TRUE(Result.Explanation);
			ASSERT_FALSE(Result.Explanation->Chain.empty());
			EXPECT_EQ(Result.Explanation->Chain.front().Via, "AssetManager.ModifyCook root");
		}
	}
	Request.bDryRun = true;
	FCookRunResult Dry;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Dry)) << FormatCookRunError(Dry);
	CheckSelection(Dry);
	EXPECT_EQ(DPluginCookManager::Calls, 3);

	Request.bDryRun = false;
	Request.ExplainPackage = {};
	const auto CheckRejected = [&](std::string_view Path, std::string_view Reason) {
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Path, DPluginCookManager::Selection));
		FCookRunResult Rejected;
		ASSERT_FALSE(FCookCoordinator().Run(Request, Rejected));
		EXPECT_TRUE(FormatCookRunError(Rejected).contains(Reason)) << FormatCookRunError(Rejected);
		const auto Bytes = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
		ASSERT_TRUE(Bytes);
		EXPECT_EQ(*Bytes, Manifest);
	};
	CheckRejected("/Extras/Missing.Missing", "Invalid plugin asset");
	CheckRejected("/Game/Levels/Editor.OtherWorld", "Invalid plugin asset");
	CheckRejected("/Extras/Blocked.Blocked", "NeverCook");

	// Selecting the game default again must drop the previous root and deduplicate.
	DPluginCookManager::Selection = Data;
	FCookRunResult Changed;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Changed)) << FormatCookRunError(Changed);
	ASSERT_EQ(Changed.Packages.size(), 2u);
	EXPECT_EQ(Changed.Packages.front().PackagePath, Data.GetPackagePath());
	EXPECT_EQ(Changed.Packages.back().PackagePath, Scenario.NewPath);
	DPluginCookManager::Selection = {};
}

TEST(FProjectAssetReferencesTests, CookRejectsInvalidGameMapsBeforePublication)
{
	using namespace Durin;
	auto Scenario = BuildScenario("InvalidCookMaps");
	auto Mounts = ConfigureAssets(Scenario);
	Testing::FScopedCookShaderModule ShaderModule;
	Testing::FScopedCookProject Project;
	auto* Data = CreatePackage(MakePath("/Game/Data"));
	ASSERT_NE(NewObject<DPrimaryDataAsset>(Data, "Data"), nullptr);
	ASSERT_TRUE(SavePackage(Data));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FCookRequest Request{.OutputRoot = Scenario.Root / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game};
	FCookRunResult Result;
	Project.Open(Scenario.Root, "Game:\n  DefaultLevel: /Game/Levels/New\nEditor:\n  StartupMap: [bad]\n");
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	const auto Manifest = Request.OutputRoot / "CookManifest.bin";
	const auto Before = FFileHelper::LoadFileToArray(Manifest);
	ASSERT_TRUE(Before);
	Project.Open(Scenario.Root, "Game:\n  DefaultLevel: /Game/Levels/Old\n"
		"AssetManager:\n  Types:\n    - {Type: Map}\n  AssetRules:\n    - {Id: 'Map:New', Rules: {CookRule: NeverCook}}\n");
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_NE(FormatCookRunError(Result).find("NeverCook"), std::string::npos);
	for (const auto* Bad : {"invalid", "/Game/Missing", "/Game/Data"})
	{
		Project.Open(Scenario.Root, std::format("Game:\n  DefaultLevel: {}\n", Bad));
		ASSERT_FALSE(FCookCoordinator().Run(Request, Result)) << Bad;
		EXPECT_NE(FormatCookRunError(Result).find("Game.DefaultLevel"), std::string::npos);
		auto After = FFileHelper::LoadFileToArray(Manifest);
		ASSERT_TRUE(After);
		EXPECT_EQ(*After, *Before);
	}
}

TEST(FProjectAssetReferencesTests, ResolvesUniqueLevelWithoutInferringPackageLeafName)
{
	FDefaultLevelScenario Scenario = BuildScenario("UniqueLevel");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto LegacyPath = MakePath("/Game/Levels/LegacyPackage");
	auto* Package = Durin::CreatePackage(LegacyPath);
	ASSERT_NE(Package, nullptr);
	ASSERT_NE(Durin::NewObject<Durin::DWorld>(Package, "LegacyLevel",
		Durin::EObjectFlags::Public | Durin::EObjectFlags::Standalone), nullptr);
	ASSERT_TRUE(Durin::SavePackage(Package));
	Durin::FSoftObjectPath LevelPath;
	const auto Result =
		Durin::ResolveLevelPackage(LegacyPath, LevelPath);
	ASSERT_TRUE(Result) << (Result ? std::string{} : Result.error().ToString());
	EXPECT_EQ(LevelPath.GetPackagePath(), LegacyPath);
	EXPECT_EQ(LevelPath.GetAssetPath().GetAssetName(), "LegacyLevel");
}

TEST(FProjectAssetReferencesTests, SummaryFlagsSurviveUnknownClassWhileLevelSelectionRequiresRegisteredWorld)
{
	using namespace Durin;
	auto Scenario = BuildScenario("LegacyDerivedWorld");
	auto MountFixture = ConfigureAssets(Scenario);
	FTopLevelAssetPath Path;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Scenario.NewPath, "LegacyName", Path));
	FPackageData Data{.PackagePath = Scenario.NewPath};
	Data.PackageFlags = EPackageFlags::ContainsMap;
	Data.TopLevelAssets.push_back({.AssetPath = Path, .AssetClassName = DDerivedMap::StaticClass()->GetQualifiedName().ToString()});
	ASSERT_TRUE(Data.ContainsMap());
	EXPECT_TRUE(MatchesPackageExtension("Level.dmap", Data.PackageFlags));
	EXPECT_FALSE(MatchesPackageExtension("Level.dasset", Data.PackageFlags));
	FSoftObjectPath Selected;
	ASSERT_TRUE(Private::ResolveLevelWorld(Data, Selected));
	EXPECT_EQ(Selected.GetAssetPath(), Path);
	Data.TopLevelAssets.push_back({.AssetPath = Path, .AssetClassName = "Durin::DWorld"});
	EXPECT_EQ(ValidateMapExports(Data.PackageFlags, Data.TopLevelAssets), false);
	Data.TopLevelAssets.pop_back();
	Data.TopLevelAssets.front().AssetClassName = "Missing::DUnregisteredWorld";
	EXPECT_FALSE(ValidateMapExports(Data.PackageFlags, Data.TopLevelAssets).has_value());
	EXPECT_TRUE(Data.ContainsMap());
	EXPECT_FALSE(Private::ResolveLevelWorld(Data, Selected));
	EXPECT_EQ(Selected.GetAssetPath(), Path);
}

TEST(FProjectAssetReferencesTests, LevelSelectionRejectsCookGeneratedPackages)
{
	using namespace Durin;
	auto Scenario = BuildScenario("CookGenerated");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto Path = Testing::MakePackageLeafTopLevelAssetPathForTests(Scenario.NewPath);
	const auto Prior = Testing::MakePackageLeafAssetObjectPathForTests(Scenario.OldPath);
	auto Output = Prior;
	FPackageData Data{.PackagePath = Scenario.NewPath};
	auto& Asset = Data.TopLevelAssets.emplace_back();
	Asset.AssetPath = Path;
	Asset.AssetClassName = DWorld::StaticClass()->GetQualifiedName().ToString();
	Data.PackageFlags = EPackageFlags::ContainsMap | EPackageFlags::CookGenerated;
	EXPECT_TRUE(Data.ContainsMap());
	EXPECT_TRUE(Data.IsCookGenerated());
	EXPECT_FALSE(Private::ResolveLevelWorld(Data, Output));
	EXPECT_EQ(Output, Prior);
	// Generated provenance alone never declares a map.
	Data.PackageFlags = EPackageFlags::CookGenerated;
	Asset.AssetClassName = "Durin::DObject";
	EXPECT_FALSE(Data.ContainsMap());
	EXPECT_TRUE(Data.IsCookGenerated());
}

TEST(FProjectAssetReferencesTests, InvalidWorldPathPreservesOutputAndReportsCorruptFile)
{
	using namespace Durin;
	FDefaultLevelScenario Scenario = BuildScenario("InvalidWorldPath");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto PriorPath = Testing::MakePackageLeafAssetObjectPathForTests(Scenario.OldPath);
	const FSoftObjectPath PackageOnly(Scenario.NewPath);
	ASSERT_FALSE(PackageOnly.GetAssetPath().IsValid());
	const auto WorldClass = DWorld::StaticClass()->GetQualifiedName().ToString();
	const FPackageData Package{.PackagePath = Scenario.NewPath, .TopLevelAssets = {
		FAssetData{.AssetPath = PackageOnly.GetAssetPath(), .AssetClassName = WorldClass}}, .PackageFlags = EPackageFlags::ContainsMap};
	auto LevelPath = PriorPath;

	const auto Result = Private::ResolveLevelWorld(Package, LevelPath);

	ASSERT_FALSE(Result);
	EXPECT_TRUE(Result.error().Is(PackageReadErrors::CorruptFile));
	EXPECT_EQ(Result.error().GetMessage(), "The default-level package contains an invalid map World object path.");
	EXPECT_EQ(LevelPath, PriorPath);
}

TEST(FProjectAssetReferencesTests, RejectsPackageWithoutTopLevelLevel)
{
	FDefaultLevelScenario Scenario = BuildScenario("NoLevel");
	auto MountFixture = ConfigureAssets(Scenario);
	const Durin::FPackagePath WorldPath =
		MakePath("/Game/Worlds/OnlyWorld");
	Durin::DLevel* World = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(WorldPath, World));
	ASSERT_NE(World, nullptr);
	ASSERT_TRUE(Durin::SavePackage(World->GetPackage()));
	ASSERT_TRUE(Durin::SavePackage(World->GetPackage(), {.Mode = Durin::EPackageSaveMode::Complete}));

	Durin::FSoftObjectPath LevelPath;
	const auto Result =
		Durin::ResolveLevelPackage(WorldPath, LevelPath);
	EXPECT_FALSE(Result);
	EXPECT_FALSE(LevelPath.IsValid());
}

TEST(FProjectAssetReferencesTests, RejectsPackageWithMultipleTopLevelLevels)
{
	FDefaultLevelScenario Scenario = BuildScenario("MultipleLevels");
	auto MountFixture = ConfigureAssets(Scenario);
	Durin::DPackage* Package =
		Durin::FindResidentPackage(Scenario.NewPath);
	ASSERT_NE(Package, nullptr);
	EXPECT_EQ(Durin::NewObject<Durin::DWorld>(Package, "Secondary"), nullptr);
	EXPECT_EQ(Durin::NewObject<DDerivedMap>(Package, "Derived"), nullptr);
	auto* Other = Durin::CreatePackage(MakePath("/Game/Other"));
	auto* World = Durin::NewObject<Durin::DWorld>(Other, "Moving");
	ASSERT_NE(World, nullptr);
	EXPECT_FALSE(World->Rename("Moving", Package));
	EXPECT_EQ(World->GetOuter(), Other);
	EXPECT_EQ(Package->GetTopLevelAssets().size(), 1u);
	ASSERT_TRUE(Durin::SavePackage(Package));
}

TEST(FProjectAssetReferencesTests, StartupResolutionFollowsRedirectsAndChecksTheResolvedProjectMount)
{
	FDefaultLevelScenario Scenario = BuildScenario("StartupResolution");
	auto MountFixture = ConfigureAssets(Scenario);
	{
		std::ofstream Settings(Scenario.Root / "Configs" / "Project.yaml", std::ios::app);
		Settings << "Editor:\n  StartupMap: " << Scenario.OldPath.GetView() << '\n';
	}
	Durin::FSoftObjectPath Path;
	std::string Error;
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error)) << Error;
	EXPECT_EQ(Path.GetPackagePath(), Scenario.NewPath);
	EXPECT_EQ(Path.GetAssetPath().GetAssetName(), Scenario.NewPath.GetPackageName());
	EXPECT_TRUE(Error.empty());
	// A similarly prefixed mount must not admit a resolved level from another project.
	Scenario.Project.MountRoot = "/DefaultLevelTest";
	EXPECT_FALSE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error));
	EXPECT_FALSE(Path.IsValid());
	EXPECT_NE(Error.find("outside the selected project mount"), std::string::npos);
}

TEST(FProjectAssetReferencesTests, StartupResolutionAcceptsNoLevelAndRejectsMalformedSettingsAndPaths)
{
	FDefaultLevelScenario Scenario = BuildScenario("StartupConfiguration");
	Durin::FSoftObjectPath Path;
	std::string Error = "stale error";
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error)) << Error;
	EXPECT_FALSE(Path.IsValid());
	EXPECT_TRUE(Error.empty());
	for (const auto Text : {"Editor: [", "Editor: []\n", "Editor:\n  StartupMap: []\n",
		"Editor:\n  StartupMap: not-an-absolute-package\n"})
	{
		std::ofstream Settings(Scenario.Root / "Configs" / "Project.yaml");
		Settings << Text;
		Settings.close();
		EXPECT_FALSE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error));
		EXPECT_FALSE(Path.IsValid());
		EXPECT_FALSE(Error.empty());
	}
}

TEST(FProjectAssetReferencesTests, StartupResolutionRejectsMissingLevel)
{
	FDefaultLevelScenario Scenario = BuildScenario("StartupInvalidAssets");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto WriteStartupMap = [&](std::string_view StartupMap) {
		std::ofstream Settings(Scenario.Root / "Configs" / "Project.yaml");
		Settings << "Editor:\n  StartupMap: " << StartupMap << '\n';
	};
	WriteStartupMap("/Game/Levels/Missing");
	Durin::FSoftObjectPath Path;
	std::string Error;
	EXPECT_FALSE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error));
	EXPECT_FALSE(Error.empty());

}

TEST(FProjectAssetReferencesTests, SavesAndClearsEditorStartupMapIndependentlyOfTheGameDefault)
{
	auto Scenario = BuildScenario("EditorStartupMap");
	auto MountFixture = ConfigureAssets(Scenario);
	{
		std::ofstream Settings(Scenario.Root / "Configs" / "Project.yaml", std::ios::app);
		Settings << "Editor:\n  Preserve: Keep\n";
	}
	Durin::FSoftObjectPath Path;
	std::string Error;
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error)) << Error;
	EXPECT_FALSE(Path.IsValid());
	const auto Selected = Durin::Testing::MakePackageLeafAssetObjectPathForTests(Scenario.NewPath);
	ASSERT_TRUE(Durin::DGameMapsSettings::SaveMaps(Scenario.Project, Selected, std::nullopt, Error)) << Error;
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error)) << Error;
	EXPECT_EQ(Path, Selected);
	const auto Saved = LoadSettings(Scenario);
	const auto Editor = Saved.GetRootView().GetView("Editor");
	EXPECT_EQ(Editor.GetView("StartupMap").GetString(), Scenario.NewPath.GetView());
	EXPECT_EQ(Editor.GetView("Preserve").GetString(), "Keep");
	EXPECT_EQ(Saved.GetRootView().GetView("RootValue").GetInt(), 17);
	ASSERT_TRUE(Durin::DGameMapsSettings::SaveMaps(Scenario.Project, Durin::FSoftObjectPath{}, std::nullopt, Error)) << Error;
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error)) << Error;
	EXPECT_FALSE(Path.IsValid());
	Durin::FProjectGameSettings Game;
	ASSERT_TRUE(Durin::FProjectGameSettingsStore::ForProject(Scenario.Project).Load(Game));
	EXPECT_EQ(Game.DefaultLevel, Scenario.OldPath.GetView());
}

TEST(FProjectAssetReferencesTests, MapSettingsApplyBothChangesOnlyAfterValidation)
{
	auto Scenario = BuildScenario("ApplyMaps");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto Selected = Durin::Testing::MakePackageLeafAssetObjectPathForTests(Scenario.NewPath);
	const auto Missing = Durin::Testing::MakePackageLeafAssetObjectPathForTests(MakePath("/Game/Levels/Missing"));
	std::string Error;
	EXPECT_FALSE(Durin::DGameMapsSettings::SaveMaps(Scenario.Project, Selected, Missing, Error));
	EXPECT_FALSE(Error.empty());
	const auto Before = LoadSettings(Scenario);
	EXPECT_FALSE(Before.GetRootView().GetView("Editor").IsValid());
	EXPECT_EQ(Before.GetRootView().GetView("Game").GetView("DefaultLevel").GetString(), Scenario.OldPath.GetView());

	ASSERT_TRUE(Durin::DGameMapsSettings::SaveMaps(Scenario.Project, Selected, Selected, Error)) << Error;
	Durin::FSoftObjectPath StartupMap;
	Durin::FSoftObjectPath DefaultMap;
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, StartupMap, Error)) << Error;
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadGameDefaultMap(Scenario.Project, DefaultMap, Error)) << Error;
	EXPECT_EQ(StartupMap, Selected);
	EXPECT_EQ(DefaultMap, Selected);
	const auto After = LoadSettings(Scenario);
	EXPECT_EQ(After.GetRootView().GetView("Game").GetView("DefaultLevel").GetString(), Scenario.NewPath.GetView());
	EXPECT_EQ(After.GetRootView().GetView("Game").GetView("Preserve").GetString(), "Keep");

	ASSERT_TRUE(Durin::DGameMapsSettings::SaveMaps(Scenario.Project, std::nullopt, Durin::FSoftObjectPath{}, Error)) << Error;
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadGameDefaultMap(Scenario.Project, DefaultMap, Error)) << Error;
	ASSERT_TRUE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, StartupMap, Error)) << Error;
	EXPECT_FALSE(DefaultMap.IsValid());
	EXPECT_EQ(StartupMap, Selected);
}

TEST(FProjectAssetReferencesTests, EditorStartupMapRejectsNonWorldAssetsAndCrossMountRedirects)
{
	auto Scenario = BuildScenario("EditorStartupRejectedMaps");
	Durin::Testing::FScopedCookProject Project;
	Project.Open(Scenario.Root, "Game: {}\n");
	const auto ExternalContent = Scenario.Root / "ExternalContent";
	std::filesystem::create_directories(ExternalContent);
	const std::array AdditionalMounts = {Durin::FMountPoint{
		.VirtualRoot = "/DefaultLevelTestsExternal/",
		.Owner = Durin::EMountOwner::Test,
		.Root = ExternalContent,
		.bAutoScan = true,
		.bContentWritable = true}};
	auto MountFixture = ConfigureAssets(Scenario, AdditionalMounts);
	const auto ExternalPath = MakePath("/DefaultLevelTestsExternal/Levels/External");
	Durin::DWorld* World = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(ExternalPath, World));
	ASSERT_TRUE(Durin::SavePackage(World->GetPackage()));
	const auto AliasPath = MakePath("/Game/Levels/ExternalAlias");
	Durin::DAssetRedirector* Redirector = nullptr;
	const auto Created = Durin::Testing::CreateAssetRedirectorForTests(AliasPath, ExternalPath, Redirector);
	ASSERT_TRUE(Created) << Created.error().ToString();
	ASSERT_TRUE(Durin::SavePackage(Redirector->GetPackage()));
	Durin::FSoftObjectPath Path;
	ASSERT_TRUE(Durin::ResolveLevelPackage(AliasPath, Path));
	ASSERT_EQ(Path.GetPackagePath(), ExternalPath);

	const auto NonWorldPath = MakePath("/Game/Levels/NonWorld");
	Durin::DLevel* NonWorld = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(NonWorldPath, NonWorld));
	ASSERT_TRUE(Durin::SavePackage(NonWorld->GetPackage()));
	const auto ConfigPath = Scenario.Root / "Configs" / "Project.yaml";
	const auto ExpectRejected = [&](const Durin::FPackagePath& StartupMap, std::string_view ExpectedError) {
		std::ofstream Settings(ConfigPath);
		Settings << "Game:\n  DefaultLevel: " << Scenario.NewPath.GetView()
			<< "\nEditor:\n  StartupMap: " << StartupMap.GetView() << '\n';
		Settings.close();
		ASSERT_TRUE(Settings.good());
		std::string Error;
		ASSERT_TRUE(Durin::ReloadProjectConfig(Error)) << Error;
		EXPECT_FALSE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error));
		EXPECT_FALSE(Path.IsValid());
		EXPECT_NE(Error.find(ExpectedError), std::string::npos) << Error;
	};
	ExpectRejected(AliasPath, "outside the selected project mount");
	FixMapAlias(AliasPath);
	EXPECT_NE(Durin::FindPackageExact(AliasPath), nullptr);
	ExpectRejected(NonWorldPath, "is invalid");
}
