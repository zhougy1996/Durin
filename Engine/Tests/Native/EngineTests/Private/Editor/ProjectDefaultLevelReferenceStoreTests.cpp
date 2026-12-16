#include "Asset/References.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetTools/MutationTesting.h"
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
#include "Settings/ProjectDefaultLevelReferenceStore.h"
#include "Yaml/Yaml.h"

namespace
{
	auto MakePath(std::string_view Text) -> Durin::FPackagePath
	{
		Durin::FPackagePath Path;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(Text, Path));
		return Path;
	}

	auto Rename(const Durin::FPackagePath& Source, const Durin::FPackagePath& Destination) -> bool
	{ return Durin::Testing::RenamePackageLeafAssetForTesting(Source, Destination); }

	class FScopedStoreRegistration
	{
	public:
		explicit FScopedStoreRegistration(
			std::shared_ptr<Durin::IAssetReferenceStore> Store)
			: Handle(Durin::RegisterAssetReferenceStore(Store))
		{
		}

		~FScopedStoreRegistration()
		{
			Durin::UnregisterAssetReferenceStore(Handle);
		}

	private:
		Durin::FAssetReferenceStoreHandle Handle = 0;
	};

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
			.MountRoot = "/DefaultLevelTests/"};
		return Scenario;
	}

	auto ConfigureAssets(FDefaultLevelScenario& Scenario, std::span<const Durin::FMountPoint> AdditionalMounts = {})
		-> std::unique_ptr<Durin::Testing::FScopedMountRegistryFixture>
	{
		Durin::ShutdownAssetRuntime();
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		Durin::InitializeAssetRuntime();
		Durin::FPaths::SetDerivedDataCacheDirForTests(
			(Scenario.Root / "DerivedDataCache").generic_string());
		std::vector<Durin::FMountPoint> Mounts = {{
			.VirtualRoot = "/DefaultLevelTests/",
			.Owner = Durin::EMountOwner::Test,
			.Root = Scenario.Root / "Content",
			.bAutoScan = true,
			.bContentWritable = true}};
		Mounts.insert(Mounts.end(), AdditionalMounts.begin(), AdditionalMounts.end());
		auto Fixture = std::make_unique<
			Durin::Testing::FScopedMountRegistryFixture>(Mounts);
		EXPECT_TRUE(Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation));
		Scenario.OldPath = MakePath("/DefaultLevelTests/Levels/Old");
		Scenario.NewPath = MakePath("/DefaultLevelTests/Levels/New");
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

	auto LoadSettings(const FDefaultLevelScenario& Scenario) -> Durin::FYamlDocument
	{
		Durin::FYamlDocument Document;
		const auto Loaded = Document.LoadFromFile(Scenario.Root / "Configs" / "Project.yaml");
		EXPECT_TRUE(Loaded) << Loaded.error().ToString();
		return Document;
	}
}

TEST(FProjectDefaultLevelReferenceStoreTests, FixUpRewritesYamlAndPreservesOtherSettings)
{
	FDefaultLevelScenario Scenario = BuildScenario("Rewrite");
	auto MountFixture = ConfigureAssets(Scenario);
	auto Store = std::make_shared<Durin::LevelEditor::FProjectDefaultLevelReferenceStore>(
		[&] { return &Scenario.Project; });
	FScopedStoreRegistration Registration(Store);
	ASSERT_TRUE(Durin::FixupPackageFilesForTesting(
		std::span{&Scenario.OldPath, 1},
		Durin::EPackageAliasFixupTestMode::RewriteAndDelete).Result);
	EXPECT_EQ(Durin::FindPackageExact(
		Scenario.OldPath), nullptr);
	const Durin::FYamlDocument Settings = LoadSettings(Scenario);
	EXPECT_EQ(Settings.GetRootView().GetView("Game")
		.GetView("DefaultLevel").GetString(), Scenario.NewPath.ToString());
	EXPECT_EQ(Settings.GetRootView().GetView("Game")
		.GetView("Preserve").GetString(), "Keep");
	EXPECT_EQ(Settings.GetRootView().GetView("RootValue").GetInt(), 17);
}

