#include "DObject/TransactionDiff.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/TransactionObjectAnnotation.h"
#include "DObject/WeakObjectPtr.h"
#include "NativeDObjectTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	class FStateTestAnnotation final : public ITransactionObjectAnnotation
	{
	public:
		FStateTestAnnotation(int32 InValue, DObject* InHard, size_t InBytes) : Value(InValue), Hard(InHard), Bytes(InBytes) {}
		auto AddReferencedObjects(FReferenceCollector& Collector) -> void override { Hard.AddReferencedObjects(Collector); }
		auto GetAllocatedSize() const -> size_t override { return Bytes; }
		int32 Value = 0;
		FPersistentObjectRef Hard;
		size_t Bytes = 0;
	};

	class DTransactionStateObject final : public DObject
	{
	public:
		explicit DTransactionStateObject(const FObjectInitializer& Initializer = FObjectInitializer::Get()) : DObject(Initializer) {}
		static void __DefaultConstructor(const FObjectInitializer& Initializer) { new (Initializer.GetObj()) DTransactionStateObject(Initializer); }
		static auto StaticClass() -> DClass*
		{
			static DClass* Class = [] {
				auto* Result = new DClass(EC_StaticConstructor, "Tests::DTransactionStateObject",
					sizeof(DTransactionStateObject), alignof(DTransactionStateObject), EObjectFlags::NoFlags,
					EClassFlags::NoClassDefaultObject, EClassCastFlags::DClass,
					(DClass::ClassConstructorType)InternalConstructor<DTransactionStateObject>);
				Result->SetSuperStructBase(DObject::StaticClass());
				Result->SetTypeNames("DTransactionStateObject", "", "");
				auto Make = [&](const char* Name, size_t Offset, EPropertyFlags Flags) {
					auto* Field = new FNumericProperty(FFieldVariant(Result), Name, EObjectFlags::NoFlags,
						Flags, 1, static_cast<uint16>(Offset), sizeof(int32), DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
					const auto Ops = DurinCodeGen::MakePropertyValueOps<int32>();
					Field->SetValueLifecycle(Ops.ValueSize, Ops.ValueAlignment, Ops.InitializeValue, Ops.DestroyValue, Ops.CopyConstructValue, Ops.CopyAssignValue);
					return Field;
				};
				auto* Count = Make("Count", STRUCT_OFFSET_UINT16(DTransactionStateObject, Count), EPropertyFlags::Edit);
				auto* Session = Make("Session", STRUCT_OFFSET_UINT16(DTransactionStateObject, Session), EPropertyFlags::Transient);
				auto* Ignored = Make("Ignored", STRUCT_OFFSET_UINT16(DTransactionStateObject, Ignored), EPropertyFlags::NonTransactional);
				auto* Deprecated = Make("Deprecated", STRUCT_OFFSET_UINT16(DTransactionStateObject, Deprecated), EPropertyFlags::Deprecated);
				auto* Text = new FStringProperty(FFieldVariant(Result), "Text", EObjectFlags::NoFlags, EPropertyFlags::Edit,
					1, STRUCT_OFFSET_UINT16(DTransactionStateObject, Text), sizeof(std::string), DurinCodeGen::EPropertyGenFlags::String, nullptr);
				const auto TextOps = DurinCodeGen::MakePropertyValueOps<std::string>();
				Text->SetValueLifecycle(TextOps.ValueSize, TextOps.ValueAlignment, TextOps.InitializeValue, TextOps.DestroyValue, TextOps.CopyConstructValue, TextOps.CopyAssignValue);
				Count->SetNext(Session); Session->SetNext(Ignored); Ignored->SetNext(Deprecated); Deprecated->SetNext(Text); Result->SetChildProperties(Count);
				Result->Register(DClass::StaticClass, "", "DTransactionStateObject");
				return Result;
			}();
			return Class;
		}
		auto Serialize(FArchive& Ar) -> void override
		{
			if (CaptureTrace && Ar.IsSaving()) CaptureTrace->push_back("serialize");
			DObject::Serialize(Ar);
			{
				auto Type = FArchiveLogicalTypeDescriptor::Scalar(true, 32);
				Type.NativeFieldVersion = NativeVersion;
				auto Field = EnterArchiveField(Ar, {StaticClass()->GetQualifiedName(), "Native", Type});
				Ar << Native;
			}
			{
				auto Field = EnterArchiveField(Ar, {StaticClass()->GetQualifiedName(), "NativeHard", FArchiveLogicalTypeDescriptor::Object()});
				SerializeArchiveObjectReference(Ar, NativeHard);
			}
			{
				auto Field = EnterArchiveField(Ar, {StaticClass()->GetQualifiedName(), "NativeWeak", FArchiveLogicalTypeDescriptor::WeakObject()});
				SerializeArchiveWeakObjectReference(Ar, NativeWeak.GetBase());
			}
			Ar << RawNative;
			if (Ar.IsLoading() && bFailLoadOnce) { bFailLoadOnce = false; Ar.SetError("Injected object serialization load failure."); }
			if (Ar.IsLoading() && bThrowLoadOnce) { bThrowLoadOnce = false; throw std::runtime_error("Injected native serialization exception."); }
		}
		auto AddReferencedObjects(FReferenceCollector& Collector) -> void override
		{
			DObject::AddReferencedObjects(Collector);
			if (NativeHard) Collector.AddReferencedObject(NativeHard);
			if (ManagedState) ManagedState->AddReferencedObjects(Collector);
		}
		auto FindOrCreateTransactionAnnotation() const -> std::shared_ptr<ITransactionObjectAnnotation> override
		{
			if (!bEnableAnnotation) return {};
			++AnnotationCaptures;
			if (CaptureTrace) CaptureTrace->push_back("annotation");
			auto Result = std::make_shared<FStateTestAnnotation>(AnnotationValue, AnnotationHard, AnnotationBytes);
			if (bRequestCollectionDuringAnnotation) RequestGarbageCollection();
			return Result;
		}
		int32 Count = 0, Session = 0, Ignored = 0, Native = 0, Deprecated = 0;
		int32 RawNative = 0;
		std::string Text;
		DObject* NativeHard = nullptr;
		TWeakObjectPtr<DObject> NativeWeak;
		bool bFailLoadOnce = false, bThrowLoadOnce = false;
		uint32 NativeVersion = 1;
		bool bEnableAnnotation = false, bRequestCollectionDuringAnnotation = false;
		mutable uint32 AnnotationCaptures = 0;
		int32 AnnotationValue = 0;
		DObject* AnnotationHard = nullptr;
		size_t AnnotationBytes = sizeof(FStateTestAnnotation);
		std::vector<std::string>* CaptureTrace = nullptr;
		std::optional<FDiffableObject> ManagedState;
	};
}

