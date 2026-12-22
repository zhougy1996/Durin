#include "CoreMinimal.h"
#include "DObject/Package.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/FunctionParameters.h"
#include "DObject/ObjectKey.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "FunctionReflectionTestTypes.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::FunctionFixtures;

	class DPostInitProbe final : public DObject
	{
	public:
		enum class EFailure { None, Native, PostInit, RecursiveOverwrite };
		inline static EFailure NextFailure = EFailure::None;
		inline static FObjectKey ChildKey;
		const EFailure Failure = std::exchange(NextFailure, EFailure::None);

		explicit DPostInitProbe(const FObjectInitializer& Initializer) : DObject(Initializer)
		{
			EXPECT_EQ(GetClass(), Initializer.Class);
			EXPECT_EQ(GetOuter(), Initializer.Outer);
			EXPECT_EQ(GetFName(), Initializer.Name);
			EXPECT_EQ(GetConstructionPurpose(), Initializer.Purpose);
			if (Initializer.Purpose == EObjectConstructionPurpose::Generated)
				EXPECT_TRUE(HasAnyObjectFlags(EObjectFlags::Transient));
			if (Initializer.Outer && Initializer.Outer->HasAnyObjectFlags(EObjectFlags::Transactional))
				EXPECT_TRUE(HasAnyObjectFlags(EObjectFlags::Transactional));
			EXPECT_TRUE(FObjectKey(this).IsNull());
			EXPECT_FALSE(GDObjectArray.Contains(this));
			EXPECT_EQ(GetInternalFlags(), EObjectInternalFlags::None);
			EXPECT_FALSE(TStrongObjectPtr<DObject>(this));
			if (Failure == EFailure::RecursiveOverwrite)
			{
				(void)NewObject<DObject>(GetOuter(), GetFName());
			}
			else if (Failure != EFailure::None)
			{
				ChildKey = FObjectKey(NewObject<DObject>(this, "Nested"));
				EXPECT_FALSE(ChildKey.IsNull());
				if (Failure == EFailure::Native) throw EFailure::Native;
			}
			bConstructed = true;
		}
		~DPostInitProbe() override
		{
			// Both overwrite and final purge detach the slot before native destruction.
			EXPECT_TRUE(FObjectKey(this).IsNull());
			EXPECT_EQ(GetInternalFlags(), EObjectInternalFlags::None);
		}
		static void __DefaultConstructor(const FObjectInitializer& Initializer) { new (Initializer.GetObj()) DPostInitProbe(Initializer); }
		static auto StaticClass() -> DClass*
		{
			static auto* Class = [] {
				auto* Value = new DClass(EC_StaticConstructor, "Tests::PostInitProbe", sizeof(DPostInitProbe), alignof(DPostInitProbe),
					EObjectFlags::NoFlags, EClassFlags::NoClassDefaultObject, EClassCastFlags::DClass,
					(DClass::ClassConstructorType)InternalConstructor<DPostInitProbe>);
				Value->SetSuperStructBase(DObject::StaticClass()); Value->SetTypeNames("PostInitProbe", "", "");
				Value->Register(DClass::StaticClass, "", "PostInitProbe"); DObjectForceRegistration(Value); return Value;
			}();
			return Class;
		}
		auto PostInitProperties() -> void override
		{
			DObject::PostInitProperties();
			++Calls; ObservedValue = Value; ObservedName = GetFName(); ObservedOuter = GetOuter();
			LastKey = FObjectKey(this);
			EXPECT_TRUE(bConstructed); EXPECT_TRUE(IsValid(this));
			EXPECT_EQ(LastKey.ResolveObjectPtr(), this);
			if (Failure == EFailure::PostInit)
			{
				if (EscapedPin) EscapedPin->Reset(this);
				throw EFailure::PostInit;
			}
			RequestGarbageCollection(); EXPECT_TRUE(IsGarbageCollectionRequested()); EXPECT_TRUE(IsValid(this));
		}
		inline static TStrongObjectPtr<DObject>* EscapedPin = nullptr;
		inline static FObjectKey LastKey;
		bool bConstructed = false;
		uint32 Calls = 0;
		int32 Value = 37, ObservedValue = 0;
		FName ObservedName;
		DObject* ObservedOuter = nullptr;
	};
}

