#include "NativePackageNotificationTestSupport.h"
#include "Misc/PackageWriter.h"
#include "AssetTools/AssetImportAdapter.h"
#include "CoreGlobals.h"
#include "Misc/CoreDelegates.h"
#include "FactoryImportTestSupport.h"
#include "AssetImportTask.h"
#include "Import/AssetImportOperation.h"
#include "Editor/EditorEngine.h"
#include "TickableEditorObject.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Publication.h"
#include "Editor/TransactionRecordTestSupport.h"
#include "Asset/Redirector.h"
#include "ObjectTools.h"
#include "PackageTools.h"
#include "Misc/FeedbackContext.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/UnifiedError.h"
#include "Factories/Factory.h"
#include "FileHelpers.h"
#include "Engine/World.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetTools/IAssetTools.h"
#include "Import/EditorReimportHandler.h"

#include "Asset/PackageSerialization.h"
#include "Asset/RegistryOperations.h"
#include "Asset/Load.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "HAL/PlatformLTS.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/MountPaths.h"
#include "Modules/ModuleManager.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Materials/Material.h"
#include "AssetRegistry/Scan.h"

namespace
{
	auto SavePackagesForTest(std::vector<Durin::FPackagePath> Paths, Durin::FFeedbackContext* Feedback = nullptr) -> bool
	{
		Durin::FScopedFeedbackContext Scope(Feedback ? *Feedback : Durin::FFeedbackContext::Get());
		std::vector<Durin::DPackage*> Packages;
		for (const auto& Path : Paths) Packages.push_back(Durin::FindResidentPackage(Path));
		return Durin::DEditorLoadingAndSavingUtils::SavePackages(Packages, true);
	}

	auto CreateAssetForTest(const Durin::FPackagePath& Path, Durin::DClass* Class,
		Durin::DFactory* Factory, Durin::FFeedbackContext* Feedback) -> Durin::DObject*
	{
		Durin::FScopedFeedbackContext Scope(*Feedback);
		const auto Text = Path.ToString();
		return Durin::IAssetTools::Get().CreateAsset(Path.GetPackageName(),
			Text.substr(0, Text.find_last_of('/')), Class, Factory);
	}

	class DFactoryAssetForTest : public Durin::DObject
	{
	public:
		bool bCreatedByDefaultFactory = false;
		Durin::FName CreationContext;

		explicit DFactoryAssetForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DFactoryAssetForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DFactoryAssetForTest",
					sizeof(DFactoryAssetForTest), alignof(DFactoryAssetForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DFactoryAssetForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DFactoryAssetForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin::DurinCodeGen;
			static const FClassParams Params{
				&StaticClassNoRegister, "Tests::DFactoryAssetForTest",
				"DFactoryAssetForTest", nullptr, 0};
			static Durin::DClass* Class = ConstructDClass(Params);
			return Class;
		}
	};

	class DAssetRenameReferencesForTest : public Durin::DObject
	{
	public:
		explicit DAssetRenameReferencesForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DAssetRenameReferencesForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DAssetRenameReferencesForTest",
					sizeof(DAssetRenameReferencesForTest), alignof(DAssetRenameReferencesForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DAssetRenameReferencesForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				auto* ValueProperty = new Durin::FNumericProperty(
					Durin::FFieldVariant(Class), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::Edit, 1, STRUCT_OFFSET_UINT16(DAssetRenameReferencesForTest, Value),
					sizeof(int32), Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
				Durin::Tests::ObjectState::SetValueLifecycle<int32>(*ValueProperty);

				auto* HardProperty = new Durin::FObjectProperty(
					Durin::FFieldVariant(Class), Durin::FName("Hard"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::Edit, 1, STRUCT_OFFSET_UINT16(DAssetRenameReferencesForTest, Hard),
					sizeof(Durin::TObjectPtr<Durin::DObject>),
					Durin::DurinCodeGen::EPropertyGenFlags::Object, Durin::DObject::StaticClass(), true,
					[](const void* Value) -> Durin::DObject* {
						return static_cast<const Durin::TObjectPtr<Durin::DObject>*>(Value)->Get();
					},
					[](void* Value, Durin::DObject* Object) {
						*static_cast<Durin::TObjectPtr<Durin::DObject>*>(Value) = Object;
					});
				Durin::Tests::ObjectState::SetValueLifecycle<Durin::TObjectPtr<Durin::DObject>>(*HardProperty);

				auto* SoftProperty = new Durin::FSoftObjectProperty(
					Durin::FFieldVariant(Class), Durin::FName("Soft"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::Edit, 1, STRUCT_OFFSET_UINT16(DAssetRenameReferencesForTest, Soft),
					sizeof(Durin::TSoftObjectPtr<Durin::DObject>), Durin::DObject::StaticClass(),
					[](void* Value) -> Durin::FSoftObjectPtr* {
						return &static_cast<Durin::TSoftObjectPtr<Durin::DObject>*>(Value)->GetBase();
					},
					[](const void* Value) -> const Durin::FSoftObjectPtr* {
						return &static_cast<const Durin::TSoftObjectPtr<Durin::DObject>*>(Value)->GetBase();
					});
				Durin::Tests::ObjectState::SetValueLifecycle<Durin::TSoftObjectPtr<Durin::DObject>>(*SoftProperty);

				ValueProperty->SetNext(HardProperty); HardProperty->SetNext(SoftProperty);
				Class->SetChildProperties(ValueProperty);
				require(Class->Link());

				Class->Register(Durin::DClass::StaticClass, "", "DAssetRenameReferencesForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin::DurinCodeGen;
			static const FClassParams Params{
				&StaticClassNoRegister, "Tests::DAssetRenameReferencesForTest",
				"DAssetRenameReferencesForTest", nullptr, 0};
			static Durin::DClass* Class = ConstructDClass(Params);
			return Class;
		}
		int32 Value = 0;
		Durin::TObjectPtr<Durin::DObject> Hard;
		Durin::TSoftObjectPtr<Durin::DObject> Soft;

	};

	class DAssetToolsFactoryForTest : public Durin::DFactory
	{
	public:

		explicit DAssetToolsFactoryForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DFactory(Initializer)
		{
			SupportedClass = DFactoryAssetForTest::StaticClass();
			Formats = {"factorytest"};
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DAssetToolsFactoryForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DAssetToolsFactoryForTest",
					sizeof(DAssetToolsFactoryForTest), alignof(DAssetToolsFactoryForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DAssetToolsFactoryForTest>);
				Class->SetSuperStructBase(Durin::DFactory::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DAssetToolsFactoryForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin::DurinCodeGen;
			static const FClassParams Params{
				&StaticClassNoRegister, "Tests::DAssetToolsFactoryForTest",
				"DAssetToolsFactoryForTest", nullptr, 0};
			static Durin::DClass* Class = ConstructDClass(Params);
			return Class;
		}

		auto FactoryCreateNew(
			Durin::DClass* InClass,
			Durin::DObject* InParent,
			Durin::FName InName,
			Durin::EObjectFlags Flags,
			Durin::DObject*,
			Durin::FFeedbackContext*, Durin::FName CallingContext) const -> Durin::DObject* override
		{
			auto* Asset = Durin::Cast<DFactoryAssetForTest>(Durin::NewObject(InClass, InParent, InName, Flags));
			if (Asset)
			{
				Asset->bCreatedByDefaultFactory = IsClassDefaultObject();
				Asset->CreationContext = CallingContext;
			}
			return Asset;
		}

		auto SupportsImportOptions(const Durin::DObject& Options) const -> bool override
		{
			return Options.GetClass() == DFactoryAssetForTest::StaticClass();
		}

		auto FactoryCreateFile(
			Durin::DClass* InClass,
			Durin::DObject* InParent,
			Durin::FName InName,
			Durin::EObjectFlags Flags,
			const Durin::FAssetImportInputs& Inputs,
			const Durin::DObject* Existing,
			Durin::FFeedbackContext* Warn, bool& bOutOperationCanceled) const -> Durin::DObject* override
		{
			bOutOperationCanceled = false;
			if (OnImport) OnImport(Inputs);
			return FactoryCreateNew(InClass, InParent, InName, Flags, nullptr, Warn, {});
		}
		std::function<void(const Durin::FAssetImportInputs&)> OnImport;
	};

	class FStandaloneReimportHandlerForTest final : public Durin::FReimportHandler
	{
	public:
		explicit FStandaloneReimportHandlerForTest(int32 InPriority)
			: Priority(InPriority)
		{
		}

		auto GetPriority() const -> int32 override { return Priority; }

		auto QueryReimportActions(std::string_view ClassName) const
			-> Durin::FReimportActions override
		{
			if (ClassName != "MetadataOnlyAsset") return {};
			return {.bSupportsReimport = true, .bSupportsReimportFromFile = true};
		}

		auto GetSourceFileDialogs(const Durin::DObject&) const
			-> std::vector<Durin::FReimportSourceFileDialog> override
		{
			return {{std::to_string(Priority), "Test source", "*.test"}};
		}

		mutable int ObjectQueryCount = 0;
		bool bSupportsObject = true;

		auto GetReimportCapabilities(const Durin::DObject& Object) const
			-> Durin::FReimportCapabilities override
		{
			++ObjectQueryCount;
			if (!bSupportsObject) return {};

			if (Object.GetClass() != DFactoryAssetForTest::StaticClass()) return {};
			return {.bCanReimport = true, .bCanReimportFromFile = true};
		}

		auto Reimport(Durin::DObject&, Durin::FReimportCompletion Completion) const
			-> void override
		{
			if (Completion) Completion({Durin::EReimportResult::Succeeded,
				std::to_string(Priority)});
		}

		auto ReimportFromFiles(Durin::DObject&, std::span<const std::string>,
			Durin::FReimportCompletion Completion) const -> void override
		{
			if (Completion) Completion({Durin::EReimportResult::Succeeded,
				std::to_string(Priority)});
		}

	private:
		int32 Priority = 0;
	};

	using FFactoryCreateNewSignature = Durin::DObject* (Durin::DFactory::*)(
		Durin::DClass*, Durin::DObject*, Durin::FName, Durin::EObjectFlags,
		Durin::DObject*, Durin::FFeedbackContext*, Durin::FName) const;
	using FFactoryCreateFileSignature = Durin::DObject* (Durin::DFactory::*)(
		Durin::DClass*, Durin::DObject*, Durin::FName, Durin::EObjectFlags,
		const Durin::FAssetImportInputs&, const Durin::DObject*, Durin::FFeedbackContext*, bool&) const;

	static_assert(std::is_same_v<
		decltype(&Durin::DFactory::FactoryCreateNew),
		FFactoryCreateNewSignature>);
	static_assert(std::is_same_v<
		decltype(&Durin::DFactory::FactoryCreateFile),
		FFactoryCreateFileSignature>);

	auto InitializeFactoryTestGameThread() -> void
	{
		Durin::Testing::InitializeAssetSystemForTests();
		Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		if (Durin::GIsGameThreadIdInitialized) return;
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}

	auto EnsureAssetToolsTestMount() -> void
	{
		static const bool bMounted = [] {
			const std::filesystem::path Root =
				Durin::Testing::GetTestWorkDirectory() / "AssetTools";
			std::filesystem::create_directories(Root);
			Durin::Testing::RegisterMountPointForTests(
				"/AssetToolsTests/", Root.generic_string() + "/");
			return true;
		}();
		(void)bMounted;
	}

	auto MakeFactory()
		-> DAssetToolsFactoryForTest*
	{
		return Durin::NewObject<DAssetToolsFactoryForTest>(
			Durin::GetTransientPackage(), Durin::NAME_None,
			Durin::EObjectFlags::Transient);
	}

}

TEST(DFactoryTests, FileListKeepsFirstCollisionSuccessAndReturnsNoNullSlots)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Factory = MakeFactory();
	uint32 Calls = 0;
	Factory->OnImport = [&](const auto&) { ++Calls; };
	const std::array<std::string, 2> Files{"ListDuplicate.factorytest", "other/ListDuplicate.factorytest"};
	const auto Objects = IAssetTools::Get().ImportAssets(Files, "/AssetToolsTests", Factory, false);
	ASSERT_EQ(Objects.size(), 1u); EXPECT_NE(Objects.front(), nullptr);
	EXPECT_EQ(Calls, 1u); EXPECT_TRUE(Objects.front()->GetPackage()->IsDirty());
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Objects.front()->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DFactoryTests, FileListMappingsAndFailuresRetainSuccessfulPeers)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Factory = MakeFactory();
	const std::array<std::string, 3> Files{"ListFirst.factorytest", "", "ListLast.factorytest"};
	std::vector<std::pair<std::string,std::string>> Mappings{{Files.back(), "/AssetToolsTests/Mapped"}};
	const auto Objects = IAssetTools::Get().ImportAssets(Files, "/AssetToolsTests", Factory, false, &Mappings);
	ASSERT_EQ(Objects.size(), 2u);
	EXPECT_EQ(Objects[0]->GetObjectPath(), "/AssetToolsTests/ListFirst.ListFirst");
	EXPECT_EQ(Objects[1]->GetObjectPath(), "/AssetToolsTests/Mapped/ListLast.ListLast");
	for (auto* Object : Objects) EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DFactoryTests, FileListRejectsUncatalogedBytes)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	const auto File = Testing::GetTestWorkDirectory() / "AssetTools/ListOccupied.dasset";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::array{std::byte{42}}, File));
	const std::array<std::string, 1> Files{"ListOccupied.factorytest"};
	EXPECT_TRUE(IAssetTools::Get().ImportAssets(Files, "/AssetToolsTests", MakeFactory(), false).empty());
	EXPECT_EQ(std::filesystem::file_size(File), 1u); std::filesystem::remove(File);
}

TEST(DFactoryTests, ExposesAbstractReflectedFactoryContract)
{
	Durin::DClass* FactoryClass = Durin::DFactory::StaticClass();
	ASSERT_NE(FactoryClass, nullptr);
	EXPECT_EQ(FactoryClass->GetSuperClass(), Durin::DObject::StaticClass());
	EXPECT_TRUE(FactoryClass->HasAnyClassFlags(Durin::EClassFlags::Abstract));
}

TEST(DFactoryTests, DiscoversOnlyConcreteFactoryDefaultObjects)
{
	InitializeFactoryTestGameThread();
	for (const Durin::DFactory* Factory :
		Durin::DFactory::GetAvailableFactories())
	{
		ASSERT_NE(Factory, nullptr);
		ASSERT_NE(Factory->GetClass(), nullptr);
		EXPECT_FALSE(Factory->GetClass()->HasAnyClassFlags(
			Durin::EClassFlags::Abstract));
		EXPECT_EQ(Factory->GetClass()->GetDefaultObject(), Factory);
	}
}

TEST(DFactoryTests, RejectsEmptyFactoryLookups)
{
	InitializeFactoryTestGameThread();
	Durin::DFactory::InvalidateFactoryCache();
	EXPECT_EQ(Durin::DFactory::FindFactory(nullptr), nullptr);
	EXPECT_EQ(Durin::DFactory::FindFactoryByExtension({}), nullptr);
	EXPECT_EQ(Durin::DFactory::FindFactoryByExtension("."), nullptr);
	Durin::DFactory::InvalidateFactoryCache();
	EXPECT_EQ(Durin::DFactory::FindFactoryByExtension({}), nullptr);
}

TEST(DFactoryTests, AssetToolsCreatesConcreteAssetsWithoutSpecializedFactory)
{
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/AssetToolsTests/UnsupportedFactoryAsset", Path));
	ASSERT_EQ(Durin::FindPackage(Path.GetView()), nullptr);

	std::string ResultError;
	Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
	});
	auto Result = CreateAssetForTest(Path, Durin::DObject::StaticClass(), nullptr, &ResultFeedback);
	ASSERT_TRUE(Result) << ResultError;
	ASSERT_NE(Result, nullptr);
	ASSERT_NE(Result->GetPackage(), nullptr);
	EXPECT_EQ(Result->GetOuter(), Result->GetPackage());
	EXPECT_EQ(Result->GetPackage()->FindTopLevelAsset(Result->GetFName()), Result);
	EXPECT_TRUE(([&] { std::string Error; return Durin::DPackageTools::UnloadPackages(std::array{Result->GetPackage()}, Error, true) && Error.empty(); }()));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone); // Owner boundary after factory callbacks have returned.
	EXPECT_EQ(Durin::FindPackage(Path.GetView()), nullptr);
}

