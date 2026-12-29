#include "CookTestCapture.h"
#include "NativeCookTestSupport.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeRenderingThreadEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "Engine/World.h"
#include "Tasks/TaskScheduler.h"
#include "TargetPlatform.h"
#include "Texture/Texture2DCompilationTestSupport.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeAssetBuildTestSupport.h"
#include "RenderingThread.h"
#include "Asset/Cook.h"
#include "DerivedDataBuildSession.h"
#include "DerivedDataBuildFunction.h"
#include "DerivedDataBuildDefinition.h"
#include "Engine/AssetManager.h"
#include "Engine/PrimaryDataAsset.h"
#include "Engine/Level.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/PackageFormat.h"
#include "DObject/PackageLinker.h"
#include "Project/Project.h"
#include "Engine/ProjectConfig.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetRegistry/Scan.h"
#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"
#include "Asset/PackageInventory.h"
#include "NativePackageTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Object.h"
#include "DObject/Package.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "Asset/OfflinePreparation.h"
#include "DerivedDataCache/DerivedDataCacheDiagnostics.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "Modules/ModuleManager.h"
#include "Shader/GlobalShader.h"
#include "ShaderBuild/ShaderPaths.h"
#include "NativeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilation.h"
#include "Texture/TextureCube.h"
#include "Texture/TextureSource.h"
#include "Texture/VolumeTexture.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/CustomVersion.h"
#include "StaticMesh/StaticMesh.h"
#include "Physics/BodySetup.h"

#include <gtest/gtest.h>
#include "../../../../Source/Runtime/Engine/Private/Materials/MaterialTranslation.h"
#include "Shader/ShaderCompilingManager.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment> Environments;
}

namespace
{
	using namespace Durin;

	using Testing::FScopedCookProject;

	class DCookReferenceFixture : public DObject
	{
	public:
		static inline std::function<void(FObjectCookContext&)> SchemaHook;
		static inline std::function<void(FObjectCookContext&)> InstanceHook;
		static inline std::function<void(FObjectPreSaveContext&)> SaveHook;
		static inline std::function<FObjectCookResult(DObject&, std::string_view, FCookedPlatformData&)> PrepareHook;
		static inline uint32 Constructions = 0, Begins = 0, Clears = 0;
		explicit DCookReferenceFixture(const FObjectInitializer& Initializer = FObjectInitializer::Get()) : DObject(Initializer) { ++Constructions; }
		static auto AppendToClassSchema(FObjectCookContext& Context) -> void { if (SchemaHook) SchemaHook(Context); }
		auto OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void override {
			DObject::OnCookEvent(Event, Context);
			if (Context.bCooking && InstanceHook) InstanceHook(Context);
		}
		auto BeginCacheForCookedPlatformData(const ITargetPlatform* Target) -> void override {
			DObject::BeginCacheForCookedPlatformData(Target); ++Begins;
			FCookedPlatformData::Begin(*this, Target, [this](FCookedPlatformData& Preparation) {
				if (PrepareHook) {
					const auto Result = PrepareHook(*this, Preparation.Package, Preparation);
					if (!Result) Preparation.Result = Result;
				}
			});
		}
		auto ClearCachedCookedPlatformData(const ITargetPlatform* Target) -> void override {
			++Clears; DObject::ClearCachedCookedPlatformData(Target);
		}
		auto PreSave(FObjectPreSaveContext& Context) -> void override { DObject::PreSave(Context); if (SaveHook) SaveHook(Context); }
		static auto Reset() -> void { SchemaHook = {}; InstanceHook = {}; PrepareHook = {}; SaveHook = {}; Constructions = Begins = Clears = 0; }
		static void __DefaultConstructor(const FObjectInitializer& X) { new (X.GetObj()) DCookReferenceFixture(X); }
		static auto StaticClassNoRegister() -> DClass*
		{
			static DClass* Class = nullptr;
			if (!Class) {
				Class = new DClass(EC_StaticConstructor, "DCookReferenceFixture", sizeof(DCookReferenceFixture), alignof(DCookReferenceFixture), EObjectFlags::NoFlags, EClassFlags::None, EClassCastFlags::DClass, (DClass::ClassConstructorType)InternalConstructor<DCookReferenceFixture>);
				Class->SetSuperStructBase(DObject::StaticClass());
				Class->Register(DClass::StaticClass, "", "DCookReferenceFixture");
			}
			return Class;
		}
		static auto StaticClass() -> DClass*
		{
			static const auto Runtime = DurinCodeGen::FObjectPropertyParams::ObjectPtr<DObject>("RuntimeReference", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DCookReferenceFixture, RuntimeReference), &DObject::StaticClass);
			static const auto Editor = DurinCodeGen::FObjectPropertyParams::ObjectPtr<DObject>("EditorReference", EPropertyFlags::EditorOnly, 1, STRUCT_OFFSET_UINT16(DCookReferenceFixture, EditorReference), &DObject::StaticClass);
			static const DurinCodeGen::FPropertyParamsBase* Properties[] = {&Runtime, &Editor};
			static const DurinCodeGen::FClassParams Params = {
				.ClassNoRegisterFunc = &StaticClassNoRegister, .QualifiedClassName = "Tests::DCookReferenceFixture",
				.ShortClassName = "DCookReferenceFixture", .PropertyParams = Properties, .NumProperties = std::size(Properties),
				.CookSchema = &AppendToClassSchema};
			static DClass* Class = DurinCodeGen::ConstructDClass(Params);
			return Class;
		}
		auto NeedsLoadForTargetPlatform(const ITargetPlatform* Target) const -> bool override
		{ return !bWin64Only || (Target && Target->GetPlatform() == ECookTargetPlatform::Win64); }
		bool bWin64Only = false;
		TObjectPtr<DObject> RuntimeReference;
		TObjectPtr<DObject> EditorReference;
	};

	class DCookPrimaryFixture : public DPrimaryDataAsset
	{
	public:
		explicit DCookPrimaryFixture(const FObjectInitializer& Initializer = FObjectInitializer::Get()) : DPrimaryDataAsset(Initializer) {}
		static void __DefaultConstructor(const FObjectInitializer& X) { new (X.GetObj()) DCookPrimaryFixture(X); }
		static auto StaticClassNoRegister() -> DClass*
		{
			static DClass* Class = nullptr;
			if (!Class) {
				Class = new DClass(EC_StaticConstructor, "DCookPrimaryFixture", sizeof(DCookPrimaryFixture), alignof(DCookPrimaryFixture),
					EObjectFlags::NoFlags, EClassFlags::None, EClassCastFlags::DClass, (DClass::ClassConstructorType)InternalConstructor<DCookPrimaryFixture>);
				Class->SetSuperStructBase(DPrimaryDataAsset::StaticClass());
				Class->Register(DClass::StaticClass, "", "DCookPrimaryFixture");
			}
			return Class;
		}
		static auto StaticClass() -> DClass*
		{
			// Cook must include this bundle even though the ordinary field is stripped.
			static const auto Bundle = DurinCodeGen::FSoftObjectPropertyParams::Create<TSoftObjectPtr<DObject>>(
				"BundleReference", EPropertyFlags::EditorOnly, 1, STRUCT_OFFSET_UINT16(DCookPrimaryFixture, BundleReference), &DObject::StaticClass);
			static const auto Runtime = DurinCodeGen::FObjectPropertyParams::ObjectPtr<DObject>(
                "RuntimeReference", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DCookPrimaryFixture, RuntimeReference), &DObject::StaticClass);
            static const DurinCodeGen::FPropertyParamsBase* Properties[] = {&Bundle, &Runtime};
			static const DurinCodeGen::FClassParams Params = {
				.ClassNoRegisterFunc = &StaticClassNoRegister, .QualifiedClassName = "Tests::DCookPrimaryFixture",
				.ShortClassName = "DCookPrimaryFixture", .PropertyParams = Properties, .NumProperties = std::size(Properties)};
			static DClass* Class = DurinCodeGen::ConstructDClass(Params); return Class;
		}
		auto UpdateAssetBundleData(FAssetBundleData& Data) const -> void override
		{
			if (!BundleReference.IsNull()) (void)Data.AddBundleAsset(FName("Game"), BundleReference.ToSoftObjectPath().GetAssetPath());
		}
		TSoftObjectPtr<DObject> BundleReference;
        TObjectPtr<DObject> RuntimeReference;
	};

	auto PumpPrimary(const std::shared_ptr<FStreamableHandle>& Handle) -> void
	{
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (!Handle->IsComplete() && std::chrono::steady_clock::now() < Deadline) {
			ProcessAsyncLoading(10, 100); std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		ASSERT_TRUE(Handle->IsComplete()); ASSERT_FALSE(Handle->HasError()) << (Handle->GetError() ? Handle->GetError()->ToString() : std::string{});
	}

	class DCookSecondaryFixture : public DObject
	{
	public:
		static inline std::function<void(FObjectCookContext&)> SecondarySchema;
		static inline std::function<void(FObjectCookContext&)> SecondaryInstance;
		explicit DCookSecondaryFixture(const FObjectInitializer& Initializer = FObjectInitializer::Get()) : DObject(Initializer) {}
		static auto __DefaultConstructor(const FObjectInitializer& X) -> void { new (X.GetObj()) DCookSecondaryFixture(X); }
		auto IsEditorOnly() const -> bool override { return true; }
		static auto AppendToClassSchema(FObjectCookContext& Context) -> void { if (SecondarySchema) SecondarySchema(Context); }
		auto OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void override {
			DObject::OnCookEvent(Event, Context);
			if (Context.bCooking && SecondaryInstance) SecondaryInstance(Context);
		}
		static auto StaticClassNoRegister() -> DClass* {
			static DClass* Class = [] {
				auto* C = new DClass(EC_StaticConstructor, "DCookSecondaryFixture", sizeof(DCookSecondaryFixture), alignof(DCookSecondaryFixture),
					EObjectFlags::NoFlags, EClassFlags::None, EClassCastFlags::DClass, &InternalConstructor<DCookSecondaryFixture>);
				C->SetSuperStructBase(DObject::StaticClass()); C->Register(DClass::StaticClass, "", "DCookSecondaryFixture"); return C;
			}(); return Class;
		}
		static auto StaticClass() -> DClass* {
			static const DurinCodeGen::FClassParams Params{.ClassNoRegisterFunc = &StaticClassNoRegister,
				.QualifiedClassName = "Tests::DCookSecondaryFixture", .ShortClassName = "DCookSecondaryFixture", .CookSchema = &AppendToClassSchema};
			static DClass* Class = DurinCodeGen::ConstructDClass(Params); return Class;
		}
	};

	// Keeps the Cook shader library independent of the renderer's production inventory.
	class FCookFixtureShader : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FCookFixtureShader, FGlobalShader,
			"/CookFixture/Minimal", EShaderFrequency::Compute, "Main");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FCookFixtureShader);

	auto Inventory(const std::filesystem::path& Root) -> std::map<std::string, FXxHash128>
	{
		std::map<std::string, FXxHash128> Result;
		for (const auto& Entry : std::filesystem::recursive_directory_iterator(Root))
		{
			if (!Entry.is_regular_file()) continue;
			FByteBuffer Bytes;
			auto BytesRead = FFileHelper::LoadFileToArray(Entry.path());
			EXPECT_TRUE(BytesRead) << BytesRead.error().GetMessage();
			if (BytesRead) Bytes = std::move(*BytesRead);
			Result.emplace(Entry.path().lexically_relative(Root).generic_string(), FXxHash128::HashBuffer(Bytes));
		}
		return Result;
	}

	// Owns type-fixture hooks while each test supplies an isolated content mount.
	class FCookFunctionalTests : public Durin::Testing::TTaskTest<2, true>
	{
	protected:
		static auto SetUpTestSuite() -> void
		{
			Durin::Testing::LoadAssetBuildModulesForTests();
			Testing::InitializeAssetSystemForTests();
			ASSERT_NO_FATAL_FAILURE(TTaskTest::SetUpTestSuite());
			InitializeAssetCompilingManager();
			static const FGlobalShaderSetRegistration Shaders("CookFixture", "CookFixture.Minimal",
				EShaderRequestEligibility::GameAndEditor, {&FCookFixtureShader::StaticType()});
			ASSERT_TRUE(Shaders.IsValid());
			const auto ShaderRoot = Testing::GetTestWorkDirectory() / "CookShaders";
			std::filesystem::create_directories(ShaderRoot);
			const std::string Source = "[shader(\"compute\")] [numthreads(1,1,1)] void Main() {}";
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Source)), ShaderRoot / "Minimal.slang"));
			FShaderPaths::RegisterMountPoint("/CookFixture/", ShaderRoot.generic_string(),
				(Testing::GetTestWorkDirectory() / "CookShaderCache").generic_string());
			FModuleManager::Get().LoadModuleChecked("ShaderBuild");
			FModuleManager::Get().LoadModuleChecked("Renderer");
		}
		static auto TearDownTestSuite() -> void
		{
			FAssetCompilingManager::Get().FinishAllCompilation();
			{
				Durin::Testing::FScopedRenderingThread Queue;
				FModuleManager::Get().UnloadModule("Renderer", true);
			}
			ShutdownAssetCompilingManager();
			TTaskTest::TearDownTestSuite();
		}
		auto SetUp() -> void override { DCookReferenceFixture::Reset(); DCookSecondaryFixture::SecondarySchema = {}; DCookSecondaryFixture::SecondaryInstance = {}; }
		auto TearDown() -> void override { DCookReferenceFixture::Reset(); DCookSecondaryFixture::SecondarySchema = {}; DCookSecondaryFixture::SecondaryInstance = {}; }
		FScopedOfflinePreparation Offline;
	};
}