TEST(FTransactionSerializationTests, NativeTransferDoesNotAcquireAnnotations)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	Object->bEnableAnnotation = true;
	Object->Count = 11; Object->Session = 12; Object->Native = 13; Object->Ignored = 14;
	auto Captured = CaptureSerializedObject(*Object); ASSERT_TRUE(Captured);
	EXPECT_EQ(Object->AnnotationCaptures, 0u);
	Object->Count = 21; Object->Session = 22; Object->Native = 23; Object->Ignored = 24;
	LoadSerializedObject(*Object, *Captured);
	EXPECT_EQ(Object->Count, 11); EXPECT_EQ(Object->Session, 12); EXPECT_EQ(Object->Native, 13);
	EXPECT_EQ(Object->Ignored, 24);
	EXPECT_EQ(Object->AnnotationCaptures, 0u);
}

TEST(FTransactionSerializationTests, PropertySnapshotSerializesOnlySelectedReflectedFields)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	auto Baseline = CaptureSerializedObject(*Object);
	ASSERT_TRUE(Baseline);
	Object->Text.assign(4096, 'x');
	auto CountOnly = DiffUtil::CapturePropertySnapshot(*Object, *Baseline, std::array{FName("Count")});
	ASSERT_TRUE(CountOnly);
	ASSERT_EQ(CountOnly->SerializedTaggedData.size(), 1u);
	EXPECT_EQ(CountOnly->SerializedTaggedData.front().Name, FName("Count"));
	EXPECT_EQ(CountOnly->SerializedObject->SerializedData->size(), sizeof(Object->Count));
	auto All = DiffUtil::CapturePropertySnapshot(*Object, *Baseline, {});
	ASSERT_TRUE(All);
	EXPECT_GT(All->SerializedObject->SerializedData->size(), Object->Text.size());
	for (const auto& Field : All->SerializedTaggedData) EXPECT_TRUE(Field.bReflected);
}