TEST(FProjectDefaultLevelReferenceStoreTests, VerificationFailureRetainsPublishedSettings)
{
	FDefaultLevelScenario Scenario = BuildScenario("Restore");
	auto MountFixture = ConfigureAssets(Scenario);
	auto Store = std::make_shared<Durin::LevelEditor::FProjectDefaultLevelReferenceStore>(
		[&] { return &Scenario.Project; });
	FScopedStoreRegistration Registration(Store);
	Durin::SetAssetRedirectorFixupFailurePointForTesting(
		Durin::EAssetRedirectorFixupFailurePoint::Verify);
	const auto Details = Durin::FixupPackageFilesForTesting(
		std::span{&Scenario.OldPath, 1},
		Durin::EPackageAliasFixupTestMode::RewriteAndDelete);
	const auto& Result = Details.Result;
	Durin::SetAssetRedirectorFixupFailurePointForTesting(
		Durin::EAssetRedirectorFixupFailurePoint::None);
	EXPECT_TRUE(!Result && Result.error().Is(Durin::AssetWriteErrors::IoError));
	const auto Alias = Durin::FindPackageExact(
		Scenario.OldPath);
	ASSERT_NE(Alias, nullptr);
	EXPECT_TRUE(Alias->TopLevelAssets.front().IsRedirector());
	const Durin::FYamlDocument Settings = LoadSettings(Scenario);
	EXPECT_EQ(Settings.GetRootView().GetView("Game")
		.GetView("DefaultLevel").GetString(), Scenario.NewPath.ToString());
}

TEST(FProjectDefaultLevelReferenceStoreTests, CookContributesCanonicalRootWithoutEditingYaml)
{
	FDefaultLevelScenario Scenario = BuildScenario("CookRoot");
	auto MountFixture = ConfigureAssets(Scenario);
	auto Store = std::make_shared<Durin::LevelEditor::FProjectDefaultLevelReferenceStore>(
		[&] { return &Scenario.Project; });
	FScopedStoreRegistration Registration(Store);

	Durin::FAssetReferenceStoreSnapshot Snapshot;
	ASSERT_TRUE(Store->CaptureSnapshot(Snapshot));
	ASSERT_EQ(Snapshot.Occurrences.size(), 1u);
	EXPECT_TRUE(Snapshot.Occurrences.front().bCookRoot);
	EXPECT_EQ(
		Snapshot.Occurrences.front().ExpectedClass,
		Durin::DWorld::StaticClass()->GetQualifiedName().ToString());

	std::vector<Durin::FPackagePath> Reachable;
	ASSERT_TRUE(Durin::BuildCookReachability(
		{}, Reachable));
	EXPECT_EQ(Reachable, (std::vector{Scenario.NewPath}));
	const Durin::FYamlDocument Settings = LoadSettings(Scenario);
	EXPECT_EQ(Settings.GetRootView().GetView("Game")
		.GetView("DefaultLevel").GetString(), Scenario.OldPath.ToString());
}