TEST(FCoreDObjectReflectionRegressionTests, PostInitPropertiesRunsOnceAfterConstructionAndIdentityRegistration)
{
	TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
	TStrongObjectPtr<DPostInitProbe> Object(NewObject<DPostInitProbe>(Outer.Get(), "PostInitObject"));
	ASSERT_TRUE(Object); EXPECT_EQ(Object->Calls, 1u); EXPECT_EQ(Object->ObservedValue, 37);
	EXPECT_EQ(Object->ObservedName, FName("PostInitObject")); EXPECT_EQ(Object->ObservedOuter, Outer.Get());
	EXPECT_EQ(DPostInitProbe::LastKey.ResolveObjectPtr(), Object.Get());
	CollectGarbage(Durin::EObjectFlags::Standalone); EXPECT_TRUE(Object);
}

TEST(FCoreDObjectReflectionRegressionTests, NameIndexTracksExactIdentityAcrossRenameMoveAndCollection)
{
	TStrongObjectPtr<DObject> Left(NewObject<DObject>());
	TStrongObjectPtr<DObject> Right(NewObject<DObject>());
	const FName Numbered("Marker_7");
	const FName Literal("Marker_7", -1);
	ASSERT_NE(Numbered, Literal);
	auto* Moving = NewObject<DObject>(Left.Get(), Numbered);
	auto* Sibling = NewObject<DObject>(Left.Get(), Literal);
	auto* Other = NewObject<DObject>(Right.Get(), Numbered);
	ASSERT_NE(Moving, Sibling);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Left.Get(), Numbered), Moving);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Left.Get(), Literal), Sibling);
	EXPECT_TRUE(GDObjectArray.IsObjectNameAvailable(Left.Get(), Numbered, Moving));
	EXPECT_FALSE(Moving->Rename(Numbered, Right.Get()));
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Right.Get(), Numbered), Other);

	ASSERT_TRUE(Moving->Rename("Renamed"));
	EXPECT_TRUE(GDObjectArray.IsObjectNameAvailable(Left.Get(), Numbered));
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Left.Get(), "Renamed", EObjectQueryScope::LiveOnly), Moving);
	ASSERT_TRUE(Moving->Rename("Moved", Right.Get()));
	EXPECT_TRUE(GDObjectArray.IsObjectNameAvailable(Left.Get(), "Renamed"));
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Left.Get(), Literal), Sibling);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Right.Get(), "Moved"), Moving);
	MarkAsGarbage(Moving);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Right.Get(), "Moved", EObjectQueryScope::LiveOnly), nullptr);
	EXPECT_FALSE(GDObjectArray.IsObjectNameAvailable(Right.Get(), "Moved"));
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_TRUE(GDObjectArray.IsObjectNameAvailable(Right.Get(), "Moved"));
}

TEST(FCoreDObjectReflectionRegressionTests, RootPackageValidationPreservesTheSuppliedName)
{
	// Keep the suffix in the plain name even though reparsing its path would split it.
	const FName Name("/Temp/LiteralSuffix_7", -1);
	ASSERT_NE(Name, FName(Name.ToString()));
	auto* Package = NewObject<DPackage>(nullptr, Name, EObjectFlags::Transient);
	ASSERT_NE(Package, nullptr);
	EXPECT_EQ(Package->GetFName(), Name);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(nullptr, Name), Package);
	MarkAsGarbage(Package);
}

TEST(FCoreDObjectReflectionRegressionTests, GeneratedChildKeepsConstructorIdentityThroughRegistration)
{
	TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
	Outer->SetFlags(EObjectFlags::Transactional);
	const FName Name("GeneratedChild", 7);
	auto* Child = NewObject<DPostInitProbe>(Outer.Get(), Name, EObjectFlags::NoFlags, EObjectConstructionPurpose::Generated);
	ASSERT_NE(Child, nullptr);
	EXPECT_EQ(Child->ObservedName, Name);
	EXPECT_EQ(Child->ObservedOuter, Outer.Get());
	EXPECT_EQ(Child->GetConstructionPurpose(), EObjectConstructionPurpose::Generated);
	EXPECT_TRUE(Child->HasAnyObjectFlags(EObjectFlags::Transactional));
	EXPECT_TRUE(Child->HasAnyObjectFlags(EObjectFlags::Transient));
	EXPECT_FALSE(Child->IsTemplateObject());
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Outer.Get(), Name), Child);
}

