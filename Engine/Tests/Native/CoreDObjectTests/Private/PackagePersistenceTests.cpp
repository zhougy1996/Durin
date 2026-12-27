#include "NativePackageNotificationTestSupport.h"
#include "DObject/Package.h"
#include "DObject/PackageCapture.h"
#include "DObject/OverridableManager.h"
#include "DObject/ObjectKey.h"
#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Image/ImageEncoder.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/ThreadEvent.h"
#include "Threading/RunnableThread.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	auto FinishSave(Tasks::TTask<FSavePackageResult>& Task) -> FSavePackageResult
	{
		EXPECT_TRUE(DPackage::DrainAsyncSaves());
		if (!Task.IsValid() || !Task.IsCompleted()) return {.Error = Durin::UnifiedError::FError{PackageSaveErrors::IoError, "Task execution failed."}};
		return Task.GetResult();
	}
	class DPersistedObject : public DObject
	{
	public:
		explicit DPersistedObject(const FObjectInitializer& I = FObjectInitializer::Get()) : DObject(I) {}
		static auto __DefaultConstructor(const FObjectInitializer& I) -> void { new (I.GetObj()) DPersistedObject(I); }
		static auto StaticClassNoRegister() -> DClass*
		{
			static DClass* Class = [] {
				auto* C = new DClass(EC_StaticConstructor, "DPersistedObject", sizeof(DPersistedObject), alignof(DPersistedObject),
					EObjectFlags::NoFlags, EClassFlags::None, EClassCastFlags::DClass, &InternalConstructor<DPersistedObject>);
				C->SetSuperStructBase(DObject::StaticClass());
				C->Register(DClass::StaticClass, "", "DPersistedObject");
				return C;
			}();
			return Class;
		}
		static auto StaticClass() -> DClass*
		{
			static DClass* Class = [] {
				using namespace DurinCodeGen;
				static const FInt32PropertyParams ValueProperty{"Value", EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DPersistedObject, Value)};
				static const auto ReferenceProperty = FObjectPropertyParams::ObjectPtr<DObject>("Reference",
					EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPersistedObject, Reference), &DObject::StaticClass);
				static const FPropertyParamsBase* Properties[]{&ValueProperty, &ReferenceProperty};
				static const FClassParams Params{&StaticClassNoRegister, "DPersistedObject", "DPersistedObject", Properties, std::size(Properties)};
				return ConstructDClass(Params);
			}();
			return Class;
		}
		auto Serialize(FArchive& Ar) -> void override
		{
			DObject::Serialize(Ar);
			if (CaptureHook) CaptureHook(Ar);
			if (!Payload.IsEmpty())
			{
				auto* ObjectArchive = RequireObjectArchive(Ar);
				if (!ObjectArchive) return;
				auto Scope = ObjectArchive->EnterField({.DeclaringType = FName("DPersistedObject"), .Name = FName("Payload"),
					.LogicalType = FArchiveLogicalTypeDescriptor::BulkData()});
				FArchiveBulkDataValue Bulk{.PayloadId = {1, 2, 3, 4}, .LogicalSize = Payload.GetSize(),
					.StoredSize = Payload.GetSize(), .ContentHash = FXxHash128::HashBuffer(Payload.GetBytes()), .Buffer = Payload};
				Ar.SerializeBulkData(Bulk, {.ElementSize = 1, .Alignment = 16});
			}
		}
		auto PreSave(FObjectPreSaveContext& Context) -> void override
		{
			DObject::PreSave(Context);
			if (SaveHook) SaveHook(Context);
		}
		std::function<void(FObjectPreSaveContext&)> SaveHook;
		auto OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void override
		{
			DObject::OnCookEvent(Event, Context);
			if (DependencyHook) DependencyHook(Context);
		}
		std::function<void(FObjectCookContext&)> DependencyHook;
		std::function<void(FArchive&)> CaptureHook;
		int32 Value = 7;
		TObjectPtr<DObject> Reference;
		FSharedByteBuffer Payload;
	};
	class FPackagePersistenceTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			Testing::InitializeDObjectSystemForTests();
			ASSERT_TRUE(InitializeTaskScheduler(2));
			ASSERT_TRUE(InitializeGameThreadTaskExecutor());
			PackageSavePrivate::SetAsyncSaveAdmission(true);
			Root = Testing::CreateTestFixtureDirectory("PackagePersistence");
			Testing::RegisterMountPointForTests("/Persistence/", Root.generic_string() + "/");
			ASSERT_TRUE(FPackagePath::TryCreate("/Persistence/Package", Path));
			Package = CreatePackage(Path);
			ASSERT_NE(Package, nullptr);
			Asset = NewObject<DPersistedObject>(Package, "Asset", EObjectFlags::Public);
			ASSERT_NE(Asset, nullptr);
			Package->MarkDirty();
			Options.Destination = Root / "Package.dasset";
		}
		auto TearDown() -> void override
		{
			SetPackageDestinationResolver({});
			(void)DPackage::DrainAsyncSaves();
			PackageSavePrivate::SetAsyncSaveAdmission(true);
			ShutdownTaskSystem();
			MarkObjectHierarchyAsGarbage(Package);
			CollectGarbage(Durin::EObjectFlags::Standalone);
		}
		auto Read() -> ObjectPackage::FLinkerTables
		{
			FByteBuffer Main, Bulk;
			auto MainRead = FFileHelper::LoadFileToArray(Options.Destination);
			EXPECT_TRUE(MainRead) << MainRead.error().GetMessage();
			if (MainRead) Main = std::move(*MainRead);
			auto Companion = Options.Destination; Companion.replace_extension(".dbulk");
			if (std::filesystem::exists(Companion))
			{
				auto BulkRead = FFileHelper::LoadFileToArray(Companion);
				EXPECT_TRUE(BulkRead) << BulkRead.error().GetMessage();
				if (BulkRead) Bulk = std::move(*BulkRead);
			}
			ObjectPackage::FLinkerTables Linker;
			ObjectPackage::FPackageReaderResult Diagnostic;
			EXPECT_TRUE((Diagnostic = ObjectPackage::ReadPackage(Main, Bulk, Path, Linker))) << Durin::ObjectPackage::FormatPackageError(Diagnostic);
			return Linker;
		}
		auto BeginFileReplacement() -> std::unique_ptr<IPackageWriteOperation>
		{
			FFilePublicationStamp Expected;
			if (!FFilePublicationStamp::Inspect(Options.Destination, Expected)) return {};
			return GetFilePackageWriter()->Begin({{
				{Options.Destination, Root / "Package.stage.tmp", Root / "Package.backup.tmp"},
				Expected, FByteBuffer{std::byte{1}}}});
		}
		std::filesystem::path Root;
		FPackagePath Path;
		DPackage* Package = nullptr;
		DPersistedObject* Asset = nullptr;
		FPackageSaveOptions Options;
	};
}

