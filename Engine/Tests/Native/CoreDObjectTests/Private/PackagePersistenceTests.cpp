#include "NativePackageNotificationTestSupport.h"
#include "DObject/Archive.h"
#include "DObject/Package.h"
#include "DObject/PackageCapture.h"
#include "DObject/PackageSaveQueue.h"
#include "DObject/OverridableManager.h"
#include "DObject/ObjectKey.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Image/ImageEncoder.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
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
		auto Serialize(FStructuredArchive::FRecord& Record) -> void override
		{
			DObject::Serialize(Record);
			if (CaptureHook) CaptureHook(Record);
			if (!Payload.IsEmpty())
			{
				FArchiveBulkDataValue Bulk{.PayloadId = {1, 2, 3, 4}, .LogicalSize = Payload.GetSize(),
					.StoredSize = Payload.GetSize(), .ContentHash = FXxHash128::HashBuffer(Payload.GetBytes()), .Buffer = Payload};
				SerializeBulkField(Record, {FName("DPersistedObject"), FName("Payload"), FArchiveLogicalTypeDescriptor::BulkData()},
					Bulk, {.ElementSize = 1, .Alignment = 16});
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
		std::function<void(FStructuredArchive::FRecord&)> CaptureHook;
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
			(void)DPackage::DrainAsyncSaves();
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
		// Fault injection only in the isolated writer fixture. No suffix or GUID assumptions.
		auto FindOtherFile(const std::filesystem::path& Destination) -> std::filesystem::path
		{
			std::filesystem::path Found;
			for (const auto& Entry : std::filesystem::directory_iterator(Root))
			{
				if (Entry.path() == Destination) continue;
				if (!Found.empty()) return {};
				Found = Entry.path();
			}
			return Found;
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
		const auto Result = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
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
		Object->CaptureHook = [Value](FStructuredArchive::FRecord& Record) mutable {
			SerializeField(Record, {FName("DPersistedObject"), FName("Data"),
				FArchiveLogicalTypeDescriptor::Scalar(true, sizeof(Value) * 8)}, Value);
		};
	};
	SetPayload(Asset, int32{7});
	SetPayload(Child, int64{1} << 40);
	FLinkerTables Linker;
	ASSERT_TRUE(CapturePackage(Package, Linker, Options.Mode, Options.Capture));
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

TEST_F(FPackagePersistenceTests, CaptureOrderDoesNotChangeTheEncodedPackage)
{
	using namespace ObjectPackage;
	auto* A = NewObject<DPersistedObject>(Asset, "First");
	auto* B = NewObject<DPersistedObject>(Asset, "Second");
	NewObject<DObject>(Asset, "Unreferenced");
	Asset->Payload = FSharedByteBuffer::Take(FByteBuffer(300 * 1024, std::byte{0x5a}));
	for (int Case = 0; Case < 3; ++Case)
	{
		Options.Mode = Case == 0 ? EPackageSaveMode::Delta : EPackageSaveMode::Complete;
		Options.Capture.bCooking = Case == 2;
		if (Options.Capture.bCooking) Options.Capture.Target = {"Windows", "Game"};
		FByteBuffer ExpectedMain, ExpectedBulk;
		for (int Order = 0; Order < 2; ++Order)
		{
			Asset->Reference = A;
			A->Reference = B;
			B->Reference = Asset;
			FLinkerTables Tables, Loaded;
			auto Result = CapturePackage(Package, Tables, Options.Mode, Options.Capture);
			ASSERT_TRUE(Result) << ToString(Result.error());
			FByteBuffer Main, Bulk;
			ASSERT_TRUE(WritePackage(Tables, Main, Bulk));
			ASSERT_TRUE(ReadPackage(Main, Bulk, Path, Loaded));
			EXPECT_EQ(Loaded.Exports.size(), Options.Capture.bCooking ? 3u : 4u);
			EXPECT_EQ(Bulk.size(), Asset->Payload.GetSize());
			FPackageDirectory Directory;
			ASSERT_TRUE(ReadPackageDirectory(Main, Main.size(), Bulk.size(), Path, Directory));
			size_t Edges = 0;
			for (const auto& Range : Directory.Ranges) Edges += Range.Dependencies.size();
			EXPECT_GE(Edges, 3u);
			if (Order == 0)
			{
				ExpectedMain = std::move(Main);
				ExpectedBulk = std::move(Bulk);
			}
			else
			{
				EXPECT_EQ(Main, ExpectedMain);
				EXPECT_EQ(Bulk, ExpectedBulk);
			}
			A->Rename("Temp");
			B->Rename("First");
			A->Rename("Second");
			std::swap(A, B);
		}
	}
}

TEST_F(FPackagePersistenceTests, WeakUsesResolveAgainstLaterHardImportsByExactPath)
{
	using namespace ObjectPackage;
	FPackagePath External;
	ASSERT_TRUE(FPackagePath::TryCreate("/Persistence/External", External));
	auto* Other = CreatePackage(External);
	auto* Target = NewObject<DObject>(Other, "Target", EObjectFlags::Public);
	auto* Child = NewObject<DObject>(Target, "Child");
	Asset->CaptureHook = [Target, Child](FStructuredArchive::FRecord& Record) {
		uint64 Count = 2;
		SerializeArrayField(Record, {FName("DPersistedObject"), FName("WeakUses"),
			FArchiveLogicalTypeDescriptor::Array(FArchiveLogicalTypeDescriptor::WeakObject(
				DObject::StaticClass()->GetQualifiedName()))}, Count, 2, [&](auto& Item, uint64 I) {
				FWeakObjectPtr Weak(I ? Target : Child);
				Item << Weak;
			});
	};
	auto* Later = NewObject<DPersistedObject>(Asset, "Later");
	Later->Reference = Target;
	for (auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
	{
		FLinkerTables Tables;
		ASSERT_TRUE(CapturePackage(Package, Tables, Mode));
		ASSERT_EQ(Tables.Imports.size(), 1u);
		EXPECT_EQ(Tables.Metadata.HardPackageDependencies, std::vector{External});
		auto RootExport = std::ranges::find(Tables.Exports, "Asset", &FPackageExport::ObjectName);
		ASSERT_NE(RootExport, Tables.Exports.end());
		auto Uses = std::ranges::find(RootExport->Properties, "WeakUses", &FPropertyTag::FieldName);
		ASSERT_NE(Uses, RootExport->Properties.end());
		ASSERT_EQ(Uses->Value.Elements.size(), 2u);
		EXPECT_TRUE(Uses->Value.Elements[0].Reference.IsNull());
		const FPackageImport* Import = nullptr;
		ASSERT_TRUE(Tables.TryGetImport(Uses->Value.Elements[1].Reference, Import));
		EXPECT_EQ(Import->ObjectPath.ToString(), Target->GetObjectPath());
	}
	MarkObjectHierarchyAsGarbage(Other);
}

TEST_F(FPackagePersistenceTests, NestedObjectScopeCannotAppendAnExport)
{
	Asset->CaptureHook = [&](FStructuredArchive::FRecord& Record) {
		auto Nested = RequireObjectArchive(Record.GetArchive())->EnterObject(*Package);
	};
	ObjectPackage::FLinkerTables Linker;
	auto Result = CapturePackage(Package, Linker, EPackageSaveMode::Complete);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Reason, EPackageCaptureReason::ObjectOutsideGraph);
	EXPECT_TRUE(Linker.Exports.empty());
}

TEST_F(FPackagePersistenceTests, InvalidStructuredFieldsPreservePriorCapture)
{
	using Type = FArchiveLogicalTypeDescriptor;
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(CapturePackage(Package, Linker, Options.Mode, Options.Capture));
	const auto Original = Linker;
	auto Reject = [&](auto Hook) {
		Asset->CaptureHook = Hook;
		for (auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
		{
			EXPECT_FALSE(CapturePackage(Package, Linker, Mode, Options.Capture));
			EXPECT_EQ(Linker, Original);
		}
	};
	auto Undeclared = [](FStructuredArchive::FRecord& Record) {
		int32 Value = 1;
		Record.EnterField("Undeclared") << Value;
		EXPECT_TRUE(Record.GetArchive().IsError());
	};
	Reject(Undeclared);
	Reject([](FStructuredArchive::FRecord& Record) {
		auto Optional = Record.TryEnterField("Optional", false);
		EXPECT_TRUE(Record.GetArchive().IsError());
	});
	Reject([&](FStructuredArchive::FRecord& Record) {
		SerializeStructField(Record, {FName("DPersistedObject"), FName("Nested"), Type::Struct(FName("NativeData"), 1)}, Undeclared);
	});
	Reject([](FStructuredArchive::FRecord& Record) {
		SerializeStructField(Record, {FName("DPersistedObject"), FName("Wrong"), Type::Scalar(true, 32)},
			[](auto& Nested) { EXPECT_TRUE(Nested.GetArchive().IsError()); });
	});
	Asset->CaptureHook = {};
	ASSERT_TRUE(CapturePackage(Package, Linker, Options.Mode, Options.Capture));
	EXPECT_EQ(Linker, Original);
}

TEST_F(FPackagePersistenceTests, BoundedByteSlotsPreserveOpaqueFraming)
{
	using namespace ObjectPackage;
	FByteBuffer Payload{std::byte{17}, std::byte{29}};
	uint64 Limit = Payload.size();
	Asset->CaptureHook = [&](FStructuredArchive::FRecord& Record) {
		VisitField(Record, {FName("DPersistedObject"), FName("Blob"), FArchiveLogicalTypeDescriptor::Bytes()},
			[&](auto& Slot) { Slot.SerializeBytes(Payload, Limit); });
	};
	FLinkerTables Linker;
	ASSERT_TRUE(CapturePackage(Package, Linker, EPackageSaveMode::Complete, Options.Capture));
	const auto Saved = std::ranges::find(Linker.Exports, "Asset", &FPackageExport::ObjectName);
	ASSERT_NE(Saved, Linker.Exports.end());
	const auto Blob = std::ranges::find(Saved->Properties, "Blob", &FPropertyTag::FieldName);
	ASSERT_NE(Blob, Saved->Properties.end());
	FByteBuffer Expected;
	FCanonicalMemoryWriter Writer(Expected);
	SerializeByteBuffer(Writer, Payload, Limit);
	EXPECT_EQ(Blob->Value.Bytes, Expected);
	const auto Original = Linker;
	--Limit;
	EXPECT_FALSE(CapturePackage(Package, Linker, EPackageSaveMode::Complete, Options.Capture));
	EXPECT_EQ(Linker, Original);
}

TEST_F(FPackagePersistenceTests, DuplicateFieldsPreservePriorCapture)
{
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(CapturePackage(Package, Linker, Options.Mode, Options.Capture));
	const auto Original = Linker;
	Asset->CaptureHook = [](FStructuredArchive::FRecord& Record) {
		for (int32 Value : {1, 2})
		{
			SerializeField(Record, {FName("DPersistedObject"), FName("Repeated"),
				FArchiveLogicalTypeDescriptor::Scalar(true, 32, false)}, Value);
		}
	};
	for (auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
	{
		EXPECT_FALSE(CapturePackage(Package, Linker, Mode, Options.Capture));
		EXPECT_EQ(Linker, Original);
	}
}

TEST_F(FPackagePersistenceTests, NestedNativeFieldsRestoreSiblingsAcrossExports)
{
	using namespace ObjectPackage;
	using Type = FArchiveLogicalTypeDescriptor;
	auto* Child = NewObject<DPersistedObject>(Asset, "Child");
	auto Install = [](DPersistedObject* Object, int32 Marker) {
		Object->CaptureHook = [Marker](FStructuredArchive::FRecord& Record) {
			const FName Owner("NativeData");
			auto Write = [&](auto& Self, FStructuredArchive::FRecord& Node, int32 Depth) -> void {
				if (Depth)
					SerializeStructField(Node, {Owner, FName("Next"), Type::Struct(Owner, 1)},
						[&](auto& Child) { Self(Self, Child, Depth - 1); });
				int32 Value = Marker + Depth;
				SerializeField(Node, {Owner, FName("Marker"), Type::Scalar(true, 32)}, Value);
			};
			Write(Write, Record, 16);
		};
	};
	Install(Asset, 100);
	Install(Child, 200);
	FLinkerTables Tables;
	ASSERT_TRUE(CapturePackage(Package, Tables, EPackageSaveMode::Complete, Options.Capture));
	ASSERT_EQ(Tables.Exports.size(), 2u);
	for (const auto& Export : Tables.Exports)
	{
		const auto* Fields = &Export.Properties;
		for (int Depth = 16; Depth >= 0; --Depth)
		{
			const auto Marker = std::ranges::find(*Fields, "Marker", &FPropertyTag::FieldName);
			ASSERT_NE(Marker, Fields->end());
			EXPECT_EQ(Marker->Value.Signed, (Export.ObjectName == "Child" ? 200 : 100) + Depth);
			if (!Depth) break;
			const auto Next = std::ranges::find(*Fields, "Next", &FPropertyTag::FieldName);
			ASSERT_NE(Next, Fields->end());
			Fields = &Next->Value.Properties;
		}
	}
}

TEST_F(FPackagePersistenceTests, CompleteBoundsNestedFieldDepthAndPath)
{
	Options.Mode = EPackageSaveMode::Complete;
	for (bool LongPath : {false, true})
	{
		Asset->CaptureHook = [LongPath](FStructuredArchive::FRecord& Record) {
			const FName Owner("NativeData");
			const FName Name(LongPath ? std::string(64, 'A') : std::string("Next"));
			auto Nest = [&](auto& Self, FStructuredArchive::FRecord& Node, uint32 Depth) -> void {
				SerializeStructField(Node, {Owner, Name, FArchiveLogicalTypeDescriptor::Struct(Owner, 1)},
					[&](auto& Child) { if (Depth < ArchiveMaxDepth) Self(Self, Child, Depth + 1); });
			};
			Nest(Nest, Record, 0);
		};
		ObjectPackage::FLinkerTables Linker;
		const auto Result = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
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
		Asset->CaptureHook = [Count](FStructuredArchive::FRecord& Record) {
			VisitField(Record, {FName("DPersistedObject"), FName("Values"), Type::Array(Type::Scalar(true, 32))},
				[&](auto& Slot) {
					uint64 Size = Count;
					auto Incomplete = Slot.EnterArray(Size, ArchiveMaxFields);
				});
		};
		ObjectPackage::FLinkerTables Linker;
		const auto Result = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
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

TEST_F(FPackagePersistenceTests, PreSaveFailureDoesNotPublish)
{
	Asset->SaveHook = [](FObjectPreSaveContext& Context) {
		Context.Result = {EObjectCookError::InvalidInput, "save hook rejected"};
	};
	EXPECT_FALSE(Package->Save(Options));
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
}

TEST_F(FPackagePersistenceTests, PreSaveCanAddExportsWithoutRecursingIntoNewHooks)
{
	DPersistedObject* Child = nullptr;
	DPersistedObject* Sibling = nullptr;
	int Calls = 0;
	Asset->CaptureHook = [&](FStructuredArchive::FRecord&) { EXPECT_EQ(Calls, 1); };
	Asset->SaveHook = [&](FObjectPreSaveContext&) {
		++Calls;
		Child = NewObject<DPersistedObject>(Asset, "Generated");
		Sibling = NewObject<DPersistedObject>(Package, "Second", EObjectFlags::Public);
		Child->SaveHook = Sibling->SaveHook = [](FObjectPreSaveContext&) { ADD_FAILURE() << "Recursive PreSave"; };
		Asset->Reference = Child;
		Child->Value = 91;
		Package->MarkDirty();
	};
	auto Save = Package->SaveAsync(Options);
	ASSERT_TRUE(FinishSave(Save));
	EXPECT_EQ(Calls, 1);
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(Package->HasDiskExport(FObjectKey(Child)));
	EXPECT_TRUE(Package->HasDiskExport(FObjectKey(Sibling)));
	const auto Linker = Read();
	ASSERT_EQ(Linker.Exports.size(), 3u);
	EXPECT_EQ(Linker.Metadata.TopLevelAssets.size(), 2u);
	const auto SavedAsset = std::ranges::find_if(Linker.Exports, [](const auto& Export) { return Export.ObjectName == "Asset"; });
	ASSERT_NE(SavedAsset, Linker.Exports.end());
	const auto& Fields = SavedAsset->Properties;
	auto Reference = std::ranges::find_if(Fields, [](const auto& Field) { return Field.FieldName == "Reference"; });
	ASSERT_NE(Reference, Fields.end());
	std::string Target;
	ASSERT_TRUE(Linker.TryResolvePath(Reference->Value.Reference, Target));
	EXPECT_TRUE(Target.ends_with("Generated"));
	const auto Generated = std::ranges::find_if(Linker.Exports, [](const auto& Export) { return Export.ObjectName == "Generated"; });
	ASSERT_NE(Generated, Linker.Exports.end());
	EXPECT_TRUE(std::ranges::any_of(Generated->Properties, [](const auto& Field) {
		return Field.FieldName == "Value" && Field.Value.Signed == 91;
	}));
}

TEST_F(FPackagePersistenceTests, PreSaveCannotRenameOrRemoveExistingExports)
{
	auto* Child = NewObject<DPersistedObject>(Asset, "Existing");
	Asset->SaveHook = [&](FObjectPreSaveContext&) { Child->Rename("Moved"); };
	EXPECT_FALSE(Package->Save(Options));
	Asset->SaveHook = [&](FObjectPreSaveContext&) { MarkObjectHierarchyAsGarbage(Child); };
	EXPECT_FALSE(Package->Save(Options));
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
	EXPECT_TRUE(Package->IsDirty());
}

TEST_F(FPackagePersistenceTests, SerializationCannotGrowTheFrozenSelection)
{
	Asset->CaptureHook = [&](FStructuredArchive::FRecord&) { NewObject<DObject>(Asset, "TooLate"); };
	ObjectPackage::FLinkerTables Linker;
	const auto Result = CapturePackage(Package, Linker);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Reason, EPackageCaptureReason::SelectionMutation);
	EXPECT_TRUE(Linker.Exports.empty());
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
	auto Map = std::make_unique<FThumbnailMap>();
	Map->emplace("Asset", FObjectThumbnail{1, 1, {std::byte{77}}});
	Package->SetThumbnailMap(std::move(Map));
	Options.Capture.bCooking = true;
	Options.Capture.Target = {"Windows", "Game"};
	ASSERT_TRUE(Package->Save(Options));
	const auto Cooked = Read();
	EXPECT_TRUE(Cooked.Metadata.Summary.bCooked);
	EXPECT_TRUE(Cooked.Thumbnails.empty());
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
	{
		const std::array Paths{Options.Destination};
		auto Access = FPackageFileAccess::TryAcquire(Paths, true);
		ASSERT_TRUE(Access);
		auto Conflict = Package->SaveAsync(Options);
		ASSERT_TRUE(Conflict.IsCompleted());
		ASSERT_TRUE(Conflict.GetResult().Error);
		EXPECT_TRUE(Conflict.GetResult().Error->Is(PackageSaveErrors::Busy));
		EXPECT_TRUE(Package->IsDirty());
	}

	auto Task = Package->SaveAsync(Options);
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(FinishSave(Task));
	EXPECT_FALSE(Package->IsDirty());
	auto After = FFileHelper::LoadFileToArray(Options.Destination);
	ASSERT_TRUE(After) << After.error().GetMessage();
	EXPECT_EQ(*Before, *After);
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
}

// Only host policy tests control admission. Ordinary saves use the default runtime state.
class FSaveAdmissionTests : public FPackagePersistenceTests
{
protected:
	auto TearDown() -> void override
	{
		DPackage::OpenAsyncSaves();
		FPackagePersistenceTests::TearDown();
	}
};

TEST_F(FSaveAdmissionTests, ShutdownDrainsSavePublicationWithoutRunningUnrelatedTasks)
{
	auto Save = Package->SaveAsync(Options);
	bool UnrelatedRan = false;
	auto Unrelated = Tasks::Launch("Unrelated", [&] { UnrelatedRan = true; }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	DPackage::CloseAsyncSaves();
	auto Rejected = Package->SaveAsync(Options);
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
	auto Save = Package->SaveAsync(Options);
	auto Result = FinishSave(Save);
	ASSERT_TRUE(Result.Error);
	EXPECT_EQ(Result.State, EPackageWriteState::NotCommitted);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_TRUE(std::filesystem::is_directory(Options.Destination));
	EXPECT_FALSE(std::filesystem::exists(Root / "Package.dbulk"));
	ASSERT_TRUE(std::filesystem::remove(Options.Destination));
	auto Retry = Package->SaveAsync(Options);
	ASSERT_TRUE(FinishSave(Retry));
	EXPECT_TRUE(std::filesystem::is_regular_file(Root / "Package.dbulk"));
	EXPECT_EQ(Read().Exports.size(), 1u);
	Asset->Payload = {};
	auto WithoutBulk = Package->SaveAsync(Options);
	ASSERT_TRUE(FinishSave(WithoutBulk));
	EXPECT_FALSE(std::filesystem::exists(Root / "Package.dbulk"));
}

TEST_F(FSaveAdmissionTests, OversizedSaveIsRejectedWithoutPublication)
{
	DPackage::OpenAsyncSaves({.MaxBytes = 1});
	auto Save = Package->SaveAsync(Options);
	ASSERT_TRUE(Save.IsCompleted());
	ASSERT_TRUE(Save.GetResult().Error);
	EXPECT_TRUE(Save.GetResult().Error->Is(PackageSaveErrors::TooLarge));
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_TRUE(std::filesystem::is_empty(Root));
}

TEST_F(FSaveAdmissionTests, RetryPreservesAnotherRevisionWaitingForByteCapacity)
{
	DPackage::OpenAsyncSaves({.MaxBytes = 450 * 1024});
	FPackagePath OtherPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Persistence/Other", OtherPath));
	auto* Other = CreatePackage(OtherPath);
	auto* OtherAsset = NewObject<DPersistedObject>(Other, "Other", EObjectFlags::Public);
	Asset->Payload = OtherAsset->Payload = FSharedByteBuffer::Take(FByteBuffer(300 * 1024, std::byte{1}));
	Options.Mode = EPackageSaveMode::Complete;
	auto FirstOptions = Options;
	FirstOptions.Destination = Root / "Other.dasset";
	auto Reader = FPackageFileAccess::TryReadPackage(FirstOptions.Destination);
	ASSERT_TRUE(Reader);
	int Captures = 0, Attempts = 0;
	Asset->SaveHook = [&](FObjectPreSaveContext&) { ++Captures; };
	Asset->Value = 33;
	FPackageSaveQueue Queue;
	std::vector<size_t> Committed;
	const FPackageSaveQueue::FCallbacks Callbacks{
		.Prepare = [&](size_t I, DPackage*, FPackageSaveOptions& Out) {
			Out = I == 0 ? FirstOptions : Options;
			return FSavePackageResult{};
		},
		.Complete = [&](size_t I, FSavePackageResult Result) {
			if (I == 0 && ++Attempts == 1)
			{
				EXPECT_FALSE(Result);
				EXPECT_EQ(Result.State, EPackageWriteState::NotCommitted);
				Reader.reset();
				return true;
			}
			EXPECT_TRUE(Result);
			if (Result.IsCommitted()) Committed.push_back(I);
			return false;
		}};
	Queue.Enqueue(0, *Other);
	Queue.Enqueue(1, *Package);
	while (Queue.Advance(Callbacks, false)) {}
	ASSERT_EQ(Captures, 1);
	ASSERT_TRUE(Committed.empty());
	Asset->Value = 55;
	Package->MarkDirty();
	while (Queue.NumOutstanding()) ASSERT_TRUE(Queue.Advance(Callbacks, true));
	EXPECT_EQ(Committed, (std::vector<size_t>{1, 0}));
	EXPECT_EQ(Attempts, 2);
	EXPECT_EQ(Captures, 1);
	EXPECT_TRUE(Package->IsDirty());
	auto Linker = Read();
	ASSERT_FALSE(Linker.Exports.empty());
	EXPECT_TRUE(std::ranges::any_of(Linker.Exports.front().Properties, [](const auto& Tag) { return Tag.Value.Signed == 33; }));
	MarkObjectHierarchyAsGarbage(Other);
}

TEST_F(FPackagePersistenceTests, MissingDeferredExecutorRejectsBeforeWriting)
{
	ShutdownTaskSystem();
	ASSERT_TRUE(InitializeTaskScheduler(2));
	auto Rejected = Package->SaveAsync(Options);
	ASSERT_TRUE(Rejected.IsCompleted());
	ASSERT_TRUE(Rejected.GetResult().Error);
	EXPECT_TRUE(Rejected.GetResult().Error->Is(PackageSaveErrors::ShuttingDown));
	EXPECT_TRUE(std::filesystem::is_empty(Root));
}

TEST_F(FSaveAdmissionTests, ClosedAdmissionPreservesDirtyPackageForRetry)
{
	DPackage::CloseAsyncSaves();
	Asset->SaveHook = [](FObjectPreSaveContext&) { ADD_FAILURE() << "Rejected save entered capture"; };
	auto Rejected = Package->SaveAsync(Options);
	ASSERT_TRUE(Rejected.IsValid());
	ASSERT_TRUE(Rejected.IsCompleted());
	const auto& Admission = Rejected.GetResult();
	Asset->SaveHook = {};
	EXPECT_EQ(Admission.State, EPackageWriteState::NotCommitted);
	ASSERT_TRUE(Admission.Error);
	EXPECT_TRUE(Admission.Error->Is(PackageSaveErrors::ShuttingDown));
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_TRUE(std::filesystem::is_empty(Root));
	DPackage::OpenAsyncSaves();
	auto Task = Package->SaveAsync(Options);
	ASSERT_TRUE(Task.IsValid());
	EXPECT_TRUE(FinishSave(Task));
}

TEST_F(FSaveAdmissionTests, DrainCommitsStagedSaveAfterHandleIsDropped)
{
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	auto Task = Package->SaveAsync(Options);
	ASSERT_TRUE(Task.IsValid());
	Task = {};
	DPackage::CloseAsyncSaves();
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
	auto Operation = Package->SaveAsync(Options);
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
	auto Operation = Package->SaveAsync(Options);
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
	Operation = Package->SaveAsync(Options);
	ASSERT_TRUE(Operation.IsValid());
	Operation = {};
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 2);
	Linker = Read();
	ASSERT_FALSE(Linker.Exports.empty());
	EXPECT_TRUE(std::ranges::any_of(Linker.Exports.front().Properties, [](const auto& Tag) { return Tag.Value.Signed == 55; }));
}
TEST_F(FPackagePersistenceTests, OlderWriteCannotOverwriteNewerCommit)
{
	ASSERT_TRUE(Package->Save(Options));
	auto Older = Package->SaveAsync(Options);
	ASSERT_TRUE(Older.IsValid());
	DPackage::WaitForAsyncFileWrites();
	Asset->Value = 33; Package->MarkDirty();
	ASSERT_TRUE(Package->Save(Options));
	const auto Failure = FinishSave(Older);
	EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageWriteErrors::StaleData));
	EXPECT_FALSE(Package->IsDirty());
	auto Linker = Read();
	EXPECT_TRUE(std::ranges::any_of(Linker.Exports.front().Properties, [](const auto& Tag) { return Tag.Value.Signed == 33; }));
}
TEST_F(FPackagePersistenceTests, DestinationIsRequiredAndSyncSaveNeedsNoScheduler)
{
	{
		const auto Failure = Package->Save({});
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageSaveErrors::InvalidPath));
	}
	(void)DPackage::DrainAsyncSaves();
	ShutdownTaskSystem();
	FSavePackageResult Admission;
	{
		auto Rejected = Package->SaveAsync(Options);
		ASSERT_TRUE(Rejected.IsValid());
		ASSERT_TRUE(Rejected.IsCompleted());
		Admission = Rejected.GetResult();
	}
	{
		const auto Failure = Admission;
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageSaveErrors::ShuttingDown));
	}
	EXPECT_TRUE(Package->Save(Options)) << "Synchronous persistence must not require a scheduler.";
}
TEST_F(FPackagePersistenceTests, NewDestinationSurvivesPendingSave)
{
	auto Staged = Package->SaveAsync(Options);
	ASSERT_TRUE(Staged.IsValid());
	DPackage::WaitForAsyncFileWrites();
	ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(FByteBuffer{std::byte{1}}, Options.Destination));
	{
		const auto Failure = FinishSave(Staged);
		EXPECT_TRUE(Failure.Error && Failure.Error->Is(PackageWriteErrors::StaleData));
	}
	EXPECT_TRUE(Package->IsDirty());
	auto Current = FFileHelper::LoadFileToArray(Options.Destination);
	ASSERT_TRUE(Current) << Current.error().GetMessage();
	EXPECT_EQ(*Current, FByteBuffer{std::byte{1}});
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
	FPackageFileTransaction Protected({
		{Main, {}, FByteBuffer{std::byte{1}}}});
	ASSERT_TRUE(Protected.Stage());
	auto Writer = FPackageFileAccess::TryAcquire(Paths, true);
	ASSERT_TRUE(Writer);
	EXPECT_FALSE(FPackageFileAccess::TryAcquire(Paths, false));
	EXPECT_FALSE(Protected.Commit());
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{2}}, Main));
	Writer.reset();
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(Paths, false));
	{
		const auto Failure = Protected.Commit();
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
	const auto MainAlias = Root / "Unused" / ".." / "Alias.dasset";
	const std::array Both{Bulk, MainAlias};
	auto MainOwner = FPackageFileAccess::TryAcquire(MainPaths, true);
	ASSERT_TRUE(MainOwner);
	EXPECT_FALSE(FPackageFileAccess::TryAcquire(Both, true));
	// Failed multi-file admission must not retain its non-conflicting prefix.
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(BulkPaths, true));
	MainOwner.reset();
	{
		const std::array Aliases{Main, MainAlias};
		const auto Read = FPackageFileAccess::TryAcquire(Aliases, false);
		ASSERT_TRUE(Read);
		EXPECT_EQ(Read->GetPathCount(), 1u);
	}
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