TEST(DFactoryTests, AssetToolsRequireSourceFilenameBeforeCreatingPackage)
{
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/AssetToolsTests/MissingFactorySource", Path));
	ASSERT_EQ(Durin::FindPackage(Path.GetView()), nullptr);

	std::string ResultError;
	Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
	});
	auto Result = Durin::Testing::ImportFactoryAssetForTest(Path, Durin::DObject::StaticClass(), {}, nullptr, &ResultFeedback);
	EXPECT_FALSE(Result);
	EXPECT_EQ(ResultError, "A source filename is required for import.");
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone); // Owner boundary after factory callbacks have returned.
	EXPECT_EQ(Durin::FindPackage(Path.GetView()), nullptr);
}

TEST(DFactoryTests, MetadataQueriesDoNotInspectObjectsAndCommandsRevalidate)
{
	InitializeFactoryTestGameThread();
	FStandaloneReimportHandlerForTest Handler(100);
	Handler.bSupportsObject = false;
	for (int Frame = 0; Frame < 100; ++Frame)
	{
		const auto Actions = Durin::FReimportManager::QueryReimportActions("MetadataOnlyAsset");
		EXPECT_TRUE(Actions.bSupportsReimport);
		EXPECT_TRUE(Actions.bSupportsReimportFromFile);
	}
	EXPECT_EQ(Handler.ObjectQueryCount, 0);
	EXPECT_FALSE(Durin::FReimportManager::QueryReimportActions("UnknownAsset").bSupportsReimport);
	auto* Object = Durin::NewObject<DFactoryAssetForTest>(
		Durin::GetTransientPackage(), Durin::NAME_None, Durin::EObjectFlags::Transient);
	std::string Error;
	EXPECT_TRUE(Durin::FReimportManager::GetSourceFileDialogs(*Object, Error).empty());
	EXPECT_FALSE(Error.empty());
	Durin::FReimportResult Result;
	Durin::FReimportManager::Reimport(*Object, {.bSave = false},
		[&](Durin::FReimportResult Completed) { Result = std::move(Completed); });
	EXPECT_EQ(Result.Status, Durin::EReimportResult::Failed);
	EXPECT_GT(Handler.ObjectQueryCount, 0);
}

TEST(DFactoryTests, ReimportHandlersRegisterIndependentlyAndUsePriority)
{
	InitializeFactoryTestGameThread();
	auto* Object = Durin::NewObject<DFactoryAssetForTest>(
		Durin::GetTransientPackage(), Durin::NAME_None,
		Durin::EObjectFlags::Transient);

	{
		FStandaloneReimportHandlerForTest LowerPriority(10);
		FStandaloneReimportHandlerForTest HigherPriority(20);
		const Durin::FReimportCapabilities Capabilities =
			Durin::FReimportManager::GetCapabilities(*Object);
		EXPECT_TRUE(Capabilities.bCanReimport);

		std::string Error;
		const auto Dialogs = Durin::FReimportManager::GetSourceFileDialogs(*Object, Error);
		ASSERT_EQ(Dialogs.size(), 1u);
		EXPECT_EQ(Dialogs.front().Title, "20");
		EXPECT_TRUE(Error.empty());

		Durin::FReimportResult Result;
		Durin::FReimportManager::Reimport(*Object, {.bSave = false},
			[&Result](Durin::FReimportResult Completed) {
				Result = std::move(Completed);
			});
		EXPECT_TRUE(Result);
		EXPECT_EQ(Result.Message, "20");
	}

	const Durin::FReimportCapabilities Capabilities =
		Durin::FReimportManager::GetCapabilities(*Object);
	EXPECT_FALSE(Capabilities.bCanReimport);
	EXPECT_FALSE(Capabilities.bCanReimportFromFile);
}

TEST(DFactoryTests, SaveFailureLeavesCreatedPackageAvailableForDiscard)
{
	InitializeFactoryTestGameThread();
	const std::filesystem::path InvalidRoot =
		Durin::Testing::GetTestWorkDirectory() / "AssetToolsSaveFailureRoot";
	Durin::Testing::RegisterMountPointForTests(
		"/AssetToolsSaveFailure/", InvalidRoot.generic_string() + "/");
	Durin::Testing::RemoveTestWorkDirectory(InvalidRoot);
	ASSERT_TRUE(std::filesystem::create_directories(InvalidRoot));
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/AssetToolsSaveFailure/SaveFailure", Path));
	auto* Factory = MakeFactory();
	std::string ResultError;
	Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
	});
	const auto Result = CreateAssetForTest(Path, DFactoryAssetForTest::StaticClass(), Factory, &ResultFeedback);
	ASSERT_TRUE(Result) << ResultError;
	const auto Blocker = InvalidRoot / "SaveFailure.dasset";
	ASSERT_TRUE(std::filesystem::create_directory(Blocker));
	EXPECT_FALSE(Durin::SavePackage(Result->GetPackage()));
	EXPECT_TRUE(std::filesystem::remove(Blocker));
	EXPECT_EQ(Durin::FindResidentPackage(Path), Result->GetPackage());
	EXPECT_TRUE(([&] { std::string Error; return Durin::DPackageTools::UnloadPackages(std::array{Result->GetPackage()}, Error, true) && Error.empty(); }()));
}

TEST(DFactoryTests, SavedFactoryPackageReloadsWithoutDuplicateLivePackage)
{
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/AssetToolsTests/SaveReload", Path));
	auto* Factory = MakeFactory();
	std::string ResultError;
	Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
	});
	const auto Result = CreateAssetForTest(Path, DFactoryAssetForTest::StaticClass(), Factory, &ResultFeedback);
	ASSERT_TRUE(Result);
	EXPECT_TRUE(Result->GetPackage()->IsNewlyCreated());
	ASSERT_TRUE(Durin::SavePackage(Result->GetPackage()));
	EXPECT_FALSE(Result->GetPackage()->IsNewlyCreated());
	EXPECT_EQ(Durin::FindResidentPackage(Path), Result->GetPackage());
	ASSERT_TRUE(Durin::UnloadPackage(Path));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone); // Owner boundary after factory callbacks have returned.
	EXPECT_EQ(Durin::FindPackage(Path.GetView()), nullptr);
	Durin::DObject* Reloaded = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Reloaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Durin::FindPackage(Path.GetView()), Reloaded->GetPackage());
	EXPECT_EQ(Durin::FindResidentPackage(Path), Reloaded->GetPackage());
	EXPECT_TRUE(Durin::UnloadPackage(Path));
}

TEST(DFactoryTests, SaveNotifiesEachSavedPackageAndDuplicateRequiresExplicitSave)
{
	using namespace Durin;
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	FPackagePath SourcePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/OperationSource", SourcePath));
	auto* Created = CreateAssetForTest(SourcePath, DFactoryAssetForTest::StaticClass(), MakeFactory(), &(Durin::FFeedbackContext::Get()));
	ASSERT_NE(Created, nullptr);
	ASSERT_TRUE(SavePackagesForTest({SourcePath}));
	EXPECT_FALSE(Created->GetPackage()->IsDirty());
	auto* Copy = ([&] { Durin::FScopedFeedbackContext Scope(Durin::FFeedbackContext::Get()); auto* Source = Durin::LoadObject(Testing::MakePackageLeafTopLevelAssetPathForTests(SourcePath), nullptr); std::vector<Durin::DObject*> Copies; Durin::ObjectTools::DuplicateObjects(std::span{&Source, 1}, {}, "/AssetToolsTests/", false, &Copies); return Copies.empty() ? nullptr : Copies.front(); }());
	ASSERT_NE(Copy, nullptr);
	EXPECT_TRUE(Copy->GetPackage()->IsDirty());
	const auto CopyPath = Copy->GetPackage()->GetPackagePathIdentity();
	ASSERT_TRUE(SavePackagesForTest({CopyPath}));
	EXPECT_TRUE(UnloadPackage(CopyPath));
	if (FindResidentPackage(SourcePath)) EXPECT_TRUE(UnloadPackage(SourcePath));
	EXPECT_EQ(FindResidentPackage(SourcePath), nullptr);
}

TEST(DFactoryTests, BatchSaveContinuesAfterFailureAndPublishesOnlySavedPackages)
{
	using namespace Durin;
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	std::vector<FPackagePath> Paths;
	std::vector<DPackage*> Packages;
	for (const auto* Name : {"BatchFirst", "BatchBlocked", "BatchLast"})
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::string("/AssetToolsTests/") + Name, Path));
		std::string CreatedError;
		Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
			if (Level >= Durin::ELogLevel::Error) { if (!CreatedError.empty()) CreatedError += "\n"; CreatedError += Message; }
		});
		const auto Created = CreateAssetForTest(Path, DFactoryAssetForTest::StaticClass(), MakeFactory(), &CreatedFeedback);
		ASSERT_TRUE(Created);
		Paths.push_back(Path);
		Packages.push_back(Created->GetPackage());
	}
	const auto Blocker = Testing::GetTestWorkDirectory() / "AssetTools" / "BatchBlocked.dasset";
	ASSERT_TRUE(std::filesystem::create_directory(Blocker));
	std::string ResultError;
	Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
	});
	const auto Result = SavePackagesForTest({Paths[0], Paths[1], Paths[2], Paths[0]}, &ResultFeedback);
	EXPECT_FALSE(Result);
	EXPECT_NE(ResultError.find(Paths[1].ToString()), std::string::npos);
	EXPECT_TRUE(std::filesystem::is_regular_file(Blocker.parent_path() / "BatchFirst.dasset"));
	EXPECT_TRUE(std::filesystem::is_regular_file(Blocker.parent_path() / "BatchLast.dasset"));
	EXPECT_FALSE(Packages[0]->IsDirty());
	EXPECT_TRUE(Packages[1]->IsDirty());
	EXPECT_FALSE(Packages[2]->IsDirty());
	std::string FailedOnlyError;
	Durin::FFeedbackContext FailedOnlyFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!FailedOnlyError.empty()) FailedOnlyError += "\n"; FailedOnlyError += Message; }
	});
	const auto FailedOnly = SavePackagesForTest({Paths[1]}, &FailedOnlyFeedback);
	EXPECT_FALSE(FailedOnly);
	EXPECT_FALSE(std::filesystem::is_regular_file(Blocker));
	std::filesystem::remove(Blocker);
	std::string RetryError;
	Durin::FFeedbackContext RetryFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!RetryError.empty()) RetryError += "\n"; RetryError += Message; }
	});
	const auto Retry = SavePackagesForTest({Paths[1]}, &RetryFeedback);
	EXPECT_TRUE(Retry) << RetryError;
	for (const auto& Path : Paths)
	{
		if (FindResidentPackage(Path)) EXPECT_TRUE(UnloadPackage(Path));
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
	}
}

TEST(DFactoryTests, DuplicateDefaultsToDirtyMemoryAndResolvesItsOwnDestination)
{
	using namespace Durin;
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	FPackagePath SourcePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/LiveDuplicateSource", SourcePath));
	std::string CreatedError;
	Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!CreatedError.empty()) CreatedError += "\n"; CreatedError += Message; }
	});
	const auto Created = CreateAssetForTest(SourcePath, DFactoryAssetForTest::StaticClass(), MakeFactory(), &CreatedFeedback);
	ASSERT_TRUE(Created);
	EXPECT_FALSE(FindPackageExact(SourcePath));
	std::string CopyError;
	Durin::FFeedbackContext CopyFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!CopyError.empty()) CopyError += "\n"; CopyError += Message; }
	});
	const auto Copy = ([&] { Durin::FScopedFeedbackContext Scope(*(&CopyFeedback)); auto* Source = Durin::LoadObject(Testing::MakePackageLeafTopLevelAssetPathForTests(SourcePath), nullptr); std::vector<Durin::DObject*> Copies; Durin::ObjectTools::DuplicateObjects(std::span{&Source, 1}, {}, "/AssetToolsTests/LiveCopies", false, &Copies); return Copies.empty() ? nullptr : Copies.front(); }());
	ASSERT_TRUE(Copy) << CopyError;
	ASSERT_NE(Copy, nullptr);
	EXPECT_NE(Copy, Created);
	const auto Path = Copy->GetPackage()->GetPackagePathIdentity();
	EXPECT_EQ(FindResidentPackage(Path), Copy->GetPackage());
	EXPECT_TRUE(Copy->GetPackage()->IsDirty());
	EXPECT_TRUE(Copy->GetPackage()->IsNewlyCreated());
	const auto Resolved = FMountPaths::ResolveAssetPath(Path.GetView());
	ASSERT_TRUE(Resolved);
	EXPECT_FALSE(std::filesystem::exists(Resolved->PhysicalPath.generic_string() + ".dasset"));
	std::string RepeatedError;
	Durin::FFeedbackContext RepeatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!RepeatedError.empty()) RepeatedError += "\n"; RepeatedError += Message; }
	});
	const auto Repeated = ([&] { Durin::FScopedFeedbackContext Scope(*(&RepeatedFeedback)); auto* Source = Durin::LoadObject(Testing::MakePackageLeafTopLevelAssetPathForTests(SourcePath), nullptr); std::vector<Durin::DObject*> Copies; Durin::ObjectTools::DuplicateObjects(std::span{&Source, 1}, {}, "/AssetToolsTests/LiveCopies", false, &Copies); return Copies.empty() ? nullptr : Copies.front(); }());
	ASSERT_TRUE(Repeated);
	EXPECT_EQ(Repeated->GetPackage()->GetPackagePathIdentity().GetPackageName(), "LiveDuplicateSource1");
	const auto RepeatedPath = Repeated->GetPackage()->GetPackagePathIdentity();
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(RepeatedPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(SourcePath, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DFactoryTests, DuplicateSaveFailureRetainsLiveCopyAndAllowsOrdinarySaveRetry)
{
	using namespace Durin;
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	FPackagePath SourcePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/DuplicateSaveFailureSource", SourcePath));
	std::string CreatedError;
	Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!CreatedError.empty()) CreatedError += "\n"; CreatedError += Message; }
	});
	const auto Created = CreateAssetForTest(SourcePath, DFactoryAssetForTest::StaticClass(), MakeFactory(), &CreatedFeedback);
	ASSERT_TRUE(Created);
	TStrongObjectPtr<DObject> SourceOwner(Created);
	ASSERT_TRUE(SavePackage(Created->GetPackage()));
	{
		auto* Copy = ([&] { Durin::FScopedFeedbackContext Scope(Durin::FFeedbackContext::Get()); auto* Source = Durin::LoadObject(Testing::MakePackageLeafTopLevelAssetPathForTests(SourcePath), nullptr); std::vector<Durin::DObject*> Copies; Durin::ObjectTools::DuplicateObjects(std::span{&Source, 1}, {}, "/AssetToolsTests/FailedCopies", false, &Copies); return Copies.empty() ? nullptr : Copies.front(); }());
		ASSERT_NE(Copy, nullptr);
		FSavePackageResult Saved;
		{
			const auto Name = Copy->GetPackage()->GetPackagePathIdentity().GetPackageName();
			auto Access = FPackageFileAccess::TryReadPackage(
				Testing::GetTestWorkDirectory() / "AssetTools/FailedCopies" / (std::string(Name) + ".dasset"));
			ASSERT_TRUE(Access);
			Saved = SavePackageDetailed(Copy->GetPackage());
		}
		EXPECT_FALSE(Saved);
		EXPECT_EQ(Saved.State, EPackageWriteState::NotCommitted);
		const auto Path = Copy->GetPackage()->GetPackagePathIdentity();
		EXPECT_EQ(FindResidentPackage(Path), Copy->GetPackage());
		EXPECT_TRUE(Copy->GetPackage()->IsDirty());
		EXPECT_EQ(FindResidentPackage(SourcePath), Created->GetPackage());
		auto Retry = SavePackageDetailed(Copy->GetPackage());
		ASSERT_TRUE(Retry) << (Retry.Error ? Retry.Error->ToString() : std::string{});
		EXPECT_FALSE(Copy->GetPackage()->IsDirty());
		EXPECT_TRUE(UnloadPackage(Path));
	}
	SourceOwner.Reset();
	if (FindResidentPackage(SourcePath)) EXPECT_TRUE(UnloadPackage(SourcePath));
	EXPECT_EQ(FindResidentPackage(SourcePath), nullptr);
}

TEST(DFactoryTests, TypedDiagnosticsRetainContextAndMixedReportOrder)
{
	Durin::FFactoryDiagnostics Diagnostics;
	Diagnostics.Report("first");
	std::string Filename = "source.mesh";
	Diagnostics.ReportFailure({.Code = Durin::EFactoryError::ExactClass,
		.ExpectedClass = "StaticMesh", .RequestedClass = "Texture2D", .Filename = Filename});
	Filename.clear();
	Diagnostics.Report("last");
	ASSERT_EQ(Diagnostics.GetEntries().size(), 3u);
	ASSERT_TRUE(Diagnostics.GetEntries()[1].Failure.has_value());
	// Appending diagnostics can reallocate Entries; retain an owned error value.
	const auto Error = *Diagnostics.GetEntries()[1].Failure;
	EXPECT_EQ(Error.Code, Durin::EFactoryError::ExactClass);
	EXPECT_EQ(Error.RequestedClass, "Texture2D");
	EXPECT_EQ(Error.Filename, "source.mesh");
	EXPECT_EQ(Diagnostics.ToString(), "first\n" + Durin::FormatFactoryError(Error) + "\nlast");
	for (size_t Index = 0; Index < 20; ++Index) Diagnostics.ReportFailure(Error);
	EXPECT_EQ(Diagnostics.GetEntries().size(), Durin::FFactoryDiagnostics::MaximumMessageCount);
}