TEST_F(FPackagePersistenceTests, DeltaCompleteAndInternalReferencesRoundTripWithoutEngine)
{
	Asset->Reference = NewObject<DObject>(Asset, "Child");
	for (auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
	{
		Options.Mode = Mode;
		auto Result = Package->Save(Options);
		ASSERT_TRUE(Result) << (Result.Error ? Result.Error->ToString() : std::string{});
		EXPECT_EQ(Result.State, EPackageWriteState::Committed);
		EXPECT_FALSE(Package->IsDirty());
		auto Linker = Read();
		ASSERT_EQ(Linker.Exports.size(), 2u);
		const auto& Export = Linker.Exports.front();
		EXPECT_EQ(Export.bUseClassDefaults, Mode == EPackageSaveMode::Delta);
		EXPECT_TRUE(std::ranges::any_of(Export.Properties, [](const auto& Tag) { return Tag.Value.Reference.IsExport(); }));
		if (Mode == EPackageSaveMode::Complete)
			EXPECT_TRUE(std::ranges::any_of(Export.Properties, [](const auto& Tag) { return Tag.Value.Signed == 7; }));
	}
}
TEST_F(FPackagePersistenceTests, CompletePreservesOnlyReflectedIntentAndCookIgnoresIt)
{
	using namespace ObjectPackage;
	const FAuthoredOverridePath ValuePath{FAuthoredOverridePathToken::Field(
		Asset->GetClass()->GetQualifiedName(), FName("Value"))};
	ASSERT_TRUE(FOverridableManager::OverrideProperty(*Asset, ValuePath, EAuthoredOverrideProvenance::Forced));
	const auto Intent = FOverridableManager::GetOverriddenProperties(*Asset);
	auto* Excluded = NewObject<DPersistedObject>(Asset, "Excluded");
	Options.Capture.ObjectFilter = [Excluded](const DObject* Object) { return Object != Excluded; };
	for (bool Cooking : {false, true})
	{
		Options.Mode = Cooking ? EPackageSaveMode::Delta : EPackageSaveMode::Complete;
		Options.Capture.bCooking = Cooking;
		Options.Capture.Target = {"Test", "Development"};
		FLinkerTables Linker;
		const auto Result = FSavePackageContext{Options}.Capture(Package, Linker);
		ASSERT_TRUE(Result) << ToString(Result.error());
		ASSERT_EQ(Linker.Exports.size(), 1u);
		const auto& Export = Linker.Exports.front();
		EXPECT_FALSE(Export.bUseClassDefaults);
		const auto Value = std::ranges::find(Export.Properties, "Value", &FPropertyTag::FieldName);
		ASSERT_NE(Value, Export.Properties.end());
		EXPECT_EQ(Value->Value.Signed, 7);
		EXPECT_EQ(Value->Provenance, Cooking ? EPropertyProvenance::Explicit : EPropertyProvenance::Forced);
		EXPECT_EQ(FOverridableManager::GetOverriddenProperties(*Asset), Intent);
	}
}

TEST_F(FPackagePersistenceTests, NativeFieldTypesAreLocalToEachExport)
{
	using namespace ObjectPackage;
	auto* Child = NewObject<DPersistedObject>(Asset, "Child");
	auto SetPayload = [](DPersistedObject* Object, auto Value) {
		Object->CaptureHook = [Value](FArchive& Ar) mutable {
			auto Field = EnterArchiveField(Ar, {FName("DPersistedObject"), FName("Data"),
				FArchiveLogicalTypeDescriptor::Scalar(true, sizeof(Value) * 8)});
			Ar << Value;
		};
	};
	SetPayload(Asset, int32{7});
	SetPayload(Child, int64{1} << 40);
	FLinkerTables Linker;
	ASSERT_TRUE(FSavePackageContext{Options}.Capture(Package, Linker));
	ASSERT_EQ(Linker.Exports.size(), 2u);
	for (const auto& Export : Linker.Exports)
	{
		const auto Tag = std::ranges::find(Export.Properties, "Data", &FPropertyTag::FieldName);
		ASSERT_NE(Tag, Export.Properties.end());
		const bool IsChild = Export.ObjectName == "Child";
		EXPECT_EQ(Tag->Type.GetKind(), IsChild ? EValueKind::I64 : EValueKind::I32);
		EXPECT_EQ(Tag->Value.Signed, IsChild ? int64{1} << 40 : 7);
	}
}

TEST_F(FPackagePersistenceTests, RejectsNativeContainerDriftBeforePublishing)
{
	using Type = FArchiveLogicalTypeDescriptor;
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(FSavePackageContext{Options}.Capture(Package, Linker));
	const auto Original = Linker;
	enum class EDrift { Count, Key, MissingToken };
	for (auto Drift : {EDrift::Count, EDrift::Key, EDrift::MissingToken})
	{
		Asset->CaptureHook = [Drift](FArchive& Ar) {
			auto* Archive = RequireObjectArchive(Ar);
			ASSERT_NE(Archive, nullptr);
			const auto Scalar = Type::Scalar(true, 32, false);
			auto Field = Archive->EnterField({.DeclaringType = FName("DPersistedObject"), .Name = FName("Pairs"),
				.LogicalType = Type::Map(Scalar, Scalar)});
			const bool Writing = Ar.GetPurpose() == EArchivePurpose::AuthoredPackage;
			uint64 Count = Writing && Drift == EDrift::Count ? 0 : 1;
			Ar << Count;
			if (!Count) return;
			int32 Key = Writing && Drift == EDrift::Key ? 2 : 1;
			if (!Writing || Drift != EDrift::MissingToken)
				NotifyArchiveCanonicalMapKey(Ar, 0, std::as_bytes(std::span{&Key, 1}));
			{
				auto Scope = EnterArchiveMapKey(Ar, 0);
				Ar << Key;
			}
			auto Scope = EnterArchiveMapValue(Ar, 0);
			int32 Value = 5;
			Ar << Value;
		};
		for (auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
		{
			Options.Mode = Mode;
			auto Result = FSavePackageContext{Options}.Capture(Package, Linker);
			ASSERT_FALSE(Result);
			EXPECT_EQ(Result.error().Reason, EPackageCaptureReason::EmissionMutation);
			EXPECT_EQ(Linker, Original);
		}
	}
}

TEST_F(FPackagePersistenceTests, CompleteBoundsNestedFieldDepthAndPath)
{
	Options.Mode = EPackageSaveMode::Complete;
	for (bool LongPath : {false, true})
	{
		Asset->CaptureHook = [LongPath](FArchive& Ar) {
			const FName Owner("NativeData");
			const FName Name(LongPath ? std::string(64, 'A') : std::string("Next"));
			auto Nest = [&](auto& Self, uint32 Depth) -> void {
				auto Field = EnterArchiveField(Ar, {Owner, Name, FArchiveLogicalTypeDescriptor::Struct(Owner, 1)});
				if (!Ar.IsError() && Depth < ArchiveMaxDepth) Self(Self, Depth + 1);
			};
			Nest(Nest, 0);
		};
		ObjectPackage::FLinkerTables Linker;
		const auto Result = FSavePackageContext{Options}.Capture(Package, Linker);
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error().ArchiveCode, EArchiveFailureCode::LimitExceeded);
		EXPECT_EQ(Result.error().Expected, LongPath ? ArchiveMaxPathLength : ArchiveMaxDepth);
		EXPECT_TRUE(Linker.Exports.empty());
	}
}

TEST_F(FPackagePersistenceTests, CompleteRejectsMissingElementsAndOversizedContainers)
{
	using Type = FArchiveLogicalTypeDescriptor;
	Options.Mode = EPackageSaveMode::Complete;
	for (uint64 Count : {uint64(1), ArchiveMaxFields + 1})
	{
		Asset->CaptureHook = [Count](FArchive& Ar) {
			auto* Archive = RequireObjectArchive(Ar);
			ASSERT_NE(Archive, nullptr);
			auto Field = Archive->EnterField({.DeclaringType = FName("DPersistedObject"), .Name = FName("Values"),
				.LogicalType = Type::Array(Type::Scalar(true, 32, false))});
			uint64 Size = Count;
			Ar << Size;
		};
		ObjectPackage::FLinkerTables Linker;
		const auto Result = FSavePackageContext{Options}.Capture(Package, Linker);
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error().ArchiveCode, Count > ArchiveMaxFields
			? EArchiveFailureCode::LimitExceeded : EArchiveFailureCode::MalformedSerializer);
		EXPECT_TRUE(Linker.Exports.empty());
	}
}

TEST_F(FPackagePersistenceTests, AuthoredDependencyEventsPersistBuildEdgesSeparately)
{
	FPackagePath BuildInput;
	ASSERT_TRUE(FPackagePath::TryCreate("/Persistence/BuildOnly", BuildInput));
	uint32 Calls = 0;
	Asset->DependencyHook = [&](FObjectCookContext& Context) {
		EXPECT_FALSE(Context.bCooking);
		EXPECT_EQ(Context.Package, Path.ToString());
		++Calls;
		Context.Dependencies.push_back({ECookBuildDependencyKind::TransitivePackage, BuildInput.ToString()});
		Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue, "cook-only-value", {}, {std::byte{1}}});
	};
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_EQ(Calls, 1u);
	const auto Linker = Read();
	EXPECT_EQ(Linker.Metadata.BuildPackageDependencies, std::vector<FPackagePath>{BuildInput});
	EXPECT_TRUE(Linker.Metadata.HardPackageDependencies.empty());
	EXPECT_TRUE(Linker.Metadata.SoftPackageDependencies.empty());
	EXPECT_TRUE(Linker.Imports.empty());
}

TEST_F(FPackagePersistenceTests, InvalidAuthoredBuildDependencyPreventsPublication)
{
	Asset->DependencyHook = [](FObjectCookContext& Context) {
		Context.Dependencies.push_back({ECookBuildDependencyKind::DirectPackage, "invalid-package"});
	};
	EXPECT_FALSE(Package->Save(Options));
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
}

TEST_F(FPackagePersistenceTests, PreSaveRunsOnceBeforeBothArchivePasses)
{
	uint32 Calls = 0;
	Asset->SaveHook = [&](FObjectPreSaveContext& Context) {
		EXPECT_FALSE(Context.IsCooking());
		++Calls;
	};
	Asset->CaptureHook = [&](FArchive&) { EXPECT_EQ(Calls, 1u); };
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_EQ(Calls, 1u);
}

TEST_F(FPackagePersistenceTests, PreSaveFailureDoesNotPublishAndGraphGrowthIsRejected)
{
	Asset->SaveHook = [](FObjectPreSaveContext& Context) {
		Context.Result = {EObjectCookError::InvalidInput, "save hook rejected"};
	};
	EXPECT_FALSE(Package->Save(Options));
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
	Asset->SaveHook = [&](FObjectPreSaveContext&) { NewObject<DObject>(Asset, "UnexpectedSaveChild"); };
	EXPECT_FALSE(Package->Save(Options));
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
}