TEST_F(FCookFunctionalTests, PrimaryMapAndDataAssetCookDiscoverAndReleaseWithoutAuthoredContent)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookPrimaryLifecycle");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookPrimary/", (Fixture / "Content").generic_string());
	FScopedCookProject Project;
	Project.Open(Fixture, "Game:\n  DefaultLevel: /CookPrimary/Map\nAssetManager:\n  Types:\n"
		"    - {Type: Map}\n    - {Type: DCookPrimaryFixture, Rules: {CookRule: AlwaysCook}}\n");
	ASSERT_TRUE(HasCurrentProject());
	const auto MakePath = [](std::string_view Name) { FPackagePath Path; EXPECT_TRUE(FPackagePath::TryCreate("/CookPrimary/" + std::string(Name), Path)); return Path; };
	const auto MapPath = MakePath("Map"), DataPath = MakePath("Data"), SecondaryPath = MakePath("Secondary"), UnusedPath = MakePath("Unused");
	auto* SecondaryPackage = CreatePackage(SecondaryPath);
	auto* Secondary = NewObject<DObject>(SecondaryPackage, "Secondary");
	ASSERT_TRUE(SavePackage(SecondaryPackage));
	auto* DataPackage = CreatePackage(DataPath);
	auto* Data = NewObject<DCookPrimaryFixture>(DataPackage, "Data");
	ASSERT_TRUE(Data->BundleReference.TrySetObject(Secondary));
	const auto DataId = Data->GetPrimaryAssetId();
	ASSERT_TRUE(SavePackage(DataPackage));
	auto* MapPackage = CreatePackage(MapPath);
	auto* Map = NewObject<DWorld>(MapPackage, "Map");
	const auto MapId = Map->GetPrimaryAssetId();
	ASSERT_TRUE(SavePackage(MapPackage));
	auto* UnusedPackage = CreatePackage(UnusedPath); ASSERT_NE(NewObject<DObject>(UnusedPackage, "Unused"), nullptr);
	ASSERT_TRUE(SavePackage(UnusedPackage));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FAssetManagerSettings Settings;
	ASSERT_TRUE(FProjectAssetManagerSettingsStore(Fixture / "Configs/Project.yaml").Load(Settings));
	TStrongObjectPtr<DAssetManager> Manager(NewObject<DAssetManager>());
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	const auto AuthoredMap = Manager->GetPrimaryAssetPath(MapId), AuthoredData = Manager->GetPrimaryAssetPath(DataId);
	const std::array Bundles{FName("Game")};
	auto AuthoredMapLoad = Manager->LoadPrimaryAsset(MapId); PumpPrimary(AuthoredMapLoad);
	auto AuthoredDataLoad = Manager->LoadPrimaryAsset(DataId, Bundles); PumpPrimary(AuthoredDataLoad);
	EXPECT_EQ(Manager->GetPrimaryAssetObject(DataId), Data);
	Manager->Shutdown(); AuthoredMapLoad->ReleaseHandle(); AuthoredDataLoad->ReleaseHandle();
	const auto Before = Inventory(Fixture / "Content");
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 3u);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	for (const auto& Package : Result.Packages) EXPECT_EQ(Package.Status, ECookPackageStatus::CookHit);
	EXPECT_TRUE(std::filesystem::exists(Request.OutputRoot / "Content/CookPrimary/Map.dmap"));
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "Content/CookPrimary/Map.dasset"));
	EXPECT_EQ(Inventory(Fixture / "Content"), Before);
	std::filesystem::rename(Fixture / "Content", Fixture / "HiddenContent");
	Testing::FScopedAssetRuntimeForTests Runtime;
	const auto IndexFile = Request.OutputRoot / "Content/CookedRegistry.bin";
	const auto Index = FFileHelper::LoadFileToArray(IndexFile);
	ASSERT_TRUE(Index);
	auto BadIndex = *Index;
	BadIndex.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(BadIndex, IndexFile));
	EXPECT_FALSE(Runtime.RestartCooked(Request.OutputRoot));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Index, IndexFile));

	const auto SecondaryFile = Request.OutputRoot / "Content/CookPrimary/Secondary.dasset";
	const auto SecondaryBytes = FFileHelper::LoadFileToArray(SecondaryFile);
	ASSERT_TRUE(SecondaryBytes);
	ASSERT_TRUE(std::filesystem::remove(SecondaryFile));
	ASSERT_TRUE(Runtime.RestartCooked(Request.OutputRoot));
	ASSERT_TRUE(FindPackageExact(SecondaryPath));
	EXPECT_EQ(LoadPackage(SecondaryPath), nullptr);
	auto Corrupt = *SecondaryBytes;
	Corrupt.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Corrupt, SecondaryFile));
	std::optional<UnifiedError::FError> Failure;
	EXPECT_EQ(LoadPackage(SecondaryPath, &Failure), nullptr);
	ASSERT_TRUE(Failure);
	EXPECT_NE(Failure->ToString().find("differs from CookManifest"), std::string::npos);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*SecondaryBytes, SecondaryFile));
	// No mount reconfiguration or authored/Editor registry scan after switching.
	EXPECT_EQ(FindPackageExact(UnusedPath), nullptr);
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	EXPECT_EQ(Manager->GetPrimaryAssetPath(MapId), AuthoredMap);
	EXPECT_EQ(Manager->GetPrimaryAssetPath(DataId), AuthoredData);
	auto CookedMapLoad = Manager->LoadPrimaryAsset(MapId); PumpPrimary(CookedMapLoad);
	auto CookedDataLoad = Manager->LoadPrimaryAsset(DataId, Bundles); PumpPrimary(CookedDataLoad);
	TWeakObjectPtr<DObject> WeakMap(Manager->GetPrimaryAssetObject(MapId)), WeakData(Manager->GetPrimaryAssetObject(DataId));
	ASSERT_NE(FindResidentPackage(SecondaryPath), nullptr);
	TWeakObjectPtr<DObject> WeakSecondary(FindResidentPackage(SecondaryPath)->FindTopLevelAsset("Secondary"));
	ASSERT_TRUE(WeakMap.IsValid()); ASSERT_TRUE(WeakData.IsValid()); ASSERT_TRUE(WeakSecondary.IsValid());
	EXPECT_TRUE(Manager->UnloadPrimaryAsset(MapId)); EXPECT_TRUE(Manager->UnloadPrimaryAsset(DataId));
	CookedMapLoad->ReleaseHandle(); CookedDataLoad->ReleaseHandle(); CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(WeakMap.IsValid()); EXPECT_FALSE(WeakData.IsValid()); EXPECT_FALSE(WeakSecondary.IsValid());
	Manager->Shutdown();
}

TEST_F(FCookFunctionalTests, ProjectDefaultDataTracksReferencesAndRejectsInvalidOrBlockedInputs)
{
    const auto Fixture = Testing::CreateTestFixtureDirectory("CookProjectDefaultData");
    Testing::FScopedMountRegistryFixture Mounts;
    Testing::RegisterMountPointForTests("/CookPrimary/", (Fixture / "Content").generic_string());
    FScopedCookProject Project;
    const std::string Settings = "Game:\n  DefaultData: /CookPrimary/Defaults.Defaults\n";
    Project.Open(Fixture, Settings);
    const auto Path = [](std::string_view Name) { FPackagePath P; EXPECT_TRUE(FPackagePath::TryCreate("/CookPrimary/" + std::string(Name), P)); return P; };
    auto* MeshPackage = CreatePackage(Path("Mesh"));
    auto* Mesh = NewObject<DPrimaryDataAsset>(MeshPackage, "Mesh"); ASSERT_TRUE(SavePackage(MeshPackage));
    auto* DataPackage = CreatePackage(Path("Defaults"));
    auto* Data = NewObject<DCookPrimaryFixture>(DataPackage, "Defaults");
    Data->RuntimeReference = Mesh; ASSERT_TRUE(SavePackage(DataPackage));
    auto* Optional = CreatePackage(Path("Optional")); auto* Alternative = NewObject<DObject>(Optional, "Optional"); ASSERT_TRUE(SavePackage(Optional));
    ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
    FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
    FCookRunResult Result;
    Request.ExplainPackage = Path("Mesh");
    ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
    ASSERT_EQ(Result.Packages.size(), 2u);
    ASSERT_TRUE(Result.Explanation);
    ASSERT_EQ(Result.Explanation->Chain.size(), 2u);
    EXPECT_EQ(Result.Explanation->Chain[0].Package, Path("Defaults"));
    EXPECT_EQ(Result.Explanation->Chain[0].Via, "Game.DefaultData");
    EXPECT_EQ(Result.Explanation->Chain[1].Package, Path("Mesh"));
    EXPECT_NE(Result.Explanation->Chain[1].Via.find("RuntimeReference"), std::string::npos);
    Data->RuntimeReference = Alternative; ASSERT_TRUE(SavePackage(DataPackage));
    ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
    EXPECT_TRUE(std::ranges::any_of(Result.Packages, [&](const auto& P) { return P.PackagePath == Path("Optional"); }));
    EXPECT_FALSE(std::ranges::any_of(Result.Packages, [&](const auto& P) { return P.PackagePath == Path("Mesh"); }));
    EXPECT_EQ(Result.Explanation->Selection, "not reached from retained roots");
    EXPECT_TRUE(Result.Explanation->Chain.empty());
    Request.ExplainPackage = Path("Defaults");
    Data->RuntimeReference = Mesh; ASSERT_TRUE(SavePackage(DataPackage));
    ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
    const auto Published = Inventory(Request.OutputRoot);
    EXPECT_TRUE(std::ranges::contains(Result.Explanation->ChangedInputs, "changed source-package /CookPrimary/Defaults"));
    EXPECT_EQ(Result.Explanation->ReuseDecision, "build inputs changed");
    Request.bDryRun = true;
    ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
    EXPECT_EQ(Result.Explanation->ReuseDecision, "cook-hit");
    EXPECT_TRUE(Result.Explanation->ChangedInputs.empty());
    EXPECT_EQ(Inventory(Request.OutputRoot), Published);
    Request.bDryRun = false;
    for (const auto Bad : {"/CookPrimary/Missing.Missing", "/CookPrimary/Defaults.Absent", "/CookPrimary/Optional.Optional", "/CookPrimary/Defaults", "/CookPrimary/Defaults.Defaults:Child", "not-an-object-path"})
    {
        Project.Open(Fixture, "Game:\n  DefaultData: " + std::string(Bad) + "\n");
        EXPECT_FALSE(FCookCoordinator().Run(Request, Result)) << Bad;
        EXPECT_NE(FormatCookRunError(Result).find("Game.DefaultData"), std::string::npos);
        EXPECT_EQ(Inventory(Request.OutputRoot), Published);
    }
    Project.Open(Fixture, Settings + "AssetManager:\n  AssetRules:\n    - {Id: 'DPrimaryDataAsset:Mesh', Rules: {CookRule: NeverCook}}\n");
    EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
    EXPECT_NE(FormatCookRunError(Result).find("NeverCook"), std::string::npos);
    EXPECT_EQ(Inventory(Request.OutputRoot), Published);
}

TEST_F(FCookFunctionalTests, NeverCookFiltersOptionalBundlesAndRejectsRequiredRootsWithoutPublication)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookPrimaryNever");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookPrimary/", (Fixture / "Content").generic_string());
	FScopedCookProject Project;
	const std::string Settings = "AssetManager:\n  AssetRules:\n    - {Id: 'DPrimaryDataAsset:Blocked', Rules: {CookRule: NeverCook}}\n";
	Project.Open(Fixture, Settings); ASSERT_TRUE(HasCurrentProject());
	FPackagePath Root, Blocked;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookPrimary/Root", Root)); ASSERT_TRUE(FPackagePath::TryCreate("/CookPrimary/Blocked", Blocked));
	auto* BlockedPackage = CreatePackage(Blocked);
	auto* Target = NewObject<DPrimaryDataAsset>(BlockedPackage, "Blocked"); ASSERT_TRUE(SavePackage(BlockedPackage));
	auto* RootPackage = CreatePackage(Root);
	auto* Primary = NewObject<DCookPrimaryFixture>(RootPackage, "Root");
	ASSERT_TRUE(Primary->BundleReference.TrySetObject(Target)); ASSERT_TRUE(SavePackage(RootPackage));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Root}, .ExplainPackage = Blocked};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u); EXPECT_EQ(Result.Packages.front().PackagePath, Root);
	ASSERT_TRUE(Result.Explanation);
	EXPECT_EQ(Result.Explanation->Selection, "NeverCook");
	EXPECT_NE(Result.Explanation->PolicyRule.find("DPrimaryDataAsset:Blocked"), std::string::npos);
	ASSERT_EQ(Result.Explanation->Chain.size(), 2u);
	EXPECT_EQ(Result.Explanation->Chain.front().Package, Root);
	EXPECT_EQ(Result.Explanation->Chain.back().Package, Blocked);
	const auto Published = Inventory(Request.OutputRoot);
	Request.ExplicitRoots = {Blocked};
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.Explanation->Selection, "required package conflicts with NeverCook");
	ASSERT_EQ(Result.Explanation->Chain.size(), 1u);
	EXPECT_NE(FormatCookRunError(Result).find("NeverCook"), std::string::npos);
	EXPECT_EQ(Inventory(Request.OutputRoot), Published);
	Project.Open(Fixture, "Game:\n  DefaultData: /CookPrimary/Blocked.Blocked\n" + Settings);
	Request.ExplicitRoots.clear();
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_NE(FormatCookRunError(Result).find("NeverCook"), std::string::npos);
	EXPECT_EQ(Inventory(Request.OutputRoot), Published);
	Project.Open(Fixture, Settings);
	// A retained hard reference must fail rather than emit an unloadable package.
	RootPackage = LoadPackage(Root); ASSERT_NE(RootPackage, nullptr);
	BlockedPackage = LoadPackage(Blocked); ASSERT_NE(BlockedPackage, nullptr);
	auto* Hard = NewObject<DCookReferenceFixture>(RootPackage, "Hard"); Hard->RuntimeReference = BlockedPackage->FindTopLevelAsset("Blocked");
	ASSERT_TRUE(SavePackage(RootPackage)); ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	Request.ExplicitRoots = {Root};
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_NE(FormatCookRunError(Result).find("NeverCook"), std::string::npos);
	EXPECT_EQ(Inventory(Request.OutputRoot), Published);
	// Unsupported policy also fails before replacing a previously valid publication.
	Project.Open(Fixture, "AssetManager:\n  DefaultRules: {ChunkId: 0}\n");
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_NE(FormatCookRunError(Result).find("chunk/install"), std::string::npos);
	EXPECT_EQ(Inventory(Request.OutputRoot), Published);
	Project.Open(Fixture, Settings + "    - {Id: 'DCookPrimaryFixture:Root', Rules: {CookRule: AlwaysCook}}\n");
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_NE(FormatCookRunError(Result).find("DCookPrimaryFixture:Root"), std::string::npos);
	EXPECT_NE(FormatCookRunError(Result).find("DPrimaryDataAsset:Blocked"), std::string::npos);
	EXPECT_EQ(Inventory(Request.OutputRoot), Published);
}