TEST_F(FPackagePersistenceTests, WriterRejectsDuplicateDestinationsDuringStaging)
{
	const auto File = Root / "Same.bin";
	const FByteBuffer Original{std::byte{7}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Original, File));
	FFilePublicationStamp Stamp;
	ASSERT_TRUE(FFilePublicationStamp::Inspect(File, Stamp));
	std::vector<std::filesystem::path> Aliases{Root / "." / "Same.bin"};
	const auto Relative = File.lexically_relative(std::filesystem::current_path());
	if (!Relative.empty()) Aliases.push_back(Relative);
#ifdef _WIN32
	Aliases.push_back(Root / "sAME.bin");
#endif
	for (const auto& Alias : Aliases)
	{
		for (bool RemoveFirst : {false, true})
		{
			std::vector<FPackageWriteFile> Files{{File, Stamp, FByteBuffer{}}, {Alias, Stamp, std::nullopt}};
			if (RemoveFirst) std::ranges::reverse(Files);
			const auto Result = FPackageFileTransaction(std::move(Files)).Stage();
			ASSERT_TRUE(Result.Error);
			EXPECT_TRUE(Result.Error->Is(PackageWriteErrors::InvalidState));
			EXPECT_EQ(std::ranges::distance(std::filesystem::directory_iterator(Root)), 1);
			const auto Current = FFileHelper::LoadFileToArray(File);
			ASSERT_TRUE(Current);
			EXPECT_EQ(*Current, Original);
		}
	}
}