#if DURIN_WITH_EDITORONLY_DATA
TEST_F(FPackagePersistenceTests, NamedThumbnailReadsOnlyItsOwnImage)
{
	ASSERT_NE(NewObject<DPersistedObject>(Package, "Second", EObjectFlags::Public), nullptr);
	auto Map = std::make_unique<FThumbnailMap>();
	FObjectThumbnail FirstImage{2, 1}, SecondImage{1, 1};
	ASSERT_TRUE(Image::EncodeRgba8Png(FByteBuffer(8, std::byte{13}), 2, 1, FirstImage.CompressedImageData));
	ASSERT_TRUE(Image::EncodeRgba8Png(FByteBuffer(4, std::byte{34}), 1, 1, SecondImage.CompressedImageData));
	Map->emplace("Asset", FirstImage);
	Map->emplace("Second", SecondImage);
	Map->emplace("Removed", FObjectThumbnail{1, 1, {std::byte{55}}});
	Package->SetThumbnailMap(std::move(Map));
	ASSERT_TRUE(Package->Save(Options));
	auto Linker = Read();
	ASSERT_EQ(Linker.Thumbnails.size(), 2u);
	EXPECT_EQ(Linker.Thumbnails.at("Second"), Package->GetThumbnailMap().at("Second"));
	FThumbnailMap Found;
	const std::array First{std::string("Asset"), std::string("Removed")};
	const std::array Second{std::string("Second")};
	ASSERT_TRUE(ObjectPackage::LoadThumbnailsFromPackage(Options.Destination, Second, Found));
	EXPECT_EQ(Found.at("Second"), Linker.Thumbnails.at("Second"));
	EXPECT_FALSE(ObjectPackage::LoadThumbnailsFromPackage(Options.Destination, First, Found, 1));
	EXPECT_EQ(Found.at("Second"), SecondImage);
	// Damage only the last image. Reading the first one still succeeds; requesting the second fails.
	auto Bytes = FFileHelper::LoadFileToArray(Options.Destination);
	ASSERT_TRUE(Bytes);
	Bytes->back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, Options.Destination));
	ASSERT_TRUE(ObjectPackage::LoadThumbnailsFromPackage(Options.Destination, First, Found));
	ASSERT_EQ(Found.size(), 1u);
	EXPECT_EQ(Found.at("Asset"), Linker.Thumbnails.at("Asset"));
	EXPECT_FALSE(ObjectPackage::LoadThumbnailsFromPackage(Options.Destination, Second, Found));
	EXPECT_TRUE(Found.contains("Asset"));
}

TEST_F(FPackagePersistenceTests, CookedAndFilteredPackagesHaveNoThumbnailSections)
{
	ASSERT_FALSE(Package->HasThumbnailMap());
	ASSERT_TRUE(Package->Save(Options));
	const std::array Names{std::string("Asset")};
	FThumbnailMap Found;
	ASSERT_TRUE(ObjectPackage::LoadThumbnailsFromPackage(Options.Destination, Names, Found));
	EXPECT_TRUE(Found.empty());
	const auto Cooked = Root / "Cooked.dasset";
	std::filesystem::copy_file(std::filesystem::path(FPaths::EngineDir())
		/ "Tests/Native/EngineTests/Data/TextureCookedBaseState/CookedPackages/Game/Texture2D.dasset", Cooked);
	ASSERT_TRUE(ObjectPackage::LoadThumbnailsFromPackage(Cooked, Names, Found));
	EXPECT_TRUE(Found.empty());
	auto Map = std::make_unique<FThumbnailMap>();
	Map->emplace("Asset", FObjectThumbnail{1, 1, {std::byte{77}}});
	Package->SetThumbnailMap(std::move(Map));
	Options.Capture.bCooking = true;
	Options.Capture.Target = {"Windows", "Game"};
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_TRUE(Read().Thumbnails.empty());
	ASSERT_TRUE(ObjectPackage::LoadThumbnailsFromPackage(Options.Destination, Names, Found));
	EXPECT_TRUE(Found.empty());
	const auto Filtered = FFileHelper::LoadFileToArray(Options.Destination);
	ASSERT_TRUE(Filtered);
	Options.Capture.bRetainEditorOnlyData = true;
	ASSERT_TRUE(Package->Save(Options));
	ASSERT_TRUE(ObjectPackage::LoadThumbnailsFromPackage(Options.Destination, Names, Found));
	EXPECT_EQ(Found, Package->GetThumbnailMap());
	Package->SetThumbnailMap(nullptr);
	Options.Capture.bRetainEditorOnlyData = false;
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_EQ(FFileHelper::LoadFileToArray(Options.Destination).value(), *Filtered);
}
#endif

TEST_F(FPackagePersistenceTests, AsyncSaveRetriesAfterConflictAndMatchesSynchronousBytes)
{
	Asset->Value = 42;
	ASSERT_TRUE(Package->Save(Options));
	auto Before = FFileHelper::LoadFileToArray(Options.Destination);
	ASSERT_TRUE(Before) << Before.error().GetMessage();
	Package->MarkDirty();
	const FSavePackageContext Context{Options};
	{
		const std::array Paths{Options.Destination};
		auto Access = FPackageFileAccess::TryAcquire(Paths, true);
		ASSERT_TRUE(Access);
		auto Conflict = Context.SaveAsync(Package);
		ASSERT_TRUE(Conflict.IsCompleted());
		ASSERT_TRUE(Conflict.GetResult().Error);
		EXPECT_TRUE(Conflict.GetResult().Error->Is(PackageSaveErrors::Busy));
		EXPECT_TRUE(Package->IsDirty());
	}

	auto Task = Context.SaveAsync(Package);
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(FinishSave(Task));
	auto After = FFileHelper::LoadFileToArray(Options.Destination);
	ASSERT_TRUE(After) << After.error().GetMessage();
	EXPECT_EQ(*Before, *After);
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
}

TEST_F(FPackagePersistenceTests, ShutdownDrainsSavePublicationWithoutRunningUnrelatedTasks)
{
	auto Save = FSavePackageContext{Options}.SaveAsync(Package);
	bool UnrelatedRan = false;
	auto Unrelated = Tasks::Launch("Unrelated", [&] { UnrelatedRan = true; }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	PackageSavePrivate::SetAsyncSaveAdmission(false);
	auto Rejected = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Rejected.GetResult().Error);
	EXPECT_TRUE(Rejected.GetResult().Error->Is(PackageSaveErrors::ShuttingDown));
	DPackage::WaitForAsyncFileWrites();
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_TRUE(Save.IsCompleted());
	EXPECT_TRUE(Save.GetResult());
	EXPECT_TRUE(std::filesystem::is_regular_file(Options.Destination));
	EXPECT_FALSE(UnrelatedRan);
	EXPECT_FALSE(DPackage::HasAsyncFileWrites());
	ASSERT_TRUE(Unrelated.Wait());
}

TEST_F(FPackagePersistenceTests, AsyncSaveKeepsBulkUnpublishedWhenMainDestinationIsInvalid)
{
	Options.Mode = EPackageSaveMode::Complete;
	Asset->Payload = FSharedByteBuffer::Take(FByteBuffer(300 * 1024, std::byte{0x5a}));
	ASSERT_TRUE(std::filesystem::create_directory(Options.Destination));
	auto Save = FSavePackageContext{Options}.SaveAsync(Package);
	auto Result = FinishSave(Save);
	ASSERT_TRUE(Result.Error);
	EXPECT_EQ(Result.State, EPackageWriteState::NotCommitted);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_TRUE(std::filesystem::is_directory(Options.Destination));
	EXPECT_FALSE(std::filesystem::exists(Root / "Package.dbulk"));
	ASSERT_TRUE(std::filesystem::remove(Options.Destination));
	auto Retry = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(FinishSave(Retry));
	EXPECT_TRUE(std::filesystem::is_regular_file(Root / "Package.dbulk"));
	EXPECT_EQ(Read().Exports.size(), 1u);
	Asset->Payload = {};
	auto WithoutBulk = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(FinishSave(WithoutBulk));
	EXPECT_FALSE(std::filesystem::exists(Root / "Package.dbulk"));
}

TEST_F(FPackagePersistenceTests, DetachedBytesRemainChargedUntilPublication)
{
	constexpr uint64 Limit = 256ull * 1024 * 1024;
	ASSERT_TRUE(PackageSavePrivate::CheckAsyncAdmission(Limit));
	const auto Oversized = PackageSavePrivate::CheckAsyncAdmission(Limit + 1);
	EXPECT_TRUE(Oversized.Error && Oversized.Error->Is(PackageSaveErrors::TooLarge));

	auto Save = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Save.IsValid());
	DPackage::WaitForAsyncFileWrites();
	EXPECT_TRUE(PackageSavePrivate::CheckAsyncAdmission());
	const auto Full = PackageSavePrivate::CheckAsyncAdmission(Limit);
	EXPECT_TRUE(Full.Error && Full.Error->Is(PackageSaveErrors::Busy));
	ASSERT_TRUE(FinishSave(Save));
	EXPECT_TRUE(PackageSavePrivate::CheckAsyncAdmission(Limit));
}

TEST_F(FPackagePersistenceTests, MissingDeferredExecutorRejectsBeforeWriting)
{
	ShutdownTaskSystem();
	ASSERT_TRUE(InitializeTaskScheduler(2));
	FSavePackageResult Admission;
	{
		auto Rejected = FSavePackageContext{Options}.SaveAsync(Package);
		ASSERT_TRUE(Rejected.IsValid());
		ASSERT_TRUE(Rejected.IsCompleted());
		Admission = Rejected.GetResult();
	}
	{
		const auto Failure = Admission;
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageSaveErrors::ShuttingDown));
	}
	EXPECT_TRUE(std::filesystem::is_empty(Root));
}