TEST_F(FCookFunctionalTests, RemovedReferenceFieldsDoNotBlockCookOrDropSurvivingDependencies)
{
	for (const bool KeepReference : {false, true})
	{
		const auto Fixture = Testing::CreateTestFixtureDirectory(KeepReference ? "CookRemovedShared" : "CookRemovedOnly");
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/Removed/", (Fixture / "Content").generic_string());
		FPackagePath Root, Target;
		ASSERT_TRUE(FPackagePath::TryCreate("/Removed/Root", Root)); ASSERT_TRUE(FPackagePath::TryCreate("/Removed/Target", Target));
		auto* TargetPackage = CreatePackage(Target);
		auto* Object = NewObject<DObject>(TargetPackage, "Target"); ASSERT_TRUE(SavePackage(TargetPackage));
		auto* Package = CreatePackage(Root);
		auto* Asset = NewObject<DCookReferenceFixture>(Package, "Root"); Asset->RuntimeReference = Object;
		ASSERT_TRUE(SavePackage(Package)); ASSERT_TRUE(UnloadPackage(Root));
		if (FindResidentPackage(Target)) ASSERT_TRUE(UnloadPackage(Target));
		const auto File = Fixture / "Content/Root.dasset";
		const auto Bytes = FFileHelper::LoadFileToArray(File); ASSERT_TRUE(Bytes);
		ObjectPackage::FLinkerTables Linker;
		ASSERT_TRUE(ObjectPackage::ReadPackage(*Bytes, {}, Root, Linker));
		auto& Properties = Linker.Exports[0].Properties;
		auto Field = *std::ranges::find(Properties, "RuntimeReference", &ObjectPackage::FPropertyTag::FieldName);
		Field.FieldName = "RetiredReference";
		if (!KeepReference) std::erase_if(Properties, [](const auto& Value) { return Value.FieldName == "RuntimeReference"; });
		Properties.push_back(Field);
		FByteBuffer Main, Bulk; ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Main, Bulk));
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Main, File));
		if (!KeepReference) ASSERT_TRUE(std::filesystem::remove(Fixture / "Content/Target.dasset"));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		const auto Before = Inventory(Fixture / "Content");
		FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
			.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Root}};
		FCookRunResult Result;
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		EXPECT_EQ(Result.Packages.size(), KeepReference ? 2u : 1u);
		ObjectPackage::FLinkerTables Cooked;
		ASSERT_TRUE(Testing::ReadTestLinker(Request.OutputRoot / "Content/Removed/Root.dasset", Root, Cooked));
		EXPECT_EQ(Testing::FindTestTag(Cooked, "RetiredReference"), nullptr);
		EXPECT_EQ(Inventory(Fixture / "Content"), Before);
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		for (const auto& Entry : Result.Packages) EXPECT_EQ(Entry.Status, ECookPackageStatus::CookHit);
		if (KeepReference)
		{
			// A known field with a different type is incompatible, never "removed".
			auto& Current = *std::ranges::find(Properties, "RuntimeReference", &ObjectPackage::FPropertyTag::FieldName);
			Current.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::Bool); Current.Value = {.Bool = true};
			ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Main, Bulk));
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(Main, File));
			ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
			const auto Published = Inventory(Request.OutputRoot);
			EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
			EXPECT_EQ(Result.InputFailure.Status, ECookInputStatus::InvalidDependency);
			EXPECT_EQ(Inventory(Request.OutputRoot), Published);
		}
	}
}

TEST_F(FCookFunctionalTests, AuthoredEncodingDoesNotStartCookPreparation)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("AuthoredWithoutCookPreparation");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/AuthoredOnly", Path));
	auto* Package = CreatePackage(Path);
	NewObject<DCookReferenceFixture>(Package, "Root");
	FByteBuffer Before, BeforeBulk;
	ASSERT_TRUE(SerializeAssetPackageClosure(Package, Before, BeforeBulk));
	EXPECT_EQ(DCookReferenceFixture::Begins, 0u);
	EXPECT_EQ(DCookReferenceFixture::Clears, 0u);
	FByteBuffer Cooked{std::byte{1}}, CookedBulk{std::byte{2}};
	FCookPackagePreparationReport Report;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(Package, Cooked, CookedBulk,
		{.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game}, &Report));
	EXPECT_EQ(DCookReferenceFixture::Begins, 1u);
	EXPECT_EQ(DCookReferenceFixture::Clears, 1u);
	FByteBuffer After, AfterBulk;
	ASSERT_TRUE(SerializeAssetPackageClosure(Package, After, AfterBulk));
	EXPECT_EQ(After, Before);
	EXPECT_EQ(AfterBulk, BeforeBulk);
	EXPECT_EQ(DCookReferenceFixture::Begins, 1u);
}

TEST_F(FCookFunctionalTests, DetachedLinkerMatchesWriterBytesAfterUnload)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookDetachedLinker");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Source;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Original", Source));
	auto* Package = CreatePackage(Source);
	auto* Texture = NewObject<DTexture2D>(Package, "Texture");
	ASSERT_NE(Texture, nullptr);
	auto Pixels = Image::FImage::TryCreate({.Width = 1024, .Height = 1024,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(1024 * 1024 * 4, std::byte{0xff}));
	ASSERT_TRUE(Pixels);
	FTextureSource ImageSource;
	ASSERT_TRUE(ImageSource.Init2D(Pixels->GetView(), 4));
	Texture->SetSource(std::move(ImageSource));

	FCookContext Cook(GetHostCookPlatform(), ECookTargetProfile::Game);
	FByteBuffer Expected, ExpectedBulk;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(Package, Expected, ExpectedBulk, Cook.MakePackagePreparationOptions()));
	ASSERT_FALSE(ExpectedBulk.empty());
	ASSERT_TRUE(Cook.AddPackage(Package));
	ASSERT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));

	std::vector<FCookSavePlan> Plans;
	ASSERT_TRUE(Cook.TakeSavePlans(Plans));
	ASSERT_EQ(Plans.size(), 1u);
	const auto& Capture = std::get<FCookCapturedPackage>(Plans.front().GetSource());
	EXPECT_EQ(Capture.PackageBytes, Expected);
	EXPECT_EQ(Capture.BulkBytes, ExpectedBulk);
}

TEST_F(FCookFunctionalTests, PreparationReportResetsOnEveryInvocation)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookPreparationReports");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/PreparationReports", Path));
	auto* Package = CreatePackage(Path);
	NewObject<DCookReferenceFixture>(Package, "Root");
	const FCookPackagePreparationOptions Options{
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
	FCookPackagePreparationReport Reused;
	FByteBuffer Bytes, Bulk;
	Reused.Metrics.AdmittedOperations = 99;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(Package, Bytes, Bulk, Options, &Reused));
	EXPECT_EQ(Reused.Metrics.AdmittedOperations, 0u);
	const auto SavedBytes = Bytes;
	const auto SavedBulk = Bulk;
	Reused.Metrics.AdmittedOperations = 99;
	EXPECT_FALSE(Durin::Testing::EncodeCookFixture(Package, Bytes, Bulk, {}, &Reused));
	EXPECT_EQ(Reused.Metrics.AdmittedOperations, 0u);
	EXPECT_EQ(Bytes, SavedBytes);
	EXPECT_EQ(Bulk, SavedBulk);
}

TEST_F(FCookFunctionalTests, ObjectHooksPrepareEveryExportAndWarmReuseSkipsConstruction)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookObjectHooks");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/ObjectHooks", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "First"), nullptr);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Second"), nullptr);
	ASSERT_TRUE(SavePackage(Package)); ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	uint32 SchemaCalls = 0;
	DCookReferenceFixture::SchemaHook = [&](FObjectCookContext& Context) { EXPECT_TRUE(Context.Package.empty()); ++SchemaCalls; };
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(SchemaCalls, 1u); EXPECT_EQ(DCookReferenceFixture::Begins, 2u); EXPECT_EQ(DCookReferenceFixture::Clears, 2u);
	const auto Constructions = DCookReferenceFixture::Constructions;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u); EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(DCookReferenceFixture::Constructions, Constructions);
	EXPECT_EQ(DCookReferenceFixture::Begins, 2u); EXPECT_EQ(DCookReferenceFixture::Clears, 2u);
}

TEST_F(FCookFunctionalTests, ReusedOutputsCarryOnlyMetadataAndCorruptionRecaptures)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookReuseReferences");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Reuse", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Reuse"), nullptr);
	ASSERT_TRUE(SavePackage(Package)); ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	const auto Before = Inventory(Request.OutputRoot);
	const auto IndexFile = Request.OutputRoot / "Content/CookedRegistry.bin";
	const auto IndexTime = std::filesystem::last_write_time(IndexFile);
	class FCheckingStore final : public ICookOutputStore
	{
	public:
		bool bCalled = false;
		std::unique_ptr<ICookOutputStore> Store;
		auto Publish(std::span<const FCookSavePlan> Plans, std::span<const FCookAuxiliaryOutput> Auxiliary,
			const FCookState& State, FCookRunResult& Result, const FCookCancellationCheck& Cancel) -> FCookPublishResult override
		{
			bCalled = true;
			EXPECT_EQ(Plans.size(), 1u);
			for (const auto& Plan : Plans) {
				const auto* Reference = std::get_if<FCookPublishedReference>(&Plan.GetSource());
				EXPECT_NE(Reference, nullptr);
				if (Reference) EXPECT_TRUE(Reference->FrontMatter.empty());
				EXPECT_GT(Plan.GetPackageFileSize(), 0u);
			}
			return Store->Publish(Plans, Auxiliary, State, Result, Cancel);
		}
	} Store;
	Store.Store = CreateLocalLooseCookOutputStore(Request.OutputRoot, Request.TargetPlatform, Request.TargetProfile);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result, &Store)) << FormatCookRunError(Result);
	EXPECT_TRUE(Store.bCalled);
	EXPECT_EQ(std::filesystem::last_write_time(IndexFile), IndexTime);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(Inventory(Request.OutputRoot), Before);
	const std::array Corrupt{std::byte{0}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Corrupt, IndexFile));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(Inventory(Request.OutputRoot), Before);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Corrupt, Request.OutputRoot / "Content/CookTests/Reuse.dasset"));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
	EXPECT_EQ(Inventory(Request.OutputRoot), Before);
	// An interrupted publish can leave valid state bound to a different manifest.
	const auto StateFile = Request.OutputRoot / "Metadata/CookState.bin";
	const auto ManifestBytes = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
	auto StateBytes = FFileHelper::LoadFileToArray(StateFile);
	ASSERT_TRUE(ManifestBytes && StateBytes);
	auto Digest = FXxHash128::HashBuffer(*ManifestBytes);
	FCookState State;
	ASSERT_TRUE(DecodeCookState(*StateBytes, Digest, State));
	Digest.HashLow ^= 1;
	ASSERT_TRUE(EncodeCookState(State, Digest, *StateBytes));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*StateBytes, StateFile));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
	EXPECT_EQ(Inventory(Request.OutputRoot), Before);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Corrupt, Request.OutputRoot / "CookManifest.bin"));
	const auto Damaged = Inventory(Request.OutputRoot);
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	ASSERT_TRUE(Result.OutputRootCause);
	EXPECT_EQ(Result.OutputRootCause->Error, ECookOutputRootError::IncompatibleManifest);
	EXPECT_EQ(Inventory(Request.OutputRoot), Damaged);
}

TEST_F(FCookFunctionalTests, AssetSchemasRequireNoRequestValues)
{
	for (auto* Class : {DMaterial::StaticClass(), DTexture2D::StaticClass(), DTextureCube::StaticClass(), DVolumeTexture::StaticClass(), DStaticMesh::StaticClass()}) {
		FObjectCookContext Context;
		Class->AppendCookSchema(Context);
		EXPECT_TRUE(Context.Result) << Context.Result.Diagnostic;
		EXPECT_TRUE(Context.RequestedValues.empty());
	}
}

TEST_F(FCookFunctionalTests, BeginsEveryObjectBeforeWaitingAndClearsAfterCapture)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookLifecycleOrder");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/LifecycleOrder", Path));
	auto* Package = CreatePackage(Path);
	NewObject<DCookReferenceFixture>(Package, "First");
	NewObject<DCookReferenceFixture>(Package, "Second");
	uint32 Joined = 0, Saves = 0;
	DCookReferenceFixture::PrepareHook = [&](DObject&, std::string_view, FCookedPlatformData& Context) -> FObjectCookResult {
		Context.PollWork = [&] { EXPECT_EQ(DCookReferenceFixture::Begins, 2u); ++Joined; return true; };
		return {};
	};
	DCookReferenceFixture::SaveHook = [&](FObjectPreSaveContext& Context) {
		EXPECT_TRUE(Context.IsCooking());
		EXPECT_NE(Context.GetTargetPlatform(), nullptr);
		EXPECT_EQ(DCookReferenceFixture::Begins, 0u);
		EXPECT_EQ(Joined, 0u);
		++Saves;
	};
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(Package));
	EXPECT_EQ(Saves, 2u);
	EXPECT_EQ(Joined, 2u);
	EXPECT_EQ(DCookReferenceFixture::Clears, 2u);
}