TEST_F(FPackagePersistenceTests, WriterRejectsResolvedAliasesBeforePublishingAnyMember)
{
	const auto Directory = Root / "Actual";
	const auto Link = Root / "Alias";
	std::filesystem::create_directory(Directory);
	std::error_code Error;
	std::filesystem::create_directory_symlink(Directory, Link, Error);
	if (Error) GTEST_SKIP() << "Directory symlinks are unavailable: " << Error.message();

	const auto First = Directory / "First.bin";
	const auto File = Directory / "Missing.bin";
	const auto Alias = Link / "Missing.bin";
	const std::array Paths{First, File, Alias};
	const FByteBuffer Bytes{std::byte{7}};
	{
		FPackageFileTransaction Write({{First, {}, Bytes}, {File, {}, Bytes}, {Alias, {}, std::nullopt}});
		ASSERT_TRUE(Write.Stage());
		const auto Result = Write.Commit();
		ASSERT_TRUE(Result.Error);
		EXPECT_TRUE(Result.Error->Is(PackageWriteErrors::InvalidState));
		EXPECT_FALSE(std::filesystem::exists(First));
		EXPECT_FALSE(std::filesystem::exists(File));
		EXPECT_TRUE(FPackageFileAccess::TryAcquire(Paths, true));
	}
	EXPECT_TRUE(std::filesystem::is_empty(Directory));
}