TEST(FTransactionSerializationTests, FailedTransferReportsErrorAfterWritingCapturedState)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	Object->Count = 31;
	auto Captured = CaptureSerializedObject(*Object); ASSERT_TRUE(Captured);
	Object->Count = 41;
	Object->bFailLoadOnce = true;
	EXPECT_THROW(LoadSerializedObject(*Object, *Captured), std::runtime_error);
	EXPECT_EQ(Object->Count, 31);
}

TEST(FTransactionSerializationTests, VirtualSerializationIncludesNativeAndTransientButNotExcludedFields)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	Object->Count = 3; Object->Session = 4; Object->Ignored = 5; Object->Native = 6;
	auto Before = CaptureSerializedObject(*Object);
	ASSERT_TRUE(Before) << Before.error();
	Object->Count = 30; Object->Session = 40; Object->Ignored = 50; Object->Native = 60; Object->Deprecated = 70;
	LoadSerializedObject(*Object, *Before);
	EXPECT_EQ(Object->Count, 3); EXPECT_EQ(Object->Session, 4); EXPECT_EQ(Object->Ignored, 50); EXPECT_EQ(Object->Native, 6);
	EXPECT_EQ(Object->Deprecated, 70);
	EXPECT_TRUE(std::ranges::any_of(Before->SerializedTaggedData, [](const auto& Field) { return Field.Name == FName("Native") && !Field.bReflected; }));
	EXPECT_TRUE(std::ranges::any_of(Before->SerializedTaggedData, [](const auto& Field) { return Field.Name == FName("Count") && Field.bReflected; }));
	size_t Bytes = 0;
	EXPECT_TRUE(Before->TryGetAllocatedSize(Bytes)); EXPECT_GT(Bytes, 0u);
}

TEST(FTransactionSerializationTests, RestoresExactNameOuterAndTransientWithoutResurrection)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DObject> FirstOuter(NewObject<DObject>());
	TStrongObjectPtr<DObject> SecondOuter(NewObject<DObject>());
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>(FirstOuter.Get(), "Original"));
	const auto Key = FObjectKey(Object.Get());
	auto Before = CaptureSerializedObject(*Object); ASSERT_TRUE(Before);
	Object->Rename("Edited"); Object->SetOuterPrivate(SecondOuter.Get()); Object->SetFlags(EObjectFlags::Public | EObjectFlags::Transient);
	LoadSerializedObject(*Object, *Before);
	EXPECT_EQ(Object->GetFName(), FName("Original")); EXPECT_EQ(Object->GetOuter(), FirstOuter.Get());
	EXPECT_TRUE(Object->HasAnyObjectFlags(EObjectFlags::Public));
	EXPECT_FALSE(Object->HasAnyObjectFlags(EObjectFlags::Transient));
	EXPECT_EQ(FObjectKey(Object.Get()), Key);
	auto* GarbageObject = Object.Get();
	MarkAsGarbage(GarbageObject);
	ASSERT_NO_THROW(LoadSerializedObject(*GarbageObject, *Before));
	EXPECT_TRUE(GarbageObject->IsGarbage());
}

TEST(FTransactionSerializationTests, NameConflictIsDisplacedOnlyWhenLoadingTheHistoricalIdentity)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>(Outer.Get(), "Reserved"));
	auto Before = CaptureSerializedObject(*Object); ASSERT_TRUE(Before);
	Object->Rename("Moved"); Object->Count = 7;
	TStrongObjectPtr<DObject> Impostor(NewObject<DObject>(Outer.Get(), "Reserved"));
	TStrongObjectPtr<DObject> ExistingSuffix(NewObject<DObject>(Outer.Get(), "Reserved_1"));
	EXPECT_EQ(Impostor->GetFName(), FName("Reserved"));
	LoadSerializedObject(*Object, *Before);
	EXPECT_EQ(Object->GetFName(), FName("Reserved"));
	EXPECT_NE(Impostor->GetFName(), Object->GetFName());
	EXPECT_NE(Impostor->GetFName(), ExistingSuffix->GetFName());
	EXPECT_EQ(Impostor->GetOuter(), Outer.Get());
}