TEST_F(FCookFunctionalTests, CancellationAfterPreSaveDrainsStartedWorkWithoutPublishing)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookLifecycleCancellation");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/LifecycleCancellation", Path));
	auto* Package = CreatePackage(Path);
	NewObject<DCookReferenceFixture>(Package, "First");
	NewObject<DCookReferenceFixture>(Package, "Second");
	uint32 Joined = 0, Saves = 0;
	bool Cancel = false;
	DCookReferenceFixture::PrepareHook = [&](DObject&, std::string_view, FCookedPlatformData& Context) -> FObjectCookResult {
		Context.PollWork = [&, Invocation = &Context] {
			++Joined;
			Cancel = true;
			(void)Invocation->CheckCancellation();
			return true;
		};
		return {};
	};
	DCookReferenceFixture::SaveHook = [&](FObjectPreSaveContext&) { ++Saves; };
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	Cook.SetCancellationCheck([&] { return Cancel; });
	const auto FailedSave = Cook.AddPackage(Package);
	EXPECT_FALSE(FailedSave);
	// Cancellation drains started work without starting the second queued operation.
	EXPECT_EQ(Joined, 1u);
	EXPECT_EQ(DCookReferenceFixture::Clears, 2u);
	EXPECT_EQ(Saves, 2u);
	EXPECT_EQ(FailedSave.Error.Code, ECookPlanError::Canceled);
	EXPECT_EQ(Cook.GetPendingPackageCount(), 0u);
}

TEST(FCookDetachedWorkTests, FirstPollPublishesInlineResultWithoutScheduler)
{
	ASSERT_FALSE(IsTaskSchedulerRunning());
	FCookedPlatformData Data({.TargetPlatform = GetHostCookPlatform()});
	ASSERT_TRUE(Data.ReserveWorkingSet(1024));
	const auto Caller = std::this_thread::get_id();
	bool bRanInline = false;
	Data.StartDetachedWork([&](const FAssetBuildTaskContext&) -> std::expected<FCookPreparationProducts, std::string> {
		bRanInline = std::this_thread::get_id() == Caller;
		const std::array Bytes{std::byte{42}};
		auto Bulk = FBulkData::TryCreateDetached(Bytes);
		if (!Bulk) return std::unexpected("Could not create fixture bulk data.");
		return FCookPreparationProducts{.Primary = std::move(*Bulk)};
	});
	EXPECT_TRUE(bRanInline);
	ASSERT_TRUE(Data.Poll());
	ASSERT_TRUE(Data.GetResult());
	EXPECT_EQ(Data.Primary.GetMetadata().LogicalSize, 1u);
}

TEST_F(FCookFunctionalTests, DetachedPreparationOverlapsAndAdmissionCanDrainOneSlot)
{
	Durin::FByteBuffer FixtureBulk;
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookAsyncAdmission");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/AsyncAdmission", Path));
	auto* Package = CreatePackage(Path);
	NewObject<DCookReferenceFixture>(Package, "First");
	NewObject<DCookReferenceFixture>(Package, "Second");
	std::mutex Mutex; std::condition_variable Changed;
	uint32 Entered = 0;
	bool RequireOverlap = true;
	DCookReferenceFixture::PrepareHook = [&](DObject&, std::string_view, FCookedPlatformData& Context) -> FObjectCookResult {
		if (Context.ReserveWorkingSet(1024)) Context.StartDetachedWork([&](const FAssetBuildTaskContext&) -> std::expected<FCookPreparationProducts, std::string> {
			std::unique_lock Lock(Mutex); ++Entered; Changed.notify_all();
			if (RequireOverlap && !Changed.wait_for(Lock, std::chrono::seconds(5), [&] { return Entered == 2; }))
				return std::unexpected("Independent Cook tasks failed to overlap.");
			return FCookPreparationProducts{};
		});
		return {};
	};
	FCookPackagePreparationOptions Options{.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
	Options.MaximumConcurrentPreparation = 2; Options.MaximumPreparationWorkingSetBytes = 2048;
	FCookPackagePreparationReport Report;
	auto& Metrics = Report.Metrics;
	FByteBuffer Bytes;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(Package, Bytes, FixtureBulk, Options, &Report));
	EXPECT_EQ(Entered, 2u); EXPECT_EQ(DCookReferenceFixture::Clears, 2u);
	EXPECT_EQ(Metrics.AdmittedOperations, 2u); EXPECT_EQ(Metrics.PeakAdmittedOperations, 2u);
	EXPECT_EQ(Metrics.PeakReservedBytes, 2048u);
	RequireOverlap = false; Entered = 0;
	Options.MaximumConcurrentPreparation = 1; Options.MaximumPreparationWorkingSetBytes = 1024;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(Package, Bytes, FixtureBulk, Options, &Report));
	EXPECT_EQ(Entered, 2u); EXPECT_EQ(DCookReferenceFixture::Clears, 4u);
	EXPECT_EQ(Metrics.PeakAdmittedOperations, 1u); EXPECT_EQ(Metrics.PeakReservedBytes, 1024u);
	RecordProperty("single_slot_peak_reserved_bytes", Metrics.PeakReservedBytes);
	Options.MaximumPreparationWorkingSetBytes = 512;
	Entered = 0;
	EXPECT_FALSE(Durin::Testing::EncodeCookFixture(Package, Bytes, FixtureBulk, Options, &Report));
	EXPECT_EQ(Entered, 0u);
}

TEST_F(FCookFunctionalTests, PreparationCannotAddAnUnpreparedPersistentObject)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookLifecycleGraphGrowth");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/LifecycleGraphGrowth", Path));
	auto* Package = CreatePackage(Path);
	NewObject<DCookReferenceFixture>(Package, "Root");
	DCookReferenceFixture::PrepareHook = [](DObject& Object, std::string_view, FCookedPlatformData&) -> FObjectCookResult {
		NewObject<DObject>(&Object, "UnpreparedChild");
		return {};
	};
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	const auto FailedSave = Cook.AddPackage(Package);
	EXPECT_FALSE(FailedSave);
	EXPECT_EQ(DCookReferenceFixture::Clears, 1u);
	EXPECT_EQ(Cook.GetPendingPackageCount(), 0u);
}

TEST_F(FCookFunctionalTests, PreparationCannotMakeAnExportTransient)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookLifecycleTransient");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/LifecycleTransient", Path));
	auto* Package = CreatePackage(Path);
	NewObject<DCookReferenceFixture>(Package, "Root");
	DCookReferenceFixture::PrepareHook = [](DObject& Object, std::string_view, FCookedPlatformData&) -> FObjectCookResult {
		Object.SetTransient(true);
		return {};
	};
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	const auto FailedSave = Cook.AddPackage(Package);
	EXPECT_FALSE(FailedSave);
	EXPECT_EQ(DCookReferenceFixture::Clears, 1u);
	EXPECT_EQ(Cook.GetPendingPackageCount(), 0u);
}

TEST_F(FCookFunctionalTests, MultipleMeshesProduceIdenticalBytesAcrossAdmissionBudgets)
{
	Durin::FByteBuffer FixtureBulk;
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookMeshBudgets");
	struct FRestoreCacheRoot
	{
		std::string Previous = FPaths::DerivedDataCacheDir();
		~FRestoreCacheRoot() { FPaths::SetDerivedDataCacheDir(Previous); }
	} RestoreCacheRoot;
	const auto CacheRoot = Fixture / "DerivedDataCache";
	FPaths::SetDerivedDataCacheDir(CacheRoot.generic_string());
	const auto Counters = [](std::string_view Name) {
		for (const auto& Bucket : DerivedData::GetCacheDiagnostics().Buckets)
			if (Bucket.Bucket == Name) return Bucket.Counters;
		return DerivedData::FCacheDiagnosticCounters{};
	};
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/MeshBudgets", Path));
	auto* Package = CreatePackage(Path);
	struct FBodyState
	{
		DBodySetup* Body;
		uint64 Revision, BuildRevision, RequestGeneration;
		EPhysicsMeshBuildStatus Status;
		std::optional<std::string> Error;
	};
	std::vector<FBodyState> BodyStates;
	for (uint32 Index = 0; Index < 3; ++Index) {
		auto* Mesh = NewObject<DStaticMesh>(Package, FName(std::format("Mesh{}", Index)));
		FMeshDescription Geometry; Geometry.PolygonGroups.push_back({"Material", 0, "Material"});
		auto& Section = Geometry.Sections.emplace_back(); Section.Name = "Tetrahedron";
		Section.Positions = {{0,0,0}, {1,0,0}, {0,1,0}, {0,0,1}};
		Section.Indices = {0,2,1, 0,1,3, 1,2,3, 2,0,3};
		FStaticMeshSource Source; ASSERT_TRUE(Source.Initialize(std::move(Geometry)));
		*DStaticMesh::StaticClass()->FindPropertyByName("Source")->ContainerPtrToValuePtr<FStaticMeshSource>(Mesh) = std::move(Source);
		*DStaticMesh::StaticClass()->FindPropertyByName("MaterialSlots")->ContainerPtrToValuePtr<std::vector<FMeshMaterialSlotDefinition>>(Mesh) = {{.Name = "Material"}};
		if (Index) {
			auto* Body = NewObject<DBodySetup>(Mesh, "BodySetup");
			ASSERT_TRUE(Mesh->SetBodySetup(Body));
			// Initialize stored settings without scheduling an editor collision build.
			*DBodySetup::StaticClass()->FindPropertyByName("CollisionSourceMode")->ContainerPtrToValuePtr<EBodySetupCollisionSourceMode>(Body) =
				Index == 1 ? EBodySetupCollisionSourceMode::ConvexHullFromLOD0 : EBodySetupCollisionSourceMode::TriangleMeshFromLOD0;
			ASSERT_FALSE(Body->GetResidentSimpleGeometry());
			ASSERT_FALSE(Body->GetResidentComplexGeometry());
			BodyStates.push_back({Body, Body->GetRevision(), Body->GetCollisionBuildRevision(),
				Body->GetPhysicsMeshRequestGeneration(), Body->GetPhysicsMeshBuildStatus(), Body->GetPhysicsMeshBuildError()});
		}
	}
	FCookPackagePreparationOptions Options{.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
	Package->ClearDirty();
	FByteBuffer AuthoredBefore;
	ASSERT_TRUE(SerializeAssetPackageBytes(Package, AuthoredBefore));
	const auto CheckAssetState = [&] {
		FByteBuffer AuthoredAfter;
		ASSERT_TRUE(SerializeAssetPackageBytes(Package, AuthoredAfter));
		EXPECT_EQ(AuthoredBefore, AuthoredAfter);
		EXPECT_FALSE(Package->IsDirty());
		for (const auto& State : BodyStates) {
			EXPECT_EQ(State.Body->GetRevision(), State.Revision);
			EXPECT_EQ(State.Body->GetCollisionBuildRevision(), State.BuildRevision);
			EXPECT_EQ(State.Body->GetPhysicsMeshRequestGeneration(), State.RequestGeneration);
			EXPECT_EQ(State.Body->GetPhysicsMeshBuildStatus(), State.Status);
			EXPECT_EQ(State.Body->GetPhysicsMeshBuildError(), State.Error);
			EXPECT_FALSE(State.Body->GetResidentSimpleGeometry());
			EXPECT_FALSE(State.Body->GetResidentComplexGeometry());
		}
		for (auto* Object : Package->GetTopLevelAssets()) {
			auto* Mesh = Cast<DStaticMesh>(Object); ASSERT_NE(Mesh, nullptr);
			EXPECT_FALSE(Mesh->GetCookedRenderData().HasData());
			EXPECT_FALSE(Mesh->GetCookedCollisionData().HasData());
			EXPECT_EQ(Mesh->GetRenderData(), nullptr);
		}
	};
	const auto Before = Counters("StaticMesh");
	const auto CollisionBefore = Counters("StaticMeshCollision");
	FByteBuffer Concurrent, Sequential;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(Package, Concurrent, FixtureBulk, Options));
	CheckAssetState();
	const auto Cold = Counters("StaticMesh");
	EXPECT_GT(Cold.Misses, Before.Misses);
	EXPECT_GT(Cold.Puts, Before.Puts);
	EXPECT_GT(Cold.WrittenBytes, Before.WrittenBytes);
	const auto CollisionCold = Counters("StaticMeshCollision");
	// The convex and triangle modes each build and persist an independent record.
	EXPECT_EQ(CollisionCold.Misses - CollisionBefore.Misses, 2u);
	EXPECT_EQ(CollisionCold.BuildFallbacks - CollisionBefore.BuildFallbacks, 2u);
	EXPECT_EQ(CollisionCold.Puts - CollisionBefore.Puts, 2u);
	EXPECT_GT(CollisionCold.WrittenBytes, CollisionBefore.WrittenBytes);
	EXPECT_EQ(CollisionCold.StoreFailures, CollisionBefore.StoreFailures);
	const auto ColdCache = Inventory(CacheRoot);
	Options.MaximumConcurrentPreparation = 1;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(Package, Sequential, FixtureBulk, Options));
	CheckAssetState();
	const auto Warm = Counters("StaticMesh");
	EXPECT_GT(Warm.Gets, Cold.Gets);
	EXPECT_EQ(Warm.Gets - Cold.Gets, Warm.Hits - Cold.Hits);
	EXPECT_EQ(Warm.Misses, Cold.Misses);
	EXPECT_EQ(Warm.BuildFallbacks, Cold.BuildFallbacks);
	EXPECT_EQ(Warm.Puts, Cold.Puts);
	const auto CollisionWarm = Counters("StaticMeshCollision");
	EXPECT_EQ(CollisionWarm.Gets - CollisionCold.Gets, 2u);
	EXPECT_EQ(CollisionWarm.Hits - CollisionCold.Hits, 2u);
	EXPECT_EQ(CollisionWarm.Misses, CollisionCold.Misses);
	EXPECT_EQ(CollisionWarm.BuildFallbacks, CollisionCold.BuildFallbacks);
	EXPECT_EQ(CollisionWarm.Puts, CollisionCold.Puts);
	EXPECT_EQ(CollisionWarm.WrittenBytes, CollisionCold.WrittenBytes);
	EXPECT_EQ(Inventory(CacheRoot), ColdCache);
	EXPECT_EQ(Concurrent, Sequential);
}