TEST(FCoreDObjectReflectionRegressionTests, OverwriteReservesNameDuringNativeConstruction)
{
	TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
	NewObject<DPostInitProbe>(Outer.Get(), "Reserved");
	EXPECT_DEATH({
		DPostInitProbe::NextFailure = DPostInitProbe::EFailure::RecursiveOverwrite;
		(void)NewObject<DPostInitProbe>(Outer.Get(), "Reserved");
	}, "Recursive construction while overwriting");
}

TEST(FCoreDObjectReflectionRegressionTests, NativeFailureRetiresReservedIdentityAndNestedChild)
{
	using EFailure = DPostInitProbe::EFailure;
	TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
	for (bool bOverwrite : {false, true})
	{
		const FName Name(bOverwrite ? "Reused" : "Fresh");
		const FObjectKey Before(bOverwrite ? NewObject<DPostInitProbe>(Outer.Get(), Name) : nullptr);
		const FWeakObjectPtr Weak(Before);
		DPostInitProbe::NextFailure = EFailure::Native;
		EXPECT_THROW(NewObject<DPostInitProbe>(Outer.Get(), Name), EFailure);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Outer.Get(), Name), nullptr);
		EXPECT_EQ(DPostInitProbe::ChildKey.ResolveObjectPtr(), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(Before), nullptr);
		auto* Retry = NewObject<DPostInitProbe>(Outer.Get(), Name);
		EXPECT_EQ(FObjectKey(Retry).ResolveObjectPtr(), Retry);
		EXPECT_NE(FObjectKey(Retry), Before);
		EXPECT_EQ(Before.ResolveObjectPtr(), nullptr);
		EXPECT_EQ(Weak.Get(), nullptr);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(DPostInitProbe::ChildKey), nullptr);
	}
}

TEST(FCoreDObjectReflectionRegressionTests, FailedPostInitRetainsPublishedPinUntilRelease)
{
	TStrongObjectPtr<DObject> Pin;
	DPostInitProbe::EscapedPin = &Pin;
	DPostInitProbe::NextFailure = DPostInitProbe::EFailure::PostInit;
	EXPECT_THROW(NewObject<DPostInitProbe>(), DPostInitProbe::EFailure);
	DPostInitProbe::EscapedPin = nullptr;
	const FObjectKey Key(Pin.Get());
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(Pin);
	EXPECT_TRUE(Pin.Get()->IsGarbage());
	EXPECT_EQ(Key.ResolveObjectPtr(), nullptr);
	Pin.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
}

TEST(FCoreDObjectReflectionRegressionTests, PostInitFailureKeepsIdentityUntilPhysicalRemoval)
{
	using EFailure = DPostInitProbe::EFailure;
	TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
	for (bool bOverwrite : {false, true})
	{
		for (bool bCollectFirst : {false, true})
		{
			const FName Name("Retry");
			const FObjectKey Before(bOverwrite ? NewObject<DPostInitProbe>(Outer.Get(), Name) : nullptr);
			DPostInitProbe::NextFailure = EFailure::PostInit;
			EXPECT_THROW(NewObject<DPostInitProbe>(Outer.Get(), Name), EFailure);
			const FObjectKey Failed = DPostInitProbe::LastKey;
			const FWeakObjectPtr Weak(Failed);
			if (bOverwrite) EXPECT_EQ(Failed, Before);
			ASSERT_NE(GDObjectArray.Resolve(Failed), nullptr);
			EXPECT_EQ(Failed.ResolveObjectPtr(), nullptr);
			EXPECT_EQ(Weak.Get(), nullptr);
			EXPECT_EQ(DPostInitProbe::ChildKey.ResolveObjectPtr(), nullptr);
			if (bCollectFirst) CollectGarbage(EObjectFlags::Standalone);
			auto* Retry = NewObject<DPostInitProbe>(Outer.Get(), Name);
			EXPECT_EQ(Failed.ResolveObjectPtr(), bCollectFirst ? nullptr : Retry);
			EXPECT_EQ(Weak.Get(), bCollectFirst ? nullptr : Retry);
			CollectGarbage(EObjectFlags::Standalone);
			EXPECT_EQ(GDObjectArray.Resolve(Failed), nullptr);
			EXPECT_EQ(GDObjectArray.Resolve(DPostInitProbe::ChildKey), nullptr);
		}
	}
}