TEST(FTransactionSerializationTests, RestoringRootNameRespectsItsCurrentOccupant)
{
	Testing::InitializeDObjectSystemForTests();
	const FName OriginalName("/Temp/Tests/OriginalTransactionRoot");
	TStrongObjectPtr<DPackage> Original(NewObject<DPackage>(nullptr, OriginalName));
	auto Before = CaptureSerializedObject(*Original);
	ASSERT_TRUE(Before);
	ASSERT_TRUE(Original->Rename("/Temp/Tests/MovedTransactionRoot"));
	TStrongObjectPtr<DPackage> Other(NewObject<DPackage>(nullptr, OriginalName));
	const FObjectKey OriginalKey(Original.Get());
	const FObjectKey OtherKey(Other.Get());
	ASSERT_NO_THROW(LoadSerializedObject(*Original, *Before));
	EXPECT_NE(Other->GetFName(), OriginalName);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(nullptr, Other->GetFName()), Other.Get());
	EXPECT_EQ(OtherKey.ResolveObjectPtr(), Other.Get());
	EXPECT_EQ(OriginalKey.ResolveObjectPtr(), Original.Get());
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(nullptr, OriginalName), Original.Get());
}

TEST(FTransactionSerializationTests, OuterCycleFailsBeforeDisplacingHistoricalOccupant)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DObject> Parent(NewObject<DObject>());
	auto* Target = NewObject<DTransactionStateObject>(Parent.Get(), "Slot");
	auto Before = CaptureSerializedObject(*Target);
	ASSERT_TRUE(Before);
	ASSERT_TRUE(Target->Rename("Moved", GetTransientPackage()));
	ASSERT_TRUE(Parent->Rename(NAME_None, Target));
	auto* Occupant = NewObject<DObject>(Parent.Get(), "Slot");
	EXPECT_THROW(LoadSerializedObject(*Target, *Before), std::runtime_error);
	EXPECT_EQ(Target->GetOuter(), GetTransientPackage());
	EXPECT_EQ(Parent->GetOuter(), Target);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Parent.Get(), "Slot"), Occupant);
}

TEST(FTransactionSerializationTests, ExpiredHistoricalOuterCannotFallBackToCurrentOuter)
{
	Testing::InitializeDObjectSystemForTests();
	auto* Parent = NewObject<DObject>();
	TStrongObjectPtr<DTransactionStateObject> Target(NewObject<DTransactionStateObject>(Parent, "Original"));
	auto Before = CaptureSerializedObject(*Target);
	ASSERT_TRUE(Before);
	ASSERT_TRUE(Target->Rename("MovedFromExpiredOuter", GetTransientPackage()));
	MarkAsGarbage(Parent);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(Before->ObjectInfo.Outer.Get(), nullptr);
	EXPECT_THROW(LoadSerializedObject(*Target, *Before), std::runtime_error);
	EXPECT_EQ(Target->GetFName(), FName("MovedFromExpiredOuter"));
	EXPECT_EQ(Target->GetOuter(), GetTransientPackage());
}

TEST(FTransactionSerializationTests, TemplateOccupantKeepsItsConstructionIdentity)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DObject> Owner(NewObject<DObject>());
	auto* Object = NewObject<DTransactionStateObject>(Owner.Get(), "Slot");
	auto Before = CaptureSerializedObject(*Object);
	ASSERT_TRUE(Before);
	ASSERT_TRUE(Object->Rename("Moved"));
	auto* Template = NewObject<DObject>(Owner.Get(), "Slot", EObjectFlags::DefaultSubobject);
	ASSERT_TRUE(Template->IsTemplateObject());
	EXPECT_THROW(LoadSerializedObject(*Object, *Before), std::runtime_error);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), "Slot"), Template);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), "Moved"), Object);
}