TEST_F(FPackagePersistenceTests, WriterRejectsMissingResizedOrRetimedStages)
{
	const auto Destination = Root / "Detached.bin";
	const FByteBuffer Original{std::byte{7}};
	for (int Change = 0; Change < 3; ++Change)
	{
		SCOPED_TRACE(Change);
		ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(Original, Destination));
		FFilePublicationStamp Expected;
		ASSERT_TRUE(FFilePublicationStamp::Inspect(Destination, Expected));
		const FByteBuffer Bytes{std::byte{1}, std::byte{2}};
		std::vector<FPackageWriteFile> Files;
		Files.push_back({Destination, Expected, Bytes});
		auto Write = std::make_unique<FPackageFileTransaction>(std::move(Files));
		ASSERT_TRUE(Write->Stage());
		const auto Stage = FindOtherFile(Destination);
		ASSERT_FALSE(Stage.empty());
		const auto StagedTime = std::filesystem::last_write_time(Stage);
		if (Change == 0) ASSERT_TRUE(std::filesystem::remove(Stage));
		else if (Change == 1)
		{
			std::filesystem::resize_file(Stage, Bytes.size() - 1);
			std::filesystem::last_write_time(Stage, StagedTime);
		}
		else if (Change == 2)
			std::filesystem::last_write_time(Stage, StagedTime + std::chrono::seconds(10));
		const auto Result = Write->Commit();
		ASSERT_TRUE(Result.Error);
		EXPECT_TRUE(Result.Error->Is(PackageWriteErrors::CorruptFile));
		EXPECT_EQ(Result.State, EPackageWriteState::NotCommitted);
		auto Current = FFileHelper::LoadFileToArray(Destination);
		ASSERT_TRUE(Current) << Current.error().GetMessage();
		EXPECT_EQ(*Current, Original);
		Write.reset();
		EXPECT_EQ(std::ranges::distance(std::filesystem::directory_iterator(Root)), 1);
		EXPECT_FALSE(std::filesystem::exists(Stage));
	}
}