TEST(FProjectDefaultLevelReferenceStoreTests, ResolvesUniqueLevelWithoutInferringPackageLeafName)
{
	FDefaultLevelScenario Scenario = BuildScenario("UniqueLevel");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto LegacyPath = MakePath("/DefaultLevelTests/Levels/LegacyPackage");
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

TEST(FProjectDefaultLevelReferenceStoreTests, InvalidWorldPathPreservesOutputAndReportsCorruptFile)
{
	using namespace Durin;
	FDefaultLevelScenario Scenario = BuildScenario("InvalidWorldPath");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto PriorPath = Testing::MakePackageLeafAssetObjectPathForTests(Scenario.OldPath);
	const auto ValidWorld = Testing::MakePackageLeafTopLevelAssetPathForTests(Scenario.NewPath);
	const FSoftObjectPath PackageOnly(Scenario.NewPath);
	ASSERT_FALSE(PackageOnly.GetAssetPath().IsValid());
	const auto WorldClass = DWorld::StaticClass()->GetQualifiedName().ToString();
	const std::array TopLevelAssets{
		FAssetData{.AssetPath = ValidWorld, .AssetClassName = WorldClass},
		FAssetData{.AssetPath = PackageOnly.GetAssetPath(), .AssetClassName = WorldClass}};
	auto LevelPath = PriorPath;

	const auto Result = Private::ResolveLevelWorld(Scenario.NewPath, TopLevelAssets, LevelPath);

	ASSERT_FALSE(Result);
	EXPECT_TRUE(Result.error().Is(PackageReadErrors::CorruptFile));
	EXPECT_EQ(Result.error().GetMessage(), "The default-level package contains an invalid map World object path.");
	EXPECT_EQ(LevelPath, PriorPath);
}

TEST(FProjectDefaultLevelReferenceStoreTests, RejectsPackageWithoutTopLevelLevel)
{
	FDefaultLevelScenario Scenario = BuildScenario("NoLevel");
	auto MountFixture = ConfigureAssets(Scenario);
	const Durin::FPackagePath WorldPath =
		MakePath("/DefaultLevelTests/Worlds/OnlyWorld");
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

TEST(FProjectDefaultLevelReferenceStoreTests, RejectsPackageWithMultipleTopLevelLevels)
{
	FDefaultLevelScenario Scenario = BuildScenario("MultipleLevels");
	auto MountFixture = ConfigureAssets(Scenario);
	Durin::DPackage* Package =
		Durin::FindResidentPackage(Scenario.NewPath);
	ASSERT_NE(Package, nullptr);
	Durin::DWorld* Secondary =
		Durin::NewObject<Durin::DWorld>(Package, "Secondary");
	ASSERT_NE(Secondary, nullptr);
	ASSERT_TRUE(Durin::SavePackage(Package));

	Durin::FSoftObjectPath LevelPath;
	const auto Result =
		Durin::ResolveLevelPackage(Scenario.NewPath, LevelPath);
	EXPECT_FALSE(Result);
	EXPECT_FALSE(LevelPath.IsValid());
}

TEST(FProjectDefaultLevelReferenceStoreTests, StartupResolutionFollowsRedirectsAndChecksTheResolvedProjectMount)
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

TEST(FProjectDefaultLevelReferenceStoreTests, StartupResolutionAcceptsNoLevelAndRejectsMalformedSettingsAndPaths)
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

TEST(FProjectDefaultLevelReferenceStoreTests, StartupResolutionRejectsMissingAndAmbiguousLevels)
{
	FDefaultLevelScenario Scenario = BuildScenario("StartupInvalidAssets");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto WriteStartupMap = [&](std::string_view StartupMap) {
		std::ofstream Settings(Scenario.Root / "Configs" / "Project.yaml");
		Settings << "Editor:\n  StartupMap: " << StartupMap << '\n';
	};
	WriteStartupMap("/DefaultLevelTests/Levels/Missing");
	Durin::FSoftObjectPath Path;
	std::string Error;
	EXPECT_FALSE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error));
	EXPECT_FALSE(Error.empty());
	WriteStartupMap(Scenario.NewPath.GetView());
	auto* Package = Durin::FindResidentPackage(Scenario.NewPath);
	ASSERT_NE(Package, nullptr);
	ASSERT_NE(Durin::NewObject<Durin::DWorld>(Package, "Secondary"), nullptr);
	ASSERT_TRUE(Durin::SavePackage(Package));
	EXPECT_FALSE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error));
	EXPECT_FALSE(Path.IsValid());
	EXPECT_FALSE(Error.empty());
}

TEST(FProjectDefaultLevelReferenceStoreTests, SavesAndClearsEditorStartupMapIndependentlyOfTheGameDefault)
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

TEST(FProjectDefaultLevelReferenceStoreTests, MapSettingsApplyBothChangesOnlyAfterValidation)
{
	auto Scenario = BuildScenario("ApplyMaps");
	auto MountFixture = ConfigureAssets(Scenario);
	const auto Selected = Durin::Testing::MakePackageLeafAssetObjectPathForTests(Scenario.NewPath);
	const auto Missing = Durin::Testing::MakePackageLeafAssetObjectPathForTests(MakePath("/DefaultLevelTests/Levels/Missing"));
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

TEST(FProjectDefaultLevelReferenceStoreTests, EditorStartupMapRejectsNonWorldAssetsAndCrossMountRedirects)
{
	auto Scenario = BuildScenario("EditorStartupRejectedMaps");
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
	const auto AliasPath = MakePath("/DefaultLevelTests/Levels/ExternalAlias");
	Durin::DAssetRedirector* Redirector = nullptr;
	const auto Created = Durin::Testing::CreateAssetRedirectorForTests(AliasPath, ExternalPath, Redirector);
	ASSERT_TRUE(Created) << Created.error().ToString();
	ASSERT_TRUE(Durin::SavePackage(Redirector->GetPackage()));
	Durin::FSoftObjectPath Path;
	ASSERT_TRUE(Durin::ResolveLevelPackage(AliasPath, Path));
	ASSERT_EQ(Path.GetPackagePath(), ExternalPath);

	const auto NonWorldPath = MakePath("/DefaultLevelTests/Levels/NonWorld");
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
		EXPECT_FALSE(Durin::DGameMapsSettings::LoadEditorStartupMap(Scenario.Project, Path, Error));
		EXPECT_FALSE(Path.IsValid());
		EXPECT_NE(Error.find(ExpectedError), std::string::npos) << Error;
	};
	ExpectRejected(AliasPath, "outside the selected project mount");
	ExpectRejected(NonWorldPath, "is invalid");
}