TEST(FTransactionSerializationTests, CollectorOwnedStateRetainsHardAndWeakFieldTargets)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	TStrongObjectPtr<DTransactionStateObject> Owner(NewObject<DTransactionStateObject>());
	Object->NativeHard = NewObject<DObject>();
	auto* Weak = NewObject<DObject>(); Object->NativeWeak = Weak;
	const auto HardKey = FObjectKey(Object->NativeHard); const auto WeakKey = FObjectKey(Weak);
	auto State = CaptureSerializedObject(*Object); ASSERT_TRUE(State);
	Owner->ManagedState = std::move(*State); Object->NativeHard = nullptr; Object->NativeWeak = nullptr;
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_NE(ResolveObjectKey(HardKey), nullptr); EXPECT_NE(ResolveObjectKey(WeakKey), nullptr);
	LoadSerializedObject(*Object, *Owner->ManagedState);
	EXPECT_EQ(Object->NativeHard, ResolveObjectKey(HardKey)); EXPECT_EQ(Object->NativeWeak.Get(), Weak);
	EXPECT_EQ(Object->NativeWeak.GetBase().GetKey(), WeakKey);
	Object->NativeHard = nullptr; Owner->ManagedState.reset(); CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(ResolveObjectKey(HardKey), nullptr);
	EXPECT_EQ(ResolveObjectKey(WeakKey), nullptr);
}

TEST(FTransactionSerializationTests, WeakReplayDistinguishesRegisteredGarbageFromDestroyedGenerations)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	auto* Target = NewObject<DObject>();
	const FObjectKey Key(Target);
	Object->NativeWeak = Target;
	MarkAsGarbage(Target);
	ASSERT_EQ(Object->NativeWeak.Get(), nullptr);
	ASSERT_EQ(GDObjectArray.Resolve(Key), Target);
	auto Registered = CaptureSerializedObject(*Object);
	ASSERT_TRUE(Registered);
	Object->NativeWeak = nullptr;
	LoadSerializedObject(*Object, *Registered);
	EXPECT_EQ(Object->NativeWeak.GetBase().GetKey(), Key);

	// A local snapshot outside collector traversal does not retain the target.
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(GDObjectArray.Resolve(Key), nullptr);
	auto Expired = CaptureSerializedObject(*Object);
	ASSERT_TRUE(Expired);
	for (const auto* Snapshot : {&*Registered, &*Expired})
	{
		Object->NativeWeak = Object.Get();
		LoadSerializedObject(*Object, *Snapshot);
		EXPECT_TRUE(Object->NativeWeak.GetBase().GetKey().IsNull());
	}
}

TEST(FTransactionSerializationTests, NativeLoadExceptionPreservesItsDiagnosticAndAppliedWrites)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	auto Capture = CaptureSerializedObject(*Object); ASSERT_TRUE(Capture);
	Object->Count = 17; Object->Native = 27;
	Object->bThrowLoadOnce = true;
	EXPECT_THROW(LoadSerializedObject(*Object, *Capture), std::runtime_error);
	EXPECT_EQ(Object->Count, 0); EXPECT_EQ(Object->Native, 0);
}

TEST(FTransactionSerializationTests, LoadingRejectsIncompatibleNativeSchemaAndExpiredHardReference)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	TStrongObjectPtr<DObject> Reference(NewObject<DObject>());
	Object->NativeHard = Reference.Get();
	auto State = CaptureSerializedObject(*Object); ASSERT_TRUE(State);
	Object->Count = 8; Object->Native = 9; Object->NativeVersion = 2;
	EXPECT_THROW(LoadSerializedObject(*Object, *State), std::runtime_error);
	Object->NativeVersion = 1;
	MarkAsGarbage(Reference.Get());
	Object->NativeHard = Object.Get();
	Object->Count = 8; Object->Native = 9;
	EXPECT_THROW(LoadSerializedObject(*Object, *State), std::runtime_error);
	EXPECT_EQ(Object->Count, 0); EXPECT_EQ(Object->Native, 0);
	EXPECT_EQ(Object->NativeHard, Object.Get());
}