TEST_F(FPackagePersistenceTests, WriterPublishesEmptyFile)
{
	const auto Destination = Root / "Empty.bin";
	FPackageFileTransaction Write({{Destination, {}, FByteBuffer{}}});
	ASSERT_TRUE(Write.Stage());
	ASSERT_TRUE(Write.Commit());
	EXPECT_EQ(std::filesystem::file_size(Destination), 0u);
	FFilePublicationStamp Stamp;
	ASSERT_TRUE(FFilePublicationStamp::Inspect(Destination, Stamp));
	FPackageFileTransaction Remove({{Destination, Stamp, std::nullopt}});
	ASSERT_TRUE(Remove.Stage());
	ASSERT_TRUE(Remove.Commit());
	EXPECT_FALSE(std::filesystem::exists(Destination));
}

TEST_F(FPackagePersistenceTests, RetiringAlternateExtensionRequiresUnchangedOwnedContent)
{
	ASSERT_TRUE(Package->Save(Options));
	auto Previous = Options.Destination;
	Previous.replace_extension(".dmap");
	std::filesystem::rename(Options.Destination, Previous);
	const auto Original = FFileHelper::LoadFileToArray(Previous);
	ASSERT_TRUE(Original);
	Asset->SaveHook = [&](FObjectPreSaveContext&) {
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{1}}, Previous));
	};
	Package->MarkDirty();
	const auto Failed = Package->Save(Options);
	ASSERT_TRUE(Failed.Error);
	EXPECT_TRUE(Failed.Error->Is(PackageWriteErrors::StaleData));
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
	EXPECT_EQ(std::filesystem::file_size(Previous), 1u);
	EXPECT_TRUE(Package->IsDirty());
	Asset->SaveHook = {};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Original, Previous));
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_FALSE(std::filesystem::exists(Previous));
	EXPECT_TRUE(std::filesystem::exists(Options.Destination));
}