TEST_F(FCookFunctionalTests, PreSaveAddsReferencedChildBeforePlatformPreparation)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookPreSaveGrowth");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/PreSaveGrowth", Path));
	auto* Package = CreatePackage(Path);
	auto* Root = NewObject<DCookReferenceFixture>(Package, "Root");
	uint32 Calls = 0;
	DCookReferenceFixture::SaveHook = [&](FObjectPreSaveContext& Context) {
		ASSERT_TRUE(Context.IsCooking());
		ASSERT_EQ(++Calls, 1u);
		Root->RuntimeReference = NewObject<DCookReferenceFixture>(Root, "Generated");
		Package->MarkDirty();
	};
	FByteBuffer Bytes, Bulk;
	const auto Saved = Testing::EncodeCookFixture(Package, Bytes, Bulk,
		{.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game});
	ASSERT_TRUE(Saved) << Saved.Diagnostic;
	EXPECT_EQ(Calls, 1u);
	EXPECT_EQ(DCookReferenceFixture::Begins, 2u);
	EXPECT_EQ(DCookReferenceFixture::Clears, 2u);
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, Bulk, Path, Linker));
	ASSERT_EQ(Linker.Exports.size(), 2u);
	const auto* Field = Testing::FindTestTag(Linker.Exports.front().Properties, "RuntimeReference");
	ASSERT_NE(Field, nullptr);
	std::string Target;
	ASSERT_TRUE(Linker.TryResolvePath(Field->Value.Reference, Target));
	EXPECT_TRUE(Target.ends_with("Generated"));
}

TEST_F(FCookFunctionalTests, MacOSMeshCollisionTargetBaseline)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("MacOSCollisionTarget");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Mesh", Path));
	auto* Mesh = NewObject<DStaticMesh>(CreatePackage(Path), "Mesh");
	FMeshDescription Geometry;
	Geometry.PolygonGroups.push_back({"Material", 0, "Material"});
	auto& Triangle = Geometry.Sections.emplace_back();
	Triangle.Name = "Triangle";
	Triangle.Positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
	Triangle.Indices = {0, 1, 2};
	FStaticMeshSource Source;
	ASSERT_TRUE(Source.Initialize(std::move(Geometry)));
	*DStaticMesh::StaticClass()->FindPropertyByName("Source")
		->ContainerPtrToValuePtr<FStaticMeshSource>(Mesh) = std::move(Source);
	*DStaticMesh::StaticClass()->FindPropertyByName("MaterialSlots")
		->ContainerPtrToValuePtr<std::vector<FMeshMaterialSlotDefinition>>(Mesh) = {{.Name = "Material"}};
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::None);
	FCookContext WithoutCollision(ECookTargetPlatform::MacOS, ECookTargetProfile::Game);
	const auto Saved = WithoutCollision.AddPackage(Mesh->GetPackage());
	ASSERT_TRUE(Saved) << FormatCookPlanError(Saved.Error);
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	FCookContext WithCollision(ECookTargetPlatform::MacOS, ECookTargetProfile::Game);
	const auto Rejected = WithCollision.AddPackage(Mesh->GetPackage());
	ASSERT_FALSE(Rejected);
}

TEST_F(FCookFunctionalTests, DeclarationFailuresRetainIdentityAndPathCause)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookDeclarationCause");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Declarations", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Declarations"), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	std::vector<FCookDependencyDeclaration> Declarations;
	uint32 Contributions = 0;
	DCookReferenceFixture::PrepareHook = [&](DObject&, std::string_view, FCookedPlatformData&) -> FObjectCookResult { ++Contributions; return {}; };
	DCookReferenceFixture::InstanceHook = [&](FObjectCookContext& Context) { Context.Dependencies = Declarations; };
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	Declarations = {{ECookBuildDependencyKind::ConfigurationValue, "quality"},
		{ECookBuildDependencyKind::ConfigurationValue, "quality"}};
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	ASSERT_TRUE(Result.InputFailure.GetDiagnostic());
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Error, ECookInputError::DuplicateDeclaration);
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Package, Path);
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Kind, ECookBuildDependencyKind::ConfigurationValue);
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Name, "quality");
	const auto Retained = Result.InputFailure.GetDiagnostic();
	Declarations = {{ECookBuildDependencyKind::DirectPackage, "invalid-package"}};
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	ASSERT_TRUE(Result.InputFailure.GetDiagnostic());
	EXPECT_EQ(Result.InputFailure.Status, ECookInputStatus::InvalidDependency);
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Error, ECookInputError::PackageDeclaration);
	ASSERT_TRUE(Result.InputFailure.GetDiagnostic()->PathCause);
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->PathCause->Code, EObjectPathError::NotAbsolute);
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Name, "invalid-package");
	EXPECT_EQ(Retained->Name, "quality");
	EXPECT_EQ(Contributions, 0u);
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "CookManifest.bin"));
}

TEST_F(FCookFunctionalTests, RequestValuesStayFrozenAcrossCallbacks)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookFrozenPolicy");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Frozen", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Frozen"), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	bool SchemaObserved = false;
	DCookReferenceFixture::PrepareHook = [](DObject&, std::string_view, FCookedPlatformData& Context) -> FObjectCookResult {
		EXPECT_EQ(Context.GetTargetPlatform(), ECookTargetPlatform::Win64); return {};
	};
	DCookReferenceFixture::SchemaHook = [&](FObjectCookContext& Context) {
		EXPECT_EQ(Context.Target.Platform, "Win64");
		SchemaObserved = true;
	};
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	Request.IsCancelled = [&] {
		Request.TargetPlatform = ECookTargetPlatform::MacOS;
		return false;
	};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.TargetPlatform, ECookTargetPlatform::Win64);
	EXPECT_TRUE(SchemaObserved);
}

TEST_F(FCookFunctionalTests, ReferenceDiscoveryAcceptsPackedMaterialConstants)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("PackedMaterialConstants");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", Fixture.generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Material", Path));
	auto* Package = CreatePackage(Path);
	auto* Material = NewObject<DMaterial>(Package, "Material");
	ASSERT_NE(Material->GetEditorOnlyData(), nullptr);
	// Complete capture includes BaseColor.Constant even at its default value.
	ASSERT_TRUE(SavePackage(Package, {.Mode = EPackageSaveMode::Complete}));
	const auto Inventory = ReadAssetPackageInventory((Fixture / "Material.dasset").generic_string(), Path, true);
	ASSERT_TRUE(Inventory) << Inventory.error().ToString();
	EXPECT_FALSE(Inventory->ReferenceError) << Inventory->ReferenceError->ToString();
}

TEST_F(FCookFunctionalTests, PreparationOmitsTransientAssetSubtrees)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("TransientPreparation");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/TransientPreparation", Path));
	auto* Package = CreatePackage(Path);
	auto* Root = NewObject<DCookReferenceFixture>(Package, "Root");
	ASSERT_NE(NewObject<DStaticMesh>(Root, "InvalidTransientMesh", EObjectFlags::Transient), nullptr);
	auto* Temporary = NewObject<DCookReferenceFixture>(Root, "Temporary", EObjectFlags::Transient);
	ASSERT_NE(NewObject<DStaticMesh>(Temporary, "InvalidMesh"), nullptr);
	ASSERT_NE(NewObject<DMaterial>(Temporary, "Material"), nullptr);
	ASSERT_NE(NewObject<DTexture2D>(Temporary, "Invalid2D"), nullptr);
	ASSERT_NE(NewObject<DTextureCube>(Temporary, "InvalidCube"), nullptr);
	ASSERT_NE(NewObject<DVolumeTexture>(Temporary, "InvalidVolume"), nullptr);
	FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	const auto Saved = Context.AddPackage(Package);
	ASSERT_TRUE(Saved) << FormatCookPlanError(Saved.Error);
	auto* Omitted = NewObject<DStaticMesh>(Root, "ExplicitlyOmittedMesh");
	ASSERT_NE(NewObject<DTexture2D>(Omitted, "InvalidNestedTexture"), nullptr);
	auto Overrides = std::make_shared<FObjectSaveOverrides>();
	ASSERT_TRUE(Overrides->AddObjectOmission(*Omitted));
	ASSERT_TRUE(Overrides->AddObjectOmission(*NewObject<DTexture2D>(Root, "Omitted2D")));
	ASSERT_TRUE(Overrides->AddObjectOmission(*NewObject<DTextureCube>(Root, "OmittedCube")));
	ASSERT_TRUE(Overrides->AddObjectOmission(*NewObject<DVolumeTexture>(Root, "OmittedVolume")));
	FByteBuffer Bytes, Bulk;
	const auto WithOverride = Durin::Testing::EncodeCookFixture(Package, Bytes, Bulk,
		{.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game},
		nullptr, {.SaveOverrides = Overrides});
	ASSERT_TRUE(WithOverride) << WithOverride.Diagnostic;
}

namespace
{
template<class T>
auto ExpectDirectTexturePreparation(bool Nested) -> void
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("SecondaryTexturePreparation");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(std::format("/CookTests/Secondary{}{}", int(std::is_same_v<T, DTextureCube>) + 2 * int(std::is_same_v<T, DVolumeTexture>), Nested), Path));
	auto* Package = CreatePackage(Path);
	auto* Root = NewObject<DCookReferenceFixture>(Package, "AFirst");
	ASSERT_NE(Root, nullptr);
	auto* Texture = NewObject<T>(Nested ? Root : static_cast<DObject*>(Package), "Texture");
	ASSERT_NE(Texture, nullptr);
	Root->RuntimeReference = Texture;
	if constexpr (std::is_same_v<T, DVolumeTexture>)
	{
		FVolumeTextureSourceData Voxels;
		Voxels.Width = Voxels.Height = Voxels.Depth = 4;
		ASSERT_TRUE(Voxels.Voxels.UpdatePayload(FByteBuffer(64, std::byte{0x7f})));
		auto Source = PrepareVolumeTextureSource(Voxels);
		ASSERT_TRUE(Source);
		Texture->SetSource(std::move(*Source));
	}
	else
	{
		auto Pixels = Image::FImage::TryCreate({.Width = 4, .Height = 4,
			.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(64, std::byte{0xff}));
		ASSERT_TRUE(Pixels);
		if constexpr (std::is_same_v<T, DTexture2D>)
		{
			FTextureSource Source;
			ASSERT_TRUE(Source.Init2D(Pixels->GetView(), 4));
			Texture->SetSource(std::move(Source));
		}
		else
		{
			FTextureCubeFaceImages Faces;
			for (auto& Face : Faces.Faces) Face = *Pixels;
			Faces.SourceChannelCount = 4;
			FTextureSource Source;
			ASSERT_TRUE(Source.InitCube(Faces));
			Texture->SetSource(std::move(Source));
			Texture->SetBuildSettings(ETextureCubeSourceLayout::SixFaces, 4, 0, 4, 4, true);
		}
	}
	ASSERT_FALSE(Texture->HasPlatformData());
	std::promise<void> Started, Release;
	auto StartedFuture = Started.get_future();
	auto ReleaseFuture = Release.get_future().share();
	bool Released = false;
	bool Completed = false;
	struct FDrainCompilation
	{
		std::promise<void>& Release;
		bool& Released;
		~FDrainCompilation()
		{
			if (!Released) { Released = true; Release.set_value(); }
			FAssetCompilingManager::Get().FinishAllCompilation();
			AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
		}
	} Drain{Release, Released};
	if constexpr (std::is_same_v<T, DTexture2D>)
	{
	AssetPrivate::SetTexture2DCompilationPhaseHookForTests(
		[&](ETexture2DCompilationPhase Phase) {
			if (Phase != ETexture2DCompilationPhase::Building) return;
			Started.set_value();
			ReleaseFuture.wait();
		});
	auto Build = MakeTexture2DBuildRequest(Texture->GetSource());
	ASSERT_TRUE(Build);
	ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = std::move(*Build), .ResultApplication = {.bMarkPackageDirty = false}},
		[&](FTextureOperationResult Result) { Completed = Result.Succeeded(); }));
	ASSERT_EQ(StartedFuture.wait_for(std::chrono::seconds(10)), std::future_status::ready);
	ASSERT_FALSE(Completed);
	}
	// A runtime reference keeps the nested object in the stripped cooked graph.
	FCookContext Context(GetHostCookPlatform(), ECookTargetProfile::Game, false);
	Context.SetCancellationCheck([&] {
		if (!Released) { Released = true; Release.set_value(); }
		return false;
	});
	const auto Saved = Context.AddPackage(Package);
	ASSERT_TRUE(Saved) << FormatCookPlanError(Saved.Error);
	if constexpr (std::is_same_v<T, DTexture2D>)
	{
		FAssetCompilingManager::Get().FinishAllCompilation();
		EXPECT_TRUE(Completed);
	}
	else EXPECT_FALSE(Texture->HasPlatformData());
	FCookContext Warm(GetHostCookPlatform(), ECookTargetProfile::Game, false);
	ASSERT_TRUE(Warm.AddPackage(Package));
	std::vector<FCookSavePlan> ColdPlans, WarmPlans;
	ASSERT_TRUE(Context.TakeSavePlans(ColdPlans));
	ASSERT_TRUE(Warm.TakeSavePlans(WarmPlans));
	ASSERT_EQ(ColdPlans.size(), 1u);
	EXPECT_EQ(ColdPlans, WarmPlans);
}

}

TEST_F(FCookFunctionalTests, DirectSavePreparesSecondaryAndNestedTexture2D)
{
	ASSERT_NO_FATAL_FAILURE(ExpectDirectTexturePreparation<DTexture2D>(false));
	ASSERT_NO_FATAL_FAILURE(ExpectDirectTexturePreparation<DTexture2D>(true));
}

TEST_F(FCookFunctionalTests, DirectSavePreparesSecondaryAndNestedTextureCube)
{
	ASSERT_NO_FATAL_FAILURE(ExpectDirectTexturePreparation<DTextureCube>(false));
	ASSERT_NO_FATAL_FAILURE(ExpectDirectTexturePreparation<DTextureCube>(true));
}

TEST_F(FCookFunctionalTests, DirectSavePreparesSecondaryAndNestedVolumeTexture)
{
	ASSERT_NO_FATAL_FAILURE(ExpectDirectTexturePreparation<DVolumeTexture>(false));
	ASSERT_NO_FATAL_FAILURE(ExpectDirectTexturePreparation<DVolumeTexture>(true));
}