TEST(FTransactionDiffTests, DiffReportsActualFieldsNativeDataAndOriginalIdentity)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
	TStrongObjectPtr<DObject> NextOuter(NewObject<DObject>());
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>(Outer.Get(), "DiffOriginalName"));
	const auto OriginalPath = Outer->GetObjectPath();
	auto Before = DiffUtil::GetDiffableObject(*Object); ASSERT_TRUE(Before);
	Object->Count = 3; Object->Session = 4; Object->Ignored = 5; Object->Native = 7;
	Object->Rename("DiffNewName"); Object->SetOuterPrivate(NextOuter.Get());
	auto After = DiffUtil::GetDiffableObject(*Object); ASSERT_TRUE(After);
	auto Changes = DiffUtil::GenerateObjectDiff(*Before, *After); ASSERT_TRUE(Changes);
	EXPECT_TRUE(Changes->HasChanges()); EXPECT_TRUE(Changes->bNameChanged); EXPECT_TRUE(Changes->bOuterChanged); EXPECT_TRUE(Changes->bNonPropertyDataChanged);
	EXPECT_EQ(Changes->OriginalObject, FObjectKey(Object.Get())); EXPECT_EQ(Changes->OriginalName, FName("DiffOriginalName"));
	EXPECT_EQ(Changes->OriginalOuterPath, OriginalPath); EXPECT_EQ(Changes->OriginalClassPath, Object->GetClass()->GetQualifiedName().ToString());
	EXPECT_TRUE(std::ranges::contains(Changes->ChangedProperties, FName("Count")));
	EXPECT_TRUE(std::ranges::contains(Changes->ChangedProperties, FName("Session")));
	EXPECT_FALSE(std::ranges::contains(Changes->ChangedProperties, FName("Ignored")));
	EXPECT_FALSE(std::ranges::contains(Changes->ChangedProperties, FName("Native")));
}

TEST(FTransactionDiffTests, VariableReflectedRangesDoNotInventNativeChanges)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	auto Before = DiffUtil::GetDiffableObject(*Object); ASSERT_TRUE(Before);
	Object->Text = std::string(200, 'x');
	auto After = DiffUtil::GetDiffableObject(*Object); ASSERT_TRUE(After);
	auto Changes = DiffUtil::GenerateObjectDiff(*Before, *After); ASSERT_TRUE(Changes);
	EXPECT_EQ(Changes->ChangedProperties, (std::vector<FName>{"Text"})); EXPECT_FALSE(Changes->bNonPropertyDataChanged);
	Object->RawNative = 8;
	auto WithRaw = DiffUtil::GetDiffableObject(*Object); ASSERT_TRUE(WithRaw);
	auto Native = DiffUtil::GenerateObjectDiff(*After, *WithRaw); ASSERT_TRUE(Native);
	EXPECT_TRUE(Native->bNonPropertyDataChanged); EXPECT_TRUE(Native->ChangedProperties.empty());
}

TEST(FTransactionDiffTests, ResurrectionWithoutAClassDefaultReportsLiveData)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	ASSERT_EQ(Object->GetClass()->GetDefaultObject(), nullptr);
	auto Live = DiffUtil::GetDiffableObject(*Object); ASSERT_TRUE(Live);
	FDiffableObject Dead{.ObjectInfo = Live->ObjectInfo};
	Dead.ObjectInfo.bIsPendingKill = true;
	auto Change = DiffUtil::GenerateObjectDiff(Dead, *Live); ASSERT_TRUE(Change) << Change.error();
	EXPECT_TRUE(Change->bHasPendingKillChange);
	EXPECT_TRUE(Change->bNonPropertyDataChanged);
	EXPECT_TRUE(std::ranges::contains(Change->ChangedProperties, FName("Count")));
	EXPECT_FALSE(std::ranges::contains(Change->ChangedProperties, FName("Ignored")));
}