TEST_F(FPackagePersistenceTests, ChangesDuringSerializationCannotBeOverwritten)
{
	const FByteBuffer Other{std::byte{7}};
	Asset->SaveHook = [&](FObjectPreSaveContext&) {
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Other, Options.Destination));
	};
	const auto Result = Package->Save(Options);
	ASSERT_TRUE(Result.Error);
	EXPECT_TRUE(Result.Error->Is(PackageWriteErrors::StaleData));
	EXPECT_TRUE(Package->IsDirty());
	const auto Contents = FFileHelper::LoadFileToArray(Options.Destination);
	ASSERT_TRUE(Contents);
	EXPECT_EQ(*Contents, Other);
}

TEST_F(FPackagePersistenceTests, SynchronousWriteFailurePreservesDirtyFlag)
{
	const auto Blocker = Root / "Blocked";
	ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(FByteBuffer{std::byte{1}}, Blocker));
	Options.Destination = Blocker / "Package.dasset";
	EXPECT_FALSE(Package->Save(Options));
	EXPECT_TRUE(Package->IsDirty());
}
TEST_F(FPackagePersistenceTests, ReplacementRetainsOriginalWhenRestorationIsBlocked)
{
	FFileReplacement File{Options.Destination, Root / "new", Root / "previous"};
	const FByteBuffer Original{std::byte{1}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Original, File.Destination));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer(2), File.Staged));
	ASSERT_TRUE(File.Publish());
	ASSERT_TRUE(std::filesystem::remove(File.Destination));
	ASSERT_TRUE(std::filesystem::create_directory(File.Destination));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Original, File.Destination / "Blocker"));
	EXPECT_FALSE(File.Rollback());
	EXPECT_EQ(FFileHelper::LoadFileToArray(File.Backup).value(), Original);
}

TEST_F(FPackagePersistenceTests, KeepDirtyPreservesTheCurrentFlagAndBroadcastsOnSuccess)
{
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	Options.bKeepDirty = true;
	ASSERT_TRUE(Package->Save(Options));
	EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty();
	auto Operation = Package->SaveAsync(Options);
	ASSERT_TRUE(Operation.IsValid());
	ASSERT_TRUE(FinishSave(Operation));
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 2);
}