TEST_F(FCookFunctionalTests, MixedAuthoringOnlyExportsAreFilteredForEitherRetentionPolicy)
{
	Durin::FByteBuffer FixtureBulk;
	const auto Fixture = Testing::CreateTestFixtureDirectory("MixedSourceOnly");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	for (const bool Retain : {false, true}) for (const bool SourceFirst : {false, true})
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/CookTests/Mixed{}{}", Retain, SourceFirst), Path));
		auto* Package = CreatePackage(Path);
		if (SourceFirst) ASSERT_NE(NewObject<DMaterialFunction>(Package, "AFirst"), nullptr);
		ASSERT_NE(NewObject<DCookReferenceFixture>(Package, SourceFirst ? "ZLast" : "AFirst"), nullptr);
		if (!SourceFirst) ASSERT_NE(NewObject<DMaterialFunction>(Package, "ZLast"), nullptr);
		FByteBuffer Bytes;
		const auto Saved = Durin::Testing::EncodeCookFixture(Package, Bytes, FixtureBulk,
			{.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game},
			nullptr, {.bRetainEditorOnlyData = Retain});
		ASSERT_TRUE(Saved) << Saved.Diagnostic;
		const auto File = Fixture / (Retain ? "retained.dasset" : "stripped.dasset");
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, File));
		const auto Inventory = ReadAssetPackageInventory(File.generic_string(), Path);
		ASSERT_TRUE(Inventory) << Inventory.error().ToString();
		ASSERT_EQ(Inventory->Exports.size(), 1u);
		EXPECT_EQ(Inventory->Exports.front().ClassName, DCookReferenceFixture::StaticClass()->GetQualifiedName().ToString());
	}
}

TEST_F(FCookFunctionalTests, TargetPolicyStripsDescendantsAndReferencesWithoutChangingLiveObjects)
{
	Durin::FByteBuffer FixtureBulk;
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookTargetPolicy");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/TargetPolicy", Path));
	auto* Package = CreatePackage(Path);
	auto* Root = NewObject<DCookReferenceFixture>(Package, "Root");
	auto* Parent = NewObject<DCookReferenceFixture>(Package, "PlatformParent");
	Parent->bWin64Only = true;
	auto* Child = NewObject<DCookReferenceFixture>(Parent, "Child");
	Root->RuntimeReference = Child;
	for (const bool Retain : {false, true})
		for (const auto Target : {ECookTargetPlatform::Win64, ECookTargetPlatform::MacOS})
		{
			const bool Included = Target == ECookTargetPlatform::Win64;
			const auto Before = DCookReferenceFixture::Begins;
			FByteBuffer Bytes;
			const auto Saved = Durin::Testing::EncodeCookFixture(Package, Bytes, FixtureBulk,
				{.TargetPlatform = Target, .TargetProfile = ECookTargetProfile::Game},
				nullptr, {.bRetainEditorOnlyData = Retain});
			ASSERT_TRUE(Saved) << Saved.Diagnostic;
			EXPECT_EQ(DCookReferenceFixture::Begins - Before, Included ? 3u : 1u);
			const auto File = Fixture / std::format("{}-{}.dasset", GetTargetPlatformName(Target), Retain);
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, File));
			ObjectPackage::FLinkerTables Cooked;
			ASSERT_TRUE(Testing::ReadTestLinker(File, Path, Cooked));
			EXPECT_EQ(Cooked.Exports.size(), Included ? 3u : 1u);
			const auto Record = std::ranges::find_if(Cooked.Exports, [](const auto& Export) {
				return Export.Outer.IsNull() && Export.ObjectName == "Root";
			});
			ASSERT_NE(Record, Cooked.Exports.end());
			const auto* Field = Testing::FindTestTag(Record->Properties, "RuntimeReference");
			ASSERT_NE(Field, nullptr);
			EXPECT_EQ(Field->Value.Reference.IsNull(), !Included);
			EXPECT_EQ(Root->RuntimeReference.Get(), Child);
		}
}

TEST_F(FCookFunctionalTests, PolicyStrippedReferencesSerializeNullBeforeReuse)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("SourceOnlyReferences");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	for (const bool Retain : {false, true}) for (const bool External : {false, true})
	{
		FPackagePath Path, SourcePath;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/CookTests/References{}{}", Retain, External), Path));
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/CookTests/Source{}{}", Retain, External), SourcePath));
		auto* Package = CreatePackage(Path);
		auto* Root = NewObject<DCookReferenceFixture>(Package, "Root");
		auto* SourcePackage = External ? CreatePackage(SourcePath) : Package;
		auto* Source = NewObject<DMaterialFunction>(SourcePackage, "Source");
		Root->EditorReference = Source;
		if (External) ASSERT_TRUE(SavePackage(SourcePackage));
		ASSERT_TRUE(SavePackage(Package));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		FCookRequest Request{.OutputRoot = Fixture / std::format("Output{}{}", Retain, External), .TargetPlatform = ECookTargetPlatform::Win64,
			.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}, .bRetainEditorOnlyData = Retain};
		FCookRunResult Result;
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		ASSERT_EQ(Result.Packages.size(), 1u);
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
		const auto Before = Inventory(Request.OutputRoot);
		Root->RuntimeReference = Source;
		ASSERT_TRUE(SavePackage(Package));
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		EXPECT_EQ(Root->RuntimeReference.Get(), Source);
		ObjectPackage::FLinkerTables Cooked;
		const auto File = Request.OutputRoot / "Content" / (Path.ToString().substr(1) + ".dasset");
		ASSERT_TRUE(Testing::ReadTestLinker(File, Path, Cooked));
		const auto Record = std::ranges::find_if(Cooked.Exports, [](const auto& Export) {
			return Export.Outer.IsNull() && Export.ObjectName == "Root";
		});
		ASSERT_NE(Record, Cooked.Exports.end());
		const auto* Field = Testing::FindTestTag(Record->Properties, "RuntimeReference");
		ASSERT_NE(Field, nullptr);
		EXPECT_TRUE(Field->Value.Reference.IsNull());
		FCookContext Direct(ECookTargetPlatform::Win64, ECookTargetProfile::Game, Retain);
		EXPECT_TRUE(Direct.AddPackage(Package));
	}
}

TEST_F(FCookFunctionalTests, SourceOnlyExplicitRootIsOmittedSuccessfully)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("SourceOnlyRoot");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/SourceOnly", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DMaterialFunction>(Package, "Source"), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u); EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Omitted);
	EXPECT_TRUE(std::filesystem::exists(Request.OutputRoot / "CookManifest.bin"));
	FCookManifest Manifest; auto Bytes = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
	ASSERT_TRUE(Bytes); ASSERT_TRUE(DecodeCookManifest(*Bytes, Manifest));
	ASSERT_EQ(Manifest.Entries.size(), 1u);
	EXPECT_EQ(Manifest.Entries.front().Kind, ECookManifestEntryKind::RegistryIndex);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)); EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Omitted);
	FCookContext Direct(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	const auto Saved = Direct.AddPackage(Package);
	EXPECT_TRUE(Saved);
	EXPECT_EQ(Direct.GetPendingPackageCount(), 0u);
	FPackagePath RuntimePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Runtime", RuntimePath));
	auto* RuntimePackage = CreatePackage(RuntimePath);
	NewObject<DCookReferenceFixture>(RuntimePackage, "Runtime");
	ASSERT_TRUE(SavePackage(RuntimePackage));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	Request.ExplicitRoots = {Path, RuntimePath};
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 2u);
	EXPECT_EQ(Result.Packages.front().PackagePath, RuntimePath);
	EXPECT_EQ(Result.Packages.back().PackagePath, Path);
	EXPECT_EQ(Result.Packages.back().Status, ECookPackageStatus::Omitted);
}

TEST_F(FCookFunctionalTests, SecondaryClassSchemasControlReuseAndConflicts)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("SecondarySchemas");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/SecondarySchemas", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "First"), nullptr);
	ASSERT_NE(NewObject<DCookSecondaryFixture>(Package, "Source"), nullptr);
	ASSERT_TRUE(SavePackage(Package)); ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	DCookReferenceFixture::SchemaHook = [](FObjectCookContext& Context) { Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue,"shared-policy",{}, {std::byte{1}}}); };
	uint8 Version = 1, Policy = 1;
	DCookSecondaryFixture::SecondarySchema = [&](FObjectCookContext& Context) {
		Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion,"secondary-version",{}, {std::byte{Version}}});
		Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue,"shared-policy",{}, {std::byte{Policy}}});
	};
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u); EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	Version = 2;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	const auto Before = Inventory(Request.OutputRoot); Policy = 2;
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result)); ASSERT_TRUE(Result.InputFailure.GetDiagnostic());
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Error, ECookInputError::DuplicateDeclaration);
	EXPECT_EQ(Inventory(Request.OutputRoot), Before);
	Policy = 1;
	DCookSecondaryFixture::SecondaryInstance = [](FObjectCookContext& Context) { Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue,"instance-value",{}, {std::byte{1}}}); };
	// Invalidate the stored declaration-code identity before installing a new event behavior.
	Version = 3;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
}

TEST_F(FCookFunctionalTests, LoadedInstanceValuesCanHitButIncompleteInputsCannot)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("LoadedValueReuse");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/LoadedValue", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Source"), nullptr);
	ASSERT_TRUE(SavePackage(Package)); ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	uint8 Value = 1;
	uint32 Evaluations = 0;
	bool Complete = true;
	DCookReferenceFixture::InstanceHook = [&](FObjectCookContext& Context) {
		++Evaluations;
		Context.bDependenciesComplete = Complete;
		Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue, "instance-value", {}, {std::byte{Value}}});
	};
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(DCookReferenceFixture::Begins, 1u);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Evaluations, 2u);
	const auto Manifest = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
	const auto Bytes = FFileHelper::LoadFileToArray(Request.OutputRoot / "Metadata/CookState.bin");
	ASSERT_TRUE(Manifest && Bytes);
	FCookState State;
	ASSERT_TRUE(DecodeCookState(*Bytes, FXxHash128::HashBuffer(*Manifest), State));
	EXPECT_TRUE(State.Inputs.empty());
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(DCookReferenceFixture::Begins, 1u);
	Value = 2;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
	EXPECT_EQ(DCookReferenceFixture::Begins, 2u);
	Complete = false;
	for (uint32 Index = 0; Index < 2; ++Index) {
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
	}
}

TEST_F(FCookFunctionalTests, QualifiedSchemasIgnoreUnrelatedInputsAndObserveProducerVersions)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("ScopedCookVersions");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/ScopedVersions", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Source"), nullptr);
	ASSERT_TRUE(SavePackage(Package)); ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto Version = FGuid::NewGuid();
	ASSERT_TRUE(FCustomVersionRegistry::Register({Version, 7, "ScopedCookVersion"}));
	uint8 ProducerVersion = 1;
	bool CompleteCoverage = true;
	DCookReferenceFixture::SchemaHook = [&](FObjectCookContext& Context) {
		if (CompleteCoverage) Context.VersionCoveredClasses.insert(DCookReferenceFixture::StaticClass()->GetQualifiedName().ToString());
		Context.UsedCustomVersions.insert(Version);
		Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion, "producer-version", {}, {std::byte{ProducerVersion}}});
	};
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	const auto Constructions = DCookReferenceFixture::Constructions;
	ASSERT_TRUE(FCustomVersionRegistry::Register({FGuid::NewGuid(), 1, "UnrelatedCookVersion"}));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(DCookReferenceFixture::Constructions, Constructions);
	// A Cook-only declared version is current even though it was absent in the source file.
	Version = FGuid::NewGuid();
	ASSERT_TRUE(FCustomVersionRegistry::Register({Version, 8, "ScopedCookOnlyVersion"}));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
	ProducerVersion = 2;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
	CompleteCoverage = false;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	ASSERT_TRUE(FCustomVersionRegistry::Register({FGuid::NewGuid(), 1, "FallbackCookVersion"}));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
}

TEST_F(FCookFunctionalTests, IncompleteNativeInputsPropagateOnlyThroughTransitiveBuildEdges)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookIncompleteEdges");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Root, Build;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/EdgeRoot", Root));
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/EdgeBuild", Build));
	for (const auto& Path : {Root, Build}) {
		auto* Package = CreatePackage(Path); NewObject<DCookReferenceFixture>(Package, "Source");
		ASSERT_TRUE(SavePackage(Package)); ASSERT_TRUE(UnloadPackage(Package));
	}
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	uint8 Policy = 1, Value = 1;
	bool Complete = false;
	DCookReferenceFixture::SchemaHook = [&](FObjectCookContext& Context) {
		Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion, "edge-policy", {}, {std::byte{Policy}}});
	};
	DCookReferenceFixture::InstanceHook = [&](FObjectCookContext& Context) {
		if (Context.Package == Root.ToString()) Context.Dependencies.push_back({Policy == 1 ? ECookBuildDependencyKind::DirectPackage : ECookBuildDependencyKind::TransitivePackage, Build.ToString()});
		else {
			Context.bDependenciesComplete = Complete;
			Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue, "build-value", {}, {std::byte{Value}}});
		}
	};
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Root}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	++Value;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u); EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	Policy = 2;
	for (uint32 Index = 0; Index < 2; ++Index) {
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
		EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
	}
	Complete = true;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	++Value;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::Captured);
}

TEST_F(FCookFunctionalTests, CustomVersionsInvalidateStoredObjectDeclarations)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookVersionProjection");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path, Dependency;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/VersionProjection", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/VersionInput", Dependency));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Root"), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	auto* Input = CreatePackage(Dependency);
	ASSERT_NE(NewObject<DObject>(Input, "Input"), nullptr);
	ASSERT_TRUE(SavePackage(Input));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	uint32 Events = 0;
	const auto VersionGuid = FGuid::NewGuid();
	DCookReferenceFixture::InstanceHook = [&](FObjectCookContext& Context) {
		++Events;
		if (std::ranges::any_of(FCustomVersionRegistry::GetAll(), [&](const auto& V) { return V.Guid == VersionGuid; }))
			Context.Dependencies.push_back({ECookBuildDependencyKind::TransitivePackage, Dependency.ToString()});
	};
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Events, 1u);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Events, 1u);
	ASSERT_TRUE(FCustomVersionRegistry::Register({VersionGuid, 1, "CookProjectionRegression"}));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Events, 2u);
	const auto StateBytes = FFileHelper::LoadFileToArray(Request.OutputRoot / "Metadata/CookState.bin");
	ASSERT_TRUE(StateBytes);
	FCookState State;
	const auto Published = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
	ASSERT_TRUE(Published);
	ASSERT_TRUE(DecodeCookState(*StateBytes, FXxHash128::HashBuffer(*Published), State));
	EXPECT_TRUE(std::ranges::any_of(State.Inputs, [&](const auto& P) { return P.VirtualPackagePath == Dependency.ToString(); }));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Events, 2u);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
}