TEST_F(FPackagePersistenceTests, ClosedAdmissionDoesNotWaitForOccupiedIoWorkers)
{
	const auto WorkerCount = GetAsyncFileIOThreadPool().GetNumThreads();
	ASSERT_GT(WorkerCount, 0u);
	FThreadEvent Started, Release, Returned;
	std::atomic<uint32> Entered = 0;
	struct FRelease {
		FThreadEvent& Event;
		~FRelease() { Event.Trigger(); GetAsyncFileIOThreadPool().WaitForIdle(); }
	} Resume{Release};
	for (uint32 Index = 0; Index < WorkerCount; ++Index)
		ASSERT_TRUE(GetAsyncFileIOThreadPool().Enqueue("Hold file worker", [&] {
			if (Entered.fetch_add(1) + 1 == WorkerCount) Started.Trigger();
			Release.Wait();
		}));
	ASSERT_TRUE(Started.WaitFor(5));
	PackageSavePrivate::SetAsyncSaveAdmission(false);
	bool ReturnedWithoutIoProgress = false;
	std::jthread Unblock([&] { ReturnedWithoutIoProgress = Returned.WaitFor(5); Release.Trigger(); });
	auto Task = FSavePackageContext{Options}.SaveAsync(Package);
	Returned.Trigger();
	Unblock.join();
	EXPECT_TRUE(ReturnedWithoutIoProgress);
	ASSERT_TRUE(GetAsyncFileIOThreadPool().WaitForIdle());
	ASSERT_TRUE(Task.IsCompleted());
	ASSERT_TRUE(Task.GetResult().Error);
	EXPECT_TRUE(Task.GetResult().Error->Is(PackageSaveErrors::ShuttingDown));
	EXPECT_TRUE(std::filesystem::is_empty(Root));
	EXPECT_FALSE(DPackage::HasAsyncFileWrites());
}

TEST_F(FPackagePersistenceTests, ClosedAdmissionPreservesDirtyPackageForRetry)
{
	PackageSavePrivate::SetAsyncSaveAdmission(false);
	FSavePackageResult Admission;
	{
		auto Rejected = FSavePackageContext{Options}.SaveAsync(Package);
		ASSERT_TRUE(Rejected.IsValid());
		ASSERT_TRUE(Rejected.IsCompleted());
		Admission = Rejected.GetResult();
	}
	EXPECT_EQ(Admission.State, EPackageWriteState::NotCommitted);
	ASSERT_TRUE(Admission.Error);
	EXPECT_TRUE(Admission.Error->Is(PackageSaveErrors::ShuttingDown));
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_TRUE(std::filesystem::is_empty(Root));
	PackageSavePrivate::SetAsyncSaveAdmission(true);
	auto Task = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Task.IsValid());
	EXPECT_TRUE(FinishSave(Task));
}

TEST_F(FPackagePersistenceTests, DrainCommitsStagedSaveAfterHandleIsDropped)
{
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	auto Task = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Task.IsValid());
	Task = {};
	PackageSavePrivate::SetAsyncSaveAdmission(false);
	DPackage::WaitForAsyncFileWrites();
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
	EXPECT_EQ(Saved.Count, 0);
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_TRUE(std::filesystem::is_regular_file(Options.Destination));
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 1);
}

TEST_F(FPackagePersistenceTests, ExternalBulkRoundTripsAndObsoleteCompanionIsRemoved)
{
	Options.Mode = EPackageSaveMode::Complete;
	Asset->Payload = FSharedByteBuffer::Take(FByteBuffer(300 * 1024, std::byte{0x5a}));
	auto Result = Package->Save(Options);
	ASSERT_TRUE(Result) << (Result.Error ? Result.Error->ToString() : std::string{});
	auto Linker = Read();
	ASSERT_EQ(Linker.Exports.size(), 1u);
	EXPECT_TRUE(std::ranges::any_of(Linker.Exports.front().Properties, [](const auto& Tag) {
		return Tag.Value.Bytes.size() == 300 * 1024 && Tag.Value.Bytes.front() == std::byte{0x5a};
	}));
	Asset->Payload = {}; Package->MarkDirty();
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_FALSE(std::filesystem::exists(Root / "Package.dbulk"));
}
TEST_F(FPackagePersistenceTests, AsyncPublicationKeepsCapturedIdentityAcrossNestedExportLoss)
{
	auto* Child = NewObject<DObject>(Asset, "Child");
	Asset->Reference = Child;
	const FObjectKey Captured(Child);
	auto Operation = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Operation.IsValid());
	DPackage::WaitForAsyncFileWrites();
	Asset->Reference = nullptr;
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Captured.ResolveObjectPtr(), nullptr);
	auto* Replacement = NewObject<DObject>(Asset, "Child");
	ASSERT_TRUE(FinishSave(Operation));
	EXPECT_TRUE(Package->HasDiskExport(FObjectKey(Asset)));
	EXPECT_TRUE(Package->HasDiskExport(Captured));
	EXPECT_FALSE(Package->HasDiskExport(FObjectKey(Replacement)));
	EXPECT_FALSE(Package->IsFullyLoaded());
}

TEST_F(FPackagePersistenceTests, PublicationDetectsDestructionBeforeCollection)
{
	auto* Child = NewObject<DObject>(Asset, "Child");
	const FObjectKey Key(Child);
	FPackageExportSnapshot Snapshot(std::array<DObject*, 2>{Asset, Child});
	Child->SetInternalFlags(EObjectInternalFlags::BeginDestroyed);
	Child->BeginDestroy();
	Package->RecordDiskExports(std::move(Snapshot), {}, EPackageFlags::None);
	EXPECT_TRUE(Package->HasDiskExport(Key));
	EXPECT_FALSE(Package->IsFullyLoaded());
}

TEST_F(FPackagePersistenceTests, DiskMembershipFollowsThePublishedImage)
{
	std::vector<DObject*> Objects{Asset};
	for (int Index = 0; Index < 64; ++Index)
		Objects.push_back(NewObject<DObject>(Asset, FName(std::format("Child_{}", Index))));
	std::ranges::reverse(Objects);
	Package->RecordDiskExports(FPackageExportSnapshot(Objects), {}, EPackageFlags::None);
	for (auto* Object : Objects) EXPECT_TRUE(Package->HasDiskExport(FObjectKey(Object)));
	EXPECT_FALSE(Package->HasDiskExport(FObjectKey(Package)));
	EXPECT_FALSE(Package->HasDiskExport({}));
	Package->RecordDiskExports(FPackageExportSnapshot(std::array<DObject*, 1>{Asset}), {}, EPackageFlags::None);
	EXPECT_TRUE(Package->HasDiskExport(FObjectKey(Asset)));
	EXPECT_FALSE(Package->HasDiskExport(FObjectKey(Objects.front())));
}