TEST(FCoreDObjectReflectionRegressionTests, FailedAssetRetryReleasesTheRetainedNameAndSlot)
{
	using EFailure = DPostInitProbe::EFailure;
	const std::array Mounts{FMountPoint{
		.VirtualRoot = "/Retry/", .Owner = EMountOwner::Test, .Root = std::filesystem::current_path()}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Retry/Assets", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	ASSERT_TRUE(Package);
	const FName Name("Resource");
	auto Create = [&] { return NewObject<DPostInitProbe>(Package.Get(), Name); };
	const FObjectKey Original(Create());
	ASSERT_EQ(Package->FindTopLevelAsset(Name), Original.ResolveObjectPtr());

	DPostInitProbe::NextFailure = EFailure::PostInit;
	EXPECT_THROW(Create(), EFailure);
	EXPECT_TRUE(Package->GetTopLevelAssets().empty());
	EXPECT_FALSE(GDObjectArray.IsObjectNameAvailable(Package.Get(), Name));
	EXPECT_EQ(Original.ResolveObjectPtr(), nullptr);
	ASSERT_NE(GDObjectArray.Resolve(Original), nullptr);

	DPostInitProbe::NextFailure = EFailure::Native;
	EXPECT_THROW(Create(), EFailure);
	EXPECT_TRUE(Package->GetTopLevelAssets().empty());
	EXPECT_TRUE(GDObjectArray.IsObjectNameAvailable(Package.Get(), Name));
	EXPECT_EQ(GDObjectArray.Resolve(Original), nullptr);
	auto* Retry = Create();
	EXPECT_EQ(GDObjectArray.Resolve(Original), nullptr);
	EXPECT_EQ(Package->FindTopLevelAsset(Name), Retry);
	EXPECT_EQ(Package->GetTopLevelAssets().size(), 1u);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_TRUE(Package->GetTopLevelAssets().empty());
	EXPECT_TRUE(GDObjectArray.GetObjectsWithOuter(Package.Get(), EObjectQueryScope::IncludeUnpublished, true).empty());
}

TEST(FCoreDObjectReflectionRegressionTests, FieldClassInheritanceIncludesEveryAncestor)
{
	const auto* Numeric = FNumericProperty::StaticClass();
	EXPECT_TRUE(Numeric->IsChildOf(Numeric));
	EXPECT_TRUE(Numeric->IsChildOf(FProperty::StaticClass()));
	EXPECT_TRUE(Numeric->IsChildOf(FField::StaticClass()));
	EXPECT_FALSE(FProperty::StaticClass()->IsChildOf(Numeric));
	EXPECT_FALSE(Numeric->IsChildOf(FStringProperty::StaticClass()));
}

TEST(FCoreDObjectReflectionRegressionTests, FieldClassNameRegistryRetainsRegistration)
{
	auto* Numeric = FNumericProperty::StaticClass();
	auto* String = FStringProperty::StaticClass();
	const auto& Types = FFieldClass::GetNameToFieldClassMap();
	ASSERT_TRUE(Types.contains("NumericProperty"));
	ASSERT_TRUE(Types.contains("StringProperty"));
	EXPECT_EQ(Types.at("NumericProperty"), Numeric);
	EXPECT_EQ(Types.at("StringProperty"), String);
}

TEST(FCoreDObjectReflectionRegressionTests, GeneratedClassesKeepTheIntrinsicObjectRootAndNativeLayout)
{
	auto* Root = DObject::StaticClass();
	EXPECT_EQ(Root->GetSuperClass(), nullptr);
	EXPECT_EQ(Root->GetStructureSize(), sizeof(DObject));
	EXPECT_EQ(Root->GetMinAlignment(), alignof(DObject));
	auto* Derived = DLargePropertyTarget::StaticClass();
	EXPECT_EQ(Derived->GetSuperClass(), Root);
	EXPECT_EQ(Derived->GetStructureSize(), sizeof(DLargePropertyTarget));
	EXPECT_EQ(Derived->GetMinAlignment(), alignof(DLargePropertyTarget));
}

TEST(FCoreDObjectReflectionRegressionTests, GeneratedPropertiesBeyond64KiBAddressNativeMembersAndRetainReferences)
{
	TStrongObjectPtr<DLargePropertyTarget> Target(NewObject<DLargePropertyTarget>());
	ASSERT_TRUE(Target);
	auto* Value = Target->GetClass()->FindPropertyByName("Value");
	auto* Text = Target->GetClass()->FindPropertyByName("Text");
	auto* Reference = Target->GetClass()->FindPropertyByName("Reference");
	ASSERT_NE(Value, nullptr);
	ASSERT_NE(Text, nullptr);
	ASSERT_NE(Reference, nullptr);
	for (const auto* Property : {Value, Text, Reference}) EXPECT_GT(Property->GetOffset(), 65535u);
	ASSERT_EQ(Value->GetValuePtr(Target.Get()), &Target->Value);
	ASSERT_EQ(Text->GetValuePtr(Target.Get()), &Target->Text);
	ASSERT_EQ(Reference->GetValuePtr(Target.Get()), &Target->Reference);
	*Value->ContainerPtrToValuePtr<int32>(Target.Get()) = 42;
	*Text->ContainerPtrToValuePtr<std::string>(Target.Get()) = "updated";
	EXPECT_EQ(Target->Value, 42);
	EXPECT_EQ(Target->Text, "updated");
	EXPECT_TRUE(std::ranges::all_of(Target->Padding, [](uint8 Byte) { return Byte == 0; }));

	// Handwritten native parameter records share the widened property offset ABI.
	DurinCodeGen::TNativePropertyParams<int32> NativeValue("Value", Value->GetOffset());
	auto NativeProperty = DurinCodeGen::ConstructProperty(FFieldVariant{}, NativeValue.Params);
	ASSERT_EQ(NativeProperty->GetValuePtr(Target.Get()), &Target->Value);

	auto* Object = NewObject<DObject>();
	const FObjectKey Key(Object);
	Target->Reference = Object;
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Key.ResolveObjectPtr(), Object);
	Target->Reference = nullptr;
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Key.ResolveObjectPtr(), nullptr);
	Target.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FCoreDObjectReflectionRegressionTests, OverAlignedStorageSurvivesRepeatedBaseOverwriteUntilCollection)
{
	TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
	const auto Destroyed = DAlignedAllocationTarget::Destroyed;
	const auto Deallocated = DAlignedAllocationTarget::Deallocated;
	DObject* Original = NewObject<DAlignedAllocationTarget>(Outer.Get(), "Aligned");
	const FObjectKey Key(Original);
	EXPECT_EQ(NewObject<DObject>(Outer.Get(), "Aligned"), Original);
	auto* Rebuilt = NewObject<DObject>(Outer.Get(), "Aligned");
	EXPECT_EQ(Rebuilt, Original);
	EXPECT_EQ(Key.ResolveObjectPtr(), Rebuilt);
	EXPECT_EQ(DAlignedAllocationTarget::Destroyed, Destroyed + 1);
	MarkAsGarbage(Rebuilt);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	EXPECT_EQ(DAlignedAllocationTarget::Deallocated, Deallocated);

	// A fresh occupant of the released slot must use its virtual deleting destructor.
	auto* Fresh = NewObject<DAlignedAllocationTarget>(Outer.Get(), "Aligned");
	EXPECT_EQ(Key.ResolveObjectPtr(), nullptr);
	MarkAsGarbage(Fresh);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(DAlignedAllocationTarget::Destroyed, Destroyed + 2);
	EXPECT_EQ(DAlignedAllocationTarget::Deallocated, Deallocated + 1);
}