TEST_F(FPackagePersistenceTests, PartialSnapshotsPreserveAuthoredState)
{
	auto* Child = NewObject<DPersistedObject>(Asset, "Excluded");
	ASSERT_TRUE(Package->Save(Options));
	const FObjectKey Key(Child);
	ASSERT_TRUE(Package->HasDiskExport(Key));
	const auto Digest = Package->GetDiskImageDigest();
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	auto Overrides = std::make_shared<FObjectSaveOverrides>();
	ASSERT_TRUE(Overrides->AddObjectOmission(*Child));
	for (bool Async : {false, true})
	{
		for (int Case = 0; Case < 4; ++Case)
		{
			SCOPED_TRACE(std::format("async={}, case={}", Async, Case));
			Options.Capture = {};
			switch (Case)
			{
			case 0: Options.Capture.ObjectFilter = [Child](const DObject* Object) { return Object != Child; }; break;
			case 1: Options.Capture.PropertyFilter = [](const DObject*, const FProperty*) { return true; }; break;
			case 2: Options.Capture.SaveOverrides = Overrides; break;
			case 3: Options.Capture.bCooking = true; Options.Capture.Target = {"Test", "Development"}; break;
			}
			Options.Destination = Root / "Snapshot.dasset";
			Package->MarkDirty();
			if (Async)
			{
				auto Save = Package->SaveAsync(Options);
				EXPECT_TRUE(Package->IsDirty());
				ASSERT_TRUE(FinishSave(Save));
			}
			else ASSERT_TRUE(Package->Save(Options));
			if (Case == 0) EXPECT_EQ(Read().Exports.size(), 1u);
			EXPECT_TRUE(Package->IsDirty());
			EXPECT_TRUE(Package->HasDiskExport(Key));
			EXPECT_EQ(Package->GetDiskImageDigest(), Digest);
			EXPECT_EQ(Saved.Count, 0);
		}
	}
}

TEST_F(FPackagePersistenceTests, ShutdownDuringPreSaveRejectsCapturedWrite)
{
	Asset->SaveHook = [](FObjectPreSaveContext&) { DPackage::CloseAsyncSaves(); };
	auto Rejected = Package->SaveAsync(Options);
	DPackage::OpenAsyncSaves();
	ASSERT_TRUE(Rejected.IsCompleted());
	ASSERT_TRUE(Rejected.GetResult().Error);
	EXPECT_TRUE(Rejected.GetResult().Error->Is(PackageSaveErrors::ShuttingDown));
	EXPECT_FALSE(std::filesystem::exists(Options.Destination));
	EXPECT_TRUE(Package->IsDirty());
}

TEST_F(FPackagePersistenceTests, ReplayingCleanStateDuringSaveLeavesDifferentLiveContentDirty)
{
	ASSERT_TRUE(Package->Save(Options));
	const auto Original = Asset->Value;
	Asset->Value = 100;
	Package->MarkDirty();
	auto Save = Package->SaveAsync(Options);
	Asset->Value = Original;
	Package->SetDirtyFlag(false);
	ASSERT_TRUE(FinishSave(Save));
	EXPECT_TRUE(Package->IsDirty());
	auto Linker = Read();
	ASSERT_FALSE(Linker.Exports.empty());
	EXPECT_TRUE(std::ranges::any_of(Linker.Exports.front().Properties, [](const auto& Tag) { return Tag.Value.Signed == 100; }));
}

TEST_F(FPackagePersistenceTests, CaptureNeedsNoSchedulerOrOutputBackend)
{
	ShutdownTaskSystem();
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(CapturePackage(Package, Linker));
	ASSERT_EQ(Linker.Exports.size(), 1u);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(Package->HasDiskExport(FObjectKey(Asset)));
	EXPECT_EQ(Saved.Count, 0);
	EXPECT_TRUE(std::filesystem::is_empty(Root));
}

TEST_F(FPackagePersistenceTests, ListenerFailurePreservesFinalizedFile)
{
	const auto Handle = OnPackageSaved().AddLambda([this](DPackage& Saved) {
		if (&Saved == Package) throw std::runtime_error("Saved listener failed");
	});
	const auto Result = Package->Save(Options);
	OnPackageSaved().Remove(Handle);
	ASSERT_TRUE(Result);
	EXPECT_EQ(Result.State, EPackageWriteState::Committed);
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(Package->HasDiskExport(FObjectKey(Asset)));
	EXPECT_EQ(Read().Exports.size(), 1u);
}

TEST_F(FPackagePersistenceTests, CaptureValidationPreservesOutputAndOverrideIdentity)
{
	ObjectPackage::FLinkerTables Linker;
	Linker.Names.push_back("sentinel");
	const auto Missing = CapturePackage(nullptr, Linker);
	EXPECT_EQ(Missing.error().Reason, EPackageCaptureReason::MissingAssets);
	Options.Capture.bCooking = true;
	const auto Target = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
	EXPECT_EQ(Target.error().Reason, EPackageCaptureReason::CookTarget);
	Options.Capture.bCooking = false;
	auto Overrides = std::make_shared<FObjectSaveOverrides>();
	ASSERT_TRUE(Overrides->AddObjectOmission(*Asset));
	Options.Capture.SaveOverrides = Overrides;
	const auto Omitted = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
	EXPECT_EQ(Omitted.error().Reason, EPackageCaptureReason::OmittedAsset);
	EXPECT_EQ(Omitted.error().ObjectPath, Asset->GetObjectPath());
	Overrides.reset();
	Options.Capture.SaveOverrides.reset();
	EXPECT_EQ(Omitted.error().ObjectPath, Asset->GetObjectPath());
	EXPECT_EQ(Linker.Names, (std::vector<std::string>{"sentinel"}));
}