TEST_F(FPackagePersistenceTests, AsyncSavePreservesEditsAndFinishesAfterHandleIsDropped)
{
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	Asset->Value = 33;
	auto Operation = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Operation.IsValid());
	Asset->Value = 55;
	Package->MarkDirty();
	ASSERT_TRUE(FinishSave(Operation));
	ASSERT_TRUE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 1);
	auto Linker = Read();
	ASSERT_FALSE(Linker.Exports.empty());
	EXPECT_TRUE(std::ranges::any_of(Linker.Exports.front().Properties, [](const auto& Tag) { return Tag.Value.Signed == 33; }));
	EXPECT_EQ(Asset->Value, 55);
	Operation = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Operation.IsValid());
	Operation = {};
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 2);
	Linker = Read();
	ASSERT_FALSE(Linker.Exports.empty());
	EXPECT_TRUE(std::ranges::any_of(Linker.Exports.front().Properties, [](const auto& Tag) { return Tag.Value.Signed == 55; }));
}
TEST_F(FPackagePersistenceTests, CompetingWriterAndStagedRollbackPreservePreviousContent)
{
	ASSERT_TRUE(Package->Save(Options));
	auto Older = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Older.IsValid());
	DPackage::WaitForAsyncFileWrites();
	Asset->Value = 33; Package->MarkDirty();
	ASSERT_TRUE(Package->Save(Options));
	const auto Failure = FinishSave(Older);
	EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageWriteErrors::StaleData));
	Asset->Value = 55; Package->MarkDirty();
	auto Write = BeginFileReplacement();
	ASSERT_TRUE(Write);
	ASSERT_TRUE(Write->Stage());
	ASSERT_TRUE(Write->Commit());
	ASSERT_TRUE(Write->Rollback());
	EXPECT_TRUE(Package->IsDirty());
	auto Linker = Read();
	EXPECT_TRUE(std::ranges::any_of(Linker.Exports.front().Properties, [](const auto& Tag) { return Tag.Value.Signed == 33; }));
}
TEST_F(FPackagePersistenceTests, ResolverAndAdmissionFailureAreExplicit)
{
	{
		const auto Failure = Package->Save();
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageSaveErrors::InvalidPath));
	}
	SetPackageDestinationResolver([&](const DPackage&) { return Options.Destination; });
	ASSERT_TRUE(Package->Save());
	(void)DPackage::DrainAsyncSaves();
	ShutdownTaskSystem();
	FSavePackageResult Admission;
	{
		auto Rejected = FSavePackageContext{}.SaveAsync(Package);
		ASSERT_TRUE(Rejected.IsValid());
		ASSERT_TRUE(Rejected.IsCompleted());
		Admission = Rejected.GetResult();
	}
	{
		const auto Failure = Admission;
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageSaveErrors::ShuttingDown));
	}
	EXPECT_TRUE(Package->Save()) << "Synchronous persistence must not require a scheduler.";
}
TEST_F(FPackagePersistenceTests, ChangedStageAndDestinationConflictDoNotClearDirty)
{
	FSavePackageContext Context{Options};
	auto Staged = Context.SaveAsync(Package);
	ASSERT_TRUE(Staged.IsValid());
	DPackage::WaitForAsyncFileWrites();
	bool Corrupted = false;
	for (const auto& Entry : std::filesystem::directory_iterator(Root))
		if (Entry.path().filename().string().find(".package-save-") != std::string::npos)
		{
			EXPECT_TRUE(Entry.path().filename().string().ends_with(".stage.tmp"));
			FByteBuffer Bytes;
			auto BytesRead = FFileHelper::LoadFileToArray(Entry.path());
			ASSERT_TRUE(BytesRead) << BytesRead.error().GetMessage();
			Bytes = std::move(*BytesRead);
			ASSERT_FALSE(Bytes.empty());
			Bytes.back() ^= std::byte{1};
			const auto OriginalTime = std::filesystem::last_write_time(Entry.path());
			ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(Bytes, Entry.path()));
			std::filesystem::last_write_time(Entry.path(), OriginalTime + std::chrono::seconds(10));
			Corrupted = true;
		}
	ASSERT_TRUE(Corrupted);
	{
		const auto Failure = FinishSave(Staged);
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageWriteErrors::CorruptFile));
	}
	EXPECT_TRUE(Package->IsDirty());
	Staged = Context.SaveAsync(Package);
	ASSERT_TRUE(Staged.IsValid());
	DPackage::WaitForAsyncFileWrites();
	ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(FByteBuffer{std::byte{1}}, Options.Destination));
	{
		const auto Failure = FinishSave(Staged);
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageWriteErrors::StaleData));
	}
	FByteBuffer Current;
	auto CurrentRead = FFileHelper::LoadFileToArray(Options.Destination);
	ASSERT_TRUE(CurrentRead) << CurrentRead.error().GetMessage();
	Current = std::move(*CurrentRead);
	EXPECT_EQ(Current, FByteBuffer{std::byte{1}});
}
TEST_F(FPackagePersistenceTests, PhysicalClosureAdmissionExcludesReadersAndProtectedCommits)
{
	const auto Main = Root / "Excluded.dasset";
	const auto Bulk = Root / "Excluded.dbulk";
	const std::array Paths{Main, Bulk};
	auto Read = FPackageFileAccess::TryAcquire(Paths, false);
	ASSERT_TRUE(Read);
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(Paths, false));
	EXPECT_FALSE(FPackageFileAccess::TryAcquire(Paths, true));
	Read.reset();
	auto Protected = GetFilePackageWriter()->Begin({
		{{Main, Main.string() + ".stage", Main.string() + ".backup"}, {}, {std::byte{1}}}});
	ASSERT_TRUE(Protected->Stage());
	auto Writer = FPackageFileAccess::TryAcquire(Paths, true);
	ASSERT_TRUE(Writer);
	EXPECT_FALSE(FPackageFileAccess::TryAcquire(Paths, false));
	EXPECT_FALSE(Protected->Commit());
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{2}}, Main));
	Writer.reset();
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(Paths, false));
	{
		const auto Failure = Protected->Commit();
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageWriteErrors::StaleData));
	}
	// The failed operation may remain observable without blocking a fresh save.
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(Paths, true));
}

TEST_F(FPackagePersistenceTests, PhysicalClosureAdmissionIsAtomicAndNormalizesAliases)
{
	const auto Main = Root / "Alias.dasset";
	const auto Bulk = Root / "Alias.dbulk";
	const std::array MainPaths{Main};
	const std::array BulkPaths{Bulk};
	const std::array Both{Bulk, Root / "Unused" / ".." / "Alias.dasset"};
	auto MainOwner = FPackageFileAccess::TryAcquire(MainPaths, true);
	ASSERT_TRUE(MainOwner);
	EXPECT_FALSE(FPackageFileAccess::TryAcquire(Both, true));
	// Failed multi-file admission must not retain its non-conflicting prefix.
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(BulkPaths, true));
	MainOwner.reset();
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(Both, true));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{1}}, Main));
	std::error_code Ec;
	const auto Alias = Root / "HardLink.dasset";
	std::filesystem::create_hard_link(Main, Alias, Ec);
	if (!Ec)
	{
		EXPECT_FALSE(FPackageFileAccess::TryAcquire(MainPaths, true));
		const std::array AliasPaths{Alias};
		EXPECT_FALSE(FPackageFileAccess::TryAcquire(AliasPaths, true));
	}
}

TEST_F(FPackagePersistenceTests, StagedMetadataChecksDetectChangesWithoutReadingContent)
{
	const auto Destination = Root / "Detached.bin";
	const auto Stage = Root / "Detached.stage";
	const auto Backup = Root / "Detached.backup";
	const FByteBuffer Original{std::byte{7}};
	for (int Change = 0; Change < 5; ++Change)
	{
		SCOPED_TRACE(Change);
		ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(Original, Destination));
		FFilePublicationStamp Expected;
		ASSERT_TRUE(FFilePublicationStamp::Inspect(Destination, Expected));
		FByteBuffer Bytes(Change == 4 ? 0 : 128 * 1024 + 3, std::byte{1});
		std::vector<FPackageWriteFile> Files;
		Files.push_back({{Destination, Stage, Backup}, Expected, Bytes});
		auto Write = GetFilePackageWriter()->Begin(std::move(Files));
		ASSERT_TRUE(Write->Stage());
		const auto StagedTime = std::filesystem::last_write_time(Stage);
		if (Change == 0) ASSERT_TRUE(std::filesystem::remove(Stage));
		else if (Change == 1)
		{
			std::filesystem::resize_file(Stage, Bytes.size() - 1);
			std::filesystem::last_write_time(Stage, StagedTime);
		}
		else if (Change == 2)
			std::filesystem::last_write_time(Stage, StagedTime + std::chrono::seconds(10));
		else if (Change == 3)
		{
			// Same-size changes with a restored timestamp are outside this contract.
			Bytes.back() = std::byte{2};
			ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(Bytes, Stage));
			std::filesystem::last_write_time(Stage, StagedTime);
		}
		const auto Result = Write->Commit();
		FByteBuffer Current;
		auto CurrentRead = FFileHelper::LoadFileToArray(Destination);
		ASSERT_TRUE(CurrentRead) << CurrentRead.error().GetMessage();
		Current = std::move(*CurrentRead);
		if (Change >= 3)
		{
			ASSERT_TRUE(Result);
			EXPECT_EQ(Current, Bytes);
			ASSERT_TRUE(Write->Finalize());
		}
		else
		{
			{
				const auto Failure = Result;
				EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageWriteErrors::CorruptFile));
			}
			EXPECT_EQ(Current, Original);
			EXPECT_FALSE(std::filesystem::exists(Backup));
		}
		Write.reset();
		EXPECT_FALSE(std::filesystem::exists(Stage));
	}
}
TEST_F(FPackagePersistenceTests, SynchronousWriteFailurePreservesDirtyFlag)
{
	const auto Blocker = Root / "Blocked";
	ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(FByteBuffer{std::byte{1}}, Blocker));
	Options.Destination = Blocker / "Package.dasset";
	EXPECT_FALSE(Package->Save(Options));
	EXPECT_TRUE(Package->IsDirty());
}
TEST_F(FPackagePersistenceTests, FailedRollbackRetainsBackupAndReportsRecoveryRequired)
{
	ASSERT_TRUE(Package->Save(Options));
	auto Write = BeginFileReplacement();
	ASSERT_TRUE(Write);
	ASSERT_TRUE(Write->Stage());
	ASSERT_TRUE(Write->Commit());
	ASSERT_TRUE(std::filesystem::remove(Options.Destination));
	ASSERT_TRUE(std::filesystem::create_directory(Options.Destination));
	ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(FByteBuffer{std::byte{1}}, Options.Destination / "Blocker"));
	const auto Result = Write->Rollback();
	EXPECT_EQ(Result.State, EPackageWriteState::RecoveryRequired);
	ASSERT_EQ(Result.RecoveryFiles.size(), 1u);
	EXPECT_EQ(Result.RecoveryFiles.front(), Root / "Package.backup.tmp");
	EXPECT_TRUE(std::filesystem::is_regular_file(Result.RecoveryFiles.front()));
	ASSERT_TRUE(Result.Error);
	EXPECT_TRUE(Result.Error->Is(UnifiedError::FErrorId{"File", "IoError"}));
}
TEST_F(FPackagePersistenceTests, KeepDirtyPreservesTheCurrentFlagAndBroadcastsOnSuccess)
{
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	Options.bKeepDirty = true;
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty();
	auto Operation = FSavePackageContext{Options}.SaveAsync(Package);
	ASSERT_TRUE(Operation.IsValid());
	ASSERT_TRUE(FinishSave(Operation));
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 2);
}