TEST(FCoreDObjectReflectionRegressionTests, OverAlignedObjectsUseMatchingAllocationAndVirtualDeletion)
{
	static_assert(alignof(DAlignedAllocationTarget) > __STDCPP_DEFAULT_NEW_ALIGNMENT__);
	const auto Destroyed = DAlignedAllocationTarget::Destroyed;
	const auto Deallocated = DAlignedAllocationTarget::Deallocated;
	auto* Object = NewObject<DAlignedAllocationTarget>();
	ASSERT_NE(Object, nullptr);
	EXPECT_EQ(Object->GetClass()->GetMinAlignment(), alignof(DAlignedAllocationTarget));
	EXPECT_TRUE(DAlignedAllocationTarget::bConstructorWasAligned);
	EXPECT_EQ(reinterpret_cast<uintptr_t>(Object) % alignof(DAlignedAllocationTarget), 0u);
	const FObjectKey Key(Object);
	MarkAsGarbage(Object);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Key.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(DAlignedAllocationTarget::Destroyed, Destroyed + 1);
	EXPECT_EQ(DAlignedAllocationTarget::Deallocated, Deallocated + 1);
	EXPECT_EQ(DAlignedAllocationTarget::DeallocationAlignment, alignof(DAlignedAllocationTarget));
}