TEST(DFactoryTests, ReimportSaveFailurePreservesImportResultAndCompletesOnce)
{
	InitializeFactoryTestGameThread();
	FStandaloneReimportHandlerForTest Handler(100);
	auto* Object = Durin::NewObject<DFactoryAssetForTest>(
		Durin::GetTransientPackage(), Durin::NAME_None, Durin::EObjectFlags::Transient);
	Durin::FReimportResult Result;
	int CompletionCount = 0;
	Durin::FReimportManager::Reimport(*Object, {.bSave = true},
		[&](Durin::FReimportResult Completed) {
			++CompletionCount;
			Result = std::move(Completed);
		});
	EXPECT_EQ(CompletionCount, 1);
	EXPECT_TRUE(Result);
	EXPECT_EQ(Result.Status, Durin::EReimportResult::Succeeded);
	EXPECT_EQ(Result.Message, "100");
	EXPECT_FALSE(Result.FactoryCause);
	ASSERT_TRUE(Result.SaveResult);
	EXPECT_FALSE(*Result.SaveResult);
	EXPECT_TRUE(Result.SaveResult->Error && Result.SaveResult->Error->Is(Durin::AssetWriteErrors::InvalidPath));
}

TEST(DFactoryTests, ReimportWithoutSaveHasNoPersistenceResult)
{
	InitializeFactoryTestGameThread();
	FStandaloneReimportHandlerForTest Handler(100);
	auto* Object = Durin::NewObject<DFactoryAssetForTest>(Durin::GetTransientPackage(), Durin::NAME_None, Durin::EObjectFlags::Transient);
	Durin::FReimportResult Result;
	Durin::FReimportManager::Reimport(*Object, {.bSave = false},
		[&](Durin::FReimportResult Completed) { Result = std::move(Completed); });
	EXPECT_TRUE(Result);
	EXPECT_EQ(Result.Message, "100");
	EXPECT_FALSE(Result.SaveResult);
}

TEST(DFactoryTests, SuccessfulReimportSaveReportsOwnedPersistenceResult)
{
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	FStandaloneReimportHandlerForTest Handler(100);
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/AssetToolsTests/ReimportSavedResult", Path));
	std::string CreatedError;
	Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!CreatedError.empty()) CreatedError += "\n"; CreatedError += Message; }
	});
	const auto Created = CreateAssetForTest(Path, DFactoryAssetForTest::StaticClass(), MakeFactory(), &CreatedFeedback);
	ASSERT_TRUE(Created) << CreatedError;
	Durin::FReimportResult Result;
	Durin::FReimportManager::Reimport(*Created, {.bSave = true},
		[&](Durin::FReimportResult Completed) { Result = std::move(Completed); });
	EXPECT_TRUE(Result);
	EXPECT_EQ(Result.Message, "100");
	ASSERT_TRUE(Result.SaveResult);
	EXPECT_TRUE(*Result.SaveResult) << (Result.SaveResult->Error ? Result.SaveResult->Error->ToString() : std::string{});
	EXPECT_FALSE(Result.FactoryCause);
	EXPECT_FALSE(Created->GetPackage()->IsDirty());
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
}

TEST(DFactoryTests, ReimportReportsWriteFailureSeparatelyFromImportSuccess)
{
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	FStandaloneReimportHandlerForTest Handler(100);
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/AssetToolsTests/ReimportWriteResult", Path));
	std::string CreatedError;
	Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!CreatedError.empty()) CreatedError += "\n"; CreatedError += Message; }
	});
	const auto Created = CreateAssetForTest(Path, DFactoryAssetForTest::StaticClass(), MakeFactory(), &CreatedFeedback);
	ASSERT_TRUE(Created) << CreatedError;
	Durin::FReimportResult Result;
	{
		auto Access = Durin::FPackageFileAccess::TryReadPackage(Durin::Testing::GetTestWorkDirectory() / "AssetTools/ReimportWriteResult.dasset");
		ASSERT_TRUE(Access);
		Durin::FReimportManager::Reimport(*Created, {.bSave = true},
			[&](Durin::FReimportResult Completed) { Result = std::move(Completed); });
	}
	EXPECT_TRUE(Result);
	EXPECT_EQ(Result.Message, "100");
	ASSERT_TRUE(Result.SaveResult);
	EXPECT_FALSE(*Result.SaveResult);
	EXPECT_EQ(Result.SaveResult->State, Durin::EPackageWriteState::NotCommitted);
	EXPECT_FALSE(Result.FactoryCause);
	ASSERT_TRUE(Durin::SavePackage(Created->GetPackage()));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
}

TEST(DFactoryTests, CreationUsesConfiguredOrDefaultFactoryAndRoutesCallingContext)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Factory = MakeFactory();
	auto* Created = IAssetTools::Get().CreateAsset("CallingContext", "/AssetToolsTests", nullptr, Factory, FName("Creator"));
	ASSERT_NE(Created, nullptr);
	const auto* Asset = Cast<DFactoryAssetForTest>(Created);
	ASSERT_TRUE(Asset);
	EXPECT_FALSE(Asset->bCreatedByDefaultFactory);
	EXPECT_EQ(Asset->CreationContext, FName("Creator"));
	const auto CreationFlags = EObjectFlags::Public | EObjectFlags::Standalone | EObjectFlags::Transactional;
	EXPECT_EQ(Created->GetObjectFlags() & CreationFlags, CreationFlags);
	const std::array Classes{DAssetToolsFactoryForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	DFactory::InvalidateFactoryCache();
	auto* Default = Cast<DAssetToolsFactoryForTest>(Classes[0]->GetDefaultObject());
	ASSERT_NE(Default, nullptr);
	auto* Other = Cast<DFactoryAssetForTest>(IAssetTools::Get().CreateAsset(
		"DefaultFactory", "/AssetToolsTests", DFactoryAssetForTest::StaticClass(), nullptr));
	ASSERT_NE(Other, nullptr);
	EXPECT_TRUE(Other->bCreatedByDefaultFactory);
	const auto CreatedPath = Created->GetPackage()->GetPackagePathIdentity();
	const auto OtherPath = Other->GetPackage()->GetPackagePathIdentity();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(CreatedPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(OtherPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DFactoryTests, OverwriteRejectsUnclaimedOwnersAndReplacesUnprotectedAsset)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Factory = MakeFactory();
	auto* Original = IAssetTools::Get().CreateAsset("Overwrite", "/AssetToolsTests", nullptr, Factory);
	ASSERT_NE(Original, nullptr);
	const auto Path = Original->GetPackage()->GetPackagePathIdentity();
	{
		TStrongObjectPtr<DObject> Protected(Original);
		EXPECT_EQ(IAssetTools::Get().CreateAsset("Overwrite", "/AssetToolsTests", nullptr, Factory, {}, true), nullptr);
		EXPECT_EQ(Protected.Get(), Original);
	}
	auto* Replacement = IAssetTools::Get().CreateAsset("Overwrite", "/AssetToolsTests", nullptr, Factory, {}, true);
	ASSERT_NE(Replacement, nullptr);
	EXPECT_NE(Replacement, Original);
	EXPECT_EQ(FindResidentPackage(Path), Replacement->GetPackage());
	EXPECT_TRUE(Replacement->GetPackage()->IsDirty());
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DFactoryTests, UniqueNamingUsesNumericSuffixesAndExplicitDuplicateRejectsCollision)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Source = IAssetTools::Get().CreateAsset("Numeric007", "/AssetToolsTests", DFactoryAssetForTest::StaticClass(), nullptr);
	ASSERT_NE(Source, nullptr);
	std::string Package, Name;
	IAssetTools::Get().CreateUniqueAssetName("/AssetToolsTests/Numeric007", {}, Package, Name);
	EXPECT_EQ(Name, "Numeric008");
	auto* Copy = IAssetTools::Get().DuplicateAsset(Name, "/AssetToolsTests", Source);
	ASSERT_NE(Copy, nullptr);
	EXPECT_TRUE(Copy->GetPackage()->IsDirty());
	EXPECT_EQ(IAssetTools::Get().DuplicateAsset(Name, "/AssetToolsTests", Source), nullptr);
	IAssetTools::Get().CreateUniqueAssetName("/AssetToolsTests/123", {}, Package, Name);
	EXPECT_EQ(Name, "123_2");
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Copy->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Source->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DFactoryTests, SaveFilteringAndPromptDecisionsDoNotConfuseDeclineWithCancellation)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	EXPECT_TRUE(DEditorLoadingAndSavingUtils::SavePackages({}, true));
	auto* Asset = IAssetTools::Get().CreateAsset("PromptSave", "/AssetToolsTests", DFactoryAssetForTest::StaticClass(), nullptr);
	ASSERT_NE(Asset, nullptr);
	auto* Package = Asset->GetPackage();
	const auto Path = Package->GetPackagePathIdentity();
	FEditorFileUtils::FPromptForCheckoutAndSaveParams Params;
	Params.bPromptToSave = true;
	FEditorFileUtils::SetSavePrompt([](auto, const auto&) { return FEditorFileUtils::PR_Declined; });
	EXPECT_EQ(FEditorFileUtils::PromptForCheckoutAndSave(std::span{&Package, 1}, Params), FEditorFileUtils::PR_Declined);
	EXPECT_TRUE(Package->IsDirty());
	Params.bCanBeDeclined = false;
	EXPECT_EQ(FEditorFileUtils::PromptForCheckoutAndSave(std::span{&Package, 1}, Params), FEditorFileUtils::PR_Cancelled);
	FEditorFileUtils::SetSavePrompt({});
	EXPECT_EQ(FEditorFileUtils::PromptForCheckoutAndSave(std::span{&Package, 1}, Params), FEditorFileUtils::PR_Cancelled);
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(std::span{&Package, 1}, true));
	auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "AssetTools/PromptSave.dasset");
	ASSERT_TRUE(Access);
	EXPECT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(std::span{&Package, 1}, true));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DFactoryTests, DirtyPackageTransitionGateDistinguishesDeclineCancelAndWriteFailure)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/GateMap", Path));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Map));
	auto* Content = IAssetTools::Get().CreateAsset("GateContent", "/AssetToolsTests", DFactoryAssetForTest::StaticClass(), nullptr);
	ASSERT_NE(Content, nullptr);
	auto* MapPackage = Map->GetPackage();
	MapPackage->MarkDirty();
	struct FResetPrompt { ~FResetPrompt() { FEditorFileUtils::SetSavePrompt({}); } } ResetPrompt;
	bool Maps = false, Assets = false;
	int Prompts = 0;
	auto Decision = FEditorFileUtils::PR_Declined;
	FEditorFileUtils::SetSavePrompt([&](auto Packages, const auto& Params) {
		++Prompts;
		EXPECT_TRUE(Params.bPromptToSave);
		EXPECT_EQ(std::ranges::contains(Packages, MapPackage), Maps);
		EXPECT_EQ(std::ranges::contains(Packages, Content->GetPackage()), Assets);
		return Decision;
	});
	EXPECT_TRUE(FEditorFileUtils::SaveDirtyPackages(true, false, false));
	EXPECT_EQ(Prompts, 0);
	Assets = true;
	EXPECT_TRUE(FEditorFileUtils::SaveDirtyPackages(true, false, true));
	Maps = true;
	Decision = FEditorFileUtils::PR_Cancelled;
	EXPECT_FALSE(FEditorFileUtils::SaveDirtyPackages(true, true, true));
	EXPECT_EQ(Prompts, 2);
	EXPECT_TRUE(MapPackage->IsDirty());
	EXPECT_TRUE(Content->GetPackage()->IsDirty());
	Assets = false;
	Decision = FEditorFileUtils::PR_Success;
	{
		auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "AssetTools/GateMap.dmap");
		ASSERT_TRUE(Access);
		EXPECT_FALSE(FEditorFileUtils::SaveDirtyPackages(true, true, false));
	}
	EXPECT_TRUE(MapPackage->IsDirty());
	EXPECT_TRUE(FEditorFileUtils::SaveDirtyPackages(false, true, false));
	EXPECT_EQ(Prompts, 3);
	EXPECT_FALSE(MapPackage->IsDirty());
	EXPECT_TRUE(Content->GetPackage()->IsDirty());
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Content->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DFactoryTests, SavingPartiallyResidentPackageRestoresMissingExports)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Asset = IAssetTools::Get().CreateAsset("PartialSave", "/AssetToolsTests", DFactoryAssetForTest::StaticClass(), nullptr);
	ASSERT_NE(Asset, nullptr);
	auto* Package = Asset->GetPackage();
	const auto Path = Package->GetPackagePathIdentity();
	{
		TStrongObjectPtr<DObject> Kept(Asset);
		ASSERT_NE(NewObject<DFactoryAssetForTest>(Package, "Sibling", EObjectFlags::Public), nullptr);
		ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackage(Package).Succeeded());
		CollectGarbage(EObjectFlags::NoFlags);
		ASSERT_FALSE(Package->IsFullyLoaded());
		Package->MarkDirty();
		ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(std::span{&Package, 1}, true));
		EXPECT_TRUE(Package->IsFullyLoaded());
		EXPECT_EQ(Package->FindTopLevelAsset("PartialSave"), Asset);
		EXPECT_NE(Package->FindTopLevelAsset("Sibling"), nullptr);
	}
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DFactoryTests, SaveFailurePromptRetriesSkipsCancelsAndRejectsNestedPrompts)
{
	using namespace Durin;
	using Files = FEditorFileUtils;
	using Action = Files::ESaveFailureAction;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	std::vector<DPackage*> Packages;
	for (const auto* Name : {"RetryFirst", "SkipSecond", "CancelThird", "Independent"})
	{
		auto* Asset = IAssetTools::Get().CreateAsset(Name, "/AssetToolsTests", DFactoryAssetForTest::StaticClass(), nullptr);
		ASSERT_NE(Asset, nullptr);
		Packages.push_back(Asset->GetPackage());
	}
	struct FResetPrompt { ~FResetPrompt() { Files::SetSavePrompt({}); } } ResetPrompt;
	std::vector<DPackage*> Failed{Packages.back()};
	const auto Root = Testing::GetTestWorkDirectory() / "AssetTools";
	auto First = FPackageFileAccess::TryReadPackage(Root / "RetryFirst.dasset");
	auto Second = FPackageFileAccess::TryReadPackage(Root / "SkipSecond.dasset");
	auto Third = FPackageFileAccess::TryReadPackage(Root / "CancelThird.dasset");
	ASSERT_TRUE(First && Second && Third);
	int Decisions = 0;
	Files::SetSavePrompt([&](auto Selected, const auto&) {
		EXPECT_EQ(Selected.size(), 4u);
		EXPECT_EQ(Files::PromptForCheckoutAndSave(Selected, {.bPromptToSave = true}), Files::PR_Cancelled);
		return Files::PR_Success;
	}, [&](std::string_view Error) {
		EXPECT_FALSE(Error.empty());
		if (++Decisions == 1) { First.reset(); return Action::Retry; }
		return Decisions == 2 ? Action::Continue : Action::Cancel;
	});
	EXPECT_EQ(Files::PromptForCheckoutAndSave(Packages, {.bPromptToSave = true, .OutFailedPackages = &Failed}),
		Files::PR_Cancelled);
	Second.reset();
	Third.reset();
	EXPECT_EQ(Decisions, 3);
	EXPECT_EQ(Failed, (std::vector{Packages[1], Packages[2]}));
	EXPECT_FALSE(Packages[0]->IsDirty());
	EXPECT_EQ(Packages.back()->IsDirty(), !std::filesystem::exists(Root / "Independent.dasset"));
	ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(Packages, true));
	EXPECT_EQ(Decisions, 3);
	for (auto* Package : Packages)
		EXPECT_TRUE(Testing::EnsurePackageNotResident(Package->GetPackagePathIdentity()));
}