TEST_F(FPackagePersistenceTests, FilteredSnapshotsPreserveAuthoredDirtyState)
{
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	Options.Capture.PropertyFilter = [](const DObject*, const FProperty*) { return true; };
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 0);
}
TEST_F(FPackagePersistenceTests, ShutdownDuringResolverIsAnAdmissionFailure)
{
	SetPackageDestinationResolver([&](const DPackage&) {
		(void)DPackage::DrainAsyncSaves();
		ShutdownTaskSystem();
		return Options.Destination;
	});
	FSavePackageResult Admission;
	{
		auto Rejected = FSavePackageContext{}.SaveAsync(Package);
		ASSERT_TRUE(Rejected.IsValid());
		ASSERT_TRUE(Rejected.IsCompleted());
		Admission = Rejected.GetResult();
	}
	{
		const auto Failure = Admission;
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageSaveErrors::ShuttingDown));
	}
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
}

TEST_F(FPackagePersistenceTests, SharedWriterIsolatesOperationsAndRetainsOccupiedStages)
{
	auto Writer = GetFilePackageWriter();
	const auto Destination = Root / "Detached.bin";
	const auto Stage = Root / "Detached.stage";
	const auto Backup = Root / "Detached.backup";
	FByteBuffer Bytes(4);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, Stage));
	{
		std::vector<FPackageWriteFile> Files;
		Files.push_back({{Destination, Stage, Backup}, {}, Bytes});
		auto Write = Writer->Begin(std::move(Files));
		const auto Result = Write->Stage();
		ASSERT_FALSE(Result);
		EXPECT_TRUE(Result.Error->Is({"File", "IoError"}));
		EXPECT_NE(Result.Error->GetMessage().find(Stage.generic_string()), std::string::npos);
	}
	EXPECT_TRUE(std::filesystem::exists(Stage));
	std::filesystem::remove(Stage);
	std::vector<FPackageWriteFile> Files;
	Files.push_back({{Destination, Stage, Backup}, {}, std::move(Bytes)});
	auto Write = Writer->Begin(std::move(Files));
	EXPECT_FALSE(Write->Commit());
	EXPECT_FALSE(Write->Finalize());
	ASSERT_TRUE(Write->Stage());
	ASSERT_TRUE(Write->Commit());
	EXPECT_TRUE(std::filesystem::exists(Destination));
	{
		FSavePackageContext Context{Options};
		auto Save = Context.SaveAsync(Package);
		ASSERT_TRUE(Save.IsValid());
		Context.Options.Destination = Root / "NotUsed.dasset";
		Context.Writer.reset();
		ASSERT_TRUE(FinishSave(Save));
	}
	EXPECT_TRUE(std::filesystem::exists(Options.Destination));
	ASSERT_TRUE(Write->Rollback());
	EXPECT_FALSE(std::filesystem::exists(Destination));
	EXPECT_TRUE(std::filesystem::exists(Options.Destination));
}

TEST_F(FPackagePersistenceTests, FinalizeFailureRetainsCommittedResultAndRecoveryPath)
{
	ASSERT_TRUE(Package->Save(Options));
	auto Write = BeginFileReplacement();
	ASSERT_TRUE(Write);
	ASSERT_TRUE(Write->Stage());
	ASSERT_TRUE(Write->Commit());
	const auto Backup = Root / "Package.backup.tmp";
	// A nonempty directory deterministically makes backup deletion fail.
	ASSERT_TRUE(std::filesystem::remove(Backup));
	ASSERT_TRUE(std::filesystem::create_directory(Backup));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer(1), Backup / "Blocker"));
	const auto Result = Write->Finalize();
	EXPECT_FALSE(Result);
	EXPECT_EQ(Result.State, EPackageWriteState::Committed);
	ASSERT_EQ(Result.RecoveryFiles.size(), 1);
	EXPECT_EQ(Result.RecoveryFiles.front(), Backup);
	EXPECT_TRUE(std::filesystem::exists(Options.Destination));
	EXPECT_EQ(Write->Finalize().State, EPackageWriteState::Committed);
}

TEST_F(FPackagePersistenceTests, CompletePublishesCommittedContentOnceOnFinalizeError)
{
	struct FWriter final : IPackageWriter
	{
		auto Begin(std::vector<FPackageWriteFile>) -> std::unique_ptr<IPackageWriteOperation> override
		{
			struct FWrite final : IPackageWriteOperation
			{
				auto Stage() -> FSavePackageResult override { return {}; }
				auto Commit() -> FSavePackageResult override { return {.State = EPackageWriteState::Committed}; }
				auto Finalize() -> FSavePackageResult override
				{
					return {.Error = UnifiedError::FError{PackageWriteErrors::IoError}, .State = EPackageWriteState::Committed};
				}
				auto Rollback() -> FSavePackageResult override { ADD_FAILURE() << "Finalized content rolled back"; return {}; }
			};
			return std::make_unique<FWrite>();
		}
	};
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	auto Save = FSavePackageContext{Options, std::make_shared<FWriter>()}.SaveAsync(Package);
	ASSERT_TRUE(Save.IsValid());
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.IsCompleted());
	for (int Attempt = 0; Attempt < 2; ++Attempt)
	{
		const auto& Result = Save.GetResult();
		ASSERT_TRUE(Result.Error);
		EXPECT_TRUE(Result.Error->Is(PackageWriteErrors::IoError));
		EXPECT_EQ(Result.State, EPackageWriteState::Committed);
	}
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 1);
}

TEST_F(FPackagePersistenceTests, CaptureValidationPreservesOutputAndOverrideIdentity)
{
	FSavePackageContext Context;
	ObjectPackage::FLinkerTables Linker;
	Linker.Names.push_back("sentinel");
	const auto Missing = Context.Capture(nullptr, Linker);
	EXPECT_EQ(Missing.error().Reason, EPackageCaptureReason::MissingAssets);
	Context.Options.Capture.bCooking = true;
	const auto Target = Context.Capture(Package, Linker);
	EXPECT_EQ(Target.error().Reason, EPackageCaptureReason::CookTarget);
	Context.Options.Capture.bCooking = false;
	auto Overrides = std::make_shared<FObjectSaveOverrides>();
	ASSERT_TRUE(Overrides->AddObjectOmission(*Asset));
	Context.Options.Capture.SaveOverrides = Overrides;
	const auto Omitted = Context.Capture(Package, Linker);
	EXPECT_EQ(Omitted.error().Reason, EPackageCaptureReason::OmittedAsset);
	EXPECT_EQ(Omitted.error().ObjectPath, Asset->GetObjectPath());
	Overrides.reset();
	Context.Options.Capture.SaveOverrides.reset();
	EXPECT_EQ(Omitted.error().ObjectPath, Asset->GetObjectPath());
	EXPECT_EQ(Linker.Names, (std::vector<std::string>{"sentinel"}));
}

TEST_F(FPackagePersistenceTests, CaptureRejectionTaskRetainsArchiveContext)
{
	Asset->CaptureHook = [](FArchive& Ar) {
		uint32 Value = 12;
		Ar.SerializeRawBytes(std::as_writable_bytes(std::span{&Value, 1}));
	};
	FSavePackageContext Context{Options};
	ObjectPackage::FLinkerTables Linker;
	Linker.Names.push_back("sentinel");
	const auto Result = Context.Capture(Package, Linker);
	EXPECT_EQ(Result.error().Reason, EPackageCaptureReason::RawOutsideField);
	EXPECT_EQ(Result.error().ArchiveCode, EArchiveFailureCode::MalformedSerializer);
	EXPECT_EQ(Result.error().ObjectPath, Asset->GetObjectPath());
	EXPECT_FALSE(Result.error().ArchivePath.empty());
	EXPECT_EQ(Linker.Names, (std::vector<std::string>{"sentinel"}));
	FSavePackageResult Admission;
	{
		auto Rejected = Context.SaveAsync(Package);
		ASSERT_TRUE(Rejected.IsValid());
		ASSERT_TRUE(Rejected.IsCompleted());
		Admission = Rejected.GetResult();
	}
	ASSERT_TRUE(Admission.Error);
	EXPECT_TRUE(Admission.Error->Is({"PackageCapture", "UnsupportedProperty"}));
	EXPECT_TRUE(std::ranges::any_of(Admission.Error->GetContexts(), [&](const auto& Entry) {
		return Entry.Key == "object" && Entry.Value == Asset->GetObjectPath();
	}));
	EXPECT_EQ(Admission.State, EPackageWriteState::NotCommitted);
}

