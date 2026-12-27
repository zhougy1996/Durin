#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DefaultObjectGraph.h"
#include "DObject/DefaultDeltaPlan.h"
#include "DObject/TransactionSerialization.h"
#include "DObject/Object.h"
#include "DObject/ObjectGroupDuplication.h"
#include "Misc/ITransaction.h"
#include "DObject/ObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ReferencerInformation.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/Internal/ChunkedObjectArray.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/Archive.h"
#include "DObject/OverridableManager.h"
#include "DObject/DObjectArray.h"
#include "DObject/AssetPath.h"
#include "DObject/Package.h"
#include "DObject/PackageCapture.h"
#include "DObject/PropertyKindTraits.h"
#include "DObject/PropertyValueIterator.h"
#include "CoreGlobals.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "Math/Color.h"
#include "NativeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "FunctionReflectionTestTypes.h"
#include "Threading/RunnableThread.h"
#include "Tasks/TaskScheduler.h"

#include <gtest/gtest.h>

namespace StructOpsTest
{
	inline uint32 DefaultSequence = 0;
	inline Durin::DStruct* ReentrantDefaultStruct = nullptr;
	inline Durin::DObject* DefaultReferenceTarget = nullptr;
	inline uint32 SideEffectSequence = 0;
	inline std::vector<Durin::DObject*> SideEffectObjects;

	auto ConstructStableDefault(void* Destination) -> void
	{
		std::construct_at(static_cast<int32*>(Destination), 7);
	}

	auto ConstructChangingDefault(void* Destination) -> void
	{
		std::construct_at(static_cast<int32*>(Destination), static_cast<int32>(++DefaultSequence));
	}

	auto ConstructReentrantDefault(void* Destination) -> void
	{
		(void)ReentrantDefaultStruct->GetDefaultValue();
		std::construct_at(static_cast<int32*>(Destination), 7);
	}

	struct FReferenceDefault
	{
		Durin::DObject* Value = nullptr;
	};

	struct FAuthoritativeText
	{
		std::string Value = "default";
	};

	auto ConstructAuthoritativeText(void* Destination) -> void
	{
		std::construct_at(static_cast<FAuthoritativeText*>(Destination));
	}

	auto DestroyAuthoritativeText(void* Value) -> void
	{
		std::destroy_at(static_cast<FAuthoritativeText*>(Value));
	}

	auto IdenticalAuthoritativeText(const void* Left, const void* Right) -> bool
	{
		auto Fold = [](std::string Value) {
			std::ranges::transform(Value, Value.begin(), [](unsigned char Character) {
				return static_cast<char>(std::tolower(Character));
			});
			return Value;
		};
		return Fold(static_cast<const FAuthoritativeText*>(Left)->Value)
			== Fold(static_cast<const FAuthoritativeText*>(Right)->Value);
	}

	auto ConstructReferenceDefault(void* Destination) -> void
	{
		std::construct_at(
			static_cast<FReferenceDefault*>(Destination),
			FReferenceDefault{DefaultReferenceTarget});
	}

	auto ConstructSideEffectDefault(void* Destination) -> void
	{
		SideEffectObjects.push_back(Durin::NewObject<Durin::DObject>(
			Durin::GetTransientPackage(), Durin::FName(std::format("StructDefaultSideEffect{}", ++SideEffectSequence))));
		std::construct_at(static_cast<int32*>(Destination), 7);
	}

	auto DestroyReferenceDefault(void* Value) -> void
	{
		std::destroy_at(static_cast<FReferenceDefault*>(Value));
	}

	auto CollectReferenceDefault(void* Value, Durin::FReferenceCollector& Collector) -> void
	{
		Collector.AddReferencedObject(static_cast<FReferenceDefault*>(Value)->Value);
	}

	auto SerializeDefault(Durin::FArchive&, void*) -> void
	{
	}

	struct FUnsupportedArchiveLayout
	{
		int32 Value = 0;
	};
	struct FIncompleteAuthoredStruct
	{
		int32 Value = 0;
	};

	struct FOrdinary
	{
		int32 Value = 7;
	};

	struct FMoveOnly
	{
		int32 Value = 0;

		FMoveOnly() = default;
		FMoveOnly(const FMoveOnly&) = delete;
		auto operator=(const FMoveOnly&) -> FMoveOnly& = delete;
		FMoveOnly(FMoveOnly&&) = default;
		auto operator=(FMoveOnly&&) -> FMoveOnly& = default;
	};

	struct FDeletedDefault
	{
		FDeletedDefault() = delete;
		explicit FDeletedDefault(int32 InValue)
			: Value(InValue)
		{
		}
		int32 Value = 0;
	};

	struct FNonTrivial
	{
		std::string Value;
	};

	struct FCustomOps
	{
		int32 Value = 0;
	};

	struct FMalformedIdentical
	{
	};
} // namespace StructOpsTest

namespace Durin
{
	template<>
	struct TDStructOpsTraits<StructOpsTest::FCustomOps>
		: TDStructOpsTraitsBase<StructOpsTest::FCustomOps>
	{
		static constexpr bool bWithZeroConstruct = true;
		static constexpr bool bWithIdentical = true;
		static constexpr bool bWithSerializer = true;
		static constexpr bool bWithPostDeserialize = true;
		static constexpr bool bWithReferenceCollector = true;
		static constexpr bool bHasCompleteAuthoredFields = false;

		static auto ZeroConstruct(void* Destination) -> void
		{
			std::construct_at(static_cast<StructOpsTest::FCustomOps*>(Destination));
		}

		static auto Identical(
			const StructOpsTest::FCustomOps& Left,
			const StructOpsTest::FCustomOps& Right
		) -> bool
		{
			return Left.Value == Right.Value;
		}

		static auto Serialize(FArchive&, StructOpsTest::FCustomOps&) -> void {}
		static auto PostDeserialize(
			StructOpsTest::FCustomOps&,
			FDStructPostDeserializeContext&
		) -> std::expected<void, FObjectValidationError> { return {}; }
		static auto CollectReferences(
			StructOpsTest::FCustomOps&,
			FReferenceCollector&
		) -> void {}
	};

	template<>
	struct TDStructOpsTraits<StructOpsTest::FMalformedIdentical>
		: TDStructOpsTraitsBase<StructOpsTest::FMalformedIdentical>
	{
		static constexpr bool bWithIdentical = true;
		static auto Identical(
			const StructOpsTest::FMalformedIdentical&,
			const StructOpsTest::FMalformedIdentical&
		) -> void {}
	};
} // namespace Durin

template<typename T>
concept CArchiveWritable = requires(Durin::FArchive& Archive, T& Value)
{
	Archive << Value;
};

static_assert(CArchiveWritable<int32>);
static_assert(CArchiveWritable<Durin::FGuid>);
static_assert(!CArchiveWritable<StructOpsTest::FUnsupportedArchiveLayout>);

static_assert(!Durin::Private::CValidDStructIdenticalTrait<
			  StructOpsTest::FMalformedIdentical,
			  Durin::TDStructOpsTraits<StructOpsTest::FMalformedIdentical>>);
namespace
{
	using Durin::DurinCodeGen::FPropertyParamsBase;
	using Durin::DurinCodeGen::FInt32PropertyParams;
	using Durin::DurinCodeGen::EPropertyGenFlags;

	static_assert(!std::is_constructible_v<FPropertyParamsBase, const char*, Durin::EPropertyFlags,
		uint16, uint32, EPropertyGenFlags>);
	static_assert(!std::is_constructible_v<FPropertyParamsBase, const FInt32PropertyParams&>);
	static_assert(!std::is_assignable_v<decltype((std::declval<FInt32PropertyParams&>().Kind)), EPropertyGenFlags>);
	static_assert(FInt32PropertyParams("Value", Durin::EPropertyFlags::None, 1, 0).Kind == EPropertyGenFlags::Int32);

	struct FReflectedPropertyOwnerForTest
	{
		int32 Value = 0;
		Durin::DObject* ObjectValue = nullptr;
		Durin::TObjectPtr<Durin::DObject> ObjectPtrValue;
		std::string StringValue;
		Durin::FName NameValue;
		std::vector<Durin::DObject*> ObjectArray;
		std::vector<Durin::TObjectPtr<Durin::DObject>> ObjectPtrArray;
		std::unordered_map<std::string, int32> StringToInt;
		std::vector<std::vector<int32>> NestedScores;
		std::unordered_map<std::string, std::vector<Durin::DObject*>> ObjectLists;
	};

	enum class EReflectedEnumForTest : uint8
	{
		A,
		B = 4
	};

	enum class ESignedEnumValueForTest : int8
	{
		Negative = -1,
		Positive = 1
	};

	enum class EUnsignedEnumValueForTest : uint64
	{
		Low = 0,
		High = std::numeric_limits<uint64>::max()
	};

	struct FBuiltInLeafOwnerForTest
	{
		bool BoolValue = false;
		int8 Int8Value = 0;
		int16 Int16Value = 0;
		int32 Int32Value = 0;
		int64 Int64Value = 0;
		uint8 UInt8Value = 0;
		uint16 UInt16Value = 0;
		uint32 UInt32Value = 0;
		uint64 UInt64Value = 0;
		float FloatValue = 0.0f;
		double DoubleValue = 0.0;
		std::string StringValue;
		Durin::FName NameValue;
		Durin::FGuid GuidValue;
		int32 FixedValues[2] = {};
		int8 EnumInt8 = 0;
		int16 EnumInt16 = 0;
		int32 EnumInt32 = 0;
		int64 EnumInt64 = 0;
		uint8 EnumUInt8 = 0;
		uint16 EnumUInt16 = 0;
		uint32 EnumUInt32 = 0;
		uint64 EnumUInt64 = 0;
		Durin::DObject* RawObject = nullptr;
		Durin::TObjectPtr<Durin::DObject> ObjectPtr;
	};

	template<Durin::DurinCodeGen::EEnumUnderlyingType UnderlyingType, typename TValue>
	auto GetBuiltInLeafEnumForTest() -> Durin::DEnum*
	{
		static Durin::DEnum* Enum = new Durin::DEnum(
			Durin::EC_StaticConstructor,
			Durin::FName(std::format("BuiltInLeafEnum{}", static_cast<uint8>(UnderlyingType))),
			Durin::FName(std::format("BuiltInLeafEnum{}", static_cast<uint8>(UnderlyingType))),
			Durin::FName(std::format("BuiltInLeafEnum{}", static_cast<uint8>(UnderlyingType))),
			"",
			true,
			UnderlyingType,
			static_cast<uint16>(sizeof(TValue)),
			std::vector<Durin::FEnumValue>{},
			Durin::EObjectFlags::Transient
		);
		return Enum;
	}

TEST(FCoreDObjectReflectionTests, PropertyKindTraitsClassifyKinds)
{
	using enum Durin::DurinCodeGen::EPropertyGenFlags;
	using Durin::DurinCodeGen::AllPropertyKinds;
	using Durin::DurinCodeGen::IsBitwiseIdentityKind;
	using Durin::DurinCodeGen::IsFixedWidthScalarKind;
	using Durin::DurinCodeGen::IsFloatingPointKind;
	using Durin::DurinCodeGen::IsIntegralKind;
	using Durin::DurinCodeGen::IsNumericKind;
	using Durin::DurinCodeGen::IsSignedIntegralKind;
	using Durin::DurinCodeGen::IsUnsignedIntegralKind;

	constexpr std::array SignedIntegralKinds{Int8, Int16, Int32, Int64};
	constexpr std::array UnsignedIntegralKinds{UInt8, UInt16, UInt32, UInt64};
	constexpr std::array FloatingPointKinds{Float, Double};
	constexpr std::array FixedWidthScalarKinds{
		Bool,
		Int8, Int16, Int32, Int64,
		UInt8, UInt16, UInt32, UInt64,
		Float, Double,
		Enum,
		Byte,
	};
	constexpr std::array BitwiseIdentityKinds{
		Bool,
		Int8, Int16, Int32, Int64,
		UInt8, UInt16, UInt32, UInt64,
		Float, Double,
		Enum,
		Byte,
	};
	auto Contains = [](const auto& Kinds, const auto Kind) {
		return std::ranges::find(Kinds, Kind) != Kinds.end();
	};

	for (const auto Kind : AllPropertyKinds)
	{
		const bool bSignedIntegral = Contains(SignedIntegralKinds, Kind);
		const bool bUnsignedIntegral = Contains(UnsignedIntegralKinds, Kind);
		const bool bFloatingPoint = Contains(FloatingPointKinds, Kind);
		EXPECT_EQ(IsSignedIntegralKind(Kind), bSignedIntegral);
		EXPECT_EQ(IsUnsignedIntegralKind(Kind), bUnsignedIntegral);
		EXPECT_EQ(IsIntegralKind(Kind), bSignedIntegral || bUnsignedIntegral);
		EXPECT_EQ(IsFloatingPointKind(Kind), bFloatingPoint);
		EXPECT_EQ(IsNumericKind(Kind), bSignedIntegral || bUnsignedIntegral || bFloatingPoint);
		EXPECT_EQ(IsFixedWidthScalarKind(Kind), Contains(FixedWidthScalarKinds, Kind));
		EXPECT_EQ(IsBitwiseIdentityKind(Kind), Contains(BitwiseIdentityKinds, Kind));
	}
}

TEST(FCoreDObjectReflectionTests, BitwiseIdentityDistinguishesFloatingPointRepresentations)
{
	Durin::FNumericProperty Property(
		Durin::FFieldVariant(), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
		Durin::EPropertyFlags::None, 1, 0, sizeof(float),
		Durin::DurinCodeGen::EPropertyGenFlags::Float, nullptr
	);
	const float PositiveZero = 0.0f;
	const float NegativeZero = -0.0f;
	EXPECT_EQ(PositiveZero, NegativeZero);

	Durin::FPropertyIdentityDiagnostic Diagnostic;
	EXPECT_EQ(
		Durin::ComparePropertyValues(
			&Property, &PositiveZero, 0, &NegativeZero, 0, &Diagnostic),
		Durin::EPropertyIdentityResult::Different
	);
	EXPECT_EQ(Diagnostic.LogicalKind, Durin::DurinCodeGen::EPropertyGenFlags::Float);
	EXPECT_EQ(Diagnostic.Reason, Durin::EPropertyIdentityReason::ValueMismatch);
}

TEST(FCoreDObjectReflectionTests, ByteBlobArchiveRoundTripsAndRejectsTruncationTransactionally)
{
	Durin::FByteBuffer Source{std::byte{0x10}, std::byte{0x20}, std::byte{0x30}};
	Durin::FByteBuffer Bytes;
	Durin::FObjectMemoryWriter Writer(Bytes, Durin::EArchivePurpose::PropertySnapshot);
	Writer.SerializeByteBlob(Source);
	ASSERT_FALSE(Writer.IsError());

	Durin::FByteBuffer Loaded;
	Durin::FObjectMemoryReader Reader(Bytes, Durin::EArchivePurpose::PropertySnapshot);
	Reader.SerializeByteBlob(Loaded);
	ASSERT_FALSE(Reader.IsError());
	EXPECT_EQ(Loaded, Source);

	Bytes.pop_back();
	Durin::FByteBuffer Preserved{std::byte{0x7f}};
	Durin::FObjectMemoryReader Truncated(Bytes, Durin::EArchivePurpose::PropertySnapshot);
	Truncated.SerializeByteBlob(Preserved);
	EXPECT_TRUE(Truncated.IsError());
	EXPECT_EQ(Preserved, (Durin::FByteBuffer{std::byte{0x7f}}));

	Durin::FByteBuffer Oversized(sizeof(uint64));
	const uint64 OversizedCount = 1024ull * 1024 * 1024 + 1;
	for (size_t Index = 0; Index < Oversized.size(); ++Index)
		Oversized[Index] = static_cast<std::byte>(OversizedCount >> (Index * 8));
	Durin::FObjectMemoryReader OversizedReader(
		Oversized, Durin::EArchivePurpose::PropertySnapshot);
	OversizedReader.SerializeByteBlob(Preserved);
	EXPECT_TRUE(OversizedReader.IsError());
	EXPECT_EQ(Preserved, (Durin::FByteBuffer{std::byte{0x7f}}));
}

	auto GetInvalidBuiltInLeafEnumForTest() -> Durin::DEnum*
	{
		static Durin::DEnum* Enum = new Durin::DEnum(
			Durin::EC_StaticConstructor,
			Durin::FName("InvalidBuiltInLeafEnum"),
			Durin::FName("InvalidBuiltInLeafEnum"),
			Durin::FName("InvalidBuiltInLeafEnum"),
			"",
			true,
			Durin::DurinCodeGen::EEnumUnderlyingType::UInt64,
			static_cast<uint16>(sizeof(uint8)),
			std::vector<Durin::FEnumValue>{},
			Durin::EObjectFlags::Transient
		);
		return Enum;
	}

	template<typename T>
	auto VectorPropertyNum(const void* Container) -> uint64
	{
		const auto* Value = static_cast<const std::vector<T>*>(Container);
		return static_cast<uint64>(Value->size());
	}

	template<typename T>
	auto VectorPropertyGetElement(const void* Container, uint64 Index) -> const void*
	{
		const auto* Value = static_cast<const std::vector<T>*>(Container);
		return &(*Value)[static_cast<size_t>(Index)];
	}

	template<typename T>
	auto VectorPropertyGetMutableElement(void* Container, uint64 Index) -> void*
	{
		auto* Value = static_cast<std::vector<T>*>(Container);
		return &(*Value)[static_cast<size_t>(Index)];
	}

	template<typename T>
	auto VectorPropertyResize(void* Container, uint64 Num) -> bool
	{
		auto* Value = static_cast<std::vector<T>*>(Container);
		Value->resize(static_cast<size_t>(Num));
		return true;
	}

	template<typename T>
	auto GVectorPropertyHelper() -> const Durin::FArrayOps*
	{
		return Durin::ResolveArrayOps<std::vector<T>>();
	}

	template<typename K, typename V>
	using TTestMap = std::unordered_map<K, V>;

	template<typename K, typename V>
	auto MapPropertyNum(const void* Container) -> uint64
	{
		return static_cast<uint64>(static_cast<const TTestMap<K, V>*>(Container)->size());
	}

	template<typename K, typename V>
	auto MapPropertyGetKey(const void* Container, uint64 Index) -> const void*
	{
		auto It = static_cast<const TTestMap<K, V>*>(Container)->begin();
		std::advance(It, static_cast<size_t>(Index));
		return &It->first;
	}

	template<typename K, typename V>
	auto MapPropertyGetValue(const void* Container, uint64 Index) -> const void*
	{
		auto It = static_cast<const TTestMap<K, V>*>(Container)->begin();
		std::advance(It, static_cast<size_t>(Index));
		return &It->second;
	}

	template<typename K, typename V>
	auto MapPropertyGetMutableValue(void* Container, uint64 Index) -> void*
	{
		auto It = static_cast<TTestMap<K, V>*>(Container)->begin();
		std::advance(It, static_cast<size_t>(Index));
		return &It->second;
	}

	template<typename K, typename V>
	auto MapPropertyClear(void* Container) -> void { static_cast<TTestMap<K, V>*>(Container)->clear(); }

	template<typename T>
	auto MapPropertyCreateValue() -> void* { return new T(); }

	template<typename T>
	auto MapPropertyCreateValueCopy(const void* Value) -> void* { return new T(*static_cast<const T*>(Value)); }

	template<typename T>
	auto MapPropertyDestroyValue(void* Value) -> void { delete static_cast<T*>(Value); }

	template<typename K, typename V>
	auto MapPropertyInsert(void* Container, const void* Key, const void* Value) -> bool
	{
		static_cast<TTestMap<K, V>*>(Container)->insert_or_assign(*static_cast<const K*>(Key), *static_cast<const V*>(Value));
		return true;
	}

	template<typename K, typename V>
	auto MapPropertyContains(const void* Container, const void* Key) -> bool
	{
		return static_cast<const TTestMap<K, V>*>(Container)->contains(*static_cast<const K*>(Key));
	}

	template<typename K, typename V>
	auto MapPropertyRenameKey(void* Container, const void* OldKey, const void* NewKey) -> bool
	{
		auto* Map = static_cast<TTestMap<K, V>*>(Container);
		const K OldKeyCopy = *static_cast<const K*>(OldKey);
		const K NewKeyCopy = *static_cast<const K*>(NewKey);
		if (OldKeyCopy == NewKeyCopy || Map->contains(NewKeyCopy)) return false;
		auto Node = Map->extract(OldKeyCopy);
		if (Node.empty()) return false;
		Node.key() = NewKeyCopy;
		Map->insert(std::move(Node));
		return true;
	}

	template<typename K, typename V>
	auto MapPropertyRemove(void* Container, const void* Key) -> bool
	{
		return static_cast<TTestMap<K, V>*>(Container)->erase(*static_cast<const K*>(Key)) != 0;
	}

	template<typename K, typename V>
	auto GMapPropertyHelper() -> const Durin::FMapOps*
	{
		return Durin::ResolveMapOps<TTestMap<K, V>>();
	}

	Durin::DEnum* Z_Construct_DEnum_EReflectedEnumForTest_NoRegister();

	struct FReflectedEnumPropertyOwnerForTest
	{
		EReflectedEnumForTest Mode = EReflectedEnumForTest::A;
	};

	struct FWideEnumPropertyOwnerForTest
	{
		ESignedEnumValueForTest Signed = ESignedEnumValueForTest::Negative;
		EUnsignedEnumValueForTest Unsigned = EUnsignedEnumValueForTest::High;
	};

	class DLifecycleTestObject : public Durin::DObject
	{
	public:
		inline static uint64 BeginDestroyCount = 0;
		inline static uint64 FinishDestroyCount = 0;
		inline static uint64 DestructorCount = 0;
		bool bReadyForFinishDestroy = true;
		uint32 ReadinessPollsRemaining = 0;
		bool bCollectGarbageInBeginDestroy = false;
		bool bRequestGarbageInBeginDestroy = false;
		bool bRequestGarbageInFinishDestroy = false;
		enum class EPhase { Begin, Finish, Destruct };
		std::function<void(EPhase)> OnPhase;

		explicit DLifecycleTestObject(const Durin::FObjectInitializer& ObjectInitializer = Durin::FObjectInitializer::Get())
			: DObject(ObjectInitializer)
		{
		}

		~DLifecycleTestObject() override
		{
			++DestructorCount;
			if (OnPhase) OnPhase(EPhase::Destruct);
		}

		auto BeginDestroy() -> void override
		{
			++BeginDestroyCount;
			if (bCollectGarbageInBeginDestroy) Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			if (bRequestGarbageInBeginDestroy)
			{
				Durin::RequestGarbageCollection();
				EXPECT_FALSE(Durin::TryCollectGarbage(Durin::EObjectFlags::Standalone));
			}
			if (OnPhase) OnPhase(EPhase::Begin);
		}

		auto IsReadyForFinishDestroy() -> bool override
		{
			EXPECT_FALSE(HasAnyInternalFlags(Durin::EObjectInternalFlags::FinishDestroyed));
			if (ReadinessPollsRemaining > 0) { --ReadinessPollsRemaining; return false; }
			return bReadyForFinishDestroy;
		}

		auto FinishDestroy() -> void override
		{
			EXPECT_TRUE(bReadyForFinishDestroy);
			EXPECT_EQ(ReadinessPollsRemaining, 0u);
			++FinishDestroyCount;
			if (bRequestGarbageInFinishDestroy) Durin::RequestGarbageCollection();
			if (OnPhase) OnPhase(EPhase::Finish);
		}

		static auto ResetLifecycleCounts() -> void
		{
			BeginDestroyCount = 0;
			FinishDestroyCount = 0;
			DestructorCount = 0;
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DLifecycleTestObject(X);
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor,
					Durin::FName("DLifecycleTestObject"),
					sizeof(DLifecycleTestObject),
					alignof(DLifecycleTestObject),
					Durin::EObjectFlags::NoFlags,
					Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DLifecycleTestObject>
				);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DLifecycleTestObject");
				Durin::DObjectForceRegistration(Class);
			}
			return Class;
		}
	};

	std::vector<std::string> GOrderedDefaultConstruction;

	void ConstructOrderedDefault(const Durin::FObjectInitializer& ObjectInitializer)
	{
		if (ObjectInitializer.Purpose == Durin::EObjectConstructionPurpose::ClassDefaultObject)
		{
			GOrderedDefaultConstruction.push_back(ObjectInitializer.Class->GetName());
		}
		new (ObjectInitializer.GetObj()) DLifecycleTestObject(ObjectInitializer);
	}

	class DRecursiveDefaultObjectForTest : public Durin::DObject
	{
	public:
		inline static uint64 DestructorCount = 0;

		explicit DRecursiveDefaultObjectForTest(
			const Durin::FObjectInitializer& ObjectInitializer = Durin::FObjectInitializer::Get())
			: DObject(ObjectInitializer)
		{
			if (IsClassDefaultObject())
			{
				(void)Durin::NewObject<DLifecycleTestObject>(
					this,
					Durin::FName("RecursiveDefaultInner"),
					Durin::EObjectFlags::NoFlags,
					Durin::EObjectConstructionPurpose::ClassDefaultSubobject);
				(void)StaticClass()->GetDefaultObject();
			}
		}

		~DRecursiveDefaultObjectForTest() override
		{
			++DestructorCount;
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DRecursiveDefaultObjectForTest(X);
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor,
					Durin::FName("DRecursiveDefaultObjectForTest"),
					sizeof(DRecursiveDefaultObjectForTest),
					alignof(DRecursiveDefaultObjectForTest),
					Durin::EObjectFlags::NoFlags,
					Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DRecursiveDefaultObjectForTest>
				);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DRecursiveDefaultObjectForTest");
				Durin::DObjectForceRegistration(Class);
			}
			return Class;
		}
	};

	class DDefaultGraphOwnerForTest : public Durin::DObject
	{
	public:
		explicit DDefaultGraphOwnerForTest(
			const Durin::FObjectInitializer& ObjectInitializer = Durin::FObjectInitializer::Get())
			: DObject(ObjectInitializer)
		{
			const Durin::EObjectConstructionPurpose ChildPurpose = IsClassDefaultObject()
				? Durin::EObjectConstructionPurpose::ClassDefaultSubobject
				: Durin::EObjectConstructionPurpose::RuntimeObject;
			Child = Durin::NewObject<DLifecycleTestObject>(this, Durin::FName("StableChild"), Durin::EObjectFlags::NoFlags, ChildPurpose);
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DDefaultGraphOwnerForTest(X);
		}

		auto Serialize(Durin::FArchive& Ar) -> void override
		{
			DObject::Serialize(Ar);
			const Durin::FName Owner("Tests::DDefaultGraphOwnerForTest");
			auto SerializeFirst = [&] {
				auto Field = Durin::EnterArchiveField(Ar, {Owner, Durin::FName("NativeFirst"),
					Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
				Ar << NativeFirst;
			};
			auto SerializeSecond = [&] {
				auto Field = Durin::EnterArchiveField(Ar, {Owner, Durin::FName("NativeSecond"),
					Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
				Ar << NativeSecond;
			};
			if (bReverseNativeOrder) { SerializeSecond(); SerializeFirst(); }
			else { SerializeFirst(); SerializeSecond(); }
			{
				auto Field = Durin::EnterArchiveField(Ar, {Owner, Durin::FName("NativeOnlyStruct"),
					Durin::FArchiveLogicalTypeDescriptor::Struct(
						Durin::FName("Tests::FNativeOnlyStruct"), 1)});
				auto ValueField = Durin::EnterArchiveField(Ar, {Durin::FName("Tests::FNativeOnlyStruct"),
					Durin::FName("Value"), Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
				Ar << NativeOnlyStructValue;
			}
			{
				auto Field = Durin::EnterArchiveField(Ar, {Owner, Durin::FName("NativeMap"),
					Durin::FArchiveLogicalTypeDescriptor::Map(
						Durin::FArchiveLogicalTypeDescriptor::String(),
						Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32))});
				uint64 Count = 1;
				Ar << Count;
				std::string Key = "Key";
				{
					auto KeyScope = Durin::EnterArchiveMapKey(Ar, 0);
					Ar << Key;
				}
				{
					auto ValueScope = Durin::EnterArchiveMapValue(Ar, 0);
					Ar << NativeMapValue;
				}
			}
			if (bEmitLateField && !Ar.IsDiscovering())
			{
				auto Field = Durin::EnterArchiveField(Ar, {Owner, Durin::FName("LateField"),
					Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
				Ar << NativeFirst;
			}
			if (bEmitOptionalField)
			{
				auto Field = Durin::EnterArchiveField(Ar, {Owner, Durin::FName("OptionalField"),
					Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
				Ar << NativeFirst;
			}
			if (bEmitDeepField)
			{
				std::vector<Durin::FArchiveFieldScope> Scopes;
				for (uint32 Depth = 0; Depth < Durin::DefaultDeltaMaxDepth + 2; ++Depth)
				{
					Scopes.push_back(Durin::EnterArchiveField(Ar, {Durin::FName("Tests::FDeepDelta"),
						Durin::FName(std::format("Depth{}", Depth)),
						Durin::FArchiveLogicalTypeDescriptor::Struct(Durin::FName("Tests::FDeepDelta"))}));
				}
				auto Leaf = Durin::EnterArchiveField(Ar, {Durin::FName("Tests::FDeepDelta"), Durin::FName("Leaf"),
					Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
				Ar << NativeFirst;
			}
			if (bEmitOversizedArray)
			{
				auto Field = Durin::EnterArchiveField(Ar, {Owner, Durin::FName("OversizedArray"),
					Durin::FArchiveLogicalTypeDescriptor::Array(
						Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32))});
				uint64 Count = Durin::DefaultDeltaMaxFields + 1;
				Ar << Count;
			}
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor,
					Durin::FName("Tests::DDefaultGraphOwnerForTest"),
					sizeof(DDefaultGraphOwnerForTest),
					alignof(DDefaultGraphOwnerForTest),
					Durin::EObjectFlags::NoFlags,
					Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DDefaultGraphOwnerForTest>
				);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->SetTypeNames("DDefaultGraphOwnerForTest", "", "");
				Class->Register(Durin::DClass::StaticClass, "", "DDefaultGraphOwnerForTest");
				Durin::DObjectForceRegistration(Class);
				const auto Params = Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
					"Child", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DDefaultGraphOwnerForTest, Child),
					&Durin::DObject::StaticClass
				);
				auto* ChildProperty = new Durin::FObjectProperty(
					Durin::FFieldVariant(Class), Durin::FName("Child"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DDefaultGraphOwnerForTest, Child),
					static_cast<uint16>(sizeof(Durin::DObject*)),
					Durin::DurinCodeGen::EPropertyGenFlags::Object, Durin::DObject::StaticClass(),
					true, Params.ReadObjectValue, Params.WriteObjectValue
				);
				auto* ClassSpecificProperty = new Durin::FStructProperty(
					Durin::FFieldVariant(Class), Durin::FName("ClassSpecific"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DDefaultGraphOwnerForTest, ClassSpecific),
					Durin::Z_Construct_DStruct_FVector3()
				);
				auto* FixedProperty = new Durin::FNumericProperty(
					Durin::FFieldVariant(Class), Durin::FName("Fixed"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::None, 2,
					STRUCT_OFFSET_UINT16(DDefaultGraphOwnerForTest, Fixed),
					sizeof(int32), Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
				auto* ExactFloatProperty = new Durin::FNumericProperty(
					Durin::FFieldVariant(Class), Durin::FName("ExactFloat"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DDefaultGraphOwnerForTest, ExactFloat),
					sizeof(double), Durin::DurinCodeGen::EPropertyGenFlags::Double, nullptr);
				auto* BlobProperty = new Durin::FProperty(
					Durin::FFieldVariant(Class), Durin::FName("Blob"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DDefaultGraphOwnerForTest, Blob),
					static_cast<uint16>(sizeof(Durin::FByteBuffer)),
					Durin::DurinCodeGen::EPropertyGenFlags::Blob, nullptr);
				const auto BlobOps = Durin::DurinCodeGen::MakePropertyValueOps<Durin::FByteBuffer>();
				BlobProperty->SetValueLifecycle(BlobOps.ValueSize, BlobOps.ValueAlignment,
					BlobOps.InitializeValue, BlobOps.DestroyValue,
					BlobOps.CopyConstructValue, BlobOps.CopyAssignValue);
				auto* SignedEnumProperty = new Durin::FEnumProperty(
					Durin::FFieldVariant(Class), "SignedEnum", Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DDefaultGraphOwnerForTest, SignedEnum),
					sizeof(int8), Durin::DurinCodeGen::EPropertyGenFlags::Enum, nullptr,
					GetBuiltInLeafEnumForTest<Durin::DurinCodeGen::EEnumUnderlyingType::Int8, int8>());
				BlobProperty->SetNext(SignedEnumProperty);
				ChildProperty->SetNext(ClassSpecificProperty);
				ClassSpecificProperty->SetNext(FixedProperty);
				FixedProperty->SetNext(ExactFloatProperty);
				ExactFloatProperty->SetNext(BlobProperty);
				Class->SetChildProperties(ChildProperty);
				require(Class->Link());
			}
			return Class;
		}

		Durin::TObjectPtr<Durin::DObject> Child;
		Durin::FVector3 ClassSpecific{1.0, 2.0, 3.0};
		int8 SignedEnum = 0;
		int32 Fixed[2]{4, 5};
		double ExactFloat = std::bit_cast<double>(uint64{0x7FF8000000000042ull});
		Durin::FByteBuffer Blob;
		int32 NativeFirst = 7;
		int32 NativeSecond = 9;
		int32 NativeOnlyStructValue = 3;
		int32 NativeMapValue = 11;
		bool bReverseNativeOrder = false;
		bool bEmitLateField = false;
		bool bEmitOptionalField = false;
		bool bEmitDeepField = false;
		bool bEmitOversizedArray = false;
	};

	class DTypeDefaultOwnerForTest : public Durin::DObject
	{
	public:
		explicit DTypeDefaultOwnerForTest(const Durin::FObjectInitializer& X = Durin::FObjectInitializer::Get()) : DObject(X) {}
		static void __DefaultConstructor(const Durin::FObjectInitializer& X) { new (X.GetObj()) DTypeDefaultOwnerForTest(X); }
		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			static DClass* Class = nullptr;
			if (!Class)
			{
				Class = new DClass(EC_StaticConstructor, "Tests::DTypeDefaultOwnerForTest",
					sizeof(DTypeDefaultOwnerForTest), alignof(DTypeDefaultOwnerForTest), EObjectFlags::NoFlags,
					EClassFlags::None, EClassCastFlags::DClass,
					(DClass::ClassConstructorType)InternalConstructor<DTypeDefaultOwnerForTest>);
				Class->SetSuperStructBase(DObject::StaticClass());
				Class->Register(DClass::StaticClass, "", "DTypeDefaultOwnerForTest");
				DObjectForceRegistration(Class);
				auto* ValuesProperty = new FStructProperty(FFieldVariant(Class), "Values", EObjectFlags::NoFlags,
					EPropertyFlags::None, 2, STRUCT_OFFSET_UINT16(DTypeDefaultOwnerForTest, Values), Z_Construct_DStruct_FTransform());
				auto* RequiredProperty = new FStructProperty(FFieldVariant(Class), "Required", EObjectFlags::NoFlags,
					EPropertyFlags::AlwaysSerialize, 2, STRUCT_OFFSET_UINT16(DTypeDefaultOwnerForTest, Required), Z_Construct_DStruct_FTransform());
				ValuesProperty->SetNext(RequiredProperty);
				Class->SetChildProperties(ValuesProperty);
				require(Class->Link());
			}
			return Class;
		}
		Durin::FTransform Values[2];
		Durin::FTransform Required[2];
	};

	class DAuthoritativeDeltaOwnerForTest : public Durin::DObject
	{
	public:
		explicit DAuthoritativeDeltaOwnerForTest(
			const Durin::FObjectInitializer& ObjectInitializer = Durin::FObjectInitializer::Get())
			: DObject(ObjectInitializer)
		{
			Value.Value = "Default";
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DAuthoritativeDeltaOwnerForTest(X);
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static Durin::DStruct* TextStruct = nullptr;
			if (!TextStruct)
			{
				static Durin::FDStructOps Ops;
				Ops.Flags = Durin::EDStructOpsFlags::DefaultConstruct
					| Durin::EDStructOpsFlags::Destroy
					| Durin::EDStructOpsFlags::Identical
					| Durin::EDStructOpsFlags::AuthoredFieldsComplete;
				Ops.DefaultConstruct = &StructOpsTest::ConstructAuthoritativeText;
				Ops.Destroy = &StructOpsTest::DestroyAuthoritativeText;
				Ops.Identical = &StructOpsTest::IdenticalAuthoritativeText;
				static const Durin::DurinCodeGen::FStringPropertyParams TextProperty = {
					"Value", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(StructOpsTest::FAuthoritativeText, Value)};
				static const Durin::DurinCodeGen::FPropertyParamsBase* const Properties[] = {
					&TextProperty};
				auto NoRegister = []() -> Durin::DStruct* {
					if (!TextStruct)
					{
						TextStruct = new Durin::DStruct(
							Durin::EC_StaticConstructor, Durin::FName("Tests::FAuthoritativeText"),
							Durin::FName("FAuthoritativeText"), sizeof(StructOpsTest::FAuthoritativeText),
							alignof(StructOpsTest::FAuthoritativeText), Durin::EObjectFlags::NoFlags);
						TextStruct->Register(
							Durin::DStruct::StaticClass, "/Cpp/CoreDObjectTests", "Tests::FAuthoritativeText");
					}
					return TextStruct;
				};
				const Durin::DurinCodeGen::FStructParams Params = {
					NoRegister, "Tests::FAuthoritativeText", "FAuthoritativeText",
					sizeof(StructOpsTest::FAuthoritativeText), alignof(StructOpsTest::FAuthoritativeText),
					Properties, std::size(Properties), &Ops};
				TextStruct = Durin::DurinCodeGen::ConstructDStruct(Params);
			}

			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, Durin::FName("Tests::DAuthoritativeDeltaOwnerForTest"),
					sizeof(DAuthoritativeDeltaOwnerForTest), alignof(DAuthoritativeDeltaOwnerForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DAuthoritativeDeltaOwnerForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DAuthoritativeDeltaOwnerForTest");
				Durin::DObjectForceRegistration(Class);
				Class->SetChildProperties(new Durin::FStructProperty(
					Durin::FFieldVariant(Class), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
					Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DAuthoritativeDeltaOwnerForTest, Value), TextStruct));
				require(Class->Link());
			}
			return Class;
		}

		StructOpsTest::FAuthoritativeText Value;
	};

	class DOverrideContainerOwnerForTest : public Durin::DObject
	{
	public:
		explicit DOverrideContainerOwnerForTest(
			const Durin::FObjectInitializer& ObjectInitializer = Durin::FObjectInitializer::Get())
			: DObject(ObjectInitializer)
		{
			Values.push_back(0);
			Lookup.emplace("Stable", 0);
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DOverrideContainerOwnerForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, Durin::FName("DOverrideContainerOwnerForTest"),
					sizeof(DOverrideContainerOwnerForTest), alignof(DOverrideContainerOwnerForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DOverrideContainerOwnerForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DOverrideContainerOwnerForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static Durin::DClass* Class = [] {
				static const Durin::DurinCodeGen::FInt32PropertyParams ValuesInner = {
					"Values_Inner", Durin::EPropertyFlags::None, 1, 0};
				static const char* const ValuesLegacyNames[] = {"LegacyValues", "OlderValues"};
				static const Durin::DurinCodeGen::FArrayPropertyParams ValuesProperty =
					Durin::DurinCodeGen::WithLegacyNames(
						Durin::DurinCodeGen::FArrayPropertyParams{
							"Values", Durin::EPropertyFlags::None, 1,
							STRUCT_OFFSET_UINT16(DOverrideContainerOwnerForTest, Values),
							&ValuesInner, &GVectorPropertyHelper<int32>},
						ValuesLegacyNames, std::size(ValuesLegacyNames));
				static const Durin::DurinCodeGen::FStringPropertyParams LookupKey = {
					"Lookup_Key", Durin::EPropertyFlags::None, 1, 0};
				static const Durin::DurinCodeGen::FInt32PropertyParams LookupValue = {
					"Lookup_Value", Durin::EPropertyFlags::None, 1, 0};
				static const Durin::DurinCodeGen::FMapPropertyParams LookupProperty = {
					"Lookup", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DOverrideContainerOwnerForTest, Lookup),
					&LookupKey, &LookupValue,
					&GMapPropertyHelper<std::string, int32>};
				static const Durin::DurinCodeGen::FPropertyParamsBase* const Properties[] = {
					&ValuesProperty, &LookupProperty};
				static const Durin::DurinCodeGen::FClassParams Params = {
					&DOverrideContainerOwnerForTest::StaticClassNoRegister,
					"DOverrideContainerOwnerForTest", "DOverrideContainerOwnerForTest",
					Properties, std::size(Properties)};
				return Durin::DurinCodeGen::ConstructDClass(Params);
			}();
			return Class;
		}

		std::vector<int32> Values;
		TTestMap<std::string, int32> Lookup;
	};

	class DLifecycleReferenceOwnerForTest : public Durin::DObject
	{
	public:
		struct FWeakNested
		{
			Durin::TWeakObjectPtr<Durin::DObject> Reference;
		};

		struct FNativeStruct
		{
			int32 Value = 0;
			Durin::FName Label;
		};

		inline static int ConstructionCount = 0;
		bool bOmitNativeReference = false;

		explicit DLifecycleReferenceOwnerForTest(const Durin::FObjectInitializer& ObjectInitializer = Durin::FObjectInitializer::Get())
			: DObject(ObjectInitializer)
		{
			++ConstructionCount;
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DLifecycleReferenceOwnerForTest(X);
		}

		static auto WeakNestedStructNoRegister() -> Durin::DStruct*
		{
			static Durin::DStruct* Struct = nullptr;
			if (!Struct)
			{
				Struct = new Durin::DStruct(Durin::EC_StaticConstructor,
					Durin::FName("FWeakNested"), Durin::FName("FWeakNested"),
					sizeof(FWeakNested), alignof(FWeakNested), Durin::EObjectFlags::Transient);
				Struct->Register(Durin::DStruct::StaticClass, "", "FWeakNested");
			}
			return Struct;
		}

		static auto WeakNestedStruct() -> Durin::DStruct*
		{
			static const auto Reference = Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<
				Durin::TWeakObjectPtr<Durin::DObject>>(
				"Reference", Durin::EPropertyFlags::Transient, 1,
				STRUCT_OFFSET_UINT16(FWeakNested, Reference), &Durin::DObject::StaticClass);
			static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {&Reference};
			static const Durin::DurinCodeGen::FStructParams Params = {
				&WeakNestedStructNoRegister, "Tests::FWeakNested", "FWeakNested",
				sizeof(FWeakNested), alignof(FWeakNested), Properties, std::size(Properties),
				&Durin::GetDStructOps<FWeakNested>()};
			return Durin::DurinCodeGen::ConstructDStruct(Params);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor,
					Durin::FName("DLifecycleReferenceOwnerForTest"),
					sizeof(DLifecycleReferenceOwnerForTest),
					alignof(DLifecycleReferenceOwnerForTest),
					Durin::EObjectFlags::NoFlags,
					Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DLifecycleReferenceOwnerForTest>
				);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DLifecycleReferenceOwnerForTest");
				Durin::DObjectForceRegistration(Class);
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			Durin::DClass* Class = StaticClassNoRegister();

			static bool bPropertiesConstructed = false;
			if (!bPropertiesConstructed)
			{
				static const Durin::DurinCodeGen::FInt32PropertyParams ValuePropertyParams = {
					"Value",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, Value)
				};
				static const Durin::DurinCodeGen::FBoolPropertyParams BoolPropertyParams = {
					"bEnabled",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, bEnabled)
				};
				static const Durin::DurinCodeGen::FStringPropertyParams NamePropertyParams = {
					"Label",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, Label)
				};
				static const Durin::DurinCodeGen::FObjectPropertyParams ReferencePropertyParams =
					Durin::DurinCodeGen::FObjectPropertyParams::Raw<Durin::DObject>(
						"Reference",
						Durin::EPropertyFlags::None,
						1,
						STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, Reference),
						&Durin::DObject::StaticClass
					);
				static const Durin::DurinCodeGen::FObjectPropertyParams ObjectPtrReferencePropertyParams =
					Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
						"ObjectPtrReference",
						Durin::EPropertyFlags::None,
						1,
						STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, ObjectPtrReference),
						&Durin::DObject::StaticClass
					);
				static const Durin::DurinCodeGen::FObjectPropertyParams RawReferencesInnerPropertyParams =
					Durin::DurinCodeGen::FObjectPropertyParams::Raw<Durin::DObject>(
						"RawReferences_Inner",
						Durin::EPropertyFlags::None,
						1,
						0,
						&Durin::DObject::StaticClass
					);
				static const Durin::DurinCodeGen::FArrayPropertyParams RawReferencesPropertyParams = {
					"RawReferences",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, RawReferences),
					&RawReferencesInnerPropertyParams,
					&GVectorPropertyHelper<Durin::DObject*>
				};
				static const Durin::DurinCodeGen::FObjectPropertyParams ObjectPtrReferencesInnerPropertyParams =
					Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
						"ObjectPtrReferences_Inner",
						Durin::EPropertyFlags::None,
						1,
						0,
						&Durin::DObject::StaticClass
					);
				static const Durin::DurinCodeGen::FArrayPropertyParams ObjectPtrReferencesPropertyParams = {
					"ObjectPtrReferences",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, ObjectPtrReferences),
					&ObjectPtrReferencesInnerPropertyParams,
					&GVectorPropertyHelper<Durin::TObjectPtr<Durin::DObject>>
				};
				static const Durin::DurinCodeGen::FInt32PropertyParams ScoresInnerPropertyParams = {
					"Scores_Inner",
					Durin::EPropertyFlags::None,
					1,
					0
				};
				static const Durin::DurinCodeGen::FArrayPropertyParams ScoresPropertyParams = {
					"Scores",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, Scores),
					&ScoresInnerPropertyParams,
					&GVectorPropertyHelper<int32>
				};
				static const Durin::DurinCodeGen::FStringPropertyParams TagsInnerPropertyParams = {
					"Tags_Inner",
					Durin::EPropertyFlags::None,
					1,
					0
				};
				static const Durin::DurinCodeGen::FArrayPropertyParams TagsPropertyParams = {
					"Tags",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, Tags),
					&TagsInnerPropertyParams,
					&GVectorPropertyHelper<std::string>
				};
				static const Durin::DurinCodeGen::FEnumPropertyParams ModesInnerPropertyParams = {
					"Modes_Inner",
					Durin::EPropertyFlags::None,
					1,
					0,
					&Z_Construct_DEnum_EReflectedEnumForTest_NoRegister
				};
				static const Durin::DurinCodeGen::FArrayPropertyParams ModesPropertyParams = {
					"Modes",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, Modes),
					&ModesInnerPropertyParams,
					&GVectorPropertyHelper<EReflectedEnumForTest>
				};
				static const Durin::DurinCodeGen::FInt32PropertyParams ScoreGroupsInnerInnerPropertyParams = {
					"ScoreGroups_Inner_Inner",
					Durin::EPropertyFlags::None,
					1,
					0
				};
				static const Durin::DurinCodeGen::FArrayPropertyParams ScoreGroupsInnerPropertyParams = {
					"ScoreGroups_Inner",
					Durin::EPropertyFlags::None,
					1,
					0,
					&ScoreGroupsInnerInnerPropertyParams,
					&GVectorPropertyHelper<int32>
				};
				static const Durin::DurinCodeGen::FArrayPropertyParams ScoreGroupsPropertyParams = {
					"ScoreGroups",
					Durin::EPropertyFlags::None,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, ScoreGroups),
					&ScoreGroupsInnerPropertyParams,
					&GVectorPropertyHelper<std::vector<int32>>
				};
				static const Durin::DurinCodeGen::FInt32PropertyParams TransientPropertyParams = {
					"TransientValue",
					Durin::EPropertyFlags::Transient,
					1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, TransientValue)
				};
				static const auto WeakReferencePropertyParams =
					Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<Durin::TWeakObjectPtr<Durin::DObject>>(
						"WeakReference", Durin::EPropertyFlags::Transient, 1,
						STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, WeakReference),
						&Durin::DObject::StaticClass);
				static const auto WeakExternalPropertyParams =
					Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<Durin::TWeakObjectPtr<Durin::DObject>>(
						"WeakExternal", Durin::EPropertyFlags::Transient, 1,
						STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, WeakExternal),
						&Durin::DObject::StaticClass);
				static const auto WeakReferencesInnerPropertyParams =
					Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<Durin::TWeakObjectPtr<Durin::DObject>>(
						"WeakReferences_Inner", Durin::EPropertyFlags::None, 1, 0, &Durin::DObject::StaticClass);
				static const Durin::DurinCodeGen::FArrayPropertyParams WeakReferencesPropertyParams = {
					"WeakReferences", Durin::EPropertyFlags::Transient, 1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, WeakReferences),
					&WeakReferencesInnerPropertyParams,
					&GVectorPropertyHelper<Durin::TWeakObjectPtr<Durin::DObject>>};
				static const Durin::DurinCodeGen::FStringPropertyParams WeakMapKeyPropertyParams = {
					"WeakMap_Key", Durin::EPropertyFlags::None, 1, 0};
				static const auto WeakMapValuePropertyParams =
					Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<Durin::TWeakObjectPtr<Durin::DObject>>(
						"WeakMap_Value", Durin::EPropertyFlags::None, 1, 0, &Durin::DObject::StaticClass);
				static const Durin::DurinCodeGen::FMapPropertyParams WeakMapPropertyParams = {
					"WeakMap", Durin::EPropertyFlags::Transient, 1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, WeakMap),
					&WeakMapKeyPropertyParams, &WeakMapValuePropertyParams,
					&GMapPropertyHelper<std::string, Durin::TWeakObjectPtr<Durin::DObject>>};
				static const Durin::DurinCodeGen::FStructPropertyParams WeakNestedPropertyParams = {
					"WeakNested", Durin::EPropertyFlags::Transient, 1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, WeakNested),
					&WeakNestedStruct};
				static const Durin::DurinCodeGen::FStructPropertyParams WeakNestedArrayInnerPropertyParams = {
					"WeakNestedArray_Inner", Durin::EPropertyFlags::None, 1, 0, &WeakNestedStruct};
				static const Durin::DurinCodeGen::FArrayPropertyParams WeakNestedArrayPropertyParams = {
					"WeakNestedArray", Durin::EPropertyFlags::Transient, 1,
					STRUCT_OFFSET_UINT16(DLifecycleReferenceOwnerForTest, WeakNestedArray),
					&WeakNestedArrayInnerPropertyParams, &GVectorPropertyHelper<FWeakNested>};
				static const Durin::DurinCodeGen::FPropertyParamsBase* const PropertyParams[] = {
					&ValuePropertyParams,
					&BoolPropertyParams,
					&NamePropertyParams,
					&ReferencePropertyParams,
					&ObjectPtrReferencePropertyParams,
					&RawReferencesPropertyParams,
					&ObjectPtrReferencesPropertyParams,
					&ScoresPropertyParams,
					&TagsPropertyParams,
					&ModesPropertyParams,
					&ScoreGroupsPropertyParams,
					&TransientPropertyParams,
					&WeakReferencePropertyParams,
					&WeakExternalPropertyParams,
					&WeakReferencesPropertyParams,
					&WeakMapPropertyParams,
					&WeakNestedPropertyParams,
					&WeakNestedArrayPropertyParams
				};
				static const Durin::DurinCodeGen::FClassParams ClassParams = {
					&DLifecycleReferenceOwnerForTest::StaticClassNoRegister,
					"DLifecycleReferenceOwnerForTest",
					"DLifecycleReferenceOwnerForTest",
					PropertyParams,
					18
				};
				Durin::DurinCodeGen::ConstructDClass(ClassParams);
				bPropertiesConstructed = true;
			}
			return Class;
		}

		auto AddReferencedObjects(Durin::FReferenceCollector& Collector) -> void override
		{
			if (bCollectMembers) DObject::AddReferencedObjects(Collector);
			if (bRescanNative) Collector.RequestFinalReferenceScan();
			Collector.AddReferencedObject(NativeReference);
			if (PinDuringTrace) PinDuringTrace();
		}

		auto Serialize(Durin::FArchive& Ar) -> void override
		{
			SerializePurposes.push_back(Ar.GetPurpose());
			LastDuplicateMode = Ar.GetDuplicateMode();
			DObject::Serialize(Ar);
			if (Ar.IsError()) return;

			const Durin::FName DeclaringType("Tests::DLifecycleReferenceOwnerForTest");
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType, Durin::FName("NativeSoftReference"),
					Durin::FArchiveLogicalTypeDescriptor::SoftObject()});
				Durin::SerializeArchiveSoftObjectValue(Ar, NativeSoftReference);
			}
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType, Durin::FName("NativeScalar"),
					Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
				Ar << NativeScalar;
			}
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType, Durin::FName("NativeStruct"),
					Durin::FArchiveLogicalTypeDescriptor::Struct(
						Durin::FName("Tests::DLifecycleReferenceOwnerForTest::FNativeStruct"), 1)});
				{
					auto ValueField = Durin::EnterArchiveField(Ar, {
						Durin::FName("Tests::DLifecycleReferenceOwnerForTest::FNativeStruct"),
						Durin::FName("Value"), Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
					Ar << NativeStruct.Value;
				}
				{
					auto LabelField = Durin::EnterArchiveField(Ar, {
						Durin::FName("Tests::DLifecycleReferenceOwnerForTest::FNativeStruct"),
						Durin::FName("Label"), Durin::FArchiveLogicalTypeDescriptor::Name()});
					Ar << NativeStruct.Label;
				}
			}
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType, Durin::FName("NativeValues"),
					Durin::FArchiveLogicalTypeDescriptor::Array(
						Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32))});
				uint64 Count = static_cast<uint64>(NativeValues.size());
				Ar << Count;
				if (Ar.IsLoading() && !Ar.IsError())
				{
					if (Count > 1024)
					{
						Ar.Fail(Durin::EArchiveFailureCode::InvalidData,
							"NativeValues exceeds its test serializer bound.");
					}
					else
					{
						std::vector<int32> Loaded(static_cast<size_t>(Count));
						for (int32& Value : Loaded) Ar << Value;
						if (!Ar.IsError()) NativeValues = std::move(Loaded);
					}
				}
				else
				{
					for (int32& Value : NativeValues) Ar << Value;
				}
			}
			if (!bOmitNativeReference)
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType, Durin::FName("SerializedNativeReference"),
					Durin::FArchiveLogicalTypeDescriptor::Object(Durin::DObject::StaticClass()->GetQualifiedName())});
				Durin::DObject* ReferenceValue = Ar.IsSaving()
					? SerializedNativeReference : nullptr;
				Durin::SerializeArchiveObjectReference(Ar, ReferenceValue);
				if (Ar.IsLoading() && !Ar.IsError()) SerializedNativeReference = ReferenceValue;
			}
		}

		auto PostLoad() -> void override
		{
			++PostLoadCallCount;
			PostLoadOrder = ++NextPostLoadOrder;
		}

		int32 Value = 0;
		bool bEnabled = false;
		std::string Label;
		Durin::DObject* Reference = nullptr;
		Durin::TObjectPtr<Durin::DObject> ObjectPtrReference;
		std::vector<Durin::DObject*> RawReferences;
		std::vector<Durin::TObjectPtr<Durin::DObject>> ObjectPtrReferences;
		std::vector<int32> Scores;
		std::vector<std::string> Tags;
		std::vector<EReflectedEnumForTest> Modes;
		std::vector<std::vector<int32>> ScoreGroups;
		int32 TransientValue = 0;
		Durin::TWeakObjectPtr<Durin::DObject> WeakReference;
		Durin::TWeakObjectPtr<Durin::DObject> WeakExternal;
		std::vector<Durin::TWeakObjectPtr<Durin::DObject>> WeakReferences;
		std::unordered_map<std::string, Durin::TWeakObjectPtr<Durin::DObject>> WeakMap;
		FWeakNested WeakNested;
		std::vector<FWeakNested> WeakNestedArray;
		bool bCollectMembers = true;
		bool bRescanNative = false;
		std::function<void()> PinDuringTrace;
		Durin::DObject* NativeReference = nullptr;
		Durin::FSoftObjectPath NativeSoftReference;
		int32 NativeScalar = 0;
		FNativeStruct NativeStruct;
		std::vector<int32> NativeValues;
		Durin::DObject* SerializedNativeReference = nullptr;
		std::vector<Durin::EArchivePurpose> SerializePurposes;
		Durin::EDuplicateMode LastDuplicateMode = Durin::EDuplicateMode::Normal;
		inline static uint64 NextPostLoadOrder = 0;
		uint64 PostLoadOrder = 0;
		int32 PostLoadCallCount = 0;
	};

	struct FGCReferenceLeafForTest
	{
		Durin::TObjectPtr<Durin::DObject> Reference;
		Durin::TObjectPtr<Durin::DObject> StaticReferences[2];
		int32 NonReferenceValue = 0;

		bool operator==(const FGCReferenceLeafForTest& Other) const { return Reference.Get() == Other.Reference.Get(); }
	};
}

template<> struct std::hash<FGCReferenceLeafForTest>
{
	auto operator()(const FGCReferenceLeafForTest& Key) const noexcept -> size_t
	{
		return std::hash<Durin::DObject*>{}(Key.Reference.Get());
	}
};

namespace
{
	struct FGCReferenceNestedForTest
	{
		FGCReferenceLeafForTest Leaf;
	};

	auto GetGCReferenceLeafStructForTest() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = [] {
			static const Durin::DurinCodeGen::FObjectPropertyParams Reference =
				Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
					"Reference", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(FGCReferenceLeafForTest, Reference),
					&Durin::DObject::StaticClass
				);
			static const Durin::DurinCodeGen::FObjectPropertyParams StaticReferences =
				Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
					"StaticReferences", Durin::EPropertyFlags::None, 2,
					STRUCT_OFFSET_UINT16(FGCReferenceLeafForTest, StaticReferences),
					&Durin::DObject::StaticClass
				);
			static const Durin::DurinCodeGen::FInt32PropertyParams NonReferenceValue = {
				"NonReferenceValue", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(FGCReferenceLeafForTest, NonReferenceValue)
			};
			static const Durin::DurinCodeGen::FPropertyParamsBase* const Properties[] = {
				&Reference, &StaticReferences, &NonReferenceValue
			};
			static Durin::DStruct* RawStruct = nullptr;
			auto NoRegister = []() -> Durin::DStruct* {
				if (!RawStruct)
				{
					RawStruct = new Durin::DStruct(
						Durin::EC_StaticConstructor,
						Durin::FName("FGCReferenceLeafForTest"),
						Durin::FName("FGCReferenceLeafForTest"),
						sizeof(FGCReferenceLeafForTest), alignof(FGCReferenceLeafForTest), Durin::EObjectFlags::NoFlags
					);
					RawStruct->Register(Durin::DStruct::StaticClass, "", "FGCReferenceLeafForTest");
				}
				return RawStruct;
			};
			static const Durin::DurinCodeGen::FStructParams Params = {
				NoRegister, "FGCReferenceLeafForTest", "FGCReferenceLeafForTest",
				sizeof(FGCReferenceLeafForTest), alignof(FGCReferenceLeafForTest), Properties, std::size(Properties),
				&Durin::GetDStructOps<FGCReferenceLeafForTest>()
			};
			return Durin::DurinCodeGen::ConstructDStruct(Params);
		}();
		return Struct;
	}

	auto GetNestedStructIdentity() -> Durin::DStruct*
	{
		static Durin::DStruct* RawStruct = nullptr;
		if (!RawStruct)
		{
			RawStruct = new Durin::DStruct(
				Durin::EC_StaticConstructor,
				Durin::FName("FGCReferenceNestedForTest"),
				Durin::FName("FGCReferenceNestedForTest"),
				sizeof(FGCReferenceNestedForTest), alignof(FGCReferenceNestedForTest), Durin::EObjectFlags::NoFlags
			);
			RawStruct->Register(Durin::DStruct::StaticClass, "", "FGCReferenceNestedForTest");
		}
		return RawStruct;
	}

	auto GetGCReferenceNestedStructForTest() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = [] {
			static const Durin::DurinCodeGen::FStructPropertyParams Leaf = {
				"Leaf", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(FGCReferenceNestedForTest, Leaf),
				&GetGCReferenceLeafStructForTest
			};
			static const Durin::DurinCodeGen::FPropertyParamsBase* const Properties[] = {&Leaf};
			static const Durin::DurinCodeGen::FStructParams Params = {
				&GetNestedStructIdentity, "FGCReferenceNestedForTest", "FGCReferenceNestedForTest",
				sizeof(FGCReferenceNestedForTest), alignof(FGCReferenceNestedForTest), Properties, std::size(Properties)
			};
			return Durin::DurinCodeGen::ConstructDStruct(Params);
		}();
		return Struct;
	}

	struct FEditorOnlyNestedForTest
	{
		int32 RuntimeValue = 0;
		int32 EditorValue = 0;
	};

	auto GetEditorOnlyNestedStructForTest() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = [] {
			static Durin::FDStructOps Ops;
			Ops.Flags = Durin::EDStructOpsFlags::AuthoredFieldsComplete;
			static const Durin::DurinCodeGen::FInt32PropertyParams RuntimeValue = {
				"RuntimeValue", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(FEditorOnlyNestedForTest, RuntimeValue)};
			static const Durin::DurinCodeGen::FInt32PropertyParams EditorValue = {
				"EditorValue", Durin::EPropertyFlags::EditorOnly, 1,
				STRUCT_OFFSET_UINT16(FEditorOnlyNestedForTest, EditorValue)};
			static const Durin::DurinCodeGen::FPropertyParamsBase* const Properties[] = {
				&RuntimeValue, &EditorValue};
			static Durin::DStruct* RawStruct = nullptr;
			auto NoRegister = []() -> Durin::DStruct* {
				if (!RawStruct)
				{
					RawStruct = new Durin::DStruct(
						Durin::EC_StaticConstructor, "FEditorOnlyNestedForTest",
						"FEditorOnlyNestedForTest", sizeof(FEditorOnlyNestedForTest),
						alignof(FEditorOnlyNestedForTest), Durin::EObjectFlags::NoFlags);
					RawStruct->Register(
						Durin::DStruct::StaticClass, "", "FEditorOnlyNestedForTest");
				}
				return RawStruct;
			};
			static const Durin::DurinCodeGen::FStructParams Params = {
				NoRegister, "FEditorOnlyNestedForTest", "FEditorOnlyNestedForTest",
				sizeof(FEditorOnlyNestedForTest), alignof(FEditorOnlyNestedForTest),
				Properties, std::size(Properties), &Ops};
			return Durin::DurinCodeGen::ConstructDStruct(Params);
		}();
		return Struct;
	}

	class DEditorOnlyArchiveOwnerForTest : public Durin::DObject
	{
	public:
		explicit DEditorOnlyArchiveOwnerForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
		}
		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DEditorOnlyArchiveOwnerForTest(X);
		}
		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DEditorOnlyArchiveOwnerForTest",
					sizeof(DEditorOnlyArchiveOwnerForTest),
					alignof(DEditorOnlyArchiveOwnerForTest), Durin::EObjectFlags::NoFlags,
					Durin::EClassFlags::None, Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DEditorOnlyArchiveOwnerForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(
					Durin::DClass::StaticClass, "", "DEditorOnlyArchiveOwnerForTest");
			}
			return Class;
		}
		static auto StaticClass() -> Durin::DClass*
		{
			static Durin::DClass* Class = [] {
				static const Durin::DurinCodeGen::FInt32PropertyParams RuntimeTop = {
					"RuntimeTop", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DEditorOnlyArchiveOwnerForTest, RuntimeTop)};
				static const Durin::DurinCodeGen::FInt32PropertyParams EditorTop = {
					"EditorTop", Durin::EPropertyFlags::EditorOnly, 1,
					STRUCT_OFFSET_UINT16(DEditorOnlyArchiveOwnerForTest, EditorTop)};
				static const Durin::DurinCodeGen::FStructPropertyParams Nested = {
					"Nested", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DEditorOnlyArchiveOwnerForTest, Nested),
					&GetEditorOnlyNestedStructForTest};
				static const Durin::DurinCodeGen::FStructPropertyParams Fixed = {
					"Fixed", Durin::EPropertyFlags::None, 2,
					STRUCT_OFFSET_UINT16(DEditorOnlyArchiveOwnerForTest, Fixed),
					&GetEditorOnlyNestedStructForTest};
				static const Durin::DurinCodeGen::FStructPropertyParams ArrayInner = {
					"Array_Inner", Durin::EPropertyFlags::None, 1, 0,
					&GetEditorOnlyNestedStructForTest};
				static const Durin::DurinCodeGen::FArrayPropertyParams Array = {
					"Array", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DEditorOnlyArchiveOwnerForTest, Array),
					&ArrayInner, &GVectorPropertyHelper<FEditorOnlyNestedForTest>};
				static const Durin::DurinCodeGen::FStringPropertyParams MapKey = {
					"Map_Key", Durin::EPropertyFlags::None, 1, 0};
				static const Durin::DurinCodeGen::FStructPropertyParams MapValue = {
					"Map_Value", Durin::EPropertyFlags::None, 1, 0,
					&GetEditorOnlyNestedStructForTest};
				static const Durin::DurinCodeGen::FMapPropertyParams Map = {
					"Map", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DEditorOnlyArchiveOwnerForTest, Map),
					&MapKey, &MapValue,
					&GMapPropertyHelper<std::string, FEditorOnlyNestedForTest>};
				static const Durin::DurinCodeGen::FPropertyParamsBase* const Properties[] = {
					&RuntimeTop, &EditorTop, &Nested, &Fixed, &Array, &Map};
				static const Durin::DurinCodeGen::FClassParams Params = {
					&StaticClassNoRegister, "DEditorOnlyArchiveOwnerForTest",
					"DEditorOnlyArchiveOwnerForTest", Properties, std::size(Properties)};
				return Durin::DurinCodeGen::ConstructDClass(Params);
			}();
			return Class;
		}

		int32 RuntimeTop = 1;
		int32 EditorTop = 2;
		FEditorOnlyNestedForTest Nested{3, 4};
		FEditorOnlyNestedForTest Fixed[2]{{5, 6}, {7, 8}};
		std::vector<FEditorOnlyNestedForTest> Array{{9, 10}};
		TTestMap<std::string, FEditorOnlyNestedForTest> Map{{"Value", {11, 12}}};
	};

	class DGCReferenceSchemaBaseForTest : public Durin::DObject
	{
	public:
		explicit DGCReferenceSchemaBaseForTest(const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X) { new (X.GetObj()) DGCReferenceSchemaBaseForTest(X); }

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, Durin::FName("DGCReferenceSchemaBaseForTest"),
					sizeof(DGCReferenceSchemaBaseForTest), alignof(DGCReferenceSchemaBaseForTest), Durin::EObjectFlags::NoFlags,
					Durin::EClassFlags::None, Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DGCReferenceSchemaBaseForTest>
				);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DGCReferenceSchemaBaseForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static Durin::DClass* Class = [] {
				static const Durin::DurinCodeGen::FObjectPropertyParams BaseReference =
					Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
						"BaseReference", Durin::EPropertyFlags::None, 1,
						STRUCT_OFFSET_UINT16(DGCReferenceSchemaBaseForTest, BaseReference),
						&Durin::DObject::StaticClass
					);
				static const Durin::DurinCodeGen::FObjectPropertyParams RawReference =
					Durin::DurinCodeGen::FObjectPropertyParams::Raw<Durin::DObject>(
						"RawReference", Durin::EPropertyFlags::None, 1,
						STRUCT_OFFSET_UINT16(DGCReferenceSchemaBaseForTest, RawReference),
						&Durin::DObject::StaticClass
					);
				static const auto Inner = Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
					"Edges_Inner", Durin::EPropertyFlags::None, 1, 0, &Durin::DObject::StaticClass);
				static const Durin::DurinCodeGen::FArrayPropertyParams Edges = {
					"Edges", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DGCReferenceSchemaBaseForTest, Edges),
					&Inner, &GVectorPropertyHelper<Durin::TObjectPtr<Durin::DObject>>
				};
				static const Durin::DurinCodeGen::FStringPropertyParams Key = {"Values_Key", Durin::EPropertyFlags::None, 1, 0};
				static const Durin::DurinCodeGen::FStructPropertyParams Value = {
					"Values_Value", Durin::EPropertyFlags::None, 1, 0, &GetGCReferenceLeafStructForTest};
				static const Durin::DurinCodeGen::FMapPropertyParams Values = {
					"Values", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DGCReferenceSchemaBaseForTest, Values),
					&Key, &Value, &GMapPropertyHelper<std::string, FGCReferenceLeafForTest>};
				static const Durin::DurinCodeGen::FPropertyParamsBase* const Properties[] = {&BaseReference, &RawReference, &Edges, &Values};
				static const Durin::DurinCodeGen::FClassParams Params = {
					&DGCReferenceSchemaBaseForTest::StaticClassNoRegister,
					"DGCReferenceSchemaBaseForTest", "DGCReferenceSchemaBaseForTest", Properties, std::size(Properties)
				};
				return Durin::DurinCodeGen::ConstructDClass(Params);
			}();
			return Class;
		}

		Durin::TObjectPtr<Durin::DObject> BaseReference;
		std::vector<Durin::TObjectPtr<Durin::DObject>> Edges;
		TTestMap<std::string, FGCReferenceLeafForTest> Values;
		Durin::DObject* RawReference = nullptr;
	};

	class DGCReferenceSchemaDerivedForTest : public DGCReferenceSchemaBaseForTest
	{
	public:
		explicit DGCReferenceSchemaDerivedForTest(const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DGCReferenceSchemaBaseForTest(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X) { new (X.GetObj()) DGCReferenceSchemaDerivedForTest(X); }

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, Durin::FName("DGCReferenceSchemaDerivedForTest"),
					sizeof(DGCReferenceSchemaDerivedForTest), alignof(DGCReferenceSchemaDerivedForTest), Durin::EObjectFlags::NoFlags,
					Durin::EClassFlags::None, Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DGCReferenceSchemaDerivedForTest>
				);
				Class->SetSuperStructBase(DGCReferenceSchemaBaseForTest::StaticClassNoRegister());
				Class->Register(Durin::DClass::StaticClass, "", "DGCReferenceSchemaDerivedForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*;

		FGCReferenceNestedForTest Nested;
		std::vector<FGCReferenceLeafForTest> StructArray;
		std::vector<std::vector<Durin::TObjectPtr<Durin::DObject>>> NestedArrays;
		TTestMap<std::string, Durin::TObjectPtr<Durin::DObject>> DirectMap;
		TTestMap<FGCReferenceLeafForTest, Durin::TObjectPtr<Durin::DObject>> StructKeyMap;
		TTestMap<FGCReferenceLeafForTest, int32> KeyOnlyMap;
		TTestMap<std::string, std::vector<Durin::TObjectPtr<Durin::DObject>>> ArrayMap;
		Durin::TObjectPtr<Durin::DObject> DuplicateReference;
		Durin::TSoftObjectPtr<Durin::DObject> SoftReference;
	};

	auto DGCReferenceSchemaDerivedForTest::StaticClass() -> Durin::DClass*
	{
		static Durin::DClass* Class = [] {
			static const Durin::DurinCodeGen::FStructPropertyParams Nested = {
				"Nested", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, Nested),
				&GetNestedStructIdentity
			};

			static const Durin::DurinCodeGen::FStructPropertyParams StructArrayInner = {
				"StructArray_Inner", Durin::EPropertyFlags::None, 1, 0,
				&GetGCReferenceLeafStructForTest
			};
			static const Durin::DurinCodeGen::FArrayPropertyParams StructArray = {
				"StructArray", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, StructArray),
				&StructArrayInner, &GVectorPropertyHelper<FGCReferenceLeafForTest>
			};

			static const Durin::DurinCodeGen::FObjectPropertyParams NestedArraysInnerInner =
				Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
					"NestedArrays_Inner_Inner", Durin::EPropertyFlags::None, 1, 0,
					&Durin::DObject::StaticClass
				);
			static const Durin::DurinCodeGen::FArrayPropertyParams NestedArraysInner = {
				"NestedArrays_Inner", Durin::EPropertyFlags::None, 1, 0,
				&NestedArraysInnerInner,
				&GVectorPropertyHelper<Durin::TObjectPtr<Durin::DObject>>
			};
			static const Durin::DurinCodeGen::FArrayPropertyParams NestedArrays = {
				"NestedArrays", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, NestedArrays),
				&NestedArraysInner,
				&GVectorPropertyHelper<std::vector<Durin::TObjectPtr<Durin::DObject>>>
			};

			static const Durin::DurinCodeGen::FStringPropertyParams DirectMapKey = {
				"DirectMap_Key", Durin::EPropertyFlags::None, 1, 0
			};
			static const Durin::DurinCodeGen::FObjectPropertyParams DirectMapValue =
				Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
					"DirectMap_Value", Durin::EPropertyFlags::None, 1, 0,
					&Durin::DObject::StaticClass
				);
			static const Durin::DurinCodeGen::FMapPropertyParams DirectMap = {
				"DirectMap", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, DirectMap),
				&DirectMapKey, &DirectMapValue,
				&GMapPropertyHelper<std::string, Durin::TObjectPtr<Durin::DObject>>
			};

			static const Durin::DurinCodeGen::FMapPropertyParams StructKeyMap = {
				"StructKeyMap", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, StructKeyMap),
				&StructArrayInner, &DirectMapValue,
				&GMapPropertyHelper<FGCReferenceLeafForTest, Durin::TObjectPtr<Durin::DObject>>
			};

			static const FInt32PropertyParams KeyOnlyValue = {"KeyOnlyMap_Value", Durin::EPropertyFlags::None, 1, 0};
			static const Durin::DurinCodeGen::FMapPropertyParams KeyOnlyMap = {
				"KeyOnlyMap", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, KeyOnlyMap),
				&StructArrayInner, &KeyOnlyValue, &GMapPropertyHelper<FGCReferenceLeafForTest, int32>
			};

			static const Durin::DurinCodeGen::FStringPropertyParams ArrayMapKey = {
				"ArrayMap_Key", Durin::EPropertyFlags::None, 1, 0
			};
			static const Durin::DurinCodeGen::FObjectPropertyParams ArrayMapValueInner =
				Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
					"ArrayMap_Value_Inner", Durin::EPropertyFlags::None, 1, 0,
					&Durin::DObject::StaticClass
				);
			static const Durin::DurinCodeGen::FArrayPropertyParams ArrayMapValue = {
				"ArrayMap_Value", Durin::EPropertyFlags::None, 1, 0,
				&ArrayMapValueInner,
				&GVectorPropertyHelper<Durin::TObjectPtr<Durin::DObject>>
			};
			static const Durin::DurinCodeGen::FMapPropertyParams ArrayMap = {
				"ArrayMap", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, ArrayMap),
				&ArrayMapKey, &ArrayMapValue,
				&GMapPropertyHelper<std::string, std::vector<Durin::TObjectPtr<Durin::DObject>>>
			};

			static const Durin::DurinCodeGen::FObjectPropertyParams DuplicateReference =
				Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
					"DuplicateReference", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, DuplicateReference),
					&Durin::DObject::StaticClass
				);
			static const auto SoftReference =
				Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<Durin::TSoftObjectPtr<Durin::DObject>>(
					"SoftReference", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DGCReferenceSchemaDerivedForTest, SoftReference),
					&Durin::DObject::StaticClass
				);

			static const Durin::DurinCodeGen::FPropertyParamsBase* const Properties[] = {
				&Nested, &StructArray, &NestedArrays, &DirectMap, &StructKeyMap, &KeyOnlyMap, &ArrayMap, &DuplicateReference,
				&SoftReference
			};
			static const Durin::DurinCodeGen::FClassParams Params = {
				&DGCReferenceSchemaDerivedForTest::StaticClassNoRegister,
				"DGCReferenceSchemaDerivedForTest", "DGCReferenceSchemaDerivedForTest",
				Properties, std::size(Properties)
			};
			return Durin::DurinCodeGen::ConstructDClass(Params);
		}();
		return Class;
	}

	// Attach the owner before both its superclass and its embedded value layout.
	static Durin::FClassRegistrationInfo DerivedSchemaInfo, BaseSchemaInfo;
	static Durin::FRegisterCompiledInInfo RegisterDerivedSchema(
		&DGCReferenceSchemaDerivedForTest::StaticClass, &DGCReferenceSchemaDerivedForTest::StaticClassNoRegister,
		"DGCReferenceSchemaDerivedForTest", DerivedSchemaInfo);
	static Durin::FRegisterCompiledInInfo RegisterBaseSchema(
		+[] {
			GetGCReferenceNestedStructForTest();
			return DGCReferenceSchemaBaseForTest::StaticClass();
		}, &DGCReferenceSchemaBaseForTest::StaticClassNoRegister, "DGCReferenceSchemaBaseForTest", BaseSchemaInfo);

	Durin::DClass* Z_Construct_DClass_FReflectedPropertyOwnerForTest_NoRegister()
	{
		static Durin::DClass* Class = new Durin::DClass(
			Durin::EC_StaticConstructor,
			Durin::FName("FReflectedPropertyOwnerForTest"),
			sizeof(FReflectedPropertyOwnerForTest),
			alignof(FReflectedPropertyOwnerForTest),
			Durin::EObjectFlags::NoFlags,
			Durin::EClassFlags::None,
			Durin::EClassCastFlags::DClass,
			nullptr
		);
		return Class;
	}

	Durin::DClass* Z_Construct_DClass_FReflectedEnumPropertyOwnerForTest_NoRegister()
	{
		static Durin::DClass* Class = new Durin::DClass(
			Durin::EC_StaticConstructor,
			Durin::FName("FReflectedEnumPropertyOwnerForTest"),
			sizeof(FReflectedEnumPropertyOwnerForTest),
			alignof(FReflectedEnumPropertyOwnerForTest),
			Durin::EObjectFlags::NoFlags,
			Durin::EClassFlags::None,
			Durin::EClassCastFlags::DClass,
			nullptr
		);
		return Class;
	}

	Durin::DEnum* Z_Construct_DEnum_EReflectedEnumForTest_NoRegister()
	{
		static Durin::DEnum* Enum = nullptr;
		if (!Enum)
		{
			std::vector<Durin::FEnumValue> Values = {
				{Durin::FName("A"), 0, "Alpha"},
				{Durin::FName("B"), 4},
				{Durin::FName("AliasB"), 4, "Second B"},
			};
			Enum = new Durin::DEnum(
				Durin::EC_StaticConstructor,
				Durin::FName("EReflectedEnumForTest"),
				Durin::FName("EReflectedEnumForTest"),
				Durin::FName("EReflectedEnumForTest"),
				"Reflected Enum For Test",
				true,
				Durin::DurinCodeGen::EEnumUnderlyingType::UInt8,
				static_cast<uint16>(sizeof(EReflectedEnumForTest)),
				std::move(Values),
				Durin::EObjectFlags::NoFlags
			);
			Enum->Register(Durin::DEnum::StaticClass, "", "EReflectedEnumForTest");
		}
		return Enum;
	}

	Durin::DStruct* GBuiltInLeafOwnerStructForTest = nullptr;

	auto GetBuiltInLeafOwnerStructNoRegister() -> Durin::DStruct*
	{
		if (!GBuiltInLeafOwnerStructForTest)
		{
			GBuiltInLeafOwnerStructForTest = new Durin::DStruct(
				Durin::EC_StaticConstructor,
				Durin::FName("FBuiltInLeafOwnerForTest"),
				Durin::FName("FBuiltInLeafOwnerForTest"),
				sizeof(FBuiltInLeafOwnerForTest),
				alignof(FBuiltInLeafOwnerForTest),
				Durin::EObjectFlags::Transient
			);
			GBuiltInLeafOwnerStructForTest->Register(
				Durin::DStruct::StaticClass, "", "FBuiltInLeafOwnerForTest"
			);
		}
		return GBuiltInLeafOwnerStructForTest;
	}

	auto GetBuiltInLeafOwnerStructForTest() -> Durin::DStruct*
	{
		using namespace Durin::DurinCodeGen;
		static const FBoolPropertyParams BoolValue = {"BoolValue", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, BoolValue)};
		static const FInt8PropertyParams Int8Value = {"Int8Value", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, Int8Value)};
		static const FInt16PropertyParams Int16Value = {"Int16Value", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, Int16Value)};
		static const FInt32PropertyParams Int32Value = {"Int32Value", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, Int32Value)};
		static const FInt64PropertyParams Int64Value = {"Int64Value", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, Int64Value)};
		static const FUInt8PropertyParams UInt8Value = {"UInt8Value", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, UInt8Value)};
		static const FUInt16PropertyParams UInt16Value = {"UInt16Value", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, UInt16Value)};
		static const FUInt32PropertyParams UInt32Value = {"UInt32Value", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, UInt32Value)};
		static const FUInt64PropertyParams UInt64Value = {"UInt64Value", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, UInt64Value)};
		static const FFloatPropertyParams FloatValue = {"FloatValue", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, FloatValue)};
		static const FDoublePropertyParams DoubleValue = {"DoubleValue", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, DoubleValue)};
		static const FStringPropertyParams StringValue = {"StringValue", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, StringValue)};
		static const FNamePropertyParams NameValue = {"NameValue", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, NameValue)};
		static const FGuidPropertyParams GuidValue = {"GuidValue", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, GuidValue)};
		static const FInt32PropertyParams FixedValues = {"FixedValues", Durin::EPropertyFlags::None, 2, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, FixedValues)};
		static const FEnumPropertyParams EnumInt8 = {"EnumInt8", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, EnumInt8), &GetBuiltInLeafEnumForTest<EEnumUnderlyingType::Int8, int8>};
		static const FEnumPropertyParams EnumInt16 = {"EnumInt16", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, EnumInt16), &GetBuiltInLeafEnumForTest<EEnumUnderlyingType::Int16, int16>};
		static const FEnumPropertyParams EnumInt32 = {"EnumInt32", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, EnumInt32), &GetBuiltInLeafEnumForTest<EEnumUnderlyingType::Int32, int32>};
		static const FEnumPropertyParams EnumInt64 = {"EnumInt64", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, EnumInt64), &GetBuiltInLeafEnumForTest<EEnumUnderlyingType::Int64, int64>};
		static const FEnumPropertyParams EnumUInt8 = {"EnumUInt8", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, EnumUInt8), &GetBuiltInLeafEnumForTest<EEnumUnderlyingType::UInt8, uint8>};
		static const FEnumPropertyParams EnumUInt16 = {"EnumUInt16", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, EnumUInt16), &GetBuiltInLeafEnumForTest<EEnumUnderlyingType::UInt16, uint16>};
		static const FEnumPropertyParams EnumUInt32 = {"EnumUInt32", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, EnumUInt32), &GetBuiltInLeafEnumForTest<EEnumUnderlyingType::UInt32, uint32>};
		static const FEnumPropertyParams EnumUInt64 = {"EnumUInt64", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, EnumUInt64), &GetBuiltInLeafEnumForTest<EEnumUnderlyingType::UInt64, uint64>};
		static const FObjectPropertyParams RawObject = FObjectPropertyParams::Raw<Durin::DObject>("RawObject", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, RawObject), &Durin::DObject::StaticClass);
		static const FObjectPropertyParams ObjectPtr = FObjectPropertyParams::ObjectPtr<Durin::DObject>("ObjectPtr", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(FBuiltInLeafOwnerForTest, ObjectPtr), &Durin::DObject::StaticClass);
		static const FPropertyParamsBase* Properties[] = {
			&BoolValue, &Int8Value, &Int16Value, &Int32Value, &Int64Value,
			&UInt8Value, &UInt16Value, &UInt32Value, &UInt64Value,
			&FloatValue, &DoubleValue, &StringValue, &NameValue, &GuidValue,
			&FixedValues, &EnumInt8, &EnumInt16, &EnumInt32, &EnumInt64,
			&EnumUInt8, &EnumUInt16, &EnumUInt32, &EnumUInt64, &RawObject, &ObjectPtr
		};
		static const FStructParams Params = {
			&GetBuiltInLeafOwnerStructNoRegister,
			"Tests::FBuiltInLeafOwnerForTest",
			"FBuiltInLeafOwnerForTest",
			sizeof(FBuiltInLeafOwnerForTest),
			alignof(FBuiltInLeafOwnerForTest),
			Properties,
			std::size(Properties)
		};
		return ConstructDStruct(Params);
	}

	struct FTypedStructPropertyOwnerForTest
	{
		Durin::FVector3 Direct;
		Durin::FVector3 Accessed;
	};

	struct FSoftObjectPropertyOwnerForTest
	{
		Durin::TSoftObjectPtr<Durin::DObject> Direct;
		Durin::TSoftObjectPtr<Durin::DObject> Fixed[2];
		Durin::TSoftObjectPtr<Durin::DObject> Accessed;
		std::vector<Durin::TSoftObjectPtr<Durin::DObject>> Array;
		std::unordered_map<std::string, Durin::TSoftObjectPtr<Durin::DObject>> Map;
	};

	struct FWeakObjectPropertyOwnerForTest
	{
		Durin::TWeakObjectPtr<Durin::DObject> Direct;
		Durin::TWeakObjectPtr<Durin::DObject> Fixed[2];
		std::vector<Durin::TWeakObjectPtr<Durin::DObject>> Array;
		std::unordered_map<std::string, Durin::TWeakObjectPtr<Durin::DObject>> Map;
	};

	struct FUnavailableStructPropertyOwnerForTest
	{
		StructOpsTest::FDeletedDefault DeletedDefault;
		StructOpsTest::FMoveOnly MoveOnly;
	};

	auto GetAccessedVector(void* Container, uint32 ArrayIndex) -> void*
	{
		return &static_cast<FTypedStructPropertyOwnerForTest*>(Container)->Accessed + ArrayIndex;
	}

	auto GetAccessedVector(const void* Container, uint32 ArrayIndex) -> const void*
	{
		return &static_cast<const FTypedStructPropertyOwnerForTest*>(Container)->Accessed + ArrayIndex;
	}

	auto GetAccessedSoftObject(void* Container, uint32 ArrayIndex) -> void*
	{
		return &static_cast<FSoftObjectPropertyOwnerForTest*>(Container)->Accessed + ArrayIndex;
	}

	auto GetAccessedSoftObject(const void* Container, uint32 ArrayIndex) -> const void*
	{
		return &static_cast<const FSoftObjectPropertyOwnerForTest*>(Container)->Accessed + ArrayIndex;
	}

	auto GetTypedStructPropertyOwnerNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = nullptr;
		if (!Struct)
		{
			Struct = new Durin::DStruct(
				Durin::EC_StaticConstructor,
				Durin::FName("FTypedStructPropertyOwnerForTest"),
				Durin::FName("FTypedStructPropertyOwnerForTest"),
				sizeof(FTypedStructPropertyOwnerForTest),
				alignof(FTypedStructPropertyOwnerForTest),
				Durin::EObjectFlags::Transient
			);
			Struct->Register(Durin::DStruct::StaticClass, "", "FTypedStructPropertyOwnerForTest");
		}
		return Struct;
	}

	auto GetTypedStructPropertyOwner() -> Durin::DStruct*
	{
		static const Durin::DurinCodeGen::FMetaDataPair DirectMetaData[] = {{"Category", "TypedStruct"}};
		static const Durin::DurinCodeGen::FStructPropertyParams Direct = {
			"Direct",
			Durin::EPropertyFlags::Edit,
			1,
			STRUCT_OFFSET_UINT16(FTypedStructPropertyOwnerForTest, Direct),
			&Durin::Z_Construct_DStruct_FVector3,
			DirectMetaData,
			std::size(DirectMetaData)
		};
		static constexpr Durin::DurinCodeGen::FStructPropertyParams Accessed =
			Durin::DurinCodeGen::FStructPropertyParams::WithAccessors(
				"Accessed",
				Durin::EPropertyFlags::ReadOnly,
				1,
				&Durin::Z_Construct_DStruct_FVector3,
				static_cast<Durin::DurinCodeGen::FStructPropertyParams::FMutableValueAccessor>(&GetAccessedVector),
				static_cast<Durin::DurinCodeGen::FStructPropertyParams::FConstValueAccessor>(&GetAccessedVector)
			);
		static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {&Direct, &Accessed};
		static const Durin::DurinCodeGen::FStructParams Params = {
			&GetTypedStructPropertyOwnerNoRegister,
			"Tests::FTypedStructPropertyOwnerForTest",
			"FTypedStructPropertyOwnerForTest",
			sizeof(FTypedStructPropertyOwnerForTest),
			alignof(FTypedStructPropertyOwnerForTest),
			Properties,
			std::size(Properties)
		};
		return Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	auto GetSoftObjectPropertyOwnerNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = nullptr;
		if (!Struct)
		{
			Struct = new Durin::DStruct(
				Durin::EC_StaticConstructor,
				Durin::FName("FSoftObjectPropertyOwnerForTest"),
				Durin::FName("FSoftObjectPropertyOwnerForTest"),
				sizeof(FSoftObjectPropertyOwnerForTest),
				alignof(FSoftObjectPropertyOwnerForTest),
				Durin::EObjectFlags::Transient
			);
			Struct->Register(Durin::DStruct::StaticClass, "", "FSoftObjectPropertyOwnerForTest");
		}
		return Struct;
	}

	auto GetSoftObjectPropertyOwner() -> Durin::DStruct*
	{
		using FSoftPtr = Durin::TSoftObjectPtr<Durin::DObject>;
		static const Durin::DurinCodeGen::FMetaDataPair DirectMetaData[] = {{"Category", "SoftObject"}};
		static const auto Direct = Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<FSoftPtr>(
			"Direct", Durin::EPropertyFlags::Edit, 1,
			STRUCT_OFFSET_UINT16(FSoftObjectPropertyOwnerForTest, Direct),
			&Durin::DObject::StaticClass, DirectMetaData, std::size(DirectMetaData)
		);
		static const auto Fixed = Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<FSoftPtr>(
			"Fixed", Durin::EPropertyFlags::Edit, 2,
			STRUCT_OFFSET_UINT16(FSoftObjectPropertyOwnerForTest, Fixed),
			&Durin::DObject::StaticClass
		);
		static const auto Accessed = Durin::DurinCodeGen::FSoftObjectPropertyParams::WithAccessors<FSoftPtr>(
			"Accessed", Durin::EPropertyFlags::ReadOnly, 1, &Durin::DObject::StaticClass,
			static_cast<Durin::DurinCodeGen::FSoftObjectPropertyParams::FMutableValueAccessor>(&GetAccessedSoftObject),
			static_cast<Durin::DurinCodeGen::FSoftObjectPropertyParams::FConstValueAccessor>(&GetAccessedSoftObject)
		);
		static const auto ArrayInner = Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<FSoftPtr>(
			"Array_Inner", Durin::EPropertyFlags::None, 1, 0, &Durin::DObject::StaticClass
		);
		static const Durin::DurinCodeGen::FArrayPropertyParams Array = {
			"Array", Durin::EPropertyFlags::Edit, 1,
			STRUCT_OFFSET_UINT16(FSoftObjectPropertyOwnerForTest, Array),
			&ArrayInner, &GVectorPropertyHelper<FSoftPtr>
		};
		static const Durin::DurinCodeGen::FStringPropertyParams MapKey = {
			"Map_Key", Durin::EPropertyFlags::None, 1, 0
		};
		static const auto MapValue = Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<FSoftPtr>(
			"Map_Value", Durin::EPropertyFlags::None, 1, 0, &Durin::DObject::StaticClass
		);
		static const Durin::DurinCodeGen::FMapPropertyParams Map = {
			"Map", Durin::EPropertyFlags::Edit, 1,
			STRUCT_OFFSET_UINT16(FSoftObjectPropertyOwnerForTest, Map),
			&MapKey, &MapValue, &GMapPropertyHelper<std::string, FSoftPtr>
		};
		static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {
			&Direct, &Fixed, &Accessed, &Array, &Map
		};
		static const Durin::DurinCodeGen::FStructParams Params = {
			&GetSoftObjectPropertyOwnerNoRegister,
			"Tests::FSoftObjectPropertyOwnerForTest",
			"FSoftObjectPropertyOwnerForTest",
			sizeof(FSoftObjectPropertyOwnerForTest),
			alignof(FSoftObjectPropertyOwnerForTest),
			Properties,
			std::size(Properties)
		};
		return Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	auto GetWeakObjectPropertyOwnerNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = nullptr;
		if (!Struct)
		{
			Struct = new Durin::DStruct(Durin::EC_StaticConstructor,
				Durin::FName("FWeakObjectPropertyOwnerForTest"),
				Durin::FName("FWeakObjectPropertyOwnerForTest"),
				sizeof(FWeakObjectPropertyOwnerForTest), alignof(FWeakObjectPropertyOwnerForTest),
				Durin::EObjectFlags::Transient);
			Struct->Register(Durin::DStruct::StaticClass, "", "FWeakObjectPropertyOwnerForTest");
		}
		return Struct;
	}

	auto GetWeakObjectPropertyOwner() -> Durin::DStruct*
	{
		using FWeakPtr = Durin::TWeakObjectPtr<Durin::DObject>;
		constexpr auto WeakFlags = Durin::EPropertyFlags::Transient;
		static const auto Direct = Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<FWeakPtr>(
			"Direct", WeakFlags, 1, STRUCT_OFFSET_UINT16(FWeakObjectPropertyOwnerForTest, Direct), &Durin::DObject::StaticClass);
		static const auto Fixed = Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<FWeakPtr>(
			"Fixed", WeakFlags, 2, STRUCT_OFFSET_UINT16(FWeakObjectPropertyOwnerForTest, Fixed), &Durin::DObject::StaticClass);
		static const auto ArrayInner = Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<FWeakPtr>(
			"Array_Inner", WeakFlags, 1, 0, &Durin::DObject::StaticClass);
		static const Durin::DurinCodeGen::FArrayPropertyParams Array = {
			"Array", WeakFlags, 1, STRUCT_OFFSET_UINT16(FWeakObjectPropertyOwnerForTest, Array),
			&ArrayInner, &GVectorPropertyHelper<FWeakPtr>};
		static const Durin::DurinCodeGen::FStringPropertyParams MapKey = {
			"Map_Key", Durin::EPropertyFlags::None, 1, 0};
		static const auto MapValue = Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<FWeakPtr>(
			"Map_Value", WeakFlags, 1, 0, &Durin::DObject::StaticClass);
		static const Durin::DurinCodeGen::FMapPropertyParams Map = {
			"Map", WeakFlags, 1, STRUCT_OFFSET_UINT16(FWeakObjectPropertyOwnerForTest, Map),
			&MapKey, &MapValue, &GMapPropertyHelper<std::string, FWeakPtr>};
		static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {&Direct, &Fixed, &Array, &Map};
		static const Durin::DurinCodeGen::FStructParams Params = {
			&GetWeakObjectPropertyOwnerNoRegister, "Tests::FWeakObjectPropertyOwnerForTest",
			"FWeakObjectPropertyOwnerForTest", sizeof(FWeakObjectPropertyOwnerForTest),
			alignof(FWeakObjectPropertyOwnerForTest), Properties, std::size(Properties)};
		return Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	auto GetDeletedDefaultStructNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor,
			Durin::FName("FDeletedDefaultForTypedPropertyTest"),
			Durin::FName("FDeletedDefaultForTypedPropertyTest"),
			sizeof(StructOpsTest::FDeletedDefault),
			alignof(StructOpsTest::FDeletedDefault),
			Durin::EObjectFlags::Transient
		);
		return Struct;
	}

	auto GetDeletedDefaultStruct() -> Durin::DStruct*
	{
		static const Durin::DurinCodeGen::FStructParams Params = {
			&GetDeletedDefaultStructNoRegister,
			"Tests::FDeletedDefaultForTypedPropertyTest",
			"FDeletedDefaultForTypedPropertyTest",
			sizeof(StructOpsTest::FDeletedDefault),
			alignof(StructOpsTest::FDeletedDefault),
			nullptr,
			0,
			&Durin::GetDStructOps<StructOpsTest::FDeletedDefault>()
		};
		return Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	auto GetMoveOnlyStructNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor,
			Durin::FName("FMoveOnlyForTypedPropertyTest"),
			Durin::FName("FMoveOnlyForTypedPropertyTest"),
			sizeof(StructOpsTest::FMoveOnly),
			alignof(StructOpsTest::FMoveOnly),
			Durin::EObjectFlags::Transient
		);
		return Struct;
	}

	auto GetMoveOnlyStruct() -> Durin::DStruct*
	{
		static const Durin::DurinCodeGen::FStructParams Params = {
			&GetMoveOnlyStructNoRegister,
			"Tests::FMoveOnlyForTypedPropertyTest",
			"FMoveOnlyForTypedPropertyTest",
			sizeof(StructOpsTest::FMoveOnly),
			alignof(StructOpsTest::FMoveOnly),
			nullptr,
			0,
			&Durin::GetDStructOps<StructOpsTest::FMoveOnly>()
		};
		return Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	auto GetUnavailableStructPropertyOwnerNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = nullptr;
		if (!Struct)
		{
			Struct = new Durin::DStruct(
				Durin::EC_StaticConstructor,
				Durin::FName("FUnavailableStructPropertyOwnerForTest"),
				Durin::FName("FUnavailableStructPropertyOwnerForTest"),
				sizeof(FUnavailableStructPropertyOwnerForTest),
				alignof(FUnavailableStructPropertyOwnerForTest),
				Durin::EObjectFlags::Transient
			);
			Struct->Register(Durin::DStruct::StaticClass, "", "FUnavailableStructPropertyOwnerForTest");
		}
		return Struct;
	}

	auto GetUnavailableStructPropertyOwner() -> Durin::DStruct*
	{
		static const Durin::DurinCodeGen::FStructPropertyParams DeletedDefault = {
			"DeletedDefault",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FUnavailableStructPropertyOwnerForTest, DeletedDefault),
			&GetDeletedDefaultStruct
		};
		static const Durin::DurinCodeGen::FStructPropertyParams MoveOnly = {
			"MoveOnly",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FUnavailableStructPropertyOwnerForTest, MoveOnly),
			&GetMoveOnlyStruct
		};
		static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {&DeletedDefault, &MoveOnly};
		static const Durin::DurinCodeGen::FStructParams Params = {
			&GetUnavailableStructPropertyOwnerNoRegister,
			"Tests::FUnavailableStructPropertyOwnerForTest",
			"FUnavailableStructPropertyOwnerForTest",
			sizeof(FUnavailableStructPropertyOwnerForTest),
			alignof(FUnavailableStructPropertyOwnerForTest),
			Properties,
			std::size(Properties)
		};
		return Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	auto GetNullStructDescriptor() -> Durin::DStruct*
	{
		return nullptr;
	}

	auto GetZeroSizeStructDescriptor() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor,
			Durin::FName("FZeroSizeStructDescriptorForTest"),
			Durin::FName("FZeroSizeStructDescriptorForTest"),
			0,
			1,
			Durin::EObjectFlags::Transient
		);
		return Struct;
	}

	auto GetInvalidAlignmentStructDescriptor() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor,
			Durin::FName("FInvalidAlignmentStructDescriptorForTest"),
			Durin::FName("FInvalidAlignmentStructDescriptorForTest"),
			4,
			3,
			Durin::EObjectFlags::Transient
		);
		return Struct;
	}

	Durin::DStruct* GInvalidStructPropertyOwner = nullptr;

	auto GetInvalidStructPropertyOwnerNoRegister() -> Durin::DStruct*
	{
		return GInvalidStructPropertyOwner;
	}

	auto ConstructInvalidStructProperty(const Durin::DurinCodeGen::FPropertyParamsBase& Property) -> void
	{
		GInvalidStructPropertyOwner = new Durin::DStruct(
			Durin::EC_StaticConstructor,
			Durin::FName("FInvalidStructPropertyOwnerForTest"),
			Durin::FName("FInvalidStructPropertyOwnerForTest"),
			16,
			8,
			Durin::EObjectFlags::Transient
		);
		GInvalidStructPropertyOwner->Register(
			Durin::DStruct::StaticClass,
			"",
			"FInvalidStructPropertyOwnerForTest"
		);
		const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {&Property};
		const Durin::DurinCodeGen::FStructParams Params = {
			&GetInvalidStructPropertyOwnerNoRegister,
			"Tests::FInvalidStructPropertyOwnerForTest",
			"FInvalidStructPropertyOwnerForTest",
			16,
			8,
			Properties,
			std::size(Properties)
		};
		(void)Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	void EnsurePackageTestMount()
	{
		static const bool bMounted = [] {
			Durin::Testing::RegisterMountPointForTests(
				"/CoreTests/",
				(Durin::Testing::GetTestWorkDirectory() / "CoreTests").generic_string() + "/"
			);
			return true;
		}();
		(void)bMounted;
	}

	TEST(FCoreDObjectReflectionTests, IntrinsicTypesUseTypeAndStructBaseHierarchy)
	{
		EXPECT_TRUE(Durin::IsFNameInitialized());
		EXPECT_TRUE(Durin::FName("None").IsNone());
		EXPECT_EQ(Durin::FindClassByQualifiedName("Durin::DObject"), Durin::DObject::StaticClass());
		EXPECT_EQ(Durin::FindClassByQualifiedName(Durin::FName("Durin::DClass")), Durin::DClass::StaticClass());
		EXPECT_EQ(Durin::FindClassByQualifiedName("Durin::DPackage"), Durin::DPackage::StaticClass());
		EXPECT_EQ(Durin::FindClassByQualifiedName("Durin::MissingType"), nullptr);

		EXPECT_EQ(Durin::DObject::StaticClass()->GetSuperClass(), nullptr);
		EXPECT_EQ(Durin::DType::StaticClass()->GetSuperClass(), Durin::DObject::StaticClass());
		EXPECT_EQ(Durin::DStructBase::StaticClass()->GetSuperClass(), Durin::DType::StaticClass());
		EXPECT_EQ(Durin::DClass::StaticClass()->GetSuperClass(), Durin::DStructBase::StaticClass());
	}

	TEST(FCoreDObjectReflectionTests, StructTypeDefaultPlanningKeepsRequiredAndCompleteSubtrees)
	{
		using namespace Durin;
		const std::array Classes{DTypeDefaultOwnerForTest::StaticClass()};
		ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
		auto* Owner = NewObject<DTypeDefaultOwnerForTest>();
		Owner->Values[1].Translation.x = 42.0;
		FDefaultDeltaPlan Plan;
		FDefaultDeltaDiagnostic Diagnostic;
		const std::array<Durin::DObject*, 1> SelectedObjects{Owner};
		ASSERT_TRUE(BuildDefaultDeltaPlan(SelectedObjects, EDefaultDeltaMode::Enabled, Plan, &Diagnostic)) << int(Diagnostic.Reason);
		const auto& Fields = Plan.Objects.front().Fields;
		auto Values = std::ranges::find(Fields, FName("Values"), [](const auto& Field) { return Field.Descriptor.Name; });
		ASSERT_NE(Values, Fields.end());
		ASSERT_NE(Values->Value, nullptr);
		EXPECT_EQ(Values->Value->Elements[0]->Baseline, EDefaultDeltaBaselineKind::StructTypeDefault);
		EXPECT_TRUE(std::ranges::all_of(Values->Value->Elements[0]->Fields, [](const auto& Field) {
			return Field.Disposition == EDefaultDeltaDisposition::Omitted;
		}));
		std::function<void(const FDefaultDeltaNode&)> CheckComplete = [&](const auto& Node) {
			EXPECT_EQ(Node.Baseline, EDefaultDeltaBaselineKind::None);
			EXPECT_EQ(Node.SourceValue, nullptr);
			EXPECT_EQ(Node.SourceStruct, nullptr);
			for (const auto& Field : Node.Fields)
			{
				EXPECT_EQ(Field.Disposition, EDefaultDeltaDisposition::Emitted);
				ASSERT_NE(Field.Value, nullptr);
				CheckComplete(*Field.Value);
			}
			for (const auto& Element : Node.Elements) CheckComplete(*Element);
		};
		auto Required = std::ranges::find(Fields, FName("Required"), [](const auto& Field) { return Field.Descriptor.Name; });
		ASSERT_NE(Required, Fields.end());
		CheckComplete(*Required->Value);
		ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Owner, {FAuthoredOverridePathToken::Field(Owner->GetClass()->GetQualifiedName(), FName("Values"))}, EAuthoredOverrideProvenance::Forced));
		ASSERT_TRUE(BuildDefaultDeltaPlan(SelectedObjects, EDefaultDeltaMode::Enabled, Plan));
		for (const auto& Field : Plan.Objects.front().Fields) CheckComplete(*Field.Value);
		ASSERT_TRUE(BuildDefaultDeltaPlan(SelectedObjects, EDefaultDeltaMode::NoDelta, Plan));
		for (const auto& Field : Plan.Objects.front().Fields) CheckComplete(*Field.Value);
		ASSERT_TRUE(BuildDefaultDeltaPlan(SelectedObjects, EDefaultDeltaMode::Enabled, Plan, nullptr, {.bCooking = true}));
		EXPECT_EQ(Plan.Mode, EDefaultDeltaMode::NoDelta);
		for (const auto& Field : Plan.Objects.front().Fields) CheckComplete(*Field.Value);
	}

	TEST(FCoreDObjectReflectionTests, CompletePlanUsesOnlySelectedObjects)
	{
		using namespace Durin;
		auto* Root = NewObject<DObject>();
		auto* First = NewObject<DObject>(Root, FName("Z"));
		auto* Second = NewObject<DObject>(Root, FName("A"));
		ASSERT_NE(NewObject<DObject>(Root, FName("ExcludedChild")), nullptr);
		const std::array Selected{Root, First, Second};
		FDefaultDeltaPlan Plan;
		FDefaultDeltaDiagnostic Diagnostic;
		ASSERT_TRUE(BuildDefaultDeltaPlan(Selected, EDefaultDeltaMode::NoDelta, Plan, &Diagnostic));
		ASSERT_EQ(Plan.Objects.size(), Selected.size());
		for (size_t Index = 0; Index < Selected.size(); ++Index)
			EXPECT_EQ(Plan.Objects[Index].Object, Selected[Index]);

		const std::array<DObject*, 1> Invalid{nullptr};
		EXPECT_FALSE(BuildDefaultDeltaPlan(Invalid, EDefaultDeltaMode::NoDelta, Plan, &Diagnostic));
		EXPECT_EQ(Diagnostic.Reason, EDefaultDeltaFailureReason::InvalidInput);
		EXPECT_TRUE(Plan.Objects.empty());
		MarkObjectHierarchyAsGarbage(Root);
		CollectGarbage(EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, StructTypeDefaultUnavailableFailsOnlyRelativePlanning)
	{
		using namespace Durin;
		const std::array Classes{DEditorOnlyArchiveOwnerForTest::StaticClass()};
		ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
		auto* Owner = NewObject<DEditorOnlyArchiveOwnerForTest>();
		Owner->Array[0].RuntimeValue = 99;
		FDefaultDeltaPlan Plan;
		FDefaultDeltaDiagnostic Diagnostic;
		const std::array<Durin::DObject*, 1> SelectedObjects{Owner};
		ASSERT_TRUE(BuildDefaultDeltaPlan(SelectedObjects, EDefaultDeltaMode::NoDelta, Plan));
		EXPECT_FALSE(BuildDefaultDeltaPlan(SelectedObjects, EDefaultDeltaMode::Enabled, Plan, &Diagnostic));
		EXPECT_EQ(Diagnostic.Reason, EDefaultDeltaFailureReason::MissingStructDefault);
		EXPECT_TRUE(Plan.Objects.empty());
	}

	TEST(FCoreDObjectReflectionTests, PropertyLegacyNamesAreOwnerScopedSerializedAliases)
	{
		Durin::DClass* Class = DOverrideContainerOwnerForTest::StaticClass();
		Durin::FProperty* Current = Class->FindPropertyByName("Values", Durin::EPropertyScope::DeclaredOnly);
		ASSERT_NE(Current, nullptr);
		EXPECT_EQ(Class->FindPropertyByName("LegacyValues", Durin::EPropertyScope::DeclaredOnly), nullptr);
		EXPECT_EQ(Class->FindPropertyBySerializedName("Values", Durin::EPropertyScope::DeclaredOnly), Current);
		EXPECT_EQ(Class->FindPropertyBySerializedName("LegacyValues", Durin::EPropertyScope::DeclaredOnly), Current);
		EXPECT_EQ(Class->FindPropertyBySerializedName("OlderValues", Durin::EPropertyScope::DeclaredOnly), Current);

		const auto Aliases = Durin::CaptureSerializedPropertyAliases();
		const auto Alias = std::ranges::find_if(Aliases, [](const auto& Candidate) {
			return Candidate.DeclaringType == "DOverrideContainerOwnerForTest"
				&& Candidate.StoredName == "LegacyValues";
		});
		ASSERT_NE(Alias, Aliases.end());
		EXPECT_EQ(Alias->CurrentName, "Values");
	}

	TEST(FCoreDObjectReflectionTests, PropertyScopePreservesTraversalAndSerializedBindings)
	{
		using namespace Durin;
		DStructBase Base(EC_StaticConstructor, sizeof(int32), alignof(int32), EObjectFlags::NoFlags);
		DStructBase Derived(EC_StaticConstructor, 3 * sizeof(int32), alignof(int32), EObjectFlags::NoFlags);
		Derived.SetSuperStructBase(&Base);
		using Kind = DurinCodeGen::EPropertyGenFlags;
		FNumericProperty First({}, "First", EObjectFlags::NoFlags, EPropertyFlags::None, 1, 0, sizeof(int32), Kind::Int32, nullptr);
		FNumericProperty Second({}, "Second", EObjectFlags::NoFlags, EPropertyFlags::None, 1, sizeof(int32), sizeof(int32), Kind::Int32, nullptr);
		FNumericProperty Third({}, "Third", EObjectFlags::NoFlags, EPropertyFlags::None, 1, 2 * sizeof(int32), sizeof(int32), Kind::Int32, nullptr);
		const char* BaseAliases[]{"Old"};
		const char* DerivedAliases[]{"Old", "First"};
		First.SetLegacyNames(BaseAliases);
		Second.SetLegacyNames(DerivedAliases);
		Base.AddCppProperty(&First);
		Derived.AddCppProperty(&Second);
		Derived.AddCppProperty(&Third);
		ASSERT_TRUE(Base.Link());
		ASSERT_TRUE(Derived.Link());

		std::vector<const FProperty*> Order;
		const auto Append = [&](const FProperty* Property) { Order.push_back(Property); };
		Derived.ForEachProperty(Append, EPropertyScope::IncludeInherited);
		EXPECT_EQ(Order, (std::vector<const FProperty*>{&First, &Second, &Third}));
		Order.clear();
		Derived.ForEachProperty(Append, EPropertyScope::DeclaredOnly);
		EXPECT_EQ(Order, (std::vector<const FProperty*>{&Second, &Third}));
		EXPECT_EQ(Derived.FindPropertyByName("First"), &First);
		EXPECT_EQ(Derived.FindPropertyByName("First", EPropertyScope::DeclaredOnly), nullptr);
		EXPECT_EQ(Derived.FindPropertyByName("Old"), nullptr);
		EXPECT_EQ(Derived.FindPropertyBySerializedName("First"), &First);
		EXPECT_EQ(Derived.FindPropertyBySerializedName("Old"), &First);
		EXPECT_EQ(Base.FindPropertyBySerializedName("Old", EPropertyScope::DeclaredOnly), &First);
		EXPECT_EQ(Derived.FindPropertyBySerializedName("Old", EPropertyScope::DeclaredOnly), &Second);
		EXPECT_EQ(Derived.FindPropertyBySerializedName("First", EPropertyScope::DeclaredOnly), &Second);
	}

	TEST(FCoreDObjectReflectionTests, LinkingRejectsRecursiveValueLayoutsBeforeCollection)
	{
		using namespace Durin;
		DStruct Type(EC_StaticConstructor, "Tests::FRecursiveLayout", "FRecursiveLayout",
			sizeof(int32), alignof(int32), EObjectFlags::NoFlags);
		FStructProperty Self(FFieldVariant(&Type), "Self", EObjectFlags::NoFlags, EPropertyFlags::None, 1, 0, &Type);
		Type.SetChildProperties(&Self);
		EXPECT_DEATH(Type.Link(), "Recursive reflected value layout");
	}

	TEST(FCoreDObjectReflectionTests, LinkingRejectsPropertyNamesFromIndirectAncestors)
	{
		using namespace Durin;
		DStructBase Base(EC_StaticConstructor, sizeof(int32), alignof(int32), EObjectFlags::NoFlags);
		DStructBase Intermediate(EC_StaticConstructor, sizeof(int32), alignof(int32), EObjectFlags::NoFlags);
		DStructBase Derived(EC_StaticConstructor, 2 * sizeof(int32), alignof(int32), EObjectFlags::NoFlags);
		Intermediate.SetSuperStructBase(&Base);
		Derived.SetSuperStructBase(&Intermediate);
		using Kind = DurinCodeGen::EPropertyGenFlags;
		FNumericProperty First({}, "Value", EObjectFlags::NoFlags, EPropertyFlags::None, 1, 0, sizeof(int32), Kind::Int32, nullptr);
		FNumericProperty Hidden({}, "Value", EObjectFlags::NoFlags, EPropertyFlags::None, 1, sizeof(int32), sizeof(int32), Kind::Int32, nullptr);
		Base.AddCppProperty(&First);
		Derived.AddCppProperty(&Hidden);
		ASSERT_TRUE(Base.Link());
		ASSERT_TRUE(Intermediate.Link());
		EXPECT_DEATH(Derived.Link(), "Value.*hides an inherited property");
	}

	TEST(FCoreDObjectReflectionTests, ClassDefaultObjectHasStableIdentityAndSurvivesGarbageCollection)
	{
		EXPECT_EQ(Durin::DObject::StaticClass()->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Ineligible);
		EXPECT_EQ(Durin::DObject::StaticClass()->GetDefaultObjectReason(), Durin::EClassDefaultObjectReason::Intrinsic);
		EXPECT_EQ(Durin::DPackage::StaticClass()->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Ineligible);
		EXPECT_EQ(
			Durin::DPackage::StaticClass()->GetDefaultObjectReason(),
			Durin::EClassDefaultObjectReason::NoClassDefaultObject);

		Durin::DClass* Class = DLifecycleTestObject::StaticClass();
		const std::array Batch{Class};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		ASSERT_EQ(Class->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Ready);
		auto* DefaultObject = static_cast<const DLifecycleTestObject*>(Class->GetDefaultObject());
		ASSERT_NE(DefaultObject, nullptr);
		const Durin::FObjectKey DefaultObjectKey(DefaultObject);
		EXPECT_EQ(DefaultObject->GetOuter(), Class);
		EXPECT_EQ(DefaultObject->GetName(), "Default__DLifecycleTestObject");
		EXPECT_TRUE(DefaultObject->IsClassDefaultObject());
		EXPECT_TRUE(DefaultObject->IsTemplateObject());
		EXPECT_TRUE(DefaultObject->HasAnyObjectFlags(Durin::EObjectFlags::Transient));
		const auto LiveObjects = Durin::GDObjectArray.GetAll(Durin::EObjectQueryScope::LiveOnly);
		const auto DiagnosticObjects = Durin::GDObjectArray.GetAll(Durin::EObjectQueryScope::IncludeTemplates);
		EXPECT_EQ(std::ranges::find(LiveObjects, DefaultObject), LiveObjects.end());
		EXPECT_NE(std::ranges::find(DiagnosticObjects, DefaultObject), DiagnosticObjects.end());

		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		EXPECT_EQ(Class->GetDefaultObject(), DefaultObject);
		const Durin::DObject* WorkerDefault = nullptr;
		std::thread Worker([&] { WorkerDefault = Class->GetDefaultObject(); });
		Worker.join();
		EXPECT_EQ(WorkerDefault, DefaultObject);

		auto* MutableDefault = const_cast<DLifecycleTestObject*>(DefaultObject);
		MutableDefault->Rename("RejectedRename");
		MutableDefault->SetOuterPrivate(nullptr);
		Durin::AddToRoot(MutableDefault);
		Durin::MarkAsGarbage(MutableDefault);
		EXPECT_EQ(DefaultObject->GetName(), "Default__DLifecycleTestObject");
		EXPECT_EQ(DefaultObject->GetOuter(), Class);
		EXPECT_FALSE(DefaultObject->IsGarbage());
		EXPECT_FALSE(DefaultObject->HasAnyInternalFlags(Durin::EObjectInternalFlags::RootSet));
		EXPECT_FALSE(Durin::DuplicateObject(
			MutableDefault, Durin::GetTransientPackage(), Durin::FName("RejectedDefaultDuplicate")));
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(DefaultObjectKey), DefaultObject);
		EXPECT_EQ(Class->GetDefaultObject(), DefaultObject);

		DLifecycleTestObject::ResetLifecycleCounts();
		ASSERT_TRUE(Durin::Private::ReleaseClassDefaultObjectsForBatch({Class}));
		EXPECT_EQ(Class->GetDefaultObject(), nullptr);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(DefaultObjectKey), nullptr);
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 1u);
	}

	TEST(FCoreDObjectReflectionTests, RecursiveDefaultObjectConstructionRollsBackTheWholeObject)
	{
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		Durin::DClass* Class = DRecursiveDefaultObjectForTest::StaticClass();
		(void)DLifecycleTestObject::StaticClass();
		const uint64 ObjectCountBeforeCreation = Durin::GDObjectArray.GetNum();
		DRecursiveDefaultObjectForTest::DestructorCount = 0;
		DLifecycleTestObject::ResetLifecycleCounts();

		const std::array Batch{Class};
		EXPECT_FALSE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		EXPECT_EQ(Class->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Failed);
		EXPECT_EQ(Class->GetDefaultObjectReason(), Durin::EClassDefaultObjectReason::RecursiveConstruction);
		EXPECT_EQ(Class->GetDefaultObject(), nullptr);
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_EQ(DRecursiveDefaultObjectForTest::DestructorCount, 0u);
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 0u);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.GetNum(), ObjectCountBeforeCreation);
		EXPECT_EQ(DRecursiveDefaultObjectForTest::DestructorCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 1u);
	}

	TEST(FCoreDObjectReflectionTests, DuplicateReusesSameNamedDefaultsUnderEachMappedParent)
	{
		using namespace Durin;
		auto* Root = NewObject<DLifecycleReferenceOwnerForTest>();
		auto* First = NewObject<DDefaultGraphOwnerForTest>(Root, "First");
		auto* Second = NewObject<DDefaultGraphOwnerForTest>(Root, "Second");
		Root->ObjectPtrReferences = {First, Second};

		const auto Before = DLifecycleTestObject::DestructorCount;
		std::unordered_map<DObject*, DObject*> Copies;
		const auto Copy = DuplicateObject(Root, GetTransientPackage(), FName("NestedDefaults"), &Copies);
		ASSERT_TRUE(Copy.has_value()) << ToString(Copy.error());
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, Before);
		for (auto* Parent : {First, Second})
		{
			auto* Child = Copies.at(Parent->Child.Get());
			EXPECT_EQ(Child->GetOuter(), Copies.at(Parent));
			EXPECT_EQ(Child, static_cast<DDefaultGraphOwnerForTest*>(Copies.at(Parent))->Child.Get());
		}
		MarkObjectHierarchyAsGarbage(*Copy);
		MarkObjectHierarchyAsGarbage(Root);
		CollectGarbage(EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, DefaultObjectGraphPairsStableSubobjectsAndResolvesClassBaselines)
	{
		Durin::DClass* Class = DDefaultGraphOwnerForTest::StaticClass();
		const std::array Batch{Class};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		const auto* DefaultObject = static_cast<const DDefaultGraphOwnerForTest*>(Class->GetDefaultObject());
		auto* Instance = Durin::NewObject<DDefaultGraphOwnerForTest>();
		ASSERT_NE(DefaultObject, nullptr);
		ASSERT_NE(DefaultObject->Child, nullptr);
		ASSERT_NE(Instance->Child, nullptr);
		EXPECT_TRUE(DefaultObject->Child->HasAnyObjectFlags(Durin::EObjectFlags::DefaultSubobject));
		EXPECT_FALSE(Instance->Child->IsTemplateObject());

		Durin::FDefaultObjectGraphMap Graph;
		Durin::FDefaultObjectGraphDiagnostic GraphDiagnostic;
		ASSERT_TRUE(Graph.Build(DefaultObject, Instance, &GraphDiagnostic));
		EXPECT_EQ(Graph.Num(), 2u);
		EXPECT_EQ(Graph.FindInstance(DefaultObject), Instance);
		EXPECT_EQ(Graph.FindInstance(DefaultObject->Child), Instance->Child);
		EXPECT_TRUE(Graph.AreReferencesEquivalent(DefaultObject->Child, Instance->Child));

		Durin::FProperty* ChildProperty = Class->FindPropertyByName(Durin::FName("Child"), Durin::EPropertyScope::DeclaredOnly);
		ASSERT_NE(ChildProperty, nullptr);
		EXPECT_EQ(
			Durin::CompareObjectPropertyToClassDefault(ChildProperty, Instance, 0, Graph),
			Durin::EPropertyIdentityResult::Identical
		);
		auto* ClassSpecificProperty = static_cast<Durin::FStructProperty*>(
			Class->FindPropertyByName(Durin::FName("ClassSpecific"), Durin::EPropertyScope::DeclaredOnly));
		ASSERT_NE(ClassSpecificProperty, nullptr);
		EXPECT_EQ(
			Durin::CompareObjectPropertyToClassDefault(ClassSpecificProperty, Instance, 0, Graph),
			Durin::EPropertyIdentityResult::Identical
		);
		EXPECT_EQ(
			Durin::CompareStructPropertyToTypeDefault(ClassSpecificProperty, Instance, 0),
			Durin::EPropertyIdentityResult::Different
		);
		Durin::DObject* OriginalChild = Instance->Child;
		Instance->Child = Durin::NewObject<DLifecycleTestObject>(Instance, Durin::FName("ExternalChild"));
		EXPECT_EQ(
			Durin::CompareObjectPropertyToClassDefault(ChildProperty, Instance, 0, Graph),
			Durin::EPropertyIdentityResult::Different
		);
		Instance->Child = OriginalChild;
		auto* ExtraChild = Durin::NewObject<DLifecycleTestObject>(
			Instance, Durin::FName("AllowedExtraChild"));
		EXPECT_TRUE(Graph.Build(DefaultObject, Instance, &GraphDiagnostic));

		auto* RebuiltChild = Durin::NewObject<DLifecycleTestObject>(
			Instance, Durin::FName("StableChild"));
		ASSERT_EQ(RebuiltChild, OriginalChild);
		EXPECT_TRUE(Graph.Build(DefaultObject, Instance, &GraphDiagnostic));

		OriginalChild->SetOuterPrivate(Durin::GetTransientPackage());
		EXPECT_FALSE(Graph.Build(DefaultObject, Instance, &GraphDiagnostic));
		EXPECT_EQ(GraphDiagnostic.Reason, Durin::EDefaultObjectGraphFailureReason::MissingInstanceNode);
		auto* WrongClassChild = Durin::NewObject<Durin::DObject>(
			Instance, Durin::FName("StableChild"));
		EXPECT_FALSE(Graph.Build(DefaultObject, Instance, &GraphDiagnostic));
		EXPECT_EQ(GraphDiagnostic.Reason, Durin::EDefaultObjectGraphFailureReason::ClassMismatch);
		Instance->Child = WrongClassChild;
		const auto Failed = Durin::DuplicateObject(Instance, Durin::GetTransientPackage(), Durin::FName("WrongClassCopy"));
		ASSERT_FALSE(Failed.has_value());
		EXPECT_EQ(Failed.error().Code, Durin::EObjectGraphError::Construction);
		Instance->Child = OriginalChild;
		ASSERT_TRUE(WrongClassChild->Rename("RetiredWrongClassChild"));
		Durin::MarkAsGarbage(WrongClassChild);
		OriginalChild->SetOuterPrivate(Instance);
		EXPECT_EQ(OriginalChild->GetOuter(), Instance);
		EXPECT_FALSE(Graph.Build(Instance, DefaultObject, &GraphDiagnostic));
		EXPECT_EQ(GraphDiagnostic.Reason, Durin::EDefaultObjectGraphFailureReason::InvalidTemplateRoot);

		Durin::MarkAsGarbage(ExtraChild);
		Durin::MarkObjectHierarchyAsGarbage(Instance);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, DeltaPlanResumesOwnerDefaultsAfterDynamicSubtree)
	{
		const std::array Batch{DDefaultGraphOwnerForTest::StaticClass()};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		auto* Root = Durin::NewObject<DDefaultGraphOwnerForTest>();
		auto* Dynamic = Durin::NewObject<DDefaultGraphOwnerForTest>(Root, Durin::FName("Dynamic"));
		const std::array<Durin::DObject*, 4> Objects{Root, Dynamic, Dynamic->Child.Get(), Root->Child.Get()};
		Durin::FDefaultDeltaPlan Plan;
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(Objects, Durin::EDefaultDeltaMode::Enabled, Plan));
		ASSERT_EQ(Plan.Objects.size(), Objects.size());
		for (size_t Index = 0; Index < Objects.size(); ++Index)
			EXPECT_EQ(Plan.Objects[Index].Object, Objects[Index]);
		const auto* Default = static_cast<const DDefaultGraphOwnerForTest*>(Batch.front()->GetDefaultObject());
		EXPECT_EQ(Plan.Objects[2].ClassDefaultObject, Default->Child.Get());
		EXPECT_EQ(Plan.Objects[3].ClassDefaultObject, Default->Child.Get());
		Durin::MarkObjectHierarchyAsGarbage(Root);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, DefaultDeltaPlanCanonicalizesReflectedAndNativeClassDifferences)
	{
		Durin::DClass* Class = DDefaultGraphOwnerForTest::StaticClass();
		const std::array Batch{Class};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		auto* Instance = Durin::NewObject<DDefaultGraphOwnerForTest>();
		Instance->bReverseNativeOrder = true;

		Durin::FDefaultDeltaPlan DefaultPlan;
		Durin::FDefaultDeltaDiagnostic Diagnostic;
		const std::array<Durin::DObject*, 2> SelectedObjects{Instance, Instance->Child.Get()};
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, DefaultPlan, &Diagnostic))
			<< "reason=" << static_cast<int>(Diagnostic.Reason)
			<< " path=" << Diagnostic.LogicalPath;
		ASSERT_EQ(DefaultPlan.Objects.size(), 2u);
		// Native object fields have no reflected copy contract and stay complete.
		EXPECT_EQ(DefaultPlan.EmittedFieldCount, 5u);
		EXPECT_GT(DefaultPlan.OmittedFieldCount, 0u);

		Instance->Blob.assign(Durin::DefaultDeltaMaxFields + 1, std::byte{0x5a});
		Durin::FDefaultDeltaPlan BlobPlan;
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, BlobPlan, &Diagnostic))
			<< "reason=" << static_cast<int>(Diagnostic.Reason)
			<< " path=" << Diagnostic.LogicalPath;
		const auto BlobRoot = std::ranges::find_if(BlobPlan.Objects,
			[&](const Durin::FDefaultDeltaObjectPlan& Object) { return Object.Object == Instance; });
		ASSERT_NE(BlobRoot, BlobPlan.Objects.end());
		const auto BlobField = std::ranges::find_if(BlobRoot->Fields,
			[](const Durin::FDefaultDeltaFieldPlan& Field) {
				return Field.Descriptor.Name == Durin::FName("Blob");
			});
		ASSERT_NE(BlobField, BlobRoot->Fields.end());
		ASSERT_NE(BlobField->Value, nullptr);
		EXPECT_EQ(BlobField->Value->LogicalType.Kind,
			Durin::FArchiveLogicalTypeDescriptor::EKind::Bytes);
		EXPECT_EQ(BlobField->Value->ByteValue.size(), Instance->Blob.size() + sizeof(uint64));
		Durin::FProperty* ReflectedBlob = Instance->GetClass()->FindPropertyByName(
			Durin::FName("Blob"), Durin::EPropertyScope::IncludeInherited);
		ASSERT_NE(ReflectedBlob, nullptr);
		Durin::FPropertyValueSnapshot BlobSnapshot;
		ASSERT_TRUE(Durin::CapturePropertyValue(ReflectedBlob, Instance, 0, BlobSnapshot));
		Instance->Blob.clear();
		ASSERT_TRUE(Durin::RestorePropertyValue(ReflectedBlob, Instance, 0, BlobSnapshot));
		ASSERT_EQ(Instance->Blob.size(), Durin::DefaultDeltaMaxFields + 1);
		EXPECT_EQ(Instance->Blob.front(), std::byte{0x5a});
		Instance->Blob.clear();

		Instance->ClassSpecific = Durin::FVector3(0.0);
		Instance->Fixed[1] = 17;
		Instance->NativeSecond = 11;
		Instance->SignedEnum = -1;
		const Durin::FVector3 BeforeStruct = Instance->ClassSpecific;
		const int32 BeforeFixed = Instance->Fixed[1];
		Durin::FDefaultDeltaPlan ChangedPlan;
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, ChangedPlan, &Diagnostic))
			<< "reason=" << static_cast<int>(Diagnostic.Reason)
			<< " path=" << Diagnostic.LogicalPath;
		EXPECT_EQ(Instance->ClassSpecific, BeforeStruct);
		EXPECT_EQ(Instance->Fixed[1], BeforeFixed);

		const auto ChangedRootIt = std::ranges::find_if(ChangedPlan.Objects,
			[&](const Durin::FDefaultDeltaObjectPlan& Object) { return Object.Object == Instance; });
		ASSERT_NE(ChangedRootIt, ChangedPlan.Objects.end());
		const auto& Root = *ChangedRootIt;
		auto FindField = [&](std::string_view Name) -> const Durin::FDefaultDeltaFieldPlan* {
			auto It = std::ranges::find_if(Root.Fields, [&](const Durin::FDefaultDeltaFieldPlan& Field) {
				return Field.Descriptor.Name.ToString() == Name;
			});
			return It == Root.Fields.end() ? nullptr : &*It;
		};
		const auto* SignedEnum = FindField("SignedEnum");
		ASSERT_NE(SignedEnum, nullptr);
		ASSERT_EQ(SignedEnum->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		ASSERT_NE(SignedEnum->Value, nullptr);
		EXPECT_EQ(SignedEnum->Value->SignedValue, -1);
		const auto* Child = FindField("Child");
		const auto* ClassSpecific = FindField("ClassSpecific");
		const auto* Fixed = FindField("Fixed");
		const auto* ExactFloat = FindField("ExactFloat");
		const auto* NativeFirst = FindField("NativeFirst");
		const auto* NativeSecond = FindField("NativeSecond");
		ASSERT_NE(Child, nullptr);
		ASSERT_NE(ClassSpecific, nullptr);
		ASSERT_NE(Fixed, nullptr);
		ASSERT_NE(ExactFloat, nullptr);
		ASSERT_NE(NativeFirst, nullptr);
		ASSERT_NE(NativeSecond, nullptr);
		EXPECT_EQ(Child->Disposition, Durin::EDefaultDeltaDisposition::Omitted);
		EXPECT_EQ(NativeFirst->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		EXPECT_EQ(NativeFirst->Baseline, Durin::EDefaultDeltaBaselineKind::None);
		EXPECT_EQ(ExactFloat->Disposition, Durin::EDefaultDeltaDisposition::Omitted);
		EXPECT_EQ(NativeSecond->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		ASSERT_EQ(ClassSpecific->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		ASSERT_NE(ClassSpecific->Value, nullptr);
		EXPECT_EQ(ClassSpecific->Baseline, Durin::EDefaultDeltaBaselineKind::ClassDefault);
		EXPECT_EQ(ClassSpecific->Value->Fields.size(), 3u);
		EXPECT_TRUE(std::ranges::all_of(ClassSpecific->Value->Fields,
			[](const Durin::FDefaultDeltaFieldPlan& Field) {
				return Field.Baseline == Durin::EDefaultDeltaBaselineKind::ClassDefault
					&& Field.Disposition == Durin::EDefaultDeltaDisposition::Emitted;
			}));
		ASSERT_EQ(Fixed->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		ASSERT_NE(Fixed->Value, nullptr);
		EXPECT_EQ(Fixed->Value->Elements.size(), 2u);

		Instance->ClassSpecific = Durin::FVector3(-0.0, 0.0, 0.0);
		Durin::FDefaultDeltaPlan SignedZeroPlan;
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, SignedZeroPlan, &Diagnostic));
		const auto SignedZeroRoot = std::ranges::find_if(SignedZeroPlan.Objects,
			[&](const Durin::FDefaultDeltaObjectPlan& Object) { return Object.Object == Instance; });
		ASSERT_NE(SignedZeroRoot, SignedZeroPlan.Objects.end());
		const auto SignedZeroStruct = std::ranges::find_if(SignedZeroRoot->Fields,
			[](const Durin::FDefaultDeltaFieldPlan& Field) {
				return Field.Descriptor.Name == Durin::FName("ClassSpecific");
			});
		ASSERT_NE(SignedZeroStruct, SignedZeroRoot->Fields.end());
		ASSERT_NE(SignedZeroStruct->Value, nullptr);
		ASSERT_EQ(SignedZeroStruct->Value->Fields.size(), 3u);
		EXPECT_EQ(SignedZeroStruct->Value->Fields[0].Disposition,
			Durin::EDefaultDeltaDisposition::Emitted);
		EXPECT_EQ(SignedZeroStruct->Value->Fields[1].Disposition,
			Durin::EDefaultDeltaDisposition::Emitted);
		EXPECT_EQ(SignedZeroStruct->Value->Fields[2].Disposition,
			Durin::EDefaultDeltaDisposition::Emitted);

		Instance->ExactFloat = std::bit_cast<double>(uint64{0x7FF8000000000043ull});
		Durin::FDefaultDeltaPlan NaNPlan;
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, NaNPlan, &Diagnostic));
		const auto RootIt = std::ranges::find_if(NaNPlan.Objects,
			[&](const Durin::FDefaultDeltaObjectPlan& Object) { return Object.Object == Instance; });
		ASSERT_NE(RootIt, NaNPlan.Objects.end());
		const auto NaNField = std::ranges::find_if(RootIt->Fields,
			[](const Durin::FDefaultDeltaFieldPlan& Field) {
				return Field.Descriptor.Name == Durin::FName("ExactFloat");
			});
		ASSERT_NE(NaNField, RootIt->Fields.end());
		EXPECT_EQ(NaNField->Disposition, Durin::EDefaultDeltaDisposition::Emitted);

		Instance->bEmitLateField = true;
		Durin::FDefaultDeltaPlan FailedPlan = NaNPlan;
		EXPECT_FALSE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, FailedPlan, &Diagnostic));
		EXPECT_EQ(Diagnostic.Reason, Durin::EDefaultDeltaFailureReason::ManifestMismatch);
		EXPECT_TRUE(FailedPlan.Objects.empty());
		Instance->bEmitLateField = false;
		Instance->bEmitDeepField = true;
		EXPECT_FALSE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, FailedPlan, &Diagnostic));
		EXPECT_EQ(Diagnostic.Reason, Durin::EDefaultDeltaFailureReason::DepthLimit);
		EXPECT_TRUE(FailedPlan.Objects.empty());
		Instance->bEmitDeepField = false;
		Instance->bEmitOversizedArray = true;
		EXPECT_FALSE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, FailedPlan, &Diagnostic));
		EXPECT_EQ(Diagnostic.Reason, Durin::EDefaultDeltaFailureReason::ArchiveFailure);
		EXPECT_TRUE(FailedPlan.Objects.empty());
		Instance->bEmitOversizedArray = false;
		Instance->NativeOnlyStructValue = 4;
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, FailedPlan, &Diagnostic));
		const auto NativeRoot = std::ranges::find(FailedPlan.Objects, Instance,
			&Durin::FDefaultDeltaObjectPlan::Object);
		ASSERT_NE(NativeRoot, FailedPlan.Objects.end());
		for (const auto& Field : NativeRoot->Fields)
			if (Field.Descriptor.Name == Durin::FName("NativeOnlyStruct"))
			{
				ASSERT_NE(Field.Value, nullptr);
				EXPECT_EQ(Field.Value->Baseline, Durin::EDefaultDeltaBaselineKind::None);
				EXPECT_EQ(Field.Disposition, Durin::EDefaultDeltaDisposition::Emitted);
			}

		Durin::MarkObjectHierarchyAsGarbage(Instance);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, DefaultDeltaPlanUsesAuthoritativeStructIdentity)
	{
		Durin::DClass* Class = DAuthoritativeDeltaOwnerForTest::StaticClass();
		const std::array Batch{Class};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		auto* Instance = Durin::NewObject<DAuthoritativeDeltaOwnerForTest>();
		Instance->Value.Value = "DEFAULT";
		Durin::FDefaultDeltaPlan Plan;
		Durin::FDefaultDeltaDiagnostic Diagnostic;
		const std::array<Durin::DObject*, 1> SelectedObjects{Instance};
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic))
			<< "reason=" << static_cast<int>(Diagnostic.Reason)
			<< " path=" << Diagnostic.LogicalPath;
		ASSERT_EQ(Plan.Objects.size(), 1u);
		ASSERT_EQ(Plan.Objects[0].Fields.size(), 1u);
		EXPECT_EQ(Plan.Objects[0].Fields[0].Disposition,
			Durin::EDefaultDeltaDisposition::Omitted);

		Instance->Value.Value = "different";
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic))
			<< "reason=" << static_cast<int>(Diagnostic.Reason)
			<< " path=" << Diagnostic.LogicalPath;
		ASSERT_EQ(Plan.Objects[0].Fields[0].Disposition,
			Durin::EDefaultDeltaDisposition::Emitted);
		ASSERT_NE(Plan.Objects[0].Fields[0].Value, nullptr);
		ASSERT_EQ(Plan.Objects[0].Fields[0].Value->Fields.size(), 1u);
		EXPECT_EQ(Plan.Objects[0].Fields[0].Value->Fields[0].Disposition,
			Durin::EDefaultDeltaDisposition::Emitted);

		Durin::MarkAsGarbage(Instance);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, SerializedPropertyChainBalancesNativeContainersAndInvalidatesViews)
	{
		using namespace Durin;
		FPropertyVisitorPath Escaped;
		FAuthoredOverridePath Durable;
		{
			FByteBuffer Bytes;
			FObjectMemoryWriter Archive(Bytes);
			const auto& Chain = Archive.GetSerializedPropertyChain();
			EXPECT_TRUE(Chain.GetSegments().empty());
			{
				auto Field = Archive.EnterField({.DeclaringType = FName("Tests::Native"), .Name = FName("Map")});
				const FByteBuffer Key{std::byte{7}};
				Archive.NotifyCanonicalMapKey(0, Key);
				{
					auto KeyScope = Archive.EnterMapKey(0);
					EXPECT_EQ(Chain.GetVisitorPath().ToDurablePath().error(), EAuthoredOverrideFailureReason::InvalidToken);
				}
				{
					auto Value = Archive.EnterMapValue(0);
					auto Array = Archive.EnterArrayElement(3);
					auto Fixed = Archive.EnterFixedArrayElement(1);
					auto Nested = Archive.EnterField({.DeclaringType = FName("Tests::Value"), .Name = FName("Count")});
					auto View = Chain.GetVisitorPath();
					ASSERT_TRUE(View.IsValid());
					const auto Path = View.ToDurablePath();
					ASSERT_TRUE(Path);
					Durable = *Path;
					ASSERT_EQ(Durable.size(), 5u);
					EXPECT_EQ(Durable.front().DeclaringType, FName("Tests::Native"));
					EXPECT_EQ(Durable.back().FieldName, FName("Count"));
					EXPECT_EQ(Durable[1].MapKeyToken, Key);
					EXPECT_EQ(Durable[2].Index, 3u);
					Escaped = View;
				}
				EXPECT_FALSE(Escaped.IsValid());
				EXPECT_EQ(Chain.GetSegments().size(), 1u);
			}
			EXPECT_TRUE(Chain.GetSegments().empty());
			Escaped = Chain.GetVisitorPath();
			EXPECT_TRUE(Escaped.IsValid());
		}
		EXPECT_FALSE(Escaped.IsValid());
		EXPECT_EQ(Escaped.ToDurablePath().error(), EAuthoredOverrideFailureReason::StaleTraversal);
		EXPECT_EQ(Durable.back().FieldName, FName("Count"));
	}

	TEST(FCoreDObjectReflectionTests, OverrideManagerReportsStructuralAncestorsAndInheritedReplacement)
	{
		using namespace Durin;
		auto* Instance = NewObject<DDefaultGraphOwnerForTest>();
		const FAuthoredOverridePath Parent{FAuthoredOverridePathToken::Field(
			Instance->GetClass()->GetQualifiedName(), FName("ClassSpecific"))};
		auto Child = Parent;
		Child.push_back(FAuthoredOverridePathToken::Field(FName("Durin::FVector3"), FName("x")));
		EXPECT_EQ(FOverridableManager::GetOverriddenProperties(*Instance), nullptr);
		ASSERT_TRUE(FOverridableManager::OverrideProperty(*Instance, Child));
		auto Structural = FOverridableManager::GetOverriddenPropertyOperation(*Instance, Parent);
		ASSERT_TRUE(Structural);
		EXPECT_EQ(Structural->Operation, EOverriddenPropertyOperation::None);
		EXPECT_TRUE(Structural->bHasOverriddenDescendants);
		EXPECT_FALSE(Structural->bInherited);
		const auto Snapshot = FOverridableManager::GetOverriddenProperties(*Instance);
		ASSERT_TRUE(Snapshot);
		ASSERT_TRUE(FOverridableManager::OverrideProperty(*Instance, Parent));
		auto Effective = FOverridableManager::GetOverriddenPropertyOperation(*Instance, Child);
		ASSERT_TRUE(Effective);
		EXPECT_EQ(Effective->Operation, EOverriddenPropertyOperation::Replace);
		EXPECT_TRUE(Effective->bInherited);
		EXPECT_EQ(Effective->ReplacementDepth, 1u);
		EXPECT_EQ(Effective->Provenance, EAuthoredOverrideProvenance::Forced);
		EXPECT_FALSE(FOverridableManager::ClearOverriddenProperty(*Instance, Child));
		EXPECT_EQ(Snapshot->GetOverriddenPropertyOperation(Parent).Operation, EOverriddenPropertyOperation::None);
		EXPECT_EQ(Snapshot->GetEntries().front().Path.size(), 2u);
		FAuthoredOverridePath Invalid = Child;
		Invalid.back().FieldName = FName("Missing");
		const auto Rejected = FOverridableManager::GetOverriddenPropertyOperation(*Instance, Invalid);
		ASSERT_FALSE(Rejected);
		EXPECT_EQ(Rejected.error().Reason, EAuthoredOverrideFailureReason::FieldNotFound);
		FPropertyVisitorPath Stale;
		const auto StaleQuery = FOverridableManager::GetOverriddenPropertyOperation(*Instance, Stale);
		ASSERT_FALSE(StaleQuery);
		EXPECT_EQ(StaleQuery.error().Reason, EAuthoredOverrideFailureReason::StaleTraversal);
		FOverridableManager::ResetOverriddenProperties(*Instance);
		EXPECT_EQ(FOverridableManager::GetOverriddenProperties(*Instance), nullptr);
		EXPECT_EQ(Snapshot->GetEntries().size(), 1u);
		MarkObjectHierarchyAsGarbage(Instance);
	}

	TEST(FCoreDObjectReflectionTests, OverriddenPropertySetIsCanonicalTransactionalAndCopied)
	{
		Durin::DClass* Class = DDefaultGraphOwnerForTest::StaticClass();
		const std::array Batch{Class};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		auto* Instance = Durin::NewObject<DDefaultGraphOwnerForTest>();
		ASSERT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Instance));

		const Durin::FName Owner = Class->GetQualifiedName();
		const Durin::FName Vector = Durin::Z_Construct_DStruct_FVector3()->GetQualifiedName();
		const Durin::FAuthoredOverridePath StructPath{
			Durin::FAuthoredOverridePathToken::Field(Owner, Durin::FName("ClassSpecific"))};
		Durin::FAuthoredOverridePath NestedPath = StructPath;
		NestedPath.push_back(Durin::FAuthoredOverridePathToken::Field(Vector, Durin::FName("x")));
		const Durin::FAuthoredOverridePath FixedPath{
			Durin::FAuthoredOverridePathToken::Field(Owner, Durin::FName("Fixed")),
			Durin::FAuthoredOverridePathToken::FixedArrayElement(1)};
		Durin::FAuthoredOverrideDiagnostic LedgerDiagnostic;
		ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Instance,
			NestedPath, Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));
		ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Instance,
			FixedPath, Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));
		EXPECT_TRUE(Durin::FOverridableManager::HasOverriddenProperties(*Instance));
		ASSERT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Instance).size(), 2u);

		Durin::FDefaultDeltaPlan Plan, Repeated;
		Durin::FDefaultDeltaDiagnostic Diagnostic;
		const std::array<Durin::DObject*, 2> SelectedObjects{Instance, Instance->Child.Get()};
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic));
		const auto EqualStruct = std::ranges::find_if(Plan.Objects.front().Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("ClassSpecific");
		});
		ASSERT_NE(EqualStruct, Plan.Objects.front().Fields.end());
		EXPECT_EQ(EqualStruct->Identity, Durin::EPropertyIdentityResult::Identical);
		EXPECT_EQ(EqualStruct->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		EXPECT_EQ(EqualStruct->Provenance, Durin::EDefaultDeltaProvenance::Explicit);

		Instance->ClassSpecific = Durin::FVector3(0.0, 0.0, 0.0);
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic));
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Repeated, &Diagnostic));
		EXPECT_TRUE(Durin::AreDefaultDeltaPlansEquivalent(Plan, Repeated));
		const auto& Fields = Plan.Objects.front().Fields;
		const auto StructIt = std::ranges::find_if(Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("ClassSpecific");
		});
		const auto FixedIt = std::ranges::find_if(Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("Fixed");
		});
		ASSERT_NE(StructIt, Fields.end());
		ASSERT_NE(FixedIt, Fields.end());
		EXPECT_EQ(StructIt->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		ASSERT_NE(StructIt->Value, nullptr);
		const auto X = std::ranges::find_if(StructIt->Value->Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("x");
		});
		ASSERT_NE(X, StructIt->Value->Fields.end());
		EXPECT_EQ(X->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		EXPECT_EQ(X->Provenance, Durin::EDefaultDeltaProvenance::Forced);
		EXPECT_EQ(FixedIt->Provenance, Durin::EDefaultDeltaProvenance::Forced);

		const auto BeforeDuplicateFailure = Durin::FOverridableManager::GetOverriddenPropertyEntries(*Instance);
		const std::array DuplicateEntries{
			Durin::FAuthoredOverrideEntry{StructPath, Durin::EAuthoredOverrideProvenance::Forced},
			Durin::FAuthoredOverrideEntry{StructPath, Durin::EAuthoredOverrideProvenance::Forced}};
		EXPECT_FALSE(Durin::FOverridableManager::RestoreOverriddenPropertyOperation(*Instance, DuplicateEntries, &LedgerDiagnostic));
		EXPECT_EQ(LedgerDiagnostic.Reason, Durin::EAuthoredOverrideFailureReason::DuplicatePath);
		EXPECT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Instance).size(), BeforeDuplicateFailure.size());

		const Durin::FAuthoredOverridePath InvalidPath{
			Durin::FAuthoredOverridePathToken::Field(Owner, Durin::FName("Missing"))};
		EXPECT_FALSE(Durin::FOverridableManager::OverrideProperty(*Instance,
			InvalidPath, Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));
		EXPECT_EQ(LedgerDiagnostic.Reason, Durin::EAuthoredOverrideFailureReason::FieldNotFound);
		EXPECT_FALSE(Durin::FOverridableManager::OverrideProperty(*Instance, StructPath,
			static_cast<Durin::EAuthoredOverrideProvenance>(255), &LedgerDiagnostic));
		EXPECT_EQ(LedgerDiagnostic.Reason, Durin::EAuthoredOverrideFailureReason::InvalidProvenance);
		auto* DefaultObject = const_cast<Durin::DObject*>(Class->GetDefaultObject());
		ASSERT_NE(DefaultObject, nullptr);
		EXPECT_FALSE(Durin::FOverridableManager::OverrideProperty(*DefaultObject,
			StructPath, Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));
		EXPECT_EQ(LedgerDiagnostic.Reason, Durin::EAuthoredOverrideFailureReason::TemplateObject);
		Durin::FAuthoredOverridePath Excessive = StructPath;
		for (uint32 Index = 0; Index < Durin::DefaultDeltaMaxDepth; ++Index)
			Excessive.push_back(Durin::FAuthoredOverridePathToken::Field(Vector, Durin::FName("x")));
		EXPECT_FALSE(Durin::FOverridableManager::OverrideProperty(*Instance,
			Excessive, Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));
		EXPECT_EQ(LedgerDiagnostic.Reason, Durin::EAuthoredOverrideFailureReason::DepthLimit);
		ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Instance,
			StructPath, Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));
		EXPECT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Instance).size(), 2u);
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic));
		const auto ReplacedStruct = std::ranges::find_if(Plan.Objects.front().Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("ClassSpecific");
		});
		ASSERT_NE(ReplacedStruct, Plan.Objects.front().Fields.end());
		ASSERT_NE(ReplacedStruct->Value, nullptr);
		EXPECT_EQ(ReplacedStruct->Provenance, Durin::EDefaultDeltaProvenance::Forced);
		EXPECT_TRUE(std::ranges::all_of(ReplacedStruct->Value->Fields, [](const auto& Field) {
			return Field.Disposition == Durin::EDefaultDeltaDisposition::Emitted
				&& Field.Provenance == Durin::EDefaultDeltaProvenance::Explicit;
		}));
		EXPECT_TRUE(Durin::FOverridableManager::ClearOverriddenProperty(*Instance, StructPath));
		EXPECT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Instance).size(), 1u);
		ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Instance, NestedPath, Durin::EAuthoredOverrideProvenance::Forced));

		Instance->bEmitOptionalField = true;
		const Durin::FAuthoredOverridePath RemovedNativePath{
			Durin::FAuthoredOverridePathToken::Field(
				Durin::FName("Tests::DDefaultGraphOwnerForTest"), Durin::FName("OptionalField"))};
		ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Instance, RemovedNativePath,
			Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));
		Instance->bEmitOptionalField = false;
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic));
		auto* NewOuter = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectDuplicationParameters PlayParams{
			.SourceObject = Instance, .DestOuter = NewOuter, .DestName = "PlayOverrideCopy", .DuplicateMode = Durin::EDuplicateMode::PIE};
		const auto StalePlayCopy = Durin::StaticDuplicateObjectEx(PlayParams);
		ASSERT_FALSE(StalePlayCopy);
		ASSERT_TRUE(StalePlayCopy.error().OverrideCause);
		EXPECT_EQ(StalePlayCopy.error().OverrideCause->Reason, Durin::EAuthoredOverrideFailureReason::FieldNotFound);
		EXPECT_TRUE(Durin::FOverridableManager::ClearOverriddenProperty(*Instance, RemovedNativePath));

		const auto PlayCopy = Durin::StaticDuplicateObjectEx(PlayParams);
		ASSERT_TRUE(PlayCopy);
		EXPECT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(**PlayCopy).size(), 2u);
		EXPECT_TRUE(Durin::FOverridableManager::ClearOverriddenProperty(**PlayCopy, NestedPath));
		EXPECT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Instance).size(), 2u);
		const DDefaultGraphOwnerForTest* ConstInstance = Instance;
		auto* Duplicate = Durin::DuplicateObject(ConstInstance, NewOuter).value();
		ASSERT_NE(Duplicate, nullptr);
		EXPECT_EQ(Duplicate->GetFName(), Instance->GetFName());
		EXPECT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Duplicate).size(), 2u);
		std::atomic<bool> WorkerReadsSucceeded = true;
		std::thread Worker([&] {
			for (int Iteration = 0; Iteration < 256; ++Iteration)
				if (Durin::FOverridableManager::GetOverriddenPropertyEntries(*Duplicate).size() != 2u) WorkerReadsSucceeded = false;
		});
		Worker.join();
		EXPECT_TRUE(WorkerReadsSucceeded.load());

		EXPECT_EQ(Durin::FOverridableManager::ClearOverriddenPropertySubtree(*Instance, StructPath), 1u);
		EXPECT_FALSE(Durin::FOverridableManager::ClearOverriddenProperty(*Instance, StructPath));
		Durin::FOverridableManager::ResetOverriddenProperties(*Instance);
		EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Instance));
		EXPECT_TRUE(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Instance).empty());

		Durin::MarkObjectHierarchyAsGarbage(Instance);
		Durin::MarkObjectHierarchyAsGarbage(NewOuter);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, AuthoredOverridesReplaceContainersAcrossStructuralEdits)
	{
		Durin::DClass* Class = DOverrideContainerOwnerForTest::StaticClass();
		const std::array ClassBatch{Class};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(ClassBatch));
		auto* Instance = Durin::NewObject<DOverrideContainerOwnerForTest>();

		const Durin::FName Owner = Class->GetQualifiedName();
		Durin::FAuthoredOverridePath ArrayPath{
			Durin::FAuthoredOverridePathToken::Field(Owner, Durin::FName("Values")),
			Durin::FAuthoredOverridePathToken::ArrayElement(0)};
		auto* MapProperty = static_cast<Durin::FMapProperty*>(Class->FindPropertyByName("Lookup"));
		ASSERT_NE(MapProperty, nullptr);
		std::string StableKey = "Stable";
		Durin::FByteBuffer StableToken;
		ASSERT_TRUE(Durin::BuildCanonicalMapKeyToken(
			MapProperty->GetKeyProp(), &StableKey, 0, StableToken));
		Durin::FAuthoredOverridePath MapPath{
			Durin::FAuthoredOverridePathToken::Field(Owner, Durin::FName("Lookup")),
			Durin::FAuthoredOverridePathToken::MapValue(StableToken)};
		Durin::FAuthoredOverrideDiagnostic LedgerDiagnostic;
		ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Instance,
			ArrayPath, Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic))
			<< "reason=" << static_cast<int>(LedgerDiagnostic.Reason)
			<< " path=" << LedgerDiagnostic.LogicalPath;
		ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Instance,
			MapPath, Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));

		Durin::FDefaultDeltaPlan Plan;
		Durin::FDefaultDeltaDiagnostic Diagnostic;
		const std::array<Durin::DObject*, 1> SelectedObjects{Instance};
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic));
		const auto& Fields = Plan.Objects.front().Fields;
		const auto Array = std::ranges::find_if(Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("Values");
		});
		const auto Map = std::ranges::find_if(Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("Lookup");
		});
		ASSERT_NE(Array, Fields.end());
		ASSERT_NE(Map, Fields.end());
		ASSERT_NE(Array->Value, nullptr);
		ASSERT_EQ(Array->Value->Elements.size(), 1u);
		EXPECT_EQ(Array->Value->Elements[0]->Provenance, Durin::EDefaultDeltaProvenance::Explicit);
		ASSERT_NE(Map->Value, nullptr);
		ASSERT_EQ(Map->Value->Elements.size(), 2u);
		EXPECT_EQ(Map->Value->Elements[1]->Provenance, Durin::EDefaultDeltaProvenance::Explicit);

		Instance->Lookup.emplace("Earlier", 0);
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic));
		const auto ReorderedMap = std::ranges::find_if(Plan.Objects.front().Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("Lookup");
		});
		ASSERT_NE(ReorderedMap, Plan.Objects.front().Fields.end());
		ASSERT_NE(ReorderedMap->Value, nullptr);
		const auto StableValue = std::ranges::find_if(ReorderedMap->Value->Elements,
			[&](const auto& Element) {
				return Element && Element->CanonicalMapKeyToken == StableToken
					&& Element->LogicalType.Kind == Durin::FArchiveLogicalTypeDescriptor::EKind::Scalar;
			});
		ASSERT_NE(StableValue, ReorderedMap->Value->Elements.end());
		EXPECT_EQ((*StableValue)->Provenance, Durin::EDefaultDeltaProvenance::Explicit);

		Instance->Values.clear();
		Instance->Lookup.erase("Stable");
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic));
		const auto StaleArray = std::ranges::find_if(Plan.Objects.front().Fields, [](const auto& Field) {
			return Field.Descriptor.Name == Durin::FName("Values");
		});
		ASSERT_NE(StaleArray, Plan.Objects.front().Fields.end());
		EXPECT_EQ(StaleArray->Disposition, Durin::EDefaultDeltaDisposition::Emitted);
		EXPECT_EQ(StaleArray->Provenance, Durin::EDefaultDeltaProvenance::Forced);
		const auto Replacements = Durin::FOverridableManager::GetOverriddenPropertyEntries(*Instance);
		ASSERT_EQ(Replacements.size(), 2u);
		EXPECT_TRUE(std::ranges::all_of(Replacements, [](const auto& Entry) { return Entry.Path.size() == 1; }));
		EXPECT_TRUE(Durin::FOverridableManager::ClearOverriddenProperty(*Instance, ArrayPath));
		EXPECT_EQ(Durin::FOverridableManager::ClearOverriddenPropertySubtree(*Instance, MapPath), 1u);
		EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Instance));

		Durin::DClass* NativeClass = DDefaultGraphOwnerForTest::StaticClass();
		const std::array NativeBatch{NativeClass};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(NativeBatch));
		auto* Native = Durin::NewObject<DDefaultGraphOwnerForTest>();
		const Durin::FAuthoredOverridePath UnavailableMapPath{
			Durin::FAuthoredOverridePathToken::Field(
				Durin::FName("Tests::DDefaultGraphOwnerForTest"), Durin::FName("NativeMap")),
			Durin::FAuthoredOverridePathToken::MapValue(
				{std::byte{1}, std::byte{2}, std::byte{3}})};
		EXPECT_FALSE(Durin::FOverridableManager::OverrideProperty(*Native, UnavailableMapPath,
			Durin::EAuthoredOverrideProvenance::Forced, &LedgerDiagnostic));
		EXPECT_EQ(LedgerDiagnostic.Reason, Durin::EAuthoredOverrideFailureReason::MapKeyUnavailable);

		Durin::MarkAsGarbage(Instance);
		Durin::MarkObjectHierarchyAsGarbage(Native);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, NoDeltaEmitsCompleteGraphWithoutManufacturingOverrides)
	{
		Durin::DClass* Class = DDefaultGraphOwnerForTest::StaticClass();
		const std::array Batch{Class};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		auto* Instance = Durin::NewObject<DDefaultGraphOwnerForTest>();
		Instance->NativeOnlyStructValue = 99;
		Durin::FDefaultDeltaPlan Plan;
		Durin::FDefaultDeltaDiagnostic Diagnostic;
		const std::array<Durin::DObject*, 2> SelectedObjects{Instance, Instance->Child.Get()};
		ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::NoDelta, Plan, &Diagnostic));
		EXPECT_EQ(Plan.Mode, Durin::EDefaultDeltaMode::NoDelta);
		EXPECT_EQ(Plan.Objects.size(), 2u);
		EXPECT_EQ(Plan.OmittedFieldCount, 0u);
		EXPECT_EQ(Plan.FieldCount, Plan.EmittedFieldCount);
		std::function<void(const Durin::FDefaultDeltaNode&)> ExpectCompleteNode;
		ExpectCompleteNode = [&](const Durin::FDefaultDeltaNode& Node) {
			EXPECT_EQ(Node.Baseline, Durin::EDefaultDeltaBaselineKind::None);
			EXPECT_EQ(Node.Disposition, Durin::EDefaultDeltaDisposition::Emitted);
			EXPECT_EQ(Node.Provenance, Durin::EDefaultDeltaProvenance::Explicit);
			EXPECT_EQ(Node.SourceValue, nullptr);
			EXPECT_EQ(Node.SourceStruct, nullptr);
			for (const auto& Field : Node.Fields)
			{
				EXPECT_EQ(Field.Baseline, Durin::EDefaultDeltaBaselineKind::None);
				EXPECT_EQ(Field.Disposition, Durin::EDefaultDeltaDisposition::Emitted);
				EXPECT_EQ(Field.Provenance, Durin::EDefaultDeltaProvenance::Explicit);
				ASSERT_NE(Field.Value, nullptr);
				ExpectCompleteNode(*Field.Value);
			}
			for (const auto& Element : Node.Elements)
			{
				ASSERT_NE(Element, nullptr);
				ExpectCompleteNode(*Element);
			}
		};
		for (const auto& Object : Plan.Objects)
		{
			EXPECT_EQ(Object.ClassDefaultObject, nullptr);
			for (const auto& Field : Object.Fields)
			{
				EXPECT_EQ(Field.Provenance, Durin::EDefaultDeltaProvenance::Explicit);
				ASSERT_NE(Field.Value, nullptr);
				ExpectCompleteNode(*Field.Value);
			}
		}
		EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Instance));

		Instance->bEmitLateField = true;
		EXPECT_FALSE(Durin::BuildDefaultDeltaPlan(
			SelectedObjects, Durin::EDefaultDeltaMode::NoDelta, Plan, &Diagnostic));
		EXPECT_EQ(Diagnostic.Reason, Durin::EDefaultDeltaFailureReason::ManifestMismatch);
		EXPECT_TRUE(Plan.Objects.empty());

		Durin::MarkObjectHierarchyAsGarbage(Instance);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, ClassDefaultMatchesReflectedAndNativeArchiveDefaults)
	{
		Durin::DClass* Class = DLifecycleReferenceOwnerForTest::StaticClass();
		const std::array Batch{Class};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		const auto* DefaultObject = static_cast<const DLifecycleReferenceOwnerForTest*>(
			Class->GetDefaultObject());
		auto* Instance = Durin::NewObject<DLifecycleReferenceOwnerForTest>();
		ASSERT_NE(DefaultObject, nullptr);
		ASSERT_NE(Instance, nullptr);

		Class->ForEachProperty([&](Durin::FProperty* Property) {
			if (Property->HasAnyPropertyFlags(Durin::EPropertyFlags::Transient)) return;
			for (uint32 Index = 0; Index < Property->GetArrayDim(); ++Index)
			{
				EXPECT_TRUE(Durin::ArePropertyValuesIdentical(
					Property, DefaultObject, Index, Instance, Index))
					<< Property->NamePrivate.ToString();
			}
		}, Durin::EPropertyScope::IncludeInherited);
		EXPECT_EQ(DefaultObject->NativeScalar, Instance->NativeScalar);
		EXPECT_EQ(DefaultObject->NativeStruct.Value, Instance->NativeStruct.Value);
		EXPECT_EQ(DefaultObject->NativeStruct.Label, Instance->NativeStruct.Label);
		EXPECT_EQ(DefaultObject->NativeValues, Instance->NativeValues);
		EXPECT_EQ(DefaultObject->SerializedNativeReference, Instance->SerializedNativeReference);

		Durin::MarkAsGarbage(Instance);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, ClassDefaultBatchIgnoresInputRegistrationOrder)
	{
		auto MakeClass = [](const char* Name, Durin::DClass* SuperClass) {
			auto* Class = new Durin::DClass(
				Durin::EC_StaticConstructor,
				Durin::FName(Name),
				sizeof(DLifecycleTestObject),
				alignof(DLifecycleTestObject),
				Durin::EObjectFlags::NoFlags,
				Durin::EClassFlags::None,
				Durin::EClassCastFlags::DClass,
				&ConstructOrderedDefault);
			Class->SetSuperStructBase(SuperClass);
			Class->Register(Durin::DClass::StaticClass, "/Cpp/LateDefaultModuleForTest", Name);
			Durin::DObjectForceRegistration(Class);
			return Class;
		};

		Durin::DClass* BaseClass = MakeClass("DOrderedDefaultBaseForTest", Durin::DObject::StaticClass());
		Durin::DClass* DerivedClass = MakeClass("DOrderedDefaultDerivedForTest", BaseClass);
		GOrderedDefaultConstruction.clear();
		const std::array ReversedBatch{DerivedClass, BaseClass};
		ASSERT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(ReversedBatch));
		ASSERT_EQ(GOrderedDefaultConstruction.size(), 2u);
		EXPECT_EQ(GOrderedDefaultConstruction[0], "DOrderedDefaultBaseForTest");
		EXPECT_EQ(GOrderedDefaultConstruction[1], "DOrderedDefaultDerivedForTest");
		const Durin::DObject* BaseDefault = BaseClass->GetDefaultObject();
		const Durin::DObject* DerivedDefault = DerivedClass->GetDefaultObject();
		const Durin::FObjectKey BaseDefaultKey(BaseDefault);
		const Durin::FObjectKey DerivedDefaultKey(DerivedDefault);

		const std::array ForwardBatch{BaseClass, DerivedClass};
		EXPECT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(ForwardBatch));
		EXPECT_EQ(BaseClass->GetDefaultObject(), BaseDefault);
		EXPECT_EQ(DerivedClass->GetDefaultObject(), DerivedDefault);
		EXPECT_EQ(GOrderedDefaultConstruction.size(), 2u);

		auto* DeferredDefault = const_cast<DLifecycleTestObject*>(
			static_cast<const DLifecycleTestObject*>(BaseDefault));
		DeferredDefault->bReadyForFinishDestroy = false;
		EXPECT_EQ(Durin::GDObjectArray.FindObjectWithOuter(BaseClass, BaseDefault->GetFName(),
			Durin::EObjectQueryScope::LiveOnly), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.FindObjectWithOuter(BaseClass, BaseDefault->GetFName(),
			Durin::EObjectQueryScope::IncludeTemplates), BaseDefault);
		EXPECT_FALSE(std::ranges::contains(Durin::GDObjectArray.GetObjectHierarchy(
			BaseClass, Durin::EObjectQueryScope::LiveOnly), BaseDefault));
		EXPECT_TRUE(std::ranges::contains(Durin::GDObjectArray.GetObjectHierarchy(
			BaseClass, Durin::EObjectQueryScope::IncludeTemplates), BaseDefault));
		EXPECT_FALSE(Durin::ReleaseClassDefaultObjectsForModule(
			Durin::FName("LateDefaultModuleForTest")));
		EXPECT_EQ(BaseClass->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Uninitialized);
		EXPECT_EQ(DerivedClass->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Uninitialized);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(BaseDefaultKey), BaseDefault);
		// The derived default finishes first, but the whole batch keeps its storage.
		ASSERT_EQ(Durin::GDObjectArray.Resolve(DerivedDefaultKey), DerivedDefault);
		EXPECT_TRUE(DerivedDefault->HasAnyInternalFlags(Durin::EObjectInternalFlags::FinishDestroyed));
		DeferredDefault->bReadyForFinishDestroy = true;
		EXPECT_TRUE(Durin::ReleaseClassDefaultObjectsForModule(
			Durin::FName("LateDefaultModuleForTest")));
		EXPECT_EQ(Durin::GDObjectArray.Resolve(BaseDefaultKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(DerivedDefaultKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, DeferredRegistrationOwnsTemporaryNames)
	{

		auto* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor,
			Durin::FName("Durin::FTemporaryRegistrationTest"),
			Durin::FName("FTemporaryRegistrationTest"),
			1,
			1,
			Durin::EObjectFlags::NoFlags
		);
		{
			const std::string PackageName = "/Cpp/CoreDObjectTests";
			const std::string ObjectName = "Durin::FTemporaryRegistrationTest";
			Struct->Register(Durin::DStruct::StaticClass, PackageName.c_str(), ObjectName.c_str());
		}

		// Reuse freed small-string allocations before registration to expose borrowed buffers.
		const std::vector<std::string> AllocationChurn(64, std::string(64, 'x'));
		EXPECT_FALSE(AllocationChurn.empty());
		Durin::DObjectForceRegistration(Struct);

		EXPECT_EQ(Struct->GetName(), "Durin::FTemporaryRegistrationTest");
		ASSERT_NE(Struct->GetOuter(), nullptr);
		EXPECT_EQ(Struct->GetOuter()->GetName(), "/Cpp/CoreDObjectTests");
		Durin::MarkAsGarbage(Struct);
	}

	TEST(FCoreDObjectReflectionTests, NewObjectKeepsClassAndCastBehavior)
	{

		Durin::DObject* Object = Durin::NewObject<Durin::DObject>();

		ASSERT_NE(Object, nullptr);
		EXPECT_EQ(Object->GetClass(), Durin::DObject::StaticClass());
		EXPECT_TRUE(Object->IsA(Durin::DObject::StaticClass()));
		EXPECT_EQ(Durin::Cast<Durin::DObject>(Object), Object);
	}

	TEST(FCoreDObjectReflectionTests, AbstractClassesRetainHierarchyButRejectConstruction)
	{
		Durin::DClass AbstractClass(
			Durin::EC_StaticConstructor,
			Durin::FName("DAbstractObjectForTest"),
			sizeof(DLifecycleTestObject),
			alignof(DLifecycleTestObject),
			Durin::EObjectFlags::NoFlags,
			Durin::EClassFlags::Abstract,
			Durin::EClassCastFlags::DClass,
			(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DLifecycleTestObject>
		);
		AbstractClass.SetSuperStructBase(Durin::DObject::StaticClass());

		EXPECT_TRUE(AbstractClass.IsChildOf(Durin::DObject::StaticClass()));
		EXPECT_TRUE(AbstractClass.HasAnyClassFlags(Durin::EClassFlags::Abstract));
		const std::array Batch{&AbstractClass};
		EXPECT_TRUE(Durin::Private::CreateClassDefaultObjectsForBatch(Batch));
		EXPECT_EQ(AbstractClass.GetDefaultObjectState(), Durin::EClassDefaultObjectState::Ineligible);
		EXPECT_EQ(AbstractClass.GetDefaultObjectReason(), Durin::EClassDefaultObjectReason::Abstract);
		EXPECT_FALSE(Durin::CanConstructObjectOfClass(
			&AbstractClass, Durin::DObject::StaticClass()
		));
		EXPECT_EQ(Durin::NewObject(&AbstractClass, Durin::GetTransientPackage(), Durin::NAME_None), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ClassIndexTracksDerivedInstancesReconstructionAndCollection)
	{
		using namespace Durin;
		auto* Derived = DGCReferenceSchemaDerivedForTest::StaticClass();
		auto* Base = DGCReferenceSchemaBaseForTest::StaticClass();
		auto* Outer = GetTransientPackage();
		auto* First = NewObject<DGCReferenceSchemaDerivedForTest>(Outer, "ClassIndexFirst");
		auto* Last = NewObject<DGCReferenceSchemaDerivedForTest>(Outer, "ClassIndexLast");
		const auto CheckIndex = [](const DClass* Type, EObjectQueryScope Scope, bool IncludeDerived) {
			auto Expected = GDObjectArray.GetAll(Scope);
			std::erase_if(Expected, [&](auto* Object) {
				return (Scope != EObjectQueryScope::IncludeUnpublished && Object->IsPendingKill())
					|| (IncludeDerived ? !Object->IsA(Type) : Object->GetClass() != Type);
			});
			EXPECT_TRUE(std::ranges::is_permutation(GDObjectArray.GetObjectsOfClass(Type, Scope, IncludeDerived), Expected));
		};
		CheckIndex(Base, EObjectQueryScope::LiveOnly, false);
		CheckIndex(Base, EObjectQueryScope::LiveOnly, true);
		const auto Instances = GDObjectArray.GetObjectsOfClass<DGCReferenceSchemaBaseForTest>(EObjectQueryScope::LiveOnly);
		EXPECT_TRUE(std::ranges::contains(Instances, First));
		EXPECT_FALSE(std::ranges::contains(
			GDObjectArray.GetObjectsOfClass<DGCReferenceSchemaBaseForTest>(EObjectQueryScope::LiveOnly, false), First));
		CheckIndex(DObject::StaticClass(), EObjectQueryScope::IncludeTemplates, true);
		EXPECT_TRUE(std::ranges::contains(GetDerivedClasses(Base), Derived));
		const FObjectKey Key(First);
		const FObjectKey LastKey(Last);
		auto* Replacement = NewObject<DGCReferenceSchemaBaseForTest>(Outer, "ClassIndexFirst");
		// Overwrite swaps Last into First's dense, class and Outer positions.
		EXPECT_EQ(FObjectKey(Last), LastKey);
		EXPECT_EQ(LastKey.ResolveObjectPtr(), Last);
		EXPECT_EQ(FObjectKey(Replacement), Key);
		EXPECT_EQ(Key.ResolveObjectPtr(), Replacement);
		CheckIndex(Base, EObjectQueryScope::LiveOnly, false);
		CheckIndex(Derived, EObjectQueryScope::LiveOnly, false);
		MarkAsGarbage(Last);
		EXPECT_EQ(FObjectKey(Last), LastKey);
		EXPECT_EQ(GDObjectArray.Resolve(LastKey), Last);
		EXPECT_EQ(LastKey.ResolveObjectPtr(), nullptr);
		CheckIndex(Base, EObjectQueryScope::LiveOnly, true);
		CheckIndex(Derived, EObjectQueryScope::IncludeUnpublished, false);
		MarkAsGarbage(Replacement);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(LastKey), nullptr);
		CheckIndex(Base, EObjectQueryScope::IncludeUnpublished, true);
	}

	TEST(FCoreDObjectReflectionTests, NameLookupDistinguishesOuterAndSuffixAcrossGrowthAndReparenting)
	{
		using namespace Durin;
		TStrongObjectPtr<DObject> First(NewObject<DObject>());
		TStrongObjectPtr<DObject> Second(NewObject<DObject>());
		std::vector<DObject*> Children;
		for (int32 Number = 1; Number <= 4096; ++Number)
		{
			const FName Name("IndexedChild", Number);
			Children.push_back(NewObject<DObject>(First.Get(), Name));
			(void)NewObject<DObject>(Second.Get(), Name);
		}
		int32 Suffix = 0;
		for (auto* Child : Children)
		{
			const FName Name("IndexedChild", ++Suffix);
			ASSERT_EQ(GDObjectArray.FindObjectWithOuter(First.Get(), Name), Child);
			auto* Peer = GDObjectArray.FindObjectWithOuter(Second.Get(), Name);
			ASSERT_NE(Peer, nullptr);
			ASSERT_NE(Peer, Child);
			ASSERT_TRUE(Child->Rename(FName("MovedChild", Suffix), Second.Get()));
			EXPECT_EQ(GDObjectArray.FindObjectWithOuter(First.Get(), Name), nullptr);
			EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Second.Get(), Name), Peer);
			EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Second.Get(), Child->GetFName()), Child);
		}
		EXPECT_TRUE(GDObjectArray.GetObjectsWithOuter(First.Get(), EObjectQueryScope::LiveOnly).empty());
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_TRUE(GDObjectArray.GetObjectsWithOuter(Second.Get(), EObjectQueryScope::IncludeUnpublished, true).empty());
	}

	TEST(FCoreDObjectReflectionTests, OuterIndexTracksRegistrationRenameReparentGarbageAndRemoval)
	{

		Durin::DObject* FirstOuter = Durin::NewObject<Durin::DObject>();
		Durin::DObject* SecondOuter = Durin::NewObject<Durin::DObject>();
		Durin::DObject* FirstChild = Durin::NewObject<Durin::DObject>(FirstOuter, Durin::FName("OuterIndexFirstChild"));
		Durin::DObject* MiddleChild = Durin::NewObject<Durin::DObject>(FirstOuter, Durin::FName("OuterIndexMiddleChild"));
		Durin::DObject* LastChild = Durin::NewObject<Durin::DObject>(FirstOuter, Durin::FName("OuterIndexLastChild"));
		auto Contains = [](const std::vector<Durin::DObject*>& Objects, const Durin::DObject* Object) {
			return std::find(Objects.begin(), Objects.end(), Object) != Objects.end();
		};

		EXPECT_TRUE(Contains(Durin::GDObjectArray.GetObjectsWithOuter(FirstOuter, Durin::EObjectQueryScope::LiveOnly), MiddleChild));
		EXPECT_FALSE(Contains(Durin::GDObjectArray.GetObjectsWithOuter(SecondOuter, Durin::EObjectQueryScope::LiveOnly), MiddleChild));

		MiddleChild->Rename(Durin::FName("OuterIndexRenamedChild"));
		EXPECT_TRUE(Contains(Durin::GDObjectArray.GetObjectsWithOuter(FirstOuter, Durin::EObjectQueryScope::LiveOnly), MiddleChild));

		// The swapped sibling changes bucket position but retains its object identity.
		const Durin::FObjectKey LastKey(LastChild);
		const Durin::FObjectKey MiddleKey(MiddleChild);
		MiddleChild->SetOuterPrivate(SecondOuter);
		EXPECT_EQ(Durin::FObjectKey(LastChild), LastKey);
		EXPECT_EQ(Durin::FObjectKey(MiddleChild), MiddleKey);
		EXPECT_FALSE(Contains(Durin::GDObjectArray.GetObjectsWithOuter(FirstOuter, Durin::EObjectQueryScope::LiveOnly), MiddleChild));
		EXPECT_TRUE(Contains(Durin::GDObjectArray.GetObjectsWithOuter(SecondOuter, Durin::EObjectQueryScope::LiveOnly), MiddleChild));

		FirstChild->SetOuterPrivate(SecondOuter);
		LastChild->SetOuterPrivate(SecondOuter);
		EXPECT_TRUE(Durin::GDObjectArray.GetObjectsWithOuter(FirstOuter, Durin::EObjectQueryScope::LiveOnly).empty());
		EXPECT_EQ(Durin::GDObjectArray.GetObjectsWithOuter(SecondOuter, Durin::EObjectQueryScope::LiveOnly).size(), 3);

		MiddleChild->SetOuterPrivate(nullptr);
		EXPECT_EQ(MiddleChild->GetOuter(), SecondOuter);
		Durin::TStrongObjectPtr<Durin::DObject> RetainedOuter(FirstOuter);
		MiddleChild->SetOuterPrivate(RetainedOuter.Get());
		EXPECT_FALSE(Contains(Durin::GDObjectArray.GetObjectsWithOuter(SecondOuter, Durin::EObjectQueryScope::LiveOnly), MiddleChild));
		EXPECT_TRUE(Contains(Durin::GDObjectArray.GetObjectsWithOuter(RetainedOuter.Get(), Durin::EObjectQueryScope::LiveOnly), MiddleChild));

		Durin::MarkAsGarbage(MiddleChild);
		EXPECT_TRUE(Durin::GDObjectArray.GetObjectsWithOuter(RetainedOuter.Get(), Durin::EObjectQueryScope::LiveOnly).empty());
		EXPECT_TRUE(Contains(Durin::GDObjectArray.GetObjectsWithOuter(RetainedOuter.Get(), Durin::EObjectQueryScope::LiveOnly, true), MiddleChild));

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_TRUE(RetainedOuter);
		EXPECT_TRUE(Durin::GDObjectArray.GetObjectsWithOuter(RetainedOuter.Get(), Durin::EObjectQueryScope::LiveOnly, true).empty());
		EXPECT_EQ(Durin::GDObjectArray.Resolve(MiddleKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(LastKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, HierarchyGarbageMarkingVisitsPrivateDeepAndReorderedChildren)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/PrivateGarbage", Path));
		auto* Package = CreatePreparedPackage(Path);
		ASSERT_TRUE(Package);
		auto* Outside = NewObject<DObject>();
		AddToRoot(Outside);
		auto* First = NewObject<DObject>(Package, "First");
		auto* Moved = NewObject<DObject>(Package, "Moved");
		auto* Last = NewObject<DObject>(Package, "Last");
		Moved->SetOuterPrivate(Outside); // Last occupies the removed sibling's slot.
		std::vector<DObject*> Expected{Package, First, Last};
		DObject* Parent = First;
		for (size_t Index = 0; Index < 128; ++Index)
		{
			auto* Branch = NewObject<DObject>(Parent, "Branch");
			auto* Next = NewObject<DObject>(Parent, "Next");
			Expected.push_back(Branch);
			Expected.push_back(Next);
			Parent = Next;
		}
		MarkAsGarbage(First); // Already marked ancestors must not hide descendants.
		EXPECT_TRUE(GDObjectArray.GetObjectHierarchy(nullptr, EObjectQueryScope::IncludeUnpublished).empty());
		EXPECT_TRUE(GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::LiveOnly, true).empty());
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Package, "Last", EObjectQueryScope::LiveOnly), nullptr);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Package, "Last", EObjectQueryScope::IncludeTemplates), nullptr);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Package, "Last", EObjectQueryScope::IncludeUnpublished), Last);
		const auto All = GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::IncludeUnpublished, true);
		ASSERT_TRUE(std::ranges::is_permutation(All, Expected));
		EXPECT_EQ(All.front(), Package);
		const auto Survivors = GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::IncludeUnpublished);
		EXPECT_FALSE(std::ranges::contains(Survivors, First));
		EXPECT_TRUE(std::ranges::contains(Survivors, Parent));
		EXPECT_EQ(Survivors.size(), Expected.size() - 1);
		const auto Before = GetGarbageObjectCount();
		MarkObjectHierarchyAsGarbage(Package);
		EXPECT_EQ(GetGarbageObjectCount(), Before + Expected.size() - 1);
		for (auto* Object : Expected) EXPECT_TRUE(Object->IsGarbage());
		EXPECT_FALSE(Outside->IsGarbage());
		EXPECT_FALSE(Moved->IsGarbage());
		const auto After = GetGarbageObjectCount();
		MarkObjectHierarchyAsGarbage(Package);
		EXPECT_EQ(GetGarbageObjectCount(), After);
		RemoveFromRoot(Outside);
		MarkObjectHierarchyAsGarbage(Outside);
		const std::vector<FObjectKey> Keys(Expected.begin(), Expected.end());
		CollectGarbage(Durin::EObjectFlags::Standalone);
		for (const auto& Key : Keys) EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, DestroyingWideOuterDetachesAllReachableChildren)
	{

		constexpr size_t ChildCount = 1024;
		Durin::TStrongObjectPtr<Durin::DObject> OccupiedRoot(Durin::NewObject<Durin::DObject>(Durin::GetTransientPackage(), "WideOuterChild_0"));
		Durin::DObject* Outer = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey OuterKey(Outer);
		std::vector<Durin::TObjectKey<Durin::DObject>> Children;
		Children.reserve(ChildCount);
		for (size_t Index = 0; Index < ChildCount; ++Index)
		{
			auto* Child = Durin::NewObject<Durin::DObject>(Outer, Durin::FName(std::format("WideOuterChild_{}", Index)));
			Durin::AddToRoot(Child);
			Children.emplace_back(Child);
		}

		Durin::MarkAsGarbage(Outer);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(OuterKey), nullptr);
		std::unordered_set<Durin::FName> RootNames{OccupiedRoot->GetFName()};
		for (const auto& Key : Children)
		{
			auto* Child = Key.ResolveObjectPtr();
			ASSERT_NE(Child, nullptr);
			EXPECT_EQ(Child->GetOuter(), Durin::GetTransientPackage());
			EXPECT_TRUE(RootNames.insert(Child->GetFName()).second);
			Durin::RemoveFromRoot(Child);
		}
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, PackageIndexesTopLevelAssetsWithoutRetainingThem)
	{
		EnsurePackageTestMount();
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/CoreTests/Package", Path));
		auto* Package = Durin::CreatePackage(Path);
		Durin::AddToRoot(Package);
		Durin::DObject* Asset = Durin::NewObject<Durin::DObject>(Package, "Package");
		Durin::DObject* Inner = Durin::NewObject<Durin::DObject>(Asset, "Inner");
		Durin::DObject* Secondary = Durin::NewObject<Durin::DObject>(Package, "Secondary");

		EXPECT_EQ(Package->GetOuter(), nullptr);
		EXPECT_EQ(Asset->GetPackage(), Package);
		EXPECT_EQ(Asset->GetObjectPath(), "/CoreTests/Package.Package");
		EXPECT_EQ(Inner->GetObjectPath(), "/CoreTests/Package.Package:Inner");
		EXPECT_EQ(Secondary->GetObjectPath(), "/CoreTests/Package.Secondary");
		ASSERT_EQ(Package->GetTopLevelAssets().size(), 2u);
		EXPECT_EQ(Package->FindTopLevelAsset("Package"), Asset);
		EXPECT_EQ(Package->FindTopLevelAsset("Secondary"), Secondary);
		EXPECT_FALSE(Secondary->Rename("Package"));
		auto* Scratch = Durin::NewObject<Durin::DObject>(Package, "Scratch", Durin::EObjectFlags::Transient);
		ASSERT_NE(Scratch, nullptr);
		EXPECT_EQ(Package->FindTopLevelAsset("Scratch"), nullptr);
		EXPECT_FALSE(Secondary->Rename("Scratch"));
		const Durin::FObjectKey ScratchKey(Scratch);
		EXPECT_EQ(Durin::NewObject<Durin::DObject>(Package, "Scratch"), Scratch);
		EXPECT_EQ(ScratchKey.ResolveObjectPtr(), Scratch);
		EXPECT_FALSE(Scratch->HasAnyObjectFlags(Durin::EObjectFlags::Transient));
		EXPECT_EQ(Package->FindTopLevelAsset("Scratch"), Scratch);
		Durin::MarkAsGarbage(Asset);
		EXPECT_EQ(Package->FindTopLevelAsset("Package"), nullptr);
		EXPECT_FALSE(Durin::GDObjectArray.IsObjectNameAvailable(Package, "Package"));
		EXPECT_FALSE(Secondary->Rename("Package"));
		const Durin::FObjectKey OriginalKey(Asset);
		EXPECT_EQ(Durin::NewObject<Durin::DObject>(Package, "Package", Durin::EObjectFlags::Transient), Asset);
		EXPECT_EQ(OriginalKey.ResolveObjectPtr(), Asset);
		EXPECT_FALSE(Asset->IsGarbage());
		EXPECT_EQ(Package->FindTopLevelAsset("Package"), nullptr);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_TRUE(Durin::GDObjectArray.IsObjectNameAvailable(Package, "Package"));
		auto* Replacement = Durin::NewObject<Durin::DObject>(Package, "Package");
		ASSERT_NE(Replacement, nullptr);
		EXPECT_EQ(Package->FindTopLevelAsset("Package"), Replacement);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_TRUE(Package->GetTopLevelAssets().empty());

		Durin::RemoveFromRoot(Package);
		Durin::MarkObjectHierarchyAsGarbage(Package);
	}

	TEST(FCoreDObjectReflectionTests, GeneratedNamesAndDefaultDuplicateNamesPreserveIndependentObjects)
	{
		using namespace Durin;
		auto* Package = GetTransientPackage();
		TStrongObjectPtr<DObject> First(NewObject<DObject>());
		TStrongObjectPtr<DObject> Second(NewObject<DObject>());
		ASSERT_EQ(First->GetOuter(), Package);
		ASSERT_EQ(Second->GetOuter(), Package);
		EXPECT_FALSE(First->GetFName().IsNone());
		EXPECT_NE(First->GetFName(), Second->GetFName());
		EXPECT_EQ(First->GetName().find_first_of("/\\.:"), std::string::npos);
		auto* Root = NewObject<DObject>();
		EXPECT_EQ(Root->GetOuter(), Package);
		EXPECT_DEATH((void)NewObject<DObject>(nullptr, "InvalidRoot"), "explicitly named root package");
		EXPECT_DEATH((void)NewObject<DPackage>(nullptr, NAME_None), "explicitly named root package");
		EXPECT_FALSE(DuplicateObject(Root, nullptr));
		auto* Source = NewObject<DObject>(Root, "Original");
		const FObjectKey Key(Source);
		const auto SameOuter = DuplicateObject(Source, Root);
		ASSERT_TRUE(SameOuter);
		EXPECT_NE((*SameOuter)->GetFName(), Source->GetFName());
		const auto Across = DuplicateObject(Source, Package);
		ASSERT_TRUE(Across);
		EXPECT_EQ((*Across)->GetFName(), Source->GetFName());
		const auto Again = DuplicateObject(Source, Package);
		ASSERT_TRUE(Again);
		EXPECT_NE(*Across, *Again);
		EXPECT_NE((*Again)->GetFName(), Source->GetFName());
		EXPECT_EQ(Key.ResolveObjectPtr(), Source);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Package, Source->GetFName()), *Across);
		EXPECT_TRUE(Package->GetTopLevelAssets().empty());
		EXPECT_FALSE(std::ranges::contains(GetLiveAssetPackages(), Package));
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GetTransientPackage(), Package);
		EXPECT_TRUE(IsValid(Package));
	}

	TEST(FCoreDObjectReflectionTests, RenameWithoutNameKeepsOrGeneratesNameInDestinationOuter)
	{
		using namespace Durin;
		TStrongObjectPtr<DObject> Owner(NewObject<DObject>());
		TStrongObjectPtr<DObject> Other(NewObject<DObject>());
		auto* Child = NewObject<DObject>(Owner.Get(), "Slot");
		const FObjectKey Key(Child);
		ASSERT_TRUE(Child->Rename(NAME_None, Other.Get()));
		EXPECT_EQ(Child->GetFName(), FName("Slot"));
		auto* Occupant = NewObject<DObject>(Owner.Get(), "Slot");
		ASSERT_TRUE(Child->Rename(NAME_None, Owner.Get()));
		EXPECT_NE(Child->GetFName(), FName("Slot"));
		EXPECT_EQ(Child->GetOuter(), Owner.Get());
		EXPECT_EQ(Key.ResolveObjectPtr(), Child);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), "Slot"), Occupant);
	}

	TEST(FCoreDObjectReflectionTests, NamedChildrenReserveTheirOuterAndNameUntilMoved)
	{
		using namespace Durin;
		TStrongObjectPtr<DObject> Owner(NewObject<DObject>());
		TStrongObjectPtr<DObject> Other(NewObject<DObject>());
		auto* Reserved = NewObject<DObject>(Owner.Get(), "Slot");
		Reserved->MarkAsGarbage();
		auto* Sibling = NewObject<DObject>(Owner.Get(), "Sibling");
		EXPECT_FALSE(Sibling->Rename("Slot"));
		auto* Incoming = NewObject<DObject>(Other.Get(), "Slot");
		Incoming->SetOuterPrivate(Owner.Get());
		EXPECT_EQ(Incoming->GetOuter(), Other.Get());
		Incoming->MarkAsGarbage();
		Incoming->SetOuterPrivate(Owner.Get());
		EXPECT_EQ(Incoming->GetOuter(), Other.Get());
		ASSERT_TRUE(Reserved->Rename("Retired"));
		Incoming->SetOuterPrivate(Owner.Get());
		EXPECT_EQ(Incoming->GetOuter(), Owner.Get());
		EXPECT_EQ(NewObject<DObject>(Owner.Get(), "Slot"), Incoming);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), "Retired"), Reserved);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), "Retired", EObjectQueryScope::LiveOnly), nullptr);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), "Retired", EObjectQueryScope::IncludeUnpublished), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, NamedOverwriteRunsDestructionAndKeepsTheRegisteredSlot)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/Overwrite", Path));
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		ASSERT_TRUE(Package);
		auto* Original = NewObject<DLifecycleTestObject>(Package.Get(), "Resource");
		const FObjectKey Key(Original);
		auto* Child = NewObject<DObject>(Original, "Child");
		const FObjectKey ChildKey(Child);
		Original->ReadinessPollsRemaining = 2;
		AddToRoot(Original);
		DLifecycleTestObject::ResetLifecycleCounts();
		TStrongObjectPtr<DObject> Pin(Original);
		EXPECT_DEATH((void)NewObject<DObject>(Package.Get(), "Resource"), "strongly referenced");
		Pin.Reset();
		bool bNotified = false;
		const auto Listener = OnObjectsPendingDestruction().AddLambda([&](std::span<DObject* const>) {
			bNotified = true;
			EXPECT_FALSE(TStrongObjectPtr<DObject>(Key.ResolveObjectPtr()));
		});
		auto* Rebuilt = NewObject<DObject>(Package.Get(), "Resource");
		OnObjectsPendingDestruction().Remove(Listener);
		EXPECT_TRUE(bNotified);
		ASSERT_EQ(Rebuilt, static_cast<DObject*>(Original));
		EXPECT_EQ(Key.ResolveObjectPtr(), Rebuilt);
		EXPECT_EQ(Rebuilt->GetClass(), DObject::StaticClass());
		EXPECT_EQ(Rebuilt->GetInternalFlags(), EObjectInternalFlags::RootSet);
		EXPECT_EQ(ChildKey.ResolveObjectPtr(), Child);
		EXPECT_EQ(Child->GetOuter(), Rebuilt);
		EXPECT_EQ(Package->FindTopLevelAsset("Resource"), Rebuilt);
		EXPECT_EQ(Package->GetTopLevelAssets().size(), 1u);
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 1u);
		EXPECT_DEATH((void)NewObject<DLifecycleTestObject>(Package.Get(), "Resource"), "different class");
		RemoveFromRoot(Rebuilt);
	}

	TEST(FCoreDObjectReflectionTests, RestoringAssetIdentityMaintainsExportsWithoutDirtyingEitherPackage)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath A, B;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/RenameSource", A));
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/RenameDestination", B));
		TStrongObjectPtr<DPackage> Source(CreatePackage(A)), Destination(CreatePackage(B));
		ASSERT_TRUE(Source && Destination);
		auto* Asset = NewObject<DObject>(Source.Get(), "Slot");
		const FObjectKey Key(Asset);
		auto Original = CaptureSerializedObject(*Asset);
		ASSERT_TRUE(Original);
		Source->ClearDirty();
		Destination->ClearDirty();
		ASSERT_TRUE(Asset->Rename("Moved", Destination.Get(), ERenameFlags::DoNotDirty));
		EXPECT_EQ(Source->FindTopLevelAsset("Slot"), nullptr);
		EXPECT_EQ(Destination->FindTopLevelAsset("Moved"), Asset);
		auto* Occupant = NewObject<DObject>(Source.Get(), "Slot");
		const FObjectKey OccupantKey(Occupant);
		LoadSerializedObject(*Asset, *Original);
		EXPECT_EQ(Source->FindTopLevelAsset("Slot"), Asset);
		EXPECT_EQ(Source->FindTopLevelAsset(Occupant->GetFName()), Occupant);
		EXPECT_EQ(Destination->FindTopLevelAsset("Moved"), nullptr);
		EXPECT_EQ(Key.ResolveObjectPtr(), Asset);
		EXPECT_EQ(OccupantKey.ResolveObjectPtr(), Occupant);
		Asset->SetTransient(true);
		EXPECT_EQ(Source->FindTopLevelAsset("Slot"), nullptr);
		LoadSerializedObject(*Asset, *Original);
		EXPECT_EQ(Source->FindTopLevelAsset("Slot"), Asset);
		ASSERT_TRUE(Asset->Rename(NAME_None, GetTransientPackage(), ERenameFlags::DoNotDirty));
		auto Detached = CaptureSerializedObject(*Asset);
		ASSERT_TRUE(Detached);
		LoadSerializedObject(*Asset, *Original);
		MarkAsGarbage(Asset);
		LoadSerializedObject(*Asset, *Detached);
		EXPECT_TRUE(Asset->IsGarbage());
		Asset->ClearGarbage();
		ASSERT_FALSE(Asset->IsGarbage());
		EXPECT_EQ(Asset->GetOuter(), GetTransientPackage());
		EXPECT_EQ(Key.ResolveObjectPtr(), Asset);
		EXPECT_EQ(Source->FindTopLevelAsset("Slot"), nullptr);

		MarkAsGarbage(Asset);
		LoadSerializedObject(*Asset, *Original);
		EXPECT_EQ(Source->FindTopLevelAsset("Slot"), nullptr);
		Asset->ClearGarbage();
		EXPECT_EQ(Source->FindTopLevelAsset("Slot"), Asset);
		EXPECT_FALSE(Source->IsDirty());
		EXPECT_FALSE(Destination->IsDirty());
	}

	TEST(FCoreDObjectReflectionTests, PackageObserversSeeCommittedGarbageStateAndRestoredExports)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/Revival", Path));
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		ASSERT_TRUE(Package);
		auto* Asset = NewObject<DObject>(Package.Get(), "Asset");
		const FObjectKey Key(Asset);
		const auto Before = GetGarbageObjectCount();
		auto Revision = GDObjectArray.GetRevision();
		bool SawRemoval = false;
		bool SawRestore = false;
		const auto Handle = OnAssetPackagesChanged().AddLambda([&](const FPackagePath* Changed) {
			if (!Changed || *Changed != Path) return;
			const bool Retired = Asset->IsGarbage();
			EXPECT_GT(GDObjectArray.GetRevision(), Revision);
			EXPECT_EQ(GetGarbageObjectCount(), Before + Retired);
			EXPECT_EQ(Package->FindTopLevelAsset("Asset"), Retired ? nullptr : Asset);
			EXPECT_EQ(Key.ResolveObjectPtr(), Retired ? nullptr : Asset);
			if (Retired) SawRemoval = true;
			else SawRestore = true;
		});
		Asset->MarkAsGarbage();
		Revision = GDObjectArray.GetRevision();
		Asset->ClearGarbage();
		OnAssetPackagesChanged().Remove(Handle);
		EXPECT_TRUE(SawRemoval);
		EXPECT_TRUE(SawRestore);
		Asset->ClearGarbage();
		EXPECT_EQ(GetGarbageObjectCount(), Before);
	}

	TEST(FCoreDObjectReflectionTests, RootPackagesWithTheSameLeafHaveIndependentFullNames)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath A, B, C;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/A/Shared", A));
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/B/Shared", B));
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/C/Shared", C));
		TStrongObjectPtr<DPackage> First(CreatePackage(A)), Second(CreatePackage(B));
		ASSERT_TRUE(First && Second);
		ASSERT_NE(First.Get(), Second.Get());
		EXPECT_EQ(First->GetFName(), FName(A.GetView()));
		EXPECT_EQ(Second->GetFName(), FName(B.GetView()));
		EXPECT_DEATH((void)NewObject<DPackage>(nullptr, FName(B.GetView())), "occupied");
		EXPECT_DEATH((void)NewObject<DPackage>(nullptr, "Shared"), "Invalid root package name");
		EXPECT_FALSE(First->Rename(FName(B.GetView())));
		EXPECT_EQ(FindPackage(A.GetView()), First.Get());
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(nullptr, FName(B.GetView())), Second.Get());
		ASSERT_TRUE(First->Rename(FName(C.GetView())));
		EXPECT_EQ(FindPackage(A.GetView()), nullptr);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(nullptr, FName(A.GetView())), nullptr);
		EXPECT_EQ(CreatePackage(C), First.Get());
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(nullptr, FName(C.GetView())), First.Get());
	}

	TEST(FCoreDObjectReflectionTests, NewlyCreatedPackageRegistrationDoesNotRetainIt)
	{
		EnsurePackageTestMount();
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/CoreTests/CreatedPackage", Path));

		Durin::DPackage* Package = Durin::CreatePackage(Path);
		ASSERT_NE(Package, nullptr);
		EXPECT_TRUE(Package->IsAssetPackage());
		EXPECT_FALSE(Package->IsNewlyCreated());
		EXPECT_EQ(Package->GetPackagePath(), Path.ToString());
		EXPECT_EQ(Package->GetFName(), Durin::FName(Path.GetView()));
		EXPECT_EQ(Durin::FindPackage(Path.GetView()), Package);
		EXPECT_FALSE(Package->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
		EXPECT_FALSE(Package->HasAnyInternalFlags(
			Durin::EObjectInternalFlags::RootSet));
		EXPECT_EQ(Durin::CreatePackage(Path), Package);
		EXPECT_EQ(Durin::CreatePackage({}), nullptr);
		Package->MarkAsNewlyCreated();
		EXPECT_TRUE(Package->IsNewlyCreated());
		Durin::TWeakObjectPtr<Durin::DPackage> WeakPackage(Package);
		Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
		EXPECT_FALSE(WeakPackage.IsValid());
		EXPECT_EQ(Durin::FindPackage(Path.GetView()), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, NewObjectFlagsDrivePublicAndConfigurableStandaloneLifetime)
	{
		Durin::DObject* Object = Durin::NewObject(
			Durin::DObject::StaticClass(), Durin::GetTransientPackage(), Durin::NAME_None,
			Durin::EObjectFlags::Public | Durin::EObjectFlags::Standalone);
		ASSERT_NE(Object, nullptr);
		const Durin::FObjectKey ObjectKey(Object);
		EXPECT_TRUE(Object->HasAnyObjectFlags(Durin::EObjectFlags::Public));
		EXPECT_TRUE(Object->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
		EXPECT_FALSE(Object->HasAnyInternalFlags(Durin::EObjectInternalFlags::RootSet));

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(ObjectKey), Object);
		Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ObjectKey), nullptr);

		Durin::DObject* ExplicitGarbage = Durin::NewObject(
			Durin::DObject::StaticClass(), Durin::GetTransientPackage(), Durin::NAME_None,
			Durin::EObjectFlags::Standalone);
		const Durin::FObjectKey ExplicitGarbageKey(ExplicitGarbage);
		Durin::MarkAsGarbage(ExplicitGarbage);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ExplicitGarbageKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, CppPackagesOwnReflectedTypesAndAreStableRoots)
	{

		Durin::DPackage* CorePackage = Durin::FindPackage("/Cpp/CoreDObject");
		ASSERT_NE(CorePackage, nullptr);
		EXPECT_TRUE(CorePackage->IsCppPackage());
		EXPECT_EQ(CorePackage->GetOuter(), nullptr);
		EXPECT_TRUE(CorePackage->HasAnyInternalFlags(Durin::EObjectInternalFlags::RootSet));
		EXPECT_EQ(Durin::DPackage::StaticClass()->GetOuter(), CorePackage);
		EXPECT_EQ(Durin::DObject::StaticClass()->GetOuter(), CorePackage);
		EXPECT_EQ(Durin::DType::StaticClass()->GetOuter(), CorePackage);
		EXPECT_EQ(Durin::DStructBase::StaticClass()->GetOuter(), CorePackage);
		EXPECT_EQ(Durin::DClass::StaticClass()->GetOuter(), CorePackage);
		EXPECT_EQ(Durin::DStruct::StaticClass()->GetOuter(), CorePackage);
		EXPECT_EQ(Durin::DEnum::StaticClass()->GetOuter(), CorePackage);
		EXPECT_EQ(Durin::DPackage::StaticClass()->GetPackage(), CorePackage);
		EXPECT_EQ(Durin::DPackage::StaticClass()->GetObjectPath(), "/Cpp/CoreDObject.Durin::DPackage");
		EXPECT_EQ(Durin::FindClassByPath("/Cpp/CoreDObject.Durin::DPackage"), Durin::DPackage::StaticClass());
		EXPECT_EQ(Durin::FindOrCreateCppPackage("CoreDObject"), CorePackage);
		EXPECT_EQ(CorePackage->GetFName(), Durin::FName("/Cpp/CoreDObject"));
		EXPECT_EQ(CorePackage->GetCppModuleName(), Durin::FName("CoreDObject"));

		Durin::DPackage* OtherPackage = Durin::FindOrCreateCppPackage("CoreDObjectTests");
		const Durin::FObjectKey CorePackageKey(CorePackage);
		const Durin::FObjectKey OtherPackageKey(OtherPackage);
		ASSERT_NE(OtherPackage, nullptr);
		EXPECT_NE(OtherPackage, CorePackage);
		EXPECT_EQ(Durin::FindPackage("/Cpp/CoreDObjectTests"), OtherPackage);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(CorePackageKey), CorePackage);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(OtherPackageKey), OtherPackage);
	}

	TEST(FCoreDObjectReflectionTests, MarkAsGarbageDefersPhysicalDestructionUntilGarbageCollection)
	{
		DLifecycleTestObject::ResetLifecycleCounts();

		auto* Object = Durin::NewObject<DLifecycleTestObject>();
		const Durin::FObjectKey Handle = Durin::FObjectKey(Object);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(Handle), Object);

		Durin::MarkAsGarbage(Object);

		EXPECT_FALSE(Durin::IsValid(Object));
		EXPECT_EQ(Durin::GDObjectArray.Resolve(Handle), Object);
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 0u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 0u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 0u);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		EXPECT_EQ(Durin::GDObjectArray.Resolve(Handle), nullptr);
		EXPECT_EQ(Handle.ResolveObjectPtr(), nullptr);
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 1u);
	}

	TEST(FCoreDObjectReflectionTests, GarbageCollectionRejectsRecursiveEntryFromLifecycleCallbacks)
	{
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				auto* Object = Durin::NewObject<DLifecycleTestObject>();
				Object->bCollectGarbageInBeginDestroy = true;
				Durin::MarkAsGarbage(Object);
				Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			}()),
			""
		);
	}

	TEST(FCoreDObjectReflectionTests, GarbageCollectionWaitsForFinishReadinessWithoutRepeatingCallbacks)
	{
		EnsurePackageTestMount();
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/CoreTests/DeferredPurge", Path));
		Durin::TStrongObjectPtr<Durin::DPackage> Package(Durin::CreatePackage(Path));
		ASSERT_TRUE(Package);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		DLifecycleTestObject::ResetLifecycleCounts();
		auto* Object = Durin::NewObject<DLifecycleTestObject>(Package.Get(), "Deferred");
		const Durin::FObjectKey Key(Object);
		ASSERT_EQ(Package->FindTopLevelAsset("Deferred"), Object);
		Object->bReadyForFinishDestroy = false;
		Durin::MarkAsGarbage(Object);
		EXPECT_EQ(Package->FindTopLevelAsset("Deferred"), nullptr);
		EXPECT_EQ(Key.ResolveObjectPtr(), nullptr);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone, false);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(Key), Object);
		EXPECT_EQ(Durin::GetLastGarbageCollectionStats().CandidateObjectCount, 1u);
		EXPECT_TRUE(Durin::IsIncrementalPurgePending());
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 0u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 0u);

		Durin::IncrementalPurgeGarbage();
		EXPECT_EQ(Durin::GetLastGarbageCollectionStats().CandidateObjectCount, 1u);
		EXPECT_TRUE(Durin::IsIncrementalPurgePending());
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 0u);

		Object->bReadyForFinishDestroy = true;
		Durin::IncrementalPurgeGarbage();
		EXPECT_EQ(Durin::GDObjectArray.Resolve(Key), nullptr);
		EXPECT_TRUE(Package->GetTopLevelAssets().empty());
		EXPECT_TRUE(Durin::GDObjectArray.IsObjectNameAvailable(Package.Get(), "Deferred"));
		EXPECT_EQ(Durin::GetLastGarbageCollectionStats().CandidateObjectCount, 1u);
		EXPECT_FALSE(Durin::IsIncrementalPurgePending());
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 1u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 1u);
	}

	TEST(FCoreDObjectReflectionTests, GarbageCollectionKeepsRootAndCollectsUnreachableObjects)
	{

		Durin::DObject* RootedObject = Durin::NewObject<Durin::DObject>();
		Durin::DObject* UnreachableObject = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey RootedObjectKey(RootedObject);
		const Durin::FObjectKey UnreachableObjectKey(UnreachableObject);
		Durin::AddToRoot(RootedObject);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		ASSERT_EQ(Durin::GDObjectArray.Resolve(RootedObjectKey), RootedObject);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(UnreachableObjectKey), nullptr);

		Durin::RemoveFromRoot(RootedObject);
		Durin::MarkAsGarbage(RootedObject);
	}

	TEST(FCoreDObjectReflectionTests, GarbageMarkRequiresRemovingManualRoot)
	{
		Durin::DObject* Object = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey ObjectKey(Object);
		Durin::AddToRoot(Object);
		EXPECT_DEATH(Durin::MarkAsGarbage(Object), "RemoveFromRoot");
		Durin::RemoveFromRoot(Object);
		Durin::MarkAsGarbage(Object);

		ASSERT_EQ(Durin::GDObjectArray.Resolve(ObjectKey), Object);
		EXPECT_EQ(ObjectKey.ResolveObjectPtr(), nullptr);
		EXPECT_FALSE(Durin::IsValid(Object));
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ObjectKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, OnlyTObjectPtrPropertiesKeepReferencedObjectsReachable)
	{

		auto* Owner = Durin::NewObject<DLifecycleReferenceOwnerForTest>();
		Durin::DObject* ReferencedObject = Durin::NewObject<Durin::DObject>();
		Durin::DObject* ObjectPtrReferencedObject = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey OwnerKey(Owner);
		const Durin::FObjectKey ReferencedObjectKey(ReferencedObject);
		const Durin::FObjectKey ObjectPtrReferencedObjectKey(ObjectPtrReferencedObject);
		Owner->Reference = ReferencedObject;
		Owner->ObjectPtrReference = ObjectPtrReferencedObject;
		Durin::AddToRoot(Owner);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		ASSERT_EQ(Durin::GDObjectArray.Resolve(OwnerKey), Owner);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ReferencedObjectKey), nullptr);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(ObjectPtrReferencedObjectKey), ObjectPtrReferencedObject);

		Durin::RemoveFromRoot(Owner);
		Durin::MarkAsGarbage(Owner);
	}

	TEST(FCoreDObjectReflectionTests, RootedOuterDoesNotKeepChildReachable)
	{

		Durin::DObject* Outer = Durin::NewObject<Durin::DObject>();
		auto* Inner = Durin::NewObject<DLifecycleTestObject>(Outer, Durin::FName("GCInnerObject"));
		const Durin::FObjectKey OuterKey(Outer);
		const Durin::FObjectKey InnerKey(Inner);
		Durin::AddToRoot(Outer);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		ASSERT_EQ(Durin::GDObjectArray.Resolve(OuterKey), Outer);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(InnerKey), nullptr);

		Durin::RemoveFromRoot(Outer);
		Durin::MarkAsGarbage(Outer);
	}

	TEST(FCoreDObjectReflectionTests, GarbageCollectionDestroysUnreachableOuterHierarchyOnce)
	{
		DLifecycleTestObject::ResetLifecycleCounts();

		auto* Outer = Durin::NewObject<DLifecycleTestObject>();
		auto* Inner = Durin::NewObject<DLifecycleTestObject>(Outer, Durin::FName("GCUnreachableInner"));
		const Durin::FObjectKey OuterKey(Outer);
		const Durin::FObjectKey InnerKey(Inner);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		EXPECT_EQ(Durin::GDObjectArray.Resolve(OuterKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(InnerKey), nullptr);
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 2u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 2u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 2u);
	}

	TEST(FCoreDObjectReflectionTests, RootedChildKeepsOuterChainButNotSiblingReachable)
	{

		Durin::DObject* Outer = Durin::NewObject<Durin::DObject>();
		Durin::DObject* Inner = Durin::NewObject<Durin::DObject>(Outer, Durin::FName("GCReverseInner"));
		Durin::DObject* Sibling = Durin::NewObject<Durin::DObject>(Outer, Durin::FName("GCReverseSibling"));
		const Durin::FObjectKey OuterKey(Outer);
		const Durin::FObjectKey InnerKey(Inner);
		const Durin::FObjectKey SiblingKey(Sibling);
		Durin::AddToRoot(Inner);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(OuterKey), Outer);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(InnerKey), Inner);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(SiblingKey), nullptr);

		Durin::RemoveFromRoot(Inner);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(OuterKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(InnerKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(SiblingKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ExplicitNativeReferenceKeepsObjectReachable)
	{

		auto* Owner = Durin::NewObject<DLifecycleReferenceOwnerForTest>();
		Durin::DObject* ReferencedObject = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey OwnerKey(Owner);
		const Durin::FObjectKey ReferencedObjectKey(ReferencedObject);
		Owner->NativeReference = ReferencedObject;
		Durin::AddToRoot(Owner);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		ASSERT_EQ(Durin::GDObjectArray.Resolve(OwnerKey), Owner);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(ReferencedObjectKey), ReferencedObject);

		Durin::RemoveFromRoot(Owner);
		Durin::MarkAsGarbage(Owner);
		Durin::MarkAsGarbage(ReferencedObject);
	}

	TEST(FCoreDObjectReflectionTests, ExplicitGarbageOuterDoesNotDestroyRootedChild)
	{

		Durin::DObject* Outer = Durin::NewObject<Durin::DObject>();
		Durin::DObject* Inner = Durin::NewObject<Durin::DObject>(Outer, Durin::FName("GCExplicitInner"));
		const Durin::FObjectKey OuterKey(Outer);
		const Durin::FObjectKey InnerKey(Inner);
		Durin::AddToRoot(Inner);
		Durin::MarkAsGarbage(Outer);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		EXPECT_EQ(Durin::GDObjectArray.Resolve(OuterKey), nullptr);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(InnerKey), Inner);
		EXPECT_EQ(Inner->GetOuter(), Durin::GetTransientPackage());
		Durin::RemoveFromRoot(Inner);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(InnerKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, HierarchyGarbageMarkingUsesCurrentOuterTreeAndHonorsReparenting)
	{

		Durin::DObject* OriginalOuter = Durin::NewObject<Durin::DObject>();
		Durin::DObject* DoomedChild = Durin::NewObject<Durin::DObject>(OriginalOuter, Durin::FName("HierarchyDoomedChild"));
		Durin::DObject* DoomedGrandchild = Durin::NewObject<Durin::DObject>(DoomedChild, Durin::FName("HierarchyDoomedGrandchild"));
		Durin::DObject* NewOuter = Durin::NewObject<Durin::DObject>();
		Durin::DObject* ReparentedChild = Durin::NewObject<Durin::DObject>(OriginalOuter, Durin::FName("HierarchyReparentedChild"));
		const Durin::FObjectKey OriginalOuterKey(OriginalOuter);
		const Durin::FObjectKey DoomedChildKey(DoomedChild);
		const Durin::FObjectKey DoomedGrandchildKey(DoomedGrandchild);
		const Durin::FObjectKey NewOuterKey(NewOuter);
		const Durin::FObjectKey ReparentedChildKey(ReparentedChild);
		ReparentedChild->SetOuterPrivate(NewOuter);
		Durin::AddToRoot(ReparentedChild);

		Durin::MarkObjectHierarchyAsGarbage(OriginalOuter);

		EXPECT_FALSE(Durin::IsValid(OriginalOuter));
		EXPECT_FALSE(Durin::IsValid(DoomedChild));
		EXPECT_FALSE(Durin::IsValid(DoomedGrandchild));
		EXPECT_TRUE(Durin::IsValid(NewOuter));
		EXPECT_TRUE(Durin::IsValid(ReparentedChild));
		EXPECT_EQ(ReparentedChild->GetOuter(), NewOuter);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(OriginalOuterKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(DoomedChildKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(DoomedGrandchildKey), nullptr);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(NewOuterKey), NewOuter);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(ReparentedChildKey), ReparentedChild);

		Durin::RemoveFromRoot(ReparentedChild);
		Durin::MarkObjectHierarchyAsGarbage(NewOuter);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, CollectionRequestsWaitForExplicitSafePoint)
	{
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		const Durin::FObjectKey ObjectKey(Durin::NewObject<Durin::DObject>());
		auto Callback = [&] {
			Durin::MarkAsGarbage(Durin::GDObjectArray.Resolve(ObjectKey));
			Durin::RequestGarbageCollection();
			EXPECT_NE(Durin::GDObjectArray.Resolve(ObjectKey), nullptr);
		};
		Callback();
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_NE(Durin::GDObjectArray.Resolve(ObjectKey), nullptr);
		EXPECT_TRUE(Durin::TryCollectGarbage(Durin::EObjectFlags::NoFlags));
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ObjectKey), nullptr);
		EXPECT_FALSE(Durin::IsGarbageCollectionRequested());
	}

	TEST(FCoreDObjectReflectionTests, MarkedHierarchyWaitsForExplicitExecution)
	{

		Durin::DObject* Outer = Durin::NewObject<Durin::DObject>();
		Durin::DObject* Child = Durin::NewObject<Durin::DObject>(Outer, Durin::FName("AutomaticHierarchyChild"));
		const Durin::FObjectKey OuterKey(Outer);
		const Durin::FObjectKey ChildKey(Child);
		Durin::MarkObjectHierarchyAsGarbage(Outer);

		ASSERT_EQ(Durin::GDObjectArray.Resolve(OuterKey), Outer);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(ChildKey), Child);
		EXPECT_TRUE(Durin::TryCollectGarbage(Durin::EObjectFlags::Standalone));
		EXPECT_EQ(Durin::GDObjectArray.Resolve(OuterKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ChildKey), nullptr);

	}

	TEST(FCoreDObjectReflectionTests, SynchronousCollectionFindsReferenceRemoval)
	{
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		auto* Owner = Durin::NewObject<DLifecycleReferenceOwnerForTest>();
		Durin::DObject* ReferencedObject = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey ReferencedObjectKey(ReferencedObject);
		Owner->ObjectPtrReference = ReferencedObject;
		Durin::AddToRoot(Owner);

		for (uint32 Index = 0; Index < 4; ++Index)
		{
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			EXPECT_EQ(Durin::GetLastGarbageCollectionStats().CandidateObjectCount, 0u);
		}

		Owner->ObjectPtrReference = nullptr;
		EXPECT_NE(Durin::GDObjectArray.Resolve(ReferencedObjectKey), nullptr);
		EXPECT_TRUE(Durin::TryCollectGarbage(Durin::EObjectFlags::Standalone));
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ReferencedObjectKey), nullptr);

		Durin::RemoveFromRoot(Owner);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	struct FScopedGCOptions
	{
		explicit FScopedGCOptions(Durin::FGarbageCollectionOptions Options)
			: Previous(Durin::ConfigureGarbageCollection(Options)) {}
		~FScopedGCOptions()
		{
			Durin::FinalizeIncrementalReachabilityAnalysis();
			Durin::IncrementalPurgeGarbage(false);
			Durin::ConfigureGarbageCollection(Previous);
		}
		Durin::FGarbageCollectionOptions Previous;
	};

	TEST(FCoreDObjectReflectionTests, CollectionKeepsItsOptionsThroughDeferredGather)
	{
		using namespace Durin;
		CollectGarbage(EObjectFlags::Standalone);
		FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12, .bAllowIncrementalGather = true});
		const FObjectKey Old(NewObject<DObject>());
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());

		ConfigureGarbageCollection({.bIncrementalBeginDestroyEnabled = false});
		FinalizeIncrementalReachabilityAnalysis();
		ASSERT_TRUE(IsIncrementalUnhashPending());
		EXPECT_NE(GDObjectArray.Resolve(Old), nullptr);
		EXPECT_TRUE(UnhashUnreachableObjects(true, 0.0));
		IncrementalPurgeGarbage(false);
		EXPECT_EQ(GDObjectArray.Resolve(Old), nullptr);

		const FObjectKey Fresh(NewObject<DObject>());
		CollectGarbage(EObjectFlags::Standalone, false);
		EXPECT_FALSE(IsIncrementalReachabilityAnalysisPending());
		EXPECT_FALSE(IsIncrementalUnhashPending());
		EXPECT_FALSE(Fresh.ResolveObjectPtr());
	}

	TEST(FCoreDObjectReflectionTests, PackageExportsFollowLiveNamesAcrossIncrementalGather)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/LiveExports", Path));
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		TStrongObjectPtr<DObject> Last(NewObject<DObject>(Package.Get(), "Item_2"));
		auto* Old = NewObject<DObject>(Package.Get(), "Hidden");
		TStrongObjectPtr<DObject> First(NewObject<DObject>(Package.Get(), "Item_10"));
		auto ExpectExports = [&](std::initializer_list<DObject*> Expected) {
			EXPECT_TRUE(std::ranges::equal(Package->GetTopLevelAssets(), Expected));
			for (auto* Object : Expected) EXPECT_EQ(Package->FindTopLevelAsset(Object->GetFName()), Object);
		};
		ExpectExports({Old, First.Get(), Last.Get()});
		Last->SetFlags(EObjectFlags::Transient);
		ExpectExports({Old, First.Get()});
		EXPECT_EQ(Package->FindTopLevelAsset("Item_2"), nullptr);
		Last->ClearFlags(EObjectFlags::Transient);
		ASSERT_TRUE(First->Rename("Alpha"));
		ExpectExports({First.Get(), Old, Last.Get()});

		FScopedGCOptions Scope({.bAllowIncrementalGather = true, .bAllowParallelGC = false});
		CollectGarbage(EObjectFlags::Standalone, false);
		EXPECT_TRUE(IsIncrementalUnhashPending());
		ExpectExports({First.Get(), Last.Get()});
		EXPECT_EQ(Package->FindTopLevelAsset("Hidden"), nullptr);
		auto* Replacement = NewObject<DObject>(Package.Get(), "Hidden");
		ExpectExports({First.Get(), Replacement, Last.Get()});
		IncrementalPurgeGarbage(false);
		ExpectExports({First.Get(), Replacement, Last.Get()});

		// Changing eligibility before retirement must also withdraw the cached entry
		// when nobody reads the package during gather.
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalUnhashPending());
		Replacement->SetTransient(true);
		IncrementalPurgeGarbage(false);
		ExpectExports({First.Get(), Last.Get()});
	}

	TEST(FCoreDObjectReflectionTests, DiskResidencyTracksNestedLossAndReplacementImages)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/DiskResidency", Path));
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		TStrongObjectPtr<DObject> Root(NewObject<DObject>(Package.Get(), "Root"));
		TStrongObjectPtr<DObject> Child(NewObject<DObject>(Root.Get(), "Child"));
		const FObjectKey ChildKey(Child.Get());
		Package->RecordDiskExports(FPackageExportSnapshot(std::array{Child.Get(), Root.Get()}), {}, EPackageFlags::None);
		FScopedGCOptions Scope({.bAllowIncrementalGather = true});
		(void)NewObject<DObject>(Root.Get(), "Unsaved");
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalUnhashPending());
		EXPECT_TRUE(Package->IsFullyLoaded());
		EXPECT_TRUE(Package->IsFullyLoaded());
		IncrementalPurgeGarbage(false);
		EXPECT_TRUE(Package->IsFullyLoaded());

		Child.Reset();
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalUnhashPending());
		EXPECT_FALSE(Package->IsFullyLoaded());
		IncrementalPurgeGarbage(false);
		EXPECT_FALSE(Package->IsFullyLoaded());
		EXPECT_TRUE(Package->HasDiskExport(ChildKey));
		auto* Replacement = NewObject<DObject>(Root.Get(), "Child");
		const FObjectKey NewKey(Replacement);
		EXPECT_FALSE(Package->HasDiskExport(NewKey));
		Package->RecordDiskExports(FPackageExportSnapshot(std::array{Root.Get(), Replacement}), {}, EPackageFlags::None);
		EXPECT_FALSE(Package->HasDiskExport(ChildKey));
		EXPECT_TRUE(Package->IsFullyLoaded());
		// An explicit request after closure cannot turn the loss into an edit.
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalUnhashPending());
		Replacement->MarkAsGarbage();
		IncrementalPurgeGarbage(false);
		EXPECT_FALSE(Package->IsFullyLoaded());

		// Without an early query, retirement must still record the loss.
		auto* Final = NewObject<DObject>(Root.Get(), "Child");
		Package->RecordDiskExports(FPackageExportSnapshot(std::array{Root.Get(), Final}), {}, EPackageFlags::None);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_FALSE(Package->IsFullyLoaded());
	}

	TEST(FCoreDObjectReflectionTests, EditedDiskExportsDoNotCausePartialLoadingDuringGather)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/EditedDiskExports", Path));
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		auto* Deleted = NewObject<DObject>(Package.Get(), "Deleted");
		auto* Moved = NewObject<DObject>(Package.Get(), "Moved");
		Package->RecordDiskExports(FPackageExportSnapshot(std::array{Deleted, Moved}), {}, EPackageFlags::None);
		Deleted->MarkAsGarbage();
		ASSERT_TRUE(Moved->Rename("MovedExport", GetTransientPackage()));
		FScopedGCOptions Scope({.bAllowIncrementalGather = true});
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalUnhashPending());
		EXPECT_TRUE(Package->IsFullyLoaded());
		IncrementalPurgeGarbage(false);
		EXPECT_TRUE(Package->IsFullyLoaded());
	}

	TEST(FCoreDObjectReflectionTests, GatherClosesWeakAndStrongAdmissionBeforeScanningAndExcludesNewSlots)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/Gather", Path));
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		ASSERT_TRUE(Package);
		// Leave three free slots so even Fresh reuses a slot below the gather bound.
		for (int Index = 0; Index < 3; ++Index) (void)NewObject<DObject>();
		CollectGarbage(EObjectFlags::Standalone);
		FScopedGCOptions Scope({.bAllowIncrementalGather = true, .bAllowParallelGC = false});
		auto* Old = NewObject<DObject>(Package.Get(), "DuringGather");
		const FObjectKey OldKey(Old);
		Package->RecordDiskExports(FPackageExportSnapshot(std::array{Old}), {}, EPackageFlags::None);
		ASSERT_TRUE(Package->IsFullyLoaded());
		TWeakObjectPtr<DObject> Weak(Old);
		auto* Other = NewObject<DObject>();
		const FObjectKey OtherKey(Other);
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalUnhashPending());
		EXPECT_EQ(GetLastGarbageCollectionStats().CandidateObjectCount, 0u);
		EXPECT_EQ(GDObjectArray.Resolve(OldKey), Old);
		EXPECT_FALSE(IsValid(Old));
		EXPECT_EQ(Weak.Get(), nullptr);
		EXPECT_FALSE(TStrongObjectPtr<DObject>(Old));
		Old->ClearGarbage();
		AddToRoot(Old);
		EXPECT_FALSE(IsValid(Old));
		EXPECT_TRUE(Package->GetTopLevelAssets().empty());
		EXPECT_FALSE(Package->IsFullyLoaded());
		EXPECT_EQ(Package->FindTopLevelAsset("DuringGather"), nullptr);
		EXPECT_TRUE(UnhashUnreachableObjects(true, 0.0));
		ASSERT_TRUE(IsIncrementalUnhashPending());
		auto* Fresh = NewObject<DObject>(Package.Get(), "DuringGather");
		ASSERT_NE(Fresh, nullptr);
		ASSERT_NE(Fresh, Old);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Package.Get(), "DuringGather"), Fresh);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Package.Get(), "DuringGather", Fresh), nullptr);
		EXPECT_EQ(Package->FindTopLevelAsset("DuringGather"), Fresh);
		EXPECT_EQ(Package->GetTopLevelAssets().size(), 1u);
		const FObjectKey FreshKey(Fresh);
		IncrementalPurgeGarbage(false);
		EXPECT_EQ(GDObjectArray.Resolve(OldKey), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(OtherKey), nullptr);
		EXPECT_EQ(FreshKey.ResolveObjectPtr(), Fresh);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Package.Get(), "DuringGather", EObjectQueryScope::LiveOnly), Fresh);
		EXPECT_EQ(Package->FindTopLevelAsset("DuringGather"), Fresh);
		EXPECT_FALSE(Package->IsFullyLoaded());
		EXPECT_EQ(GetLastGarbageCollectionStats().CandidateObjectCount, 2u);
		Package.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(FreshKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, IncrementalDetachHonorsChildReparentingBetweenSlices)
	{
		using namespace Durin;
		CollectGarbage(EObjectFlags::Standalone);
		FScopedGCOptions Scope({.bAllowIncrementalGather = true});
		TStrongObjectPtr<DObject> Destination(NewObject<DObject>());
		auto* Outer = NewObject<DObject>();
		const FObjectKey OuterKey(Outer);
		std::array<DObject*, 8> Children;
		for (auto& Child : Children)
		{
			Child = NewObject<DObject>(Outer);
			AddToRoot(Child);
		}
		const FObjectKey DeadChild(NewObject<DObject>(Outer));
		MarkAsGarbage(Outer);
		CollectGarbage(EObjectFlags::Standalone, false);
		UnhashUnreachableObjects(false);
		while (IsIncrementalPurgePending() && std::ranges::all_of(Children,
			[Outer](DObject* Child) { return Child->GetOuter() == Outer; }))
			IncrementalPurgeGarbage(true, 0.0);

		EXPECT_EQ(GDObjectArray.Resolve(DeadChild), nullptr);
		ASSERT_EQ(GDObjectArray.Resolve(OuterKey), Outer);
		const auto Remaining = GDObjectArray.GetObjectsWithOuter(Outer, EObjectQueryScope::IncludeUnpublished);
		ASSERT_FALSE(Remaining.empty());
		auto* Moved = Remaining.front();
		ASSERT_TRUE(Moved->Rename(Moved->GetFName(), Destination.Get()));
		IncrementalPurgeGarbage(false);
		EXPECT_EQ(GDObjectArray.Resolve(OuterKey), nullptr);
		for (auto* Child : Children)
		{
			EXPECT_EQ(Child->GetOuter(), Child == Moved ? Destination.Get() : GetTransientPackage());
			RemoveFromRoot(Child);
		}
		CollectGarbage(EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, IncrementalUnhashRespectsEarlyBeginDestroyAndStopsBeforeFinish)
	{
		using namespace Durin;
		CollectGarbage(EObjectFlags::Standalone);
		FScopedGCOptions Scope({.bAllowIncrementalGather = true});
		DLifecycleTestObject::ResetLifecycleCounts();
		auto* Early = NewObject<DLifecycleTestObject>();
		// Editor shutdown can start destruction before the collector takes ownership.
		Early->SetInternalFlags(EObjectInternalFlags::BeginDestroyed);
		Early->BeginDestroy();
		auto* Ordinary = NewObject<DLifecycleTestObject>();
		CollectGarbage(EObjectFlags::Standalone, false);
		while (UnhashUnreachableObjects(true, 0.0))
			EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 0u);

		EXPECT_TRUE(Ordinary->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed));
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 2u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 0u);
		EXPECT_TRUE(IsIncrementalPurgePending());
		IncrementalPurgeGarbage(false);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 2u);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 2u);
	}

	TEST(FCoreDObjectReflectionTests, IncrementalGatherOrdersChildFirstSlotsWithSharedAncestors)
	{
		using namespace Durin;
		CollectGarbage(EObjectFlags::Standalone);
		FScopedGCOptions Scope({.bAllowIncrementalGather = true});
		constexpr size_t BranchLength = 257;
		std::vector<DLifecycleTestObject*> Objects;
		for (size_t I = 0; I < 2 * BranchLength + 1; ++I) Objects.push_back(NewObject<DLifecycleTestObject>());
		// Place two long branches before their common parent in slot order.
		std::ranges::sort(Objects, {}, [](DObject* Object) { return FObjectKey(Object); });
		using EPhase = DLifecycleTestObject::EPhase;
		for (size_t I = 0; I + 1 < Objects.size(); ++I)
		{
			auto* Parent = I + 1 == BranchLength ? Objects.back() : Objects[I + 1];
			Objects[I]->SetOuterPrivate(Parent);
			Objects[I]->OnPhase = [Parent](EPhase Phase) {
				if (Phase == EPhase::Begin)
					EXPECT_TRUE(Parent->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed));
				if (Phase == EPhase::Finish)
					EXPECT_FALSE(Parent->HasAnyInternalFlags(EObjectInternalFlags::FinishDestroyed));
			};
		}
		const FObjectKey Root(Objects.back());
		CollectGarbage(EObjectFlags::Standalone, false);
		while (IsIncrementalPurgePending()) IncrementalPurgeGarbage(true, 0.0);
		EXPECT_EQ(GetLastGarbageCollectionStats().CandidateObjectCount, Objects.size());
		EXPECT_EQ(GDObjectArray.Resolve(Root), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, IncrementalUnhashPreservesOuterOrderAndFinishesBatchBeforeDeleting)
	{
		using namespace Durin;
		CollectGarbage(EObjectFlags::Standalone);
		FScopedGCOptions Scope({.bAllowIncrementalGather = true, .bAllowParallelGC = false});
		DLifecycleTestObject::ResetLifecycleCounts();
		auto* Inner = NewObject<DLifecycleTestObject>();
		auto* Outer = NewObject<DLifecycleTestObject>();
		Inner->SetOuterPrivate(Outer);
		const FObjectKey OuterKey(Outer), InnerKey(Inner);
		using EPhase = DLifecycleTestObject::EPhase;
		Inner->OnPhase = [=](EPhase Phase) {
			switch (Phase)
			{
			case EPhase::Begin:
				EXPECT_TRUE(Outer->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed));
				break;
			case EPhase::Finish:
				EXPECT_FALSE(Outer->HasAnyInternalFlags(EObjectInternalFlags::FinishDestroyed));
				break;
			case EPhase::Destruct:
				EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 2u);
				EXPECT_EQ(DLifecycleTestObject::DestructorCount, 1u);
				EXPECT_EQ(GDObjectArray.Resolve(InnerKey), nullptr);
				EXPECT_EQ(GDObjectArray.Resolve(OuterKey), nullptr);
				break;
			}
		};
		CollectGarbage(EObjectFlags::Standalone, false);
		EXPECT_TRUE(IsIncrementalUnhashPending());
		EXPECT_FALSE(UnhashUnreachableObjects(false));
		EXPECT_FALSE(IsIncrementalUnhashPending());
		EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 2u);
		EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 0u);
		IncrementalPurgeGarbage(false);
		const FObjectKey Reused(NewObject<DObject>());
		EXPECT_NE(Reused.ResolveObjectPtr(), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(OuterKey), nullptr);
		EXPECT_EQ(DLifecycleTestObject::DestructorCount, 2u);
		EXPECT_FALSE(IsIncrementalPurgePending());
	}

	TEST(FCoreDObjectReflectionTests, IncrementalWritesAfterOwnerScanTraceReferencesAndTheirDependencies)
	{
		using namespace Durin;
		FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12});
		auto* Owner = NewObject<DLifecycleReferenceOwnerForTest>();
		auto* Target = NewObject<DLifecycleReferenceOwnerForTest>();
		Target->ObjectPtrReference = NewObject<DObject>();
		const FObjectKey Dependency(Target->ObjectPtrReference.Get());
		TObjectPtr<DObject> CopySource(NewObject<DObject>());
		TObjectPtr<DObject> ArraySource(NewObject<DObject>());
		auto* Native = NewObject<DObject>();
		auto* Unowned = NewObject<DObject>();
		const FObjectKey TargetKey(Target), CopyKey(CopySource.Get()), ArrayKey(ArraySource.Get());
		const FObjectKey NativeKey(Native), UnownedKey(Unowned);
		const uint64 Before = GetLastGarbageCollectionStats().CollectionSerial;
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
		EXPECT_FALSE(IsGarbageCollecting());
		EXPECT_EQ(GetLastGarbageCollectionStats().CollectionSerial, Before);
		EXPECT_EQ(UnownedKey.ResolveObjectPtr(), Unowned);

		// Insert this owner at the top of the suspended worklist and let it turn black.
		TStrongObjectPtr<DLifecycleReferenceOwnerForTest> Pin(Owner);
		bool Scanned = false;
		Owner->PinDuringTrace = [&] { Scanned = true; };
		Owner->bRescanNative = true;
		PerformIncrementalReachabilityAnalysis();
		Owner->PinDuringTrace = {};
		ASSERT_TRUE(Scanned);
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
		EXPECT_FALSE(Target->HasAnyInternalFlags(EObjectInternalFlags::Reachable));
		Owner->ObjectPtrReference = Target;
		Owner->ObjectPtrReferences.resize(1);
		Owner->ObjectPtrReferences.front() = CopySource;
		Owner->ObjectPtrReferences.push_back(ArraySource);
		Owner->NativeReference = Native;
		EXPECT_TRUE(Target->HasAnyInternalFlags(EObjectInternalFlags::Reachable));
		EXPECT_TRUE(CopySource->HasAnyInternalFlags(EObjectInternalFlags::Reachable));
		EXPECT_TRUE(ArraySource->HasAnyInternalFlags(EObjectInternalFlags::Reachable));
		FinalizeIncrementalReachabilityAnalysis();
		EXPECT_FALSE(IsIncrementalReachabilityAnalysisPending());
		EXPECT_EQ(GetLastGarbageCollectionStats().CollectionSerial, Before + 1);
		EXPECT_EQ(GDObjectArray.Resolve(UnownedKey), nullptr);
		for (const auto Key : {TargetKey, Dependency, CopyKey, ArrayKey, NativeKey})
			EXPECT_NE(Key.ResolveObjectPtr(), nullptr);
		Pin.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		for (const auto Key : {TargetKey, Dependency, CopyKey, ArrayKey, NativeKey})
			EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, NativeReviewResumesDependenciesAndObservesLaterWrites)
	{
		using namespace Durin;
		FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12, .bAllowParallelGC = false});
		auto* Garbage = NewObject<DObject>();
		MarkAsGarbage(Garbage);
		auto* First = NewObject<DLifecycleReferenceOwnerForTest>();
		First->NativeReference = NewObject<DObject>();
		auto* Second = NewObject<DLifecycleReferenceOwnerForTest>();
		Second->NativeReference = NewObject<DObject>();
		const FObjectKey FirstDependency(First->NativeReference), SecondDependency(Second->NativeReference);
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());

		TStrongObjectPtr<DLifecycleReferenceOwnerForTest> Owner(NewObject<DLifecycleReferenceOwnerForTest>());
		Owner->bRescanNative = true;
		Owner->NativeReference = Garbage;
		while (IsIncrementalReachabilityAnalysisPending() && Owner->NativeReference)
			PerformIncrementalReachabilityAnalysis();
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
		Owner->NativeReference = First;
		while (IsIncrementalReachabilityAnalysisPending() && !First->HasAnyInternalFlags(EObjectInternalFlags::Reachable))
			PerformIncrementalReachabilityAnalysis();

		// Review published the first graph. A later write must survive synchronous closure too.
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
		Owner->NativeReference = Second;
		FinalizeIncrementalReachabilityAnalysis();
		EXPECT_FALSE(IsIncrementalReachabilityAnalysisPending());
		EXPECT_NE(FirstDependency.ResolveObjectPtr(), nullptr);
		EXPECT_NE(SecondDependency.ResolveObjectPtr(), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, IncrementalEliminationReportsOnlyTheChangedBindingOnce)
	{
		using namespace Durin;
		FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12, .bAllowParallelGC = false});
		TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
		auto* Garbage = NewObject<DObject>();
		MarkAsGarbage(Garbage);
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());

		auto ScanOwner = [&](const char* Name) {
			auto* Owner = NewObject<DLifecycleReferenceOwnerForTest>(Outer.Get(), Name);
			Owner->bRescanNative = true;
			Owner->NativeReference = Garbage;
			while (IsIncrementalReachabilityAnalysisPending() && Owner->NativeReference)
				PerformIncrementalReachabilityAnalysis();
			return Owner;
		};
		auto* Old = ScanOwner("ReplacedOwner");
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
		const FObjectKey Key(Old);
		auto* Replacement = NewObject<DLifecycleReferenceOwnerForTest>(Outer.Get(), "ReplacedOwner");
		ASSERT_EQ(Key.ResolveObjectPtr(), Replacement);
		auto* Retained = ScanOwner("RetainedOwner");
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
		Retained->NativeReference = Garbage;
		std::vector<DObject*> Changes;
		const auto Handle = OnObjectReferencesEliminated().AddLambda([&](std::span<DObject* const> Batch) {
			Changes.append_range(Batch);
		});
		FinalizeIncrementalReachabilityAnalysis();
		OnObjectReferencesEliminated().Remove(Handle);
		EXPECT_EQ(Retained->NativeReference, nullptr);
		EXPECT_EQ(std::ranges::count(Changes, Retained), 1);
		EXPECT_FALSE(std::ranges::contains(Changes, Replacement));
	}

	TEST(FCoreDObjectReflectionTests, IncrementalRootsOuterAndOverwriteSurviveUntilClosure)
	{
		using namespace Durin;
		FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12});
		auto* Outer = NewObject<DObject>();
		auto* Manual = NewObject<DObject>();
		auto* Resident = NewObject<DObject>();
		const FObjectKey OuterKey(Outer), ManualKey(Manual), ResidentKey(Resident);
		auto* Unowned = NewObject<DObject>();
		const FObjectKey UnownedKey(Unowned);
		TStrongObjectPtr<DObject> Child(NewObject<DObject>());
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
		Child->SetOuterPrivate(Outer);
		AddToRoot(Manual);
		Resident->SetFlags(EObjectFlags::Standalone);
		Unowned->SetFlags(EObjectFlags::Transactional);
		auto* First = NewObject<DObject>(Outer, "DuringMark");
		const FObjectKey Reused(First);
		auto* Replacement = NewObject<DObject>(Outer, "DuringMark");
		FinalizeIncrementalReachabilityAnalysis();
		EXPECT_EQ(Reused.ResolveObjectPtr(), Replacement);
		EXPECT_EQ(GDObjectArray.Resolve(UnownedKey), nullptr);
		ASSERT_EQ(OuterKey.ResolveObjectPtr(), Outer);
		ASSERT_EQ(ManualKey.ResolveObjectPtr(), Manual);
		ASSERT_EQ(ResidentKey.ResolveObjectPtr(), Resident);
		RemoveFromRoot(Manual);
		Resident->ClearFlags(EObjectFlags::Standalone);
		Child.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		for (const auto Key : {OuterKey, ManualKey, ResidentKey, Reused})
			EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ExplicitCollectionClosesPendingTraceBeforeSynchronousCallback)
	{
		using namespace Durin;
		FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12});
		const auto Before = GetLastGarbageCollectionStats().CollectionSerial;
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
		const FObjectKey Fresh(NewObject<DObject>());
		bool Callback = false;
		Private::CollectGarbageWithPostReachability(EObjectFlags::Standalone, true, [&] {
			EXPECT_FALSE(IsIncrementalReachabilityAnalysisPending());
			EXPECT_NE(Fresh.ResolveObjectPtr(), nullptr);
			Callback = true;
		});
		EXPECT_TRUE(Callback);
		EXPECT_EQ(GDObjectArray.Resolve(Fresh), nullptr);
		EXPECT_EQ(GetLastGarbageCollectionStats().CollectionSerial, Before + 2);
	}

	TEST(FCoreDObjectReflectionTests, ManualRootsAndWorkerPinsRetainUntilLastRelease)
	{
		using namespace Durin;
		auto* Object = NewObject<DObject>();
		const FObjectKey Key(Object);
		AddToRoot(Object);
		CollectGarbage(EObjectFlags::NoFlags);
		ASSERT_EQ(Key.ResolveObjectPtr(), Object);
		RemoveFromRoot(Object);
		AddToRoot(Object);
		AddToRoot(Object);
		TStrongObjectPtr<DObject> Pin(Object);
		RemoveFromRoot(Object);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_EQ(Key.ResolveObjectPtr(), Object);

		TStrongObjectPtr<DObject> Copy(Pin);
		Pin.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_EQ(Key.ResolveObjectPtr(), Object);
		std::thread Worker([Owner = std::move(Copy)]() mutable { Owner.Reset(); });
		Worker.join();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, StandaloneAndCustomKeepFlagsRetainOnlyMatchingObjects)
	{
		using namespace Durin;
		TStrongObjectPtr<DObject> Owner(NewObject<DObject>());
		const FObjectKey Key(Owner.Get());
		CollectGarbage(EObjectFlags::Standalone);
		Owner->SetFlags(EObjectFlags::Standalone);
		Owner.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_NE(Key.ResolveObjectPtr(), nullptr);
		Key.ResolveObjectPtr()->ClearFlags(EObjectFlags::Standalone);
		Key.ResolveObjectPtr()->SetFlags(EObjectFlags::Public);
		CollectGarbage(EObjectFlags::Public | EObjectFlags::Standalone);
		ASSERT_NE(Key.ResolveObjectPtr(), nullptr);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);

		auto* Standalone = NewObject<DObject>();
		Standalone->SetFlags(EObjectFlags::Standalone | EObjectFlags::Public);
		const FObjectKey StandaloneKey(Standalone);
		CollectGarbage(EObjectFlags::Public);
		ASSERT_EQ(StandaloneKey.ResolveObjectPtr(), Standalone);
		Standalone->ClearFlags(EObjectFlags::Public);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_NE(StandaloneKey.ResolveObjectPtr(), nullptr);
		CollectGarbage(EObjectFlags::NoFlags);
		EXPECT_EQ(GDObjectArray.Resolve(StandaloneKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, RootCandidatesUseCurrentOccupantAfterOverwrite)
	{
		using namespace Durin;
		TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
		auto* Object = NewObject<DObject>(Outer.Get(), "ReboundRoot");
		const FObjectKey Key(Object);
		AddToRoot(Object);
		CollectGarbage(EObjectFlags::Standalone);
		RemoveFromRoot(Object);
		auto* Replacement = NewObject<DObject>(Outer.Get(), "ReboundRoot");
		ASSERT_EQ(Key.ResolveObjectPtr(), Replacement);
		EXPECT_FALSE(Replacement->HasAnyInternalFlags(EObjectInternalFlags::RootSet | EObjectInternalFlags::Reachable));
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ReboundPinRetainsObjectAfterWorkerRelease)
	{
		using namespace Durin;
		TStrongObjectPtr<DObject> Outer(NewObject<DObject>());
		TStrongObjectPtr<DObject> Pin(NewObject<DObject>(Outer.Get(), "ReboundPin"));
		const FObjectKey Key(Pin.Get());
		CollectGarbage(EObjectFlags::Standalone);
		std::thread Worker([Owner = std::move(Pin)]() mutable { Owner.Reset(); });
		Worker.join();
		Pin.Reset(NewObject<DObject>(Outer.Get(), "ReboundPin"));
		ASSERT_TRUE(Pin);
		ASSERT_EQ(Key.ResolveObjectPtr(), Pin.Get());
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_EQ(Key.ResolveObjectPtr(), Pin.Get());
		Pin.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, RootSetIsIdempotentAndStrongPointersAreComposable)
	{
		Durin::DObject* RootedObject = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey RootedObjectKey(RootedObject);

		Durin::AddToRoot(RootedObject);
		Durin::AddToRoot(RootedObject);
		Durin::RemoveFromRoot(RootedObject);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(RootedObjectKey), nullptr);

		Durin::DObject* StrongObject = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey StrongHandle = Durin::FObjectKey(StrongObject);
		Durin::TStrongObjectPtr<Durin::DObject> First(StrongObject);
		Durin::TStrongObjectPtr<Durin::DObject> Second(First);

		{
			Durin::TStrongObjectPtr<Durin::DObject> Moved(std::move(First));
			Second.Reset();
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			EXPECT_EQ(Durin::GDObjectArray.Resolve(StrongHandle), StrongObject);
		}

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(StrongHandle), nullptr);
		EXPECT_FALSE(Durin::TStrongObjectPtr<Durin::DObject>(StrongHandle.ResolveObjectPtr()));
	}

	static_assert(sizeof(Durin::TStrongObjectPtr<Durin::DObject>) == sizeof(Durin::DObject*));
	static_assert(!std::is_convertible_v<Durin::DObject*, Durin::TStrongObjectPtr<Durin::DObject>>);
	static_assert(!std::is_convertible_v<Durin::TStrongObjectPtr<Durin::DObject>, Durin::DObject*>);
	static_assert(!std::is_constructible_v<Durin::TStrongObjectPtr<Durin::DObject>, Durin::FObjectKey>);

	TEST(FCoreDObjectReflectionTests, StrongOwnersCopyAcrossCompatibleTypes)
	{
		using namespace Durin;
		TStrongObjectPtr<DLifecycleTestObject> Child(NewObject<DLifecycleTestObject>());
		const FObjectKey Key(Child.Get());
		TStrongObjectPtr<const DObject> Base(Child);
		EXPECT_EQ(Base.Get(), Child.Get());
		EXPECT_EQ(GetTypeHash(Base), GetTypeHash(Child));
		MarkAsGarbage(Child.Get());
		Base.Reset(Child.Get());
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Base.Get()), 2u);
		Base.Reset();
		Base = Child;
		Child.Reset();
		EXPECT_TRUE(Base);
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Base.Get()), 1u);
		Base.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, StrongCountsTrackOwnersAcrossAssignmentAndDeduplicateExclusions)
	{
		using namespace Durin;
		TStrongObjectPtr<DObject> First(NewObject<DObject>());
		TStrongObjectPtr<DObject> Second(NewObject<DObject>());
		auto* Previous = Second.Get();
		auto* Target = First.Get();
		const FObjectKey Key(Target);
		AddToRoot(First.Get());
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Target), 1u);
		RemoveFromRoot(First.Get());

		Second = First;
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Previous), 0u);
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Target), 2u);
		FReferencerInformationList References;
		const std::array<const TStrongObjectPtr<DObject>*, 2> Duplicate{&First, &First};
		const std::array<const TStrongObjectPtr<DObject>*, 2> Both{&First, &Second};
		EXPECT_TRUE(FindObjectReferencers(First.Get(), {}, References, Duplicate));
		EXPECT_FALSE(FindObjectReferencers(First.Get(), {}, References, Both));

		First = std::move(Second);
		Second.Reset();
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Target), 1u);
		First.Reset();
		First.Reset();
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Target), 0u);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, StrongCopiesRetainGarbageUntilFinalRelease)
	{
		using namespace Durin;
		auto* Object = NewObject<DObject>();
		TStrongObjectPtr<DObject> Strong(Object);
		FWeakObjectPtr Weak(Object);
		const FObjectKey Key(Strong.Get());

		MarkAsGarbage(Object);
		EXPECT_EQ(GDObjectArray.Resolve(Key), Object);
		EXPECT_EQ(Strong.Get(), Object);
		EXPECT_TRUE(Strong.IsValid());
		EXPECT_FALSE(IsValid(Strong.Get()));
		EXPECT_EQ(Weak.Get(), nullptr);
		EXPECT_FALSE(TStrongObjectPtr<DObject>(Key.ResolveObjectPtr()));
		TStrongObjectPtr<DObject> Replacement(NewObject<DObject>());
		const FObjectKey Previous(Replacement.Get());
		Replacement.Reset(Object);
		EXPECT_FALSE(Replacement);
		TStrongObjectPtr<DObject> Copy(Strong);
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Object), 2u);
		Strong.Reset();
		TStrongObjectPtr<DObject> Moved(std::move(Copy));
		EXPECT_FALSE(Strong);
		EXPECT_FALSE(Copy);
		EXPECT_EQ(FObjectKey(Moved.Get()), Key);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Previous), nullptr);
		ASSERT_EQ(GDObjectArray.Resolve(Key), Object);
		EXPECT_EQ(Moved.Get(), Object);
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Object), 1u);
		EXPECT_EQ(GetLastGarbageCollectionStats().RetainedGarbageCount, 1u);
		EXPECT_FALSE(Object->HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed));
		Moved.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GetLastGarbageCollectionStats().RetainedGarbageCount, 0u);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
		TStrongObjectPtr<DObject> Next(NewObject<DObject>());
		const FObjectKey NextKey(Next.Get());
		EXPECT_NE(Key, NextKey);
		EXPECT_FALSE(TStrongObjectPtr<DObject>(Key.ResolveObjectPtr()));
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Next.Get()), 1u);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
		EXPECT_EQ(Strong.Get(), nullptr);
		EXPECT_EQ(Weak.Get(), nullptr);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_NE(Next.Get(), nullptr);
		Next.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(NextKey.ResolveObjectPtr(), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ChunkPublicationPreservesExistingItemsAndAtomicRootState)
	{
		using namespace Durin;
		auto Slots = std::make_unique<FChunkedFixedDObjectArray>();
		constexpr uint32 Boundary = FChunkedFixedDObjectArray::NumElementsPerChunk;
		for (uint32 Index = 0; Index < Boundary; ++Index) Slots->AddSingle();
		auto& Last = (*Slots)[Boundary - 1];
		auto& LastIndex = Slots->IndexData(Boundary - 1);
		LastIndex.NextName = 7;
		Last.SetFlags(EObjectInternalFlags::RootSet);
		ASSERT_EQ(Last.AddRef(), 1u);

		std::atomic_bool Started{false};
		std::thread Reader([&] {
			do
			{
				auto& Item = (*Slots)[Boundary - 1];
				Item.AddRef();
				Item.ReleaseRef();
				if (!Started.load())
				{
					Started = true;
					Started.notify_one();
				}
			} while (Slots->Num() == Boundary);
			const auto Published = Slots->ItemsInChunk(Boundary, 1);
			EXPECT_EQ(Published.front().GetFlags(), EObjectInternalFlags::None);
			EXPECT_EQ(Published.front().GetRefCount(), 0u);
		});
		Started.wait(false);
		for (int Pass = 0; Pass < 1024; ++Pass)
		{
			Last.TryMarkReachable(false, FDObjectItem::EMarkPolicy::LiveOnly);
			Last.ClearFlags(EObjectInternalFlags::Reachable);
			const uint32 Pins = Last.GetRefCount();
			EXPECT_TRUE(Pins == 1 || Pins == 2);
		}
		EXPECT_EQ(Slots->AddSingle(), Boundary);
		Reader.join();
		EXPECT_EQ(&Last, &Slots->ItemsInChunk(0, Boundary).back());
		EXPECT_EQ(Slots->IndexData(Boundary - 1).NextName, 7u);
		EXPECT_EQ(Slots->IndexData(Boundary).NextName, std::numeric_limits<uint32>::max());
		EXPECT_EQ(Last.GetRefCount(), 1u);
		Last.ReleaseRef();
		EXPECT_EQ(Last.GetRefCount(), 0u);
		EXPECT_EQ(Last.GetFlags(), EObjectInternalFlags::RootSet);
	}

	TEST(FCoreDObjectReflectionTests, WorkerOwnersSurviveSlotGrowthAndReleaseAfterRootSnapshot)
	{
		using namespace Durin;
		TStrongObjectPtr<DObject> Root(NewObject<DObject>());
		auto* Target = Root.Get();
		const FObjectKey Key(Target);
		std::atomic_bool Release{false};
		std::atomic<uint32> Ready{0};
		std::array<std::thread, 4> Workers;
		for (auto& Worker : Workers)
		{
			Worker = std::thread([Owner = Root, &Release, &Ready]() mutable {
				EXPECT_FALSE(TStrongObjectPtr<DObject>(Owner.Get()));
				++Ready;
				Ready.notify_one();
				while (!Release.load())
				{
					TStrongObjectPtr<const DObject> Copy(Owner);
					EXPECT_EQ(Copy.Get(), Owner.Get());
					std::this_thread::yield();
				}
				Owner.Reset();
			});
		}
		for (auto Count = Ready.load(); Count < Workers.size(); Count = Ready.load()) Ready.wait(Count);
		MarkAsGarbage(Root.Get());
		Root.Reset();
		for (int Index = 0; Index < 512; ++Index) NewObject<DObject>();
		Private::CollectGarbageWithPostReachability(EObjectFlags::Standalone, true, [&] {
			EXPECT_GE(GDObjectArray.GetStrongReferenceCount(Target), Workers.size());
			Release = true;
			for (auto& Worker : Workers) Worker.join();
			EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Target), 0u);
		});
		EXPECT_NE(GDObjectArray.Resolve(Key), nullptr);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ManualRootAddedDuringTraceJoinsCurrentAndNextSnapshot)
	{
		using namespace Durin;
		TStrongObjectPtr<DLifecycleReferenceOwnerForTest> Owner(NewObject<DLifecycleReferenceOwnerForTest>());
		auto* Target = NewObject<DObject>();
		const FObjectKey Key(Target);
		Owner->PinDuringTrace = [Target] { AddToRoot(Target); };
		CollectGarbage(EObjectFlags::Standalone);
		Owner->PinDuringTrace = {};
		ASSERT_EQ(Key.ResolveObjectPtr(), Target);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_EQ(Key.ResolveObjectPtr(), Target);
		RemoveFromRoot(Target);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, InternalRootBetweenSlicesRetainsOutgoingReferencesAfterRemoval)
	{
		using namespace Durin;
		FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12, .bAllowParallelGC = false});
		auto* Owner = NewObject<DLifecycleReferenceOwnerForTest>();
		Owner->NativeReference = NewObject<DObject>();
		const FObjectKey OwnerKey(Owner), TargetKey(Owner->NativeReference);
		CollectGarbage(EObjectFlags::Standalone, false);
		ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());

		Owner->SetInternalFlags(EObjectInternalFlags::RootSet);
		RemoveFromRoot(Owner);
		FinalizeIncrementalReachabilityAnalysis();
		ASSERT_EQ(OwnerKey.ResolveObjectPtr(), Owner);
		EXPECT_NE(TargetKey.ResolveObjectPtr(), nullptr);

		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(OwnerKey), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(TargetKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, FirstStrongReferenceDuringMarkTracesNewRootAndMarkedOuter)
	{
		using namespace Durin;
		TStrongObjectPtr<DLifecycleReferenceOwnerForTest> Owner(NewObject<DLifecycleReferenceOwnerForTest>());
		auto* Outer = NewObject<DObject>();
		auto* Target = NewObject<DLifecycleReferenceOwnerForTest>(Outer);
		Target->NativeReference = NewObject<DObject>();
		const FObjectKey OuterKey(Outer), TargetKey(Target), DependencyKey(Target->NativeReference);
		MarkAsGarbage(Outer);
		TStrongObjectPtr<DObject> Pin;
		Owner->PinDuringTrace = [&] { Pin.Reset(Target); };
		CollectGarbage(EObjectFlags::Standalone);
		Owner->PinDuringTrace = {};
		EXPECT_EQ(Pin.Get(), Target);
		EXPECT_EQ(GDObjectArray.Resolve(OuterKey), Outer);
		EXPECT_EQ(GDObjectArray.Resolve(TargetKey), Target);
		EXPECT_NE(GDObjectArray.Resolve(DependencyKey), nullptr);
		Pin.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(OuterKey), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(TargetKey), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(DependencyKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, CannotAcquireUnreachableObjectAfterTracing)
	{
		using namespace Durin;
		const FObjectKey Key(NewObject<DObject>());
		Private::CollectGarbageWithPostReachability(EObjectFlags::Standalone, true, [&] {
			ASSERT_NE(Key.ResolveObjectPtr(), nullptr);
			EXPECT_FALSE(TStrongObjectPtr<DObject>(Key.ResolveObjectPtr()));
		});
		EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, StrongChildKeepsMarkedOuterChainButNotSiblings)
	{
		using namespace Durin;
		auto* Root = NewObject<DObject>();
		auto* Parent = NewObject<DObject>(Root);
		TStrongObjectPtr<DObject> Child(NewObject<DObject>(Parent, "Pinned"));
		const FObjectKey RootKey(Root), ParentKey(Parent), ChildKey(Child.Get()), Sibling(NewObject<DObject>(Parent));
		MarkObjectHierarchyAsGarbage(Root);
		Child.Reset(Child.Get());
		ASSERT_EQ(FObjectKey(Child.Get()), ChildKey);
		EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Child.Get()), 1u);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_EQ(GDObjectArray.Resolve(RootKey), Root);
		ASSERT_EQ(GDObjectArray.Resolve(ParentKey), Parent);
		ASSERT_EQ(GDObjectArray.Resolve(ChildKey), Child.Get());
		EXPECT_EQ(Child->GetOuter(), Parent);
		EXPECT_EQ(GDObjectArray.Resolve(Sibling), nullptr);
		EXPECT_DEATH((void)NewObject<DObject>(Parent, "Pinned"), "strongly referenced");
		Child.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(ChildKey), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(ParentKey), nullptr);
		EXPECT_EQ(GDObjectArray.Resolve(RootKey), nullptr);
	}

	struct FGCWorkers
	{
		bool Started = Durin::InitializeTaskScheduler(2);
		~FGCWorkers() { if (Started) Durin::ShutdownTaskSystem(); }
	};

	TEST(FCoreDObjectReflectionTests, ParallelAndSerialMarkPreserveSharedTargetsAndLateWrites)
	{
		using namespace Durin;
		FGCWorkers Workers;
		ASSERT_TRUE(Workers.Started);
		auto* Shared = NewObject<DLifecycleReferenceOwnerForTest>();
		auto* Garbage = NewObject<DObject>();
		auto* Late = NewObject<DObject>();
		const FObjectKey LateKey(Late);
		std::vector<DGCReferenceSchemaBaseForTest*> Roots;
		for (size_t I = 0; I < 2048; ++I)
		{
			auto* Root = NewObject<DGCReferenceSchemaBaseForTest>();
			if (I % 2 == 0) AddToRoot(Root);
			Root->BaseReference = I % 4 ? static_cast<DObject*>(Shared) : Garbage;
			Roots.push_back(Root);
		}
		for (size_t I = 0; I < Roots.size(); ++I)
			for (size_t J = 1; J <= 64; ++J)
				Roots[I]->Edges.emplace_back(Roots[(I + J) % Roots.size()]);
		std::vector<FObjectKey> Keys;
		for (auto* Root : Roots) Keys.emplace_back(Root);
		const FObjectKey SharedKey(Shared);
		MarkAsGarbage(Garbage);
		bool bVisited = false;
		Shared->PinDuringTrace = [&] { CheckGameThread(); bVisited = true; };
		auto CheckGraph = [&] {
			EXPECT_TRUE(bVisited);
			bVisited = false;
			ASSERT_EQ(SharedKey.ResolveObjectPtr(), Shared);
			ASSERT_EQ(LateKey.ResolveObjectPtr(), Late);
			for (size_t I = 0; I < Roots.size(); ++I)
			{
				ASSERT_EQ(Keys[I].ResolveObjectPtr(), Roots[I]);
				EXPECT_EQ(Roots[I]->BaseReference.Get(), I == 0 ? Late : (I % 4 ? Shared : nullptr));
			}
		};
		{
			FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12, .bAllowIncrementalGather = true});
			CollectGarbage(EObjectFlags::Standalone, false);
			ASSERT_TRUE(IsIncrementalReachabilityAnalysisPending());
			Roots.front()->BaseReference = Late;
			FinalizeIncrementalReachabilityAnalysis();
			CheckGraph();
		}
		CollectGarbage(EObjectFlags::Standalone);
		CheckGraph();
		{
			FScopedGCOptions Serial({.bAllowParallelGC = false});
			CollectGarbage(EObjectFlags::Standalone);
			CheckGraph();
		}
		Shared->PinDuringTrace = {};
		for (size_t I = 0; I < Roots.size(); I += 2) RemoveFromRoot(Roots[I]);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(LateKey.ResolveObjectPtr(), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, SerialAndParallelMarkClearNestedSlotsAndReportChangedOwners)
	{
		using namespace Durin;
		FGCWorkers Workers;
		ASSERT_TRUE(Workers.Started);
		for (bool Parallel : {false, true})
		{
			FScopedGCOptions Options({.ReachabilityTimeLimit = 1.e-12, .bAllowParallelGC = Parallel});
			auto* Garbage = NewObject<DObject>();
			auto* Live = NewObject<DObject>();
			const FObjectKey LiveKey(Live);
			auto* Late = NewObject<DObject>();
			const FObjectKey LateKey(Late);
			std::vector<TStrongObjectPtr<DGCReferenceSchemaBaseForTest>> Owners;
			for (size_t Index = 0; Index < 1024; ++Index)
			{
				auto& Owner = Owners.emplace_back(NewObject<DGCReferenceSchemaBaseForTest>());
				Owner->Edges.emplace_back(Garbage);
				Owner->Edges.emplace_back(Garbage);
				auto& Value = Owner->Values["Nested"];
				Value.StaticReferences[0] = Live;
				Value.StaticReferences[1] = Garbage;
			}
			// Native retention must not suppress elimination of ordinary edges.
			TStrongObjectPtr<DObject> Pin(Garbage);
			const FObjectKey GarbageKey(Garbage);
			MarkAsGarbage(Garbage);
			std::unordered_set<DObject*> Changed;
			const auto Handle = OnObjectReferencesEliminated().AddLambda([&](std::span<DObject* const> Batch) {
				CheckGameThread();
				for (auto* Object : Batch) EXPECT_TRUE(Changed.insert(Object).second);
			});
			CollectGarbage(EObjectFlags::Standalone, false);
			// Storage may move between slices. A late write must survive finalization.
			for (auto& Owner : Owners)
			{
				Owner->Edges.reserve(16);
				Owner->Edges.front() = Late;
			}
			FinalizeIncrementalReachabilityAnalysis();
			OnObjectReferencesEliminated().Remove(Handle);
			ASSERT_EQ(GDObjectArray.Resolve(GarbageKey), Garbage);
			ASSERT_EQ(LiveKey.ResolveObjectPtr(), Live);
			ASSERT_EQ(LateKey.ResolveObjectPtr(), Late);
			for (const auto& Owner : Owners)
			{
				EXPECT_TRUE(Changed.contains(Owner.Get()));
				EXPECT_EQ(Owner->Edges.front().Get(), Late);
				EXPECT_EQ(Owner->Edges.back().Get(), nullptr);
				const auto& Value = Owner->Values.at("Nested");
				EXPECT_EQ(Value.StaticReferences[0].Get(), Live);
				EXPECT_EQ(Value.StaticReferences[1].Get(), nullptr);
			}
		}
	}

	TEST(FCoreDObjectReflectionTests, IncrementalPurgeReleasesStorageInTheDestructorStep)
	{
		using namespace Durin;
		using FunctionFixtures::DAlignedAllocationTarget;
		CollectGarbage(EObjectFlags::Standalone);
		FScopedGCOptions Scope({.bAllowIncrementalGather = true, .bAllowParallelGC = false});
		const auto Deleted = DAlignedAllocationTarget::Deallocated;
		const auto Destroyed = DAlignedAllocationTarget::Destroyed;
		auto* Outer = NewObject<DObject>();
		auto* Original = NewObject<DAlignedAllocationTarget>(Outer, "Overwritten");
		ASSERT_EQ(NewObject<DObject>(Outer, "Overwritten"), static_cast<DObject*>(Original));
		(void)NewObject<DAlignedAllocationTarget>(Outer, "Custom");
		CollectGarbage(EObjectFlags::Standalone, false);
		UnhashUnreachableObjects(false);
		while (IsIncrementalPurgePending())
		{
			IncrementalPurgeGarbage(true, 0.0);
			if (DAlignedAllocationTarget::Destroyed == Destroyed + 2)
				EXPECT_EQ(DAlignedAllocationTarget::Deallocated, Deleted + 1);
		}
		EXPECT_EQ(DAlignedAllocationTarget::Destroyed, Destroyed + 2);
		EXPECT_EQ(DAlignedAllocationTarget::Deallocated, Deleted + 1);
		EXPECT_EQ(DAlignedAllocationTarget::DeallocationAlignment, alignof(DAlignedAllocationTarget));
	}

	void CheckDeepOuterChain(bool UseWorkers)
	{
		constexpr uint32 ChainLength = 10000;
		Durin::DObject* Outermost = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey OutermostKey(Outermost);
		Durin::TStrongObjectPtr<Durin::DObject> Pin(OutermostKey.ResolveObjectPtr());
		Durin::DObject* Innermost = Outermost;
		for (uint32 Index = 1; Index < ChainLength; ++Index)
		{
			Innermost = Durin::NewObject<Durin::DObject>(Innermost, Durin::FName("GCDeepOuter"));
		}
		EXPECT_EQ(Pin.Get(), Outermost);
		EXPECT_EQ(Durin::FObjectKey(Pin.Get()), OutermostKey);
		Pin.Reset();
		Durin::AddToRoot(Innermost);
		const Durin::FObjectKey InnermostKey(Innermost);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(OutermostKey), Outermost);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(InnermostKey), Innermost);

		FScopedGCOptions Scope({.ReachabilityTimeLimit = 1.e-12});
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone, false);
		ASSERT_TRUE(Durin::IsIncrementalReachabilityAnalysisPending());
		while (Durin::IsIncrementalReachabilityAnalysisPending())
			Durin::PerformIncrementalReachabilityAnalysis();
		ASSERT_EQ(Durin::GDObjectArray.Resolve(OutermostKey), Outermost);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(InnermostKey), Innermost);
		Durin::RemoveFromRoot(Innermost);
		Durin::ConfigureGarbageCollection({.ReachabilityTimeLimit = 1.e-12, .bAllowIncrementalGather = true, .bAllowParallelGC = UseWorkers});
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone, false);
		ASSERT_TRUE(Durin::IsIncrementalReachabilityAnalysisPending());
		Durin::ConfigureGarbageCollection({.bAllowParallelGC = !UseWorkers});
		Durin::FinalizeIncrementalReachabilityAnalysis();
		ASSERT_TRUE(Durin::IsIncrementalUnhashPending());
		size_t Notified = 0;
		const auto Listener = Durin::OnObjectsPendingDestruction().AddLambda([&](std::span<Durin::DObject* const> Batch) {
			Notified += Batch.size();
			EXPECT_FALSE(Outermost->HasAnyInternalFlags(Durin::EObjectInternalFlags::BeginDestroyed));
		});
		Durin::IncrementalPurgeGarbage(true, 0.0);
		while (Durin::IsIncrementalPurgePending())
			Durin::IncrementalPurgeGarbage(true, 0.002);
		Durin::OnObjectsPendingDestruction().Remove(Listener);
		EXPECT_EQ(Notified, ChainLength);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(OutermostKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(InnermostKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, DeepOuterChainUsesIterativeMarkAndDestroy)
	{
		FGCWorkers Workers;
		ASSERT_TRUE(Workers.Started);
		// The same scheduler and slot population must support either execution mode.
		CheckDeepOuterChain(false);
		CheckDeepOuterChain(true);
	}

	TEST(FCoreDObjectReflectionTests, VectorTObjectPtrPropertiesKeepElementsReachable)
	{

		auto* Owner = Durin::NewObject<DLifecycleReferenceOwnerForTest>();
		Durin::DObject* RawReferencedObject = Durin::NewObject<Durin::DObject>();
		Durin::DObject* ObjectPtrReferencedObjectA = Durin::NewObject<Durin::DObject>();
		Durin::DObject* ObjectPtrReferencedObjectB = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey OwnerKey(Owner);
		const Durin::FObjectKey RawReferencedObjectKey(RawReferencedObject);
		const Durin::FObjectKey ObjectPtrReferencedObjectAKey(ObjectPtrReferencedObjectA);
		const Durin::FObjectKey ObjectPtrReferencedObjectBKey(ObjectPtrReferencedObjectB);
		Owner->RawReferences.push_back(RawReferencedObject);
		Owner->ObjectPtrReferences.push_back(ObjectPtrReferencedObjectA);
		Owner->ObjectPtrReferences.push_back(ObjectPtrReferencedObjectB);
		Durin::AddToRoot(Owner);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		ASSERT_EQ(Durin::GDObjectArray.Resolve(OwnerKey), Owner);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(RawReferencedObjectKey), nullptr);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(ObjectPtrReferencedObjectAKey), ObjectPtrReferencedObjectA);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(ObjectPtrReferencedObjectBKey), ObjectPtrReferencedObjectB);

		Durin::RemoveFromRoot(Owner);
		Durin::MarkAsGarbage(Owner);
	}

	TEST(FCoreDObjectReflectionTests, ForcedCollectionClearsWritableReferencesBeforePurge)
	{
		using namespace Durin;
		auto* Owner = NewObject<DGCReferenceSchemaDerivedForTest>();
		auto* Native = NewObject<DLifecycleReferenceOwnerForTest>();
		auto* Target = NewObject<DObject>();
		AddToRoot(Owner);
		AddToRoot(Native);
		Owner->Nested.Leaf.Reference = Target;
		Owner->ArrayMap.emplace("Target", std::vector<TObjectPtr<DObject>>{Target});
		Native->NativeReference = Target;
		MarkAsGarbage(Target);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(Owner->Nested.Leaf.Reference.Get(), nullptr);
		EXPECT_EQ(Owner->ArrayMap.at("Target")[0].Get(), nullptr);
		EXPECT_EQ(Native->NativeReference, nullptr);
		RemoveFromRoot(Native);
		RemoveFromRoot(Owner);
		CollectGarbage(EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, ParallelMarkDoesNotRetainValuesBehindEliminatedStructKeys)
	{
		using namespace Durin;
		FGCWorkers Workers;
		ASSERT_TRUE(Workers.Started);
		FScopedGCOptions Scope({.bAllowParallelGC = true});
		auto* RemovedKey = NewObject<DObject>();
		auto* LiveKey = NewObject<DObject>();
		auto* RemovedValue = NewObject<DObject>();
		auto* LiveValue = NewObject<DObject>();
		const FObjectKey Removed(RemovedValue);
		const FObjectKey Live(LiveValue);
		std::vector<TStrongObjectPtr<DGCReferenceSchemaDerivedForTest>> Owners;
		for (size_t Index = 0; Index < 512; ++Index)
		{
			auto& Owner = Owners.emplace_back(NewObject<DGCReferenceSchemaDerivedForTest>());
			Owner->StructKeyMap.emplace(FGCReferenceLeafForTest{RemovedKey}, RemovedValue);
			Owner->StructKeyMap.emplace(FGCReferenceLeafForTest{LiveKey}, LiveValue);
		}
		MarkAsGarbage(RemovedKey);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.Resolve(Removed), nullptr);
		ASSERT_EQ(Live.ResolveObjectPtr(), LiveValue);
		for (const auto& Owner : Owners)
		{
			ASSERT_EQ(Owner->StructKeyMap.size(), 1u);
			EXPECT_EQ(Owner->StructKeyMap.at(FGCReferenceLeafForTest{LiveKey}).Get(), LiveValue);
		}
	}

	TEST(FCoreDObjectReflectionTests, ForcedCollectionRemovesStructKeysAndClearsMappedValues)
	{
		using namespace Durin;
		TStrongObjectPtr<DGCReferenceSchemaDerivedForTest> Owner(NewObject<DGCReferenceSchemaDerivedForTest>());
		auto& Map = Owner->StructKeyMap;
		auto* KeyOnly = NewObject<DObject>();
		const FObjectKey KeyOnlyIdentity(KeyOnly);
		Owner->KeyOnlyMap.emplace(FGCReferenceLeafForTest{KeyOnly}, 42);
		auto* First = NewObject<DObject>();
		auto* Second = NewObject<DObject>();
		auto* Survivor = NewObject<DObject>();
		const FObjectKey SurvivorKey(Survivor);
		Map.emplace(FGCReferenceLeafForTest{First}, nullptr);
		Map.emplace(FGCReferenceLeafForTest{Second}, nullptr);
		Map.emplace(FGCReferenceLeafForTest{Survivor}, First);
		Map.emplace(FGCReferenceLeafForTest{}, nullptr);

		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_EQ(Map.size(), 4u);
		ASSERT_EQ(KeyOnlyIdentity.ResolveObjectPtr(), KeyOnly);
		MarkAsGarbage(KeyOnly);
		ASSERT_EQ(SurvivorKey.ResolveObjectPtr(), Survivor);
		MarkAsGarbage(First);
		MarkAsGarbage(Second);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_EQ(Map.size(), 2u);
		EXPECT_TRUE(Owner->KeyOnlyMap.empty());
		EXPECT_EQ(GDObjectArray.Resolve(KeyOnlyIdentity), nullptr);
		EXPECT_TRUE(Map.contains(FGCReferenceLeafForTest{}));
		ASSERT_EQ(SurvivorKey.ResolveObjectPtr(), Survivor);
		ASSERT_TRUE(Map.contains(FGCReferenceLeafForTest{Survivor}));
		EXPECT_EQ(Map.at(FGCReferenceLeafForTest{Survivor}).Get(), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ReferencerQueryCountsEdgesAndReportsEachOwningMemberOnce)
	{
		using namespace Durin;
		auto* Target = NewObject<DObject>();
		auto* Owner = NewObject<DGCReferenceSchemaDerivedForTest>();
		Owner->BaseReference = Target;
		Owner->RawReference = Target;
		Owner->StructArray.resize(2);
		Owner->StructArray[0].StaticReferences[1] = Target;
		Owner->StructArray[1].Reference = Target;
		Owner->ArrayMap["Values"].emplace_back(Target);
		auto* Custom = NewObject<DLifecycleReferenceOwnerForTest>();
		Custom->NativeReference = Target;
		Custom->ObjectPtrReference = Target;

		FReferencerInformationList References;
		const std::array<DObject*, 1> Roots{Custom};
		FindObjectReferencers(Target, Roots, References);
		ASSERT_EQ(References.ExternalReferences.size(), 1u);
		const auto& External = References.ExternalReferences.front();
		EXPECT_EQ(External.Referencer.Get(), Owner);
		EXPECT_EQ(External.TotalReferences, 4);
		EXPECT_EQ(External.ReferencingProperties, (std::vector<const FProperty*>{
			Owner->GetClass()->FindPropertyByName("BaseReference"),
			Owner->GetClass()->FindPropertyByName("StructArray"),
			Owner->GetClass()->FindPropertyByName("ArrayMap")}));
		ASSERT_EQ(References.InternalReferences.size(), 1u);
		const auto& Internal = References.InternalReferences.front();
		EXPECT_EQ(Internal.Referencer.Get(), Custom);
		EXPECT_EQ(Internal.TotalReferences, 2);
		EXPECT_EQ(Internal.ReferencingProperties, (std::vector<const FProperty*>{
			Custom->GetClass()->FindPropertyByName("ObjectPtrReference")}));
	}

	TEST(FCoreDObjectReflectionTests, NativeEdgesDoNotInheritSkippedOrCompletedMemberScopes)
	{
		using namespace Durin;
		auto* Target = NewObject<DObject>();
		auto* Owner = NewObject<DLifecycleReferenceOwnerForTest>();
		Owner->NativeReference = Target;
		Owner->ObjectPtrReference = Target;
		Owner->bCollectMembers = false;
		FReferencerInformationList References;
		FindObjectReferencers(Target, {}, References);
		ASSERT_EQ(References.ExternalReferences.size(), 1u);
		EXPECT_EQ(References.ExternalReferences.front().TotalReferences, 1);
		EXPECT_TRUE(References.ExternalReferences.front().ReferencingProperties.empty());

		Owner->bCollectMembers = true;
		Owner->ObjectPtrReference = nullptr;
		FindObjectReferencers(Target, {}, References);
		ASSERT_EQ(References.ExternalReferences.size(), 1u);
		EXPECT_EQ(References.ExternalReferences.front().TotalReferences, 1);
		EXPECT_TRUE(References.ExternalReferences.front().ReferencingProperties.empty());
	}

	TEST(FCoreDObjectReflectionTests, CompiledReferenceSchemaTraversesInheritanceStructsArraysAndMaps)
	{
		ASSERT_TRUE(DGCReferenceSchemaDerivedForTest::StaticClass()->ArePropertiesLinked());
		ASSERT_TRUE(DGCReferenceSchemaBaseForTest::StaticClass()->ArePropertiesLinked());
		ASSERT_TRUE(GetNestedStructIdentity()->ArePropertiesLinked());

		auto* Owner = Durin::NewObject<DGCReferenceSchemaDerivedForTest>();
		Durin::DObject* SharedReference = Durin::NewObject<Durin::DObject>();
		Durin::DObject* RawReference = Durin::NewObject<Durin::DObject>();
		Durin::DObject* NestedReference = Durin::NewObject<Durin::DObject>();
		Durin::DObject* StaticReferenceA = Durin::NewObject<Durin::DObject>();
		Durin::DObject* StaticReferenceB = Durin::NewObject<Durin::DObject>();
		Durin::DObject* StructArrayReference = Durin::NewObject<Durin::DObject>();
		Durin::DObject* NestedArrayReference = Durin::NewObject<Durin::DObject>();
		Durin::DObject* DirectMapReference = Durin::NewObject<Durin::DObject>();
		Durin::DObject* ArrayMapReference = Durin::NewObject<Durin::DObject>();
		EnsurePackageTestMount();
		Durin::FPackagePath SoftAssetPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/CoreTests/GCSchemaSoft", SoftAssetPath));
		Durin::DPackage* SoftPackage = Durin::CreatePackage(SoftAssetPath);
		Durin::DObject* SoftReference =
			Durin::NewObject<Durin::DObject>(SoftPackage, Durin::FName("GCSchemaSoft"));
		const Durin::FObjectKey OwnerKey(Owner);
		const Durin::FObjectKey SharedReferenceKey(SharedReference);
		const Durin::FObjectKey RawReferenceKey(RawReference);
		const Durin::FObjectKey NestedReferenceKey(NestedReference);
		const Durin::FObjectKey StaticReferenceAKey(StaticReferenceA);
		const Durin::FObjectKey StaticReferenceBKey(StaticReferenceB);
		const Durin::FObjectKey StructArrayReferenceKey(StructArrayReference);
		const Durin::FObjectKey NestedArrayReferenceKey(NestedArrayReference);
		const Durin::FObjectKey DirectMapReferenceKey(DirectMapReference);
		const Durin::FObjectKey ArrayMapReferenceKey(ArrayMapReference);
		const Durin::FObjectKey SoftPackageKey(SoftPackage);
		const Durin::FObjectKey SoftReferenceKey(SoftReference);

		Owner->BaseReference = SharedReference;
		Owner->DuplicateReference = SharedReference;
		Owner->RawReference = RawReference;
		Owner->Nested.Leaf.Reference = NestedReference;
		Owner->Nested.Leaf.StaticReferences[0] = StaticReferenceA;
		Owner->Nested.Leaf.StaticReferences[1] = StaticReferenceB;
		Owner->StructArray.resize(1);
		Owner->StructArray[0].Reference = StructArrayReference;
		Owner->NestedArrays = {{}, {NestedArrayReference}};
		Owner->DirectMap.emplace("Null", nullptr);
		Owner->DirectMap.emplace("Reference", DirectMapReference);
		Owner->ArrayMap.emplace("Empty", std::vector<Durin::TObjectPtr<Durin::DObject>>{});
		Owner->ArrayMap.emplace("Reference", std::vector<Durin::TObjectPtr<Durin::DObject>>{ArrayMapReference});
		ASSERT_TRUE(Owner->SoftReference.TrySetObject(SoftReference));
		Durin::AddToRoot(Owner);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		ASSERT_EQ(Durin::GDObjectArray.Resolve(OwnerKey), Owner);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(SharedReferenceKey), SharedReference);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(RawReferenceKey), nullptr);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(NestedReferenceKey), NestedReference);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(StaticReferenceAKey), StaticReferenceA);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(StaticReferenceBKey), StaticReferenceB);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(StructArrayReferenceKey), StructArrayReference);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(NestedArrayReferenceKey), NestedArrayReference);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(DirectMapReferenceKey), DirectMapReference);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(ArrayMapReferenceKey), ArrayMapReference);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(SoftReferenceKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(SoftPackageKey), nullptr);

		Durin::RemoveFromRoot(Owner);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(OwnerKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(SharedReferenceKey), nullptr);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(ArrayMapReferenceKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, MapPropertySupportsEditorMutationOperations)
	{
		auto* Owner = Durin::NewObject<DGCReferenceSchemaDerivedForTest>();
		auto* Property = static_cast<Durin::FMapProperty*>(Owner->GetClass()->FindPropertyByName("DirectMap"));
		ASSERT_NE(Property, nullptr);
		ASSERT_TRUE(Property->HasMapOps());

		const std::string InitialKey = "Initial";
		Durin::TObjectPtr<Durin::DObject> InitialValue;
		Property->Insert(Owner, &InitialKey, &InitialValue);
		ASSERT_EQ(Property->Num(Owner), 1u);
		EXPECT_TRUE(Property->Contains(Owner, &InitialKey));

		Durin::DObject* ReferencedObject = Durin::NewObject<Durin::DObject>();
		Durin::FMutableMapEntry Entry;
		ASSERT_EQ(Property->FindMutableEntry(Owner, &InitialKey, Entry), Durin::EContainerOpResult::Success);
		EXPECT_EQ(Entry.Key, &Owner->DirectMap.find(InitialKey)->first);
		auto* MutableValue = static_cast<Durin::TObjectPtr<Durin::DObject>*>(Entry.Value);
		ASSERT_NE(MutableValue, nullptr);
		*MutableValue = ReferencedObject;
		EXPECT_EQ(Owner->DirectMap.at(InitialKey).Get(), ReferencedObject);

		const std::string RenamedKey = "Renamed";
		EXPECT_TRUE(Property->RenameKey(Owner, &InitialKey, &RenamedKey));
		EXPECT_FALSE(Property->Contains(Owner, &InitialKey));
		EXPECT_EQ(Property->FindMutableEntry(Owner, &InitialKey, Entry), Durin::EContainerOpResult::NotFound);
		EXPECT_EQ(Entry.Key, nullptr);
		EXPECT_EQ(Entry.Value, nullptr);
		EXPECT_EQ(Owner->DirectMap.at(RenamedKey).Get(), ReferencedObject);
		const std::string OtherKey = "Other";
		ASSERT_TRUE(Property->Insert(Owner, &OtherKey, &InitialValue));
		const auto Collision = Property->RenameKey(Owner, &RenamedKey, &OtherKey);
		EXPECT_EQ(Collision.error().Code, Durin::EContainerOpResult::DuplicateKey);
		EXPECT_EQ(Collision.error().Operation, Durin::EPropertyContainerOperation::RenameKey);
		EXPECT_EQ(Collision.error().PropertyName, "DirectMap");
		EXPECT_EQ(Owner->DirectMap.at(RenamedKey).Get(), ReferencedObject);
		EXPECT_EQ(Owner->DirectMap.size(), 2u);
		const auto Missing = Property->RenameKey(Owner, &InitialKey, &OtherKey);
		EXPECT_EQ(Missing.error().Code, Durin::EContainerOpResult::NotFound);
		const auto InvalidIndex = Property->Insert(Owner, &InitialKey, &InitialValue, 1);
		EXPECT_EQ(InvalidIndex.error().Code, Durin::EContainerOpResult::OutOfRange);
		EXPECT_EQ(InvalidIndex.error().ArrayIndex, 1u);
		EXPECT_EQ(InvalidIndex.error().ArrayDim, 1u);
		EXPECT_EQ(Owner->DirectMap.size(), 2u);
		EXPECT_TRUE(Property->Remove(Owner, &OtherKey));
		EXPECT_TRUE(Property->Remove(Owner, &RenamedKey));
		EXPECT_TRUE(Owner->DirectMap.empty());

		const std::string ClearKey = "Clear";
		Property->Insert(Owner, &ClearKey, &InitialValue);
		ASSERT_EQ(Property->Num(Owner), 1u);
		Property->Clear(Owner);
		EXPECT_TRUE(Owner->DirectMap.empty());

		Durin::MarkAsGarbage(Owner);
		Durin::MarkAsGarbage(ReferencedObject);
	}

	TEST(FCoreDObjectReflectionTests, PropertyValueIteratorVisitsNestedStorageAndFixedArrays)
	{
		auto* Owner = Durin::NewObject<DEditorOnlyArchiveOwnerForTest>();
		Durin::FPropertyValueIterator It(Owner->GetClass(), Owner);
		std::vector<int32> Values;
		std::vector<const void*> FixedValues;
		bool SawMapKey = false;
		for (; It; ++It)
		{
			const auto Chain = It.GetPropertyChain();
			ASSERT_FALSE(Chain.empty());
			EXPECT_EQ(Chain.back(), It.Key());
			if (It.Key()->GetKind() == Durin::DurinCodeGen::EPropertyGenFlags::Int32)
				Values.push_back(*static_cast<const int32*>(It.Value()));
			if (It.Key()->NamePrivate == Durin::FName("Fixed"))
			{
				EXPECT_EQ(It.GetStaticArrayIndex(), FixedValues.size());
				FixedValues.push_back(It.Value());
			}
			if (It.Key()->NamePrivate == Durin::FName("Map_Key"))
			{
				SawMapKey = true;
				EXPECT_EQ(*static_cast<const std::string*>(It.Value()), "Value");
				ASSERT_EQ(Chain.size(), 2);
				EXPECT_EQ(Chain.front()->NamePrivate, Durin::FName("Map"));
			}
		}
		EXPECT_EQ(Values, (std::vector<int32>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}));
		EXPECT_EQ(FixedValues, (std::vector<const void*>{&Owner->Fixed[0], &Owner->Fixed[1]}));
		EXPECT_TRUE(SawMapKey);
		EXPECT_EQ(It.GetStatus(), Durin::EContainerOpResult::Success);
		EXPECT_EQ(It.Key(), nullptr);
		EXPECT_EQ(It.Value(), nullptr);
		EXPECT_TRUE(It.GetPropertyChain().empty());
		++It;
		EXPECT_FALSE(It);
	}

	TEST(FCoreDObjectReflectionTests, PropertyValueIteratorSkipsOnlyCurrentSubtree)
	{
		auto* Owner = Durin::NewObject<DEditorOnlyArchiveOwnerForTest>();
		auto* Fixed = Owner->GetClass()->FindPropertyByName("Fixed");
		Durin::FPropertyValueIterator It(Fixed, Owner);
		ASSERT_TRUE(It);
		It.SkipRecursiveProperty();
		++It;
		ASSERT_TRUE(It);
		EXPECT_EQ(It.Key(), Fixed);
		EXPECT_EQ(It.GetStaticArrayIndex(), 1);
		++It;
		ASSERT_TRUE(It);
		EXPECT_EQ(It.Value(), &Owner->Fixed[1].RuntimeValue);
		EXPECT_EQ(It.GetPropertyChain(), (std::vector<const Durin::FProperty*>{Fixed, It.Key()}));
		Durin::FPropertyValueIterator Shallow(Fixed, Owner, {.bRecursive = false});
		size_t Count = 0;
		for (; Shallow; ++Shallow) ++Count;
		EXPECT_EQ(Count, 2);
		Owner->Array.clear();
		Durin::FPropertyValueIterator Empty(Owner->GetClass()->FindPropertyByName("Array"), Owner);
		ASSERT_TRUE(Empty);
		++Empty;
		EXPECT_FALSE(Empty);
		EXPECT_EQ(Empty.GetStatus(), Durin::EContainerOpResult::Success);
	}

	TEST(FCoreDObjectReflectionTests, PropertyValueIteratorReportsInvalidAndUnsupportedStorage)
	{
		using namespace Durin;
		FPropertyValueIterator Empty;
		EXPECT_FALSE(Empty);
		EXPECT_EQ(Empty.GetStatus(), EContainerOpResult::Success);
		FPropertyValueIterator Invalid(static_cast<const FProperty*>(nullptr), nullptr);
		EXPECT_FALSE(Invalid);
		EXPECT_EQ(Invalid.GetStatus(), EContainerOpResult::InvalidInput);
		FNumericProperty Inner({}, "Inner", EObjectFlags::NoFlags, EPropertyFlags::None,
			1, 0, sizeof(int32), DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
		FArrayOps Ops;
		Ops.ContainerSize = sizeof(int32);
		Ops.ContainerAlignment = alignof(int32);
		Ops.Initialize = [](void* Value) { std::construct_at(static_cast<int32*>(Value)); };
		Ops.Destroy = [](void* Value) { std::destroy_at(static_cast<int32*>(Value)); };
		FArrayProperty Array({}, "Array", EObjectFlags::NoFlags, EPropertyFlags::None,
			1, 0, sizeof(int32), DurinCodeGen::EPropertyGenFlags::Array, nullptr, &Ops);
		Array.SetInner(&Inner);
		int32 Storage = 0;
		FPropertyValueIterator It(&Array, &Storage);
		ASSERT_TRUE(It);
		++It;
		EXPECT_FALSE(It);
		EXPECT_EQ(It.GetStatus(), EContainerOpResult::Unsupported);
		Ops.Flags = EArrayOpsFlags::ConstTraversal;
		Ops.VisitConst = [](const void* Value, FArrayConstVisitor Visitor, void* Context) {
			Visitor(Context, 0, Value);
			return EContainerOpResult::BackendRejected;
		};
		FPropertyValueIterator Failed(&Array, &Storage);
		++Failed;
		EXPECT_FALSE(Failed);
		EXPECT_EQ(Failed.GetStatus(), EContainerOpResult::BackendRejected);
		EXPECT_TRUE(Failed.GetPropertyChain().empty());
	}

	TEST(FCoreDObjectReflectionTests, PropertyValueIteratorHandlesDeepStorageWithoutRecursiveCalls)
	{
		using namespace Durin;
		struct FNode { const FNode* Next = nullptr; };
		std::vector<FNode> Nodes(4096);
		for (size_t Index = 1; Index < Nodes.size(); ++Index) Nodes[Index - 1].Next = &Nodes[Index];
		FArrayOps Ops;
		Ops.ContainerSize = sizeof(FNode);
		Ops.ContainerAlignment = alignof(FNode);
		Ops.Initialize = [](void* Value) { std::construct_at(static_cast<FNode*>(Value)); };
		Ops.Destroy = [](void* Value) { std::destroy_at(static_cast<FNode*>(Value)); };
		Ops.Flags = EArrayOpsFlags::ConstTraversal;
		Ops.VisitConst = [](const void* Value, FArrayConstVisitor Visitor, void* Context) {
			if (const auto* Next = static_cast<const FNode*>(Value)->Next) Visitor(Context, 0, Next);
			return EContainerOpResult::Success;
		};
		FArrayProperty Array({}, "Children", EObjectFlags::NoFlags, EPropertyFlags::None,
			1, 0, sizeof(FNode), DurinCodeGen::EPropertyGenFlags::Array, nullptr, &Ops);
		Array.SetInner(&Array);
		FPropertyValueIterator It(&Array, Nodes.data());
		size_t Count = 0;
		for (; It; ++It)
		{
			ASSERT_LT(Count, Nodes.size());
			EXPECT_EQ(It.Value(), &Nodes[Count++]);
		}
		EXPECT_EQ(Count, Nodes.size());
		EXPECT_EQ(It.GetStatus(), EContainerOpResult::Success);
		Array.SetInner(nullptr);
	}

	TEST(FCoreDObjectReflectionTests, PropertyValueIteratorHonorsInheritanceDeprecationAndAccessors)
	{
		using namespace Durin;
		DGCReferenceSchemaBaseForTest::StaticClass();
		auto* Owner = NewObject<DGCReferenceSchemaDerivedForTest>();
		FPropertyValueIterator Inherited(Owner->GetClass(), Owner, {.bRecursive = false});
		ASSERT_TRUE(Inherited);
		EXPECT_EQ(Inherited.Key()->NamePrivate, FName("BaseReference"));
		EXPECT_EQ(Inherited.Value(), &Owner->BaseReference);
		FPropertyValueIterator Own(Owner->GetClass(), Owner, {.bRecursive = false, .Scope = Durin::EPropertyScope::DeclaredOnly});
		for (; Own; ++Own)
		{
			EXPECT_NE(Own.Key()->NamePrivate, FName("BaseReference"));
			EXPECT_NE(Own.Key()->NamePrivate, FName("RawReference"));
		}
		FNumericProperty Property({}, "Value_DEPRECATED", EObjectFlags::NoFlags, EPropertyFlags::Deprecated,
			2, 0, sizeof(int32), DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
		Property.InitializeDeprecation();
		Property.SetValueAccessors(nullptr, [](const void* Container, uint32 Index) -> const void* {
			return &static_cast<const int32*>(Container)[2 - Index];
		});
		const int32 Values[]{0, 11, 22};
		FPropertyValueIterator Filtered(&Property, Values, {.bIncludeDeprecated = false});
		EXPECT_FALSE(Filtered);
		EXPECT_EQ(Filtered.GetStatus(), EContainerOpResult::Success);
		FPropertyValueIterator All(&Property, Values);
		ASSERT_TRUE(All);
		EXPECT_EQ(All.Value(), &Values[2]);
		++All;
		ASSERT_TRUE(All);
		EXPECT_EQ(All.Value(), &Values[1]);
	}

	TEST(FCoreDObjectReflectionTests, PropertyValueIteratorFiltersLeavesAndReportsContainerPaths)
	{
		using namespace Durin;
		auto* Owner = NewObject<DEditorOnlyArchiveOwnerForTest>();
		Owner->Array.push_back({13, 14});
		FPropertyValueIterator It(Owner->GetClass(), Owner, {.Kind = DurinCodeGen::EPropertyGenFlags::Int32});
		std::vector<std::string> Paths;
		std::vector<const FProperty*> Chain;
		std::vector<FPropertyValuePathEntry> Path;
		for (; It; ++It)
		{
			EXPECT_EQ(It.Key()->GetKind(), DurinCodeGen::EPropertyGenFlags::Int32);
			Paths.push_back(It.GetPropertyPathDebugString());
			It.GetPropertyChain(Chain);
			It.GetPropertyPath(Path);
			ASSERT_EQ(Path.size(), Chain.size());
			ASSERT_FALSE(Path.empty());
			EXPECT_EQ(Path.back().Property, It.Key());
			if (Paths.back() == "Array[1].RuntimeValue")
			{
				ASSERT_EQ(Path.size(), 3);
				EXPECT_EQ(Path[1].Kind, EPropertyValuePathKind::ArrayElement);
				EXPECT_EQ(Path[1].ContainerIndex, 1);
			}
			if (Paths.back() == "Map{0}.Value.RuntimeValue")
			{
				ASSERT_EQ(Path.size(), 3);
				EXPECT_EQ(Path[1].Kind, EPropertyValuePathKind::MapValue);
				EXPECT_EQ(Path[1].ContainerIndex, 0);
			}
		}
		EXPECT_EQ(Paths, (std::vector<std::string>{"RuntimeTop", "EditorTop", "Nested.RuntimeValue", "Nested.EditorValue",
			"Fixed[0].RuntimeValue", "Fixed[0].EditorValue", "Fixed[1].RuntimeValue", "Fixed[1].EditorValue",
			"Array[0].RuntimeValue", "Array[0].EditorValue", "Array[1].RuntimeValue", "Array[1].EditorValue",
			"Map{0}.Value.RuntimeValue", "Map{0}.Value.EditorValue"}));
		It.GetPropertyChain(Chain); It.GetPropertyPath(Path);
		EXPECT_TRUE(Chain.empty()); EXPECT_TRUE(Path.empty());
		EXPECT_TRUE(It.GetPropertyPathDebugString().empty());
		EXPECT_EQ(It.GetStatus(), EContainerOpResult::Success);
		FPropertyValueIterator Key(Owner->GetClass()->FindPropertyByName("Map"), Owner,
			{.Kind = DurinCodeGen::EPropertyGenFlags::String});
		ASSERT_TRUE(Key);
		EXPECT_EQ(Key.GetPropertyPathDebugString(), "Map{0}.Key");
	}

	TEST(FCoreDObjectReflectionTests, PropertyValueIteratorAdvancesArraysLazilyAndPreservesErrors)
	{
		using namespace Durin;
		struct FStorage { int32 Values[3]{1, 2, 3}; mutable uint32 Reads = 0; } Storage;
		FArrayOps Ops;
		Ops.ContainerSize = sizeof(FStorage); Ops.ContainerAlignment = alignof(FStorage);
		Ops.Initialize = [](void* P) { std::construct_at(static_cast<FStorage*>(P)); };
		Ops.Destroy = [](void* P) { std::destroy_at(static_cast<FStorage*>(P)); };
		Ops.Flags = EArrayOpsFlags::Count | EArrayOpsFlags::RandomAccess;
		Ops.Num = [](const void*) -> uint64 { return 3; };
		Ops.GetConstAt = [](const void* P, uint64 Index, const void** Out) {
			const auto& S = *static_cast<const FStorage*>(P); ++S.Reads;
			if (Index == 2) return EContainerOpResult::BackendRejected;
			*Out = &S.Values[Index]; return EContainerOpResult::Success;
		};
		Ops.GetMutableAt = [](void*, uint64, void**) { return EContainerOpResult::Unsupported; };
		FNumericProperty Inner({}, "Inner", EObjectFlags::NoFlags, EPropertyFlags::None,
			1, 0, sizeof(int32), DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
		FArrayProperty Array({}, "Values", EObjectFlags::NoFlags, EPropertyFlags::None,
			1, 0, sizeof(FStorage), DurinCodeGen::EPropertyGenFlags::Array, nullptr, &Ops);
		Array.SetInner(&Inner);
		FPropertyValueIterator It(&Array, &Storage, {.Kind = DurinCodeGen::EPropertyGenFlags::Int32});
		ASSERT_TRUE(It); EXPECT_EQ(Storage.Reads, 1); EXPECT_EQ(It.Value(), &Storage.Values[0]);
		++It;
		ASSERT_TRUE(It); EXPECT_EQ(Storage.Reads, 2); EXPECT_EQ(It.Value(), &Storage.Values[1]);
		EXPECT_EQ(It.GetPropertyPathDebugString(), "Values[1]");
		++It;
		EXPECT_FALSE(It); EXPECT_EQ(Storage.Reads, 3);
		EXPECT_EQ(It.GetStatus(), EContainerOpResult::BackendRejected);
		FPropertyValueIterator Skipped(&Array, &Storage);
		Skipped.SkipRecursiveProperty(); ++Skipped;
		EXPECT_FALSE(Skipped); EXPECT_EQ(Storage.Reads, 3);
	}

	TEST(FCoreDObjectReflectionTests, EditorOnlyFilteringRecursesThroughStructContainers)
	{
		class FFieldRecordingArchive final : public Durin::FObjectArchive
		{
		public:
			explicit FFieldRecordingArchive(bool bFilterEditorOnly)
				: FObjectArchive({
					.Direction = Durin::EArchiveDirection::Save,
					.Purpose = Durin::EArchivePurpose::AuthoredPackage,
					.bFilterEditorOnly = bFilterEditorOnly})
			{
			}
			auto SerializeRawBytes(Durin::FMutableByteView) -> void override {}
			std::vector<Durin::FName> Fields;
		protected:
			auto OnEnterField(const Durin::FArchiveFieldView& Field) -> void override
			{
				ASSERT_NE(Field.Property, nullptr);
				EXPECT_EQ(Field.Name, Field.Property->NamePrivate);
				const auto Segments = GetSerializedPropertyChain().GetSegments();
				ASSERT_FALSE(Segments.empty());
				EXPECT_EQ(Segments.back().Name, Field.Name);
				EXPECT_EQ(Segments.back().DeclaringType, Field.DeclaringType);
				Fields.push_back(Field.Name);
			}
		};

		auto* Owner = Durin::NewObject<DEditorOnlyArchiveOwnerForTest>();
		auto Serialize = [&](FFieldRecordingArchive& Archive) {
			auto Scope = Archive.EnterObject(*Owner);
			Owner->Serialize(Archive);
			ASSERT_FALSE(Archive.IsError()) << Archive.GetError();
		};
		FFieldRecordingArchive Authored(false);
		Serialize(Authored);
		FFieldRecordingArchive Filtered(true);
		Serialize(Filtered);

		EXPECT_EQ(std::ranges::count(Authored.Fields, Durin::FName("EditorTop")), 1u);
		EXPECT_EQ(std::ranges::count(Filtered.Fields, Durin::FName("EditorTop")), 0u);
		EXPECT_EQ(std::ranges::count(Authored.Fields, Durin::FName("EditorValue")), 5u);
		EXPECT_EQ(std::ranges::count(Filtered.Fields, Durin::FName("EditorValue")), 0u);
		EXPECT_EQ(std::ranges::count(Authored.Fields, Durin::FName("RuntimeValue")), 5u);
		EXPECT_EQ(std::ranges::count(Filtered.Fields, Durin::FName("RuntimeValue")), 5u);
		Durin::MarkAsGarbage(Owner);
	}

	TEST(FCoreDObjectReflectionTests, DuplicateTracksOnlyActiveReflectedAndNativeFields)
	{
		using namespace Durin;
		auto* Owner = NewObject<DEditorOnlyArchiveOwnerForTest>();
		auto* Property = Owner->GetClass()->FindPropertyByName(FName("RuntimeTop"), EPropertyScope::DeclaredOnly);
		ASSERT_NE(Property, nullptr);
		const auto Type = Owner->GetClass()->GetQualifiedName();
		auto Visit = [&](FObjectArchive& Archive) {
			auto Object = Archive.EnterObject(*Owner);
			Archive.MarkBaseReflectedFieldsSerialized();
			const auto& Chain = Archive.GetSerializedPropertyChain();
			{
				auto Reflected = Archive.EnterField(*Property);
				ASSERT_EQ(Chain.GetSegments().size(), 1u);
				EXPECT_EQ(Chain.GetSegments().front().DeclaringType, Type);
				EXPECT_EQ(Chain.GetSegments().front().Name, Property->NamePrivate);
			}
			auto Native = Archive.EnterField({.DeclaringType = Type, .Name = Property->NamePrivate});
			ASSERT_EQ(Chain.GetSegments().size(), 1u);
			EXPECT_EQ(Chain.GetSegments().front().Name, Property->NamePrivate);
		};
		FByteBuffer Bytes;
		FObjectMemoryWriter Writer(Bytes, EArchivePurpose::Duplicate);
		Visit(Writer);
		EXPECT_FALSE(Writer.IsError());
		FObjectMemoryReader Reader(Bytes, EArchivePurpose::Duplicate);
		Visit(Reader);
		EXPECT_FALSE(Reader.IsError());
		MarkAsGarbage(Owner);
	}

	TEST(FCoreDObjectReflectionTests, DuplicateArchiveRemapsInternalReferencesAndSharesExternal)
	{
		auto* Source = Durin::NewObject<DLifecycleReferenceOwnerForTest>();
		auto* Inner = Durin::NewObject<DLifecycleReferenceOwnerForTest>(
			Source, Durin::FName("DuplicateArchiveInner"));
		Durin::DObject* External = Durin::NewObject<Durin::DObject>();
		auto* NewOuter = Durin::NewObject<Durin::DObject>();
		Source->Value = 37;
		Source->bEnabled = true;
		Source->Label = "Duplicated";
		Source->Scores = {7, 11, 42};
		Source->Tags = {"Alpha", "Beta"};
		Source->Modes = {EReflectedEnumForTest::A, EReflectedEnumForTest::B};
		Source->ScoreGroups = {{1, 2}, {3, 5, 8}};
		Source->TransientValue = 99;
		Source->NativeScalar = 41;
		Source->NativeStruct = {19, Durin::FName("NativeStructLabel")};
		Source->NativeValues = {2, 4, 8, 16};
		EnsurePackageTestMount();
		ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/CoreTests/SoftDuplicate.Asset", Source->NativeSoftReference));
		Source->ObjectPtrReferences = {Inner, External};
		Source->SerializedNativeReference = Inner;
		Source->ObjectPtrReference = Inner;
		Source->WeakReference = Inner;
		Source->WeakExternal = External;
		Source->WeakReferences = {Inner, External};
		Source->WeakMap.emplace("Internal", Inner);
		Source->WeakMap.emplace("External", External);
		Source->WeakNested.Reference = Inner;
		Source->WeakNestedArray = {{Inner}, {External}};
		Inner->SerializedNativeReference = External;

		std::unordered_map<Durin::DObject*, Durin::DObject*> Duplicates;
		auto* Duplicate = Durin::Cast<DLifecycleReferenceOwnerForTest>(
			Durin::DuplicateObject(Source, NewOuter, Durin::FName("DuplicateArchiveResult"),
				&Duplicates).value());
		ASSERT_NE(Duplicate, nullptr);
		ASSERT_TRUE(Duplicates.contains(Inner));
		auto* DuplicateInner = Durin::Cast<DLifecycleReferenceOwnerForTest>(Duplicates[Inner]);
		ASSERT_NE(DuplicateInner, nullptr);
		EXPECT_EQ(Duplicate->Value, 37);
		EXPECT_TRUE(Duplicate->bEnabled);
		EXPECT_EQ(Duplicate->Label, "Duplicated");
		EXPECT_EQ(Duplicate->Scores, Source->Scores);
		EXPECT_EQ(Duplicate->Tags, Source->Tags);
		EXPECT_EQ(Duplicate->Modes, Source->Modes);
		EXPECT_EQ(Duplicate->ScoreGroups, Source->ScoreGroups);
		EXPECT_EQ(Duplicate->TransientValue, 0);
		EXPECT_EQ(Duplicate->NativeScalar, 41);
		EXPECT_EQ(Duplicate->NativeStruct.Value, 19);
		EXPECT_EQ(Duplicate->NativeStruct.Label, Durin::FName("NativeStructLabel"));
		EXPECT_EQ(Duplicate->NativeValues, Source->NativeValues);
		EXPECT_EQ(Duplicate->NativeSoftReference, Source->NativeSoftReference);
		EXPECT_EQ(Duplicate->ObjectPtrReference.Get(), DuplicateInner);
		ASSERT_EQ(Duplicate->ObjectPtrReferences.size(), 2u);
		EXPECT_EQ(Duplicate->ObjectPtrReferences[0].Get(), DuplicateInner);
		EXPECT_EQ(Duplicate->ObjectPtrReferences[1].Get(), External);
		EXPECT_EQ(Duplicate->SerializedNativeReference, DuplicateInner);
		EXPECT_EQ(Duplicate->WeakReference.Get(), DuplicateInner);
		EXPECT_EQ(Duplicate->WeakExternal.Get(), External);
		ASSERT_EQ(Duplicate->WeakReferences.size(), 2u);
		EXPECT_EQ(Duplicate->WeakReferences[0].Get(), DuplicateInner);
		EXPECT_EQ(Duplicate->WeakReferences[1].Get(), External);
		EXPECT_EQ(Duplicate->WeakMap.at("Internal").Get(), DuplicateInner);
		EXPECT_EQ(Duplicate->WeakMap.at("External").Get(), External);
		EXPECT_EQ(Duplicate->WeakNested.Reference.Get(), DuplicateInner);
		ASSERT_EQ(Duplicate->WeakNestedArray.size(), 2u);
		EXPECT_EQ(Duplicate->WeakNestedArray[0].Reference.Get(), DuplicateInner);
		EXPECT_EQ(Duplicate->WeakNestedArray[1].Reference.Get(), External);
		EXPECT_EQ(DuplicateInner->SerializedNativeReference, External);
		EXPECT_EQ(Duplicate->PostLoadCallCount, 1);
		EXPECT_EQ(DuplicateInner->PostLoadCallCount, 1);
		EXPECT_EQ(Source->SerializePurposes.back(), Durin::EArchivePurpose::Duplicate);
		EXPECT_EQ(Duplicate->SerializePurposes.back(), Durin::EArchivePurpose::Duplicate);

		EXPECT_EQ(Source->LastDuplicateMode, Durin::EDuplicateMode::Normal);
		EXPECT_EQ(Duplicate->LastDuplicateMode, Durin::EDuplicateMode::Normal);
		Duplicates.emplace(External, External);
		const auto PlayCopy = Durin::StaticDuplicateObjectEx({.SourceObject = Source, .DestOuter = NewOuter,
			.DestName = Durin::FName("PlayCopy"), .CreatedObjects = &Duplicates, .DuplicateMode = Durin::EDuplicateMode::PIE});
		ASSERT_TRUE(PlayCopy.has_value());
		EXPECT_EQ(Inner->LastDuplicateMode, Durin::EDuplicateMode::PIE);
		EXPECT_EQ(Durin::Cast<DLifecycleReferenceOwnerForTest>(Duplicates.at(Inner))->LastDuplicateMode, Durin::EDuplicateMode::PIE);

		EXPECT_EQ(Duplicates.at(External), External);
		EXPECT_EQ(Duplicates.at(Source), *PlayCopy);
		EXPECT_EQ(Durin::Cast<DLifecycleReferenceOwnerForTest>(*PlayCopy)->PostLoadCallCount, 1);
		EXPECT_EQ(Durin::Cast<DLifecycleReferenceOwnerForTest>(Duplicates.at(Inner))->PostLoadCallCount, 1);

		Durin::MarkAsGarbage(Source);
		Durin::MarkAsGarbage(External);
		Durin::MarkAsGarbage(NewOuter);
	}

	TEST(FCoreDObjectReflectionTests, DuplicateDiscoversWeakTargetsButNotScratchOrSoftOnlyChildren)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/DuplicateSoft", Path));
		auto* Package = CreatePackage(Path);
		auto* Root = NewObject<DLifecycleReferenceOwnerForTest>(Package, "Original");
		auto* Child = NewObject<DLifecycleReferenceOwnerForTest>(Root, "WeakOnly");
		auto* Scratch = NewObject<DLifecycleReferenceOwnerForTest>(Root, "Scratch");
		auto* Expired = NewObject<DObject>(Root, "Expired");
		Root->WeakReferences = {Child, Expired};
		MarkAsGarbage(Expired);
		FSoftObjectPtr Soft;
		ASSERT_TRUE(Soft.TrySetObject(Child));
		Root->NativeSoftReference = Soft.ToSoftObjectPath();
		ASSERT_TRUE(Soft.TrySetObject(Scratch));
		Child->NativeSoftReference = Soft.ToSoftObjectPath();
		const int Before = DLifecycleReferenceOwnerForTest::ConstructionCount;
		std::unordered_map<DObject*, DObject*> Copies;
		auto Copy = DuplicateObject(Root, Package, "Copy", &Copies);
		ASSERT_TRUE(Copy) << ToString(Copy.error());
		EXPECT_EQ(DLifecycleReferenceOwnerForTest::ConstructionCount - Before, 2);
		EXPECT_EQ(Copies.size(), 2u);
		EXPECT_FALSE(Copies.contains(Scratch));
		EXPECT_TRUE(Scratch->SerializePurposes.empty());
		EXPECT_EQ(Scratch->PostLoadCallCount, 0);
		auto* Leaf = Cast<DLifecycleReferenceOwnerForTest>(Copies.at(Child));
		ASSERT_TRUE(Leaf);
		ASSERT_EQ((*Copy)->WeakReferences.size(), 2u);
		EXPECT_EQ((*Copy)->WeakReferences[0].Get(), Leaf);
		EXPECT_EQ((*Copy)->WeakReferences[1].Get(), nullptr);
		EXPECT_EQ(FSoftObjectPtr((*Copy)->NativeSoftReference).Get(), Leaf);
		EXPECT_EQ(Leaf->NativeSoftReference, Child->NativeSoftReference);
		EXPECT_EQ(Leaf->PostLoadCallCount, 1);
		MarkObjectHierarchyAsGarbage(Package);
	}

	TEST(FCoreDObjectReflectionTests, DuplicateCannotReadIntoNextObjectOrPublishFailedCopies)
	{
		using namespace Durin;
		auto* Root = NewObject<DLifecycleReferenceOwnerForTest>();
		auto* Child = NewObject<DLifecycleReferenceOwnerForTest>(Root, "Child");
		Root->ObjectPtrReference = Child;
		Root->bOmitNativeReference = true;
		auto* Destination = NewObject<DObject>();
		std::unordered_map<DObject*, DObject*> Copies{{Root, Destination}};
		auto Result = StaticDuplicateObjectEx({.SourceObject = Root, .DestOuter = Destination,
			.DestName = "Incomplete", .CreatedObjects = &Copies});
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error().Code, EObjectGraphError::PropertyRead);
		EXPECT_EQ(Result.error().ArchiveCode, EArchiveFailureCode::TruncatedPayload);
		EXPECT_EQ(Copies.size(), 1u);
		EXPECT_EQ(Copies.at(Root), Destination);
		EXPECT_TRUE(GDObjectArray.GetObjectsWithOuter(Destination, EObjectQueryScope::LiveOnly).empty());
		MarkObjectHierarchyAsGarbage(Root);
		MarkObjectHierarchyAsGarbage(Destination);
	}

	TEST(FCoreDObjectReflectionTests, DuplicateGroupCompletesDeeperCopiesOnceAcrossInterleavedSiblings)
	{
		using namespace Durin;
		using FOwner = DLifecycleReferenceOwnerForTest;
		auto* Source = NewObject<DObject>();
		auto* First = NewObject<FOwner>(Source, "First");
		auto* Second = NewObject<FOwner>(Source, "Second");
		auto* Parent = NewObject<FOwner>(First, "Parent");
		auto* Leaf = NewObject<FOwner>(Parent, "Leaf");
		auto* Peer = NewObject<FOwner>(Second, "Peer");
		First->ObjectPtrReference = Leaf;
		Second->ObjectPtrReference = Peer;
		auto* Destination = NewObject<DObject>();
		std::unordered_map<DObject*, DObject*> Copies;
		DObject* Roots[] = {First, Second};
		const auto Result = DuplicateObjectGroup(Roots, *Destination, Copies);
		ASSERT_TRUE(Result) << ToString(Result.error());
		auto Copy = [&](FOwner* Object) { return static_cast<FOwner*>(Copies.at(Object)); };
		for (auto* Object : {First, Second, Parent, Leaf, Peer})
			EXPECT_EQ(Copy(Object)->PostLoadCallCount, 1);
		// Discovery is First, Second, Parent, Leaf, Peer. Keep discovery order within each depth.
		EXPECT_LT(Copy(Leaf)->PostLoadOrder, Copy(Parent)->PostLoadOrder);
		EXPECT_LT(Copy(Parent)->PostLoadOrder, Copy(Peer)->PostLoadOrder);
		EXPECT_LT(Copy(Peer)->PostLoadOrder, Copy(First)->PostLoadOrder);
		EXPECT_LT(Copy(First)->PostLoadOrder, Copy(Second)->PostLoadOrder);
		MarkObjectHierarchyAsGarbage(Source);
		MarkObjectHierarchyAsGarbage(Destination);
	}

	TEST(FCoreDObjectReflectionTests, PIEStreamedSubtreeCannotReenterThroughNativeOrWeakReferences)
	{
		using namespace Durin;
		auto* Source = NewObject<DLifecycleReferenceOwnerForTest>();
		auto* Streamed = NewObject<DLifecycleReferenceOwnerForTest>(Source, "Streamed");
		auto* Leaf = NewObject<DObject>(Streamed, "Leaf");
		auto* Destination = NewObject<DObject>();
		FPIEDuplicationGraph Graph;
		Graph.StreamedRoots.insert(Streamed);
		std::unordered_map<DObject*, DObject*> Copies;
		const FObjectDuplicationParameters Params{.SourceObject = Source, .DestOuter = Destination,
			.CreatedObjects = &Copies, .DuplicateMode = EDuplicateMode::PIE, .PIEGraph = &Graph};

		Source->SerializedNativeReference = Leaf;
		const auto Failure = StaticDuplicateObjectEx(Params);
		ASSERT_FALSE(Failure);
		EXPECT_EQ(Failure.error().Code, EObjectGraphError::PropertyWrite);
		EXPECT_TRUE(Copies.empty());

		Source->SerializedNativeReference = nullptr;
		Source->WeakNested.Reference = Leaf;
		const int Before = DLifecycleReferenceOwnerForTest::ConstructionCount;
		const auto Result = StaticDuplicateObjectEx(Params);
		ASSERT_TRUE(Result) << ToString(Result.error());
		EXPECT_EQ(DLifecycleReferenceOwnerForTest::ConstructionCount, Before + 1);
		EXPECT_EQ(Copies.size(), 1u);
		EXPECT_EQ(Cast<DLifecycleReferenceOwnerForTest>(*Result)->WeakNested.Reference.Get(), nullptr);
		EXPECT_EQ(Source->WeakNested.Reference.Get(), Leaf);
		MarkObjectHierarchyAsGarbage(Destination);
		MarkObjectHierarchyAsGarbage(Source);
	}

	TEST(FCoreDObjectReflectionTests, DuplicateGroupRemapsSiblingCyclesAcrossReflectedAndNativeFields)
	{
		using namespace Durin;
		auto* Source = NewObject<DObject>();
		auto* First = NewObject<DLifecycleReferenceOwnerForTest>(Source, FName("First"));
		auto* Second = NewObject<DLifecycleReferenceOwnerForTest>(Source, FName("Second"));
		auto* Inner = NewObject<DObject>(First, FName("Inner"));
		auto* Leaf = NewObject<DObject>(Inner, FName("Leaf"));
		auto* OtherInner = NewObject<DObject>(Second, FName("Inner"));
		First->SerializedNativeReference = OtherInner;
		Second->WeakReference = Leaf;
		First->NativeValues.assign(1024, 37);
		First->ObjectPtrReferences = {Source, Source, Second};
		First->ObjectPtrReference = Second;
		First->WeakNested.Reference = Second;
		First->TransientValue = 42;
		Second->SerializedNativeReference = First;
		Second->NativeScalar = 17;

		auto* Destination = NewObject<DObject>();
		Second->ObjectPtrReferences = {Destination, Source};
		DObject* Roots[] = {First, Second};
		std::unordered_map<DObject*, DObject*> Copies;
		const auto Result = DuplicateObjectGroup(Roots, *Destination, Copies, EDuplicateMode::PIE);
		ASSERT_TRUE(Result) << ToString(Result.error());
		auto* A = Cast<DLifecycleReferenceOwnerForTest>(Copies.at(First));
		auto* B = Cast<DLifecycleReferenceOwnerForTest>(Copies.at(Second));
		ASSERT_TRUE(A && B);
		EXPECT_EQ(A->GetOuter(), Destination);
		EXPECT_EQ(B->GetOuter(), Destination);
		EXPECT_EQ(Copies.at(Inner)->GetOuter(), A);
		EXPECT_EQ(Copies.at(Leaf)->GetOuter(), Copies.at(Inner));
		EXPECT_EQ(Copies.at(OtherInner)->GetOuter(), B);
		EXPECT_EQ(A->SerializedNativeReference, Copies.at(OtherInner));
		EXPECT_EQ(B->WeakReference.Get(), Copies.at(Leaf));
		EXPECT_EQ(A->NativeValues, First->NativeValues);
		EXPECT_TRUE(B->NativeValues.empty());
		ASSERT_EQ(A->ObjectPtrReferences.size(), 3u);
		EXPECT_EQ(A->ObjectPtrReferences[0].Get(), Source);
		EXPECT_EQ(A->ObjectPtrReferences[1].Get(), Source);
		EXPECT_EQ(A->ObjectPtrReferences[2].Get(), B);
		EXPECT_EQ(B->ObjectPtrReferences, Second->ObjectPtrReferences);
		EXPECT_EQ(A->ObjectPtrReference.Get(), B);
		EXPECT_EQ(A->WeakNested.Reference.Get(), B);
		EXPECT_EQ(A->TransientValue, 0);
		EXPECT_EQ(B->SerializedNativeReference, A);
		EXPECT_EQ(B->NativeScalar, 17);
		EXPECT_EQ(B->LastDuplicateMode, EDuplicateMode::PIE);

		auto* FailedDestination = NewObject<DObject>();
		DObject* Repeated[] = {First, Second, Second};
		const auto Invalid = DuplicateObjectGroup(Repeated, *FailedDestination, Copies, EDuplicateMode::PIE);
		ASSERT_FALSE(Invalid);
		EXPECT_EQ(Invalid.error().Code, EObjectGraphError::InvalidRoot);
		EXPECT_TRUE(Copies.empty());

		Second->NativeValues.resize(1025);
		const auto Failed = DuplicateObjectGroup(Roots, *FailedDestination, Copies, EDuplicateMode::PIE);
		ASSERT_FALSE(Failed);
		EXPECT_TRUE(Failed.error().ArchivePath.contains("NativeValues"));
		EXPECT_TRUE(Copies.empty());

		MarkObjectHierarchyAsGarbage(FailedDestination);
		MarkObjectHierarchyAsGarbage(Destination);
		MarkObjectHierarchyAsGarbage(Source);
	}

	TEST(FCoreDObjectReflectionTests, GenericMemoryArchiveRejectsProcessObjectAddresses)
	{
		Durin::DObject* Object = Durin::NewObject<Durin::DObject>();
		Durin::FByteBuffer Bytes;
		Durin::FMemoryWriter Writer(Bytes);
		Writer.SerializeObjectReference(Object);
		ASSERT_NE(Writer.GetFailure(), nullptr);
		EXPECT_EQ(Writer.GetFailure()->Code, Durin::EArchiveFailureCode::UnsupportedCapability);
		EXPECT_TRUE(Bytes.empty());
		Durin::MarkAsGarbage(Object);
	}

	TEST(FCoreDObjectReflectionTests, TObjectPtrWrapsDObjectReferencesWithoutOwnership)
	{

		Durin::DObject* ReferencedObject = Durin::NewObject<Durin::DObject>();
		Durin::TObjectPtr<Durin::DObject> ObjectPtr;

		EXPECT_FALSE(ObjectPtr);
		EXPECT_EQ(ObjectPtr.Get(), nullptr);

		ObjectPtr = ReferencedObject;
		EXPECT_TRUE(ObjectPtr);
		EXPECT_EQ(ObjectPtr.Get(), ReferencedObject);
		EXPECT_EQ(static_cast<Durin::DObject*>(ObjectPtr), ReferencedObject);
		const Durin::FObjectKey Key(ObjectPtr.Get());
		ObjectPtr.Reset();
		EXPECT_FALSE(ObjectPtr);
		EXPECT_EQ(ObjectPtr.Get(), nullptr);
		EXPECT_EQ(Key.ResolveObjectPtr(), ReferencedObject);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Key.ResolveObjectPtr(), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ObjectKeysRetainIdentityWithoutRetainingObjects)
	{
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		auto* First = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey Key(First);
		const Durin::TObjectKey<Durin::DObject> Typed(First);
		const Durin::FWeakObjectPtr Weak(Key);
		const auto Hash = std::hash<Durin::FObjectKey>{}(Key);
		EXPECT_EQ(Typed.ResolveObjectPtr(), First);
		EXPECT_EQ(Typed.GetKey(), Key);
		EXPECT_EQ(Weak.GetKey(), Key);
		EXPECT_FALSE(Key.IsNull());
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone); // Keys and weak pointers are not roots.
		EXPECT_EQ(Key.ResolveObjectPtr(), nullptr);
		EXPECT_EQ(Weak.Get(), nullptr);
		EXPECT_EQ(std::hash<Durin::FObjectKey>{}(Key), Hash);
		EXPECT_NE(Key, Durin::FObjectKey{});
		auto* Second = Durin::NewObject<Durin::DObject>();
		EXPECT_NE(Key, Durin::FObjectKey(Second));
		EXPECT_EQ(Key.ResolveObjectPtr(), nullptr);
		const Durin::FObjectKey SecondKey(Second);
		Durin::MarkAsGarbage(Second);
		EXPECT_EQ(SecondKey.ResolveObjectPtr(), nullptr);
		EXPECT_NE(SecondKey, Durin::FObjectKey{});
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, WeakObjectPtrResolvesLiveObjectAndResets)
	{

		Durin::TWeakObjectPtr<Durin::DObject> WeakObject;
		EXPECT_EQ(WeakObject.Get(), nullptr);
		EXPECT_FALSE(WeakObject.IsValid());
		EXPECT_TRUE(WeakObject.GetKey().IsNull());

		Durin::DObject* Object = Durin::NewObject<Durin::DObject>();
		WeakObject = Object;
		EXPECT_EQ(WeakObject.Get(), Object);
		EXPECT_TRUE(WeakObject.IsValid());
		EXPECT_FALSE(WeakObject.GetKey().IsNull());

		Durin::TWeakObjectPtr<Durin::DObject> Copy = WeakObject;
		EXPECT_EQ(Copy.Get(), Object);

		WeakObject.Reset();
		EXPECT_EQ(WeakObject.Get(), nullptr);
		EXPECT_TRUE(WeakObject.GetKey().IsNull());
		EXPECT_EQ(Copy.Get(), Object);

		Durin::MarkAsGarbage(Object);
		EXPECT_EQ(Copy.Get(), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, WeakObjectPtrRejectsGarbageBeforeObjectRemoval)
	{

		Durin::DObject* Object = Durin::NewObject<Durin::DObject>();
		Durin::TWeakObjectPtr<Durin::DObject> WeakObject = Object;
		const Durin::FObjectKey Handle = WeakObject.GetKey();

		Durin::MarkAsGarbage(Object);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(Handle), Object);
		EXPECT_EQ(WeakObject.Get(), nullptr);
		EXPECT_FALSE(WeakObject.IsValid());

		Durin::MarkAsGarbage(Object);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Handle.ResolveObjectPtr(), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, WeakObjectPtrUsesObjectSerialNumberToRejectReusedSlot)
	{
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		Durin::DObject* First = Durin::NewObject<Durin::DObject>();
		Durin::TWeakObjectPtr<Durin::DObject> WeakFirst = First;
		const Durin::FObjectKey FirstHandle = WeakFirst.GetKey();
		Durin::MarkAsGarbage(First);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

		Durin::DObject* Second = Durin::NewObject<Durin::DObject>();
		Durin::TWeakObjectPtr<Durin::DObject> WeakSecond = Second;
		const Durin::FObjectKey SecondHandle = WeakSecond.GetKey();
		EXPECT_NE(FirstHandle, SecondHandle);
		EXPECT_EQ(WeakFirst.Get(), nullptr);
		EXPECT_EQ(WeakSecond.Get(), Second);

		Durin::MarkAsGarbage(Second);
	}

	TEST(FCoreDObjectReflectionTests, WeakObjectPtrRemainsPointerSizedAndTriviallyCopyable)
	{
		EXPECT_EQ(sizeof(Durin::FWeakObjectPtr), sizeof(Durin::FObjectKey));
		EXPECT_EQ(sizeof(Durin::TWeakObjectPtr<Durin::DObject>), sizeof(Durin::FObjectKey));
		EXPECT_TRUE(std::is_trivially_copyable_v<Durin::FWeakObjectPtr>);
		EXPECT_TRUE(std::is_trivially_copyable_v<Durin::TWeakObjectPtr<Durin::DObject>>);
	}

	TEST(FCoreDObjectReflectionTests, WeakObjectPtrCanBeCarriedAcrossWorkerAndResolvedOnGameThread)
	{

		Durin::DObject* Object = Durin::NewObject<Durin::DObject>();
		Durin::TWeakObjectPtr<Durin::DObject> WeakObject = Object;
		Durin::TWeakObjectPtr<Durin::DObject> ReturnedWeak;

		std::thread Worker([WeakObject, &ReturnedWeak]() {
			ReturnedWeak = WeakObject;
		});
		Worker.join();

		EXPECT_EQ(ReturnedWeak.Get(), Object);
		Durin::MarkAsGarbage(Object);
	}

	TEST(FCoreDObjectReflectionTests, WeakObjectPtrMayOutliveObjectWhileCarriedByWorker)
	{

		Durin::DObject* Object = Durin::NewObject<Durin::DObject>();
		Durin::TWeakObjectPtr<Durin::DObject> WeakObject = Object;
		Durin::TWeakObjectPtr<Durin::DObject> ReturnedWeak;
		std::mutex Mutex;
		std::condition_variable CV;
		bool bWorkerHasCopy = false;
		bool bMayReturnCopy = false;

		std::thread Worker([WeakObject, &ReturnedWeak, &Mutex, &CV, &bWorkerHasCopy, &bMayReturnCopy]() {
			{
				std::unique_lock Lock(Mutex);
				bWorkerHasCopy = true;
				CV.notify_all();
				CV.wait(Lock, [&bMayReturnCopy]() { return bMayReturnCopy; });
			}
			ReturnedWeak = WeakObject;
		});

		{
			std::unique_lock Lock(Mutex);
			CV.wait(Lock, [&bWorkerHasCopy]() { return bWorkerHasCopy; });
		}
		Durin::MarkAsGarbage(Object);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		{
			std::lock_guard Lock(Mutex);
			bMayReturnCopy = true;
		}
		CV.notify_all();
		Worker.join();

		EXPECT_EQ(ReturnedWeak.Get(), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, BooleanPathFactoriesPreserveOutputOnFailure)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Package;
		static_assert(std::is_same_v<decltype(FPackagePath::TryCreate("", Package)), bool>);
		static_assert(std::is_same_v<decltype(FPackagePath::IsValid("")), bool>);
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/BooleanPath", Package));
		const auto OriginalPackage = Package;
		EXPECT_TRUE(FPackagePath::IsValid(Package.GetView()));
		EXPECT_FALSE(FPackagePath::IsValid("relative"));
		EXPECT_FALSE(FPackagePath::IsValid("/__UnregisteredDiagnosticMount/Asset"));
		EXPECT_FALSE(FPackagePath::TryCreate("relative", Package));
		EXPECT_EQ(Package, OriginalPackage);
		EXPECT_FALSE(FPackagePath::TryCreateProjectContent("/CoreTests/Asset", Package));
		EXPECT_EQ(Package, OriginalPackage);
		EXPECT_TRUE(FPackagePath::TryCreateProjectContent("/Game/DeferredBooleanPath", Package));

		FTopLevelAssetPath Asset;
		static_assert(std::is_same_v<decltype(FTopLevelAssetPath::TryCreate("", Asset)), bool>);
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(OriginalPackage, "Asset", Asset));
		const auto OriginalAsset = Asset;
		EXPECT_FALSE(FTopLevelAssetPath::TryCreate(OriginalPackage, "Bad.Name", Asset));
		EXPECT_FALSE(FTopLevelAssetPath::TryCreate("/CoreTests/BooleanPath", Asset));
		EXPECT_EQ(Asset, OriginalAsset);

		FSoftObjectPath Object;
		static_assert(std::is_same_v<decltype(FSoftObjectPath::TryCreate("", Object)), bool>);
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/CoreTests/BooleanPath.Asset:Child", Object));
		const auto OriginalObject = Object;
		EXPECT_FALSE(FSoftObjectPath::TryCreate("/CoreTests/BooleanPath.Asset:Child..Leaf", Object));
		EXPECT_EQ(Object, OriginalObject);
		const std::vector<std::string> InvalidNames{"Bad.Name"};
		EXPECT_FALSE(FSoftObjectPath::TryCreate(Asset, InvalidNames, Object));
		EXPECT_EQ(Object, OriginalObject);
		FSoftObjectPath FromView;
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Asset, OriginalObject.GetSubobjectNames(), FromView));
		EXPECT_EQ(FromView, OriginalObject);
	}

	TEST(FCoreDObjectReflectionTests, PathErrorsPreserveCodesContextAndOutput)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Package;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/PathDiagnostic", Package));
		const auto OriginalPackage = Package;
		const auto Relative = FPackagePath::TryCreateWithDiagnostic("relative", Package);
		EXPECT_EQ(Relative.error().Code, EObjectPathError::NotAbsolute);
		EXPECT_EQ(Relative.error().Subject, "relative");
		EXPECT_EQ(Package, OriginalPackage);
		const auto UnknownMount = FPackagePath::TryCreateWithDiagnostic("/__UnregisteredDiagnosticMount/Asset", Package);
		EXPECT_EQ(UnknownMount.error().Code, EObjectPathError::MountLookupFailed);
		EXPECT_EQ(UnknownMount.error().MountError, EMountPathError::UnknownMount);
		EXPECT_EQ(Package, OriginalPackage);
		const auto EmptySegment = FPackagePath::TryCreateWithDiagnostic("/CoreTests//Asset", Package);
		EXPECT_EQ(EmptySegment.error().Code, EObjectPathError::EmptyComponent);
		EXPECT_EQ(EmptySegment.error().Part, EObjectPathPart::PackageSegment);
		EXPECT_EQ(EmptySegment.error().ComponentIndex, 1u);

		FTopLevelAssetPath Asset;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Package, "PathDiagnostic", Asset));
		const auto OriginalAsset = Asset;
		const std::string LongName(FName::MaxSize, 'x');
		const auto TooLong = FTopLevelAssetPath::TryCreateWithDiagnostic(Package, LongName, Asset);
		EXPECT_EQ(TooLong.error().Code, EObjectPathError::ComponentTooLong);
		EXPECT_EQ(TooLong.error().Part, EObjectPathPart::AssetName);
		EXPECT_EQ(TooLong.error().ActualBytes, LongName.size());
		EXPECT_EQ(TooLong.error().MaximumBytes, FName::MaxSize - 1);
		EXPECT_EQ(Asset, OriginalAsset);

		FSoftObjectPath Object;
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/CoreTests/PathDiagnostic.PathDiagnostic:Child", Object));
		const auto OriginalObject = Object;
		const auto EmptyChild = FSoftObjectPath::TryCreateWithDiagnostic("/CoreTests/PathDiagnostic.PathDiagnostic:Child..Leaf", Object);
		EXPECT_EQ(EmptyChild.error().Code, EObjectPathError::EmptySubobject);
		EXPECT_EQ(Object, OriginalObject);
		std::string InvalidPath = Asset.ToString() + ":Child.Bad/Leaf";
		const auto InvalidChild = FSoftObjectPath::TryCreateWithDiagnostic(InvalidPath, Object);
		EXPECT_EQ(InvalidChild.error().Code, EObjectPathError::ReservedSeparator);
		EXPECT_EQ(InvalidChild.error().ComponentIndex, 1u);
		EXPECT_EQ(InvalidChild.error().Subject, "Bad/Leaf");
		InvalidPath = "Changed";
		EXPECT_EQ(InvalidChild.error().Subject, "Bad/Leaf");
		EXPECT_EQ(Object, OriginalObject);
		const auto InvalidUtf8 = FTopLevelAssetPath::TryCreateWithDiagnostic(Package, std::string(1, char(0xff)), Asset);
		EXPECT_EQ(InvalidUtf8.error().Code, EObjectPathError::InvalidUtf8);
		EXPECT_EQ(Asset, OriginalAsset);
		ASSERT_TRUE(FSoftObjectPath::TryCreate(Asset, OriginalObject.GetSubobjectNames(), Object));
		EXPECT_EQ(Object, OriginalObject);
	}

	TEST(FCoreDObjectReflectionTests, ObjectErrorFormattingIsAnExplicitBoundary)
	{
		using namespace Durin;
		FPackagePath Package;
		const auto Result = FPackagePath::TryCreateWithDiagnostic("relative", Package);
		EXPECT_EQ(ToString(Result.error()), "Package path must be absolute.");
	}

	TEST(FCoreDObjectReflectionTests, SoftObjectPtrFindsLoadedObjectsAndRefreshesWeakCache)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/CoreTests/SoftObjectValue", Path));
		FSoftObjectPath SoftPath;
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/CoreTests/SoftObjectValue.SoftObjectValue", SoftPath));
		FSoftObjectPtr Reference(SoftPath);
		EXPECT_FALSE(Reference.IsNull());
		EXPECT_TRUE(Reference.IsPending());
		EXPECT_EQ(Reference.Get(), nullptr);
		auto* Package = CreatePackage(Path);
		AddToRoot(Package);
		DObject* Asset = NewObject<DObject>(Package, "SoftObjectValue");
		EXPECT_EQ(Reference.Get(), Asset);
		EXPECT_TRUE(Reference.IsValid());
		EXPECT_FALSE(Reference.IsPending());
		FSoftObjectPtr PathOnly(SoftPath);
		EXPECT_EQ(PathOnly.Get(), Asset);
		EXPECT_EQ(Reference, PathOnly);
		EXPECT_EQ(std::hash<FSoftObjectPtr>{}(Reference), std::hash<FSoftObjectPtr>{}(PathOnly));
		Reference.ResetWeakPtr();
		EXPECT_EQ(Reference.ToSoftObjectPath(), SoftPath);
		EXPECT_EQ(Reference.Get(), Asset);
		FSoftObjectPtr Copy = Reference;
		FSoftObjectPtr Moved = std::move(Copy);
		EXPECT_TRUE(Copy.IsNull());
		EXPECT_EQ(Moved.Get(), Asset);
		FSoftObjectPtr WorkerCopy;
		std::thread Worker([PathOnly, &WorkerCopy] { WorkerCopy = PathOnly; });
		Worker.join();
		EXPECT_EQ(WorkerCopy.Get(), Asset);

		auto* Branch = NewObject<DObject>(Asset, "Branch");
		auto* Leaf = NewObject<DObject>(Branch, "Leaf_2");
		NewObject<DObject>(Asset, "Leaf_2");
		FSoftObjectPtr Nested;
		ASSERT_TRUE(Nested.TrySetObject(Leaf));
		Nested.ResetWeakPtr();
		EXPECT_EQ(Nested.Get(), Leaf);
		MarkAsGarbage(Branch);
		Nested.ResetWeakPtr();
		EXPECT_EQ(Nested.Get(), nullptr);
		RemoveFromRoot(Package);
		MarkObjectHierarchyAsGarbage(Package);
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Reference.Get(), nullptr);
		EXPECT_TRUE(Reference.IsPending());
		EXPECT_EQ(Moved.Get(), nullptr);
		Package = CreatePackage(Path);
		AddToRoot(Package);
		Asset = NewObject<DObject>(Package, "SoftObjectValue");
		EXPECT_EQ(Reference.Get(), Asset);
		EXPECT_EQ(Moved.Get(), Asset);
		EXPECT_EQ(Reference.ToSoftObjectPath(), SoftPath);
		RemoveFromRoot(Package);
		MarkObjectHierarchyAsGarbage(Package);
		CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, SoftObjectArchiveRetainsPathCauseAndFirstFailure)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		FSoftObjectPath Original;
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/CoreTests/SoftArchive.Asset", Original));
		FByteBuffer Bytes;
		FObjectMemoryWriter Writer(Bytes);
		uint8 Kind = 1;
		std::string Invalid = "relative.Asset";
		uint64 Length = Invalid.size();
		Writer << Kind << Length;
		Writer.SerializeRawBytes(std::as_writable_bytes(std::span(Invalid)));
		ASSERT_FALSE(Writer.IsError());

		FObjectMemoryReader Reader(Bytes);
		FSoftObjectPath Value = Original;
		Reader.SerializeSoftObjectValue(Value);
		ASSERT_TRUE(Reader.IsError());
		EXPECT_EQ(Reader.GetFailure()->Code, EArchiveFailureCode::InvalidPath);
		EXPECT_EQ(Value, Original);
		const auto* Cause = std::get_if<FObjectPathError>(&Reader.GetValueFailureCause());
		ASSERT_NE(Cause, nullptr);
		EXPECT_EQ(Cause->Code, EObjectPathError::NotAbsolute);
		EXPECT_EQ(Cause->Part, EObjectPathPart::Package);
		EXPECT_EQ(Cause->Subject, "relative");
		Invalid.clear();
		Bytes.clear();
		Reader.FailPropertyValue({.Code = EPropertyValueError::NullProperty});
		Reader.SerializeSoftObjectValue(Value);
		EXPECT_EQ(Reader.GetFailure()->Code, EArchiveFailureCode::InvalidPath);
		EXPECT_EQ(std::get<FObjectPathError>(Reader.GetValueFailureCause()).Subject, "relative");
		EXPECT_EQ(Value, Original);
	}

	TEST(FCoreDObjectReflectionTests, SoftObjectSnapshotRetainsPathCauseWithoutPublishing)
	{
		using namespace Durin;
		EnsurePackageTestMount();
		auto* Property = GetSoftObjectPropertyOwner()->FindPropertyByName("Direct", Durin::EPropertyScope::DeclaredOnly);
		ASSERT_NE(Property, nullptr);
		FSoftObjectPath Original;
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/CoreTests/SoftSnapshot.Asset", Original));
		FSoftObjectPropertyOwnerForTest Owner;
		Owner.Direct = Original;
		std::expected<void, FPropertySnapshotError> Result;
		{
			FPropertyValueSnapshotPayload Payload;
			ASSERT_TRUE(CapturePropertyValuePayload(Property, &Owner, 0, Payload));
			auto& Bytes = const_cast<FByteBuffer&>(Payload.GetBytes());
			ASSERT_GT(Bytes.size(), sizeof(uint8) + sizeof(uint64));
			Bytes[sizeof(uint8) + sizeof(uint64)] = std::byte{'x'};
			Result = RestorePropertyValuePayload(Property, &Owner, 0, Payload);
		}
		EXPECT_FALSE(Result);
		EXPECT_EQ(Result.error().Code, EPropertySnapshotError::ArchiveFailure);
		EXPECT_EQ(Result.error().Operation, EPropertySnapshotOperation::Restore);
		EXPECT_EQ(Result.error().ArchiveCode, EArchiveFailureCode::InvalidPath);
		EXPECT_EQ(Owner.Direct.ToSoftObjectPath(), Original);

	}

	TEST(FCoreDObjectReflectionTests, SoftObjectPtrRejectsInvalidObjectsWithoutMutation)
	{
		EnsurePackageTestMount();
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/CoreTests/SoftObjectValidation", Path));

		auto* Package = Durin::CreatePackage(Path);
		Durin::AddToRoot(Package);
		Durin::DObject* Asset = Durin::NewObject<Durin::DObject>(Package, "SoftObjectValidation");
		Durin::DObject* Inner = Durin::NewObject<Durin::DObject>(Asset, "Inner");

		Durin::FSoftObjectPtr Reference;
		ASSERT_TRUE(Reference.TrySetObject(Asset));
		const Durin::FSoftObjectPath OriginalPath = Reference.ToSoftObjectPath();
		const auto PackageFailure = Reference.TrySetObject(Package);
		EXPECT_EQ(PackageFailure.error().Code, Durin::ESoftObjectError::PackageObject);
		EXPECT_TRUE(Reference.TrySetObject(Inner));
		EXPECT_EQ(Reference.ToSoftObjectPath().ToString(),
			"/CoreTests/SoftObjectValidation.SoftObjectValidation:Inner");
		ASSERT_TRUE(Reference.TrySetObject(Asset));
		const auto ClassFailure = Reference.TrySetObject(Asset, Durin::DPackage::StaticClass());
		EXPECT_EQ(ClassFailure.error().Code, Durin::ESoftObjectError::ClassMismatch);
		EXPECT_EQ(ClassFailure.error().Subject, Asset->GetObjectPath());
		EXPECT_EQ(ClassFailure.error().Expected, Durin::DPackage::StaticClass()->GetQualifiedName().ToString());
		EXPECT_EQ(ClassFailure.error().Actual, Asset->GetClass()->GetQualifiedName().ToString());
		Durin::DObject* Unpackaged = Durin::NewObject<Durin::DObject>();
		EXPECT_EQ(Reference.TrySetObject(Unpackaged).error().Code, Durin::ESoftObjectError::UnpackagedObject);

		auto* TransientType = new Durin::DStruct(
			Durin::EC_StaticConstructor,
			Durin::FName("FTransientSoftObjectForTest"),
			Durin::FName("FTransientSoftObjectForTest"),
			1,
			1,
			Durin::EObjectFlags::Transient
		);
		EXPECT_EQ(Reference.TrySetObject(TransientType).error().Code, Durin::ESoftObjectError::TransientObject);
		delete TransientType;

		EXPECT_EQ(Reference.ToSoftObjectPath(), OriginalPath);
		EXPECT_EQ(Reference.Get(), Asset);

		Durin::TSoftObjectPtr<Durin::DPackage> WrongType(OriginalPath);
		EXPECT_FALSE(WrongType.GetBase().TrySetObject(
			Asset, Durin::DPackage::StaticClass()));
		EXPECT_EQ(WrongType.ToSoftObjectPath(), OriginalPath);
		EXPECT_FALSE(WrongType.IsValid());

		EXPECT_TRUE(Reference.TrySetObject(nullptr));
		EXPECT_TRUE(Reference.IsNull());
		EXPECT_EQ(Reference.Get(), nullptr);

		Durin::MarkAsGarbage(Unpackaged);
		Durin::RemoveFromRoot(Package);
		Durin::MarkObjectHierarchyAsGarbage(Package);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, SoftObjectPropertySupportsTypedDirectNestedAndDetachedValues)
	{
		EnsurePackageTestMount();
		Durin::DStruct* OwnerStruct = GetSoftObjectPropertyOwner();
		auto* Direct = static_cast<Durin::FSoftObjectProperty*>(OwnerStruct->FindPropertyByName("Direct", Durin::EPropertyScope::DeclaredOnly));
		auto* Fixed = static_cast<Durin::FSoftObjectProperty*>(OwnerStruct->FindPropertyByName("Fixed", Durin::EPropertyScope::DeclaredOnly));
		auto* Accessed = static_cast<Durin::FSoftObjectProperty*>(OwnerStruct->FindPropertyByName("Accessed", Durin::EPropertyScope::DeclaredOnly));
		auto* Array = static_cast<Durin::FArrayProperty*>(OwnerStruct->FindPropertyByName("Array", Durin::EPropertyScope::DeclaredOnly));
		auto* Map = static_cast<Durin::FMapProperty*>(OwnerStruct->FindPropertyByName("Map", Durin::EPropertyScope::DeclaredOnly));
		ASSERT_NE(Direct, nullptr);
		ASSERT_NE(Fixed, nullptr);
		ASSERT_NE(Accessed, nullptr);
		ASSERT_NE(Array, nullptr);
		ASSERT_NE(Map, nullptr);
		EXPECT_EQ(Direct->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::SoftObject);
		EXPECT_EQ(Direct->GetExpectedClass(), Durin::DObject::StaticClass());
		EXPECT_TRUE(Direct->ClassPrivate->IsChildOf(Durin::FSoftObjectProperty::StaticClass()));
		EXPECT_EQ(Direct->GetMetaData(Durin::FName("Category")), "SoftObject");
		EXPECT_FALSE(Direct->HasValueAccessors());
		EXPECT_TRUE(Accessed->HasValueAccessors());
		EXPECT_EQ(Accessed->GetOffset(), 0);

		Durin::FPackagePath AssetPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/CoreTests/SoftObjectProperty", AssetPath));
		Durin::FSoftObjectPath SoftPath;
		ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate(
			"/CoreTests/SoftObjectProperty.SoftObjectProperty", SoftPath));
		FSoftObjectPropertyOwnerForTest Owner;
		Owner.Direct = SoftPath;
		Owner.Fixed[1] = SoftPath;
		Owner.Accessed = SoftPath;
		ASSERT_EQ(Direct->GetSoftObjectPtr(&Owner), &Owner.Direct.GetBase());
		ASSERT_EQ(Fixed->GetSoftObjectPtr(&Owner, 1), &Owner.Fixed[1].GetBase());
		ASSERT_EQ(Accessed->GetSoftObjectPtr(&Owner), &Owner.Accessed.GetBase());
		EXPECT_EQ(Direct->GetSoftObjectPtr(&Owner)->ToSoftObjectPath(), SoftPath);

		Owner.Array.emplace_back(SoftPath);
		auto* ArrayInner = static_cast<Durin::FSoftObjectProperty*>(Array->GetInner());
		ASSERT_NE(ArrayInner, nullptr);
		ASSERT_NE(ArrayInner->GetSoftObjectPtr(Array->GetElementPtr(&Owner, 0)), nullptr);
		EXPECT_EQ(
			ArrayInner->GetSoftObjectPtr(Array->GetElementPtr(&Owner, 0))->ToSoftObjectPath(),
			SoftPath
		);

		Owner.Map.emplace("Target", Durin::TSoftObjectPtr<Durin::DObject>(SoftPath));
		auto* MapValue = static_cast<Durin::FSoftObjectProperty*>(Map->GetValueProp());
		const void* RawMapValue = nullptr;
		const std::string Key = "Target";
		ASSERT_EQ(Map->FindValue(&Owner, &Key, &RawMapValue), Durin::EContainerOpResult::Success);
		ASSERT_NE(MapValue, nullptr);
		ASSERT_NE(MapValue->GetSoftObjectPtr(RawMapValue), nullptr);
		EXPECT_EQ(MapValue->GetSoftObjectPtr(RawMapValue)->ToSoftObjectPath(), SoftPath);

		Durin::FReflectedValueStorage Detached;
		ASSERT_TRUE(Detached.CopyConstruct(Direct, Direct->GetValuePtr(&Owner)));
		auto* DetachedValue = static_cast<Durin::TSoftObjectPtr<Durin::DObject>*>(Detached.GetValue());
		ASSERT_NE(DetachedValue, nullptr);
		EXPECT_EQ(DetachedValue->ToSoftObjectPath(), SoftPath);
		Durin::FPackagePath ReplacementPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/CoreTests/SoftObjectPropertyReplacement", ReplacementPath));
		Durin::FSoftObjectPath ReplacementObjectPath;
		ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate(
			"/CoreTests/SoftObjectPropertyReplacement.SoftObjectPropertyReplacement",
			ReplacementObjectPath));
		Durin::TSoftObjectPtr<Durin::DObject> Replacement(ReplacementObjectPath);
		ASSERT_TRUE(Detached.CopyAssign(&Replacement));
		EXPECT_EQ(DetachedValue->ToSoftObjectPath(), Replacement.ToSoftObjectPath());

		auto* Package = Durin::CreatePackage(AssetPath);
		Durin::AddToRoot(Package);
		Durin::DObject* Asset = Durin::NewObject<Durin::DObject>(Package, "SoftObjectProperty");
		FSoftObjectPropertyOwnerForTest CachedOwner;
		ASSERT_TRUE(CachedOwner.Direct.TrySetObject(Asset));
		EXPECT_TRUE(Durin::ArePropertyValuesIdentical(Direct, &Owner, 0, &CachedOwner, 0));
		Durin::FPropertyValueSnapshot PathOnlySnapshot;
		Durin::FPropertyValueSnapshot CachedSnapshot;
		ASSERT_TRUE(Durin::CapturePropertyValue(Direct, &Owner, 0, PathOnlySnapshot));
		ASSERT_TRUE(Durin::CapturePropertyValue(Direct, &CachedOwner, 0, CachedSnapshot));
		EXPECT_EQ(PathOnlySnapshot, CachedSnapshot);
		EXPECT_TRUE(PathOnlySnapshot.GetReferencedObjects().empty());
		Owner.Direct = Replacement;
		ASSERT_TRUE(Durin::RestorePropertyValue(Direct, &Owner, 0, PathOnlySnapshot));
		EXPECT_EQ(Owner.Direct.ToSoftObjectPath(), SoftPath);

		Durin::FPropertyValueSnapshot ArraySnapshot;
		ASSERT_TRUE(Durin::CapturePropertyValue(Array, &Owner, 0, ArraySnapshot));
		Owner.Array.clear();
		ASSERT_TRUE(Durin::RestorePropertyValue(Array, &Owner, 0, ArraySnapshot));
		ASSERT_EQ(Owner.Array.size(), 1u);
		EXPECT_EQ(Owner.Array[0].ToSoftObjectPath(), SoftPath);

		Durin::FPropertyValueSnapshot MapSnapshot;
		ASSERT_TRUE(Durin::CapturePropertyValue(Map, &Owner, 0, MapSnapshot));
		Owner.Map.clear();
		ASSERT_TRUE(Durin::RestorePropertyValue(Map, &Owner, 0, MapSnapshot));
		ASSERT_EQ(Owner.Map.size(), 1u);
		EXPECT_EQ(Owner.Map.at("Target").ToSoftObjectPath(), SoftPath);

		Durin::RemoveFromRoot(Package);
		Durin::MarkObjectHierarchyAsGarbage(Package);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	TEST(FCoreDObjectReflectionTests, WeakObjectPropertySupportsTransientTypedContainersWithoutRootingTargets)
	{
		Durin::DStruct* OwnerStruct = GetWeakObjectPropertyOwner();
		auto* Direct = static_cast<Durin::FWeakObjectProperty*>(OwnerStruct->FindPropertyByName("Direct", Durin::EPropertyScope::DeclaredOnly));
		auto* Fixed = static_cast<Durin::FWeakObjectProperty*>(OwnerStruct->FindPropertyByName("Fixed", Durin::EPropertyScope::DeclaredOnly));
		auto* Array = static_cast<Durin::FArrayProperty*>(OwnerStruct->FindPropertyByName("Array", Durin::EPropertyScope::DeclaredOnly));
		auto* Map = static_cast<Durin::FMapProperty*>(OwnerStruct->FindPropertyByName("Map", Durin::EPropertyScope::DeclaredOnly));
		ASSERT_NE(Direct, nullptr);
		ASSERT_NE(Fixed, nullptr);
		ASSERT_NE(Array, nullptr);
		ASSERT_NE(Map, nullptr);
		EXPECT_EQ(Direct->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::WeakObject);
		EXPECT_EQ(Direct->GetExpectedClass(), Durin::DObject::StaticClass());
		EXPECT_TRUE(Direct->HasAnyPropertyFlags(Durin::EPropertyFlags::Transient));

		Durin::DObject* Target = Durin::NewObject<Durin::DObject>();
		FWeakObjectPropertyOwnerForTest Owner;
		Owner.Direct = Target;
		Owner.Fixed[1] = Target;
		Owner.Array.emplace_back(Target);
		Owner.Map.emplace("Target", Target);
		EXPECT_EQ(Direct->GetWeakObjectPtr(&Owner)->Get(), Target);
		EXPECT_EQ(Fixed->GetWeakObjectPtr(&Owner, 1)->Get(), Target);
		EXPECT_EQ(static_cast<Durin::FWeakObjectProperty*>(Array->GetInner())->GetExpectedClass(), Durin::DObject::StaticClass());
		EXPECT_EQ(static_cast<Durin::FWeakObjectProperty*>(Map->GetValueProp())->GetExpectedClass(), Durin::DObject::StaticClass());

		Durin::FPropertyValueSnapshot Snapshot;
		ASSERT_TRUE(Durin::CapturePropertyValue(Direct, &Owner, 0, Snapshot));
		EXPECT_TRUE(Snapshot.GetReferencedObjects().empty());
		Owner.Direct.Reset();
		ASSERT_TRUE(Durin::RestorePropertyValue(Direct, &Owner, 0, Snapshot));
		EXPECT_EQ(Owner.Direct.Get(), Target);

		Durin::MarkAsGarbage(Target);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Owner.Direct.Get(), nullptr);
		FWeakObjectPropertyOwnerForTest NullOwner;
		EXPECT_TRUE(Durin::ArePropertyValuesIdentical(Direct, &Owner, 0, &NullOwner, 0));
		Durin::FPropertyValueSnapshot Expired, Empty;
		ASSERT_TRUE(Durin::CapturePropertyValue(Direct, &Owner, 0, Expired));
		ASSERT_TRUE(Durin::CapturePropertyValue(Direct, &NullOwner, 0, Empty));
		EXPECT_EQ(Snapshot, Expired);
		EXPECT_NE(Expired, Empty);
		EXPECT_NE(Expired.GetPayload(), Empty.GetPayload());
	}

	TEST(FCoreDObjectReflectionTests, WeakObjectPropertySchemaIgnoresDirectArrayAndMapTargets)
	{
		auto* Owner = Durin::NewObject<DLifecycleReferenceOwnerForTest>();
		Durin::DObject* Target = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey TargetKey(Target);
		Owner->WeakReference = Target;
		Owner->WeakReferences.emplace_back(Target);
		Owner->WeakMap.emplace("Target", Target);
		Durin::AddToRoot(Owner);

		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(TargetKey), nullptr);
		EXPECT_EQ(Owner->WeakReference.Get(), nullptr);
		ASSERT_EQ(Owner->WeakReferences.size(), 1u);
		EXPECT_EQ(Owner->WeakReferences[0].Get(), nullptr);
		ASSERT_EQ(Owner->WeakMap.size(), 1u);
		EXPECT_EQ(Owner->WeakMap.at("Target").Get(), nullptr);

		Durin::RemoveFromRoot(Owner);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

#if DO_CHECK
	TEST(FCoreDObjectReflectionTests, SoftObjectPtrLoadedInspectionRequiresGameThread)
	{
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				Durin::FSoftObjectPtr Reference;
				std::thread Worker([&Reference]() {
					(void)Reference.Get();
				});
				Worker.join();
			}()),
			""
		);
	}
#endif

	TEST(FCoreDObjectReflectionTests, ObjectAndGarbageCountsTrackLiveObjectsWithoutCompaction)
	{
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		const uint64 InitialCount = Durin::GDObjectArray.GetNum();
		Durin::DObject* A = Durin::NewObject<Durin::DObject>();
		Durin::DObject* B = Durin::NewObject<Durin::DObject>();
		const Durin::FObjectKey BKey(B);
		EXPECT_EQ(Durin::GDObjectArray.GetNum(), InitialCount + 2);
		EXPECT_EQ(Durin::GetGarbageObjectCount(), 0u);

		Durin::MarkAsGarbage(A);
		Durin::MarkAsGarbage(A);
		EXPECT_EQ(Durin::GetGarbageObjectCount(), 1u);
		Durin::MarkAsGarbage(A);
		EXPECT_EQ(Durin::GDObjectArray.GetNum(), InitialCount + 2);
		EXPECT_EQ(Durin::GetGarbageObjectCount(), 1u);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.GetNum(), InitialCount);
		EXPECT_EQ(Durin::GetGarbageObjectCount(), 0u);

		EXPECT_EQ(Durin::GDObjectArray.Resolve(BKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, ConstructDEnumCreatesRuntimeEnumMetadata)
	{
		static const Durin::DurinCodeGen::FEnumValueParams Values[] = {
			{"A", 0, "Alpha"},
			{"B", 4, nullptr},
			{"AliasB", 4, "Second B"},
		};
		static const Durin::DurinCodeGen::FEnumParams EnumParams = {
			&Z_Construct_DEnum_EReflectedEnumForTest_NoRegister,
			"EReflectedEnumForTest",
			"EReflectedEnumForTest",
			"Reflected Enum For Test",
			true,
			Durin::DurinCodeGen::EEnumUnderlyingType::UInt8,
			static_cast<uint16>(sizeof(EReflectedEnumForTest)),
			Values,
			3
		};

		Durin::DEnum* Enum = Durin::DurinCodeGen::ConstructDEnum(EnumParams);

		ASSERT_NE(Enum, nullptr);
		EXPECT_EQ(Enum->GetClass(), Durin::DEnum::StaticClass());
		EXPECT_TRUE(Enum->IsA(Durin::DType::StaticClass()));
		EXPECT_TRUE(Enum->IsScoped());
		EXPECT_EQ(Enum->GetUnderlyingType(), Durin::DurinCodeGen::EEnumUnderlyingType::UInt8);
		EXPECT_EQ(Enum->GetDisplayName(), "Reflected Enum For Test");
		ASSERT_EQ(Enum->GetValues().size(), 3u);
		EXPECT_EQ(Enum->GetValues()[0].DisplayName, "Alpha");
		EXPECT_EQ(Enum->GetValues()[1].DisplayName, "B");
		EXPECT_EQ(Durin::FindEnumByQualifiedName("EReflectedEnumForTest"), Enum);

		uint64 Value = std::numeric_limits<uint64>::max();
		EXPECT_TRUE(Enum->FindValueByName(Durin::FName("A"), Value));
		EXPECT_EQ(Value, 0);

		Durin::FName Name;
		EXPECT_TRUE(Enum->FindNameByValue(4, Name));
		EXPECT_EQ(Name.ToString(), "B");
		ASSERT_NE(Enum->FindValueRecordByName(Durin::FName("AliasB")), nullptr);
		EXPECT_EQ(Enum->FindValueRecordByName(Durin::FName("AliasB"))->DisplayName, "Second B");
		ASSERT_NE(Enum->FindValueRecordByValue(4), nullptr);
		EXPECT_EQ(Enum->FindValueRecordByValue(4)->Name.ToString(), "B");
	}

	TEST(FCoreDObjectReflectionTests, ConstructDClassAttachesEnumPropertyMetadata)
	{
		static const Durin::DurinCodeGen::FEnumPropertyParams ModePropertyParams = {
			"Mode",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedEnumPropertyOwnerForTest, Mode),
			&Z_Construct_DEnum_EReflectedEnumForTest_NoRegister
		};
		static const Durin::DurinCodeGen::FPropertyParamsBase* const PropertyParams[] = {
			&ModePropertyParams
		};
		static const Durin::DurinCodeGen::FClassParams ClassParams = {
			&Z_Construct_DClass_FReflectedEnumPropertyOwnerForTest_NoRegister,
			"FReflectedEnumPropertyOwnerForTest",
			"FReflectedEnumPropertyOwnerForTest",
			PropertyParams,
			1
		};

		Durin::DClass* Class = Durin::DurinCodeGen::ConstructDClass(ClassParams);
		auto* EnumProperty = static_cast<Durin::FEnumProperty*>(Class->FindPropertyByName("Mode"));

		ASSERT_NE(EnumProperty, nullptr);
		ASSERT_NE(EnumProperty->GetEnum(), nullptr);
		EXPECT_EQ(EnumProperty->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Enum);
		EXPECT_EQ(EnumProperty->GetEnum()->GetUnderlyingType(), Durin::DurinCodeGen::EEnumUnderlyingType::UInt8);

		FReflectedEnumPropertyOwnerForTest Instance;
		*EnumProperty->GetEnumValuePtr<EReflectedEnumForTest>(&Instance) = EReflectedEnumForTest::B;
		EXPECT_EQ(Instance.Mode, EReflectedEnumForTest::B);
	}

	TEST(FCoreDObjectReflectionTests, EnumPropertyUsesUnsigned64BitValueChannel)
	{
		auto SignedEnum = std::make_unique<Durin::DEnum>(
			Durin::EC_StaticConstructor,
			Durin::FName("ESignedEnumValueForTest"),
			Durin::FName("ESignedEnumValueForTest"),
			Durin::FName("ESignedEnumValueForTest"),
			"",
			true,
			Durin::DurinCodeGen::EEnumUnderlyingType::Int8,
			static_cast<uint16>(sizeof(ESignedEnumValueForTest)),
			std::vector<Durin::FEnumValue>{
				{Durin::FName("Negative"), std::numeric_limits<uint64>::max()},
				{Durin::FName("Positive"), 1}
			},
			Durin::EObjectFlags::NoFlags
		);
		auto UnsignedEnum = std::make_unique<Durin::DEnum>(
			Durin::EC_StaticConstructor,
			Durin::FName("EUnsignedEnumValueForTest"),
			Durin::FName("EUnsignedEnumValueForTest"),
			Durin::FName("EUnsignedEnumValueForTest"),
			"",
			true,
			Durin::DurinCodeGen::EEnumUnderlyingType::UInt64,
			static_cast<uint16>(sizeof(EUnsignedEnumValueForTest)),
			std::vector<Durin::FEnumValue>{
				{Durin::FName("Low"), 0},
				{Durin::FName("High"), std::numeric_limits<uint64>::max()}
			},
			Durin::EObjectFlags::NoFlags
		);

		Durin::FEnumProperty SignedProperty(
			{}, Durin::FName("Signed"), Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::None, 1,
			STRUCT_OFFSET_UINT16(FWideEnumPropertyOwnerForTest, Signed),
			static_cast<uint16>(sizeof(ESignedEnumValueForTest)), Durin::DurinCodeGen::EPropertyGenFlags::Enum, nullptr, SignedEnum.get()
		);
		Durin::FEnumProperty UnsignedProperty(
			{}, Durin::FName("Unsigned"), Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::None, 1,
			STRUCT_OFFSET_UINT16(FWideEnumPropertyOwnerForTest, Unsigned),
			static_cast<uint16>(sizeof(EUnsignedEnumValueForTest)), Durin::DurinCodeGen::EPropertyGenFlags::Enum, nullptr, UnsignedEnum.get()
		);
		FWideEnumPropertyOwnerForTest Instance;
		const uint64 MaxValue = std::numeric_limits<uint64>::max();

		EXPECT_EQ(SignedProperty.GetValueAsUInt64(&Instance), MaxValue);
		EXPECT_EQ(UnsignedProperty.GetValueAsUInt64(&Instance), MaxValue);
		Durin::FName Name;
		EXPECT_TRUE(SignedEnum->FindNameByValue(MaxValue, Name));
		EXPECT_EQ(Name.ToString(), "Negative");
		EXPECT_TRUE(UnsignedEnum->FindNameByValue(MaxValue, Name));
		EXPECT_EQ(Name.ToString(), "High");

		SignedProperty.SetValueFromUInt64(&Instance, 1);
		UnsignedProperty.SetValueFromUInt64(&Instance, 0);
		EXPECT_EQ(Instance.Signed, ESignedEnumValueForTest::Positive);
		EXPECT_EQ(Instance.Unsigned, EUnsignedEnumValueForTest::Low);
	}

	TEST(FCoreDObjectReflectionTests, ConstructDClassAttachesGeneratedPropertiesToStructBase)
	{
		static const Durin::DurinCodeGen::FInt32PropertyParams ValuePropertyParams = {
			"Value",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, Value)
		};
		static const Durin::DurinCodeGen::FObjectPropertyParams ObjectPropertyParams =
			Durin::DurinCodeGen::FObjectPropertyParams::Raw<Durin::DObject>(
				"ObjectValue",
				Durin::EPropertyFlags::Edit,
				1,
				STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, ObjectValue),
				&Durin::DObject::StaticClass
			);
		static const Durin::DurinCodeGen::FObjectPropertyParams ObjectPtrPropertyParams =
			Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
				"ObjectPtrValue",
				Durin::EPropertyFlags::None,
				1,
				STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, ObjectPtrValue),
				&Durin::DObject::StaticClass
			);
		static const Durin::DurinCodeGen::FStringPropertyParams StringPropertyParams = {
			"StringValue",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, StringValue)
		};
		static const Durin::DurinCodeGen::FNamePropertyParams NamePropertyParams = {
			"NameValue",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, NameValue)
		};
		static const Durin::DurinCodeGen::FObjectPropertyParams ObjectArrayInnerPropertyParams =
			Durin::DurinCodeGen::FObjectPropertyParams::Raw<Durin::DObject>(
				"ObjectArray_Inner",
				Durin::EPropertyFlags::None,
				1,
				0,
				&Durin::DObject::StaticClass
			);
		static const Durin::DurinCodeGen::FArrayPropertyParams ObjectArrayPropertyParams = {
			"ObjectArray",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, ObjectArray),
			&ObjectArrayInnerPropertyParams,
			&GVectorPropertyHelper<Durin::DObject*>
		};
		static const Durin::DurinCodeGen::FObjectPropertyParams ObjectPtrArrayInnerPropertyParams =
			Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>(
				"ObjectPtrArray_Inner",
				Durin::EPropertyFlags::None,
				1,
				0,
				&Durin::DObject::StaticClass
			);
		static const Durin::DurinCodeGen::FArrayPropertyParams ObjectPtrArrayPropertyParams = {
			"ObjectPtrArray",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, ObjectPtrArray),
			&ObjectPtrArrayInnerPropertyParams,
			&GVectorPropertyHelper<Durin::TObjectPtr<Durin::DObject>>
		};
		static const Durin::DurinCodeGen::FStringPropertyParams StringToIntKeyPropertyParams = {
			"StringToInt_Key",
			Durin::EPropertyFlags::None,
			1,
			0
		};
		static const Durin::DurinCodeGen::FInt32PropertyParams StringToIntValuePropertyParams = {
			"StringToInt_Value",
			Durin::EPropertyFlags::None,
			1,
			0
		};
		static const Durin::DurinCodeGen::FMapPropertyParams StringToIntPropertyParams = {
			"StringToInt",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, StringToInt),
			&StringToIntKeyPropertyParams,
			&StringToIntValuePropertyParams,
			&GMapPropertyHelper<std::string, int32>
		};
		static const Durin::DurinCodeGen::FInt32PropertyParams NestedScoresInnerInnerPropertyParams = {
			"NestedScores_Inner_Inner",
			Durin::EPropertyFlags::None,
			1,
			0
		};
		static const Durin::DurinCodeGen::FArrayPropertyParams NestedScoresInnerPropertyParams = {
			"NestedScores_Inner",
			Durin::EPropertyFlags::None,
			1,
			0,
			&NestedScoresInnerInnerPropertyParams,
			&GVectorPropertyHelper<int32>
		};
		static const Durin::DurinCodeGen::FArrayPropertyParams NestedScoresPropertyParams = {
			"NestedScores",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, NestedScores),
			&NestedScoresInnerPropertyParams,
			&GVectorPropertyHelper<std::vector<int32>>
		};
		static const Durin::DurinCodeGen::FStringPropertyParams ObjectListsKeyPropertyParams = {
			"ObjectLists_Key",
			Durin::EPropertyFlags::None,
			1,
			0
		};
		static const Durin::DurinCodeGen::FObjectPropertyParams ObjectListsValueInnerPropertyParams =
			Durin::DurinCodeGen::FObjectPropertyParams::Raw<Durin::DObject>(
				"ObjectLists_Value_Inner",
				Durin::EPropertyFlags::None,
				1,
				0,
				&Durin::DObject::StaticClass
			);
		static const Durin::DurinCodeGen::FArrayPropertyParams ObjectListsValuePropertyParams = {
			"ObjectLists_Value",
			Durin::EPropertyFlags::None,
			1,
			0,
			&ObjectListsValueInnerPropertyParams,
			&GVectorPropertyHelper<Durin::DObject*>
		};
		static const Durin::DurinCodeGen::FMapPropertyParams ObjectListsPropertyParams = {
			"ObjectLists",
			Durin::EPropertyFlags::None,
			1,
			STRUCT_OFFSET_UINT16(FReflectedPropertyOwnerForTest, ObjectLists),
			&ObjectListsKeyPropertyParams,
			&ObjectListsValuePropertyParams,
			&GMapPropertyHelper<std::string, std::vector<Durin::DObject*>>
		};
		static const Durin::DurinCodeGen::FPropertyParamsBase* const PropertyParams[] = {
			&ValuePropertyParams,
			&ObjectPropertyParams,
			&ObjectPtrPropertyParams,
			&StringPropertyParams,
			&NamePropertyParams,
			&ObjectArrayPropertyParams,
			&ObjectPtrArrayPropertyParams,
			&StringToIntPropertyParams,
			&NestedScoresPropertyParams,
			&ObjectListsPropertyParams
		};
		static const Durin::DurinCodeGen::FClassParams ClassParams = {
			&Z_Construct_DClass_FReflectedPropertyOwnerForTest_NoRegister,
			"FReflectedPropertyOwnerForTest",
			"FReflectedPropertyOwnerForTest",
			PropertyParams,
			10
		};

		Durin::DClass* Class = Durin::DurinCodeGen::ConstructDClass(ClassParams);

		ASSERT_NE(Class, nullptr);
		ASSERT_NE(Class->GetChildProperties(), nullptr);
		EXPECT_EQ(Class->GetChildProperties()->NamePrivate.ToString(), "Value");
		EXPECT_NE(Class->GetChildProperties()->GetNext(), nullptr);
		EXPECT_EQ(Class->GetStructureSize(), sizeof(FReflectedPropertyOwnerForTest));
		EXPECT_EQ(Class->GetMinAlignment(), alignof(FReflectedPropertyOwnerForTest));

		auto* ValueProperty = Class->FindPropertyByName("Value");
		ASSERT_NE(ValueProperty, nullptr);
		EXPECT_EQ(ValueProperty->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Int32);
		EXPECT_EQ(ValueProperty->GetElementSize(), sizeof(int32));
		EXPECT_TRUE(ValueProperty->ClassPrivate->IsChildOf(Durin::FNumericProperty::StaticClass()));

		FReflectedPropertyOwnerForTest Instance;
		*ValueProperty->ContainerPtrToValuePtr<int32>(&Instance) = 42;
		EXPECT_EQ(Instance.Value, 42);

		auto* ObjectProperty = static_cast<Durin::FObjectProperty*>(Class->FindPropertyByName("ObjectValue"));
		ASSERT_NE(ObjectProperty, nullptr);
		EXPECT_EQ(ObjectProperty->GetReferencedClass(), Durin::DObject::StaticClass());
		EXPECT_TRUE(ObjectProperty->HasAnyPropertyFlags(Durin::EPropertyFlags::Edit));

		Durin::DObject* ReferencedObject = Durin::NewObject<Durin::DObject>();
		Instance.ObjectValue = ReferencedObject;
		EXPECT_EQ(ObjectProperty->GetObjectPropertyValue(&Instance), ReferencedObject);
		Instance.ObjectValue = nullptr;
		ObjectProperty->SetObjectPropertyValue(&Instance, ReferencedObject);
		EXPECT_EQ(Instance.ObjectValue, ReferencedObject);

		auto* ObjectPtrProperty = static_cast<Durin::FObjectProperty*>(Class->FindPropertyByName("ObjectPtrValue"));
		ASSERT_NE(ObjectPtrProperty, nullptr);
		EXPECT_TRUE(ObjectPtrProperty->IsObjectPtrWrapper());
		Instance.ObjectPtrValue = ReferencedObject;
		EXPECT_EQ(ObjectPtrProperty->GetObjectPropertyValue(&Instance), ReferencedObject);
		Instance.ObjectPtrValue.Reset();
		ObjectPtrProperty->SetObjectPropertyValue(&Instance, ReferencedObject);
		EXPECT_EQ(Instance.ObjectPtrValue.Get(), ReferencedObject);

		auto* StringProperty = static_cast<Durin::FStringProperty*>(Class->FindPropertyByName("StringValue"));
		ASSERT_NE(StringProperty, nullptr);
		*StringProperty->GetStringValuePtr(&Instance) = "Durin";
		EXPECT_EQ(Instance.StringValue, "Durin");

		auto* NameProperty = static_cast<Durin::FNameProperty*>(Class->FindPropertyByName("NameValue"));
		ASSERT_NE(NameProperty, nullptr);
		EXPECT_TRUE(NameProperty->ClassPrivate->IsChildOf(Durin::FNameProperty::StaticClass()));
		*NameProperty->GetNameValuePtr(&Instance) = Durin::FName("ReflectedName_7");
		EXPECT_EQ(Instance.NameValue.ToString(), "ReflectedName_7");

		auto* ArrayProperty = static_cast<Durin::FArrayProperty*>(Class->FindPropertyByName("ObjectArray"));
		ASSERT_NE(ArrayProperty, nullptr);
		ASSERT_NE(ArrayProperty->GetInner(), nullptr);
		EXPECT_TRUE(ArrayProperty->HasArrayOps());
		EXPECT_EQ(ArrayProperty->GetContainerPtr(&Instance), &Instance.ObjectArray);
		EXPECT_EQ(ArrayProperty->GetInner()->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Object);
		EXPECT_EQ(ArrayProperty->GetInner()->GetReferencedClass(), Durin::DObject::StaticClass());
		EXPECT_EQ(Class->FindPropertyByName("ObjectArray_Inner"), nullptr);
		Instance.ObjectArray.push_back(ReferencedObject);
		ASSERT_EQ(ArrayProperty->Num(&Instance), 1u);
		EXPECT_EQ(*static_cast<Durin::DObject* const*>(ArrayProperty->GetElementPtr(&Instance, 0)), ReferencedObject);

		auto* ObjectPtrArrayProperty = static_cast<Durin::FArrayProperty*>(Class->FindPropertyByName("ObjectPtrArray"));
		ASSERT_NE(ObjectPtrArrayProperty, nullptr);
		ASSERT_NE(ObjectPtrArrayProperty->GetInner(), nullptr);
		EXPECT_TRUE(ObjectPtrArrayProperty->HasArrayOps());
		EXPECT_TRUE(ObjectPtrArrayProperty->GetInner()->IsObjectPtrWrapper());
		EXPECT_EQ(ObjectPtrArrayProperty->GetInner()->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Object);
		EXPECT_EQ(ObjectPtrArrayProperty->GetInner()->GetReferencedClass(), Durin::DObject::StaticClass());
		ObjectPtrArrayProperty->Resize(&Instance, 1);
		static_cast<Durin::TObjectPtr<Durin::DObject>*>(ObjectPtrArrayProperty->GetMutableElementPtr(&Instance, 0))->operator=(ReferencedObject);
		EXPECT_EQ(Instance.ObjectPtrArray[0].Get(), ReferencedObject);

		auto* MapProperty = static_cast<Durin::FMapProperty*>(Class->FindPropertyByName("StringToInt"));
		ASSERT_NE(MapProperty, nullptr);
		ASSERT_NE(MapProperty->GetKeyProp(), nullptr);
		ASSERT_NE(MapProperty->GetValueProp(), nullptr);
		EXPECT_EQ(MapProperty->GetContainerPtr(&Instance), &Instance.StringToInt);
		EXPECT_EQ(MapProperty->GetKeyProp()->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::String);
		EXPECT_EQ(MapProperty->GetValueProp()->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Int32);
		EXPECT_EQ(Class->FindPropertyByName("StringToInt_Key"), nullptr);
		EXPECT_EQ(Class->FindPropertyByName("StringToInt_Value"), nullptr);

		auto* NestedArrayProperty = static_cast<Durin::FArrayProperty*>(Class->FindPropertyByName("NestedScores"));
		ASSERT_NE(NestedArrayProperty, nullptr);
		auto* NestedArrayInner = static_cast<Durin::FArrayProperty*>(NestedArrayProperty->GetInner());
		ASSERT_NE(NestedArrayInner, nullptr);
		ASSERT_NE(NestedArrayInner->GetInner(), nullptr);
		EXPECT_TRUE(NestedArrayProperty->HasArrayOps());
		EXPECT_TRUE(NestedArrayInner->HasArrayOps());
		EXPECT_EQ(NestedArrayInner->GetOwnerProperty(), NestedArrayProperty);
		EXPECT_EQ(NestedArrayInner->GetInner()->GetOwnerProperty(), NestedArrayInner);
		EXPECT_EQ(NestedArrayInner->GetInner()->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Int32);
		EXPECT_EQ(Class->FindPropertyByName("NestedScores_Inner"), nullptr);
		EXPECT_EQ(Class->FindPropertyByName("NestedScores_Inner_Inner"), nullptr);

		std::vector<std::string> NestedNames;
		Durin::ForEachNestedProperty(
			NestedArrayProperty,
			[&NestedNames](Durin::FProperty* Property) {
				NestedNames.push_back(Property->NamePrivate.ToString());
			}
		);
		ASSERT_EQ(NestedNames.size(), 2u);
		EXPECT_EQ(NestedNames[0], "NestedScores_Inner");
		EXPECT_EQ(NestedNames[1], "NestedScores_Inner_Inner");

		auto* ObjectListsProperty = static_cast<Durin::FMapProperty*>(Class->FindPropertyByName("ObjectLists"));
		ASSERT_NE(ObjectListsProperty, nullptr);
		ASSERT_NE(ObjectListsProperty->GetKeyProp(), nullptr);
		auto* ObjectListsValue = static_cast<Durin::FArrayProperty*>(ObjectListsProperty->GetValueProp());
		ASSERT_NE(ObjectListsValue, nullptr);
		ASSERT_NE(ObjectListsValue->GetInner(), nullptr);
		EXPECT_EQ(ObjectListsProperty->GetKeyProp()->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::String);
		EXPECT_EQ(ObjectListsValue->GetOwnerProperty(), ObjectListsProperty);
		EXPECT_EQ(ObjectListsValue->GetInner()->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Object);
		EXPECT_EQ(ObjectListsValue->GetInner()->GetReferencedClass(), Durin::DObject::StaticClass());

		Durin::MarkAsGarbage(ReferencedObject);
	}

	TEST(FCoreDObjectReflectionTests, TypedBuiltInLeavesSupportDetachedDefaultDestroyAndCopy)
	{
		Durin::DStruct* Struct = GetBuiltInLeafOwnerStructForTest();
		ASSERT_NE(Struct, nullptr);

		FBuiltInLeafOwnerForTest DefaultOwner;
		FBuiltInLeafOwnerForTest Source;
		Source.BoolValue = true;
		Source.Int8Value = -8;
		Source.Int16Value = -16;
		Source.Int32Value = -32;
		Source.Int64Value = -64;
		Source.UInt8Value = 8;
		Source.UInt16Value = 16;
		Source.UInt32Value = 32;
		Source.UInt64Value = 64;
		Source.FloatValue = 1.25f;
		Source.DoubleValue = 2.5;
		Source.StringValue = "TypedLeaf";
		Source.NameValue = Durin::FName("TypedLeafName");
		Source.GuidValue = Durin::FGuid(1, 2, 3, 4);
		Source.FixedValues[0] = 31;
		Source.FixedValues[1] = 32;
		Source.EnumInt8 = 1;
		Source.EnumInt16 = 2;
		Source.EnumInt32 = 3;
		Source.EnumInt64 = 4;
		Source.EnumUInt8 = 5;
		Source.EnumUInt16 = 6;
		Source.EnumUInt32 = 7;
		Source.EnumUInt64 = 8;
		Durin::DObject* ReferencedObject = Durin::NewObject<Durin::DObject>();
		Source.RawObject = ReferencedObject;
		Source.ObjectPtr = ReferencedObject;

		size_t NumProperties = 0;
		for (Durin::FProperty* Property = static_cast<Durin::FProperty*>(Struct->GetChildProperties());
			 Property;
			 Property = static_cast<Durin::FProperty*>(Property->GetNext()))
		{
			++NumProperties;
			EXPECT_TRUE(Property->CanDefaultConstructValue()) << Property->NamePrivate.ToString();
			EXPECT_TRUE(Property->CanDestroyValue()) << Property->NamePrivate.ToString();
			EXPECT_TRUE(Property->CanCopyConstructValue()) << Property->NamePrivate.ToString();
			EXPECT_TRUE(Property->CanCopyAssignValue()) << Property->NamePrivate.ToString();
			EXPECT_GT(Property->GetValueSize(), 0u);
			EXPECT_GT(Property->GetValueAlignment(), 0u);

			const uint32 ArrayIndex = Property->NamePrivate.ToString() == "FixedValues" ? 1u : 0u;
			Durin::FReflectedValueStorage DefaultStorage;
			ASSERT_TRUE(DefaultStorage.DefaultConstruct(Property, ArrayIndex))
				<< Property->NamePrivate.ToString();
			EXPECT_TRUE(Durin::ArePropertyValuesIdentical(
				Property, DefaultStorage.GetContainer(), ArrayIndex, &DefaultOwner, ArrayIndex
			));

			Durin::FReflectedValueStorage CopyStorage;
			ASSERT_TRUE(CopyStorage.CopyConstruct(
				Property, Property->GetValuePtr(&Source, ArrayIndex), ArrayIndex
			))
				<< Property->NamePrivate.ToString();
			EXPECT_TRUE(Durin::ArePropertyValuesIdentical(
				Property, CopyStorage.GetContainer(), ArrayIndex, &Source, ArrayIndex
			));
			ASSERT_TRUE(CopyStorage.CopyAssign(Property->GetValuePtr(&DefaultOwner, ArrayIndex)))
				<< Property->NamePrivate.ToString();
			EXPECT_TRUE(Durin::ArePropertyValuesIdentical(
				Property, CopyStorage.GetContainer(), ArrayIndex, &DefaultOwner, ArrayIndex
			));
		}

		EXPECT_EQ(NumProperties, 25u);
		Durin::MarkAsGarbage(ReferencedObject);
	}

	TEST(FCoreDObjectReflectionTests, DeclarativeStructOpsMatchCompilerAndTraitCapabilities)
	{
		const Durin::FDStructOps& Ordinary = Durin::GetDStructOps<StructOpsTest::FOrdinary>();
		EXPECT_EQ(Ordinary.Version, 2u);
		auto Obsolete = Ordinary;
		Obsolete.Version = 1;
		EXPECT_FALSE(Durin::IsValidDStructOps(Obsolete));
		EXPECT_TRUE(Durin::EnumHasAnyFlags(Ordinary.Flags, Durin::EDStructOpsFlags::DefaultConstruct));
		EXPECT_TRUE(Durin::EnumHasAnyFlags(Ordinary.Flags, Durin::EDStructOpsFlags::TriviallyDestructible));
		EXPECT_TRUE(Durin::EnumHasAnyFlags(Ordinary.Flags, Durin::EDStructOpsFlags::CopyConstruct));
		EXPECT_TRUE(Durin::EnumHasAnyFlags(Ordinary.Flags, Durin::EDStructOpsFlags::CopyAssign));
		EXPECT_TRUE(Durin::EnumHasAnyFlags(Ordinary.Flags, Durin::EDStructOpsFlags::AuthoredFieldsComplete));
		EXPECT_EQ(Ordinary.Destroy, nullptr);
		EXPECT_EQ(Ordinary.ZeroConstruct, nullptr);
		EXPECT_EQ(Ordinary.Identical, nullptr);
		EXPECT_EQ(Ordinary.Serialize, nullptr);
		EXPECT_EQ(Ordinary.PostDeserialize, nullptr);
		EXPECT_EQ(Ordinary.CollectReferences, nullptr);

		alignas(StructOpsTest::FOrdinary) std::byte OrdinaryStorage[sizeof(StructOpsTest::FOrdinary)];
		Ordinary.DefaultConstruct(OrdinaryStorage);
		auto* OrdinaryValue = std::launder(reinterpret_cast<StructOpsTest::FOrdinary*>(OrdinaryStorage));
		EXPECT_EQ(OrdinaryValue->Value, 7);

		const Durin::FDStructOps& MoveOnly = Durin::GetDStructOps<StructOpsTest::FMoveOnly>();
		EXPECT_NE(MoveOnly.DefaultConstruct, nullptr);
		EXPECT_EQ(MoveOnly.CopyConstruct, nullptr);
		EXPECT_EQ(MoveOnly.CopyAssign, nullptr);

		const Durin::FDStructOps& DeletedDefault = Durin::GetDStructOps<StructOpsTest::FDeletedDefault>();
		EXPECT_EQ(DeletedDefault.DefaultConstruct, nullptr);
		EXPECT_NE(DeletedDefault.CopyConstruct, nullptr);
		EXPECT_NE(DeletedDefault.CopyAssign, nullptr);

		const Durin::FDStructOps& NonTrivial = Durin::GetDStructOps<StructOpsTest::FNonTrivial>();
		EXPECT_FALSE(Durin::EnumHasAnyFlags(NonTrivial.Flags, Durin::EDStructOpsFlags::TriviallyDestructible));
		ASSERT_NE(NonTrivial.DefaultConstruct, nullptr);
		ASSERT_NE(NonTrivial.Destroy, nullptr);
		alignas(StructOpsTest::FNonTrivial) std::byte NonTrivialStorage[sizeof(StructOpsTest::FNonTrivial)];
		NonTrivial.DefaultConstruct(NonTrivialStorage);
		NonTrivial.Destroy(NonTrivialStorage);

		const Durin::FDStructOps& Custom = Durin::GetDStructOps<StructOpsTest::FCustomOps>();
		EXPECT_NE(Custom.ZeroConstruct, nullptr);
		EXPECT_NE(Custom.Identical, nullptr);
		EXPECT_NE(Custom.Serialize, nullptr);
		EXPECT_NE(Custom.PostDeserialize, nullptr);
		EXPECT_NE(Custom.CollectReferences, nullptr);
		EXPECT_FALSE(Durin::EnumHasAnyFlags(Custom.Flags, Durin::EDStructOpsFlags::AuthoredFieldsComplete));
		const StructOpsTest::FCustomOps EqualLeft{42};
		const StructOpsTest::FCustomOps EqualRight{42};
		EXPECT_TRUE(Custom.Identical(&EqualLeft, &EqualRight));
	}

	TEST(FCoreDObjectReflectionTests, SemanticArchiveCapabilitiesScopesAndFailuresAreSticky)
	{
		int32 Sentinel = 73;
		Durin::FArchive Unsupported({
			Durin::EArchiveDirection::Load,
			Durin::EArchivePurpose::ObjectGraph,
			Durin::EArchiveCapability::None});
		Unsupported << Sentinel;
		ASSERT_TRUE(Unsupported.IsError());
		ASSERT_NE(Unsupported.GetFailure(), nullptr);
		EXPECT_EQ(Unsupported.GetFailure()->Code, Durin::EArchiveFailureCode::UnsupportedCapability);
		EXPECT_EQ(Sentinel, 73);
		Unsupported.Fail(Durin::EArchiveFailureCode::InvalidData, "replacement failure");
		EXPECT_EQ(Unsupported.GetFailure()->Code, Durin::EArchiveFailureCode::UnsupportedCapability);

		Durin::DObject* Object = Durin::NewObject<Durin::DObject>();
		ASSERT_NE(Object, nullptr);

		Durin::FByteBuffer MissingBaseBytes;
		Durin::FMemoryWriter MissingBaseWriter(MissingBaseBytes);
		{
			auto ObjectScope = MissingBaseWriter.EnterObject(*Object);
		}
		ASSERT_NE(MissingBaseWriter.GetFailure(), nullptr);
		EXPECT_EQ(MissingBaseWriter.GetFailure()->Code,
			Durin::EArchiveFailureCode::MissingBaseReflectedFields);

		Durin::FByteBuffer DuplicateBaseBytes;
		Durin::FMemoryWriter DuplicateBaseWriter(DuplicateBaseBytes);
		{
			auto ObjectScope = DuplicateBaseWriter.EnterObject(*Object);
			DuplicateBaseWriter.MarkBaseReflectedFieldsSerialized();
			DuplicateBaseWriter.MarkBaseReflectedFieldsSerialized();
		}
		ASSERT_NE(DuplicateBaseWriter.GetFailure(), nullptr);
		EXPECT_EQ(DuplicateBaseWriter.GetFailure()->Code,
			Durin::EArchiveFailureCode::DuplicateBaseReflectedFields);

		Durin::FByteBuffer DuplicateBytes;
		Durin::FMemoryWriter DuplicateWriter(DuplicateBytes);
		{
			auto ObjectScope = DuplicateWriter.EnterObject(*Object);
			DuplicateWriter.MarkBaseReflectedFieldsSerialized();
			Durin::FArchiveFieldDescriptor Field{
				.DeclaringType = Durin::FName("Tests::SemanticArchiveScopeObject"),
				.Name = Durin::FName("Value"),
				.LogicalType = Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)};
			auto Parent = DuplicateWriter.EnterField(Field);
			Field.Name = Durin::FName("Child_7");
			for (uint64 Index : {0u, 1u})
			{
				auto Element = DuplicateWriter.EnterArrayElement(Index);
				auto Child = DuplicateWriter.EnterField(Field);
			}
			{
				auto Fixed = DuplicateWriter.EnterFixedArrayElement(0);
				auto Child = DuplicateWriter.EnterField(Field);
			}
			{
				auto Key = DuplicateWriter.EnterMapKey(0);
				auto Element = DuplicateWriter.EnterArrayElement(0);
				auto Child = DuplicateWriter.EnterField(Field);
			}
			{
				auto Value = DuplicateWriter.EnterMapValue(0);
				auto Element = DuplicateWriter.EnterArrayElement(0);
				auto Child = DuplicateWriter.EnterField(Field);
			}
			{
				auto Element = DuplicateWriter.EnterArrayElement(0);
				auto OtherType = Field;
				OtherType.DeclaringType = Durin::FName("Tests::Other");
				auto Child = DuplicateWriter.EnterField(OtherType);
			}
			ASSERT_FALSE(DuplicateWriter.IsError());
			auto Revisited = DuplicateWriter.EnterArrayElement(0);
			auto DuplicateChild = DuplicateWriter.EnterField(Field);
		}
		ASSERT_NE(DuplicateWriter.GetFailure(), nullptr);
		EXPECT_EQ(DuplicateWriter.GetFailure()->Code, Durin::EArchiveFailureCode::DuplicateField);
		EXPECT_TRUE(DuplicateWriter.GetFailure()->Path.ends_with(".Field[Tests::SemanticArchiveScopeObject::Value].Array[0]"));
		EXPECT_TRUE(DuplicateWriter.GetFailure()->Message.contains("Tests::SemanticArchiveScopeObject::Child_7"));

		Durin::FByteBuffer NestedBytes;
		Durin::FMemoryWriter NestedWriter(NestedBytes);
		{
			const Durin::FArchiveFieldDescriptor Field{.Name = Durin::FName("Nested")};
			auto Outer = NestedWriter.EnterObject(*Object);
			NestedWriter.MarkBaseReflectedFieldsSerialized();
			auto OuterField = NestedWriter.EnterField(Field);
			auto Inner = NestedWriter.EnterObject(*Object);
			NestedWriter.MarkBaseReflectedFieldsSerialized();
			auto InnerField = NestedWriter.EnterField(Field);
			auto Element = NestedWriter.EnterMapValue(3);
			ASSERT_FALSE(NestedWriter.IsError());
			NestedWriter.Fail(Durin::EArchiveFailureCode::InvalidData, "test");
		}
		ASSERT_NE(NestedWriter.GetFailure(), nullptr);
		const std::string ObjectPath = std::format("Object[?:{}:{}]", Object->GetClass()->GetQualifiedName().ToString(), Object->GetObjectPath());
		const std::string FieldPath = ".Field[" + Durin::FName{}.ToString() + "::Nested]";
		EXPECT_EQ(NestedWriter.GetFailure()->Path, ObjectPath + FieldPath + ObjectPath + FieldPath + ".MapValue[3]");

		Durin::FByteBuffer UnbalancedBytes;
		Durin::FMemoryWriter UnbalancedWriter(UnbalancedBytes);
		{
			auto ObjectScope = UnbalancedWriter.EnterObject(*Object);
			UnbalancedWriter.MarkBaseReflectedFieldsSerialized();
			Durin::FArchiveFieldDescriptor Field{
				.Name = Durin::FName("OpenField"),
				.LogicalType = Durin::FArchiveLogicalTypeDescriptor::Guid()};
			auto FieldScope = UnbalancedWriter.EnterField(Field);
			ObjectScope = {};
		}
		ASSERT_NE(UnbalancedWriter.GetFailure(), nullptr);
		EXPECT_EQ(UnbalancedWriter.GetFailure()->Code, Durin::EArchiveFailureCode::UnbalancedScope);

		Durin::DStruct IncompleteStruct(
			Durin::EC_StaticConstructor,
			Durin::FName("Tests::FIncompleteAuthoredStruct"),
			Durin::FName("FIncompleteAuthoredStruct"),
			sizeof(StructOpsTest::FIncompleteAuthoredStruct),
			alignof(StructOpsTest::FIncompleteAuthoredStruct),
			Durin::EObjectFlags::Transient);
		Durin::FDStructOps IncompleteOps;
		IncompleteStruct.InitializeOps(&IncompleteOps);
		Durin::FNumericProperty ReflectedValue(
			Durin::FFieldVariant(&IncompleteStruct), Durin::FName("Value"),
			Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::None, 1,
			STRUCT_OFFSET_UINT16(StructOpsTest::FIncompleteAuthoredStruct, Value),
			sizeof(int32), Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
		IncompleteStruct.SetChildProperties(&ReflectedValue);
		Durin::FStructProperty IncompleteProperty(
			Durin::FFieldVariant(), Durin::FName("Incomplete"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, &IncompleteStruct);
		StructOpsTest::FIncompleteAuthoredStruct IncompleteValue{41};
		Durin::FByteBuffer MalformedBytes;
		Durin::FMemoryWriter AuthoredWriter(
			MalformedBytes, Durin::EArchivePurpose::AuthoredPackage);
		Durin::SerializeReflectedPropertyValue(
			AuthoredWriter, IncompleteProperty, &IncompleteValue);
		ASSERT_NE(AuthoredWriter.GetFailure(), nullptr);
		EXPECT_EQ(AuthoredWriter.GetFailure()->Code, Durin::EArchiveFailureCode::MalformedSerializer);
		EXPECT_TRUE(MalformedBytes.empty());

		Durin::MarkAsGarbage(Object);
	}

	TEST(FCoreDObjectReflectionTests, BuiltInMathStructsExposeNestedFieldMetadataAndOperations)
	{
		Durin::DStruct* FloatVector2Struct = Durin::Z_Construct_DStruct_FVector2f();
		Durin::DStruct* FloatVectorStruct = Durin::Z_Construct_DStruct_FVector3f();
		Durin::DStruct* FloatVector4Struct = Durin::Z_Construct_DStruct_FVector4f();
		Durin::DStruct* Vector2Struct = Durin::Z_Construct_DStruct_FVector2();
		Durin::DStruct* VectorStruct = Durin::Z_Construct_DStruct_FVector3();
		Durin::DStruct* Vector4Struct = Durin::Z_Construct_DStruct_FVector4();
		Durin::DStruct* QuatStruct = Durin::Z_Construct_DStruct_FQuat();
		Durin::DStruct* TransformStruct = Durin::Z_Construct_DStruct_FTransform();
		Durin::DStruct* ColorStruct = Durin::Z_Construct_DStruct_FLinearColor();
		ASSERT_NE(FloatVector2Struct, nullptr);
		ASSERT_NE(FloatVectorStruct, nullptr);
		ASSERT_NE(FloatVector4Struct, nullptr);
		ASSERT_NE(Vector2Struct, nullptr);
		ASSERT_NE(VectorStruct, nullptr);
		ASSERT_NE(Vector4Struct, nullptr);
		ASSERT_NE(QuatStruct, nullptr);
		ASSERT_NE(TransformStruct, nullptr);
		ASSERT_NE(ColorStruct, nullptr);
		EXPECT_EQ(FloatVector2Struct->GetQualifiedName().ToString(), "Durin::FVector2f");
		EXPECT_EQ(FloatVectorStruct->GetQualifiedName().ToString(), "Durin::FVector3f");
		EXPECT_EQ(FloatVector4Struct->GetQualifiedName().ToString(), "Durin::FVector4f");
		EXPECT_EQ(Vector2Struct->GetQualifiedName().ToString(), "Durin::FVector2");
		EXPECT_EQ(VectorStruct->GetQualifiedName().ToString(), "Durin::FVector3");
		EXPECT_EQ(Vector4Struct->GetQualifiedName().ToString(), "Durin::FVector4");
		EXPECT_EQ(QuatStruct->GetQualifiedName().ToString(), "Durin::FQuat");
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FVector2f"), FloatVector2Struct);
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FVector3f"), FloatVectorStruct);
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FVector4f"), FloatVector4Struct);
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FVector2"), Vector2Struct);
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FVector3"), VectorStruct);
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FVector4"), Vector4Struct);
		EXPECT_EQ(Durin::FindStructByQualifiedName(Durin::FName("Durin::FTransform")), TransformStruct);
		EXPECT_EQ(ColorStruct->GetQualifiedName().ToString(), "Durin::FLinearColor");
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FLinearColor"), ColorStruct);
		for (Durin::DStruct* Struct : {FloatVector2Struct, FloatVectorStruct, FloatVector4Struct,
				 Vector2Struct, VectorStruct, Vector4Struct, QuatStruct, TransformStruct, ColorStruct})
		{
			EXPECT_EQ(Struct->GetDefaultState(), Durin::EDStructDefaultState::Ready);
			EXPECT_EQ(Struct->GetDefaultReason(), Durin::EDStructDefaultReason::None);
			EXPECT_NE(Struct->GetDefaultValue(), nullptr);
			EXPECT_TRUE(Struct->CanDefaultConstruct());
			EXPECT_TRUE(Struct->CanDestroy());
			EXPECT_FALSE(Struct->NeedsDestroy());
			EXPECT_TRUE(Struct->CanCopyConstruct());
			EXPECT_TRUE(Struct->CanCopyAssign());
			EXPECT_FALSE(Struct->CanZeroConstruct());
			EXPECT_FALSE(Struct->HasIdentical());
			EXPECT_FALSE(Struct->HasSerializer());
			EXPECT_FALSE(Struct->HasPostDeserialize());
			EXPECT_FALSE(Struct->HasReferenceCollector());
			EXPECT_TRUE(Struct->HasCompleteAuthoredFields());
		}
		EXPECT_EQ(VectorStruct->GetStructureSize(), sizeof(Durin::FVector3));
		EXPECT_EQ(VectorStruct->GetMinAlignment(), alignof(Durin::FVector3));
		EXPECT_EQ(FloatVectorStruct->GetStructureSize(), sizeof(Durin::FVector3f));
		EXPECT_EQ(FloatVectorStruct->GetMinAlignment(), alignof(Durin::FVector3f));
		for (const auto& [Struct, Components] : std::array{
				 std::pair{FloatVector2Struct, std::array<const char*, 4>{"x", "y", nullptr, nullptr}},
				 std::pair{FloatVectorStruct, std::array<const char*, 4>{"x", "y", "z", nullptr}},
				 std::pair{FloatVector4Struct, std::array<const char*, 4>{"x", "y", "z", "w"}}
			 })
		{
			for (const char* Component : Components)
			{
				if (!Component) continue;
				Durin::FProperty* Field = Struct->FindPropertyByName(Component, Durin::EPropertyScope::DeclaredOnly);
				ASSERT_NE(Field, nullptr);
				EXPECT_EQ(Field->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Float);
				EXPECT_EQ(Field->GetElementSize(), sizeof(float));
			}
		}
		for (const auto& [Struct, Components] : std::array{
				 std::pair{Vector2Struct, std::array<const char*, 4>{"x", "y", nullptr, nullptr}},
				 std::pair{VectorStruct, std::array<const char*, 4>{"x", "y", "z", nullptr}},
				 std::pair{Vector4Struct, std::array<const char*, 4>{"x", "y", "z", "w"}}
			 })
		{
			for (const char* Component : Components)
			{
				if (!Component) continue;
				Durin::FProperty* Field = Struct->FindPropertyByName(Component, Durin::EPropertyScope::DeclaredOnly);
				ASSERT_NE(Field, nullptr);
				EXPECT_EQ(Field->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Double);
				EXPECT_EQ(Field->GetElementSize(), sizeof(double));
			}
		}
		for (const char* Channel : {"R", "G", "B", "A"})
		{
			Durin::FProperty* Field = ColorStruct->FindPropertyByName(Channel, Durin::EPropertyScope::DeclaredOnly);
			ASSERT_NE(Field, nullptr);
			EXPECT_EQ(Field->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Float);
			EXPECT_EQ(Field->GetElementSize(), sizeof(float));
		}
		Durin::FProperty* Rotation = TransformStruct->FindPropertyByName("Rotation", Durin::EPropertyScope::DeclaredOnly);
		Durin::FProperty* Translation = TransformStruct->FindPropertyByName("Translation", Durin::EPropertyScope::DeclaredOnly);
		Durin::FProperty* Scale = TransformStruct->FindPropertyByName("Scale3D", Durin::EPropertyScope::DeclaredOnly);
		ASSERT_NE(Rotation, nullptr);
		ASSERT_NE(Translation, nullptr);
		ASSERT_NE(Scale, nullptr);
		EXPECT_EQ(TransformStruct->GetChildProperties(), Rotation);
		EXPECT_EQ(Rotation->GetNext(), Translation);
		EXPECT_EQ(Translation->GetNext(), Scale);
		EXPECT_EQ(Scale->GetNext(), nullptr);
		EXPECT_EQ(Rotation->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Struct);
		auto* RotationStructProperty = static_cast<Durin::FStructProperty*>(Rotation);
		auto* TranslationStructProperty = static_cast<Durin::FStructProperty*>(Translation);
		auto* ScaleStructProperty = static_cast<Durin::FStructProperty*>(Scale);
		EXPECT_EQ(RotationStructProperty->GetStruct(), QuatStruct);
		EXPECT_EQ(TranslationStructProperty->GetStruct(), VectorStruct);
		EXPECT_EQ(ScaleStructProperty->GetStruct(), VectorStruct);
		for (const auto& [Property, Offset] : std::array{
				 std::pair{RotationStructProperty, static_cast<uint16>(STRUCT_OFFSET(Durin::FTransform, Rotation))},
				 std::pair{TranslationStructProperty, static_cast<uint16>(STRUCT_OFFSET(Durin::FTransform, Translation))},
				 std::pair{ScaleStructProperty, static_cast<uint16>(STRUCT_OFFSET(Durin::FTransform, Scale3D))}
			 })
		{
			EXPECT_EQ(Property->GetPropertyFlags(), Durin::EPropertyFlags::None);
			EXPECT_EQ(Property->GetArrayDim(), 1);
			EXPECT_EQ(Property->GetOffset(), Offset);
			EXPECT_FALSE(Property->HasValueAccessors());
			EXPECT_TRUE(Property->HasValueLifecycle());
		}
		EXPECT_EQ(RotationStructProperty->GetElementSize(), QuatStruct->GetStructureSize());
		EXPECT_EQ(TranslationStructProperty->GetElementSize(), VectorStruct->GetStructureSize());
		EXPECT_EQ(ScaleStructProperty->GetElementSize(), VectorStruct->GetStructureSize());
		EXPECT_EQ(TranslationStructProperty->GetValueAlignment(), VectorStruct->GetMinAlignment());
		Durin::FTransform TransformValue;
		EXPECT_EQ(RotationStructProperty->GetValuePtr(&TransformValue), &TransformValue.Rotation);
		EXPECT_EQ(TranslationStructProperty->GetValuePtr(&TransformValue), &TransformValue.Translation);
		EXPECT_EQ(ScaleStructProperty->GetValuePtr(&TransformValue), &TransformValue.Scale3D);

		alignas(Durin::FVector3) std::byte ZeroStorage[sizeof(Durin::FVector3)];
		alignas(Durin::FVector3) std::byte CopyStorage[sizeof(Durin::FVector3)];
		const Durin::FDStructOps& VectorOps = VectorStruct->GetOps();
		VectorOps.DefaultConstruct(ZeroStorage);
		auto* Zero = std::launder(reinterpret_cast<Durin::FVector3*>(ZeroStorage));
		EXPECT_EQ(*Zero, Durin::FVector3(0.0));
		const Durin::FVector3 Source(1.0, 2.0, 3.0);
		VectorOps.CopyConstruct(CopyStorage, &Source);
		auto* Copy = std::launder(reinterpret_cast<Durin::FVector3*>(CopyStorage));
		EXPECT_EQ(*Copy, Source);
		VectorOps.CopyAssign(Zero, Copy);
		EXPECT_EQ(*Zero, Source);

		Durin::FProperty* X = VectorStruct->FindPropertyByName("x", Durin::EPropertyScope::DeclaredOnly);
		Durin::FProperty* Y = VectorStruct->FindPropertyByName("y", Durin::EPropertyScope::DeclaredOnly);
		Durin::FProperty* Z = VectorStruct->FindPropertyByName("z", Durin::EPropertyScope::DeclaredOnly);
		ASSERT_NE(X, nullptr);
		ASSERT_NE(Y, nullptr);
		ASSERT_NE(Z, nullptr);
		EXPECT_EQ(VectorStruct->GetChildProperties(), X);
		EXPECT_EQ(X->GetNext(), Y);
		EXPECT_EQ(Y->GetNext(), Z);
		EXPECT_EQ(Z->GetNext(), nullptr);
		EXPECT_EQ(X->GetValuePtr(&Source), &Source.x);
		EXPECT_EQ(Y->GetValuePtr(&Source), &Source.y);
		EXPECT_EQ(Z->GetValuePtr(&Source), &Source.z);
	}

	TEST(FCoreDObjectReflectionTests, PrecisionSpecificQuaternionAndMatrixStructsExposeCanonicalSchemas)
	{
		Durin::DStruct* FloatVector4Struct = Durin::Z_Construct_DStruct_FVector4f();
		Durin::DStruct* FloatQuatStruct = Durin::Z_Construct_DStruct_FQuatf();
		Durin::DStruct* FloatMatrixStruct = Durin::Z_Construct_DStruct_FMatrix4f();
		ASSERT_NE(FloatVector4Struct, nullptr);
		ASSERT_NE(FloatQuatStruct, nullptr);
		ASSERT_NE(FloatMatrixStruct, nullptr);
		EXPECT_EQ(FloatQuatStruct->GetQualifiedName().ToString(), "Durin::FQuatf");
		EXPECT_EQ(FloatMatrixStruct->GetQualifiedName().ToString(), "Durin::FMatrix4f");
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FQuatf"), FloatQuatStruct);
		EXPECT_EQ(Durin::FindStructByQualifiedName("Durin::FMatrix4f"), FloatMatrixStruct);

		for (const char* Component : {"w", "x", "y", "z"})
		{
			Durin::FProperty* Field = FloatQuatStruct->FindPropertyByName(Component, Durin::EPropertyScope::DeclaredOnly);
			ASSERT_NE(Field, nullptr);
			EXPECT_EQ(Field->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Float);
			EXPECT_EQ(Field->GetElementSize(), sizeof(float));
			EXPECT_TRUE(Field->HasValueAccessors());
		}

		Durin::FMatrix4f Matrix(1.0f);
		for (uint32 ColumnIndex = 0; ColumnIndex < 4; ++ColumnIndex)
		{
			const std::string ColumnName = "Column" + std::to_string(ColumnIndex);
			auto* Column = static_cast<Durin::FStructProperty*>(
				FloatMatrixStruct->FindPropertyByName(ColumnName.c_str(), Durin::EPropertyScope::DeclaredOnly));
			ASSERT_NE(Column, nullptr);
			EXPECT_EQ(Column->GetStruct(), FloatVector4Struct);
			EXPECT_TRUE(Column->HasValueAccessors());
			EXPECT_EQ(Column->GetValuePtr(&Matrix), &Matrix[ColumnIndex]);
			EXPECT_EQ(Column->GetTypedMetadata().Category, "Matrix");
		}
		auto* TransformStruct = Durin::Z_Construct_DStruct_FTransform();
		ASSERT_NE(TransformStruct, nullptr);
		auto* Rotation = TransformStruct->FindPropertyByName("Rotation", Durin::EPropertyScope::DeclaredOnly);
		auto* Translation = TransformStruct->FindPropertyByName("Translation", Durin::EPropertyScope::DeclaredOnly);
		ASSERT_NE(Rotation, nullptr);
		ASSERT_NE(Translation, nullptr);
		EXPECT_EQ(Rotation->GetTypedMetadata().Category, "Transform");
		EXPECT_EQ(Translation->GetTypedMetadata().Category, "Transform");

		const auto* DefaultQuat = static_cast<const Durin::FQuatf*>(FloatQuatStruct->GetDefaultValue());
		const auto* DefaultMatrix = static_cast<const Durin::FMatrix4f*>(FloatMatrixStruct->GetDefaultValue());
		ASSERT_NE(DefaultQuat, nullptr);
		ASSERT_NE(DefaultMatrix, nullptr);
		EXPECT_EQ(*DefaultQuat, Durin::FQuatf(1.0f, 0.0f, 0.0f, 0.0f));
		EXPECT_EQ(*DefaultMatrix, Durin::FMatrix4f(1.0f));
	}

	TEST(FCoreDObjectReflectionTests, TypedMetadataPreservesExactNumericChannelsAndValidatesPropertyEditBounds)
	{
		Durin::FNumericProperty UnsignedProperty(
			Durin::FFieldVariant(), Durin::FName("Unsigned"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::Edit, 1, 0, sizeof(uint64),
			Durin::DurinCodeGen::EPropertyGenFlags::UInt64, nullptr);
		const Durin::FPropertyMetadataParams UnsignedMetadata{
			"Counter", "Exact unsigned value", "Numbers", Durin::EPropertyUnit::Unitless,
			Durin::FPropertyMetadataNumber::FromUnsigned(1), -1,
			Durin::FPropertyMetadataNumber::FromUnsigned(9'007'199'254'740'993ULL),
			Durin::FPropertyMetadataNumber::FromUnsigned(std::numeric_limits<uint64>::max())};
		UnsignedProperty.SetTypedMetadata(&UnsignedMetadata);
		EXPECT_EQ(UnsignedProperty.GetTypedMetadata().ClampMin.Unsigned, 9'007'199'254'740'993ULL);
		EXPECT_EQ(UnsignedProperty.GetTypedMetadata().ClampMax.Unsigned,
			std::numeric_limits<uint64>::max());
		EXPECT_EQ(UnsignedProperty.GetMetaData(Durin::FName("DisplayName")), "Counter");

		uint64 Value = 9'007'199'254'740'993ULL;
		EXPECT_TRUE(Durin::ValidatePropertyEditValue(&UnsignedProperty, &Value));
		Value = 9'007'199'254'740'992ULL;
		const auto Below = Durin::ValidatePropertyEditValue(&UnsignedProperty, &Value);
		EXPECT_EQ(Below.error().Code, Durin::EPropertyEditValueError::BelowMinimum);
		EXPECT_EQ(Below.error().Current.Unsigned, Value);
		EXPECT_EQ(Below.error().Minimum.Unsigned, 9'007'199'254'740'993ULL);

		Durin::FNumericProperty FloatProperty(
			Durin::FFieldVariant(), Durin::FName("Float"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::Edit, 1, 0, sizeof(float),
			Durin::DurinCodeGen::EPropertyGenFlags::Float, nullptr);
		const Durin::FPropertyMetadataParams FloatMetadata{
			nullptr, nullptr, nullptr, Durin::EPropertyUnit::None, {}, 3,
			Durin::FPropertyMetadataNumber::FromFloat(-1.0f),
			Durin::FPropertyMetadataNumber::FromFloat(1.0f)};
		FloatProperty.SetTypedMetadata(&FloatMetadata);
		float FloatValue = std::numeric_limits<float>::quiet_NaN();
		const auto NonFinite = Durin::ValidatePropertyEditValue(&FloatProperty, &FloatValue);
		EXPECT_EQ(NonFinite.error().Code, Durin::EPropertyEditValueError::NonFinite);
		EXPECT_TRUE(std::isnan(NonFinite.error().Current.Float));
		FloatValue = 1.0f;
		EXPECT_TRUE(Durin::ValidatePropertyEditValue(&FloatProperty, &FloatValue));
	}

	TEST(FCoreDObjectReflectionTests, PropertyEditValidationOwnsNestedFailureContext)
	{
		std::expected<void, Durin::FPropertyEditValueError> Failure;
		{
			Durin::DStruct Struct(Durin::EC_StaticConstructor, "Tests::FEditBounds", "FEditBounds",
				sizeof(int32), alignof(int32), Durin::EObjectFlags::Transient);
			Durin::FNumericProperty Count(Durin::FFieldVariant(&Struct), "Count", Durin::EObjectFlags::NoFlags,
				Durin::EPropertyFlags::Edit, 1, 0, sizeof(int32),
				Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
			Struct.SetChildProperties(&Count);
			Durin::FStructProperty Parent(Durin::FFieldVariant(), "Parent", Durin::EObjectFlags::NoFlags,
				Durin::EPropertyFlags::Edit, 2, 0, &Struct);
			const Durin::FPropertyMetadataParams Metadata{nullptr, nullptr, nullptr,
				Durin::EPropertyUnit::None, {}, -1,
				Durin::FPropertyMetadataNumber::FromSigned(1),
				Durin::FPropertyMetadataNumber::FromSigned(10)};
			Parent.SetTypedMetadata(&Metadata);
			int32 Values[] = {5, 0};
			Failure = Durin::ValidatePropertyEditValue(&Parent, Values, 1);
			const auto Invalid = Durin::ValidatePropertyEditValue(&Parent, Values, 2);
			EXPECT_EQ(Invalid.error().Code, Durin::EPropertyEditValueError::InvalidArrayIndex);
			EXPECT_EQ(Invalid.error().ArrayIndex, 2u);
			EXPECT_EQ(Invalid.error().ArrayDim, 2u);
			EXPECT_EQ(Durin::ValidatePropertyEditValue(nullptr, Values).error().Code,
				Durin::EPropertyEditValueError::NullProperty);
			EXPECT_EQ(Durin::ValidatePropertyEditValue(&Parent, nullptr).error().Code,
				Durin::EPropertyEditValueError::NullContainer);
			EXPECT_EQ(Values[0], 5);
			EXPECT_EQ(Values[1], 0);
		}
		EXPECT_EQ(Failure.error().Code, Durin::EPropertyEditValueError::BelowMinimum);
		EXPECT_EQ(Failure.error().PropertyName, "Count");
		EXPECT_EQ(Failure.error().Route, (std::vector<std::string>{"Parent", "Count"}));
		EXPECT_EQ(Failure.error().ArrayIndex, 1u);
		EXPECT_EQ(Failure.error().ArrayDim, 2u);
		EXPECT_EQ(Failure.error().Current.Signed, 0);
		EXPECT_EQ(Failure.error().Minimum.Signed, 1);
		EXPECT_EQ(Failure.error().Maximum.Signed, 10);
	}

	TEST(FCoreDObjectReflectionTests, StructDefaultsPublishAtomicallyAndRejectUnstableOrReentrantConstruction)
	{
		auto MakeOps = [](Durin::FDStructOps::FDefaultConstruct Construct) {
			Durin::FDStructOps Ops;
			Ops.Flags = Durin::EDStructOpsFlags::DefaultConstruct
				| Durin::EDStructOpsFlags::TriviallyDestructible
				| Durin::EDStructOpsFlags::AuthoredFieldsComplete;
			Ops.DefaultConstruct = Construct;
			return Ops;
		};
		auto AttachValue = [](Durin::DStruct& Struct, Durin::FNumericProperty& Property) {
			Struct.SetChildProperties(&Property);
		};

		Durin::FDStructOps StableOps = MakeOps(&StructOpsTest::ConstructStableDefault);
		Durin::DStruct Stable(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FStableDefault"), Durin::FName("FStableDefault"),
			sizeof(int32), alignof(int32), Durin::EObjectFlags::Transient
		);
		Stable.InitializeOps(&StableOps);
		Durin::FNumericProperty StableValue(
			Durin::FFieldVariant(&Stable), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(int32),
			Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr
		);
		AttachValue(Stable, StableValue);
		const std::array StableBatch{&Stable};
		ASSERT_TRUE(Durin::Private::CreateDStructDefaultsForBatch(StableBatch));
		ASSERT_EQ(Stable.GetDefaultState(), Durin::EDStructDefaultState::Ready);
		EXPECT_EQ(*static_cast<const int32*>(Stable.GetDefaultValue()), 7);
		const void* WorkerDefault = nullptr;
		std::thread Worker([&] { WorkerDefault = Stable.GetDefaultValue(); });
		Worker.join();
		EXPECT_EQ(WorkerDefault, Stable.GetDefaultValue());

		StructOpsTest::DefaultSequence = 0;
		Durin::FDStructOps ChangingOps = MakeOps(&StructOpsTest::ConstructChangingDefault);
		Durin::DStruct AtomicStable(
			Durin::EC_StaticConstructor, Durin::FName("Tests::AAtomicStableDefault"), Durin::FName("AAtomicStableDefault"),
			sizeof(int32), alignof(int32), Durin::EObjectFlags::Transient
		);
		AtomicStable.InitializeOps(&StableOps);
		Durin::FNumericProperty AtomicStableValue(
			Durin::FFieldVariant(&AtomicStable), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(int32),
			Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr
		);
		AttachValue(AtomicStable, AtomicStableValue);
		Durin::DStruct Changing(
			Durin::EC_StaticConstructor, Durin::FName("Tests::ZChangingDefault"), Durin::FName("ZChangingDefault"),
			sizeof(int32), alignof(int32), Durin::EObjectFlags::Transient
		);
		Changing.InitializeOps(&ChangingOps);
		Durin::FNumericProperty ChangingValue(
			Durin::FFieldVariant(&Changing), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(int32),
			Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr
		);
		AttachValue(Changing, ChangingValue);
		const std::array ChangingBatch{&Changing, &AtomicStable};
		EXPECT_FALSE(Durin::Private::CreateDStructDefaultsForBatch(ChangingBatch));
		EXPECT_EQ(AtomicStable.GetDefaultState(), Durin::EDStructDefaultState::Failed);
		EXPECT_EQ(AtomicStable.GetDefaultReason(), Durin::EDStructDefaultReason::ConstructionFailed);
		EXPECT_EQ(AtomicStable.GetDefaultValue(), nullptr);
		EXPECT_EQ(Changing.GetDefaultState(), Durin::EDStructDefaultState::Failed);
		EXPECT_EQ(Changing.GetDefaultReason(), Durin::EDStructDefaultReason::NonDeterministicConstruction);
		EXPECT_EQ(Changing.GetDefaultValue(), nullptr);

		Durin::FDStructOps ReentrantOps = MakeOps(&StructOpsTest::ConstructReentrantDefault);
		Durin::DStruct Reentrant(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FReentrantDefault"), Durin::FName("FReentrantDefault"),
			sizeof(int32), alignof(int32), Durin::EObjectFlags::Transient
		);
		Reentrant.InitializeOps(&ReentrantOps);
		Durin::FNumericProperty ReentrantValue(
			Durin::FFieldVariant(&Reentrant), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(int32),
			Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr
		);
		AttachValue(Reentrant, ReentrantValue);
		StructOpsTest::ReentrantDefaultStruct = &Reentrant;
		const std::array ReentrantBatch{&Reentrant};
		EXPECT_FALSE(Durin::Private::CreateDStructDefaultsForBatch(ReentrantBatch));
		EXPECT_EQ(Reentrant.GetDefaultState(), Durin::EDStructDefaultState::Failed);
		EXPECT_EQ(Reentrant.GetDefaultReason(), Durin::EDStructDefaultReason::RecursiveConstruction);
		StructOpsTest::ReentrantDefaultStruct = nullptr;

		Durin::FDStructOps SideEffectOps = MakeOps(&StructOpsTest::ConstructSideEffectDefault);
		Durin::DStruct SideEffect(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FSideEffectDefault"),
			Durin::FName("FSideEffectDefault"), sizeof(int32), alignof(int32),
			Durin::EObjectFlags::Transient);
		SideEffect.InitializeOps(&SideEffectOps);
		Durin::FNumericProperty SideEffectValue(
			Durin::FFieldVariant(&SideEffect), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1, 0, sizeof(int32),
			Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
		AttachValue(SideEffect, SideEffectValue);
		StructOpsTest::SideEffectObjects.clear();
		const uint64 ObjectCountBefore = Durin::GDObjectArray.GetNum();
		const std::array SideEffectBatch{&SideEffect};
		EXPECT_FALSE(Durin::Private::CreateDStructDefaultsForBatch(SideEffectBatch));
		EXPECT_EQ(SideEffect.GetDefaultReason(), Durin::EDStructDefaultReason::PublicationSideEffect);
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		for (Durin::DObject* Object : StructOpsTest::SideEffectObjects)
			EXPECT_TRUE(Object->IsGarbage());
		const std::vector<Durin::FObjectKey> Keys(StructOpsTest::SideEffectObjects.begin(), StructOpsTest::SideEffectObjects.end());
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_LE(Durin::GDObjectArray.GetNum(), ObjectCountBefore);
		for (const auto& Key : Keys)
			EXPECT_EQ(Durin::GDObjectArray.Resolve(Key), nullptr);
		StructOpsTest::SideEffectObjects.clear();
	}

	TEST(FCoreDObjectReflectionTests, PublishedStructDefaultsRootReferencesUntilModuleRelease)
	{
		StructOpsTest::DefaultReferenceTarget = Durin::NewObject<Durin::DObject>();
		Durin::DObject* Target = StructOpsTest::DefaultReferenceTarget;
		const Durin::FObjectKey TargetKey(Target);

		static Durin::FDStructOps ReferenceOps;
		ReferenceOps.Flags = Durin::EDStructOpsFlags::DefaultConstruct
			| Durin::EDStructOpsFlags::Destroy
			| Durin::EDStructOpsFlags::CollectReferences
			| Durin::EDStructOpsFlags::AuthoredFieldsComplete;
		ReferenceOps.DefaultConstruct = &StructOpsTest::ConstructReferenceDefault;
		ReferenceOps.Destroy = &StructOpsTest::DestroyReferenceDefault;
		ReferenceOps.CollectReferences = &StructOpsTest::CollectReferenceDefault;

		auto* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FReferenceDefault"),
			Durin::FName("FReferenceDefault"), sizeof(StructOpsTest::FReferenceDefault),
			alignof(StructOpsTest::FReferenceDefault), Durin::EObjectFlags::NoFlags);
		Struct->InitializeOps(&ReferenceOps);
		const auto Params = Durin::DurinCodeGen::FObjectPropertyParams::Raw<Durin::DObject>(
			"Value", Durin::EPropertyFlags::None, 1,
			STRUCT_OFFSET_UINT16(StructOpsTest::FReferenceDefault, Value),
			&Durin::DObject::StaticClass);
		auto* ValueProperty = new Durin::FObjectProperty(
			Durin::FFieldVariant(Struct), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::None, 1,
			STRUCT_OFFSET_UINT16(StructOpsTest::FReferenceDefault, Value),
			static_cast<uint16>(sizeof(Durin::DObject*)),
			Durin::DurinCodeGen::EPropertyGenFlags::Object, Durin::DObject::StaticClass(),
			false, Params.ReadObjectValue, Params.WriteObjectValue);
		Struct->SetChildProperties(ValueProperty);
		ASSERT_TRUE(Struct->Link());
		Struct->Register(
			Durin::DStruct::StaticClass, "/Cpp/StructDefaultLifecycleTest", "Tests::FReferenceDefault");
		Durin::DObjectForceRegistration(Struct);

		const std::array Batch{Struct};
		ASSERT_TRUE(Durin::Private::CreateDStructDefaultsForBatch(Batch));
		ASSERT_EQ(Struct->GetDefaultState(), Durin::EDStructDefaultState::Ready);
		StructOpsTest::DefaultReferenceTarget = nullptr;
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(Durin::GDObjectArray.Resolve(TargetKey), Target);

		Durin::ReleaseDStructDefaultsForModule(Durin::FName("StructDefaultLifecycleTest"));
		EXPECT_EQ(Struct->GetDefaultState(), Durin::EDStructDefaultState::Released);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(Durin::GDObjectArray.Resolve(TargetKey), nullptr);
	}

	TEST(FCoreDObjectReflectionTests, StructDefaultEligibilityReportsStableReasons)
	{
		auto ExpectReason = [](Durin::DStruct& Struct, Durin::EDStructDefaultReason Expected) {
			const std::array Batch{&Struct};
			EXPECT_TRUE(Durin::Private::CreateDStructDefaultsForBatch(Batch));
			EXPECT_EQ(Struct.GetDefaultState(), Durin::EDStructDefaultState::Unavailable);
			EXPECT_EQ(Struct.GetDefaultReason(), Expected);
			EXPECT_EQ(Struct.GetDefaultValue(), nullptr);
		};
		auto MakeStruct = [](const char* Name) {
			return Durin::DStruct(
				Durin::EC_StaticConstructor, Durin::FName(Name), Durin::FName(Name),
				sizeof(int32), alignof(int32), Durin::EObjectFlags::Transient);
		};

		auto MissingOps = MakeStruct("Tests::FMissingOpsDefault");
		ExpectReason(MissingOps, Durin::EDStructDefaultReason::MissingInitializedOps);

		auto MissingConstructor = MakeStruct("Tests::FMissingConstructorDefault");
		Durin::FDStructOps MissingConstructorOps;
		MissingConstructorOps.Flags = Durin::EDStructOpsFlags::TriviallyDestructible
			| Durin::EDStructOpsFlags::AuthoredFieldsComplete;
		MissingConstructor.InitializeOps(&MissingConstructorOps);
		ExpectReason(MissingConstructor, Durin::EDStructDefaultReason::MissingDefaultConstructor);

		auto MissingDestructor = MakeStruct("Tests::FMissingDestructorDefault");
		Durin::FDStructOps MissingDestructorOps;
		MissingDestructorOps.Flags = Durin::EDStructOpsFlags::DefaultConstruct
			| Durin::EDStructOpsFlags::AuthoredFieldsComplete;
		MissingDestructorOps.DefaultConstruct = &StructOpsTest::ConstructStableDefault;
		MissingDestructor.InitializeOps(&MissingDestructorOps);
		ExpectReason(MissingDestructor, Durin::EDStructDefaultReason::MissingDestructor);

		auto Incomplete = MakeStruct("Tests::FIncompleteDefault");
		Durin::FDStructOps IncompleteOps;
		IncompleteOps.Flags = Durin::EDStructOpsFlags::DefaultConstruct
			| Durin::EDStructOpsFlags::TriviallyDestructible;
		IncompleteOps.DefaultConstruct = &StructOpsTest::ConstructStableDefault;
		Incomplete.InitializeOps(&IncompleteOps);
		ExpectReason(Incomplete, Durin::EDStructDefaultReason::IncompleteAuthoredFields);

		auto CustomSerializer = MakeStruct("Tests::FCustomSerializerDefault");
		Durin::FDStructOps CustomSerializerOps;
		CustomSerializerOps.Flags = Durin::EDStructOpsFlags::DefaultConstruct
			| Durin::EDStructOpsFlags::TriviallyDestructible
			| Durin::EDStructOpsFlags::AuthoredFieldsComplete
			| Durin::EDStructOpsFlags::Serialize;
		CustomSerializerOps.DefaultConstruct = &StructOpsTest::ConstructStableDefault;
		CustomSerializerOps.Serialize = &StructOpsTest::SerializeDefault;
		CustomSerializer.InitializeOps(&CustomSerializerOps);
		ExpectReason(CustomSerializer, Durin::EDStructDefaultReason::CustomSerializer);
	}

	static_assert(std::is_base_of_v<Durin::DurinCodeGen::FPropertyParamsBase,
		Durin::DurinCodeGen::FStructPropertyParams>);

	TEST(FCoreDObjectReflectionTests, TypedStructPropertyRegistrationSupportsOffsetsAccessorsAndMetadata)
	{
		Durin::DStruct* OwnerStruct = GetTypedStructPropertyOwner();
		Durin::DStruct* VectorStruct = Durin::Z_Construct_DStruct_FVector3();
		auto* Direct = static_cast<Durin::FStructProperty*>(OwnerStruct->FindPropertyByName("Direct", Durin::EPropertyScope::DeclaredOnly));
		auto* Accessed = static_cast<Durin::FStructProperty*>(OwnerStruct->FindPropertyByName("Accessed", Durin::EPropertyScope::DeclaredOnly));
		ASSERT_NE(Direct, nullptr);
		ASSERT_NE(Accessed, nullptr);
		EXPECT_EQ(Direct->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::Struct);
		EXPECT_EQ(Direct->GetStruct(), VectorStruct);
		EXPECT_EQ(Accessed->GetStruct(), VectorStruct);
		EXPECT_EQ(Direct->GetElementSize(), VectorStruct->GetStructureSize());
		EXPECT_EQ(Direct->GetValueSize(), VectorStruct->GetStructureSize());
		EXPECT_EQ(Direct->GetValueAlignment(), VectorStruct->GetMinAlignment());
		EXPECT_EQ(Direct->GetMetaData(Durin::FName("Category")), "TypedStruct");
		EXPECT_FALSE(Direct->HasValueAccessors());
		EXPECT_TRUE(Accessed->HasValueAccessors());

		FTypedStructPropertyOwnerForTest Owner;
		EXPECT_EQ(Direct->GetValuePtr(&Owner), &Owner.Direct);
		EXPECT_EQ(Accessed->GetValuePtr(&Owner), &Owner.Accessed);
		EXPECT_EQ(Accessed->GetOffset(), 0);
	}

	TEST(FCoreDObjectReflectionTests, TypedStructPropertyRegistrationDefersUnavailableCapabilitiesToUse)
	{
		std::expected<void, Durin::FPropertyValueError> ValueResult;
		Durin::DStruct* OwnerStruct = GetUnavailableStructPropertyOwner();
		auto* DeletedDefault = static_cast<Durin::FStructProperty*>(OwnerStruct->FindPropertyByName("DeletedDefault", Durin::EPropertyScope::DeclaredOnly));
		auto* MoveOnly = static_cast<Durin::FStructProperty*>(OwnerStruct->FindPropertyByName("MoveOnly", Durin::EPropertyScope::DeclaredOnly));
		ASSERT_NE(DeletedDefault, nullptr);
		ASSERT_NE(MoveOnly, nullptr);
		EXPECT_FALSE(DeletedDefault->CanDefaultConstructValue());
		EXPECT_TRUE(DeletedDefault->CanCopyAssignValue());
		EXPECT_TRUE(MoveOnly->CanDefaultConstructValue());
		EXPECT_FALSE(MoveOnly->CanCopyAssignValue());

		alignas(StructOpsTest::FDeletedDefault)
			std::array<std::byte, sizeof(StructOpsTest::FDeletedDefault)>
				UnchangedStorage;
		UnchangedStorage.fill(std::byte{0x5a});
		const auto OriginalStorage = UnchangedStorage;
		std::string Error;
		EXPECT_FALSE((ValueResult = DeletedDefault->InitializeValue(UnchangedStorage.data())));
		EXPECT_EQ(UnchangedStorage, OriginalStorage);
		EXPECT_EQ(ValueResult.error().Operation, Durin::EPropertyValueOperation::DefaultConstruct);
		EXPECT_EQ(ValueResult.error().Code, Durin::EPropertyValueError::UnavailableOperation);

		StructOpsTest::FMoveOnly Destination;
		Destination.Value = 7;
		StructOpsTest::FMoveOnly Source;
		Source.Value = 11;
		Error.clear();
		EXPECT_FALSE((ValueResult = MoveOnly->CopyAssignValue(&Destination, &Source)));
		EXPECT_EQ(Destination.Value, 7);
		EXPECT_EQ(ValueResult.error().Operation, Durin::EPropertyValueOperation::CopyAssign);
		EXPECT_EQ(ValueResult.error().Code, Durin::EPropertyValueError::UnavailableOperation);
	}

#if DO_CHECK

TEST(FCoreDObjectReflectionTests, TypedStructPropertyRegistrationRejectsInvalidMetadata)
	{
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				Durin::DurinCodeGen::FInt32PropertyParams Params{
					"Historical", Durin::EPropertyFlags::Deprecated, 1, 0};
				ConstructInvalidStructProperty(Params);
			}()),
			"PropertyRegistration.InvalidDeprecation"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				Durin::DurinCodeGen::FInt32PropertyParams Params{
					"Historical_DEPRECATED",
					Durin::EPropertyFlags::Deprecated | Durin::EPropertyFlags::Transient, 1, 0};
				ConstructInvalidStructProperty(Params);
			}()),
			"PropertyRegistration.InvalidDeprecation"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				constexpr Durin::FPropertyMetadataParams Metadata{
					.Step = Durin::FPropertyMetadataNumber::FromUnsigned(1)
				};
				auto Params = Durin::DurinCodeGen::WithTypedMetadata(
					Durin::DurinCodeGen::FInt32PropertyParams{
						"WrongNumericChannel", Durin::EPropertyFlags::Edit, 1, 0
					}, &Metadata);
				ConstructInvalidStructProperty(Params);
			}()),
			"PropertyRegistration.InvalidTypedMetadata"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				const Durin::DurinCodeGen::FStructPropertyParams Params = {
					"MissingResolver", Durin::EPropertyFlags::None, 1, 0, nullptr
				};
				ConstructInvalidStructProperty(Params);
			}()),
			"StructPropertyRegistration.MissingResolver"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				const Durin::DurinCodeGen::FStructPropertyParams Params = {
					"NullDescriptor", Durin::EPropertyFlags::None, 1, 0, &GetNullStructDescriptor
				};
				ConstructInvalidStructProperty(Params);
			}()),
			"StructPropertyRegistration.NullDescriptor"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				const Durin::DurinCodeGen::FStructPropertyParams Params = {
					"InvalidSize", Durin::EPropertyFlags::None, 1, 0, &GetZeroSizeStructDescriptor
				};
				ConstructInvalidStructProperty(Params);
			}()),
			"StructPropertyRegistration.InvalidSize"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				const Durin::DurinCodeGen::FStructPropertyParams Params = {
					"InvalidAlignment", Durin::EPropertyFlags::None, 1, 0, &GetInvalidAlignmentStructDescriptor
				};
				ConstructInvalidStructProperty(Params);
			}()),
			"StructPropertyRegistration.InvalidAlignment"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				const Durin::DurinCodeGen::FStructPropertyParams Params =
					Durin::DurinCodeGen::FStructPropertyParams::WithAccessors(
						"AccessorPairMismatch",
						Durin::EPropertyFlags::None,
						1,
						&Durin::Z_Construct_DStruct_FVector3,
						static_cast<Durin::DurinCodeGen::FStructPropertyParams::FMutableValueAccessor>(&GetAccessedVector),
						nullptr
					);
				ConstructInvalidStructProperty(Params);
			}()),
			"PropertyRegistration.AccessorPairMismatch"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				Durin::DurinCodeGen::FStructPropertyParams Params = {
					"MetadataMismatch",
					Durin::EPropertyFlags::None,
					1,
					0,
					&Durin::Z_Construct_DStruct_FVector3
				};
				Params.NumMetaData = 1;
				ConstructInvalidStructProperty(Params);
			}()),
			"PropertyRegistration.MetadataMismatch"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				const Durin::DurinCodeGen::FEnumPropertyParams Params = {
					"MissingEnumResolver", Durin::EPropertyFlags::None, 1, 0, nullptr
				};
				ConstructInvalidStructProperty(Params);
			}()),
			"EnumPropertyRegistration.InvalidDescriptor"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				const Durin::DurinCodeGen::FEnumPropertyParams Params = {
					"InvalidEnumSize", Durin::EPropertyFlags::None, 1, 0,
					&GetInvalidBuiltInLeafEnumForTest
				};
				ConstructInvalidStructProperty(Params);
			}()),
			"EnumPropertyRegistration.InvalidDescriptor"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				auto Params = Durin::DurinCodeGen::FObjectPropertyParams::Raw<Durin::DObject>(
					"MissingObjectAccess", Durin::EPropertyFlags::None, 1, 0,
					&Durin::DObject::StaticClass
				);
				Params.ReadObjectValue = nullptr;
				ConstructInvalidStructProperty(Params);
			}()),
			"ObjectPropertyRegistration.InvalidDescriptor"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				const Durin::DurinCodeGen::FGenericPropertyParams Params = {
					"InvalidGeneric", Durin::EPropertyFlags::None, 1, 0, 0,
					Durin::DurinCodeGen::MakePropertyValueOps<int32>()
				};
				ConstructInvalidStructProperty(Params);
			}()),
			"GenericPropertyRegistration.InvalidDescriptor"
		);
		EXPECT_DEATH(
			([] {
				Durin::Testing::InitializeDObjectSystemForTests();
				using FWeakPtr = Durin::TWeakObjectPtr<Durin::DObject>;
				const auto Key = Durin::DurinCodeGen::FWeakObjectPropertyParams::Create<FWeakPtr>(
					"WeakKey", Durin::EPropertyFlags::None, 1, 0, &Durin::DObject::StaticClass);
				const Durin::DurinCodeGen::FInt32PropertyParams Value{
					"Value", Durin::EPropertyFlags::None, 1, 0};
				const Durin::DurinCodeGen::FMapPropertyParams Params = {
					"WeakKeyMap", Durin::EPropertyFlags::Transient, 1, 0,
					&Key, &Value, &GMapPropertyHelper<std::string, int32>};
				ConstructInvalidStructProperty(Params);
			}()),
			"MapPropertyRegistration.WeakKeyUnsupported"
		);
	}
#endif
TEST(FCoreDObjectCookLifecycleTests, ClassSchemasDoNotConstructDefaultsAndDeduplicateInheritedHooks)
{
	using namespace Durin;
	DClass Parent(EC_StaticConstructor, "CookSchemaParent", sizeof(DObject), alignof(DObject),
		EObjectFlags::NoFlags, EClassFlags::Abstract, EClassCastFlags::DClass, nullptr);
	DClass Child(EC_StaticConstructor, "CookSchemaChild", sizeof(DObject), alignof(DObject),
		EObjectFlags::NoFlags, EClassFlags::Intrinsic, EClassCastFlags::DClass, nullptr);
	DClass Leaf(EC_StaticConstructor, "CookSchemaLeaf", sizeof(DObject), alignof(DObject),
		EObjectFlags::NoFlags, EClassFlags::None, EClassCastFlags::DClass, nullptr);
	Parent.CookSchema = [](FObjectCookContext& Context) {
		Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion, "parent", {}, {std::byte{1}}});
	};
	Child.SetSuperStructBase(&Parent);
	Child.CookSchema = Parent.CookSchema;
	Leaf.SetSuperStructBase(&Child);
	Leaf.CookSchema = [](FObjectCookContext& Context) {
		Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion, "leaf", {}, {std::byte{2}}});
	};
	FObjectCookContext Context;
	Leaf.AppendCookSchema(Context);
	ASSERT_TRUE(Context.Result);
	ASSERT_EQ(Context.Dependencies.size(), 2u);
	EXPECT_EQ(Context.Dependencies[0].LogicalName, "parent");
	EXPECT_EQ(Context.Dependencies[1].LogicalName, "leaf");
	EXPECT_EQ(Parent.GetDefaultObjectState(), EClassDefaultObjectState::Uninitialized);
	EXPECT_EQ(Child.GetDefaultObjectState(), EClassDefaultObjectState::Uninitialized);
	EXPECT_EQ(Leaf.GetDefaultObjectState(), EClassDefaultObjectState::Uninitialized);
}

TEST(FCoreDObjectCookLifecycleTests, ClassSchemaFailureStopsDerivedContributions)
{
	using namespace Durin;
	DClass Parent(EC_StaticConstructor, "FailedCookSchemaParent", sizeof(DObject), alignof(DObject),
		EObjectFlags::NoFlags, EClassFlags::Abstract, EClassCastFlags::DClass, nullptr);
	DClass Child(EC_StaticConstructor, "FailedCookSchemaChild", sizeof(DObject), alignof(DObject),
		EObjectFlags::NoFlags, EClassFlags::None, EClassCastFlags::DClass, nullptr);
	Parent.CookSchema = [](FObjectCookContext& Context) { Context.Result = {EObjectCookError::InvalidInput, "invalid schema"}; };
	Child.SetSuperStructBase(&Parent);
	Child.CookSchema = [](FObjectCookContext& Context) { Context.Dependencies.push_back({}); };
	FObjectCookContext Context;
	Child.AppendCookSchema(Context);
	EXPECT_EQ(Context.Result.Error, EObjectCookError::InvalidInput);
	EXPECT_EQ(Context.Result.Diagnostic, "invalid schema");
	EXPECT_TRUE(Context.Dependencies.empty());
}

TEST(FCoreDObjectCookLifecycleTests, RequiredInputsAreCapturedOnceAndRetainTheirFirstFailure)
{
	using namespace Durin;
	FObjectCookContext Context;
	uint32 Reads = 0;
	Context.RequestReader = [&](std::string_view Name) -> std::expected<FByteBuffer, FObjectCookResult> {
		++Reads;
		if (Name == "quality") return FByteBuffer{std::byte{3}};
		return std::unexpected(FObjectCookResult{EObjectCookError::InvalidInput, "missing value"});
	};
	EXPECT_EQ(Context.RequireRequestValue("quality").size(), 1u);
	EXPECT_EQ(Context.RequireRequestValue("quality").size(), 1u);
	EXPECT_EQ(Reads, 1u);
	ASSERT_EQ(Context.Dependencies.size(), 1u);
	EXPECT_EQ(Context.Dependencies[0].LogicalName, "request/quality");
	EXPECT_TRUE(Context.RequireRequestValue("missing").empty());
	Context.IsCancelled = [] { return true; };
	EXPECT_FALSE(Context.CheckCancellation());
	EXPECT_EQ(Context.Result.Error, EObjectCookError::InvalidInput);
	EXPECT_EQ(Context.Result.Diagnostic, "missing value");
	EXPECT_TRUE(Context.RequireRequestValue("another").empty());
	EXPECT_EQ(Reads, 2u);
}
} // namespace

TEST(FObjectModifyTests, RuntimeNeutralBridgeRequiresTransactionalParticipation)
{
	using namespace Durin;
	TStrongObjectPtr<DObject> Object(NewObject<DObject>());
	EXPECT_FALSE(Object->Modify(false));
	int Captures = 0;
	struct FRecorder final : ITransaction
	{
		explicit FRecorder(int& InCaptures) : Captures(InCaptures) {}
		auto CanSaveObject() const -> bool override { return bOpen; }
		auto SaveObject(DObject* Target) -> void override { ++Captures; Saved = Target; }
		auto ContainsObject(const DObject* Target) const -> bool override { return Saved == Target; }
		auto IsTransient() const -> bool override { return Captures == 0; }
		auto GetContext() const -> FTransactionContext override { return {}; }
		auto SetPrimaryObject(DObject*) -> void override {}
		auto BeginOperation() -> FTransactionCaptureResult override { return std::unexpected("Capture-only test recorder."); }
		auto EndOperation() -> FTransactionCaptureResult override { return std::unexpected("Capture-only test recorder."); }
		auto Apply() -> void override { ADD_FAILURE() << "Unexpected replay of capture-only recorder"; }
		auto Finalize() -> void override {}
		auto SnapshotObject(DObject*, std::span<const FProperty* const>) -> void override {}
		auto StoreUndo(DObject*, std::unique_ptr<FChange>) -> void override { ADD_FAILURE() << "Unexpected command in capture-only recorder."; }
		auto ContainsPieObjects() const -> bool override { return false; }
		int& Captures;
		bool bOpen = true;
		DObject* Saved = nullptr;
	} Recorder(Captures);
	struct FRestoreTransaction { ITransaction* Previous; ~FRestoreTransaction() { GUndo = Previous; } } Restore{GUndo};
	GUndo = &Recorder;
	EXPECT_FALSE(Object->Modify(false)); EXPECT_EQ(Captures, 0);
	Object->SetFlags(EObjectFlags::Transactional);
	EXPECT_TRUE(Object->Modify(false)); EXPECT_EQ(Captures, 1);
	Recorder.bOpen = false;
	EXPECT_FALSE(Object->Modify(false)); EXPECT_EQ(Captures, 1);
	Object->ClearFlags(EObjectFlags::Transactional);
	EXPECT_FALSE(Object->Modify()); EXPECT_EQ(Captures, 1);
}

TEST(FCoreDObjectReflectionTests, DestructionRequestsSurviveSuccessfulTryAndDeferredReadiness)
{
	using namespace Durin;
	CollectGarbage(Durin::EObjectFlags::Standalone);
	auto* Object = NewObject<DLifecycleTestObject>();
	Object->bRequestGarbageInBeginDestroy = true;
	Object->bReadyForFinishDestroy = false;
	MarkAsGarbage(Object);
	RequestGarbageCollection();
	EXPECT_TRUE(TryCollectGarbage(EObjectFlags::Standalone, false));
	EXPECT_TRUE(IsGarbageCollectionRequested());
	EXPECT_TRUE(IsIncrementalPurgePending());
	Object->bReadyForFinishDestroy = true;
	EXPECT_TRUE(TryCollectGarbage(Durin::EObjectFlags::Standalone));
	EXPECT_FALSE(IsGarbageCollectionRequested());
	EXPECT_FALSE(IsIncrementalPurgePending());
}

TEST(FCoreDObjectReflectionTests, RequestsDoNotChangeExecutionKeepFlags)
{
	using namespace Durin;
	CollectGarbage(Durin::EObjectFlags::Standalone);
	const Durin::FObjectKey PublicKey(NewObject<DObject>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Public));
	const Durin::FObjectKey StandaloneKey(NewObject<DObject>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Standalone));
	RequestGarbageCollection();
	RequestGarbageCollection(true);
	RequestGarbageCollection();
	EXPECT_TRUE(TryCollectGarbage(EObjectFlags::NoFlags));
	EXPECT_EQ(Durin::GDObjectArray.Resolve(PublicKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(StandaloneKey), nullptr);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	EXPECT_TRUE(TryCollectGarbage(EObjectFlags::NoFlags));
	EXPECT_EQ(Durin::GDObjectArray.Resolve(PublicKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(StandaloneKey), nullptr);
}

TEST(FCoreDObjectReflectionTests, FullPurgeWaitsForReadinessAndPurgeDoesNotScanNewObjects)
{
	using namespace Durin;
	CollectGarbage(EObjectFlags::Standalone);
	auto* Deferred = NewObject<DLifecycleTestObject>();
	Deferred->bReadyForFinishDestroy = false;
	MarkAsGarbage(Deferred);
	CollectGarbage(EObjectFlags::NoFlags, false);
	const auto Serial = GetLastGarbageCollectionStats().CollectionSerial;
	const auto Frame = GetLastGarbageCollectionStats().CollectionFrame;
	const Durin::FObjectKey FreshKey(NewObject<DObject>());
	RequestGarbageCollection(true);
	RequestGarbageCollection(false);
	Deferred->bReadyForFinishDestroy = true;
	Deferred->ReadinessPollsRemaining = 3;
	IncrementalPurgeGarbage(false);
	EXPECT_FALSE(IsIncrementalPurgePending());
	EXPECT_NE(Durin::GDObjectArray.Resolve(FreshKey), nullptr);
	EXPECT_TRUE(IsGarbageCollectionRequested());
	EXPECT_EQ(GetLastGarbageCollectionStats().CollectionSerial, Serial);
	EXPECT_EQ(GetLastGarbageCollectionStats().CollectionFrame, Frame);
	CollectGarbage(EObjectFlags::NoFlags);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(FreshKey), nullptr);
	EXPECT_FALSE(IsGarbageCollectionRequested());
}

TEST(FCoreDObjectReflectionTests, PartialCollectionPreservesFullPurgeRequest)
{
	using namespace Durin;
	RequestGarbageCollection(true);
	RequestGarbageCollection(false);
	CollectGarbage(EObjectFlags::NoFlags, false);
	EXPECT_TRUE(IsGarbageCollectionRequested());
	CollectGarbage(EObjectFlags::NoFlags, true);
	EXPECT_FALSE(IsGarbageCollectionRequested());
}

TEST(FCoreDObjectReflectionTests, FullCollectionFinishesDelayedCandidatesBeforeReturning)
{
	using namespace Durin;
	CollectGarbage(EObjectFlags::Standalone);
	DLifecycleTestObject::ResetLifecycleCounts();
	auto* Object = NewObject<DLifecycleTestObject>();
	Object->ReadinessPollsRemaining = 3;
	MarkAsGarbage(Object);
	CollectGarbage(EObjectFlags::NoFlags, true);
	EXPECT_FALSE(IsIncrementalPurgePending());
	EXPECT_EQ(DLifecycleTestObject::BeginDestroyCount, 1u);
	EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 1u);
	EXPECT_EQ(DLifecycleTestObject::DestructorCount, 1u);
}

TEST(FCoreDObjectReflectionTests, ZeroBudgetAdvancesFairlyAndFinishRequestSurvivesNewCollection)
{
	using namespace Durin;
	CollectGarbage(EObjectFlags::Standalone);
	DLifecycleTestObject::ResetLifecycleCounts();
	auto* First = NewObject<DLifecycleTestObject>();
	auto* Second = NewObject<DLifecycleTestObject>();
	First->bReadyForFinishDestroy = false;
	Second->bReadyForFinishDestroy = false;
	First->bRequestGarbageInFinishDestroy = true;
	CollectGarbage(EObjectFlags::NoFlags, false);
	Second->bReadyForFinishDestroy = true;
	// An unready head cannot starve later work.
	for (int Step = 0; Step < 100 && !DLifecycleTestObject::FinishDestroyCount; ++Step)
		IncrementalPurgeGarbage(true, 0.0);
	EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 1u);
	// Ready objects finish, but storage outlives the last outstanding fence.
	EXPECT_EQ(DLifecycleTestObject::DestructorCount, 0u);
	EXPECT_TRUE(IsIncrementalPurgePending());
	First->bReadyForFinishDestroy = true;
	CollectGarbage(EObjectFlags::NoFlags);
	EXPECT_FALSE(IsIncrementalPurgePending());
	EXPECT_EQ(DLifecycleTestObject::FinishDestroyCount, 2u);
	EXPECT_EQ(DLifecycleTestObject::DestructorCount, 2u);
	EXPECT_TRUE(IsGarbageCollectionRequested());
	CollectGarbage(EObjectFlags::NoFlags);
	EXPECT_FALSE(IsGarbageCollectionRequested());
}
