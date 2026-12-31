#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "DObject/Archive.h"
#include "DObject/PackageSaveOverrides.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/Object.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ObjectPtr.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FObjectEnvironment> Environments;
}

namespace StructConsumerTest
{
	// Detects both failed-copy cleanup and accidental destruction of the live destination.
	struct FLifetimeTracked
	{
		static inline int DefaultConstructCount = 0;
		static inline int CopyConstructCount = 0;
		static inline int CopyAssignCount = 0;
		static inline int DestroyCount = 0;

		FLifetimeTracked() { ++DefaultConstructCount; }
		FLifetimeTracked(const FLifetimeTracked& Other)
			: Value(Other.Value)
		{
			++CopyConstructCount;
		}
		auto operator=(const FLifetimeTracked& Other) -> FLifetimeTracked&
		{
			Value = Other.Value;
			++CopyAssignCount;
			return *this;
		}
		~FLifetimeTracked() { ++DestroyCount; }

		static auto ResetCounts() -> void
		{
			DefaultConstructCount = 0;
			CopyConstructCount = 0;
			CopyAssignCount = 0;
			DestroyCount = 0;
		}

		int32 Value = 11;
	};

	struct FNoDefault
	{
		FNoDefault() = delete;
		explicit FNoDefault(int32 InValue)
			: Value(InValue)
		{
		}
		int32 Value = 0;
	};

	struct FMoveOnly
	{
		FMoveOnly() = default;
		FMoveOnly(const FMoveOnly&) = delete;
		auto operator=(const FMoveOnly&) -> FMoveOnly& = delete;
		FMoveOnly(FMoveOnly&&) = default;
		auto operator=(FMoveOnly&&) -> FMoveOnly& = default;
	};

	struct FImmovable
	{
		FImmovable() = default;
		FImmovable(const FImmovable&) = delete;
		auto operator=(const FImmovable&) -> FImmovable& = delete;
		FImmovable(FImmovable&&) = delete;
		auto operator=(FImmovable&&) -> FImmovable& = delete;
	};

	struct FCustomEquality
	{
		int32 Reflected = 0;
		int32 Semantic = 0;
	};

	struct FHiddenReference
	{
		Durin::TObjectPtr<Durin::DObject> Hidden;
	};

	struct FCustomArchiveValue
	{
		int32 Value = 0;
		int32 Derived = 0;
	};
} // namespace StructConsumerTest

namespace Durin
{
	template<>
	struct TDStructOpsTraits<StructConsumerTest::FCustomEquality>
		: TDStructOpsTraitsBase<StructConsumerTest::FCustomEquality>
	{
		static constexpr bool bWithIdentical = true;
		static auto Identical(
			const StructConsumerTest::FCustomEquality& Left,
			const StructConsumerTest::FCustomEquality& Right
		) -> bool
		{
			return Left.Semantic == Right.Semantic;
		}
	};

	template<>
	struct TDStructOpsTraits<StructConsumerTest::FHiddenReference>
		: TDStructOpsTraitsBase<StructConsumerTest::FHiddenReference>
	{
		static constexpr bool bWithReferenceCollector = true;
		static auto CollectReferences(
			StructConsumerTest::FHiddenReference& Value,
			FReferenceCollector& Collector
		) -> void
		{
			DObject* Object = Value.Hidden.Get();
			Collector.AddReferencedObject(Object);
		}
	};

	template<>
	struct TDStructOpsTraits<StructConsumerTest::FCustomArchiveValue>
		: TDStructOpsTraitsBase<StructConsumerTest::FCustomArchiveValue>
	{
		static inline int SerializeCount = 0;
		static inline int PostDeserializeCount = 0;
		static inline EDStructDeserializeSource LastSource =
			EDStructDeserializeSource::AuthoredAsset;
		static constexpr bool bWithSerializer = true;
		static constexpr bool bWithPostDeserialize = true;

		static auto Serialize(
			FArchive& Archive,
			StructConsumerTest::FCustomArchiveValue& Value
		) -> void
		{
			++SerializeCount;
			Archive << Value.Value;
		}

		static auto PostDeserialize(
			StructConsumerTest::FCustomArchiveValue& Value,
			FDStructPostDeserializeContext& Context
		) -> std::expected<void, FObjectValidationError>
		{
			++PostDeserializeCount;
			LastSource = Context.Source;
			if (Value.Value < 0) return std::unexpected(Durin::FObjectValidationError{.Code = EObjectValidationError::StructRejected});
			Value.Derived = Value.Value * 2;
			return {};
		}
	};
} // namespace Durin

namespace
{
	void EnsureSnapshotTestsInitialized()
	{
		(void)Durin::Z_Construct_DStruct_FVector3();
		(void)Durin::Z_Construct_DStruct_FTransform();
	}

	template<typename T>
	auto GSnapshotVectorHelper() -> const Durin::FArrayBinding*
	{
		return Durin::ResolveArrayBinding<std::vector<T>>();
	}

	using FEqualityMap = std::unordered_map<int32, std::string>;
	auto GEqualityMapHelper() -> const Durin::FMapBinding*
	{
		return Durin::ResolveMapBinding<FEqualityMap>();
	}

	struct FSnapshotOwner
	{
		int32 Value = 0;
		std::string Label;
		Durin::FName Name;
		Durin::FGuid Guid;
		std::vector<Durin::FGuid> Guids;
		std::vector<Durin::TObjectPtr<Durin::DObject>> References;
	};

	struct FMathSnapshotOwner
	{
		Durin::FVector3 Vector{0.0};
		Durin::FTransform Transform;
		std::vector<Durin::FVector3> Vectors;
	};

	struct FNestedGuid
	{
		Durin::FGuid Value;
	};

	struct FNestedGuidOwner
	{
		FNestedGuid Nested;
	};