TEST_F(FPackagePersistenceTests, DeltaEmitsConditionalNativeFieldAbsentFromClassDefault)
{
	using namespace ObjectPackage;
	Asset->CaptureHook = [](FArchive& Ar) {
		auto Field = EnterArchiveField(Ar, {FName("DPersistedObject"), FName("Optional"),
			FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
		int32 Value = 42;
		Ar << Value;
	};
	FLinkerTables Linker;
	ASSERT_TRUE(FSavePackageContext{Options}.Capture(Package, Linker));
	ASSERT_EQ(Linker.Exports.size(), 1u);
	const auto& Export = Linker.Exports.front();
	EXPECT_TRUE(Export.bUseClassDefaults);
	ASSERT_EQ(Export.Properties.size(), 1u);
	EXPECT_EQ(Export.Properties.front().FieldName, "Optional");
	EXPECT_EQ(Export.Properties.front().Value.Signed, 42);
	EXPECT_EQ(Export.Properties.front().Provenance, EPropertyProvenance::Explicit);
}

TEST_F(FPackagePersistenceTests, FilteredCaptureMatchesReorderedNativeFieldsByDeclaringTypeAndName)
{
	using namespace ObjectPackage;
	Options.Mode = EPackageSaveMode::Complete;
	Options.Capture.PropertyFilter = [](const DObject*, const FProperty* Property) {
		return Property->NamePrivate != FName("Reference");
	};
	Asset->CaptureHook = [](FArchive& Ar) {
		auto* Archive = RequireObjectArchive(Ar);
		ASSERT_NE(Archive, nullptr);
		auto Write = [&](const char* Owner, const char* Name, int32 Value) {
			auto Field = Archive->EnterField({.DeclaringType = FName(Owner), .Name = FName(Name),
				.LogicalType = FArchiveLogicalTypeDescriptor::Scalar(true, 32, false)});
			Ar << Value;
		};
		Write("ZBase", "Value", 99);
		auto Struct = Archive->EnterField({.DeclaringType = FName("DPersistedObject"), .Name = FName("Data"),
			.LogicalType = FArchiveLogicalTypeDescriptor::Struct(FName("NativeData"), 1)});
		Write("NativeData", "Field_2", 2);
		Write("NativeData", "Field_10", 10);
		Write("NativeData", "Field_11", 11);
		Write("NativeData", "Alpha", 1);
	};
	FLinkerTables Captured, Loaded;
	const auto Result = FSavePackageContext{Options}.Capture(Package, Captured);
	ASSERT_TRUE(Result) << ToString(Result.error());
	FByteBuffer Main, Bulk;
	ASSERT_TRUE(WritePackage(Captured, Main, Bulk));
	ASSERT_TRUE(ReadPackage(Main, Bulk, Path, Loaded));
	const auto& Fields = Loaded.Exports.front().Properties;
	ASSERT_EQ(Fields.size(), 3u);
	ASSERT_EQ(Fields[0].FieldName, "Data");
	EXPECT_EQ(Fields[1].DeclaringType, "DPersistedObject");
	EXPECT_EQ(Fields[1].Value.Signed, 7);
	EXPECT_EQ(Fields[2].DeclaringType, "ZBase");
	EXPECT_EQ(Fields[2].Value.Signed, 99);
	const auto& Nested = Fields[0].Value.Properties;
	ASSERT_EQ(Nested.size(), 4u);
	EXPECT_EQ(Nested[0].Value.Signed, 1);
	EXPECT_EQ(Nested[1].Value.Signed, 10);
	EXPECT_EQ(Nested[2].Value.Signed, 11);
	EXPECT_EQ(Nested[3].Value.Signed, 2);
}

TEST_F(FPackagePersistenceTests, TaggedCapturePreservesEnumSignAndNativeVersion)
{
	using namespace ObjectPackage;
	Options.Mode = EPackageSaveMode::Complete;
	Asset->Payload = FSharedByteBuffer::Take(FByteBuffer(300 * 1024, std::byte{0x5a}));
	Asset->CaptureHook = [](FArchive& Ar) {
		auto* Archive = RequireObjectArchive(Ar);
		ASSERT_NE(Archive, nullptr);
		auto Struct = Archive->EnterField({.DeclaringType = FName("DPersistedObject"), .Name = FName("Data"),
			.LogicalType = FArchiveLogicalTypeDescriptor::Struct(FName("NativeData"), 7)});
		auto Field = Archive->EnterField({.DeclaringType = FName("NativeData"), .Name = FName("Mode"),
			.LogicalType = FArchiveLogicalTypeDescriptor::Enum(FName("NativeMode"), true, 16)});
		int16 Mode = -42;
		Ar << Mode;
	};
	FLinkerTables Captured, Loaded;
	ASSERT_TRUE(FSavePackageContext{Options}.Capture(Package, Captured));
	FByteBuffer Main, Bulk;
	ASSERT_TRUE(WritePackage(Captured, Main, Bulk));
	ASSERT_TRUE(ReadPackage(Main, Bulk, Path, Loaded));
	const auto& Tags = Loaded.Exports.front().Properties;
	const auto Data = std::ranges::find(Tags, "Data", &FPropertyTag::FieldName);
	ASSERT_NE(Data, Tags.end());
	ASSERT_EQ(Data->Value.Properties.size(), 1u);
	const auto& Mode = Data->Value.Properties.front();
	EXPECT_EQ(Data->Type.GetNumericParameter(), 7u);
	EXPECT_EQ(Mode.Type.GetNumericParameter(), uint64(EValueKind::I16));
	EXPECT_EQ(Mode.Value.Signed, -42);
}

TEST_F(FPackagePersistenceTests, SaveOverridesExcludeSubtreesAndKeepSiblingValuesIndependent)
{
	auto* Branch = NewObject<DPersistedObject>(Asset, "Branch");
	auto* Leaf = NewObject<DPersistedObject>(NewObject<DObject>(Branch, "Inner"), "Leaf");
	auto* Sibling = NewObject<DPersistedObject>(Asset, "Sibling");
	Leaf->SaveHook = [](FObjectPreSaveContext&) { ADD_FAILURE() << "Omitted descendant reached PreSave"; };
	auto Overrides = std::make_shared<FObjectSaveOverrides>();
	const auto* Value = Asset->GetClass()->FindPropertyByName("Value");
	ASSERT_NE(Value, nullptr);
	ASSERT_TRUE(Overrides->AddObjectOmission(*Branch));
	ASSERT_TRUE(Overrides->AddPropertyValue(*Asset, *Value, int32{31}));
	ASSERT_TRUE(Overrides->AddPropertyValue(*Sibling, *Value, int32{47}));
	Options.Capture.SaveOverrides = Overrides;
	Asset->Reference = Sibling;
	ObjectPackage::FLinkerTables Linker;
	const auto Result = FSavePackageContext{Options}.Capture(Package, Linker);
	ASSERT_TRUE(Result) << ToString(Result.error());
	ASSERT_EQ(Linker.Exports.size(), 2u);
	for (const auto& Export : Linker.Exports)
	{
		ASSERT_TRUE(Export.ObjectName == "Asset" || Export.ObjectName == "Sibling");
		const auto It = std::ranges::find_if(Export.Properties, [](const auto& Tag) {
			return Tag.FieldName == "Value";
		});
		ASSERT_NE(It, Export.Properties.end());
		EXPECT_EQ(It->Value.Signed, Export.ObjectName == "Asset" ? 31 : 47);
	}
	EXPECT_EQ(Asset->Value, 7);
	EXPECT_EQ(Sibling->Value, 7);
	Asset->Reference = Leaf;
	const auto Invalid = FSavePackageContext{Options}.Capture(Package, Linker);
	ASSERT_FALSE(Invalid);
	EXPECT_EQ(Invalid.error().Reason, EPackageCaptureReason::InvalidHardReference);
	EXPECT_EQ(Linker.Exports.size(), 2u);
}

TEST_F(FPackagePersistenceTests, PreSaveTransientParentExcludesDescendantsAndNullsReferences)
{
	Options.Mode = EPackageSaveMode::Complete;
	auto* Parent = NewObject<DPersistedObject>(Asset, "Parent");
	auto* Leaf = NewObject<DPersistedObject>(Parent, "Leaf");
	Parent->SaveHook = [Parent](FObjectPreSaveContext&) { Parent->SetTransient(true); };
	Leaf->SaveHook = [](FObjectPreSaveContext&) { ADD_FAILURE() << "Transient descendant reached PreSave"; };
	Asset->Reference = Leaf;
	ObjectPackage::FLinkerTables Linker;
	const auto Result = FSavePackageContext{Options}.Capture(Package, Linker);
	ASSERT_TRUE(Result) << ToString(Result.error());
	ASSERT_EQ(Linker.Exports.size(), 1u);
	EXPECT_TRUE(Linker.Imports.empty());
	const auto& Fields = Linker.Exports.front().Properties;
	const auto It = std::ranges::find_if(Fields, [](const auto& Tag) { return Tag.FieldName == "Reference"; });
	ASSERT_NE(It, Fields.end());
	EXPECT_TRUE(It->Value.Reference.IsNull());
	EXPECT_EQ(Asset->Reference.Get(), Leaf);
}

TEST_F(FPackagePersistenceTests, CookPrunesUnusedObjectsAndRemapsReachableCyclesAndOuters)
{
	Options.Capture.bCooking = true;
	Options.Capture.Target = {"Windows", "Game"};
	NewObject<DObject>(Asset, "Unused");
	auto* Parent = NewObject<DObject>(Asset, "Parent");
	auto* Leaf = NewObject<DPersistedObject>(Parent, "Leaf");
	auto* Bridge = NewObject<DPersistedObject>(Asset, "Bridge");
	NewObject<DPersistedObject>(Package, "Sibling", EObjectFlags::Public);
	Asset->Reference = Bridge;
	Bridge->Reference = Leaf;
	Leaf->Reference = Bridge;

	ObjectPackage::FLinkerTables Linker;
	auto Capture = FSavePackageContext{Options}.Capture(Package, Linker);
	ASSERT_TRUE(Capture) << ToString(Capture.error());
	ASSERT_EQ(Linker.Exports.size(), 5u);
	EXPECT_EQ(Linker.Metadata.TopLevelAssets.size(), 2u);
	for (const auto& Export : Linker.Exports)
	{
		EXPECT_NE(Export.ObjectName, "Unused");
		if (Export.ObjectName == "Sibling" || Export.ObjectName == "Parent") continue;
		const auto It = std::ranges::find_if(Export.Properties, [](const auto& Tag) { return Tag.Value.Reference.IsExport(); });
		ASSERT_NE(It, Export.Properties.end());
		std::string Path;
		ASSERT_TRUE(Linker.TryResolvePath(It->Value.Reference, Path));
		EXPECT_TRUE(Path.ends_with(Export.ObjectName == "Bridge" ? "Leaf" : "Bridge"));
	}
}

TEST_F(FPackagePersistenceTests, CaptureDistinguishesUnrelatedChangesFromExportMutation)
{
	Asset->SaveHook = [](FObjectPreSaveContext&) { (void)NewObject<DObject>(); };
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(FSavePackageContext{Options}.Capture(Package, Linker));
	Asset->SaveHook = {};
	auto* Sibling = NewObject<DPersistedObject>(Package, "Sibling", EObjectFlags::Public);
	Asset->CaptureHook = [Sibling](FArchive& Ar) {
		if (Ar.GetPurpose() == EArchivePurpose::AuthoredPackage) Sibling->SetTransient(true);
	};
	const auto Result = FSavePackageContext{Options}.Capture(Package, Linker);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Reason, EPackageCaptureReason::EmissionMutation);
	EXPECT_EQ(Linker.Exports.size(), 1u);
}

TEST_F(FPackagePersistenceTests, CaptureRetainsBulkBoundsAndFrozenManifestFailure)
{
	Asset->CaptureHook = [](FArchive& Ar) {
		auto* ObjectArchive = RequireObjectArchive(Ar);
		ASSERT_NE(ObjectArchive, nullptr);
		auto Scope = ObjectArchive->EnterField({.DeclaringType = FName("DPersistedObject"),
			.Name = FName("BrokenBulk"), .LogicalType = FArchiveLogicalTypeDescriptor::BulkData()});
		FArchiveBulkDataValue Bulk{.PayloadId = {1, 2, 3, 4}, .LogicalSize = 9, .StoredSize = 8};
		Ar.SerializeBulkData(Bulk, {.ElementSize = 1, .Alignment = 16});
	};
	ObjectPackage::FLinkerTables Linker;
	const auto Bulk = FSavePackageContext{Options}.Capture(Package, Linker);
	EXPECT_EQ(Bulk.error().Reason, EPackageCaptureReason::BulkMetadata);
	EXPECT_EQ(Bulk.error().Actual, 0u);
	EXPECT_EQ(Bulk.error().Expected, 9u);
	Asset->CaptureHook = [](FArchive& Ar) {
		if (Ar.GetPurpose() != EArchivePurpose::AuthoredPackage) return;
		auto* ObjectArchive = RequireObjectArchive(Ar);
		ASSERT_NE(ObjectArchive, nullptr);
		auto Scope = ObjectArchive->EnterField({.DeclaringType = FName("DPersistedObject"),
			.Name = FName("LateField"), .LogicalType = FArchiveLogicalTypeDescriptor::Scalar(true, 32, false)});
		int32 Value = 2; Ar << Value;
	};
	const auto Manifest = FSavePackageContext{Options}.Capture(Package, Linker);
	EXPECT_EQ(Manifest.error().Reason, EPackageCaptureReason::EmissionMutation);
}

TEST_F(FPackagePersistenceTests, AsyncCompletionRejectsReentrantSaveAndDrain)
{
	int Notifications = 0;
	const auto Handle = OnPackageSaved().AddLambda([&](DPackage& Saved) {
		if (&Saved != Package) return;
		++Notifications;
		EXPECT_TRUE(IsInGameThread());
		std::optional<UnifiedError::FError> Error;
		EXPECT_FALSE(DPackage::DrainAsyncSaves(&Error));
		EXPECT_TRUE(Error && Error->Is(PackageSaveErrors::Busy));
		auto Nested = FSavePackageContext{Options}.SaveAsync(Package);
		ASSERT_TRUE(Nested.IsCompleted());
		ASSERT_TRUE(Nested.GetResult().Error);
		EXPECT_TRUE(Nested.GetResult().Error->Is(PackageSaveErrors::Busy));
	});
	auto Save = FSavePackageContext{Options}.SaveAsync(Package);
	DPackage::WaitForAsyncFileWrites();
	EXPECT_TRUE(Save.Wait(5.0));
	OnPackageSaved().Remove(Handle);
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_TRUE(Save.GetResult());
	EXPECT_EQ(Notifications, 1);
}

TEST_F(FPackagePersistenceTests, EmptyDiskWaitLeavesGameThreadWorkQueued)
{
	bool Ran = false;
	auto Unrelated = Tasks::Launch("Unrelated to package writes", [&] { Ran = true; }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	EXPECT_FALSE(DPackage::HasAsyncFileWrites());
	DPackage::WaitForAsyncFileWrites();
	EXPECT_FALSE(Ran);
	EXPECT_TRUE(Unrelated.Wait());
	EXPECT_TRUE(Ran);
}

TEST_F(FPackagePersistenceTests, DiskCallbackCannotWaitForItsOwnWrite)
{
	struct FWriter final : IPackageWriter
	{
		auto Begin(std::vector<FPackageWriteFile>) -> std::unique_ptr<IPackageWriteOperation> override
		{
			struct FWrite final : IPackageWriteOperation
			{
				auto Stage() -> FSavePackageResult override { DPackage::WaitForAsyncFileWrites(); return {}; }
				auto Commit() -> FSavePackageResult override { return {}; }
				auto Rollback() -> FSavePackageResult override { return {}; }
				auto Finalize() -> FSavePackageResult override { return {}; }
			};
			return std::make_unique<FWrite>();
		}
	};
	EXPECT_DEATH({
		FSavePackageContext Context{Options};
		Context.Writer = std::make_shared<FWriter>();
		auto Task = Context.SaveAsync(Package);
		DPackage::WaitForAsyncFileWrites();
	}, "A package write cannot wait for itself");
}

TEST_F(FPackagePersistenceTests, CustomWriterFailureRetainsIdentityThroughAsyncCompletion)
{
	struct FRejectedWriter final : IPackageWriter
	{
		auto Begin(std::vector<FPackageWriteFile>) -> std::unique_ptr<IPackageWriteOperation> override
		{
			struct FRejectedOperation final : IPackageWriteOperation
			{
				auto Stage() -> FSavePackageResult override
				{ return {.Error = UnifiedError::FError{{"TestWriter", "Rejected"}, "Backend refused staging."}}; }
				auto Commit() -> FSavePackageResult override { ADD_FAILURE() << "Committed after rejected staging"; return {}; }
				auto Rollback() -> FSavePackageResult override { return {}; }
				auto Finalize() -> FSavePackageResult override { return {}; }
			};
			return std::make_unique<FRejectedOperation>();
		}
	};
	auto Save = FSavePackageContext{Options, std::make_shared<FRejectedWriter>()}.SaveAsync(Package);
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.IsCompleted());
	const auto& Result = Save.GetResult();
	ASSERT_TRUE(Result.Error);
	EXPECT_TRUE(Result.Error->Is({"TestWriter", "Rejected"}));
	EXPECT_EQ(Result.State, EPackageWriteState::NotCommitted);
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
	EXPECT_TRUE(Package->IsDirty());
}

TEST(FPackageWriteErrorTests, FileErrorConversionOwnsContextAndNativeCause)
{
	const auto Error = [] {
		FFileSystemError Native{"Cannot read input.dasset (input.dbulk), offset 17, size 29.",
			std::make_error_code(std::errc::permission_denied)};
		return ToError(Native);
	}();
	EXPECT_TRUE(Error.Is({"File", "IoError"}));
	for (const char* Text : {"input.dasset", "input.dbulk", "offset 17", "size 29"})
		EXPECT_NE(Error.GetMessage().find(Text), std::string::npos);
	EXPECT_NE(Error.GetMessage().find(std::make_error_code(std::errc::permission_denied).message()), std::string::npos);
}

TEST_F(FPackagePersistenceTests, FailedReplacementLeavesRollbackToClosureOwner)
{
	const auto Destination = Root / "original.bin";
	const auto MissingStage = Root / "missing.stage";
	const auto Backup = Root / "original.backup";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{7}}, Destination));
	FFileReplacement Replacement{Destination, MissingStage, Backup};
	std::optional<FFileSystemError> Error;
	ASSERT_FALSE(Replacement.Publish(&Error));
	ASSERT_TRUE(Error);
	EXPECT_NE(Error->GetMessage().find("rename"), std::string::npos);
	EXPECT_NE(Error->GetMessage().find(MissingStage.generic_string()), std::string::npos);
	EXPECT_NE(Error->GetMessage().find(Destination.generic_string()), std::string::npos);
	EXPECT_TRUE(Replacement.bBackedUp);
	EXPECT_FALSE(std::filesystem::exists(Destination));
	EXPECT_TRUE(std::filesystem::exists(Backup));
	ASSERT_TRUE(Replacement.Rollback(&Error));
	EXPECT_FALSE(Error);
	EXPECT_FALSE(Replacement.bBackedUp);
	EXPECT_TRUE(std::filesystem::exists(Destination));
	EXPECT_FALSE(std::filesystem::exists(Backup));
	const auto Restored = FFileHelper::LoadFileToArray(Destination);
	ASSERT_TRUE(Restored);
	EXPECT_EQ(*Restored, (FByteBuffer{std::byte{7}}));
}