TEST(DFactoryTests, ReloadModesPreserveDirtyStateUnlessExplicitlyAccepted)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Asset = IAssetTools::Get().CreateAsset("ReloadMode", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Asset, nullptr);
	auto* Package = Asset->GetPackage();
	const auto Path = Package->GetPackagePathIdentity();
	ASSERT_TRUE(SavePackage(Package));
	Package->MarkDirty();
	std::string Error;
	EXPECT_FALSE(DPackageTools::ReloadPackages(std::span{&Package, 1}, Error, EReloadPackagesInteractionMode::AssumeNegative));
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(DPackageTools::ReloadPackages(std::span{&Package, 1}, Error));
	EXPECT_TRUE(DPackageTools::ReloadPackages(std::span{&Package, 1}, Error, EReloadPackagesInteractionMode::AssumePositive)) << Error;
	EXPECT_NE(FindResidentPackage(Path), Package);
	EXPECT_FALSE(FindResidentPackage(Path)->IsDirty());
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DFactoryTests, SavedOverwritePublishesMemoryBeforeExplicitPersistenceAndPreservesSiblings)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Original = IAssetTools::Get().CreateAsset("SavedOverwrite", "/AssetToolsTests", DFactoryAssetForTest::StaticClass(), nullptr);
	ASSERT_NE(Original, nullptr);
	auto* Package = Original->GetPackage();
	ASSERT_NE(NewObject<DObject>(Package, FName("Sibling"), EObjectFlags::Public), nullptr);
	const auto Path = Package->GetPackagePathIdentity();
	ASSERT_TRUE(SavePackage(Package));
	const auto Physical = Testing::GetTestWorkDirectory() / "AssetTools/SavedOverwrite.dasset";
	const auto Before = FFileHelper::LoadFileToArray(Physical);
	ASSERT_TRUE(Before);
	auto* Replacement = IAssetTools::Get().CreateAsset("SavedOverwrite", "/AssetToolsTests", DFactoryAssetForTest::StaticClass(), nullptr, {}, true);
	ASSERT_NE(Replacement, nullptr);
	EXPECT_NE(Replacement, Original);
	EXPECT_FALSE(Replacement->GetPackage()->IsNewlyCreated());
	EXPECT_TRUE(Replacement->GetPackage()->IsDirty());
	ASSERT_NE(Replacement->GetPackage()->FindTopLevelAsset(FName("Sibling")), nullptr);
	const auto Unchanged = FFileHelper::LoadFileToArray(Physical);
	ASSERT_TRUE(Unchanged);
	EXPECT_EQ(*Unchanged, *Before);
	ASSERT_TRUE(SavePackage(Replacement->GetPackage()));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto* Reloaded = LoadPackage(Path);
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_NE(Reloaded->FindTopLevelAsset(FName("Sibling")), nullptr);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DAssetRenameTests, DirtyUnsavedRenamePreservesObjectAndDoesNotLeaveAnUnneededAlias)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameNewSource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	TStrongObjectPtr<DObject> Owner(Object);
	const auto OldPackage = Object->GetPackage()->GetPackagePathIdentity();
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenameNewTarget"};
	int Events = 0;
	const auto Handle = OnAssetRenamed().AddLambda([&](const FAssetData& Data, const FSoftObjectPath& Old) {
		++Events; EXPECT_EQ(Data.AssetPath.ToString(), "/AssetToolsTests/RenameNewTarget.RenameNewTarget"); EXPECT_EQ(Old.GetPackagePath(), OldPackage);
	});
	EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	OnAssetRenamed().Remove(Handle);
	EXPECT_EQ(Events, 1);
	EXPECT_EQ(Object, Owner.Get());
	EXPECT_EQ(Object->GetObjectPath(), "/AssetToolsTests/RenameNewTarget.RenameNewTarget");
	EXPECT_EQ(FindResidentPackage(OldPackage), nullptr);
	const auto Target = Object->GetPackage()->GetPackagePathIdentity();
	Owner.Reset();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Target, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, UnsavedRenameRepairsDirtyOnlyOwnerAndKeepsOldPathResolvable)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("LiveSource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"LiveOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Object, nullptr);
	ASSERT_NE(Ref, nullptr);
	FSoftObjectPath Old;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Old));
	Ref->Soft = Old;
	ASSERT_TRUE(Ref->GetPackage()->IsDirty());
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "LiveTarget"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath().ToString(), Object->GetObjectPath());
	EXPECT_EQ(LoadObject(Old, nullptr), Object);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Ref->GetPackage()->GetPackagePathIdentity()));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Old.GetPackagePath()));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity()));
}

TEST(DAssetRenameTests, SelectedExportMovesWithoutItsSiblingAndSavedAliasesResolveAfterUnload)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameSelected", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	auto* SourcePackage = Object->GetPackage();
	auto* Sibling = NewObject<DMaterial>(SourcePackage, FName("UntouchedSibling"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Sibling, nullptr);
	ASSERT_TRUE(SavePackage(SourcePackage));
	FSoftObjectPath Old; ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Old));
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenameExtracted"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(Sibling->GetPackage(), SourcePackage);
	EXPECT_EQ(Sibling->GetName(), "UntouchedSibling");
	EXPECT_NE(Object->GetPackage(), SourcePackage);
	const auto Target = Object->GetPackage()->GetPackagePathIdentity();
	EXPECT_TRUE(Cast<DAssetRedirector>(SourcePackage->FindTopLevelAsset(FName("RenameSelected"))));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Old.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Target, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_NE(LoadObject(Old, nullptr), nullptr);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Old.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Target, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, ExplicitObjectIdentityAndCaseOnlyChangesPreserveLiveOwners)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameExplicit", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/RenameExplicitNonLeaf.IndependentName", New));
	const FAssetRenameData Rename{Old, New};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(Object->GetObjectPath(), New.ToString());
	FSoftObjectPath Case; ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/renameexplicitnonleaf.independentname", Case));
	const FAssetRenameData CaseRename{New, Case};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&CaseRename, 1}));
	EXPECT_EQ(Object->GetObjectPath(), "/AssetToolsTests/renameexplicitnonleaf.independentname");
	EXPECT_EQ(Object->GetPackage()->GetName(), "/AssetToolsTests/renameexplicitnonleaf");
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, BatchPersistsSharedReferencerOnceAfterBothMoves)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* First = IAssetTools::Get().CreateAsset("RenameBatchFirst", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Second = IAssetTools::Get().CreateAsset("BatchSecond", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("BatchOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_TRUE(First && Second && Ref);
	FSoftObjectPath Old, Owner;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Second->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Ref->GetObjectPath(), Owner));
	Ref->Hard = First;
	Ref->Soft = Old;
	ASSERT_TRUE(SavePackage(First->GetPackage()));
	ASSERT_TRUE(SavePackage(Second->GetPackage()));
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	const std::array Renames{
		FAssetRenameData{TWeakObjectPtr<DObject>(First), "/AssetToolsTests", "BatchFirstMoved"},
		FAssetRenameData{TWeakObjectPtr<DObject>(Second), "/AssetToolsTests", "BatchSecondMoved"}};
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Ref->GetPackage());
	Testing::FScopedPackageNotificationCount FirstAlias(OnPackageSaved(), First->GetPackage());
	const auto Handle = OnAssetRenamed().AddLambda([&](const FAssetData&, const FSoftObjectPath&) {
		EXPECT_EQ(FirstAlias.Count, 0);
		EXPECT_EQ(Saved.Count, 0);
	});
	const bool Renamed = IAssetTools::Get().RenameAssets(Renames);
	OnAssetRenamed().Remove(Handle);
	ASSERT_TRUE(Renamed);
	EXPECT_EQ(FirstAlias.Count, 1);
	EXPECT_EQ(Saved.Count, 1);
	const auto NewPath = Second->GetObjectPath();
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Owner.GetPackagePath()));
	auto* Reloaded = LoadObject<DAssetRenameReferencesForTest>(Owner);
	ASSERT_NE(Reloaded, nullptr);
	ASSERT_NE(Reloaded->Hard.Get(), nullptr);
	EXPECT_EQ(Reloaded->Hard.Get()->GetName(), "BatchFirstMoved");
	EXPECT_EQ(Reloaded->Soft.ToSoftObjectPath().ToString(), NewPath);
}

TEST(DAssetRenameTests, DestinationFailureDoesNotPreventLaterItemsAndRetryDoesNotRepeatIdentityEvents)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* First = IAssetTools::Get().CreateAsset("RenameBlockedSource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Blocker = IAssetTools::Get().CreateAsset("RenameOccupied", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Second = IAssetTools::Get().CreateAsset("RenamePeerSource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_TRUE(First && Blocker && Second);
	const std::array Renames{
		FAssetRenameData{TWeakObjectPtr<DObject>(First), "/AssetToolsTests", "RenameOccupied"},
		FAssetRenameData{TWeakObjectPtr<DObject>(Second), "/AssetToolsTests", "RenamePeerTarget"}};
	EXPECT_FALSE(IAssetTools::Get().RenameAssets(Renames));
	EXPECT_EQ(First->GetName(), "RenameBlockedSource");
	EXPECT_EQ(Second->GetName(), "RenamePeerTarget");
	int Events = 0, PostEvents = 0;
	const auto PostHandle = IAssetTools::Get().OnAssetPostRename().AddLambda([&](std::span<const FAssetRenameData>) { ++PostEvents; });
	const auto Handle = OnAssetRenamed().AddLambda([&](const FAssetData&, const FSoftObjectPath&) { ++Events; });
	EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Renames[1], 1}));
	OnAssetRenamed().Remove(Handle);
	IAssetTools::Get().OnAssetPostRename().Remove(PostHandle);
	EXPECT_EQ(Events, 0); EXPECT_EQ(PostEvents, 0);
	for (auto* Object : {First, Blocker, Second}) EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, FailedPersistenceRetainsUnsavedValuesAndIdentityForOrdinaryRetry)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameFaultSource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenameFaultTarget"};
	int IdentityEvents = 0, PostEvents = 0, Errors = 0;
	const auto IdentityHandle = OnAssetRenamed().AddLambda([&](const auto&, const auto&) { ++IdentityEvents; });
	const auto PostHandle = IAssetTools::Get().OnAssetPostRename().AddLambda([&](auto) { ++PostEvents; });
	FFeedbackContext Feedback({}, [&](ELogLevel Level, std::string_view) { Errors += Level >= ELogLevel::Error; });
	{
		FScopedFeedbackContext Scope(Feedback);
		auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "AssetTools/RenameFaultTarget.dasset");
		ASSERT_TRUE(Access);
		EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
		EXPECT_EQ(IdentityEvents, 1); EXPECT_EQ(PostEvents, 1);
		EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	}
	EXPECT_GE(Errors, 2);
	EXPECT_EQ(Object->GetName(), "RenameFaultTarget");
	EXPECT_TRUE(Object->GetPackage()->IsDirty());
	EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(IdentityEvents, 1); EXPECT_EQ(PostEvents, 1);
	OnAssetRenamed().Remove(IdentityHandle);
	IAssetTools::Get().OnAssetPostRename().Remove(PostHandle);
	FPackagePath Alias; ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/RenameFaultSource", Alias));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Alias, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, DirtyLoadedHardAndSoftReferencersRetainValuesAndSubobjectSuffixes)
{
	using namespace Durin;

	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameReferenced", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	auto* Child = NewObject<DObject>(Object, FName("Child"));
	ASSERT_NE(Child, nullptr);
	TStrongObjectPtr<DObject> ChildOwner(Child);
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("RenameReferencer", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Ref, nullptr);
	FSoftObjectPath OldChild; ASSERT_TRUE(FSoftObjectPath::TryCreate(Child->GetObjectPath(), OldChild));
	Ref->Hard = Child; Ref->Soft = OldChild; Ref->Value = 123;
	ASSERT_TRUE(SavePackage(Object->GetPackage())); ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	Ref->Value = 456; Ref->MarkPackageDirty();
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenamedReferenced"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(Ref->Hard.Get(), Child);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath().ToString(), Child->GetObjectPath());
	EXPECT_EQ(Ref->Value, 456);
	FSoftObjectPath RefPath; ASSERT_TRUE(FSoftObjectPath::TryCreate(Ref->GetObjectPath(), RefPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(RefPath.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	auto* Reopened = Cast<DAssetRenameReferencesForTest>(LoadObject(RefPath, nullptr));
	ASSERT_NE(Reopened, nullptr); EXPECT_EQ(Reopened->Value, 456); EXPECT_EQ(Reopened->Hard.Get(), Child);
	FPackagePath Alias; ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/RenameReferenced", Alias));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(RefPath.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Alias, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ChildOwner.Reset();
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, FailedAliasSaveDoesNotBlockReferencesToCommittedDestination)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Target = IAssetTools::Get().CreateAsset("BlockedAlias", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"BlockedAliasOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_TRUE(Target && Ref);
	auto* Source = Target->GetPackage();
	FSoftObjectPath Old, Owner;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Target->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Ref->GetObjectPath(), Owner));
	Ref->Soft = Old;
	ASSERT_TRUE(SavePackage(Source));
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	const FAssetRenameData Move{TWeakObjectPtr<DObject>(Target), "/AssetToolsTests", "CommittedAliasTarget"};
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Ref->GetPackage());
	{
		auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "AssetTools/BlockedAlias.dasset");
		ASSERT_TRUE(Access);
		EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Move, 1}));
		EXPECT_TRUE(Source->IsDirty());
		EXPECT_FALSE(Target->GetPackage()->IsDirty());
		EXPECT_EQ(Saved.Count, 1);
	}
	const auto New = Target->GetObjectPath();
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Move, 1}));
	ASSERT_FALSE(Source->IsDirty());
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Owner.GetPackagePath()));
	auto* Reloaded = LoadObject<DAssetRenameReferencesForTest>(Owner);
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Reloaded->Soft.ToSoftObjectPath().ToString(), New);
}

TEST(DAssetRenameTests, LaterSoftRepairSeesPathsWrittenByEarlierItem)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"ChainedRepairOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Ref, nullptr);
	FSoftObjectPath Old, Intermediate, Final;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/ChainStart.ChainStart", Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/ChainMiddle.ChainMiddle", Intermediate));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/ChainEnd.ChainEnd", Final));
	Ref->Soft = Old;
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Ref->GetPackage());
	const std::array Batch{FAssetRenameData{Old, Intermediate, true}, FAssetRenameData{Intermediate, Final, true}};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(Batch));
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath(), Final);
	EXPECT_EQ(Saved.Count, 1);
}

TEST(DAssetRenameTests, EarlierMoveRemainsAReferencerAtItsNewLocation)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Target = IAssetTools::Get().CreateAsset("LaterTarget", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"EarlierOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_TRUE(Target && Ref);
	FSoftObjectPath Old;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Target->GetObjectPath(), Old));
	Ref->Soft = Old;
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	const std::array Batch{
		FAssetRenameData{TWeakObjectPtr<DObject>(Ref), "/AssetToolsTests", "EarlierOwnerMoved"},
		FAssetRenameData{TWeakObjectPtr<DObject>(Target), "/AssetToolsTests", "LaterTargetMoved"}};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(Batch));
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath().ToString(), Target->GetObjectPath());
	EXPECT_FALSE(Ref->GetPackage()->IsDirty());
}

TEST(DAssetRenameTests, MixedBatchLoadsSharedMapBeforeFirstMoveAndRepairsBothPaths)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Target = IAssetTools::Get().CreateAsset("SharedMapTarget", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Target, nullptr);
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	FSoftObjectPath Old, New, Former;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Target->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/NewMapTarget.NewMapTarget", New));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/FormerMapTarget.FormerMapTarget", Former));
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/BatchRepairMap", Path));
	DAssetRenameReferencesForTest* First = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, First));
	auto* Package = First->GetPackage();
	ASSERT_NE(NewObject<DWorld>(Package, "World", EObjectFlags::Public), nullptr);
	auto* Second = NewObject<DAssetRenameReferencesForTest>(Package, "Other", EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Second, nullptr);
	First->Soft = Old;
	Second->Soft = Former;
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const std::array Batch{FAssetRenameData{Old, New}, FAssetRenameData{Former, New, true}};
	bool LoadedAtMove = false;
	const auto Handle = OnAssetRenamed().AddLambda([&](const FAssetData&, const FSoftObjectPath&) {
		LoadedAtMove = FindResidentPackage(Path) != nullptr;
	});
	const bool Moved = IAssetTools::Get().RenameAssets(Batch);
	OnAssetRenamed().Remove(Handle);
	ASSERT_TRUE(Moved);
	EXPECT_TRUE(LoadedAtMove);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	First = LoadObject<DAssetRenameReferencesForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(First, nullptr);
	Second = Cast<DAssetRenameReferencesForTest>(First->GetPackage()->FindTopLevelAsset(FName("Other")));
	ASSERT_NE(Second, nullptr);
	EXPECT_EQ(First->Soft.ToSoftObjectPath(), New);
	EXPECT_EQ(Second->Soft.ToSoftObjectPath(), New);
}