TEST(FTransactionDiffTests, DiffRejectsIncompatibleTargetsAndNativeSchemas)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	TStrongObjectPtr<DTransactionStateObject> Other(NewObject<DTransactionStateObject>());
	auto Before = DiffUtil::GetDiffableObject(*Object); auto Different = DiffUtil::GetDiffableObject(*Other);
	ASSERT_TRUE(Before); ASSERT_TRUE(Different); EXPECT_FALSE(DiffUtil::GenerateObjectDiff(*Before, *Different));
	Object->NativeVersion = 2;
	auto Changed = DiffUtil::GetDiffableObject(*Object); ASSERT_TRUE(Changed); EXPECT_FALSE(DiffUtil::GenerateObjectDiff(*Before, *Changed));
}

TEST(FTransactionDiffTests, SnapshotSupportsDiffAndLoadWithoutAcquiringAnnotations)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	Object->bEnableAnnotation = true;
	auto Before = CaptureSerializedObject(*Object);
	ASSERT_TRUE(Before);
	const auto Count = Object->Count;
	Object->Count = 7;
	auto Current = CaptureSerializedObject(*Object);
	ASSERT_TRUE(Current);
	auto Changes = DiffUtil::GenerateObjectDiff(*Before, *Current);
	ASSERT_TRUE(Changes);
	EXPECT_EQ(Changes->ChangedProperties, (std::vector<FName>{"Count"}));
	LoadSerializedObject(*Object, *Before);
	EXPECT_EQ(Object->Count, Count);
	EXPECT_EQ(Object->AnnotationCaptures, 0u);

	size_t OriginalBytes = 0, ReservedBytes = 0;
	ASSERT_TRUE(Before->TryGetAllocatedSize(OriginalBytes));
	auto& OuterPath = Before->ObjectInfo.Identity.OriginalOuterPath;
	const auto OriginalCapacity = OuterPath.capacity();
	OuterPath.reserve(4096);
	ASSERT_TRUE(Before->TryGetAllocatedSize(ReservedBytes));
	EXPECT_EQ(ReservedBytes, OriginalBytes + OuterPath.capacity() - OriginalCapacity);
}

TEST(FTransactionDiffTests, LargeSnapshotsSerializeOnceAndReleasePreviousPayloads)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	Object->Text.assign(1024u * 1024u, 'x');
	std::vector<std::string> Trace;
	Object->CaptureTrace = &Trace;
	std::weak_ptr<const FByteBuffer> PreviousBytes;
	size_t RetainedBytes = 0;
	for (uint32 Index = 0; Index < 32; ++Index)
	{
		Object->Count = static_cast<int32>(Index);
		auto Snapshot = CaptureSerializedObject(*Object);
		ASSERT_TRUE(Snapshot);
		EXPECT_TRUE(PreviousBytes.expired());
		EXPECT_EQ(Trace.size(), Index + 1u);
		const auto& Bytes = Snapshot->SerializedObject->SerializedData;
		EXPECT_GE(Bytes->size(), Object->Text.size());
		EXPECT_LT(Bytes->size(), Object->Text.size() + 4096u);
		size_t CurrentBytes = 0;
		ASSERT_TRUE(Snapshot->TryGetAllocatedSize(CurrentBytes));
		if (Index == 0) RetainedBytes = CurrentBytes;
		else EXPECT_EQ(CurrentBytes, RetainedBytes);
		PreviousBytes = Bytes;
	}
	EXPECT_TRUE(PreviousBytes.expired());
	Object->CaptureTrace = nullptr;
}

TEST(FTransactionDiffTests, InvalidAndOverlappingTaggedRangesRejectComparison)
{
	Testing::InitializeDObjectSystemForTests();
	TStrongObjectPtr<DTransactionStateObject> Object(NewObject<DTransactionStateObject>());
	auto Before = DiffUtil::GetDiffableObject(*Object); ASSERT_TRUE(Before);
	auto After = *Before;
	ASSERT_GE(After.SerializedTaggedData.size(), 2u);
	After.SerializedTaggedData[1].Begin = 0;
	EXPECT_FALSE(DiffUtil::GenerateObjectDiff(*Before, After));
	After = *Before; After.SerializedTaggedData[0].End = After.SerializedObject->SerializedData->size() + 1;
	EXPECT_FALSE(DiffUtil::GenerateObjectDiff(*Before, After));
}
