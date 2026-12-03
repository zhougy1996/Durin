#include "NativePackageNotificationTestSupport.h"
#include "Actors/CameraActor.h"
#include "Components/SceneComponent.h"
#include "Components/ShapeComponent.h"
#include "Engine/Level.h"
#include "Project/Project.h"
#include "HAL/PlatformFile.h"
#include "Logging/Logger.h"
#include "Asset/Testing/PackageSaveTesting.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/CookInputResult.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/LoadAudit.h"
#include "Asset/PackageLoadTransaction.h"
#include "NativePackageUnloadTestSupport.h"
#include "BulkPackageTestSupport.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshCompilation.h"
#include "Texture/Texture2DBuild.h"
#include "Shader/IShaderBuildModule.h"
#include "Asset/RegistryOperations.h"
#include "Engine/StreamableManager.h"
#include <gtest/gtest.h>
#include <exception>

#include "Asset/PackageSerialization.h"
#include "Asset/AssetPackageArchive.h"
#include "Asset/AssetPackageLinkerSchema.h"
#include "Asset/AssetPackageLinker.h"
#include "Asset/Mutation.h"
#include "Asset/PackageEditing.h"
#include "Asset/AssetCook.h"
#if DURIN_WITH_EDITOR
	#include "AssetTools/MutationTesting.h"
	#include "NativeAssetRenameTestSupport.h"
	#include "PackageTools.h"
	#include "Editor/EditorEngine.h"
	#include "Transactions/Transactor.h"
	#include "AssetMaintenance/CompatibilityAudit.h"
	#include "AssetMaintenance/CanonicalResave.h"
#endif
#include "Asset/AssetPackageTaggedCodec.h"
#include "Asset/AssetPackageByteSource.h"
#include "Asset/AssetPropertyKindTraits.h"
#include "Asset/PackageVersionPolicy.h"
#include "Asset/BulkData.h"
#include "Asset/PackageResource.h"
#include "Asset/EditorBulkData.h"
#include "Asset/EditorBulkDataStorage.h"
#include "Asset/Testing.h"
#include "AssetRegistry/Publication.h"
#include "CoreGlobals.h"
#include "DObject/Archive.h"
#include "DObject/OverridableManager.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DefaultDeltaPlan.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/Package.h"
#include "DObject/PackageFormat.h"
#include "DObject/PropertyKindTraits.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/ObjectKey.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FileTime.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/FileHelper.h"
#include "NativeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "Serialization/BinaryEnvelope.h"
#include "Serialization/BinaryFormat.h"
#include "Threading/RunnableThread.h"
#include "Threading/TaskRuntime.h"
#include "DObject/PackageValueCodec.h"

namespace
{
	auto ReadPackageExportForTest(
		Durin::DObject& Object, std::span<const Durin::ObjectPackage::FPropertyTag> Fields,
		const Durin::ObjectPackage::FLinkerTables& Linker, std::span<Durin::DObject* const> Objects,
		const Durin::AssetPrivate::FPackageLoadBindings& Bindings, const Durin::FArchiveState& Context = {},
		const Durin::AssetPrivate::FPackageOverrideRestore& Restore = {}) -> std::expected<void, Durin::UnifiedError::FError>
	{
		Durin::AssetPrivate::FPackageLoadContext Load;
		Load.SerializeExport(Object, Fields, Linker, Objects, Bindings, Context, Restore);
		if (Load.IsError()) return std::unexpected(Load.GetError());
		return {};
	}
}

namespace AssetStructTest
{
	inline uint64 CodecSerializeLoadCount = 0;
	inline uint64 CodecPostDeserializeCount = 0;
	inline Durin::EDStructDeserializeSource CodecPostDeserializeSource =
		Durin::EDStructDeserializeSource::RuntimeArchive;
	inline uint32 CodecPostDeserializeVersion = 0;
	inline bool RejectCodecPostDeserialize = false;

	struct FDefaultReferenceValue
	{
		int32 Value = 7;
		Durin::TObjectPtr<Durin::DObject> Reference;
		Durin::FVector3 Nested{1.0, 2.0, 3.0};
		Durin::FVector3 Required{7.0, 8.0, 9.0};
	};
	inline bool RejectDefaultReference = false;
	inline uint32 DefaultReferenceCallbacks = 0;

	struct FCodecSource
	{
		int32 Value = 0;
	};

	struct FCodecTarget
	{
		int32 Value = 0;
	};

	struct FMigratingValue
	{
		float Value = 0.0f;
		int32 Value_DEPRECATED = 0;
	};

	inline uint64 MigrationPostDeserializeCount = 0;
	inline bool RejectMigrationPostDeserialize = false;
} // namespace AssetStructTest

namespace Durin
{
	template<>
	struct TDStructOpsTraits<AssetStructTest::FDefaultReferenceValue> : TDStructOpsTraitsBase<AssetStructTest::FDefaultReferenceValue>
	{
		static constexpr bool bWithPostDeserialize = true;
		static auto PostDeserialize(AssetStructTest::FDefaultReferenceValue&, FDStructPostDeserializeContext& Context) -> std::expected<void, FObjectValidationError>
		{
			++AssetStructTest::DefaultReferenceCallbacks;
			if (AssetStructTest::RejectDefaultReference) return std::unexpected(Durin::FObjectValidationError{.Code = EObjectValidationError::StructRejected});
			return {};
		}
	};

	template<>
	struct TDStructOpsTraits<AssetStructTest::FCodecSource>
		: TDStructOpsTraitsBase<AssetStructTest::FCodecSource>
	{
		static constexpr bool bWithSerializer = true;
		static constexpr bool bWithPostDeserialize = true;

		static auto Serialize(FArchive& Ar, AssetStructTest::FCodecSource& Value) -> void
		{
			if (Ar.IsLoading()) ++AssetStructTest::CodecSerializeLoadCount;
			auto Type = FArchiveLogicalTypeDescriptor::Scalar(true, 32);
			auto Field = EnterArchiveField(
				Ar, {FName("Tests::FCodecSource"), FName("Value"), Type});
			Ar << Value.Value;
		}

		static auto PostDeserialize(AssetStructTest::FCodecSource&,
			FDStructPostDeserializeContext& Context) -> std::expected<void, FObjectValidationError>
		{
			++AssetStructTest::CodecPostDeserializeCount;
			AssetStructTest::CodecPostDeserializeSource = Context.Source;
			AssetStructTest::CodecPostDeserializeVersion = Context.SourceVersion;
			if (!AssetStructTest::RejectCodecPostDeserialize) return {};
			return std::unexpected(Durin::FObjectValidationError{.Code = EObjectValidationError::StructRejected});
		}
	};

	template<>
	struct TDStructOpsTraits<AssetStructTest::FCodecTarget>
		: TDStructOpsTraitsBase<AssetStructTest::FCodecTarget>
	{
		static constexpr bool bHasCompleteAuthoredFields = false;
	};

	template<>
	struct TDStructOpsTraits<AssetStructTest::FMigratingValue>
		: TDStructOpsTraitsBase<AssetStructTest::FMigratingValue>
	{
		static constexpr bool bWithPostDeserialize = true;

		static auto PostDeserialize(AssetStructTest::FMigratingValue& Value,
			FDStructPostDeserializeContext& Context) -> std::expected<void, FObjectValidationError>
		{
			++AssetStructTest::MigrationPostDeserializeCount;
			if (AssetStructTest::RejectMigrationPostDeserialize)
				return std::unexpected(Durin::FObjectValidationError{.Code = EObjectValidationError::StructRejected});
			if (Context.WasDeprecatedPropertyLoaded(FName("Value_DEPRECATED")))
				Value.Value = static_cast<float>(Value.Value_DEPRECATED) * 10.0f;
			return {};
		}
	};
} // namespace Durin

namespace
{
	class FFailingPackageReadHandle final : public Durin::IFileHandle
	{
	public:
		auto Size() -> int64 override { return 64; }
		auto Tell() -> int64 override { return 0; }
		auto Seek(int64) -> bool override { return false; }
		auto SeekFromEnd(int64) -> bool override { return false; }
		auto Read(uint8*, int64) -> bool override { return false; }
		auto ReadAt(uint8*, int64, int64) -> bool override { return false; }
		auto Write(const uint8*, int64) -> bool override { return false; }
		auto Flush(bool) -> bool override { return false; }
		auto Truncate(int64) -> bool override { return false; }
	};

	auto MakeTopLevelObjectPath(const Durin::FPackagePath& PackagePath,
		std::string_view AssetName) -> Durin::FSoftObjectPath
	{
		Durin::FTopLevelAssetPath AssetPath;
		EXPECT_TRUE(Durin::FTopLevelAssetPath::TryCreate(
			PackagePath, AssetName, AssetPath));
		return Durin::FSoftObjectPath(AssetPath);
	}

	static_assert(Durin::OrdinaryAssetPackageWriterVersion ==
		Durin::ObjectPackage::DastV12FormatVersion);
	static_assert(Durin::ObjectPackage::SupportedPackageReaderVersions ==
		decltype(Durin::ObjectPackage::SupportedPackageReaderVersions){
			Durin::ObjectPackage::DastV12FormatVersion});
	static_assert(!Durin::ObjectPackage::IsSupportedPackageReaderVersion(10u));
	static_assert(!Durin::ObjectPackage::IsSupportedPackageReaderVersion(
		4));
	static_assert(!Durin::ObjectPackage::IsSupportedPackageReaderVersion(
		5u));
	static_assert(!Durin::ObjectPackage::IsSupportedPackageReaderVersion(11u));
	static_assert(!Durin::ObjectPackage::IsSupportedPackageReaderVersion(
		7u));

	auto MakeFormerMainObjectPath(const Durin::FPackagePath& PackagePath)
		-> Durin::FSoftObjectPath
	{
		return MakeTopLevelObjectPath(PackagePath, PackagePath.GetPackageName());
	}

#if DURIN_WITH_EDITOR
	auto RenameAssetForTest(const Durin::FPackagePath& Source, const Durin::FPackagePath& Destination) -> bool
	{ return Durin::Testing::RenamePackageLeafAssetForTesting(Source, Destination); }

	auto FixUpRedirectorsForTest(
		std::span<const Durin::FPackagePath> Redirectors,
		Durin::EPackageAliasFixupTestMode Mode =
			Durin::EPackageAliasFixupTestMode::RewriteAndDelete)
		-> std::expected<void, Durin::UnifiedError::FError>
	{
		return Durin::FixupPackageFilesForTesting(Redirectors, Mode).Result;
	}
#endif

	// Runtime fixture cleanup uses only the package removal primitives.
	inline auto DeleteAssetClosureForTest(std::initializer_list<Durin::FPackagePath> Paths)
		-> std::expected<void, Durin::UnifiedError::FError>
	{
		return Durin::Testing::RemoveAssetPackagesForTests(std::span{Paths.begin(), Paths.size()});
	}

	template<typename T>
	auto VectorNum(const void* Container) -> uint64 { return static_cast<const std::vector<T>*>(Container)->size(); }
	template<typename T>
	auto VectorGet(const void* Container, uint64 Index) -> const void* { return &(*static_cast<const std::vector<T>*>(Container))[Index]; }
	template<typename T>
	auto VectorGetMutable(void* Container, uint64 Index) -> void* { return &(*static_cast<std::vector<T>*>(Container))[Index]; }
	template<typename T>
	auto VectorResize(void* Container, uint64 Num) -> bool
	{
		static_cast<std::vector<T>*>(Container)->resize(Num);
		return true;
	}

	auto GIntVectorHelper() -> const Durin::FArrayOps* { return Durin::ResolveArrayOps<std::vector<int32>>(); }
	auto GGuidVectorHelper() -> const Durin::FArrayOps* { return Durin::ResolveArrayOps<std::vector<Durin::FGuid>>(); }
	auto GVectorGroupsHelper() -> const Durin::FArrayOps* { return Durin::ResolveArrayOps<std::vector<std::vector<Durin::FVector3>>>(); }
	auto GTransformVectorHelper() -> const Durin::FArrayOps* { return Durin::ResolveArrayOps<std::vector<Durin::FTransform>>(); }
	auto GVector3VectorHelper() -> const Durin::FArrayOps* { return Durin::ResolveArrayOps<std::vector<Durin::FVector3>>(); }
	auto GMigratingValueVectorHelper() -> const Durin::FArrayOps*
	{
		return Durin::ResolveArrayOps<std::vector<AssetStructTest::FMigratingValue>>();
	}

	using FScoreMap = std::unordered_map<std::string, int32>;
	auto MapNum(const void* Container) -> uint64 { return static_cast<const FScoreMap*>(Container)->size(); }
	auto MapKey(const void* Container, uint64 Index) -> const void*
	{
		auto It = static_cast<const FScoreMap*>(Container)->begin();
		std::advance(It, Index);
		return &It->first;
	}
	auto MapValue(const void* Container, uint64 Index) -> const void*
	{
		auto It = static_cast<const FScoreMap*>(Container)->begin();
		std::advance(It, Index);
		return &It->second;
	}
	auto MapMutableValue(void* Container, uint64 Index) -> void*
	{
		auto It = static_cast<FScoreMap*>(Container)->begin();
		std::advance(It, Index);
		return &It->second;
	}
	auto MapClear(void* Container) -> void { static_cast<FScoreMap*>(Container)->clear(); }
	auto CreateString() -> void* { return new std::string(); }
	auto CopyString(const void* Value) -> void* { return new std::string(*static_cast<const std::string*>(Value)); }
	auto DestroyString(void* Value) -> void { delete static_cast<std::string*>(Value); }
	auto CreateInt() -> void* { return new int32(); }
	auto DestroyInt(void* Value) -> void { delete static_cast<int32*>(Value); }
	auto MapInsert(void* Container, const void* Key, const void* Value) -> bool
	{
		static_cast<FScoreMap*>(Container)->insert_or_assign(*static_cast<const std::string*>(Key), *static_cast<const int32*>(Value));
		return true;
	}
	auto MapContains(const void* Container, const void* Key) -> bool
	{
		return static_cast<const FScoreMap*>(Container)->contains(*static_cast<const std::string*>(Key));
	}
	auto MapRenameKey(void* Container, const void* OldKey, const void* NewKey) -> bool
	{
		auto* Map = static_cast<FScoreMap*>(Container);
		const std::string OldKeyCopy = *static_cast<const std::string*>(OldKey);
		const std::string NewKeyCopy = *static_cast<const std::string*>(NewKey);
		if (OldKeyCopy == NewKeyCopy || Map->contains(NewKeyCopy)) return false;
		auto Node = Map->extract(OldKeyCopy);
		if (Node.empty()) return false;
		Node.key() = NewKeyCopy;
		Map->insert(std::move(Node));
		return true;
	}
	auto MapRemove(void* Container, const void* Key) -> bool
	{
		return static_cast<FScoreMap*>(Container)->erase(*static_cast<const std::string*>(Key)) != 0;
	}
	auto GScoreMapHelper() -> const Durin::FMapOps* { return Durin::ResolveMapOps<FScoreMap>(); }

	using FVectorMap = std::unordered_map<std::string, Durin::FVector3>;
	auto VectorMapNum(const void* Container) -> uint64 { return static_cast<const FVectorMap*>(Container)->size(); }
	auto VectorMapKey(const void* Container, uint64 Index) -> const void*
	{
		auto It = static_cast<const FVectorMap*>(Container)->begin();
		std::advance(It, Index);
		return &It->first;
	}
	auto VectorMapValue(const void* Container, uint64 Index) -> const void*
	{
		auto It = static_cast<const FVectorMap*>(Container)->begin();
		std::advance(It, Index);
		return &It->second;
	}
	auto VectorMapMutableValue(void* Container, uint64 Index) -> void*
	{
		auto It = static_cast<FVectorMap*>(Container)->begin();
		std::advance(It, Index);
		return &It->second;
	}
	auto VectorMapClear(void* Container) -> void { static_cast<FVectorMap*>(Container)->clear(); }
	auto CreateVector3() -> void* { return new Durin::FVector3(0.0); }
	auto DestroyVector3(void* Value) -> void { delete static_cast<Durin::FVector3*>(Value); }
	auto VectorMapInsert(void* Container, const void* Key, const void* Value) -> bool
	{
		static_cast<FVectorMap*>(Container)->insert_or_assign(
			*static_cast<const std::string*>(Key), *static_cast<const Durin::FVector3*>(Value)
		);
		return true;
	}
	auto VectorMapContains(const void* Container, const void* Key) -> bool
	{
		return static_cast<const FVectorMap*>(Container)->contains(*static_cast<const std::string*>(Key));
	}
	auto VectorMapRenameKey(void* Container, const void* OldKey, const void* NewKey) -> bool
	{
		auto* Map = static_cast<FVectorMap*>(Container);
		const std::string OldKeyCopy = *static_cast<const std::string*>(OldKey);
		const std::string NewKeyCopy = *static_cast<const std::string*>(NewKey);
		if (OldKeyCopy == NewKeyCopy || Map->contains(NewKeyCopy)) return false;
		auto Node = Map->extract(OldKeyCopy);
		if (Node.empty()) return false;
		Node.key() = NewKeyCopy;
		Map->insert(std::move(Node));
		return true;
	}
	auto VectorMapRemove(void* Container, const void* Key) -> bool
	{
		return static_cast<FVectorMap*>(Container)->erase(*static_cast<const std::string*>(Key)) != 0;
	}
	auto GVectorMapHelper() -> const Durin::FMapOps* { return Durin::ResolveMapOps<FVectorMap>(); }
	uint64 GSoftPackageConstructionCount = 0;
	uint64 GImportMetadataConstructionCount = 0;

	class DImportMetadataForTest : public Durin::DObject
	{
	public:
		explicit DImportMetadataForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
			++GImportMetadataConstructionCount;
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DImportMetadataForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DImportMetadataForTest",
					sizeof(DImportMetadataForTest), alignof(DImportMetadataForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DImportMetadataForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DImportMetadataForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			using namespace Durin::DurinCodeGen;
			static const FUInt32PropertyParams SchemaVersionProperty{
				"SchemaVersion", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DImportMetadataForTest, SchemaVersion)};
			static const FStringPropertyParams SourcePathProperty{
				"SourcePath", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DImportMetadataForTest, SourcePath)};
			static const FPropertyParamsBase* Properties[] = {
				&SchemaVersionProperty, &SourcePathProperty};
			static const FClassParams Params{
				&StaticClassNoRegister, "Tests::DImportMetadataForTest",
				"DImportMetadataForTest", Properties, std::size(Properties)};
			static DClass* Class = ConstructDClass(Params);
			return Class;
		}

		uint32 SchemaVersion = 1;
		std::string SourcePath;
	};

	class DReplayImportMetadataForTest : public DImportMetadataForTest
	{
	public:
		explicit DReplayImportMetadataForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DImportMetadataForTest(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DReplayImportMetadataForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DReplayImportMetadataForTest",
					sizeof(DReplayImportMetadataForTest),
					alignof(DReplayImportMetadataForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DReplayImportMetadataForTest>);
				Class->SetSuperStructBase(DImportMetadataForTest::StaticClass());
				Class->Register(
					Durin::DClass::StaticClass, "", "DReplayImportMetadataForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			using namespace Durin::DurinCodeGen;
			static const FStringPropertyParams TranslatorProperty{
				"Translator", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DReplayImportMetadataForTest, Translator)};
			static const FUInt64PropertyParams FingerprintProperty{
				"Fingerprint", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DReplayImportMetadataForTest, Fingerprint)};
			static const FPropertyParamsBase* Properties[] = {
				&TranslatorProperty, &FingerprintProperty};
			static const FClassParams Params{
				&StaticClassNoRegister, "Tests::DReplayImportMetadataForTest",
				"DReplayImportMetadataForTest", Properties, std::size(Properties)};
			static DClass* Class = ConstructDClass(Params);
			return Class;
		}

		std::string Translator;
		uint64 Fingerprint = 0;
	};

	class DImportMetadataOwnerForTest : public Durin::DObject
	{
	public:
		explicit DImportMetadataOwnerForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DImportMetadataOwnerForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DImportMetadataOwnerForTest",
					sizeof(DImportMetadataOwnerForTest), alignof(DImportMetadataOwnerForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DImportMetadataOwnerForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DImportMetadataOwnerForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			using namespace Durin::DurinCodeGen;
			static const FObjectPropertyParams ImportDataProperty =
				FObjectPropertyParams::ObjectPtr<DImportMetadataForTest>(
					"AssetImportData", EPropertyFlags::EditorOnly, 1,
					STRUCT_OFFSET_UINT16(DImportMetadataOwnerForTest, AssetImportData),
					&DImportMetadataForTest::StaticClass);
			static const FUInt32PropertyParams RuntimeValueProperty{
				"RuntimeValue", EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DImportMetadataOwnerForTest, RuntimeValue)};
			static const FObjectPropertyParams GraphInner =
				FObjectPropertyParams::ObjectPtr<DImportMetadataForTest>(
					"Graph_Inner", EPropertyFlags::None, 1, 0,
					&DImportMetadataForTest::StaticClass);
			static const FArrayPropertyParams GraphProperty{
				"Graph", EPropertyFlags::EditorOnly, 1,
				STRUCT_OFFSET_UINT16(DImportMetadataOwnerForTest, Graph),
				&GraphInner, &GraphArrayOps};
			static const FPropertyParamsBase* Properties[] = {
				&ImportDataProperty, &RuntimeValueProperty, &GraphProperty};
			static const FClassParams Params{
				&StaticClassNoRegister, "Tests::DImportMetadataOwnerForTest",
				"DImportMetadataOwnerForTest", Properties, std::size(Properties)};
			static DClass* Class = ConstructDClass(Params);
			return Class;
		}

		Durin::TObjectPtr<DImportMetadataForTest> AssetImportData;
		uint32 RuntimeValue = 0;
		// Mirrors the proposed material ownership shape without introducing production expressions.
		std::vector<Durin::TObjectPtr<DImportMetadataForTest>> Graph;

		static auto GraphArrayOps() -> const Durin::FArrayOps*
		{
			return Durin::ResolveArrayOps<decltype(Graph)>();
		}

		inline static bool bValidateGraphForTest = false;
		inline static uint32 GraphValidationCount = 0;
		inline static uint32 GraphPostLoadCount = 0;
		inline static bool bLastValidationPrivate = false;
		auto ValidateLoadedObjectGraph(const Durin::FObjectGraphLoadContext& Context) const -> std::expected<void, Durin::FObjectValidationError> override
		{
			if (!bValidateGraphForTest) return {};
			++GraphValidationCount;
			bLastValidationPrivate = Context.bPrivateGraph;
			if (!Context.bCooked && (Graph.empty() || !Graph[0] || Graph[0]->SchemaVersion != RuntimeValue))
			{
				return std::unexpected(Durin::FObjectValidationError{.Code = Durin::EObjectValidationError::InvalidOwnedGraph, .ObjectPath = GetObjectPath(),
					.Actual = Graph.empty() || !Graph[0] ? 0 : Graph[0]->SchemaVersion, .Expected = static_cast<uint64>(RuntimeValue)});
			}
			return {};
		}
		auto PostLoad() -> void override
		{
			DObject::PostLoad();
			if (bValidateGraphForTest) ++GraphPostLoadCount;
		}
	};

	std::function<void(Durin::DObject&, Durin::FArchive&)> GAuthoredLoadProbe;
	std::function<void(Durin::FArchive&)> GAuthoredFieldProbe;
	std::function<void(Durin::DObject&)> GAuthoredPostLoadProbe;

	uint64 GPackageAssetPostLoadCount = 0;
	bool GRejectPackageAssetDeserialize = false;
	std::function<void()> GPackageConstructorLoadProbe;
	std::function<void()> GPackagePostLoadProbe;
	std::function<void(Durin::FArchive&)> GPackageVersionProbe;

	class DPackageAssetForTest : public Durin::DObject
	{
	public:
        static inline std::function<void(Durin::FObjectCookContext&)> CookSchemaHook, CookInstanceHook;
        static inline std::function<Durin::FObjectCookResult(Durin::DObject&, std::string_view, Durin::FCookedPlatformData&)> CookPrepareHook;
        static inline uint32 CookVersion = 1;
        static auto AppendToClassSchema(Durin::FObjectCookContext& Context) -> void {
            Durin::FBinaryWriter Writer; Writer.WriteU32(CookVersion);
            Context.Dependencies.push_back({Durin::ECookBuildDependencyKind::SchemaProducerVersion,"class/package-fixture",{},Writer.TakeBytes()});
            if (CookSchemaHook) CookSchemaHook(Context);
        }
        auto OnCookEvent(Durin::ECookEvent Event, Durin::FObjectCookContext& Context) const -> void override {
            DObject::OnCookEvent(Event, Context); if (Context.bCooking && CookInstanceHook) CookInstanceHook(Context);
        }
        auto BeginCacheForCookedPlatformData(const Durin::ITargetPlatform* Target) -> void override {
            DObject::BeginCacheForCookedPlatformData(Target);
            Durin::FCookedPlatformData::Begin(*this, Target, [this](Durin::FCookedPlatformData& Preparation) {
                if (CookPrepareHook) {
                    const auto Result = CookPrepareHook(*this, Preparation.Package, Preparation);
                    if (!Result) Preparation.Result = Result;
                }
            });
        }
		explicit DPackageAssetForTest(const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
			DefaultChild = Durin::NewObject<Durin::DObject>(this, "DefaultChild", Durin::EObjectFlags::NoFlags, IsClassDefaultObject()
				? Durin::EObjectConstructionPurpose::ClassDefaultSubobject
				: Durin::EObjectConstructionPurpose::RuntimeObject);
			if (GPackageConstructorLoadProbe) GPackageConstructorLoadProbe();
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X) { new (X.GetObj()) DPackageAssetForTest(X); }

		auto Serialize(Durin::FArchive& Ar) -> void override
		{
			DObject::Serialize(Ar);
			if (GPackageVersionProbe) GPackageVersionProbe(Ar);
			if (Ar.IsLoading() && GAuthoredLoadProbe) GAuthoredLoadProbe(*this, Ar);
			if (Ar.IsLoading() && GRejectPackageAssetDeserialize)
				Ar.Fail(Durin::EArchiveFailureCode::InvalidData, "Injected package deserialization rejection.");
		}

		auto PostLoad() -> void override
		{
			++GPackageAssetPostLoadCount;
			if (GPackagePostLoadProbe) GPackagePostLoadProbe();
			if (GAuthoredPostLoadProbe) GAuthoredPostLoadProbe(*this);
			DObject::PostLoad();
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(Durin::EC_StaticConstructor, "DPackageAssetForTest", sizeof(DPackageAssetForTest), alignof(DPackageAssetForTest), Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None, Durin::EClassCastFlags::DClass, (Durin::DClass::ClassConstructorType)Durin::InternalConstructor<DPackageAssetForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DPackageAssetForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static const char* const ValueLegacyNames[] = {"LegacyValue"};
			static const Durin::DurinCodeGen::FInt32PropertyParams ValueProp =
				Durin::DurinCodeGen::WithLegacyNames(
					Durin::DurinCodeGen::FInt32PropertyParams{
						"Value", Durin::EPropertyFlags::None, 1,
						STRUCT_OFFSET_UINT16(DPackageAssetForTest, Value)},
					ValueLegacyNames, std::size(ValueLegacyNames));
			static const Durin::DurinCodeGen::FStringPropertyParams LabelProp = {"Label", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPackageAssetForTest, Label)};
			static const Durin::DurinCodeGen::FNamePropertyParams DisplayNameProp = {"DisplayName", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPackageAssetForTest, DisplayName)};
			static const Durin::DurinCodeGen::FGuidPropertyParams GuidProp = {"PersistentId", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPackageAssetForTest, PersistentId)};
			static const Durin::DurinCodeGen::FGuidPropertyParams GuidInner = {"RelatedIds_Inner", Durin::EPropertyFlags::None, 1, 0};
			static const Durin::DurinCodeGen::FArrayPropertyParams GuidsProp = {"RelatedIds", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPackageAssetForTest, RelatedIds), &GuidInner, &GGuidVectorHelper};
			static const Durin::DurinCodeGen::FInt32PropertyParams ScoreInner = {"Scores_Inner", Durin::EPropertyFlags::None, 1, 0};
			static const Durin::DurinCodeGen::FArrayPropertyParams ScoresProp = {"Scores", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPackageAssetForTest, Scores), &ScoreInner, &GIntVectorHelper};
			static const Durin::DurinCodeGen::FStringPropertyParams MapKeyProp = {"NamedScores_Key", Durin::EPropertyFlags::None, 1, 0};
			static const Durin::DurinCodeGen::FInt32PropertyParams MapValueProp = {"NamedScores_Value", Durin::EPropertyFlags::None, 1, 0};
			static const Durin::DurinCodeGen::FMapPropertyParams NamedScoresProp = {"NamedScores", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPackageAssetForTest, NamedScores), &MapKeyProp, &MapValueProp, &GScoreMapHelper};
			static const Durin::DurinCodeGen::FObjectPropertyParams ChildProp = Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>("DefaultChild", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPackageAssetForTest, DefaultChild), &Durin::DObject::StaticClass);
			static const Durin::DurinCodeGen::FObjectPropertyParams ExternalProp = Durin::DurinCodeGen::FObjectPropertyParams::ObjectPtr<Durin::DObject>("ExternalReference", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DPackageAssetForTest, ExternalReference), &Durin::DObject::StaticClass);
			static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {
				&ValueProp, &LabelProp, &DisplayNameProp, &GuidProp, &GuidsProp, &ScoresProp,
				&NamedScoresProp, &ChildProp, &ExternalProp
			};
			static const Durin::DurinCodeGen::FClassParams Params = {.ClassNoRegisterFunc=&StaticClassNoRegister,
                .QualifiedClassName="Tests::DPackageAssetForTest", .ShortClassName="DPackageAssetForTest",
                .PropertyParams=Properties, .NumProperties=std::size(Properties), .CookSchema=&AppendToClassSchema};
			static Durin::DClass* Class = Durin::DurinCodeGen::ConstructDClass(Params);
			return Class;
		}

		int32 Value = 0;
		std::string Label;
		Durin::FName DisplayName;
		Durin::FGuid PersistentId;
		std::vector<Durin::FGuid> RelatedIds;
		std::vector<int32> Scores;
		FScoreMap NamedScores;
		Durin::TObjectPtr<Durin::DObject> DefaultChild;
		Durin::TObjectPtr<Durin::DObject> ExternalReference;
	};

    struct FScopedPackageCookHooks {
        FScopedPackageCookHooks() { DPackageAssetForTest::CookSchemaHook={}; DPackageAssetForTest::CookInstanceHook={}; DPackageAssetForTest::CookPrepareHook={}; DPackageAssetForTest::CookVersion=1; }
        ~FScopedPackageCookHooks() { DPackageAssetForTest::CookSchemaHook={}; DPackageAssetForTest::CookInstanceHook={}; DPackageAssetForTest::CookPrepareHook={}; DPackageAssetForTest::CookVersion=1; }
    };

	auto GetMigratingValueStructNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FMigratingValue"),
			Durin::FName("FMigratingValue"), sizeof(AssetStructTest::FMigratingValue),
			alignof(AssetStructTest::FMigratingValue), Durin::EObjectFlags::Transient);
		return Struct;
	}

	auto GetMigratingValueStruct() -> Durin::DStruct*
	{
		using namespace Durin;
		using namespace Durin::DurinCodeGen;
		static const char* const ValueLegacyNames[] = {"LegacyNestedValue"};
		static const FFloatPropertyParams ValueProp = WithLegacyNames(FFloatPropertyParams{
			"Value", EPropertyFlags::None, 1,
			STRUCT_OFFSET_UINT16(AssetStructTest::FMigratingValue, Value)},
			ValueLegacyNames, std::size(ValueLegacyNames));
		static const FInt32PropertyParams DeprecatedProp{
			"Value_DEPRECATED", EPropertyFlags::Deprecated, 1,
			STRUCT_OFFSET_UINT16(AssetStructTest::FMigratingValue, Value_DEPRECATED)};
		static const FPropertyParamsBase* Properties[] = {&ValueProp, &DeprecatedProp};
		static const FStructParams Params{
			&GetMigratingValueStructNoRegister, "Tests::FMigratingValue", "FMigratingValue",
			sizeof(AssetStructTest::FMigratingValue), alignof(AssetStructTest::FMigratingValue),
			Properties, std::size(Properties),
			&GetDStructOps<AssetStructTest::FMigratingValue>()};
		return ConstructDStruct(Params);
	}

	class DSchemaMigrationAssetForTest : public Durin::DObject
	{
	public:
		explicit DSchemaMigrationAssetForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DSchemaMigrationAssetForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DSchemaMigrationAssetForTest",
					sizeof(DSchemaMigrationAssetForTest), alignof(DSchemaMigrationAssetForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DSchemaMigrationAssetForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DSchemaMigrationAssetForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			using namespace Durin::DurinCodeGen;
			static const FFloatPropertyParams AProp{
				"A", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, A)};
			static const FFloatPropertyParams BProp{
				"B", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, B)};
			static const FInt32PropertyParams MergedProp{
				"Merged", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, Merged)};
			static const FFloatPropertyParams DistanceProp{
				"Distance", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, Distance)};
			static const FInt32PropertyParams AnchorProp{
				"Anchor", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, Anchor)};
			static const FStructPropertyParams StructDataProp{
				"StructData", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, StructData),
				&GetMigratingValueStruct};
			static const FInt32PropertyParams ADeprecatedProp{
				"A_DEPRECATED", EPropertyFlags::Deprecated, 1,
				STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, A_DEPRECATED)};
			static const FInt32PropertyParams LeftDeprecatedProp{
				"Left_DEPRECATED", EPropertyFlags::Deprecated, 1,
				STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, Left_DEPRECATED)};
			static const FInt32PropertyParams RightDeprecatedProp{
				"Right_DEPRECATED", EPropertyFlags::Deprecated, 1,
				STRUCT_OFFSET_UINT16(DSchemaMigrationAssetForTest, Right_DEPRECATED)};
			static const FPropertyParamsBase* Properties[] = {
				&AProp, &BProp, &MergedProp, &DistanceProp, &AnchorProp, &StructDataProp, &ADeprecatedProp,
				&LeftDeprecatedProp, &RightDeprecatedProp};
			static const FClassParams Params{
				&StaticClassNoRegister, "Tests::DSchemaMigrationAssetForTest",
				"DSchemaMigrationAssetForTest", Properties, std::size(Properties)};
			static DClass* Class = ConstructDClass(Params);
			return Class;
		}

		auto PostLoad() -> void override
		{
			if (WasDeprecatedPropertyLoaded(Durin::FName("A_DEPRECATED")))
			{
				A = static_cast<float>(A_DEPRECATED) * 0.5f;
				B = static_cast<float>(A_DEPRECATED) * 2.0f;
			}
			if (WasDeprecatedPropertyLoaded(Durin::FName("Left_DEPRECATED"))
				|| WasDeprecatedPropertyLoaded(Durin::FName("Right_DEPRECATED")))
				Merged = Left_DEPRECATED + Right_DEPRECATED;
			DObject::PostLoad();
		}

		float A = 0.0f;
		float B = 0.0f;
		int32 Merged = 0;
		float Distance = 0.0f;
		int32 Anchor = 0;
		AssetStructTest::FMigratingValue StructData;
		int32 A_DEPRECATED = 0;
		int32 Left_DEPRECATED = 0;
		int32 Right_DEPRECATED = 0;
	};

	class DContainerMigrationAssetForTest : public Durin::DObject
	{
	public:
		explicit DContainerMigrationAssetForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DContainerMigrationAssetForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DContainerMigrationAssetForTest",
					sizeof(DContainerMigrationAssetForTest), alignof(DContainerMigrationAssetForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DContainerMigrationAssetForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DContainerMigrationAssetForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			using namespace Durin::DurinCodeGen;
			static const FStructPropertyParams ValuesInner{
				"Values_Inner", EPropertyFlags::None, 1, 0, &GetMigratingValueStruct};
			static const FArrayPropertyParams ValuesProperty{
				"Values", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DContainerMigrationAssetForTest, Values),
				&ValuesInner, &GMigratingValueVectorHelper};
			static const FPropertyParamsBase* Properties[] = {&ValuesProperty};
			static const FClassParams Params{
				&StaticClassNoRegister, "Tests::DContainerMigrationAssetForTest",
				"DContainerMigrationAssetForTest", Properties, std::size(Properties)};
			static DClass* Class = ConstructDClass(Params);
			return Class;
		}

		std::vector<AssetStructTest::FMigratingValue> Values;
	};

	std::vector<Durin::EArchivePurpose> GAuthoredArchivePurposes;
	std::vector<uint32> GAuthoredArchiveFormatVersions;
	uint64 GAuthoredConstructCount = 0;
	uint64 GAuthoredLoadSerializeCount = 0;
	uint64 GCookedSerializeCount = 0;
	bool GRejectAuthoredLoad = false;
	std::function<void(Durin::FArchive&)> GCookedLoadProbe;

	const Durin::FGuid ArchiveCustomVersionGuid{0xac057, 1, 2, 3};
	const Durin::FCustomVersionRegistration ArchiveCustomVersionRegistration{
		ArchiveCustomVersionGuid, 3, "AssetArchiveTest"};
	int32 GPostLoadCustomVersion = -1;
	bool GRequireCustomVersion = false;

	class DAuthoredArchiveAssetForTest : public Durin::DObject
	{
	public:
		explicit DAuthoredArchiveAssetForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{
			++GAuthoredConstructCount;
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DAuthoredArchiveAssetForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DAuthoredArchiveAssetForTest",
					sizeof(DAuthoredArchiveAssetForTest), alignof(DAuthoredArchiveAssetForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DAuthoredArchiveAssetForTest>);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(Durin::DClass::StaticClass, "", "DAuthoredArchiveAssetForTest");
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static const Durin::DurinCodeGen::FClassParams Params = {
				&StaticClassNoRegister, "Tests::DAuthoredArchiveAssetForTest",
				"DAuthoredArchiveAssetForTest", nullptr, 0};
			static Durin::DClass* Class = Durin::DurinCodeGen::ConstructDClass(Params);
			return Class;
		}

		auto Serialize(Durin::FArchive& Ar) -> void override
		{
			Ar.UsingCustomVersion(ArchiveCustomVersionGuid);
			if (Ar.IsLoading() && GRequireCustomVersion)
			{
				const auto* Version = Ar.GetVersionContext().FindCustom(ArchiveCustomVersionGuid);
				if (!Version || Version->Version < 2)
				{
					Ar.Fail(Durin::EArchiveFailureCode::UnsupportedVersion, "Missing or obsolete test format version.");
					return;
				}
			}
			GAuthoredArchivePurposes.push_back(Ar.GetPurpose());
			if (const Durin::FArchiveFormatVersion* Format =
				Ar.GetVersionContext().FindFormat(Durin::FName("DAST")))
				GAuthoredArchiveFormatVersions.push_back(Format->Version);
			if (Ar.IsLoading() && Ar.GetPurpose() == Durin::EArchivePurpose::AuthoredPackage)
			{
				++GAuthoredLoadSerializeCount;
				if (GAuthoredLoadProbe) GAuthoredLoadProbe(*this, Ar);
				if (GRejectAuthoredLoad)
				{
					Ar.Fail(Durin::EArchiveFailureCode::InvalidData,
						"Injected authored load rejection.");
					return;
				}
			}
			if (!bSkipSuper) DObject::Serialize(Ar);
			const Durin::FName DeclaringType("Tests::DAuthoredArchiveAssetForTest");
			auto NativeType = Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32);
			NativeType.NativeFieldVersion = 7;
			{
				auto Field = Durin::EnterArchiveField(
					Ar, {DeclaringType, Durin::FName("NativeValue"), NativeType});
				if (Ar.IsLoading() && GAuthoredFieldProbe) GAuthoredFieldProbe(Ar);
				Ar << NativeValue;
			}
			if (bDuplicateField)
			{
				auto Field = Durin::EnterArchiveField(
					Ar, {DeclaringType, Durin::FName("NativeValue"), NativeType});
				Ar << NativeValue;
			}
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType, Durin::FName("HardReference"),
					Durin::FArchiveLogicalTypeDescriptor::Object(Durin::DObject::StaticClass()->GetQualifiedName())});
				Durin::DObject* Value = HardReference.Get();
				Durin::SerializeArchiveObjectReference(Ar, Value);
				if (Ar.IsLoading() && !Ar.IsError()) HardReference = Value;
			}
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType, Durin::FName("SoftReference"),
					Durin::FArchiveLogicalTypeDescriptor::SoftObject(Durin::DObject::StaticClass()->GetQualifiedName())});
				Durin::SerializeArchiveSoftObjectValue(Ar, SoftReference);
			}
			if (bLateField && !Ar.IsDiscovering())
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType, Durin::FName("EmissionOnly"),
					Durin::FArchiveLogicalTypeDescriptor::Scalar(false, 8)});
				uint8 Value = 1;
				Ar << Value;
			}
			if (bUnsupportedCustomVersion)
				Ar.Fail(Durin::EArchiveFailureCode::UnsupportedVersion,
					"The package object stream cannot persist the requested authored custom version.");
		}

		auto SerializeCooked(Durin::FArchive& Ar) -> void override
		{
			Ar.UsingCustomVersion(ArchiveCustomVersionGuid);
			++GCookedSerializeCount;
			if (!Ar.IsCooking() || !Ar.IsFilterEditorOnly()
				|| Ar.GetTarget().Platform != "Win64" || Ar.GetTarget().Profile != "Game")
			{
				Ar.Fail(Durin::EArchiveFailureCode::InvalidData,
					"Cooked test projection requires an explicit Win64 Game context.");
				return;
			}
			DObject::Serialize(Ar);
			if (Ar.IsLoading() && GCookedLoadProbe) GCookedLoadProbe(Ar);
			const Durin::FName DeclaringType("Tests::DAuthoredArchiveAssetForTest");
			{
				auto Field = Durin::EnterArchiveField(Ar, {DeclaringType,
					Durin::FName("CookedValue"),
					Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
				int32 Projection = NativeValue * 2;
				Ar << Projection;
			}
			{
				auto BulkField = Durin::EnterArchiveField(Ar, {DeclaringType,
					Durin::FName("CookedBulk"),
					Durin::FArchiveLogicalTypeDescriptor::BulkData()});
				CookedBulk.Serialize(Ar, {
					.Alignment = 16,
					.StoragePolicy = Durin::EArchiveBulkDataStoragePolicy::AllowExternal});
			}
		}

		auto PostLoad() -> void override
		{
			DObject::PostLoad();
			GPostLoadCustomVersion = GetLoadedCustomVersion(ArchiveCustomVersionGuid).value_or(-1);
			if (GAuthoredPostLoadProbe) GAuthoredPostLoadProbe(*this);
		}

		int32 NativeValue = 73;
		Durin::FBulkData CookedBulk;
		Durin::TObjectPtr<Durin::DObject> HardReference;
		Durin::FSoftObjectPath SoftReference;
		bool bSkipSuper = false;
		bool bDuplicateField = false;
		bool bLateField = false;
		bool bUnsupportedCustomVersion = false;
	};

	class DSoftPackageAssetForTest : public DPackageAssetForTest
	{
	public:
		using FSoftReference = Durin::TSoftObjectPtr<DPackageAssetForTest>;
		using FSoftReferenceArray = std::vector<FSoftReference>;
		using FSoftReferenceMap = std::unordered_map<std::string, FSoftReference>;

		explicit DSoftPackageAssetForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get()
		)
			: DPackageAssetForTest(Initializer)
		{
			++GSoftPackageConstructionCount;
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DSoftPackageAssetForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DSoftPackageAssetForTest",
					sizeof(DSoftPackageAssetForTest), alignof(DSoftPackageAssetForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DSoftPackageAssetForTest>
				);
				Class->SetSuperStructBase(DPackageAssetForTest::StaticClass());
				Class->Register(
					Durin::DClass::StaticClass, "", "DSoftPackageAssetForTest"
				);
			}
			return Class;
		}

		static auto ResolveSoftArrayOps() -> const Durin::FArrayOps*
		{
			return Durin::ResolveArrayOps<FSoftReferenceArray>();
		}

		static auto ResolveSoftMapOps() -> const Durin::FMapOps*
		{
			return Durin::ResolveMapOps<FSoftReferenceMap>();
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static const auto DirectProp =
				Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<FSoftReference>(
					"Direct", Durin::EPropertyFlags::None, 1,
					STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, Direct),
					&DPackageAssetForTest::StaticClass
				);
			static const auto FixedProp =
				Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<FSoftReference>(
					"Fixed", Durin::EPropertyFlags::None, 2,
					STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, Fixed),
					&DPackageAssetForTest::StaticClass
				);
			static const auto ArrayInner =
				Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<FSoftReference>(
					"Array_Inner", Durin::EPropertyFlags::None, 1, 0,
					&DPackageAssetForTest::StaticClass
				);
			static const Durin::DurinCodeGen::FArrayPropertyParams ArrayProp = {
				"Array", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, Array),
				&ArrayInner, &ResolveSoftArrayOps
			};
			static const Durin::DurinCodeGen::FStringPropertyParams MapKey = {
				"Map_Key", Durin::EPropertyFlags::None, 1, 0
			};
			static const auto MapValue =
				Durin::DurinCodeGen::FSoftObjectPropertyParams::Create<FSoftReference>(
					"Map_Value", Durin::EPropertyFlags::None, 1, 0,
					&DPackageAssetForTest::StaticClass
				);
			static const Durin::DurinCodeGen::FMapPropertyParams MapProp = {
				"Map", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, Map),
				&MapKey, &MapValue, &ResolveSoftMapOps
			};
			static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {
				&DirectProp, &FixedProp, &ArrayProp, &MapProp
			};
			static const Durin::DurinCodeGen::FClassParams Params = {
				&StaticClassNoRegister, "Tests::DSoftPackageAssetForTest",
				"DSoftPackageAssetForTest", Properties, std::size(Properties)
			};
			static Durin::DClass* Class = Durin::DurinCodeGen::ConstructDClass(Params);
			return Class;
		}

		FSoftReference Direct;
		FSoftReference Fixed[2];
		FSoftReferenceArray Array;
		FSoftReferenceMap Map;
	};

	auto GetCodecSourceStructNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FCodecSource"),
			Durin::FName("FCodecSource"), sizeof(AssetStructTest::FCodecSource),
			alignof(AssetStructTest::FCodecSource), Durin::EObjectFlags::Transient
		);
		return Struct;
	}

	auto GetCodecSourceStruct() -> Durin::DStruct*
	{
		static const Durin::DurinCodeGen::FInt32PropertyParams Value = {
			"Value", Durin::EPropertyFlags::None, 1,
			STRUCT_OFFSET_UINT16(AssetStructTest::FCodecSource, Value)
		};
		static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {&Value};
		static const Durin::DurinCodeGen::FStructParams Params = {
			&GetCodecSourceStructNoRegister, "Tests::FCodecSource", "FCodecSource",
			sizeof(AssetStructTest::FCodecSource), alignof(AssetStructTest::FCodecSource),
			Properties, std::size(Properties),
			&Durin::GetDStructOps<AssetStructTest::FCodecSource>()
		};
		return Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	auto GetCodecTargetStructNoRegister() -> Durin::DStruct*
	{
		static Durin::DStruct* Struct = new Durin::DStruct(
			Durin::EC_StaticConstructor, Durin::FName("Tests::FCodecTarget"),
			Durin::FName("FCodecTarget"), sizeof(AssetStructTest::FCodecTarget),
			alignof(AssetStructTest::FCodecTarget), Durin::EObjectFlags::Transient
		);
		return Struct;
	}

	auto GetCodecTargetStruct() -> Durin::DStruct*
	{
		static const Durin::DurinCodeGen::FInt32PropertyParams Value = {
			"Value", Durin::EPropertyFlags::None, 1,
			STRUCT_OFFSET_UINT16(AssetStructTest::FCodecTarget, Value)
		};
		static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {&Value};
		static const Durin::DurinCodeGen::FStructParams Params = {
			&GetCodecTargetStructNoRegister, "Tests::FCodecTarget", "FCodecTarget",
			sizeof(AssetStructTest::FCodecTarget), alignof(AssetStructTest::FCodecTarget),
			Properties, std::size(Properties),
			&Durin::GetDStructOps<AssetStructTest::FCodecTarget>()
		};
		return Durin::DurinCodeGen::ConstructDStruct(Params);
	}

	template<typename TValue>
	class TCodecAssetForTest : public Durin::DObject
	{
	public:
		explicit TCodecAssetForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get()
		)
			: DObject(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) TCodecAssetForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			constexpr bool bSource = std::is_same_v<TValue, AssetStructTest::FCodecSource>;
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor,
					bSource ? "DCodecSourceAsset" : "DCodecTargetAsset",
					sizeof(TCodecAssetForTest), alignof(TCodecAssetForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<TCodecAssetForTest>
				);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(
					Durin::DClass::StaticClass, "",
					bSource ? "DCodecSourceAsset" : "DCodecTargetAsset"
				);
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			constexpr bool bSource = std::is_same_v<TValue, AssetStructTest::FCodecSource>;
			static const Durin::DurinCodeGen::FStructPropertyParams ValueProp = {
				"Value", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(TCodecAssetForTest, Value),
				bSource ? &GetCodecSourceStruct : &GetCodecTargetStruct
			};
			static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {
				&ValueProp
			};
			static const Durin::DurinCodeGen::FClassParams Params = {
				&StaticClassNoRegister,
				bSource ? "Tests::DCodecSourceAsset" : "Tests::DCodecTargetAsset",
				bSource ? "DCodecSourceAsset" : "DCodecTargetAsset",
				Properties, std::size(Properties)
			};
			static Durin::DClass* Class = Durin::DurinCodeGen::ConstructDClass(Params);
			return Class;
		}

		TValue Value;
	};

	using DCodecSourceAsset = TCodecAssetForTest<AssetStructTest::FCodecSource>;
	using DCodecTargetAsset = TCodecAssetForTest<AssetStructTest::FCodecTarget>;

	auto GetDefaultReferenceStruct() -> Durin::DStruct*
	{
		using namespace Durin;
		using namespace Durin::DurinCodeGen;
		using V = AssetStructTest::FDefaultReferenceValue;
		auto NoRegister = []() -> DStruct* {
			static DStruct* Struct = new DStruct(EC_StaticConstructor, "Tests::FDefaultReferenceValue", "FDefaultReferenceValue",
				sizeof(V), alignof(V), EObjectFlags::Transient);
			return Struct;
		};
		static const FInt32PropertyParams Value{"Value", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(V, Value)};
		static const FObjectPropertyParams Reference = FObjectPropertyParams::ObjectPtr<DObject>(
			"Reference", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(V, Reference), &DObject::StaticClass);
		static const FStructPropertyParams Nested{"Nested", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(V, Nested), &Z_Construct_DStruct_FVector3};
		static const FStructPropertyParams Required{"Required", EPropertyFlags::AlwaysSerialize, 1, STRUCT_OFFSET_UINT16(V, Required), &Z_Construct_DStruct_FVector3};
		static const FPropertyParamsBase* Properties[]{&Value, &Reference, &Nested, &Required};
		static const FStructParams Params{NoRegister, "Tests::FDefaultReferenceValue", "FDefaultReferenceValue",
			sizeof(V), alignof(V), Properties, std::size(Properties), &GetDStructOps<V>()};
		return ConstructDStruct(Params);
	}

	class DMathStructAssetForTest : public Durin::DObject
	{
	public:
		explicit DMathStructAssetForTest(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get()
		)
			: DObject(Initializer)
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& X)
		{
			new (X.GetObj()) DMathStructAssetForTest(X);
		}

		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (!Class)
			{
				Class = new Durin::DClass(
					Durin::EC_StaticConstructor, "DMathStructAssetForTest",
					sizeof(DMathStructAssetForTest), alignof(DMathStructAssetForTest),
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
					Durin::EClassCastFlags::DClass,
					(Durin::DClass::ClassConstructorType)
						Durin::InternalConstructor<DMathStructAssetForTest>
				);
				Class->SetSuperStructBase(Durin::DObject::StaticClass());
				Class->Register(
					Durin::DClass::StaticClass, "", "DMathStructAssetForTest"
				);
			}
			return Class;
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static const Durin::DurinCodeGen::FStructPropertyParams VectorProp = {
				"Vector", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DMathStructAssetForTest, Vector),
				&Durin::Z_Construct_DStruct_FVector3
			};
			static const Durin::DurinCodeGen::FStructPropertyParams TransformProp = {
				"Transform", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DMathStructAssetForTest, Transform),
				&Durin::Z_Construct_DStruct_FTransform
			};
			static const Durin::DurinCodeGen::FStructPropertyParams FloatQuatProp = {
				"FloatQuat", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DMathStructAssetForTest, FloatQuat),
				&Durin::Z_Construct_DStruct_FQuatf
			};
			static const Durin::DurinCodeGen::FStructPropertyParams FloatMatrixProp = {
				"FloatMatrix", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DMathStructAssetForTest, FloatMatrix),
				&Durin::Z_Construct_DStruct_FMatrix4f
			};
			static const Durin::DurinCodeGen::FStructPropertyParams VectorInner = {
				"Vectors_Inner", Durin::EPropertyFlags::None, 1, 0,
				&Durin::Z_Construct_DStruct_FVector3
			};
			static const Durin::DurinCodeGen::FArrayPropertyParams VectorsProp = {
				"Vectors", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DMathStructAssetForTest, Vectors),
				&VectorInner, &GVector3VectorHelper
			};
			static const Durin::DurinCodeGen::FStringPropertyParams VectorMapKey = {
				"VectorMap_Key", Durin::EPropertyFlags::None, 1, 0
			};
			static const Durin::DurinCodeGen::FStructPropertyParams VectorMapValue = {
				"VectorMap_Value", Durin::EPropertyFlags::None, 1, 0,
				&Durin::Z_Construct_DStruct_FVector3
			};
			static const Durin::DurinCodeGen::FMapPropertyParams VectorMapProp = {
				"VectorMap", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DMathStructAssetForTest, VectorMap),
				&VectorMapKey, &VectorMapValue, &GVectorMapHelper
			};
			static const Durin::DurinCodeGen::FArrayPropertyParams GroupInner = {
				"VectorGroups_Inner", Durin::EPropertyFlags::None, 1, 0, &VectorInner, &GVector3VectorHelper};
			static const Durin::DurinCodeGen::FArrayPropertyParams GroupsProp = {
				"VectorGroups", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DMathStructAssetForTest, VectorGroups),
				&GroupInner, &GVectorGroupsHelper};
			static const Durin::DurinCodeGen::FStructPropertyParams FixedProp = {
				"FixedVectors", Durin::EPropertyFlags::None, 2,
				STRUCT_OFFSET_UINT16(DMathStructAssetForTest, FixedVectors), &Durin::Z_Construct_DStruct_FVector3};
			static const Durin::DurinCodeGen::FStructPropertyParams TransformInner = {
				"Transforms_Inner", Durin::EPropertyFlags::None, 1, 0, &Durin::Z_Construct_DStruct_FTransform};
			static const Durin::DurinCodeGen::FArrayPropertyParams TransformsProp = {
				"Transforms", Durin::EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DMathStructAssetForTest, Transforms), &TransformInner, &GTransformVectorHelper};
			static const Durin::DurinCodeGen::FStructPropertyParams ReferencesInner{
				"References_Inner", Durin::EPropertyFlags::None, 1, 0, &GetDefaultReferenceStruct};
			static const Durin::DurinCodeGen::FArrayPropertyParams ReferencesProp{
				"References", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DMathStructAssetForTest, References),
				&ReferencesInner, &Durin::ResolveArrayOps<std::vector<AssetStructTest::FDefaultReferenceValue>>};
			static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {
				&VectorProp, &TransformProp, &FloatQuatProp, &FloatMatrixProp,
				&VectorsProp, &VectorMapProp, &FixedProp, &TransformsProp, &ReferencesProp, &GroupsProp
			};
			static const Durin::DurinCodeGen::FClassParams Params = {
				&StaticClassNoRegister, "Tests::DMathStructAssetForTest",
				"DMathStructAssetForTest", Properties, std::size(Properties)
			};
			static Durin::DClass* Class = Durin::DurinCodeGen::ConstructDClass(Params);
			return Class;
		}

		Durin::FVector3 Vector{0.0};
		Durin::FTransform Transform;
		Durin::FQuatf FloatQuat{1.0f, 0.0f, 0.0f, 0.0f};
		Durin::FMatrix4f FloatMatrix{1.0f};
		std::vector<Durin::FVector3> Vectors;
		FVectorMap VectorMap;
		std::vector<std::vector<Durin::FVector3>> VectorGroups;
		Durin::FVector3 FixedVectors[2]{Durin::FVector3(0.0), Durin::FVector3(0.0)};
		std::vector<Durin::FTransform> Transforms;
		std::vector<AssetStructTest::FDefaultReferenceValue> References;
	};

	// Pure reflected schema isolates eligibility from the callback-bearing math fixture.
	class DObservedMathAssetForTest : public Durin::DObject
	{
	public:
		explicit DObservedMathAssetForTest(const Durin::FObjectInitializer& X = Durin::FObjectInitializer::Get()) : DObject(X) {}
		static void __DefaultConstructor(const Durin::FObjectInitializer& X) { new (X.GetObj()) DObservedMathAssetForTest(X); }
		static auto StaticClassNoRegister() -> Durin::DClass*
		{
			using namespace Durin;
			static DClass* Class = nullptr;
			if (!Class)
			{
				Class = new DClass(EC_StaticConstructor, "DObservedMathAssetForTest", sizeof(DObservedMathAssetForTest),
					alignof(DObservedMathAssetForTest), EObjectFlags::NoFlags, EClassFlags::None,
					EClassCastFlags::DClass, InternalConstructor<DObservedMathAssetForTest>);
				Class->SetSuperStructBase(DObject::StaticClass());
				Class->Register(DClass::StaticClass, "", "DObservedMathAssetForTest");
			}
			return Class;
		}
		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			using namespace Durin::DurinCodeGen;
			static const FStructPropertyParams VectorProp{"Vector", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DObservedMathAssetForTest, Vector), &Z_Construct_DStruct_FVector3};
			static const FStructPropertyParams Inner{"Inner", EPropertyFlags::None, 1, 0, &Z_Construct_DStruct_FVector3};
			static const FArrayPropertyParams ValuesProp{"Values", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DObservedMathAssetForTest, Values), &Inner, &GVector3VectorHelper};
			static const FStringPropertyParams Key{"Key", EPropertyFlags::None, 1, 0};
			static const FMapPropertyParams MapProp{"Map", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DObservedMathAssetForTest, Map), &Key, &Inner, &GVectorMapHelper};
			static const FStructPropertyParams FixedProp{"Fixed", EPropertyFlags::None, 2,
				STRUCT_OFFSET_UINT16(DObservedMathAssetForTest, Fixed), &Z_Construct_DStruct_FVector3};
			static const FPropertyParamsBase* Properties[]{&VectorProp, &ValuesProp, &MapProp, &FixedProp};
			static const FClassParams Params{&StaticClassNoRegister, "Tests::DObservedMathAssetForTest",
				"DObservedMathAssetForTest", Properties, std::size(Properties)};
			static DClass* Class = ConstructDClass(Params);
			return Class;
		}
		Durin::FVector3 Vector{0.0};
		std::vector<Durin::FVector3> Values;
		FVectorMap Map;
		Durin::FVector3 Fixed[2]{Durin::FVector3(0.0), Durin::FVector3(0.0)};
	};

	auto InitializeAssetTests() -> void
	{
		static const bool Initialized = [] {
			Durin::Testing::InitializeDObjectSystemForTests();
			(void)DImportMetadataForTest::StaticClass();
			(void)DReplayImportMetadataForTest::StaticClass();
			(void)DImportMetadataOwnerForTest::StaticClass();
			(void)DPackageAssetForTest::StaticClass();
			(void)DBulkPackageAssetForTest::StaticClass();
			(void)DAuthoredArchiveAssetForTest::StaticClass();
			(void)DSoftPackageAssetForTest::StaticClass();
			(void)DCodecSourceAsset::StaticClass();
			(void)DCodecTargetAsset::StaticClass();
			(void)DMathStructAssetForTest::StaticClass();
			(void)DSchemaMigrationAssetForTest::StaticClass();
			return true;
		}();
		(void)Initialized;

		Durin::ShutdownAssetRuntime();
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		const std::filesystem::path Root =
			Durin::Testing::GetTestWorkDirectory() / "Assets";
		Durin::Testing::RemoveTestWorkDirectory(Root);
		const std::filesystem::path DerivedDataRoot =
			Durin::Testing::GetTestWorkDirectory() / "DerivedDataCache";
		Durin::Testing::RemoveTestWorkDirectory(DerivedDataRoot);
		Durin::FPaths::SetDerivedDataCacheDirForTests(
			DerivedDataRoot.generic_string());
		Durin::Testing::RegisterMountPointForTests(
			"/TestAssets/", Root.generic_string() + "/");
#if DURIN_WITH_EDITOR
		Durin::SetAssetRedirectorFixupFailurePointForTesting(
			Durin::EAssetRedirectorFixupFailurePoint::None);
#endif
		Durin::InitializeAssetRuntime();
		if (!Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation))
		{
			throw std::runtime_error(
				"Failed to establish a complete empty asset registry for the test fixture.");
		}
	}

	class FMemoryAssetReferenceStore final
		: public Durin::IAssetReferenceStore
	{
	public:
		explicit FMemoryAssetReferenceStore(
			Durin::FPackagePath InPath,
			bool bInCookRoot = false,
			std::string InExpectedClass = {}
		)
			: Path(std::move(InPath))
			, ExpectedClass(std::move(InExpectedClass))
			, bCookRoot(bInCookRoot)
		{
		}

		auto CaptureSnapshot(
			Durin::FAssetReferenceStoreSnapshot& OutSnapshot
		)
			-> std::expected<void, Durin::UnifiedError::FError> override
		{
			++CaptureCount;
			if (OnCapture) OnCapture();
			OutSnapshot = {
				.ProviderId = "Tests.MemoryReferenceStore",
				.ProviderVersion = 1,
				.Fingerprint = Path.ToString(),
				.Occurrences = {{.ProviderId = "Tests.MemoryReferenceStore", .StableId = "root", .TargetPath = Path, .DisplayRoute = "Root", .ExpectedClass = ExpectedClass, .bCookRoot = bCookRoot}}
			};
			return {};
		}

		auto PrepareRewrite(
			std::span<const Durin::FAssetReferenceRewrite> Rewrites,
			std::string_view ExpectedFingerprint,
			Durin::FAssetReferenceStoreRewriteContribution& OutContribution
		)
			-> std::expected<void, Durin::UnifiedError::FError> override
		{
			if (ExpectedFingerprint != Path.ToString() || Rewrites.size() != 1
				|| Rewrites.front().StableId != "root"
				|| Rewrites.front().SourcePath != Path)
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetWriteErrors::StaleData, "Memory reference store preparation is stale."});
			OutContribution = {
				.Fingerprint = std::string(ExpectedFingerprint),
				.Rewrites = {Rewrites.front()},
				.PostFingerprint = Rewrites.front().DestinationPath.ToString()};
			return {};
		}

		auto ApplyRewrite(const Durin::FAssetReferenceStoreRewriteContribution& Prepared)
			-> std::expected<void, Durin::UnifiedError::FError> override
		{
			Path = Prepared.Rewrites.front().DestinationPath;
			return {};
		}

		Durin::FPackagePath Path;
		std::string ExpectedClass;
		bool bCookRoot = false;
		uint32 CaptureCount = 0;
		std::function<void()> OnCapture;
	};

	class FScopedReferenceStoreRegistration
	{
	public:
		explicit FScopedReferenceStoreRegistration(
			std::shared_ptr<Durin::IAssetReferenceStore> Store
		)
			: Handle(Durin::RegisterAssetReferenceStore(Store))
		{
		}

		~FScopedReferenceStoreRegistration()
		{
			Reset();
		}

		auto Reset() -> void
		{
			if (Handle == 0) return;
			Durin::UnregisterAssetReferenceStore(Handle);
			Handle = 0;
		}

	private:
		Durin::FAssetReferenceStoreHandle Handle = 0;
	};

	auto RestartAssetRuntimeForTests() -> void
	{
		Durin::ShutdownAssetRuntime();
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		Durin::InitializeAssetRuntime();
	}

	auto WriteTestBytes(const std::filesystem::path& Path, Durin::FByteView Bytes) -> void
	{
		std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
		ASSERT_TRUE(Stream.is_open());
		Stream.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
		ASSERT_TRUE(Stream.good());
	}

	auto RenameSerializedString(
		Durin::FByteBuffer& Bytes,
		std::string_view OldValue,
		std::string_view NewValue
	) -> bool
	{
		if (OldValue.size() != NewValue.size()) return false;
		Durin::FByteBuffer Pattern(sizeof(uint64) + OldValue.size());
		const uint64 Length = OldValue.size();
		std::memcpy(Pattern.data(), &Length, sizeof(Length));
		std::memcpy(Pattern.data() + sizeof(Length), OldValue.data(), OldValue.size());
		const auto It = std::search(Bytes.begin(), Bytes.end(), Pattern.begin(), Pattern.end());
		if (It == Bytes.end()) return false;
	std::memcpy(std::to_address(It + sizeof(Length)), NewValue.data(), NewValue.size());
		return true;
	}

	auto RenameAllSerializedStrings(
		Durin::FByteBuffer& Bytes,
		std::string_view OldValue,
		std::string_view NewValue
	) -> uint64
	{
		uint64 Count = 0;
		while (RenameSerializedString(Bytes, OldValue, NewValue))
			++Count;
		return Count;
	}

	auto RenameSerializedStringOccurrence(
		Durin::FByteBuffer& Bytes,
		std::string_view OldValue,
		std::string_view NewValue,
		size_t Occurrence
	) -> bool
	{
		if (OldValue.size() != NewValue.size()) return false;
		Durin::FByteBuffer Pattern(sizeof(uint64) + OldValue.size());
		const uint64 Length = OldValue.size();
		std::memcpy(Pattern.data(), &Length, sizeof(Length));
		std::memcpy(Pattern.data() + sizeof(Length), OldValue.data(), OldValue.size());
		auto SearchStart = Bytes.begin();
		for (size_t Index = 0; Index <= Occurrence; ++Index)
		{
			const auto It = std::search(
				SearchStart, Bytes.end(), Pattern.begin(), Pattern.end()
			);
			if (It == Bytes.end()) return false;
			if (Index == Occurrence)
			{
				std::memcpy(std::to_address(It + sizeof(Length)), NewValue.data(), NewValue.size());
				return true;
			}
			SearchStart = It + static_cast<std::ptrdiff_t>(Pattern.size());
		}
		return false;
	}

#if DURIN_WITH_EDITOR
	auto MakeCompatibilityProbeInput(
		const Durin::FPackagePath& PackagePath,
		const std::filesystem::path& PhysicalPath
	)
		-> Durin::FAssetPackageCompatibilityProbeInput
	{
		std::error_code Error;
		const auto LastWriteTime = std::filesystem::last_write_time(PhysicalPath, Error);
		EXPECT_FALSE(Error);
		Durin::FByteBuffer Bytes;
		auto BytesRead = Durin::FFileHelper::LoadFileToArray(PhysicalPath);
		EXPECT_TRUE(BytesRead) << BytesRead.error().GetMessage();
		if (BytesRead) Bytes = std::move(*BytesRead);
		return {
			.PackagePath = PackagePath,
			.PhysicalPath = PhysicalPath.generic_string(),
			.ExpectedFileSize = std::filesystem::file_size(PhysicalPath, Error),
			.ExpectedLastWriteTimeTicks = Durin::FileTime::ToStableTicks(LastWriteTime),
			.ExpectedContentHash = Durin::FXxHash128::HashBuffer(Bytes)};
	}
#endif

	auto HexDigit(char Character) -> uint8
	{
		if (Character >= '0' && Character <= '9') return static_cast<uint8>(Character - '0');
		if (Character >= 'A' && Character <= 'F') return static_cast<uint8>(Character - 'A' + 10);
		if (Character >= 'a' && Character <= 'f') return static_cast<uint8>(Character - 'a' + 10);
		ADD_FAILURE() << "Invalid hexadecimal fixture digit.";
		return 0;
	}

	auto ReadCompatibilityFixtureBytes(std::string_view Name) -> Durin::FByteBuffer
	{
		std::ifstream Stream(std::filesystem::path(DURIN_TEST_DATA_DIR) / std::format("{}.dasset.hex", Name));
		EXPECT_TRUE(Stream.is_open());
		std::string Hex;
		Stream >> Hex;
		EXPECT_FALSE(Hex.empty());
		EXPECT_EQ(Hex.size() % 2, 0u);
		Durin::FByteBuffer Bytes(Hex.size() / 2);
		for (size_t Index = 0; Index < Bytes.size(); ++Index)
			Bytes[Index] = static_cast<std::byte>((HexDigit(Hex[Index * 2]) << 4) | HexDigit(Hex[Index * 2 + 1]));
		return Bytes;
	}

	auto WriteCompatibilityFixture(std::string_view Name, const std::filesystem::path& Destination) -> void
	{
		std::ifstream Stream(std::filesystem::path(DURIN_TEST_DATA_DIR) / std::format("{}.dasset.hex", Name));
		ASSERT_TRUE(Stream.is_open());
		std::string Hex;
		Stream >> Hex;
		ASSERT_FALSE(Hex.empty());
		ASSERT_EQ(Hex.size() % 2, 0u);
		Durin::FByteBuffer Bytes(Hex.size() / 2);
		for (size_t Index = 0; Index < Bytes.size(); ++Index)
			Bytes[Index] = static_cast<std::byte>((HexDigit(Hex[Index * 2]) << 4) | HexDigit(Hex[Index * 2 + 1]));
		WriteTestBytes(Destination, Bytes);
	}

#if DURIN_WITH_EDITOR
	auto RunRedirectorFixupRewritesHardSoftAndExternalOccurrencesBeforeDeletionTest()
		-> void;
	auto RunRedirectorFixupRejectsUnavailableProviderWithoutMutationTest(bool bDiscard)
		-> void;
	auto RunRedirectorFixupRejectsReadOnlyAndChangedPackageInputsTest()
		-> void;
	auto RunRedirectorFixupPublicationFailuresAreTerminalTest()
		-> void;
#endif

	auto RewriteSchemaTestPackage(const Durin::FPackagePath& Path,
		const std::function<void(Durin::ObjectPackage::FLinkerTables&)>& Edit) -> void
	{
		using namespace Durin;
		const auto File = FindPackageExact(Path);
		ASSERT_TRUE(File);
		FByteBuffer Main, Bulk;
		auto MainRead = FFileHelper::LoadFileToArray(File->PhysicalPath);
		ASSERT_TRUE(MainRead) << MainRead.error().GetMessage();
		Main = std::move(*MainRead);
		std::filesystem::path BulkPath(File->PhysicalPath);
		BulkPath.replace_extension(".dbulk");
		if (std::filesystem::exists(BulkPath)) {
			auto BulkRead = FFileHelper::LoadFileToArray(BulkPath);
			ASSERT_TRUE(BulkRead) << BulkRead.error().GetMessage();
			Bulk = std::move(*BulkRead);
		}
		ObjectPackage::FLinkerTables Linker;
		ObjectPackage::FPackageReaderResult ReadDiagnostic;
		ASSERT_TRUE((ReadDiagnostic = ObjectPackage::ReadPackage(Main, Bulk, Path, Linker))) << ObjectPackage::FormatPackageError(ReadDiagnostic);
		Edit(Linker);
		ObjectPackage::FPackageWriterResult WriteDiagnostic;
		ASSERT_TRUE((WriteDiagnostic = ObjectPackage::WritePackage(Linker, Main, Bulk))) << ObjectPackage::FormatPackageError(WriteDiagnostic);
		WriteTestBytes(File->PhysicalPath, Main);
		if (!Bulk.empty()) WriteTestBytes(BulkPath, Bulk);
	}

	auto RenameSchemaTestField(Durin::ObjectPackage::FLinkerTables& Linker,
		std::string_view Owner, std::string_view OldName, std::string_view NewName) -> void
	{
		using namespace Durin::ObjectPackage;
		for (auto& Schema : Linker.Schemas)
			if (Schema.QualifiedName == Owner)
				for (auto& Field : Schema.Fields)
					if (Field.Name == OldName) Field.Name = NewName;
		const auto RenameValue = [&](auto&& Self, const FSerializedType& Type, FSerializedValue& Value) -> void {
			if (Type.Kind == EValueKind::Struct)
			{
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
				{
					if (Type.QualifiedName == Owner && Value.FieldNames[Index] == OldName)
						Value.FieldNames[Index] = NewName;
					Self(Self, Type.Children[Index], Value.Elements[Index]);
				}
			}
			else if (Type.Kind == EValueKind::Array || Type.Kind == EValueKind::FixedArray)
				for (auto& Element : Value.Elements) Self(Self, Type.Children[0], Element);
			else if (Type.Kind == EValueKind::Map)
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					Self(Self, Type.Children[Index % 2], Value.Elements[Index]);
		};
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties)
			{
				if (Property.DeclaringType == Owner && Property.FieldName == OldName) Property.FieldName = NewName;
				RenameValue(RenameValue, Property.Type, Property.Value);
			}
	}
} // namespace

namespace
{
	class FAsyncAssetLoadTests : public testing::Test
	{
	protected:
		bool bOwnScheduler = false;
		auto SetUp() -> void override
		{
			InitializeAssetTests();
			bOwnScheduler = !Durin::IsTaskSchedulerRunning();
			if (bOwnScheduler) ASSERT_TRUE(Durin::InitializeTaskScheduler(2));
		}
		auto TearDown() -> void override
		{
			GPackagePostLoadProbe = {};
			GPackageConstructorLoadProbe = {};
			GAuthoredPostLoadProbe = {};
			GRejectPackageAssetDeserialize = false;
			Durin::ShutdownAssetRuntime();
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			if (bOwnScheduler) Durin::ShutdownTaskSystem();
		}
		auto SaveAsset(std::string_view Name) -> Durin::FPackagePath
		{
			Durin::FPackagePath Path;
			EXPECT_TRUE(Durin::FPackagePath::TryCreate(std::string("/TestAssets/") + std::string(Name), Path));
			DPackageAssetForTest* Asset = nullptr;
			EXPECT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
			if (!Asset) return {};
			Asset->Value = 42;
			EXPECT_TRUE(Durin::SavePackage(Asset->GetPackage()));
			return Path;
		}
		auto PumpUntil(const std::function<bool()>& Done) -> bool
		{
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (!Done() && std::chrono::steady_clock::now() < Deadline)
			{
				Durin::ProcessAsyncLoading();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return Done();
		}
	};
}

TEST_F(FAsyncAssetLoadTests, RegistryUpdateEventsDistinguishLiveMetadataAndReparsedDiskRows)
{
	using namespace Durin;
	const auto Target = SaveAsset("UpdateTarget");
	FPackagePath AliasPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UpdateAlias", AliasPath));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(AliasPath, Target, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	FTopLevelAssetPath Path;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Alias->GetObjectPath(), Path));
	const auto Original = FindAssetExact(Path);
	ASSERT_TRUE(Original);
	const auto Disk = FindAssetExact(Path, EAssetQuerySource::OnDisk);
	ASSERT_TRUE(Disk);
	ASSERT_EQ(*Original.Asset, *Disk.Asset);
	ASSERT_TRUE(Original->RedirectDestination.IsValid());

	struct FObservation
	{
		FAssetData Payload;
		FAssetCatalogEntry Merged, Resident, Disk;
	};
	std::vector<FObservation> Updated, Rescanned;
	auto Observe = [&](const FAssetData& Data, std::vector<FObservation>& Out) {
		if (Data.AssetPath == Path)
			Out.push_back({Data, FindAssetExact(Path), FindAssetExact(Path, EAssetQuerySource::InMemory),
				FindAssetExact(Path, EAssetQuerySource::OnDisk)});
	};
	struct FSubscription
	{
		FAssetUpdatedEvent& Event;
		FDelegateHandle Handle;
		~FSubscription() { Event.Remove(Handle); }
	};
	auto& UpdateEvent = OnAssetUpdated();
	auto& DiskEvent = OnAssetUpdatedOnDisk();
	FSubscription Updates{UpdateEvent, UpdateEvent.AddLambda([&](const FAssetData& Data) { Observe(Data, Updated); })};
	FSubscription Scans{DiskEvent, DiskEvent.AddLambda([&](const FAssetData& Data) { Observe(Data, Rescanned); })};
	auto Check = [](const FObservation& Event, const FAssetData& Payload, const FAssetData& Live, const FAssetData& Saved) {
		EXPECT_EQ(Event.Payload, Payload);
		ASSERT_TRUE(Event.Merged);
		ASSERT_TRUE(Event.Resident);
		ASSERT_TRUE(Event.Disk);
		EXPECT_EQ(*Event.Merged.Asset, Live);
		EXPECT_EQ(*Event.Resident.Asset, Live);
		EXPECT_EQ(*Event.Disk.Asset, Saved);
	};

	// Force a header read even though the catalog and resident row already agree.
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FlushAssetQueryChanges());
	EXPECT_TRUE(Updated.empty());
	ASSERT_EQ(Rescanned.size(), 1u);
	Check(Rescanned.front(), *Disk.Asset, *Original.Asset, *Disk.Asset);
	Rescanned.clear();

	Alias->SetDestinationObject(nullptr);
	ASSERT_TRUE(FlushAssetQueryChanges());
	auto Edited = *Original.Asset;
	Edited.RedirectDestination = {};
	ASSERT_EQ(Updated.size(), 1u);
	Check(Updated.front(), Edited, Edited, *Disk.Asset);
	EXPECT_TRUE(Rescanned.empty());
	Updated.clear();

	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FlushAssetQueryChanges());
	EXPECT_TRUE(Updated.empty());
	ASSERT_EQ(Rescanned.size(), 1u);
	Check(Rescanned.front(), *Disk.Asset, Edited, *Disk.Asset);
	Rescanned.clear();

	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::Incremental));
	ASSERT_TRUE(FlushAssetQueryChanges());
	EXPECT_TRUE(Updated.empty());
	EXPECT_TRUE(Rescanned.empty());
}

TEST_F(FAsyncAssetLoadTests, LoadAuditScopesRestoreOuterCollectorAfterExceptions)
{
	using namespace Durin;
	const auto Path = SaveAsset("ScopedLoadAudit");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	FAssetLoadAudit Outer, Inner;
	Outer.Mutations.push_back({.HandlerId = "stale"});
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		ReportAssetLoadMutation(&Object, "Outer.Before", "Before nested audit");
		try
		{
			FScopedAssetLoadAudit Nested(Inner);
			ReportAssetLoadMutation(&Object, "Inner", "Nested audit");
			throw std::runtime_error("Unwind the nested collector.");
		}
		catch (const std::runtime_error&) {}
		ReportAssetLoadMutation(&Object, "Outer.After", "After nested audit");
	};
	FAssetLoadReport Summary;
	{
		FScopedAssetLoadAudit Scope(Outer);
		EXPECT_TRUE(Outer.Mutations.empty());
		ASSERT_TRUE(LoadPackage(Path, &Summary));
	}
	EXPECT_EQ(Summary.NonUpgradeMutationCount, 3u);
	ASSERT_EQ(Outer.Mutations.size(), 2u);
	EXPECT_EQ(Outer.Mutations[0].HandlerId, "Outer.Before");
	EXPECT_EQ(Outer.Mutations[1].HandlerId, "Outer.After");
	ASSERT_EQ(Inner.Mutations.size(), 1u);
	EXPECT_EQ(Inner.Mutations[0].HandlerId, "Inner");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	GAuthoredPostLoadProbe = [](DObject& Object) {
		ReportAssetLoadMutation(&Object, "Unobserved", "No active audit");
	};
	ASSERT_TRUE(LoadPackage(Path, &Summary));
	EXPECT_EQ(Summary.NonUpgradeMutationCount, 1u);
	EXPECT_EQ(Outer.Mutations.size(), 2u);
	EXPECT_EQ(Inner.Mutations.size(), 1u);
}

TEST_F(FAsyncAssetLoadTests, QueuedLoadsDoNotRetainAnAuditCollector)
{
	using namespace Durin;
	const auto Path = SaveAsset("QueuedLoadAudit");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	bool bPostLoadCalled = false;
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		bPostLoadCalled = true;
		ReportAssetLoadMutation(&Object, "Async.PostLoad", "Deferred operation");
	};
	FAssetLoadAudit Audit;
	std::shared_ptr<FStreamableHandle> Handle;
	{
		FScopedAssetLoadAudit Scope(Audit);
		Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
		EXPECT_FALSE(Handle->IsComplete());
	}
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	ASSERT_FALSE(Handle->HasError());
	EXPECT_TRUE(bPostLoadCalled);
	EXPECT_TRUE(Audit.Mutations.empty());
}

TEST_F(FAsyncAssetLoadTests, ReusedLoadSummariesResetOnResidentHitsAndFailures)
{
	std::optional<Durin::UnifiedError::FError> FailedError;
	using namespace Durin;
	const auto Path = SaveAsset("ReusedLoadSummary");
	FAssetLoadReport Summary;
	Summary.PackageFileReadCount = 99;
	Summary.NonUpgradeMutationCount = 99;
	Summary.CanonicalizedIdentityCount = 99;
	ASSERT_TRUE(LoadPackage(Path, &Summary));
	EXPECT_EQ(Summary.RequestedPath, Path);
	EXPECT_EQ(Summary.PackageFileReadCount, 0u);
	EXPECT_EQ(Summary.NonUpgradeMutationCount, 0u);
	EXPECT_EQ(Summary.CanonicalizedIdentityCount, 0u);
	Summary.DeprecatedFieldRouteCount = 99;
	FPackagePath Missing;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MissingLoadSummary", Missing));
	const auto Failed = LoadPackage(Missing, &Summary, &FailedError);
	ASSERT_FALSE(Failed);
	ASSERT_TRUE(FailedError);
	EXPECT_TRUE(FailedError->Is(AssetLoadErrors::NotFound));
	EXPECT_EQ(Summary.RequestedPath, Missing);
	EXPECT_EQ(Summary.DeprecatedFieldRouteCount, 0u);
}

TEST_F(FAsyncAssetLoadTests, ColdObjectAndPackageRequestsSharePublicationAndRetainObjects)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncCold");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	const auto Before = GPackageAssetPostLoadCount;
	uint32 Callbacks = 0;
	const auto OwnerThread = std::this_thread::get_id();
	auto Object = GetStreamableManager().RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path),
		[&](const FStreamableHandle& Handle) {
			EXPECT_EQ(std::this_thread::get_id(), OwnerThread);
			EXPECT_FALSE(Handle.HasError());
			// Completion delivery must not retain the worker's file read lease.
			EXPECT_TRUE(SavePackage(Handle.GetLoadedPackage()));
			++Callbacks;
		}, DPackageAssetForTest::StaticClass());
	auto Package = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ++Callbacks; });
	EXPECT_FALSE(Object->IsComplete());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	ProcessAsyncLoading();
	EXPECT_EQ(GPackageAssetPostLoadCount, Before);
	ASSERT_TRUE(PumpUntil([&] { return Callbacks == 2; }));
	ASSERT_FALSE(Object->HasError()) << (Object->GetError() ? Object->GetError()->ToString() : std::string{});
	EXPECT_EQ(GPackageAssetPostLoadCount, Before + 1);
	EXPECT_EQ(Object->GetLoadedPackage(), Package->GetLoadedPackage());
	EXPECT_EQ(static_cast<DPackageAssetForTest*>(Object->GetLoadedAsset())->Value, 42);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	EXPECT_FALSE(UnloadPackage(Path));
	Object.reset(); Package.reset();
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST_F(FAsyncAssetLoadTests, RuntimeBareLoadsAndSoftReferencesDoNotCreateResidencyOwners)
{
	using namespace Durin;
	const auto Path = SaveAsset("RuntimeObservedAsset");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	auto* Asset = LoadObject<DPackageAssetForTest>(ObjectPath);
	ASSERT_NE(Asset, nullptr);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	EXPECT_FALSE(Asset->GetPackage()->HasAnyObjectFlags(EObjectFlags::Standalone));
	TSoftObjectPtr<DPackageAssetForTest> Soft(ObjectPath);
	EXPECT_EQ(Soft.Get(), Asset);
	TWeakObjectPtr<DPackage> Package(Asset->GetPackage());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(Package.IsValid());
	EXPECT_EQ(Soft.Get(), nullptr);
	EXPECT_TRUE(Soft.IsPending());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, DirtyRuntimeAssetsRequireAnOwnerAcrossGarbageCollection)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DirtyRuntimeAsset", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->GetPackage()->MarkDirty();
	TWeakObjectPtr<DObject> Weak(Asset);
	CollectGarbage(EObjectFlags::NoFlags);
	EXPECT_FALSE(Weak.IsValid());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, RestoresFlagsPerExportBeforeEditorCollection)
{
	using namespace Durin;
	const auto Path = SaveAsset("ExportFlags");
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Root = Package->GetTopLevelAssets().front();
	Root->SetFlags(EObjectFlags::Transactional);
	auto* Child = NewObject<DPackageAssetForTest>(Root, "Nested", EObjectFlags::Standalone);
	auto* Sibling = NewObject<DPackageAssetForTest>(Package, "Sibling", EObjectFlags::Public);
	ASSERT_NE(Child, nullptr);
	ASSERT_NE(Sibling, nullptr);
	Cast<DPackageAssetForTest>(Root)->ExternalReference = Child;
	ASSERT_TRUE(SavePackage(Package));
	EXPECT_FALSE(Root->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_FALSE(Sibling->HasAnyObjectFlags(EObjectFlags::Standalone));
	ASSERT_TRUE(UnloadPackage(Path));

	auto Handle = GetStreamableManager().RequestSyncLoad(FSoftObjectPath(Path));
	Package = Handle->GetLoadedPackage();
	ASSERT_NE(Package, nullptr);
	auto* LoadedRoot = Cast<DPackageAssetForTest>(Package->FindTopLevelAsset(FName("ExportFlags")));
	ASSERT_NE(LoadedRoot, nullptr);
	ASSERT_NE(LoadedRoot->ExternalReference.Get(), nullptr);
	EXPECT_TRUE(LoadedRoot->ExternalReference->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_TRUE(LoadedRoot->HasAnyObjectFlags(EObjectFlags::Transactional));
	EXPECT_FALSE(LoadedRoot->HasAnyObjectFlags(EObjectFlags::Standalone));
	Sibling = Cast<DPackageAssetForTest>(Package->FindTopLevelAsset(FName("Sibling")));
	ASSERT_NE(Sibling, nullptr);
	EXPECT_FALSE(Sibling->HasAnyObjectFlags(EObjectFlags::Standalone));
	TWeakObjectPtr<DObject> WeakSibling(Sibling), WeakRoot(LoadedRoot);
	Handle->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_TRUE(WeakRoot.IsValid());
	EXPECT_FALSE(WeakSibling.IsValid());
	ASSERT_TRUE(UnloadPackage(Path));
	EXPECT_FALSE(WeakRoot.IsValid());
}

#if DURIN_WITH_EDITOR
TEST_F(FAsyncAssetLoadTests, EditorUnloadCanPreserveOrResetTransactionRetention)
{
	using namespace Durin;
	TStrongObjectPtr<DEditorEngine> Editor(NewObject<DEditorEngine>());
	FScopedEditorTransactionContext Context(Editor.Get());
	const auto Path = SaveAsset("UnloadHistory");
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Asset = Cast<DPackageAssetForTest>(Package->GetTopLevelAssets().front());
	ASSERT_NE(Asset, nullptr);
	Asset->SetFlags(EObjectFlags::Transactional);
	auto* Transactions = Editor->GetTransactor();
	ASSERT_GE(Transactions->Begin("Test", "Retain package"), 0);
	ASSERT_TRUE(Asset->Modify());
	++Asset->Value;
	Transactions->End();
	ASSERT_GT(Transactions->GetQueueLength(), 0u);
	DPackageTools::FUnloadPackageParams Params(std::span{&Package, 1});
	Params.bUnloadDirtyPackages = true;
	Params.bResetTransBuffer = false;
	EXPECT_FALSE(DPackageTools::UnloadPackages(Params));
	EXPECT_GT(Transactions->GetQueueLength(), 0u);
	EXPECT_NE(Params.OutErrorMessage.find("referenced"), std::string::npos);
	Params.bResetTransBuffer = true;
	EXPECT_TRUE(DPackageTools::UnloadPackages(Params));
	EXPECT_EQ(Transactions->GetQueueLength(), 0u);
	EXPECT_TRUE(Params.OutErrorMessage.empty());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, EditorUnloadOptionsAndCollectionIdentities)
{
	using namespace Durin;
	const auto Path = SaveAsset("UnloadIdentity");
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	const TWeakObjectPtr<DPackage> Old(Package);
	DPackage* Input[] = {Package, Package, nullptr};
	Package->MarkDirty();
	DPackageTools::FUnloadPackageParams Params(Input);
	Params.bResetTransBuffer = false;
	EXPECT_FALSE(DPackageTools::UnloadPackages(Params));
	EXPECT_NE(Params.OutErrorMessage.find("unsaved"), std::string::npos);
	Params.bUnloadDirtyPackages = true;
	EXPECT_TRUE(DPackageTools::UnloadPackages(Params));
	EXPECT_TRUE(Params.OutErrorMessage.empty());
	EXPECT_FALSE(Old.IsValid());
	// A retired weak identity must not unload a newly loaded instance at the path.
	auto Handle = GetStreamableManager().RequestSyncLoad(FSoftObjectPath(Path));
	ASSERT_NE(Handle->GetLoadedPackage(), nullptr);
	const auto Stale = CollectPackageExports(std::array{Old});
	EXPECT_TRUE(Stale.Admission);
	EXPECT_EQ(Stale.CollectedCount, 0u);
	EXPECT_EQ(FindResidentPackage(Path), Handle->GetLoadedPackage());
	Handle->ReleaseHandle();
	const auto Current = TWeakObjectPtr<DPackage>(FindResidentPackage(Path));
	const auto Result = CollectPackageExports(std::array{Current, Current});
	EXPECT_TRUE(Result.Admission);
	EXPECT_EQ(Result.CollectedCount, 1u);
	EXPECT_TRUE(Result.ReferencedPackages.empty());
}

TEST_F(FAsyncAssetLoadTests, EditorUnloadDuringCollectionPreservesStandalone)
{
	using namespace Durin;
	const auto Path = SaveAsset("UnloadDuringGC");
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Asset = Package->GetTopLevelAssets().front();
	Asset->SetFlags(EObjectFlags::Standalone);
	std::string Errors;
	Private::CollectGarbageWithPostReachability(EObjectFlags::Standalone, true, [&] {
		EXPECT_FALSE(DPackageTools::UnloadPackages(std::span{&Package, 1}, Errors));
		const auto Blocked = CollectPackageExports(std::array{TWeakObjectPtr<DPackage>(Package)});
		EXPECT_FALSE(Blocked.Admission);
		EXPECT_EQ(Blocked.CollectedCount, 0u);
		EXPECT_NE(Errors.find("garbage collection"), std::string::npos);
		EXPECT_FALSE(UnloadPackage(Path));
		EXPECT_TRUE(Asset->HasAnyObjectFlags(EObjectFlags::Standalone));
	});
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_TRUE(DPackageTools::UnloadPackages(std::span{&Package, 1}, Errors));
	EXPECT_TRUE(Errors.empty());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, EditorBatchUnloadRestoresOnlySurvivingStandaloneExports)
{
	using namespace Durin;
	const auto Path = SaveAsset("EditorBatch");
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Kept = Package->GetTopLevelAssets().front();
	TStrongObjectPtr<DObject> Owner(Kept);
	Kept->SetFlags(EObjectFlags::Standalone);
	TWeakObjectPtr<DObject> Sibling(NewObject<DPackageAssetForTest>(Package, "Sibling", EObjectFlags::Standalone));
	const auto DirtyPath = SaveAsset("EditorDirty");
	auto* Dirty = FindResidentPackage(DirtyPath);
	ASSERT_NE(Dirty, nullptr);
	Dirty->MarkDirty();
	const auto FreePath = SaveAsset("EditorFree");
	DPackage* Packages[] = {Package, Dirty, FindResidentPackage(FreePath)};
	std::string Errors;
	EXPECT_TRUE(DPackageTools::UnloadPackages(Packages, Errors));
	EXPECT_NE(Errors.find(DirtyPath.ToString()), std::string::npos);
	EXPECT_NE(Errors.find(Path.ToString()), std::string::npos);
	EXPECT_EQ(FindResidentPackage(FreePath), nullptr);
	EXPECT_FALSE(Sibling.IsValid());
	EXPECT_TRUE(Kept->HasAnyObjectFlags(EObjectFlags::Standalone));
	ASSERT_EQ(FindResidentPackage(DirtyPath), Dirty);
	Dirty->GetTopLevelAssets().front()->SetFlags(EObjectFlags::Standalone);
	EXPECT_FALSE(DPackageTools::UnloadPackages(std::span{&Package, 1}, Errors));
	EXPECT_FALSE(Errors.empty());
	EXPECT_FALSE(DPackageTools::UnloadPackages({}, Errors));
	EXPECT_TRUE(Errors.empty());
	Owner.Reset();
	DPackage* Remaining[] = {Package, Dirty};
	EXPECT_TRUE(DPackageTools::UnloadPackages(Remaining, Errors, true));
	EXPECT_TRUE(Errors.empty());
}
#endif

TEST_F(FAsyncAssetLoadTests, FailedRuntimeUnloadDoesNotConvertNativeOwnershipIntoAPermanentPin)
{
	using namespace Durin;
	const auto Path = SaveAsset("NoRepinAfterUnload");
	TStrongObjectPtr<DObject> Owner(LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Path)));
	ASSERT_TRUE(Owner);
	TWeakObjectPtr<DPackage> Package(Owner->GetPackage());
	EXPECT_FALSE(UnloadPackage(Path));
	ASSERT_TRUE(Package.IsValid());
	EXPECT_FALSE(Package.Get()->HasAnyObjectFlags(EObjectFlags::Standalone));
	Owner.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(Package.IsValid());
}

TEST_F(FAsyncAssetLoadTests, UnsavedExportsCanDisappearBeforeFirstOrSubsequentSave)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UnsavedSibling", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(Package, nullptr);
	Package->MarkAsNewlyCreated();
	TStrongObjectPtr<DObject> Owner(NewObject<DPackageAssetForTest>(Package, "Kept"));
	for (const char* Name : {"BeforeFirstSave", "AfterFirstSave"})
	{
		TWeakObjectPtr<DObject> Sibling(NewObject<DPackageAssetForTest>(Package, Name));
		CollectGarbage(EObjectFlags::NoFlags);
		EXPECT_FALSE(Sibling.IsValid());
		ASSERT_TRUE(Package->IsFullyLoaded());
		ASSERT_TRUE(SavePackage(Package));
	}
}

TEST_F(FAsyncAssetLoadTests, PartialReloadRequiresOriginalMainAndBulkImages)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PartialReloadImages", Path));
	auto* Package = CreatePackage(Path);
	auto* Kept = NewObject<DPackageAssetForTest>(Package, "Kept", EObjectFlags::Public);
	auto* Bulk = NewObject<DBulkPackageAssetForTest>(Package, "Bulk", EObjectFlags::Public);
	ASSERT_TRUE(Bulk->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x31})));
	Kept->Value = 77;
	ASSERT_TRUE(SavePackage(Package));
	const std::filesystem::path File = FindPackageExact(Path)->PhysicalPath;
	auto Earlier = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Earlier);
	Kept->Value = 88;
	Package->MarkDirty();
	ASSERT_TRUE(SavePackage(Package));
	auto Current = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Current);
	ASSERT_NE(*Current, *Earlier);
	ASSERT_EQ(Current->size(), Earlier->size());
	auto BulkFile = File;
	BulkFile.replace_extension(".dbulk");
	auto OriginalBulk = FFileHelper::LoadFileToArray(BulkFile);
	ASSERT_TRUE(OriginalBulk);
	ASSERT_FALSE(OriginalBulk->empty());
	TStrongObjectPtr<DObject> Owner(Kept);
	CollectGarbage(EObjectFlags::NoFlags);
	Kept->Value = 99;
	Package->MarkDirty();

	auto CheckRejected = [&] {
		std::optional<Durin::UnifiedError::FError> ResultError;
		const auto Result = LoadPackage(Path, nullptr, &ResultError);
		ASSERT_FALSE(Result);
		ASSERT_TRUE(ResultError);
		EXPECT_TRUE(ResultError->Is(AssetLoadErrors::StaleData));
		EXPECT_FALSE(Package->IsFullyLoaded());
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_EQ(Package->FindTopLevelAsset(FName("Bulk")), nullptr);
		EXPECT_EQ(Package->FindTopLevelAsset(FName("Kept")), Kept);
		EXPECT_EQ(Kept->Value, 99);
	};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Earlier, File));
	CheckRejected();
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Current, File));
	auto ChangedBulk = *OriginalBulk;
	ChangedBulk.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(ChangedBulk, BulkFile));
	CheckRejected();
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*OriginalBulk, BulkFile));
	ASSERT_EQ(LoadPackage(Path), Package);
	EXPECT_NE(Package->FindTopLevelAsset(FName("Bulk")), nullptr);
	EXPECT_EQ(Kept->Value, 99);
}

TEST_F(FAsyncAssetLoadTests, NativeExportOwnersRetainOnlyTheirExportAndOuter)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MultiExportOwners", Path));
	DPackage* Package = CreatePackage(Path);
	ASSERT_NE(Package, nullptr);
	Package->MarkAsNewlyCreated();
	auto* First = NewObject<DPackageAssetForTest>(Package, "First", EObjectFlags::Public);
	auto* Second = NewObject<DPackageAssetForTest>(Package, "Second", EObjectFlags::Public);
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	ASSERT_TRUE(SavePackage(Package));
	TStrongObjectPtr<DObject> FirstOwner(First), SecondOwner(Second);
	TWeakObjectPtr<DObject> WeakFirst(First), WeakSecond(Second);
	FirstOwner.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(WeakFirst.IsValid());
	EXPECT_EQ(Package->FindTopLevelAsset(FName("First")), nullptr);
	EXPECT_TRUE(WeakSecond.IsValid());
	Second->Value = 42;
	Package->MarkDirty();
	{
		const auto Report = SavePackageDetailed(Package);
		EXPECT_FALSE(Report);
		EXPECT_TRUE(Report.Error && Report.Error->Is(AssetLoadErrors::InUse));
	}
	auto Reload = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Reload->IsComplete(); }));
	ASSERT_EQ(Reload->GetLoadedPackage(), Package) << (Reload->GetError() ? Reload->GetError()->ToString() : std::string{});
	EXPECT_TRUE(Package->IsDirty());
	Reload->ReleaseHandle();
	ASSERT_NE(Package->FindTopLevelAsset(FName("First")), nullptr);
	EXPECT_EQ(Package->FindTopLevelAsset(FName("Second")), Second);
	EXPECT_EQ(Second->Value, 42);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_FALSE(Package->HasAnyObjectFlags(EObjectFlags::Standalone));
	SecondOwner.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(WeakFirst.IsValid());
	EXPECT_FALSE(WeakSecond.IsValid());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST(FSavePackageResultTests, EmptyMessageIsFailureAndCopiedContextRemainsIndependent)
{
	using namespace Durin;
	FSavePackageResult Failure{.Error = UnifiedError::FError{{"TestWriter", "Rejected"}},
		.Effect = ESavePackageEffect::ContentUncertain};
	EXPECT_FALSE(Failure);
	ASSERT_TRUE(Failure.Error);
	EXPECT_TRUE(Failure.Error->GetMessage().empty());
	EXPECT_TRUE(Failure.Error->Is({"TestWriter", "Rejected"}));
	auto Copy = Failure;
	Copy.Error->PushContext("package", "/Game/Owned");
	EXPECT_TRUE(Failure.Error->GetContexts().empty());
	EXPECT_EQ(Copy.Error->GetContexts().front().Value, "/Game/Owned");
	EXPECT_EQ(Copy.Effect, ESavePackageEffect::ContentUncertain);
}

TEST_F(FAsyncAssetLoadTests, ReconcileRemovesOnlyConfirmedMissingPackages)
{
	using namespace Durin;
	const std::array Paths{SaveAsset("ReconcileMissing"), SaveAsset("ReconcileOccupied")};
	const auto Root = Testing::GetTestWorkDirectory() / "Assets";
	const auto Occupied = Root / "ReconcileOccupied.dasset";
	ASSERT_TRUE(std::filesystem::remove(Root / "ReconcileMissing.dasset"));
	ASSERT_TRUE(std::filesystem::remove(Occupied));
	ASSERT_TRUE(std::filesystem::create_directory(Occupied));
	FenceAssetRegistryProjection(Paths);
	const auto Before = CaptureAssetRegistryPublication();
	EXPECT_FALSE(RefreshSavedPackages(Paths));
	const auto After = CaptureAssetRegistryPublication();
	EXPECT_EQ(After.ExpectedRevision, Before.ExpectedRevision);
	for (const auto& Path : Paths)
	{
		EXPECT_TRUE(After.Assets.contains(Path));
		EXPECT_TRUE(IsAssetRegistryProjectionFenced(Path));
	}
	ASSERT_TRUE(std::filesystem::remove(Occupied));
	ASSERT_TRUE(RefreshSavedPackages(Paths));
	const auto Removed = CaptureAssetRegistryPublication();
	for (const auto& Path : Paths)
	{
		EXPECT_FALSE(Removed.Assets.contains(Path));
		EXPECT_FALSE(IsAssetRegistryProjectionFenced(Path));
	}
	FenceAssetRegistryProjection(Paths);
	ASSERT_TRUE(RefreshSavedPackages(Paths));
	for (const auto& Path : Paths) EXPECT_FALSE(IsAssetRegistryProjectionFenced(Path));
}

TEST_F(FAsyncAssetLoadTests, BooleanAndDetailedSaveAgreeOnSuccessAndFailure)
{
	using namespace Durin;
	const auto Path = SaveAsset("BooleanSaveReport");
	auto* Package = LoadPackage(Path);
	ASSERT_NE(Package, nullptr);
	EXPECT_TRUE(SavePackage(Package));
	const auto Saved = SavePackageDetailed(Package);
	ASSERT_TRUE(Saved);
	EXPECT_TRUE(IsPackageSaveCommitted(Saved));
	EXPECT_EQ(Saved.Effect, ESavePackageEffect::None);

	EXPECT_FALSE(SavePackage(nullptr));
	const auto Rejected = SavePackageDetailed(nullptr);
	ASSERT_TRUE(Rejected.Error);
	EXPECT_TRUE(Rejected.Error->Is(AssetWriteErrors::InvalidData));
	EXPECT_FALSE(IsPackageSaveCommitted(Rejected));
	EXPECT_EQ(Rejected.Effect, ESavePackageEffect::None);
}

TEST_F(FAsyncAssetLoadTests, InvalidTopLevelObjectLoadsResetOutputsAndReportInvalidPath)
{
	using namespace Durin;
	const auto PackagePath = SaveAsset("InvalidTopLevelLoad");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(PackagePath));
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(PackagePath);
	const FSoftObjectPath PackageIdentity(PackagePath);
	for (const auto& InvalidPath : std::array{FTopLevelAssetPath{}, PackageIdentity.GetAssetPath()})
	{
		SCOPED_TRACE(InvalidPath.GetPackagePath().ToString());
		FAssetLoadReport Report{
			.RequestedPath = PackagePath, .FinalPath = PackagePath, .PackagePath = PackagePath,
			.CatalogRevision = 123, .RedirectChain = {PackagePath}, .PackageFileReadCount = 1,
			.RequestedObjectPath = ObjectPath, .ResolvedObjectPath = ObjectPath, .ObjectRedirectChain = {ObjectPath}};
		std::optional<UnifiedError::FError> Error{std::in_place, AssetLoadErrors::NotFound, "Previous error"};
		Error->PushContext("previous asset", ObjectPath.ToString());

		EXPECT_EQ(LoadObject<DObject>(InvalidPath, &Report, &Error), nullptr);
		ASSERT_TRUE(Error);
		EXPECT_TRUE(Error->Is(AssetLoadErrors::InvalidPath));
		EXPECT_EQ(Error->GetMessage(), "A top-level asset load requires a valid exact asset path.");
		EXPECT_TRUE(Error->GetContexts().empty());
		EXPECT_FALSE(Report.RequestedPath.IsValid());
		EXPECT_FALSE(Report.FinalPath.IsValid());
		EXPECT_FALSE(Report.PackagePath.IsValid());
		EXPECT_EQ(Report.CatalogRevision, 0u);
		EXPECT_TRUE(Report.RedirectChain.empty());
		EXPECT_EQ(Report.PackageFileReadCount, 0u);
		EXPECT_FALSE(Report.RequestedObjectPath.IsValid());
		EXPECT_FALSE(Report.ResolvedObjectPath.IsValid());
		EXPECT_TRUE(Report.ObjectRedirectChain.empty());
		EXPECT_EQ(FindResidentPackage(PackagePath), nullptr);
	}
}

TEST_F(FAsyncAssetLoadTests, PointerLoadsResetReportsAndExposeOptionalDiagnostics)
{
	std::optional<Durin::UnifiedError::FError> WrongTypeError;
	using namespace Durin;
	const auto Path = SaveAsset("PointerLoadContract");
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	FAssetLoadReport Report;
	Report.PackageFileReadCount = 123;
	auto* Object = LoadObject<DPackageAssetForTest>(ObjectPath, &Report);
	ASSERT_NE(Object, nullptr);
	EXPECT_EQ(Object->Value, 42);
	EXPECT_EQ(Report.PackageFileReadCount, 0u);
	EXPECT_EQ(Report.RequestedObjectPath, ObjectPath);
	EXPECT_EQ(Report.ResolvedObjectPath, ObjectPath);
	EXPECT_EQ(LoadPackage(Path, &Report), Object->GetPackage());
	EXPECT_FALSE(Report.RequestedObjectPath.IsValid());
	EXPECT_EQ(Report.RequestedPath, Path);

	EXPECT_EQ(LoadObject<DPackage>(ObjectPath, &Report), nullptr);
	const auto WrongType = LoadObject<DPackage>(ObjectPath, nullptr, &WrongTypeError);
	ASSERT_FALSE(WrongType);
	ASSERT_TRUE(WrongTypeError);
	EXPECT_TRUE(WrongTypeError->Is(AssetLoadErrors::TypeMismatch));
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(ObjectPath), Object);
	EXPECT_EQ(LoadObject<DObject>(FSoftObjectPath{}, &Report), nullptr);
	EXPECT_FALSE(Report.ResolvedObjectPath.IsValid());
	EXPECT_EQ(LoadObject<DObject>(FTopLevelAssetPath{}, &Report), nullptr);
	EXPECT_EQ(LoadPackage(FPackagePath{}, &Report), nullptr);
	EXPECT_FALSE(Report.RequestedPath.IsValid());

	FSoftObjectPath Missing;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/TestAssets/PointerLoadMissing.Missing", Missing));
	EXPECT_EQ(LoadObject<DObject>(Missing, &Report), nullptr);
	EXPECT_EQ(Report.RequestedObjectPath, Missing);
}

TEST_F(FAsyncAssetLoadTests, ObjectLoadsWarnByDefaultAndHonorWarningFlags)
{
	using namespace Durin;
	auto& Logger = FLogger::Get();
	FLogSettings Settings;
	Settings.LogDirectory = (Testing::GetTestWorkDirectory() / "ObjectLoadWarningLogs").generic_string();
	ASSERT_TRUE(Logger.Initialize(Settings));
	struct FScopedLoggerShutdown
	{
		~FScopedLoggerShutdown() { FLogger::Get().Shutdown(); }
	} LoggerShutdown;

	const auto Path = SaveAsset("ObjectLoadWarnings");
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	Logger.Flush();
	const auto Cursor = Logger.ReadRecords(0, 1).NewestAvailableSequence + 1;
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath), nullptr);
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath, EObjectLoadFlags::NoWarn), nullptr);
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath.GetAssetPath(), EObjectLoadFlags::Quiet), nullptr);
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath, nullptr, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::TypeMismatch));
	EXPECT_NE(LoadObject<DPackageAssetForTest>(ObjectPath.GetAssetPath()), nullptr);

	Logger.Flush();
	auto Records = Logger.ReadRecords(Cursor).Records;
	std::erase_if(Records, [](const auto& Record) {
		return Record.GetCategory() != "AssetSystem" || Record.Level != ELogLevel::Warn
			|| !Record.Message.starts_with("Object load failed:");
	});
	ASSERT_EQ(Records.size(), 1u);
	EXPECT_TRUE(Records.front().Message.contains(ObjectPath.ToString()));
}

TEST_F(FAsyncAssetLoadTests, SyncAndAsyncObjectFailuresPreserveTheSameRequestContext)
{
	using namespace Durin;
	const auto Path = SaveAsset("SharedLoadDiagnostics");
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	std::optional<Durin::UnifiedError::FError> Error;
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath, nullptr, &Error), nullptr);
	ASSERT_TRUE(Error);
	FStreamableManager Manager;
	const auto Sync = Manager.RequestSyncLoad(ObjectPath, DPackage::StaticClass());
	const auto Async = Manager.RequestAsyncLoad(ObjectPath, {}, DPackage::StaticClass());
	ASSERT_TRUE(PumpUntil([&] { return Async->IsComplete(); }));
	for (const auto& Handle : {Sync, Async})
	{
		ASSERT_TRUE(Handle->GetError());
		const auto& Failure = *Handle->GetError();
		EXPECT_TRUE(Failure.Is(AssetLoadErrors::TypeMismatch));
		EXPECT_EQ(Failure.GetMessage(), Error->GetMessage());
		EXPECT_EQ(Failure.GetMessage().find(ObjectPath.ToString()), std::string::npos);
		const auto Contexts = Failure.GetContexts();
		ASSERT_EQ(Contexts.size(), Error->GetContexts().size());
		ASSERT_FALSE(Contexts.empty());
		EXPECT_EQ(Contexts.back().Key, "requested object");
		EXPECT_EQ(Contexts.back().Value, ObjectPath.ToString());
	}
	EXPECT_NE(LoadObject<DPackageAssetForTest>(ObjectPath, nullptr, &Error), nullptr);
	EXPECT_FALSE(Error);
}

TEST_F(FAsyncAssetLoadTests, DetailedFailureIdentifiesMissingDependencyWithoutParsingText)
{
	using namespace Durin;
	const auto RootPath = SaveAsset("DetailedDependencyRoot");
	const auto DependencyPath = SaveAsset("DetailedDependencyMissing");
	auto* Root = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(RootPath));
	ASSERT_NE(Root, nullptr);
	Root->ExternalReference = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(DependencyPath));
	ASSERT_NE(Root->ExternalReference, nullptr);
	ASSERT_TRUE(SavePackage(Root->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RootPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	const auto Entry = FindPackageExact(DependencyPath);
	ASSERT_TRUE(Entry);
	ASSERT_TRUE(std::filesystem::remove(Entry->PhysicalPath));
	FAssetLoadReport Report;
	std::optional<UnifiedError::FError> Error;
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(RootPath);
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(ObjectPath, &Report, &Error), nullptr);
	EXPECT_EQ(Report.RequestedObjectPath, ObjectPath);
	EXPECT_EQ(Report.ResolvedObjectPath, ObjectPath);
	EXPECT_EQ(Report.FinalPath, RootPath);
	EXPECT_EQ(Report.CatalogRevision, GetAssetCatalogRevision());
	FStreamableManager Manager;
	const auto Async = Manager.RequestAsyncLoad(ObjectPath);
	ASSERT_TRUE(PumpUntil([&] { return Async->IsComplete(); }));
	for (const auto* Failure : {&std::as_const(Error), &Async->GetError()})
	{
		ASSERT_TRUE(*Failure);
		EXPECT_TRUE((*Failure)->Is(AssetLoadErrors::NotFound));
		const auto Contexts = (*Failure)->GetContexts();
		EXPECT_TRUE(std::ranges::any_of(Contexts, [&](const auto& Context) {
			return Context.Key == "dependency package" && Context.Value == DependencyPath.ToString();
		}));
		EXPECT_TRUE(std::ranges::any_of(Contexts, [&](const auto& Context) {
			return Context.Key == "file" && Context.Value == Entry->PhysicalPath;
		}));
	}
	EXPECT_EQ(FindResidentPackage(RootPath), nullptr);
}

TEST_F(FAsyncAssetLoadTests, BatchPreservesSlotsDuplicatesAndPartialSuccess)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = SaveAsset("BatchSlots");
	const auto Target = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	FSoftObjectPath Missing;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/TestAssets/BatchMissing.Missing", Missing));
	const uint64 Before = GPackageAssetPostLoadCount;
	uint32 Callbacks = 0;
	FStreamableAsyncLoadParams Params;
	Params.TargetsToStream = {Target, Missing, Target, {}};
	Params.DebugName = "MixedBatch";
	Params.bManageActiveHandle = true;
	Params.OnComplete = [&](FStreamableHandle& Handle) {
		++Callbacks;
		EXPECT_TRUE(Handle.HasLoadCompleted());
		EXPECT_TRUE(Handle.IsActive());
		EXPECT_TRUE(Handle.HasError());
		EXPECT_FALSE(Handle.WasCanceled());
	};
	auto Handle = Manager.RequestAsyncLoad(std::move(Params));
	EXPECT_FALSE(Handle->HasLoadCompleted());
	int32 LoadedCount = 0, RequestedCount = 0;
	Handle->GetLoadedCount(LoadedCount, RequestedCount);
	EXPECT_EQ(LoadedCount, 0);
	EXPECT_EQ(RequestedCount, 4);
	EXPECT_FLOAT_EQ(Handle->GetLoadProgress(), 0.0f);
	ASSERT_TRUE(PumpUntil([&] { return Callbacks == 1; }));
	EXPECT_EQ(Handle->GetDebugName(), "MixedBatch");
	EXPECT_TRUE(Handle->IsManaged());
	EXPECT_EQ(Handle->GetOwningManager(), &Manager);
	EXPECT_EQ(Handle->GetRequestedAssets(), (std::vector<FSoftObjectPath>{Target, Missing, Target, {}}));
	const auto Assets = Handle->GetLoadedAssets();
	ASSERT_EQ(Assets.size(), 4u);
	std::vector<DObject*> Appended{nullptr};
	Handle->GetLoadedAssets(Appended);
	EXPECT_EQ(Appended, (std::vector<DObject*>{nullptr, Assets[0], Assets[1], Assets[2], Assets[3]}));
	ASSERT_NE(Assets[0], nullptr);
	EXPECT_EQ(Assets[0], Assets[2]);
	EXPECT_EQ(Assets[1], nullptr);
	EXPECT_EQ(Assets[3], nullptr);
	EXPECT_EQ(GPackageAssetPostLoadCount, Before + 1);
	ASSERT_TRUE(Handle->GetError());
	EXPECT_TRUE(Handle->GetError()->Is(AssetLoadErrors::NotFound));
	EXPECT_TRUE(std::ranges::any_of(Handle->GetError()->GetContexts(), [&](const auto& Context) {
		return Context.Key == "requested object" && Context.Value == Missing.ToString();
	}));
	Handle->GetLoadedCount(LoadedCount, RequestedCount);
	EXPECT_EQ(LoadedCount, 4);
	EXPECT_EQ(RequestedCount, 4);
	EXPECT_FLOAT_EQ(Handle->GetProgress(), 1.0f);
	const auto Failure = Handle->GetError();
	Handle->ReleaseHandle();
	EXPECT_TRUE(Manager.GetActiveHandles().empty());
	EXPECT_FALSE(Handle->IsManaged());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	EXPECT_EQ(Handle->GetLoadedAssets(), (std::vector<DObject*>{nullptr, nullptr, nullptr, nullptr}));
	EXPECT_EQ(Handle->GetError(), Failure);

	auto Sync = Manager.RequestSyncLoad(std::array{Target, Missing, Target});
	ASSERT_TRUE(Sync->HasLoadCompleted());
	ASSERT_TRUE(Sync->HasError());
	const auto SyncAssets = Sync->GetLoadedAssets();
	ASSERT_EQ(SyncAssets.size(), 3u);
	ASSERT_NE(SyncAssets[0], nullptr);
	EXPECT_EQ(SyncAssets[1], nullptr);
	EXPECT_EQ(SyncAssets[2], SyncAssets[0]);
}

TEST_F(FAsyncAssetLoadTests, CombinedParentObservesBatchSlotsAsPackagesFinish)
{
	using namespace Durin;
	const auto FirstPath = SaveAsset("BatchColdFirst");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FirstPath));
	const auto SecondPath = SaveAsset("BatchResidentSecond");
	FStreamableManager Manager;
	auto Resident = Manager.RequestSyncLoad(FSoftObjectPath(SecondPath));
	ASSERT_NE(Resident->GetLoadedPackage(), nullptr);
	auto Batch = Manager.RequestAsyncLoad({.TargetsToStream = {
		Testing::MakePackageLeafAssetObjectPathForTests(FirstPath),
		Testing::MakePackageLeafAssetObjectPathForTests(SecondPath)}});
	auto Parent = Manager.CreateCombinedHandle(std::array{Batch});
	ProcessAsyncLoading(100.0, 1);
	EXPECT_FALSE(Batch->IsComplete());
	EXPECT_FLOAT_EQ(Parent->GetProgress(), 0.5f);
	const auto Partial = Parent->GetLoadedAssets();
	ASSERT_EQ(Partial.size(), 2u);
	EXPECT_EQ(Partial[0], nullptr);
	ASSERT_NE(Partial[1], nullptr);
	EXPECT_EQ(Batch->GetLoadedPackage(), Resident->GetLoadedPackage());
	Resident->ReleaseHandle();
	Batch->ReleaseHandle();
	ASSERT_TRUE(PumpUntil([&] { return Parent->IsComplete(); }));
	ASSERT_FALSE(Parent->HasError());
	EXPECT_FALSE(Batch->IsActive());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Parent->GetLoadedPackage(), FindResidentPackage(FirstPath));
	EXPECT_EQ(Parent->GetLoadedAssets()[1], Partial[1]);
}

TEST_F(FAsyncAssetLoadTests, CancelBatchLeavesOtherConsumerOnSharedRead)
{
	using namespace Durin;
	const auto Path = SaveAsset("BatchCanceledSharedRead");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto Target = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	FStreamableManager Manager;
	auto Batch = Manager.RequestAsyncLoad({.TargetsToStream = {Target, Target},
		.OnComplete = [](auto&) { ADD_FAILURE(); }});
	auto Peer = Manager.RequestAsyncLoad(Target);
	EXPECT_FALSE(Batch->HasLoadStarted());
	EXPECT_FALSE(Peer->HasLoadStarted());
	ProcessAsyncLoading(100.0, 100);
	ASSERT_TRUE(Batch->HasLoadStarted());
	ASSERT_FALSE(Batch->IsComplete());
	ASSERT_TRUE(Peer->HasLoadStarted());
	ASSERT_FALSE(Peer->IsComplete());
	Batch->CancelHandle();
	ASSERT_TRUE(PumpUntil([&] { return Peer->IsComplete(); }));
	EXPECT_TRUE(Batch->WasCanceled());
	EXPECT_FALSE(Batch->HasLoadCompleted());
	EXPECT_FALSE(Batch->HasError());
	EXPECT_NE(Peer->GetLoadedAsset(), nullptr);
}

TEST_F(FAsyncAssetLoadTests, FirstErrorPreservesOriginThroughNestedAggregation)
{
	using namespace Durin;
	constexpr Durin::UnifiedError::FErrorId Injected{"Tests", "EmptyDiagnostic"};
	FStreamableManager Manager;
	FPackagePath GoodPath, MissingPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UnifiedGood", GoodPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UnifiedMissing", MissingPath));
	auto* Package = CreatePackage(GoodPath);
	auto* Asset = NewObject<DPackageAssetForTest>(Package, "UnifiedGood", EObjectFlags::Public);
	ASSERT_TRUE(SavePackage(Package));
	const auto GoodTarget = MakeFormerMainObjectPath(GoodPath);
	const auto MissingTarget = MakeFormerMainObjectPath(MissingPath);
	auto Good = Manager.RequestSyncLoad(GoodTarget);
	ASSERT_TRUE(Good->HasLoadCompleted());
	EXPECT_FALSE(Good->HasLoadStarted());
	EXPECT_FALSE(Good->HasError());
	EXPECT_FALSE(Good->WasCanceled());
	ASSERT_EQ(Good->GetLoadedAsset(), Asset);
	bool bCallback = false;
	Durin::UnifiedError::FError Origin(Injected);
	Origin.PushContext("requested object", MissingTarget.ToString());
	auto Bad = FStreamableManager::CreateErrorHandle(Origin, {
		.TargetsToStream = {MissingTarget},
		.OnComplete = [&](FStreamableHandle&) { bCallback = true; },
		.DebugName = "Empty diagnostic"});
	ASSERT_TRUE(Bad->HasError());
	EXPECT_TRUE(Bad->WasCanceled());
	ASSERT_TRUE(Bad->GetError());
	EXPECT_TRUE(Bad->GetError()->GetMessage().empty());
	EXPECT_EQ(FindResidentPackage(MissingPath), nullptr);
	const std::array Children{Good, Bad};
	auto Parent = Manager.CreateCombinedHandle(Children);
	EXPECT_TRUE(Parent->HasError());
	EXPECT_FALSE(Parent->IsComplete());
	ASSERT_TRUE(PumpUntil([&] { return Parent->IsComplete(); }));
	ASSERT_TRUE(Parent->HasLoadCompleted());
	EXPECT_FALSE(Parent->WasCanceled());
	ASSERT_TRUE(Parent->GetError());
	EXPECT_TRUE(Parent->GetError()->Is(Injected));
	EXPECT_TRUE(Parent->GetError()->GetMessage().empty());
	EXPECT_EQ(Parent->GetLoadedAssets(), (std::vector<DObject*>{Asset, nullptr}));
	auto IdentityFailure = Manager.RequestSyncLoad(FSoftObjectPath(MissingPath));
	EXPECT_EQ(IdentityFailure->GetRequestedAssets(), (std::vector{FSoftObjectPath(MissingPath)}));
	ASSERT_TRUE(IdentityFailure->HasError());
	auto Nested = Manager.CreateCombinedHandle(std::array{IdentityFailure, Parent});
	Parent.reset();
	ASSERT_TRUE(PumpUntil([&] { return Nested->IsComplete(); }));
	ASSERT_TRUE(Nested->GetError());
	EXPECT_TRUE(Nested->GetError()->Is(AssetLoadErrors::NotFound));
	ASSERT_EQ(Nested->GetError()->GetContexts().size(), 1u);
	EXPECT_EQ(Nested->GetError()->GetContexts()[0].Key, "requested package");
	EXPECT_EQ(Nested->GetError()->GetContexts()[0].Value, MissingPath.ToString());
	int32 LoadedCount = 0, RequestedCount = 0;
	Nested->GetLoadedCount(LoadedCount, RequestedCount);
	EXPECT_EQ(LoadedCount, 3);
	EXPECT_EQ(RequestedCount, 3);
	auto IdentityParent = Manager.CreateCombinedHandle(std::array{Good, IdentityFailure});
	IdentityFailure.reset();
	ASSERT_TRUE(PumpUntil([&] { return IdentityParent->IsComplete(); }));
	ASSERT_TRUE(IdentityParent->HasLoadCompleted());
	EXPECT_FALSE(IdentityParent->WasCanceled());
	ASSERT_TRUE(IdentityParent->GetError());
	EXPECT_TRUE(IdentityParent->GetError()->Is(AssetLoadErrors::NotFound));
	EXPECT_EQ(IdentityParent->GetLoadedAssets(), (std::vector<DObject*>{Asset, nullptr}));
	auto NestedIdentity = Manager.CreateCombinedHandle(std::array{IdentityParent});
	IdentityParent.reset();
	ASSERT_TRUE(PumpUntil([&] { return NestedIdentity->HasLoadCompleted(); }));
	ASSERT_TRUE(NestedIdentity->GetError());
	EXPECT_TRUE(NestedIdentity->GetError()->Is(AssetLoadErrors::NotFound));
	EXPECT_TRUE(std::ranges::any_of(NestedIdentity->GetError()->GetContexts(), [&](const auto& Context) {
		return Context.Key == "requested package" && Context.Value == MissingPath.ToString();
	}));
	ProcessAsyncLoading();
	EXPECT_FALSE(bCallback);
}

TEST_F(FAsyncAssetLoadTests, CombinedHandleKeepsFirstReportedAsyncFailure)
{
	using namespace Durin;
	FPackagePath FirstPath, EarlierFailurePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MissingFirstInput", FirstPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MissingHigherPriority", EarlierFailurePath));
	const auto FirstTarget = MakeFormerMainObjectPath(FirstPath);
	const auto EarlierFailureTarget = MakeFormerMainObjectPath(EarlierFailurePath);
	FStreamableManager Manager;
	auto First = Manager.RequestAsyncLoad(FirstTarget);
	auto EarlierFailure = Manager.RequestAsyncLoad(EarlierFailureTarget, {}, nullptr, 10);
	auto Parent = Manager.CreateCombinedHandle(std::array{First, EarlierFailure});
	auto Outer = Manager.CreateCombinedHandle(std::array{Parent});

	ProcessAsyncLoading(100.0, 1);
	ASSERT_TRUE(EarlierFailure->HasError());
	EXPECT_FALSE(First->IsComplete());
	EXPECT_FALSE(Parent->IsComplete());
	EXPECT_FALSE(Outer->IsComplete());
	ASSERT_TRUE(Outer->GetError());
	ASSERT_EQ(Outer->GetError()->GetContexts().size(), 1u);
	EXPECT_EQ(Outer->GetError()->GetContexts().front().Value, EarlierFailureTarget.ToString());

	ASSERT_TRUE(PumpUntil([&] { return Outer->IsComplete(); }));
	EXPECT_TRUE(First->HasError());
	EXPECT_TRUE(Outer->HasLoadCompleted());
	EXPECT_FALSE(Outer->WasCanceled());
	ASSERT_TRUE(Outer->GetError());
	ASSERT_EQ(Outer->GetError()->GetContexts().size(), 1u);
	EXPECT_EQ(Outer->GetError()->GetContexts().front().Value, EarlierFailureTarget.ToString());
}

TEST(FPackageAssetTests, NullableLoadsResetDiagnosticsAndPreserveResidentObjectsOnTypeRejection)
{
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UnifiedPointer", Path));
	auto* Package = CreatePackage(Path);
	auto* Asset = NewObject<DPackageAssetForTest>(Package, "UnifiedPointer", EObjectFlags::Public);
	Asset->Value = 137;
	ASSERT_TRUE(SavePackage(Package));
	const auto Target = MakeFormerMainObjectPath(Path);
	std::optional<Durin::UnifiedError::FError> Error{std::in_place, AssetLoadErrors::NotFound};
	static_assert(std::is_same_v<decltype(LoadObject<DPackageAssetForTest>(Target)), DPackageAssetForTest*>);
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(Target, nullptr, &Error), Asset);
	EXPECT_FALSE(Error);
	EXPECT_EQ(LoadObject<DBulkPackageAssetForTest>(Target, nullptr, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::TypeMismatch));
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_EQ(Asset->Value, 137);
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(Target, nullptr, &Error), Asset);
	EXPECT_FALSE(Error);
}

TEST(FPackageAssetTests, DomainAdaptersKeepIoCancellationAndProjectionCausesWithoutWriteEffects)
{
	using namespace Durin;
	auto MakeReadFailure = [] {
		Durin::UnifiedError::FError Error(PackageReadErrors::IoError);
		Error.PushContext("file", "source.dasset");
		return std::expected<void, Durin::UnifiedError::FError>{std::unexpected(std::move(Error))};
	};
	const auto Cook = ToCookInputResult(MakeReadFailure());
	EXPECT_EQ(Cook.Status, ECookInputStatus::IoError);
	ASSERT_NE(Cook.GetError(), nullptr);
	EXPECT_TRUE(Cook.GetError()->Is(PackageReadErrors::IoError));
	ASSERT_EQ(Cook.GetError()->GetContexts().size(), 1u);
	EXPECT_EQ(Cook.GetError()->GetContexts()[0].Value, "source.dasset");
	const auto ReadFailure = MakeReadFailure();
	const FSavePackageResult Write{.Error = ReadFailure.error()};
	EXPECT_EQ(Write.Effect, ESavePackageEffect::None);
	ASSERT_TRUE(Write.Error);
	EXPECT_TRUE(Write.Error->Is(PackageReadErrors::IoError));
	EXPECT_EQ(Write.Error->GetContexts()[0].Value, "source.dasset");
	const std::expected<void, Durin::UnifiedError::FError> Cancelled = std::unexpected(Durin::UnifiedError::FError{AssetLoadErrors::Cancelled});
	EXPECT_EQ(ToCookInputResult(Cancelled).Status, ECookInputStatus::Cancelled);
	const std::expected<void, Durin::UnifiedError::FError> Pending = std::unexpected(Durin::UnifiedError::FError{AssetLoadErrors::ProjectionPending});
	const auto PendingCook = ToCookInputResult(Pending);
	EXPECT_EQ(PendingCook.Status, ECookInputStatus::ProjectionPending);
	ASSERT_NE(PendingCook.GetError(), nullptr);
	EXPECT_TRUE(PendingCook.GetError()->Is(AssetLoadErrors::ProjectionPending));
	const FSavePackageResult PendingWrite{.Error = Pending.error()};
	ASSERT_TRUE(PendingWrite.Error);
	EXPECT_TRUE(PendingWrite.Error->Is(AssetLoadErrors::ProjectionPending));
}

TEST_F(FAsyncAssetLoadTests, EmptyBatchesAreDeferredAndCancelDelegateRunsOnce)
{
	using namespace Durin;
	FStreamableManager Manager;
	uint32 Completions = 0, Cancellations = 0;
	FStreamableAsyncLoadParams Params;
	Params.OnComplete = [&](auto&) { ++Completions; };
	Params.OnCancel = [&](auto& Handle) { EXPECT_TRUE(Handle.WasCanceled()); ++Cancellations; };
	auto Canceled = Manager.RequestAsyncLoad(Params);
	EXPECT_FALSE(Canceled->IsComplete());
	Canceled->CancelHandle();
	Canceled->CancelHandle();
	EXPECT_EQ(Cancellations, 1u);
	EXPECT_FALSE(Canceled->HasLoadCompleted());
	EXPECT_FALSE(Canceled->HasError());
	EXPECT_FALSE(Canceled->IsActive());
	auto Empty = Manager.RequestAsyncLoad(Params);
	EXPECT_EQ(Completions, 0u);
	ASSERT_TRUE(PumpUntil([&] { return Completions == 1; }));
	EXPECT_TRUE(Empty->HasLoadCompleted());
	EXPECT_FALSE(Empty->HasError());
	EXPECT_TRUE(Empty->GetLoadedAssets().empty());
	auto Sync = Manager.RequestSyncLoad(std::span<const FSoftObjectPath>{});
	EXPECT_TRUE(Sync->HasLoadCompleted());
	EXPECT_FALSE(Sync->HasError());
	EXPECT_TRUE(Sync->GetRequestedAssets().empty());
}

TEST_F(FAsyncAssetLoadTests, ManagedRequestsOutliveCallerUntilExplicitRelease)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = SaveAsset("ManagedBatch");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Handle = Manager.RequestAsyncLoad({
		.TargetsToStream = {Testing::MakePackageLeafAssetObjectPathForTests(Path)},
		.bManageActiveHandle = true, .DebugName = "Managed"});
	ASSERT_TRUE(PumpUntil([&] { return Handle->HasLoadCompleted(); }));
	std::weak_ptr<FStreamableHandle> Weak = Handle;
	Handle.reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(Weak.expired());
	ASSERT_EQ(Manager.GetActiveHandles().size(), 1u);
	Manager.GetActiveHandles().front()->ReleaseHandle();
	EXPECT_TRUE(Weak.expired());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, FailedManagedRequestsRemainActiveUntilExplicitRelease)
{
	using namespace Durin;
	FStreamableManager Manager;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/AbsentManagedHandle", Path));
	auto Handle = Manager.RequestAsyncLoad({
		.TargetsToStream = {Testing::MakePackageLeafAssetObjectPathForTests(Path)},
		.bManageActiveHandle = true});
	ASSERT_TRUE(PumpUntil([&] { return Handle->HasLoadCompleted(); }));
	ASSERT_TRUE(Handle->HasError());
	EXPECT_TRUE(Handle->IsActive());
	EXPECT_TRUE(Handle->IsManaged());
	EXPECT_EQ(Handle->GetOwningManager(), &Manager);
	std::weak_ptr<FStreamableHandle> Weak = Handle;
	Handle.reset();
	ASSERT_EQ(Manager.GetActiveHandles().size(), 1u);
	EXPECT_FALSE(Weak.expired());
	Manager.GetActiveHandles().front()->ReleaseHandle();
	EXPECT_TRUE(Weak.expired());
	EXPECT_TRUE(Manager.GetActiveHandles().empty());
}

TEST_F(FAsyncAssetLoadTests, CombinedLoadCompletionDoesNotWaitForChildPublicDelegates)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = SaveAsset("CombinedDeferredDelegate");
	bool bChildDelegateDelivered = false;
	auto Child = Manager.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path),
		[&](FStreamableHandle&) { bChildDelegateDelivered = true; });
	const std::array Children{Child};
	auto Parent = Manager.CreateCombinedHandle(Children);
	ASSERT_TRUE(PumpUntil([&] { return Parent->HasLoadCompleted(); }));
	EXPECT_TRUE(Child->HasLoadCompleted());
	EXPECT_FALSE(bChildDelegateDelivered);
	ASSERT_NE(Parent->GetLoadedAsset(), nullptr);
	ASSERT_TRUE(PumpUntil([&] { return bChildDelegateDelivered; }));
}

TEST_F(FAsyncAssetLoadTests, QueuedChildDelegateSurvivesCombinedHandleDroppingChild)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = SaveAsset("CombinedDropsQueuedChild");
	uint32 ChildCallbacks = 0;
	auto Child = Manager.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path),
		[&](FStreamableHandle& Completed) {
			EXPECT_NE(Completed.GetLoadedAsset(), nullptr);
			++ChildCallbacks;
		});
	constexpr uint64 Frame = 250;
	ProcessAsyncLoadingForFrame(Frame, 100.0, 100);
	ASSERT_TRUE(Child->HasLoadCompleted());
	ASSERT_EQ(ChildCallbacks, 0u);
	const std::weak_ptr<FStreamableHandle> QueuedChild = Child;
	auto Parent = Manager.CreateCombinedHandle(std::array{Child});
	Child.reset();
	ProcessAsyncLoadingForFrame(Frame, 100.0, 100);
	ASSERT_TRUE(Parent->HasLoadCompleted());
	EXPECT_EQ(ChildCallbacks, 0u);
	EXPECT_FALSE(QueuedChild.expired());
	ProcessAsyncLoadingForFrame(Frame + 1, 100.0, 100);
	EXPECT_EQ(ChildCallbacks, 1u);
	EXPECT_TRUE(QueuedChild.expired());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_NE(Parent->GetLoadedAsset(), nullptr);
}

TEST_F(FAsyncAssetLoadTests, CombinedRequestRetainsCompletedChildBeforeFirstPump)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = SaveAsset("CombinedRetainsBeforePump");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto Child = Manager.RequestSyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Child->GetLoadedAsset(), nullptr);
	auto Parent = Manager.CreateCombinedHandle(std::array{Child});
	EXPECT_FALSE(Parent->IsComplete());
	Child->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(PumpUntil([&] { return Parent->HasLoadCompleted(); }));
	EXPECT_NE(Parent->GetLoadedAsset(), nullptr);
	Parent->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, CombinedRequestObservesChildStartAndCancellationAfterLoad)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Resident = Testing::MakePackageLeafAssetObjectPathForTests(SaveAsset("CombinedCanceledResident"));
	const auto ColdPackage = SaveAsset("CombinedStillLoading");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(ColdPackage));
	auto Loaded = Manager.RequestSyncLoad(Resident);
	auto Loading = Manager.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(ColdPackage));
	uint32 ParentCallbacks = 0;
	auto Parent = Manager.CreateCombinedHandle(std::array{Loaded, Loading}, [&](auto&) { ++ParentCallbacks; });
	uint32 ResidentCallbacks = 0;
	auto BudgetConsumer = Manager.RequestAsyncLoad(Resident, [&](auto&) { ++ResidentCallbacks; });
	ProcessAsyncLoading(100.0, 100);
	ASSERT_TRUE(BudgetConsumer->HasLoadCompleted());
	ASSERT_TRUE(Loading->HasLoadStarted());
	ASSERT_FALSE(Loading->IsComplete());
	EXPECT_TRUE(Parent->HasLoadStarted());
	EXPECT_FALSE(Parent->IsComplete());
	int32 LoadedCount = 0, RequestedCount = 0;
	Parent->GetLoadedCount(LoadedCount, RequestedCount);
	EXPECT_EQ(LoadedCount, 1);
	EXPECT_EQ(RequestedCount, 2);
	EXPECT_FLOAT_EQ(Parent->GetLoadProgress(), 0.5f);
	ASSERT_NE(Loaded->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Parent->GetLoadedAsset(), Loaded->GetLoadedAsset());

	Loaded->CancelHandle();
	Loading->ReleaseHandle();
	ProcessAsyncLoading(100.0, 1);
	EXPECT_EQ(ResidentCallbacks, 1u);
	EXPECT_FALSE(Loading->IsComplete());
	EXPECT_EQ(Parent->GetLoadedAsset(), nullptr);
	EXPECT_FLOAT_EQ(Parent->GetProgress(), 0.5f);
	ASSERT_TRUE(PumpUntil([&] { return Parent->HasLoadCompleted(); }));
	EXPECT_FALSE(Parent->HasError());
	EXPECT_FALSE(Loading->IsActive());
	CollectGarbage(EObjectFlags::Standalone);
	const auto Results = Parent->GetLoadedAssets();
	ASSERT_EQ(Results.size(), 2u);
	EXPECT_EQ(Results[0], nullptr);
	EXPECT_NE(Results[1], nullptr);
	EXPECT_EQ(ParentCallbacks, 0u);
	ProcessAsyncLoading(100.0, 100);
	EXPECT_EQ(ParentCallbacks, 1u);
}

TEST_F(FAsyncAssetLoadTests, CombinedParentsRetainIndependentlyWithoutCancelingSharedChildren)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = SaveAsset("CombinedShared");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Child = Manager.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	const std::array Children{Child};
	auto First = Manager.CreateCombinedHandle(Children);
	auto Second = Manager.CreateCombinedHandle(Children);
	First->CancelHandle();
	EXPECT_FALSE(Child->WasCanceled());
	ASSERT_TRUE(PumpUntil([&] { return Second->HasLoadCompleted(); }));
	EXPECT_FALSE(Second->HasError());
	ASSERT_NE(Second->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Second->GetLoadedAsset(), Child->GetLoadedAsset());
	Child->ReleaseHandle();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_NE(FindResidentPackage(Path), nullptr);
	EXPECT_TRUE(Second->IsActive());
	Second->ReleaseHandle();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, ReleasingCombinedParentDuringNotificationPreservesPeer)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = SaveAsset("CombinedReleaseDuringNotification");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto Child = Manager.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	const std::array Children{Child};
	auto ReleasedParent = Manager.CreateCombinedHandle(Children);
	auto Peer = Manager.CreateCombinedHandle(Children);
	ReleasedParent->ReleaseHandle();
	Child->ReleaseHandle();
	ASSERT_TRUE(PumpUntil([&] { return Peer->HasLoadCompleted(); }));
	EXPECT_TRUE(ReleasedParent->HasLoadCompleted());
	EXPECT_FALSE(ReleasedParent->IsActive());
	EXPECT_FALSE(Child->IsActive());
	EXPECT_FALSE(Peer->HasError());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_NE(Peer->GetLoadedAsset(), nullptr);
	Peer->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, ManagerSharesOneStrongReferenceAcrossHandles)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto PackagePath = SaveAsset("ManagerSharesReference");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(PackagePath));
	const auto Path = Testing::MakePackageLeafAssetObjectPathForTests(PackagePath);
	auto First = Manager.RequestSyncLoad(Path);
	ASSERT_NE(First->GetLoadedAsset(), nullptr);
	const FObjectKey Key(First->GetLoadedAsset());
	const auto InitialCount = Private::GetStrongObjectReferenceCount(Key);
	ASSERT_EQ(InitialCount, 1u);
	auto Second = Manager.RequestSyncLoad(Path);
	EXPECT_EQ(Second->GetLoadedAsset(), First->GetLoadedAsset());
	EXPECT_EQ(Private::GetStrongObjectReferenceCount(Key), InitialCount);
	First->ReleaseHandle();
	EXPECT_EQ(Private::GetStrongObjectReferenceCount(Key), InitialCount);
	Second->ReleaseHandle();
	EXPECT_EQ(Private::GetStrongObjectReferenceCount(Key), 0u);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(PackagePath), nullptr);
}

TEST_F(FAsyncAssetLoadTests, LoadedPackageUsesTheRedirectDestination)
{
	using namespace Durin;
	const auto Destination = SaveAsset("StreamablePackageRedirectDestination");
	FPackagePath AliasPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/StreamablePackageRedirectAlias", AliasPath));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(AliasPath, Destination, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Destination));

	FStreamableManager Manager;
	auto Handle = Manager.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(AliasPath));
	ASSERT_TRUE(PumpUntil([&] { return Handle->HasLoadCompleted(); }));
	ASSERT_FALSE(Handle->HasError());
	ASSERT_NE(Handle->GetLoadedAsset(), nullptr);
	auto* Package = FindResidentPackage(Destination);
	ASSERT_NE(Package, nullptr);
	EXPECT_EQ(Handle->GetLoadedAsset()->GetPackage(), Package);
	EXPECT_EQ(Handle->GetLoadedPackage(), Package);

	TStrongObjectPtr<DPackage> Owner(Package);
	Handle->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Handle->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Handle->GetLoadedPackage(), Package);
}

TEST_F(FAsyncAssetLoadTests, LoadedPackageSurvivesCollectionOfTheRequestedObject)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = SaveAsset("StreamablePackageOutlivesObject");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto Handle = Manager.RequestSyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Handle->GetLoadedAsset(), nullptr);
	const FObjectKey Object(Handle->GetLoadedAsset());
	auto* Package = Handle->GetLoadedPackage();
	ASSERT_NE(Package, nullptr);
	TStrongObjectPtr<DPackage> Owner(Package);

	Handle->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Object.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(Handle->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Handle->GetLoadedPackage(), Package);

	auto Combined = Manager.CreateCombinedHandle(std::array{Handle});
	ASSERT_TRUE(PumpUntil([&] { return Combined->HasLoadCompleted(); }));
	Owner.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Combined->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Combined->GetLoadedPackage(), Package);
	Combined->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Handle->GetLoadedPackage(), nullptr);
	EXPECT_EQ(Combined->GetLoadedPackage(), nullptr);
}

TEST_F(FAsyncAssetLoadTests, ReleasedHandlesResolveReloadedObjectsAndPackagesByPath)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto PackagePath = SaveAsset("ReleasedHandleResolvesPath");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(PackagePath));
	const auto Path = Testing::MakePackageLeafAssetObjectPathForTests(PackagePath);
	auto Asset = Manager.RequestSyncLoad(Path);
	auto Package = Manager.RequestSyncLoad(FSoftObjectPath(PackagePath));
	auto Combined = Manager.CreateCombinedHandle(std::array{Asset, Package});
	ASSERT_TRUE(PumpUntil([&] { return Combined->HasLoadCompleted(); }));
	ASSERT_NE(Asset->GetLoadedAsset(), nullptr);
	ASSERT_NE(Package->GetLoadedPackage(), nullptr);
	EXPECT_EQ(Combined->GetLoadedAsset(), Asset->GetLoadedAsset());
	EXPECT_EQ(Combined->GetLoadedPackage(), Package->GetLoadedPackage());
	const FObjectKey Original(Asset->GetLoadedAsset());

	Asset->ReleaseHandle();
	Package->ReleaseHandle();
	Combined->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(PackagePath), nullptr);
	EXPECT_EQ(Asset->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Package->GetLoadedPackage(), nullptr);
	EXPECT_EQ(Combined->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Combined->GetLoadedPackage(), nullptr);

	auto Reloaded = Manager.RequestSyncLoad(Path);
	ASSERT_NE(Reloaded->GetLoadedAsset(), nullptr);
	EXPECT_NE(FObjectKey(Reloaded->GetLoadedAsset()), Original);
	EXPECT_EQ(Asset->GetLoadedAsset(), Reloaded->GetLoadedAsset());
	EXPECT_EQ(Package->GetLoadedPackage(), Reloaded->GetLoadedPackage());
	EXPECT_EQ(Combined->GetLoadedAsset(), Reloaded->GetLoadedAsset());
	EXPECT_EQ(Combined->GetLoadedPackage(), Reloaded->GetLoadedPackage());
}

TEST_F(FAsyncAssetLoadTests, MixedSoftPathsRetainPackagesAndRequestedAssetsAcrossCollection)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto FirstPath = SaveAsset("MixedSoftPathPackageFirst");
	const auto SecondPath = SaveAsset("MixedSoftPathPackageSecond");
	const auto AssetPath = Testing::MakePackageLeafAssetObjectPathForTests(SaveAsset("MixedSoftPathAsset"));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FirstPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(SecondPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(AssetPath.GetPackagePath()));
	auto Handle = Manager.RequestAsyncLoad({.TargetsToStream = {
		FSoftObjectPath(FirstPath), AssetPath, FSoftObjectPath(SecondPath), FSoftObjectPath(FirstPath)}});
	ASSERT_TRUE(PumpUntil([&] { return Handle->HasLoadCompleted(); }));
	ASSERT_FALSE(Handle->HasError());
	const auto Results = Handle->GetLoadedAssets();
	ASSERT_EQ(Results.size(), 4u);
	auto* First = Cast<DPackage>(Results[0]);
	auto* Second = Cast<DPackage>(Results[2]);
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	ASSERT_NE(Results[1], nullptr);
	EXPECT_EQ(Results[1]->GetPackage()->GetPackagePathIdentity(), AssetPath.GetPackagePath());
	EXPECT_EQ(Results[3], First);
	EXPECT_EQ(Handle->GetLoadedPackage(), First);
	ASSERT_EQ(First->GetTopLevelAssets().size(), 1u);
	ASSERT_EQ(Second->GetTopLevelAssets().size(), 1u);
	const FObjectKey FirstExport(First->GetTopLevelAssets().front());
	const FObjectKey SecondExport(Second->GetTopLevelAssets().front());
	TStrongObjectPtr<DObject> FirstExportOwner(First->GetTopLevelAssets().front());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_NE(FirstExport.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(SecondExport.ResolveObjectPtr(), nullptr);
	EXPECT_FALSE(Second->IsFullyLoaded());
	EXPECT_TRUE(Handle->HasLoadCompleted());
	EXPECT_EQ(Handle->GetLoadedAssets(), Results);
	EXPECT_EQ(Handle->GetLoadedPackage(), First);
	FirstExportOwner.Reset();
	Handle->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FirstExport.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(SecondExport.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(Handle->GetLoadedAssets(), (std::vector<DObject*>{nullptr, nullptr, nullptr, nullptr}));
}

TEST_F(FAsyncAssetLoadTests, CrossManagerParentRetainsPackageAfterChildManagerDestruction)
{
	using namespace Durin;
	const auto Path = SaveAsset("CrossManagerPackage");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto ChildManager = std::make_unique<FStreamableManager>();
	FStreamableManager ParentManager;
	auto Child = ChildManager->RequestSyncLoad(FSoftObjectPath(Path));
	auto* Package = Child->GetLoadedPackage();
	ASSERT_NE(Package, nullptr);
	const auto Exports = Package->GetTopLevelAssets();
	ASSERT_EQ(Exports.size(), 1u);
	const FObjectKey ExportKey(Exports.front());
	auto Parent = ParentManager.CreateCombinedHandle(std::array{Child});
	ASSERT_TRUE(PumpUntil([&] { return Parent->HasLoadCompleted(); }));
	ASSERT_FALSE(Parent->HasError());
	ChildManager.reset();
	EXPECT_TRUE(Child->WasCanceled());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(ExportKey.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_EQ(Parent->GetLoadedPackage(), Package);
	Parent->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, CombinedChildCancellationPreservesSuccessfulPeersWithoutAnError)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto FirstPath = SaveAsset("CombinedCanceled");
	const auto SecondPath = SaveAsset("CombinedSuccess");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FirstPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SecondPath));
	auto First = Manager.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(FirstPath));
	auto Second = Manager.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(SecondPath));
	const std::array Children{First, Second};
	auto Parent = Manager.CreateCombinedHandle(Children);
	First->CancelHandle();
	EXPECT_TRUE(First->WasCanceled());
	EXPECT_FALSE(First->GetError());
	ASSERT_TRUE(PumpUntil([&] { return Parent->HasLoadCompleted(); }));
	EXPECT_FALSE(Parent->WasCanceled());
	EXPECT_TRUE(Parent->IsActive());
	EXPECT_FALSE(Parent->GetError());
	int32 LoadedCount = 0, RequestedCount = 0;
	Parent->GetLoadedCount(LoadedCount, RequestedCount);
	EXPECT_EQ(LoadedCount, 1);
	EXPECT_EQ(RequestedCount, 2);
	EXPECT_FLOAT_EQ(Parent->GetLoadProgress(), 1.0f);
	const auto Assets = Parent->GetLoadedAssets();
	ASSERT_EQ(Assets.size(), 2u);
	EXPECT_EQ(Assets[0], nullptr);
	EXPECT_NE(Assets[1], nullptr);
	EXPECT_FALSE(Second->WasCanceled());
}

TEST_F(FAsyncAssetLoadTests, AllCanceledChildrenCancelTheirCombinedRequest)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = Testing::MakePackageLeafAssetObjectPathForTests(SaveAsset("AllChildrenCanceled"));
	auto First = Manager.RequestAsyncLoad(Path);
	auto Second = Manager.RequestAsyncLoad(Path);
	uint32 Cancellations = 0;
	std::shared_ptr<FStreamableHandle> Joined, Reentered;
	const std::array Children{First, Second};
	auto Parent = Manager.CreateCombinedHandle(Children, [](auto&) { ADD_FAILURE(); }, {}, false, [&](auto&) {
		++Cancellations;
		Joined = Manager.CreateCombinedHandle(Children, {}, {}, false, [&](auto&) {
			Reentered = Manager.CreateCombinedHandle(Children);
		});
	});
	First->CancelHandle();
	Second->CancelHandle();
	ASSERT_TRUE(PumpUntil([&] { return Parent->IsComplete(); }));
	EXPECT_TRUE(Parent->WasCanceled());
	EXPECT_FALSE(Parent->HasLoadCompleted());
	EXPECT_FALSE(Parent->HasError());
	EXPECT_EQ(Cancellations, 1u);
	ASSERT_TRUE(PumpUntil([&] { return Reentered && Reentered->IsComplete(); }));
	EXPECT_TRUE(Joined->WasCanceled());
	EXPECT_TRUE(Reentered->WasCanceled());
}

TEST_F(FAsyncAssetLoadTests, ManagerDestructionDetachesHandlesAndLeavesOtherManagerRequestsAlive)
{
	using namespace Durin;
	const auto Path = SaveAsset("ManagerDestruction");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	FStreamableManager Peer;
	auto Owner = std::make_unique<FStreamableManager>();
	uint32 Completions = 0, Cancels = 0;
	auto Handle = Owner->RequestAsyncLoad({
		.TargetsToStream = {Testing::MakePackageLeafAssetObjectPathForTests(Path)},
		.OnComplete = [&](auto&) { ++Completions; },
		.OnCancel = [&](auto&) { ++Cancels; }, .bManageActiveHandle = true});
	auto Survivor = Peer.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ProcessAsyncLoading();
	Owner.reset();
	EXPECT_EQ(Handle->GetOwningManager(), nullptr);
	EXPECT_TRUE(Handle->WasCanceled());
	EXPECT_FALSE(Handle->IsActive());
	ASSERT_TRUE(PumpUntil([&] { return Survivor->HasLoadCompleted(); }));
	EXPECT_FALSE(Survivor->HasError());
	EXPECT_NE(Survivor->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Completions, 0u);
	EXPECT_EQ(Cancels, 0u);
}

TEST_F(FAsyncAssetLoadTests, BatchReleaseInsideCompletionDropsRetentionImmediately)
{
	using namespace Durin;
	const auto FirstPath = SaveAsset("BatchDeferredReleaseFirst");
	const auto SecondPath = SaveAsset("BatchDeferredReleaseSecond");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FirstPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(SecondPath));
	FStreamableManager Manager;
	uint32 Callbacks = 0;
	std::shared_ptr<FStreamableHandle> Nested;
	auto Handle = Manager.RequestAsyncLoad({
		.TargetsToStream = {Testing::MakePackageLeafAssetObjectPathForTests(FirstPath),
			Testing::MakePackageLeafAssetObjectPathForTests(SecondPath)},
		.OnComplete = [&](auto& Completed) {
			EXPECT_TRUE(Completed.IsActive());
			Completed.ReleaseHandle();
			EXPECT_FALSE(Completed.IsActive());
			CollectGarbage(Durin::EObjectFlags::Standalone);
			const auto Assets = Completed.GetLoadedAssets();
			EXPECT_EQ(Assets, (std::vector<DObject*>{nullptr, nullptr}));
			Nested = Manager.RequestAsyncLoad(FStreamableAsyncLoadParams{});
			ProcessAsyncLoading();
			EXPECT_FALSE(Nested->HasLoadCompleted());
			++Callbacks;
		}});
	ASSERT_TRUE(PumpUntil([&] { return Callbacks == 1; }));
	EXPECT_FALSE(Handle->IsActive());
	EXPECT_EQ(FindResidentPackage(FirstPath), nullptr);
	EXPECT_EQ(FindResidentPackage(SecondPath), nullptr);
}

TEST_F(FAsyncAssetLoadTests, DrainRejectsReentrantRequestsAndSnapshotsManagerRegistration)
{
	using namespace Durin;
	FStreamableManager Manager;
	std::unique_ptr<FStreamableManager> Nested;
	std::shared_ptr<FStreamableHandle> Rejected;
	uint32 Cancels = 0, Completions = 0;
	auto Handle = Manager.RequestAsyncLoad({
		.OnComplete = [&](auto&) { ++Completions; },
		.OnCancel = [&](auto&) {
			++Cancels;
			Nested = std::make_unique<FStreamableManager>();
			Rejected = Nested->RequestAsyncLoad({.OnComplete = [&](auto&) { ++Completions; },
				.OnCancel = [&](auto&) { ++Cancels; }});
			CancelAsyncLoading();
		}});
	CancelAsyncLoading();
	EXPECT_TRUE(Handle->WasCanceled());
	ASSERT_NE(Rejected, nullptr);
	EXPECT_TRUE(Rejected->HasLoadCompleted());
	EXPECT_TRUE(Rejected->GetError().has_value());
	Rejected->CancelHandle();
	EXPECT_TRUE(Rejected->HasError());
	EXPECT_TRUE(Rejected->GetError()->Is(AssetLoadErrors::ShuttingDown));
	ProcessAsyncLoading();
	EXPECT_EQ(Cancels, 1u);
	EXPECT_EQ(Completions, 0u);
	auto Retry = Manager.RequestAsyncLoad(FStreamableAsyncLoadParams{});
	ASSERT_TRUE(PumpUntil([&] { return Retry->HasLoadCompleted(); }));
	EXPECT_FALSE(Retry->HasError());
}

TEST_F(FAsyncAssetLoadTests, NestedCombinedPackageHandlesRetainEveryChildRootAfterChildRelease)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto FirstPath = SaveAsset("NestedPackageFirst");
	const auto SecondPath = SaveAsset("NestedPackageSecond");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FirstPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SecondPath));
	auto First = Manager.RequestSyncLoad(FSoftObjectPath(FirstPath));
	auto Second = Manager.RequestSyncLoad(FSoftObjectPath(SecondPath));
	auto Inner = Manager.CreateCombinedHandle(std::array{First, Second});
	auto Outer = Manager.CreateCombinedHandle(std::array{Inner});
	ASSERT_TRUE(PumpUntil([&] { return Outer->HasLoadCompleted(); }));
	EXPECT_FALSE(Outer->HasError());
	auto Partial = Manager.CreateCombinedHandle(std::array{First, std::shared_ptr<FStreamableHandle>{}}, {}, "PartialPackages", true);
	ASSERT_TRUE(PumpUntil([&] { return Partial->HasLoadCompleted(); }));
	EXPECT_TRUE(Partial->GetError().has_value());
	EXPECT_TRUE(Partial->IsActive());
	Partial->ReleaseHandle();
	const std::weak_ptr<FStreamableHandle> FirstObserver = First;
	const std::weak_ptr<FStreamableHandle> SecondObserver = Second;
	const std::weak_ptr<FStreamableHandle> InnerObserver = Inner;
	First->ReleaseHandle();
	Second->ReleaseHandle();
	First.reset();
	Second.reset();
	Inner.reset();
	EXPECT_TRUE(FirstObserver.expired());
	EXPECT_TRUE(SecondObserver.expired());
	EXPECT_TRUE(InnerObserver.expired());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_NE(FindResidentPackage(FirstPath), nullptr);
	EXPECT_NE(FindResidentPackage(SecondPath), nullptr);
	Outer->ReleaseHandle();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(FirstPath), nullptr);
	EXPECT_EQ(FindResidentPackage(SecondPath), nullptr);
}

TEST_F(FAsyncAssetLoadTests, LastHandleReleasesNewResidencyWithoutInvalidatingOtherConsumers)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncOwnedResidency");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto First = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	auto Second = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return First->IsComplete() && Second->IsComplete(); }));
	ASSERT_FALSE(First->HasError());
	ASSERT_FALSE(Second->HasError());
	DPackage* Package = Second->GetLoadedPackage();
	const auto Serial = GetLastGarbageCollectionStats().CollectionSerial;
	ASSERT_FALSE(IsGarbageCollectionRequested());
	First.reset();
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	EXPECT_EQ(GetLastGarbageCollectionStats().CollectionSerial, Serial);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_EQ(Second->GetLoadedPackage(), Package);
	Second.reset();
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, SyncAndAsyncHandlesShareRetentionWithoutOwningEachOther)
{
	using namespace Durin;
	const auto Path = SaveAsset("UnifiedRetention");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Sync = GetStreamableManager().RequestSyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_FALSE(Sync->HasError());
	ASSERT_TRUE(Sync->IsActive());
	auto Async = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Async->IsComplete(); }));
	ASSERT_FALSE(Async->HasError());
	EXPECT_FALSE(IsGarbageCollectionRequested());
	DPackage* Package = Sync->GetLoadedPackage();
	EXPECT_EQ(Async->GetLoadedPackage(), Package);
	Sync->ReleaseHandle();
	EXPECT_FALSE(IsGarbageCollectionRequested());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_FALSE(Sync->IsActive());
	EXPECT_TRUE(Async->IsActive());
	Async->ReleaseHandle();
	EXPECT_FALSE(IsGarbageCollectionRequested());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	EXPECT_EQ(Sync->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Async->GetLoadedPackage(), nullptr);
}

TEST_F(FAsyncAssetLoadTests, ReleaseWhileLoadingDropsRetentionAtLoadCompletion)
{
	using namespace Durin;
	const auto Path = SaveAsset("ReleaseDuringLoad");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	uint32 Calls = 0;
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](FStreamableHandle& Completed) {
		EXPECT_FALSE(Completed.IsActive());
		EXPECT_EQ(Completed.GetLoadedPackage(), nullptr);
		++Calls;
	});
	ProcessAsyncLoading();
	ASSERT_TRUE(Handle->HasLoadStarted());
	ASSERT_FALSE(Handle->IsComplete());
	Handle->ReleaseHandle();
	EXPECT_TRUE(Handle->IsActive());
	ASSERT_TRUE(PumpUntil([&] { return Handle->HasLoadCompleted(); }));
	ASSERT_FALSE(Handle->HasError());
	EXPECT_EQ(Calls, 0u);
	EXPECT_FALSE(Handle->IsActive());
	EXPECT_EQ(Handle->GetOwningManager(), nullptr);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(PumpUntil([&] { return Calls == 1; }));
}

TEST_F(FAsyncAssetLoadTests, ReleaseAfterLoadDoesNotSuppressQueuedCompletion)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto PackagePath = SaveAsset("ReleaseAfterObjectLoad");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(PackagePath));
	const auto Target = Testing::MakePackageLeafAssetObjectPathForTests(PackagePath);
	uint32 Calls = 0;
	auto Handle = Manager.RequestAsyncLoad(Target, [&](FStreamableHandle& Completed) {
		EXPECT_FALSE(Completed.IsActive());
		EXPECT_FALSE(Completed.WasCanceled());
		EXPECT_EQ(Completed.GetLoadedAsset(), nullptr);
		++Calls;
	});
	ASSERT_TRUE(PumpUntil([&] { return Handle->HasLoadCompleted(); }));
	ASSERT_FALSE(Handle->HasError());
	EXPECT_EQ(Calls, 0u);
	Handle->ReleaseHandle();
	EXPECT_FALSE(Handle->IsActive());
	Handle->CancelHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Handle->GetLoadedAsset(), nullptr);
	ASSERT_TRUE(PumpUntil([&] { return Calls == 1; }));
}

TEST_F(FAsyncAssetLoadTests, CancelQueuedCompletionSuppressesCallbackAndReleasesRetention)
{
	using namespace Durin;
	const auto Path = SaveAsset("CancelQueuedCompletion");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	uint32 Calls = 0;
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](auto&) { ++Calls; });
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	EXPECT_EQ(Calls, 0u);
	ASSERT_FALSE(Handle->HasError());
	Handle->CancelHandle();
	EXPECT_FALSE(Handle->IsActive());
	EXPECT_EQ(Handle->GetOwningManager(), nullptr);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Handle->GetLoadedPackage(), nullptr);
	ProcessAsyncLoading(100.0, 100);
	EXPECT_EQ(Calls, 0u);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, SyncFailureRemainsActiveUntilReleased)
{
	using namespace Durin;
	auto Handle = GetStreamableManager().RequestSyncLoad(FSoftObjectPath{});
	EXPECT_TRUE(Handle->IsComplete());
	EXPECT_TRUE(Handle->IsActive());
	EXPECT_EQ(Handle->GetOwningManager(), &GetStreamableManager());
	ASSERT_TRUE(Handle->HasError());
	EXPECT_TRUE(Handle->GetError().has_value());
	Handle->ReleaseHandle();
	EXPECT_FALSE(Handle->IsActive());
	EXPECT_EQ(Handle->GetOwningManager(), nullptr);
	Handle->CancelHandle();
	EXPECT_FALSE(Handle->WasCanceled());
	EXPECT_TRUE(Handle->HasLoadCompleted());
	EXPECT_TRUE(Handle->HasError());
}

TEST_F(FAsyncAssetLoadTests, ReleasedHandleIgnoresCancellationAndManagerDestruction)
{
	using namespace Durin;
	const auto Path = SaveAsset("ReleasedHandleHistory");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Manager = std::make_unique<FStreamableManager>();
	uint32 Cancels = 0;
	auto Handle = Manager->RequestAsyncLoad({
		.TargetsToStream = {Testing::MakePackageLeafAssetObjectPathForTests(Path)},
		.OnCancel = [&](auto&) { ++Cancels; }});
	ASSERT_TRUE(PumpUntil([&] { return Handle->HasLoadCompleted(); }));
	ASSERT_FALSE(Handle->HasError());
	Handle->ReleaseHandle();
	EXPECT_EQ(Handle->GetOwningManager(), nullptr);
	Handle->CancelHandle();
	Handle->ReleaseHandle();
	Manager.reset();
	EXPECT_FALSE(Handle->IsActive());
	EXPECT_FALSE(Handle->WasCanceled());
	EXPECT_FALSE(Handle->HasError());
	EXPECT_TRUE(Handle->HasLoadCompleted());
	EXPECT_EQ(Cancels, 0u);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Handle->GetLoadedAsset(), nullptr);
}

TEST_F(FAsyncAssetLoadTests, ResidentHitReleaseDoesNotCreateImplicitCacheResidency)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncExistingResidency");
	DPackage* Package = FindResidentPackage(Path);
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	ASSERT_FALSE(Handle->HasError());
	Handle.reset();
	EXPECT_FALSE(IsGarbageCollectionRequested());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST_F(FAsyncAssetLoadTests, FailedRequestSchedulesCompletedDependencyResourcesForCollection)
{
	using namespace Durin;
	const auto RootPath = SaveAsset("AsyncResidencyFailure");
	FPackagePath BulkPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/AsyncResidencyFailureBulk", BulkPath));
	DBulkPackageAssetForTest* Bulk = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BulkPath, Bulk));
	ASSERT_TRUE(Bulk->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x31})));
	static_cast<DPackageAssetForTest*>(FindResidentPackage(RootPath)->GetTopLevelAssets()[0])->ExternalReference = Bulk;
	ASSERT_TRUE(SavePackage(Bulk->GetPackage()));
	ASSERT_TRUE(SavePackage(FindResidentPackage(RootPath)));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RootPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(BulkPath));
	GRejectPackageAssetDeserialize = true;
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(RootPath));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	GRejectPackageAssetDeserialize = false;
	EXPECT_TRUE(Handle->HasError());
	EXPECT_EQ(FindResidentPackage(RootPath), nullptr);
	ASSERT_NE(FindResidentPackage(BulkPath), nullptr);
	const auto Resource = GetPackageResourceManager().FindPackage(BulkPath.ToString());
	ASSERT_NE(Resource, nullptr);
	EXPECT_FALSE(Resource->IsRetired());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(BulkPath), nullptr);
	EXPECT_TRUE(Resource->IsRetired());
}

TEST_F(FAsyncAssetLoadTests, ResidentCallbacksAreDeferredAndCanEnqueueWithoutReentry)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncResident");
	uint32 Callbacks = 0;
	std::shared_ptr<FStreamableHandle> Nested;
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) {
		++Callbacks;
		Nested = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ++Callbacks; });
		ProcessAsyncLoading();
		EXPECT_FALSE(Nested->IsComplete());
	});
	EXPECT_EQ(Callbacks, 0u);
	EXPECT_FALSE(Handle->IsComplete());
	ASSERT_TRUE(PumpUntil([&] { return Callbacks == 2; }));
	EXPECT_FALSE(Nested->HasError());
}

TEST_F(FAsyncAssetLoadTests, CompletionDelegateDelaysCountHostFrames)
{
	using namespace Durin;
	struct FRestoreDelegateDelay
	{
		~FRestoreDelegateDelay() { SetStreamableDelegateDelayFrames(1); }
	} RestoreDelay;
	FStreamableManager Manager;
	const auto Path = Testing::MakePackageLeafAssetObjectPathForTests(SaveAsset("DelegateDelayFrames"));
	std::vector<int> Delivered;
	constexpr uint64 FirstFrame = 100;
	SetStreamableDelegateDelayFrames(3);
	auto Long = Manager.RequestAsyncLoad(Path, [&](auto& Completed) {
		EXPECT_FALSE(Completed.IsActive());
		EXPECT_NE(Completed.GetLoadedAsset(), nullptr);
		Delivered.push_back(3);
	});
	ProcessAsyncLoadingForFrame(FirstFrame, 100.0, 100);
	ASSERT_TRUE(Long->HasLoadCompleted());
	Long->ReleaseHandle();
	EXPECT_FALSE(Long->IsActive());
	SetStreamableDelegateDelayFrames(0);
	auto Short = Manager.RequestAsyncLoad(Path, [&](auto&) { Delivered.push_back(1); });
	ProcessAsyncLoadingForFrame(FirstFrame, 100.0, 100);
	ASSERT_TRUE(Short->HasLoadCompleted());
	EXPECT_TRUE(Delivered.empty());
	ProcessAsyncLoadingForFrame(FirstFrame + 1, 100.0, 100);
	EXPECT_EQ(Delivered, std::vector<int>{1});
	ProcessAsyncLoadingForFrame(FirstFrame + 1, 100.0, 100);
	EXPECT_EQ(Delivered, std::vector<int>{1});
	ProcessAsyncLoadingForFrame(FirstFrame + 3, 100.0, 100);
	EXPECT_EQ(Delivered, (std::vector<int>{1, 3}));
	EXPECT_FALSE(Long->IsActive());
}

TEST_F(FAsyncAssetLoadTests, SingleObjectRequestCanCancelQueuedCompletionWithoutCancelingPeer)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Package = SaveAsset("SingleAsyncObjectCancel");
	const auto Target = Testing::MakePackageLeafAssetObjectPathForTests(Package);
	uint32 CancelCalls = 0;
	uint32 PeerCalls = 0;
	auto Request = Manager.RequestAsyncLoad({
		.TargetsToStream = {Target},
		.OnComplete = [](auto&) { ADD_FAILURE(); },
		.OnCancel = [&](auto&) { ++CancelCalls; },
		.bManageActiveHandle = true,
		.DebugName = "Single async object",
		.ExpectedClass = DPackageAssetForTest::StaticClass()});
	auto Peer = Manager.RequestAsyncLoad(Target, [&](auto&) { ++PeerCalls; });
	EXPECT_TRUE(Request->IsManaged());
	EXPECT_EQ(Request->GetDebugName(), "Single async object");
	EXPECT_FALSE(Request->IsComplete());
	ProcessAsyncLoading(100.0, 100);
	ASSERT_TRUE(Request->HasLoadCompleted());
	ASSERT_NE(Request->GetLoadedAsset(), nullptr);
	ASSERT_EQ(Request->GetLoadedAsset(), Peer->GetLoadedAsset());
	EXPECT_EQ(PeerCalls, 0u);
	Request->CancelHandle();
	Request->CancelHandle();
	EXPECT_TRUE(Request->WasCanceled());
	EXPECT_FALSE(Request->HasError());
	EXPECT_FALSE(Request->IsManaged());
	EXPECT_EQ(CancelCalls, 1u);
	ASSERT_TRUE(PumpUntil([&] { return PeerCalls == 1; }));
	EXPECT_FALSE(Peer->WasCanceled());
	EXPECT_NE(Peer->GetLoadedAsset(), nullptr);
}

TEST_F(FAsyncAssetLoadTests, AsyncRequestsPreservePriorityAndSubmissionOrder)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = Testing::MakePackageLeafAssetObjectPathForTests(SaveAsset("AsyncRequestPriority"));
	std::vector<int> DeliveryOrder;
	auto Submit = [&](int Id, int32 Priority) {
		return Manager.RequestAsyncLoad(Path, [&, Id](auto&) { DeliveryOrder.push_back(Id); },
			DPackageAssetForTest::StaticClass(), Priority);
	};
	auto Low = Submit(0, 1);
	auto FirstHigh = Submit(1, 10);
	auto SecondHigh = Submit(2, 10);
	ProcessAsyncLoading(100.0, 1);
	EXPECT_TRUE(FirstHigh->HasLoadCompleted());
	EXPECT_FALSE(SecondHigh->IsComplete());
	EXPECT_FALSE(Low->IsComplete());
	EXPECT_TRUE(DeliveryOrder.empty());
	ASSERT_TRUE(PumpUntil([&] { return DeliveryOrder.size() == 3; }));
	EXPECT_EQ(DeliveryOrder, (std::vector<int>{1, 2, 0}));
}

TEST_F(FAsyncAssetLoadTests, CancellationDoesNotCancelSharedPackageConsumer)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncSharedCancel");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	uint32 Callbacks = 0;
	auto Cancelled = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ADD_FAILURE(); });
	auto Survivor = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ++Callbacks; });
	ProcessAsyncLoading();
	Cancelled->CancelHandle();
	ASSERT_TRUE(PumpUntil([&] { return Callbacks == 1; }));
	EXPECT_TRUE(Cancelled->WasCanceled());
	EXPECT_FALSE(Survivor->HasError());
}

TEST_F(FAsyncAssetLoadTests, CancelAllDrainsWithoutPublishingAndAllowsNewRequests)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncCancelAll");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ADD_FAILURE(); });
	ProcessAsyncLoading();
	CancelAsyncLoading();
	EXPECT_TRUE(Handle->WasCanceled());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	auto Retry = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Retry->IsComplete(); }));
	EXPECT_FALSE(Retry->HasError()) << (Retry->GetError() ? Retry->GetError()->ToString() : std::string{});
}

TEST_F(FAsyncAssetLoadTests, DeferredErrorsAndExactSubobjectSelection)
{
	using namespace Durin;
	auto Invalid = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath{});
	EXPECT_FALSE(Invalid->IsComplete());
	ASSERT_TRUE(PumpUntil([&] { return Invalid->IsComplete(); }));
	EXPECT_TRUE(Invalid->GetError().has_value());
	const auto Path = SaveAsset("AsyncExact");
	FSoftObjectPath ChildPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Testing::MakePackageLeafAssetObjectPathForTests(Path).GetAssetPath(),
		std::array<std::string, 1>{"DefaultChild"}, ChildPath));
	auto Child = GetStreamableManager().RequestAsyncLoad(ChildPath);
	ASSERT_TRUE(PumpUntil([&] { return Child->IsComplete(); }));
	ASSERT_FALSE(Child->HasError()) << (Child->GetError() ? Child->GetError()->ToString() : std::string{});
	EXPECT_EQ(Child->GetLoadedAsset()->GetFName(), FName("DefaultChild"));
	auto WrongType = GetStreamableManager().RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path), {}, DPackage::StaticClass());
	ASSERT_TRUE(PumpUntil([&] { return WrongType->IsComplete(); }));
	EXPECT_TRUE(WrongType->GetError().has_value());
}

TEST_F(FAsyncAssetLoadTests, CatalogChangeRejectsStaleReadBeforePublication)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncStale");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ProcessAsyncLoading();
	SaveAsset("AsyncUnrelatedPublication");
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	ASSERT_TRUE(Handle->GetError());
	EXPECT_TRUE(Handle->GetError()->Is(AssetLoadErrors::StaleData));
	const auto Contexts = Handle->GetError()->GetContexts();
	ASSERT_EQ(Contexts.size(), 1u);
	EXPECT_EQ(Contexts.front().Key, "requested package");
	EXPECT_EQ(Contexts.front().Value, Path.ToString());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, AsyncFailureWithoutSchedulerIdentifiesRequestedObject)
{
	using namespace Durin;
	if (GetGameThreadDeferredWorkQueueDiagnostics().bInstalled)
		GTEST_SKIP() << "Stopping the scheduler would also stop the host's deferred executor.";
	const auto Path = SaveAsset("AsyncWithoutScheduler");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	const auto Diagnostics = GetTaskSchedulerDiagnostics();
	struct FRestoreScheduler
	{
		FTaskSchedulerConfig Config;
		~FRestoreScheduler() { EXPECT_TRUE(InitializeTaskScheduler(Config)); }
	} RestoreScheduler{{Diagnostics.WorkerCount, Diagnostics.TaskWarningThreshold,
		Diagnostics.BlockingIOWorkerCount, Diagnostics.BlockingIOWarningThreshold}};
	ShutdownTaskScheduler();
	ASSERT_FALSE(IsTaskSchedulerRunning());

	auto Handle = GetStreamableManager().RequestAsyncLoad(ObjectPath);
	ProcessAsyncLoading();
	ASSERT_TRUE(Handle->GetError());
	EXPECT_TRUE(Handle->GetError()->Is(AssetLoadErrors::InUse));
	const auto Contexts = Handle->GetError()->GetContexts();
	ASSERT_EQ(Contexts.size(), 1u);
	EXPECT_EQ(Contexts.front().Key, "requested object");
	EXPECT_EQ(Contexts.front().Value, ObjectPath.ToString());
}

TEST_F(FAsyncAssetLoadTests, DeserializeFailureRollsBackAndCanRetry)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncRollback");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	GRejectPackageAssetDeserialize = true;
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	EXPECT_TRUE(Handle->HasError());
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	GRejectPackageAssetDeserialize = false;
	auto Retry = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Retry->IsComplete(); }));
	EXPECT_FALSE(Retry->HasError()) << (Retry->GetError() ? Retry->GetError()->ToString() : std::string{});
}

TEST_F(FAsyncAssetLoadTests, ShutdownCancelsPendingAndRejectsNewAdmissions)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncShutdown");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Active = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ADD_FAILURE(); });
	ProcessAsyncLoading();
	auto Pending = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ADD_FAILURE(); });
	ShutdownAssetRuntime();
	EXPECT_TRUE(Active->WasCanceled());
	EXPECT_TRUE(Pending->WasCanceled());
	auto Rejected = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ADD_FAILURE(); });
	EXPECT_TRUE(Rejected->GetError().has_value());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(InitializeAssetRuntime());
	auto Retry = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Retry->IsComplete(); }));
	EXPECT_FALSE(Retry->HasError()) << (Retry->GetError() ? Retry->GetError()->ToString() : std::string{});
}

TEST_F(FAsyncAssetLoadTests, ColdReadRetainsResidentDependencyUntilApplication)
{
	using namespace Durin;
	const auto RootPath = SaveAsset("AsyncResidentDependencyRoot");
	const auto DependencyPath = SaveAsset("AsyncResidentDependencyLeaf");
	const auto RootObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(RootPath);
	const auto DependencyObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(DependencyPath);
	auto* Root = LoadObject<DPackageAssetForTest>(RootObjectPath);
	auto* Dependency = LoadObject<DPackageAssetForTest>(DependencyObjectPath);
	ASSERT_NE(Root, nullptr);
	ASSERT_NE(Dependency, nullptr);
	Root->ExternalReference = Dependency;
	ASSERT_TRUE(SavePackage(Root->GetPackage()));

	FStreamableManager Manager;
	auto DependencyHandle = Manager.RequestSyncLoad(DependencyObjectPath);
	ASSERT_EQ(DependencyHandle->GetLoadedAsset(), Dependency);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(RootPath));
	ASSERT_TRUE(Dependency->GetPackage()->IsFullyLoaded());

	auto Load = Manager.RequestAsyncLoad(RootObjectPath);
	ProcessAsyncLoading();
	ASSERT_TRUE(Load->HasLoadStarted());
	ASSERT_FALSE(Load->IsComplete());
	DependencyHandle->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(DependencyHandle->GetLoadedAsset(), Dependency);

	ASSERT_TRUE(PumpUntil([&] { return Load->IsComplete(); }));
	ASSERT_FALSE(Load->HasError()) << (Load->GetError() ? Load->GetError()->ToString() : std::string{});
	auto* LoadedRoot = Cast<DPackageAssetForTest>(Load->GetLoadedAsset());
	ASSERT_NE(LoadedRoot, nullptr);
	EXPECT_EQ(LoadedRoot->ExternalReference.Get(), Dependency);
	Load->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(DependencyPath), nullptr);
}

TEST_F(FAsyncAssetLoadTests, HardReferenceCyclePublishesOnlyAfterWholeComponentPostLoad)
{
	using namespace Durin;
	const auto APath = SaveAsset("AsyncCycleA");
	const auto BPath = SaveAsset("AsyncCycleB");
	DPackageAssetForTest *A = nullptr, *B = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(APath), nullptr, &LoadedValueError);
		A = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(BPath), nullptr, &LoadedValueError);
		B = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	A->ExternalReference = B; B->ExternalReference = A;
	ASSERT_TRUE(SavePackage(A->GetPackage()));
	ASSERT_TRUE(SavePackage(B->GetPackage()));
	MarkObjectHierarchyAsGarbage(A->GetPackage());
	MarkObjectHierarchyAsGarbage(B->GetPackage());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	uint32 Notifications = 0;
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		++Notifications;
		const auto* Peer = static_cast<DPackageAssetForTest&>(Object).ExternalReference.Get();
		ASSERT_NE(Peer, nullptr);
		EXPECT_EQ(static_cast<const DPackageAssetForTest*>(Peer)->Value, 42);
		EXPECT_EQ(FindResidentPackage(APath), nullptr);
		EXPECT_EQ(FindResidentPackage(BPath), nullptr);
	};
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(APath));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	ASSERT_FALSE(Handle->HasError()) << (Handle->GetError() ? Handle->GetError()->ToString() : std::string{});
	EXPECT_EQ(Notifications, 2u);
	EXPECT_NE(FindResidentPackage(BPath), nullptr);
	int32 LoadedCount = 0, RequestedCount = 0;
	Handle->GetLoadedCount(LoadedCount, RequestedCount);
	EXPECT_EQ(LoadedCount, 1);
	EXPECT_EQ(RequestedCount, 1);
}

TEST_F(FAsyncAssetLoadTests, ConstructorCannotEscapeLiveLoadGuardThroughAsyncRequest)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncGuardOwner");
	const auto Other = SaveAsset("AsyncGuardOther");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Other));
	std::shared_ptr<FStreamableHandle> Escaped;
	GPackageConstructorLoadProbe = [&] { Escaped = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Other)); };
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	EXPECT_TRUE(Handle->HasError());
	ASSERT_NE(Escaped, nullptr);
	EXPECT_TRUE(Escaped->GetError().has_value());
	EXPECT_EQ(FindResidentPackage(Other), nullptr);
}

TEST_F(FAsyncAssetLoadTests, SynchronousHandleCannotEscapeGuardedConstruction)
{
	using namespace Durin;
	const auto Path = SaveAsset("SyncGuardOwner");
	const auto Other = SaveAsset("SyncGuardOther");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Other));
	std::shared_ptr<FStreamableHandle> Escaped;
	GPackageConstructorLoadProbe = [&] { Escaped = GetStreamableManager().RequestSyncLoad(FSoftObjectPath(Other)); };
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	ASSERT_TRUE(Handle->HasError());
	EXPECT_TRUE(Handle->GetError().has_value());
	ASSERT_NE(Escaped, nullptr);
	ASSERT_TRUE(Escaped->HasError());
	EXPECT_TRUE(Escaped->GetError().has_value());
	EXPECT_TRUE(Escaped->IsActive());
	EXPECT_TRUE(Escaped->HasLoadCompleted());
	EXPECT_EQ(Escaped->GetLoadedPackage(), nullptr);
	EXPECT_EQ(Escaped->GetLoadedAsset(), nullptr);
	EXPECT_EQ(FindResidentPackage(Other), nullptr);
}

TEST(FPackageAssetTests, ObjectPreloadOrdersOutersSkipsDuplicatesAndReturnsCallbackFailures)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PreloadOuterOrder", Path));
	DPackageAssetForTest* Root = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Root));
	auto* Middle = NewObject<DPackageAssetForTest>(Root, "Middle");
	auto* Leaf = NewObject<DPackageAssetForTest>(Middle, "Leaf");
	Root->Value = 100; Middle->Value = 200; Leaf->Value = 300;
	Root->ExternalReference = Leaf;
	Middle->ExternalReference = Leaf;
	Leaf->ExternalReference = Root;
	ASSERT_TRUE(SavePackage(Root->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	struct FReset { ~FReset() { GAuthoredLoadProbe = {}; GAuthoredPostLoadProbe = {}; } } Reset;
	for (uint32 Mode = 0; Mode < 4; ++Mode)
	{
		std::vector<std::string> Order;
		uint32 Notifications = 0;
		bool bPreloadReturned = false;
		GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
			const auto& Asset = static_cast<DPackageAssetForTest&>(Object);
			if (Asset.Value == 100)
			{
				Order.push_back("RootEnter");
				Ar.Preload(&Object);
				Ar.Preload(Asset.ExternalReference.Get());
				Ar.Preload(Asset.ExternalReference.Get());
				bPreloadReturned = true;
				Order.push_back("RootExit");
				EXPECT_EQ(Ar.IsError(), Mode != 0);
			}
			else if (Asset.Value == 200) Order.push_back("Middle");
			else
			{
				Order.push_back("Leaf");
				Ar.Preload(Asset.ExternalReference.Get());
				EXPECT_EQ(static_cast<DPackageAssetForTest*>(Object.GetOuter())->Value, 200);
				if (Mode == 1) Ar.Fail(EArchiveFailureCode::InvalidData, "Original preload peer failure.");
				if (Mode == 2) throw std::runtime_error("Original preload peer exception.");
				if (Mode == 3)
				{
					Ar.Fail(EArchiveFailureCode::InvalidData, "Original preload peer failure.");
					throw std::runtime_error("Secondary exception after archive rejection.");
				}
			}
			EXPECT_EQ(Notifications, 0u);
		};
		GAuthoredPostLoadProbe = [&](DObject&) { ++Notifications; };
		std::optional<UnifiedError::FError> Error;
		DPackage* Package = nullptr;
		EXPECT_NO_THROW(Package = LoadPackage(Path, nullptr, &Error));
		EXPECT_TRUE(bPreloadReturned);
		EXPECT_EQ(Order, (std::vector<std::string>{"RootEnter", "Middle", "Leaf", "RootExit"}));
		if (Mode == 0)
		{
			ASSERT_NE(Package, nullptr);
			EXPECT_FALSE(Error);
			EXPECT_EQ(Notifications, 3u);
		}
		else
		{
			EXPECT_EQ(Package, nullptr);
			ASSERT_TRUE(Error);
			EXPECT_NE(Error->ToString().find(Mode != 2 ? "Original preload peer failure." : "Original preload peer exception."), std::string::npos);
			EXPECT_NE(Error->ToString().find("Leaf"), std::string::npos);
			if (Mode == 3)
			{
				EXPECT_TRUE(Error->Is(PackageReadErrors::CorruptFile));
				EXPECT_EQ(Error->ToString().find("Secondary exception"), std::string::npos);
			}
			EXPECT_EQ(Notifications, 0u);
			EXPECT_EQ(FindResidentPackage(Path), nullptr);
		}
		GAuthoredLoadProbe = {}; GAuthoredPostLoadProbe = {};
		ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	}
	// A new load on the same identities must succeed after failed candidates detach.
	ASSERT_NE(LoadPackage(Path), nullptr);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, PackageLoadContextRetainsFirstFailureAndStopsLaterExports)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	TStrongObjectPtr<DImportMetadataForTest> Asset(NewObject<DImportMetadataForTest>());
	ObjectPackage::FPropertyTag Field{.DeclaringType = Asset->GetClass()->GetQualifiedName().ToString(),
		.FieldName = "SchemaVersion", .Type = {.Kind = ObjectPackage::EValueKind::U32}, .Value = {.Unsigned = 7}};
	ObjectPackage::FLinkerTables Linker;
	Linker.Schemas.push_back({Field.DeclaringType, {{Field.FieldName, Field.Type}}});
	DObject* Objects[] = {Asset.Get()};
	uint32 CallbackCount = 0;
	const FPackageOverrideRestore Reject = [&](FPackageLoadContext& Load, std::unique_ptr<FOverriddenPropertyRestoreContext>) {
		++CallbackCount;
		Load.Fail(UnifiedError::FError{AssetLoadErrors::MissingDependency, "Original callback failure."});
	};
	FPackageLoadContext Load;
	Load.SerializeExport(*Asset, std::span{&Field, 1}, Linker, Objects, {}, {}, Reject);
	ASSERT_TRUE(Load.IsError());
	EXPECT_TRUE(Load.GetError().Is(AssetLoadErrors::MissingDependency));
	const auto Diagnostic = Load.GetError().ToString();
	EXPECT_NE(Diagnostic.find("Original callback failure."), std::string::npos);
	EXPECT_NE(Diagnostic.find(Asset->GetObjectPath()), std::string::npos);
	EXPECT_EQ(Asset->SchemaVersion, 7u);
	Field.Value.Unsigned = 9;
	Load.SerializeExport(*Asset, std::span{&Field, 1}, Linker, Objects, {}, {}, Reject);
	Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Later failure."});
	EXPECT_EQ(Load.GetError().ToString(), Diagnostic);
	EXPECT_EQ(CallbackCount, 1u);
	EXPECT_EQ(Asset->SchemaVersion, 7u);
	// An independent operation has independent error state and can read the same data.
	FPackageLoadContext Independent;
	Independent.SerializeExport(*Asset, std::span{&Field, 1}, Linker, Objects, {});
	EXPECT_FALSE(Independent.IsError());
	EXPECT_EQ(Asset->SchemaVersion, 9u);
	EXPECT_EQ(Load.GetError().ToString(), Diagnostic);
}

TEST(FPackageAssetTests, ObservedOverrideRestorationMatchesStrictAndRejectsFailedOrFilteredEvidence)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	TStrongObjectPtr<DImportMetadataForTest> Fast(NewObject<DImportMetadataForTest>());
	TStrongObjectPtr<DImportMetadataForTest> Strict(NewObject<DImportMetadataForTest>());
	const auto Owner = Fast->GetClass()->GetQualifiedName();
	const FAuthoredOverridePath Path{FAuthoredOverridePathToken::Field(Owner, "SchemaVersion")};
	const FAuthoredOverridePath OldPath{FAuthoredOverridePathToken::Field(Owner, "SourcePath")};
	ASSERT_TRUE(FOverridableManager::OverrideProperty(*Fast, OldPath));
	const auto Prior = FOverridableManager::GetOverriddenProperties(*Fast);
	ObjectPackage::FPropertyTag Field{.DeclaringType = Owner.ToString(), .FieldName = "SchemaVersion",
		.Type = {.Kind = ObjectPackage::EValueKind::U32}, .Provenance = ObjectPackage::EPropertyProvenance::Forced,
		.Value = {.Unsigned = 1}};
	ObjectPackage::FLinkerTables Linker;
	Linker.Schemas.push_back({Field.DeclaringType, {{Field.FieldName, Field.Type}}});
	DObject* Objects[] = {Fast.Get()};
	FAuthoredOverrideDiagnostic Diagnostic;
	bool bObserved = false;
	const FPackageOverrideRestore Publish = [&](FPackageLoadContext& Load, std::unique_ptr<FOverriddenPropertyRestoreContext> Evidence) -> void {
		bObserved = true;
		if (!Evidence || !Evidence->IsEligible()) return Load.Fail(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Expected eligible reflected evidence."});
		EXPECT_EQ(Evidence->GetPathVisits(), 1u);
		EXPECT_EQ(FOverridableManager::GetOverriddenProperties(*Fast), Prior);
		EXPECT_TRUE(FOverridableManager::RestoreOverriddenPropertyOperation(std::move(Evidence), &Diagnostic));
		EXPECT_EQ(Evidence, nullptr);
		EXPECT_FALSE(FOverridableManager::RestoreOverriddenPropertyOperation(std::move(Evidence), &Diagnostic));
		return;
	};
	const auto Loaded = ReadPackageExportForTest(*Fast, std::span{&Field, 1}, Linker, Objects, {}, {}, Publish);
	ASSERT_TRUE(Loaded) << (Loaded ? std::string{} : Loaded.error().ToString());
	EXPECT_TRUE(bObserved);
	const auto Published = FOverridableManager::GetOverriddenProperties(*Fast);
	ASSERT_TRUE(Published);
	ASSERT_EQ(Published->GetEntries().size(), 1u);
	EXPECT_EQ(CompareAuthoredOverridePaths(Published->GetEntries()[0].Path, Path), std::strong_ordering::equal);
	FAuthoredOverrideValidationWork Work;
	const std::array Entries{FAuthoredOverrideEntry{Path, EAuthoredOverrideProvenance::Forced}};
	ASSERT_TRUE(FOverridableManager::RestoreOverriddenPropertyOperation(*Strict, Entries, &Diagnostic, &Work));
	EXPECT_EQ(Work.FullCaptures, 2u);
	const auto StrictState = FOverridableManager::GetOverriddenProperties(*Strict);
	ASSERT_TRUE(StrictState);
	EXPECT_EQ(CompareAuthoredOverridePaths(StrictState->GetEntries()[0].Path, Published->GetEntries()[0].Path), std::strong_ordering::equal);
	EXPECT_EQ(Fast->SchemaVersion, Strict->SchemaVersion);
	EXPECT_EQ(Prior->GetEntries().front().Path.back().FieldName, FName("SourcePath"));
	FArchiveState Filtered;
	Filtered.bFilterEditorOnly = true;
	const FPackageOverrideRestore RejectFiltered = [&](FPackageLoadContext& Load, std::unique_ptr<FOverriddenPropertyRestoreContext> Evidence) -> void {
		if (!Evidence) return Load.Fail(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Missing fallback context."});
		EXPECT_FALSE(Evidence->IsEligible());
		EXPECT_EQ(Evidence->GetFallbackReason(), EOverrideRestoreFallbackReason::FilteredContext);
		EXPECT_FALSE(FOverridableManager::RestoreOverriddenPropertyOperation(std::move(Evidence), &Diagnostic));
		return;
	};
	ASSERT_TRUE(ReadPackageExportForTest(*Fast, std::span{&Field, 1}, Linker, Objects, {}, Filtered, RejectFiltered));
	EXPECT_EQ(FOverridableManager::GetOverriddenProperties(*Fast), Published);
	std::unique_ptr<FOverriddenPropertyRestoreContext> Escaped;
	const FPackageOverrideRestore Escape = [&](FPackageLoadContext& Load, std::unique_ptr<FOverriddenPropertyRestoreContext> Evidence) -> void {
		EXPECT_TRUE(Evidence && Evidence->IsEligible());
		Escaped = std::move(Evidence);
		return;
	};
	ASSERT_TRUE(ReadPackageExportForTest(*Fast, std::span{&Field, 1}, Linker, Objects, {}, {}, Escape));
	ASSERT_TRUE(Escaped);
	EXPECT_FALSE(Escaped->IsEligible());
	EXPECT_FALSE(FOverridableManager::RestoreOverriddenPropertyOperation(std::move(Escaped), &Diagnostic));
	EXPECT_EQ(FOverridableManager::GetOverriddenProperties(*Fast), Published);
	Field.FieldName = "Missing";
	bObserved = false;
	EXPECT_FALSE(ReadPackageExportForTest(*Fast, std::span{&Field, 1}, Linker, Objects, {}, {}, Publish));
	EXPECT_FALSE(bObserved);
	EXPECT_EQ(FOverridableManager::GetOverriddenProperties(*Fast), Published);
}

TEST(FPackageAssetTests, ObservedNestedContainerReplacementsMatchStrictNormalization)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackagePath PackagePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ObservedContainers", PackagePath));
	DObservedMathAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(PackagePath, Source));
	struct FCleanup
	{
		DPackage* Package;
		~FCleanup() { MarkObjectHierarchyAsGarbage(Package); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Cleanup{Source->GetPackage()};
	Source->Vector = FVector3(7.0, 0.0, 0.0);
	Source->Values = {FVector3(2.0)};
	Source->Map.emplace("entry", FVector3(3.0));
	const auto Owner = Source->GetClass()->GetQualifiedName();
	auto FieldPath = [&](const char* Name) { return FAuthoredOverridePath{FAuthoredOverridePathToken::Field(Owner, Name)}; };
	auto VectorPath = FieldPath("Vector");
	VectorPath.push_back(FAuthoredOverridePathToken::Field("Durin::FVector3", "x"));
	ASSERT_TRUE(FOverridableManager::OverrideProperty(*Source, VectorPath));
	for (const char* Name : {"Values", "Map", "Fixed"}) ASSERT_TRUE(FOverridableManager::OverrideProperty(*Source, FieldPath(Name)));
	FAssetPackageEncodedClosure Encoded;
	const auto Written = TaggedPackage::GetCodec().Write(Source->GetPackage(), Encoded, EDefaultDeltaMode::NoDelta, {});
	ASSERT_TRUE(Written) << Written.Message;
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Encoded.PackageBytes, Encoded.BulkBytes, PackagePath, Linker));
	ASSERT_EQ(Linker.Exports.size(), 1u);
	auto& Fields = Linker.Exports.front().Properties;
	const auto Vector = *std::ranges::find(Fields, "Vector", &ObjectPackage::FPropertyTag::FieldName);
	std::vector<FAuthoredOverrideEntry> StrictEntries{{VectorPath}};
	for (auto& Field : Fields)
	{
		if (Field.FieldName == "Vector") continue;
		Field.Provenance = ObjectPackage::EPropertyProvenance::Explicit;
		const bool bMap = Field.FieldName == "Map";
		Field.Type.Children[bMap ? 1 : 0] = Vector.Type;
		if (bMap) Field.Value.Elements[1] = Vector.Value;
		else for (auto& Value : Field.Value.Elements) Value = Vector.Value;
		for (auto& Schema : Linker.Schemas)
			if (Schema.QualifiedName == Field.DeclaringType)
				for (auto& Descriptor : Schema.Fields)
					if (Descriptor.Name == Field.FieldName) Descriptor.Type = Field.Type;
		const size_t Count = bMap ? 1 : Field.Value.Elements.size();
		for (size_t Index = 0; Index < Count; ++Index)
		{
			auto Path = FieldPath(Field.FieldName.c_str());
			if (bMap)
			{
				FByteBuffer Token;
				ASSERT_TRUE(ObjectPackage::BuildCanonicalMapKeyToken(Field.Type.Children[0], Field.Value.Elements[0], Token));
				Path.push_back(FAuthoredOverridePathToken::MapValue(std::move(Token)));
			}
			else Path.push_back(Field.FieldName == "Fixed" ? FAuthoredOverridePathToken::FixedArrayElement(Index)
				: FAuthoredOverridePathToken::ArrayElement(Index));
			Path.push_back(VectorPath.back());
			StrictEntries.push_back({std::move(Path)});
		}
	}
	TStrongObjectPtr<DObservedMathAssetForTest> Fast(NewObject<DObservedMathAssetForTest>());
	TStrongObjectPtr<DObservedMathAssetForTest> Strict(NewObject<DObservedMathAssetForTest>());
	DObject* Objects[] = {Fast.Get()};
	const FPackageOverrideRestore Restore = [&](FPackageLoadContext& Load, std::unique_ptr<FOverriddenPropertyRestoreContext> Context) -> void {
		if (!Context || !Context->IsEligible()) return Load.Fail(Durin::UnifiedError::FError{Durin::AssetLoadErrors::UnsupportedProperty, "Expected pure reflected container proof."});
		if (!FOverridableManager::RestoreOverriddenPropertyOperation(std::move(Context)))
			Load.Fail(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Observed restore failed."});
	};
	const auto Loaded = ReadPackageExportForTest(*Fast, Fields, Linker, Objects, {}, {}, Restore);
	ASSERT_TRUE(Loaded) << (Loaded ? std::string{} : Loaded.error().ToString());
	ASSERT_TRUE(ReadPackageExportForTest(*Strict, Fields, Linker, Objects, {}));
	FAuthoredOverrideValidationWork Work;
	ASSERT_TRUE(FOverridableManager::RestoreOverriddenPropertyOperation(*Strict, StrictEntries, nullptr, &Work));
	EXPECT_EQ(Work.FullCaptures, 2u);
	const auto FastState = FOverridableManager::GetOverriddenProperties(*Fast);
	const auto StrictState = FOverridableManager::GetOverriddenProperties(*Strict);
	ASSERT_TRUE(FastState && StrictState);
	ASSERT_EQ(FastState->GetEntries().size(), 4u);
	ASSERT_EQ(FastState->GetEntries().size(), StrictState->GetEntries().size());
	for (size_t Index = 0; Index < FastState->GetEntries().size(); ++Index)
		EXPECT_EQ(CompareAuthoredOverridePaths(FastState->GetEntries()[Index].Path, StrictState->GetEntries()[Index].Path), std::strong_ordering::equal);
	EXPECT_EQ(Fast->Vector, Strict->Vector);
	EXPECT_EQ(Fast->Values, Strict->Values);
	EXPECT_EQ(Fast->Map, Strict->Map);
	EXPECT_EQ(Fast->Fixed[0], Strict->Fixed[0]);
	EXPECT_EQ(Fast->Fixed[1], Strict->Fixed[1]);
}

TEST(FPackageAssetTests, LoadSchemaBindingsReuseOnlyTheirNormalizedSchemaSnapshot)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate::LinkerSchema;
	Testing::InitializeDObjectSystemForTests();
	ObjectPackage::FLinkerTables Linker;
	Linker.Schemas.push_back({"Tests::NativeProjection", {{"Count", {.Kind = ObjectPackage::EValueKind::I32}}}});
	FLoadSchemaBindings Bindings(Linker, true);
	const auto& Schema = Linker.Schemas.front();
	const auto* First = Bindings.FindProperty(Schema, "Count");
	ASSERT_NE(First, nullptr);
	EXPECT_EQ(First->Match.Route, EPropertyLoadRoute::Incompatible);
	EXPECT_EQ(Bindings.FindProperty(Schema, "Count"), First);
	EXPECT_EQ(Bindings.GetBuildCount(), 1u);
	EXPECT_EQ(Bindings.GetReuseCount(), 1u);
	EXPECT_EQ(Bindings.FindProperty(Schema, "Missing"), nullptr);
	const auto Foreign = Schema;
	EXPECT_EQ(Bindings.FindProperty(Foreign, "Count"), nullptr);
	FLoadSchemaBindings ReloadBindings(Linker, true);
	EXPECT_NE(ReloadBindings.FindProperty(Schema, "Count"), First);
	EXPECT_EQ(ReloadBindings.GetBuildCount(), 1u);
	EXPECT_EQ(ReloadBindings.GetReuseCount(), 0u);
	FLoadSchemaBindings Unmeasured(Linker);
	ASSERT_NE(Unmeasured.FindProperty(Schema, "Count"), nullptr);
	ASSERT_NE(Unmeasured.FindProperty(Schema, "Count"), nullptr);
	EXPECT_EQ(Unmeasured.GetBuildCount(), 0u);
	EXPECT_EQ(Unmeasured.GetReuseCount(), 0u);
}

TEST(FPackageAssetTests, SchemaInspectionRetainsFailedReadEvidence)
{
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/FailingRead", Path));
	FFailingPackageReadHandle Handle;
	FPackageSchemaInspection Inspection;
	FPackageSchemaReadStats Stats;
	const auto Result = InspectAssetPackageSchema(
		Handle, Path, FReflectionSchemaCatalog::Capture(), Inspection, &Stats);
	EXPECT_TRUE(Stats.bReadFailed);
	ASSERT_FALSE(Result);
	EXPECT_TRUE(Result.error().Is(PackageReadErrors::IoError));
	EXPECT_NE(Result.error().GetMessage().find("offset 0"), std::string::npos);
	EXPECT_NE(Result.error().GetMessage().find(std::format("size {}", BinaryEnvelopePreambleBytes)), std::string::npos);
	const auto Cook = ToCookInputResult(Result);
	EXPECT_EQ(Cook.Status, ECookInputStatus::IoError);
	ASSERT_NE(Cook.GetError(), nullptr);
	EXPECT_TRUE(Cook.GetError()->Is(PackageReadErrors::IoError));
}


TEST(FPackageAssetTests, ByteSourceClearsOptionalDiagnosticAfterSuccessfulRead)
{
	using namespace Durin;
	FByteBuffer Bytes(8);
	AssetPrivate::FMemoryAssetPackageByteSource Source(Bytes);
	FByteBuffer Output(4);
	std::optional<UnifiedError::FError> Error;
	EXPECT_FALSE(Source.ReadAt(7, Output, &Error));
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(PackageReadErrors::CorruptFile));
	EXPECT_FALSE(Source.ReadAt(7, Output));
	EXPECT_TRUE(Source.ReadAt(2, Output, &Error));
	EXPECT_FALSE(Error);
}

TEST(FPackageAssetTests, AuthoredBulkFailureRetainsNativeIdentityAndRoute)
{
	using namespace Durin;
	const FEditorBulkDataStorageError Native{.Code = EEditorBulkDataStorageError::TruncatedField,
		.ObjectId = 17, .ObjectPath = "/TestAssets/NativeBulk.Asset", .FieldRoute = {"Source", "Bytes"},
		.StructName = "SourceData", .Depth = 2, .SourceFormatVersion = 12,
		.Index = 3, .Actual = 4, .Expected = 16};
	const auto Error = ToError(Native);
	EXPECT_TRUE(Error.Is({"EditorBulkDataStorage", "TruncatedField"}));
	EXPECT_TRUE(std::ranges::any_of(Error.GetContexts(), [](const auto& C) { return C.Key == "object id" && C.Value == "17"; }));
	EXPECT_EQ(std::ranges::count_if(Error.GetContexts(), [](const auto& C) { return C.Key == "field"; }), 2);
	const auto File = ToError(FEditorBulkDataStorageError{.Code = EEditorBulkDataStorageError::FileSystem,
		.Path = "native.dbulk", .SystemError = std::make_error_code(std::errc::permission_denied)});
	EXPECT_TRUE(File.Is({"File", "IoError"}));
	EXPECT_NE(File.GetMessage().find("native.dbulk"), std::string::npos);
	EXPECT_NE(File.GetMessage().find(std::make_error_code(std::errc::permission_denied).message()), std::string::npos);
}
TEST(FPackageAssetTests, CompatibilityAuditRetainsIoCauseWithoutLoadingObjects)
{
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UnifiedAuditMissing", Path));
	const auto File = Testing::GetTestWorkDirectory() / "UnifiedAuditMissing.dasset";
	ASSERT_FALSE(std::filesystem::exists(File));
	const auto Before = GDObjectArray.GetAll(EObjectQueryScope::IncludeTemplates).size();
	const auto Result = ProbeAssetPackageCompatibility(
		{.PackagePath = Path, .PhysicalPath = File.generic_string()},
		FReflectionCompatibilityCatalog::Capture());
	ASSERT_TRUE(Result.Record);
	EXPECT_EQ(Result.Record->Inspection, EAssetCompatibilityInspection::Failed);
	ASSERT_EQ(Result.Record->Findings.size(), 1u);
	const auto& Finding = Result.Record->Findings.front();
	EXPECT_EQ(Finding.Code, EAssetCompatibilityFindingCode::IoFailure);
	ASSERT_TRUE(Finding.Cause);
	EXPECT_TRUE(Finding.Cause->Is(PackageReadErrors::IoError));
	EXPECT_TRUE(std::ranges::any_of(Finding.Cause->GetContexts(), [&](const auto& Context) {
		return Context.Key == "file" && Context.Value == File.generic_string();
	}));
	EXPECT_EQ(GDObjectArray.GetAll(EObjectQueryScope::IncludeTemplates).size(), Before);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST(FPackageAssetTests, SaveOmitsTransientSubtreesAndTheirHardReferences)
{
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TransientSubtree", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Runtime = NewObject<DPackageAssetForTest>(Asset, "Runtime", EObjectFlags::Transient);
	auto* Child = NewObject<DPackageAssetForTest>(Runtime, "Child");
	auto* Persistent = NewObject<DPackageAssetForTest>(Asset, "Persistent");
	Asset->ExternalReference = Child;
	Persistent->ExternalReference = Runtime;
	auto Saved = SavePackageDetailed(Asset->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	EXPECT_EQ(Asset->ExternalReference, Child);
	EXPECT_EQ(Persistent->ExternalReference, Runtime);
	FByteBuffer Bytes;
	auto BytesRead = FFileHelper::LoadFileToArray(FindPackageExact(Path)->PhysicalPath);
	ASSERT_TRUE(BytesRead) << BytesRead.error().GetMessage();
	Bytes = std::move(*BytesRead);
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	// Both persistent objects also construct their own default child.
	EXPECT_EQ(Linker.Exports.size(), 4u);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	DObject* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Cast<DPackageAssetForTest>(Loaded)->ExternalReference, nullptr);
	const auto Children = GDObjectArray.GetObjectsWithOuter(Loaded, EObjectQueryScope::LiveOnly);
	ASSERT_EQ(Children.size(), 2u);
	const auto Found = std::ranges::find(Children, FName("Persistent"), &DObject::GetFName);
	ASSERT_NE(Found, Children.end());
	EXPECT_EQ(Cast<DPackageAssetForTest>(*Found)->ExternalReference, nullptr);
}

TEST(FPackageAssetTests, RemovedAuthoredFieldsDoNotLoadDependenciesOrRewriteSourceUntilSave)
{
	std::optional<Durin::UnifiedError::FError> ResultError;
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path, TargetPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/RemovedFields", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ObsoleteDependency", TargetPath));
	DPackageAssetForTest* Source = nullptr;
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Value = 71;
	Source->Label = "preserved";
	Source->ExternalReference = Target;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		RenameSchemaTestField(Linker, "Tests::DPackageAssetForTest", "Value", "RetiredValue");
		RenameSchemaTestField(Linker, "Tests::DPackageAssetForTest", "ExternalReference", "RetiredReference");
	}));
	const auto SourceFile = FindPackageExact(Path)->PhysicalPath;
	const auto TargetFile = FindPackageExact(TargetPath)->PhysicalPath;
	FByteBuffer Before, After;
	auto BeforeRead = FFileHelper::LoadFileToArray(SourceFile);
	ASSERT_TRUE(BeforeRead) << BeforeRead.error().GetMessage();
	Before = std::move(*BeforeRead);
	RestartAssetRuntimeForTests();
	ASSERT_TRUE(std::filesystem::remove(TargetFile));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	DPackage* Loaded = nullptr;
	FAssetLoadReport Report;
	const auto Result = LoadPackage(Path, &Report, &ResultError);
	Loaded = Result;
	ASSERT_TRUE(Result) << (*ResultError);
	auto* Asset = Cast<DPackageAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(Asset->Value, 0);
	EXPECT_EQ(Asset->Label, "preserved");
	EXPECT_EQ(Asset->ExternalReference.Get(), nullptr);
	EXPECT_EQ(Report.DiscardedFieldCount, 2u);
	EXPECT_FALSE(Loaded->IsDirty());
	EXPECT_TRUE(Loaded->IsCanonicalResaveRecommended());
	EXPECT_EQ(FindPackage(TargetPath.GetView()), nullptr);
	auto AfterRead = FFileHelper::LoadFileToArray(SourceFile);
	ASSERT_TRUE(AfterRead) << AfterRead.error().GetMessage();
	After = std::move(*AfterRead);
	EXPECT_EQ(Before, After);
	FPackageSchemaInspection Inspection;
	AssetPrivate::FMemoryAssetPackageByteSource ByteSource(Before);
	ASSERT_TRUE(AssetPrivate::TaggedPackage::GetCodec().InspectSchema(ByteSource, Path,
		FReflectionSchemaCatalog::Capture(), Inspection, nullptr, false, {}));
	EXPECT_EQ(Inspection.Status, EPackageSchemaStatus::Compatible);
	EXPECT_EQ(std::ranges::count(Inspection.Issues, EPackageSchemaIssueCode::UnknownField,
		&FPackageSchemaIssue::Code), 2);
	ASSERT_TRUE(SavePackage(Loaded));
	auto AfterRead2 = FFileHelper::LoadFileToArray(SourceFile);
	ASSERT_TRUE(AfterRead2) << AfterRead2.error().GetMessage();
	After = std::move(*AfterRead2);
	EXPECT_NE(Before, After);
	RestartAssetRuntimeForTests();
	Report = {};
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, &Report, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Report.DiscardedFieldCount, 0u);
	EXPECT_FALSE(Loaded->IsCanonicalResaveRecommended());
}

TEST(FPackageAssetTests, RemovedNestedFieldsInStructArraysAreOmittedFromAuthoredIntent)
{
	std::optional<Durin::UnifiedError::FError> ResultError;
	InitializeAssetTests();
	using namespace Durin;
	(void)DContainerMigrationAssetForTest::StaticClass();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/RemovedNestedFields", Path));
	DContainerMigrationAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Values = {{11.0f, 0}, {22.0f, 0}};
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		RenameSchemaTestField(Linker, "Tests::FMigratingValue", "Value", "RetiredValue");
	}));
	RestartAssetRuntimeForTests();
	DPackage* Loaded = nullptr;
	FAssetLoadReport Report;
	const auto Result = LoadPackage(Path, &Report, &ResultError);
	Loaded = Result;
	ASSERT_TRUE(Result) << (*ResultError);
	auto* Asset = Cast<DContainerMigrationAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
	ASSERT_NE(Asset, nullptr);
	ASSERT_EQ(Asset->Values.size(), 2u);
	EXPECT_EQ(Asset->Values[0].Value, 0.0f);
	EXPECT_EQ(Asset->Values[1].Value, 0.0f);
	EXPECT_EQ(Report.DiscardedFieldCount, 2u);
	ASSERT_TRUE(SavePackage(Loaded));
	RestartAssetRuntimeForTests();
	Report = {};
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, &Report, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Report.DiscardedFieldCount, 0u);
}

TEST(FPackageAssetTests, CurrentFieldTypeMismatchIsNotDiscarded)
{
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ChangedFieldType", Path));
	DPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Value = 13;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		for (auto& Schema : Linker.Schemas)
			if (Schema.QualifiedName == "Tests::DPackageAssetForTest")
				for (auto& Field : Schema.Fields)
					if (Field.Name == "Value") Field.Type = {.Kind = ObjectPackage::EValueKind::F32};
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties)
				if (Property.FieldName == "Value")
				{
					Property.Type = {.Kind = ObjectPackage::EValueKind::F32};
					Property.Value = {.FloatingBits = std::bit_cast<uint32>(13.0f)};
				}
	}));
	RestartAssetRuntimeForTests();
	DPackage* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::UnsupportedProperty));
	}
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
}

TEST(FPackageAssetTests, HistoricalRoutesStillConvertAndRejectIncompatibleStoredTypes)
{
	using namespace Durin;
	for (const bool bWrongType : {false, true})
	{
		std::optional<Durin::UnifiedError::FError> ResultError;
		InitializeAssetTests();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/HistoricalRoute", Path));
		DSchemaMigrationAssetForTest* Source = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
		Source->Anchor = 19;
		ASSERT_TRUE(SavePackage(Source->GetPackage()));
		ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [&](auto& Linker) {
			const ObjectPackage::FSerializedType Type{.Kind = bWrongType
				? ObjectPackage::EValueKind::String : ObjectPackage::EValueKind::I32};
			ObjectPackage::FSerializedValue Value;
			if (bWrongType) Value.Text = "invalid";
			else Value.Signed = 7;
			for (auto& Schema : Linker.Schemas)
				if (Schema.QualifiedName == "Tests::DSchemaMigrationAssetForTest")
					Schema.Fields.push_back({"Left", Type, 0});
			Linker.Exports.front().Properties.push_back({
				.DeclaringType = "Tests::DSchemaMigrationAssetForTest", .FieldName = "Left",
				.Type = Type, .Value = Value});
		}));
		RestartAssetRuntimeForTests();
		DPackage* Loaded = nullptr;
		FAssetLoadReport Report;
		FAssetLoadAudit Audit;
		FScopedAssetLoadAudit AuditScope(Audit);
		const auto Result = LoadPackage(Path, &Report, &ResultError);
		Loaded = Result;
		if (bWrongType)
		{
			EXPECT_FALSE(Result);
			EXPECT_EQ(Loaded, nullptr);
			continue;
		}
		ASSERT_TRUE(Result) << (*ResultError);
		auto* Asset = Cast<DSchemaMigrationAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
		ASSERT_NE(Asset, nullptr);
		EXPECT_EQ(Asset->Anchor, 19);
		EXPECT_EQ(Asset->Merged, 7);
		EXPECT_EQ(Report.DiscardedFieldCount, 0u);
		ASSERT_EQ(Audit.DeprecatedRouteEvidence.size(), 1u);
		EXPECT_EQ(Audit.DeprecatedRouteEvidence.front().DeprecatedPropertyName, "Left_DEPRECATED");
	}
}

TEST(FPackageAssetTests, LegacyFieldNormalizationPreservesCallbackMutationsAndSourceBytes)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	std::optional<Durin::UnifiedError::FError> OrdinaryError;
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LegacyFieldIdentity", Path));
	DPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Value = 173;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		for (auto& Schema : Linker.Schemas)
			if (Schema.QualifiedName == "Tests::DPackageAssetForTest")
				for (auto& Field : Schema.Fields) if (Field.Name == "Value") Field.Name = "LegacyValue";
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties)
				if (Property.FieldName == "Value") Property.FieldName = "LegacyValue";
	}));
	const auto File = Testing::GetTestWorkDirectory() / "Assets" / "LegacyFieldIdentity.dasset";
	const auto Before = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Before);
	RestartAssetRuntimeForTests();
	struct FReset { ~FReset() { GAuthoredLoadProbe = {}; GAuthoredPostLoadProbe = {}; } } Reset;
	GAuthoredLoadProbe = [](DObject& Object, FArchive&) {
		ReportAssetLoadMutation(&Object, "Tests.Deserialize", "Deserialize observation");
	};
	GAuthoredPostLoadProbe = [](DObject& Object) {
		ReportAssetLoadMutation(&Object, "Tests.PostLoad", "PostLoad observation");
	};
	FAssetLoadReport Report;
	const auto Ordinary = LoadPackage(Path, &Report, &OrdinaryError);
	ASSERT_TRUE(Ordinary);
	EXPECT_EQ(Report.CanonicalizedIdentityCount, 1u);
	EXPECT_EQ(Report.NonUpgradeMutationCount, 2u);
	EXPECT_TRUE(Ordinary->IsCanonicalResaveRecommended());
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	FAssetLoadAudit Audit;
	FScopedAssetLoadAudit AuditScope(Audit);
	const auto Loaded = LoadPackage(Path, &Report, &LoadedError);
	ASSERT_TRUE(Loaded) << (*LoadedError);
	auto* Asset = Cast<DPackageAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(Asset->Value, 173);
	ASSERT_EQ(Audit.CanonicalizationEvidence.size(), 1u);
	EXPECT_EQ(Audit.CanonicalizationEvidence.front().StoredIdentity, "LegacyValue");
	EXPECT_EQ(Audit.CanonicalizationEvidence.front().CurrentIdentity, "Value");
	ASSERT_EQ(Audit.Mutations.size(), 2u);
	EXPECT_EQ(Audit.Mutations[0].HandlerId, "Tests.Deserialize");
	EXPECT_EQ(Audit.Mutations[1].HandlerId, "Tests.PostLoad");
	const auto After = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(After);
	EXPECT_EQ(*Before, *After);
}

TEST(FPackageAssetTests, NestedLegacyFieldsNormalizeForDeltaAndCompleteValues)
{
	using namespace Durin;
	for (auto Mode : {EAssetPackageSaveMode::Delta, EAssetPackageSaveMode::Complete})
	{
		std::optional<Durin::UnifiedError::FError> LoadedError;
		InitializeAssetTests();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NestedLegacyField", Path));
		DContainerMigrationAssetForTest* Source = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
		Source->Values = {{11.0f, 0}, {22.0f, 0}};
		ASSERT_TRUE(SavePackage(Source->GetPackage(), {.Mode = Mode}));
		ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
			for (auto& Schema : Linker.Schemas)
				if (Schema.QualifiedName == "Tests::FMigratingValue")
					for (auto& Field : Schema.Fields) if (Field.Name == "Value") Field.Name = "LegacyNestedValue";
			for (auto& Export : Linker.Exports)
				for (auto& Property : Export.Properties)
					if (Property.FieldName == "Values")
						for (auto& Element : Property.Value.Elements)
							for (auto& Name : Element.FieldNames) if (Name == "Value") Name = "LegacyNestedValue";
		}));
		RestartAssetRuntimeForTests();
		FAssetLoadReport Report;
		FAssetLoadAudit Audit;
		FScopedAssetLoadAudit AuditScope(Audit);
		const auto Loaded = LoadPackage(Path, &Report, &LoadedError);
		ASSERT_TRUE(Loaded) << (*LoadedError);
		auto* Asset = Cast<DContainerMigrationAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
		ASSERT_NE(Asset, nullptr);
		ASSERT_EQ(Asset->Values.size(), 2u);
		EXPECT_FLOAT_EQ(Asset->Values[0].Value, 11.0f);
		EXPECT_FLOAT_EQ(Asset->Values[1].Value, 22.0f);
		EXPECT_EQ(Report.DiscardedFieldCount, 0u);
		EXPECT_TRUE(Audit.DeprecatedRouteEvidence.empty());
		ASSERT_EQ(Audit.CanonicalizationEvidence.size(), 1u);
		EXPECT_EQ(Audit.CanonicalizationEvidence.front().StoredIdentity, "LegacyNestedValue");
	}
}

TEST(FPackageAssetTests, CanonicalFieldIdentityCollisionsRejectBeforeSkeletonConstruction)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CollidingFieldIdentity", Path));
	DPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Value = 7;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		for (auto& Schema : Linker.Schemas)
			if (Schema.QualifiedName == "Tests::DPackageAssetForTest")
			{
				const auto Field = std::ranges::find(Schema.Fields, "Value", &ObjectPackage::FSerializedField::Name);
				ASSERT_NE(Field, Schema.Fields.end());
				auto Alias = *Field;
				Alias.Name = "LegacyValue";
				Schema.Fields.push_back(std::move(Alias));
			}
	}));
	RestartAssetRuntimeForTests();
	const uint32 Before = GPackageAssetPostLoadCount;
	const auto Loaded = LoadPackage(Path, nullptr, &LoadedError);
	ASSERT_FALSE(Loaded);
	ASSERT_TRUE(LoadedError);
	EXPECT_TRUE(LoadedError->Is(PackageReadErrors::CorruptFile));
	EXPECT_EQ(GPackageAssetPostLoadCount, Before);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST(FPackageAssetTests, PreparedLinkerTablesKeepBatchPropertyRoutesIndependentOfInputLifetime)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	std::array<FPackageGraphSource, 2> Sources;
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		auto& Source = Sources[Index];
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/SchemaPlan{}", Index), Source.PackagePath));
		DContainerMigrationAssetForTest* Live = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source.PackagePath, Live));
		Live->Values = {{11.0f, 0}, {22.0f, 0}};
		ASSERT_TRUE(SavePackage(Live->GetPackage()));
		if (Index == 1)
			ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Source.PackagePath, [](auto& Linker) {
				RenameSchemaTestField(Linker, "Tests::FMigratingValue", "Value", "RetiredValue");
			}));
		const auto File = Testing::GetTestWorkDirectory() / "Assets" / std::format("SchemaPlan{}.dasset", Index);
		auto Storage = FPreparedPackageResource::Read(Source.PackagePath, File, 1024 * 1024);
		ASSERT_TRUE(Storage);
		Source.Storage = std::move(*Storage);
		Live->Values[0].Value = 99.0f;
	}
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DContainerMigrationAssetForTest::StaticClass(), DObject::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	const auto Result = PreparePackageGraphs(Sources, Options, Graphs);
	ASSERT_TRUE(Result) << FormatPackageGraphPrepareError(Result);
	Sources = {};
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(Graphs.size(), 2u);
	for (size_t Index = 0; Index < Graphs.size(); ++Index)
	{
		auto* Package = Graphs[Index].GetPackage();
		auto* Asset = Cast<DContainerMigrationAssetForTest>(Package->FindTopLevelAsset(
			FName(Package->GetPackagePathIdentity().GetPackageName())));
		ASSERT_NE(Asset, nullptr);
		ASSERT_EQ(Asset->Values.size(), 2u);
		EXPECT_FLOAT_EQ(Asset->Values[0].Value, Index == 0 ? 11.0f : 0.0f);
		EXPECT_FLOAT_EQ(Asset->Values[1].Value, Index == 0 ? 22.0f : 0.0f);
		EXPECT_EQ(Graphs[Index].GetReport().DiscardedFieldCount, Index == 0 ? 0u : 2u);
	}
}

TEST(FPackageAssetTests, CurrentNestedFieldTypeMismatchIsNotDiscarded)
{
	InitializeAssetTests();
	using namespace Durin;
	(void)DContainerMigrationAssetForTest::StaticClass();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ChangedNestedType", Path));
	DContainerMigrationAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Values = {{11.0f, 0}, {22.0f, 0}};
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		const ObjectPackage::FSerializedType Type{.Kind = ObjectPackage::EValueKind::String};
		for (auto& Schema : Linker.Schemas)
			if (Schema.QualifiedName == "Tests::FMigratingValue")
				for (auto& Field : Schema.Fields)
					if (Field.Name == "Value") Field.Type = Type;
		for (auto& Property : Linker.Exports.front().Properties)
			if (Property.FieldName == "Values")
			{
				ASSERT_EQ(Property.Type.Children.size(), 1u);
				ASSERT_EQ(Property.Type.Children[0].Children.size(), 1u);
				Property.Type.Children[0].Children[0] = Type;
				for (auto& Element : Property.Value.Elements)
				{
					Element.Elements[0] = {.Text = "invalid"};
					if (Element.FieldTypes) (*Element.FieldTypes)[0] = Type;
				}
				for (auto& Schema : Linker.Schemas)
					if (Schema.QualifiedName == Property.DeclaringType)
						for (auto& Field : Schema.Fields)
							if (Field.Name == Property.FieldName) Field.Type = Property.Type;
			}
	}));
	RestartAssetRuntimeForTests();
	DPackage* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::UnsupportedProperty));
	}
	EXPECT_EQ(Loaded, nullptr);
}

TEST(FPackageAssetTests, RemovedFieldsDoNotRelaxWireOrCookedConsumptionValidation)
{
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/RemovedFieldValidation", Path));
	DPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Value = 8;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		RenameSchemaTestField(Linker, "Tests::DPackageAssetForTest", "Value", "RetiredValue");
	}));
	FByteBuffer Bytes;
	auto BytesRead = FFileHelper::LoadFileToArray(FindPackageExact(Path)->PhysicalPath);
	ASSERT_TRUE(BytesRead) << BytesRead.error().GetMessage();
	Bytes = std::move(*BytesRead);
	RestartAssetRuntimeForTests();
	const auto& Codec = AssetPrivate::TaggedPackage::GetCodec();
	DPackage* Loaded = nullptr;
	const AssetPrivate::FAssetPackageReadContext Cooked{.PackageBytes = Bytes,
		.PackagePath = Path, .PhysicalPackageBytes = Bytes.size(), .bCooked = true};
	EXPECT_FALSE(Codec.Load(Cooked, Loaded, nullptr, {}, {}));
	EXPECT_EQ(Loaded, nullptr);
	Bytes.back() ^= std::byte{1};
	const auto Result = Codec.Load({Bytes, {}, Path, Bytes.size()}, Loaded, nullptr, {}, {});
	EXPECT_FALSE(Result);
	EXPECT_EQ(Loaded, nullptr);
}

TEST(FPackageAssetTests, ByteToolRawScalarKindsMatchThePayloadContract)
{
	using enum Durin::DurinCodeGen::EPropertyGenFlags;
	constexpr std::array RawScalarKinds{
		Bool,
		Int8, Int16, Int32, Int64,
		UInt8, UInt16, UInt32, UInt64,
		Float, Double,
		Enum,
		Byte,
	};

	for (const auto Kind : Durin::DurinCodeGen::AllPropertyKinds)
	{
		const bool bExpected = std::ranges::find(RawScalarKinds, Kind) != RawScalarKinds.end();
		EXPECT_EQ(Durin::AssetPrivate::IsByteToolRawScalarKind(Kind), bExpected);
	}
	EXPECT_FALSE(Durin::AssetPrivate::IsByteToolRawScalarKind(Count));
}

TEST(FPackageAssetTests, RedirectorFixupRewritesHardSoftAndExternalOccurrencesBeforeDeletion)
{
#if DURIN_WITH_EDITOR
	RunRedirectorFixupRewritesHardSoftAndExternalOccurrencesBeforeDeletionTest();
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FEditorBulkDataTests, SharesImmutableBytesAndReplacesTransactionally)
{
	const Durin::FGuid PayloadId{1, 2, 3, 4};
	const std::array Initial{std::byte{1}, std::byte{2}, std::byte{3}};
	Durin::FEditorBulkData First(PayloadId);
	ASSERT_TRUE(First.UpdatePayload(Initial));
	Durin::FEditorBulkData Shared = First;
	const Durin::FSharedByteBuffer FirstPayload = First.GetPayload().GetResult().value();
	const Durin::FSharedByteBuffer SharedPayload = Shared.GetPayload().GetResult().value();
	ASSERT_TRUE(FirstPayload.SharesStorageWith(SharedPayload));
	EXPECT_TRUE(First.Identical(Shared));

	const std::array Replacement{std::byte{9}, std::byte{8}};
	ASSERT_TRUE(Shared.UpdatePayload(Replacement));
	EXPECT_TRUE(std::ranges::equal(First.GetPayload().GetResult().value().GetBytes(), Initial));
	EXPECT_TRUE(std::ranges::equal(Shared.GetPayload().GetResult().value().GetBytes(), Replacement));
	EXPECT_FALSE(First.Identical(Shared));
	EXPECT_TRUE(std::ranges::equal(Shared.GetPayload().GetResult().value().GetBytes(), Replacement));
}

TEST(FPackageAssetTests, PreparedGraphsLoadScopeRetainsOnlyAttemptDependenciesForExplicitAbort)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	std::array<FPackageGraphSource, 2> Sources;
	std::array<DPackageAssetForTest*, 2> Live{};
	std::array<TWeakObjectPtr<DPackage>, 2> Targets;
	std::array<bool, 2> DirtyFlags{};
	FPackagePath DependencyPath, BulkPath, OtherPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrepareOwnedDependency", DependencyPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrepareOwnedBulk", BulkPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrepareUnrelated", OtherPath));
	DPackageAssetForTest* Dependency = nullptr;
	DPackageAssetForTest* Other = nullptr;
	DBulkPackageAssetForTest* Bulk = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BulkPath, Bulk));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OtherPath, Other));
	ASSERT_TRUE(Bulk->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x61})));
	ASSERT_TRUE(SavePackage(Bulk->GetPackage()));
	Dependency->ExternalReference = Bulk;
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	ASSERT_TRUE(SavePackage(Other->GetPackage()));
	Other->Value = 701;
	Other->GetPackage()->MarkDirty();
	Other->SetFlags(Durin::EObjectFlags::Standalone);
	const bool bOtherWasDirty = Other->GetPackage()->IsDirty();
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/PrepareOwnedRoot{}", Index), Sources[Index].PackagePath));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Sources[Index].PackagePath, Live[Index]));
		Targets[Index] = Live[Index]->GetPackage();
		Live[Index]->Value = 31;
		Live[Index]->ExternalReference = Index == 0 ? Dependency : Other;
		ASSERT_TRUE(SavePackage(Live[Index]->GetPackage()));
		const auto File = Testing::GetTestWorkDirectory() / "Assets" / std::format("PrepareOwnedRoot{}.dasset", Index);
		{
			auto ValueResult = FPreparedPackageResource::Read(Sources[Index].PackagePath, File, 1024 * 1024);
			ASSERT_TRUE(ValueResult);
			Sources[Index].Storage = std::move(*ValueResult);
		}
		Live[Index]->ExternalReference = nullptr;
		ASSERT_TRUE(SavePackage(Live[Index]->GetPackage()));
		Live[Index]->Value = 91;
		Live[Index]->GetPackage()->MarkDirty();
	Live[Index]->SetFlags(Durin::EObjectFlags::Standalone);
		DirtyFlags[Index] = Live[Index]->GetPackage()->IsDirty();
	}
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(BulkPath));
	// Emulate a saved dependency change while the edited live graphs stay resident.
	for (size_t Index = 0; Index < Sources.size(); ++Index)
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Sources[Index].Storage.GetMainBytes(),
			Testing::GetTestWorkDirectory() / "Assets" / std::format("PrepareOwnedRoot{}.dasset", Index)));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const auto Resources = GetPackageResourceManager().GetRegisteredPackageCount();
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	for (const bool bCancel : {false, true})
	{
		FPackageLoadTransaction Scope;
		Options.DependencyLoadScope = &Scope;
		bool bCancelled = false;
		Options.IsCancelled = [&] { return bCancelled; };
		Options.ShouldFail = [&](uint64 PackageIndex, ELinkerLoadPhase Phase, uint64) {
			if (PackageIndex != 1 || Phase != ELinkerLoadPhase::ApplyValues) return false;
			bCancelled = bCancel;
			return !bCancel;
		};
		EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status,
			bCancel ? EPackageGraphPrepareStatus::Cancelled : EPackageGraphPrepareStatus::InvalidClosure);
		EXPECT_TRUE(Graphs.empty());
		EXPECT_NE(FindResidentPackage(DependencyPath), nullptr);
		EXPECT_NE(GetPackageResourceManager().FindPackage(BulkPath.ToString()), nullptr);
		EXPECT_FALSE(Scope.Unload()); // saved root edges still protect the loaded closure
		ASSERT_TRUE(Scope.Unload(Targets));
		EXPECT_EQ(FindResidentPackage(DependencyPath), nullptr);
		EXPECT_EQ(FindResidentPackage(BulkPath), nullptr);
		EXPECT_EQ(GetPackageResourceManager().GetRegisteredPackageCount(), Resources);
	}
	FPackageLoadTransaction Scope;
	Options.DependencyLoadScope = &Scope;
	Options.IsCancelled = {};
	Options.ShouldFail = {};
	const auto Result = PreparePackageGraphs(Sources, Options, Graphs);
	ASSERT_TRUE(Result) << FormatPackageGraphPrepareError(Result);
	Dependency = static_cast<DPackageAssetForTest*>(FindResidentPackage(DependencyPath)->GetTopLevelAssets()[0]);
	const auto* Candidate = static_cast<DPackageAssetForTest*>(Graphs[0].GetPackage()->GetTopLevelAssets()[0]);
	EXPECT_EQ(Candidate->ExternalReference.Get(), Dependency);
	EXPECT_FALSE(Scope.Unload(Targets)); // candidate pins still own the dependency
	Graphs.clear();
	Live[0]->ExternalReference = Dependency;
	EXPECT_FALSE(Scope.Unload(Targets)); // real live edge always protects it
	Live[0]->ExternalReference = nullptr;
	TStrongObjectPtr<DObject> EditOwner(Dependency);
	Dependency->GetPackage()->MarkDirty();
	EXPECT_FALSE(Scope.Unload(Targets));
	Dependency->GetPackage()->ClearDirty();
	EditOwner.Reset();
	ASSERT_TRUE(Scope.Unload(Targets));
	EXPECT_EQ(FindResidentPackage(DependencyPath), nullptr);
	EXPECT_EQ(FindResidentPackage(BulkPath), nullptr);
	EXPECT_EQ(GetPackageResourceManager().GetRegisteredPackageCount(), Resources);
	EXPECT_EQ(FindResidentPackage(OtherPath), Other->GetPackage());
	EXPECT_EQ(Other->Value, 701);
	EXPECT_TRUE(Other->GetPackage()->IsDirty());
	EXPECT_EQ(Other->GetPackage()->IsDirty(), bOtherWasDirty);
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		EXPECT_EQ(FindResidentPackage(Sources[Index].PackagePath), Targets[Index].Get());
		EXPECT_EQ(Live[Index]->Value, 91);
		EXPECT_TRUE(Live[Index]->GetPackage()->IsDirty());
		EXPECT_EQ(Live[Index]->GetPackage()->IsDirty(), DirtyFlags[Index]);
		ASSERT_TRUE(SavePackage(Live[Index]->GetPackage()));
		ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Sources[Index].PackagePath));
	}
	Other->GetPackage()->ClearDirty();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(OtherPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(DependencyPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(BulkPath));
}

TEST(FPackageAssetTests, PreparedGraphsRespectTargetAndResidentDependencyProjectionFences)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackageGraphSource Source;
	FPackagePath DependencyPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrepareFencedRoot", Source.PackagePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrepareFencedDependency", DependencyPath));
	DPackageAssetForTest* Live = nullptr;
	DPackageAssetForTest* Dependency = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source.PackagePath, Live));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	Live->ExternalReference = Dependency;
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	ASSERT_TRUE(SavePackage(Live->GetPackage()));
	{
		auto ValueResult = FPreparedPackageResource::Read(Source.PackagePath, Testing::GetTestWorkDirectory() / "Assets" / "PrepareFencedRoot.dasset", 1024 * 1024);
		ASSERT_TRUE(ValueResult);
		Source.Storage = std::move(*ValueResult);
	}
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	ASSERT_TRUE(PreparePackageGraphs(std::span{&Source, 1}, Options, Graphs));
	DPackage* ExistingOutput = Graphs[0].GetPackage();
	for (const auto& Path : {Source.PackagePath, DependencyPath})
	{
		FenceAssetRegistryProjection(std::span{&Path, 1});
		const auto Result = PreparePackageGraphs(std::span{&Source, 1}, Options, Graphs);
		EXPECT_EQ(Result.Status, EPackageGraphPrepareStatus::Busy);
		EXPECT_EQ(Result.PackagePath, Path);
		EXPECT_TRUE(IsAssetRegistryProjectionFenced(Path));
		EXPECT_EQ(Graphs[0].GetPackage(), ExistingOutput);
		ClearAssetRegistryProjectionFence(std::span{&Path, 1});
		Options.ShouldFail = [&](uint64, ELinkerLoadPhase Phase, uint64) {
			if (Phase == ELinkerLoadPhase::ApplyValues) FenceAssetRegistryProjection(std::span{&Path, 1});
			return false;
		};
		EXPECT_EQ(PreparePackageGraphs(std::span{&Source, 1}, Options, Graphs).Status, EPackageGraphPrepareStatus::Busy);
		EXPECT_TRUE(IsAssetRegistryProjectionFenced(Path));
		EXPECT_EQ(Graphs[0].GetPackage(), ExistingOutput);
		Options.ShouldFail = {};
		ClearAssetRegistryProjectionFence(std::span{&Path, 1});
	}
	bool bLastObject = false;
	bool bLateFence = false;
	Options.ShouldFail = [&](uint64, ELinkerLoadPhase Phase, uint64 ObjectIndex) {
		if (Phase == ELinkerLoadPhase::ApplyValues && ObjectIndex == 1) bLastObject = true;
		return false;
	};
	Options.IsCancelled = [&] {
		if (bLastObject && !bLateFence)
		{
			bLateFence = true;
			FenceAssetRegistryProjection(std::span{&Source.PackagePath, 1});
		}
		return false;
	};
	EXPECT_EQ(PreparePackageGraphs(std::span{&Source, 1}, Options, Graphs).Status, EPackageGraphPrepareStatus::Busy);
	EXPECT_TRUE(bLateFence);
	EXPECT_TRUE(IsAssetRegistryProjectionFenced(Source.PackagePath));
	ClearAssetRegistryProjectionFence(std::span{&Source.PackagePath, 1});
	Options.IsCancelled = {};
	Options.ShouldFail = {};
	Graphs.clear();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Source.PackagePath));
	FPackageLoadTransaction Scope;
	Options.DependencyLoadScope = &Scope;
	EXPECT_EQ(PreparePackageGraphs(std::span{&Source, 1}, Options, Graphs).Status, EPackageGraphPrepareStatus::Unsupported);
	EXPECT_EQ(FindResidentPackage(Source.PackagePath), nullptr);
	EXPECT_TRUE(Scope.Unload());
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Source.PackagePath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(DependencyPath));
}

TEST(FPackageAssetTests, ExplicitLoadScopeNeverClaimsPublishedReplacementWhileOldGraphIsAlive)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ScopeGraphReplacement", Path));
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	FPackageLoadTransaction Scope;
	DPackage* Previous = nullptr;
	{
		auto LoadedValue = Scope.LoadPackageDetailed(Path);
		Previous = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	const TWeakObjectPtr<DPackage> WeakPrevious(Previous);
	DPackage* Candidate = CreatePreparedPackage(Path);
	ASSERT_TRUE(Candidate);
	ASSERT_NE(NewObject<DObject>(Candidate, Previous->GetTopLevelAssets()[0]->GetFName(), EObjectFlags::Public), nullptr);
	FObjectGraphReplacement Replacement;
	const FObjectReplacementPackagePair Pair{Previous, Candidate};
	const auto Prepared = Replacement.Prepare(std::span{&Pair, 1});
	ASSERT_TRUE(Prepared) << ToString(Prepared.error());
	ASSERT_TRUE(Replacement.TryCommit());
	EXPECT_TRUE(WeakPrevious.IsValid());
	EXPECT_TRUE(Previous->IsGraphPrivate());
	EXPECT_EQ(FindResidentPackage(Path), Candidate);
	EXPECT_TRUE(Scope.Unload());
	EXPECT_EQ(FindResidentPackage(Path), Candidate);
	EXPECT_FALSE(Candidate->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_TRUE(Replacement.Retire());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(WeakPrevious.IsValid());
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, ExplicitLoadScopeSavedDependencyExceptionDoesNotFollowReloadedOwner)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath OwnerPath, DependencyPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ScopeExceptionOwner", OwnerPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ScopeExceptionDependency", DependencyPath));
	DPackageAssetForTest* Owner = nullptr;
	DObject* Dependency = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	Owner->ExternalReference = Dependency;
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	FPackageLoadTransaction Scope;
	DPackage* Loaded = nullptr;
	{
		auto LoadedValue = Scope.LoadPackageDetailed(DependencyPath);
		Loaded = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(OwnerPath, nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	TStrongObjectPtr<DPackage> DependencyOwner(FindResidentPackage(DependencyPath));
	const TWeakObjectPtr<DPackage> PreviousOwner(Loaded);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_FALSE(PreviousOwner.IsValid());
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(OwnerPath, nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Owner = static_cast<DPackageAssetForTest*>(Loaded->GetTopLevelAssets()[0]);
	TStrongObjectPtr<DPackageAssetForTest> OwnerRoot(Owner);
	Owner->ExternalReference = nullptr;
	EXPECT_FALSE(Scope.Unload(std::span{&PreviousOwner, 1}));
	EXPECT_NE(FindResidentPackage(DependencyPath), nullptr);
	const TWeakObjectPtr<DPackage> CurrentOwner(Loaded);
	DependencyOwner.Reset();
	ASSERT_TRUE(Scope.Unload(std::span{&CurrentOwner, 1}));
	EXPECT_EQ(FindResidentPackage(DependencyPath), nullptr);
	OwnerRoot.Reset();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(OwnerPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(DependencyPath));
}

TEST(FPackageAssetTests, ScheduledResidencyReleasePreservesSharedDependencyUntilLastUserCloses)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath FirstPath, SecondPath, BulkPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ResidencyFirst", FirstPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ResidencySecond", SecondPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ResidencyShared", BulkPath));
	DPackageAssetForTest *First = nullptr, *Second = nullptr;
	DBulkPackageAssetForTest* Bulk = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FirstPath, First));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SecondPath, Second));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BulkPath, Bulk));
	ASSERT_TRUE(Bulk->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x31})));
	First->ExternalReference = Bulk;
	Second->ExternalReference = Bulk;
	ASSERT_TRUE(SavePackage(Bulk->GetPackage()));
	ASSERT_TRUE(SavePackage(First->GetPackage()));
	ASSERT_TRUE(SavePackage(Second->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FirstPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SecondPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(BulkPath));
	const auto ResourceCount = GetPackageResourceManager().GetRegisteredPackageCount();
	auto FirstHandle = GetStreamableManager().RequestSyncLoad(MakeFormerMainObjectPath(FirstPath));
	auto SecondHandle = GetStreamableManager().RequestSyncLoad(MakeFormerMainObjectPath(SecondPath));
	DPackage* LoadedFirst = FirstHandle->GetLoadedPackage();
	DPackage* LoadedSecond = SecondHandle->GetLoadedPackage();
	ASSERT_TRUE(LoadedFirst);
	ASSERT_TRUE(LoadedSecond);
	const auto Resource = GetPackageResourceManager().FindPackage(BulkPath.ToString());
	ASSERT_NE(Resource, nullptr);
	FirstHandle->ReleaseHandle();
	EXPECT_FALSE(FirstHandle->IsActive());
	// Release is legal inside callbacks and does not synchronously collect anything.
	EXPECT_EQ(FindResidentPackage(FirstPath), LoadedFirst);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(FirstPath), nullptr);
	ASSERT_NE(FindResidentPackage(BulkPath), nullptr);
	EXPECT_FALSE(FindResidentPackage(BulkPath)->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_FALSE(Resource->IsRetired());
	SecondHandle->ReleaseHandle();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(SecondPath), nullptr);
	EXPECT_EQ(FindResidentPackage(BulkPath), nullptr);
	EXPECT_TRUE(Resource->IsRetired());
	EXPECT_EQ(GetPackageResourceManager().GetRegisteredPackageCount(), ResourceCount);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(FirstPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(SecondPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(BulkPath));
}

TEST(FPackageAssetTests, StreamableReleaseKeepsOnlyIndependentOwners)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ResidencyStrongUser", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Handle = GetStreamableManager().RequestSyncLoad(MakeFormerMainObjectPath(Path));
	ASSERT_FALSE(Handle->HasError());
	Asset = Cast<DPackageAssetForTest>(Handle->GetLoadedAsset());
	ASSERT_NE(Asset, nullptr);
	DPackage* Package = Asset->GetPackage();
	TStrongObjectPtr<DObject> EditorUser(Asset);
	Handle->ReleaseHandle();
	EXPECT_FALSE(Handle->IsActive());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_EQ(Handle->GetLoadedAsset(), Asset);
	EditorUser.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	EXPECT_EQ(Handle->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Handle->GetLoadedPackage(), nullptr);
	Handle = GetStreamableManager().RequestSyncLoad(FSoftObjectPath(Path));
	ASSERT_FALSE(Handle->HasError());
	Package = Handle->GetLoadedPackage();
	Package->MarkDirty();
	Handle->ReleaseHandle();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, RuntimeDirtyStateDoesNotRetainReleasedDependencies)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath RootPath, DependencyPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ResidencyDirtyRoot", RootPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ResidencyDirtyDependency", DependencyPath));
	DPackageAssetForTest *Root = nullptr, *Dependency = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(RootPath, Root));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	Root->ExternalReference = Dependency;
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	ASSERT_TRUE(SavePackage(Root->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RootPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	auto Handle = GetStreamableManager().RequestSyncLoad(FSoftObjectPath(RootPath));
	ASSERT_FALSE(Handle->HasError());
	FindResidentPackage(DependencyPath)->MarkDirty();
	Handle->GetLoadedPackage()->MarkDirty();
	Handle->ReleaseHandle();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(RootPath), nullptr);
	EXPECT_EQ(FindResidentPackage(DependencyPath), nullptr);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(RootPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(DependencyPath));
}

TEST(FPackageAssetTests, ExplicitLoadScopeRetainsIndependentDependenciesUntilRelease)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath RootPath, BulkPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/FailedScopeRoot", RootPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/FailedScopeBulk", BulkPath));
	DPackageAssetForTest* Root = nullptr;
	DBulkPackageAssetForTest* Bulk = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(RootPath, Root));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BulkPath, Bulk));
	ASSERT_TRUE(Bulk->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x31})));
	Root->ExternalReference = Bulk;
	ASSERT_TRUE(SavePackage(Bulk->GetPackage()));
	ASSERT_TRUE(SavePackage(Root->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RootPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(BulkPath));
	const auto Count = GetPackageResourceManager().GetRegisteredPackageCount();
	FPackageLoadTransaction Scope;
	DPackage* Loaded = nullptr;
	GRejectPackageAssetDeserialize = true;
	const auto Result = Scope.LoadPackageDetailed(RootPath);
	Loaded = Result.value_or(nullptr);
	GRejectPackageAssetDeserialize = false;
	EXPECT_FALSE(Result);
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(FindResidentPackage(RootPath), nullptr);
	ASSERT_NE(FindResidentPackage(BulkPath), nullptr);
	EXPECT_EQ(GetPackageResourceManager().GetRegisteredPackageCount(), Count + 1);
	ASSERT_NE(GetPackageResourceManager().FindPackage(BulkPath.ToString()), nullptr);
	DBulkPackageAssetForTest* Retained = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(BulkPath), nullptr, &LoadedValueError);
		Retained = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Retained, nullptr);
	EXPECT_TRUE(Scope.Unload());
	EXPECT_EQ(FindResidentPackage(BulkPath), nullptr);
	EXPECT_EQ(GetPackageResourceManager().GetRegisteredPackageCount(), Count);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(RootPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(BulkPath));
}

TEST(FPackageAssetTests, TypeDefaultReferencesRemainExplicitAndFailedRepairRollsBack)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	DStruct* Struct = GetDefaultReferenceStruct();
	const std::array Structs{Struct};
	ASSERT_TRUE(Private::CreateDStructDefaultsForBatch(Structs));
	auto* Default = const_cast<AssetStructTest::FDefaultReferenceValue*>(static_cast<const AssetStructTest::FDefaultReferenceValue*>(Struct->GetDefaultValue()));
	ASSERT_NE(Default, nullptr);
	struct FRestore { AssetStructTest::FDefaultReferenceValue* Target; AssetStructTest::FDefaultReferenceValue Original;
		~FRestore() { *Target = Original; AssetStructTest::RejectDefaultReference = false; } } Restore{Default, *Default};
	FPackagePath Path, DependencyPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TypeDefaultReferences", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TypeDefaultDependency", DependencyPath));
	DMathStructAssetForTest* Asset = nullptr;
	DObject* Dependency = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	Default->Reference = Dependency;
	Asset->References = {*Default};
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	{ const auto Report = SavePackageDetailed(Asset->GetPackage()); ASSERT_TRUE(Report) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	FAssetPackageEncodedClosure Encoded;
	ASSERT_TRUE(TaggedPackage::GetCodec().Write(Asset->GetPackage(), Encoded, EDefaultDeltaMode::Enabled, {}));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Encoded.PackageBytes, Encoded.BulkBytes, Path, Linker));
	auto Field = std::ranges::find(Linker.Exports.front().Properties, "References", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Field, Linker.Exports.front().Properties.end());
	auto& Value = Field->Value.Elements[0];
	EXPECT_EQ(Value.Baseline, EArchiveStructBaseline::TypeDefault);
	EXPECT_EQ(Value.FieldNames, (std::vector<std::string>{"Reference", "Required"}));
	EXPECT_EQ(Value.Elements[1].Baseline, EArchiveStructBaseline::Complete);
	EXPECT_EQ(Value.Elements[1].FieldNames.size(), 3u);
	ASSERT_EQ(Linker.Imports.size(), 1u);
	// Neither detached mutation nor construct-free validation may hide reference closure.
	Value.FieldNames.erase(Value.FieldNames.begin());
	Value.Elements.erase(Value.Elements.begin());
	Value.FieldTypes->erase(Value.FieldTypes->begin());
	Value.Provenances.erase(Value.Provenances.begin());
	FByteBuffer Invalid, Bulk;
	EXPECT_FALSE(ObjectPackage::WritePackage(Linker, Invalid, Bulk));
	Default->Reference = nullptr;
	Default->Value = 13;
	Default->Nested = FVector3(4.0, 5.0, 6.0);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	AssetStructTest::RejectDefaultReference = true;
	AssetStructTest::DefaultReferenceCallbacks = 0;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		EXPECT_FALSE(LoadedValue);
	}
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	EXPECT_EQ(AssetStructTest::DefaultReferenceCallbacks, 1u);
	AssetStructTest::RejectDefaultReference = false;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_EQ(Asset->References.size(), 1u);
	EXPECT_EQ(Asset->References[0].Value, 13);
	EXPECT_EQ(Asset->References[0].Nested, Default->Nested);
	EXPECT_EQ(Asset->References[0].Required, FVector3(7.0, 8.0, 9.0));
	ASSERT_NE(Asset->References[0].Reference.Get(), nullptr);
	EXPECT_EQ(Asset->References[0].Reference->GetPackage()->GetPackagePath(), DependencyPath.ToString());
	EXPECT_EQ(AssetStructTest::DefaultReferenceCallbacks, 2u);
	EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
	const std::array Paths{Path, DependencyPath};
	{ const auto Result = Testing::RemoveAssetPackagesForTests(Paths); EXPECT_TRUE(Result) << Result.error().ToString(); }
}

TEST(FPackageAssetTests, TypeDefaultContainersEvolveAndForcedSnapshotsRemainComplete)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	DStruct* Struct = Z_Construct_DStruct_FVector3();
	ASSERT_NE(Struct->GetDefaultValue(), nullptr);
	auto* TypeDefault = const_cast<FVector3*>(static_cast<const FVector3*>(Struct->GetDefaultValue()));
	struct FRestore { FVector3* Target; FVector3 Original; ~FRestore() { *Target = Original; } } Restore{TypeDefault, *TypeDefault};
	*TypeDefault = FVector3(3.0, 4.0, 5.0);
	const std::array Classes{DMathStructAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* CDO = const_cast<DMathStructAssetForTest*>(static_cast<const DMathStructAssetForTest*>(Classes[0]->GetDefaultObject()));
	struct FRestoreArray { DMathStructAssetForTest* Target; std::vector<FVector3> Original;
		~FRestoreArray() { Target->Vectors = Original; } } RestoreArray{CDO, CDO->Vectors};
	CDO->Vectors = {FVector3(91.0), FVector3(92.0)};
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TypeDefaultContainers", Path));
	DMathStructAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Vectors = {*TypeDefault, FVector3(8.0, 4.0, 5.0), *TypeDefault};
	Asset->VectorGroups = {{*TypeDefault, Asset->Vectors[1]}, {}, {*TypeDefault}};
	Asset->FixedVectors[0] = *TypeDefault;
	Asset->FixedVectors[1] = Asset->Vectors[1];
	Asset->VectorMap = {{"empty", *TypeDefault}, {"changed", Asset->Vectors[1]}};
	Asset->Transforms.resize(1);
	Asset->Transforms[0].Translation.x = 12.0;
	FDefaultDeltaPlan Plan, Repeated;
	FDefaultDeltaDiagnostic PlanDiagnostic;
	ASSERT_TRUE(BuildDefaultDeltaPlan(Asset, EDefaultDeltaMode::Enabled, Plan, &PlanDiagnostic)) << int(PlanDiagnostic.Reason) << " " << PlanDiagnostic.LogicalPath;
	ASSERT_TRUE(BuildDefaultDeltaPlan(Asset, EDefaultDeltaMode::Enabled, Repeated));
	EXPECT_TRUE(AreDefaultDeltaPlansEquivalent(Plan, Repeated));
	FAssetPackageEncodedClosure Sparse, Complete, Forced;
	{ const auto Report = SavePackageDetailed(Asset->GetPackage()); ASSERT_TRUE(Report) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	ASSERT_TRUE(TaggedPackage::GetCodec().Write(Asset->GetPackage(), Sparse, EDefaultDeltaMode::Enabled, {}));
	ASSERT_TRUE(TaggedPackage::GetCodec().Write(Asset->GetPackage(), Complete, EDefaultDeltaMode::NoDelta, {}));
	const FAuthoredOverridePath ContainerPath{FAuthoredOverridePathToken::Field(Asset->GetClass()->GetQualifiedName(), FName("Vectors"))};
	ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Asset, ContainerPath, EAuthoredOverrideProvenance::Forced));
	ASSERT_TRUE(TaggedPackage::GetCodec().Write(Asset->GetPackage(), Forced, EDefaultDeltaMode::Enabled, {}));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Sparse.PackageBytes, Sparse.BulkBytes, Path, Linker));
	auto& Properties = Linker.Exports.front().Properties;
	auto Vectors = std::ranges::find(Properties, "Vectors", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Vectors, Properties.end());
	ASSERT_EQ(Vectors->Value.Elements.size(), 3u);
	EXPECT_TRUE(Vectors->Value.Elements[0].FieldNames.empty());
	EXPECT_EQ(Vectors->Value.Elements[1].FieldNames, std::vector<std::string>{"x"});
	EXPECT_TRUE(Vectors->Value.Elements[2].FieldNames.empty());
	for (const auto& Value : Vectors->Value.Elements) EXPECT_EQ(Value.Baseline, EArchiveStructBaseline::TypeDefault);
	auto Transforms = std::ranges::find(Properties, "Transforms", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Transforms, Properties.end());
	ASSERT_EQ(Transforms->Value.Elements[0].Elements.size(), 1u);
	EXPECT_EQ(Transforms->Value.Elements[0].Elements[0].Baseline, EArchiveStructBaseline::Parent);
	EXPECT_EQ(Transforms->Value.Elements[0].Elements[0].FieldNames, std::vector<std::string>{"x"});
	FByteBuffer Canonical, Bulk;
	ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Canonical, Bulk));
	EXPECT_EQ(Canonical, Sparse.PackageBytes);
	const auto Valid = Vectors->Value;
	for (const auto Invalid : {EArchiveStructBaseline::Complete, EArchiveStructBaseline::Parent, static_cast<EArchiveStructBaseline>(3)})
	{
		Vectors->Value.Elements[0].Baseline = Invalid;
		EXPECT_FALSE(ObjectPackage::WritePackage(Linker, Canonical, Bulk));
	}
	Vectors->Value = Valid;
	EXPECT_LT(Sparse.PackageBytes.size(), Complete.PackageBytes.size());
	std::cout << "Struct array fixture: 3 elements, 1/9 present fields; package sparse=" << Sparse.PackageBytes.size()
		<< " complete=" << Complete.PackageBytes.size() << " bytes\n";
	const auto File = Testing::GetTestWorkDirectory() / "Assets" / "TypeDefaultContainers.dasset";
	for (const auto* Encoded : {&Sparse, &Complete, &Forced})
	{
		std::optional<Durin::UnifiedError::FError> LoadedError;
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		*TypeDefault = FVector3(6.0, 7.0, 9.0);
		WriteTestBytes(File, Encoded->PackageBytes);
		const auto Loaded = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedError);
		Asset = Loaded;
		ASSERT_TRUE(Loaded) << (*LoadedError);
		const bool bPinned = Encoded != &Sparse;
		EXPECT_EQ(Asset->Vectors, (std::vector<FVector3>{bPinned ? FVector3(3.0, 4.0, 5.0) : *TypeDefault,
			bPinned ? FVector3(8.0, 4.0, 5.0) : FVector3(8.0, 7.0, 9.0),
			bPinned ? FVector3(3.0, 4.0, 5.0) : *TypeDefault}));
		EXPECT_EQ(Asset->FixedVectors[0], Encoded == &Complete ? FVector3(3.0, 4.0, 5.0) : *TypeDefault);
		ASSERT_EQ(Asset->VectorGroups.size(), 3u);
		EXPECT_TRUE(Asset->VectorGroups[1].empty());
		EXPECT_EQ(Asset->VectorGroups[0][1], Encoded == &Complete ? FVector3(8.0, 4.0, 5.0) : FVector3(8.0, 7.0, 9.0));
		EXPECT_EQ(Asset->VectorMap.at("changed"), Encoded == &Complete ? FVector3(8.0, 4.0, 5.0) : FVector3(8.0, 7.0, 9.0));
		EXPECT_EQ(Asset->Transforms[0].Translation, FVector3(12.0, 0.0, 0.0));
		EXPECT_EQ(Durin::FOverridableManager::HasOverriddenProperties(*Asset), Encoded == &Forced);
	}
	// Replacing membership preserves insertion, deletion and ordering.
	ASSERT_TRUE(Durin::FOverridableManager::ClearOverriddenProperty(*Asset, ContainerPath));
	Asset->Vectors.erase(Asset->Vectors.begin());
	std::ranges::reverse(Asset->Vectors);
	Asset->Vectors.insert(Asset->Vectors.begin(), *TypeDefault);
	const auto Expected = Asset->Vectors;
	{ const auto Report = SavePackageDetailed(Asset->GetPackage()); ASSERT_TRUE(Report) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Asset->Vectors, Expected);
	Asset->Vectors.clear();
	Asset->VectorMap.clear();
	{ const auto Report = SavePackageDetailed(Asset->GetPackage()); ASSERT_TRUE(Report) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_TRUE(Asset->Vectors.empty());
	EXPECT_TRUE(Asset->VectorMap.empty());
	{ const auto Removed = Testing::RemoveAssetPackageForTests(Path); ASSERT_TRUE(Removed) << Removed.error().ToString(); }
}

TEST(FPackageAssetTests, DeltaSavePreservesDynamicOwnedObjectsAndRejectsMissingDefaultChildren)
{
	using namespace Durin;
	InitializeAssetTests();
	const std::array Classes{DMathStructAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Defaults = const_cast<DMathStructAssetForTest*>(static_cast<const DMathStructAssetForTest*>(Classes[0]->GetDefaultObject()));
	struct FRestore { DMathStructAssetForTest* Object; FVector3 Value; ~FRestore() { Object->Vector = Value; } } Restore{Defaults, Defaults->Vector};
	Defaults->Vector = FVector3(3.0, 4.0, 5.0);
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DynamicDefaults", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Dynamic = NewObject<DMathStructAssetForTest>(Asset, "Dynamic");
	ASSERT_NE(Dynamic, nullptr);
	Dynamic->Vector = FVector3(3.0, 40.0, 5.0);
	Asset->ExternalReference = Dynamic;
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	Defaults->Vector = FVector3(7.0, 8.0, 9.0);
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Dynamic = static_cast<DMathStructAssetForTest*>(Asset->ExternalReference.Get());
	ASSERT_NE(Dynamic, nullptr);
	EXPECT_EQ(Dynamic->GetOuter(), Asset);
	EXPECT_EQ(Dynamic->Vector, FVector3(7.0, 40.0, 9.0));
	ASSERT_NE(Asset->DefaultChild.Get(), nullptr);
	EXPECT_EQ(Asset->DefaultChild->GetOuter(), Asset);
	EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
	EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Dynamic));
	ASSERT_TRUE(SavePackage(Asset->GetPackage(), {.Mode = EAssetPackageSaveMode::Complete}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	Defaults->Vector = FVector3(1.0, 2.0, 3.0);
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Dynamic = static_cast<DMathStructAssetForTest*>(Asset->ExternalReference.Get());
	ASSERT_NE(Dynamic, nullptr);
	EXPECT_EQ(Dynamic->Vector, FVector3(7.0, 40.0, 9.0));
	Asset->DefaultChild->Rename("RenamedDefault");
	auto Result = SavePackageDetailed(Asset->GetPackage());
	EXPECT_FALSE(Result);
	EXPECT_NE((Result.Error ? Result.Error->ToString() : std::string{}).find("DefaultObjectGraphFailure"), std::string::npos);
	ASSERT_TRUE(SavePackage(Asset->GetPackage(), {.Mode = EAssetPackageSaveMode::Complete}));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, OrdinaryAndCompleteSavesDoNotCreateOverrides)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	const std::array Classes{DMathStructAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	for (const auto Mode : {EDefaultDeltaMode::Enabled, EDefaultDeltaMode::NoDelta})
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Mode == EDefaultDeltaMode::Enabled
			? "/TestAssets/OrdinaryWithoutIntent" : "/TestAssets/CompleteWithoutIntent", Path));
		DMathStructAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		Asset->Vector = FVector3(1.0, 2.0, 3.0);
		Asset->Vectors.assign(65, FVector3(4.0, 0.0, 6.0));
		Asset->VectorMap = {{"entry", FVector3(0.0, 8.0, 0.0)}};
		FAssetPackageEncodedClosure Encoded;
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto WriteResult = TaggedPackage::GetCodec().Write(Asset->GetPackage(), Encoded, Mode, {});
		ASSERT_TRUE(WriteResult) << WriteResult.Message;
		const auto File = Testing::GetTestWorkDirectory() / "Assets"
			/ (std::string(Path.GetPackageName()) + ".dasset");
		WriteTestBytes(File, Encoded.PackageBytes);
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
			Asset = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		ASSERT_NE(Asset, nullptr);
		EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
		EXPECT_EQ(Asset->Vector, FVector3(1.0, 2.0, 3.0));
		EXPECT_EQ(Asset->Vectors, std::vector<FVector3>(65, FVector3(4.0, 0.0, 6.0)));
		EXPECT_EQ(Asset->VectorMap, (FVectorMap{{"entry", FVector3(0.0, 8.0, 0.0)}}));
		Asset->Vector = FVector3(0.0);
		Asset->Vectors.clear();
		Asset->VectorMap.clear();
		ASSERT_TRUE(TaggedPackage::GetCodec().Write(Asset->GetPackage(), Encoded, EDefaultDeltaMode::Enabled, {}));
		ObjectPackage::FLinkerTables Linker;
		ASSERT_TRUE(ObjectPackage::ReadPackage(Encoded.PackageBytes, Encoded.BulkBytes, Path, Linker));
		for (const auto& Export : Linker.Exports)
			EXPECT_TRUE(Export.Properties.empty());
		WriteTestBytes(File, Encoded.PackageBytes);
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
			Asset = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		EXPECT_EQ(Asset->Vector, FVector3(0.0));
		EXPECT_TRUE(Asset->Vectors.empty());
		EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
		ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
	}
}

TEST(FPackageAssetTests, CustomBodyResponsesRoundTripAsNamedDifferences)
{
	using namespace Durin;
	using namespace Durin::ObjectPackage;
	InitializeAssetTests();
	const auto ProjectDir = Testing::CreateTestWorkSubdirectory("CollisionSettings");
	const FProjectInfo Project{.ProjectDir = ProjectDir.generic_string()};
	const auto File = ProjectDir / "Configs" / "Project.yaml";
	std::string Error;
	struct FRestoreDefaults
	{
		~FRestoreDefaults() { std::string Error; CollisionProfile::LoadDefaultResponses(nullptr, Error); }
	} RestoreDefaults;
	constexpr std::string_view Config = "Collision: {DefaultResponses: {Camera: Ignore, Visibility: Overlap}}";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Config)), File));
	ASSERT_TRUE(CollisionProfile::LoadDefaultResponses(&Project, Error)) << Error;
	FCollisionResponse Fresh;
	EXPECT_TRUE(Fresh.GetResponseArray().empty());
	EXPECT_EQ(Fresh.GetResponse(ECollisionChannel::Camera), ECollisionResponse::Ignore);
	Fresh.SetResponse(ECollisionChannel::Camera, ECollisionResponse::Block);
	ASSERT_EQ(Fresh.GetResponseArray().size(), 1u);
	Fresh.SetResponse(ECollisionChannel::Camera, ECollisionResponse::Ignore);
	EXPECT_TRUE(Fresh.GetResponseArray().empty());
	constexpr std::string_view Invalid = "Collision: {DefaultResponses: {Camera: Block, Visibility: Invalid}}";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Invalid)), File));
	EXPECT_FALSE(CollisionProfile::LoadDefaultResponses(&Project, Error));
	EXPECT_EQ(FCollisionResponseContainer::GetDefaultResponseContainer().GetResponse(ECollisionChannel::Camera), ECollisionResponse::Ignore);
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CustomCollisionResponses", Path));
	DLevel* Level = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Level));
	auto* Actor = Level->SpawnActor<ACameraActor>("Owner");
	ASSERT_NE(Actor, nullptr);
	auto* Box = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "CustomBox"));
	ASSERT_NE(Box, nullptr);
	const auto* BodyProperty = Box->GetClass()->FindPropertyByName("BodyInstance");
	ASSERT_NE(BodyProperty, nullptr);
	auto* Body = BodyProperty->ContainerPtrToValuePtr<FBodyInstance>(Box);
	Body->UseCustomCollision();
	auto Responses = FCollisionResponseContainer::GetDefaultResponseContainer();
	Responses.SetResponse(ECollisionChannel::Visibility, ECollisionResponse::Block);
	Responses.SetResponse(static_cast<ECollisionChannel>(31), ECollisionResponse::Overlap);
	Body->CollisionResponses.SetCollisionResponseContainer(Responses);
	DObject* Objects[] = {Box};
	ASSERT_EQ(Body->CollisionResponses.GetResponseArray().size(), 2u);
	EXPECT_EQ(Body->CollisionResponses.GetResponseArray().front().Channel, FName("Visibility"));
	EXPECT_EQ(Box->GetCollisionResponseToChannel(ECollisionChannel::Camera), ECollisionResponse::Ignore);
	EXPECT_EQ(Box->GetCollisionResponseToChannel(static_cast<ECollisionChannel>(31)), ECollisionResponse::Overlap);
	AssetPrivate::FAssetPackageEncodedClosure Encoded;
	const auto Saved = AssetPrivate::TaggedPackage::GetCodec().Write(Level->GetPackage(), Encoded, EDefaultDeltaMode::Enabled, {});
	ASSERT_TRUE(Saved) << Saved.Message;
	FLinkerTables Resaved;
	ASSERT_TRUE(ReadPackage(Encoded.PackageBytes, {}, Path, Resaved));
	const auto Export = std::ranges::find(Resaved.Exports, "CustomBox", &FPackageExport::ObjectName);
	ASSERT_NE(Export, Resaved.Exports.end());
	const auto SavedBody = std::ranges::find(Export->Properties, "BodyInstance", &FPropertyTag::FieldName);
	ASSERT_NE(SavedBody, Export->Properties.end());
	EXPECT_FALSE(std::ranges::contains(SavedBody->Value.FieldNames, "Responses"));
	const auto Response = std::ranges::find(SavedBody->Value.FieldNames, "CollisionResponses");
	ASSERT_NE(Response, SavedBody->Value.FieldNames.end());
	const auto& Sparse = SavedBody->Value.Elements[Response - SavedBody->Value.FieldNames.begin()];
	ASSERT_EQ(Sparse.FieldNames, std::vector<std::string>{"ResponseArray"});
	ASSERT_EQ(Sparse.Elements.front().Elements.size(), 2u);

	// A removed channel drops out; repeated recognized channels apply in stored order.
	auto EditedBody = *SavedBody;
	auto& Entries = EditedBody.Value.Elements[Response - SavedBody->Value.FieldNames.begin()].Elements.front().Elements;
	auto RenameChannel = [](FSerializedValue& Entry, std::string Name) {
		const auto Field = std::ranges::find(Entry.FieldNames, "Channel");
		ASSERT_NE(Field, Entry.FieldNames.end());
		Entry.Elements[Field - Entry.FieldNames.begin()].Text = std::move(Name);
	};
	auto RemovedChannel = Entries.front();
	RenameChannel(RemovedChannel, "RemovedChannel");
	RenameChannel(Entries.back(), "Visibility");
	Entries.insert(Entries.begin(), std::move(RemovedChannel));
	const auto Edited = ReadPackageExportForTest(*Box, std::span{&EditedBody, 1}, Resaved, Objects, {});
	ASSERT_TRUE(Edited) << Edited.error().ToString();
	ASSERT_EQ(Body->CollisionResponses.GetResponseArray().size(), 2u);
	EXPECT_EQ(Body->CollisionResponses.GetResponseArray().front().Channel, FName("Visibility"));
	EXPECT_EQ(Body->CollisionResponses.GetResponseArray().back().Channel, FName("Visibility"));
	EXPECT_EQ(Box->GetCollisionResponseToChannel(ECollisionChannel::Visibility), ECollisionResponse::Overlap);

	// Authored overrides survive a change to matching project defaults.
	constexpr std::string_view Revised = "Collision: {DefaultResponses: {Camera: Ignore, Channel_31: Overlap}}";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Revised)), File));
	ASSERT_TRUE(CollisionProfile::LoadDefaultResponses(&Project, Error)) << Error;
	const auto Reloaded = ReadPackageExportForTest(*Box, std::span{&*SavedBody, 1}, Resaved, Objects, {});
	ASSERT_TRUE(Reloaded) << Reloaded.error().ToString();
	EXPECT_EQ(Body->CollisionResponses.GetResponseArray().size(), 2u);
	EXPECT_EQ(Box->GetCollisionResponseToChannel(ECollisionChannel::Visibility), ECollisionResponse::Block);
	EXPECT_EQ(Box->GetCollisionResponseToChannel(static_cast<ECollisionChannel>(31)), ECollisionResponse::Overlap);

	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FPackageAssetTests, SparseReplacementsRoundTripWithoutPromotingStructParents)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	const std::array Classes{DMathStructAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/SparseReplacements", Path));
	DMathStructAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const FAuthoredOverridePath Parent{FAuthoredOverridePathToken::Field(
		Asset->GetClass()->GetQualifiedName(), FName("Vector"))};
	auto Child = Parent;
	Child.push_back(FAuthoredOverridePathToken::Field(
		Z_Construct_DStruct_FVector3()->GetQualifiedName(), FName("x")));
	ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Asset, Child, EAuthoredOverrideProvenance::Forced));
	const auto* Codec = &TaggedPackage::GetCodec();
	for (const auto Mode : {EDefaultDeltaMode::Enabled, EDefaultDeltaMode::NoDelta})
	{
		FAssetPackageEncodedClosure Encoded;
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto WriteResult = Codec->Write(Asset->GetPackage(), Encoded, Mode, {});
		ASSERT_TRUE(WriteResult) << WriteResult.Message;
		const auto File = Testing::GetTestWorkDirectory() / "Assets" / "SparseReplacements.dasset";
		WriteTestBytes(File, Encoded.PackageBytes);
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
			Asset = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		const auto Entries = Durin::FOverridableManager::GetOverriddenPropertyEntries(*Asset);
		ASSERT_EQ(Entries.size(), 1u);
		EXPECT_EQ(CompareAuthoredOverridePaths(Entries[0].Path, Child), std::strong_ordering::equal);
		EXPECT_EQ(Asset->Vector, FVector3(0.0));
	}
	ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Asset, Parent, EAuthoredOverrideProvenance::Forced));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties)
				if (Property.FieldName == "Vector")
				{
					// Old complete writers tagged both the parent and every saved child Forced.
					EXPECT_EQ(Property.Value.Provenances.size(), 3u);
					for (auto& Provenance : Property.Value.Provenances)
						Provenance = ObjectPackage::EPropertyProvenance::Forced;
				}
	}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Asset).size(), 1u);
	EXPECT_EQ(CompareAuthoredOverridePaths(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Asset)[0].Path, Parent), std::strong_ordering::equal);
	auto* Duplicate = DuplicateObject(Asset, Durin::GetTransientPackage(), "SparseReplacementCopy").value();
	ASSERT_NE(Duplicate, nullptr);
	EXPECT_EQ(Durin::FOverridableManager::GetOverriddenPropertyEntries(*Duplicate).size(), 1u);
	MarkObjectHierarchyAsGarbage(Duplicate);
	EXPECT_TRUE(Durin::FOverridableManager::ClearOverriddenProperty(*Asset, Parent));
	EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, PreparedGraphsRestoreSavedBatchCyclesAndContainersWithoutPublishing)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	std::array<FPackageGraphSource, 2> Sources;
	std::array<DPackageAssetForTest*, 2> Live{};
	std::array<bool, 2> DirtyFlags{};
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/PreparedCycle{}", Index), Sources[Index].PackagePath));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Sources[Index].PackagePath, Live[Index]));
	Live[Index]->SetFlags(Durin::EObjectFlags::Standalone);
		Live[Index]->Value = static_cast<int32>(31 + Index);
		Live[Index]->Scores = {1, 4, 9};
		Live[Index]->NamedScores = {{"saved", 42}};
	}
	Live[0]->ExternalReference = Live[1];
	Live[1]->ExternalReference = Live[0]->DefaultChild;
	const FAuthoredOverridePath ForcedPath{FAuthoredOverridePathToken::Field(
		FName("Tests::DPackageAssetForTest"), FName("Value"))};
	ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Live[0], ForcedPath, EAuthoredOverrideProvenance::Forced));
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(SavePackage(Live[Index]->GetPackage()));
		const auto File = Testing::GetTestWorkDirectory() / "Assets"
			/ std::format("PreparedCycle{}.dasset", Index);
		{
			auto ValueResult = FPreparedPackageResource::Read(Sources[Index].PackagePath, File, 1024 * 1024);
			ASSERT_TRUE(ValueResult);
			Sources[Index].Storage = std::move(*ValueResult);
		}
		Live[Index]->Value = 99;
		Live[Index]->Scores = {77};
		Live[Index]->NamedScores = {{"edited", 88}};
		Live[Index]->GetPackage()->MarkDirty();
		DirtyFlags[Index] = Live[Index]->GetPackage()->IsDirty();
	}
	const auto PostLoads = GPackageAssetPostLoadCount;
	const auto LiveCount = GDObjectArray.GetAll(EObjectQueryScope::LiveOnly).size();
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	Options.MaximumObjects = 6; // two packages, two assets, two default inners
	std::vector<FPreparedPackageGraph> Graphs;
	bool bCollected = false;
	Options.ShouldFail = [&](uint64 PackageIndex, ELinkerLoadPhase Phase, uint64) {
		if (!bCollected && PackageIndex == 1 && Phase == ELinkerLoadPhase::ApplyValues)
		{
			bCollected = true;
			CollectGarbage(Durin::EObjectFlags::Standalone);
			std::vector<FPreparedPackageGraph> Reentered;
			EXPECT_EQ(PreparePackageGraphs(Sources, Options, Reentered).Status, EPackageGraphPrepareStatus::Busy);
		}
		return false;
	};
	const auto Result = PreparePackageGraphs(Sources, Options, Graphs);
	ASSERT_TRUE(Result) << FormatPackageGraphPrepareError(Result);
	ASSERT_EQ(Graphs.size(), 2u);
	std::array<DPackageAssetForTest*, 2> Prepared{};
	for (size_t Index = 0; Index < Graphs.size(); ++Index)
	{
		Prepared[Index] = static_cast<DPackageAssetForTest*>(Graphs[Index].GetPackage()->FindTopLevelAsset(Live[Index]->GetFName()));
		ASSERT_NE(Prepared[Index], nullptr);
		EXPECT_NE(Prepared[Index], Live[Index]);
		EXPECT_EQ(Prepared[Index]->Value, 31 + Index);
		EXPECT_EQ(Prepared[Index]->Scores, (std::vector<int32>{1, 4, 9}));
		EXPECT_EQ(Prepared[Index]->NamedScores, (FScoreMap{{"saved", 42}}));
		EXPECT_EQ(GDObjectArray.GetObjectsWithOuter(Prepared[Index], EObjectQueryScope::IncludeUnpublished).size(), 1u);
		EXPECT_TRUE(Graphs[Index].GetPackage()->IsGraphPrivate());
		EXPECT_FALSE(Graphs[Index].GetPackage()->IsDirty());
		EXPECT_EQ(FindPackage(Sources[Index].PackagePath.GetView()), Live[Index]->GetPackage());
		EXPECT_EQ(Live[Index]->Value, 99);
		EXPECT_TRUE(Live[Index]->GetPackage()->IsDirty());
		EXPECT_EQ(Live[Index]->GetPackage()->IsDirty(), DirtyFlags[Index]);
	}
	EXPECT_EQ(Prepared[0]->ExternalReference.Get(), Prepared[1]);
	EXPECT_EQ(Prepared[1]->ExternalReference.Get(), Prepared[0]->DefaultChild.Get());
	const auto Ledger = Durin::FOverridableManager::GetOverriddenPropertyEntries(*Prepared[0]);
	EXPECT_TRUE(std::ranges::any_of(Ledger, [&](const auto& Entry) {
		return CompareAuthoredOverridePaths(Entry.Path, ForcedPath) == 0 && Entry.Provenance == EAuthoredOverrideProvenance::Forced;
	}));
	EXPECT_EQ(GPackageAssetPostLoadCount, PostLoads);
	EXPECT_EQ(GDObjectArray.GetAll(EObjectQueryScope::LiveOnly).size(), LiveCount);
	const TWeakObjectPtr<DObject> OldCandidate(Prepared[0]);
	Graphs.clear();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(OldCandidate.IsValid());
	for (auto* Asset : Live) Asset->ExternalReference = nullptr;
	for (auto* Asset : Live) ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	for (const auto& Source : Sources) ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Source.PackagePath));
}

TEST(FPackageAssetTests, PreparedSavedGraphsTransferToReplacementAndSurviveOwnerRelease)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	std::array<FPackageGraphSource, 2> Sources;
	std::array<DPackageAssetForTest*, 2> Live{};
	std::array<TWeakObjectPtr<DObject>, 2> OldHandles;
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/PreparedCommit{}", Index), Sources[Index].PackagePath));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Sources[Index].PackagePath, Live[Index]));
		Live[Index]->Value = static_cast<int32>(31 + Index);
		OldHandles[Index] = Live[Index];
	}
	Live[0]->ExternalReference = Live[1];
	Live[1]->ExternalReference = Live[0]->DefaultChild;
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(SavePackage(Live[Index]->GetPackage()));
		const auto File = Testing::GetTestWorkDirectory() / "Assets" / std::format("PreparedCommit{}.dasset", Index);
		{
			auto ValueResult = FPreparedPackageResource::Read(Sources[Index].PackagePath, File, 1024 * 1024);
			ASSERT_TRUE(ValueResult);
			Sources[Index].Storage = std::move(*ValueResult);
		}
		Live[Index]->Value = 99;
		Live[Index]->GetPackage()->MarkDirty();
	}
	FPackagePath ObserverPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PreparedCommitObserver", ObserverPath));
	DPackageAssetForTest* Observer = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(ObserverPath, Observer));
	Observer->ExternalReference = Live[0];
	ASSERT_TRUE(SavePackage(Observer->GetPackage()));
	TStrongObjectPtr<DPackageAssetForTest> ObserverOwner(Observer);
	const bool bObserverWasDirty = Observer->GetPackage()->IsDirty();
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	ASSERT_TRUE(PreparePackageGraphs(Sources, Options, Graphs));
	std::array<FObjectReplacementPackagePair, 2> Pairs;
	std::array<DPackageAssetForTest*, 2> Restored{};
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		Pairs[Index] = {Live[Index]->GetPackage(), Graphs[Index].GetPackage()};
		Restored[Index] = static_cast<DPackageAssetForTest*>(Pairs[Index].Prepared->FindTopLevelAsset(Live[Index]->GetFName()));
	}
	FObjectGraphReplacement Replacement;
	const auto Prepared = Replacement.Prepare(Pairs);
	ASSERT_TRUE(Prepared) << ToString(Prepared.error());
	const auto Committed = Replacement.TryCommit();
	ASSERT_TRUE(Committed) << ToString(Committed.error());
	Graphs.clear();
	EXPECT_TRUE(Replacement.Retire());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		EXPECT_FALSE(OldHandles[Index].IsValid());
		EXPECT_EQ(FindResidentPackage(Sources[Index].PackagePath), Restored[Index]->GetPackage());
		EXPECT_EQ(Restored[Index]->Value, static_cast<int32>(31 + Index));
		EXPECT_FALSE(Restored[Index]->GetPackage()->IsDirty());
		EXPECT_TRUE(Sources[Index].Storage.Revalidate());
		ASSERT_TRUE(SavePackage(Restored[Index]->GetPackage()));
	}
	EXPECT_EQ(Observer->ExternalReference.Get(), Restored[0]);
	EXPECT_FALSE(Observer->GetPackage()->IsDirty());
	EXPECT_EQ(Observer->GetPackage()->IsDirty(), bObserverWasDirty);
	EXPECT_EQ(Restored[0]->ExternalReference.Get(), Restored[1]);
	EXPECT_EQ(Restored[1]->ExternalReference.Get(), Restored[0]->DefaultChild.Get());
	Observer->ExternalReference = nullptr;
	ASSERT_TRUE(SavePackage(Observer->GetPackage()));
	for (auto* Asset : Restored) Asset->ExternalReference = nullptr;
	for (auto* Asset : Restored) ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ObserverOwner.Reset();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(ObserverPath));
	for (const auto& Source : Sources) ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Source.PackagePath));
}

TEST(FPackageAssetTests, PreparedGraphsRejectWholeBatchAndPreserveExistingOutput)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	using S = EPackageGraphPrepareStatus;
	InitializeAssetTests();
	std::array<FPackageGraphSource, 2> Sources;
	std::array<DPackageAssetForTest*, 2> Live{};
	std::array<TStrongObjectPtr<DPackageAssetForTest>, 2> LiveOwners;
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/PreparedFailure{}", Index), Sources[Index].PackagePath));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Sources[Index].PackagePath, Live[Index]));
		LiveOwners[Index] = Live[Index];
		Live[Index]->Value = 123;
		ASSERT_TRUE(SavePackage(Live[Index]->GetPackage()));
		const auto File = Testing::GetTestWorkDirectory() / "Assets" / std::format("PreparedFailure{}.dasset", Index);
		{
			auto ValueResult = FPreparedPackageResource::Read(Sources[Index].PackagePath, File, 1024 * 1024);
			ASSERT_TRUE(ValueResult);
			Sources[Index].Storage = std::move(*ValueResult);
		}
	}
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	Options.MaximumRetainedBytes = Sources[0].Storage.GetRetainedBytes() + Sources[1].Storage.GetRetainedBytes();
	std::vector<FPreparedPackageGraph> Graphs;
	ASSERT_TRUE(PreparePackageGraphs(Sources, Options, Graphs));
	DPackage* OriginalOutput = Graphs[0].GetPackage();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	const auto Count = GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished).size();
	auto CheckUnchanged = [&] {
		ASSERT_EQ(Graphs.size(), 2u);
		EXPECT_EQ(Graphs[0].GetPackage(), OriginalOutput);
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished).size(), Count);
		for (size_t Index = 0; Index < Live.size(); ++Index)
		{
			EXPECT_EQ(FindPackage(Sources[Index].PackagePath.GetView()), Live[Index]->GetPackage());
			EXPECT_EQ(Live[Index]->Value, 123);
			EXPECT_FALSE(Live[Index]->GetPackage()->IsDirty());
		}
	};
	for (const auto Phase : {ELinkerLoadPhase::CreateSkeleton, ELinkerLoadPhase::ApplyValues, ELinkerLoadPhase::RestoreLedger})
	{
		Options.ShouldFail = [Phase](uint64 PackageIndex, ELinkerLoadPhase Current, uint64) {
			return PackageIndex == 1 && Current == Phase;
		};
		EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::InvalidClosure);
		CheckUnchanged();
	}
	Options.ShouldFail = {};
	--Options.MaximumRetainedBytes;
	const auto RetainedBudget = PreparePackageGraphs(Sources, Options, Graphs);
	EXPECT_EQ(RetainedBudget.Status, S::BudgetExceeded);
	EXPECT_EQ(RetainedBudget.Reason, EPackageGraphPrepareReason::RetainedByteBudget);
	EXPECT_EQ(RetainedBudget.PackagePath, Sources[1].PackagePath);
	EXPECT_GT(RetainedBudget.Actual, RetainedBudget.Maximum);
	CheckUnchanged();
	++Options.MaximumRetainedBytes;
	// Ignoring a forbidden operation inside a candidate callback must not turn
	// the batch into a success or alter the disk/live package through that call.
	for (const auto Phase : {ELinkerLoadPhase::CreateSkeleton, ELinkerLoadPhase::ApplyValues, ELinkerLoadPhase::RestoreLedger})
	{
		bool bAttempted = false;
		Options.ShouldFail = [&](uint64 PackageIndex, ELinkerLoadPhase Current, uint64) {
			if (!bAttempted && PackageIndex == 1 && Current == Phase)
			{
				bAttempted = true;
				DPackage* Loaded = nullptr;
				{
					std::optional<Durin::UnifiedError::FError> LoadedValueError;
					auto LoadedValue = LoadPackage(Sources[0].PackagePath, nullptr, &LoadedValueError);
					Loaded = LoadedValue;
					EXPECT_FALSE(LoadedValue);
					if (!LoadedValue) EXPECT_FALSE(LoadedValue);
				}
				EXPECT_EQ(Loaded, nullptr);
				{
					const auto Report = SavePackageDetailed(Live[0]->GetPackage());
					EXPECT_FALSE(Report);
					EXPECT_TRUE(Report.Error && Report.Error->Is(AssetLoadErrors::InUse));
				}
				EXPECT_FALSE(UnloadPackage(Sources[0].PackagePath));
			}
			return false;
		};
		EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::Unsupported);
		EXPECT_TRUE(bAttempted);
		CheckUnchanged();
		for (const auto& Source : Sources) EXPECT_TRUE(Source.Storage.Revalidate());
	}
	Options.ShouldFail = {};
	Options.AdmittedClasses = {DObject::StaticClass()};
	EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::Unsupported);
	CheckUnchanged();
	Options.AdmittedClasses.push_back(DPackageAssetForTest::StaticClass());
	for (const auto Phase : {ELinkerLoadPhase::CreateSkeleton, ELinkerLoadPhase::ApplyValues, ELinkerLoadPhase::RestoreLedger})
	{
		Options.ShouldFail = [Phase](uint64 PackageIndex, ELinkerLoadPhase Current, uint64) -> bool {
			if (PackageIndex == 1 && Current == Phase) throw std::runtime_error("Injected preparation callback failure");
			return false;
		};
		EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::InvalidClosure);
		CheckUnchanged();
	}
	Options.ShouldFail = {};
	uint64 ConstructorCalls = 0;
	GPackageConstructorLoadProbe = [&] {
		if (++ConstructorCalls == 2) throw std::runtime_error("Injected second-package constructor failure");
	};
	const auto ConstructorResult = PreparePackageGraphs(Sources, Options, Graphs);
	GPackageConstructorLoadProbe = {};
	EXPECT_EQ(ConstructorResult.Status, S::InvalidClosure);
	EXPECT_EQ(ConstructorResult.Reason, EPackageGraphPrepareReason::CallbackException);
	EXPECT_EQ(ConstructorCalls, 2u);
	CheckUnchanged();
	Options.MaximumObjects = 5;
	EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::BudgetExceeded);
	CheckUnchanged();
	Options.MaximumObjects = 6;
	bool bCancel = false;
	Options.IsCancelled = [&] { return bCancel; };
	Options.ShouldFail = [&](uint64 PackageIndex, ELinkerLoadPhase Phase, uint64) {
		if (PackageIndex == 1 && Phase == ELinkerLoadPhase::ApplyValues) bCancel = true;
		return false;
	};
	EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::Cancelled);
	CheckUnchanged();
	Options.IsCancelled = {};
	bool bChangedDisk = false;
	const auto File = Testing::GetTestWorkDirectory() / "Assets" / "PreparedFailure0.dasset";
	Options.ShouldFail = [&](uint64 PackageIndex, ELinkerLoadPhase Phase, uint64) {
		if (!bChangedDisk && PackageIndex == 1 && Phase == ELinkerLoadPhase::ApplyValues)
		{
			bChangedDisk = true;
			FByteBuffer Changed(Sources[0].Storage.GetMainBytes().begin(), Sources[0].Storage.GetMainBytes().end());
			Changed.back() ^= std::byte{1};
			EXPECT_TRUE(FFileHelper::SaveArrayToFile(Changed, File));
		}
		return false;
	};
	EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::Stale);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Sources[0].Storage.GetMainBytes(), File));
	CheckUnchanged();
	Graphs.clear();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	for (auto& Owner : LiveOwners) Owner.Reset();
	for (const auto& Source : Sources) ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Source.PackagePath));
}

TEST(FPackageAssetTests, PreparedGraphsReuseResidentDependencyAndRejectImplicitLoad)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackageGraphSource Source;
	FPackagePath DependencyPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PreparedExternal", Source.PackagePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PreparedDependency", DependencyPath));
	DPackageAssetForTest* Live = nullptr;
	DPackageAssetForTest* Dependency = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source.PackagePath, Live));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	Live->ExternalReference = Dependency->DefaultChild;
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	ASSERT_TRUE(SavePackage(Live->GetPackage()));
	{
		auto ValueResult = FPreparedPackageResource::Read(Source.PackagePath, Testing::GetTestWorkDirectory() / "Assets" / "PreparedExternal.dasset", 1024 * 1024);
		ASSERT_TRUE(ValueResult);
		Source.Storage = std::move(*ValueResult);
	}
	Dependency->Value = 98;
	Dependency->GetPackage()->MarkDirty();
	TStrongObjectPtr<DPackageAssetForTest> LiveOwner(Live);
	const bool bWasDirty = Dependency->GetPackage()->IsDirty();
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	ASSERT_TRUE(PreparePackageGraphs(std::span{&Source, 1}, Options, Graphs));
	auto* Prepared = static_cast<DPackageAssetForTest*>(Graphs[0].GetPackage()->FindTopLevelAsset(Live->GetFName()));
	ASSERT_NE(Prepared, nullptr);
	EXPECT_EQ(Prepared->ExternalReference.Get(), Dependency->DefaultChild.Get());
	EXPECT_EQ(Dependency->Value, 98);
	EXPECT_EQ(Dependency->GetPackage()->IsDirty(), bWasDirty);
	Graphs.clear();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Live->ExternalReference = nullptr;
	ASSERT_TRUE(SavePackage(Live->GetPackage()));
	Dependency->GetPackage()->ClearDirty();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	EXPECT_EQ(PreparePackageGraphs(std::span{&Source, 1}, Options, Graphs).Status, EPackageGraphPrepareStatus::MissingDependency);
	EXPECT_EQ(FindPackage(DependencyPath.GetView()), nullptr);
	EXPECT_TRUE(Graphs.empty());
	LiveOwner.Reset();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Source.PackagePath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(DependencyPath));
}

TEST(FPackageAssetTests, PreparedGraphsRetainSavedLazyBulkWithoutReplacingLiveResource)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackageGraphSource Source;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PreparedGraphBulk", Source.PackagePath));
	DBulkPackageAssetForTest* Live = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source.PackagePath, Live));
	const FByteBuffer Saved(EditorBulkDataExternalThreshold + 1, std::byte{0x41});
	ASSERT_TRUE(Live->Payload.UpdatePayload(Saved));
	ASSERT_TRUE(SavePackage(Live->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Source.PackagePath));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Source.PackagePath), nullptr, &LoadedValueError);
		Live = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	const auto LiveResource = GetPackageResourceManager().FindPackage(Source.PackagePath.ToString());
	ASSERT_NE(LiveResource, nullptr);
	{
		auto ValueResult = FPreparedPackageResource::Read(Source.PackagePath, Testing::GetTestWorkDirectory() / "Assets" / "PreparedGraphBulk.dasset", 1024 * 1024);
		ASSERT_TRUE(ValueResult);
		Source.Storage = std::move(*ValueResult);
	}
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DBulkPackageAssetForTest::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	const auto Result = PreparePackageGraphs(std::span{&Source, 1}, Options, Graphs);
	ASSERT_TRUE(Result) << FormatPackageGraphPrepareError(Result);
	auto* Candidate = static_cast<DBulkPackageAssetForTest*>(Graphs[0].GetPackage()->FindTopLevelAsset(Live->GetFName()));
	ASSERT_NE(Candidate, nullptr);
	EXPECT_FALSE(Candidate->Payload.IsMemoryResident());
	Source.Storage = {};
	const FByteBuffer Edited(Saved.size(), std::byte{0x72});
	ASSERT_TRUE(Live->Payload.UpdatePayload(Edited));
	Live->GetPackage()->MarkDirty();
	Live->SetFlags(Durin::EObjectFlags::Standalone);
	const auto BulkFile = Testing::GetTestWorkDirectory() / "Assets" / "PreparedGraphBulk.dbulk";
	FByteBuffer SavedSegment;
	auto SavedSegmentRead = FFileHelper::LoadFileToArray(BulkFile);
	ASSERT_TRUE(SavedSegmentRead) << SavedSegmentRead.error().GetMessage();
	SavedSegment = std::move(*SavedSegmentRead);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer(SavedSegment.size(), std::byte{0x72}), BulkFile));
	const auto Payload = Candidate->Payload.GetPayload().GetResult();
	ASSERT_TRUE(Payload);
	EXPECT_TRUE(std::ranges::equal(*Payload, Saved));
	EXPECT_EQ(GetPackageResourceManager().FindPackage(Source.PackagePath.ToString()), LiveResource);
	EXPECT_FALSE(LiveResource->IsRetired());
	EXPECT_EQ(FindPackage(Source.PackagePath.GetView()), Live->GetPackage());
	EXPECT_TRUE(Live->GetPackage()->IsDirty());
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(SavedSegment, BulkFile));
	Graphs.clear();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Live->GetPackage()->ClearDirty();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Source.PackagePath));
}

TEST(FPackageAssetTests, PackageLoadBindingsResolvePrivateObjectsWithoutLiveFallback)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrivateArchive", Path));
	DPackageAssetForTest* Live = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Live));
	Live->Value = 73;
	ASSERT_TRUE(SavePackage(Live->GetPackage()));
	Live->GetPackage()->MarkDirty();
	Live->SetFlags(Durin::EObjectFlags::Standalone);
	const bool bWasDirty = Live->GetPackage()->IsDirty();
	DPackage* Private = CreatePreparedPackage(Path);
	ASSERT_TRUE(Private);
	auto* Candidate = NewObject<DPackageAssetForTest>(Private, Live->GetFName());
	const auto PathToResolve = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	ObjectPackage::FLinkerTables Linker;
	Linker.Imports.push_back({.ObjectPath = PathToResolve});
	ObjectPackage::FPropertyTag Field{.DeclaringType = "Tests::DPackageAssetForTest", .FieldName = "ExternalReference",
		.Type = {.Kind = ObjectPackage::EValueKind::HardReference, .QualifiedName = DObject::StaticClass()->GetQualifiedName().ToString()}};
	ASSERT_TRUE(ObjectPackage::FPackageIndex::TryImport(0, Field.Value.Reference));
	Linker.Schemas.push_back({Field.DeclaringType, {{Field.FieldName, Field.Type}}});
	DObject* Objects[] = {Candidate};
	const auto Count = GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished).size();
	FPackageLoadBindings Bindings;
	uint64 ResolveCount = 0;
	Bindings.ResolveExternalObject = [&](const FSoftObjectPath& Requested, DObject*& Out) -> std::expected<void, Durin::UnifiedError::FError> {
		++ResolveCount;
		EXPECT_EQ(Requested, PathToResolve);
		Out = Candidate;
		return {};
	};
	auto Read = [&] {
		return ReadPackageExportForTest(*Candidate, std::span{&Field, 1}, Linker, Objects, Bindings);
	};
	ASSERT_TRUE(Read());
	EXPECT_EQ(Candidate->ExternalReference.Get(), Candidate);
	EXPECT_EQ(ResolveCount, 1u);
	Candidate->ExternalReference = nullptr;
	Bindings.ResolveExternalObject = {};
	EXPECT_FALSE(Read());
	EXPECT_EQ(Candidate->ExternalReference.Get(), nullptr);
	Bindings.ResolveExternalObject = [](const FSoftObjectPath&, DObject*&) -> std::expected<void, Durin::UnifiedError::FError> { return {}; };
	const auto EmptyResolution = Read();
	EXPECT_FALSE(EmptyResolution);
	Bindings.ResolveExternalObject = [](const FSoftObjectPath&, DObject*& Out) -> std::expected<void, Durin::UnifiedError::FError> {
		Out = nullptr;
		return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Rejected private dependency."});
	};
	const auto Rejected = Read();
	ASSERT_FALSE(Rejected);
	static_assert(!std::is_convertible_v<FSavePackageResult, std::expected<void, Durin::UnifiedError::FError>>);
	static_assert(!std::is_convertible_v<std::expected<void, Durin::UnifiedError::FError>, FSavePackageResult>);
	EXPECT_TRUE(Rejected.error().Is(AssetLoadErrors::MissingDependency));
	EXPECT_EQ(Candidate->ExternalReference.Get(), nullptr);
	// Internal references use the supplied skeleton table even without a resolver.
	Bindings = {};
	ASSERT_TRUE(ObjectPackage::FPackageIndex::TryExport(0, Field.Value.Reference));
	ASSERT_TRUE(Read());
	EXPECT_EQ(Candidate->ExternalReference.Get(), Candidate);
	Field.Value.Reference = ObjectPackage::FPackageIndex::Null();
	ASSERT_TRUE(Read());
	EXPECT_EQ(Candidate->ExternalReference.Get(), nullptr);
	EXPECT_EQ(FindPackage(Path.GetView()), Live->GetPackage());
	EXPECT_EQ(Live->Value, 73);
	EXPECT_TRUE(Live->GetPackage()->IsDirty());
	EXPECT_EQ(Live->GetPackage()->IsDirty(), bWasDirty);
	EXPECT_EQ(GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished).size(), Count);
	EXPECT_TRUE(Candidate->GetPackage()->IsGraphPrivate());
	MarkObjectHierarchyAsGarbage(Private);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Live->GetPackage()->ClearDirty();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, StructuredLoadRejectsMalformedContainerConsumption)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/StructuredConsumption", Path));
	DAuthoredArchiveAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	struct FCleanup
	{
		DPackage* Package;
		~FCleanup() { GCookedLoadProbe = {}; MarkObjectHierarchyAsGarbage(Package); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Cleanup{Asset->GetPackage()};
	ObjectPackage::FPropertyTag Field{.DeclaringType = "Tests::DAuthoredArchiveAssetForTest", .FieldName = "Probe",
		.Type = {.Kind = ObjectPackage::EValueKind::Array, .Children = {{.Kind = ObjectPackage::EValueKind::I32}}}};
	Field.Value.Elements = {{.Signed = 17}, {.Signed = 29}};
	ObjectPackage::FLinkerTables Linker;
	Linker.Schemas.push_back({Field.DeclaringType, {{Field.FieldName, Field.Type}}});
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	DObject* Objects[] = {Asset};
	uint32 Mode = 0;
	std::vector<int32> Values;
	GCookedLoadProbe = [&](FArchive& Ar) {
		auto Scope = EnterArchiveField(Ar, {FName(Field.DeclaringType), FName("Probe"),
			FArchiveLogicalTypeDescriptor::Array(FArchiveLogicalTypeDescriptor::Scalar(true, 32))});
		uint64 Count = 0;
		if (Mode == 1) { uint32 WrongCount = 0; Ar << WrongCount; return; }
		if (Mode != 3) Ar << Count;
		for (uint64 Index = 0; Index < (Mode == 3 ? 1 : Count) && !Ar.IsError(); ++Index)
		{
			if (Mode == 4 && Index == 1) break;
			auto Element = EnterArchiveArrayElement(Ar, Mode == 2 ? 0 : Mode == 7 ? Count : Index);
			if (Mode == 5) { int64 WrongValue = 0; Ar << WrongValue; }
			else if (Mode != 6) { int32 Value = 0; Ar << Value; if (!Ar.IsError()) Values.push_back(Value); }
		}
	};
	auto Read = [&] { return ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context); };
	const auto Before = Field;
	ASSERT_TRUE(Read());
	EXPECT_EQ(Values, (std::vector<int32>{17, 29}));
	for (Mode = 1; Mode <= 7; ++Mode)
		EXPECT_FALSE(Read()) << "Malformed traversal mode " << Mode;
	EXPECT_EQ(Field, Before);
	Mode = 0;
	Values.clear();
	ASSERT_TRUE(Read());
	EXPECT_EQ(Values, (std::vector<int32>{17, 29}));
}

TEST(FPackageAssetTests, StructuredScopeUnwindPreservesFailuresAndRejectsAbandonedValues)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ScopeUnwind", Path));
	DAuthoredArchiveAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	struct FCleanup
	{
		DPackage* Package;
		~FCleanup() { GCookedLoadProbe = {}; MarkObjectHierarchyAsGarbage(Package); CollectGarbage(EObjectFlags::Standalone); }
	} Cleanup{Asset->GetPackage()};
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64"; Context.Target.Profile = "Game";
	DObject* Objects[] = {Asset};
	const auto IntType = FArchiveLogicalTypeDescriptor::Scalar(true, 32);
	for (uint32 Site = 0; Site < 6; ++Site)
	{
		// Scalar field, array field, array element, map field, map key, map value.
		const bool bScalar = Site == 0, bMap = Site >= 3;
		const auto Type = bScalar ? IntType : bMap
			? FArchiveLogicalTypeDescriptor::Map(IntType, IntType) : FArchiveLogicalTypeDescriptor::Array(IntType);
		ObjectPackage::FPropertyTag Field{.DeclaringType = "Tests::DAuthoredArchiveAssetForTest", .FieldName = "Probe",
			.Type = {.Kind = bScalar ? ObjectPackage::EValueKind::I32 : bMap ? ObjectPackage::EValueKind::Map : ObjectPackage::EValueKind::Array},
			.Value = {.Signed = 17}};
		if (!bScalar)
		{
			Field.Type.Children = {{.Kind = ObjectPackage::EValueKind::I32}};
			Field.Value.Elements = {{.Signed = 17}};
			if (bMap) { Field.Type.Children.push_back(Field.Type.Children[0]); Field.Value.Elements.push_back({.Signed = 29}); }
		}
		ObjectPackage::FLinkerTables Linker;
		Linker.Schemas.push_back({Field.DeclaringType, {{Field.FieldName, Field.Type}}});
		uint32 Restorations = 0;
		const FPackageOverrideRestore Restore = [&](FPackageLoadContext&, std::unique_ptr<FOverriddenPropertyRestoreContext>) { ++Restorations; };
		auto Read = [&] { return ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context, Restore); };
		auto ReadValues = [&](FArchive& Ar) {
			if (bScalar) { int32 Value = 0; Ar << Value; return; }
			uint64 Count = 0; Ar << Count;
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				if (!bMap) { auto Element = EnterArchiveArrayElement(Ar, Index); int32 Value = 0; Ar << Value; }
				else
				{
					{ auto Key = EnterArchiveMapKey(Ar, Index); int32 Value = 0; Ar << Value; }
					{ auto Value = EnterArchiveMapValue(Ar, Index); int32 Number = 0; Ar << Number; }
				}
			}
		};
		for (uint32 Failure = 0; Failure < 5; ++Failure)
		{
			SCOPED_TRACE(std::format("scope site {}, failure {}", Site, Failure));
			GCookedLoadProbe = [&](FArchive& Ar) {
				auto Throw = [&] {
					if (Failure == 1) Ar.Fail(EArchiveFailureCode::UnsupportedVersion, "Explicit scope failure.");
					if (Failure == 2) throw 7;
					throw std::runtime_error("Original scope exception.");
				};
				auto Traverse = [&] {
					auto Scope = EnterArchiveField(Ar, {FName(Field.DeclaringType), "Probe", Type});
					// Complete values still cannot recover after their scope unwinds.
					if (Failure == 4) { ReadValues(Ar); EXPECT_FALSE(Ar.IsError()); Throw(); return; }
					if (Site == 0 || Site == 1 || Site == 3) { Throw(); return; }
					uint64 Count = 0; Ar << Count;
					if (Site == 2) { auto Element = EnterArchiveArrayElement(Ar, 0); Throw(); return; }
					if (Site == 4) { auto Key = EnterArchiveMapKey(Ar, 0); Throw(); return; }
					{ auto Key = EnterArchiveMapKey(Ar, 0); int32 Value = 0; Ar << Value; }
					auto Value = EnterArchiveMapValue(Ar, 0); Throw();
				};
				if (Failure >= 3) { try { Traverse(); } catch (const std::exception&) {} }
				else Traverse();
			};
			const auto Result = Read();
			ASSERT_FALSE(Result);
			EXPECT_EQ(Restorations, 0u);
			const auto Text = Result.error().ToString();
			EXPECT_NE(Text.find(Asset->GetObjectPath()), std::string::npos);
			if (Failure == 1)
			{
				EXPECT_TRUE(Result.error().Is(PackageReadErrors::UnsupportedVersion));
				EXPECT_NE(Text.find("Explicit scope failure."), std::string::npos);
				EXPECT_NE(Text.find("Probe"), std::string::npos);
				EXPECT_EQ(Text.find("Original scope exception"), std::string::npos);
			}
			else if (Failure >= 3)
			{
				EXPECT_TRUE(Result.error().Is(AssetLoadErrors::UnsupportedProperty));
				EXPECT_NE(Text.find("recovery after a stored value scope unwinds"), std::string::npos);
			}
			else
			{
				EXPECT_TRUE(Result.error().Is(AssetLoadErrors::InvalidObjectGraph));
				EXPECT_NE(Text.find(Failure == 0 ? "Original scope exception." : "Object load callback threw."), std::string::npos);
			}
		}
		// A fresh read must not inherit the interrupted traversal, and normal reads
		// must still visit all values before restoration can run.
		GCookedLoadProbe = [&](FArchive& Ar) {
			auto Scope = EnterArchiveField(Ar, {FName(Field.DeclaringType), "Probe", Type});
			ReadValues(Ar);
		};
		ASSERT_TRUE(Read());
		EXPECT_EQ(Restorations, 1u);
		if (bScalar)
		{
			// Loading inside an already-unwinding caller must still validate normal
			// scope exits; only a new exception from this traversal suppresses them.
			GCookedLoadProbe = [&](FArchive& Ar) {
				auto Scope = EnterArchiveField(Ar, {FName(Field.DeclaringType), "Probe", Type});
			};
			struct FDuringUnwind { std::function<void()> Check; ~FDuringUnwind() { Check(); } };
			try
			{
				FDuringUnwind Probe{[&] {
					EXPECT_GT(std::uncaught_exceptions(), 0);
					const auto Result = Read();
					EXPECT_FALSE(Result);
					if (!Result) EXPECT_TRUE(Result.error().Is(PackageReadErrors::CorruptFile));
				}};
				throw std::runtime_error("Enclosing caller exception.");
			}
			catch (const std::exception&) {}
			EXPECT_EQ(Restorations, 1u);
		}
	}
}

TEST(FPackageAssetTests, NativeFieldUnwindSkipsPostLoadCleansCandidatesAndAllowsRetry)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NativeFieldUnwind", Path));
	DAuthoredArchiveAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	struct FReset { ~FReset() { GAuthoredFieldProbe = {}; GAuthoredPostLoadProbe = {}; } } Reset;
	for (uint32 Failure = 0; Failure < 3; ++Failure)
	{
		uint32 Notifications = 0;
		GAuthoredPostLoadProbe = [&](DObject&) { ++Notifications; };
		GAuthoredFieldProbe = [&](FArchive& Ar) {
			if (Failure == 1) Ar.Fail(EArchiveFailureCode::UnsupportedVersion, "Explicit native field failure.");
			if (Failure == 2) throw 7;
			throw std::runtime_error("Native field callback exception.");
		};
		std::optional<UnifiedError::FError> Error;
		DPackage* Loaded = nullptr;
		EXPECT_NO_THROW(Loaded = LoadPackage(Path, nullptr, &Error));
		EXPECT_EQ(Loaded, nullptr);
		ASSERT_TRUE(Error);
		EXPECT_TRUE(Error->Is(Failure == 1 ? PackageReadErrors::UnsupportedVersion : AssetLoadErrors::InvalidObjectGraph));
		EXPECT_NE(Error->ToString().find(Failure == 1 ? "Explicit native field failure."
			: Failure == 0 ? "Native field callback exception." : "Object load callback threw."), std::string::npos);
		if (Failure == 1) EXPECT_NE(Error->ToString().find("NativeValue"), std::string::npos);
		EXPECT_EQ(Notifications, 0u);
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		EXPECT_FALSE(IsPackageLoading(Path));
		GAuthoredFieldProbe = {};
		ASSERT_NE(LoadPackage(Path), nullptr);
		EXPECT_EQ(Notifications, 1u);
		ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	}
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, StructuredLoadKeepsDeprecatedEvidenceInItsOwningScope)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	(void)GetMigratingValueStruct();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ScopedDeprecatedEvidence", Path));
	DAuthoredArchiveAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	struct FCleanup
	{
		DPackage* Package;
		~FCleanup() { GCookedLoadProbe = {}; MarkObjectHierarchyAsGarbage(Package); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Cleanup{Asset->GetPackage()};
	const std::string Owner = "Tests::FMigratingValue";
	const ObjectPackage::FSerializedType StructType{.Kind = ObjectPackage::EValueKind::Struct, .QualifiedName = Owner};
	const ObjectPackage::FSerializedType IntType{.Kind = ObjectPackage::EValueKind::I32};
	ObjectPackage::FPropertyTag Field{.DeclaringType = "Tests::DAuthoredArchiveAssetForTest", .FieldName = "Probe", .Type = StructType};
	Field.Value.FieldNames = {"Value", "Nested"};
	Field.Value.FieldTypes = std::vector{IntType, StructType};
	Field.Value.Elements = {{.Signed = 17}, {}};
	ObjectPackage::FLinkerTables Linker;
	Linker.Schemas.push_back({Field.DeclaringType, {{Field.FieldName, Field.Type}}});
	Linker.Schemas.push_back({Owner, {{"Value", IntType}, {"Nested", StructType}}});
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	GCookedLoadProbe = [&](FArchive& Ar) {
		auto Scope = EnterArchiveField(Ar, {FName(Field.DeclaringType), FName("Probe"), FArchiveLogicalTypeDescriptor::Struct(FName(Owner))});
		{
			auto Deprecated = EnterArchiveField(Ar, {FName(Owner), FName("Value_DEPRECATED"), FArchiveLogicalTypeDescriptor::Scalar(true, 32)});
			int32 Value = 0;
			Ar << Value;
			EXPECT_EQ(Value, 17);
		}
		EXPECT_TRUE(std::ranges::contains(Ar.GetLoadedDeprecatedProperties(FName(Owner)), FName("Value_DEPRECATED")));
		{
			auto Nested = EnterArchiveField(Ar, {FName(Owner), FName("Nested"), FArchiveLogicalTypeDescriptor::Struct(FName(Owner))});
			EXPECT_TRUE(Ar.GetLoadedDeprecatedProperties(FName(Owner)).empty());
		}
		EXPECT_TRUE(std::ranges::contains(Ar.GetLoadedDeprecatedProperties(FName(Owner)), FName("Value_DEPRECATED")));
	};
	DObject* Objects[] = {Asset};
	const auto Before = Field;
	const auto Result = ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context);
	ASSERT_TRUE(Result) << (Result ? std::string{} : Result.error().ToString());
	EXPECT_EQ(Field, Before);
}

TEST(FPackageAssetTests, StructuredLoadHonorsTextBoundsAndRejectsRawLogicalReads)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/StructuredText", Path));
	DAuthoredArchiveAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	struct FCleanup
	{
		DPackage* Package;
		~FCleanup() { GCookedLoadProbe = {}; MarkObjectHierarchyAsGarbage(Package); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Cleanup{Asset->GetPackage()};
	ObjectPackage::FPropertyTag Field{.DeclaringType = "Tests::DAuthoredArchiveAssetForTest", .FieldName = "Probe",
		.Type = {.Kind = ObjectPackage::EValueKind::String}, .Value = {.Text = "structured"}};
	ObjectPackage::FLinkerTables Linker;
	Linker.Schemas.push_back({Field.DeclaringType, {{Field.FieldName, Field.Type}}});
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	DObject* Objects[] = {Asset};
	uint64 Limit = 32;
	bool bRaw = false;
	std::string Text = "unchanged";
	GCookedLoadProbe = [&](FArchive& Ar) {
		auto Scope = EnterArchiveField(Ar, {FName(Field.DeclaringType), FName("Probe"), FArchiveLogicalTypeDescriptor::String()});
		if (bRaw) { uint64 Bytes = 0; Ar.Serialize(&Bytes, sizeof(Bytes)); }
		else SerializeBoundedString(Ar, Text, Limit);
	};
	auto Read = [&] { return ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context); };
	ASSERT_TRUE(Read());
	EXPECT_EQ(Text, "structured");
	Text = "unchanged";
	Limit = 3;
	EXPECT_FALSE(Read());
	EXPECT_EQ(Text, "unchanged");
	bRaw = true;
	EXPECT_FALSE(Read());
	EXPECT_EQ(Field.Value.Text, "structured");
}

TEST(FPackageAssetTests, StructuredLoadPreservesEnumBitsAndValidatesNativeBooleans)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	using K = ObjectPackage::EValueKind;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/StructuredEnumBits", Path));
	DAuthoredArchiveAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	struct FCleanup
	{
		DPackage* Package;
		~FCleanup() { GCookedLoadProbe = {}; MarkObjectHierarchyAsGarbage(Package); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Cleanup{Asset->GetPackage()};
	ObjectPackage::FPropertyTag Field{.DeclaringType = "Tests::DAuthoredArchiveAssetForTest", .FieldName = "Probe"};
	ObjectPackage::FLinkerTables Linker;
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	DObject* Objects[] = {Asset};
	auto Read = [&] {
		Linker.Schemas = {{Field.DeclaringType, {{Field.FieldName, Field.Type}}}};
		return ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context);
	};
	auto CheckEnum = [&]<typename T>(K Storage) {
		Field.Type = {.Kind = K::Enum, .QualifiedName = "Tests::ELogicalEnum", .Parameter = static_cast<uint64>(Storage)};
		Field.Value = {.Unsigned = std::numeric_limits<std::make_unsigned_t<T>>::max()};
		T Value = 0;
		GCookedLoadProbe = [&](FArchive& Ar) {
			auto Scope = EnterArchiveField(Ar, {FName(Field.DeclaringType), FName(Field.FieldName),
				FArchiveLogicalTypeDescriptor::Enum(FName(Field.Type.QualifiedName), std::is_signed_v<T>, sizeof(T) * 8)});
			Ar << Value;
		};
		EXPECT_TRUE(Read());
		EXPECT_EQ(Value, std::bit_cast<T>(std::numeric_limits<std::make_unsigned_t<T>>::max()));
		if constexpr (sizeof(T) != 8)
		{
			Field.Type.Parameter = static_cast<uint64>(K::U64);
			Value = 0;
			EXPECT_FALSE(Read());
			EXPECT_EQ(Value, 0);
		}
	};
	CheckEnum.operator()<int8>(K::U8); CheckEnum.operator()<uint8>(K::U8);
	CheckEnum.operator()<int16>(K::U16); CheckEnum.operator()<uint16>(K::U16);
	CheckEnum.operator()<int32>(K::U32); CheckEnum.operator()<uint32>(K::U32);
	CheckEnum.operator()<int64>(K::U64); CheckEnum.operator()<uint64>(K::U64);
	Field.Type = {.Kind = K::U8};
	bool Value = false;
	GCookedLoadProbe = [&](FArchive& Ar) {
		auto Scope = EnterArchiveField(Ar, {FName(Field.DeclaringType), FName(Field.FieldName),
			FArchiveLogicalTypeDescriptor::Scalar(false, 8)});
		Ar << Value;
	};
	for (uint64 Encoded : {0u, 1u, 2u, 255u})
	{
		Field.Value = {.Unsigned = Encoded}; Value = false;
		const auto Result = Read();
		EXPECT_EQ(static_cast<bool>(Result), Encoded <= 1);
		EXPECT_EQ(Value, Encoded == 1);
	}
}

TEST(FPackageAssetTests, FailedGenerationCanRetryBeforeHostCollection)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DeferredLoadRetry", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	DPackage* Failed = nullptr;
	DPackage* Replacement = nullptr;
	TStrongObjectPtr<DPackage> ReplacementOwner;
	struct FReset { ~FReset() { GAuthoredLoadProbe = {}; } } Reset;
	{
		std::optional<Durin::UnifiedError::FError> RejectedError;
		std::optional<Durin::UnifiedError::FError> RetriedError;
		GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
			Failed = Object.GetPackage();
			Ar.Fail(EArchiveFailureCode::InvalidData, "Rejected deferred generation");
		};
		const auto Rejected = LoadPackage(Path, nullptr, &RejectedError);
		ASSERT_FALSE(Rejected);
		ASSERT_TRUE(RejectedError);
		EXPECT_TRUE(RejectedError->Is(PackageReadErrors::CorruptFile));
		ASSERT_NE(Failed, nullptr);
		EXPECT_TRUE(Failed->IsGarbage());
		EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		GAuthoredLoadProbe = {};
		const auto Retried = LoadPackage(Path, nullptr, &RetriedError);
		ASSERT_TRUE(Retried) << (*RetriedError);
		Replacement = Retried;
		ReplacementOwner = Replacement;
		EXPECT_NE(Replacement, Failed);
		EXPECT_EQ(FindPackage(Path.GetView()), Replacement);
		// A stale generation cannot withdraw the replacement's path registration.
		Failed->RetireGarbageRegistration();
		EXPECT_EQ(FindPackage(Path.GetView()), Replacement);
	}
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(GDObjectArray.Contains(Failed));
	EXPECT_EQ(FindPackage(Path.GetView()), Replacement);
	ReplacementOwner.Reset();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, PackageLoadFailureCleansUpAndAllowsRetry)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LoadCauseRollback", Path));
	DAuthoredArchiveAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	Asset = nullptr;
	std::expected<void, Durin::UnifiedError::FError> Rejected;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		struct FRejectScope
		{
			FRejectScope() { GRejectAuthoredLoad = true; }
			~FRejectScope() { GRejectAuthoredLoad = false; }
		} Reject;
		auto LoadedValue = LoadObject<DAuthoredArchiveAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		Rejected = LoadedValue ? std::expected<void, Durin::UnifiedError::FError>{} : std::unexpected((*LoadedValueError));
	}
	EXPECT_FALSE(Rejected);
	EXPECT_EQ(Asset, nullptr);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	const auto Loaded = LoadObject<DAuthoredArchiveAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedError);
	Asset = Loaded;
	ASSERT_TRUE(Loaded);
	EXPECT_FALSE(Rejected);
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(FindResidentPackage(Path), Asset->GetPackage());
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, CyclicLoadsCompleteTogetherAndRejectPrematurePublicAccess)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath APath, BPath, IndependentPath, ReentrantPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CompletionA", APath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CompletionB", BPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CompletionIndependent", IndependentPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CompletionReentrant", ReentrantPath));
	DPackageAssetForTest *A = nullptr, *B = nullptr, *Independent = nullptr, *Reentrant = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(APath, A));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BPath, B));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(IndependentPath, Independent));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(ReentrantPath, Reentrant));
	TStrongObjectPtr<DObject> FirstOwner(A), SecondOwner(B), IndependentEdit(Independent);
	Reentrant->ExternalReference = A;
	ASSERT_TRUE(SavePackage(Reentrant->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(ReentrantPath));
	A->Value = 101; B->Value = 202;
	A->ExternalReference = B; B->ExternalReference = A;
	ASSERT_TRUE(SavePackage(A->GetPackage()));
	ASSERT_TRUE(SavePackage(B->GetPackage()));
	ASSERT_TRUE(SavePackage(Independent->GetPackage()));
	FirstOwner.Reset();
	SecondOwner.Reset();
	IndependentEdit.Reset();
	MarkObjectHierarchyAsGarbage(A->GetPackage());
	MarkObjectHierarchyAsGarbage(B->GetPackage());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(IndependentPath));
	struct FReset { ~FReset() { GAuthoredLoadProbe = {}; GAuthoredPostLoadProbe = {}; } } Reset;
	TStrongObjectPtr<DPackage> IndependentOwner;
	uint32 Notifications = 0;
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() == IndependentPath) return;
		++Notifications;
		{
			const auto Report = SavePackageDetailed(Object.GetPackage());
			EXPECT_FALSE(Report);
			EXPECT_TRUE(Report.Error && Report.Error->Is(AssetLoadErrors::InUse));
		}
		const auto& Current = static_cast<DPackageAssetForTest&>(Object);
		const auto* Peer = static_cast<DPackageAssetForTest*>(Current.ExternalReference.Get());
		ASSERT_NE(Peer, nullptr);
		EXPECT_EQ(Peer->Value, Current.Value == 101 ? 202 : 101);
		EXPECT_EQ(FindResidentPackage(APath), nullptr);
		EXPECT_EQ(FindResidentPackage(BPath), nullptr);
		DPackage* Premature = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(APath, nullptr, &LoadedValueError);
			Premature = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::InUse));
		}
		EXPECT_EQ(Premature, nullptr);
		DPackage* Completed = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(IndependentPath, nullptr, &LoadedValueError);
			Completed = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		IndependentOwner = Completed;
		EXPECT_EQ(FindResidentPackage(IndependentPath), Completed);
		DPackage* Recursive = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(ReentrantPath, nullptr, &LoadedValueError);
			Recursive = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::InUse));
		}
		EXPECT_EQ(Recursive, nullptr);
		EXPECT_EQ(FindResidentPackage(ReentrantPath), nullptr);
	};
	uint32 PreloadReads = 0;
	GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
		if (Object.GetPackage()->GetPackagePathIdentity() != APath && Object.GetPackage()->GetPackagePathIdentity() != BPath) return;
		++PreloadReads;
		auto* Peer = static_cast<DPackageAssetForTest&>(Object).ExternalReference.Get();
		ASSERT_NE(Peer, nullptr);
		Ar.Preload(Peer);
		Ar.Preload(Peer);
		EXPECT_FALSE(Ar.IsError());
		EXPECT_EQ(Notifications, 0u);
	};
	DPackage* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(APath, nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(PreloadReads, 2u);
	GAuthoredLoadProbe = {};
	EXPECT_EQ(Notifications, 2u);
	EXPECT_EQ(FindResidentPackage(APath), Loaded);
	ASSERT_NE(FindResidentPackage(BPath), nullptr);
	GAuthoredPostLoadProbe = {};
	MarkObjectHierarchyAsGarbage(FindResidentPackage(APath));
	MarkObjectHierarchyAsGarbage(FindResidentPackage(BPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	// Failure in one restored member invalidates the entire incomplete cycle.
	GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
		if (Object.GetPackage()->GetPackagePathIdentity() == APath)
			Ar.Fail(EArchiveFailureCode::InvalidData, "Rejected cycle member");
	};
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(APath, nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(PackageReadErrors::CorruptFile));
	}
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(FindResidentPackage(APath), nullptr);
	EXPECT_EQ(FindResidentPackage(BPath), nullptr);
	EXPECT_NE(FindResidentPackage(IndependentPath), nullptr);
	GAuthoredLoadProbe = {};
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(ReentrantPath));
	FPackageLoadTransaction Retry;
	{
		auto LoadedValue = Retry.LoadPackageDetailed(APath);
		Loaded = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_TRUE(Retry.Unload());
	EXPECT_EQ(FindResidentPackage(APath), nullptr);
	EXPECT_EQ(FindResidentPackage(BPath), nullptr);
	IndependentOwner.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(IndependentPath));
}

TEST(FPackageAssetTests, CallbackExceptionsCleanIncompleteLoadsAndAllowSamePathRetry)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CompletionException", Path));
	DAuthoredArchiveAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	struct FReset { ~FReset() { GAuthoredLoadProbe = {}; GAuthoredPostLoadProbe = {}; } } Reset;
	for (bool bPostLoad : {false, true})
	{
		uint32 SideEffects = 0;
		if (bPostLoad) GAuthoredPostLoadProbe = [&](DObject&) { ++SideEffects; throw std::runtime_error("notification exception"); };
		else GAuthoredLoadProbe = [](DObject&, FArchive&) { throw std::runtime_error("serializer exception"); };
		DPackage* Loaded = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(Path, nullptr, &LoadedValueError);
			Loaded = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::InvalidObjectGraph));
		}
		EXPECT_EQ(Loaded, nullptr);
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		EXPECT_FALSE(IsPackageLoading(Path));
		EXPECT_EQ(SideEffects, bPostLoad ? 1u : 0u); // Notification effects are not compensated.
		GAuthoredLoadProbe = {}; GAuthoredPostLoadProbe = {};
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(Path, nullptr, &LoadedValueError);
			Loaded = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	}
}

TEST(FPackageAssetTests, PackageLoadBindingsAttachSnapshotWithoutUsingLiveBulkResource)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrivateBulkArchive", Path));
	DBulkPackageAssetForTest* Live = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Live));
	const FByteBuffer Saved(EditorBulkDataExternalThreshold + 1, std::byte{0x51});
	ASSERT_TRUE(Live->Payload.UpdatePayload(Saved));
	ASSERT_TRUE(SavePackage(Live->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Live = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	const auto LiveResource = GetPackageResourceManager().FindPackage(Path.ToString());
	ASSERT_NE(LiveResource, nullptr);
	const auto File = Testing::GetTestWorkDirectory() / "Assets" / "PrivateBulkArchive.dasset";
	FPreparedPackageResource Prepared;
	{
		auto ValueResult = FPreparedPackageResource::Read(Path, File, 1024 * 1024);
		ASSERT_TRUE(ValueResult);
		Prepared = std::move(*ValueResult);
	}
	FAssetPackageInspection Inspection;
	ASSERT_TRUE(InspectAssetPackage(File.generic_string(), Inspection));
	const auto* StoredField = Inspection.FindField("Payload");
	ASSERT_NE(StoredField, nullptr);
	FPackageBulkStorageDescriptor Storage;
	ASSERT_TRUE(StoredField->TryReadEditorBulkDataStorageDescriptor(Storage));
	ObjectPackage::FLinkerTables Linker;
	ObjectPackage::FPropertyTag Field{.DeclaringType = StoredField->DeclaringClass, .FieldName = StoredField->Name,
		.Type = {.Kind = ObjectPackage::EValueKind::BulkData}};
	Field.Value.BulkElementSize = 1;
	Field.Value.BulkAlignment = Storage.Alignment;
	Field.Value.BulkOffset = Storage.SegmentOffset;
	Field.Value.BulkStoredSize = Storage.StoredByteCount;
	Field.Value.BulkContentHash = Storage.ContentHash;
	Field.Value.BulkStorage = ObjectPackage::EBulkStorageKind::External;
	Field.Value.bBulkPayloadAvailable = false;
	Linker.Schemas.push_back({Field.DeclaringType, {{Field.FieldName, Field.Type}}});
	DPackage* Private = CreatePreparedPackage(Path);
	ASSERT_TRUE(Private);
	auto* Candidate = NewObject<DBulkPackageAssetForTest>(Private, Live->GetFName());
	DObject* Objects[] = {Candidate};
	// A live resource exists at the same path, but cannot satisfy a missing binding.
	EXPECT_FALSE(ReadPackageExportForTest(*Candidate, std::span{&Field, 1}, Linker, Objects, {}));
	FPackageLoadBindings Bindings{.BulkResource = Prepared.GetBulkResource()};
	ASSERT_TRUE(ReadPackageExportForTest(*Candidate, std::span{&Field, 1}, Linker, Objects, Bindings));
	EXPECT_FALSE(Candidate->Payload.IsMemoryResident());
	EXPECT_EQ(Candidate->Payload.GetPayloadId(), Storage.ContentHash);
	Bindings = {};
	Prepared = {};
	const FByteBuffer Edited(Saved.size(), std::byte{0x73});
	ASSERT_TRUE(Live->Payload.UpdatePayload(Edited));
	Live->GetPackage()->MarkDirty();
	Live->SetFlags(Durin::EObjectFlags::Standalone);
	const bool bWasDirty = Live->GetPackage()->IsDirty();
	auto BulkFile = File;
	BulkFile.replace_extension(".dbulk");
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Edited, BulkFile));
	const auto Captured = Candidate->Payload.GetPayload().GetResult();
	ASSERT_TRUE(Captured);
	EXPECT_TRUE(std::ranges::equal(*Captured, Saved));
	EXPECT_TRUE(std::ranges::equal(Live->Payload.GetPayload().GetResult().value(), Edited));
	EXPECT_EQ(GetPackageResourceManager().FindPackage(Path.ToString()), LiveResource);
	EXPECT_FALSE(LiveResource->IsRetired());
	EXPECT_EQ(FindPackage(Path.GetView()), Live->GetPackage());
	EXPECT_TRUE(Live->GetPackage()->IsDirty());
	EXPECT_EQ(Live->GetPackage()->IsDirty(), bWasDirty);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Saved, BulkFile));
	MarkObjectHierarchyAsGarbage(Private);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Live->GetPackage()->ClearDirty();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, PreparedClosureReadsSavedBytesWithoutChangingLivePackage)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PreparedClosure", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const FByteBuffer Saved(EditorBulkDataExternalThreshold + 1, std::byte{0x51});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Saved));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	DPackage* Live = Asset->GetPackage();
	const FByteBuffer Edited(Saved.size(), std::byte{0x73});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Edited));
	Live->MarkDirty();
	const bool bWasDirty = Live->IsDirty();
	const auto ResourceBefore = GetPackageResourceManager().FindPackage(Path.ToString());
	const auto ObjectCount = GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished).size();
	const auto File = Testing::GetTestWorkDirectory() / "Assets" / "PreparedClosure.dasset";
	FPreparedPackageResource Prepared;
	const auto Result = FPreparedPackageResource::Read(Path, File, 1024 * 1024);
	if (Result) { Prepared = std::move(*Result); }
	ASSERT_TRUE(Result) << FormatPreparedPackageResourceError(Result.error());
	ASSERT_TRUE(Prepared.Revalidate());
	EXPECT_EQ(FindPackage(Path.GetView()), Live);
	EXPECT_EQ(GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished).size(), ObjectCount);
	EXPECT_EQ(GetPackageResourceManager().FindPackage(Path.ToString()), ResourceBefore);
	EXPECT_TRUE(Live->IsDirty());
	EXPECT_EQ(Live->IsDirty(), bWasDirty);
	EXPECT_TRUE(std::ranges::equal(Asset->Payload.GetPayload().GetResult().value(), Edited));
	ASSERT_NE(Prepared.GetBulkResource(), nullptr);
	const auto Captured = Prepared.GetBulkResource()->ReadRange(0, Saved.size());
	ASSERT_TRUE(Captured);
	EXPECT_TRUE(std::ranges::equal(*Captured, Saved));
	const auto OriginalResource = Prepared.GetBulkResource();
	const auto BudgetFailure = FPreparedPackageResource::Read(Path, File, 1);
	if (BudgetFailure) { Prepared = std::move(*BudgetFailure); }
	EXPECT_EQ(BudgetFailure.error().Code, EPreparedPackageResourceError::BudgetExceeded);
	EXPECT_TRUE(BudgetFailure.error().Message.contains("main file exceeds"));
	EXPECT_TRUE(BudgetFailure.error().Message.contains("MaximumBytes: 1"));
	EXPECT_TRUE(BudgetFailure.error().Message.contains(std::format("MainBytes: {}", Prepared.GetMainBytes().size())));
	FByteBuffer Damaged(Prepared.GetMainBytes().begin(), Prepared.GetMainBytes().end());
	Damaged.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Damaged, File));
	const auto InvalidMain = FPreparedPackageResource::Read(Path, File, 1024 * 1024);
	if (InvalidMain) { Prepared = std::move(*InvalidMain); }
	EXPECT_EQ(InvalidMain.error().Code, EPreparedPackageResourceError::InvalidClosure);
	EXPECT_FALSE(InvalidMain.error().Message.empty());
	EXPECT_TRUE(InvalidMain.error().Message.contains(File.generic_string()));
	EXPECT_EQ(Prepared.GetBulkResource(), OriginalResource);
	EXPECT_EQ(FindPackage(Path.GetView()), Live);
	EXPECT_EQ(Live->IsDirty(), bWasDirty);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Prepared.GetMainBytes(), File));
	Live->ClearDirty(); // End the deliberately dirty fixture before removal admission.
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, OrdinarySaveSurvivesUnrelatedRegistryScanFailure)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/SaveDuringScanFailure", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const auto Broken = Testing::GetTestWorkDirectory() / "Assets" / "Unrelated.dasset";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer(3, std::byte{1}), Broken));
	EXPECT_FALSE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	EXPECT_FALSE(Asset->GetPackage()->IsDirty());
	EXPECT_TRUE(FindPackageExact(Path));
	EXPECT_FALSE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	std::filesystem::remove(Broken);
	EXPECT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
}

TEST(FPackageAssetTests, SaveTaskFailurePreservesLazyBulkSourceForRetry)
{
	std::optional<Durin::UnifiedError::FError> ReloadedError;
	using namespace Durin;
	InitializeAssetTests();
	const bool bOwnScheduler = !IsTaskSchedulerRunning();
	if (bOwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
	if (!GetGameThreadDeferredWorkQueueDiagnostics().bInstalled) ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
	PackageSavePrivate::SetAsyncSaveAdmission(true);
	struct FScope
	{
		bool bOwn;
		~FScope() { (void)DPackage::DrainAsyncSaves(); if (bOwn) ShutdownTaskSystem(); }
	} Scope{bOwnScheduler};
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LazySaveRetry", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	FByteBuffer Payload(static_cast<size_t>(EditorBulkDataExternalThreshold + 17), std::byte{0x5a});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_FALSE(Asset->Payload.IsMemoryResident());
	Asset->GetPackage()->MarkDirty();
	Tasks::TTask<FSavePackageResult> Save;
	{
		Testing::FScopedPackageSaveFault Fault([](auto Phase, size_t) {
			return Phase == Testing::EPackageSaveFaultPoint::PublishPackage;
		});
		Save = SavePackageAsync(Asset->GetPackage());
	}
	ASSERT_TRUE(Save.IsValid());
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.IsCompleted());
	EXPECT_FALSE(Save.GetResult());
	EXPECT_EQ(Save.GetResult().Effect, ESavePackageEffect::None);
	EXPECT_TRUE(Asset->GetPackage()->IsDirty());
	EXPECT_FALSE(IsAssetRegistryProjectionFenced(Path));
	const auto Retained = Asset->Payload.GetPayload().GetResult();
	ASSERT_TRUE(Retained);
	EXPECT_TRUE(std::ranges::equal(Retained->GetBytes(), Payload));
	auto Retry = SavePackageAsync(Asset->GetPackage());
	ASSERT_TRUE(Retry.IsValid());
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Retry.IsCompleted());
	EXPECT_TRUE(Retry.GetResult()) << (Retry.GetResult().Error ? Retry.GetResult().Error->ToString() : std::string{});
	EXPECT_FALSE(Asset->GetPackage()->IsDirty());
	ASSERT_TRUE(UnloadPackage(Path));
	const auto Reloaded = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &ReloadedError);
	ASSERT_TRUE(Reloaded);
	const auto SavedPayload = Reloaded->Payload.GetPayload().GetResult();
	ASSERT_TRUE(SavedPayload);
	EXPECT_TRUE(std::ranges::equal(SavedPayload->GetBytes(), Payload));
}

TEST(FPackageAssetTests, AsyncSaveClearsDirtyAfterSnapshotUnlessKeepDirtyIsRequested)
{
	using namespace Durin;
	InitializeAssetTests();
	const bool bOwnScheduler = !IsTaskSchedulerRunning();
	if (bOwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
	if (!GetGameThreadDeferredWorkQueueDiagnostics().bInstalled) ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
	PackageSavePrivate::SetAsyncSaveAdmission(true);
	struct FSchedulerScope
	{
		bool bOwn;
		~FSchedulerScope() { (void)DPackage::DrainAsyncSaves(); if (bOwn) ShutdownTaskSystem(); }
	} Scheduler{bOwnScheduler};
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/EditedDuringSave", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Package = Asset->GetPackage();
	Asset->Label = "Captured";
	Package->MarkDirty();
	auto Save = SavePackageAsync(Package, {.bKeepDirty = true});
	ASSERT_TRUE(Save.IsValid());
	Asset->Label = "Edited";
	Package->MarkDirty();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.GetResult());
	EXPECT_TRUE(Package->IsDirty());
	Save = SavePackageAsync(Package);
	ASSERT_TRUE(Save.IsValid());
	Asset->Label = "Later edit";
	Package->MarkDirty();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.GetResult());
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(UnloadPackage(Path));
	Asset = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(Asset->Label, "Edited");
}

TEST(FPackageAssetTests, AsyncSaveChecksHardReferenceIdentityButIgnoresDependencyContentAndSoftTargets)
{
	using namespace Durin;
	InitializeAssetTests();
	const bool bOwnScheduler = !IsTaskSchedulerRunning();
	if (bOwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
	if (!GetGameThreadDeferredWorkQueueDiagnostics().bInstalled) ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
	PackageSavePrivate::SetAsyncSaveAdmission(true);
	struct FSchedulerScope { bool bOwn; ~FSchedulerScope() { (void)DPackage::DrainAsyncSaves(); if (bOwn) ShutdownTaskSystem(); } } Scheduler{bOwnScheduler};
	FPackagePath SourcePath, HardPath, SoftPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/AsyncSource", SourcePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/AsyncHard", HardPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/AsyncSoft", SoftPath));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	DPackageAssetForTest* Hard = nullptr;
	DPackageAssetForTest* Soft = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Source));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(HardPath, Hard));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SoftPath, Soft));
	ASSERT_TRUE(SavePackage(Hard->GetPackage()));
	ASSERT_TRUE(SavePackage(Soft->GetPackage()));
	Source->HardReference = Hard;
	Source->SoftReference = Testing::MakePackageLeafAssetObjectPathForTests(SoftPath);
	auto Save = SavePackageAsync((Source->GetPackage()));
	ASSERT_TRUE(Save.IsValid());
	Hard->Label = "Changed dependency content";
	Hard->GetPackage()->MarkDirty();
	ASSERT_TRUE(SavePackage(Hard->GetPackage()));
	FAssetRegistryDelta Delta{.ExpectedRevision = CaptureAssetRegistryPublication().ExpectedRevision};
	Delta.Removes.push_back(SoftPath);
	ASSERT_TRUE(PublishAssetRegistryDelta(std::move(Delta)));
	DPackage::WaitForAsyncFileWrites();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_TRUE(Save.GetResult());
	Save = {};
	Source->GetPackage()->MarkDirty();
	Save = SavePackageAsync((Source->GetPackage()));
	ASSERT_TRUE(Save.IsValid());
	auto Changed = *FindPackageExact(HardPath);
	Changed.TopLevelAssets.front().AssetClassName = "Tests::OtherClass";
	Delta = {.ExpectedRevision = CaptureAssetRegistryPublication().ExpectedRevision};
	Delta.Replaces.push_back(std::move(Changed));
	ASSERT_TRUE(PublishAssetRegistryDelta(std::move(Delta)));
	DPackage::WaitForAsyncFileWrites();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_TRUE(Save.GetResult().Error && Save.GetResult().Error->Is(AssetWriteErrors::StaleData));
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
}

TEST(FPackageAssetTests, AsyncSaveRejectsChangedDestinationAndStagedClosureFiles)
{
	using namespace Durin;
	InitializeAssetTests();
	const bool bOwnScheduler = !IsTaskSchedulerRunning();
	if (bOwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
	if (!GetGameThreadDeferredWorkQueueDiagnostics().bInstalled) ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
	PackageSavePrivate::SetAsyncSaveAdmission(true);
	struct FSchedulerScope { bool bOwn; ~FSchedulerScope() { (void)DPackage::DrainAsyncSaves(); if (bOwn) ShutdownTaskSystem(); } } Scheduler{bOwnScheduler};
	for (bool bStage : {false, true}) for (bool bBulk : {false, true})
	{
		SCOPED_TRACE(std::format("stage={}, bulk={}", bStage, bBulk));
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/AsyncFileConflict{}{}", bStage, bBulk), Path));
		DBulkPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		FByteBuffer Payload(static_cast<size_t>(EditorBulkDataExternalThreshold + 17), std::byte{0x5a});
		ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto Metadata = FindPackageExact(Path).Data;
		ASSERT_TRUE(Metadata);
		const auto Main = std::filesystem::path(Metadata->PhysicalPath);
		auto Bulk = Main; Bulk.replace_extension(".dbulk");
		Payload.front() = std::byte{0x63};
		ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
		Asset->GetPackage()->MarkDirty();
			auto Save = SavePackageAsync((Asset->GetPackage()));
		ASSERT_TRUE(Save.IsValid());
		DPackage::WaitForAsyncFileWrites();
		auto Changed = bBulk ? Bulk : Main;
		if (bStage)
		{
			const auto Prefix = Changed.filename().string() + ".save-";
			std::filesystem::path Stage;
			for (const auto& Entry : std::filesystem::directory_iterator(Main.parent_path()))
				if (Entry.path().filename().string().starts_with(Prefix))
				{
					ASSERT_TRUE(Stage.empty());
					Stage = Entry.path();
				}
			ASSERT_FALSE(Stage.empty());
			Changed = Stage;
		}
		std::filesystem::resize_file(Changed, std::filesystem::file_size(Changed) + 1);
		FByteBuffer MainBefore, BulkBefore, MainAfter, BulkAfter;
		auto MainBeforeRead = FFileHelper::LoadFileToArray(Main);
		ASSERT_TRUE(MainBeforeRead) << MainBeforeRead.error().GetMessage();
		MainBefore = std::move(*MainBeforeRead);
		auto BulkBeforeRead = FFileHelper::LoadFileToArray(Bulk);
		ASSERT_TRUE(BulkBeforeRead) << BulkBeforeRead.error().GetMessage();
		BulkBefore = std::move(*BulkBeforeRead);
		const UnifiedError::FErrorId Expected{"PackageWrite", bStage ? "CorruptFile" : "StaleData"};
		ASSERT_TRUE(DPackage::DrainAsyncSaves());
		ASSERT_TRUE(Save.GetResult().Error);
		EXPECT_TRUE(Save.GetResult().Error->Is(Expected)) << Save.GetResult().Error->ToString();
		EXPECT_TRUE(Asset->GetPackage()->IsDirty());
		EXPECT_EQ(FindPackageExact(Path).Data, Metadata);
		auto MainAfterRead = FFileHelper::LoadFileToArray(Main);
		ASSERT_TRUE(MainAfterRead) << MainAfterRead.error().GetMessage();
		MainAfter = std::move(*MainAfterRead);
		auto BulkAfterRead = FFileHelper::LoadFileToArray(Bulk);
		ASSERT_TRUE(BulkAfterRead) << BulkAfterRead.error().GetMessage();
		BulkAfter = std::move(*BulkAfterRead);
		EXPECT_EQ(MainAfter, MainBefore);
		EXPECT_EQ(BulkAfter, BulkBefore);
		Save = {};
		if (bStage) EXPECT_FALSE(std::filesystem::exists(Changed));
	}
}

TEST(FPackageAssetTests, BatchFailureKeepsEarlierCommitAndDoesNotAttemptLaterPackages)
{
	using namespace Durin;
	for (const auto Failure : {Durin::Testing::EPackageSaveFaultPoint::StagePackage,
		Durin::Testing::EPackageSaveFaultPoint::PublishPackage, Durin::Testing::EPackageSaveFaultPoint::PublishRegistry})
	{
		InitializeAssetTests();
		std::array<FPackagePath, 3> Paths;
		std::array<DPackage*, 3> Packages;
		std::array<DBulkPackageAssetForTest*, 3> Assets{};
		const FByteBuffer Original(EditorBulkDataExternalThreshold + 1, std::byte{0x51});
		const FByteBuffer Edited(Original.size(), std::byte{0x73});
		const auto Root = Testing::GetTestWorkDirectory() / "Assets";
		for (size_t Index = 0; Index < 3; ++Index)
		{
			ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/Sequential{}", Index), Paths[Index]));
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(Paths[Index], Assets[Index]));
			Packages[Index] = Assets[Index]->GetPackage();
			ASSERT_TRUE(Assets[Index]->Payload.UpdatePayload(Original));
			ASSERT_TRUE(SavePackage(Packages[Index]));
			ASSERT_TRUE(Assets[Index]->Payload.UpdatePayload(Edited));
			Packages[Index]->MarkDirty();
		}
		// The batch must follow the explicitly supplied order, without choosing a root.
		const std::array Input{Packages[2], Packages[0], Packages[1]};
		bool bAttemptedThird = false;
		const auto Batch = ([&] { Durin::Testing::FScopedPackageSaveFault Fault([&](Durin::Testing::EPackageSaveFaultPoint Phase, size_t Index) {
				bAttemptedThird |= Index == 2;
				return Phase == Failure && Index == 1;
			}); return Durin::SavePackages(Input, {}); }());
		EXPECT_FALSE(Batch);
		EXPECT_EQ(Batch.SavedPackages, std::vector{Paths[2]});
		EXPECT_EQ(Batch.FailedPackage, Paths[0]);
		EXPECT_FALSE(bAttemptedThird);
		EXPECT_EQ(Packages[0]->IsDirty(), Failure != Durin::Testing::EPackageSaveFaultPoint::PublishRegistry);
		EXPECT_TRUE(Packages[1]->IsDirty());
		EXPECT_FALSE(Packages[2]->IsDirty());
		for (size_t Index = 0; Index < 3; ++Index)
		{
			FByteBuffer Bytes;
			auto BytesRead = FFileHelper::LoadFileToArray(Root / std::format("Sequential{}.dbulk", Index));
			ASSERT_TRUE(BytesRead) << BytesRead.error().GetMessage();
			Bytes = std::move(*BytesRead);
			EXPECT_EQ(Bytes, Index == 2 || (Index == 0 && Failure == Durin::Testing::EPackageSaveFaultPoint::PublishRegistry) ? Edited : Original);
			EXPECT_TRUE(FindPackageExact(Paths[Index]));
			EXPECT_EQ(IsAssetRegistryProjectionFenced(Paths[Index]),
				Index == 0 && Failure == Durin::Testing::EPackageSaveFaultPoint::PublishRegistry);
		}
		ASSERT_TRUE(RefreshAssetRegistry());
		const std::array RetryInput{Packages[0], Packages[1]};
		const auto Retry = SavePackages(RetryInput);
		ASSERT_TRUE(Retry) << (Retry.Result.Error ? Retry.Result.Error->ToString() : std::string{});
		EXPECT_EQ(Retry.SavedPackages, (std::vector{Paths[0], Paths[1]}));
		for (const auto& Path : Paths) ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
	}
}

TEST(FPackageAssetTests, BatchSaveFreezesInputOrderAcrossSaveCallbacks)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath FirstPath, SecondPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/BatchInputFirst", FirstPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/BatchInputSecond", SecondPath));
	DPackageAssetForTest* First = nullptr;
	DPackageAssetForTest* Second = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FirstPath, First));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SecondPath, Second));
	std::array Packages{First->GetPackage(), Second->GetPackage()};
	FAssetBatchSaveResult Saved;
	{
		Durin::Testing::FScopedPackageSaveFault Fault([&](auto Phase, size_t Index) {
			if (Phase == Durin::Testing::EPackageSaveFaultPoint::StagePackage && Index == 0)
				Packages[1] = nullptr;
			return false;
		});
		Saved = SavePackages(Packages);
	}
	ASSERT_TRUE(Saved) << (Saved.Result.Error ? Saved.Result.Error->ToString() : std::string{});
	EXPECT_EQ(Packages[1], nullptr);
	EXPECT_EQ(Saved.SavedPackages, (std::vector{FirstPath, SecondPath}));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(FirstPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(SecondPath));
}

TEST(FPackageAssetTests, BatchInvalidLaterPackageKeepsNewlyCreatedFirstPackage)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/SequentialNew", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const std::array<DPackage*, 2> Packages{Asset->GetPackage(), nullptr};
	const auto Batch = SavePackages(Packages);
	EXPECT_TRUE(Batch.Result.Error && Batch.Result.Error->Is(AssetWriteErrors::InvalidData));
	EXPECT_EQ(Batch.SavedPackages, std::vector{Path});
	EXPECT_FALSE(Asset->GetPackage()->IsDirty());
	EXPECT_FALSE(Asset->GetPackage()->IsNewlyCreated());
	EXPECT_TRUE(FindPackageExact(Path));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, OrdinaryBatchRegistryFailureKeepsCurrentContentAndStopsBeforeNextPackage)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath ExistingPath, NewPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TransactionalExisting", ExistingPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TransactionalNew", NewPath));
	DBulkPackageAssetForTest* Existing = nullptr;
	DBulkPackageAssetForTest* Added = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(ExistingPath, Existing));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(NewPath, Added));
	const FByteBuffer Original(EditorBulkDataExternalThreshold + 1, std::byte{0x51});
	const FByteBuffer Edited(Original.size(), std::byte{0x73});
	ASSERT_TRUE(Existing->Payload.UpdatePayload(Original));
	ASSERT_TRUE(SavePackage(Existing->GetPackage()));
	const auto Root = Testing::GetTestWorkDirectory() / "Assets";
	FByteBuffer BeforeMain, BeforeBulk;
	auto BeforeMainRead = FFileHelper::LoadFileToArray(Root / "TransactionalExisting.dasset");
	ASSERT_TRUE(BeforeMainRead) << BeforeMainRead.error().GetMessage();
	BeforeMain = std::move(*BeforeMainRead);
	auto BeforeBulkRead = FFileHelper::LoadFileToArray(Root / "TransactionalExisting.dbulk");
	ASSERT_TRUE(BeforeBulkRead) << BeforeBulkRead.error().GetMessage();
	BeforeBulk = std::move(*BeforeBulkRead);
	ASSERT_TRUE(Existing->Payload.UpdatePayload(Edited));
	ASSERT_TRUE(Added->Payload.UpdatePayload(Edited));
	Existing->GetPackage()->MarkDirty();
	Added->GetPackage()->MarkDirty();
	const auto Projection = CaptureAssetRegistryPublication();
	DPackage* Packages[]{Existing->GetPackage(), Added->GetPackage()};
	const auto Failed = ([&] { Durin::Testing::FScopedPackageSaveFault Fault([](Durin::Testing::EPackageSaveFaultPoint Phase, size_t) { return Phase == Durin::Testing::EPackageSaveFaultPoint::PublishRegistry; }); return Durin::SavePackages(Packages, {}); }()).Result;
	EXPECT_FALSE(Failed);
	EXPECT_TRUE(IsPackageSaveCommitted(Failed));
	EXPECT_EQ(Failed.Effect, ESavePackageEffect::ContentCommittedProjectionPending);
	FByteBuffer AfterMain, AfterBulk;
	auto AfterMainRead = FFileHelper::LoadFileToArray(Root / "TransactionalExisting.dasset");
	ASSERT_TRUE(AfterMainRead) << AfterMainRead.error().GetMessage();
	AfterMain = std::move(*AfterMainRead);
	auto AfterBulkRead = FFileHelper::LoadFileToArray(Root / "TransactionalExisting.dbulk");
	ASSERT_TRUE(AfterBulkRead) << AfterBulkRead.error().GetMessage();
	AfterBulk = std::move(*AfterBulkRead);
	EXPECT_NE(AfterMain, BeforeMain);
	EXPECT_EQ(AfterBulk, Edited);
	EXPECT_FALSE(std::filesystem::exists(Root / "TransactionalNew.dasset"));
	EXPECT_FALSE(std::filesystem::exists(Root / "TransactionalNew.dbulk"));
	EXPECT_FALSE(Existing->GetPackage()->IsDirty());
	EXPECT_TRUE(Added->GetPackage()->IsDirty());
	EXPECT_EQ(CaptureAssetRegistryPublication().ExpectedRevision, Projection.ExpectedRevision);
	EXPECT_TRUE(IsAssetRegistryProjectionFenced(ExistingPath));
	EXPECT_FALSE(IsAssetRegistryProjectionFenced(NewPath));
	ASSERT_TRUE(RefreshAssetRegistry());
	ASSERT_TRUE(SavePackages(Packages, {}).Result);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(NewPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(ExistingPath));
}

TEST(FPackageAssetTests, RegistryFailureKeepsCommittedStableClosure)
{
	std::optional<Durin::UnifiedError::FError> ObjectLoadError;
	std::optional<Durin::UnifiedError::FError> PackageLoadError;
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/V8FirstFailure", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Durin::FByteBuffer Payload(
		static_cast<size_t>(Durin::EditorBulkDataExternalThreshold + 1),
		std::byte{0x51});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	Durin::DPackage* Packages[] = {Asset->GetPackage()};
	Durin::Testing::FScopedPackageNotificationCount Saved(Durin::OnPackageSaved(), Asset->GetPackage());
	const Durin::FSavePackageResult Result = ([&] { Durin::Testing::FScopedPackageSaveFault Fault([](Durin::Testing::EPackageSaveFaultPoint Phase, size_t) {
				return Phase == Durin::Testing::EPackageSaveFaultPoint::PublishRegistry;
			}); return Durin::SavePackages(
		Packages, {}); }()).Result;
	EXPECT_TRUE(Result.Error && Result.Error->Is(Durin::AssetWriteErrors::StaleData));
	EXPECT_EQ(Saved.Count, 1);
	EXPECT_EQ(Result.Effect,
		Durin::ESavePackageEffect::ContentCommittedProjectionPending);
	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "Assets";
	EXPECT_TRUE(std::filesystem::exists(Root / "V8FirstFailure.dasset"));
	EXPECT_TRUE(std::filesystem::exists(Root / "V8FirstFailure.dbulk"));
	for (const auto& Entry : std::filesystem::directory_iterator(Root))
		if (Entry.path().filename().string().starts_with("V8FirstFailure."))
			EXPECT_NE(Entry.path().extension(), ".tmp");
	EXPECT_TRUE(Durin::IsAssetRegistryProjectionFenced(Path));
	Durin::DPackage* BlockedPackage = nullptr;
	Durin::FAssetLoadReport BlockedReport;
	const auto PackageLoad = Durin::LoadPackage(Path, &BlockedReport, &PackageLoadError);
	BlockedPackage = PackageLoad;
	EXPECT_FALSE(PackageLoad);
	EXPECT_EQ(BlockedPackage, nullptr);

	EXPECT_EQ(BlockedReport.PackageFileReadCount, 0u);
	DBulkPackageAssetForTest* BlockedObject = nullptr;
	const auto ObjectLoad = Durin::LoadObject<DBulkPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &BlockedReport, &ObjectLoadError);
	BlockedObject = ObjectLoad;
	EXPECT_FALSE(ObjectLoad);
	EXPECT_EQ(BlockedObject, nullptr);

	EXPECT_EQ(BlockedReport.PackageFileReadCount, 0u);
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	EXPECT_FALSE(Durin::IsAssetRegistryProjectionFenced(Path));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, OrdinaryV8PublishesLoadsAndRollsBackExternalClosure)
{
	std::optional<Durin::UnifiedError::FError> ReloadBulkResultError;
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/V6ExternalClosure", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Durin::FByteBuffer Payload(
		static_cast<size_t>(Durin::EditorBulkDataExternalThreshold + 17),
		std::byte{0x5a});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));

	auto V6Save = Durin::SavePackageDetailed(Asset->GetPackage());
	ASSERT_TRUE(V6Save) << (V6Save.Error ? V6Save.Error->ToString() : std::string{});
	const Durin::FPackageCatalogEntry V6Data =
		Durin::FindPackageExact(Path);
	ASSERT_TRUE(V6Data);
	EXPECT_EQ(V6Data->FormatVersion, Durin::OrdinaryAssetPackageWriterVersion);
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(V6Data->PhysicalPath, Inspection));
	EXPECT_EQ(Inspection.Header.FormatVersion,
		Durin::OrdinaryAssetPackageWriterVersion);
	std::vector<Durin::FPackageBulkStorageDescriptor> Descriptors;
	std::string Error;
	{
		auto ValueResult = Durin::InspectEditorBulkDataStorageDescriptors(Inspection);
		ASSERT_TRUE(ValueResult);
		Descriptors = std::move(*ValueResult);
	}
	ASSERT_EQ(Descriptors.size(), 1u);
	EXPECT_EQ(Descriptors.front().StorageKind,
		Durin::EPackageBulkStorageKind::External);
	std::vector<std::filesystem::path> Companions;
	{
		auto ValueResult = Durin::InspectEditorBulkDataCompanionPaths(V6Data->PhysicalPath, Inspection);
		ASSERT_TRUE(ValueResult);
		Companions = std::move(*ValueResult);
	}
	ASSERT_EQ(Companions.size(), 1u);
	EXPECT_TRUE(std::filesystem::is_regular_file(Companions.front()));
	EXPECT_EQ(Companions.front().filename(), "V6ExternalClosure.dbulk");
	std::filesystem::path BackupPath = Companions.front();
	BackupPath += ".durin-backup";
	EXPECT_FALSE(std::filesystem::exists(BackupPath));
	std::filesystem::copy_file(
		Companions.front(), BackupPath,
		std::filesystem::copy_options::overwrite_existing);
	std::vector<std::filesystem::path> Orphans;
	{
		auto ValueResult = Durin::InspectOrphanedEditorBulkDataCompanionPaths(V6Data->PhysicalPath, Inspection);
		ASSERT_TRUE(ValueResult);
		Orphans = std::move(*ValueResult);
	}
	EXPECT_TRUE(Orphans.empty());

	Durin::FByteBuffer LoadedPayload;
	auto LoadedPayloadRead = Durin::FFileHelper::LoadFileToArray(Companions.front());
	ASSERT_TRUE(LoadedPayloadRead) << LoadedPayloadRead.error().GetMessage();
	LoadedPayload = std::move(*LoadedPayloadRead);
	EXPECT_TRUE(std::ranges::equal(LoadedPayload, Payload));
	EXPECT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	EXPECT_TRUE(std::filesystem::exists(BackupPath));
	ASSERT_TRUE(std::filesystem::remove(BackupPath));

	Durin::FByteBuffer BeforeFailedReplacement;
	auto BeforeFailedReplacementRead = Durin::FFileHelper::LoadFileToArray(Companions.front());
	ASSERT_TRUE(BeforeFailedReplacementRead) << BeforeFailedReplacementRead.error().GetMessage();
	BeforeFailedReplacement = std::move(*BeforeFailedReplacementRead);
	std::ranges::fill(Payload, std::byte{0x63});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	Durin::DPackage* ReplacementUnit[] = {Asset->GetPackage()};
	const Durin::FSavePackageResult FailedReplacement = ([&] { Durin::Testing::FScopedPackageSaveFault Fault([](Durin::Testing::EPackageSaveFaultPoint Phase, size_t) {
					return Phase == Durin::Testing::EPackageSaveFaultPoint::PublishRegistry;
				}); return Durin::SavePackages(ReplacementUnit, {}); }()).Result;
	EXPECT_TRUE(FailedReplacement.Error && FailedReplacement.Error->Is(Durin::AssetWriteErrors::StaleData));
	Durin::FByteBuffer AfterFailedReplacement;
	auto AfterFailedReplacementRead = Durin::FFileHelper::LoadFileToArray(Companions.front());
	ASSERT_TRUE(AfterFailedReplacementRead) << AfterFailedReplacementRead.error().GetMessage();
	AfterFailedReplacement = std::move(*AfterFailedReplacementRead);
	EXPECT_NE(AfterFailedReplacement, BeforeFailedReplacement);
	EXPECT_FALSE(std::filesystem::exists(BackupPath));
	EXPECT_TRUE(Durin::IsAssetRegistryProjectionFenced(Path));
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	EXPECT_FALSE(Durin::IsAssetRegistryProjectionFenced(Path));
	Durin::FByteBuffer AfterCommittedReplacement;
	auto AfterCommittedReplacementRead = Durin::FFileHelper::LoadFileToArray(Companions.front());
	ASSERT_TRUE(AfterCommittedReplacementRead) << AfterCommittedReplacementRead.error().GetMessage();
	AfterCommittedReplacement = std::move(*AfterCommittedReplacementRead);
	EXPECT_EQ(AfterCommittedReplacement, AfterFailedReplacement);
	EXPECT_FALSE(std::filesystem::exists(BackupPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	DBulkPackageAssetForTest* ReloadedBulk = nullptr;
	const auto ReloadBulkResult =
		Durin::LoadObject<DBulkPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &ReloadBulkResultError);
		ReloadedBulk = ReloadBulkResult;
	ASSERT_TRUE(ReloadBulkResult) << (*ReloadBulkResultError);
	ASSERT_NE(ReloadedBulk, nullptr);
	EXPECT_FALSE(ReloadedBulk->Payload.IsMemoryResident());
	const Durin::FPackageResourceReadResult ReloadedPayload =
		ReloadedBulk->Payload.GetPayload().GetResult();
	ASSERT_TRUE(ReloadedPayload) << Durin::FormatPackageResourceReadError(ReloadedPayload);
	EXPECT_FALSE(ReloadedBulk->Payload.IsMemoryResident());
	EXPECT_TRUE(std::ranges::equal(ReloadedPayload->GetBytes(), Payload));

	Durin::FPackagePath LivePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/V6LiveLoad", LivePath));
	DPackageAssetForTest* LiveAsset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(LivePath, LiveAsset));
	LiveAsset->Value = 73;
	ASSERT_TRUE(Durin::SavePackage(LiveAsset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(LivePath));
	DPackageAssetForTest* Reloaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(LivePath), nullptr, &LoadedValueError);
		Reloaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Reloaded->Value, 73);
	const Durin::FPackageCatalogEntry LiveData =
		Durin::FindPackageExact(LivePath);
	ASSERT_TRUE(LiveData);
	EXPECT_EQ(Durin::FindPackageExact(LivePath)->FormatVersion,
		Durin::OrdinaryAssetPackageWriterVersion);
}

TEST(FPackageAssetTests, InlineSaveKeepsObsoleteCompanionRemovalAfterProjectionFailure)
{
	using namespace Durin;
	InitializeAssetTests();
	for (bool bBundle : {false, true})
	{
		SCOPED_TRACE(bBundle);
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/InlineTransition{}", bBundle), Path));
		DBulkPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		FByteBuffer Payload(static_cast<size_t>(EditorBulkDataExternalThreshold + 17), std::byte{0x5a});
		ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto Main = std::filesystem::path(FindPackageExact(Path)->PhysicalPath);
		auto Bulk = Main; Bulk.replace_extension(".dbulk");
		FByteBuffer MainBefore, BulkBefore, MainAfter, BulkAfter;
		auto MainBeforeRead = FFileHelper::LoadFileToArray(Main);
		ASSERT_TRUE(MainBeforeRead) << MainBeforeRead.error().GetMessage();
		MainBefore = std::move(*MainBeforeRead);
		auto BulkBeforeRead = FFileHelper::LoadFileToArray(Bulk);
		ASSERT_TRUE(BulkBeforeRead) << BulkBeforeRead.error().GetMessage();
		BulkBefore = std::move(*BulkBeforeRead);
		Payload.resize(1);
		ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
		Asset->GetPackage()->MarkDirty();
		DPackage* Unit[] = {Asset->GetPackage()};
		const auto Failed = ([&] { Durin::Testing::FScopedPackageSaveFault Fault([](Durin::Testing::EPackageSaveFaultPoint Phase, size_t) {
				return Phase == Durin::Testing::EPackageSaveFaultPoint::PublishRegistry;
			}); return Durin::SavePackages(Unit, {}); }()).Result;
		EXPECT_FALSE(Failed);
		EXPECT_FALSE(Asset->GetPackage()->IsDirty());
		auto MainAfterRead = FFileHelper::LoadFileToArray(Main);
		ASSERT_TRUE(MainAfterRead) << MainAfterRead.error().GetMessage();
		MainAfter = std::move(*MainAfterRead);
		EXPECT_NE(MainAfter, MainBefore);
		EXPECT_FALSE(std::filesystem::exists(Bulk));
		EXPECT_EQ(Failed.Effect, ESavePackageEffect::ContentCommittedProjectionPending);
		ASSERT_TRUE(RefreshAssetRegistry());
		FSavePackageResult Saved;
		if (bBundle) Saved = SavePackages(Unit).Result;
		else Saved = SavePackageDetailed(Asset->GetPackage());
		ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
		EXPECT_FALSE(std::filesystem::exists(Bulk));
		for (const auto& Entry : std::filesystem::directory_iterator(Bulk.parent_path()))
			if (Entry.path().filename().string().starts_with(Bulk.stem().string() + "."))
				EXPECT_NE(Entry.path().extension(), ".tmp");
		EXPECT_FALSE(Asset->GetPackage()->IsDirty());
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		DBulkPackageAssetForTest* Reloaded = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
			Reloaded = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		const auto Read = Reloaded->Payload.GetPayload().GetResult();
		ASSERT_TRUE(Read);
		EXPECT_TRUE(std::ranges::equal(Read->GetBytes(), Payload));
	}
}

TEST(FPackageAssetTests, FieldBulkClosurePreservesLazyReadsAndBoundedScratch)
{
	InitializeAssetTests();
	using namespace Durin;
	constexpr uint64 PayloadBytes = 4ull * 1024ull * 1024ull;

	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/FieldBulkReadContract", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	Durin::FByteBuffer Payload(static_cast<size_t>(PayloadBytes));
	for (size_t Index = 0; Index < Payload.size(); ++Index)
		Payload[Index] = static_cast<std::byte>((Index * 131u + 17u) & 0xffu);
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	auto SaveResult = SavePackageDetailed(Asset->GetPackage());
	ASSERT_TRUE(SaveResult) << (SaveResult.Error ? SaveResult.Error->ToString() : std::string{});
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));

	const FPackageCatalogEntry Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	std::filesystem::path SegmentPath = Entry->PhysicalPath;
	SegmentPath.replace_extension(".dbulk");
	ASSERT_TRUE(std::filesystem::is_regular_file(SegmentPath));
	EXPECT_EQ(std::filesystem::file_size(SegmentPath), PayloadBytes);
	EXPECT_EQ(GetPackageResourceManager().GetRegisteredPackageCount(), 0u);

	DObject* LoadedObject = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DObject>(MakeFormerMainObjectPath(Path), nullptr, &LoadedValueError);
		LoadedObject = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	auto* Loaded = Cast<DBulkPackageAssetForTest>(LoadedObject);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_FALSE(Loaded->Payload.IsMemoryResident());
	EXPECT_EQ(GetPackageResourceManager().GetRegisteredPackageCount(), 1u);
	const FPackageResourceHandle Resource =
		GetPackageResourceManager().FindPackage(Path.ToString());
	ASSERT_NE(Resource, nullptr);
	const FPackageResourceReadStats MetadataReadStats = Resource->GetReadStats();
	EXPECT_GT(MetadataReadStats.ValidationReadCount, 0u);
	EXPECT_EQ(MetadataReadStats.ValidationBytesRead, PayloadBytes);
	EXPECT_LE(MetadataReadStats.PeakValidationScratchBytes, 64u * 1024u);
	EXPECT_EQ(MetadataReadStats.RequestCount, 0u);
	EXPECT_EQ(MetadataReadStats.RequestedBytes, 0u);

	const FPackageResourceReadResult LoadedPayload = Loaded->Payload.GetPayload().GetResult();
	ASSERT_TRUE(LoadedPayload) << Durin::FormatPackageResourceReadError(LoadedPayload);
	EXPECT_EQ(LoadedPayload->GetSize(), PayloadBytes);
	EXPECT_TRUE(std::ranges::equal(LoadedPayload->GetBytes(), Payload));
	EXPECT_FALSE(Loaded->Payload.IsMemoryResident());
	const FPackageResourceReadStats AccessReadStats = Resource->GetReadStats();
	EXPECT_EQ(AccessReadStats.ValidationBytesRead, PayloadBytes);
	EXPECT_EQ(AccessReadStats.RequestCount, 1u);
	EXPECT_EQ(AccessReadStats.RequestedBytes, PayloadBytes);

	ASSERT_TRUE(SavePackage(Loaded->GetPackage()));
	EXPECT_EQ(std::filesystem::file_size(SegmentPath), PayloadBytes);

	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	EXPECT_EQ(GetPackageResourceManager().GetRegisteredPackageCount(), 0u);
}

TEST(FPackageAssetTests, BundleAndRenamePreserveCurrentFormat)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath SourcePath;
	Durin::FPackagePath DestinationPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/V6MoveSource", SourcePath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/V6MoveDestination", DestinationPath));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(SourcePath, Asset));
	Asset->Value = 91;
	Durin::DPackage* Packages[] = {Asset->GetPackage()};
	ASSERT_TRUE(Durin::SavePackages(Packages, {}).Result);
	ASSERT_EQ(Durin::FindPackageExact(SourcePath)->FormatVersion,
		Durin::OrdinaryAssetPackageWriterVersion);

	ASSERT_TRUE(RenameAssetForTest(SourcePath, DestinationPath));
	const Durin::FPackageCatalogEntry Redirector =
		Durin::FindPackageExact(SourcePath);
	const Durin::FPackageCatalogEntry Moved =
		Durin::FindPackageExact(DestinationPath);
	ASSERT_TRUE(Redirector);
	ASSERT_TRUE(Moved);
	EXPECT_EQ(Redirector->FormatVersion,
		Durin::OrdinaryAssetPackageWriterVersion);
	EXPECT_EQ(Moved->FormatVersion, Durin::OrdinaryAssetPackageWriterVersion);
	EXPECT_TRUE(Redirector->TopLevelAssets.front().IsRedirector());
	DPackageAssetForTest* Resolved = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(SourcePath), nullptr, &LoadedValueError);
		Resolved = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Resolved->Value, 91);
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, RenameAndDeletionOwnStableAuthoredCompanion)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath SourcePath;
	Durin::FPackagePath DestinationPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/StableBulkMoveSource", SourcePath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/StableBulkMoveDestination", DestinationPath));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(SourcePath, Asset));
	Durin::FByteBuffer Payload(
		static_cast<size_t>(Durin::EditorBulkDataExternalThreshold + 3),
		std::byte{0x71});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));

	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "Assets";
	const std::filesystem::path SourceCompanion =
		Root / "StableBulkMoveSource.dbulk";
	const std::filesystem::path DestinationCompanion =
		Root / "StableBulkMoveDestination.dbulk";
	ASSERT_TRUE(std::filesystem::is_regular_file(SourceCompanion));
	const auto Relocated =
		RenameAssetForTest(SourcePath, DestinationPath);
	ASSERT_TRUE(Relocated);
	EXPECT_FALSE(std::filesystem::exists(SourceCompanion));
	EXPECT_TRUE(std::filesystem::is_regular_file(DestinationCompanion));
	ASSERT_TRUE(DeleteAssetClosureForTest({SourcePath, DestinationPath}));
	EXPECT_FALSE(std::filesystem::exists(DestinationCompanion));
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, RedirectorFixupRejectsUnavailableProviderWithoutMutation)
{
#if DURIN_WITH_EDITOR
	RunRedirectorFixupRejectsUnavailableProviderWithoutMutationTest(false);
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

#if DURIN_WITH_EDITOR
TEST(FPackageAssetTests, DiscardPreparedFixupAfterProviderUnregistration)
{
	RunRedirectorFixupRejectsUnavailableProviderWithoutMutationTest(true);
}
#endif

TEST(FPackageAssetTests, RedirectorFixupPublicationFailuresAreTerminal)
{
#if DURIN_WITH_EDITOR
	RunRedirectorFixupPublicationFailuresAreTerminalTest();
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, RedirectorFixupRewriteOnlyRetainsAlias)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath OldPath;
	Durin::FPackagePath NewPath;
	Durin::FPackagePath OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/FixupRewriteOnlyOld", OldPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/FixupRewriteOnlyNew", NewPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/FixupRewriteOnlyOwner", OwnerPath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(NewPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	Durin::DAssetRedirector* CreatedAlias = nullptr;
	ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(OldPath, NewPath, CreatedAlias));
	ASSERT_TRUE(Durin::SavePackage(CreatedAlias->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(OldPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OldPath));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));

	const auto Details = Durin::FixupPackageFilesForTesting(
		std::span{&OldPath, 1}, Durin::EPackageAliasFixupTestMode::RewriteOnly);
	const auto Executed = Details.Result;
	ASSERT_TRUE(Executed) << Executed.error().ToString();
	const auto Alias = Durin::FindPackageExact(OldPath);
	ASSERT_NE(Alias, nullptr);
	EXPECT_TRUE(Alias->TopLevelAssets.front().IsRedirector());
	DSoftPackageAssetForTest* ReloadedOwner = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), nullptr, &LoadedValueError);
		ReloadedOwner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(ReloadedOwner->Direct.ToSoftObjectPath().GetPackagePath(), NewPath);
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(OwnerPath));
	ASSERT_TRUE(DeleteAssetClosureForTest({OldPath, NewPath}));
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, RedirectorFixupPreservesLiveSoftReferenceEditedAfterCollection)
{
#if DURIN_WITH_EDITOR
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Old, New, OwnerPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/FixupLiveEditOld", Old));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/FixupLiveEditNew", New));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/FixupLiveEditOwner", OwnerPath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(New, Target));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(Old, New, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(Old);
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	TStrongObjectPtr<DSoftPackageAssetForTest> KeepOwner(Owner);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Old));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const auto Details = FixupPackageFilesWithBeforeCommitForTesting(std::span{&Old, 1},
		EPackageAliasFixupTestMode::RewriteAndDelete, [&] { Owner->Direct.Reset(); });
	EXPECT_TRUE(!Details.Result && Details.Result.error().Is(AssetWriteErrors::StaleData));
	EXPECT_TRUE(Details.AffectedFiles.empty());
	EXPECT_FALSE(Owner->Direct.ToSoftObjectPath().IsValid());
	EXPECT_TRUE(FindPackageExact(Old));
	KeepOwner.Reset();
	ASSERT_TRUE(Testing::EnsurePackageNotResident(OwnerPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	DSoftPackageAssetForTest* Reloaded = LoadObject<DSoftPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath));
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Reloaded->Direct.ToSoftObjectPath().GetPackagePath(), Old);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(OwnerPath));
	ASSERT_TRUE(DeleteAssetClosureForTest({Old, New}));
#else
	GTEST_SKIP() << "Redirector repair requires Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, HeaderReaderStopsBeforeLargeObjectPayload)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/LargeHeaderOnly", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	// The header read needs a large object payload, without per-element archive work.
	Asset->Label.assign(512u * 1024u, 'x');
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	const auto File = Durin::Testing::GetTestWorkDirectory() / "Assets" / "LargeHeaderOnly.dasset";
	ASSERT_GT(std::filesystem::file_size(File), Asset->Label.size());

	Durin::FAssetPackageHeader Header;
	ASSERT_TRUE(Durin::ReadAssetPackageHeader(File.generic_string(), Path, Header));
	EXPECT_EQ(Header.TopLevelAssets.front().AssetClassName, "Tests::DPackageAssetForTest");
	EXPECT_EQ(Header.FormatVersion, Durin::OrdinaryAssetPackageWriterVersion);
	EXPECT_FALSE(Header.TopLevelAssets.front().IsRedirector());
	EXPECT_FALSE(Header.TopLevelAssets.front().IsRedirector());
	EXPECT_EQ(Header.ObjectCount, 2u);
	EXPECT_LT(Header.BytesRead, 1024u);
	EXPECT_EQ(Header.FileBytesRead, Header.BytesRead);
	EXPECT_LT(Header.FileBytesRead, std::filesystem::file_size(File));
}

TEST(FPackageAssetTests, OrdinaryWriterEmitsDurfV1Prefix)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/DurfV1Prefix", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));

	const auto File =
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "DurfV1Prefix.dasset";
	Durin::FByteBuffer Bytes;
	auto BytesRead = Durin::FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(BytesRead) << BytesRead.error().GetMessage();
	Bytes = std::move(*BytesRead);
	constexpr std::array<std::byte, 8> ExpectedPrefix = {
		std::byte{0x44}, std::byte{0x55}, std::byte{0x52}, std::byte{0x46},
		std::byte{0x01}, std::byte{0x00}, std::byte{0x40}, std::byte{0x00}
	};
	ASSERT_GE(Bytes.size(), ExpectedPrefix.size());
	EXPECT_TRUE(std::ranges::equal(
		ExpectedPrefix,
		Durin::FByteView(Bytes).first(ExpectedPrefix.size())
	));
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST(FPackageAssetTests, PackageCodecPolicyIsCompleteUniqueAndIndependentOfWireVersion)
{
	InitializeAssetTests();
	std::string Error;
	EXPECT_TRUE(Durin::ValidateAssetPackageVersionPolicy(Error)) << Error;
	EXPECT_NE(Durin::ObjectPackage::PackageReaderPolicyFingerprint,
		7u);
	EXPECT_TRUE(Durin::ObjectPackage::DastFormatId.IsValid());
	EXPECT_EQ(Durin::ObjectPackage::DastFormatId,
		(Durin::FGuid{0x3c59d1a9, 0x6ceb4e4c, 0xb059452d, 0xb0a5af56}));
	EXPECT_EQ(Durin::ObjectPackage::DastFormatName, "Durin.BinaryFormat.DAST");

	const auto& Codec = Durin::AssetPrivate::TaggedPackage::GetCodec();
	std::array DuplicateKeys{Codec, Codec};
	DuplicateKeys[1].CodecId = "dast-duplicate-alias";
	EXPECT_FALSE(Durin::AssetPrivate::ValidateAssetPackageCodecTable(DuplicateKeys, Error));
	std::ranges::reverse(DuplicateKeys);
	EXPECT_FALSE(Durin::AssetPrivate::ValidateAssetPackageCodecTable(DuplicateKeys, Error));

	std::array DuplicateNames{Codec, Codec};
	DuplicateNames[1].FormatVersion = Durin::ObjectPackage::DastV12FormatVersion + 1;
	EXPECT_FALSE(Durin::AssetPrivate::ValidateAssetPackageCodecTable(DuplicateNames, Error));
	std::ranges::reverse(DuplicateNames);
	EXPECT_FALSE(Durin::AssetPrivate::ValidateAssetPackageCodecTable(DuplicateNames, Error));

	std::array Incomplete{Codec};
	Incomplete[0].Validate = nullptr;
	EXPECT_FALSE(Durin::AssetPrivate::ValidateAssetPackageCodecTable(Incomplete, Error));
	std::array InvalidVersion{Codec};
	InvalidVersion[0].FormatVersion = 0;
	EXPECT_FALSE(Durin::AssetPrivate::ValidateAssetPackageCodecTable(InvalidVersion, Error));
}

TEST(FPackageAssetTests, EnvelopeDispatchUsesPermanentIdentityAndFailsBeforeCodec)
{
	using namespace Durin;
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	constexpr FBinaryEnvelopeLimits Limits{16ull * 1024ull * 1024ull,
		1024ull * 1024ull * 1024ull};

	std::array<std::byte, BinaryEnvelopePreambleBytes> UnsupportedV11{};
	const FBinaryEnvelopePreamble V11Preamble{
		.FormatId = ObjectPackage::DastFormatId,
		.FormatVersion = 11,
		.HeaderBytes = UnsupportedV11.size(),
		.FileBytes = UnsupportedV11.size()};
	ASSERT_TRUE(EncodeBinaryEnvelopePreamble(V11Preamble, UnsupportedV11));
	ASSERT_TRUE(FinalizeBinaryEnvelopeHeader(
		UnsupportedV11, UnsupportedV11.size(), Limits));

	const FAssetPackageCodec* Codec = reinterpret_cast<const FAssetPackageCodec*>(1);
	uint32 FormatVersion = 0;
	const auto Resolved = ResolveAssetPackageReader(
		UnsupportedV11, Codec, &FormatVersion);
	EXPECT_FALSE(Resolved);
	EXPECT_EQ(Codec, nullptr);
	EXPECT_EQ(FormatVersion, 0u);

	InitializeAssetTests();
	const auto ProbeFile = Testing::GetTestWorkDirectory() / "unsupported-envelope-probe.dasset";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(UnsupportedV11, ProbeFile));
	auto ProbeHandle = IPlatformFile::GetPlatformPhysical().OpenRead(ProbeFile, IPlatformFile::EOpenReadFlags::AllowWrite | IPlatformFile::EOpenReadFlags::AllowDelete);
	ASSERT_TRUE(ProbeHandle);
	FPackagePath ProbePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UnsupportedEnvelopeProbe", ProbePath));
	FPackageSchemaInspection Inspection;
	EXPECT_FALSE(InspectAssetPackageSchema(**ProbeHandle, ProbePath,
		FReflectionSchemaCatalog::Capture(), Inspection));
	EXPECT_EQ(Inspection.Status, EPackageSchemaStatus::Unsupported);

	std::array<std::byte, 8> Legacy{
		std::byte{0x44}, std::byte{0x41}, std::byte{0x53}, std::byte{0x54},
		std::byte{0x05}, std::byte{}, std::byte{}, std::byte{}};
	EXPECT_FALSE(ResolveAssetPackageReader(Legacy, Codec));

	std::array<std::byte, BinaryEnvelopePreambleBytes> Unknown{};
	const FBinaryEnvelopePreamble UnknownPreamble{
		.FormatId = {1, 2, 3, 4},
		.FormatVersion = 7,
		.HeaderBytes = Unknown.size(),
		.FileBytes = Unknown.size()};
	ASSERT_TRUE(EncodeBinaryEnvelopePreamble(UnknownPreamble, Unknown));
	ASSERT_TRUE(FinalizeBinaryEnvelopeHeader(Unknown, Unknown.size(), Limits));
	EXPECT_FALSE(ResolveAssetPackageReader(Unknown, Codec));

	std::array<std::byte, BinaryEnvelopePreambleBytes> Supported{};
	const FBinaryEnvelopePreamble SupportedPreamble{
		.FormatId = ObjectPackage::DastFormatId,
		.FormatVersion = ObjectPackage::DastV12FormatVersion,
		.HeaderBytes = Supported.size(),
		.FileBytes = Supported.size()};
	ASSERT_TRUE(EncodeBinaryEnvelopePreamble(SupportedPreamble, Supported));
	ASSERT_TRUE(FinalizeBinaryEnvelopeHeader(Supported, Supported.size(), Limits));
	EXPECT_TRUE(ResolveAssetPackageReader(Supported, Codec));
	Supported[48] ^= std::byte{1};
	EXPECT_FALSE(ResolveAssetPackageReader(Supported, Codec));
}

TEST(FPackageAssetTests, CodecMatchesLiveWriteInspectReferenceAndLoadSemantics)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	FPackagePath TargetPath;
	FPackagePath ReplacementPath;
	FPackagePath SourcePath;
	FPackagePath RelocatedPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/V6Target", TargetPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/V6Replacement", ReplacementPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/V6Source", SourcePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/V6Relocated", RelocatedPath));
	DPackageAssetForTest* Target = nullptr;
	DPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	Durin::TStrongObjectPtr<DPackageAssetForTest> TargetOwner(Target);
	auto TargetSave = SavePackageDetailed(Target->GetPackage());
	ASSERT_TRUE(TargetSave) << (TargetSave.Error ? TargetSave.Error->ToString() : std::string{});
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Source));
	Source->Value = 417;
	Source->ExternalReference = Target;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));

	const FPackageCatalogEntry SourceData = FindPackageExact(SourcePath);
	ASSERT_TRUE(SourceData);
	Durin::FByteBuffer V8;
	auto V8Read = FFileHelper::LoadFileToArray(SourceData->PhysicalPath);
	ASSERT_TRUE(V8Read) << V8Read.error().GetMessage();
	V8 = std::move(*V8Read);
	Durin::FByteBuffer Bulk;
	std::filesystem::path BulkPath(SourceData->PhysicalPath);
	BulkPath.replace_extension(".dbulk");
	if (std::filesystem::is_regular_file(BulkPath))
	{
		auto BulkRead = FFileHelper::LoadFileToArray(BulkPath);
		ASSERT_TRUE(BulkRead) << BulkRead.error().GetMessage();
		Bulk = std::move(*BulkRead);
	}
	const FAssetPackageCodec& Codec = TaggedPackage::GetCodec();
	const FAssetPackageReadContext Context{V8, Bulk, SourcePath, V8.size()};
	ASSERT_TRUE(Codec.Validate(Context));
	FAssetPackageHeader Header;
	uint64 HeaderByteCount = 0;
	ASSERT_TRUE(Durin::ReadLittleEndianAt(V8, 32, HeaderByteCount));
	ASSERT_TRUE(Codec.ReadHeader(Context, Header));
	EXPECT_EQ(Header.FormatVersion, OrdinaryAssetPackageWriterVersion);
	EXPECT_EQ(Header.ObjectCount, 2);
	EXPECT_EQ(Header.Dependencies, std::vector{TargetPath});
	FAssetPackageInspection Inspection;
	ASSERT_TRUE(Codec.Inspect(Context, Inspection));
	EXPECT_EQ(Inspection.Header.FormatVersion, OrdinaryAssetPackageWriterVersion);
	EXPECT_EQ(Inspection.Fingerprint.ReaderVersion, OrdinaryAssetPackageWriterVersion);

	std::vector<FAssetReferenceEdge> References;
	ASSERT_TRUE(Codec.ExtractReferences(Context, References));
	ASSERT_EQ(References.size(), 1);
	EXPECT_EQ(std::ranges::count(References, MakeFormerMainObjectPath(TargetPath),
		&FAssetReferenceEdge::TargetPath), 1);
	const FReflectionSchemaCatalog Catalog = FReflectionSchemaCatalog::Capture();
	FPackageSchemaInspection SchemaInspection;
	FMemoryAssetPackageByteSource SchemaSource(V8);
	ASSERT_TRUE(Codec.InspectSchema(
		SchemaSource, SourcePath, Catalog, SchemaInspection, nullptr, false, {}));
	EXPECT_EQ(SchemaInspection.FormatVersion, OrdinaryAssetPackageWriterVersion);
	EXPECT_FALSE(Codec.InspectSchema(SchemaSource, SourcePath, Catalog, SchemaInspection,
		nullptr, false, [] { return true; }));

	FAssetPackageEncodedClosure DirectWrite;
	ASSERT_TRUE(Codec.Write(Source->GetPackage(), DirectWrite,
		EDefaultDeltaMode::Enabled, {}));
	EXPECT_EQ(DirectWrite.PackageBytes, V8);
	EXPECT_EQ(DirectWrite.BulkBytes, Bulk);
	EXPECT_TRUE(Codec.bCanMutate);
	FAssetPackageEncodedClosure Relocated;
	ASSERT_TRUE(Codec.Relocate(Context, RelocatedPath, Relocated));
	const FAssetPackageReadContext RelocatedContext{Relocated.PackageBytes, Relocated.BulkBytes,
		RelocatedPath, Relocated.PackageBytes.size()};
	ASSERT_TRUE(Codec.Validate(RelocatedContext));
	FAssetPackageHeader RelocatedHeader;
	ASSERT_TRUE(Codec.ReadHeader(RelocatedContext, RelocatedHeader));
	EXPECT_EQ(RelocatedHeader.PackagePath, RelocatedPath);
	ASSERT_EQ(RelocatedHeader.TopLevelAssets.size(), 1);
	EXPECT_EQ(RelocatedHeader.TopLevelAssets.front().AssetPath.GetPackagePath(), RelocatedPath);
	EXPECT_EQ(RelocatedHeader.TopLevelAssets.front().AssetPath.GetAssetName(), SourcePath.GetPackageName());
	const auto SourceBytesAfterRelocation = FFileHelper::LoadFileToArray(SourceData->PhysicalPath);
	ASSERT_TRUE(SourceBytesAfterRelocation) << SourceBytesAfterRelocation.error().GetMessage();
	EXPECT_EQ(*SourceBytesAfterRelocation, V8);
	EXPECT_EQ(Source->GetPackage()->GetPackagePathIdentity(), SourcePath);
	EXPECT_EQ(FindPackageExact(RelocatedPath), nullptr);
	const FAssetPackageReferenceMapping Mapping{TargetPath, ReplacementPath};
	FAssetPackageEncodedClosure Rewritten;
	ASSERT_TRUE(Codec.RewriteReferences(
		Context, std::span(&Mapping, 1), 1, Rewritten));
	References.clear();
	ASSERT_TRUE(Codec.ExtractReferences({Rewritten.PackageBytes, Rewritten.BulkBytes,
		SourcePath, Rewritten.PackageBytes.size()}, References));
	EXPECT_EQ(std::ranges::count(References, MakeTopLevelObjectPath(
		ReplacementPath, TargetPath.GetPackageName()),
		&FAssetReferenceEdge::TargetPath), 1);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SourcePath));
	DPackage* Loaded = nullptr;
	FAssetLoadReport Report;
	ASSERT_TRUE(Codec.Load(Context, Loaded, &Report, {}, {}));
	ASSERT_NE(Loaded, nullptr);
	EXPECT_FALSE(Loaded->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_FALSE(Loaded->HasAnyInternalFlags(EObjectInternalFlags::RootSet));
	auto* LoadedAsset = static_cast<DPackageAssetForTest*>(
		Loaded->FindTopLevelAsset(SourcePath.GetPackageName()));
	ASSERT_NE(LoadedAsset, nullptr);
	EXPECT_EQ(LoadedAsset->Value, 417);
	EXPECT_EQ(LoadedAsset->ExternalReference, Target);
	MarkObjectHierarchyAsGarbage(Loaded);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	TargetOwner.Reset();
	ASSERT_TRUE(DeleteAssetClosureForTest({SourcePath, TargetPath}));
}

TEST(FPackageAssetTests, GuardRejectsIgnoredConstructorAndPostLoadLiveReads)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	struct FResetProbes
	{
		~FResetProbes() { GPackageConstructorLoadProbe = {}; GPackagePostLoadProbe = {}; }
	} ResetProbes;
	FPackagePath SourcePath, TargetPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/GuardSource", SourcePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/GuardTarget", TargetPath));
	DPackageAssetForTest* Source = nullptr;
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	Durin::TStrongObjectPtr<DPackageAssetForTest> TargetOwner(Target);
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Source));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	const auto& Codec = TaggedPackage::GetCodec();
	FAssetPackageEncodedClosure Closure;
	ASSERT_TRUE(Codec.Write(Source->GetPackage(), Closure, EDefaultDeltaMode::NoDelta, {}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SourcePath));
	FAssetPackageReadContext Context{Closure.PackageBytes, Closure.BulkBytes, SourcePath,
		Closure.PackageBytes.size()};
	uint32 Rollbacks = 0;
	Context.DependencyLoadPolicy = FAssetPackageDependencyLoadPolicy{
		.ResolvePackage = [](const FPackagePath&, DPackage*&) -> std::expected<void, Durin::UnifiedError::FError> {
			return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Unexpected dependency."});
		},
		.ResolveObject = [](const FSoftObjectPath&, DObject*&) -> std::expected<void, Durin::UnifiedError::FError> {
			return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Unexpected reference."});
		},
		.Rollback = [&] { ++Rollbacks; }, .bRejectImplicitLiveLoads = true};
	const FSoftObjectPath TargetObjectPath = MakeFormerMainObjectPath(TargetPath);
	for (uint32 Phase = 0; Phase < 2; ++Phase)
	{
		for (uint32 Operation = 0; Operation < 4; ++Operation)
		{
			TSoftObjectPtr<DPackageAssetForTest> Soft(TargetObjectPath);
			ASSERT_EQ(Soft.Get(), Target);
			if (Operation == 0) TargetOwner.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetPath));
			uint32 ProbeCalls = 0;
			auto Probe = [&] {
				++ProbeCalls;
				FAssetLoadReport Report;
				DPackage* Package = nullptr;
				DPackageAssetForTest* Object = nullptr;
				if (Operation == 0)
					{
						std::optional<Durin::UnifiedError::FError> LoadedValueError;
						auto LoadedValue = LoadPackage(TargetPath, &Report, &LoadedValueError);
						Package = LoadedValue;
						ASSERT_FALSE(LoadedValue);
						ASSERT_TRUE(LoadedValueError);
						EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::InUse));
					}
				else if (Operation == 1)
					{
						std::optional<Durin::UnifiedError::FError> LoadedValueError;
						auto LoadedValue = LoadObject<DPackageAssetForTest>(TargetObjectPath, &Report, &LoadedValueError);
						Object = LoadedValue;
						ASSERT_FALSE(LoadedValue);
						ASSERT_TRUE(LoadedValueError);
						EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::InUse));
					}
				else if (Operation == 2)
					EXPECT_EQ(Soft.Get(), nullptr);
				else
					EXPECT_EQ(Soft.LoadSynchronous(), nullptr);
				EXPECT_EQ(Package, nullptr);
				EXPECT_EQ(Object, nullptr);
				EXPECT_EQ(Report.PackageFileReadCount, 0u);
			};
			if (Phase == 0) GPackageConstructorLoadProbe = Probe;
			else GPackagePostLoadProbe = Probe;
			DPackage* Loaded = nullptr;
			const auto Result = Codec.Load(Context, Loaded, nullptr, {}, {});
			GPackageConstructorLoadProbe = {};
			GPackagePostLoadProbe = {};
			EXPECT_FALSE(Result) << (Result ? std::string{} : Result.error().ToString());
			EXPECT_EQ(Loaded, nullptr);
			EXPECT_EQ(ProbeCalls, 1u);
			EXPECT_EQ(Rollbacks, Phase * 4 + Operation + 1);
			{
				std::optional<Durin::UnifiedError::FError> LoadedValueError;
				auto LoadedValue = LoadObject<DPackageAssetForTest>(TargetObjectPath, nullptr, &LoadedValueError);
				Target = LoadedValue;
				ASSERT_TRUE(LoadedValue);
			}
		}
	}
	DPackage* Loaded = nullptr;
	ASSERT_TRUE(Codec.Load(Context, Loaded, nullptr, {}, {}));
	ASSERT_NE(Loaded, nullptr);
	MarkObjectHierarchyAsGarbage(Loaded);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(DeleteAssetClosureForTest({SourcePath, TargetPath}));
}

TEST(FPackageAssetTests, DirectLinkerFailurePreservesCompletedDependenciesAndCallbackLoads)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	FPackagePath SourcePath, TargetPath, OtherPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DirectScopeSource", SourcePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DirectScopeTarget", TargetPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DirectScopeOther", OtherPath));
	DPackageAssetForTest* Source = nullptr;
	DPackageAssetForTest* Target = nullptr;
	DPackageAssetForTest* Other = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OtherPath, Other));
	ASSERT_TRUE(SavePackage(Other->GetPackage()));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Source));
	Source->ExternalReference = Target;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	const auto& Codec = TaggedPackage::GetCodec();
	FAssetPackageEncodedClosure Closure;
	ASSERT_TRUE(Codec.Write(Source->GetPackage(), Closure, EDefaultDeltaMode::NoDelta, {}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SourcePath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OtherPath));
	FAssetPackageReadContext Context{Closure.PackageBytes, Closure.BulkBytes, SourcePath,
		Closure.PackageBytes.size()};
	struct FResetProbe { ~FResetProbe() { GPackagePostLoadProbe = {}; } } Reset;
	TStrongObjectPtr<DPackage> OtherOwner;
	bool bRejected = false;
	GPackagePostLoadProbe = [&] {
		// Target PostLoad runs within its completion group. Fail only the direct root.
		if (IsPackageLoading(TargetPath) || std::exchange(bRejected, true)) return;
		DPackage* LoadedOther = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(OtherPath, nullptr, &LoadedValueError);
			LoadedOther = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		OtherOwner = LoadedOther;
		throw std::runtime_error("Reject direct root after dependencies loaded");
	};
	DPackage* Loaded = nullptr;
	EXPECT_THROW(Codec.Load(Context, Loaded, nullptr, {}, {}), std::runtime_error);
	EXPECT_TRUE(bRejected);
	GPackagePostLoadProbe = {};
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(FindResidentPackage(SourcePath), nullptr);
	EXPECT_NE(FindResidentPackage(TargetPath), nullptr);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetPath));
	EXPECT_NE(FindResidentPackage(OtherPath), nullptr);
	OtherOwner.Reset();
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(OtherPath));
}

TEST(FPackageAssetTests, DependencyPolicyControlsBothResolversAndRollback)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	FPackagePath SourcePath, TargetPath, UnrelatedPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PolicySource", SourcePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PolicyTarget", TargetPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PolicyUnrelated", UnrelatedPath));
	DPackageAssetForTest* Source = nullptr;
	DPackageAssetForTest* Target = nullptr;
	DPackageAssetForTest* Unrelated = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	Durin::TStrongObjectPtr<DPackageAssetForTest> TargetOwner(Target);
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(UnrelatedPath, Unrelated));
	ASSERT_TRUE(SavePackage(Unrelated->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(UnrelatedPath));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Source));
	Source->ExternalReference = Target;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	const auto& Codec = TaggedPackage::GetCodec();
	FAssetPackageEncodedClosure Closure;
	ASSERT_TRUE(Codec.Write(Source->GetPackage(), Closure, EDefaultDeltaMode::NoDelta, {}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SourcePath));
	FAssetPackageReadContext Context{Closure.PackageBytes, Closure.BulkBytes, SourcePath,
		Closure.PackageBytes.size()};
	uint32 PackageCalls = 0, ObjectCalls = 0, Rollbacks = 0, SkeletonCalls = 0;
	bool bRejectPackage = true, bRejectObject = false;
	Context.DependencyLoadPolicy = FAssetPackageDependencyLoadPolicy{
		.ResolvePackage = [&](const FPackagePath& Path, DPackage*& Out) -> std::expected<void, Durin::UnifiedError::FError> {
			++PackageCalls;
			EXPECT_EQ(Path, TargetPath);
			if (bRejectPackage) return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::StaleData, "Captured package rejected."});
			Out = Target->GetPackage();
			return {};
		},
		.ResolveObject = [&](const FSoftObjectPath& Path, DObject*& Out) -> std::expected<void, Durin::UnifiedError::FError> {
			++ObjectCalls;
			EXPECT_EQ(Path.ToString(), Target->GetObjectPath());
			if (bRejectObject) return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::StaleData, "Captured object rejected."});
			Out = Target;
			return {};
		},
		.Rollback = [&] { ++Rollbacks; }};
	DPackage* Loaded = nullptr;
	const auto SavedRollback = Context.DependencyLoadPolicy->Rollback;
	Context.DependencyLoadPolicy->Rollback = {};
	EXPECT_FALSE(Codec.Load(Context, Loaded, nullptr,
		[&](DPackage*) -> std::expected<void, Durin::UnifiedError::FError> { ++SkeletonCalls; return {}; }, {}));
	EXPECT_EQ(SkeletonCalls, 0u);
	EXPECT_EQ(PackageCalls, 0u);
	Context.DependencyLoadPolicy->Rollback = SavedRollback;
	DPackage* UnrelatedLoaded = nullptr;
	EXPECT_FALSE(Codec.Load(Context, Loaded, nullptr,
		[&](DPackage*) -> std::expected<void, Durin::UnifiedError::FError> {
			std::optional<Durin::UnifiedError::FError> LoadedError;
			auto Loaded = LoadPackage(UnrelatedPath, nullptr, &LoadedError);
			UnrelatedLoaded = Loaded;
			return Loaded ? std::expected<void, Durin::UnifiedError::FError>{} : std::unexpected((*LoadedError));
		}, {}));
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(PackageCalls, 1u);
	EXPECT_EQ(ObjectCalls, 0u);
	EXPECT_EQ(Rollbacks, 1u);
	ASSERT_NE(UnrelatedLoaded, nullptr);
	EXPECT_EQ(FindPackage(UnrelatedPath.GetView()), UnrelatedLoaded);
	bRejectPackage = false;
	bRejectObject = true;
	EXPECT_FALSE(Codec.Load(Context, Loaded, nullptr, {}, {}));
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(ObjectCalls, 1u);
	EXPECT_EQ(Rollbacks, 2u);
	bRejectObject = false;
	const auto Result = Codec.Load(Context, Loaded, nullptr,
		[&](DPackage*) -> std::expected<void, Durin::UnifiedError::FError> { Context.DependencyLoadPolicy.reset(); return {}; }, {});
	ASSERT_TRUE(Result) << (Result ? std::string{} : Result.error().ToString());
	ASSERT_NE(Loaded, nullptr);
	auto* LoadedAsset = static_cast<DPackageAssetForTest*>(Loaded->FindTopLevelAsset(SourcePath.GetPackageName()));
	ASSERT_NE(LoadedAsset, nullptr);
	EXPECT_EQ(LoadedAsset->ExternalReference, Target);
	EXPECT_EQ(PackageCalls, 3u);
	EXPECT_EQ(ObjectCalls, 2u);
	EXPECT_EQ(Rollbacks, 2u);
	MarkObjectHierarchyAsGarbage(Loaded);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	TargetOwner.Reset();
	ASSERT_TRUE(DeleteAssetClosureForTest({SourcePath, TargetPath, UnrelatedPath}));
}

TEST(FPackageAssetTests, PrivateLoadFailureRollsBackConstructorChildrenAndPostLoad)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	struct FResetProbes
	{
		~FResetProbes() { GPackageConstructorLoadProbe = {}; GPackagePostLoadProbe = {}; }
	} Reset;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrivateTypeFailure", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const auto& Codec = TaggedPackage::GetCodec();
	FAssetPackageEncodedClosure Bytes;
	ASSERT_TRUE(Codec.Write(Asset->GetPackage(), Bytes, EDefaultDeltaMode::NoDelta, {}));
	MarkObjectHierarchyAsGarbage(Asset->GetPackage());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	const auto Before = GDObjectArray.GetNum();
	FAssetPackageReadContext Context{Bytes.PackageBytes, Bytes.BulkBytes, Path, Bytes.PackageBytes.size()};
	uint32 Rollbacks = 0;
	Context.DependencyLoadPolicy = FAssetPackageDependencyLoadPolicy{
		.ResolvePackage = [](const FPackagePath&, DPackage*&) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "unexpected"}); },
		.ResolveObject = [](const FSoftObjectPath&, DObject*&) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "unexpected"}); },
		.Rollback = [&] { ++Rollbacks; }, .bRejectImplicitLiveLoads = true};
	Context.bPrivateGraph = true;
	for (uint32 Phase = 0; Phase < 2; ++Phase)
	{
		auto& Probe = Phase == 0 ? GPackageConstructorLoadProbe : GPackagePostLoadProbe;
		Probe = [] { throw std::runtime_error("Injected private load failure"); };
		DPackage* Loaded = nullptr;
		EXPECT_THROW(Codec.Load(Context, Loaded, nullptr, {}, {}), std::runtime_error);
		EXPECT_EQ(Loaded, nullptr);
		EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.GetNum(), Before);
		EXPECT_EQ(Rollbacks, Phase + 1);
		Probe = {};
	}
}

TEST(FPackageAssetTests, PrivateDependencyCycleUsesOnlyCapturedSkeletons)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	FPackagePath APath, BPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrivateCycleA", APath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PrivateCycleB", BPath));
	DPackageAssetForTest* A = nullptr;
	DPackageAssetForTest* B = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(APath, A));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BPath, B));
	A->ExternalReference = B;
	B->ExternalReference = A;
	const auto& Codec = TaggedPackage::GetCodec();
	std::unordered_map<FPackagePath, FAssetPackageEncodedClosure> Inputs;
	ASSERT_TRUE(Codec.Write(A->GetPackage(), Inputs[APath], EDefaultDeltaMode::NoDelta, {}));
	ASSERT_TRUE(Codec.Write(B->GetPackage(), Inputs[BPath], EDefaultDeltaMode::NoDelta, {}));
	MarkObjectHierarchyAsGarbage(A->GetPackage());
	MarkObjectHierarchyAsGarbage(B->GetPackage());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	std::unordered_map<FPackagePath, DPackage*> Loaded;
	std::function<std::expected<void, Durin::UnifiedError::FError>(const FPackagePath&, DPackage*&)> Load;
	FAssetPackageDependencyLoadPolicy Policy;
	Policy.ResolvePackage = [&](const FPackagePath& Path, DPackage*& Out) { return Load(Path, Out); };
	Policy.ResolveObject = [&](const FSoftObjectPath& Path, DObject*& Out) -> std::expected<void, Durin::UnifiedError::FError> {
		DPackage* Package = nullptr;
		if (auto Result = Load(Path.GetPackagePath(), Package); !Result) return Result;
		Out = Package->FindTopLevelAsset(FName(Path.GetAssetPath().GetAssetName()));
		return Out ? std::expected<void, Durin::UnifiedError::FError>{} : std::expected<void, Durin::UnifiedError::FError>{std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Missing captured object."})};
	};
	Policy.Rollback = [] {};
	Policy.bRejectImplicitLiveLoads = true;
	Load = [&](const FPackagePath& Path, DPackage*& Out) -> std::expected<void, Durin::UnifiedError::FError> {
		if (const auto Existing = Loaded.find(Path); Existing != Loaded.end())
		{ Out = Existing->second; return {}; }
		const auto Input = Inputs.find(Path);
		if (Input == Inputs.end()) return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Undeclared captured package."});
		const auto& Bytes = Input->second;
		FAssetPackageReadContext Context{Bytes.PackageBytes, Bytes.BulkBytes, Path, Bytes.PackageBytes.size()};
		Context.DependencyLoadPolicy = Policy;
		Context.bPrivateGraph = true;
		return Codec.Load(Context, Out, nullptr, [&](DPackage* Skeleton) -> std::expected<void, Durin::UnifiedError::FError> {
			EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
			Loaded.emplace(Path, Skeleton);
			return {};
		}, [&](DPackage*) { Loaded.erase(Path); });
	};
	DPackage* Root = nullptr;
	const auto Result = Load(APath, Root);
	ASSERT_TRUE(Result) << (Result ? std::string{} : Result.error().ToString());
	ASSERT_EQ(Loaded.size(), 2u);
	A = static_cast<DPackageAssetForTest*>(Root->FindTopLevelAsset(APath.GetPackageName()));
	B = static_cast<DPackageAssetForTest*>(Loaded.at(BPath)->FindTopLevelAsset(BPath.GetPackageName()));
	ASSERT_NE(A, nullptr);
	ASSERT_NE(B, nullptr);
	EXPECT_EQ(A->ExternalReference, B);
	EXPECT_EQ(B->ExternalReference, A);
	EXPECT_EQ(FindPackage(APath.GetView()), nullptr);
	EXPECT_EQ(FindPackage(BPath.GetView()), nullptr);
	for (auto [Path, Package] : Loaded) MarkObjectHierarchyAsGarbage(Package);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPackageAssetTests, LoadsOwnedBulkWithoutGlobalRegistrationOrSourceFiles)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/OwnedBulkLoad", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	FByteBuffer Payload(static_cast<size_t>(EditorBulkDataExternalThreshold + 17), std::byte{0x6b});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	const auto& Codec = TaggedPackage::GetCodec();
	FAssetPackageEncodedClosure Closure;
	ASSERT_TRUE(Codec.Write(Asset->GetPackage(), Closure, EDefaultDeltaMode::NoDelta, {}));
	FPackageBulkDataEntry Entry{
		.FieldIndex = 1, .Placement = EPackageBulkDataPlacement::External,
		.LogicalSize = Payload.size(), .StoredSize = Payload.size(),
		.Alignment = EditorBulkDataExternalAlignment, .ContentId = FXxHash128::HashBuffer(Payload)};
	FPackageResourceHandle Resource;
	std::string Error;
	{
		auto ValueResult = CreateOwnedPackageResource({Closure.BulkBytes.size(), FXxHash128::HashBuffer(Closure.BulkBytes)}, std::span{&Entry, 1}, Closure.BulkBytes);
		ASSERT_TRUE(ValueResult);
		Resource = std::move(*ValueResult);
	}
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
	ASSERT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));
	FAssetPackageReadContext Context{
		.PackageBytes = Closure.PackageBytes, .PackagePath = Path,
		.PhysicalPackageBytes = Closure.PackageBytes.size(),
		.PhysicalBulkBytes = Closure.BulkBytes.size(), .bResourceBackedBulk = true};
	Closure.BulkBytes.clear();
	Closure.BulkBytes.shrink_to_fit();
	DPackage* Loaded = nullptr;
	EXPECT_FALSE(Codec.Load(Context, Loaded, nullptr, {}, {}));
	EXPECT_EQ(Loaded, nullptr);
	Context.BulkResource = Resource;
	Context.bPrivateGraph = true;
	Context.DependencyLoadPolicy = FAssetPackageDependencyLoadPolicy{
		.ResolvePackage = [](const FPackagePath&, DPackage*&) -> std::expected<void, Durin::UnifiedError::FError> {
			return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Unexpected private dependency."}); },
		.ResolveObject = [](const FSoftObjectPath&, DObject*&) -> std::expected<void, Durin::UnifiedError::FError> {
			return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Unexpected private object."}); },
		.Rollback = [] {}, .bRejectImplicitLiveLoads = true};
	const auto Result = Codec.Load(Context, Loaded, nullptr,
		[&](DPackage*) -> std::expected<void, Durin::UnifiedError::FError> {
			Context.BulkResource.reset();
			Resource.reset();
			return {};
		}, {});
	ASSERT_TRUE(Result) << (Result ? std::string{} : Result.error().ToString());
	ASSERT_NE(Loaded, nullptr);
	EXPECT_TRUE(Loaded->IsGraphPrivate());
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	EXPECT_EQ(std::ranges::count(GDObjectArray.GetAll(EObjectQueryScope::LiveOnly), Loaded), 0);
	EXPECT_FALSE(SavePackage(Loaded));
	FAssetPackageEncodedClosure Recaptured;
	ASSERT_TRUE(Codec.Write(Loaded, Recaptured, EDefaultDeltaMode::NoDelta, {}));
	EXPECT_EQ(Recaptured.PackageBytes, Closure.PackageBytes);
	auto* LoadedAsset = static_cast<DBulkPackageAssetForTest*>(Loaded->FindTopLevelAsset(Path.GetPackageName()));
	ASSERT_NE(LoadedAsset, nullptr);
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));
	const auto Read = LoadedAsset->Payload.GetPayload().GetResult();
	ASSERT_TRUE(Read) << Durin::FormatPackageResourceReadError(Read);
	EXPECT_TRUE(std::ranges::equal(Read->GetBytes(), Payload));
	MarkObjectHierarchyAsGarbage(Loaded);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_TRUE(std::ranges::equal(Read->GetBytes(), Payload));
}

TEST(FPackageAssetTests, PreservesExternalPayloadBytesAndPlacement)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/V6ExternalPayload", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	Durin::FByteBuffer Payload(
		static_cast<size_t>(EditorBulkDataExternalThreshold + 17), std::byte{0x6b});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	auto BulkSaveResult = SavePackageDetailed(Asset->GetPackage());
	ASSERT_TRUE(BulkSaveResult) << (BulkSaveResult.Error ? BulkSaveResult.Error->ToString() : std::string{});
	const FPackageCatalogEntry Data = FindPackageExact(Path);
	ASSERT_TRUE(Data);
	Durin::FByteBuffer Main;
	auto MainRead = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(MainRead) << MainRead.error().GetMessage();
	Main = std::move(*MainRead);
	std::filesystem::path BulkPath(Data->PhysicalPath);
	BulkPath.replace_extension(".dbulk");
	Durin::FByteBuffer Bulk;
	auto BulkRead = FFileHelper::LoadFileToArray(BulkPath);
	ASSERT_TRUE(BulkRead) << BulkRead.error().GetMessage();
	Bulk = std::move(*BulkRead);
	ObjectPackage::FLinkerTables Linker;
	ObjectPackage::FPackageReaderResult Diagnostic;
	ASSERT_TRUE((Diagnostic = ObjectPackage::ReadPackage(
		Main, Bulk, Path, Linker))) << ObjectPackage::FormatPackageError(Diagnostic);
	ASSERT_EQ(Linker.Exports.size(), 1);
	ASSERT_EQ(Linker.Exports.front().Properties.size(), 1);
	const auto& Value = Linker.Exports.front().Properties.front().Value;
	EXPECT_EQ(Value.BulkStorage, ObjectPackage::EBulkStorageKind::External);
	EXPECT_EQ(Value.Bytes, Payload);
	EXPECT_EQ(Bulk, Payload);
	ObjectPackage::FLinkerTables MetadataLinker;
	ASSERT_TRUE((Diagnostic = ObjectPackage::ReadPackageMetadata(
		Main, Bulk.size(), Path, MetadataLinker)))
		<< ObjectPackage::FormatPackageError(Diagnostic);
	ASSERT_EQ(MetadataLinker.Exports.size(), 1u);
	ASSERT_EQ(MetadataLinker.Exports.front().Properties.size(), 1u);
	const auto& MetadataValue =
		MetadataLinker.Exports.front().Properties.front().Value;
	EXPECT_EQ(MetadataValue.BulkStorage,
		ObjectPackage::EBulkStorageKind::External);
	EXPECT_FALSE(MetadataValue.bBulkPayloadAvailable);
	EXPECT_TRUE(MetadataValue.Bytes.empty());
	EXPECT_EQ(MetadataValue.BulkStoredSize, Payload.size());
	EXPECT_EQ(MetadataValue.BulkContentHash,
		FXxHash128::HashBuffer(Payload));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST(FPackageAssetTests, LoadBindsValidatedBulkBeforeConstructingObjects)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LoadBulkBinding", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	struct FCleanup
	{
		DPackage* Package;
		~FCleanup() { MarkObjectHierarchyAsGarbage(Package); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Cleanup{Asset->GetPackage()};
	for (const size_t Size : {size_t{17}, size_t{EditorBulkDataExternalThreshold + 17}})
	{
		const FByteBuffer Payload(Size, std::byte{0x6b});
		ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
		FAssetPackageEncodedClosure Encoded;
		const auto Written = TaggedPackage::GetCodec().Write(Asset->GetPackage(), Encoded, EDefaultDeltaMode::NoDelta, {});
		ASSERT_TRUE(Written) << Written.Message;
		FAssetPackageReadContext Context{.PackageBytes = Encoded.PackageBytes, .PackagePath = Path,
			.PhysicalBulkBytes = Encoded.BulkBytes.size(), .bResourceBackedBulk = true};
		FAssetPackageInspection Inspection;
		ASSERT_TRUE(TaggedPackage::GetCodec().Inspect(Context, Inspection));
		const auto Descriptors = InspectEditorBulkDataStorageDescriptors(Inspection);
		ASSERT_TRUE(Descriptors);
		ASSERT_EQ(Descriptors->size(), 1u);
		const auto& Expected = Descriptors->front();
		uint32 Bindings = 0;
		Context.BindBulkResource = [&](std::span<const FPackageBulkDataEntry> Entries,
			FPackageResourceHandle&) -> std::expected<void, Durin::UnifiedError::FError> {
			++Bindings;
			EXPECT_EQ(Entries.size(), 1u);
			if (Entries.size() != 1) return std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Missing bulk entry."});
			const auto& Entry = Entries.front();
			EXPECT_EQ(Entry.FieldIndex, 1u);
			EXPECT_EQ(Entry.Placement, Encoded.BulkBytes.empty()
				? EPackageBulkDataPlacement::Inline : EPackageBulkDataPlacement::External);
			EXPECT_EQ(Entry.LogicalSize, Expected.LogicalByteCount);
			EXPECT_EQ(Entry.StoredSize, Expected.StoredByteCount);
			EXPECT_EQ(Entry.SegmentOffset, Expected.SegmentOffset);
			EXPECT_EQ(Entry.Alignment, Expected.Alignment);
			EXPECT_EQ(Entry.ContentId, Expected.ContentHash);
			return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::StaleData, "Injected resource binding failure."});
		};
		uint32 Skeletons = 0;
		auto OnSkeleton = [&](DPackage*) -> std::expected<void, Durin::UnifiedError::FError> { ++Skeletons; return {}; };
		DPackage* Loaded = nullptr;
		const auto Result = TaggedPackage::GetCodec().Load(Context, Loaded, nullptr, OnSkeleton, {});
		ASSERT_FALSE(Result);
		EXPECT_TRUE(Result.error().Is(AssetLoadErrors::StaleData));
		EXPECT_EQ(Bindings, 1u);
		EXPECT_EQ(Skeletons, 0u);
		EXPECT_EQ(Loaded, nullptr);
		// Corrupt package bytes must fail before exposing any entries to the binder.
		Encoded.PackageBytes.back() ^= std::byte{1};
		EXPECT_FALSE(TaggedPackage::GetCodec().Load(Context, Loaded, nullptr, OnSkeleton, {}));
		EXPECT_EQ(Bindings, 1u);
		EXPECT_EQ(Skeletons, 0u);
	}
}

TEST(FPackageAssetTests, HeaderReaderRejectsMalformedAndUnboundedDeclarations)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/HeaderValidationSource", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	const auto Root = Durin::Testing::GetTestWorkDirectory() / "Assets";
	const auto Source = Root / "HeaderValidationSource.dasset";
	Durin::FByteBuffer Valid;
	auto ValidRead = Durin::FFileHelper::LoadFileToArray(Source);
	ASSERT_TRUE(ValidRead) << ValidRead.error().GetMessage();
	Valid = std::move(*ValidRead);
	ASSERT_GT(Valid.size(), 16u);
	Durin::FAssetPackageHeader Header;
	ASSERT_TRUE(Durin::ReadAssetPackageHeader(
		Source.generic_string(), Path, Header));

	auto Truncated = Durin::FByteView(Valid).first(4);
	const auto TruncatedFile = Root / "HeaderTruncated.dasset";
	WriteTestBytes(TruncatedFile, Truncated);
	EXPECT_EQ(Durin::ReadAssetPackageHeader(
		TruncatedFile.generic_string(), Path, Header).Error,
		Durin::EAssetRegistryError::CorruptFile);

	auto Corrupt = Valid;
	Corrupt[0] ^= std::byte{0xff};
	const auto CorruptFile = Root / "HeaderCorrupt.dasset";
	WriteTestBytes(CorruptFile, Corrupt);
	EXPECT_EQ(Durin::ReadAssetPackageHeader(
		CorruptFile.generic_string(), Path, Header).Error,
		Durin::EAssetRegistryError::CorruptFile);

	for (const uint32 Version : {3u, 4u, 7u})
	{
		auto Unsupported = Valid;
		std::memcpy(Unsupported.data() + sizeof(uint32), &Version, sizeof(Version));
		const auto UnsupportedFile = Root / std::format("HeaderUnsupported{}.dasset", Version);
		WriteTestBytes(UnsupportedFile, Unsupported);
		EXPECT_EQ(
			Durin::ReadAssetPackageHeader(
				UnsupportedFile.generic_string(), Path, Header).Error,
			Durin::EAssetRegistryError::CorruptFile);
		EXPECT_FALSE(Durin::ValidateAssetPackageBytes(Unsupported, Path));
	}

}

TEST(FPackageAssetTests, RedirectorsRoundTripAndResolveWithoutLoading)
{
	InitializeAssetTests();
	Durin::FPackagePath TargetPath, AliasPath, NormalizedAliasPath, MissingPath,
		UnregisteredPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/RedirectRoundTripTarget", TargetPath
	));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/RedirectRoundTripAlias", AliasPath
	));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/RedirectNormalizedAlias", NormalizedAliasPath
	));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/RedirectMissingTarget", MissingPath
	));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/DoesNotExist", UnregisteredPath
	));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	Target->Value = 99;
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));

	Durin::DAssetRedirector* Redirector = nullptr;
	ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(
		AliasPath, TargetPath, Redirector
	));
	ASSERT_NE(Redirector, nullptr);
	EXPECT_EQ(Redirector->GetDestinationObject(), Target);
	ASSERT_TRUE(Durin::SavePackage(Redirector->GetPackage()));
	const auto AliasFile = Durin::Testing::GetTestWorkDirectory()
						   / "Assets" / "RedirectRoundTripAlias.dasset";
	Durin::FAssetPackageHeader Header;
	ASSERT_TRUE(Durin::ReadAssetPackageHeader(
		AliasFile.generic_string(), AliasPath, Header
	));
	EXPECT_EQ(Header.FormatVersion, Durin::OrdinaryAssetPackageWriterVersion);
	EXPECT_EQ(Header.TopLevelAssets.front().AssetClassName, "Durin::DAssetRedirector");
	EXPECT_TRUE(Header.TopLevelAssets.front().IsRedirector());
	EXPECT_EQ(Header.TopLevelAssets.front().RedirectDestination.GetPackagePath(), TargetPath);
	EXPECT_EQ(Header.Dependencies, (std::vector<Durin::FPackagePath>{TargetPath}));
	EXPECT_EQ(Header.ObjectCount, 1u);
	EXPECT_LT(Header.BytesRead, std::filesystem::file_size(AliasFile));

	Durin::DAssetRedirector* Normalized = nullptr;
	ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(
		NormalizedAliasPath, AliasPath, Normalized
	));
	ASSERT_NE(Normalized, nullptr);
	EXPECT_EQ(Normalized->GetDestinationObject(), Target);
	ASSERT_TRUE(Durin::SavePackage(Normalized->GetPackage()));
	const auto NormalizedFile = Durin::Testing::GetTestWorkDirectory()
								/ "Assets" / "RedirectNormalizedAlias.dasset";
	ASSERT_TRUE(Durin::ReadAssetPackageHeader(
		NormalizedFile.generic_string(), NormalizedAliasPath, Header
	));
	EXPECT_EQ(Header.TopLevelAssets.front().RedirectDestination.GetPackagePath(), TargetPath);
	{
		const auto Failure = Durin::Testing::CreateAssetRedirectorForTests(MissingPath, MissingPath, Redirector);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(Durin::AssetWriteErrors::InvalidPath)) << Failure.error().ToString();
	}
	{
		const auto Failure = Durin::Testing::CreateAssetRedirectorForTests(MissingPath, UnregisteredPath, Redirector);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(Durin::AssetWriteErrors::NotFound)) << Failure.error().ToString();
	}

	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(NormalizedAliasPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(AliasPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetPath));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation
	));
	EXPECT_EQ(Durin::FindResidentPackage(AliasPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), nullptr);
	Durin::FPackageCatalogEntry Exact =
		Durin::FindPackageExact(AliasPath);
	ASSERT_NE(Exact, nullptr);
	EXPECT_TRUE(Exact->TopLevelAssets.front().IsRedirector());
	EXPECT_EQ(Exact->TopLevelAssets.front().RedirectDestination.GetPackagePath(), TargetPath);
	const auto Reverse = Durin::FindRedirectorsTo(TargetPath);
	EXPECT_EQ(Reverse, (std::vector<Durin::FPackagePath>{NormalizedAliasPath, AliasPath}));
	const Durin::FPackagePathResolveResult Resolved =
		Durin::ResolvePackagePathForOperation(AliasPath);
	ASSERT_TRUE(Resolved);
	EXPECT_EQ(Resolved.CatalogRevision, Durin::GetAssetCatalogRevision());
	EXPECT_EQ(Resolved.RequestedPath, AliasPath);
	EXPECT_EQ(Resolved.FinalPath, TargetPath);
	EXPECT_EQ(Resolved.RedirectChain, (std::vector<Durin::FPackagePath>{AliasPath}));
	ASSERT_TRUE(Resolved.FinalPackageData.has_value());
	EXPECT_EQ(Resolved.FinalPackageData->PackagePath, TargetPath);
	EXPECT_EQ(Durin::FindResidentPackage(AliasPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), nullptr);

	RestartAssetRuntimeForTests();
	const Durin::FAssetCatalogRefreshResult RestartRefresh =
		Durin::RefreshAssetRegistry();
	ASSERT_TRUE(RestartRefresh);
	EXPECT_GE(RestartRefresh.CatalogStats.Reused, 2u);
	EXPECT_EQ(RestartRefresh.CatalogStats.Redirectors, 2u);
	Exact = Durin::FindPackageExact(AliasPath);
	ASSERT_NE(Exact, nullptr);
	EXPECT_EQ(Exact->TopLevelAssets.front().RedirectDestination.GetPackagePath(), TargetPath);
	const auto RegistryCache = std::filesystem::path(
								   Durin::FPaths::DerivedDataCacheDir()
							   )
							   / "AssetRegistry" / "Registry.bin";
	const std::array<std::byte, 3> CorruptCache = {std::byte{1}, std::byte{2}, std::byte{3}};
	WriteTestBytes(RegistryCache, CorruptCache);
	const Durin::FAssetCatalogRefreshResult CacheRecoveryRefresh =
		Durin::RefreshAssetRegistry();
	ASSERT_TRUE(CacheRecoveryRefresh);
	EXPECT_FALSE(CacheRecoveryRefresh.CatalogCacheWarning.empty());
	Exact = Durin::FindPackageExact(AliasPath);
	ASSERT_NE(Exact, nullptr);
	EXPECT_EQ(Exact->TopLevelAssets.front().RedirectDestination.GetPackagePath(), TargetPath);
	DPackageAssetForTest* RedirectedTarget = nullptr;
	Durin::FAssetLoadReport RedirectedReport;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(MakeFormerMainObjectPath(AliasPath), &RedirectedReport, &LoadedValueError);
		RedirectedTarget = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(RedirectedTarget, nullptr);
	EXPECT_EQ(RedirectedReport.RequestedPath, AliasPath);
	EXPECT_EQ(RedirectedReport.FinalPath, TargetPath);
	EXPECT_EQ(RedirectedReport.PackagePath, TargetPath);
	EXPECT_EQ(RedirectedReport.CatalogRevision, Durin::GetAssetCatalogRevision());
	EXPECT_EQ(RedirectedReport.ObjectRedirectChain,
		(std::vector<Durin::FSoftObjectPath>{MakeFormerMainObjectPath(AliasPath)}));
	EXPECT_EQ(RedirectedReport.RedirectChain,
		(std::vector<Durin::FPackagePath>{AliasPath}));
	EXPECT_EQ(RedirectedReport.FinalAssetClassName,
		DPackageAssetForTest::StaticClass()->GetQualifiedName().ToString());

	EXPECT_EQ(RedirectedReport.PackageFileReadCount, 1u);
	EXPECT_EQ(RedirectedTarget->GetPackage()->GetPackagePath(), TargetPath.ToString());
	EXPECT_EQ(Durin::FindResidentPackage(AliasPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), RedirectedTarget->GetPackage());
	Redirector = nullptr;
	Durin::FAssetLoadReport WrongTypeReport;
	{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = Durin::LoadObject<Durin::DAssetRedirector>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AliasPath), &WrongTypeReport, &LoadedValueError);
			Redirector = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(Durin::AssetLoadErrors::TypeMismatch));
			const auto Contexts = LoadedValueError->GetContexts();
			ASSERT_EQ(Contexts.size(), 2u);
			EXPECT_EQ(Contexts[0].Key, "redirect path");
			EXPECT_EQ(Contexts[0].Value, MakeFormerMainObjectPath(TargetPath).ToString());
			EXPECT_EQ(Contexts[1].Key, "requested object");
			EXPECT_EQ(Contexts[1].Value, MakeFormerMainObjectPath(AliasPath).ToString());
		}
	EXPECT_EQ(Redirector, nullptr);
	EXPECT_EQ(WrongTypeReport.RequestedPath, AliasPath);
	EXPECT_EQ(WrongTypeReport.FinalPath, TargetPath);
	EXPECT_EQ(WrongTypeReport.ObjectRedirectChain, RedirectedReport.ObjectRedirectChain);

	EXPECT_EQ(WrongTypeReport.PackageFileReadCount, 0u);

	ASSERT_TRUE(DeleteAssetClosureForTest(
		{NormalizedAliasPath, AliasPath, TargetPath}
	));
}

TEST(FPackageAssetTests, AuthoredArchiveFreezesNativeFieldsReferencesAndFailures)
{
	InitializeAssetTests();
	Durin::FPackagePath SourcePath;
	Durin::FPackagePath TargetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/AuthoredArchive", SourcePath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/AuthoredArchiveTarget", TargetPath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(SourcePath, Source));
	Source->NativeValue = 0x12345678;
	Source->HardReference = Target;
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate(
		"/TestAssets/AuthoredArchiveSoftOnly.AuthoredArchiveSoftOnly", Source->SoftReference));

	GAuthoredArchivePurposes.clear();
	GAuthoredArchiveFormatVersions.clear();
	Durin::FByteBuffer FirstBytes;
	Durin::FByteBuffer SecondBytes;
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(Source->GetPackage(), FirstBytes));
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(Source->GetPackage(), SecondBytes));
	EXPECT_EQ(FirstBytes, SecondBytes);
	EXPECT_EQ(std::ranges::count(GAuthoredArchivePurposes, Durin::EArchivePurpose::Discovery), 6);
	EXPECT_EQ(std::ranges::count(GAuthoredArchivePurposes, Durin::EArchivePurpose::AuthoredPackage), 6);
	EXPECT_TRUE(std::ranges::all_of(GAuthoredArchiveFormatVersions, [](uint32 Version) {
		return Version == Durin::OrdinaryAssetPackageWriterVersion;
	}));

	const auto File = Durin::Testing::GetTestWorkDirectory()
		/ "Assets" / "AuthoredArchive.dasset";
	WriteTestBytes(File, FirstBytes);
	const uint64 ConstructCountBeforeTools = GAuthoredConstructCount;
	const size_t SerializeCountBeforeTools = GAuthoredArchivePurposes.size();
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(File.generic_string(), Inspection));
	ASSERT_EQ(Inspection.Header.Dependencies.size(), 1u);
	EXPECT_EQ(Inspection.Header.Dependencies.front(), TargetPath);
	const auto* NativeField = Inspection.FindField("NativeValue");
	ASSERT_NE(NativeField, nullptr);
	EXPECT_EQ(NativeField->DeclaringClass, "Tests::DAuthoredArchiveAssetForTest");
	EXPECT_EQ(NativeField->TypeSignature, "4:4");
	int32 NativeValue = 0;
	ASSERT_TRUE(NativeField->TryReadScalar(NativeValue));
	EXPECT_EQ(NativeValue, Source->NativeValue);
	const auto* HardField = Inspection.FindField("HardReference");
	ASSERT_NE(HardField, nullptr);
	Durin::FAssetPackageObjectReference HardReference;
	ASSERT_TRUE(HardField->TryReadObjectReference(HardReference));
	EXPECT_EQ(HardReference.Kind, Durin::EAssetPackageObjectReferenceKind::External);
	EXPECT_EQ(HardReference.ExternalPath, MakeFormerMainObjectPath(TargetPath));
	ASSERT_NE(Inspection.FindField("SoftReference"), nullptr);
	EXPECT_EQ(GAuthoredConstructCount, ConstructCountBeforeTools);
	EXPECT_EQ(GAuthoredArchivePurposes.size(), SerializeCountBeforeTools);

	auto ExpectAtomicFailure = [&](auto Configure, Durin::UnifiedError::FErrorId ExpectedError) {
		Source->bSkipSuper = false;
		Source->bDuplicateField = false;
		Source->bLateField = false;
		Source->bUnsupportedCustomVersion = false;
		Configure();
		Durin::FByteBuffer Sentinel{std::byte{9}, std::byte{8}, std::byte{7}};
		const auto Result =
			Durin::SerializeAssetPackageBytes(Source->GetPackage(), Sentinel);
		ASSERT_FALSE(Result);
		EXPECT_TRUE(Durin::ObjectPackage::ToError(Result).Is(ExpectedError)) << Durin::ObjectPackage::FormatPackageError(Result);
		ASSERT_TRUE(Result.Cause);
		EXPECT_TRUE(Result.Message.empty());
		EXPECT_EQ(Sentinel, (Durin::FByteBuffer{std::byte{9}, std::byte{8}, std::byte{7}}));
	};
	ExpectAtomicFailure([&] { Source->bSkipSuper = true; },
		Durin::UnifiedError::FErrorId{"PackageCapture", "UnsupportedProperty"});
	ExpectAtomicFailure([&] { Source->bDuplicateField = true; },
		Durin::UnifiedError::FErrorId{"PackageCapture", "UnsupportedProperty"});
	ExpectAtomicFailure([&] { Source->bLateField = true; },
		Durin::UnifiedError::FErrorId{"PackageCapture", "UnsupportedProperty"});
	ExpectAtomicFailure([&] { Source->bUnsupportedCustomVersion = true; },
		Durin::UnifiedError::FErrorId{"PackageCapture", "UnsupportedVersion"});
}

TEST(FPackageAssetTests, CookedArchiveDispatchesImmutableTargetProjection)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/CookedArchiveProjection", Path));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Source));
	Source->NativeValue = 37;
	const std::array BulkBytes{std::byte{1}, std::byte{3}, std::byte{5}};
	{
		auto ValueResult = Durin::FBulkData::TryCreateDetached(BulkBytes);
		ASSERT_TRUE(ValueResult);
		Source->CookedBulk = std::move(*ValueResult);
	}

	Durin::FCookPackagePreparationOptions Options;
	Durin::FByteBuffer Bytes{std::byte{0x7f}};
	EXPECT_FALSE(Durin::SerializeCookedPackageBytes(
		Source->GetPackage(), Bytes, Options));
	EXPECT_EQ(Bytes, (Durin::FByteBuffer{std::byte{0x7f}}));

	Options.TargetPlatform = Durin::ECookTargetPlatform::Win64;
	Options.TargetProfile = Durin::ECookTargetProfile::Game;
	GCookedSerializeCount = 0;
	const auto CookResult =
		Durin::SerializeCookedPackageBytes(Source->GetPackage(), Bytes, Options);
	ASSERT_TRUE(CookResult) << CookResult.Diagnostic;
	EXPECT_GT(GCookedSerializeCount, 0u);
	Durin::ObjectPackage::FLinkerTables VersionLinker;
	ASSERT_TRUE(Durin::ObjectPackage::ReadPackage(Bytes, {}, Path, VersionLinker));
	ASSERT_EQ(VersionLinker.CustomVersions.size(), 1u);
	EXPECT_EQ(VersionLinker.CustomVersions.front().Version, 3);
	EXPECT_EQ(Source->NativeValue, 37);
	EXPECT_EQ(Source->CookedBulk.GetState(), Durin::EBulkDataState::Detached);

	const auto File = Durin::Testing::GetTestWorkDirectory()
		/ "Assets" / "CookedArchiveProjection.dasset";
	WriteTestBytes(File, Bytes);
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(File.generic_string(), Inspection));
	EXPECT_EQ(Inspection.FindField("NativeValue"), nullptr);
	const auto* CookedField = Inspection.FindField("CookedValue");
	ASSERT_NE(CookedField, nullptr);
	int32 CookedValue = 0;
	ASSERT_TRUE(CookedField->TryReadScalar(CookedValue));
	EXPECT_EQ(CookedValue, 74);
	EXPECT_NE(Inspection.FindField("CookedBulk"), nullptr);
	EXPECT_EQ(Source->NativeValue, 37);
	EXPECT_EQ(Source->CookedBulk.GetState(), Durin::EBulkDataState::Detached);
}

TEST(FPackageAssetTests, CookPublishesHeaderlessRawPlatformDataFields)
{
	std::optional<Durin::UnifiedError::FError> LoadResultError;
	InitializeAssetTests();
	const auto CookRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CookedRawPlatformData");
	const auto GameRoot = CookRoot / "Game";
	std::filesystem::create_directories(GameRoot);
	const std::array MountDefinitions{Durin::FMountPoint{
		.VirtualRoot = "/Game/",
		.Owner = Durin::EMountOwner::Test,
		.Root = CookRoot.parent_path() / (CookRoot.filename().string() + "Source"),
		.ContentPath = ".",
		.bAutoScan = false}};
	Durin::Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/CookedRawField", Path));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Source));
	const Durin::FByteBuffer BulkBytes(
		static_cast<size_t>(Durin::EditorBulkDataExternalThreshold + 1),
		std::byte{0x5a});
	std::string Error;
	{
		auto ValueResult = Durin::FBulkData::TryCreateDetached(BulkBytes);
		ASSERT_TRUE(ValueResult);
		Source->CookedBulk = std::move(*ValueResult);
	}
	Durin::FCookContext Context(Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Context.AddPackage(Path.ToString(), Source->GetPackage())) << Error;
	ASSERT_TRUE(Durin::PublishCookContext(Context, CookRoot)) << Error;
	EXPECT_EQ(Source->CookedBulk.GetState(), Durin::EBulkDataState::Detached);

	std::filesystem::path PackagePath;
	ASSERT_TRUE(Durin::ResolveCookedPackagePath(
		CookRoot, Path.GetView(), PackagePath)) << Error;
	std::filesystem::path SegmentPath = PackagePath;
	SegmentPath.replace_extension(".dbulk");
	Durin::FByteBuffer Segment;
	auto SegmentRead = Durin::FFileHelper::LoadFileToArray(SegmentPath);
	ASSERT_TRUE(SegmentRead) << SegmentRead.error().GetMessage();
	Segment = std::move(*SegmentRead);
	EXPECT_EQ(Segment, BulkBytes);
	ASSERT_GE(Segment.size(), 4u);
	EXPECT_NE(std::string_view(reinterpret_cast<const char*>(Segment.data()), 4), "DURF");

	Durin::FByteBuffer ManifestBytes;
	auto ManifestBytesRead = Durin::FFileHelper::LoadFileToArray(CookRoot / "CookManifest.bin");
	ASSERT_TRUE(ManifestBytesRead) << ManifestBytesRead.error().GetMessage();
	ManifestBytes = std::move(*ManifestBytesRead);
	Durin::FCookManifest Manifest;
	ASSERT_TRUE(Durin::DecodeCookManifest(ManifestBytes, Manifest)) << Error;
	EXPECT_NE(std::ranges::find(Manifest.Entries,
		Durin::ECookManifestEntryKind::PackageBulk,
		&Durin::FCookManifestEntry::Kind), Manifest.Entries.end());
	const auto PackageManifestEntry = std::ranges::find(Manifest.Entries,
		Durin::ECookManifestEntryKind::CookedPackage,
		&Durin::FCookManifestEntry::Kind);
	ASSERT_NE(PackageManifestEntry, Manifest.Entries.end());
	EXPECT_NE(PackageManifestEntry->Flags
		& Durin::CookManifestEntryCookedFieldProjection, 0u);
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(PackagePath.generic_string(), Path, Inspection));
	const Durin::FAssetPackageField* PlatformField =
		Inspection.FindField("CookedBulk");
	ASSERT_NE(PlatformField, nullptr);
	Durin::FPackageBulkStorageDescriptor PlatformStorage;
	ASSERT_TRUE(PlatformField->TryReadBulkDataStorageDescriptor(PlatformStorage));
	EXPECT_EQ(PlatformStorage.LogicalByteCount, BulkBytes.size());
	EXPECT_EQ(PlatformStorage.StoredByteCount, BulkBytes.size());
	EXPECT_EQ(PlatformStorage.StorageKind,
		Durin::EPackageBulkStorageKind::External);

	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	auto RuntimeMountDefinitions = MountDefinitions;
	RuntimeMountDefinitions.front().Root = GameRoot;
	Durin::Testing::FScopedMountRegistryFixture RuntimeMounts(RuntimeMountDefinitions);
	ASSERT_TRUE(RuntimeMounts.IsValid()) << RuntimeMounts.GetError();
	auto Runtime = Durin::FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(Durin::FAssetRuntimeConfiguration::Cooked(CookRoot, Runtime));
	ASSERT_TRUE(Durin::InitializeAssetRuntime(std::move(Runtime)));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	const auto Admission = Durin::AdmitAssetPackageToCatalog(Path);
	ASSERT_TRUE(Admission) << (Admission ? std::string{} : Admission.error().ToString());
	DAuthoredArchiveAssetForTest* Loaded = nullptr;
	const auto LoadResult = Durin::LoadObject<DAuthoredArchiveAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadResultError);
	Loaded = LoadResult;
	ASSERT_TRUE(LoadResult) << (*LoadResultError);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->CookedBulk.GetState(), Durin::EBulkDataState::Attached);
	const Durin::FPackageResourceHandle Resource =
		Durin::GetPackageResourceManager().FindPackage(Path.ToString());
	ASSERT_NE(Resource, nullptr);
	ASSERT_TRUE(Loaded->CookedBulk.ReloadAsync().GetResult()) << Error;
	Durin::FByteView LoadedBytes;

	auto LoadedBytesLease = Loaded->CookedBulk.AcquireRead();
	ASSERT_TRUE(LoadedBytesLease) << LoadedBytesLease.error().Message;
	LoadedBytes = LoadedBytesLease->GetBytes();
	EXPECT_TRUE(std::ranges::equal(LoadedBytes, BulkBytes));
	LoadedBytesLease->Reset();
	EXPECT_EQ(Loaded->CookedBulk.GetState(), Durin::EBulkDataState::Resident);
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

	Segment.front() ^= std::byte{1};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(Segment, SegmentPath));
	auto CorruptRuntime = Durin::FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(Durin::FAssetRuntimeConfiguration::Cooked(CookRoot, CorruptRuntime));
	ASSERT_TRUE(Durin::InitializeAssetRuntime(std::move(CorruptRuntime)));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	{
		const auto Failure = Durin::AdmitAssetPackageToCatalog(Path);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(Durin::PackageReadErrors::CorruptFile)) << Failure.error().ToString();
	}
	Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DAuthoredArchiveAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(Durin::AssetLoadErrors::NotFound));
	}
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(Durin::GetPackageResourceManager().FindPackage(Path.ToString()), nullptr);
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
}

TEST(FPackageAssetTests, CookedInlineOnlyProjectionLoadsWithoutBulkCompanion)
{
	std::optional<Durin::UnifiedError::FError> LoadResultError;
	InitializeAssetTests();
	const auto CookRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CookedInlineOnlyProjection");
	const auto GameRoot = CookRoot / "Game";
	std::filesystem::create_directories(GameRoot);
	const std::array MountDefinitions{Durin::FMountPoint{
		.VirtualRoot = "/Game/",
		.Owner = Durin::EMountOwner::Test,
		.Root = CookRoot.parent_path() / (CookRoot.filename().string() + "Source"),
		.ContentPath = ".",
		.bAutoScan = false}};
	Durin::Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/MetadataOnly", Path));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Source));
	Source->NativeValue = 41;
	const std::array InlineBytes{std::byte{2}, std::byte{4}, std::byte{6}};
	std::string Error;
	{
		auto ValueResult = Durin::FBulkData::TryCreateDetached(InlineBytes);
		ASSERT_TRUE(ValueResult);
		Source->CookedBulk = std::move(*ValueResult);
	}
	Durin::FCookContext Context(Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Context.AddPackage(Path.ToString(), Source->GetPackage())) << Error;
	ASSERT_TRUE(Durin::PublishCookContext(Context, CookRoot)) << Error;

	std::filesystem::path PackagePath;
	ASSERT_TRUE(Durin::ResolveCookedPackagePath(
		CookRoot, Path.GetView(), PackagePath)) << Error;
	std::filesystem::path SegmentPath = PackagePath;
	SegmentPath.replace_extension(".dbulk");
	EXPECT_FALSE(std::filesystem::exists(SegmentPath));
	Durin::FByteBuffer ManifestBytes;
	auto ManifestBytesRead = Durin::FFileHelper::LoadFileToArray(CookRoot / "CookManifest.bin");
	ASSERT_TRUE(ManifestBytesRead) << ManifestBytesRead.error().GetMessage();
	ManifestBytes = std::move(*ManifestBytesRead);
	Durin::FCookManifest Manifest;
	ASSERT_TRUE(Durin::DecodeCookManifest(ManifestBytes, Manifest)) << Error;
	ASSERT_EQ(Manifest.Entries.size(), 1u);
	EXPECT_EQ(Manifest.Entries.front().Kind,
		Durin::ECookManifestEntryKind::CookedPackage);
	EXPECT_NE(Manifest.Entries.front().Flags
		& Durin::CookManifestEntryCookedFieldProjection, 0u);

	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	auto RuntimeMountDefinitions = MountDefinitions;
	RuntimeMountDefinitions.front().Root = GameRoot;
	Durin::Testing::FScopedMountRegistryFixture RuntimeMounts(RuntimeMountDefinitions);
	ASSERT_TRUE(RuntimeMounts.IsValid()) << RuntimeMounts.GetError();
	auto Runtime = Durin::FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(Durin::FAssetRuntimeConfiguration::Cooked(CookRoot, Runtime));
	ASSERT_TRUE(Durin::InitializeAssetRuntime(std::move(Runtime)));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	const auto Admission = Durin::AdmitAssetPackageToCatalog(Path);
	ASSERT_TRUE(Admission) << (Admission ? std::string{} : Admission.error().ToString());
	DAuthoredArchiveAssetForTest* Loaded = nullptr;
	const auto LoadResult = Durin::LoadObject<DAuthoredArchiveAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadResultError);
	Loaded = LoadResult;
	ASSERT_TRUE(LoadResult) << (*LoadResultError);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->CookedBulk.GetState(), Durin::EBulkDataState::Detached);
	Durin::FByteView LoadedBytes;

	auto LoadedBytesLease = Loaded->CookedBulk.AcquireRead();
	ASSERT_TRUE(LoadedBytesLease) << LoadedBytesLease.error().Message;
	LoadedBytes = LoadedBytesLease->GetBytes();
	EXPECT_TRUE(std::ranges::equal(LoadedBytes, InlineBytes));
	LoadedBytesLease->Reset();
	EXPECT_EQ(Durin::GetPackageResourceManager().FindPackage(Path.ToString()), nullptr);
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
}

TEST(FPackageAssetTests, PerSaveOverridesOwnValuesOmitFieldsAndPreserveLiveState)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SaveOverrides", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Value = 17;
	Asset->Label = "LiveLabel";
	const bool bDirtyBefore = Asset->GetPackage()->IsDirty();
	Durin::FPackagePath ForeignPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/ForeignSaveOverride", ForeignPath));
	DPackageAssetForTest* Foreign = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(ForeignPath, Foreign));

	Durin::FProperty* ValueProperty = Asset->GetClass()->FindPropertyByName("Value");
	Durin::FProperty* LabelProperty = Asset->GetClass()->FindPropertyByName("Label");
	Durin::FProperty* ChildProperty = Asset->GetClass()->FindPropertyByName("DefaultChild");
	Durin::FProperty* ExternalProperty =
		Asset->GetClass()->FindPropertyByName("ExternalReference");
	ASSERT_NE(ValueProperty, nullptr);
	ASSERT_NE(LabelProperty, nullptr);
	ASSERT_NE(ChildProperty, nullptr);
	ASSERT_NE(ExternalProperty, nullptr);
	const int32 Replacement = 91;
	Durin::TObjectPtr<Durin::DObject> ReplacementExternal = Foreign;
	auto Overrides = std::make_shared<Durin::FObjectSaveOverrides>();
	std::expected<void, Durin::FSaveOverrideError> OverrideResult;
	ASSERT_TRUE((OverrideResult = Overrides->AddPropertyValue(
		*Asset, *ValueProperty, Replacement))) << Durin::ToString(OverrideResult.error());
	ASSERT_TRUE((OverrideResult = Overrides->AddPropertyOmission(
		*Asset, *LabelProperty))) << Durin::ToString(OverrideResult.error());
	ASSERT_TRUE((OverrideResult = Overrides->AddPropertyOmission(
		*Asset, *ChildProperty))) << Durin::ToString(OverrideResult.error());
	ASSERT_TRUE((OverrideResult = Overrides->AddPropertyValue(
		*Asset, *ExternalProperty, ReplacementExternal))) << Durin::ToString(OverrideResult.error());
	ASSERT_TRUE((OverrideResult = Overrides->AddObjectOmission(
		*Asset->DefaultChild.Get()))) << Durin::ToString(OverrideResult.error());
	EXPECT_FALSE((OverrideResult = Overrides->AddPropertyOmission(
		*Asset, *ValueProperty)));
	EXPECT_EQ(OverrideResult.error().Code, Durin::ESaveOverrideError::PropertyConflict);
	EXPECT_EQ(OverrideResult.error().PropertyName, "Value");
	const uint64 WrongType = 91;
	Durin::FObjectSaveOverrides TypeMismatchOverrides;
	EXPECT_FALSE((OverrideResult = TypeMismatchOverrides.AddPropertyValue(
		*Asset, *ValueProperty, WrongType)));
	EXPECT_EQ(OverrideResult.error().Code, Durin::ESaveOverrideError::StorageMismatch);
	EXPECT_EQ(OverrideResult.error().ExpectedSize, sizeof(int32));
	EXPECT_EQ(OverrideResult.error().ActualSize, sizeof(uint64));
	EXPECT_TRUE(TypeMismatchOverrides.IsEmpty());
	const uint32 SameSizeWrongType = 91;
	EXPECT_FALSE((OverrideResult = TypeMismatchOverrides.AddPropertyValue(
		*Asset, *ValueProperty, SameSizeWrongType)));
	EXPECT_EQ(OverrideResult.error().Code, Durin::ESaveOverrideError::StorageMismatch);
	EXPECT_EQ(OverrideResult.error().ExpectedKind, Durin::DurinCodeGen::EPropertyGenFlags::Int32);
	EXPECT_EQ(OverrideResult.error().ActualKind, Durin::DurinCodeGen::EPropertyGenFlags::UInt32);
	EXPECT_TRUE(TypeMismatchOverrides.IsEmpty());

	Durin::FAssetPackageSerializationOptions Options;
	Options.SaveOverrides = Overrides;
	Durin::FByteBuffer FirstBytes;
	Durin::FByteBuffer SecondBytes;
	const auto FirstPackageResult =
		Durin::SerializeAssetPackageBytes(
			Asset->GetPackage(), FirstBytes, Options);
	ASSERT_TRUE(FirstPackageResult) << FirstPackageResult.Message;
	const auto SecondResult = Durin::SerializeAssetPackageBytes(
		Asset->GetPackage(), SecondBytes, Options);
	ASSERT_TRUE(SecondResult) << SecondResult.Message;
	EXPECT_EQ(FirstBytes, SecondBytes);
	EXPECT_EQ(Asset->Value, 17);
	EXPECT_EQ(Asset->Label, "LiveLabel");
	EXPECT_EQ(Asset->ExternalReference.Get(), nullptr);
	EXPECT_EQ(Asset->GetPackage()->IsDirty(), bDirtyBefore);

	const std::filesystem::path File = Durin::Testing::GetTestWorkDirectory()
		/ "Assets" / "SaveOverrides.dasset";
	WriteTestBytes(File, FirstBytes);
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(File.generic_string(), Inspection));
	ASSERT_EQ(Inspection.Objects.size(), 1u);
	ASSERT_EQ(Inspection.Header.Dependencies.size(), 1u);
	EXPECT_EQ(Inspection.Header.Dependencies.front(), ForeignPath);
	const Durin::FAssetPackageField* ValueField = Inspection.FindField("Value");
	ASSERT_NE(ValueField, nullptr);
	int32 SavedValue = 0;
	ASSERT_TRUE(ValueField->TryReadScalar(SavedValue));
	EXPECT_EQ(SavedValue, Replacement);
	EXPECT_EQ(Inspection.FindField("Label"), nullptr);

	Durin::FProperty* ForeignValueProperty = Foreign->GetClass()->FindPropertyByName("Value");
	ASSERT_NE(ForeignValueProperty, nullptr);
	auto ForeignOverrides = std::make_shared<Durin::FObjectSaveOverrides>();
	ASSERT_TRUE((OverrideResult = ForeignOverrides->AddPropertyValue(
		*Foreign, *ForeignValueProperty, Replacement)));
	Durin::FAssetPackageSerializationOptions ForeignOptions;
	ForeignOptions.SaveOverrides = std::move(ForeignOverrides);
	Durin::FByteBuffer Sentinel{std::byte{1}, std::byte{2}};
	const auto ForeignResult =
		Durin::SerializeAssetPackageBytes(Asset->GetPackage(), Sentinel, ForeignOptions);
	EXPECT_FALSE(ForeignResult);
	EXPECT_EQ(Sentinel, (Durin::FByteBuffer{std::byte{1}, std::byte{2}}));
	EXPECT_EQ(Asset->Value, 17);
	EXPECT_EQ(Asset->Label, "LiveLabel");
	EXPECT_EQ(Asset->GetPackage()->IsDirty(), bDirtyBefore);

	Durin::FPackagePath SoftOwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftSaveOverride", SoftOwnerPath));
	DSoftPackageAssetForTest* SoftOwner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(SoftOwnerPath, SoftOwner));
	Durin::FProperty* DirectProperty = SoftOwner->GetClass()->FindPropertyByName("Direct");
	ASSERT_NE(DirectProperty, nullptr);
	DSoftPackageAssetForTest::FSoftReference ReplacementSoft(MakeFormerMainObjectPath(ForeignPath));
	auto SoftOverrides = std::make_shared<Durin::FObjectSaveOverrides>();
	ASSERT_TRUE((OverrideResult = SoftOverrides->AddPropertyValue(
		*SoftOwner, *DirectProperty, ReplacementSoft))) << Durin::ToString(OverrideResult.error());
	Durin::FAssetPackageSerializationOptions SoftOptions;
	SoftOptions.SaveOverrides = std::move(SoftOverrides);
	Durin::FByteBuffer SoftBytes;
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(
		SoftOwner->GetPackage(), SoftBytes, SoftOptions));
	EXPECT_TRUE(SoftOwner->Direct.IsNull());
	const Durin::FByteView ForeignPathBytes =
		std::as_bytes(std::span{ForeignPath.GetView().data(), ForeignPath.GetView().size()});
	EXPECT_NE(std::search(SoftBytes.begin(), SoftBytes.end(),
		ForeignPathBytes.begin(), ForeignPathBytes.end()), SoftBytes.end());
}

TEST(FPackageAssetTests, SavesLoadsContainersReferencesAndRegistryMetadata)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RoundTrip", Path));

	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Value = 42;
	Asset->Label = "RoundTrip";
	Asset->DisplayName = Durin::FName("RoundTripName");
	Asset->PersistentId = Durin::FGuid(0x00112233, 0x44556677, 0x8899aabb, 0xccddeeff);
	Asset->RelatedIds = {Durin::FGuid(1, 2, 3, 4), Durin::FGuid(5, 6, 7, 8)};
	Asset->Scores = {3, 5, 8};
	Asset->NamedScores = {{"Alpha", 11}, {"Beta", 17}};
	ASSERT_NE(Asset->DefaultChild.Get(), nullptr);
	EXPECT_EQ(Asset->DefaultChild->GetObjectPath(), "/TestAssets/RoundTrip.RoundTrip:DefaultChild");

	Durin::DPackage* Package = Asset->GetPackage();
	ASSERT_NE(Package, nullptr);
	Durin::TStrongObjectPtr<Durin::DObject> EditOwner(Asset);
	EXPECT_FALSE(Package->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
	EXPECT_FALSE(Package->HasAnyInternalFlags(
		Durin::EObjectInternalFlags::RootSet));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::FindResidentPackage(Path), Package);
	ASSERT_TRUE(Durin::SavePackage(Package));
	ASSERT_TRUE(Durin::FindPackageExact(Path));
	EditOwner.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));

	DPackageAssetForTest* Loaded = nullptr;
	Durin::FAssetLoadReport LoadReport;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadReport, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(LoadReport.PackageFileReadCount, 1u);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_FALSE(Loaded->GetPackage()->HasAnyObjectFlags(
		Durin::EObjectFlags::Standalone));
	EXPECT_FALSE(Loaded->GetPackage()->HasAnyInternalFlags(
		Durin::EObjectInternalFlags::RootSet));
	Durin::TStrongObjectPtr<DPackageAssetForTest> Owner(Loaded);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::FindResidentPackage(Path), Loaded->GetPackage());
	EXPECT_EQ(Loaded->Value, 42);
	EXPECT_EQ(Loaded->Label, "RoundTrip");
	EXPECT_EQ(Loaded->DisplayName, Durin::FName("RoundTripName"));
	EXPECT_EQ(Loaded->PersistentId, (Durin::FGuid(0x00112233, 0x44556677, 0x8899aabb, 0xccddeeff)));
	EXPECT_EQ(Loaded->RelatedIds, (std::vector<Durin::FGuid>{Durin::FGuid(1, 2, 3, 4), Durin::FGuid(5, 6, 7, 8)}));
	EXPECT_EQ(Loaded->Scores, (std::vector<int32>{3, 5, 8}));
	EXPECT_EQ(Loaded->NamedScores.at("Alpha"), 11);
	EXPECT_EQ(Loaded->NamedScores.at("Beta"), 17);
	ASSERT_NE(Loaded->DefaultChild.Get(), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.GetObjectsWithOuter(Loaded, Durin::EObjectQueryScope::LiveOnly).size(), 1u);
	EXPECT_EQ(Loaded->DefaultChild->GetObjectPath(), "/TestAssets/RoundTrip.RoundTrip:DefaultChild");
	EXPECT_EQ(Durin::FindResidentPackage(Path), Loaded->GetPackage());
	DPackageAssetForTest* Cached = nullptr;
	Durin::FAssetLoadReport CachedReport;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &CachedReport, &LoadedValueError);
		Cached = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Cached, Loaded);
	EXPECT_EQ(CachedReport.PackageFileReadCount, 0u);

	Owner.Reset();
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST(FPackageAssetTests, PackageAndExactObjectLoadsSelectMultipleTopLevelAssets)
{
	std::optional<Durin::UnifiedError::FError> OwnerLoadResultError;
	InitializeAssetTests();
	Durin::FPackagePath PackagePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/MultiTopLevelLoad", PackagePath));
	DPackageAssetForTest* Primary = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(PackagePath, Primary));
	auto* Secondary = Durin::NewObject<DPackageAssetForTest>(
		Primary->GetPackage(), "Secondary");
	ASSERT_NE(Secondary, nullptr);
	Primary->Value = 11;
	Secondary->Value = 29;
	auto SaveResult = Durin::SavePackageDetailed(Primary->GetPackage());
	ASSERT_TRUE(SaveResult) << (SaveResult.Error ? SaveResult.Error->ToString() : std::string{});
	Durin::FPackagePath OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/MultiTopLevelOwner", OwnerPath));
	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->ExternalReference = Secondary->DefaultChild.Get();
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(PackagePath));
	DPackageAssetForTest* LoadedOwner = nullptr;
	const auto OwnerLoadResult =
		Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), nullptr, &OwnerLoadResultError);
		LoadedOwner = OwnerLoadResult;
	ASSERT_TRUE(OwnerLoadResult) << (*OwnerLoadResultError);
	ASSERT_NE(LoadedOwner->ExternalReference.Get(), nullptr);
	EXPECT_EQ(LoadedOwner->ExternalReference->GetObjectPath(),
		"/TestAssets/MultiTopLevelLoad.Secondary:DefaultChild");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(PackagePath));

	Durin::DPackage* LoadedPackage = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadPackage(PackagePath, nullptr, &LoadedValueError);
		LoadedPackage = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(LoadedPackage, nullptr);
	ASSERT_EQ(LoadedPackage->GetTopLevelAssets().size(), 2u);
	Durin::FTopLevelAssetPath SecondaryAssetPath;
	ASSERT_TRUE(Durin::FTopLevelAssetPath::TryCreate(
		PackagePath, "Secondary", SecondaryAssetPath));
	const Durin::FSoftObjectPath SecondaryObjectPath(SecondaryAssetPath);
	DPackageAssetForTest* LoadedSecondary = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(SecondaryObjectPath, nullptr, &LoadedValueError);
		LoadedSecondary = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(LoadedSecondary, nullptr);
	EXPECT_EQ(LoadedSecondary->Value, 29);
	EXPECT_EQ(LoadedSecondary->GetFName(), Durin::FName("Secondary"));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(PackagePath));
	ASSERT_TRUE(DeleteAssetClosureForTest({OwnerPath, PackagePath}));
}

TEST(FPackageAssetTests, EditorOnlyInnerObjectPersistsInspectsAndPrunesForCook)
{
	InitializeAssetTests();
	Durin::TStrongObjectPtr<DImportMetadataOwnerForTest> LoadedOwnerRoot;
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/EditorOnlyInnerObject", Path));
	DImportMetadataOwnerForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Owner));
	auto* ImportData = Durin::NewObject<DReplayImportMetadataForTest>(
		Owner, "AssetImportData");
	ImportData->SchemaVersion = 7;
	ImportData->SourcePath = "/TestSources/EditorOnlyInnerObject.png";
	ImportData->Translator = "Tests.EditorOnlyTranslator";
	ImportData->Fingerprint = 0x123456789abcdef0ull;
	Owner->AssetImportData = ImportData;
	Owner->RuntimeValue = 91;
	const std::string ExpectedObjectPath = ImportData->GetObjectPath();

	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	const Durin::FPackageCatalogEntry Data = Durin::FindPackageExact(Path);
	ASSERT_TRUE(Data);
	const uint64 ConstructionCountBeforeInspection =
		GImportMetadataConstructionCount;
	Durin::FAssetPackageInspection AuthoredInspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(
		Data->PhysicalPath, AuthoredInspection));
	EXPECT_EQ(GImportMetadataConstructionCount, ConstructionCountBeforeInspection);
	ASSERT_EQ(AuthoredInspection.Objects.size(), 2u);
	const auto* ReferenceField = AuthoredInspection.FindField("AssetImportData");
	ASSERT_NE(ReferenceField, nullptr);
	Durin::FAssetPackageObjectReference Reference;
	ASSERT_TRUE(ReferenceField->TryReadObjectReference(Reference));
	ASSERT_EQ(Reference.Kind,
		Durin::EAssetPackageObjectReferenceKind::Internal);
	const auto* InspectedImportData = AuthoredInspection.FindObject(Reference.ObjectId);
	ASSERT_NE(InspectedImportData, nullptr);
	EXPECT_EQ(InspectedImportData->OuterId, 1u);
	EXPECT_EQ(InspectedImportData->ClassName,
		"Tests::DReplayImportMetadataForTest");
	EXPECT_EQ(InspectedImportData->ObjectPath,
		"EditorOnlyInnerObject/AssetImportData");
	const auto* InspectedSource = InspectedImportData->FindField("SourcePath");
	ASSERT_NE(InspectedSource, nullptr);
	std::string SourcePath;
	ASSERT_TRUE(InspectedSource->TryReadString(SourcePath));
	EXPECT_EQ(SourcePath, ImportData->SourcePath);

	LoadedOwnerRoot.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	DImportMetadataOwnerForTest* LoadedOwner = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DImportMetadataOwnerForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		LoadedOwner = LoadedValue;
		LoadedOwnerRoot = LoadedOwner;
		ASSERT_TRUE(LoadedValue);
	}
	auto* LoadedImportData = Durin::Cast<DReplayImportMetadataForTest>(
		LoadedOwner->AssetImportData.Get());
	ASSERT_NE(LoadedImportData, nullptr);
	EXPECT_EQ(LoadedImportData->GetOuter(), LoadedOwner);
	EXPECT_EQ(LoadedImportData->GetObjectPath(), ExpectedObjectPath);
	EXPECT_EQ(LoadedImportData->SchemaVersion, 7u);
	EXPECT_EQ(LoadedImportData->SourcePath,
		"/TestSources/EditorOnlyInnerObject.png");
	EXPECT_EQ(LoadedImportData->Translator, "Tests.EditorOnlyTranslator");
	EXPECT_EQ(LoadedImportData->Fingerprint, 0x123456789abcdef0ull);

	Durin::FCookPackagePreparationOptions CookOptions;
	CookOptions.TargetPlatform = Durin::ECookTargetPlatform::Win64;
	CookOptions.TargetProfile = Durin::ECookTargetProfile::Game;
	Durin::FByteBuffer CookedBytes;
	ASSERT_TRUE(Durin::SerializeCookedPackageBytes(
		LoadedOwner->GetPackage(), CookedBytes, CookOptions));
	const auto CookedFile = std::filesystem::path(Data->PhysicalPath);
	WriteTestBytes(CookedFile, CookedBytes);
	Durin::FAssetPackageInspection CookedInspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(
		CookedFile.generic_string(), CookedInspection));
	ASSERT_EQ(CookedInspection.Objects.size(), 1u);
	EXPECT_EQ(CookedInspection.FindField("AssetImportData"), nullptr);
	EXPECT_NE(CookedInspection.FindField("RuntimeValue"), nullptr);
	const auto ContainsText = [&](std::string_view Text) {
		const auto Bytes = std::as_bytes(std::span{Text.data(), Text.size()});
		return std::search(CookedBytes.begin(), CookedBytes.end(),
			Bytes.begin(), Bytes.end()) != CookedBytes.end();
	};
	EXPECT_FALSE(ContainsText("DReplayImportMetadataForTest"));
	EXPECT_FALSE(ContainsText("Tests.EditorOnlyTranslator"));
	EXPECT_FALSE(ContainsText("/TestSources/EditorOnlyInnerObject.png"));
	EXPECT_FALSE(ContainsText("SchemaVersion"));

	Durin::TWeakObjectPtr<DImportMetadataForTest> WeakImportData = LoadedImportData;
	LoadedOwner->AssetImportData = nullptr;
	LoadedImportData = nullptr;
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(WeakImportData.IsValid());
	EXPECT_NE(LoadedOwner, nullptr);
	EXPECT_EQ(LoadedOwner->RuntimeValue, 91u);
	EXPECT_TRUE(Durin::GDObjectArray.GetObjectsWithOuter(
		LoadedOwner, Durin::EObjectQueryScope::LiveOnly).empty());
	LoadedOwnerRoot.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST(FPackageAssetTests, LoadedGraphValidationSeesChildValuesAndRejectsBeforePostLoad)
{
	std::optional<Durin::UnifiedError::FError> ResultError;
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/GraphValidation", Path));
	DImportMetadataOwnerForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Owner));
	auto* Child = NewObject<DImportMetadataForTest>(Owner, "Child");
	Child->SchemaVersion = 7;
	Owner->RuntimeValue = 7;
	Owner->Graph = {Child};
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	struct FValidationScope
	{
		FValidationScope() { DImportMetadataOwnerForTest::bValidateGraphForTest = true; }
		~FValidationScope() { DImportMetadataOwnerForTest::bValidateGraphForTest = false; }
	} Scope;
	DImportMetadataOwnerForTest::GraphValidationCount = 0;
	DImportMetadataOwnerForTest::GraphPostLoadCount = 0;
	Owner = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DImportMetadataOwnerForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Owner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(DImportMetadataOwnerForTest::GraphValidationCount, 1u);
	EXPECT_EQ(DImportMetadataOwnerForTest::GraphPostLoadCount, 1u);
	EXPECT_FALSE(DImportMetadataOwnerForTest::bLastValidationPrivate);
	ASSERT_EQ(Owner->Graph[0]->SchemaVersion, 7u);
	DImportMetadataOwnerForTest::GraphPostLoadCount = 0;
	auto* ValidCopy = DuplicateObject(Owner, Durin::GetTransientPackage(), "ValidGraphCopy").value();
	ASSERT_NE(ValidCopy, nullptr);
	EXPECT_EQ(DImportMetadataOwnerForTest::GraphPostLoadCount, 1u);
	MarkObjectHierarchyAsGarbage(ValidCopy);
	Owner->Graph[0]->SchemaVersion = 8;
	DImportMetadataOwnerForTest::GraphPostLoadCount = 0;
	const auto InvalidCopy = DuplicateObject(Owner, Durin::GetTransientPackage(), "InvalidGraphCopy");
	EXPECT_FALSE(InvalidCopy);
	EXPECT_FALSE(InvalidCopy.has_value());
	EXPECT_EQ(InvalidCopy.error().Code, EObjectGraphError::Validation);

	EXPECT_EQ(DImportMetadataOwnerForTest::GraphPostLoadCount, 0u);
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	DImportMetadataOwnerForTest::GraphPostLoadCount = 0;
	Owner = nullptr;
	const auto Result = LoadObject<DImportMetadataOwnerForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &ResultError);
	Owner = Result;
	EXPECT_FALSE(Result);
	EXPECT_FALSE(Result);

	EXPECT_EQ(Owner, nullptr);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	EXPECT_EQ(DImportMetadataOwnerForTest::GraphPostLoadCount, 0u);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPackageAssetTests, PreparedBatchPreloadRoutesCyclesAndPreservesOutputOnFailure)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	std::array<FPackageGraphSource, 2> Sources;
	std::array<DPackageAssetForTest*, 2> Live{};
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/PreloadBatch{}", Index), Sources[Index].PackagePath));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Sources[Index].PackagePath, Live[Index]));
		Live[Index]->Value = static_cast<int32>(100 + Index);
	}
	Live[0]->ExternalReference = Live[1];
	Live[1]->ExternalReference = Live[0];
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(SavePackage(Live[Index]->GetPackage()));
		const auto File = Testing::GetTestWorkDirectory() / "Assets" / std::format("PreloadBatch{}.dasset", Index);
		auto Storage = FPreparedPackageResource::Read(Sources[Index].PackagePath, File, 1024 * 1024);
		ASSERT_TRUE(Storage);
		Sources[Index].Storage = std::move(*Storage);
	}
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	struct FReset { ~FReset() { GAuthoredLoadProbe = {}; } } Reset;
	uint32 FailureMode = 0;
	uint32 Reads = 0;
	const auto PostLoads = GPackageAssetPostLoadCount;
	GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
		++Reads;
		EXPECT_TRUE(Object.GetPackage()->IsGraphPrivate());
		auto* Peer = static_cast<DPackageAssetForTest&>(Object).ExternalReference.Get();
		ASSERT_NE(Peer, nullptr);
		Ar.Preload(Peer);
		Ar.Preload(Peer);
		if (Object.GetPackage()->GetPackagePathIdentity() == Sources[1].PackagePath)
		{
			if (FailureMode == 1) Ar.Fail(EArchiveFailureCode::InvalidData, "Rejected private preloaded peer.");
			if (FailureMode == 2) throw std::runtime_error("private preload exception");
		}
	};
	ASSERT_TRUE(PreparePackageGraphs(Sources, Options, Graphs));
	EXPECT_EQ(Reads, 2u);
	ASSERT_EQ(Graphs.size(), 2u);
	const auto* Previous = Graphs[0].GetPackage();
	for (FailureMode = 1; FailureMode <= 2; ++FailureMode)
	{
		Reads = 0;
		const auto Failed = PreparePackageGraphs(Sources, Options, Graphs);
		ASSERT_FALSE(Failed);
		ASSERT_TRUE(Failed.Cause);
		EXPECT_NE(Failed.Cause->ToString().find(FailureMode == 1 ? "Rejected private preloaded peer." : "private preload exception"), std::string::npos);
		EXPECT_EQ(Graphs[0].GetPackage(), Previous);
		EXPECT_EQ(Reads, 2u);
	}
	EXPECT_EQ(GPackageAssetPostLoadCount, PostLoads);
	EXPECT_EQ(FindResidentPackage(Sources[0].PackagePath), Live[0]->GetPackage());
	EXPECT_EQ(Live[0]->Value, 100);
	FailureMode = 0;
	ASSERT_TRUE(PreparePackageGraphs(Sources, Options, Graphs));
}

TEST(FPackageAssetTests, PreparedGraphValidationWaitsForBatchValuesAndPreservesOutputOnFailure)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	std::array<FPackageGraphSource, 2> Sources;
	std::array<DImportMetadataOwnerForTest*, 2> Live{};
	for (size_t Index = 0; Index < Sources.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/ValidateBatch{}", Index), Sources[Index].PackagePath));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Sources[Index].PackagePath, Live[Index]));
		Live[Index]->RuntimeValue = 17;
	}
	auto* Child = NewObject<DImportMetadataForTest>(Live[1], "Child");
	Child->SchemaVersion = 17;
	Live[0]->Graph = {Child};
	Live[1]->Graph = {Child};
	for (size_t Reverse = Sources.size(); Reverse > 0; --Reverse)
	{
		const size_t Index = Reverse - 1;
		ASSERT_TRUE(SavePackage(Live[Index]->GetPackage()));
		const auto File = Testing::GetTestWorkDirectory() / "Assets" / std::format("ValidateBatch{}.dasset", Index);
		{
			auto ValueResult = FPreparedPackageResource::Read(Sources[Index].PackagePath, File, 1024 * 1024);
			ASSERT_TRUE(ValueResult);
			Sources[Index].Storage = std::move(*ValueResult);
		}
	}
	Child->SchemaVersion = 99;
	struct FValidationScope
	{
		FValidationScope() { DImportMetadataOwnerForTest::bValidateGraphForTest = true; }
		~FValidationScope() { DImportMetadataOwnerForTest::bValidateGraphForTest = false; }
	} Scope;
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DImportMetadataOwnerForTest::StaticClass(), DImportMetadataForTest::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	DImportMetadataOwnerForTest::GraphValidationCount = 0;
	DImportMetadataOwnerForTest::GraphPostLoadCount = 0;
	ASSERT_TRUE(PreparePackageGraphs(Sources, Options, Graphs));
	ASSERT_EQ(Graphs.size(), 2u);
	EXPECT_EQ(DImportMetadataOwnerForTest::GraphValidationCount, 2u);
	EXPECT_TRUE(DImportMetadataOwnerForTest::bLastValidationPrivate);
	EXPECT_EQ(DImportMetadataOwnerForTest::GraphPostLoadCount, 0u);
	const auto* Previous = Graphs[0].GetPackage();
	// Preserve the admitted source with a bad owner value, then restore the live value.
	Live[0]->RuntimeValue = 18;
	ASSERT_TRUE(SavePackage(Live[0]->GetPackage()));
	{
		auto ValueResult = FPreparedPackageResource::Read(Sources[0].PackagePath, Testing::GetTestWorkDirectory() / "Assets" / "ValidateBatch0.dasset", 1024 * 1024);
		ASSERT_TRUE(ValueResult);
		Sources[0].Storage = std::move(*ValueResult);
	}
	Live[0]->RuntimeValue = 17;
	const auto Result = PreparePackageGraphs(Sources, Options, Graphs);
	EXPECT_EQ(Result.Status, EPackageGraphPrepareStatus::InvalidClosure);
	EXPECT_EQ(Result.Reason, EPackageGraphPrepareReason::GraphValidation);
	ASSERT_TRUE(Result.Cause);
	EXPECT_TRUE(Result.Cause->Is(AssetLoadErrors::InvalidObjectGraph));
	EXPECT_EQ(FormatPackageGraphPrepareError(Result), Result.Cause->ToString());

	ASSERT_EQ(Graphs.size(), 2u);
	EXPECT_EQ(Graphs[0].GetPackage(), Previous);
	EXPECT_EQ(Child->SchemaVersion, 99u);
	EXPECT_EQ(FindResidentPackage(Sources[0].PackagePath), Live[0]->GetPackage());
	Graphs.clear();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Sources[0].PackagePath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Sources[1].PackagePath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPackageAssetTests, PolymorphicEditorGraphDuplicatesAppliesAndStripsDescendants)
{
	using namespace Durin;
	InitializeAssetTests();
	Durin::TStrongObjectPtr<DImportMetadataOwnerForTest> LoadedOwnerRoot;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PolymorphicEditorGraph", Path));
	DImportMetadataOwnerForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Owner));
	auto* Base = NewObject<DImportMetadataForTest>(Owner, "Base");
	auto* Derived = NewObject<DReplayImportMetadataForTest>(Owner, "Derived");
	Derived->Translator = "Graph.DerivedPayload";
	Derived->Fingerprint = 42;
	NewObject<DImportMetadataForTest>(Derived, "Nested");
	Owner->Graph = {Base, Derived};
	Owner->RuntimeValue = 91;
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	LoadedOwnerRoot.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DImportMetadataOwnerForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Owner = LoadedValue;
		LoadedOwnerRoot = Owner;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_EQ(Owner->Graph.size(), 2u);
	EXPECT_EQ(Owner->Graph[0]->SchemaVersion, 1u);
	Derived = Cast<DReplayImportMetadataForTest>(Owner->Graph[1].Get());
	ASSERT_NE(Derived, nullptr);
	EXPECT_EQ(Derived->Translator, "Graph.DerivedPayload");
	EXPECT_EQ(Derived->Fingerprint, 42u);
	EXPECT_EQ(Derived->GetOuter(), Owner);
	EXPECT_EQ(GDObjectArray.GetObjectsWithOuter(Derived, EObjectQueryScope::LiveOnly).size(), 1u);

	auto* Working = DuplicateObject(Owner, Durin::GetTransientPackage(), "WorkingGraph").value();
	ASSERT_NE(Working, nullptr);
	ASSERT_EQ(Working->Graph.size(), 2u);
	auto* WorkingDerived = Cast<DReplayImportMetadataForTest>(Working->Graph[1].Get());
	ASSERT_NE(WorkingDerived, nullptr);
	EXPECT_NE(WorkingDerived, Derived);
	EXPECT_EQ(WorkingDerived->GetOuter(), Working);
	WorkingDerived->Fingerprint = 99;
	EXPECT_EQ(Derived->Fingerprint, 42u);
	// Retain the old graph under a separate Outer while building independent replacements.
	TStrongObjectPtr<DObject> Retired(NewObject<DObject>());
	for (const auto& Expression : Owner->Graph)
	{
		Expression->SetOuterPrivate(Retired.Get());
		ASSERT_EQ(Expression->GetOuter(), Retired.Get());
	}
	std::vector<TObjectPtr<DImportMetadataForTest>> Candidate;
	for (const auto& Expression : Working->Graph)
	{
		auto* Copy = DuplicateObject(Expression.Get(), Owner, Expression->GetFName()).value();
		ASSERT_NE(Copy, nullptr);
		EXPECT_NE(Copy, Owner->Graph[Candidate.size()].Get());
		Candidate.emplace_back(Copy);
	}
	Owner->Graph = std::move(Candidate);
	MarkObjectHierarchyAsGarbage(Retired.Get());
	MarkObjectHierarchyAsGarbage(Working);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(Owner->Graph.size(), 2u);
	EXPECT_EQ(Cast<DReplayImportMetadataForTest>(Owner->Graph[1].Get())->Fingerprint, 99u);
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));

	FCookPackagePreparationOptions Options;
	Options.TargetPlatform = ECookTargetPlatform::Win64;
	Options.TargetProfile = ECookTargetProfile::Game;
	FByteBuffer Bytes;
	ASSERT_TRUE(SerializeCookedPackageBytes(Owner->GetPackage(), Bytes, Options));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	ASSERT_EQ(Linker.Exports.size(), 1u);
	EXPECT_TRUE(std::ranges::none_of(Linker.Exports.front().Properties, [&](const auto& Property) {
		return Property.FieldName == "Graph";
	}));
	LoadedOwnerRoot.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(DeleteAssetClosureForTest({Path}));
}

TEST(FPackageAssetTests, DetachedEditorGraphChildIsExcludedBeforeCollectionAndRestorable)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DetachedEditorGraph", Path));
	DImportMetadataOwnerForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Owner));
	Owner->SetFlags(Durin::EObjectFlags::Standalone);
	auto* Child = NewObject<DReplayImportMetadataForTest>(Owner, "Expression");
	Child->Fingerprint = 123;
	Owner->Graph = {Child};
	// History must retain the detached object; clearing a collection alone does not
	// remove a structural Outer descendant from authored package discovery.
	auto* History = NewObject<DImportMetadataOwnerForTest>();
	AddToRoot(History);
	History->Graph = {Child};
	const auto InspectCount = [&](size_t Expected) {
		FByteBuffer Bytes;
		ASSERT_TRUE(SerializeAssetPackageBytes(Owner->GetPackage(), Bytes));
		ObjectPackage::FLinkerTables Linker;
		ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
		EXPECT_EQ(Linker.Exports.size(), Expected);
	};
	Owner->Graph.clear();
	InspectCount(2);
	Child->SetOuterPrivate(History);
	InspectCount(1);
	TWeakObjectPtr<DReplayImportMetadataForTest> Weak = Child;
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Weak.IsValid());
	EXPECT_EQ(Child->Fingerprint, 123u);
	// Undo reparents the exact identity; redo detaches it again.
	Child->SetOuterPrivate(Owner);
	Owner->Graph = {Child};
	InspectCount(2);
	Owner->Graph.clear();
	Child->SetOuterPrivate(History);
	InspectCount(1);
	History->Graph.clear();
	RemoveFromRoot(History);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(Weak.IsValid());
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(DeleteAssetClosureForTest({Path}));
}

TEST(FPackageAssetTests, CoreRegisteredPackageIsResidentWithoutAssetLayerAdoption)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/CoreRegisteredPackage", Path));
	Durin::DPackage* Package = Durin::CreatePackage(Path);
	ASSERT_NE(Package, nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(Path), Package);
	EXPECT_FALSE(Package->IsNewlyCreated());
	ASSERT_TRUE(Durin::UnloadPackage(
		Package, Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_EQ(Durin::FindPackage(Path.GetView()), nullptr);
}

TEST(FPackageAssetTests, SoftObjectGetAndLoadSynchronousPreserveAuthoredPath)
{
	std::optional<Durin::UnifiedError::FError> DraftLoadResultError;
	InitializeAssetTests();
	Durin::FPackagePath Path, AliasPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftObjectTarget", Path));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftObjectAlias", AliasPath));

	const uint64 CatalogRevisionBeforeDraft =
		Durin::GetAssetCatalogRevision();
	DPackageAssetForTest* Created = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Created));
	Durin::TStrongObjectPtr<DPackageAssetForTest> CreatedOwner(Created);
	EXPECT_EQ(Durin::GetAssetCatalogRevision(), CatalogRevisionBeforeDraft);
	EXPECT_FALSE(Durin::FindPackageExact(Path));
	EXPECT_EQ(Durin::FindResidentPackage(Path), Created->GetPackage());
	EXPECT_TRUE(Created->GetPackage()->IsNewlyCreated());
	DPackageAssetForTest* DraftLoad = nullptr;
	const auto DraftLoadResult =
		Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &DraftLoadResultError);
		DraftLoad = DraftLoadResult;
	EXPECT_TRUE(DraftLoadResult);
	EXPECT_EQ(DraftLoad, Created);
	EXPECT_EQ(Durin::FindResidentPackage(Path), Created->GetPackage());
	Durin::TSoftObjectPtr<DPackageAssetForTest> UnpublishedReference(MakeFormerMainObjectPath(Path));
	EXPECT_EQ(UnpublishedReference.Get(), Created);
	ASSERT_TRUE(Durin::SavePackage(Created->GetPackage()));
	EXPECT_EQ(Durin::FindResidentPackage(Path), Created->GetPackage());
	EXPECT_FALSE(Created->GetPackage()->IsNewlyCreated());
	EXPECT_TRUE(Durin::FindPackageExact(Path));
	EXPECT_GT(Durin::GetAssetCatalogRevision(), CatalogRevisionBeforeDraft);
	Durin::DAssetRedirector* Redirector = nullptr;
	ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(AliasPath, Path, Redirector));
	ASSERT_TRUE(Durin::SavePackage(Redirector->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(AliasPath));

	Durin::TSoftObjectPtr<DPackageAssetForTest> Reference(MakeFormerMainObjectPath(AliasPath));
	EXPECT_EQ(Reference.Get(), Created);
	EXPECT_EQ(Reference.LoadSynchronous(), Created);
	for (const auto& FencedPath : {Path, AliasPath})
	{
		Durin::FenceAssetRegistryProjection(std::span{&FencedPath, 1});
		EXPECT_EQ(Reference.Get(), nullptr);
		Durin::ClearAssetRegistryProjectionFence(std::span{&FencedPath, 1});
		EXPECT_EQ(Reference.Get(), Created);
	}
	EXPECT_EQ(Reference.ToSoftObjectPath().GetPackagePath(), AliasPath);
	EXPECT_EQ(Durin::FindResidentPackage(AliasPath), nullptr);
	Durin::FSoftObjectPath AliasChildPath;
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate(std::format(
		"{}.{}:DefaultChild", AliasPath.ToString(), AliasPath.GetPackageName()),
		AliasChildPath));
	Durin::TSoftObjectPtr<Durin::DObject> ChildReference(AliasChildPath);
	EXPECT_EQ(ChildReference.ToSoftObjectPath(), AliasChildPath);
	EXPECT_EQ(ChildReference.Get(), Created->DefaultChild.Get());

	CreatedOwner.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	EXPECT_EQ(Reference.Get(), nullptr);
	EXPECT_EQ(ChildReference.Get(), nullptr);
	EXPECT_EQ(Reference.ToSoftObjectPath().GetPackagePath(), AliasPath);
	EXPECT_TRUE(Reference.IsPending());
	Durin::DObject* LoadedChild = nullptr;
	{
		LoadedChild = ChildReference.LoadSynchronous();
		ASSERT_NE(LoadedChild, nullptr);
	}
	ASSERT_NE(LoadedChild, nullptr);
	EXPECT_EQ(LoadedChild->GetFName(), Durin::FName("DefaultChild"));
	EXPECT_EQ(ChildReference.ToSoftObjectPath(), AliasChildPath);

	DPackageAssetForTest* Loaded = nullptr;
	{
		Loaded = Reference.LoadSynchronous();
		ASSERT_NE(Loaded, nullptr);
	}
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Reference.Get(), Loaded);
	EXPECT_EQ(Reference.ToSoftObjectPath().GetPackagePath(), AliasPath);
	EXPECT_EQ(Loaded->GetPackage()->GetPackagePath(), Path.ToString());
	Durin::FPackagePath OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/SoftRedirectOwner", OwnerPath
	));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(AliasPath);
	DPackageAssetForTest* CachedForOwner = nullptr;
	{
		CachedForOwner = Owner->Direct.LoadSynchronous();
		ASSERT_NE(CachedForOwner, nullptr);
	}
	EXPECT_EQ(CachedForOwner, Loaded);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));

	Durin::TSoftObjectPtr<DCodecSourceAsset> WrongType(MakeFormerMainObjectPath(AliasPath));
	EXPECT_EQ(WrongType.Get(), nullptr);
	EXPECT_EQ(WrongType.LoadSynchronous(), nullptr);
	EXPECT_EQ(WrongType.ToSoftObjectPath().GetPackagePath(), AliasPath);

	CreatedOwner.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	EXPECT_TRUE(WrongType.IsPending());
	EXPECT_EQ(Reference.Get(), nullptr);
	{
		Loaded = Reference.LoadSynchronous();
		ASSERT_NE(Loaded, nullptr);
	}
	EXPECT_EQ(Reference.Get(), Loaded);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	Owner = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), nullptr, &LoadedValueError);
		Owner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Owner, nullptr);
	EXPECT_EQ(Owner->Direct.ToSoftObjectPath().GetPackagePath(), AliasPath);
	EXPECT_FALSE(Owner->Direct.IsValid());
	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(OwnerPath));
	ASSERT_TRUE(DeleteAssetClosureForTest({AliasPath, Path}));
}

TEST(FPackageAssetTests, ResidentUnloadRequiresExplicitUnsavedDiscard)
{
	InitializeAssetTests();
	Durin::FPackagePath NewlyCreatedPath;
	Durin::FPackagePath PublishedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/ResidentNewlyCreated", NewlyCreatedPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/ResidentPublished", PublishedPath));

	DPackageAssetForTest* NewlyCreated = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(NewlyCreatedPath, NewlyCreated));
	EXPECT_FALSE(Durin::UnloadPackage(NewlyCreatedPath));
	NewlyCreated->GetPackage()->ClearDirty();
	EXPECT_FALSE(Durin::UnloadPackage(NewlyCreatedPath));
	EXPECT_EQ(
		Durin::FindResidentPackage(NewlyCreatedPath),
		NewlyCreated->GetPackage());
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(
		NewlyCreatedPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_EQ(Durin::FindResidentPackage(NewlyCreatedPath), nullptr);
	EXPECT_FALSE(Durin::FindPackageExact(NewlyCreatedPath));

	DPackageAssetForTest* Published = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(PublishedPath, Published));
	Published->Value = 17;
	ASSERT_TRUE(Durin::SavePackage(Published->GetPackage()));
	Published->Value = 29;
	Published->MarkPackageDirty();
	EXPECT_FALSE(Durin::UnloadPackage(PublishedPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(
		PublishedPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Durin::FindPackageExact(PublishedPath));

	Published = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(PublishedPath), nullptr, &LoadedValueError);
		Published = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Published, nullptr);
	EXPECT_EQ(Published->Value, 17);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(PublishedPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(PublishedPath));
}

TEST(FPackageAssetTests, SoftObjectNullAndMissingPathsReturnNullWithoutChangingIdentity)
{
	InitializeAssetTests();
	Durin::TSoftObjectPtr<DPackageAssetForTest> NullReference;
	EXPECT_TRUE(NullReference.IsNull());
	EXPECT_FALSE(NullReference.IsPending());
	EXPECT_FALSE(NullReference.IsValid());
	EXPECT_EQ(NullReference.Get(), nullptr);
	EXPECT_EQ(NullReference.LoadSynchronous(), nullptr);
	Durin::FSoftObjectPath MissingPath;
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/TestAssets/MissingSoftObject.MissingSoftObject", MissingPath));
	Durin::TSoftObjectPtr<DPackageAssetForTest> MissingReference(MissingPath);
	EXPECT_TRUE(MissingReference.IsPending());
	EXPECT_EQ(MissingReference.Get(), nullptr);
	EXPECT_EQ(MissingReference.LoadSynchronous(), nullptr);
	EXPECT_EQ(MissingReference.ToSoftObjectPath(), MissingPath);
	EXPECT_TRUE(MissingReference.IsPending());
}

TEST(FPackageAssetTests, SoftArchiveUsesBoundedPathOnlyPayloadsTransactionally)
{
	InitializeAssetTests();
	Durin::FPackagePath OwnerPath;
	Durin::FPackagePath TargetPath;
	Durin::FPackagePath SentinelPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftArchiveOwner", OwnerPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftArchiveTarget", TargetPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftArchiveSentinel", SentinelPath));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(TargetPath);
	auto* Property = static_cast<Durin::FSoftObjectProperty*>(
		DSoftPackageAssetForTest::StaticClass()->FindPropertyByName(
			Durin::FName("Direct"), Durin::EPropertyScope::DeclaredOnly
		)
	);
	ASSERT_NE(Property, nullptr);

	Durin::FByteBuffer Bytes;
	Durin::FMemoryWriter Writer(Bytes);
	Durin::SerializeReflectedPropertyValue(Writer, *Property, Owner);
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
	ASSERT_EQ(Bytes.front(), std::byte{1});
	Owner->Direct = MakeFormerMainObjectPath(SentinelPath);
	Durin::FMemoryReader Reader(Bytes);
	Durin::SerializeReflectedPropertyValue(Reader, *Property, Owner);
	ASSERT_FALSE(Reader.IsError()) << Reader.GetError();
	EXPECT_EQ(Owner->Direct.ToSoftObjectPath().GetPackagePath(), TargetPath);
	EXPECT_FALSE(Owner->Direct.IsValid());

	Durin::FByteBuffer OversizedBytes;
	Durin::FMemoryWriter OversizedWriter(OversizedBytes);
	uint8 ReferenceKind = 1;
	uint64 OversizedPathSize = 1024 * 1024 + 1;
	OversizedWriter << ReferenceKind << OversizedPathSize;
	Owner->Direct = MakeFormerMainObjectPath(SentinelPath);
	Durin::FMemoryReader OversizedReader(OversizedBytes);
	Durin::SerializeReflectedPropertyValue(OversizedReader, *Property, Owner);
	ASSERT_TRUE(OversizedReader.IsError());
	EXPECT_NE(OversizedReader.GetError().find("1 MiB"), std::string_view::npos);
	EXPECT_EQ(Owner->Direct.ToSoftObjectPath().GetPackagePath(), SentinelPath);
	OversizedReader.SetError("must remain sticky");
	EXPECT_NE(OversizedReader.GetError().find("1 MiB"), std::string_view::npos);

	Durin::FByteBuffer NullBytes{std::byte{0}};
	Durin::FMemoryReader NullReader(NullBytes);
	Durin::SerializeReflectedPropertyValue(NullReader, *Property, Owner);
	ASSERT_FALSE(NullReader.IsError());
	EXPECT_TRUE(Owner->Direct.IsNull());
}

TEST(FPackageAssetTests, DastSoftFieldsRoundTripWithoutHardDependenciesOrTargetLoads)
{
	InitializeAssetTests();
	Durin::FPackagePath OwnerPath;
	Durin::FPackagePath TargetPath;
	Durin::FPackagePath MissingPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftStage3Owner", OwnerPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftStage3Target", TargetPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftStage3Missing", MissingPath));

	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Durin::TStrongObjectPtr<DSoftPackageAssetForTest> OwnerRoot(Owner);
	ASSERT_TRUE(Owner->Direct.TrySetObject(Target));
	Owner->Fixed[0] = MakeFormerMainObjectPath(MissingPath);
	Owner->Array = {
		DSoftPackageAssetForTest::FSoftReference(MakeFormerMainObjectPath(TargetPath)),
		DSoftPackageAssetForTest::FSoftReference(MakeFormerMainObjectPath(MissingPath))
	};
	Owner->Map.emplace(
		"hero", DSoftPackageAssetForTest::FSoftReference(MakeFormerMainObjectPath(TargetPath))
	);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));

	const Durin::FPackageCatalogEntry OwnerData =
		Durin::FindPackageExact(OwnerPath);
	ASSERT_NE(OwnerData, nullptr);
	EXPECT_TRUE(OwnerData->Dependencies.empty());
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(
		OwnerData->PhysicalPath, Inspection
	));
	const Durin::FAssetPackageField* DirectField =
		Inspection.FindField("Direct");
	ASSERT_NE(DirectField, nullptr);
	EXPECT_EQ(
		DirectField->TypeSignature,
		"SoftObject:Tests::DPackageAssetForTest:v1"
	);
	const Durin::FReflectionSchemaCatalog Catalog =
		Durin::FReflectionSchemaCatalog::Capture();
	const auto* CatalogClass = Catalog.FindClass("Tests::DSoftPackageAssetForTest");
	ASSERT_NE(CatalogClass, nullptr);
	const auto* CatalogField = Catalog.FindField(
		*CatalogClass, "Tests::DSoftPackageAssetForTest", "Direct"
	);
	ASSERT_NE(CatalogField, nullptr);
	EXPECT_EQ(CatalogField->TypeSignature, DirectField->TypeSignature);
	ASSERT_GE(DirectField->Payload.size(), 1u + sizeof(uint64));
	EXPECT_EQ(DirectField->Payload.front(), std::byte{1});
	const Durin::FAssetPackageField* FixedField =
		Inspection.FindField("Fixed");
	ASSERT_NE(FixedField, nullptr);
	const size_t FirstFixedValueBytes =
		1 + sizeof(uint64) + MakeFormerMainObjectPath(MissingPath).ToString().size();
	ASSERT_EQ(FixedField->Payload.size(), FirstFixedValueBytes + 1);
	EXPECT_EQ(FixedField->Payload[FirstFixedValueBytes], std::byte{0});

	std::vector<Durin::FAssetReferenceEdge> Extracted;
	ASSERT_TRUE(Durin::ExtractAssetReferences(
		OwnerPath, Inspection, Extracted
	));
	ASSERT_EQ(Extracted.size(), 5u);
	EXPECT_EQ(std::ranges::count(Extracted, MakeFormerMainObjectPath(TargetPath),
		&Durin::FAssetReferenceEdge::TargetPath), 3);
	EXPECT_EQ(std::ranges::count(Extracted, MakeFormerMainObjectPath(MissingPath),
		&Durin::FAssetReferenceEdge::TargetPath), 2);
	EXPECT_TRUE(std::ranges::any_of(Extracted, [](const auto& Reference) {
		return Reference.DisplayRoute == "Fixed[fixed:0]"
			   && Reference.Route.size() == 1
			   && Reference.Route.front().Kind
					  == Durin::EAssetReferenceRouteKind::FixedArray;
	}));
	EXPECT_TRUE(std::ranges::any_of(Extracted, [](const auto& Reference) {
		return Reference.DisplayRoute.starts_with("Map[key:")
			   && Reference.Route.size() == 1
			   && Reference.Route.front().Kind
					  == Durin::EAssetReferenceRouteKind::MapValue;
	}));

	auto Referencers = Durin::CaptureAssetReferenceIndex().FindReferencers(TargetPath);
	ASSERT_EQ(Referencers.size(), 1u);
	EXPECT_EQ(Referencers.front().SourcePackage, OwnerPath);
	auto Targets = Durin::CaptureAssetReferenceIndex().FindTargets(OwnerPath);
	ASSERT_EQ(Targets.size(), 2u);
	EXPECT_EQ(Targets[0], MissingPath);
	EXPECT_EQ(Targets[1], TargetPath);

	// The loaded owner and a populated weak cache do not block target unload.
	Durin::FByteBuffer CachedBytes;
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(
		Owner->GetPackage(), CachedBytes
	));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetPath));
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), nullptr);
	Durin::FByteBuffer UnloadedBytes;
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(
		Owner->GetPackage(), UnloadedBytes
	));
	EXPECT_EQ(UnloadedBytes, CachedBytes);
	OwnerRoot.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	DSoftPackageAssetForTest* LoadedOwner = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), nullptr, &LoadedValueError);
		LoadedOwner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(LoadedOwner, nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), nullptr);
	EXPECT_EQ(LoadedOwner->Direct.ToSoftObjectPath().GetPackagePath(), TargetPath);
	EXPECT_EQ(LoadedOwner->Fixed[0].ToSoftObjectPath().GetPackagePath(), MissingPath);
	EXPECT_EQ(LoadedOwner->Array[1].ToSoftObjectPath().GetPackagePath(), MissingPath);
	EXPECT_EQ(LoadedOwner->Map.at("hero").ToSoftObjectPath().GetPackagePath(), TargetPath);
	EXPECT_FALSE(LoadedOwner->Direct.IsValid());
	DPackageAssetForTest* Missing = LoadedOwner->Fixed[0].LoadSynchronous();
	EXPECT_EQ(Missing, nullptr);
}

TEST(FPackageAssetTests, SoftInspectionRejectsMalformedPayloadsAndPreservesUnknownFields)
{
	InitializeAssetTests();
	Durin::FPackagePath OwnerPath;
	Durin::FPackagePath TargetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftInspectionOwner", OwnerPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftInspectionTarget", TargetPath));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(TargetPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	const auto Data = Durin::FindPackageExact(OwnerPath);
	ASSERT_NE(Data, nullptr);
	Durin::FAssetPackageInspection Valid;
	ASSERT_TRUE(Durin::InspectAssetPackage(Data->PhysicalPath, Valid));

	auto FindMutableField = [](Durin::FAssetPackageInspection& Inspection,
							   std::string_view Name) -> Durin::FAssetPackageField* {
		for (auto& Object : Inspection.Objects)
			for (auto& Field : Object.Fields)
				if (Field.Name == Name) return &Field;
		return nullptr;
	};
	auto MakePathPayload = [](uint8 Kind, std::string_view Path) {
		Durin::FByteBuffer Payload{static_cast<std::byte>(Kind)};
		const uint64 Size = Path.size();
		const auto SizeBytes = std::as_bytes(std::span{&Size, 1});
		Payload.insert(Payload.end(), SizeBytes.begin(), SizeBytes.end());
		const auto PathBytes = std::as_bytes(std::span{Path});
		Payload.insert(Payload.end(), PathBytes.begin(), PathBytes.end());
		return Payload;
	};
	std::vector<Durin::FAssetReferenceEdge> References;

	auto Unknown = Valid;
	ASSERT_NE(FindMutableField(Unknown, "Direct"), nullptr);
	FindMutableField(Unknown, "Direct")->Name = "RetiredSoftField";
	EXPECT_FALSE(Durin::ExtractAssetReferences(OwnerPath, Unknown, References));

	auto WrongSignature = Valid;
	FindMutableField(WrongSignature, "Direct")->TypeSignature =
		"SoftObject:Tests::DCodecSourceAsset:v1";
	EXPECT_FALSE(Durin::ExtractAssetReferences(OwnerPath, WrongSignature, References));

	auto UnknownTag = Valid;
	FindMutableField(UnknownTag, "Direct")->Payload = {std::byte{2}};
	EXPECT_FALSE(Durin::ExtractAssetReferences(OwnerPath, UnknownTag, References));

	auto Truncated = Valid;
	FindMutableField(Truncated, "Direct")->Payload = {std::byte{1}};
	EXPECT_FALSE(Durin::ExtractAssetReferences(OwnerPath, Truncated, References));

	auto Overlong = Valid;
	FindMutableField(Overlong, "Direct")->Payload = {std::byte{1}};
	const uint64 OverlongSize = 1024 * 1024 + 1;
	const auto OverlongBytes = std::as_bytes(std::span{&OverlongSize, 1});
	FindMutableField(Overlong, "Direct")->Payload.insert(
		FindMutableField(Overlong, "Direct")->Payload.end(), OverlongBytes.begin(), OverlongBytes.end());
	EXPECT_FALSE(Durin::ExtractAssetReferences(OwnerPath, Overlong, References));

	auto InvalidPath = Valid;
	FindMutableField(InvalidPath, "Direct")->Payload =
		MakePathPayload(1, "/TestAssets//Invalid");
	EXPECT_FALSE(Durin::ExtractAssetReferences(OwnerPath, InvalidPath, References));

	auto TrailingNull = Valid;
	FindMutableField(TrailingNull, "Direct")->Payload = {std::byte{0}, std::byte{0}};
	EXPECT_FALSE(Durin::ExtractAssetReferences(OwnerPath, TrailingNull, References));

	auto RuntimeMismatch = Valid;
	RuntimeMismatch.Header.TopLevelAssets.front().AssetClassName = "Tests::DCodecSourceAsset";
	EXPECT_FALSE(Durin::ExtractAssetReferences(OwnerPath, RuntimeMismatch, References));

	Durin::FPackagePath OldPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftInspectionOld", OldPath));
	DPackageAssetForTest* OldAsset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OldPath, OldAsset));
	ASSERT_TRUE(Durin::SavePackage(OldAsset->GetPackage()));
	const auto OldData = Durin::FindPackageExact(OldPath);
	ASSERT_NE(OldData, nullptr);
	Durin::FAssetPackageInspection OldInspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(
		OldData->PhysicalPath, OldInspection
	));
	ASSERT_TRUE(Durin::ExtractAssetReferences(
		OldPath, OldInspection, References
	));
	EXPECT_TRUE(References.empty());

	Durin::FPackagePath OmittedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/SoftOmittedFields", OmittedPath
	));
	DSoftPackageAssetForTest* Omitted = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OmittedPath, Omitted));
	ASSERT_TRUE(Durin::SavePackage(Omitted->GetPackage()));
	Durin::FByteBuffer OmittedSoftBytes;
	Durin::FAssetPackageSerializationOptions OmitSoftFields;
	OmitSoftFields.PropertyFilter = [](const Durin::DObject*, const Durin::FProperty* Property) {
		return Property->NamePrivate.ToString() != "Direct"
			   && Property->NamePrivate.ToString() != "Fixed"
			   && Property->NamePrivate.ToString() != "Array"
			   && Property->NamePrivate.ToString() != "Map";
	};
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(
		Omitted->GetPackage(), OmittedSoftBytes, OmitSoftFields
	));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(OmittedPath));
	WriteTestBytes(
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "SoftOmittedFields.dasset",
		OmittedSoftBytes
	);
	{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OmittedPath), nullptr, &LoadedValueError);
			Omitted = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(Durin::AssetLoadErrors::NotFound));
		}
	ASSERT_TRUE(Durin::AdmitAssetPackageToCatalog(OmittedPath));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OmittedPath), nullptr, &LoadedValueError);
		Omitted = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Omitted, nullptr);
	EXPECT_TRUE(Omitted->Direct.IsNull());
	EXPECT_TRUE(Omitted->Fixed[0].IsNull());
	EXPECT_TRUE(Omitted->Array.empty());
	EXPECT_TRUE(Omitted->Map.empty());
}

TEST(FPackageAssetTests, SoftCookReachabilityAddsSoftTargetsButRejectsMissingAndWrongTypes)
{
	InitializeAssetTests();
	Durin::FPackagePath TargetPath;
	Durin::FPackagePath OwnerPath;
	Durin::FPackagePath MissingPath;
	Durin::FPackagePath WrongTypePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCookTarget", TargetPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCookOwner", OwnerPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCookMissing", MissingPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCookWrongType", WrongTypePath));

	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(TargetPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	std::vector<Durin::FPackagePath> Reachable;
	ASSERT_TRUE(Durin::BuildCookReachability(
		std::span<const Durin::FPackagePath>(&OwnerPath, 1), Reachable
	));
	EXPECT_EQ(Reachable, (std::vector<Durin::FPackagePath>{OwnerPath, TargetPath}));

	Owner->Direct = MakeFormerMainObjectPath(MissingPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	EXPECT_FALSE(Durin::BuildCookReachability(std::span<const Durin::FPackagePath>(&OwnerPath, 1), Reachable));

	DMathStructAssetForTest* WrongType = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(WrongTypePath, WrongType));
	ASSERT_TRUE(Durin::SavePackage(WrongType->GetPackage()));
	Owner->Direct = MakeFormerMainObjectPath(WrongTypePath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	EXPECT_FALSE(Durin::BuildCookReachability(std::span<const Durin::FPackagePath>(&OwnerPath, 1), Reachable));

	Owner->Direct = MakeFormerMainObjectPath(TargetPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	DSoftPackageAssetForTest* CycleTarget = nullptr;
	Durin::FPackagePath CyclePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCookCycle", CyclePath));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(CyclePath, CycleTarget));
	CycleTarget->Direct = MakeFormerMainObjectPath(OwnerPath);
	ASSERT_TRUE(Durin::SavePackage(CycleTarget->GetPackage()));
	Owner->Direct = MakeFormerMainObjectPath(CyclePath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::BuildCookReachability(
		std::span<const Durin::FPackagePath>(&OwnerPath, 1), Reachable
	));
	EXPECT_EQ(Reachable, (std::vector<Durin::FPackagePath>{CyclePath, OwnerPath}));
}

TEST(FPackageAssetTests, ExternalRootCaptureRejectsReentrantRegistrationChanges)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/CaptureRoot", Path));
	auto First = std::make_shared<FMemoryAssetReferenceStore>(Path, true);
	auto Later = std::make_shared<FMemoryAssetReferenceStore>(Path, true);
	FScopedReferenceStoreRegistration FirstRegistration(First);
	FScopedReferenceStoreRegistration LaterRegistration(Later);
	First->OnCapture = [&] {
		FirstRegistration.Reset();
		LaterRegistration.Reset();
	};
	Durin::FAssetReferenceStoreCapture Capture;
	Capture.Stores.push_back({.ProviderId = "discard-previous-output"});
	const auto Result = Durin::CaptureAssetReferenceStores(Capture);
	ASSERT_FALSE(Result);
	EXPECT_TRUE(Result.error().Is(Durin::AssetLoadErrors::StaleData));
	EXPECT_TRUE(Capture.Stores.empty());
	EXPECT_EQ(First->CaptureCount, 1u);
	EXPECT_EQ(Later->CaptureCount, 0u);
}

TEST(FPackageAssetTests, ExternalRootCapturePinsSelfRetiringProvider)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/PinnedRoot", Path));
	auto Store = std::make_shared<FMemoryAssetReferenceStore>(Path, true);
	std::weak_ptr<FMemoryAssetReferenceStore> WeakStore = Store;
	const auto Handle = Durin::RegisterAssetReferenceStore(Store);
	Store->OnCapture = [&] {
		Durin::UnregisterAssetReferenceStore(Handle);
		Store.reset();
		EXPECT_FALSE(WeakStore.expired());
	};
	Durin::FAssetReferenceStoreCapture Capture;
	const auto Result = Durin::CaptureAssetReferenceStores(Capture);
	ASSERT_FALSE(Result);
	EXPECT_TRUE(Result.error().Is(Durin::AssetLoadErrors::StaleData));
	EXPECT_TRUE(Capture.Stores.empty());
	EXPECT_TRUE(WeakStore.expired());
	Durin::UnregisterAssetReferenceStore(Handle);
}

TEST(FPackageAssetTests, CookReachabilityUsesOwnedExternalRootsAfterProviderRetirement)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/CapturedExternalRoot", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	Durin::FAssetReferenceStoreCapture Capture;
	{
		auto Store = std::make_shared<FMemoryAssetReferenceStore>(Path, true);
		FScopedReferenceStoreRegistration Registration(Store);
		ASSERT_TRUE(Durin::CaptureAssetReferenceStores(Capture));
		EXPECT_EQ(Store->CaptureCount, 1u);
	}
	const auto Registry = Durin::CaptureAssetRegistrySnapshot();
	std::vector<Durin::FPackagePath> Reachable;
	ASSERT_TRUE(Durin::BuildCookReachability(Registry, Capture, {}, Reachable));
	EXPECT_EQ(Reachable, std::vector<Durin::FPackagePath>{Path});
	ASSERT_TRUE(Durin::BuildCookReachability(Registry, {}, Reachable));
	EXPECT_TRUE(Reachable.empty());
}

TEST(FPackageAssetTests, CookCanonicalizesRedirectedRootsReferencesAndPublishedBytes)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath OwnerPath;
	Durin::FPackagePath OldTargetPath;
	Durin::FPackagePath FinalTargetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/CookCanonicalOwner", OwnerPath
	));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/CookCanonicalTargetOld", OldTargetPath
	));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/CookCanonicalTargetFinal", FinalTargetPath
	));

	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OldTargetPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->ExternalReference = Target;
	Owner->Direct = MakeFormerMainObjectPath(OldTargetPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));

	const Durin::FPackageCatalogEntry OwnerData =
		Durin::FindPackageExact(OwnerPath);
	ASSERT_NE(OwnerData, nullptr);
	const std::string OwnerPhysicalPath = OwnerData->PhysicalPath;
	Durin::FByteBuffer AuthoredBytes;
	auto AuthoredBytesRead = Durin::FFileHelper::LoadFileToArray(OwnerPhysicalPath);
	ASSERT_TRUE(AuthoredBytesRead) << AuthoredBytesRead.error().GetMessage();
	AuthoredBytes = std::move(*AuthoredBytesRead);
	ASSERT_TRUE(RenameAssetForTest(OldTargetPath, FinalTargetPath));

	auto RuntimeRoot = std::make_shared<FMemoryAssetReferenceStore>(
		OldTargetPath,
		true,
		DPackageAssetForTest::StaticClass()->GetQualifiedName().ToString()
	);
	FScopedReferenceStoreRegistration RuntimeRootRegistration(RuntimeRoot);
	std::vector<Durin::FPackagePath> Reachable;
	ASSERT_TRUE(Durin::BuildCookReachability(
		std::span{&OwnerPath, 1}, Reachable
	));
	std::vector ExpectedReachable{OwnerPath, FinalTargetPath};
	std::ranges::sort(ExpectedReachable, [](const Durin::FPackagePath& Left, const Durin::FPackagePath& Right) {
		return Left.GetView() < Right.GetView();
	});
	EXPECT_EQ(Reachable, ExpectedReachable);
	EXPECT_EQ(RuntimeRoot->Path, OldTargetPath);

	Durin::FByteBuffer CanonicalBytes;
	Durin::FByteBuffer CanonicalBulkBytes;
	const auto CanonicalResult =
		Durin::CanonicalizeAssetPackageForCook(
			AuthoredBytes, {}, OwnerPath, CanonicalBytes, CanonicalBulkBytes
		);
	ASSERT_TRUE(CanonicalResult) << CanonicalResult.error();
	EXPECT_NE(CanonicalBytes, AuthoredBytes);
	const std::filesystem::path CanonicalFile = OwnerPhysicalPath;
	WriteTestBytes(CanonicalFile, CanonicalBytes);
	Durin::FAssetPackageInspection CanonicalInspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(
		CanonicalFile.generic_string(), CanonicalInspection
	));
	EXPECT_EQ(
		CanonicalInspection.Header.Dependencies,
		(std::vector<Durin::FPackagePath>{FinalTargetPath})
	);
	std::vector<Durin::FAssetReferenceEdge> CanonicalReferences;
	ASSERT_TRUE(Durin::ExtractAssetReferences(
		OwnerPath, CanonicalInspection, CanonicalReferences
	));
	ASSERT_EQ(CanonicalReferences.size(), 2u);
	EXPECT_EQ(std::ranges::count(CanonicalReferences, MakeTopLevelObjectPath(
		FinalTargetPath, OldTargetPath.GetPackageName()),
		&Durin::FAssetReferenceEdge::TargetPath), 1);
	EXPECT_EQ(std::ranges::count(CanonicalReferences,
		MakeFormerMainObjectPath(FinalTargetPath),
		&Durin::FAssetReferenceEdge::TargetPath), 1);
	WriteTestBytes(CanonicalFile, AuthoredBytes);

	const std::filesystem::path CookRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CanonicalCookOutput"
	);
	Durin::Testing::RemoveTestWorkDirectory(CookRoot);
	Durin::FCookContext Cook(
		Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game
	);
	ASSERT_TRUE(Cook.AddPackage(
		OwnerPath.ToString(), AuthoredBytes
	));
	std::string CookError;
	ASSERT_TRUE(Durin::PublishCookContext(Cook, CookRoot)) << CookError;
	Durin::FAssetPackageHeader PublishedHeader;
	ASSERT_TRUE(Durin::ReadAssetPackageHeader(
		(CookRoot / "TestAssets/CookCanonicalOwner.dasset").generic_string(),
		OwnerPath, PublishedHeader));
	EXPECT_EQ(
		PublishedHeader.Dependencies,
		(std::vector<Durin::FPackagePath>{FinalTargetPath})
	);

	Durin::FByteBuffer AuthoredAfterCook;
	auto AuthoredAfterCookRead = Durin::FFileHelper::LoadFileToArray(OwnerPhysicalPath);
	ASSERT_TRUE(AuthoredAfterCookRead) << AuthoredAfterCookRead.error().GetMessage();
	AuthoredAfterCook = std::move(*AuthoredAfterCookRead);
	EXPECT_EQ(AuthoredAfterCook, AuthoredBytes);

	const Durin::FPackageCatalogEntry AliasData =
		Durin::FindPackageExact(OldTargetPath);
	ASSERT_NE(AliasData, nullptr);
	Durin::FByteBuffer AliasBytes;
	auto AliasBytesRead = Durin::FFileHelper::LoadFileToArray(AliasData->PhysicalPath);
	ASSERT_TRUE(AliasBytesRead) << AliasBytesRead.error().GetMessage();
	AliasBytes = std::move(*AliasBytesRead);

	const std::filesystem::path RedirectorRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "RedirectorCookOutput"
	);
	Durin::Testing::RemoveTestWorkDirectory(RedirectorRoot);
	Durin::FCookContext RedirectorCook(
		Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game
	);
	ASSERT_TRUE(RedirectorCook.AddPackage(
		OldTargetPath.ToString(), AliasBytes
	));
	const auto RedirectorResult = Durin::PublishCookContext(RedirectorCook, RedirectorRoot);
	EXPECT_FALSE(RedirectorResult);
	EXPECT_EQ(RedirectorResult.Error, Durin::ECookContextPublishError::Finalization);
	ASSERT_TRUE(RedirectorResult.PlanCause);
	EXPECT_EQ(RedirectorResult.PlanCause->Code, Durin::ECookPlanError::Canonicalization);
	EXPECT_FALSE(RedirectorResult.PlanCause->CanonicalizationDiagnostic.empty());
	EXPECT_FALSE(std::filesystem::exists(
		RedirectorRoot / "CookManifest.bin"
	));
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, ReferenceIndexInvalidatesSourceSaveMoveAndDeleteMutations)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath TargetPath;
	Durin::FPackagePath SourcePath;
	Durin::FPackagePath MovedSourcePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMutationTarget", TargetPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMutationSource", SourcePath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMutationMoved", MovedSourcePath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	DSoftPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(SourcePath, Source));
	Source->Direct = MakeFormerMainObjectPath(TargetPath);
	ASSERT_TRUE(Durin::SavePackage(Source->GetPackage()));
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(SourcePath), (std::vector<Durin::FPackagePath>{TargetPath}));

	Source->Direct.Reset();
	ASSERT_TRUE(Durin::SavePackage(Source->GetPackage()));
	EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().FindTargets(SourcePath).empty());
	Source->Direct = MakeFormerMainObjectPath(TargetPath);
	ASSERT_TRUE(Durin::SavePackage(Source->GetPackage()));
	ASSERT_TRUE(RenameAssetForTest(SourcePath, MovedSourcePath));
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(SourcePath), (std::vector<Durin::FPackagePath>{MovedSourcePath}));
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(MovedSourcePath), (std::vector<Durin::FPackagePath>{TargetPath}));
	ASSERT_TRUE(DeleteAssetClosureForTest({SourcePath, MovedSourcePath}));
	EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().FindTargets(MovedSourcePath).empty());
	EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().FindReferencers(TargetPath).empty());
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, RenameRepairsLoadedAndUnloadedSoftAuthoredPaths)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath OldPath;
	Durin::FPackagePath NewPath;
	Durin::FPackagePath LoadedOwnerPath;
	Durin::FPackagePath UnloadedOwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMoveTarget", OldPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMoveTargetRenamed", NewPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMoveLoadedOwner", LoadedOwnerPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMoveUnloadedOwner", UnloadedOwnerPath));

	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OldPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	DSoftPackageAssetForTest* LoadedOwner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(LoadedOwnerPath, LoadedOwner));
	Durin::TStrongObjectPtr<DSoftPackageAssetForTest> OwnerRoot(LoadedOwner);
	Durin::TStrongObjectPtr<DPackageAssetForTest> TargetRoot(Target);
	LoadedOwner->Direct = MakeFormerMainObjectPath(OldPath);
	LoadedOwner->Fixed[0] = MakeFormerMainObjectPath(OldPath);
	LoadedOwner->Array.emplace_back(MakeFormerMainObjectPath(OldPath));
	LoadedOwner->Map.emplace("loaded", DSoftPackageAssetForTest::FSoftReference(MakeFormerMainObjectPath(OldPath)));
	ASSERT_EQ(LoadedOwner->Direct.Get(), Target);
	ASSERT_TRUE(Durin::SavePackage(LoadedOwner->GetPackage()));

	DSoftPackageAssetForTest* UnloadedOwner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(UnloadedOwnerPath, UnloadedOwner));
	UnloadedOwner->Direct = MakeFormerMainObjectPath(OldPath);
	UnloadedOwner->Fixed[1] = MakeFormerMainObjectPath(OldPath);
	UnloadedOwner->Array.emplace_back(MakeFormerMainObjectPath(OldPath));
	UnloadedOwner->Map.emplace("unloaded", DSoftPackageAssetForTest::FSoftReference(MakeFormerMainObjectPath(OldPath)));
	ASSERT_TRUE(Durin::SavePackage(UnloadedOwner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(UnloadedOwnerPath));
	const uint64 ConstructionsBeforeMove = GSoftPackageConstructionCount;

	ASSERT_TRUE(RenameAssetForTest(OldPath, NewPath));
	EXPECT_GT(GSoftPackageConstructionCount, ConstructionsBeforeMove);
	EXPECT_NE(Durin::FindResidentPackage(UnloadedOwnerPath), nullptr);
	EXPECT_EQ(LoadedOwner->Direct.ToSoftObjectPath().GetPackagePath(), NewPath);
	EXPECT_EQ(LoadedOwner->Fixed[0].ToSoftObjectPath().GetPackagePath(), NewPath);
	ASSERT_EQ(LoadedOwner->Array.size(), 1u);
	EXPECT_EQ(LoadedOwner->Array[0].ToSoftObjectPath().GetPackagePath(), NewPath);
	EXPECT_EQ(LoadedOwner->Map.at("loaded").ToSoftObjectPath().GetPackagePath(), NewPath);
	EXPECT_TRUE(LoadedOwner->Direct.IsValid());
	EXPECT_EQ(LoadedOwner->Direct.Get()->GetPackage()->GetPackagePathIdentity(), NewPath);

	auto LoadedTargets = Durin::CaptureAssetReferenceIndex().FindTargets(LoadedOwnerPath);
	auto UnloadedTargets = Durin::CaptureAssetReferenceIndex().FindTargets(UnloadedOwnerPath);
	EXPECT_EQ(LoadedTargets, (std::vector<Durin::FPackagePath>{NewPath}));
	EXPECT_EQ(UnloadedTargets, (std::vector<Durin::FPackagePath>{NewPath}));
	RestartAssetRuntimeForTests();
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(UnloadedOwnerPath), (std::vector<Durin::FPackagePath>{NewPath}));
	DSoftPackageAssetForTest* ReloadedOwner = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(UnloadedOwnerPath), nullptr, &LoadedValueError);
		ReloadedOwner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(ReloadedOwner->Direct.ToSoftObjectPath().GetPackagePath(), NewPath);
	EXPECT_EQ(ReloadedOwner->Fixed[1].ToSoftObjectPath().GetPackagePath(), NewPath);
	ASSERT_EQ(ReloadedOwner->Array.size(), 1u);
	EXPECT_EQ(ReloadedOwner->Array[0].ToSoftObjectPath().GetPackagePath(), NewPath);
	EXPECT_EQ(ReloadedOwner->Map.at("unloaded").ToSoftObjectPath().GetPackagePath(), NewPath);
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}



TEST(FPackageAssetTests, RenamePreservesAliasWhenReferencerCannotLoad)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath OldPath;
	Durin::FPackagePath NewPath;
	Durin::FPackagePath OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/DeferredFixupTarget", OldPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/DeferredFixupTargetMoved", NewPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/DeferredFixupOwner", OwnerPath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OldPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(OldPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));

	const std::filesystem::path OwnerFile =
		Durin::Testing::GetTestWorkDirectory() / "Assets"
		/ "DeferredFixupOwner.dasset";
	Durin::FByteBuffer OwnerBytes;
	auto OwnerBytesRead = Durin::FFileHelper::LoadFileToArray(OwnerFile);
	ASSERT_TRUE(OwnerBytesRead) << OwnerBytesRead.error().GetMessage();
	OwnerBytes = std::move(*OwnerBytesRead);
	const std::array CorruptBytes{std::byte{0x7f}};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFileAtomically(
		CorruptBytes, OwnerFile));

	const auto Result =
		RenameAssetForTest(OldPath, NewPath);
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFileAtomically(
		OwnerBytes, OwnerFile));
	EXPECT_TRUE(Result);
	ASSERT_NE(Durin::FindPackageExact(OldPath), nullptr);
	EXPECT_TRUE(Durin::FindPackageExact(OldPath)->TopLevelAssets.front().IsRedirector());
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(OwnerPath),
		(std::vector<Durin::FPackagePath>{OldPath}));
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, RenamePreservesExternalAuthoredPathsAndRejectsRealCollision)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath OldPath;
	Durin::FPackagePath NewPath;
	Durin::FPackagePath CollisionPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMoveExternalTarget", OldPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMoveExternalTargetRenamed", NewPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftMoveExternalCollision", CollisionPath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OldPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	DPackageAssetForTest* Collision = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(CollisionPath, Collision));
	ASSERT_TRUE(Durin::SavePackage(Collision->GetPackage()));
	{
		const auto Failure = RenameAssetForTest(OldPath, CollisionPath);
		EXPECT_FALSE(Failure);
	}

	Durin::TSoftObjectPtr<DPackageAssetForTest> ExternalSetting(MakeFormerMainObjectPath(OldPath));
	ASSERT_TRUE(RenameAssetForTest(OldPath, NewPath));
	EXPECT_EQ(ExternalSetting.ToSoftObjectPath().GetPackagePath(), OldPath);
	ASSERT_NE(Durin::FindPackageExact(OldPath), nullptr);
	EXPECT_TRUE(Durin::FindPackageExact(OldPath)->TopLevelAssets.front().IsRedirector());
	EXPECT_NE(Durin::FindPackageExact(NewPath), nullptr);
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

namespace
{
#if DURIN_WITH_EDITOR
	auto RunRedirectorFixupRewritesHardSoftAndExternalOccurrencesBeforeDeletionTest()
		-> void
	{
		std::optional<Durin::UnifiedError::FError> ReloadResultError;
		InitializeAssetTests();
		Durin::FPackagePath OldPath;
		Durin::FPackagePath NewPath;
		Durin::FPackagePath OwnerPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/FixupOld", OldPath));
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/FixupNew", NewPath));
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/FixupOwner", OwnerPath));
		DPackageAssetForTest* Target = nullptr;
		ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(NewPath, Target));
		Durin::TStrongObjectPtr<DPackageAssetForTest> TargetOwner(Target);
		ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
		Durin::DAssetRedirector* CreatedAlias = nullptr;
		ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(OldPath, NewPath, CreatedAlias));
		ASSERT_TRUE(Durin::SavePackage(CreatedAlias->GetPackage()));
		DSoftPackageAssetForTest* Owner = nullptr;
		ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
		Owner->Label = "unrelated-fixup-bytes";
		Owner->ExternalReference = CreatedAlias;
		Owner->Direct = MakeFormerMainObjectPath(OldPath);
		ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
		auto OwnerData = Durin::FindPackageExact(OwnerPath);
		ASSERT_NE(OwnerData, nullptr);
		Durin::FAssetPackageInspection BeforeInspection;
		ASSERT_TRUE(Durin::InspectAssetPackage(
			OwnerData->PhysicalPath, BeforeInspection
		));
		const auto* BeforeLabel = BeforeInspection.FindField("Label");
		ASSERT_NE(BeforeLabel, nullptr);
		const Durin::FByteBuffer UnrelatedBytes = BeforeLabel->Payload;
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OldPath));

		const auto Incoming = Durin::CaptureAssetReferenceIndex().FindReferencers(OldPath);
		ASSERT_EQ(Incoming.size(), 2u);
		EXPECT_TRUE(std::ranges::any_of(Incoming, [](const auto& Edge) {
			return Edge.Kind == Durin::EAssetReferenceKind::HardObject;
		}));
		EXPECT_TRUE(std::ranges::any_of(Incoming, [](const auto& Edge) {
			return Edge.Kind == Durin::EAssetReferenceKind::SoftObject;
		}));

		auto Store = std::make_shared<FMemoryAssetReferenceStore>(OldPath);
		FScopedReferenceStoreRegistration StoreRegistration(Store);
		const uint64 ConstructionCount = GSoftPackageConstructionCount;
		const auto Details = Durin::FixupPackageFilesForTesting(
			std::span{&OldPath, 1}, Durin::EPackageAliasFixupTestMode::RewriteAndDelete);
		const auto Executed = Details.Result;
		ASSERT_TRUE(Executed) << Executed.error().ToString();
		EXPECT_EQ(GSoftPackageConstructionCount, ConstructionCount);
		EXPECT_EQ(Store->Path, NewPath);
		EXPECT_EQ(Durin::FindPackageExact(OldPath), nullptr);
		EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().FindReferencers(OldPath).empty());
		EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().IsComplete());

		OwnerData = Durin::FindPackageExact(OwnerPath);
		ASSERT_NE(OwnerData, nullptr);
		Durin::FAssetPackageInspection AfterInspection;
		ASSERT_TRUE(Durin::InspectAssetPackage(
			OwnerData->PhysicalPath, AfterInspection
		));
		const auto* AfterLabel = AfterInspection.FindField("Label");
		ASSERT_NE(AfterLabel, nullptr);
		EXPECT_EQ(AfterLabel->Payload, UnrelatedBytes);
		const auto NewIncoming = Durin::CaptureAssetReferenceIndex().FindReferencers(NewPath);
		EXPECT_GE(NewIncoming.size(), 2u);
		DSoftPackageAssetForTest* ReloadedOwner = nullptr;
		const auto ReloadResult =
			Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), nullptr, &ReloadResultError);
			ReloadedOwner = ReloadResult;
		ASSERT_TRUE(ReloadResult) << (*ReloadResultError);
		EXPECT_EQ(ReloadedOwner->Direct.ToSoftObjectPath().GetPackagePath(), NewPath);
		EXPECT_EQ(ReloadedOwner->ExternalReference.Get(), Target);
	}
#endif

} // namespace

namespace
{
#if DURIN_WITH_EDITOR
	auto RunRedirectorFixupRejectsUnavailableProviderWithoutMutationTest(bool bDiscard) -> void
	{
		InitializeAssetTests();
		Durin::FPackagePath OldPath;
		Durin::FPackagePath NewPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/TestAssets/FixupProviderGoneOld", OldPath
		));
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/TestAssets/FixupProviderGoneNew", NewPath
		));
		DPackageAssetForTest* Target = nullptr;
		ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(NewPath, Target));
		ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
		Durin::DAssetRedirector* CreatedAlias = nullptr;
		ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(OldPath, NewPath, CreatedAlias));
		ASSERT_TRUE(Durin::SavePackage(CreatedAlias->GetPackage()));
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OldPath));
		ASSERT_TRUE(Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation
		));
		const auto InitialAlias = Durin::FindPackageExact(OldPath);
		ASSERT_NE(InitialAlias, nullptr);
		const auto Before = Durin::FFileHelper::LoadFileToArray(InitialAlias->PhysicalPath);
		ASSERT_TRUE(Before);
		auto Store = std::make_shared<FMemoryAssetReferenceStore>(OldPath);
		const Durin::FAssetReferenceStoreHandle Handle =
			Durin::RegisterAssetReferenceStore(Store);
		std::weak_ptr<FMemoryAssetReferenceStore> Lifetime = Store;
		Store.reset();
		bool ReachedPreparedPlan = false;
		const auto Details = Durin::FixupPackageFilesWithBeforeCommitForTesting(
			std::span{&OldPath, 1}, Durin::EPackageAliasFixupTestMode::RewriteAndDelete,
			[&] {
				ReachedPreparedPlan = true;
				Durin::UnregisterAssetReferenceStore(Handle);
				EXPECT_TRUE(Lifetime.expired());
			}, bDiscard);
		if (!ReachedPreparedPlan) Durin::UnregisterAssetReferenceStore(Handle);
		ASSERT_TRUE(ReachedPreparedPlan);
		if (bDiscard) EXPECT_TRUE(Details.Result);
		else EXPECT_TRUE(!Details.Result && Details.Result.error().Is(Durin::AssetWriteErrors::StaleData));
		EXPECT_TRUE(Details.AffectedFiles.empty());
		EXPECT_TRUE(Details.BackupLocations.empty());
		const auto Alias = Durin::FindPackageExact(OldPath);
		ASSERT_NE(Alias, nullptr);
		EXPECT_TRUE(Alias->TopLevelAssets.front().IsRedirector());
		const auto After = Durin::FFileHelper::LoadFileToArray(Alias->PhysicalPath);
		ASSERT_TRUE(After);
		EXPECT_EQ(*Before, *After);
		ASSERT_TRUE(DeleteAssetClosureForTest({OldPath, NewPath}));
	}

	auto RunRedirectorFixupRejectsReadOnlyAndChangedPackageInputsTest() -> void
	{
		InitializeAssetTests();
		auto RunCase = [](std::string_view Suffix, bool bReadOnly) {
			Durin::FPackagePath OldPath;
			Durin::FPackagePath NewPath;
			Durin::FPackagePath OwnerPath;
			ASSERT_TRUE(Durin::FPackagePath::TryCreate(
				std::format("/TestAssets/Fixup{}Old", Suffix), OldPath
			));
			ASSERT_TRUE(Durin::FPackagePath::TryCreate(
				std::format("/TestAssets/Fixup{}New", Suffix), NewPath
			));
			ASSERT_TRUE(Durin::FPackagePath::TryCreate(
				std::format("/TestAssets/Fixup{}Owner", Suffix), OwnerPath
			));
			DPackageAssetForTest* Target = nullptr;
			ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(NewPath, Target));
			ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
			Durin::DAssetRedirector* CreatedAlias = nullptr;
			ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(OldPath, NewPath, CreatedAlias));
			ASSERT_TRUE(Durin::SavePackage(CreatedAlias->GetPackage()));
			DSoftPackageAssetForTest* Owner = nullptr;
			ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
			Owner->Direct = MakeFormerMainObjectPath(OldPath);
			ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
			const std::string OwnerFile = Durin::FindPackageExact(OwnerPath)
											  ->PhysicalPath;
			ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
			ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OldPath));
			ASSERT_TRUE(Durin::RefreshAssetRegistry(
				Durin::EAssetRegistryScanMode::FullValidation
			));
			Durin::FByteBuffer PreBytes;
			auto PreBytesRead = Durin::FFileHelper::LoadFileToArray(OwnerFile);
			ASSERT_TRUE(PreBytesRead) << PreBytesRead.error().GetMessage();
			PreBytes = std::move(*PreBytesRead);
			std::filesystem::perms OriginalPermissions =
				std::filesystem::status(OwnerFile).permissions();
			std::expected<void, Durin::UnifiedError::FError> Result;
			if (bReadOnly)
			{
				std::error_code PermissionError;
				std::filesystem::permissions(
					OwnerFile,
					std::filesystem::perms::owner_write
						| std::filesystem::perms::group_write
						| std::filesystem::perms::others_write,
					std::filesystem::perm_options::remove,
					PermissionError
				);
				ASSERT_FALSE(PermissionError) << PermissionError.message();
				Result = Durin::FixupPackageFilesForTesting(
					std::span{&OldPath, 1}, Durin::EPackageAliasFixupTestMode::RewriteAndDelete).Result;
				std::filesystem::permissions(
					OwnerFile, OriginalPermissions,
					std::filesystem::perm_options::replace,
					PermissionError
				);
				ASSERT_FALSE(PermissionError) << PermissionError.message();
				ASSERT_FALSE(Result);
				EXPECT_TRUE(Result.error().Is(Durin::AssetWriteErrors::ReadOnlyMode)) << Result.error().ToString();
			}
			else
			{
				Result = Durin::FixupPackageFilesWithBeforeCommitForTesting(
					std::span{&OldPath, 1},
					Durin::EPackageAliasFixupTestMode::RewriteAndDelete, [&] {
						Durin::FByteBuffer ChangedBytes = PreBytes;
						ASSERT_TRUE(RenameSerializedString(
							ChangedBytes, "Label", "Ghost"
						));
						WriteTestBytes(OwnerFile, ChangedBytes);
					}).Result;
				ASSERT_FALSE(Result);
				EXPECT_TRUE(Result.error().Is(Durin::AssetWriteErrors::StaleData)) << Result.error().ToString();
				WriteTestBytes(OwnerFile, PreBytes);
			}
			const auto Alias = Durin::FindPackageExact(OldPath);
			ASSERT_NE(Alias, nullptr);
			EXPECT_TRUE(Alias->TopLevelAssets.front().IsRedirector());
			ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(OwnerPath));
			ASSERT_TRUE(DeleteAssetClosureForTest({NewPath}));
		};
		RunCase("ReadOnly", true);
		RunCase("Changed", false);
	}

	auto RunRedirectorFixupPublicationFailuresAreTerminalTest() -> void
	{
		InitializeAssetTests();
		constexpr std::array FailurePoints{
			Durin::EAssetRedirectorFixupFailurePoint::PublishPackage,
			Durin::EAssetRedirectorFixupFailurePoint::ApplyStore,
			Durin::EAssetRedirectorFixupFailurePoint::Verify,
			Durin::EAssetRedirectorFixupFailurePoint::DeleteRedirector,
			Durin::EAssetRedirectorFixupFailurePoint::PublishRegistry
		};
		for (size_t Index = 0; Index < FailurePoints.size(); ++Index)
		{
			Durin::FPackagePath OldPath;
			Durin::FPackagePath NewPath;
			Durin::FPackagePath OwnerPath;
			ASSERT_TRUE(Durin::FPackagePath::TryCreate(
				std::format("/TestAssets/FixupMatrix{}Old", Index), OldPath
			));
			ASSERT_TRUE(Durin::FPackagePath::TryCreate(
				std::format("/TestAssets/FixupMatrix{}New", Index), NewPath
			));
			ASSERT_TRUE(Durin::FPackagePath::TryCreate(
				std::format("/TestAssets/FixupMatrix{}Owner", Index), OwnerPath
			));
			DPackageAssetForTest* Target = nullptr;
			ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(NewPath, Target));
			ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
			Durin::DAssetRedirector* CreatedAlias = nullptr;
			ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(OldPath, NewPath, CreatedAlias));
			ASSERT_TRUE(Durin::SavePackage(CreatedAlias->GetPackage()));
			DSoftPackageAssetForTest* Owner = nullptr;
			ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
			Owner->Direct = MakeFormerMainObjectPath(OldPath);
			ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
			const std::string OwnerFile = Durin::FindPackageExact(OwnerPath)
											  ->PhysicalPath;
			ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
			Durin::FByteBuffer BeforeBytes;
			auto BeforeBytesRead = Durin::FFileHelper::LoadFileToArray(OwnerFile);
			ASSERT_TRUE(BeforeBytesRead) << BeforeBytesRead.error().GetMessage();
			BeforeBytes = std::move(*BeforeBytesRead);
			ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OldPath));
			ASSERT_TRUE(Durin::RefreshAssetRegistry(
				Durin::EAssetRegistryScanMode::FullValidation
			));
			auto Store = std::make_shared<FMemoryAssetReferenceStore>(OldPath);
			FScopedReferenceStoreRegistration StoreRegistration(Store);
			Durin::SetAssetRedirectorFixupFailurePointForTesting(
				FailurePoints[Index]
			);
			const auto Details = Durin::FixupPackageFilesForTesting(
				std::span{&OldPath, 1}, Durin::EPackageAliasFixupTestMode::RewriteAndDelete);
			const auto Result = Details.Result;
			Durin::SetAssetRedirectorFixupFailurePointForTesting(
				Durin::EAssetRedirectorFixupFailurePoint::None
			);
			ASSERT_FALSE(Result);
			EXPECT_TRUE(Result.error().Is(Durin::AssetWriteErrors::IoError)) << Result.error().ToString();
			Durin::FByteBuffer AfterBytes;
			auto AfterBytesRead = Durin::FFileHelper::LoadFileToArray(OwnerFile);
			ASSERT_TRUE(AfterBytesRead) << AfterBytesRead.error().GetMessage();
			AfterBytes = std::move(*AfterBytesRead);
			const auto Effects = Details.AffectedFiles;
			if (FailurePoints[Index] == Durin::EAssetRedirectorFixupFailurePoint::PublishPackage)
			{
				EXPECT_EQ(AfterBytes, BeforeBytes);
				EXPECT_TRUE(Effects.empty());
			}
			else
			{
				EXPECT_NE(AfterBytes, BeforeBytes);
				EXPECT_FALSE(Effects.empty());
			}
			ASSERT_TRUE(Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation));
			StoreRegistration.Reset();
			ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(OwnerPath));
			const auto Cleanup = Durin::FindPackageExact(OldPath)
				? DeleteAssetClosureForTest({OldPath, NewPath}) : DeleteAssetClosureForTest({NewPath});
			ASSERT_TRUE(Cleanup) << Cleanup.error().ToString();
		}
	}
#endif
} // namespace

TEST(FPackageAssetTests, SoftReferencedTargetDeletionLeavesDanglingPathWithoutBlockingDeletion)
{
	InitializeAssetTests();
	Durin::FPackagePath TargetPath;
	Durin::FPackagePath OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftDeleteDanglingTarget", TargetPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftDeleteDanglingOwner", OwnerPath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(TargetPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));

	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(TargetPath));
	EXPECT_EQ(Durin::FindPackageExact(TargetPath), nullptr);
	auto Referencers =
		Durin::CaptureAssetReferenceIndex().FindReferencers(TargetPath);
	ASSERT_EQ(Referencers.size(), 1u);
	EXPECT_EQ(Referencers.front().SourcePackage, OwnerPath);

	std::vector<Durin::FPackagePath> Reachable;
	EXPECT_FALSE(Durin::BuildCookReachability(std::span<const Durin::FPackagePath>(&OwnerPath, 1), Reachable));
}

TEST(FPackageAssetTests, DastMapBytesAreCanonicalAcrossInsertionAndBucketHistory)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/MapOrderingBaseline", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	const std::array<std::pair<std::string, int32>, 8> Entries = {{{"alpha", 1}, {"bravo", 2}, {"charlie", 3}, {"delta", 4}, {"echo", 5}, {"foxtrot", 6}, {"golf", 7}, {"hotel", 8}}};

	Asset->NamedScores.clear();
	Asset->NamedScores.rehash(37);
	for (const auto& [Key, Value] : Entries)
		Asset->NamedScores.emplace(Key, Value);
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	const auto File = Durin::Testing::GetTestWorkDirectory()
					  / "Assets" / "MapOrderingBaseline.dasset";
	Durin::FByteBuffer ForwardBytes;
	auto ForwardBytesRead = Durin::FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(ForwardBytesRead) << ForwardBytesRead.error().GetMessage();
	ForwardBytes = std::move(*ForwardBytesRead);

	Asset->NamedScores.clear();
	Asset->NamedScores.rehash(2);
	for (auto It = Entries.rbegin(); It != Entries.rend(); ++It)
		Asset->NamedScores.emplace(It->first, It->second);
	Asset->GetPackage()->MarkDirty();
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	Durin::FByteBuffer ReverseBytes;
	auto ReverseBytesRead = Durin::FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(ReverseBytesRead) << ReverseBytesRead.error().GetMessage();
	ReverseBytes = std::move(*ReverseBytesRead);

	EXPECT_EQ(ForwardBytes, ReverseBytes);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST(FPackageAssetTests, MathStructRegistrationPreservesDirectAndNestedSchemaIdentity)
{
	InitializeAssetTests();
	Durin::DClass* Class = DMathStructAssetForTest::StaticClass();
	Durin::DStruct* VectorStruct = Durin::Z_Construct_DStruct_FVector3();
	Durin::DStruct* TransformStruct = Durin::Z_Construct_DStruct_FTransform();
	Durin::DStruct* FloatQuatStruct = Durin::Z_Construct_DStruct_FQuatf();
	Durin::DStruct* FloatMatrixStruct = Durin::Z_Construct_DStruct_FMatrix4f();
	ASSERT_NE(Class, nullptr);
	ASSERT_NE(VectorStruct, nullptr);
	ASSERT_NE(TransformStruct, nullptr);
	ASSERT_NE(FloatQuatStruct, nullptr);
	ASSERT_NE(FloatMatrixStruct, nullptr);
	auto* Vector = static_cast<Durin::FStructProperty*>(Class->FindPropertyByName("Vector", Durin::EPropertyScope::DeclaredOnly));
	auto* Transform = static_cast<Durin::FStructProperty*>(Class->FindPropertyByName("Transform", Durin::EPropertyScope::DeclaredOnly));
	auto* FloatQuat = static_cast<Durin::FStructProperty*>(Class->FindPropertyByName("FloatQuat", Durin::EPropertyScope::DeclaredOnly));
	auto* FloatMatrix = static_cast<Durin::FStructProperty*>(Class->FindPropertyByName("FloatMatrix", Durin::EPropertyScope::DeclaredOnly));
	auto* Vectors = static_cast<Durin::FArrayProperty*>(Class->FindPropertyByName("Vectors", Durin::EPropertyScope::DeclaredOnly));
	auto* VectorMap = static_cast<Durin::FMapProperty*>(Class->FindPropertyByName("VectorMap", Durin::EPropertyScope::DeclaredOnly));
	ASSERT_NE(Vector, nullptr);
	ASSERT_NE(Transform, nullptr);
	ASSERT_NE(FloatQuat, nullptr);
	ASSERT_NE(FloatMatrix, nullptr);
	ASSERT_NE(Vectors, nullptr);
	ASSERT_NE(VectorMap, nullptr);
	ASSERT_EQ(Class->GetChildProperties(), Vector);
	EXPECT_EQ(Vector->GetNext(), Transform);
	EXPECT_EQ(Transform->GetNext(), FloatQuat);
	EXPECT_EQ(FloatQuat->GetNext(), FloatMatrix);
	EXPECT_EQ(FloatMatrix->GetNext(), Vectors);
	EXPECT_EQ(Vectors->GetNext(), VectorMap);
	EXPECT_EQ(VectorMap->GetNext(), Class->FindPropertyByName("FixedVectors", Durin::EPropertyScope::DeclaredOnly));

	EXPECT_EQ(Vector->GetStruct(), VectorStruct);
	EXPECT_EQ(Transform->GetStruct(), TransformStruct);
	EXPECT_EQ(FloatQuat->GetStruct(), FloatQuatStruct);
	EXPECT_EQ(FloatMatrix->GetStruct(), FloatMatrixStruct);
	EXPECT_EQ(Vector->GetPropertyFlags(), Durin::EPropertyFlags::None);
	EXPECT_EQ(Transform->GetPropertyFlags(), Durin::EPropertyFlags::None);
	EXPECT_EQ(Vector->GetArrayDim(), 1);
	EXPECT_EQ(Transform->GetArrayDim(), 1);
	EXPECT_EQ(Vector->GetOffset(), STRUCT_OFFSET_UINT16(DMathStructAssetForTest, Vector));
	EXPECT_EQ(Transform->GetOffset(), STRUCT_OFFSET_UINT16(DMathStructAssetForTest, Transform));
	EXPECT_EQ(Vector->GetElementSize(), VectorStruct->GetStructureSize());
	EXPECT_EQ(Transform->GetElementSize(), TransformStruct->GetStructureSize());
	EXPECT_EQ(Vector->GetValueAlignment(), VectorStruct->GetMinAlignment());
	EXPECT_EQ(Transform->GetValueAlignment(), TransformStruct->GetMinAlignment());

	ASSERT_NE(Vectors->GetInner(), nullptr);
	auto* VectorsInner = static_cast<Durin::FStructProperty*>(Vectors->GetInner());
	EXPECT_EQ(VectorsInner->NamePrivate.ToString(), "Vectors_Inner");
	EXPECT_EQ(VectorsInner->GetStruct(), VectorStruct);
	EXPECT_EQ(VectorsInner->GetOwnerProperty(), Vectors);
	EXPECT_EQ(VectorsInner->GetOffset(), 0);
	EXPECT_EQ(VectorsInner->GetArrayDim(), 1);
	ASSERT_NE(VectorMap->GetKeyProp(), nullptr);
	ASSERT_NE(VectorMap->GetValueProp(), nullptr);
	EXPECT_EQ(VectorMap->GetKeyProp()->NamePrivate.ToString(), "VectorMap_Key");
	EXPECT_EQ(VectorMap->GetKeyProp()->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::String);
	auto* VectorMapValue = static_cast<Durin::FStructProperty*>(VectorMap->GetValueProp());
	EXPECT_EQ(VectorMapValue->NamePrivate.ToString(), "VectorMap_Value");
	EXPECT_EQ(VectorMapValue->GetStruct(), VectorStruct);
	EXPECT_EQ(VectorMapValue->GetOwnerProperty(), VectorMap);
	EXPECT_EQ(VectorMapValue->GetOffset(), 0);
	EXPECT_EQ(VectorMapValue->GetArrayDim(), 1);
	EXPECT_TRUE(VectorStruct->HasCompleteAuthoredFields());
	EXPECT_TRUE(TransformStruct->HasCompleteAuthoredFields());
	EXPECT_TRUE(FloatQuatStruct->HasCompleteAuthoredFields());
	EXPECT_TRUE(FloatMatrixStruct->HasCompleteAuthoredFields());
}

TEST(FPackageAssetTests, PrecisionSpecificMathStructsRoundTripThroughPackageLinker)
{
	std::optional<Durin::UnifiedError::FError> LoadResultError;
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/PrecisionMath", Path));
	DMathStructAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->FloatQuat = Durin::FQuatf(0.5f, 0.25f, -0.5f, 0.75f);
	Asset->FloatMatrix = Durin::FMatrix4f(0.0f);
	Asset->FloatMatrix[0] = Durin::FVector4f(1.0f, 2.0f, 3.0f, 4.0f);
	Asset->FloatMatrix[1] = Durin::FVector4f(5.0f, 6.0f, 7.0f, 8.0f);
	Asset->FloatMatrix[2] = Durin::FVector4f(9.0f, 10.0f, 11.0f, 12.0f);
	Asset->FloatMatrix[3] = Durin::FVector4f(13.0f, 14.0f, 15.0f, 16.0f);
	const Durin::FMatrix4f ExpectedMatrix = Asset->FloatMatrix;
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));

	DMathStructAssetForTest* Loaded = nullptr;
	const auto LoadResult = Durin::LoadObject<DMathStructAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadResultError);
	Loaded = LoadResult;
	ASSERT_TRUE(LoadResult) << (*LoadResultError);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->FloatQuat, Durin::FQuatf(0.5f, 0.25f, -0.5f, 0.75f));
	EXPECT_EQ(Loaded->FloatMatrix, ExpectedMatrix);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST(FPackageAssetTests, WriterUsesVersionedWireSignaturesForLogicalEncodings)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/WireSignatures", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage(), {.Mode = Durin::EAssetPackageSaveMode::Complete}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	const auto File =
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "WireSignatures.dasset";
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(File.generic_string(), Inspection));
	ASSERT_FALSE(Inspection.Objects.empty());
	const Durin::FAssetPackageObjectInspection& Object = Inspection.Objects.front();
	ASSERT_NE(Object.FindField("Label"), nullptr);
	ASSERT_NE(Object.FindField("DisplayName"), nullptr);
	ASSERT_NE(Object.FindField("PersistentId"), nullptr);
	ASSERT_NE(Object.FindField("RelatedIds"), nullptr);
	ASSERT_NE(Object.FindField("NamedScores"), nullptr);
	EXPECT_EQ(Object.FindField("Label")->TypeSignature, "12:v1");
	EXPECT_EQ(Object.FindField("DisplayName")->TypeSignature, "18:v1");
	EXPECT_EQ(Object.FindField("PersistentId")->TypeSignature, "19:v1");
	EXPECT_EQ(Object.FindField("RelatedIds")->TypeSignature, "Array<19:v1>");
	EXPECT_EQ(Object.FindField("NamedScores")->TypeSignature, "Map<12:v1,4:4>");
}

TEST(FPackageAssetTests, CompleteInspectionContainsEveryObjectAndContentFingerprint)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/CompleteInspection", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Value = 17;
	Asset->DefaultChild->Rename("InspectedChild");
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage(), {.Mode = Durin::EAssetPackageSaveMode::Complete}));

	const auto File =
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "CompleteInspection.dasset";
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(File.generic_string(), Inspection));
	ASSERT_EQ(Inspection.Objects.size(), 2u);
	EXPECT_EQ(Inspection.Header.ObjectCount, 2u);
	EXPECT_EQ(Inspection.Objects[0].Id, 1u);
	EXPECT_EQ(Inspection.Objects[0].ClassName, "Tests::DPackageAssetForTest");
	EXPECT_NE(Inspection.Objects[0].FindField("Value"), nullptr);
	EXPECT_EQ(Inspection.Objects[1].Id, 2u);
	EXPECT_EQ(Inspection.Objects[1].OuterId, 1u);
	EXPECT_EQ(Inspection.Objects[1].ObjectName, "InspectedChild");
	EXPECT_EQ(Inspection.Fingerprint.FileSize, std::filesystem::file_size(File));
	EXPECT_FALSE(Inspection.Fingerprint.ContentHash.IsZero());
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

#if DURIN_WITH_EDITOR
TEST(FPackageAssetTests, MountedPackageSnapshotIsDeterministicHashedAndReadOnly)
{
	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "AssetPackageSnapshot";
	const std::filesystem::path AutoRoot = Root / "Auto";
	const std::filesystem::path ManualRoot = Root / "Manual";
	std::filesystem::create_directories(AutoRoot / "Nested");
	std::filesystem::create_directories(ManualRoot);
	const std::filesystem::path First = AutoRoot / "B.dasset";
	const std::filesystem::path Second = AutoRoot / "Nested" / "A.dasset";
	const std::filesystem::path Ignored = ManualRoot / "Ignored.dasset";
	{
		std::ofstream(First, std::ios::binary) << "first";
		std::ofstream(Second, std::ios::binary) << "second";
		std::ofstream(Ignored, std::ios::binary) << "ignored";
	}
	const std::array Definitions{
		Durin::FMountPoint{
			.VirtualRoot = "/Snapshot/",
			.Owner = Durin::EMountOwner::Test,
			.Root = AutoRoot,
			.ContentPath = ".",
			.bAutoScan = true},
		Durin::FMountPoint{
			.VirtualRoot = "/Manual/",
			.Owner = Durin::EMountOwner::Test,
			.Root = ManualRoot,
			.ContentPath = ".",
			.bAutoScan = false}};
	Durin::Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	Durin::FByteBuffer FirstBefore;
	Durin::FByteBuffer SecondBefore;
	auto FirstBeforeRead = Durin::FFileHelper::LoadFileToArray(First);
	ASSERT_TRUE(FirstBeforeRead) << FirstBeforeRead.error().GetMessage();
	FirstBefore = std::move(*FirstBeforeRead);
	auto SecondBeforeRead = Durin::FFileHelper::LoadFileToArray(Second);
	ASSERT_TRUE(SecondBeforeRead) << SecondBeforeRead.error().GetMessage();
	SecondBefore = std::move(*SecondBeforeRead);

	const auto Snapshot = Durin::CaptureMountedAssetPackageSnapshot();
	ASSERT_EQ(Snapshot.Status, Durin::EAssetPackageSnapshotStatus::Completed);
	ASSERT_EQ(Snapshot.Packages.size(), 2u);
	EXPECT_EQ(Snapshot.Packages[0].PackagePath.ToString(), "/Snapshot/B");
	EXPECT_EQ(Snapshot.Packages[1].PackagePath.ToString(), "/Snapshot/Nested/A");
	EXPECT_EQ(Snapshot.Packages[0].ExpectedFileSize, FirstBefore.size());
	EXPECT_EQ(Snapshot.Packages[0].ExpectedContentHash,
		Durin::FXxHash128::HashBuffer(FirstBefore));
	EXPECT_EQ(Snapshot.Packages[1].ExpectedContentHash,
		Durin::FXxHash128::HashBuffer(SecondBefore));
	EXPECT_TRUE(Snapshot.Packages[0].ExpectedReportContentHash.starts_with("sha256:"));
	EXPECT_EQ(Snapshot.Packages[0].ExpectedReportContentHash.size(), 71u);
	EXPECT_NE(Snapshot.Packages[0].ExpectedReportContentHash,
		Snapshot.Packages[1].ExpectedReportContentHash);
	Durin::FByteBuffer FirstAfter;
	Durin::FByteBuffer SecondAfter;
	auto FirstAfterRead = Durin::FFileHelper::LoadFileToArray(First);
	ASSERT_TRUE(FirstAfterRead) << FirstAfterRead.error().GetMessage();
	FirstAfter = std::move(*FirstAfterRead);
	auto SecondAfterRead = Durin::FFileHelper::LoadFileToArray(Second);
	ASSERT_TRUE(SecondAfterRead) << SecondAfterRead.error().GetMessage();
	SecondAfter = std::move(*SecondAfterRead);
	EXPECT_EQ(FirstAfter, FirstBefore);
	EXPECT_EQ(SecondAfter, SecondBefore);

	const auto Cancelled = Durin::CaptureMountedAssetPackageSnapshot([] { return true; });
	EXPECT_EQ(Cancelled.Status, Durin::EAssetPackageSnapshotStatus::Cancelled);
	EXPECT_TRUE(Cancelled.Packages.empty());
}

#endif

TEST(FPackageAssetTests, PackageSavesRejectReadOnlyContentMounts)
{
	InitializeAssetTests();
	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "ReadOnlyPackageSave";
	Durin::Testing::RemoveTestWorkDirectory(Root);
	std::filesystem::create_directories(Root);
	const std::array Definitions{
		Durin::FMountPoint{
			.VirtualRoot = "/ReadOnly/",
			.Owner = Durin::EMountOwner::Extension,
			.Root = Root,
			.ContentPath = ".",
			.bAutoScan = true,
			.bContentWritable = false}};
	Durin::Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();

	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/ReadOnly/Blocked", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Durin::DPackage* Package = Asset->GetPackage();
	const Durin::FSavePackageResult BundleSaved = Durin::SavePackages(
			std::span<Durin::DPackage* const>(&Package, 1), {}).Result;
	EXPECT_TRUE(BundleSaved.Error && BundleSaved.Error->Is({"AssetMutation", "ReadOnlyMode"}));
	EXPECT_NE((BundleSaved.Error ? BundleSaved.Error->ToString() : std::string{}).find("Content mount /ReadOnly/ is read-only."), std::string::npos);
	const auto Saved = Durin::SavePackageDetailed(Package);
	EXPECT_FALSE(Saved);
	EXPECT_TRUE(Saved.Error && Saved.Error->Is({"AssetMutation", "ReadOnlyMode"}));
	ASSERT_TRUE(Saved.Error);
	EXPECT_TRUE(Saved.Error->Is({"AssetMutation", "ReadOnlyMode"}));
	EXPECT_EQ(Saved.Error->GetMessage(), "Content mount /ReadOnly/ is read-only.");
	EXPECT_FALSE(std::filesystem::exists(Root / "Blocked.dasset"));
	EXPECT_TRUE(Durin::UnloadPackage(
		Package,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FPackageAssetTests, ExplicitObjectLoadScopePreservesExistingResidency)
{
	InitializeAssetTests();
	Durin::FPackagePath ExistingPath;
	Durin::FPackagePath IntroducedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/ExistingOwnership", ExistingPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/IntroducedOwnership", IntroducedPath));

	DPackageAssetForTest* Existing = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(ExistingPath, Existing));
	ASSERT_TRUE(Durin::SavePackage(Existing->GetPackage()));
	Durin::FPackageLoadTransaction Scope;

	DPackageAssetForTest* Introduced = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(IntroducedPath, Introduced));
	ASSERT_TRUE(Durin::SavePackage(Introduced->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(IntroducedPath));
	{
		auto LoadedValue = Scope.LoadObjectDetailed<DPackageAssetForTest>(MakeFormerMainObjectPath(IntroducedPath));
		Introduced = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	{
		auto LoadedValue = Scope.LoadObjectDetailed<DPackageAssetForTest>(MakeFormerMainObjectPath(ExistingPath));
		Existing = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_TRUE(Scope.Unload());

	EXPECT_EQ(Durin::FindResidentPackage(ExistingPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(IntroducedPath), nullptr);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(ExistingPath));
}

TEST(FPackageAssetTests, ExplicitLoadScopePreservesTransientReferencesAndRetriesAsBatch)
{
	InitializeAssetTests();
	Durin::FPackagePath OwnerPath, TargetPath, PeerPath, FreePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SnapshotOwner", OwnerPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SnapshotTarget", TargetPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SnapshotPeer", PeerPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SnapshotFree", FreePath));
	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->SetFlags(Durin::EObjectFlags::Standalone);
	Durin::FPackageLoadTransaction Scope;
	DPackageAssetForTest* Target = nullptr;
	DPackageAssetForTest* Peer = nullptr;
	DPackageAssetForTest* Free = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(PeerPath, Peer));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(FreePath, Free));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	ASSERT_TRUE(Durin::SavePackage(Peer->GetPackage()));
	ASSERT_TRUE(Durin::SavePackage(Free->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(PeerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(FreePath));
	{
		auto LoadedValue = Scope.LoadObjectDetailed<DPackageAssetForTest>(MakeFormerMainObjectPath(TargetPath));
		Target = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	{
		auto LoadedValue = Scope.LoadObjectDetailed<DPackageAssetForTest>(MakeFormerMainObjectPath(PeerPath));
		Peer = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	{
		auto LoadedValue = Scope.LoadObjectDetailed<DPackageAssetForTest>(MakeFormerMainObjectPath(FreePath));
		Free = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	// These live edges are deliberately absent from the disk dependency metadata.
	Owner->ExternalReference = Target;
	Target->ExternalReference = Peer;
	Peer->ExternalReference = Target;
	Durin::TWeakObjectPtr<DPackageAssetForTest> WeakTarget(Target), WeakPeer(Peer);
	EXPECT_FALSE(Scope.Unload());
	ASSERT_EQ(WeakTarget.Get(), Target);
	ASSERT_EQ(WeakPeer.Get(), Peer);
	EXPECT_EQ(Owner->ExternalReference.Get(), Target);
	EXPECT_FALSE(Target->IsGarbage());
	EXPECT_FALSE(Target->GetPackage()->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
	EXPECT_FALSE(Peer->GetPackage()->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
	EXPECT_EQ(Durin::FindResidentPackage(FreePath), nullptr);
	Owner->ExternalReference = nullptr;
	EXPECT_TRUE(Scope.Unload());
	EXPECT_FALSE(WeakTarget.IsValid());
	EXPECT_FALSE(WeakPeer.IsValid());
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath, Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FPackageAssetTests, ExplicitSoftLoadScopeTransfersSuccessAndReleasesOnAbort)
{
	InitializeAssetTests();
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ScopedSoft", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	TSoftObjectPtr<DPackageAssetForTest> Soft(MakeFormerMainObjectPath(Path));
	{
		FPackageLoadTransaction Scope;
		{
			auto LoadedValue = Scope.LoadObjectDetailed<DPackageAssetForTest>(Soft.ToSoftObjectPath());
			Asset = LoadedValue.value_or(nullptr);
			ASSERT_TRUE(LoadedValue);
		}
		EXPECT_EQ(Soft.Get(), Asset);
		ASSERT_TRUE(Scope.Unload());
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		EXPECT_EQ(Soft.Get(), nullptr);
	}
	{
		FPackageLoadTransaction Scope;
		{
			auto LoadedValue = Scope.LoadObjectDetailed<DPackageAssetForTest>(Soft.ToSoftObjectPath());
			Asset = LoadedValue.value_or(nullptr);
			ASSERT_TRUE(LoadedValue);
		}
	}
	EXPECT_NE(FindResidentPackage(Path), nullptr);
	EXPECT_EQ(Soft.Get(), Asset);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST(FPackageAssetTests, ExplicitLoadScopeOwnsOnlyItsLoadClosureAndKeepsReplacementIdentity)
{
	InitializeAssetTests();
	Durin::FPackagePath RootPath, DependencyPath, OtherPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/ScopedRoot", RootPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/ScopedDependency", DependencyPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/ScopedOther", OtherPath));
	DPackageAssetForTest* Root = nullptr;
	DPackageAssetForTest* Dependency = nullptr;
	DPackageAssetForTest* Other = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	ASSERT_TRUE(Durin::SavePackage(Dependency->GetPackage()));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(RootPath, Root));
	Root->ExternalReference = Dependency;
	ASSERT_TRUE(Durin::SavePackage(Root->GetPackage()));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OtherPath, Other));
	ASSERT_TRUE(Durin::SavePackage(Other->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RootPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OtherPath));
	Durin::FPackageLoadTransaction Scope;
	Durin::DPackage* Loaded = nullptr;
	{
		auto LoadedValue = Scope.LoadPackageDetailed(RootPath);
		Loaded = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Durin::FindResidentPackage(DependencyPath), nullptr);
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadPackage(OtherPath, nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Other = Durin::Cast<DPackageAssetForTest>(Loaded->GetTopLevelAssets()[0]);
	ASSERT_NE(Other, nullptr);
	Durin::TStrongObjectPtr<DPackageAssetForTest> OtherOwner(Other);
	Root = Durin::Cast<DPackageAssetForTest>(
		Durin::FindResidentPackage(RootPath)->GetTopLevelAssets()[0]);
	ASSERT_NE(Root, nullptr);
	Root->GetPackage()->MarkDirty();
	EXPECT_FALSE(Scope.Unload());
	EXPECT_NE(Durin::FindResidentPackage(DependencyPath), nullptr);
	Root->GetPackage()->ClearDirty();
	Other->ExternalReference = Root;
	EXPECT_FALSE(Scope.Unload());
	EXPECT_EQ(Other->ExternalReference.Get(), Root);
	EXPECT_FALSE(Root->GetPackage()->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
	Other->ExternalReference = nullptr;
	ASSERT_TRUE(Scope.Unload());
	EXPECT_EQ(Durin::FindResidentPackage(RootPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(DependencyPath), nullptr);
	EXPECT_NE(Durin::FindResidentPackage(OtherPath), nullptr);
	// A scope neither owns already-resident packages nor a later replacement.
	{
		auto LoadedValue = Scope.LoadPackageDetailed(OtherPath);
		Loaded = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	{
		auto LoadedValue = Scope.LoadPackageDetailed(RootPath);
		Loaded = LoadedValue.value_or(nullptr);
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RootPath));
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadPackage(RootPath, nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_TRUE(Scope.Unload());
	EXPECT_NE(Durin::FindResidentPackage(RootPath), nullptr);
	EXPECT_NE(Durin::FindResidentPackage(OtherPath), nullptr);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(RootPath));
	EXPECT_TRUE(Scope.Unload());
	OtherOwner.Reset();
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(OtherPath));
}

TEST(FPackageAssetTests, RejectsInvalidPaths)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	EXPECT_FALSE(Durin::FPackagePath::TryCreate("TestAssets/Relative", Path));
	EXPECT_FALSE(Durin::FPackagePath::TryCreate("/TestAssets/../Escape", Path));
	EXPECT_FALSE(Durin::FPackagePath::TryCreate("/Unknown/Asset", Path));
	EXPECT_FALSE(Durin::FPackagePath::TryCreate("/TestAssets/With.dasset", Path));
}

TEST(FPackageAssetTests, RejectsSavingCppPackages)
{
	InitializeAssetTests();
	Durin::DPackage* Package = Durin::FindOrCreateCppPackage("AssetTests");
	ASSERT_NE(Package, nullptr);
	{
		const auto Report = Durin::SavePackageDetailed(Package);
		EXPECT_FALSE(Report);
		EXPECT_TRUE(Report.Error && Report.Error->Is(Durin::AssetWriteErrors::InvalidData));
	}
}

TEST(FPackageAssetTests, OnlyPersistentSaveBroadcastsPackageSaved)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SaveFence", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Package = Asset->GetPackage();
	Durin::Testing::FScopedPackageNotificationCount Saved(Durin::OnPackageSaved(), Package);
	Package->MarkDirty();
	Package->ClearDirty();
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 0);
	Package->MarkDirty();
	ASSERT_TRUE(Durin::SavePackage(Package));
	EXPECT_EQ(Saved.Count, 1);
	EXPECT_FALSE(Package->IsDirty());
}

TEST(FPackageAssetTests, SequentialPackageSavesPublishEarlierPackagesBeforeLaterFailure)
{
	InitializeAssetTests();
	Durin::FPackagePath FirstPath;
	Durin::FPackagePath BlockedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/Stage0First", FirstPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/Stage0Blocked/Second", BlockedPath));

	DPackageAssetForTest* First = nullptr;
	DPackageAssetForTest* Second = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(FirstPath, First));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(BlockedPath, Second));
	First->Value = 1;
	Second->Value = 2;

	const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory() / "Assets";
	const std::filesystem::path Blocker = Root / "Stage0Blocked";
	{
		std::ofstream Stream(Blocker);
		ASSERT_TRUE(Stream.is_open());
		Stream << "blocks destination directory creation";
	}

	ASSERT_TRUE(Durin::SavePackage(First->GetPackage()));
	auto SecondResult = Durin::SavePackageDetailed(Second->GetPackage());
	EXPECT_TRUE(SecondResult.Error && SecondResult.Error->Is({"File", "IoError"}));

	EXPECT_TRUE(std::filesystem::is_regular_file(Root / "Stage0First.dasset"));
	EXPECT_NE(Durin::FindPackageExact(FirstPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(FirstPath), First->GetPackage());
	EXPECT_FALSE(First->GetPackage()->IsNewlyCreated());
	EXPECT_FALSE(First->GetPackage()->IsDirty());

	EXPECT_FALSE(std::filesystem::exists(Root / "Stage0Blocked" / "Second.dasset"));
	EXPECT_EQ(Durin::FindPackageExact(BlockedPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(BlockedPath), Second->GetPackage());
	EXPECT_TRUE(Second->GetPackage()->IsNewlyCreated());
	EXPECT_TRUE(Second->GetPackage()->IsDirty());

	ASSERT_TRUE(std::filesystem::remove(Blocker));
	ASSERT_TRUE(Durin::SavePackage(Second->GetPackage()));
	EXPECT_EQ(Durin::FindResidentPackage(BlockedPath), Second->GetPackage());
	EXPECT_FALSE(Second->GetPackage()->IsNewlyCreated());
	EXPECT_TRUE(Durin::FindPackageExact(BlockedPath));
}

TEST(FPackageAssetTests, BatchRegistryFailureKeepsEarlierSuccessAndCurrentContent)
{
	InitializeAssetTests();
	Durin::FPackagePath ExistingPath;
	Durin::FPackagePath NewPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/AtomicBundleExisting", ExistingPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/AtomicBundleNew", NewPath));

	DPackageAssetForTest* Existing = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(ExistingPath, Existing));
	Existing->Value = 11;
	ASSERT_TRUE(Durin::SavePackage(Existing->GetPackage()));
	const Durin::FPackageData ExistingRegistry =
		*Durin::FindPackageExact(ExistingPath);
	Durin::FByteBuffer ExistingBytes;
	auto ExistingBytesRead = Durin::FFileHelper::LoadFileToArray(ExistingRegistry.PhysicalPath);
	ASSERT_TRUE(ExistingBytesRead) << ExistingBytesRead.error().GetMessage();
	ExistingBytes = std::move(*ExistingBytesRead);

	DPackageAssetForTest* Added = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(NewPath, Added));
	Added->Value = 22;
	Existing->Value = 33;
	Existing->MarkPackageDirty();
	const std::array Packages = {
		Existing->GetPackage(),
		Added->GetPackage()
	};
	const auto Batch = ([&] { Durin::Testing::FScopedPackageSaveFault Fault([](Durin::Testing::EPackageSaveFaultPoint Phase, size_t Index) {
			 return Index == 1 && Phase == Durin::Testing::EPackageSaveFaultPoint::PublishRegistry;
		 }); return Durin::SavePackages(
		Packages, {}); }());
	EXPECT_EQ(Batch.SavedPackages, std::vector{ExistingPath});
	EXPECT_EQ(Batch.FailedPackage, NewPath);
	const auto& Result = Batch.Result;
	EXPECT_TRUE(Result.Error && Result.Error->Is(Durin::AssetWriteErrors::StaleData));
	EXPECT_EQ(Result.Effect,
		Durin::ESavePackageEffect::ContentCommittedProjectionPending);

	Durin::FByteBuffer CommittedBytes;
	auto CommittedBytesRead = Durin::FFileHelper::LoadFileToArray(ExistingRegistry.PhysicalPath);
	ASSERT_TRUE(CommittedBytesRead) << CommittedBytesRead.error().GetMessage();
	CommittedBytes = std::move(*CommittedBytesRead);
	EXPECT_NE(CommittedBytes, ExistingBytes);
	EXPECT_NE(*Durin::FindPackageExact(ExistingPath), ExistingRegistry);
	EXPECT_FALSE(Durin::IsAssetRegistryProjectionFenced(ExistingPath));
	EXPECT_TRUE(Durin::IsAssetRegistryProjectionFenced(NewPath));
	EXPECT_EQ(Durin::FindPackageExact(NewPath), nullptr);
	EXPECT_TRUE(std::filesystem::exists(
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "AtomicBundleNew.dasset"
	));
	EXPECT_FALSE(Existing->GetPackage()->IsDirty());
	EXPECT_FALSE(Added->GetPackage()->IsDirty());
	EXPECT_EQ(Durin::FindResidentPackage(NewPath), Added->GetPackage());
	EXPECT_FALSE(Added->GetPackage()->IsNewlyCreated());
	const uint64 RevisionBeforeCommit = Durin::GetAssetCatalogRevision();
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	EXPECT_EQ(Durin::GetAssetCatalogRevision(), RevisionBeforeCommit + 1);
	EXPECT_TRUE(Durin::FindPackageExact(ExistingPath));
	EXPECT_TRUE(Durin::FindPackageExact(NewPath));
	ASSERT_TRUE(Durin::UnloadPackage(Added->GetPackage(), Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FPackageAssetTests, OrdinaryV8SavesAreDeterministic)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/OrdinaryV8Policy", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Value = 41;
	auto InitialSave = Durin::SavePackageDetailed(Asset->GetPackage());
	ASSERT_TRUE(InitialSave) << (InitialSave.Error ? InitialSave.Error->ToString() : std::string{});

	const Durin::FPackageData Current = *Durin::FindPackageExact(Path);
	ASSERT_EQ(Current.FormatVersion, Durin::OrdinaryAssetPackageWriterVersion);
	Durin::FByteBuffer FirstBytes;
	auto FirstBytesRead = Durin::FFileHelper::LoadFileToArray(Current.PhysicalPath);
	ASSERT_TRUE(FirstBytesRead) << FirstBytesRead.error().GetMessage();
	FirstBytes = std::move(*FirstBytesRead);
	Durin::FByteBuffer FirstSerialization;
	Durin::FByteBuffer SecondSerialization;
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(
		Asset->GetPackage(), FirstSerialization));
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(
		Asset->GetPackage(), SecondSerialization));
	EXPECT_EQ(FirstSerialization, SecondSerialization);
	EXPECT_EQ(FirstSerialization, FirstBytes);
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	Durin::FByteBuffer RepeatedBytes;
	auto RepeatedBytesRead = Durin::FFileHelper::LoadFileToArray(Current.PhysicalPath);
	ASSERT_TRUE(RepeatedBytesRead) << RepeatedBytesRead.error().GetMessage();
	RepeatedBytes = std::move(*RepeatedBytesRead);
	EXPECT_EQ(RepeatedBytes, FirstBytes);

}

TEST(FPackageAssetTests, LoadsExternalDependenciesAndPreventsPrematureUnload)
{
	InitializeAssetTests();
	Durin::FPackagePath DependencyPath;
	Durin::FPackagePath OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/Dependency", DependencyPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/Owner", OwnerPath));

	DPackageAssetForTest* Dependency = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	Dependency->Label = "Dependency";
	ASSERT_TRUE(Durin::SavePackage(Dependency->GetPackage()));

	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->ExternalReference = Dependency;
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	ASSERT_EQ(Durin::FindPackageExact(OwnerPath)->Dependencies.size(), 1u);
	Durin::TStrongObjectPtr<Durin::DObject> LiveOwner(Owner);
	EXPECT_FALSE(Durin::UnloadPackage(DependencyPath));
	LiveOwner.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));

	DPackageAssetForTest* LoadedOwner = nullptr;
	Durin::FAssetLoadReport LoadReport;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), &LoadReport, &LoadedValueError);
		LoadedOwner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(LoadReport.PackageFileReadCount, 2u);
	ASSERT_NE(LoadedOwner->ExternalReference.Get(), nullptr);
	EXPECT_EQ(LoadedOwner->ExternalReference->GetObjectPath(), "/TestAssets/Dependency.Dependency");
	EXPECT_EQ(Durin::FindResidentPackage(DependencyPath)->FindTopLevelAsset(
		DependencyPath.GetPackageName()), LoadedOwner->ExternalReference.Get());

	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	EXPECT_TRUE(Durin::FindPackageExact(OwnerPath));
	EXPECT_TRUE(Durin::FindPackageExact(DependencyPath));
}

TEST(FPackageAssetTests, RuntimeStrongReferencePreventsUnloadAndRestoresResidency)
{
	InitializeAssetTests();
	Durin::FPackagePath TargetPath, OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/RuntimeUnloadTarget", TargetPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/RuntimeUnloadOwner", OwnerPath));

	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	Durin::DPackage* TargetPackage = Target->GetPackage();

	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->SetFlags(Durin::EObjectFlags::Standalone);
	Owner->ExternalReference = Target;
	const auto Result =
		Durin::UnloadPackage(TargetPath);
	ASSERT_FALSE(Result);
	EXPECT_TRUE(Result.error().Is(Durin::AssetLoadErrors::InUse));
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), TargetPackage);
	EXPECT_FALSE(TargetPackage->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
	EXPECT_FALSE(TargetPackage->IsGarbage());
	EXPECT_EQ(Owner->ExternalReference.Get(), Target);

	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(
		OwnerPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetPath));
}

TEST(FPackageAssetTests, RejectsTruncatedPackagesWithoutCachingPartialObjects)
{
	std::optional<Durin::UnifiedError::FError> ResultError;
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/Corrupt", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));

	const std::filesystem::path File = Durin::Testing::GetTestWorkDirectory() / "Assets" / "Corrupt.dasset";
	std::filesystem::resize_file(File, 12);
	Durin::DObject* Loaded = nullptr;
	const auto Result = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &ResultError);
	Loaded = Result;
	EXPECT_FALSE(Result);
	EXPECT_FALSE(Result);
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
}

TEST(FPackageAssetTests, RepeatedRenameKeepsSavedAliasesResolvable)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath First, Second, Third;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RepeatedA", First));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RepeatedB", Second));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RepeatedC", Third));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(First, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(RenameAssetForTest(First, Second));
	ASSERT_TRUE(RenameAssetForTest(Second, Third));
	EXPECT_EQ(Durin::ResolvePackagePathForOperation(First).FinalPath, Third);
	EXPECT_EQ(Durin::ResolvePackagePathForOperation(Second).FinalPath, Third);
	EXPECT_EQ(Asset->GetPackage()->GetPackagePathIdentity(), Third);
	EXPECT_EQ(Asset->GetName(), Third.GetPackageName());
#else
	GTEST_SKIP() << "Object rename requires Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, RenameSavesMountedReferencersToNewIdentity)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	Durin::FPackagePath OldPath, NewPath, OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/MoveDependency", OldPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RenamedDependency", NewPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/MoveOwner", OwnerPath));
	DPackageAssetForTest* Dependency = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OldPath, Dependency));
	ASSERT_TRUE(Durin::SavePackage(Dependency->GetPackage()));
	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->ExternalReference = Dependency;
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));

	ASSERT_TRUE(RenameAssetForTest(OldPath, NewPath));
	const Durin::FPackageCatalogEntry OwnerData = Durin::FindPackageExact(OwnerPath);
	ASSERT_NE(OwnerData, nullptr);
	EXPECT_NE(std::ranges::find(OwnerData->Dependencies, NewPath), OwnerData->Dependencies.end());
	EXPECT_EQ(std::ranges::find(OwnerData->Dependencies, OldPath), OwnerData->Dependencies.end());
	EXPECT_EQ(Dependency->GetName(), NewPath.GetPackageName());
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, PackageRemovalValidatesEveryResidentBeforeRetiringAny)
{
	InitializeAssetTests();
	Durin::FPackagePath FirstPath, SecondPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RemovalFirst", FirstPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RemovalSecond", SecondPath));
	DPackageAssetForTest* First = nullptr;
	DPackageAssetForTest* Second = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(FirstPath, First));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(SecondPath, Second));
	ASSERT_TRUE(Durin::SavePackage(First->GetPackage()));
	ASSERT_TRUE(Durin::SavePackage(Second->GetPackage()));
	const std::array Packages{*Durin::FindPackageExact(FirstPath), *Durin::FindPackageExact(SecondPath)};
	const uint64 Revision = Durin::GetAssetCatalogRevision();
	Second->GetPackage()->MarkDirty();
	{
		const auto Failure = Durin::ReleasePackagesForRemoval(Packages, Revision);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(Durin::AssetWriteErrors::InUse)) << Failure.error().ToString();
	}
	EXPECT_EQ(Durin::FindResidentPackage(FirstPath), First->GetPackage());
	EXPECT_EQ(Durin::FindResidentPackage(SecondPath), Second->GetPackage());
	EXPECT_EQ(Durin::GetAssetCatalogRevision(), Revision);
	EXPECT_TRUE(std::filesystem::exists(Packages.front().PhysicalPath));
	EXPECT_TRUE(std::filesystem::exists(Packages.back().PhysicalPath));
}

TEST(FPackageAssetTests, PackageRemovalRejectsNativeAndUnsavedLiveReferencesBeforeRetiringBatch)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath FirstPath, SecondPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/RemovalLiveFirst", FirstPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/RemovalLiveSecond", SecondPath));
	DPackageAssetForTest *First = nullptr, *Second = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FirstPath, First));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SecondPath, Second));
	ASSERT_TRUE(SavePackage(First->GetPackage()));
	ASSERT_TRUE(SavePackage(Second->GetPackage()));
	const std::array Packages{*FindPackageExact(FirstPath), *FindPackageExact(SecondPath)};
	const uint64 Revision = GetAssetCatalogRevision();
	Durin::Testing::FScopedPackageNotificationCount Deleted(OnPackageDeleted(), First->GetPackage());
	TStrongObjectPtr<DObject> NativeOwner(Second);
	{
		const auto Failure = ReleasePackagesForRemoval(Packages, Revision);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(AssetWriteErrors::InUse)) << Failure.error().ToString();
	}
	EXPECT_FALSE(First->IsGarbage());
	EXPECT_FALSE(Second->IsGarbage());
	NativeOwner.Reset();
	Second->ExternalReference = First; // Deliberately absent from the saved reference index.
	{
		const auto Failure = ReleasePackagesForRemoval(std::span{Packages}.first(1), Revision);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(AssetWriteErrors::InUse)) << Failure.error().ToString();
	}
	EXPECT_FALSE(First->IsGarbage());
	EXPECT_TRUE(std::filesystem::exists(Packages.front().PhysicalPath));
	// Both graphs can still be deleted together; their internal edge is allowed.
	EXPECT_EQ(Deleted.Count, 0);
	ASSERT_TRUE(ReleasePackagesForRemoval(Packages, Revision));
	EXPECT_EQ(Deleted.Count, 1);
	EXPECT_EQ(FindResidentPackage(FirstPath), nullptr);
	EXPECT_EQ(FindResidentPackage(SecondPath), nullptr);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(FirstPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(SecondPath));
}

TEST(FPackageAssetTests, PackageRemovalReleasesInternalReferencesAndPublishesOnlyAbsentFiles)
{
	InitializeAssetTests();
	Durin::FPackagePath TargetPath, OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RemovalTarget", TargetPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/RemovalOwner", OwnerPath));
	DPackageAssetForTest* Target = nullptr;
	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(Durin::SavePackage(Target->GetPackage()));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->ExternalReference = Target;
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	const std::array Packages{*Durin::FindPackageExact(TargetPath), *Durin::FindPackageExact(OwnerPath)};
	const uint64 Revision = Durin::GetAssetCatalogRevision();
	{
		const auto Failure = Durin::ReleasePackagesForRemoval(Packages, Revision + 1);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(Durin::AssetWriteErrors::StaleData)) << Failure.error().ToString();
	}
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), Target->GetPackage());
	ASSERT_TRUE(Durin::ReleasePackagesForRemoval(Packages, Revision));
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(OwnerPath), nullptr);
	{
		const auto Failure = Durin::PublishPackageRemoval(Packages, Revision);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(Durin::AssetWriteErrors::StaleData)) << Failure.error().ToString();
	}
	EXPECT_EQ(Durin::GetAssetCatalogRevision(), Revision);
	EXPECT_NE(Durin::FindPackageExact(TargetPath), nullptr);
	for (const auto& Package : Packages)
	{
		std::error_code Ec;
		ASSERT_TRUE(std::filesystem::remove(Package.PhysicalPath, Ec));
		ASSERT_FALSE(Ec);
	}
	ASSERT_TRUE(Durin::PublishPackageRemoval(Packages, Revision));
	EXPECT_EQ(Durin::FindPackageExact(TargetPath), nullptr);
	EXPECT_EQ(Durin::FindPackageExact(OwnerPath), nullptr);
}

TEST(FPackageAssetTests, DeletesUnreferencedAssetAndRegistryEntry)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/DeleteMe", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	const std::filesystem::path File = Durin::Testing::GetTestWorkDirectory() / "Assets" / "DeleteMe.dasset";
	ASSERT_TRUE(std::filesystem::exists(File));

	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
	EXPECT_FALSE(std::filesystem::exists(File));
	EXPECT_EQ(Durin::FindPackageExact(Path), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
}

TEST(FPackageAssetTests, UnloadsAndDeletesLoadedUnreferencedAsset)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/LoadedDelete", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	EXPECT_NE(Durin::FindResidentPackage(Path), nullptr);

	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
	EXPECT_EQ(Durin::FindPackageExact(Path), nullptr);
	EXPECT_FALSE(std::filesystem::exists(
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "LoadedDelete.dasset"
	));
}

TEST(FPackageAssetTests, RejectsDeletingReferencedAssetWithoutChangingDisk)
{
	InitializeAssetTests();
	Durin::FPackagePath DependencyPath, OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/DeleteDependency", DependencyPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/DeleteOwner", OwnerPath));
	DPackageAssetForTest* Dependency = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	ASSERT_TRUE(Durin::SavePackage(Dependency->GetPackage()));
	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->ExternalReference = Dependency;
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));

	const auto References = Durin::CaptureAssetReferenceIndex().FindReferencers(DependencyPath);
	ASSERT_EQ(References.size(), 1u);
	EXPECT_EQ(References.front().SourcePackage, OwnerPath);
	{
		const auto Failure = Durin::Testing::RemoveAssetPackageForTests(DependencyPath);
		ASSERT_FALSE(Failure);
		EXPECT_TRUE(Failure.error().Is(Durin::AssetWriteErrors::InUse)) << Failure.error().ToString();
	}
	EXPECT_NE(Durin::FindResidentPackage(DependencyPath), nullptr);
	EXPECT_NE(Durin::FindPackageExact(DependencyPath), nullptr);
	EXPECT_TRUE(std::filesystem::exists(
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "DeleteDependency.dasset"
	));
}

TEST(FPackageAssetTests, PackageInspectionDoesNotLeaveTemporaryDependenciesLoaded)
{
	InitializeAssetTests();
	Durin::FPackagePath DependencyPath, OwnerPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/AnalysisDependency", DependencyPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/AnalysisOwner", OwnerPath));
	DPackageAssetForTest* Dependency = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	ASSERT_TRUE(Durin::SavePackage(Dependency->GetPackage()));
	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->ExternalReference = Dependency;
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));

	Durin::FAssetPackageInspection Inspection;
	const auto Data = Durin::FindPackageExact(OwnerPath);
	ASSERT_TRUE(Data);
	ASSERT_TRUE(Durin::InspectAssetPackage(Data->PhysicalPath, OwnerPath, Inspection));
	EXPECT_EQ(Durin::FindResidentPackage(OwnerPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(DependencyPath), nullptr);
}

TEST(FPackageAssetTests, LegacyPackageIsExplicitlyUnsupportedWithoutCatalogMutation)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/LegacyVersion", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	const Durin::FPackageCatalogEntry BeforeRefresh =
		Durin::FindPackageExact(Path);
	ASSERT_TRUE(BeforeRefresh);
	const auto File = Durin::Testing::GetTestWorkDirectory() / "Assets" / "LegacyVersion.dasset";
	const std::array<std::byte, 8> LegacyPackage{
		std::byte{0x44}, std::byte{0x41}, std::byte{0x53}, std::byte{0x54},
		std::byte{0x05}, std::byte{}, std::byte{}, std::byte{}};
	WriteTestBytes(File, LegacyPackage);
	Durin::DObject* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(Durin::PackageReadErrors::UnsupportedVersion));
	}
	EXPECT_EQ(Loaded, nullptr);
	const Durin::FAssetCatalogRefreshResult Refresh =
		Durin::RefreshAssetRegistry();
	EXPECT_FALSE(Refresh);
	EXPECT_FALSE(Refresh.bCatalogComplete);
	EXPECT_TRUE(Refresh.bRetainedPriorRevision);
	EXPECT_EQ(Refresh.PriorRevision, BeforeRefresh.Revision);
	EXPECT_EQ(Refresh.ResultingRevision, BeforeRefresh.Revision);
	const Durin::FPackageCatalogEntry AfterRefresh =
		Durin::FindPackageExact(Path);
	ASSERT_TRUE(AfterRefresh);
	EXPECT_EQ(AfterRefresh.Revision, BeforeRefresh.Revision);
	EXPECT_EQ(AfterRefresh.Data, BeforeRefresh.Data);
	EXPECT_TRUE(std::ranges::any_of(
		Refresh.Errors,
		[](const Durin::FAssetRegistryResult& Error) {
			return Error.Error == Durin::EAssetRegistryError::UnsupportedVersion;
		}
	));
}

TEST(FPackageAssetTests, ManualScanMountsRequireExplicitAdmissionBeforeLoading)
{
	InitializeAssetTests();
	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "Assets";
	const std::array Definitions{
		Durin::FMountPoint{
			.VirtualRoot = "/TestAssets/",
			.Owner = Durin::EMountOwner::Test,
			.Root = Root,
			.ContentPath = ".",
			.bAutoScan = false,
			.bContentWritable = true
		}
	};
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/ManualScanAsset", Path
	));
	{
		std::optional<Durin::UnifiedError::FError> MissingError;
		Durin::Testing::FScopedMountRegistryFixture Mounts(Definitions);
		ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
		DPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
		ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));

		const Durin::FAssetCatalogRefreshResult ManualRefresh =
			Durin::RefreshAssetRegistry(
				Durin::EAssetRegistryScanMode::FullValidation);
		ASSERT_TRUE(ManualRefresh);
		EXPECT_EQ(ManualRefresh.CatalogStats.Enumerated, 0u);
		EXPECT_FALSE(Durin::FindPackageExact(Path));

		Durin::DObject* Loaded = nullptr;
		Durin::FAssetLoadReport MissingReport;
		const auto Missing =
			Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &MissingReport, &MissingError);
			Loaded = Missing;
		EXPECT_FALSE(Missing);

		EXPECT_EQ(MissingReport.RequestedPath, Path);
		EXPECT_EQ(MissingReport.CatalogRevision,
			Durin::GetAssetCatalogRevision());
		EXPECT_EQ(MissingReport.PackageFileReadCount, 0u);
		EXPECT_EQ(Loaded, nullptr);

		ASSERT_TRUE(Durin::AdmitAssetPackageToCatalog(Path));
		ASSERT_TRUE(Durin::FindPackageExact(Path));
		Durin::FAssetLoadReport LoadReport;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadReport, &LoadedValueError);
			Loaded = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		EXPECT_NE(Loaded, nullptr);
		EXPECT_EQ(LoadReport.RequestedPath, Path);
		EXPECT_EQ(LoadReport.FinalPath, Path);
		EXPECT_EQ(LoadReport.CatalogRevision,
			Durin::GetAssetCatalogRevision());

		EXPECT_EQ(LoadReport.PackageFileReadCount, 1u);
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	}

	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
}

TEST(FPackageAssetTests, PersistentRegistryReconcilesChangesAndRecoversFromInvalidCache)
{
	InitializeAssetTests();
	const auto WorkRoot = Durin::Testing::GetTestWorkDirectory() / "RegistryReconciliation";
	const auto OriginalAssets = Durin::Testing::GetTestWorkDirectory() / "Assets";
	const auto ContentA = WorkRoot / "ContentA";
	const auto ContentB = WorkRoot / "ContentB";
	const auto CacheRoot = WorkRoot / "DerivedDataCache";
	Durin::Testing::RemoveTestWorkDirectory(WorkRoot);
	std::filesystem::create_directories(ContentA);
	auto CreateIdentityBoundFixture = [&](std::string_view Name) {
		Durin::FPackagePath Path;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(
			std::format("/TestAssets/{}", Name), Path));
		DPackageAssetForTest* Asset = nullptr;
		EXPECT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
		EXPECT_TRUE(Durin::SavePackage(Asset->GetPackage()));
		EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		return OriginalAssets / std::format("{}.dasset", Name);
	};
	const auto AlphaFixture = CreateIdentityBoundFixture("Alpha");
	const auto BetaFixture = CreateIdentityBoundFixture("Beta");
	const auto GammaFixture = CreateIdentityBoundFixture("Gamma");
	const auto DeltaFixture = CreateIdentityBoundFixture("Delta");
	std::filesystem::copy_file(AlphaFixture, ContentA / "Alpha.dasset");
	std::filesystem::copy_file(BetaFixture, ContentA / "Beta.dasset");
	Durin::Testing::RegisterMountPointForTests("/TestAssets/", ContentA.generic_string() + "/");
	Durin::FPaths::SetDerivedDataCacheDirForTests(CacheRoot.generic_string());
	const uint64 RevisionBeforeInitialScan =
		Durin::GetAssetCatalogRevision();
	const auto InitialRefresh = Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(InitialRefresh);
	EXPECT_GT(InitialRefresh.ResultingRevision, RevisionBeforeInitialScan);
	EXPECT_EQ(InitialRefresh.CatalogStats.Enumerated, 2u);
	EXPECT_EQ(InitialRefresh.CatalogStats.Reparsed, 2u);
	EXPECT_EQ(InitialRefresh.CatalogStats.HeaderReadAttempts, 2u);
	EXPECT_GT(InitialRefresh.CatalogStats.HeaderBytesRead, 0u);
	EXPECT_GE(InitialRefresh.CatalogStats.DurationMilliseconds, 0.0);
	EXPECT_EQ(Durin::CaptureAssetCatalogSnapshot().Assets.size(), 2u);
	const auto CacheFile = CacheRoot / "AssetRegistry" / "Registry.bin";
	Durin::FByteBuffer FirstCache;
	auto FirstCacheRead = Durin::FFileHelper::LoadFileToArray(CacheFile);
	ASSERT_TRUE(FirstCacheRead) << FirstCacheRead.error().GetMessage();
	FirstCache = std::move(*FirstCacheRead);

	const uint64 StableRevision = Durin::GetAssetCatalogRevision();
	const auto StableRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(StableRefresh);
	EXPECT_EQ(StableRefresh.ResultingRevision, StableRevision);
	EXPECT_EQ(StableRefresh.CatalogStats.Reused, 2u);
	EXPECT_EQ(StableRefresh.CatalogStats.Reparsed, 0u);
	EXPECT_EQ(StableRefresh.CatalogStats.HeaderReadAttempts, 0u);
	EXPECT_EQ(StableRefresh.CatalogStats.HeaderBytesRead, 0u);
	EXPECT_GE(StableRefresh.CatalogStats.DurationMilliseconds, 0.0);
	Durin::FByteBuffer SecondCache;
	auto SecondCacheRead = Durin::FFileHelper::LoadFileToArray(CacheFile);
	ASSERT_TRUE(SecondCacheRead) << SecondCacheRead.error().GetMessage();
	SecondCache = std::move(*SecondCacheRead);
	EXPECT_EQ(SecondCache, FirstCache);

	const auto Alpha = ContentA / "Alpha.dasset";
	std::filesystem::last_write_time(Alpha, std::filesystem::last_write_time(Alpha) + std::chrono::seconds(2));
	const auto ChangedRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(ChangedRefresh);
	EXPECT_GT(ChangedRefresh.ResultingRevision, StableRevision);
	EXPECT_EQ(ChangedRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(ChangedRefresh.CatalogStats.Reparsed, 1u);
	EXPECT_EQ(ChangedRefresh.CatalogStats.HeaderReadAttempts, 1u);
	EXPECT_GT(ChangedRefresh.CatalogStats.HeaderBytesRead, 0u);
	EXPECT_GE(ChangedRefresh.CatalogStats.DurationMilliseconds, 0.0);

	std::filesystem::copy_file(GammaFixture, ContentA / "Gamma.dasset");
	std::filesystem::remove(ContentA / "Beta.dasset");
	const auto AddedRemovedRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(AddedRemovedRefresh);
	EXPECT_EQ(AddedRemovedRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(AddedRemovedRefresh.CatalogStats.Reparsed, 1u);
	EXPECT_EQ(AddedRemovedRefresh.CatalogStats.Removed, 1u);
	EXPECT_EQ(Durin::CaptureAssetCatalogSnapshot().Assets.size(), 2u);

	std::filesystem::remove(ContentA / "Gamma.dasset");
	std::filesystem::copy_file(DeltaFixture, ContentA / "Delta.dasset");
	const auto RenamedRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(RenamedRefresh);
	EXPECT_EQ(RenamedRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(RenamedRefresh.CatalogStats.Reparsed, 1u);
	EXPECT_EQ(RenamedRefresh.CatalogStats.Removed, 1u);

	const auto FullRefresh = Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(FullRefresh);
	EXPECT_EQ(FullRefresh.CatalogStats.Reused, 0u);
	EXPECT_EQ(FullRefresh.CatalogStats.Reparsed, 2u);
	EXPECT_EQ(FullRefresh.CatalogStats.HeaderReadAttempts, 2u);
	EXPECT_GT(FullRefresh.CatalogStats.HeaderBytesRead, 0u);
	EXPECT_GE(FullRefresh.CatalogStats.DurationMilliseconds, 0.0);
	EXPECT_EQ(Durin::CaptureAssetCatalogSnapshot().Assets.size(), 2u);

	const std::array<std::byte, 3> CorruptCache = {std::byte{1}, std::byte{2}, std::byte{3}};
	WriteTestBytes(CacheFile, CorruptCache);
	const auto CorruptCacheRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(CorruptCacheRefresh);
	EXPECT_EQ(CorruptCacheRefresh.CatalogStats.Reparsed, 2u);
	EXPECT_FALSE(CorruptCacheRefresh.CatalogCacheWarning.empty());

	Durin::FByteBuffer IncompatibleCache;
	auto IncompatibleCacheRead = Durin::FFileHelper::LoadFileToArray(CacheFile);
	ASSERT_TRUE(IncompatibleCacheRead) << IncompatibleCacheRead.error().GetMessage();
	IncompatibleCache = std::move(*IncompatibleCacheRead);
	const uint32 IncompatibleSchema = 99;
	std::memcpy(IncompatibleCache.data() + sizeof(uint32), &IncompatibleSchema, sizeof(IncompatibleSchema));
	WriteTestBytes(CacheFile, IncompatibleCache);
	const auto IncompatibleCacheRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(IncompatibleCacheRefresh);
	EXPECT_EQ(IncompatibleCacheRefresh.CatalogStats.Reparsed, 2u);
	EXPECT_FALSE(IncompatibleCacheRefresh.CatalogCacheWarning.empty());

	std::filesystem::create_directories(ContentB);
	for (const auto& Source : {Alpha, ContentA / "Delta.dasset"})
	{
		const auto Destination = ContentB / Source.filename();
		std::filesystem::copy_file(Source, Destination);
		std::filesystem::last_write_time(Destination, std::filesystem::last_write_time(Source));
	}
	Durin::Testing::RegisterMountPointForTests("/TestAssets/", ContentB.generic_string() + "/");
	const auto RelocatedMountRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(RelocatedMountRefresh);
	EXPECT_EQ(RelocatedMountRefresh.CatalogStats.Reused, 2u);
	EXPECT_EQ(RelocatedMountRefresh.CatalogStats.Reparsed, 0u);

	const auto AdditionalContent = WorkRoot / "AdditionalContent";
	std::filesystem::create_directories(AdditionalContent);
	Durin::Testing::RegisterMountPointForTests("/Additional/", AdditionalContent.generic_string() + "/");
	const auto ManifestRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(ManifestRefresh);
	EXPECT_EQ(ManifestRefresh.CatalogStats.Reparsed, 2u);
	EXPECT_NE(ManifestRefresh.CatalogCacheWarning.find("mount manifest changed"), std::string::npos);

	const auto BlockedCacheRoot = WorkRoot / "BlockedCacheRoot";
	WriteTestBytes(BlockedCacheRoot, CorruptCache);
	Durin::FPaths::SetDerivedDataCacheDirForTests(BlockedCacheRoot.generic_string());
	const auto BlockedCacheRefresh = Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(BlockedCacheRefresh);
	EXPECT_EQ(Durin::CaptureAssetCatalogSnapshot().Assets.size(), 2u);
	EXPECT_FALSE(BlockedCacheRefresh.CatalogCacheWarning.empty());
}

TEST(FPackageAssetTests, RegistryDuplicatePathsReadOnlyTheAcceptedReferenceSource)
{
	InitializeAssetTests();
	const auto WorkRoot =
		Durin::Testing::GetTestWorkDirectory() / "RegistryDuplicatePaths";
	const auto RootA = WorkRoot / "RootA";
	const auto RootB = WorkRoot / "RootB";
	const auto CacheRoot = WorkRoot / "DerivedDataCache";
	Durin::Testing::RemoveTestWorkDirectory(WorkRoot);
	std::filesystem::create_directories(RootA / "Nested");
	std::filesystem::create_directories(RootB);

	Durin::FPackagePath SeedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/Nested/Duplicate", SeedPath));
	DPackageAssetForTest* SeedAsset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(SeedPath, SeedAsset));
	ASSERT_TRUE(Durin::SavePackage(SeedAsset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SeedPath));
	const auto SeedData = Durin::FindPackageExact(SeedPath);
	ASSERT_NE(SeedData, nullptr);
	const std::filesystem::path SeedFile = SeedData->PhysicalPath;
	std::filesystem::copy_file(SeedFile, RootA / "Nested" / "Duplicate.dasset");
	std::filesystem::copy_file(SeedFile, RootB / "Duplicate.dasset");

	const std::array Definitions{
		Durin::FMountPoint{
			.VirtualRoot = "/TestAssets/",
			.Owner = Durin::EMountOwner::Test,
			.Root = RootA,
			.ContentPath = ".",
			.bAutoScan = true,
			.bContentWritable = true},
		Durin::FMountPoint{
			.VirtualRoot = "/TestAssets/Nested/",
			.Owner = Durin::EMountOwner::Test,
			.Root = RootB,
			.ContentPath = ".",
			.bAutoScan = true,
			.bContentWritable = true}};
	Durin::Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	Durin::FPaths::SetDerivedDataCacheDirForTests(CacheRoot.generic_string());
	const Durin::FAssetCatalogSnapshot BeforeRefresh =
		Durin::CaptureAssetCatalogSnapshot();
	const Durin::FAssetCatalogRefreshResult Refresh =
		Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation);
	EXPECT_FALSE(Refresh);
	EXPECT_FALSE(Refresh.bCatalogComplete);
	EXPECT_TRUE(Refresh.bRetainedPriorRevision);
	EXPECT_EQ(Refresh.CatalogStats.Enumerated, 2u);
	EXPECT_EQ(Refresh.CatalogStats.Failed, 1u);
	const Durin::FAssetCatalogSnapshot AfterRefresh =
		Durin::CaptureAssetCatalogSnapshot();
	EXPECT_EQ(AfterRefresh.Revision, BeforeRefresh.Revision);
	EXPECT_EQ(AfterRefresh.Assets, BeforeRefresh.Assets);
	EXPECT_TRUE(std::ranges::any_of(
		Refresh.Errors,
		[](const Durin::FAssetRegistryResult& Error) {
			return Error.Error == Durin::EAssetRegistryError::AlreadyExists;
		}));
}

TEST(FPackageAssetTests, PersistentRegistryFlushesSuccessfulMutationsAndIgnoresWriteFailures)
{
#if DURIN_WITH_EDITOR
	InitializeAssetTests();
	const auto WorkRoot = Durin::Testing::GetTestWorkDirectory() / "RegistryMutationLifecycle";
	const auto ContentRoot = WorkRoot / "Content";
	const auto CacheRoot = WorkRoot / "DerivedDataCache";
	Durin::Testing::RemoveTestWorkDirectory(WorkRoot);
	std::filesystem::create_directories(ContentRoot);
	Durin::Testing::RegisterMountPointForTests("/TestAssets/", ContentRoot.generic_string() + "/");
	Durin::FPaths::SetDerivedDataCacheDirForTests(CacheRoot.generic_string());
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	const uint64 EmptyRegistryRevision = Durin::GetAssetCatalogRevision();

	Durin::FPackagePath FirstPath;
	Durin::FPackagePath MovedPath;
	Durin::FPackagePath ImportedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/LifecycleFirst", FirstPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/LifecycleMoved", MovedPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/LifecycleImported", ImportedPath));

	DPackageAssetForTest* FirstAsset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(FirstPath, FirstAsset));
	EXPECT_EQ(Durin::GetAssetCatalogRevision(), EmptyRegistryRevision);
	EXPECT_FALSE(Durin::IsAssetCatalogSnapshotDirtyForTesting());
	EXPECT_EQ(Durin::FindResidentPackage(FirstPath), FirstAsset->GetPackage());
	ASSERT_TRUE(Durin::SavePackage(FirstAsset->GetPackage()));
	EXPECT_GT(Durin::GetAssetCatalogRevision(), EmptyRegistryRevision);
	EXPECT_TRUE(Durin::IsAssetCatalogSnapshotDirtyForTesting());
	RestartAssetRuntimeForTests();
	EXPECT_FALSE(Durin::IsAssetCatalogSnapshotDirtyForTesting());
	const auto FirstWarmRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(FirstWarmRefresh);
	EXPECT_EQ(FirstWarmRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(FirstWarmRefresh.CatalogStats.Reparsed, 0u);

	Durin::DObject* Reloaded = nullptr;
	const uint64 RevisionBeforeLoad = Durin::GetAssetCatalogRevision();
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(FirstPath), nullptr, &LoadedValueError);
		Reloaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Durin::GetAssetCatalogRevision(), RevisionBeforeLoad);
	EXPECT_FALSE(Durin::IsAssetCatalogSnapshotDirtyForTesting());
	RestartAssetRuntimeForTests();
	const auto SecondWarmRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(SecondWarmRefresh);
	EXPECT_EQ(SecondWarmRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(SecondWarmRefresh.CatalogStats.Reparsed, 0u);

	ASSERT_TRUE(RenameAssetForTest(FirstPath, MovedPath));
	EXPECT_TRUE(Durin::IsAssetCatalogSnapshotDirtyForTesting());
	RestartAssetRuntimeForTests();
	const auto RelocatedRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(RelocatedRefresh);
	EXPECT_EQ(RelocatedRefresh.CatalogStats.Reused, 2u);
	EXPECT_EQ(RelocatedRefresh.CatalogStats.Reparsed, 0u);
	ASSERT_NE(Durin::FindPackageExact(FirstPath), nullptr);
	EXPECT_TRUE(Durin::FindPackageExact(FirstPath)->TopLevelAssets.front().IsRedirector());
	EXPECT_NE(Durin::FindPackageExact(MovedPath), nullptr);

	DPackageAssetForTest* ImportedAsset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(ImportedPath, ImportedAsset));
	ASSERT_TRUE(Durin::SavePackage(ImportedAsset->GetPackage()));
	RestartAssetRuntimeForTests();
	const auto ImportedRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(ImportedRefresh);
	EXPECT_EQ(ImportedRefresh.CatalogStats.Reused, 3u);
	EXPECT_EQ(ImportedRefresh.CatalogStats.Reparsed, 0u);

	ASSERT_TRUE(DeleteAssetClosureForTest({FirstPath, MovedPath}));
	EXPECT_TRUE(Durin::IsAssetCatalogSnapshotDirtyForTesting());
	RestartAssetRuntimeForTests();
	const auto DeletedRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(DeletedRefresh);
	EXPECT_EQ(DeletedRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(DeletedRefresh.CatalogStats.Reparsed, 0u);
	EXPECT_EQ(Durin::FindPackageExact(MovedPath), nullptr);

	const auto BlockedCacheRoot = WorkRoot / "BlockedCacheRoot";
	const std::array<std::byte, 3> Blocker = {std::byte{1}, std::byte{2}, std::byte{3}};
	WriteTestBytes(BlockedCacheRoot, Blocker);
	Durin::FPaths::SetDerivedDataCacheDirForTests(BlockedCacheRoot.generic_string());
	ImportedAsset = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(ImportedPath), nullptr, &LoadedValueError);
		ImportedAsset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ImportedAsset->Value = 42;
	ASSERT_TRUE(Durin::SavePackage(ImportedAsset->GetPackage()));
	const auto AuthoredFile = ContentRoot / "LifecycleImported.dasset";
	Durin::FByteBuffer BeforeFailedFlush;
	auto BeforeFailedFlushRead = Durin::FFileHelper::LoadFileToArray(AuthoredFile);
	ASSERT_TRUE(BeforeFailedFlushRead) << BeforeFailedFlushRead.error().GetMessage();
	BeforeFailedFlush = std::move(*BeforeFailedFlushRead);
	RestartAssetRuntimeForTests();
	EXPECT_TRUE(Durin::IsAssetCatalogSnapshotDirtyForTesting());
	EXPECT_FALSE(Durin::GetAssetCatalogCacheWarningForTesting().empty());
	Durin::FByteBuffer AfterFailedFlush;
	auto AfterFailedFlushRead = Durin::FFileHelper::LoadFileToArray(AuthoredFile);
	ASSERT_TRUE(AfterFailedFlushRead) << AfterFailedFlushRead.error().GetMessage();
	AfterFailedFlush = std::move(*AfterFailedFlushRead);
	EXPECT_EQ(AfterFailedFlush, BeforeFailedFlush);

	Durin::FPaths::SetDerivedDataCacheDirForTests(CacheRoot.generic_string());
	RestartAssetRuntimeForTests();
	EXPECT_FALSE(Durin::IsAssetCatalogSnapshotDirtyForTesting());
#else
	GTEST_SKIP() << "Asset relocation and redirector repair require Editor AssetTools.";
#endif
}

TEST(FPackageAssetTests, SoftReferenceCacheUsesCheapMetadataAndFullValidationWithoutLoadingTargets)
{
	InitializeAssetTests();
	const auto CacheRoot =
		Durin::Testing::GetTestWorkDirectory() / "SoftReferenceDerivedDataCache";
	Durin::Testing::RemoveTestWorkDirectory(CacheRoot);
	Durin::FPaths::SetDerivedDataCacheDirForTests(CacheRoot.generic_string());

	Durin::FPackagePath OwnerPath;
	Durin::FPackagePath TargetAPath;
	Durin::FPackagePath TargetBPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCacheOwner", OwnerPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCacheTargetA", TargetAPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCacheTargetB", TargetBPath));
	DPackageAssetForTest* TargetA = nullptr;
	DPackageAssetForTest* TargetB = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetAPath, TargetA));
	ASSERT_TRUE(Durin::SavePackage(TargetA->GetPackage()));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(TargetBPath, TargetB));
	ASSERT_TRUE(Durin::SavePackage(TargetB->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(TargetAPath);
	Owner->Label.assign(512u * 1024u, 'x');
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetAPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetBPath));

	const auto InitialRefresh = Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(InitialRefresh);
	EXPECT_EQ(Durin::FindResidentPackage(TargetAPath), nullptr);
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(OwnerPath),
		(std::vector<Durin::FPackagePath>{TargetAPath}));
	const auto CacheFile = CacheRoot / "AssetRegistry" / "Registry.bin";
	ASSERT_TRUE(std::filesystem::is_regular_file(CacheFile));
	Durin::FByteBuffer FirstCache;
	auto FirstCacheRead = Durin::FFileHelper::LoadFileToArray(CacheFile);
	ASSERT_TRUE(FirstCacheRead) << FirstCacheRead.error().GetMessage();
	FirstCache = std::move(*FirstCacheRead);

	const auto WarmRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(WarmRefresh);
	Durin::FByteBuffer SecondCache;
	auto SecondCacheRead = Durin::FFileHelper::LoadFileToArray(CacheFile);
	ASSERT_TRUE(SecondCacheRead) << SecondCacheRead.error().GetMessage();
	SecondCache = std::move(*SecondCacheRead);
	EXPECT_EQ(SecondCache, FirstCache);

	const auto OwnerData = Durin::FindPackageExact(OwnerPath);
	ASSERT_NE(OwnerData, nullptr);
	const std::filesystem::path OwnerFile = OwnerData->PhysicalPath;
	const auto PreservedTime = std::filesystem::last_write_time(OwnerFile);
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), nullptr, &LoadedValueError);
		Owner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Owner->Direct = MakeFormerMainObjectPath(TargetBPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	std::filesystem::last_write_time(OwnerFile, PreservedTime);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	const auto PreservedTimestampRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(PreservedTimestampRefresh);
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(OwnerPath),
		(std::vector<Durin::FPackagePath>{TargetAPath}));
	const auto FullRefresh = Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(FullRefresh);
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(OwnerPath),
		(std::vector<Durin::FPackagePath>{TargetBPath}));
	EXPECT_EQ(Durin::FindResidentPackage(TargetBPath), nullptr);
	std::filesystem::last_write_time(
		OwnerFile, std::filesystem::last_write_time(OwnerFile) + std::chrono::seconds(2));
	const auto ModifiedTimestampRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(ModifiedTimestampRefresh);

	const std::array<std::byte, 3> CorruptCache = {std::byte{1}, std::byte{2}, std::byte{3}};
	WriteTestBytes(CacheFile, CorruptCache);
	const auto CorruptCacheRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(CorruptCacheRefresh);
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(OwnerPath),
		(std::vector<Durin::FPackagePath>{TargetBPath}));
	EXPECT_EQ(Durin::FindResidentPackage(TargetBPath), nullptr);
	Durin::FByteBuffer RecoveredCache;
	auto RecoveredCacheRead = Durin::FFileHelper::LoadFileToArray(CacheFile);
	ASSERT_TRUE(RecoveredCacheRead) << RecoveredCacheRead.error().GetMessage();
	RecoveredCache = std::move(*RecoveredCacheRead);
	EXPECT_NE(RecoveredCache, Durin::FByteBuffer(CorruptCache.begin(), CorruptCache.end()));
}

namespace
{
	class FCookShaderStub final : public Durin::IShaderBuildModule
	{
	public:
		uint32 Libraries = 0;
		Durin::FShaderCompletion InputCompletion;
		Durin::FShaderCompletion LibraryCompletion;
		auto GetBuildVersion() const -> uint64 override { return 0x123456789abcdef0ull; }
		auto GetCompileAdapterVersion() const -> Durin::FShaderCompileAdapterVersion override { return {3, 2, 6}; }
		auto CompileMounted(std::string_view, const Durin::FShaderCompileOptions&, Durin::FShaderBuildRequestOptions, Durin::FShaderBuildCompletion)
			-> Durin::FShaderBuildHandle override
		{ ADD_FAILURE() << "Unexpected Shader job preparation in Cook fixture."; return {}; }
		auto CompileGenerated(Durin::FGeneratedShaderCompileRequest, Durin::FShaderBuildRequestOptions, Durin::FShaderBuildCompletion)
			-> Durin::FShaderBuildHandle override
		{ ADD_FAILURE() << "Unexpected Shader job preparation in Cook fixture."; return {}; }
		auto GetCompilerEnvironmentIdentity() -> std::string override { return "cook-fixture-compiler-v1"; }
		auto GetCookInputIdentity(std::string& OutIdentity,
			const std::function<bool()>& IsCancelled) -> Durin::FShaderCompletion override
		{
			OutIdentity.clear();
			if (IsCancelled && IsCancelled())
				return Durin::FShaderCompletion::Canceled();
			if (!InputCompletion) return InputCompletion;
			OutIdentity = "cook-fixture-input-v1";
			return {};
		}
		auto BuildSourceDependencyManifest(std::string_view, const Durin::FShaderCompileOptions&,
			std::vector<Durin::FShaderSourceDependencyFingerprint>&) -> Durin::FShaderOperationResult override { return std::unexpected("ShaderBuild module is unavailable."); }
		auto BuildSourceTreeFingerprint(std::string_view, const Durin::FShaderCompileOptions&,
			Durin::FShaderSourceDependencyFingerprint&) -> Durin::FShaderOperationResult override { return std::unexpected("ShaderBuild module is unavailable."); }
		auto GetStats() const -> Durin::FShaderBuildStats override { return {}; }
		auto BuildCookedLibrary(Durin::EShaderTargetPlatform, Durin::EShaderTargetProfile, Durin::FByteBuffer& Out, std::shared_ptr<const Durin::FShaderSourceArtifacts> Sources, const std::function<bool()>&) -> Durin::FShaderCompletion override
		{
			EXPECT_EQ(Sources, nullptr);
			++Libraries;
			Out.clear();
			if (!LibraryCompletion) return LibraryCompletion;
			Out = {std::byte{1}, std::byte{2}, std::byte{3}};
			return {};
		}
	};

	// Substitute only the implementation in these synchronous Cook fixtures.
	class FScopedCookShaderModule
	{
	public:
		FScopedCookShaderModule()
		{
			auto& Manager = Durin::FModuleManager::Get();
			Manager.AddModule("ShaderBuild", "<cook-shader-fixture>");
			Info = Manager.FindModule("ShaderBuild");
			OriginalState = Info->State.load();
			Original = std::move(Info->Module);
			Info->Module = std::make_unique<FCookShaderStub>();
			Info->State = Durin::EModuleState::Active;
		}
		~FScopedCookShaderModule()
		{
			Info->Module = std::move(Original);
			Info->State = OriginalState;
		}
		auto Get() -> FCookShaderStub& { return static_cast<FCookShaderStub&>(*Info->Module); }
	private:
		Durin::FModuleManager::FModuleInfoPtr Info;
		Durin::EModuleState OriginalState;
		std::unique_ptr<Durin::IModuleInterface> Original;
	};
}

TEST(FPackageAssetTests, CookPropagatesShaderCompletionWithoutPollingForClassification)
{
	InitializeAssetTests();
	using namespace Durin;
	FScopedCookShaderModule ShaderModule;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ShaderCompletionCook", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
    FScopedPackageCookHooks Hooks;
    DPackageAssetForTest::CookSchemaHook = [](FObjectCookContext& Context) { (void)Context.RequireRequestValue("shader-build"); };
	FCookRequest Request{.OutputRoot = Testing::GetTestWorkDirectory() / "ShaderCompletionCook",
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	Request.IsCancelled = [] { return false; };
	FCookRunResult Result;
	ShaderModule.Get().InputCompletion = FShaderCompletion::Failure("shader input failed");
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.Status, ECookRunStatus::Failed);
	EXPECT_EQ(Result.InputFailure.ToString(), "shader input failed");
	EXPECT_EQ(ShaderModule.Get().Libraries, 0u);
	ShaderModule.Get().InputCompletion = FShaderCompletion::Canceled();
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.Status, ECookRunStatus::Cancelled);
	EXPECT_TRUE(Result.InputFailure.ToString().empty());
	EXPECT_EQ(Result.Error, ECookRunError::Cancelled);
	ShaderModule.Get().InputCompletion = {};
	ShaderModule.Get().LibraryCompletion = FShaderCompletion::Canceled();
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.Status, ECookRunStatus::Cancelled);
	EXPECT_TRUE(Result.ShaderDiagnostic.empty());
	ShaderModule.Get().LibraryCompletion = FShaderCompletion::Failure("shader library failed");
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.Status, ECookRunStatus::Failed);
	EXPECT_EQ(Result.ShaderDiagnostic, "shader library failed");
}

TEST(FPackageAssetTests, CookReusesDeclaredInputsAndLoadsOrdinaryPackages)
{
	InitializeAssetTests();
	using namespace Durin;
	FScopedCookShaderModule ShaderModule;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CookCapture", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	TStrongObjectPtr<DPackageAssetForTest> AssetOwner(Asset);
	Asset->Value = 17;
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	const auto Data = FindPackageExact(Path);
	ASSERT_TRUE(Data);
	FPackagePath IndependentPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CookIndependentLoad", IndependentPath));
	DPackageAssetForTest* Other = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(IndependentPath, Other));
	ASSERT_TRUE(SavePackage(Other->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(IndependentPath));
	const auto Revision = GetAssetCatalogRevision();
	FByteBuffer Original;
	auto OriginalRead = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(OriginalRead) << OriginalRead.error().GetMessage();
	Original = std::move(*OriginalRead);
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Original, {}, Path, Linker));
	for (auto& Object : Linker.Exports)
		for (auto& Field : Object.Properties) if (Field.FieldName == "Value") Field.Value.Signed = 29;
	FByteBuffer Changed, Bulk;
	ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Changed, Bulk));
	ASSERT_EQ(Original.size(), Changed.size());
	AssetOwner.Reset();
	MarkObjectHierarchyAsGarbage(Asset->GetPackage()); CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(FindPackage(Path.GetView()), nullptr);
	std::vector<int32> Values;
	uint32 Declarations = 0;
	std::function<void(DObject&, FCookedPlatformData&)> OnContribution;
    FScopedPackageCookHooks Hooks;
    DPackageAssetForTest::CookPrepareHook = [&](DObject& Object, std::string_view, FCookedPlatformData& Context) -> FObjectCookResult {
        EXPECT_FALSE(Object.GetPackage()->IsGraphPrivate()); EXPECT_EQ(FindPackage(Path.GetView()), Object.GetPackage());
        Values.push_back(static_cast<DPackageAssetForTest&>(Object).Value);
        if (OnContribution) OnContribution(Object, Context); return {};
    };
    DPackageAssetForTest::CookSchemaHook = [&](FObjectCookContext&) { ++Declarations; };
	FCookRequest Request{.OutputRoot = Testing::GetTestWorkDirectory() / "CapturedCookOutput",
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	TStrongObjectPtr<DPackage> IndependentOwner;
	OnContribution = [&](DObject&, FCookedPlatformData&) {
		DPackage* LoadedOther = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(IndependentPath, nullptr, &LoadedValueError);
			LoadedOther = LoadedValue;
			IndependentOwner = LoadedOther;
			EXPECT_TRUE(LoadedValue);
		}
	};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::CookRunCodeName(Result) << ": " << Durin::FormatCookRunError(Result);
	OnContribution = {};
	EXPECT_NE(FindResidentPackage(IndependentPath), nullptr);
	IndependentOwner.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(IndependentPath));
	ASSERT_EQ(Values, std::vector<int32>{17});
	EXPECT_EQ(GetAssetCatalogRevision(), Revision);
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Changed, Data->PhysicalPath));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Values, (std::vector<int32>{17, 29}));
	EXPECT_NE(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	EXPECT_EQ(Values.size(), 2u);
	EXPECT_EQ(Declarations, 3u);
	EXPECT_EQ(ShaderModule.Get().Libraries, 3u);
	Request.bDryRun = true;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_EQ(ShaderModule.Get().Libraries, 4u);
	FByteBuffer StateBytes;
	auto StateBytesRead = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookState.bin");
	ASSERT_TRUE(StateBytesRead) << StateBytesRead.error().GetMessage();
	StateBytes = std::move(*StateBytesRead);
	FCookState State;
	ASSERT_TRUE(DecodeCookState(StateBytes, State));
	ASSERT_EQ(State.Entries.size(), 1u);
	EXPECT_FALSE(State.Entries.front().BuildDependencies.empty());
	const auto VersionInput = std::ranges::find(State.Entries.front().BuildDependencies,
		"custom-version/" + ArchiveCustomVersionGuid.ToString(), &FCookBuildDependency::LogicalName);
	ASSERT_NE(VersionInput, State.Entries.front().BuildDependencies.end());
	EXPECT_EQ(VersionInput->Kind, ECookBuildDependencyKind::SchemaProducerVersion);
	EXPECT_EQ(VersionInput->Value, (FByteBuffer{std::byte{3}, std::byte{0}, std::byte{0}, std::byte{0}}));
	Request.bDryRun = false;
	FByteBuffer PriorManifest;
	auto PriorManifestRead = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
	ASSERT_TRUE(PriorManifestRead) << PriorManifestRead.error().GetMessage();
	PriorManifest = std::move(*PriorManifestRead);
	auto ExpectPriorManifest = [&] {
		FByteBuffer Current;
		auto CurrentRead = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
		EXPECT_TRUE(CurrentRead) << CurrentRead.error().GetMessage();
		if (CurrentRead) Current = std::move(*CurrentRead);
		EXPECT_EQ(Current, PriorManifest);
		FByteBuffer SourceAfter;
		auto SourceAfterRead = FFileHelper::LoadFileToArray(Data->PhysicalPath);
		EXPECT_TRUE(SourceAfterRead) << SourceAfterRead.error().GetMessage();
		if (SourceAfterRead) SourceAfter = std::move(*SourceAfterRead);
		EXPECT_EQ(SourceAfter, Changed);
		EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	};
	const std::filesystem::path OutputPackage = Request.OutputRoot / "TestAssets/CookCapture.dasset";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{0xff}}, OutputPackage));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_NE(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	ExpectPriorManifest();

	// A publication for an unrelated package cannot invalidate this package's hit.
	FPackagePath OtherPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UnrelatedCook", OtherPath));
	auto Unrelated = Data.Get();
	Unrelated.PackagePath = OtherPath;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(OtherPath, "UnrelatedCook", Unrelated.TopLevelAssets.front().AssetPath));
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Adds = {Unrelated}}));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);

	Request.IncrementalPolicy = ECookIncrementalPolicy::Disabled;
	OnContribution = [&](DObject&, FCookedPlatformData& Context) {
		FByteBuffer Missing;
		EXPECT_FALSE(Context.ReadDeclaredInput(ECookBuildDependencyKind::ExternalFile, "not-declared", Missing));
	};
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.InputFailure.Status, ECookInputStatus::UndeclaredInput);
	ASSERT_TRUE(Result.InputFailure.GetDiagnostic());
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Error, ECookInputError::UndeclaredInput);
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Package, Path);
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Name, "not-declared");
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Kind, ECookBuildDependencyKind::ExternalFile);
	ExpectPriorManifest();

	OnContribution = {};
	bool Cancel = false;
	Request.IsCancelled = [&] { return Cancel; };
	Request.ReportProgress = [&](const FCookProgress& Progress) { if (Progress.Stage == ECookOperationStage::StageAuxiliary) Cancel = true; };
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.Status, ECookRunStatus::Cancelled);
	EXPECT_EQ(Result.InputFailure.Status, ECookInputStatus::Cancelled);
	ExpectPriorManifest();
	Request.IsCancelled = {}; Request.ReportProgress = {};
	// Reentrant Cook fails before invoking callbacks and does not poison its caller.
	OnContribution = [&](DObject&, FCookedPlatformData&) {
		FCookRunResult Nested;
		EXPECT_FALSE(FCookCoordinator().Run(Request, Nested));
		EXPECT_EQ(Nested.Error, ECookRunError::CookInUse);
	};
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	OnContribution = {};
	std::thread WrongThread([&] {
		FCookRunResult Wrong;
		EXPECT_FALSE(FCookCoordinator().Run(Request, Wrong));
		EXPECT_EQ(Wrong.Error, ECookRunError::WrongThread);
	});
	WrongThread.join();

    // Instance values require loaded reevaluation, but stable complete values can hit.
    ++DPackageAssetForTest::CookVersion;
    DPackageAssetForTest::CookInstanceHook = [](FObjectCookContext& Context) {
        Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue,"unreevaluable",{}, {std::byte{1}}});
    };
	Request.IncrementalPolicy = ECookIncrementalPolicy::Enabled;
	for (int Run = 0; Run < 2; ++Run)
	{
		ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
		EXPECT_EQ(Result.Packages.front().Status, Run == 0 ? ECookPackageStatus::Captured : ECookPackageStatus::CookHit);
		EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	}
}

TEST(FPackageAssetTests, CookDeclaredFilesValuesAndBuildOnlyPackagesControlReuse)
{
	InitializeAssetTests();
	using namespace Durin;
	FScopedCookShaderModule ShaderModule;
	std::array<FPackagePath, 3> Paths;
	std::array<std::filesystem::path, 3> Files;
	for (size_t Index = 0; Index < Paths.size(); ++Index)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/BuildInput{}", Index), Paths[Index]));
		DPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Paths[Index], Asset));
		Asset->Value = 10;
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		Files[Index] = FindPackageExact(Paths[Index])->PhysicalPath;
		MarkObjectHierarchyAsGarbage(Asset->GetPackage());
	}
	CollectGarbage(Durin::EObjectFlags::Standalone);
	FPackagePath BuildAlias;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/BuildInputAlias", BuildAlias));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(BuildAlias, Paths[1], Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	MarkObjectHierarchyAsGarbage(Alias->GetPackage());
	for (const auto& Path : Paths) if (auto* Package = FindPackage(Path.GetView())) MarkObjectHierarchyAsGarbage(Package);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	const auto ExternalFile = Testing::GetTestWorkDirectory() / "cook-input.bin";
	FByteBuffer External{std::byte{1}}, Configuration{std::byte{3}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(External, ExternalFile));
	bool Transitive = false;
	uint32 Contributions = 0;
	FByteBuffer ObservedFile, ObservedConfiguration;
    FScopedPackageCookHooks Hooks;
    DPackageAssetForTest::CookPrepareHook = [&](DObject&, std::string_view Name, FCookedPlatformData& Context) -> FObjectCookResult {
        ++Contributions; EXPECT_EQ(Name, Paths[0].GetView());
        EXPECT_TRUE(Context.ReadDeclaredInput(ECookBuildDependencyKind::ExternalFile,"recipe",ObservedFile));
        EXPECT_TRUE(Context.ReadDeclaredInput(ECookBuildDependencyKind::ConfigurationValue,"quality",ObservedConfiguration)); return {};
    };
    DPackageAssetForTest::CookSchemaHook = [&](FObjectCookContext& Context) {
        Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue,"quality",{},Configuration});
        Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion,"dependency-mode",{}, {Transitive ? std::byte{1} : std::byte{0}}});
    };
    DPackageAssetForTest::CookInstanceHook = [&](FObjectCookContext& Context) {
        if (Context.Package == Paths[0].ToString()) {
            Context.Dependencies.push_back({Transitive ? ECookBuildDependencyKind::TransitivePackage : ECookBuildDependencyKind::DirectPackage,BuildAlias.ToString()});
            Context.Dependencies.push_back({ECookBuildDependencyKind::ExternalFile,"recipe",ExternalFile});
        } else Context.Dependencies.push_back({ECookBuildDependencyKind::TransitivePackage,
            Context.Package == Paths[1].ToString() ? Paths[2].ToString() : Paths[1].ToString()});
    };
	FCookRequest Request{.OutputRoot = Testing::GetTestWorkDirectory() / "DependencyCookOutput",
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Paths[0]}};
	auto ChangeSource = [&](size_t Index, int32 Value) {
		FByteBuffer Bytes, Changed, Bulk;
		auto BytesRead = FFileHelper::LoadFileToArray(Files[Index]);
		EXPECT_TRUE(BytesRead) << BytesRead.error().GetMessage();
		if (BytesRead) Bytes = std::move(*BytesRead);
		ObjectPackage::FLinkerTables Linker;
		EXPECT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Paths[Index], Linker));
		for (auto& Object : Linker.Exports)
			for (auto& Field : Object.Properties) if (Field.FieldName == "Value") Field.Value.Signed = Value;
		EXPECT_TRUE(ObjectPackage::WritePackage(Linker, Changed, Bulk));
		const auto Timestamp = std::filesystem::last_write_time(Files[Index]);
		EXPECT_TRUE(FFileHelper::SaveArrayToFile(Changed, Files[Index]));
		std::filesystem::last_write_time(Files[Index], Timestamp);
	};
	FCookRunResult Result;
	auto Run = [&](bool Hit) {
		EXPECT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
		ASSERT_EQ(Result.Packages.size(), 1u);
		EXPECT_EQ(Result.Packages.front().Status == ECookPackageStatus::CookHit, Hit);
		for (const auto& Path : Paths) EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	};
	Run(false); Run(true);
	ChangeSource(2, 20); Run(true); // Direct B does not observe B's transitive C.
	ChangeSource(1, 20); Run(false);
	Transitive = true; Run(false); Run(true);
	ChangeSource(2, 30); Run(false); // A -> B -> C -> B terminates and observes C.
	Configuration = {std::byte{4}}; Run(false);
	EXPECT_EQ(ObservedConfiguration, Configuration);
	External = {std::byte{2}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(External, ExternalFile));
	Run(false);
	EXPECT_EQ(ObservedFile, External);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{9}}, ExternalFile));
	Run(false); EXPECT_EQ(ObservedFile, FByteBuffer{std::byte{9}}); Run(true);
	EXPECT_EQ(Contributions, 7u);
	// Both the declared value and its expanded dependency record remain accounted.
	const uint64 PreviousPeak = Result.PeakRetainedBytes;
	Configuration.resize(64 * 1024, std::byte{4});
	Run(false);
	EXPECT_GE(Result.PeakRetainedBytes - PreviousPeak, Configuration.size() - 1);

	FByteBuffer ManifestBytes;
	auto ManifestBytesRead = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
	ASSERT_TRUE(ManifestBytesRead) << ManifestBytesRead.error().GetMessage();
	ManifestBytes = std::move(*ManifestBytesRead);
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "TestAssets/BuildInput1.dasset"));
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "TestAssets/BuildInput2.dasset"));
}

TEST(FPackageAssetTests, CookReadsOrdinaryLazyBulk)
{
	InitializeAssetTests();
	using namespace Durin;
	FScopedCookShaderModule ShaderModule;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CookOwnedBulk", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	FByteBuffer Payload(static_cast<size_t>(EditorBulkDataExternalThreshold + 17), std::byte{0x6b});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	auto BulkFile = std::filesystem::path(FindPackageExact(Path)->PhysicalPath);
	BulkFile.replace_extension(".dbulk");
	MarkObjectHierarchyAsGarbage(Asset->GetPackage()); CollectGarbage(Durin::EObjectFlags::Standalone);
	bool ReadCaptured = false;
    DBulkPackageAssetForTest::CookHook = [&](DBulkPackageAssetForTest& BulkAsset, FCookedPlatformData&) {
        const auto Read = BulkAsset.Payload.GetPayload().GetResult(); EXPECT_TRUE(Read);
        ReadCaptured = Read && std::ranges::equal(Read->GetBytes(), Payload);
    };
    struct FResetBulkHook { ~FResetBulkHook() { DBulkPackageAssetForTest::CookHook = {}; } } ResetBulkHook;
	FCookRequest Request{.OutputRoot = Testing::GetTestWorkDirectory() / "BulkCookOutput",
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {Path}};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	EXPECT_TRUE(ReadCaptured);
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	ASSERT_TRUE(std::filesystem::remove(BulkFile));
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.InputFailure.Status, ECookInputStatus::IoError);
}

TEST(FPackageAssetTests, CookResolvesAliasesAndDiscoversExternalRoots)
{
	InitializeAssetTests();
	using namespace Durin;
	FScopedCookShaderModule ShaderModule;
	FPackagePath A, B, AliasPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CookRootA", A));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CookRootB", B));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CookRootAlias", AliasPath));
	for (const auto& Path : {A, B})
	{
		DPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		MarkObjectHierarchyAsGarbage(Asset->GetPackage());
	}
	CollectGarbage(Durin::EObjectFlags::Standalone);
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(AliasPath, A, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	MarkObjectHierarchyAsGarbage(Alias->GetPackage());
	for (const auto& Path : {A, B}) if (auto* Package = FindPackage(Path.GetView())) MarkObjectHierarchyAsGarbage(Package);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	auto Store = std::make_shared<FMemoryAssetReferenceStore>(AliasPath, true);
	FScopedReferenceStoreRegistration StoreRegistration(Store);
	FCookRequest Request{.OutputRoot = Testing::GetTestWorkDirectory() / "RootCookOutput",
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_EQ(Result.Packages.front().PackagePath, A);
	EXPECT_EQ(Store->CaptureCount, 1u);
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "TestAssets/CookRootAlias.dasset"));
	Store->Path = B;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_EQ(Result.Packages.front().PackagePath, B);
}

TEST(FPackageAssetTests, CookOfflineMeshPreparationDoesNotScheduleEditorCompilation)
{
	InitializeAssetTests();
	using namespace Durin;
	FScopedCookShaderModule ShaderModule;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CookPrivateMesh", Path));
	DStaticMesh* Mesh = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Mesh));
	FMeshDescription Geometry;
	Geometry.PolygonGroups.push_back({"Material", 0, "Material"});
	auto& Triangle = Geometry.Sections.emplace_back();
	Triangle.Name = "Triangle";
	Triangle.Positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
	Triangle.Indices = {0, 1, 2};
	FStaticMeshSource Source;
	std::string Error;
	ASSERT_TRUE(Source.Initialize(std::move(Geometry)));
	EXPECT_EQ(FindStructBySerializedName(FName("Durin::FStaticMeshImportedData")), nullptr);
	auto* Field = DStaticMesh::StaticClass()->FindPropertyByName("Source");
	EXPECT_EQ(DStaticMesh::StaticClass()->FindPropertyBySerializedName(FName("ImportedData")), nullptr);
	ASSERT_NE(Field, nullptr);
	*Field->ContainerPtrToValuePtr<FStaticMeshSource>(Mesh) = std::move(Source);
	ASSERT_TRUE(SavePackage(Mesh->GetPackage()));
	MarkObjectHierarchyAsGarbage(Mesh->GetPackage()); CollectGarbage(Durin::EObjectFlags::Standalone);
    {
        FScopedOfflinePreparation Offline;
        FPackageLoadTransaction Scope;
        const auto Loaded = Scope.LoadPackageDetailed(Path);
        ASSERT_TRUE(Loaded);
        EXPECT_FALSE((*Loaded)->IsGraphPrivate());
        ASSERT_EQ((*Loaded)->GetTopLevelAssets().size(), 1u);
        auto* LoadedMesh = Cast<DStaticMesh>((*Loaded)->GetTopLevelAssets().front());
        ASSERT_NE(LoadedMesh, nullptr);
        EXPECT_FALSE(LoadedMesh->IsCompiling());
        EXPECT_TRUE(Scope.Unload());
    }
	for (auto* Object : GDObjectArray.GetAll(EObjectQueryScope::IncludeUnpublished))
		if (auto* Package = Object->GetPackage()) EXPECT_NE(Package->GetPackagePath(), Path.ToString());
}

TEST(FPackageAssetTests, CustomVersionsPersistAndValidateBeforeConstruction)
{
	struct FRequirementScope
	{
		FRequirementScope() { GRequireCustomVersion = true; }
		~FRequirementScope() { GRequireCustomVersion = false; }
	} Requirement;

	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CustomVersions", Path));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	FByteBuffer Bytes;
	ASSERT_TRUE(SerializeAssetPackageBytes(Source->GetPackage(), Bytes));
	ObjectPackage::FLinkerTables Original;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Original));
	ASSERT_EQ(Original.CustomVersions.size(), 1u);
	EXPECT_EQ(Original.CustomVersions.front(), (FCustomVersion{ArchiveCustomVersionGuid, 3}));
	RestartAssetRuntimeForTests();
	const auto& Codec = AssetPrivate::TaggedPackage::GetCodec();
	for (int32 Mode = 0; Mode < 4; ++Mode)
	{
		auto Linker = Original;
		if (Mode == 0) Linker.CustomVersions.front().Version = 4;
		if (Mode == 1) Linker.CustomVersions.front().Guid = {0xac057, 9, 9, 9};
		if (Mode == 2) Linker.CustomVersions.clear();
		if (Mode == 3) Linker.CustomVersions.front().Version = 1;
		FByteBuffer Main, Bulk;
		ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Main, Bulk));
		const auto Before = GAuthoredConstructCount;
		DPackage* Loaded = nullptr;
		const auto Result = Codec.Load({Main, {}, Path, Main.size()}, Loaded, nullptr, {}, {});
		EXPECT_FALSE(Result) << (Result ? std::string{} : Result.error().ToString());
		EXPECT_EQ(Loaded, nullptr);
		EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
		if (Mode < 2) EXPECT_EQ(GAuthoredConstructCount, Before);
	}
	DPackage* Loaded = nullptr;
	const auto Result = Codec.Load({Bytes, {}, Path, Bytes.size()}, Loaded, nullptr, {}, {});
	ASSERT_TRUE(Result) << (Result ? std::string{} : Result.error().ToString());
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(GPostLoadCustomVersion, 3);
	for (const auto* Object : Loaded->GetTopLevelAssets())
		EXPECT_FALSE(Object->GetLoadedCustomVersion(ArchiveCustomVersionGuid).has_value());
}

TEST(FPackageAssetTests, CustomVersionDeclarationsSurviveDefaultOmissionAndRejectPassDrift)
{
	using namespace Durin;
	InitializeAssetTests();
	struct FProbeScope { ~FProbeScope() { GPackageVersionProbe = {}; } } Scope;
	GPackageVersionProbe = [](FArchive& Ar) { Ar.UsingCustomVersion(ArchiveCustomVersionGuid); };
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DefaultCustomVersions", Path));
	DPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	FByteBuffer Bytes;
	ASSERT_TRUE(SerializeAssetPackageBytes(Source->GetPackage(), Bytes));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	ASSERT_EQ(Linker.CustomVersions.size(), 1u);
	EXPECT_EQ(Linker.CustomVersions.front().Version, 3);
	EXPECT_TRUE(std::ranges::all_of(Linker.Exports, [](const auto& Export) { return Export.Properties.empty(); }));
	Source->ExternalReference = NewObject<DPackageAssetForTest>(Source, "VersionChild");
	ASSERT_TRUE(SerializeAssetPackageBytes(Source->GetPackage(), Bytes));
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	EXPECT_GT(Linker.Exports.size(), 2u);
	EXPECT_EQ(Linker.CustomVersions.size(), 1u);
	const auto Before = Bytes;
	GPackageVersionProbe = [](FArchive& Ar) {
		if (!Ar.IsDiscovering()) Ar.UsingCustomVersion(ArchiveCustomVersionGuid);
	};
	EXPECT_FALSE(SerializeAssetPackageBytes(Source->GetPackage(), Bytes));
	EXPECT_EQ(Bytes, Before);
}

TEST(FPackageAssetTests, CancelledProtectedSaveDoesNotPublishAndAllowsRetry)
{
	using namespace Durin;
	InitializeAssetTests();
	const bool bOwnScheduler = !IsTaskSchedulerRunning();
	if (bOwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
	if (!GetGameThreadDeferredWorkQueueDiagnostics().bInstalled) ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
	PackageSavePrivate::SetAsyncSaveAdmission(true);
	struct FSchedulerScope
	{
		bool bOwn;
		~FSchedulerScope() { (void)DPackage::DrainAsyncSaves(); if (bOwn) ShutdownTaskSystem(); }
	} Scheduler{bOwnScheduler};
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CancelledProtectedSave", Path));
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Package = Asset->GetPackage();
	ASSERT_TRUE(SavePackage(Package));
	const auto Metadata = FindPackageExact(Path).Data;
	ASSERT_TRUE(Metadata);
	FByteBuffer Before, After;
	auto BeforeRead = FFileHelper::LoadFileToArray(Metadata->PhysicalPath);
	ASSERT_TRUE(BeforeRead) << BeforeRead.error().GetMessage();
	Before = std::move(*BeforeRead);
	Package->MarkDirty();
	Tasks::FCancellationToken Cancellation;
		auto Save = SavePackageAsync(Package, {}, [&Cancellation] { return Cancellation.IsCanceled(); });
	ASSERT_TRUE(Save.IsValid());
	DPackage::WaitForAsyncFileWrites();
	Cancellation.Cancel();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	const auto& Result = Save.GetResult();
	EXPECT_TRUE(Result.Error && Result.Error->Is(AssetWriteErrors::Cancelled));
	EXPECT_EQ(Result.Effect, ESavePackageEffect::None);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_EQ(FindPackageExact(Path).Data, Metadata);
	auto AfterRead = FFileHelper::LoadFileToArray(Metadata->PhysicalPath);
	ASSERT_TRUE(AfterRead) << AfterRead.error().GetMessage();
	After = std::move(*AfterRead);
	EXPECT_EQ(After, Before);
	EXPECT_TRUE(SavePackage(Package));
	EXPECT_FALSE(Package->IsDirty());
}