TEST(DAssetRenameTests, RenameDefersUnloadedMapUntilFixupAndRepairsOtherPackages)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Target = IAssetTools::Get().CreateAsset("MapMesh", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Target, nullptr);
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Target->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/MovedMapMesh.MovedMapMesh", New));

	FPackagePath MapPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/DeferredMap", MapPath));
	DWorld* World = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(MapPath, World));
	auto* Ref = NewObject<DAssetRenameReferencesForTest>(World->GetPackage(), "Refs", EObjectFlags::Public);
	ASSERT_NE(Ref, nullptr);
	Ref->Hard = Target;
	Ref->Soft = Old;
	ASSERT_TRUE(SavePackage(World->GetPackage()));
	const auto File = FindPackageExact(MapPath)->PhysicalPath;
	const auto Before = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Before);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MapPath));

	auto* Other = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"OtherMapMeshOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Other, nullptr);
	Other->Soft = Old;
	ASSERT_TRUE(SavePackage(Other->GetPackage()));
	const FAssetRenameData Rename{Old, New};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(FindResidentPackage(MapPath), nullptr);
	const auto After = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(After);
	EXPECT_EQ(*After, *Before);
	EXPECT_EQ(Other->Soft.ToSoftObjectPath(), New);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Other->GetPackage()->GetPackagePathIdentity()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Old.GetPackagePath()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(New.GetPackagePath()));

	auto* Map = LoadPackage(MapPath);
	ASSERT_NE(Map, nullptr);
	Ref = Cast<DAssetRenameReferencesForTest>(Map->FindTopLevelAsset(FName("Refs")));
	ASSERT_NE(Ref, nullptr);
	ASSERT_NE(Ref->Hard.Get(), nullptr);
	EXPECT_EQ(Ref->Hard->GetObjectPath(), New.ToString());
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath(), Old);
	EXPECT_EQ(Ref->Soft.LoadSynchronous(), Ref->Hard.Get());
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MapPath));

	auto* OldPackage = LoadPackage(Old.GetPackagePath());
	ASSERT_NE(OldPackage, nullptr);
	auto* Alias = Cast<DAssetRedirector>(OldPackage->FindTopLevelAsset(Old.GetAssetPath().GetAssetName()));
	ASSERT_NE(Alias, nullptr);
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_FALSE(FindPackageExact(Old.GetPackagePath()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MapPath));
	Map = LoadPackage(MapPath);
	ASSERT_NE(Map, nullptr);
	Ref = Cast<DAssetRenameReferencesForTest>(Map->FindTopLevelAsset(FName("Refs")));
	ASSERT_NE(Ref, nullptr);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath(), New);
	ASSERT_NE(Ref->Hard.Get(), nullptr);
	EXPECT_EQ(Ref->Hard->GetObjectPath(), New.ToString());
	EXPECT_TRUE(Testing::EnsurePackageNotResident(MapPath));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(New.GetPackagePath()));
}

TEST(DAssetRenameTests, SoftOnlyAndCaseOnlyLoadMapsAndRenamePreservesDirtyMapEdits)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Target = IAssetTools::Get().CreateAsset("MapTarget", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Target, nullptr);
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	FSoftObjectPath Old, Original, Recased;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/FormerTarget.FormerTarget", Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Target->GetObjectPath(), Original));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/MapTarget.maptarget", Recased));

	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetToolsTests/EditedMap", Path));
	DAssetRenameReferencesForTest* Ref = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Ref));
	ASSERT_NE(NewObject<DWorld>(Ref->GetPackage(), "World", EObjectFlags::Public), nullptr);
	Ref->Soft = Old;
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));

	const auto RefPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	const FAssetRenameData Repair{Old, Original, true};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Repair, 1}));
	ASSERT_NE(FindResidentPackage(Path), nullptr);
	Ref = LoadObject<DAssetRenameReferencesForTest>(RefPath);
	ASSERT_NE(Ref, nullptr);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath(), Original);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));

	const FAssetRenameData CaseRename{Original, Recased};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&CaseRename, 1}));
	ASSERT_NE(FindResidentPackage(Path), nullptr);
	Ref = LoadObject<DAssetRenameReferencesForTest>(RefPath);
	ASSERT_NE(Ref, nullptr);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath().ToString(), Recased.ToString());

	Ref->Value = 42;
	Ref->MarkPackageDirty();
	FSoftObjectPath New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/FinalTarget.FinalTarget", New));
	const FAssetRenameData Rename{Recased, New};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	Ref = LoadObject<DAssetRenameReferencesForTest>(RefPath);
	ASSERT_NE(Ref, nullptr);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath(), New);
	EXPECT_EQ(Ref->Value, 42);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Original.GetPackagePath()));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(New.GetPackagePath()));
}

TEST(DAssetRenameTests, SoftOnlySubobjectRepairDoesNotMoveTheAsset)
{
	using namespace Durin;

	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("RenameSoftOnly", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Object, nullptr);
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/RenameSoftOnly.RenameSoftOnly:Before", Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/RenameSoftOnly.RenameSoftOnly:After", New));
	Object->Soft = Old;
	const FAssetRenameData Repair{Old, New, true};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Repair, 1}));
	EXPECT_EQ(Object->Soft.ToSoftObjectPath(), New);
	EXPECT_EQ(Object->GetName(), "RenameSoftOnly");
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, SoftOnlySkipsHardOnlyLoadsButRepairsMixedAndDirtyOwners)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Target = IAssetTools::Get().CreateAsset("SoftFilterTarget", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Target, nullptr);
	TStrongObjectPtr<DObject> Root(Target);
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	const auto TargetPath = Target->GetPackage()->GetPackagePathIdentity();
	const auto Old = Testing::MakePackageLeafAssetObjectPathForTests(TargetPath);
	FSoftObjectPath New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/SoftFilterNew.SoftFilterNew", New));

	auto* Class = DAssetRenameReferencesForTest::StaticClass();
	auto* HardOnly = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("HardOnlyOwner", "/AssetToolsTests", Class, nullptr));
	ASSERT_NE(HardOnly, nullptr);
	HardOnly->Hard = Target;
	const auto HardPath = HardOnly->GetPackage()->GetPackagePathIdentity();
	ASSERT_TRUE(SavePackage(HardOnly->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(HardPath));

	auto* Mixed = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("MixedOwner", "/AssetToolsTests", Class, nullptr));
	ASSERT_NE(Mixed, nullptr);
	Mixed->Hard = Target;
	Mixed->Soft = Old;
	const auto MixedPath = Mixed->GetPackage()->GetPackagePathIdentity();
	ASSERT_TRUE(SavePackage(Mixed->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MixedPath));

	auto* Dirty = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("DirtySoftOwner", "/AssetToolsTests", Class, nullptr));
	ASSERT_NE(Dirty, nullptr);
	Dirty->Hard = Target;
	const auto DirtyPath = Dirty->GetPackage()->GetPackagePathIdentity();
	ASSERT_TRUE(SavePackage(Dirty->GetPackage()));
	Dirty->Soft = Old;
	Dirty->MarkPackageDirty();

	const FAssetRenameData Repair{Old, New, true};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Repair, 1}));
	EXPECT_EQ(FindResidentPackage(HardPath), nullptr);
	auto* MixedPackage = FindResidentPackage(MixedPath);
	ASSERT_NE(MixedPackage, nullptr);
	Mixed = Cast<DAssetRenameReferencesForTest>(MixedPackage->FindTopLevelAsset(MixedPath.GetPackageName()));
	ASSERT_NE(Mixed, nullptr);
	EXPECT_EQ(Mixed->Soft.ToSoftObjectPath(), New);
	EXPECT_EQ(Mixed->Hard.Get(), Target);
	EXPECT_EQ(Dirty->Soft.ToSoftObjectPath(), New);
	EXPECT_EQ(Dirty->Hard.Get(), Target);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(MixedPath));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(DirtyPath));
	Root.Reset();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(TargetPath));
}

TEST(DAssetRenameTests, SoftOnlyRepairSucceedsWhenItsFollowUpSaveFails)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("RenameSoftSaveFault", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Object, nullptr);
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/RenameSoftSaveFault.RenameSoftSaveFault:Before", Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/RenameSoftSaveFault.RenameSoftSaveFault:After", New));
	Object->Soft = Old;
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	int Errors = 0;
	FFeedbackContext Feedback({}, [&](ELogLevel Level, std::string_view) { Errors += Level >= ELogLevel::Error; });
	const FAssetRenameData Repair{Old, New, true};
	{
		FScopedFeedbackContext Scope(Feedback);
		auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "AssetTools/RenameSoftSaveFault.dasset");
		ASSERT_TRUE(Access);
		EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Repair, 1}));
	}
	EXPECT_GT(Errors, 0);
	EXPECT_EQ(Object->Soft.ToSoftObjectPath(), New);
	EXPECT_EQ(Object->GetName(), "RenameSoftSaveFault");
	EXPECT_TRUE(Object->GetPackage()->IsDirty());
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, MixedPackageFixupKeepsThenDeletesOnlyTheSelectedRedirector)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameFixup", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	auto* OldPackage = Object->GetPackage();
	auto* Sibling = NewObject<DMaterial>(OldPackage, FName("FixupSibling"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_TRUE(SavePackage(OldPackage));
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenameFixupTarget"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	auto* Alias = Cast<DAssetRedirector>(OldPackage->FindTopLevelAsset(FName("RenameFixup")));
	ASSERT_NE(Alias, nullptr);
	const std::array Aliases{Alias, Alias};
	IAssetTools::Get().FixupReferencers(Aliases, false, ERedirectFixupMode::LeaveFixedUpRedirectors);
	EXPECT_EQ(OldPackage->FindTopLevelAsset(FName("RenameFixup")), Alias);
	{
		TStrongObjectPtr<DObject> ExternalOwner(Alias);
		IAssetTools::Get().FixupReferencers(Aliases);
		EXPECT_EQ(OldPackage->FindTopLevelAsset(FName("RenameFixup")), Alias);
	}
	IAssetTools::Get().FixupReferencers(Aliases);
	EXPECT_EQ(OldPackage->FindTopLevelAsset(FName("RenameFixup")), nullptr);
	EXPECT_EQ(OldPackage->FindTopLevelAsset(FName("FixupSibling")), Sibling);
	const auto OldPath = OldPackage->GetPackagePathIdentity(), NewPath = Object->GetPackage()->GetPackagePathIdentity();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(OldPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(NewPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	auto* Reopened = LoadPackage(OldPath);
	ASSERT_NE(Reopened, nullptr);
	EXPECT_EQ(Reopened->FindTopLevelAsset(FName("RenameFixup")), nullptr);
	EXPECT_NE(Reopened->FindTopLevelAsset(FName("FixupSibling")), nullptr);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(OldPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, WritableMountMoveAndReadOnlyRejectionUseTheSameLiveObject)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	const auto Root = Testing::GetTestWorkDirectory() / "RenameMounts";
	std::filesystem::create_directories(Root / "Writable"); std::filesystem::create_directories(Root / "ReadOnly");
	Testing::RegisterMountPointForTests("/RenameWritable/", (Root / "Writable").generic_string() + "/");
	Testing::RegisterMountPointForTests("/RenameReadOnly/", (Root / "ReadOnly").generic_string() + "/", true, false);
	auto* Object = IAssetTools::Get().CreateAsset("RenameMountSource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	const FAssetRenameData ReadOnly{TWeakObjectPtr<DObject>(Object), "/RenameReadOnly", "Blocked"};
	EXPECT_FALSE(IAssetTools::Get().RenameAssets(std::span{&ReadOnly, 1}));
	EXPECT_EQ(Object->GetObjectPath(), "/AssetToolsTests/RenameMountSource.RenameMountSource");
	const FAssetRenameData Writable{TWeakObjectPtr<DObject>(Object), "/RenameWritable", "Moved"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Writable, 1}));
	EXPECT_EQ(Object->GetObjectPath(), "/RenameWritable/Moved.Moved");
	EXPECT_EQ(Object->GetPackage()->GetName(), "/RenameWritable/Moved");
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, SamePackageRenameWritesObjectAndAliasOnce)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameWithin", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/RenameWithin.NewName", New));
	const FAssetRenameData Rename{Old, New};
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Object->GetPackage());
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(Saved.Count, 1);
	const auto Entry = FindPackageExact(Old.GetPackagePath());
	ASSERT_TRUE(Entry);
	EXPECT_EQ(Entry->TopLevelAssets.size(), 2u);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Old.GetPackagePath()));
}

TEST(DAssetRenameTests, RepeatingCommittedRenameDoesNotRewritePackageOrAlias)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameLagSource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr); ASSERT_TRUE(SavePackage(Object->GetPackage()));
	const auto Old = Object->GetPackage()->GetPackagePathIdentity();
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenameLagTarget"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	const auto New = Object->GetPackage()->GetPackagePathIdentity();
	Testing::FScopedPackageNotificationCount TargetSaved(OnPackageSaved(), Object->GetPackage());
	auto* Alias = FindResidentPackage(Old);
	ASSERT_NE(Alias, nullptr);
	Testing::FScopedPackageNotificationCount AliasSaved(OnPackageSaved(), Alias);
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(TargetSaved.Count, 0);
	EXPECT_EQ(AliasSaved.Count, 0);
	EXPECT_FALSE(IsAssetRegistryProjectionFenced(New));
	EXPECT_EQ(LoadObject(Testing::MakePackageLeafTopLevelAssetPathForTests(Old), nullptr), Object);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Old, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(New, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, FixupSavesDirtyHardReferencersBeforeDeletingPureAliases)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameHardSource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("RenameHardRef", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_TRUE(Object && Ref); Ref->Hard = Object;
	ASSERT_TRUE(SavePackage(Object->GetPackage())); ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	const auto Old = Object->GetPackage()->GetPackagePathIdentity();
	Ref->Value = 789; Ref->MarkPackageDirty();
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenameHardTarget"};
	auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "AssetTools/RenameHardRef.dasset");
	ASSERT_TRUE(Access);
	EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	ASSERT_TRUE(Ref->GetPackage()->IsDirty());
	auto* Alias = Cast<DAssetRedirector>(FindResidentPackage(Old)->FindTopLevelAsset(FName("RenameHardSource")));
	ASSERT_NE(Alias, nullptr);
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	Access.reset();
	EXPECT_EQ(FindResidentPackage(Old)->FindTopLevelAsset(FName("RenameHardSource")), Alias);
	EXPECT_TRUE(Ref->GetPackage()->IsDirty());
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_EQ(Ref->Value, 789); EXPECT_EQ(Ref->Hard.Get(), Object);
	EXPECT_FALSE(FindPackageExact(Old));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Ref->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, SavedUnloadedExplicitRenamePreservesTheOldAlias)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameUnloaded", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr); ASSERT_TRUE(SavePackage(Object->GetPackage()));
	FSoftObjectPath Old, New; ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/RenameUnloadedTarget.OtherName", New));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Old.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	const FAssetRenameData Rename{Old, New};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	auto* Renamed = LoadObject(New, nullptr);
	ASSERT_NE(Renamed, nullptr);
	EXPECT_EQ(LoadObject(Old, nullptr), Renamed);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Old.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(New.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, PreparationRevalidatesSavedBytesWithoutReplacingExternalEdits)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Object = IAssetTools::Get().CreateAsset("RenameStaleFile", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr); ASSERT_TRUE(SavePackage(Object->GetPackage()));
	const auto File = FMountPaths::ResolveAssetPath(Object->GetPackage()->GetPackagePath())->PhysicalPath.generic_string() + ".dasset";
	const auto Before = FFileHelper::LoadFileToArray(File); ASSERT_TRUE(Before);
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenameStaleTarget"};
	std::ofstream(File, std::ios::binary | std::ios::app).put('x');
	EXPECT_FALSE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(Object->GetName(), "RenameStaleFile");
	const auto After = FFileHelper::LoadFileToArray(File); ASSERT_TRUE(After); EXPECT_EQ(After->size(), Before->size() + 1);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Before, File));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, DiagnosticReentryRejectsWithoutRecursiveFeedbackOrMutation)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Source = IAssetTools::Get().CreateAsset("RenameReentrySource", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	auto* Target = IAssetTools::Get().CreateAsset("RenameReentryTarget", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_TRUE(Source && Target);
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Source), "/AssetToolsTests", "RenameReentryTarget"};
	int Reports = 0;
	FFeedbackContext Feedback({}, [&](ELogLevel Level, std::string_view) {
		if (Level < ELogLevel::Error) return;
		++Reports; EXPECT_FALSE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	});
	{ FScopedFeedbackContext Scope(Feedback); EXPECT_FALSE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1})); }
	EXPECT_EQ(Reports, 1); EXPECT_EQ(Source->GetName(), "RenameReentrySource");
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Source->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Target->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, SharedAliasPackageWaitsForBothDestinationsAcrossRetries)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* First = IAssetTools::Get().CreateAsset("RetryPair", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(First, nullptr);
	auto* Package = First->GetPackage();
	auto* Second = NewObject<DMaterial>(Package, FName("Other"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Second, nullptr);
	ASSERT_TRUE(SavePackage(Package));
	const std::array Renames{FAssetRenameData{TWeakObjectPtr<DObject>(First), "/AssetToolsTests", "RetryPairFirst"},
		FAssetRenameData{TWeakObjectPtr<DObject>(Second), "/AssetToolsTests", "RetryPairSecond"}};
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	{
		auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "AssetTools/RetryPairSecond.dasset");
		ASSERT_TRUE(Access);
		EXPECT_TRUE(IAssetTools::Get().RenameAssets(Renames));
		EXPECT_FALSE(First->GetPackage()->IsDirty());
		EXPECT_TRUE(Second->GetPackage()->IsDirty());
		EXPECT_EQ(Saved.Count, 0);
		EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Renames[0], 1}));
		EXPECT_EQ(Saved.Count, 0);
	}
	EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Renames[1], 1}));
	EXPECT_EQ(Saved.Count, 1);
	EXPECT_FALSE(Package->IsDirty());
}