TEST_F(FCookFunctionalTests, ClassSchemasRejectPackageAndFileDependencyDeclarations)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("ClassSchemaBoundary");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/SchemaBoundary", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Root"), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	for (const auto Kind : {ECookBuildDependencyKind::DirectPackage, ECookBuildDependencyKind::TransitivePackage, ECookBuildDependencyKind::ExternalFile})
	{
		DCookReferenceFixture::SchemaHook = [&](FObjectCookContext& Context) { Context.Dependencies.push_back({Kind, Path.ToString()}); };
		FCookRunResult Result;
		EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
		EXPECT_EQ(Result.InputFailure.Status, ECookInputStatus::InvalidDependency);
		EXPECT_EQ(DCookReferenceFixture::Begins, 0u);
	}
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "CookManifest.bin"));
}

TEST_F(FCookFunctionalTests, PreparationCallbackUsesSingleCommonPublisher)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookCaptureCause");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Capture", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Capture"), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	uint32 Prepared = 0;
	DCookReferenceFixture::PrepareHook = [&](DObject&, std::string_view, FCookedPlatformData&) -> FObjectCookResult { ++Prepared; return {}; };
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Prepared, 1u);
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_TRUE(std::filesystem::exists(Request.OutputRoot / "CookManifest.bin"));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Prepared, 1u);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
}

TEST_F(FCookFunctionalTests, PreservesSourcesAndPriorOutputsOnFailure)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookFailures");
	const auto Content = Fixture / "Content";
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", Content.generic_string());
	FPackagePath Path, Missing;
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Saved", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/Missing", Missing));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Saved"), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto Before = Inventory(Content);
	FCookRequest Request{.OutputRoot = Fixture / "Output", .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_TRUE(Result);
	EXPECT_EQ(Result.Error, ECookRunError::None);
	EXPECT_FALSE(Result.bDryRun);
	EXPECT_EQ(CookRunCodeName(Result), "succeeded");
	const auto Published = Inventory(Request.OutputRoot);
	EXPECT_EQ(Inventory(Content), Before);
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, &LoadedValueError);
		Package = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(NewObject<DCookReferenceFixture>(Package, "Added"), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(UnloadPackage(Package));
	Before = Inventory(Content);
	Request.IncrementalPolicy = ECookIncrementalPolicy::Disabled;
	const auto Lock = Request.OutputRoot / ".durin-cook-writer";
	ASSERT_TRUE(std::filesystem::create_directory(Lock));
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.Error, ECookRunError::PublicationFailed);
	ASSERT_TRUE(Result.PublicationCause);
	ASSERT_TRUE(Result.PublicationCause->OperationCause);
	EXPECT_EQ(Result.PublicationCause->OperationCause->Error, ECookPublishOperationError::WriterLock);
	ASSERT_TRUE(std::filesystem::remove(Lock));
	EXPECT_EQ(Inventory(Request.OutputRoot), Published);
	Request.ExplicitRoots = {Missing};
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_FALSE(Result.PublicationCause);
	EXPECT_EQ(Inventory(Request.OutputRoot), Published);
	Request.ExplicitRoots = {Path};
	Request.IsCancelled = [] { return true; };
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.Status, ECookRunStatus::Cancelled);
	EXPECT_FALSE(Result);
	EXPECT_EQ(Result.Error, ECookRunError::Cancelled);
	EXPECT_EQ(Inventory(Request.OutputRoot), Published);
	Request.IsCancelled = {};
	Request.OutputRoot = Fixture / "DryRun";
	Request.bDryRun = true;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_TRUE(Result);
	EXPECT_EQ(Result.Error, ECookRunError::None);
	EXPECT_TRUE(Result.bDryRun);
	EXPECT_EQ(CookRunCodeName(Result), "dry-run");
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "CookManifest.bin"));
	EXPECT_EQ(Inventory(Content), Before);
}

TEST_F(FCookFunctionalTests, CooksSavedFamiliesAndReusesValidatedOutputs)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookFamilies");
	struct FRestoreCacheRoot
	{
		std::string Previous = FPaths::DerivedDataCacheDir();
		~FRestoreCacheRoot() { FPaths::SetDerivedDataCacheDir(Previous); }
	} RestoreCacheRoot;
	// This fixture starts with its own empty cache and then exercises warm reuse.
	FPaths::SetDerivedDataCacheDir((Fixture / "DerivedDataCache").generic_string());
	const auto Source = Fixture / "Project";
	std::filesystem::create_directories(Source / "Content");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Source / "Content").generic_string());
	std::vector<FPackagePath> Paths;
	auto Make = [&]<typename T>(std::string_view Name) -> T* {
		FPackagePath Path;
		EXPECT_TRUE(FPackagePath::TryCreate(std::string("/Game/") + std::string(Name), Path));
		Paths.push_back(Path);
		return NewObject<T>(CreatePackage(Path), FName(Name));
	};
	std::string Error;
	auto* Saved = Make.operator()<DObject>("Saved");
	ASSERT_TRUE(SavePackage(Saved->GetPackage()));
	auto ImageResult1 = Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(4 * 4 * 4, std::byte{0xff}));
	ASSERT_TRUE(ImageResult1);
	auto PixelsImage = std::move(*ImageResult1);
	FTextureSource Pixels;
	ASSERT_TRUE(Pixels.Init2D(PixelsImage.GetView(), 4));
	auto* Texture = Make.operator()<DTexture2D>("Texture");
	Texture->SetSource(std::move(Pixels));
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	FTextureCubeFaceImages Faces;
	for (auto& Face : Faces.Faces) Face = PixelsImage;
	Faces.SourceChannelCount = 4;
	auto* Cube = Make.operator()<DTextureCube>("Cube");
	Durin::FTextureSource PreparedCubeSource;
	ASSERT_TRUE(PreparedCubeSource.InitCube(Faces));
	Cube->SetSource(std::move(PreparedCubeSource));
	Cube->SetBuildSettings(ETextureCubeSourceLayout::SixFaces, 4, 0, 4, 4, true);
	ASSERT_TRUE(SavePackage(Cube->GetPackage()));
	FVolumeTextureSourceData Voxels;
	Voxels.Width = Voxels.Height = Voxels.Depth = 4;
	ASSERT_TRUE(Voxels.Voxels.UpdatePayload(FByteBuffer(64, std::byte{0x7f})));
	auto* Volume = Make.operator()<DVolumeTexture>("Volume");
	auto PreparedVolumeSource = Durin::PrepareVolumeTextureSource(Voxels);
	ASSERT_TRUE(PreparedVolumeSource);
	Volume->SetSource(std::move(*PreparedVolumeSource));
	ASSERT_TRUE(SavePackage(Volume->GetPackage()));
	auto* Mesh = Make.operator()<DStaticMesh>("Mesh");
	FMeshDescription Geometry;
	Geometry.PolygonGroups.push_back({"Material", 0, "Material"});
	auto& Triangle = Geometry.Sections.emplace_back();
	Triangle.Name = "Triangle";
	Triangle.Positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
	Triangle.Indices = {0, 1, 2};
	FStaticMeshSource MeshInput;
	ASSERT_TRUE(MeshInput.Initialize(std::move(Geometry)));
	*DStaticMesh::StaticClass()->FindPropertyByName("Source")
		->ContainerPtrToValuePtr<FStaticMeshSource>(Mesh) = std::move(MeshInput);
	*DStaticMesh::StaticClass()->FindPropertyByName("MaterialSlots")
		->ContainerPtrToValuePtr<std::vector<FMeshMaterialSlotDefinition>>(Mesh) = {{.Name = "Material"}};
	ASSERT_TRUE(SavePackage(Mesh->GetPackage()));
	auto* Environment = Make.operator()<DTextureCube>("Environment");
	std::vector<float> HdrPixels(8 * 4 * 4, 4.0f);
	const auto HdrBytes = std::as_bytes(std::span(HdrPixels));
	auto ImageResult2 = Image::FImage::TryCreate({.Width = 8, .Height = 4, .Format = Image::ERawImageFormat::RGBA32F,
		.GammaSpace = Image::EImageGammaSpace::Linear}, FByteBuffer(HdrBytes.begin(), HdrBytes.end()));
	ASSERT_TRUE(ImageResult2);
	auto HdrImage = std::move(*ImageResult2);
	FTextureSource HdrSource;
	ASSERT_TRUE(HdrSource.InitLongLatCube(HdrImage.GetView(), 4));
	Environment->SetSource(std::move(HdrSource));
	Environment->SetBuildSettings(ETextureCubeSourceLayout::EquirectangularPanorama, 4, 0, 8, 4, false, ETextureCubeOutput::HDR);
	ASSERT_TRUE(SavePackage(Environment->GetPackage()));
	FPackagePath AliasPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Alias", AliasPath));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(AliasPath, Paths[1], Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	const auto Before = Inventory(Source);
	const auto Output = Fixture / "Output";
	// Only generated fixtures are mounted; repository Engine content is outside this run.
	ASSERT_TRUE(UnloadPackage(Alias->GetPackage()));
	for (const auto& Path : std::views::reverse(Paths))
	{
		if (!FindResidentPackage(Path)) continue;
		const auto Unloaded = UnloadPackage(Path);
		ASSERT_TRUE(Unloaded) << Path.GetView() << ": " << Unloaded.error();
	}
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FCookRequest Request{.OutputRoot = Output, .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game};
	for (const auto Name : {"Saved", "Alias", "Cube", "Volume", "Mesh", "Environment"})
	{
		FPackagePath Root;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/Game/{}", Name), Root));
		Request.ExplicitRoots.push_back(Root);
	}
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_EQ(Inventory(Source), Before);
	const auto First = Inventory(Output / "Content/Game");
	// A retired publisher identity must invalidate otherwise valid generated state.
	const auto LegacyBytes = FFileHelper::LoadFileToArray(Output / "Metadata/CookState.bin");
	ASSERT_TRUE(LegacyBytes);
	FCookState LegacyState;
	const auto LegacyManifest = FFileHelper::LoadFileToArray(Output / "CookManifest.bin");
	ASSERT_TRUE(LegacyManifest);
	ASSERT_TRUE(DecodeCookState(*LegacyBytes, FXxHash128::HashBuffer(*LegacyManifest), LegacyState));
	for (auto& Entry : LegacyState.Entries) Entry.Serializer = "retired-package-publisher";
	FByteBuffer LegacyEncoded;
	ASSERT_TRUE(EncodeCookState(LegacyState, FXxHash128::HashBuffer(*LegacyManifest), LegacyEncoded));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(LegacyEncoded, Output / "Metadata/CookState.bin"));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	for (const auto& Package : Result.Packages) EXPECT_NE(Package.Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(Inventory(Output / "Content/Game"), First);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), Paths.size());
	for (const auto& Package : Result.Packages) EXPECT_EQ(Package.Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(Inventory(Source), Before);
	EXPECT_EQ(Inventory(Output / "Content/Game"), First);
	const auto Configured = Inventory(Output / "Content/Game");
	FByteBuffer StateBytes;
	auto StateBytesRead = FFileHelper::LoadFileToArray(Output / "Metadata/CookState.bin");
	ASSERT_TRUE(StateBytesRead) << StateBytesRead.error().GetMessage();
	StateBytes = std::move(*StateBytesRead);
	FCookState State;
	const auto PublishedManifest = FFileHelper::LoadFileToArray(Output / "CookManifest.bin");
	ASSERT_TRUE(PublishedManifest);
	ASSERT_TRUE(DecodeCookState(StateBytes, FXxHash128::HashBuffer(*PublishedManifest), State));
	ASSERT_EQ(State.Entries.size(), Paths.size());
	for (const auto& Path : Paths)
		EXPECT_TRUE(std::ranges::any_of(State.Entries, [&](const auto& Entry) { return Entry.VirtualPackagePath == Path.GetView(); })) << Path.GetView();
	uint32 MeshRecipes = 0;
	for (auto& Entry : State.Entries)
	{
		EXPECT_EQ(Entry.Serializer, "engine-package");
		EXPECT_FALSE(Entry.BuildDependencies.empty());
		if (std::ranges::find(Entry.BuildDependencies, "recipe/static-mesh", &FCookBuildDependency::LogicalName) != Entry.BuildDependencies.end())
		{
			++MeshRecipes;
			const auto Recipe = std::ranges::find(Entry.BuildDependencies,
				"recipe/static-mesh", &FCookBuildDependency::LogicalName);
			ASSERT_NE(Recipe, Entry.BuildDependencies.end());
			// Render and physics each contribute one producer ID and four independent versions.
			ASSERT_EQ(Recipe->Value.size(), 48u);
			FBinaryReader Reader(Recipe->Value);
			uint64 BuilderVersion = 0;
			uint32 FunctionVersion = 0, ConstantsSchema = 0;
			ASSERT_TRUE(Reader.ReadU64(BuilderVersion) && Reader.ReadU32(FunctionVersion)
				&& Reader.ReadU32(ConstantsSchema));
			EXPECT_EQ(ConstantsSchema, 2u);
			// A prior adapter constants layout must recook even when algorithms stay unchanged.
			Recipe->Value[12] ^= std::byte{1};
		}

	}
	ASSERT_EQ(MeshRecipes, 1u);
	ASSERT_TRUE(EncodeCookState(State, FXxHash128::HashBuffer(*PublishedManifest), StateBytes));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(StateBytes, Output / "Metadata/CookState.bin"));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	for (const auto& Package : Result.Packages)
		if (std::ranges::any_of(State.Entries, [&](const auto& Entry) { return Entry.VirtualPackagePath == Package.PackagePath.ToString() && std::ranges::any_of(Entry.BuildDependencies, [](const auto& Input) { return Input.LogicalName == "recipe/static-mesh"; }); }))
			EXPECT_NE(Package.Status, ECookPackageStatus::CookHit);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	for (const auto& Package : Result.Packages) EXPECT_EQ(Package.Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(Inventory(Output / "Content/Game"), Configured);
	Request.IncrementalPolicy = ECookIncrementalPolicy::Disabled;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_EQ(Inventory(Output / "Content/Game"), Configured);
	EXPECT_EQ(Inventory(Source), Before);
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(Output));
	ASSERT_TRUE(IsGameThreadAcceptingTasks());
	Testing::RegisterMountPointForTests("/Game/", (Output / "Content/Game").generic_string(), true, false);
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	for (const auto& Path : Paths)
	{
		std::optional<Durin::UnifiedError::FError> ResultError;
		DPackage* Loaded = nullptr;
		const auto Result = LoadPackage(Path, &ResultError);
		Loaded = Result;
		ASSERT_TRUE(Result) << Path.GetView() << ": " << (ResultError ? ResultError->ToString() : "");
		EXPECT_NE(Loaded, nullptr);
		auto* Asset = Loaded->FindTopLevelAsset(Path.GetPackageName());
		ASSERT_NE(Asset, nullptr);
		if (Asset->IsA(DTexture::StaticClass()))
			EXPECT_TRUE(static_cast<DTexture*>(Asset)->FinishCachePlatformData());
		if (Asset->IsA(DStaticMesh::StaticClass()))
			EXPECT_TRUE(static_cast<DStaticMesh*>(Asset)->EnsureRenderDataLoadedBlocking());
		if (Path.GetView() == "/Game/Environment")
		{
			auto* Hdr = Cast<DTextureCube>(Asset);
			ASSERT_NE(Hdr, nullptr);
			EXPECT_EQ(Hdr->GetPixelFormat(), EPixelFormat::RGBA32_FLOAT);
			float Value = 0;
			std::memcpy(&Value, Hdr->GetPlatformData()->Faces[0].Mips[0].Pixels.data(), sizeof(float));
			EXPECT_FLOAT_EQ(Value, 4.0f);
		}
	}
	EXPECT_EQ(Inventory(Source), Before);
}