TEST_F(FPackagePersistenceTests, CaptureRejectionTaskRetainsArchiveContext)
{
	Asset->CaptureHook = [](FStructuredArchive::FRecord& Record) {
		uint32 Value = 12;
		Record.GetArchive().SerializeRawBytes(std::as_writable_bytes(std::span{&Value, 1}));
	};
	ObjectPackage::FLinkerTables Linker;
	Linker.Names.push_back("sentinel");
	const auto Result = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
	EXPECT_EQ(Result.error().Reason, EPackageCaptureReason::RawOutsideField);
	EXPECT_EQ(Result.error().ArchiveCode, EArchiveFailureCode::MalformedSerializer);
	EXPECT_EQ(Result.error().ObjectPath, Asset->GetObjectPath());
	EXPECT_FALSE(Result.error().ArchivePath.empty());
	EXPECT_EQ(Linker.Names, (std::vector<std::string>{"sentinel"}));
	FSavePackageResult Admission;
	{
		auto Rejected = Package->SaveAsync(Options);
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
	Asset->CaptureHook = [](FStructuredArchive::FRecord& Record) {
		int32 Value = 42;
		SerializeField(Record, {FName("DPersistedObject"), FName("Optional"),
			FArchiveLogicalTypeDescriptor::Scalar(true, 32)}, Value);
	};
	FLinkerTables Linker;
	ASSERT_TRUE(CapturePackage(Package, Linker, Options.Mode, Options.Capture));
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
	Asset->CaptureHook = [](FStructuredArchive::FRecord& Record) {
		using Type = FArchiveLogicalTypeDescriptor;
		auto Write = [](FStructuredArchive::FRecord& Node, const char* Owner, const char* Name, int32 Value) {
			SerializeField(Node, {FName(Owner), FName(Name), Type::Scalar(true, 32)}, Value);
		};
		uint64 Count = 1;
		SerializeArrayField(Record, {FName("DPersistedObject"), FName("Reference"), Type::Array(Type::Struct(FName("NativeData"), 1))},
			Count, 1, [](auto&, uint64) { FAIL() << "Filtered field visited"; });
		Write(Record, "ZBase", "Value", 99);
		SerializeStructField(Record, {FName("DPersistedObject"), FName("Data"), Type::Struct(FName("NativeData"), 1)},
			[&](auto& Child) {
				Write(Child, "NativeData", "Field_2", 2);
				Write(Child, "NativeData", "Field_10", 10);
				Write(Child, "NativeData", "Field_11", 11);
				Write(Child, "NativeData", "Alpha", 1);
			});
	};
	FLinkerTables Captured, Loaded;
	const auto Result = CapturePackage(Package, Captured, Options.Mode, Options.Capture);
	ASSERT_TRUE(Result) << ToString(Result.error());
	FByteBuffer Main, Bulk;
	ASSERT_TRUE(WritePackage(Captured, Main, Bulk));
	ASSERT_TRUE(ReadPackage(Main, Bulk, Path, Loaded));
	const auto& Fields = Loaded.Exports.front().Properties;
	ASSERT_EQ(Fields.size(), 3u);
	EXPECT_FALSE(Fields[0].bNative);
	EXPECT_EQ(Fields[0].DeclaringType, "DPersistedObject");
	EXPECT_EQ(Fields[0].Value.Signed, 7);
	ASSERT_EQ(Fields[1].FieldName, "Data");
	EXPECT_TRUE(Fields[1].bNative);
	EXPECT_TRUE(Fields[2].bNative);
	EXPECT_EQ(Fields[2].DeclaringType, "ZBase");
	EXPECT_EQ(Fields[2].Value.Signed, 99);
	const auto& Nested = Fields[1].Value.Properties;
	ASSERT_EQ(Nested.size(), 4u);
	EXPECT_TRUE(std::ranges::all_of(Nested, [](const auto& Field) { return Field.bNative; }));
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
	Asset->CaptureHook = [](FStructuredArchive::FRecord& Record) {
		using Type = FArchiveLogicalTypeDescriptor;
		SerializeStructField(Record, {FName("DPersistedObject"), FName("Data"), Type::Struct(FName("NativeData"), 7)},
			[](auto& Child) {
				int16 Mode = -42;
				SerializeField(Child, {FName("NativeData"), FName("Mode"), Type::Enum(FName("NativeMode"), true, 16)}, Mode);
			});
	};
	FLinkerTables Captured, Loaded;
	ASSERT_TRUE(CapturePackage(Package, Captured, Options.Mode, Options.Capture));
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
	const auto Result = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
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
	const auto Invalid = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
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
	const auto Result = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
	ASSERT_TRUE(Result) << ToString(Result.error());
	ASSERT_EQ(Linker.Exports.size(), 1u);
	EXPECT_TRUE(Linker.Imports.empty());
	const auto& Fields = Linker.Exports.front().Properties;
	const auto It = std::ranges::find_if(Fields, [](const auto& Tag) { return Tag.FieldName == "Reference"; });
	ASSERT_NE(It, Fields.end());
	EXPECT_TRUE(It->Value.Reference.IsNull());
	EXPECT_EQ(Asset->Reference.Get(), Leaf);
}

TEST_F(FPackagePersistenceTests, CookFollowsCyclesAndOutersWithoutSerializingUnreachableObjects)
{
	Options.Capture.bCooking = true;
	Options.Capture.Target = {"Windows", "Game"};
	auto* Unused = NewObject<DPersistedObject>(Asset, "Unused");
	Unused->CaptureHook = [](FStructuredArchive::FRecord& Record) { Record.GetArchive().Fail(EArchiveFailureCode::InvalidData, "Unreachable export"); };
	auto* Parent = NewObject<DObject>(Asset, "Parent");
	auto* Leaf = NewObject<DPersistedObject>(Parent, "Leaf");
	auto* Bridge = NewObject<DPersistedObject>(Asset, "Bridge");
	NewObject<DPersistedObject>(Package, "Sibling", EObjectFlags::Public);
	Asset->Reference = Bridge;
	Bridge->Reference = Leaf;
	Leaf->Reference = Bridge;

	ObjectPackage::FLinkerTables Linker;
	auto Capture = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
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
	Options.Capture.bRetainEditorOnlyData = true;
	EXPECT_FALSE(CapturePackage(Package, Linker, Options.Mode, Options.Capture));
	EXPECT_EQ(Linker.Exports.size(), 5u);
}

TEST_F(FPackagePersistenceTests, CaptureDistinguishesUnrelatedChangesFromExportMutation)
{
	Options.Mode = EPackageSaveMode::Complete;
	Asset->SaveHook = [](FObjectPreSaveContext&) { (void)NewObject<DObject>(); };
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(CapturePackage(Package, Linker, Options.Mode, Options.Capture));
	Asset->SaveHook = {};
	auto* Sibling = NewObject<DPersistedObject>(Package, "Sibling", EObjectFlags::Public);
	Asset->CaptureHook = [Sibling](FStructuredArchive::FRecord&) {
		Sibling->SetTransient(true);
	};
	const auto Result = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Reason, EPackageCaptureReason::SelectionMutation);
	EXPECT_EQ(Linker.Exports.size(), 1u);
}

TEST_F(FPackagePersistenceTests, CaptureRejectsInconsistentBulkSizes)
{
	Asset->CaptureHook = [](FStructuredArchive::FRecord& Record) {
		FArchiveBulkDataValue Bulk{.PayloadId = {1, 2, 3, 4}, .LogicalSize = 9, .StoredSize = 8};
		SerializeBulkField(Record, {FName("DPersistedObject"), FName("BrokenBulk"), FArchiveLogicalTypeDescriptor::BulkData()},
			Bulk, {.ElementSize = 1, .Alignment = 16});
	};
	ObjectPackage::FLinkerTables Linker;
	const auto Bulk = CapturePackage(Package, Linker, Options.Mode, Options.Capture);
	EXPECT_EQ(Bulk.error().Reason, EPackageCaptureReason::BulkMetadata);
	EXPECT_EQ(Bulk.error().Actual, 0u);
	EXPECT_EQ(Bulk.error().Expected, 9u);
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
		auto Nested = Package->SaveAsync(Options);
		ASSERT_TRUE(Nested.IsCompleted());
		ASSERT_TRUE(Nested.GetResult().Error);
		EXPECT_TRUE(Nested.GetResult().Error->Is(PackageSaveErrors::Busy));
	});
	auto Save = Package->SaveAsync(Options);
	DPackage::WaitForAsyncFileWrites();
	EXPECT_TRUE(Save.Wait(5.0));
	OnPackageSaved().Remove(Handle);
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_TRUE(Save.GetResult());
	EXPECT_EQ(Notifications, 1);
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