TEST(DAssetRenameTests, AliasOnlyPackagesWithDifferentTargetsFixSelectedExportsIndependently)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* First = IAssetTools::Get().CreateAsset("RenameAliasPair", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(First, nullptr);
	auto* Package = First->GetPackage(); const auto Old = Package->GetPackagePathIdentity();
	auto* Second = NewObject<DMaterial>(Package, FName("Second"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Second, nullptr); ASSERT_TRUE(SavePackage(Package));
	const std::array Renames{FAssetRenameData{TWeakObjectPtr<DObject>(First), "/AssetToolsTests", "AliasPairFirst"},
		FAssetRenameData{TWeakObjectPtr<DObject>(Second), "/AssetToolsTests", "AliasPairSecond"}};
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(Renames));
	EXPECT_EQ(Saved.Count, 1);
	auto* FirstAlias = Cast<DAssetRedirector>(Package->FindTopLevelAsset(FName("RenameAliasPair")));
	auto* SecondAlias = Cast<DAssetRedirector>(Package->FindTopLevelAsset(FName("Second")));
	ASSERT_TRUE(FirstAlias && SecondAlias);
	IAssetTools::Get().FixupReferencers(std::span{&FirstAlias, 1});
	EXPECT_EQ(Package->FindTopLevelAsset(FName("RenameAliasPair")), nullptr);
	EXPECT_EQ(Package->FindTopLevelAsset(FName("Second")), SecondAlias);
	IAssetTools::Get().FixupReferencers(std::span{&SecondAlias, 1});
	EXPECT_FALSE(FindPackageExact(Old));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(First->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Second->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetRenameTests, MixedTargetSkipsCleanSiblingOnlySavesDuringRenameAndFixup)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Target = IAssetTools::Get().CreateAsset("MixedSaveTarget", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Target, nullptr);
	auto* Package = Target->GetPackage();
	auto* Sibling = NewObject<DMaterial>(Package, "Sibling", EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Sibling, nullptr);
	ASSERT_TRUE(SavePackage(Package));
	FSoftObjectPath Old, Stable;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Target->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Sibling->GetObjectPath(), Stable));

	auto* Class = DAssetRenameReferencesForTest::StaticClass();
	auto* Clean = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("SiblingOnly", "/AssetToolsTests", Class, nullptr));
	auto* Mixed = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("SiblingAndHard", "/AssetToolsTests", Class, nullptr));
	auto* Dirty = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("EditedSibling", "/AssetToolsTests", Class, nullptr));
	ASSERT_TRUE(Clean && Mixed && Dirty);
	Clean->Soft = Stable;
	Mixed->Hard = Target;
	Mixed->Soft = Stable;
	Dirty->Soft = Old;
	ASSERT_TRUE(SavePackage(Clean->GetPackage()));
	ASSERT_TRUE(SavePackage(Mixed->GetPackage()));
	ASSERT_TRUE(SavePackage(Dirty->GetPackage()));
	Dirty->Soft = Stable;
	Dirty->MarkPackageDirty();
	Testing::FScopedPackageNotificationCount CleanSaves(OnPackageSaved(), Clean->GetPackage());
	Testing::FScopedPackageNotificationCount MixedSaves(OnPackageSaved(), Mixed->GetPackage());
	Testing::FScopedPackageNotificationCount EditedSaves(OnPackageSaved(), Dirty->GetPackage());
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Target), "/AssetToolsTests", "MixedSaveMoved"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	EXPECT_EQ(CleanSaves.Count, 0);
	EXPECT_EQ(MixedSaves.Count, 1);
	EXPECT_EQ(EditedSaves.Count, 1);
	EXPECT_FALSE(Dirty->GetPackage()->IsDirty());

	auto* Alias = Cast<DAssetRedirector>(Package->FindTopLevelAsset(Old.GetAssetPath().GetAssetName()));
	ASSERT_NE(Alias, nullptr);
	Dirty->GetPackage()->SetCanonicalResaveRecommended(true);
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_FALSE(Package->FindTopLevelAsset(Old.GetAssetPath().GetAssetName()));
	EXPECT_EQ(CleanSaves.Count, 0);
	EXPECT_EQ(MixedSaves.Count, 1);
	EXPECT_EQ(EditedSaves.Count, 2);
	EXPECT_EQ(Clean->Soft.ToSoftObjectPath(), Stable);
	const auto MixedPath = Mixed->GetPackage()->GetPackagePathIdentity();
	const auto EditedPath = Dirty->GetPackage()->GetPackagePathIdentity();
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Clean->GetPackage()->GetPackagePathIdentity()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MixedPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(EditedPath));
	Mixed = LoadObject<DAssetRenameReferencesForTest>(Testing::MakePackageLeafAssetObjectPathForTests(MixedPath));
	Dirty = LoadObject<DAssetRenameReferencesForTest>(Testing::MakePackageLeafAssetObjectPathForTests(EditedPath));
	ASSERT_TRUE(Mixed && Dirty);
	EXPECT_EQ(Mixed->Hard.Get(), Target);
	EXPECT_EQ(Dirty->Soft.ToSoftObjectPath(), Stable);
}

TEST(DAssetRenameTests, SoftOnlySkipsIdenticalTextButPersistsCaseChanges)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Owner = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"SamePathOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Owner, nullptr);
	FSoftObjectPath Old, Recased;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/SoftItem.SoftItem", Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/AssetToolsTests/SoftItem.softitem", Recased));
	Owner->Soft = Old;
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	Testing::FScopedPackageNotificationCount Saves(OnPackageSaved(), Owner->GetPackage());
	const FAssetRenameData Same{Old, Old, true};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Same, 1}));
	EXPECT_EQ(Saves.Count, 0);
	const FAssetRenameData Change{Old, Recased, true};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Change, 1}));
	EXPECT_EQ(Saves.Count, 1);
	EXPECT_EQ(Owner->Soft.ToSoftObjectPath().ToString(), Recased.ToString());
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Owner->GetPackage()->GetPackagePathIdentity()));
}

TEST(DAssetRenameTests, MixedPackageAliasSurvivesReadOnlyPersistentSoftReferencers)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	const auto Root = Testing::GetTestWorkDirectory() / "ReadOnlyRenameRef"; std::filesystem::create_directories(Root);
	Testing::RegisterMountPointForTests("/RenameRORef/", Root.generic_string() + "/");
	auto* Object = IAssetTools::Get().CreateAsset("RenameKeptAlias", "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr); auto* Package = Object->GetPackage();
	auto* Sibling = NewObject<DMaterial>(Package, FName("StableSibling"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Sibling, nullptr); ASSERT_TRUE(SavePackage(Package));
	FSoftObjectPath Old; ASSERT_TRUE(FSoftObjectPath::TryCreate(Object->GetObjectPath(), Old));
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", "RenameKeptTarget"};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset("ReadOnlyRef", "/RenameRORef", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Ref, nullptr); Ref->Soft = Old; ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	const auto File = FindPackageExact(Ref->GetPackage()->GetPackagePathIdentity())->PhysicalPath;
	const auto Before = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Before);
	Testing::RegisterMountPointForTests("/RenameRORef/", Root.generic_string() + "/", true, false);
	auto* Alias = Cast<DAssetRedirector>(Package->FindTopLevelAsset(FName("RenameKeptAlias"))); ASSERT_NE(Alias, nullptr);
	std::string Report;
	FFeedbackContext Feedback({}, [&](ELogLevel, std::string_view Message) { Report.append(Message); });
	{ FScopedFeedbackContext Scope(Feedback); IAssetTools::Get().FixupReferencers(std::span{&Alias, 1}); }
	EXPECT_NE(Report.find(Ref->GetPackage()->GetPackagePath()), std::string::npos);
	EXPECT_NE(Report.find(Old.ToString()), std::string::npos);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath(), Old);
	EXPECT_FALSE(Ref->GetPackage()->IsDirty());
	const auto After = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(After);
	EXPECT_EQ(*After, *Before);
	EXPECT_EQ(Package->FindTopLevelAsset(FName("RenameKeptAlias")), Alias);
	EXPECT_EQ(Package->FindTopLevelAsset(FName("StableSibling")), Sibling);
	Testing::RegisterMountPointForTests("/RenameRORef/", Root.generic_string() + "/");
	// A read-only reference to the sibling does not veto removing this alias.
	FSoftObjectPath SiblingPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Sibling->GetObjectPath(), SiblingPath));
	Ref->Soft = SiblingPath;
	Ref->MarkPackageDirty();
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	Testing::RegisterMountPointForTests("/RenameRORef/", Root.generic_string() + "/", true, false);
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_EQ(Package->FindTopLevelAsset(FName("RenameKeptAlias")), nullptr);
	EXPECT_EQ(Package->FindTopLevelAsset(FName("StableSibling")), Sibling);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath(), SiblingPath);
	EXPECT_FALSE(Ref->GetPackage()->IsDirty());
	Testing::RegisterMountPointForTests("/RenameRORef/", Root.generic_string() + "/");
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Ref->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Old.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Object->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

namespace
{
	auto CreateSavedAliasForRenameTest(const std::string& Name) -> Durin::DAssetRedirector*
	{
		using namespace Durin;
		auto* Object = IAssetTools::Get().CreateAsset(Name, "/AssetToolsTests", DMaterial::StaticClass(), nullptr);
		if (!Object || !SavePackage(Object->GetPackage())) return nullptr;
		const auto Old = Object->GetPackage()->GetPackagePathIdentity();
		const FAssetRenameData Move{TWeakObjectPtr<DObject>(Object), "/AssetToolsTests", Name + "Moved"};
		if (!IAssetTools::Get().RenameAssets(std::span{&Move, 1})) return nullptr;
		auto* Package = FindResidentPackage(Old);
		return Package ? Cast<DAssetRedirector>(Package->FindTopLevelAsset(FName(Name))) : nullptr;
	}
}

TEST(DAssetRenameTests, FixupRetainsAliasWhenPublicationCallbackFencesSavedReferencer)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Alias = CreateSavedAliasForRenameTest("CallbackAlias");
	ASSERT_NE(Alias, nullptr);
	const auto Old = Alias->GetPackage()->GetPackagePathIdentity();
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"CallbackOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Ref, nullptr);
	Ref->Soft = Testing::MakePackageLeafAssetObjectPathForTests(Old);
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	const auto Path = Ref->GetPackage()->GetPackagePathIdentity();
	const auto Handle = OnAssetCatalogChanged().AddLambda([&](const FContentChangeBatch&) {
		if (Ref->Soft.ToSoftObjectPath().GetPackagePath() != Old)
			FenceAssetRegistryProjection(std::array{Path});
	});
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	OnAssetCatalogChanged().Remove(Handle);
	EXPECT_TRUE(IsAssetRegistryProjectionFenced(Path));
	ClearAssetRegistryProjectionFence(std::array{Path});
	ASSERT_TRUE(FindPackageExact(Old));
	EXPECT_FALSE(Ref->GetPackage()->IsDirty());
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_FALSE(FindPackageExact(Old));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DAssetRenameTests, FixupDoesNotOverwriteExternallyModifiedReferencer)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Alias = CreateSavedAliasForRenameTest("StaleRefAlias");
	ASSERT_NE(Alias, nullptr);
	const auto Old = Alias->GetPackage()->GetPackagePathIdentity();
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"StaleRefOwner", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Ref, nullptr);
	Ref->Soft = Testing::MakePackageLeafAssetObjectPathForTests(Old);
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	const auto Path = Ref->GetPackage()->GetPackagePathIdentity();
	const auto File = FindPackageExact(Path)->PhysicalPath;
	const auto Before = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Before);
	std::ofstream(File, std::ios::binary | std::ios::app).put('x');
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	const auto After = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Before, File));
	ASSERT_TRUE(After);
	EXPECT_EQ(After->size(), Before->size() + 1);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath().GetPackagePath(), Old);
	EXPECT_FALSE(Ref->GetPackage()->IsDirty());
	ASSERT_TRUE(FindPackageExact(Old));
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_FALSE(FindPackageExact(Old));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DAssetRenameTests, FixupReplacesLoadedHardAliasAndRetriesAfterPartialSave)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Alias = CreateSavedAliasForRenameTest("LiveHardAlias");
	ASSERT_NE(Alias, nullptr);
	const auto Old = Alias->GetPackage()->GetPackagePathIdentity();
	auto* Destination = Alias->GetDestinationObject();
	std::vector<TStrongObjectPtr<DAssetRenameReferencesForTest>> Owners;
	for (const auto* Name : {"FirstHardOwner", "SecondHardOwner", "LiveOnlyHardOwner"})
	{
		auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
			Name, "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
		ASSERT_NE(Ref, nullptr);
		Owners.emplace_back(Ref);
		if (Owners.size() == 3) ASSERT_TRUE(SavePackage(Ref->GetPackage()));
		Ref->Hard = Alias;
		Ref->GetPackage()->MarkDirty();
		if (Owners.size() != 3) ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	}
	const auto Second = Owners[1]->GetPackage()->GetPackagePathIdentity();
	{
		auto Lock = FPackageFileAccess::TryReadPackage(FindPackageExact(Second)->PhysicalPath);
		ASSERT_TRUE(Lock);
		IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	}
	ASSERT_TRUE(FindPackageExact(Old));
	EXPECT_EQ(Owners[0]->Hard.Get(), Destination);
	EXPECT_EQ(Owners[1]->Hard.Get(), Destination);
	EXPECT_EQ(Owners[2]->Hard.Get(), Destination);
	EXPECT_FALSE(Owners[0]->GetPackage()->IsDirty());
	EXPECT_TRUE(Owners[1]->GetPackage()->IsDirty());
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_FALSE(FindPackageExact(Old));
	EXPECT_FALSE(Owners[1]->GetPackage()->IsDirty());
	Owners.clear();
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Second));
	auto* Loaded = LoadObject<DAssetRenameReferencesForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Second));
	ASSERT_NE(Loaded, nullptr);
	ASSERT_NE(Loaded->Hard.Get(), nullptr);
	EXPECT_EQ(Loaded->Hard->GetName(), "LiveHardAliasMoved");
}

TEST(DAssetRenameTests, FixupReopensReadOnlyAliasBeforeRetryingRemoval)
{
	using namespace Durin;
	InitializeFactoryTestGameThread();
	EnsureAssetToolsTestMount();
	auto* Alias = CreateSavedAliasForRenameTest("ReadOnlyFixupAlias");
	ASSERT_NE(Alias, nullptr);
	const auto Path = Alias->GetPackage()->GetPackagePathIdentity();
	const auto File = FindPackageExact(Path)->PhysicalPath;
	const auto Permissions = std::filesystem::status(File).permissions();
	std::filesystem::permissions(File, std::filesystem::perms::owner_read);
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	std::filesystem::permissions(File, Permissions);
	ASSERT_NE(FindPackageExact(Path), nullptr);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto* Reopened = LoadPackage(Path);
	ASSERT_NE(Reopened, nullptr);
	Alias = Cast<DAssetRedirector>(Reopened->FindTopLevelAsset(Path.GetPackageName()));
	ASSERT_NE(Alias, nullptr);
	ASSERT_NE(Alias->GetDestinationObject(), nullptr);
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_EQ(FindPackageExact(Path), nullptr);
	EXPECT_FALSE(std::filesystem::exists(File));
}