TEST_F(FCookFunctionalTests, PlatformCachePollsWithoutAnActivePreparationScope)
{
	auto Cache = std::make_shared<FCookedPlatformData>(FCookPackagePreparationOptions{
		.TargetPlatform = GetHostCookPlatform(), .TargetProfile = ECookTargetProfile::Game});
	auto* Object = NewObject<DObject>();
	ASSERT_NE(Cache->GetPlatform(), nullptr);
	ASSERT_TRUE(Object->SetCookedPlatformData(Cache->GetPlatform(), Cache));
	uint32 Polls = 0;
	Cache->PollWork = [&] { return ++Polls >= 3; };
	EXPECT_FALSE(Object->IsCachedCookedPlatformDataLoaded(Cache->GetPlatform()));
	EXPECT_EQ(FCookedPlatformData::Get(*Object, Cache->GetPlatform()), Cache.get());
	EXPECT_FALSE(Object->IsCachedCookedPlatformDataLoaded(Cache->GetPlatform()));
	EXPECT_TRUE(Object->IsCachedCookedPlatformDataLoaded(Cache->GetPlatform()));
	EXPECT_TRUE(Object->IsCachedCookedPlatformDataLoaded(Cache->GetPlatform()));
	EXPECT_EQ(Polls, 3u);
	Object->ClearCachedCookedPlatformData(Cache->GetPlatform());
	EXPECT_EQ(Object->GetCachedCookedPlatformData(Cache->GetPlatform()), nullptr);
	EXPECT_TRUE(Cache->GetResult());
}

TEST_F(FCookFunctionalTests, ClearingPendingPlatformCacheCancelsAndDrainsOnce)
{
	FCookPackagePreparationOptions Options{.TargetPlatform = GetHostCookPlatform(), .TargetProfile = ECookTargetProfile::Game};
	auto Cache = std::make_shared<FCookedPlatformData>(Options);
	auto* Object = NewObject<DObject>();
	ASSERT_TRUE(Object->SetCookedPlatformData(Cache->GetPlatform(), Cache));
	uint32 Cancels = 0;
	Cache->CancelWork = [&] { ++Cancels; };
	Cache->PollWork = [&] { return Cancels != 0; };
	EXPECT_FALSE(Object->IsCachedCookedPlatformDataLoaded(Cache->GetPlatform()));
	Object->ClearCachedCookedPlatformData(Cache->GetPlatform());
	Object->ClearCachedCookedPlatformData(Cache->GetPlatform());
	EXPECT_EQ(Cancels, 1u);
	EXPECT_EQ(Cache->GetResult().Error, EObjectCookError::Cancelled);
}

TEST_F(FCookFunctionalTests, AssetFamiliesBeginAndClearTheirOwnPlatformData)
{
	const auto* Platform = ResolveTargetPlatform(GetHostCookPlatform());
	const std::array<DObject*, 3> Assets{
		NewObject<DTexture2D>(),
		NewObject<DStaticMesh>(),
		NewObject<DMaterial>()};
	for (auto* Asset : Assets) {
		Asset->BeginCacheForCookedPlatformData(Platform);
		auto First = Asset->GetCachedCookedPlatformData(Platform);
		ASSERT_NE(First, nullptr);
		Asset->BeginCacheForCookedPlatformData(Platform);
		EXPECT_EQ(First, Asset->GetCachedCookedPlatformData(Platform));
		Asset->ClearAllCachedCookedPlatformData();
		EXPECT_EQ(Asset->GetCachedCookedPlatformData(Platform), nullptr);
		EXPECT_EQ(First->GetResult().Error, EObjectCookError::Cancelled);
		Asset->BeginCacheForCookedPlatformData(Platform);
		EXPECT_NE(First, Asset->GetCachedCookedPlatformData(Platform));
		Asset->WillNeverCacheCookedPlatformDataAgain();
		EXPECT_EQ(Asset->GetCachedCookedPlatformData(Platform), nullptr);
	}
}

TEST_F(FCookFunctionalTests, PackagePollDefersBudgetWithoutBlockingAndOwnsCleanup)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookPollBudget");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/PollBudget", Path));
	auto* Package = CreatePackage(Path);
	auto* First = NewObject<DCookReferenceFixture>(Package, "First");
	auto* Second = NewObject<DCookReferenceFixture>(Package, "Second");
	uint32 Started = 0, Canceled = 0;
	bool Ready = false;
	DCookReferenceFixture::PrepareHook = [&](DObject&, std::string_view, FCookedPlatformData& Data) -> FObjectCookResult {
		if (!Data.ReserveWorkingSet(1024)) return Data.Result;
		++Started;
		Data.CancelWork = [&] { ++Canceled; };
		Data.PollWork = [&] { return Ready; };
		return {};
	};
	FCookPackagePreparationOptions Options{.TargetPlatform = GetHostCookPlatform(), .TargetProfile = ECookTargetProfile::Game};
	Options.MaximumConcurrentPreparation = 1;
	Options.MaximumPreparationWorkingSetBytes = 1024;
	FCookPackagePreparationReport Report;
	{
		AssetPrivate::FPackageCookPreparation Preparation;
		ASSERT_TRUE(Preparation.Begin(Package, Options, Package->GetTopLevelAssets(), Report));
		EXPECT_EQ(Preparation.Poll(), AssetPrivate::EPollStatus::Incomplete);
		EXPECT_EQ(Started, 1u);
		EXPECT_EQ(Preparation.Poll(), AssetPrivate::EPollStatus::Incomplete);
		EXPECT_EQ(Started, 1u);
		EXPECT_EQ(Report.Metrics.PeakReservedBytes, 1024u);
		Preparation.Cancel();
		EXPECT_EQ(Preparation.Poll(), AssetPrivate::EPollStatus::Incomplete);
		EXPECT_EQ(Started, 1u);
		EXPECT_EQ(Canceled, 1u);
		Ready = true;
		EXPECT_EQ(Preparation.Poll(), AssetPrivate::EPollStatus::Error);
		EXPECT_EQ(Preparation.GetResult().Error, EObjectCookError::Cancelled);
		// Destruction cancels the admitted operation and discards queued work.
	}
	EXPECT_EQ(Canceled, 1u); EXPECT_EQ(Started, 1u);
	const auto* Platform = ResolveTargetPlatform(GetHostCookPlatform());
	EXPECT_EQ(First->GetCachedCookedPlatformData(Platform), nullptr);
	EXPECT_EQ(Second->GetCachedCookedPlatformData(Platform), nullptr);
}

TEST_F(FCookFunctionalTests, PreparedProductsBelongToAssetOutsidePackageCapture)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookOwnedProduct");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/OwnedProduct", Path));
	auto* Object = NewObject<DCookReferenceFixture>(CreatePackage(Path), "Root");
	const auto* Platform = ResolveTargetPlatform(GetHostCookPlatform());
	DCookReferenceFixture::PrepareHook = [](DObject&, std::string_view, FCookedPlatformData& Data) -> FObjectCookResult {
		const std::array Bytes{std::byte{42}};
		auto Bulk = FBulkData::TryCreateDetached(Bytes);
		if (!Bulk) return {EObjectCookError::Preparation, "Fixture bulk creation failed."};
		Data.Primary = std::move(*Bulk); return {};
	};
	Object->BeginCacheForCookedPlatformData(Platform);
	ASSERT_TRUE(Object->IsCachedCookedPlatformDataLoaded(Platform));
	auto* Data = FCookedPlatformData::Get(*Object, Platform);
	ASSERT_NE(Data, nullptr); ASSERT_TRUE(Data->GetResult());
	EXPECT_EQ(FCookedPlatformData::Find(*Object, Data->GetArchiveTarget()), Data);
	EXPECT_EQ(Data->Primary.GetMetadata().LogicalSize, 1u);
	Object->ClearAllCachedCookedPlatformData();
}

TEST_F(FCookFunctionalTests, TextureInputMutationInvalidatesAssetOwnedCookData)
{
	const auto Fixture = Testing::CreateTestFixtureDirectory("CookTextureRevision");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CookTests/", (Fixture / "Content").generic_string());
	FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/CookTests/TextureRevision", Path));
	auto* Texture = NewObject<DTexture2D>(CreatePackage(Path), "Texture");
	auto Image = Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(64, std::byte{0xff}));
	ASSERT_TRUE(Image);
	FTextureSource Source; ASSERT_TRUE(Source.Init2D(Image->GetView(), 4));
	Texture->SetSource(std::move(Source));
	const auto* Platform = ResolveTargetPlatform(GetHostCookPlatform());
	Texture->BeginCacheForCookedPlatformData(Platform);
	auto First = Texture->GetCachedCookedPlatformData(Platform);
	ASSERT_NE(First, nullptr); First->Wait(); ASSERT_TRUE(First->GetResult());
	const auto Target = FCookedPlatformData::Get(*Texture, Platform)->GetArchiveTarget();
	ASSERT_NE(FCookedPlatformData::Find(*Texture, Target), nullptr);
	Texture->SetBuildSettings(Texture->GetUsage(), !Texture->IsSRGB(), Texture->GetMaxResolution(),
		Texture->GetCompressionQuality(), Texture->GetAlphaMipMode(), Texture->GetAlphaCoverageThreshold());
	EXPECT_EQ(FCookedPlatformData::Find(*Texture, Target), nullptr);
	Texture->BeginCacheForCookedPlatformData(Platform);
	EXPECT_NE(Texture->GetCachedCookedPlatformData(Platform), First);
	Texture->ClearAllCachedCookedPlatformData();
}

TEST_F(FCookFunctionalTests, DetachedCancellationRetainsRunningBuildUntilCompletion)
{
	using namespace DerivedData;
	struct FCancelableFunction final : IBuildFunction
	{
		mutable std::atomic<bool> Started = false;
		mutable std::atomic<bool> Released = false;
		mutable std::atomic<bool> Finished = false;
		auto GetName() const -> std::string_view override { return "Cook.Cancellation"; }
		auto GetVersion() const -> uint32 override { return 1; }
		auto Configure(FBuildConfigContext& Context) const -> void override
		{
			Context.SetConstantsSchema(1);
			Context.SetOutput("Cook.Cancellation.Output", 1);
			Context.SetCacheBucket(FCacheBucket::FromString("CookCancellation"));
		}
		auto Build(FBuildContext& Context) const -> void override
		{
			Started = true;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (!Released.load() && std::chrono::steady_clock::now() < Deadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			EXPECT_TRUE(Released.load());
			EXPECT_FALSE(Context.IsCanceled());
			Finished = true;
		}
	};
	auto Function = std::make_shared<FCancelableFunction>();
	auto Service = CreateBuild();
	ASSERT_TRUE(Service->Register(Function));
	auto Session = Service->CreateSession("Cook.Cancellation");
	auto Definition = FBuildDefinitionBuilder("Cook.Cancellation").Build();
	ASSERT_TRUE(Definition);
	FCookPackagePreparationOptions Options{.TargetPlatform = GetHostCookPlatform(), .TargetProfile = ECookTargetProfile::Game};
	Options.IsCancelled = [Function] { return Function->Started.load(); };
	FCookedPlatformData Data(Options);
	ASSERT_TRUE(Data.ReserveWorkingSet(1024));
	Data.StartDetachedWork([&Session, Definition = std::move(*Definition)](const FAssetBuildTaskContext& Control) mutable
		-> std::expected<FCookPreparationProducts, std::string> {
		std::optional<FBuildCompleteParams> Result;
		Session.Build(Definition, {}, EBuildPolicy::Build, *Control.RequestOwner, [&](auto Value) { Result.emplace(std::move(Value)); });
		Control.RequestOwner->Wait();
		EXPECT_TRUE(Result && Result->Status == EStatus::Ok);
		EXPECT_TRUE(Control.IsCancelled());
		return FCookPreparationProducts{};
	});
	auto CancelWork = std::move(Data.CancelWork);
	Data.CancelWork = [CancelWork = std::move(CancelWork), Function] { CancelWork(); Function->Released = true; };
	Data.Wait();
	EXPECT_EQ(Data.GetResult().Error, EObjectCookError::Cancelled);
	EXPECT_TRUE(Function->Finished.load());
}