	TEST(FPropertyValueSnapshotTests, RestoresScalarStringAndNameValues)
	{
		std::expected<void, Durin::FPropertySnapshotError> SnapshotResult;
		EnsureSnapshotTestsInitialized();
		Durin::FInt32Property ValueProperty(
			Durin::FFieldVariant(), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FSnapshotOwner, Value))
		);
		Durin::FStringProperty LabelProperty(
			Durin::FFieldVariant(), Durin::FName("Label"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FSnapshotOwner, Label))
		);
		Durin::FNameProperty NameProperty(
			Durin::FFieldVariant(), Durin::FName("Name"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FSnapshotOwner, Name))
		);
		FSnapshotOwner Owner;
		Owner.Value = 17;
		Owner.Label = "before";
		Owner.Name = Durin::FName("BeforeName_3");
		Durin::FPropertyValueSnapshot ValueSnapshot;
		Durin::FPropertyValueSnapshot LabelSnapshot;
		Durin::FPropertyValueSnapshot NameSnapshot;
		std::string Error;

		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&ValueProperty, &Owner, 0, ValueSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&LabelProperty, &Owner, 0, LabelSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&NameProperty, &Owner, 0, NameSnapshot))) << Durin::ToString(SnapshotResult.error());
		Owner.Value = 91;
		Owner.Label = "after";
		Owner.Name = Durin::FName("AfterName");
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&ValueProperty, &Owner, 0, ValueSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&LabelProperty, &Owner, 0, LabelSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&NameProperty, &Owner, 0, NameSnapshot))) << Durin::ToString(SnapshotResult.error());

		EXPECT_EQ(Owner.Value, 17);
		EXPECT_EQ(Owner.Label, "before");
		EXPECT_EQ(Owner.Name.ToString(), "BeforeName_3");
		Durin::FPropertyValueSnapshot Duplicate = LabelSnapshot;
		EXPECT_EQ(Duplicate, LabelSnapshot);
		EXPECT_FALSE((SnapshotResult = Durin::RestorePropertyValue(&ValueProperty, &Owner, 0, LabelSnapshot)));
		EXPECT_EQ(SnapshotResult.error().Code, Durin::EPropertySnapshotError::IncompatibleType);
	}

	TEST(FPropertyValueSnapshotTests, RestoresDirectNestedAndArrayGuidValuesByteForByte)
	{
		std::expected<void, Durin::FPropertySnapshotError> SnapshotResult;
		EnsureSnapshotTestsInitialized();
		Durin::FGuidProperty GuidProperty(
			Durin::FFieldVariant(), Durin::FName("Guid"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FSnapshotOwner, Guid))
		);
		Durin::FArrayProperty GuidArrayProperty(
			Durin::FFieldVariant(), Durin::FName("Guids"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FSnapshotOwner, Guids)),
			static_cast<uint16>(sizeof(std::vector<Durin::FGuid>)), GSnapshotVectorHelper<Durin::FGuid>()
		);
		Durin::FGuidProperty GuidArrayInner(
			Durin::FFieldVariant(&GuidArrayProperty), Durin::FName("Guids_Inner"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		GuidArrayProperty.SetInner(&GuidArrayInner);

		Durin::DStruct NestedStruct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FNestedGuid"), Durin::FName("FNestedGuid"),
			sizeof(FNestedGuid), alignof(FNestedGuid), Durin::EObjectFlags::Transient
		);
		NestedStruct.InitializeOps(&Durin::GetDStructOps<FNestedGuid>());
		Durin::FGuidProperty NestedValueProperty(
			Durin::FFieldVariant(&NestedStruct), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FNestedGuid, Value))
		);
		NestedStruct.SetChildProperties(&NestedValueProperty);
		ASSERT_TRUE(NestedStruct.Link());
		Durin::FStructProperty NestedProperty(
			Durin::FFieldVariant(), Durin::FName("Nested"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FNestedGuidOwner, Nested)),
			&NestedStruct
		);

		const Durin::FGuid Direct(0x00112233, 0x44556677, 0x8899aabb, 0xccddeeff);
		const std::vector<Durin::FGuid> Array{
			Durin::FGuid(1, 2, 3, 4), Durin::FGuid(0xffffffff, 0xabcdef01, 0x23456789, 0x87654321)
		};
		const Durin::FGuid Nested(0xdeadbeef, 0xcafebabe, 0x10203040, 0x50607080);
		FSnapshotOwner Owner;
		Owner.Guid = Direct;
		Owner.Guids = Array;
		FNestedGuidOwner NestedOwner{{Nested}};
		Durin::FPropertyValueSnapshot DirectSnapshot, ArraySnapshot, NestedSnapshot;
		std::string Error;

		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&GuidProperty, &Owner, 0, DirectSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&GuidArrayProperty, &Owner, 0, ArraySnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&NestedProperty, &NestedOwner, 0, NestedSnapshot))) << Durin::ToString(SnapshotResult.error());
		EXPECT_EQ(DirectSnapshot.GetBytes().size(), sizeof(Durin::FGuid));
		Owner.Guid = {};
		Owner.Guids = {Durin::FGuid(9, 9, 9, 9)};
		NestedOwner.Nested.Value = {};
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&GuidProperty, &Owner, 0, DirectSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&GuidArrayProperty, &Owner, 0, ArraySnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&NestedProperty, &NestedOwner, 0, NestedSnapshot))) << Durin::ToString(SnapshotResult.error());

		EXPECT_EQ(Owner.Guid, Direct);
		EXPECT_EQ(Owner.Guids, Array);
		EXPECT_EQ(NestedOwner.Nested.Value, Nested);
	}

	TEST(FPropertyValueSnapshotTests, RestoresIntrinsicStructsDirectlyAndThroughTransformAndArray)
	{
		std::expected<void, Durin::FPropertySnapshotError> SnapshotResult;
		EnsureSnapshotTestsInitialized();
		Durin::DStruct* VectorStruct = Durin::Z_Construct_DStruct_FVector3();
		Durin::DStruct* TransformStruct = Durin::Z_Construct_DStruct_FTransform();
		ASSERT_NE(VectorStruct, nullptr);
		ASSERT_NE(TransformStruct, nullptr);
		Durin::FStructProperty VectorProperty(
			Durin::FFieldVariant(), Durin::FName("Vector"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1,
			static_cast<uint16>(offsetof(FMathSnapshotOwner, Vector)), VectorStruct
		);
		Durin::FStructProperty TransformProperty(
			Durin::FFieldVariant(), Durin::FName("Transform"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1,
			static_cast<uint16>(offsetof(FMathSnapshotOwner, Transform)), TransformStruct
		);
		Durin::FArrayProperty VectorsProperty(
			Durin::FFieldVariant(), Durin::FName("Vectors"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1,
			static_cast<uint16>(offsetof(FMathSnapshotOwner, Vectors)),
			static_cast<uint16>(sizeof(std::vector<Durin::FVector3>)),
			GSnapshotVectorHelper<Durin::FVector3>()
		);
		Durin::FStructProperty VectorsInner(
			Durin::FFieldVariant(&VectorsProperty), Durin::FName("Vectors_Inner"),
			Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::None, 1, 0, VectorStruct
		);
		VectorsProperty.SetInner(&VectorsInner);

		const double PayloadNaN = std::bit_cast<double>(uint64{0x7ff8000000000042ull});
		FMathSnapshotOwner Expected;
		Expected.Vector = {PayloadNaN, -0.0, 3.0};
		Expected.Transform.Translation = {-0.0, PayloadNaN, 9.0};
		Expected.Transform.Scale3D = {1.0, -0.0, PayloadNaN};
		Expected.Vectors = {{0.0, -0.0, PayloadNaN}, {4.0, 5.0, 6.0}};
		FMathSnapshotOwner Owner = Expected;
		Durin::FPropertyValueSnapshot VectorSnapshot;
		Durin::FPropertyValueSnapshot TransformSnapshot;
		Durin::FPropertyValueSnapshot VectorsSnapshot;
		std::string Error;
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&VectorProperty, &Owner, 0, VectorSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&TransformProperty, &Owner, 0, TransformSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&VectorsProperty, &Owner, 0, VectorsSnapshot))) << Durin::ToString(SnapshotResult.error());

		Owner.Vector = Durin::FVector3(0.0);
		Owner.Transform = Durin::FTransform();
		Owner.Vectors = {Durin::FVector3(99.0)};
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&VectorProperty, &Owner, 0, VectorSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&TransformProperty, &Owner, 0, TransformSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&VectorsProperty, &Owner, 0, VectorsSnapshot))) << Durin::ToString(SnapshotResult.error());

		auto ExpectVectorBits = [](const Durin::FVector3& Actual, const Durin::FVector3& ExpectedValue) {
			EXPECT_EQ(std::bit_cast<uint64>(Actual.x), std::bit_cast<uint64>(ExpectedValue.x));
			EXPECT_EQ(std::bit_cast<uint64>(Actual.y), std::bit_cast<uint64>(ExpectedValue.y));
			EXPECT_EQ(std::bit_cast<uint64>(Actual.z), std::bit_cast<uint64>(ExpectedValue.z));
		};
		ExpectVectorBits(Owner.Vector, Expected.Vector);
		EXPECT_EQ(Owner.Transform.Rotation, Expected.Transform.Rotation);
		ExpectVectorBits(Owner.Transform.Translation, Expected.Transform.Translation);
		ExpectVectorBits(Owner.Transform.Scale3D, Expected.Transform.Scale3D);
		ASSERT_EQ(Owner.Vectors.size(), Expected.Vectors.size());
		for (size_t Index = 0; Index < Owner.Vectors.size(); ++Index)
			ExpectVectorBits(Owner.Vectors[Index], Expected.Vectors[Index]);
	}

	TEST(FPropertyValueSnapshotTests, KeepsNestedObjectReferencesAliveUntilReleased)
	{
		std::expected<void, Durin::FPropertySnapshotError> SnapshotResult;
		EnsureSnapshotTestsInitialized();
		Durin::FArrayProperty ReferencesProperty(
			Durin::FFieldVariant(), Durin::FName("References"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FSnapshotOwner, References)),
			static_cast<uint16>(sizeof(std::vector<Durin::TObjectPtr<Durin::DObject>>)),
			GSnapshotVectorHelper<Durin::TObjectPtr<Durin::DObject>>()
		);
		Durin::FObjectProperty InnerProperty(
			Durin::FFieldVariant(&ReferencesProperty), Durin::FName("References_Inner"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, static_cast<uint16>(sizeof(Durin::TObjectPtr<Durin::DObject>)),
			Durin::DObject::StaticClass(), true,
			[](const void* Value) -> Durin::DObject* {
				return static_cast<const Durin::TObjectPtr<Durin::DObject>*>(Value)->Get();
			},
			[](void* Value, Durin::DObject* Object) {
				*static_cast<Durin::TObjectPtr<Durin::DObject>*>(Value) = Object;
			}
		);
		ReferencesProperty.SetInner(&InnerProperty);

		Durin::DObject* First = Durin::NewObject<Durin::DObject>();
		Durin::DObject* Second = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey FirstKey(First);
		const Durin::FObjectKey SecondKey(Second);
		FSnapshotOwner Owner;
		Owner.References = {First, Second, First};
		Durin::FPropertyValueSnapshot Snapshot;
		std::string Error;
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&ReferencesProperty, &Owner, 0, Snapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_EQ(Snapshot.GetReferencedObjects().size(), 2u);
		EXPECT_EQ(Durin::GDObjectArray.GetStrongReferenceCount(First), 1u);
		Durin::FPropertyValueSnapshot Copy = Snapshot;
		EXPECT_EQ(Durin::GDObjectArray.GetStrongReferenceCount(First), 2u);
		Snapshot = {};
		Durin::FPropertyValueSnapshot SnapshotCopy = std::move(Copy);
		EXPECT_EQ(Durin::GDObjectArray.GetStrongReferenceCount(First), 1u);
		EXPECT_FALSE(Copy.IsValid());
		EXPECT_TRUE(Copy.GetReferencedObjects().empty());
		ASSERT_EQ(SnapshotCopy.GetReferencedObjects().size(), 2u);
		EXPECT_EQ(SnapshotCopy.GetReferencedObjects()[0], First);
		EXPECT_EQ(SnapshotCopy.GetReferencedObjects()[1], Second);

		Owner.References.clear();
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(FirstKey), First);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(SecondKey), Second);
		ASSERT_TRUE((SnapshotResult = Durin::RestorePropertyValue(&ReferencesProperty, &Owner, 0, SnapshotCopy))) << Durin::ToString(SnapshotResult.error());
		ASSERT_EQ(Owner.References.size(), 3u);
		EXPECT_EQ(Owner.References[0].Get(), First);
		EXPECT_EQ(Owner.References[1].Get(), Second);
		EXPECT_EQ(Owner.References[2].Get(), First);

		Owner.References.clear();
		SnapshotCopy = {};
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(FirstKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(SecondKey), nullptr);
	}

	TEST(FPropertyValueSnapshotTests, RetentionNeutralPayloadDoesNotRootHardReferences)
	{
		std::expected<void, Durin::FPropertySnapshotError> SnapshotResult;
		EnsureSnapshotTestsInitialized();
		struct FObjectOwner
		{
			Durin::TObjectPtr<Durin::DObject> Value;
		};
		Durin::FObjectProperty Property(
			Durin::FFieldVariant(), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, static_cast<uint16>(offsetof(FObjectOwner, Value)),
			static_cast<uint16>(sizeof(Durin::TObjectPtr<Durin::DObject>)),
			Durin::DObject::StaticClass(), true,
			[](const void* Value) -> Durin::DObject* {
				return static_cast<const Durin::TObjectPtr<Durin::DObject>*>(Value)->Get();
			},
			[](void* Value, Durin::DObject* Object) {
				*static_cast<Durin::TObjectPtr<Durin::DObject>*>(Value) = Object;
			});

		Durin::DObject* Referenced = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey Handle = Durin::FObjectKey(Referenced);
		FObjectOwner Owner{Referenced};
		Durin::FPropertyValueSnapshotPayload Payload;
		std::string Error;
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValuePayload(&Property, &Owner, 0, Payload))) << Durin::ToString(SnapshotResult.error());
		ASSERT_EQ(Payload.GetReferencedObjectKeys().size(), 1u);
		EXPECT_EQ(Payload.GetReferencedObjectKeys().front(), Handle);

		Owner.Value = nullptr;
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Handle.ResolveObjectPtr(), nullptr);
		EXPECT_FALSE((SnapshotResult = Durin::RestorePropertyValuePayload(&Property, &Owner, 0, Payload)));
		EXPECT_EQ(SnapshotResult.error().Code, Durin::EPropertySnapshotError::UnresolvedReference);
		EXPECT_EQ(SnapshotResult.error().ActualCount, 1u);
		EXPECT_EQ(SnapshotResult.error().ExpectedCount, 1u);
	}

	TEST(FReflectedStructConsumerTests, ManagedStoragePairsLifetimesAndSeparatesCopyModes)
	{
		std::expected<void, Durin::FPropertyValueError> ValueResult;
		using StructConsumerTest::FLifetimeTracked;
		FLifetimeTracked::ResetCounts();
		FLifetimeTracked Source;
		Source.Value = 37;

		Durin::DStruct Struct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FLifetimeTracked"), Durin::FName("FLifetimeTracked"),
			sizeof(FLifetimeTracked), alignof(FLifetimeTracked), Durin::EObjectFlags::Transient
		);
		Struct.InitializeOps(&Durin::GetDStructOps<FLifetimeTracked>());
		Durin::FStructProperty Property(
			Durin::FFieldVariant(), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &Struct
		);

		std::string Error;
		Durin::FReflectedValueStorage DefaultStorage;
		ASSERT_TRUE((ValueResult = DefaultStorage.DefaultConstruct(&Property, 0))) << Durin::ToString(ValueResult.error());
		EXPECT_TRUE(DefaultStorage.IsLive());
		EXPECT_EQ(reinterpret_cast<uintptr_t>(DefaultStorage.GetValue()) % alignof(FLifetimeTracked), 0u);
		EXPECT_EQ(FLifetimeTracked::DefaultConstructCount, 2);
		EXPECT_FALSE((ValueResult = DefaultStorage.DefaultConstruct(&Property, 0)));
		EXPECT_EQ(ValueResult.error().Code, Durin::EPropertyValueError::StorageAlreadyLive);
		EXPECT_EQ(FLifetimeTracked::DefaultConstructCount, 2);

		Durin::FReflectedValueStorage CopyStorage;
		ASSERT_TRUE((ValueResult = CopyStorage.CopyConstruct(&Property, &Source, 0))) << Durin::ToString(ValueResult.error());
		EXPECT_EQ(FLifetimeTracked::CopyConstructCount, 1);
		EXPECT_EQ(static_cast<FLifetimeTracked*>(CopyStorage.GetValue())->Value, 37);
		Source.Value = 91;
		ASSERT_TRUE((ValueResult = DefaultStorage.CopyAssign(&Source))) << Durin::ToString(ValueResult.error());
		EXPECT_EQ(FLifetimeTracked::CopyAssignCount, 1);
		EXPECT_EQ(static_cast<FLifetimeTracked*>(DefaultStorage.GetValue())->Value, 91);

		DefaultStorage.Reset();
		CopyStorage.Reset();
		EXPECT_EQ(FLifetimeTracked::DestroyCount, 2);
	}