TEST(DAssetRenameTests, FixupRetainsPinnedRedirectorAndDeletesIndependentSelection)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	std::vector<DAssetRedirector*> Selection;
	std::vector<FPackagePath> Paths;
	for (const std::string Name : {"FixupPinnedSource", "FixupSharedSource", "FixupIndependentSource"})
	{
		auto* Alias = CreateSavedAliasForRenameTest(Name);
		ASSERT_NE(Alias, nullptr);
		Paths.push_back(Alias->GetPackage()->GetPackagePathIdentity());
		Selection.push_back(Alias);
	}

	// Two selected aliases share persisted referencers in the same package.
	auto* First = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"SharedFixupRefs", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(First, nullptr);
	auto* Second = NewObject<DAssetRenameReferencesForTest>(First->GetPackage(), FName("OtherRef"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Second, nullptr);
	FSoftObjectPath FirstPath, SecondPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Selection[0]->GetObjectPath(), FirstPath));
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Selection[1]->GetObjectPath(), SecondPath));
	First->Soft = FirstPath;
	Second->Soft = SecondPath;
	ASSERT_TRUE(SavePackage(First->GetPackage()));
	TStrongObjectPtr<DObject> Pin(Selection.front());
	std::string Report;
	FFeedbackContext Feedback({}, [&](ELogLevel, std::string_view Message) { Report.append(Message); });
	{ FScopedFeedbackContext Scope(Feedback); IAssetTools::Get().FixupReferencers(Selection); }
	EXPECT_NE(Report.find(Paths.front().ToString()), std::string::npos);
	ASSERT_NE(FindPackageExact(Paths.front()), nullptr);
	EXPECT_NE(FindPackageExact(Paths[1]), nullptr);
	EXPECT_EQ(FindPackageExact(Paths.back()), nullptr);
	Pin.Reset();
	IAssetTools::Get().FixupReferencers(std::span{Selection.data(), 1});
	EXPECT_EQ(FindPackageExact(Paths.front()), nullptr);
}

TEST(DAssetRenameTests, FixupAttributesFailedReferencerSaveAndContinuesIndependentSelection)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	std::vector<DAssetRedirector*> Aliases;
	std::vector<FPackagePath> Paths;
	for (const std::string Name : {"SaveFailedAlias", "SaveIndependentAlias"})
	{
		auto* Alias = CreateSavedAliasForRenameTest(Name);
		ASSERT_NE(Alias, nullptr);
		Paths.push_back(Alias->GetPackage()->GetPackagePathIdentity());
		Aliases.push_back(Alias);
	}
	auto* Ref = Cast<DAssetRenameReferencesForTest>(IAssetTools::Get().CreateAsset(
		"FailingFixupReferencer", "/AssetToolsTests", DAssetRenameReferencesForTest::StaticClass(), nullptr));
	ASSERT_NE(Ref, nullptr);
	TStrongObjectPtr<DObject> RefOwner(Ref);
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Aliases[0]->GetObjectPath(), Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Aliases[0]->GetDestinationObject()->GetObjectPath(), New));
	Ref->Soft = Old;
	ASSERT_TRUE(SavePackage(Ref->GetPackage()));
	const auto File = FindPackageExact(Ref->GetPackage()->GetPackagePathIdentity())->PhysicalPath;
	const auto Before = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Before);

	std::string Report;
	FFeedbackContext Feedback({}, [&](ELogLevel, std::string_view Message) { Report.append(Message); });
	{
		FScopedFeedbackContext Scope(Feedback);
		auto Access = FPackageFileAccess::TryReadPackage(File);
		ASSERT_TRUE(Access);
		IAssetTools::Get().FixupReferencers(Aliases);
	}
	EXPECT_NE(Report.find(Ref->GetPackage()->GetPackagePath()), std::string::npos);
	EXPECT_NE(Report.find(Old.ToString()), std::string::npos);
	EXPECT_EQ(Ref->Soft.ToSoftObjectPath(), New);
	EXPECT_TRUE(Ref->GetPackage()->IsDirty());
	const auto After = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(After);
	EXPECT_EQ(*After, *Before);
	EXPECT_NE(FindPackageExact(Paths[0]), nullptr);
	EXPECT_EQ(FindPackageExact(Paths[1]), nullptr);
	// The independent group's unload may have collected the first group's live alias.
	auto* Package = LoadPackage(Paths[0]);
	ASSERT_NE(Package, nullptr);
	auto* Retry = Cast<DAssetRedirector>(Package->FindTopLevelAsset(FName("SaveFailedAlias")));
	ASSERT_NE(Retry, nullptr);
	IAssetTools::Get().FixupReferencers(std::span{&Retry, 1});
	EXPECT_EQ(FindPackageExact(Paths[0]), nullptr);
	EXPECT_FALSE(Ref->GetPackage()->IsDirty());
}

TEST(DAssetImportTaskTests, DefaultsAndManagedInputsAndOutputsSurviveCollection)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
	EXPECT_FALSE(Task->Inputs.bReplaceExisting); EXPECT_FALSE(Task->Inputs.bReplaceExistingSettings);
	EXPECT_FALSE(Task->Inputs.bSave); EXPECT_FALSE(Task->Inputs.bAsync);
	EXPECT_TRUE(Task->Inputs.Filename.empty()); EXPECT_TRUE(Task->Inputs.DestinationPath.empty()); EXPECT_TRUE(Task->Inputs.DestinationName.empty());
	EXPECT_FALSE(Task->Inputs.Factory); EXPECT_FALSE(Task->Inputs.Options);
	EXPECT_TRUE(Task->GetObjects().empty()); EXPECT_TRUE(Task->ImportedObjectPaths.empty());
	EXPECT_TRUE(Task->IsAsyncImportComplete());
	auto* Factory = MakeFactory();
	Task->Inputs.Factory = Factory;
	Task->Inputs.Options = NewObject<DFactoryAssetForTest>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient);
	const FObjectKey FactoryKey(Factory), OptionsKey(Task->Inputs.Options.Get());
	const auto CountTasks = [] {
		return GDObjectArray.GetObjectsOfClass(DAssetImportTask::StaticClass(), EObjectQueryScope::LiveOnly).size();
	};
	CollectGarbage(EObjectFlags::Standalone);
	const auto Before = CountTasks();
	bool SawOptions = false;
	Factory->OnImport = [&](const FAssetImportInputs& Inputs) {
		EXPECT_EQ(CountTasks(), Before);
		Task->Inputs = {};
		EXPECT_EQ(Inputs.Filename, "source.factorytest");
		EXPECT_EQ(Inputs.DestinationName, "ManagedTask");
		CollectGarbage(EObjectFlags::NoFlags);
		EXPECT_EQ(FactoryKey.ResolveObjectPtr(), Factory);
		EXPECT_EQ(Inputs.Factory.Get(), Factory);
		ASSERT_NE(OptionsKey.ResolveObjectPtr(), nullptr);
		SawOptions = Inputs.Options.Get() == OptionsKey.ResolveObjectPtr();
	};
	ASSERT_NE(FactoryKey.ResolveObjectPtr(), nullptr); ASSERT_NE(OptionsKey.ResolveObjectPtr(), nullptr);
	Task->Inputs.Filename = "source.factorytest"; Task->Inputs.DestinationPath = "/AssetToolsTests"; Task->Inputs.DestinationName = "ManagedTask";
	Task->Inputs.bAsync = true; // Ordinary factories use the synchronous fallback.
	auto* RawTask = Task.Get();
	IAssetTools::Get().ImportAssetTasks(std::array{RawTask});
	ASSERT_TRUE(Task->IsAsyncImportComplete()); ASSERT_EQ(Task->GetObjects().size(), 1u);
	EXPECT_TRUE(SawOptions);
	EXPECT_EQ(Task->ImportedObjectPaths, std::vector<std::string>{"/AssetToolsTests/ManagedTask.ManagedTask"});
	const FObjectKey Output(Task->GetObjects().front());
	CollectGarbage(EObjectFlags::NoFlags);
	ASSERT_NE(Output.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(FactoryKey.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(OptionsKey.ResolveObjectPtr(), nullptr);
	EXPECT_TRUE(Task->GetObjects().front()->GetPackage()->IsDirty());
	const auto Path = Task->GetObjects().front()->GetPackage()->GetPackagePathIdentity();
	Task.Reset();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetImportTaskTests, RejectedAsyncTaskCanBeReusedForSynchronousFactoryImport)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	const auto Rejected = IAssetTools::Get().ImportAssetAsync(*Task);
	ASSERT_FALSE(Rejected);
	EXPECT_TRUE(Rejected.error().contains("source filename"));
	EXPECT_TRUE(Task->IsAsyncImportComplete());
	EXPECT_FALSE(Task->GetImportResult());
	EXPECT_TRUE(Task->GetObjects().empty());

	Task->Inputs.Factory = MakeFactory();
	Task->Inputs.Filename = "source.factorytest";
	Task->Inputs.DestinationPath = "/AssetToolsTests";
	Task->Inputs.DestinationName = "SyncAfterRejection";
	Task->Inputs.bAsync = true;
	const auto NoAdapter = IAssetTools::Get().ImportAssetAsync(*Task);
	ASSERT_FALSE(NoAdapter);
	EXPECT_TRUE(NoAdapter.error().contains("No asynchronous import adapter"));
	EXPECT_TRUE(Task->IsAsyncImportComplete());
	EXPECT_TRUE(Task->GetObjects().empty());
	EXPECT_TRUE(Task->ImportedObjectPaths.empty());

	// Ordinary task submission still allows the synchronous factory with bAsync set.
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	EXPECT_TRUE(Task->IsAsyncImportComplete());
	EXPECT_FALSE(Task->GetImportResult());
	ASSERT_EQ(Task->GetObjects().size(), 1u);
	ASSERT_EQ(Task->ImportedObjectPaths.size(), 1u);
	EXPECT_EQ(Task->ImportedObjectPaths.front(), Task->GetObjects().front()->GetObjectPath());
}

TEST(DAssetImportTaskTests, TemporaryTaskRetirementStopsRetainingResultsWithoutWaitingForCollection)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
	Task->Inputs.Factory = MakeFactory();
	Task->Inputs.Filename = "source.factorytest"; Task->Inputs.DestinationPath = "/AssetToolsTests"; Task->Inputs.DestinationName = "TemporaryTaskOutput";
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	ASSERT_TRUE(Task->IsAsyncImportComplete());
	ASSERT_EQ(Task->GetObjects().size(), 1u);
	auto* Package = Task->GetObjects().front()->GetPackage();
	const auto TryUnload = [&] {
		DPackageTools::FUnloadPackageParams Params(std::span{&Package, 1});
		Params.bUnloadDirtyPackages = true;
		return DPackageTools::UnloadPackages(Params);
	};
	EXPECT_FALSE(TryUnload());
	// Retire the completed internal task through the ordinary object lifecycle, without running GC.
	MarkAsGarbage(Task.Get()); Task.Reset();
	EXPECT_TRUE(TryUnload());
}