TEST(FReflectedStructConsumerTests, UnavailableConstructionLeavesNestedArrayUnchanged)
	{
		std::expected<void, Durin::FPropertyValueError> ValueResult;
		using StructConsumerTest::FNoDefault;
		Durin::DStruct Struct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FNoDefault"), Durin::FName("FNoDefault"),
			sizeof(FNoDefault), alignof(FNoDefault), Durin::EObjectFlags::Transient
		);
		Struct.InitializeOps(&Durin::GetDStructOps<FNoDefault>());
		Durin::FStructProperty Inner(
			Durin::FFieldVariant(), Durin::FName("Values_Inner"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &Struct
		);
		Durin::FArrayProperty Array(
			Durin::FFieldVariant(), Durin::FName("Values"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(std::vector<FNoDefault>), GSnapshotVectorHelper<FNoDefault>()
		);
		Array.SetInner(&Inner);
		std::vector<FNoDefault> Values;
		Values.emplace_back(7);

		const Durin::FScriptArrayHelper View(Array, &Values);
		EXPECT_EQ(View.Resize(2), Durin::EContainerOpResult::Unsupported);
		EXPECT_EQ(Values.size(), 1u);
		EXPECT_EQ(Values[0].Value, 7);
		EXPECT_EQ(View.Resize(0), Durin::EContainerOpResult::Success);
		EXPECT_TRUE(Values.empty());

		Durin::FReflectedValueStorage Storage;
		EXPECT_FALSE((ValueResult = Storage.DefaultConstruct(&Inner, 0)));
		EXPECT_EQ(Storage.GetContainer(), nullptr);
		EXPECT_EQ(ValueResult.error().Code, Durin::EPropertyValueError::UnavailableOperation);
		EXPECT_EQ(ValueResult.error().Operation, Durin::EPropertyValueOperation::DefaultConstruct);

		Durin::DStruct MoveOnlyStruct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FMoveOnly"), Durin::FName("FMoveOnly"),
			sizeof(StructConsumerTest::FMoveOnly), alignof(StructConsumerTest::FMoveOnly),
			Durin::EObjectFlags::Transient
		);
		MoveOnlyStruct.InitializeOps(&Durin::GetDStructOps<StructConsumerTest::FMoveOnly>());
		using FMoveOnlyMap = std::unordered_map<int32, StructConsumerTest::FMoveOnly>;
		Durin::FMapProperty Map(
			Durin::FFieldVariant(), Durin::FName("Map"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FMoveOnlyMap), Durin::ResolveMapBinding<FMoveOnlyMap>()
		);
		Durin::FInt32Property Key(
			Durin::FFieldVariant(&Map), Durin::FName("Map_Key"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		Durin::FStructProperty MoveOnlyValue(
			Durin::FFieldVariant(&Map), Durin::FName("Map_Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &MoveOnlyStruct
		);
		Map.SetKeyProp(&Key);
		Map.SetValueProp(&MoveOnlyValue);
		FMoveOnlyMap MapValue;
		const int32 MapKey = 3;
		const StructConsumerTest::FMoveOnly ProposedValue;
		const Durin::FScriptMapHelper MapView(Map, &MapValue);
		EXPECT_EQ(MapView.Insert(&MapKey, &ProposedValue), Durin::EContainerOpResult::Unsupported);
		EXPECT_TRUE(MapValue.empty());
	}

	TEST(FScriptContainerTests, ArchiveRejectsTruncationOversizedArraysAndDuplicateKeys)
	{
		Durin::FInt32Property ArrayInner(
			Durin::FFieldVariant(), Durin::FName("Values_Inner"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		Durin::FArrayProperty ArrayProperty(
			Durin::FFieldVariant(), Durin::FName("Values"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(std::vector<int32>),
			GSnapshotVectorHelper<int32>()
		);
		ArrayProperty.SetInner(&ArrayInner);

		std::vector<int32> SourceArray{11, 22};
		Durin::FByteBuffer ArrayBytes;
		Durin::FObjectMemoryWriter ArrayWriter(ArrayBytes);
		Durin::SerializeReflectedPropertyValue(ArrayWriter, ArrayProperty, &SourceArray);
		ASSERT_FALSE(ArrayWriter.IsError()) << ArrayWriter.GetError();
		ASSERT_GT(ArrayBytes.size(), 1u);
		struct FOwner { int32 Sentinel = 17; std::vector<int32> Items; } Owner;
		ArrayProperty.SetValueAccessors(
			[](void* Object, uint32) -> void* { return &static_cast<FOwner*>(Object)->Items; },
			[](const void* Object, uint32) -> const void* { return &static_cast<const FOwner*>(Object)->Items; });
		Durin::FObjectMemoryReader Complete(ArrayBytes);
		Durin::SerializeReflectedPropertyValue(Complete, ArrayProperty, &Owner);
		ASSERT_FALSE(Complete.IsError()) << Complete.GetError();
		EXPECT_EQ(Owner.Items, SourceArray);
		EXPECT_EQ(Owner.Sentinel, 17);
		ArrayProperty.SetValueAccessors(nullptr, nullptr);
		ArrayBytes.pop_back();

		std::vector<int32> DestinationArray{42};
		Durin::FObjectMemoryReader ArrayReader(ArrayBytes);
		Durin::SerializeReflectedPropertyValue(ArrayReader, ArrayProperty, &DestinationArray);
		ASSERT_TRUE(ArrayReader.IsError());
		EXPECT_EQ(DestinationArray, std::vector<int32>{42});

		Durin::FByteBuffer OversizedBytes;
		Durin::FObjectMemoryWriter OversizedWriter(OversizedBytes);
		uint64 OversizedCount = 10000001;
		OversizedWriter << OversizedCount;
		std::vector<int32> OversizedDestination;
		Durin::FObjectMemoryReader OversizedReader(OversizedBytes);
		Durin::SerializeReflectedPropertyValue(
			OversizedReader, ArrayProperty, &OversizedDestination
		);
		EXPECT_TRUE(OversizedReader.IsError());

		Durin::FMapProperty MapProperty(
			Durin::FFieldVariant(), Durin::FName("Map"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FEqualityMap), GEqualityMapHelper()
		);
		Durin::FInt32Property MapKey(
			Durin::FFieldVariant(&MapProperty), Durin::FName("Map_Key"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		Durin::FStringProperty MapValue(
			Durin::FFieldVariant(&MapProperty), Durin::FName("Map_Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		MapProperty.SetKeyProp(&MapKey);
		MapProperty.SetValueProp(&MapValue);

		Durin::FByteBuffer MapBytes;
		Durin::FObjectMemoryWriter MapWriter(MapBytes);
		uint64 MapCount = 2;
		int32 DuplicateKey = 1;
		std::string FirstValue = "first";
		std::string SecondValue = "second";
		MapWriter << MapCount << DuplicateKey;
		MapWriter << FirstValue;
		MapWriter << DuplicateKey;
		MapWriter << SecondValue;
		ASSERT_FALSE(MapWriter.IsError()) << MapWriter.GetError();

		FEqualityMap DestinationMap{{9, "preserved"}};
		Durin::FObjectMemoryReader MapReader(MapBytes);
		Durin::SerializeReflectedPropertyValue(MapReader, MapProperty, &DestinationMap);
		ASSERT_TRUE(MapReader.IsError());
		EXPECT_EQ(DestinationMap, (FEqualityMap{{9, "preserved"}}));
		EXPECT_NE(MapReader.GetError().find("MapDuplicateKey"), std::string_view::npos);
	}

	TEST(FScriptContainerTests, MapVisitorTraversesEachEntryExactlyOnce)
	{
		Durin::FMapProperty MapProperty(
			Durin::FFieldVariant(), Durin::FName("Map"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FEqualityMap), GEqualityMapHelper()
		);
		Durin::FInt32Property KeyProperty(
			Durin::FFieldVariant(&MapProperty), Durin::FName("Map_Key"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		Durin::FStringProperty ValueProperty(
			Durin::FFieldVariant(&MapProperty), Durin::FName("Map_Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		MapProperty.SetKeyProp(&KeyProperty);
		MapProperty.SetValueProp(&ValueProperty);

		for (const uint64 Count : {uint64{0}, uint64{1}, uint64{4}, uint64{16}})
		{
			FEqualityMap Value;
			for (uint64 Index = 0; Index < Count; ++Index)
				Value.emplace(static_cast<int32>(Index), std::to_string(Index));

			const Durin::FScriptMapHelper View(MapProperty, &Value);
			uint64 Visits = 0;
			EXPECT_EQ(View.Visit([](void* Context, const void*, const void*) -> bool {
					++*static_cast<uint64*>(Context);
					return true; }, &Visits), Durin::EContainerOpResult::Success);
			EXPECT_EQ(Visits, Count);

			uint64 MutableVisits = 0;
			EXPECT_EQ(View.VisitMutable([](void* Context, const void*, void* Mapped) -> bool {
					++*static_cast<uint64*>(Context);
					static_cast<std::string*>(Mapped)->append("!");
					return true; }, &MutableVisits), Durin::EContainerOpResult::Success);
			EXPECT_EQ(MutableVisits, Count);

			uint64 EarlyStopVisits = 0;
			EXPECT_EQ(View.Visit([](void* Context, const void*, const void*) -> bool {
					++*static_cast<uint64*>(Context);
					return false; }, &EarlyStopVisits), Durin::EContainerOpResult::Success);
			EXPECT_EQ(EarlyStopVisits, Count == 0 ? 0u : 1u);
		}
	}

	TEST(FScriptContainerTests, MoveElementPreservesInterveningOrderAndRejectsBadIndices)
	{
		using namespace Durin;
		Durin::FArrayProperty Property({}, "Property", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(std::vector<std::string>), Durin::ResolveArrayBinding<std::vector<std::string>>());
		std::vector<std::string> Values{"one", "two", "three", "four"};
		const FScriptArrayHelper View(Property, &Values);
		const auto Original = Values;
		ASSERT_EQ(View.MoveElement(0, 3), EContainerOpResult::Success);
		EXPECT_EQ(Values, (std::vector<std::string>{"two", "three", "four", "one"}));
		ASSERT_EQ(View.MoveElement(3, 0), EContainerOpResult::Success);
		EXPECT_EQ(View.MoveElement(4, 1), EContainerOpResult::OutOfRange);
		EXPECT_EQ(View.MoveElement(2, 4), EContainerOpResult::OutOfRange);
		EXPECT_EQ(Values, Original);
	}

	TEST(FScriptContainerTests, FailedReorderPreservesCopyOnlyElements)
	{
		struct FItem
		{
			int Value;
			explicit FItem(int InValue) : Value(InValue) {}
			FItem(const FItem& Other) : Value(Other.Value)
			{
				if (Value == 2) throw std::runtime_error("copy rejected");
			}
			auto operator=(const FItem&) -> FItem& = delete;
		};
		std::vector<FItem> Items;
		Items.reserve(3);
		for (int Value : {1, 2, 3}) Items.emplace_back(Value);
		Durin::FArrayProperty Property({}, "Property", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(decltype(Items)), Durin::ResolveArrayBinding<decltype(Items)>());
		const Durin::FScriptArrayHelper View(Property, &Items);
		EXPECT_EQ(View.MoveElement(2, 0), Durin::EContainerOpResult::ConstructionFailure);
		ASSERT_EQ(Items.size(), 3u);
		EXPECT_EQ(Items[0].Value, 1);
		EXPECT_EQ(Items[1].Value, 2);
		EXPECT_EQ(Items[2].Value, 3);
	}

	TEST(FScriptContainerTests, ImmovableElementsRejectGrowth)
	{
		Durin::FArrayProperty Property({}, "Property", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(std::vector<StructConsumerTest::FImmovable>), Durin::ResolveArrayBinding<std::vector<StructConsumerTest::FImmovable>>());
		std::vector<StructConsumerTest::FImmovable> Values;
		EXPECT_EQ(Durin::FScriptArrayHelper(Property, &Values).Resize(1), Durin::EContainerOpResult::Unsupported);
		EXPECT_TRUE(Values.empty());
	}

	TEST(FScriptContainerTests, KeyRenamePreservesMappedValueAcrossRehash)
	{
		using FMap = std::unordered_map<int32, int32>;
		FMap Map;
		Map.max_load_factor(1.0f);
		Map.rehash(8);
		const auto Buckets = Map.bucket_count();
		for (int32 Key = 0; Key < static_cast<int32>(Buckets); ++Key) Map.emplace(Key, Key + 10);
		const int32 NewKey = -1;
		const auto* OldKey = &Map.find(0)->first;
		Durin::FMapProperty Property({}, "Property", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FMap), Durin::ResolveMapBinding<FMap>());
		ASSERT_EQ(Durin::FScriptMapHelper(Property, &Map).RenameKey(OldKey, &NewKey), Durin::EContainerOpResult::Success);
		EXPECT_GT(Map.bucket_count(), Buckets);
		EXPECT_EQ(Map.size(), Buckets);
		EXPECT_FALSE(Map.contains(0));
		EXPECT_EQ(Map.at(NewKey), 10);
		EXPECT_EQ(Map.at(1), 11);
	}

	TEST(FScriptContainerTests, MapInsertsAndRenamesWithoutAssigningMappedValues)
	{
		struct FValue { const int32 Number; };
		using FMap = std::unordered_map<int32, FValue>;
		Durin::FMapProperty Property({}, "Property", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FMap), Durin::ResolveMapBinding<FMap>());
		FMap Values;
		const Durin::FScriptMapHelper View(Property, &Values);
		const int32 Key = 1, NewKey = 2;
		const FValue Value{42};
		ASSERT_EQ(View.Insert(&Key, &Value), Durin::EContainerOpResult::Success);
		ASSERT_EQ(View.RenameKey(&Key, &NewKey), Durin::EContainerOpResult::Success);
		EXPECT_EQ(Values.at(NewKey).Number, 42);
	}

	TEST(FScriptContainerTests, ValueStorageCopiesNestedContainersWithoutAliasing)
	{
		using FMap = std::unordered_map<int32, std::vector<std::string>>;
		const auto& Ops = *Durin::ResolveMapBinding<FMap>();
		Durin::FMapProperty Property({}, "NestedMap", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FMap), &Ops);
		FMap Source{{1, {"saved", "second"}}};
		Durin::FReflectedValueStorage Copy;
		ASSERT_TRUE(Copy.CopyConstruct(&Property, &Source));
		auto& Value = *static_cast<FMap*>(Copy.GetValue());
		EXPECT_EQ(Value, Source);
		Source.at(1)[0] = "edited";
		EXPECT_EQ(Value.at(1)[0], "saved");
		ASSERT_TRUE(Copy.CopyAssign(&Source));
		EXPECT_EQ(Value, Source);
		ASSERT_TRUE(Copy.CopyAssign(Copy.GetValue()));
		EXPECT_EQ(Value.at(1)[0], "edited");
	}

	TEST(FScriptContainerTests, NestedMoveOnlyElementsDoNotSupportCopy)
	{
		using FMoveOnly = std::unique_ptr<int32>;
		using FNested = std::vector<std::vector<FMoveOnly>>;
		Durin::FArrayProperty Array({}, "Array", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FNested), Durin::ResolveArrayBinding<FNested>());
		FNested Values;
		Durin::FReflectedValueStorage Copy;
		EXPECT_FALSE(Copy.CopyConstruct(&Array, &Values));
		using FMap = std::unordered_map<int32, std::vector<FMoveOnly>>;
		Durin::FMapProperty Map({}, "Map", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FMap), Durin::ResolveMapBinding<FMap>());
		FMap Entries;
		EXPECT_FALSE(Copy.CopyConstruct(&Map, &Entries));
	}

	TEST(FScriptContainerTests, DetachedCommitOwnsOldStorageAndRollbackLeavesDestinationUntouched)
	{
		using FTracked = StructConsumerTest::FLifetimeTracked;
		using FTrackedArray = std::vector<FTracked>;
		Durin::FArrayProperty Array({}, "Array", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FTrackedArray), Durin::ResolveArrayBinding<FTrackedArray>());
		FTracked::ResetCounts();
		{
			FTrackedArray Destination(1);
			Destination[0].Value = 7;
			Durin::FReflectedValueStorage Detached;
			ASSERT_TRUE(Detached.ConstructStandalone(Array));
			ASSERT_EQ(Durin::FScriptArrayHelper(Array, Detached.GetValue()).Resize(2), Durin::EContainerOpResult::Success);
			EXPECT_EQ(Destination.size(), 1u);
			EXPECT_EQ(Destination[0].Value, 7);
			ASSERT_EQ(Durin::FScriptArrayHelper(Array, &Destination).Commit(Detached.GetValue()), Durin::EContainerOpResult::Success);
			EXPECT_EQ(Destination.size(), 2u);
			Detached.Reset();
			EXPECT_EQ(FTracked::DestroyCount, 2);
		}
		EXPECT_EQ(FTracked::DefaultConstructCount, 3);
		EXPECT_EQ(FTracked::CopyConstructCount, 1);
		EXPECT_EQ(FTracked::DestroyCount, 4);

		using FMap = std::unordered_map<int32, std::string>;
		Durin::FMapProperty Map({}, "Map", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FMap), Durin::ResolveMapBinding<FMap>());
		FMap Destination{{9, "sentinel"}};
		Durin::FReflectedValueStorage Detached;
		ASSERT_TRUE(Detached.ConstructStandalone(Map));
		const Durin::FScriptMapHelper Staged(Map, Detached.GetValue());
		const int32 Key = 1;
		const std::string First = "first";
		const std::string Duplicate = "duplicate";
		EXPECT_EQ(Staged.Insert(&Key, &First), Durin::EContainerOpResult::Success);
		EXPECT_EQ(Staged.Insert(&Key, &Duplicate), Durin::EContainerOpResult::DuplicateKey);
		EXPECT_EQ(Destination, (FMap{{9, "sentinel"}}));
		Detached.Reset();
		EXPECT_EQ(Destination, (FMap{{9, "sentinel"}}));
	}

	TEST(FReflectedStructConsumerTests, LogicalEqualityUsesFieldsAssociationsAndExactFloatingBits)
	{
		std::expected<void, Durin::FPropertySnapshotError> SnapshotResult;
		Durin::FDoubleProperty DoubleProperty(
			Durin::FFieldVariant(), Durin::FName("Double"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		double PositiveZero = 0.0;
		double NegativeZero = -0.0;
		EXPECT_FALSE(Durin::ArePropertyValuesIdentical(
			&DoubleProperty, &PositiveZero, 0, &NegativeZero, 0
		));
		const double NaN = std::bit_cast<double>(uint64{0x7ff8000000000042ull});
		const double SameNaN = std::bit_cast<double>(uint64{0x7ff8000000000042ull});
		const double OtherNaN = std::bit_cast<double>(uint64{0x7ff8000000000043ull});
		EXPECT_TRUE(Durin::ArePropertyValuesIdentical(&DoubleProperty, &NaN, 0, &SameNaN, 0));
		EXPECT_FALSE(Durin::ArePropertyValuesIdentical(&DoubleProperty, &NaN, 0, &OtherNaN, 0));

		Durin::DStruct* VectorStruct = Durin::Z_Construct_DStruct_FVector3();
		Durin::FStructProperty VectorProperty(
			Durin::FFieldVariant(), Durin::FName("Vector"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, VectorStruct
		);
		Durin::FVector3 LeftVector(0.0);
		Durin::FVector3 RightVector(0.0);
		RightVector.x = -0.0;
		EXPECT_FALSE(Durin::ArePropertyValuesIdentical(&VectorProperty, &LeftVector, 0, &RightVector, 0));
		LeftVector.x = NaN;
		RightVector.x = SameNaN;
		EXPECT_TRUE(Durin::ArePropertyValuesIdentical(&VectorProperty, &LeftVector, 0, &RightVector, 0));
		RightVector.x = OtherNaN;
		EXPECT_FALSE(Durin::ArePropertyValuesIdentical(&VectorProperty, &LeftVector, 0, &RightVector, 0));

		Durin::DStruct CustomStruct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FCustomEquality"), Durin::FName("FCustomEquality"),
			sizeof(StructConsumerTest::FCustomEquality), alignof(StructConsumerTest::FCustomEquality),
			Durin::EObjectFlags::Transient
		);
		CustomStruct.InitializeOps(&Durin::GetDStructOps<StructConsumerTest::FCustomEquality>());
		Durin::FStructProperty CustomProperty(
			Durin::FFieldVariant(), Durin::FName("Custom"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &CustomStruct
		);
		StructConsumerTest::FCustomEquality LeftCustom{1, 7};
		StructConsumerTest::FCustomEquality RightCustom{99, 7};
		EXPECT_TRUE(Durin::ArePropertyValuesIdentical(&CustomProperty, &LeftCustom, 0, &RightCustom, 0));
		RightCustom.Semantic = 8;
		EXPECT_FALSE(Durin::ArePropertyValuesIdentical(&CustomProperty, &LeftCustom, 0, &RightCustom, 0));

		Durin::FMapProperty MapProperty(
			Durin::FFieldVariant(), Durin::FName("Map"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FEqualityMap), GEqualityMapHelper()
		);
		Durin::FInt32Property KeyProperty(
			Durin::FFieldVariant(&MapProperty), Durin::FName("Map_Key"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		Durin::FStringProperty ValueProperty(
			Durin::FFieldVariant(&MapProperty), Durin::FName("Map_Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		MapProperty.SetKeyProp(&KeyProperty);
		MapProperty.SetValueProp(&ValueProperty);
		FEqualityMap LeftMap;
		LeftMap.emplace(1, "one");
		LeftMap.emplace(2, "two");
		FEqualityMap RightMap;
		RightMap.emplace(2, "two");
		RightMap.emplace(1, "one");
		EXPECT_TRUE(Durin::ArePropertyValuesIdentical(&MapProperty, &LeftMap, 0, &RightMap, 0));
		RightMap[2] = "changed";
		EXPECT_FALSE(Durin::ArePropertyValuesIdentical(&MapProperty, &LeftMap, 0, &RightMap, 0));
		RightMap[2] = "two";
		Durin::FPropertyValueSnapshot LeftSnapshot;
		Durin::FPropertyValueSnapshot RightSnapshot;
		std::string Error;
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&MapProperty, &LeftMap, 0, LeftSnapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&MapProperty, &RightMap, 0, RightSnapshot))) << Durin::ToString(SnapshotResult.error());
		EXPECT_EQ(LeftSnapshot, RightSnapshot);
		EXPECT_EQ(LeftSnapshot.GetBytes(), RightSnapshot.GetBytes());
	}

	TEST(FReflectedStructConsumerTests, LogicalIdentityReportsFixedArrayDifference)
	{
		Durin::FInt32Property Values(
			Durin::FFieldVariant(), Durin::FName("Values"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 2, 0
		);
		const std::array<int32, 2> LeftValues{7, 11};
		const std::array<int32, 2> RightValues{7, 13};
		Durin::FPropertyIdentityDiagnostic Diagnostic;
		EXPECT_EQ(
			Durin::ComparePropertyValues(&Values, &LeftValues, 1, &RightValues, 1, &Diagnostic),
			Durin::EPropertyIdentityResult::Different
		);
		EXPECT_EQ(Diagnostic.PropertyPath, "Values[1]");
		EXPECT_EQ(Diagnostic.LogicalKind, Durin::DurinCodeGen::EPropertyGenFlags::Int32);
		EXPECT_EQ(Diagnostic.Reason, Durin::EPropertyIdentityReason::ValueMismatch);
		EXPECT_FALSE(Durin::ArePropertyValuesIdentical(&Values, &LeftValues, 1, &RightValues, 1));
	}

	TEST(FReflectedStructConsumerTests, LogicalIdentityReportsCanonicalMapPathsIndependentOfIterationOrder)
	{
		Durin::FMapProperty MapProperty(
			Durin::FFieldVariant(), Durin::FName("Map"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(FEqualityMap), GEqualityMapHelper()
		);
		Durin::FInt32Property KeyProperty(
			Durin::FFieldVariant(&MapProperty), Durin::FName("Map_Key"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		Durin::FStringProperty ValueProperty(
			Durin::FFieldVariant(&MapProperty), Durin::FName("Map_Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0
		);
		MapProperty.SetKeyProp(&KeyProperty);
		MapProperty.SetValueProp(&ValueProperty);

		FEqualityMap FirstLeft{{3, "changed"}, {1, "changed"}, {2, "same"}};
		FEqualityMap SecondLeft{{2, "same"}, {1, "changed"}, {3, "changed"}};
		FEqualityMap Right{{3, "right"}, {2, "same"}, {1, "right"}};
		Durin::FPropertyIdentityDiagnostic FirstDiagnostic;
		Durin::FPropertyIdentityDiagnostic SecondDiagnostic;
		EXPECT_EQ(
			Durin::ComparePropertyValues(&MapProperty, &FirstLeft, 0, &Right, 0, &FirstDiagnostic),
			Durin::EPropertyIdentityResult::Different
		);
		EXPECT_EQ(
			Durin::ComparePropertyValues(&MapProperty, &SecondLeft, 0, &Right, 0, &SecondDiagnostic),
			Durin::EPropertyIdentityResult::Different
		);
		EXPECT_EQ(FirstDiagnostic.PropertyPath, SecondDiagnostic.PropertyPath);
		EXPECT_EQ(FirstDiagnostic.Reason, Durin::EPropertyIdentityReason::ValueMismatch);
		EXPECT_EQ(FirstDiagnostic.PropertyPath.find("Map{"), 0u);
	}

	TEST(FReflectedStructConsumerTests, LogicalIdentityRejectsDescriptorCyclesAndExcessiveDepth)
	{
		Durin::FDStructOps CompleteOps;
		CompleteOps.bHasCompleteAuthoredFields = true;
		std::array<std::byte, 64> Left{};
		std::array<std::byte, 64> Right{};

		Durin::DStruct CycleA(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FCycleA"), Durin::FName("FCycleA"),
			64, 8, Durin::EObjectFlags::Transient
		);
		Durin::DStruct CycleB(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FCycleB"), Durin::FName("FCycleB"),
			64, 8, Durin::EObjectFlags::Transient
		);
		CycleA.InitializeOps(&CompleteOps);
		CycleB.InitializeOps(&CompleteOps);
		Durin::FStructProperty AToB(
			Durin::FFieldVariant(&CycleA), Durin::FName("B"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &CycleB
		);
		Durin::FStructProperty BToA(
			Durin::FFieldVariant(&CycleB), Durin::FName("A"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &CycleA
		);
		CycleA.SetChildProperties(&AToB);
		CycleB.SetChildProperties(&BToA);
		Durin::FStructProperty CycleRoot(
			Durin::FFieldVariant(), Durin::FName("Root"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &CycleA
		);
		Durin::FPropertyIdentityDiagnostic Diagnostic;
		EXPECT_EQ(
			Durin::ComparePropertyValues(&CycleRoot, &Left, 0, &Right, 0, &Diagnostic),
			Durin::EPropertyIdentityResult::Unsupported
		);
		EXPECT_EQ(Diagnostic.PropertyPath, "Root.B.A");
		EXPECT_EQ(Diagnostic.Reason, Durin::EPropertyIdentityReason::DescriptorCycle);

		constexpr size_t StructCount = Durin::PropertyIdentityMaxDepth + 2;
		std::vector<std::unique_ptr<Durin::DStruct>> Structs;
		std::vector<std::unique_ptr<Durin::FStructProperty>> Fields;
		Structs.reserve(StructCount);
		Fields.reserve(StructCount - 1);
		for (size_t Index = 0; Index < StructCount; ++Index)
		{
			Structs.push_back(std::make_unique<Durin::DStruct>(
				Durin::EC_StaticConstructor,
				Durin::FName(std::format("Tests::FDepth{}", Index)),
				Durin::FName(std::format("FDepth{}", Index)),
				64, 8, Durin::EObjectFlags::Transient
			));
			Structs.back()->InitializeOps(&CompleteOps);
		}
		for (size_t Index = 0; Index + 1 < StructCount; ++Index)
		{
			Fields.push_back(std::make_unique<Durin::FStructProperty>(
				Durin::FFieldVariant(Structs[Index].get()), Durin::FName("Next"), Durin::EObjectFlags::NoFlags,
				Durin::EPropertyFlags::None, 1, 0, Structs[Index + 1].get()
			));
			Structs[Index]->SetChildProperties(Fields.back().get());
		}
		Durin::FStructProperty DepthRoot(
			Durin::FFieldVariant(), Durin::FName("Depth"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, Structs.front().get()
		);
		EXPECT_EQ(
			Durin::ComparePropertyValues(&DepthRoot, &Left, 0, &Right, 0, &Diagnostic),
			Durin::EPropertyIdentityResult::Unsupported
		);
		EXPECT_EQ(Diagnostic.Reason, Durin::EPropertyIdentityReason::DepthLimit);
		EXPECT_LE(Diagnostic.PropertyPath.size(), Durin::PropertyIdentityMaxPathLength);
	}

	TEST(FReflectedStructConsumerTests, HiddenReferencesAreCollectedAndRootedBySnapshots)
	{
		std::expected<void, Durin::FPropertySnapshotError> SnapshotResult;
		EnsureSnapshotTestsInitialized();
		using FHiddenReference = StructConsumerTest::FHiddenReference;
		Durin::DStruct Struct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FHiddenReference"), Durin::FName("FHiddenReference"),
			sizeof(FHiddenReference), alignof(FHiddenReference), Durin::EObjectFlags::Transient
		);
		Struct.InitializeOps(&Durin::GetDStructOps<FHiddenReference>());
		using FValues = std::vector<FHiddenReference>;
		Durin::FArrayProperty Property({}, "Hidden", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 2, 0, sizeof(FValues), GSnapshotVectorHelper<FHiddenReference>());
		Durin::FStructProperty Inner(Durin::FFieldVariant(&Property), "Element", Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &Struct);
		Property.SetInner(&Inner);
		auto* Referenced = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey ReferencedKey(Referenced);
		FValues Values[2];
		Values[0].push_back({Durin::NewObject<Durin::DObject>()});
		Values[1] = {{Referenced}, {Referenced}};
		Durin::FPropertyValueSnapshot Snapshot;
		ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValue(&Property, Values, 1, Snapshot))) << Durin::ToString(SnapshotResult.error());
		ASSERT_EQ(Snapshot.GetReferencedObjects().size(), 1u);
		EXPECT_EQ(Snapshot.GetReferencedObjects()[0], Referenced);
		Durin::FPropertyValueSnapshotPayload Transaction;
		ASSERT_TRUE(Durin::CapturePropertyValuePayload(&Property, Values, 1, Transaction, true));
		EXPECT_TRUE(Transaction.GetReferencedObjectKeys().empty());
		Values[0].clear();
		Values[1].clear();
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ReferencedKey), Referenced);

		Snapshot = {};
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ReferencedKey), nullptr);
	}

	TEST(FReflectedStructConsumerTests, ArchiveRepairsDecodedStructsAndReportsRejection)
	{
		using FValue = StructConsumerTest::FCustomArchiveValue;
		using FTraits = Durin::TDStructOpsTraits<FValue>;
		Durin::DStruct Struct(
			Durin::EC_StaticConstructor,
			Durin::FName("Tests::FCustomArchiveValue"),
			Durin::FName("FCustomArchiveValue"),
			sizeof(FValue), alignof(FValue), Durin::EObjectFlags::Transient
		);
		Struct.InitializeOps(&Durin::GetDStructOps<FValue>());
		Durin::FInt32Property ReflectedValue(
			Durin::FFieldVariant(&Struct), Durin::FName("Value"),
			Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::None, 1,
			static_cast<uint16>(offsetof(FValue, Value))
		);
		Struct.SetChildProperties(&ReflectedValue);
		Durin::FStructProperty Property(
			Durin::FFieldVariant(), Durin::FName("Custom"),
			Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::None, 1, 0,
			&Struct
		);

		FTraits::SerializeCount = 0;
		FTraits::PostDeserializeCount = 0;
		FValue Source{21, 999};
		Durin::FByteBuffer Bytes;
		Durin::FObjectMemoryWriter Writer(Bytes);
		Durin::SerializeReflectedPropertyValue(Writer, Property, &Source);
		ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
		EXPECT_EQ(FTraits::SerializeCount, 1);
		ASSERT_EQ(Bytes.size(), sizeof(int32));

		FValue Destination{};
		Durin::FObjectMemoryReader Reader(Bytes);
		Durin::SerializeReflectedPropertyValue(Reader, Property, &Destination);
		ASSERT_FALSE(Reader.IsError()) << Reader.GetError();
		EXPECT_EQ(FTraits::SerializeCount, 2);
		EXPECT_EQ(FTraits::PostDeserializeCount, 1);
		EXPECT_EQ(FTraits::LastSource, Durin::EDStructDeserializeSource::RuntimeArchive);
		EXPECT_EQ(Destination.Value, 21);
		EXPECT_EQ(Destination.Derived, 42);

		Durin::FByteBuffer Truncated(Bytes.begin(), Bytes.end() - 1);
		FValue TruncatedDestination{};
		Durin::FObjectMemoryReader TruncatedReader(Truncated);
		Durin::SerializeReflectedPropertyValue(TruncatedReader, Property, &TruncatedDestination);
		EXPECT_TRUE(TruncatedReader.IsError());
		EXPECT_NE(TruncatedReader.GetError().find("ArchiveFailure"), std::string_view::npos);
		EXPECT_EQ(FTraits::PostDeserializeCount, 1);

		Source = {-1, 0};
		Bytes.clear();
		Durin::FObjectMemoryWriter RejectionWriter(Bytes);
		Durin::SerializeReflectedPropertyValue(RejectionWriter, Property, &Source);
		ASSERT_FALSE(RejectionWriter.IsError());
		FValue RejectionDestination{};
		Durin::FObjectMemoryReader RejectionReader(Bytes);
		Durin::SerializeReflectedPropertyValue(RejectionReader, Property, &RejectionDestination);
		EXPECT_TRUE(RejectionReader.IsError());
		EXPECT_EQ(FTraits::PostDeserializeCount, 2);
	}
} // namespace

TEST(FReflectedStructConsumerTests, TypedStorageFailureOwnsContextAndPreservesLiveStorage)
{
	using namespace Durin;
	std::expected<void, FPropertyValueError> Saved;
	{
		FInt32Property Property({}, "TemporaryValue", EObjectFlags::NoFlags,
			EPropertyFlags::None, 2, 0);
		FReflectedValueStorage Storage;
		Saved = Storage.DefaultConstruct(&Property, 5);
		ASSERT_FALSE(Saved);
		EXPECT_EQ(Saved.error().Code, EPropertyValueError::InvalidArrayIndex);
		EXPECT_EQ(Saved.error().Operation, EPropertyValueOperation::Storage);
		EXPECT_FALSE(Storage.IsLive());
		EXPECT_EQ(Storage.GetContainer(), nullptr);
		EXPECT_EQ(Storage.GetArrayIndex(), 0u);
		ASSERT_TRUE(Storage.DefaultConstruct(&Property, 1));
		*static_cast<int32*>(Storage.GetValue()) = 73;
		const auto Again = Storage.DefaultConstruct(&Property, 0);
		EXPECT_EQ(Again.error().Code, EPropertyValueError::StorageAlreadyLive);
		EXPECT_EQ(*static_cast<int32*>(Storage.GetValue()), 73);
		EXPECT_EQ(Storage.GetArrayIndex(), 1u);
		const auto Null = Storage.CopyAssign(nullptr);
		EXPECT_EQ(Null.error().Code, EPropertyValueError::NullValue);
		EXPECT_EQ(Null.error().ArrayIndex, 1u);
		EXPECT_EQ(*static_cast<int32*>(Storage.GetValue()), 73);
	}
	EXPECT_EQ(Saved.error().PropertyName, "TemporaryValue");
	EXPECT_EQ(Saved.error().ArrayIndex, 5u);
	EXPECT_EQ(Saved.error().ArrayDim, 2u);
	EXPECT_EQ(Saved.error().ValueSize, sizeof(int32));
	EXPECT_EQ(Saved.error().ValueAlignment, alignof(int32));
	FReflectedValueStorage Empty;
	EXPECT_EQ(Empty.DefaultConstruct(nullptr).error().Code, EPropertyValueError::NullProperty);
	EXPECT_EQ(Empty.CopyAssign(nullptr).error().Code, EPropertyValueError::StorageNotLive);
}

TEST(FPropertyValueSnapshotTests, TypedSnapshotValidationOwnsContextAndPreservesOutputs)
{
	using namespace Durin;
	std::expected<void, FPropertySnapshotError> Saved;
	{
		FInt32Property Property({}, "TemporarySnapshot", EObjectFlags::NoFlags,
			EPropertyFlags::None, 1, 0);
		int32 Value = 42;
		FPropertyValueSnapshotPayload Payload;
		ASSERT_TRUE(CapturePropertyValuePayload(&Property, &Value, 0, Payload));
		const auto Bytes = Payload.GetBytes();
		Saved = CapturePropertyValuePayload(&Property, &Value, 7, Payload);
		EXPECT_EQ(Saved.error().Code, EPropertySnapshotError::InvalidArrayIndex);
		EXPECT_EQ(Saved.error().Operation, EPropertySnapshotOperation::Capture);
		EXPECT_EQ(Payload.GetBytes(), Bytes);
		EXPECT_EQ(CapturePropertyValuePayload(nullptr, &Value, 0, Payload).error().Code,
			EPropertySnapshotError::NullProperty);
		EXPECT_EQ(CapturePropertyValuePayload(&Property, nullptr, 0, Payload).error().Code,
			EPropertySnapshotError::NullContainer);
		Value = 91;
		const auto Restore = RestorePropertyValuePayload(&Property, &Value, 3, Payload);
		EXPECT_EQ(Restore.error().Code, EPropertySnapshotError::InvalidArrayIndex);
		EXPECT_EQ(Restore.error().Operation, EPropertySnapshotOperation::Restore);
		EXPECT_EQ(Value, 91);
		EXPECT_EQ(Payload.GetBytes(), Bytes);
		// A malformed payload retains a distinct trailing-byte cause.
		const_cast<FByteBuffer&>(Payload.GetBytes()).push_back(std::byte{0});
		const auto Trailing = RestorePropertyValuePayload(&Property, &Value, 0, Payload);
		ASSERT_FALSE(Trailing);
		EXPECT_EQ(Trailing.error().Code, EPropertySnapshotError::TrailingBytes);
		EXPECT_EQ(Trailing.error().ArchiveCode, EArchiveFailureCode::TrailingData);
		EXPECT_EQ(Trailing.error().ActualCount, 1u);
		EXPECT_EQ(Trailing.error().ExpectedCount, 0u);
	}
	EXPECT_EQ(Saved.error().PropertyName, "TemporarySnapshot");
	EXPECT_EQ(Saved.error().ArrayIndex, 7u);
	EXPECT_EQ(Saved.error().ArrayDim, 1u);
}

TEST(FPropertyValueSnapshotTests, SnapshotReportsUnavailableMapValueConstruction)
{
	using namespace Durin;
	using V = StructConsumerTest::FNoDefault;
	using M = std::unordered_map<int32, V>;
	DStruct Struct(EC_StaticConstructor, "Tests::SnapshotNoDefault", "SnapshotNoDefault",
		sizeof(V), alignof(V), EObjectFlags::Transient);
	Struct.InitializeOps(&GetDStructOps<V>());
	FInt32Property Field(FFieldVariant(&Struct), "Value", EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0);
	Struct.SetChildProperties(&Field);
	ASSERT_TRUE(Struct.Link());
	FMapProperty Map({}, "Values", EObjectFlags::NoFlags, EPropertyFlags::None, 1, 0,
		sizeof(M), ResolveMapBinding<M>());
	FInt32Property Key(FFieldVariant(&Map), "Key", EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0);
	FStructProperty Value(FFieldVariant(&Map), "Element", EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0, &Struct);
	Map.SetKeyProp(&Key);
	Map.SetValueProp(&Value);
	M Source;
	Source.try_emplace(3, 37);
	FPropertyValueSnapshotPayload Payload;
	ASSERT_TRUE(CapturePropertyValuePayload(&Map, &Source, 0, Payload));
	M Destination;
	const auto Result = RestorePropertyValuePayload(&Map, &Destination, 0, Payload);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, EPropertySnapshotError::ArchiveFailure);
	EXPECT_EQ(Result.error().ArchiveCode, EArchiveFailureCode::UnsupportedOperation);
}

TEST(FPropertyValueSnapshotTests, SnapshotRejectsInvalidMapKey)
{
	using namespace Durin;
	using M = std::unordered_map<int32, int32>;
	FMapProperty Map({}, "UnsupportedKeyMap", EObjectFlags::NoFlags, EPropertyFlags::None, 1, 0,
		sizeof(M), ResolveMapBinding<M>());
	FEnumProperty Key(FFieldVariant(&Map), "UnknownKeyEnum", EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0, sizeof(int32), nullptr);
	FInt32Property Value(FFieldVariant(&Map), "Value", EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0);
	Map.SetKeyProp(&Key);
	Map.SetValueProp(&Value);
	M Input;
	FPropertyValueSnapshotPayload Payload;
	const auto Result = CapturePropertyValuePayload(&Map, &Input, 0, Payload);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, EPropertySnapshotError::InvalidMapKey);
	EXPECT_EQ(Result.error().PropertyName, "UnsupportedKeyMap");
	EXPECT_FALSE(Payload.IsValid());
}

TEST(FPropertyValueSnapshotTests, SaveOverrideCopyFailureDoesNotPublishEntry)
{
	using namespace Durin;
	DClass Class(EC_StaticConstructor, "Tests::OverrideCopyOwner", sizeof(DObject), alignof(DObject),
		EObjectFlags::Transient, EClassFlags::None, EClassCastFlags::DClass, nullptr);
	struct FRejectCopy
	{
		FRejectCopy() = default;
		FRejectCopy(const FRejectCopy&) { throw std::runtime_error("copy rejected"); }
		auto operator=(const FRejectCopy&) -> FRejectCopy& = default;
	};
	FProperty Property(FFieldVariant(&Class), "Value", EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0, sizeof(FRejectCopy), &TNativeValueOps<FRejectCopy>);
	Class.SetChildProperties(&Property);
	DObject Object(FObjectInitializer{.Class = &Class, .Name = "OverrideOwner"});
	FObjectSaveOverrides Overrides;
	const auto Result = Overrides.AddPropertyValue(Object, Property, FRejectCopy{});
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, ESaveOverrideError::ValueCopyFailed);
	EXPECT_EQ(Result.error().PropertyName, "Value");
	EXPECT_EQ(Result.error().ObjectPath, Object.GetObjectPath());
	EXPECT_TRUE(Overrides.IsEmpty());
	EXPECT_EQ(Overrides.FindObject(Object), nullptr);
	ASSERT_TRUE(Overrides.AddObjectOmission(Object));
	const auto Conflict = Overrides.AddObjectOmission(Object);
	EXPECT_EQ(Conflict.error().Code, ESaveOverrideError::ObjectConflict);
	EXPECT_EQ(Overrides.GetObjects().size(), 1u);
}

TEST(FPropertyValueSnapshotTests, SaveOverrideSnapshotFailureDoesNotPublishEntry)
{
	using namespace Durin;
	struct FUnreflectedValue { int32 Value; };
	DClass Class(EC_StaticConstructor, "Tests::OverrideSnapshotOwner", sizeof(DObject), alignof(DObject),
		EObjectFlags::Transient, EClassFlags::None, EClassCastFlags::DClass, nullptr);
	FProperty Property(FFieldVariant(&Class), "Opaque", EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0, sizeof(FUnreflectedValue), &TNativeValueOps<FUnreflectedValue>);
	Class.SetChildProperties(&Property);
	DObject Object(FObjectInitializer{.Class = &Class, .Name = "OverrideOwner"});
	FObjectSaveOverrides Overrides;
	const auto Result = Overrides.AddPropertyValue(Object, Property, FUnreflectedValue{17});
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, ESaveOverrideError::SnapshotFailed);
	EXPECT_TRUE(Overrides.IsEmpty());
	EXPECT_EQ(Overrides.FindObject(Object), nullptr);
}

TEST(FPropertyValueSnapshotTests, ObjectCopyValidationOwnsTypeContext)
{
	using namespace Durin;
	std::expected<void, FObjectPropertyCopyError> Result;
	{
		DClass SourceClass(EC_StaticConstructor, "Tests::CopySource", sizeof(DObject), alignof(DObject),
			EObjectFlags::Transient, EClassFlags::None, EClassCastFlags::DClass, nullptr);
		DClass DestinationClass(EC_StaticConstructor, "Tests::CopyDestination", sizeof(DObject), alignof(DObject),
			EObjectFlags::Transient, EClassFlags::None, EClassCastFlags::DClass, nullptr);
		DObject Source(FObjectInitializer{.Class = &SourceClass, .Name = "Source"});
		DObject Destination(FObjectInitializer{.Class = &DestinationClass, .Name = "Destination"});
		Result = CopyEditableObjectProperties(&Source, &Destination, {});
		EXPECT_EQ(Result.error().SourcePath, Source.GetObjectPath());
		EXPECT_EQ(Result.error().DestinationPath, Destination.GetObjectPath());
	}
	EXPECT_EQ(Result.error().Code, EObjectPropertyCopyError::InvalidObjects);
	EXPECT_EQ(Result.error().Operation, EObjectPropertyCopyOperation::Editable);
	EXPECT_EQ(Result.error().SourceType, "Tests::CopySource");
	EXPECT_EQ(Result.error().DestinationType, "Tests::CopyDestination");
	const auto Missing = InitializeObjectFromDefaults(nullptr, nullptr, {});
	EXPECT_EQ(Missing.error().Code, EObjectPropertyCopyError::InvalidObjects);
	EXPECT_EQ(Missing.error().Operation, EObjectPropertyCopyOperation::Defaults);
}

TEST(FPropertyValueSnapshotTests, DefaultCopyRejectsUnavailablePropertyLifecycle)
{
	using namespace Durin;
	DClass Class(EC_StaticConstructor, "Tests::DefaultCopyOwner", sizeof(DObject), alignof(DObject),
		EObjectFlags::Transient, EClassFlags::None, EClassCastFlags::DClass, nullptr);
	FProperty Property(FFieldVariant(&Class), "Unavailable", EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0, sizeof(int32));
	Class.SetChildProperties(&Property);
	DObject Source(FObjectInitializer{.Class = &Class, .Name = "Source"});
	DObject Destination(FObjectInitializer{.Class = &Class, .Name = "Destination"});
	const auto Result = InitializeObjectFromDefaults(&Source, &Destination, {});
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, EObjectPropertyCopyError::ValueCopy);
	EXPECT_EQ(Result.error().PropertyName, "Unavailable");
}

TEST(FPropertyValueSnapshotTests, EditableCopyFailureRollsBackEarlierFields)
{
	using namespace Durin;
	struct FCopyObject : DObject
	{
		FCopyObject(DClass* Class, FName Name) : DObject(FObjectInitializer{.Class = Class, .Name = Name}) {}
		int32 Value = 0;
		int32 Opaque = 0;
	};
	DClass Class(EC_StaticConstructor, "Tests::EditableCopyOwner", sizeof(FCopyObject), alignof(FCopyObject),
		EObjectFlags::Transient, EClassFlags::None, EClassCastFlags::DClass, nullptr);
	FInt32Property First(FFieldVariant(&Class), "Value", EObjectFlags::NoFlags,
		EPropertyFlags::Edit, 1, STRUCT_OFFSET_UINT16(FCopyObject, Value));
	FProperty Second(FFieldVariant(&Class), "Opaque", EObjectFlags::NoFlags,
		EPropertyFlags::Edit, 1, STRUCT_OFFSET_UINT16(FCopyObject, Opaque), sizeof(int32));
	First.SetNext(&Second);
	Class.SetChildProperties(&First);
	FCopyObject Source(&Class, "Source"), Destination(&Class, "Destination");
	Source.Value = 99;
	Destination.Value = 7;
	const auto Result = CopyEditableObjectProperties(&Source, &Destination, {});
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, EObjectPropertyCopyError::Snapshot);
	EXPECT_EQ(Result.error().PropertyName, "Opaque");
	EXPECT_FALSE(Result.error().RollbackCause.has_value());
	EXPECT_EQ(Destination.Value, 7);
	EXPECT_EQ(Source.Value, 99);
}