TEST(DAssetImportTaskTests, EditorTickSkipsAPeerTaskRetiredByAnImportCallback)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	class FOperation final : public IAssetImportOperation
	{
	public:
		explicit FOperation(int& Count) : Live(Count) { ++Live; }
		~FOperation() override { --Live; }
		int& Live;
		std::function<void()> Callback;
		auto Advance(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled, bool) -> std::optional<FCompletion> override
		{
			++Progress.Completed;
			if (Progress.Completed == 2 && Callback) Callback();
			if (!bCanceled && Progress.Completed < 3) return std::nullopt;
			return FCompletion{{.bSucceeded = !bCanceled, .Message = "Test adapter finished"}, {}};
		}
	};
	TStrongObjectPtr<DEditorEngine> Host;
	if (!GEditor)
	{
		Host.Reset(NewObject<DEditorEngine>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
		ASSERT_TRUE(Host->ActivateEditor());
	}
	struct FRelease { TStrongObjectPtr<DEditorEngine>& Host; ~FRelease() { if (Host) Host->PreExit(); } } Release{Host};
	TStrongObjectPtr<DAssetImportTask> First(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	TStrongObjectPtr<DAssetImportTask> Peer(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	ASSERT_NE(First.Get(), Peer.Get());
	EXPECT_NE(First->GetFName(), Peer->GetFName());
	First->Inputs.Filename = "first.tasklanetest"; Peer->Inputs.Filename = "peer.tasklanetest";
	TStrongObjectPtr<DAssetImportTask> Unrelated(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	Unrelated->Inputs.Filename = "unrelated.tasklanetest";
	First->Inputs.bAsync = Peer->Inputs.bAsync = Unrelated->Inputs.bAsync = true;
	int UnrelatedNotifications = 0;
	int LiveOperations = 0;
	FAssetImportAdapterRegistration Adapter(
		[](const FAssetImportInputs& Inputs, bool) { return Inputs.Filename.ends_with(".tasklanetest"); },
		[&](const FAssetImportInputs& Inputs) {
			auto Operation = std::make_unique<FOperation>(LiveOperations);
			if (Inputs.Filename == First->Inputs.Filename)
				Operation->Callback = [&] {
					(void)Peer->GetObjects();
					EXPECT_TRUE(Peer->IsAsyncImportComplete());
					EXPECT_EQ(Unrelated->GetImportResult()->GetProgress().Completed, 1);
					EXPECT_EQ(UnrelatedNotifications, 0);
					MarkAsGarbage(Peer.Get()); Peer.Reset();
				};
			return Operation;
		});
	IAssetTools::Get().ImportAssetTasks(std::array{First.Get(), Peer.Get(), Unrelated.Get()});
	ASSERT_EQ(LiveOperations, 3);
	const auto PeerRun = Peer->GetImportResult();
	ASSERT_TRUE(PeerRun);
	const auto UnrelatedRun = Unrelated->GetImportResult();
	ASSERT_TRUE(UnrelatedRun);
	UnrelatedRun->OnDone([](const FImportResult&) { ADD_FAILURE() << "Replaced observer ran"; });
	UnrelatedRun->OnDone([&](const FImportResult& Run) {
		EXPECT_EQ(LiveOperations, 0);
		EXPECT_TRUE(Run.IsDone());
		EXPECT_TRUE(Run.GetReport());
		EXPECT_EQ(Run.GetReport().Message, "Test adapter finished");
		EXPECT_TRUE(Run.GetImportedObjects().empty());
		++UnrelatedNotifications;
	});
	FTickableEditorObject::TickObjects(*GEditor, 0.f);
	EXPECT_FALSE(Peer);
	EXPECT_EQ(First->GetImportResult()->GetProgress().Completed, 2);
	EXPECT_EQ(PeerRun->GetProgress().Completed, 3);
	EXPECT_TRUE(First->GetObjects().empty());
	EXPECT_TRUE(First->IsAsyncImportComplete());
	EXPECT_EQ(UnrelatedRun->GetProgress().Completed, 2);
	EXPECT_FALSE(Unrelated->IsAsyncImportComplete());
	EXPECT_TRUE(UnrelatedRun->GetReport().Message.empty());
	EXPECT_EQ(UnrelatedNotifications, 0);
	(void)Unrelated->GetObjects();
	UnrelatedRun->WaitUntilDone();
	EXPECT_EQ(UnrelatedRun->GetProgress().Completed, 3);
	EXPECT_EQ(UnrelatedNotifications, 1);
}

namespace
{
	using namespace Durin;
	class FTwoTickImportOperation final : public IAssetImportOperation
	{
	public:
		auto Advance(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled, bool) -> std::optional<FCompletion> override
		{
			if (++Progress.Completed < 2 && !bCanceled) return std::nullopt;
			return FCompletion{{.bSucceeded = !bCanceled}, {}};
		}
	};
	TEST(DAssetImportTaskTests, AsyncSubmissionKeepsOnlyItsOwnInputsUntilCompletion)
	{
		InitializeFactoryTestGameThread();
		TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>());
		Task->Inputs.Filename = "first.inputtest";
		Task->Inputs.Options = NewObject<DFactoryAssetForTest>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
		const FObjectKey Options(Task->Inputs.Options.Get());
		FAssetImportAdapterRegistration Adapter(
			[&](const FAssetImportInputs& Inputs, bool) {
				Task->Inputs = {.Filename = "next.inputtest"};
				return Inputs.Filename == "first.inputtest";
			},
			[&](const FAssetImportInputs& Inputs) {
				EXPECT_TRUE(Inputs.bAsync);
				EXPECT_EQ(Inputs.Options.Get(), Options.ResolveObjectPtr());
				return std::make_unique<FTwoTickImportOperation>();
			});
		const auto Run = IAssetTools::Get().ImportAssetAsync(*Task);
		ASSERT_TRUE(Run);
		CollectGarbage(EObjectFlags::NoFlags);
		EXPECT_NE(Options.ResolveObjectPtr(), nullptr);
		(*Run)->WaitUntilDone();
		CollectGarbage(EObjectFlags::NoFlags);
		EXPECT_EQ(Options.ResolveObjectPtr(), nullptr);
		EXPECT_EQ(Task->Inputs.Filename, "next.inputtest");
		EXPECT_FALSE(Task->Inputs.bAsync);
	}

	TEST(DAssetImportTaskTests, RetiredSubmissionCancelsAndReleasesItsPin)
	{
		InitializeFactoryTestGameThread();
		FAssetImportAdapterRegistration Adapter(
			[](const FAssetImportInputs& Inputs, bool) { return Inputs.Filename.ends_with(".retiredimport"); },
			[](const FAssetImportInputs&) { return std::make_unique<FTwoTickImportOperation>(); });
		auto* Task = NewObject<DAssetImportTask>();
		Task->Inputs.Filename = "task.retiredimport";
		const FObjectKey Key(Task);
		const auto Run = IAssetTools::Get().ImportAssetAsync(*Task);
		ASSERT_TRUE(Run);
		MarkAsGarbage(Task);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_EQ(GDObjectArray.Resolve(Key), Task);
		(*Run)->WaitUntilDone();
		EXPECT_TRUE((*Run)->IsCanceled());
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	void CheckImportSubmissionDuringShutdown(bool bProcessExit)
	{
		using namespace Durin;
		InitializeFactoryTestGameThread();
		auto& Tools = IAssetTools::Get();
		int Created = 0;
		FAssetImportAdapterRegistration Adapter(
			[](const FAssetImportInputs& Inputs, bool) { return Inputs.Filename.ends_with(".shutdownimport"); },
			[&](const FAssetImportInputs&) { ++Created; return std::make_unique<FTwoTickImportOperation>(); });
		TStrongObjectPtr<DAssetImportTask> First(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		TStrongObjectPtr<DAssetImportTask> Next(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		First->Inputs.Filename = "first.shutdownimport";
		Next->Inputs.Filename = "next.shutdownimport";
		const auto FirstRun = Tools.ImportAssetAsync(*First);
		ASSERT_TRUE(FirstRun);
		ASSERT_FALSE((*FirstRun)->IsDone());
		const auto PeerRun = Tools.ImportAssetAsync(*Next);
		ASSERT_TRUE(PeerRun);
		std::shared_ptr<FImportResult> FollowUp;
		bool bFollowUpAttempted = false;
		(*FirstRun)->OnDone([&](const FImportResult& Done) {
			EXPECT_TRUE(Done.IsCanceled());
			(*PeerRun)->WaitUntilDone();
			ASSERT_TRUE((*PeerRun)->GetReport());
			bFollowUpAttempted = true;
			const auto Submission = Tools.ImportAssetAsync(*Next);
			if (bProcessExit)
			{
				EXPECT_FALSE(Submission);
				return;
			}
			ASSERT_TRUE(Submission) << Submission.error();
			FollowUp = *Submission;
		});

		if (bProcessExit)
		{
			RequestEngineExit();
			FCoreDelegates::OnPreExit.Broadcast();
		}
		else
		{
			ASSERT_TRUE(FModuleManager::Get().UnloadModule("AssetTools", true));
		}
		EXPECT_TRUE((*FirstRun)->IsDone());
		(*FirstRun)->WaitUntilDone();
		EXPECT_TRUE(bFollowUpAttempted);
		if (bProcessExit)
		{
			EXPECT_EQ(Created, 2);
			EXPECT_EQ(Next->GetImportResult(), *PeerRun);
			ASSERT_TRUE(FModuleManager::Get().UnloadModule("AssetTools", true));
			return;
		}
		ASSERT_TRUE(FollowUp);
		EXPECT_TRUE(FollowUp->IsDone());
		EXPECT_FALSE(FollowUp->IsCanceled());
		EXPECT_EQ(Created, 3);
		EXPECT_TRUE(Next->IsAsyncImportComplete());
	}
}

TEST(DAssetImportTaskDeathTest, ModuleShutdownDrainsFollowUpSubmittedByCompletionCallback)
{
	GTEST_FLAG_SET(death_test_style, "threadsafe");
	EXPECT_EXIT({ CheckImportSubmissionDuringShutdown(false); std::_Exit(testing::Test::HasFailure() ? 1 : 0); },
		testing::ExitedWithCode(0), "");
}

TEST(DAssetImportTaskDeathTest, PreExitDrainsAcceptedImportAndRejectsFollowUp)
{
	GTEST_FLAG_SET(death_test_style, "threadsafe");
	EXPECT_EXIT({ CheckImportSubmissionDuringShutdown(true); std::_Exit(testing::Test::HasFailure() ? 1 : 0); },
		testing::ExitedWithCode(0), "");
}

TEST(DAssetImportTaskTests, AdapterSelectionRejectsAmbiguityAndSkipsRetiredMatches)
{
	using namespace Durin;
	InitializeFactoryTestGameThread();
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	Task->Inputs.Filename = "test.selection";
	const auto Accepts = [](const FAssetImportInputs& Inputs, bool) { return Inputs.Filename == "test.selection"; };
	FAssetImportAdapterRegistration First(Accepts, [](const FAssetImportInputs&) {
		ADD_FAILURE() << "Ambiguous or retired adapter was invoked";
		return std::make_unique<FTwoTickImportOperation>();
	});
	std::optional<FAssetImportAdapterRegistration> Late;
	bool bRetireFirst = false;
	int Created = 0;
	FAssetImportAdapterRegistration Second([&](const FAssetImportInputs& Inputs, bool Scene) {
		if (bRetireFirst && !Late)
		{
			First.Reset();
			Late.emplace(Accepts, [](const FAssetImportInputs&) { return std::make_unique<FTwoTickImportOperation>(); });
		}
		return Accepts(Inputs, Scene);
	}, [&](const FAssetImportInputs&) { ++Created; return std::make_unique<FTwoTickImportOperation>(); });

	const auto Ambiguous = IAssetTools::Get().ImportAssetAsync(*Task);
	ASSERT_FALSE(Ambiguous);
	EXPECT_TRUE(Ambiguous.error().contains("Multiple adapters"));
	EXPECT_EQ(Created, 0);

	bRetireFirst = true;
	const auto Run = IAssetTools::Get().ImportAssetAsync(*Task);
	ASSERT_TRUE(Run);
	(*Run)->WaitUntilDone();
	EXPECT_EQ(Created, 1);
	const auto Next = IAssetTools::Get().ImportAssetAsync(*Task);
	ASSERT_FALSE(Next);
	EXPECT_TRUE(Next.error().contains("Multiple adapters"));
}

TEST(DAssetImportTaskTests, EditorTickSkipsPeerResubmittedToAnotherAdapter)
{
	using namespace Durin;
	InitializeFactoryTestGameThread();
	TStrongObjectPtr<DEditorEngine> Host;
	if (!GEditor)
	{
		Host.Reset(NewObject<DEditorEngine>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		ASSERT_TRUE(Host->ActivateEditor());
	}
	struct FRelease { TStrongObjectPtr<DEditorEngine>& Host; ~FRelease() { if (Host) Host->PreExit(); } } Release{Host};
	FAssetImportAdapterRegistration AdapterA(
		[](const FAssetImportInputs& Inputs, bool) { return Inputs.Filename.ends_with(".ticka"); },
		[](const FAssetImportInputs&) { return std::make_unique<FTwoTickImportOperation>(); });
	FAssetImportAdapterRegistration AdapterB(
		[](const FAssetImportInputs& Inputs, bool) { return Inputs.Filename.ends_with(".tickb"); },
		[](const FAssetImportInputs&) { return std::make_unique<FTwoTickImportOperation>(); });
	TStrongObjectPtr<DAssetImportTask> First(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	TStrongObjectPtr<DAssetImportTask> Peer(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	First->Inputs.Filename = "first.ticka";
	Peer->Inputs.Filename = "peer.ticka";
	const auto FirstA = IAssetTools::Get().ImportAssetAsync(*First);
	const auto PeerA = IAssetTools::Get().ImportAssetAsync(*Peer);
	ASSERT_TRUE(FirstA);
	ASSERT_TRUE(PeerA);
	std::shared_ptr<FImportResult> PeerB;
	(*FirstA)->OnDone([&](const FImportResult& Done) {
		ASSERT_TRUE(Done.GetReport());
		(*PeerA)->WaitUntilDone();
		ASSERT_TRUE((*PeerA)->GetReport());
		Peer->Inputs.Filename = "peer.tickb";
		const auto Submitted = IAssetTools::Get().ImportAssetAsync(*Peer);
		ASSERT_TRUE(Submitted);
		PeerB = *Submitted;
		EXPECT_EQ(PeerB->GetProgress().Completed, 1);
	});

	FTickableEditorObject::TickObjects(*GEditor, 0.f);
	ASSERT_TRUE(PeerB);
	(*PeerA)->WaitUntilDone();
	EXPECT_EQ(PeerB->GetProgress().Completed, 1);
	EXPECT_FALSE(PeerB->IsDone());
	FTickableEditorObject::TickObjects(*GEditor, 0.f);
	EXPECT_EQ(PeerB->GetProgress().Completed, 2);
	EXPECT_TRUE(PeerB->IsDone());
	EXPECT_TRUE(PeerB->GetReport());
}

TEST(DAssetImportTaskTests, UnregisterSkipsPeerResubmittedToAnotherAdapter)
{
	using namespace Durin;
	InitializeFactoryTestGameThread();
	const auto Create = [](const FAssetImportInputs&) { return std::make_unique<FTwoTickImportOperation>(); };
	FAssetImportAdapterRegistration AdapterA(
		[](const FAssetImportInputs& Inputs, bool) { return Inputs.Filename.ends_with(".unregistera"); }, Create);
	FAssetImportAdapterRegistration AdapterB(
		[](const FAssetImportInputs& Inputs, bool) { return Inputs.Filename.ends_with(".unregisterb"); }, Create);
	TStrongObjectPtr<DAssetImportTask> First(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	TStrongObjectPtr<DAssetImportTask> Peer(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	First->Inputs.Filename = "first.unregistera";
	Peer->Inputs.Filename = "peer.unregistera";
	const auto FirstA = IAssetTools::Get().ImportAssetAsync(*First);
	const auto PeerA = IAssetTools::Get().ImportAssetAsync(*Peer);
	ASSERT_TRUE(FirstA);
	ASSERT_TRUE(PeerA);
	std::shared_ptr<FImportResult> PeerB;
	(*FirstA)->OnDone([&](const FImportResult& Done) {
		EXPECT_TRUE(Done.IsCanceled());
		(*PeerA)->WaitUntilDone();
		ASSERT_TRUE((*PeerA)->GetReport());
		Peer->Inputs.Filename = "peer.unregisterb";
		auto Submitted = IAssetTools::Get().ImportAssetAsync(*Peer);
		ASSERT_TRUE(Submitted);
		PeerB = *Submitted;
		ASSERT_FALSE(PeerB->IsDone());
	});

	AdapterA.Reset();
	ASSERT_TRUE(PeerB);
	EXPECT_FALSE(PeerB->IsCanceled());
	EXPECT_FALSE(PeerB->IsDone());
	PeerB->WaitUntilDone();
	EXPECT_TRUE(PeerB->GetReport());
}

TEST(DAssetImportTaskTests, SkipsNullContinuesFailuresAndClearsCompletedResultsOnResubmission)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	TStrongObjectPtr<DAssetImportTask> Failed(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	Task->Inputs.Factory = MakeFactory();
	Task->Inputs.Filename = "source.factorytest"; Task->Inputs.DestinationPath = "/AssetToolsTests"; Task->Inputs.DestinationName = "TaskPeer";
	Failed->Inputs.Factory = MakeFactory();
	Failed->Inputs.DestinationPath = "/AssetToolsTests"; Failed->Inputs.DestinationName = "FailedTaskPeer";
	IAssetTools::Get().ImportAssetTasks(std::array<DAssetImportTask*, 3>{nullptr, Failed.Get(), Task.Get()});
	EXPECT_TRUE(Failed->GetObjects().empty()); EXPECT_TRUE(Failed->ImportedObjectPaths.empty());
	ASSERT_EQ(Task->GetObjects().size(), 1u);
	const auto Path = Task->GetObjects().front()->GetPackage()->GetPackagePathIdentity();
	Task->Inputs.Filename.clear();
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	EXPECT_TRUE(Task->GetObjects().empty()); EXPECT_TRUE(Task->ImportedObjectPaths.empty());
	EXPECT_TRUE(Task->IsAsyncImportComplete());
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetImportTaskTests, RecursiveSubmissionAndSharedFactoryReentryDoNotRepeatPublication)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transient)), Other(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	auto* Factory = MakeFactory();
	Task->Inputs.Factory = Factory; Other->Inputs.Factory = Factory;
	Task->Inputs.Filename = Other->Inputs.Filename = "source.factorytest";
	Task->Inputs.DestinationPath = Other->Inputs.DestinationPath = "/AssetToolsTests";
	Task->Inputs.DestinationName = "RecursiveTask"; Other->Inputs.DestinationName = "SharedFactoryTask";
	uint32 Calls = 0;
	Factory->OnImport = [&](const auto&) {
		++Calls;
		EXPECT_FALSE(Task->IsAsyncImportComplete());
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get(), Other.Get()});
	};
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	Factory->OnImport = {};
	EXPECT_EQ(Calls, 1u); EXPECT_TRUE(Other->GetObjects().empty());
	ASSERT_EQ(Task->GetObjects().size(), 1u);
	const auto Path = Task->GetObjects().front()->GetPackage()->GetPackagePathIdentity();
	Task.Reset(); Other.Reset();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(DAssetImportTaskTests, SaveFailureKeepsPublishedOutputAndOrdinarySaveRetriesIt)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	Task->Inputs.Factory = MakeFactory();
	Task->Inputs.Filename = "source.factorytest"; Task->Inputs.DestinationPath = "/AssetToolsTests"; Task->Inputs.DestinationName = "TaskSaveRetry";
	Task->Inputs.bSave = true;
	{
		auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "AssetTools/TaskSaveRetry.dasset");
		ASSERT_TRUE(Access);
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	}
	ASSERT_EQ(Task->GetObjects().size(), 1u); ASSERT_EQ(Task->ImportedObjectPaths.size(), 1u);
	auto* Package = Task->GetObjects().front()->GetPackage();
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(std::array{Package}, true));
	EXPECT_FALSE(Package->IsDirty());
	const auto Path = Package->GetPackagePathIdentity(); Task.Reset();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DAssetImportTaskTests, AutomaticImportExecutesDefaultFactoryAndRejectsUnsupportedOptions)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	const std::array Classes{DAssetToolsFactoryForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	DFactory::InvalidateFactoryCache();
	auto* Default = Cast<DAssetToolsFactoryForTest>(Classes.front()->GetDefaultObject());
	ASSERT_NE(Default, nullptr);
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
	Task->Inputs.Filename = "AutoTask.factorytest"; Task->Inputs.DestinationPath = "/AssetToolsTests";
	Task->Inputs.bSave = true;
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	ASSERT_EQ(Task->GetObjects().size(), 1u);
	const auto* Imported = Cast<DFactoryAssetForTest>(Task->GetObjects().front());
	ASSERT_TRUE(Imported);
	EXPECT_TRUE(Imported->bCreatedByDefaultFactory);
	EXPECT_EQ(Task->ImportedObjectPaths, std::vector<std::string>{"/AssetToolsTests/AutoTask.AutoTask"});
	EXPECT_FALSE(Task->GetObjects().front()->GetPackage()->IsDirty());
	const auto Path = Task->GetObjects().front()->GetPackage()->GetPackagePathIdentity();
	Task->Inputs.Options = NewObject<DObject>(Durin::GetTransientPackage(), "UnsupportedTaskOptions", EObjectFlags::Transient);
	Task->Inputs.DestinationName = "UnsupportedTaskOptions";
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	EXPECT_TRUE(Task->GetObjects().empty()); EXPECT_TRUE(Task->ImportedObjectPaths.empty());
	Task.Reset();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}

TEST(DAssetImportTaskTests, FileListHonorsChosenFactoryForSceneFlagAndSynchronizesOnlyRealOutputs)
{
	using namespace Durin;
	InitializeFactoryTestGameThread(); EnsureAssetToolsTestMount();
	auto* Factory = MakeFactory();
	uint32 Calls = 0;
	Factory->OnImport = [&](const auto&) { ++Calls; };
	size_t Synced = 0;
	SetAssetImportBrowserSync([&](std::span<DObject* const> Objects) { Synced += Objects.size(); });
	struct FSyncScope { ~FSyncScope() { SetAssetImportBrowserSync({}); } } Scope;
	const std::array<std::string, 2> Files{"ChosenScene.gltf", ""};
	const auto Objects = IAssetTools::Get().ImportAssets(Files, "/AssetToolsTests", Factory, true, nullptr, true, true);
	ASSERT_EQ(Objects.size(), 1u); EXPECT_EQ(Synced, 1u); EXPECT_EQ(Calls, 1u);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Objects.front()->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}
