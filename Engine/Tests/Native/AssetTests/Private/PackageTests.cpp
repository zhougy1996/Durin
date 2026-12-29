#include "NativeCookFixture.h"
#include "CookTestCapture.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetBaseline.h"
#include "Asset/PackageSaveBatch.h"
#include "AssetRegistry/Catalog.h"
#if DURIN_WITH_EDITOR
#include "FileHelpers.h"
#endif
#include "Misc/PackageWriter.h"
#include "Hash/XxHash.h"
#include "NativePackageNotificationTestSupport.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
#include "Actors/CameraActor.h"
#include "Components/SceneComponent.h"
#include "Components/ShapeComponent.h"
#include "Engine/Level.h"
#include "Project/Project.h"
#include "Engine/ProjectConfig.h"
#include "HAL/PlatformFile.h"
#include "Logging/Logger.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/CookInputResult.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/LoadAudit.h"
#include "Asset/PackageLoadTransaction.h"
#include "Asset/CookDependencyDiscovery.h"
#include "Engine/AssetManager.h"
#include "NativePackageUnloadTestSupport.h"
#include "BulkPackageTestSupport.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshCompilation.h"
#include "Texture/Texture2DBuild.h"
#include "Shader/IShaderBuildModule.h"
#if DURIN_WITH_EDITOR
#include "NativeCookTestSupport.h"
#endif
#include "Asset/RegistryOperations.h"
#include "Engine/StreamableManager.h"
#include <gtest/gtest.h>
#include <exception>

#include "Asset/PackageSerialization.h"
#include "Asset/AssetPackageArchive.h"
#include "Asset/AssetPackageLinkerSchema.h"
#include "Asset/AssetPackageLinker.h"
#include "Engine/PrimaryDataAsset.h"
#include "Asset/AssetImportData.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Asset/PackageRead.h"
#include "DObject/ObjectValidation.h"
#include "Templates/GuardValue.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "Asset/References.h"
#include "Asset/PackageInventory.h"
#include "NativePackageTestSupport.h"
#if DURIN_WITH_EDITOR
	#include "AssetTools/IAssetTools.h"
	#include "Asset/Redirector.h"
	#include "PendingDelete.h"
	#include "NativeAssetRenameTestSupport.h"
	#include "PackageTools.h"
	#include "Editor/EditorEngine.h"
	#include "Transactions/Transactor.h"
	#include "AssetMaintenance/CompatibilityAudit.h"
	#include "AssetMaintenance/CanonicalResave.h"
#endif
#include "Asset/AssetPackageTaggedCodec.h"
#include "Asset/AssetPackageByteSource.h"
#include "Asset/BulkData.h"
#include "Asset/PackageResource.h"
#include "Asset/EditorBulkData.h"
#include "AssetRegistry/Publication.h"
#include "CoreGlobals.h"
#include "DObject/Archive.h"
#include "DObject/OverridableManager.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/Package.h"
#include "DObject/PackagePersistence.h"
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
#include "Misc/FeedbackContext.h"
#include "LogTestSupport.h"
#include "NativeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "DObject/PackageFileSummary.h"
#include "Serialization/BinaryFormat.h"
#include "Threading/RunnableThread.h"

namespace
{
	struct FAssetPackageEncodedClosure
	{
		Durin::FByteBuffer PackageBytes;
		Durin::FByteBuffer BulkBytes;
	};

	auto EncodeTestPackage(Durin::DPackage* Package, FAssetPackageEncodedClosure& Closure,
		Durin::EPackageSaveMode Mode = Durin::EPackageSaveMode::Delta) -> Durin::ObjectPackage::FPackageWriterResult
	{
		return Durin::SerializeAssetPackageClosure(Package, Closure.PackageBytes, Closure.BulkBytes, {.Mode = Mode});
	}

	auto ReadPackageExportForTest(
		Durin::DObject& Object, std::span<const Durin::ObjectPackage::FPropertyTag> Fields,
		const Durin::ObjectPackage::FLinkerTables& Linker, std::span<Durin::DObject* const> Objects,
		const Durin::AssetPrivate::FPackageLoadBindings& Bindings, const Durin::FArchiveState& Context = {},
		const Durin::AssetPrivate::FPackageOverrideRestore& Restore = {}) -> std::expected<void, Durin::UnifiedError::FError>
	{
		Durin::AssetPrivate::FPackageLoadContext Load(Linker, Context);
		Load.SerializeExport(Object, Fields, Objects, Bindings, Restore);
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
		Durin::TWeakObjectPtr<Durin::DObject> Weak;
		Durin::FVector3 Nested{1.0, 2.0, 3.0};
		Durin::FVector3 Required{7.0, 8.0, 9.0};
	};
	inline uint32 DefaultReferenceCallbacks = 0;

	struct FReferenceGroup
	{
		Durin::TSoftObjectPtr<Durin::DObject> Target;
		std::vector<FDefaultReferenceValue> Items;
	};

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


	auto MakeFormerMainObjectPath(const Durin::FPackagePath& PackagePath)
		-> Durin::FSoftObjectPath
	{
		return MakeTopLevelObjectPath(PackagePath, PackagePath.GetPackageName());
	}

#if DURIN_WITH_EDITOR
	auto RenameAssetForTest(const Durin::FPackagePath& Source, const Durin::FPackagePath& Destination) -> bool
	{ return Durin::Testing::RenamePackageLeafAssetForTesting(Source, Destination); }
#endif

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
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::AsyncValidate | Durin::EClassFlags::AsyncPostLoad,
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

		inline static bool bRejectPreparation = false;
		auto ValidateLoadedObjectGraph(const Durin::FObjectGraphLoadContext&) const
			-> std::expected<void, Durin::FObjectValidationError> override
		{
			if (bRejectPreparation) return Durin::RejectLoadedObjectGraph(GetObjectPath(), "Invalid import metadata.");
			return {};
		}
		auto IsReadyForAsyncPostLoad() const -> bool override { return SourcePath != "owner"; }
		auto PostLoad() -> void override
		{
			++Notifications;
			NotifiedOn = std::this_thread::get_id();
		}
		uint32 Notifications = 0;
		std::thread::id NotifiedOn;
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
	std::function<void(Durin::DObject&)> GAuthoredPostLoadProbe;

	uint64 GPackageAssetPostLoadCount = 0;
	std::function<void()> GPackageConstructorLoadProbe;
	std::function<void()> GPackagePostLoadProbe;
	std::function<void(Durin::DObject&, Durin::FStructuredArchive::FRecord&)> GPackageVersionProbe;

	class DPackageAssetForTest : public Durin::DObject
	{
	public:
        static inline std::function<void(Durin::FObjectCookContext&)> CookSchemaHook, CookInstanceHook;
        static inline std::function<Durin::FObjectCookResult(Durin::DObject&, std::string_view, Durin::FCookedPlatformData&)> CookPrepareHook;
		auto GetAssetRegistryTags(Durin::FAssetRegistryTagsContext Context) const -> void override
		{
			if (!DisplayName.IsNone()) Context.AddTag("TestDisplayName", DisplayName.ToString());
		}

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

		auto Serialize(Durin::FStructuredArchive::FRecord& Record) -> void override
		{
			auto& Ar = Record.GetArchive();
			DObject::Serialize(Record);
			if (GPackageVersionProbe) GPackageVersionProbe(*this, Record);
			if (Ar.IsLoading() && GAuthoredLoadProbe) GAuthoredLoadProbe(*this, Ar);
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
					Durin::EObjectFlags::NoFlags, Durin::EClassFlags::AsyncConstruct | Durin::EClassFlags::AsyncRestore,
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
	std::function<void(Durin::FStructuredArchive::FRecord&)> GCookedLoadProbe;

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

		auto Serialize(Durin::FStructuredArchive::FRecord& Record) -> void override
		{
			auto& Ar = Record.GetArchive();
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
			}
			if (!bSkipSuper) DObject::Serialize(Record);
			const Durin::FName DeclaringType("Tests::DAuthoredArchiveAssetForTest");
			auto NativeType = Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32);
			NativeType.NativeFieldVersion = 7;
			SerializeField(Record, {DeclaringType, Durin::FName("NativeValue"), NativeType}, NativeValue);
			if (bDuplicateField) SerializeField(Record, {DeclaringType, Durin::FName("NativeValue"), NativeType}, NativeValue);
			Durin::DObject* Value = HardReference.Get();
			SerializeField(Record, {DeclaringType, Durin::FName("HardReference"),
				Durin::FArchiveLogicalTypeDescriptor::Object(Durin::DObject::StaticClass()->GetQualifiedName())}, Value);
			if (Ar.IsLoading() && !Ar.IsError()) HardReference = Value;
			SerializeField(Record, {DeclaringType, Durin::FName("SoftReference"),
				Durin::FArchiveLogicalTypeDescriptor::SoftObject(Durin::DObject::StaticClass()->GetQualifiedName())}, SoftReference);
			if (bUnsupportedCustomVersion)
				Ar.Fail(Durin::EArchiveFailureCode::UnsupportedVersion,
					"The package object stream cannot persist the requested authored custom version.");
		}

		auto SerializeCooked(Durin::FStructuredArchive::FRecord& Record) -> void override
		{
			auto& Ar = Record.GetArchive();
			Ar.UsingCustomVersion(ArchiveCustomVersionGuid);
			++GCookedSerializeCount;
			if (!Ar.IsCooking() || !Ar.IsFilterEditorOnly()
				|| Ar.GetTarget().Platform != "Win64" || Ar.GetTarget().Profile != "Game")
			{
				Ar.Fail(Durin::EArchiveFailureCode::InvalidData,
					"Cooked test projection requires an explicit Win64 Game context.");
				return;
			}
			DObject::Serialize(Record);
			if (Ar.IsLoading() && GCookedLoadProbe) GCookedLoadProbe(Record);
			const Durin::FName DeclaringType("Tests::DAuthoredArchiveAssetForTest");
			int32 Projection = NativeValue * 2;
			SerializeField(Record, {DeclaringType, Durin::FName("CookedValue"),
				Durin::FArchiveLogicalTypeDescriptor::Scalar(true, 32)}, Projection);
			SerializeBulkField(Record, {DeclaringType, Durin::FName("CookedBulk"),
				Durin::FArchiveLogicalTypeDescriptor::BulkData()}, CookedBulk, {.Alignment = 16, .StoragePolicy = CookedStoragePolicy});
		}

		auto PostLoad() -> void override
		{
			DObject::PostLoad();
			GPostLoadCustomVersion = GetLoadedCustomVersion(ArchiveCustomVersionGuid).value_or(-1);
			if (GAuthoredPostLoadProbe) GAuthoredPostLoadProbe(*this);
		}

		int32 NativeValue = 73;
		Durin::FBulkData CookedBulk;
		Durin::EArchiveBulkDataStoragePolicy CookedStoragePolicy = Durin::EArchiveBulkDataStoragePolicy::AllowExternal;
		Durin::TObjectPtr<Durin::DObject> HardReference;
		Durin::FSoftObjectPath SoftReference;
		bool bSkipSuper = false;
		bool bDuplicateField = false;
		bool bUnsupportedCustomVersion = false;
	};

	class DSoftPackageAssetForTest : public DPackageAssetForTest
	{
	public:
		using FSoftReference = Durin::TSoftObjectPtr<DPackageAssetForTest>;
		using FSoftReferenceArray = std::vector<FSoftReference>;
		using FSoftReferenceMap = std::unordered_map<std::string, FSoftReference>;
		using FWeak = Durin::TWeakObjectPtr<Durin::DObject>;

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
			using namespace Durin;
			using namespace DurinCodeGen;
			const auto WeakField = [](const char* Name, uint16 Offset, uint16 Count = 1, EPropertyFlags Flags = EPropertyFlags::None) {
				return FWeakObjectPropertyParams::Create<FWeak>(Name, Flags, Count, Offset, &DObject::StaticClass);
			};
			static const auto WeakProp = WeakField("Weak", STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, Weak));
			static const auto CacheProp = WeakField("Cache", STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, Cache), 1, EPropertyFlags::Transient);
			static const auto WeakFixedProp = WeakField("WeakFixed", STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, WeakFixed), 2);
			static const auto WeakInner = WeakField("WeakArray_Inner", 0);
			static const FArrayPropertyParams WeakArrayProp{"WeakArray", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, WeakArray), &WeakInner, &ResolveArrayOps<std::vector<FWeak>>};
			static const auto WeakValue = WeakField("WeakMap_Value", 0);
			static const FMapPropertyParams WeakMapProp{"WeakMap", EPropertyFlags::None, 1,
				STRUCT_OFFSET_UINT16(DSoftPackageAssetForTest, WeakMap), &MapKey, &WeakValue, &ResolveMapOps<std::unordered_map<std::string, FWeak>>};
			static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {
				&DirectProp, &FixedProp, &ArrayProp, &MapProp, &WeakProp, &CacheProp, &WeakFixedProp, &WeakArrayProp, &WeakMapProp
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
		FWeak Weak, Cache, WeakFixed[2];
		std::vector<FWeak> WeakArray;
		std::unordered_map<std::string, FWeak> WeakMap;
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
		static const auto Weak = FWeakObjectPropertyParams::Create<TWeakObjectPtr<DObject>>(
			"Weak", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(V, Weak), &DObject::StaticClass);
		static const FPropertyParamsBase* Properties[]{&Value, &Reference, &Nested, &Required, &Weak};
		static const FStructParams Params{NoRegister, "Tests::FDefaultReferenceValue", "FDefaultReferenceValue",
			sizeof(V), alignof(V), Properties, std::size(Properties), &GetDStructOps<V>()};
		return ConstructDStruct(Params);
	}

	auto GetReferenceGroupStruct() -> Durin::DStruct*
	{
		using namespace Durin;
		using namespace Durin::DurinCodeGen;
		using V = AssetStructTest::FReferenceGroup;
		auto NoRegister = []() -> DStruct* {
			static DStruct* Struct = new DStruct(EC_StaticConstructor, "Tests::FReferenceGroup", "FReferenceGroup",
				sizeof(V), alignof(V), EObjectFlags::Transient);
			return Struct;
		};
		static const auto Target = FSoftObjectPropertyParams::Create<decltype(V::Target)>(
			"Target", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(V, Target), &DObject::StaticClass);
		static const FStructPropertyParams Inner{"Items_Inner", EPropertyFlags::None, 1, 0, &GetDefaultReferenceStruct};
		static const FArrayPropertyParams Items{"Items", EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(V, Items),
			&Inner, &ResolveArrayOps<decltype(V::Items)>};
		static const FPropertyParamsBase* Properties[]{&Target, &Items};
		static const FStructParams Params{NoRegister, "Tests::FReferenceGroup", "FReferenceGroup",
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
			static const Durin::DurinCodeGen::FStructPropertyParams GroupElement{
				"Groups_Inner", Durin::EPropertyFlags::None, 1, 0, &GetReferenceGroupStruct};
			static const Durin::DurinCodeGen::FArrayPropertyParams Groups{
				"Groups", Durin::EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(DMathStructAssetForTest, Groups),
				&GroupElement, &Durin::ResolveArrayOps<decltype(DMathStructAssetForTest::Groups)>};
			static const Durin::DurinCodeGen::FBoolPropertyParams FlagsProp{
				"Switches", Durin::EPropertyFlags::None, 2, STRUCT_OFFSET_UINT16(DMathStructAssetForTest, Switches)};
			static const Durin::DurinCodeGen::FPropertyParamsBase* Properties[] = {
				&FlagsProp, &VectorProp, &TransformProp, &FloatQuatProp, &FloatMatrixProp,
				&VectorsProp, &VectorMapProp, &FixedProp, &TransformsProp, &ReferencesProp, &GroupsProp, &Groups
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
		bool Switches[2]{};
		Durin::FVector3 FixedVectors[2]{Durin::FVector3(0.0), Durin::FVector3(0.0)};
		std::vector<Durin::FTransform> Transforms;
		std::vector<AssetStructTest::FDefaultReferenceValue> References;
		std::vector<AssetStructTest::FReferenceGroup> Groups;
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
		Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
		const std::filesystem::path Root =
			Durin::Testing::GetTestWorkDirectory() / "Assets";
		Durin::Testing::RemoveTestWorkDirectory(Root);
		const std::filesystem::path DerivedDataRoot =
			Durin::Testing::GetTestWorkDirectory() / "DerivedDataCache";
		Durin::Testing::RemoveTestWorkDirectory(DerivedDataRoot);
		Durin::FPaths::SetDerivedDataCacheDir(
			DerivedDataRoot.generic_string());
		Durin::Testing::RegisterMountPointForTests(
			"/TestAssets/", Root.generic_string() + "/");
		Durin::InitializeAssetRuntime();
		if (!Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation))
		{
			throw std::runtime_error(
				"Failed to establish a complete empty asset registry for the test fixture.");
		}
	}


	auto RestartAssetRuntimeForTests() -> void
	{
		Durin::ShutdownAssetRuntime();
		Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
		ASSERT_TRUE(Durin::InitializeAssetRuntime());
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
		ASSERT_TRUE(Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation));
	}

	auto RenameSchemaTestField(Durin::ObjectPackage::FLinkerTables& Linker,
		std::string_view Owner, std::string_view OldName, std::string_view NewName) -> void
	{
		using namespace Durin::ObjectPackage;
		const auto RenameValue = [&](auto&& Self, FSerializedValue& Value) -> void {
			for (auto& Tag : Value.Properties)
			{
				if (Tag.DeclaringType == Owner && Tag.FieldName == OldName) Tag.FieldName = NewName;
				Self(Self, Tag.Value);
			}
			for (auto& Element : Value.Elements) Self(Self, Element);
		};
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties)
			{
				if (Property.DeclaringType == Owner && Property.FieldName == OldName) Property.FieldName = NewName;
				RenameValue(RenameValue, Property.Value);
			}
	}
} // namespace

namespace
{
	template<class Base>
	class TAssetLoadTests : public Base
	{
	protected:
		auto SetUp() -> void override { InitializeAssetTests(); }
		auto TearDown() -> void override
		{
			GPackagePostLoadProbe = {};
			GPackageConstructorLoadProbe = {};
			GAuthoredLoadProbe = {};
			GAuthoredPostLoadProbe = {};
			Durin::ShutdownAssetRuntime();
			Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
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

	using FAsyncAssetLoadTests = TAssetLoadTests<Durin::Testing::FTaskTest>;
	class FAssetLoadStartupTests : public TAssetLoadTests<testing::Test>
	{
	protected:
		std::optional<Durin::Testing::FScopedTaskEnvironment> Workers;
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

TEST_F(FAsyncAssetLoadTests, LoadAuditScopesRestoreOuterCollectorAfterNestedScope)
{
	using namespace Durin;
	const auto Path = SaveAsset("ScopedLoadAudit");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	FAssetLoadAudit Outer, Inner;
	Outer.Mutations.push_back({.HandlerId = "stale"});
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		ReportAssetLoadMutation(&Object, "Outer.Before", "Before nested audit");
		{
			FScopedAssetLoadAudit Nested(Inner);
			ReportAssetLoadMutation(&Object, "Inner", "Nested audit");
		}
		ReportAssetLoadMutation(&Object, "Outer.After", "After nested audit");
	};
	{
		FScopedAssetLoadAudit Scope(Outer);
		EXPECT_TRUE(Outer.Mutations.empty());
		ASSERT_TRUE(LoadPackage(Path));
	}
	ASSERT_EQ(Outer.Mutations.size(), 2u);
	EXPECT_EQ(Outer.Mutations[0].HandlerId, "Outer.Before");
	EXPECT_EQ(Outer.Mutations[1].HandlerId, "Outer.After");
	ASSERT_EQ(Inner.Mutations.size(), 1u);
	EXPECT_EQ(Inner.Mutations[0].HandlerId, "Inner");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	GAuthoredPostLoadProbe = [](DObject& Object) {
		ReportAssetLoadMutation(&Object, "Unobserved", "No active audit");
	};
	ASSERT_TRUE(LoadPackage(Path));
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

TEST_F(FAsyncAssetLoadTests, PackageLoadClearsPreviousErrorOnResidentHit)
{
	std::optional<Durin::UnifiedError::FError> FailedError;
	using namespace Durin;
	const auto Path = SaveAsset("PackageErrorReset");
	FPackagePath Missing;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MissingPackageErrorReset", Missing));
	const auto Failed = LoadPackage(Missing, &FailedError);
	ASSERT_FALSE(Failed);
	ASSERT_TRUE(FailedError);
	EXPECT_TRUE(FailedError->Is(AssetLoadErrors::NotFound));
	ASSERT_TRUE(LoadPackage(Path, &FailedError));
	EXPECT_FALSE(FailedError);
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
			ASSERT_NE(Handle.GetLoadedAsset(), nullptr);
			EXPECT_TRUE(SavePackage(Handle.GetLoadedAsset()->GetPackage()));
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
	ASSERT_NE(Object->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Object->GetLoadedAsset()->GetPackage(), Package->GetLoadedAsset());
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
	Package = Cast<DPackage>(Handle->GetLoadedAsset());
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
	ASSERT_NE(Handle->GetLoadedAsset(), nullptr);
	const auto Stale = CollectPackageExports(std::array{Old});
	EXPECT_TRUE(Stale.Admission);
	EXPECT_EQ(Stale.CollectedCount, 0u);
	EXPECT_EQ(FindResidentPackage(Path), Handle->GetLoadedAsset());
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

TEST_F(FAsyncAssetLoadTests, PartialReloadChecksMainAndExtentBeforeFieldAccess)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PartialReloadImages", Path));
	auto* Package = CreatePackage(Path);
	auto* Kept = NewObject<DPackageAssetForTest>(Package, "Kept", EObjectFlags::Public);
	auto* Bulk = NewObject<DBulkPackageAssetForTest>(Package, "Bulk", EObjectFlags::Public);
	ASSERT_TRUE(Bulk->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x31})));
	NewObject<DPackageAssetForTest>(Package, "RestoredPeer", EObjectFlags::Public);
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
		const auto Result = LoadPackage(Path, &ResultError);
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
	// Only the missing export needs the stale disk image. The edited object is already usable.
	FSoftObjectPath KeptPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Kept->GetObjectPath(), KeptPath));
	TSoftObjectPtr<DPackageAssetForTest> Soft(KeptPath);
	EXPECT_EQ(Soft.LoadSynchronous(), Kept);
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(KeptPath), Kept);
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(KeptPath.GetAssetPath()), Kept);
	FStreamableManager Manager;
	auto Sync = Manager.RequestSyncLoad(KeptPath, DPackageAssetForTest::StaticClass());
	EXPECT_EQ(Sync->GetLoadedAsset(), Kept);
	bool bDelivered = false;
	auto Async = Manager.RequestAsyncLoad(KeptPath, [&](auto& Handle) {
		EXPECT_EQ(Handle.GetLoadedAsset(), Kept);
		bDelivered = true;
	}, DPackageAssetForTest::StaticClass());
	ASSERT_TRUE(PumpUntil([&] { return Async->IsComplete(); }));
	EXPECT_FALSE(bDelivered);
	EXPECT_EQ(Async->GetLoadedAsset(), Kept);
	ASSERT_TRUE(PumpUntil([&] { return bDelivered; }));
	EXPECT_FALSE(Package->IsFullyLoaded());
	FSoftObjectPath BulkPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/TestAssets/PartialReloadImages.Bulk", BulkPath));
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadObject<DBulkPackageAssetForTest>(BulkPath, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::StaleData));
	CheckRejected();
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Current, File));
	ASSERT_TRUE(std::filesystem::remove(BulkFile));
	CheckRejected();
	auto ChangedBulk = *OriginalBulk;
	ChangedBulk.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(ChangedBulk, BulkFile));
	auto RejectRestore = [&] {
		const auto Previous = GetPackageResourceManager().FindPackage(Path.ToString());
		Kept->ExternalReference = Kept;
		GAuthoredPostLoadProbe = [](DObject&) { throw std::runtime_error("reject partial restore"); };
		std::optional<UnifiedError::FError> Failure;
		EXPECT_EQ(LoadPackage(Path, &Failure), nullptr);
		GAuthoredPostLoadProbe = {};
		ASSERT_TRUE(Failure);
		EXPECT_NE(Failure->ToString().find("reject partial restore"), std::string::npos);
		EXPECT_EQ(FindResidentPackage(Path), Package);
		EXPECT_FALSE(Package->IsFullyLoaded());
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_EQ(Package->FindTopLevelAsset("Kept"), Kept);
		EXPECT_EQ(Kept->Value, 99);
		EXPECT_EQ(Kept->ExternalReference.Get(), Kept);
		EXPECT_EQ(Package->FindTopLevelAsset("Bulk"), nullptr);
		EXPECT_EQ(Package->FindTopLevelAsset("RestoredPeer"), nullptr);
		EXPECT_EQ(GetPackageResourceManager().FindPackage(Path.ToString()), Previous);
		if (Previous) EXPECT_FALSE(Previous->IsRetired());
	};
	RejectRestore();
	ASSERT_EQ(LoadPackage(Path), Package);
	auto* Restored = Cast<DBulkPackageAssetForTest>(Package->FindTopLevelAsset(FName("Bulk")));
	ASSERT_NE(Restored, nullptr);
	EXPECT_EQ(Kept->Value, 99);
	const auto Resource = GetPackageResourceManager().FindPackage(Path.ToString());
	ASSERT_TRUE(Resource);
	// Same-size corruption present during restore is detected only on demand.
	const auto Changed = Restored->Payload.GetPayload().GetResult();
	ASSERT_FALSE(Changed);
	EXPECT_EQ(Changed.error().Status, EPackageResourceReadStatus::SegmentDigestMismatch);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*OriginalBulk, BulkFile));
	const auto Bytes = Restored->Payload.GetPayload().GetResult();
	ASSERT_TRUE(Bytes);
	EXPECT_TRUE(std::ranges::equal(Bytes->GetBytes(), *OriginalBulk));

	const auto PreviousPayload = Restored->Payload;
	CollectGarbage(EObjectFlags::NoFlags);
	ASSERT_FALSE(Package->IsFullyLoaded());
	ChangedBulk.pop_back();
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(ChangedBulk, BulkFile));
	CheckRejected();
	ChangedBulk.resize(OriginalBulk->size() + 1);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(ChangedBulk, BulkFile));
	CheckRejected();
	EXPECT_FALSE(Resource->IsRetired());
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*OriginalBulk, BulkFile));
	RejectRestore();
	auto Restore = Manager.RequestAsyncLoad(BulkPath);
	ASSERT_TRUE(PumpUntil([&] { return Restore->IsComplete(); }));
	ASSERT_NE(Restore->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Restore->GetLoadedAsset()->GetPackage(), Package);
	EXPECT_EQ(GetPackageResourceManager().FindPackage(Path.ToString()), Resource);
	EXPECT_TRUE(PreviousPayload.GetPayload().GetResult());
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
	FSoftObjectPath SecondPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(Second->GetObjectPath(), SecondPath));
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(SecondPath), Second);
	EXPECT_FALSE(Package->IsFullyLoaded());
	auto Reload = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Reload->IsComplete(); }));
	ASSERT_EQ(Reload->GetLoadedAsset(), Package) << (Reload->GetError() ? Reload->GetError()->ToString() : std::string{});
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

TEST_F(FAsyncAssetLoadTests, ReconcileRemovesOnlyConfirmedMissingPackages)
{
	using namespace Durin;
	const std::array Paths{SaveAsset("ReconcileMissing"), SaveAsset("ReconcileOccupied")};
	const auto Root = Testing::GetTestWorkDirectory() / "Assets";
	const auto Occupied = Root / "ReconcileOccupied.dasset";
	ASSERT_TRUE(std::filesystem::remove(Root / "ReconcileMissing.dasset"));
	ASSERT_TRUE(std::filesystem::remove(Occupied));
	ASSERT_TRUE(std::filesystem::create_directory(Occupied));
	const auto Target = Testing::MakePackageLeafAssetObjectPathForTests(Paths.front());
	TSoftObjectPtr<DPackageAssetForTest> Soft(Target);
	ASSERT_NE(Soft.Get(), nullptr);
	FenceAssetRegistryProjection(Paths);
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(Target, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::ProjectionPending));
	EXPECT_EQ(Soft.LoadSynchronous(), nullptr);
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
	ASSERT_NE(Soft.Get(), nullptr);
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(Target), Soft.Get());
	FenceAssetRegistryProjection(Paths);
	ASSERT_TRUE(RefreshSavedPackages(Paths));
	for (const auto& Path : Paths) EXPECT_FALSE(IsAssetRegistryProjectionFenced(Path));
}

TEST_F(FAsyncAssetLoadTests, InvalidTopLevelObjectLoadsReplacePreviousError)
{
	using namespace Durin;
	const auto PackagePath = SaveAsset("InvalidTopLevelLoad");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(PackagePath));
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(PackagePath);
	const FSoftObjectPath PackageIdentity(PackagePath);
	for (const auto& InvalidPath : std::array{FTopLevelAssetPath{}, PackageIdentity.GetAssetPath()})
	{
		SCOPED_TRACE(InvalidPath.GetPackagePath().ToString());
		std::optional<UnifiedError::FError> Error{std::in_place, AssetLoadErrors::NotFound, "Previous error"};
		Error->PushContext("previous asset", ObjectPath.ToString());

		EXPECT_EQ(LoadObject<DObject>(InvalidPath, &Error), nullptr);
		ASSERT_TRUE(Error);
		EXPECT_TRUE(Error->Is(AssetLoadErrors::InvalidPath));
		EXPECT_EQ(Error->GetMessage(), "A top-level asset load requires a valid exact asset path.");
		EXPECT_TRUE(Error->GetContexts().empty());
		EXPECT_EQ(FindResidentPackage(PackagePath), nullptr);
	}
}

TEST_F(FAsyncAssetLoadTests, PointerLoadsExposeOptionalDiagnostics)
{
	std::optional<Durin::UnifiedError::FError> WrongTypeError;
	using namespace Durin;
	const auto Path = SaveAsset("PointerLoadContract");
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	auto* Object = LoadObject<DPackageAssetForTest>(ObjectPath);
	ASSERT_NE(Object, nullptr);
	EXPECT_EQ(Object->Value, 42);
	EXPECT_EQ(LoadPackage(Path), Object->GetPackage());

	const auto WrongType = LoadObject<DPackage>(ObjectPath, &WrongTypeError);
	ASSERT_FALSE(WrongType);
	ASSERT_TRUE(WrongTypeError);
	EXPECT_TRUE(WrongTypeError->Is(AssetLoadErrors::TypeMismatch));
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(ObjectPath), Object);
	EXPECT_EQ(LoadObject<DObject>(FSoftObjectPath{}, EObjectLoadFlags::NoWarn), nullptr);
	EXPECT_EQ(LoadObject<DObject>(FTopLevelAssetPath{}, EObjectLoadFlags::NoWarn), nullptr);
	EXPECT_EQ(LoadPackage(FPackagePath{}), nullptr);

	FSoftObjectPath Missing;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/TestAssets/PointerLoadMissing.Missing", Missing));
	EXPECT_EQ(LoadObject<DObject>(Missing, EObjectLoadFlags::NoWarn), nullptr);
}

TEST_F(FAsyncAssetLoadTests, ObjectLoadsWarnByDefaultAndHonorWarningFlags)
{
	using namespace Durin;
	auto& Logger = FLogger::Get();
	FLogSettings Settings;
	Settings.PendingLogCapacity = 512;
	Settings.LogDirectory = Testing::GetTestWorkDirectory() / "ObjectLoadWarningLogs";
	ASSERT_TRUE(Logger.Initialize(Settings));
	struct FScopedLoggerShutdown
	{
		~FScopedLoggerShutdown() { FLogger::Get().Shutdown(); }
	} LoggerShutdown;

	const auto Path = SaveAsset("ObjectLoadWarnings");
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	ASSERT_TRUE(Testing::WaitForLogDispatch());
	Logger.DrainPendingLogs();
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath), nullptr);
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath, EObjectLoadFlags::NoWarn), nullptr);
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath.GetAssetPath(), EObjectLoadFlags::NoWarn), nullptr);
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath.GetAssetPath(), EObjectLoadFlags::Quiet), nullptr);
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::TypeMismatch));
	EXPECT_NE(LoadObject<DPackageAssetForTest>(ObjectPath.GetAssetPath()), nullptr);

	ASSERT_TRUE(Testing::WaitForLogDispatch());
	const auto Records = Logger.DrainPendingLogs().Records;
	const auto RequestedPath = ObjectPath.ToString();
	EXPECT_EQ(std::ranges::count_if(Records, [&](const auto& Record) {
		return Record.Level == ELogLevel::Warn && Record.Message.contains(RequestedPath);
	}), 1);
}

TEST_F(FAsyncAssetLoadTests, SyncAndAsyncObjectFailuresPreserveTheSameRequestContext)
{
	using namespace Durin;
	const auto Path = SaveAsset("SharedLoadDiagnostics");
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	std::optional<Durin::UnifiedError::FError> Error;
	EXPECT_EQ(LoadObject<DPackage>(ObjectPath, &Error), nullptr);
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
		const auto& Contexts = Failure.GetContexts();
		ASSERT_EQ(Contexts.size(), Error->GetContexts().size());
		ASSERT_FALSE(Contexts.empty());
		EXPECT_EQ(Contexts.back().Key, "requested object");
		EXPECT_EQ(Contexts.back().Value, ObjectPath.ToString());
	}
	EXPECT_NE(LoadObject<DPackageAssetForTest>(ObjectPath, &Error), nullptr);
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
	std::optional<UnifiedError::FError> Error;
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(RootPath);
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(ObjectPath, &Error), nullptr);
	FStreamableManager Manager;
	const auto Async = Manager.RequestAsyncLoad(ObjectPath);
	ASSERT_TRUE(PumpUntil([&] { return Async->IsComplete(); }));
	for (const auto* Failure : {&std::as_const(Error), &Async->GetError()})
	{
		ASSERT_TRUE(*Failure);
		EXPECT_TRUE((*Failure)->Is(AssetLoadErrors::NotFound));
		const auto& Contexts = (*Failure)->GetContexts();
		EXPECT_TRUE(std::ranges::any_of(Contexts, [&](const auto& Context) {
			return Context.Key == "dependency package" && Context.Value == DependencyPath.ToString();
		}));
		EXPECT_TRUE(std::ranges::any_of(Contexts, [&](const auto& Context) {
			return Context.Key == "file" && Context.Value == Entry->PhysicalPath;
		}));
	}
	EXPECT_EQ(FindResidentPackage(RootPath), nullptr);

	// After a rescan there is no file read. Consuming the unbound reference
	// still rejects the component and retains the archive's dependency context.
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(ObjectPath, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::MissingDependency)) << Error->ToString();
	EXPECT_TRUE(std::ranges::any_of(Error->GetContexts(), [](const auto& Context) {
		return Context.Key == "dependency";
	}));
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
	EXPECT_EQ(Handle->GetOwningManager(), &Manager);
	EXPECT_EQ(Handle->GetRequestedAssets(), (std::vector<FSoftObjectPath>{Target, Missing, Target, {}}));
	std::vector<DObject*> Assets;
	Handle->GetLoadedAssets(Assets);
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
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	std::vector<DObject*> Released;
	Handle->GetLoadedAssets(Released);
	EXPECT_EQ(Released, (std::vector<DObject*>{nullptr, nullptr, nullptr, nullptr}));
	EXPECT_EQ(Handle->GetError(), Failure);

	auto Sync = Manager.RequestSyncLoad(std::array{Target, Missing, Target});
	ASSERT_TRUE(Sync->HasLoadCompleted());
	ASSERT_TRUE(Sync->HasError());
	std::vector<DObject*> SyncAssets;
	Sync->GetLoadedAssets(SyncAssets);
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
	ASSERT_NE(Resident->GetLoadedAsset(), nullptr);
	auto Batch = Manager.RequestAsyncLoad({.TargetsToStream = {
		Testing::MakePackageLeafAssetObjectPathForTests(FirstPath),
		Testing::MakePackageLeafAssetObjectPathForTests(SecondPath)}});
	auto Parent = Manager.CreateCombinedHandle(std::array{Batch});
	ProcessAsyncLoading(100.0, 1);
	EXPECT_FALSE(Batch->IsComplete());
	EXPECT_FLOAT_EQ(Parent->GetProgress(), 0.5f);
	std::vector<DObject*> Partial;
	Parent->GetLoadedAssets(Partial);
	ASSERT_EQ(Partial.size(), 2u);
	EXPECT_EQ(Partial[0], nullptr);
	ASSERT_NE(Partial[1], nullptr);
	EXPECT_EQ(Partial[1]->GetPackage(), Resident->GetLoadedAsset());
	Resident->ReleaseHandle();
	Batch->ReleaseHandle();
	ASSERT_TRUE(PumpUntil([&] { return Parent->IsComplete(); }));
	ASSERT_FALSE(Parent->HasError());
	EXPECT_FALSE(Batch->IsActive());
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_NE(Parent->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Parent->GetLoadedAsset()->GetPackage(), FindResidentPackage(FirstPath));
	std::vector<DObject*> Finished;
	Parent->GetLoadedAssets(Finished);
	ASSERT_EQ(Finished.size(), 2u);
	EXPECT_EQ(Finished[1], Partial[1]);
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
	ProcessAsyncLoading(100.0, 100);
	ASSERT_FALSE(Batch->IsComplete());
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
	std::vector<DObject*> Results;
	Parent->GetLoadedAssets(Results);
	EXPECT_EQ(Results, (std::vector<DObject*>{Asset, nullptr}));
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
	std::vector<DObject*> IdentityResults;
	IdentityParent->GetLoadedAssets(IdentityResults);
	EXPECT_EQ(IdentityResults, (std::vector<DObject*>{Asset, nullptr}));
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

using FPackageAssetTests = Durin::Testing::TTaskTest<2, true>;
using FEditorBulkDataTests = Durin::Testing::FTaskTest;

TEST_F(FPackageAssetTests, NullableLoadsResetDiagnosticsAndPreserveResidentObjectsOnTypeRejection)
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
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(Target, &Error), Asset);
	EXPECT_FALSE(Error);
	EXPECT_EQ(LoadObject<DBulkPackageAssetForTest>(Target, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::TypeMismatch));
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_EQ(Asset->Value, 137);
	EXPECT_EQ(LoadObject<DPackageAssetForTest>(Target, &Error), Asset);
	EXPECT_FALSE(Error);
}

TEST_F(FPackageAssetTests, CookInputPreservesIoCancellationAndProjectionCauses)
{
	using namespace Durin;
	UnifiedError::FError Error(PackageReadErrors::IoError);
	Error.PushContext("file", "source.dasset");
	const auto Cook = ToCookInputResult(Error);
	EXPECT_EQ(Cook.Status, ECookInputStatus::IoError);
	ASSERT_NE(Cook.GetError(), nullptr);
	EXPECT_TRUE(Cook.GetError()->Is(PackageReadErrors::IoError));
	ASSERT_EQ(Cook.GetError()->GetContexts().size(), 1u);
	EXPECT_EQ(Cook.GetError()->GetContexts()[0].Value, "source.dasset");
	const UnifiedError::FError Cancelled(AssetLoadErrors::Cancelled);
	EXPECT_EQ(ToCookInputResult(Cancelled).Status, ECookInputStatus::Cancelled);
	const UnifiedError::FError Pending(AssetLoadErrors::ProjectionPending);
	const auto PendingCook = ToCookInputResult(Pending);
	EXPECT_EQ(PendingCook.Status, ECookInputStatus::ProjectionPending);
	ASSERT_NE(PendingCook.GetError(), nullptr);
	EXPECT_TRUE(PendingCook.GetError()->Is(AssetLoadErrors::ProjectionPending));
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
	std::vector<DObject*> Results;
	Empty->GetLoadedAssets(Results);
	EXPECT_TRUE(Results.empty());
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
	ASSERT_NE(FindResidentPackage(Path), nullptr);
	ASSERT_FALSE(Weak.expired());
	Weak.lock()->ReleaseHandle();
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
	EXPECT_EQ(Handle->GetOwningManager(), &Manager);
	std::weak_ptr<FStreamableHandle> Weak = Handle;
	Handle.reset();
	ASSERT_FALSE(Weak.expired());
	Weak.lock()->ReleaseHandle();
	EXPECT_TRUE(Weak.expired());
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

TEST_F(FAsyncAssetLoadTests, CombinedRequestTracksPartialProgressAndCancellationAfterLoad)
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
	ASSERT_FALSE(Loading->IsComplete());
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
	std::vector<DObject*> Results;
	Parent->GetLoadedAssets(Results);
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
	auto* Asset = First->GetLoadedAsset();
	const auto InitialCount = GDObjectArray.GetStrongReferenceCount(Asset);
	ASSERT_EQ(InitialCount, 1u);
	auto Second = Manager.RequestSyncLoad(Path);
	EXPECT_EQ(Second->GetLoadedAsset(), First->GetLoadedAsset());
	EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Asset), InitialCount);
	First->ReleaseHandle();
	EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Asset), InitialCount);
	Second->ReleaseHandle();
	EXPECT_EQ(GDObjectArray.GetStrongReferenceCount(Asset), 0u);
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

	TStrongObjectPtr<DPackage> Owner(Package);
	Handle->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Handle->GetLoadedAsset(), nullptr);
	EXPECT_EQ(FindResidentPackage(Destination), Package);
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
	auto* Package = Handle->GetLoadedAsset()->GetPackage();
	ASSERT_NE(Package, nullptr);
	TStrongObjectPtr<DPackage> Owner(Package);

	Handle->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Object.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(Handle->GetLoadedAsset(), nullptr);
	EXPECT_EQ(FindResidentPackage(Path), Package);

	auto Combined = Manager.CreateCombinedHandle(std::array{Handle});
	ASSERT_TRUE(PumpUntil([&] { return Combined->HasLoadCompleted(); }));
	Owner.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Combined->GetLoadedAsset(), nullptr);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	Combined->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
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
	ASSERT_NE(Package->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Combined->GetLoadedAsset(), Asset->GetLoadedAsset());
	const FObjectKey Original(Asset->GetLoadedAsset());

	Asset->ReleaseHandle();
	Package->ReleaseHandle();
	Combined->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(PackagePath), nullptr);
	EXPECT_EQ(Asset->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Package->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Combined->GetLoadedAsset(), nullptr);

	auto Reloaded = Manager.RequestSyncLoad(Path);
	ASSERT_NE(Reloaded->GetLoadedAsset(), nullptr);
	EXPECT_NE(FObjectKey(Reloaded->GetLoadedAsset()), Original);
	EXPECT_EQ(Asset->GetLoadedAsset(), Reloaded->GetLoadedAsset());
	EXPECT_EQ(Package->GetLoadedAsset(), Reloaded->GetLoadedAsset()->GetPackage());
	std::vector<DObject*> Results;
	Combined->GetLoadedAssets(Results);
	EXPECT_EQ(Results, (std::vector<DObject*>{Reloaded->GetLoadedAsset(), Package->GetLoadedAsset()}));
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
	std::vector<DObject*> Results;
	Handle->GetLoadedAssets(Results);
	ASSERT_EQ(Results.size(), 4u);
	auto* First = Cast<DPackage>(Results[0]);
	auto* Second = Cast<DPackage>(Results[2]);
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	ASSERT_NE(Results[1], nullptr);
	EXPECT_EQ(Results[1]->GetPackage()->GetPackagePathIdentity(), AssetPath.GetPackagePath());
	EXPECT_EQ(Results[3], First);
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
	std::vector<DObject*> Retained;
	Handle->GetLoadedAssets(Retained);
	EXPECT_EQ(Retained, Results);
	FirstExportOwner.Reset();
	Handle->ReleaseHandle();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FirstExport.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(SecondExport.ResolveObjectPtr(), nullptr);
	std::vector<DObject*> Released;
	Handle->GetLoadedAssets(Released);
	EXPECT_EQ(Released, (std::vector<DObject*>{nullptr, nullptr, nullptr, nullptr}));
}

TEST_F(FAsyncAssetLoadTests, CrossManagerParentRetainsPackageAfterChildManagerDestruction)
{
	using namespace Durin;
	const auto Path = SaveAsset("CrossManagerPackage");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto ChildManager = std::make_unique<FStreamableManager>();
	FStreamableManager ParentManager;
	auto Child = ChildManager->RequestSyncLoad(FSoftObjectPath(Path));
	auto* Package = Cast<DPackage>(Child->GetLoadedAsset());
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
	EXPECT_EQ(Parent->GetLoadedAsset(), Package);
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
	std::vector<DObject*> Assets;
	Parent->GetLoadedAssets(Assets);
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
			std::vector<DObject*> Assets;
			Completed.GetLoadedAssets(Assets);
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
	DPackage* Package = Cast<DPackage>(Second->GetLoadedAsset());
	ASSERT_NE(Package, nullptr);
	const auto Serial = GetLastGarbageCollectionStats().CollectionSerial;
	ASSERT_FALSE(IsGarbageCollectionRequested());
	First.reset();
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_FALSE(IsGarbageCollectionRequested());
	EXPECT_EQ(GetLastGarbageCollectionStats().CollectionSerial, Serial);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), Package);
	EXPECT_EQ(Second->GetLoadedAsset(), Package);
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
	ASSERT_NE(Sync->GetLoadedAsset(), nullptr);
	DPackage* Package = Sync->GetLoadedAsset()->GetPackage();
	EXPECT_EQ(Async->GetLoadedAsset(), Package);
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
	EXPECT_EQ(Async->GetLoadedAsset(), nullptr);
}

TEST_F(FAsyncAssetLoadTests, ReleaseWhileLoadingDropsRetentionAtLoadCompletion)
{
	using namespace Durin;
	const auto Path = SaveAsset("ReleaseDuringLoad");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	uint32 Calls = 0;
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](FStreamableHandle& Completed) {
		EXPECT_FALSE(Completed.IsActive());
		EXPECT_EQ(Completed.GetLoadedAsset(), nullptr);
		++Calls;
	});
	ProcessAsyncLoading();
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
	EXPECT_EQ(Handle->GetLoadedAsset(), nullptr);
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

TEST_F(FAsyncAssetLoadTests, CompletionDelegateWaitsForNextHostFrame)
{
	using namespace Durin;
	FStreamableManager Manager;
	const auto Path = Testing::MakePackageLeafAssetObjectPathForTests(SaveAsset("DelegateDelayFrames"));
	uint32 Calls = 0;
	auto Handle = Manager.RequestAsyncLoad(Path, [&](auto& Completed) {
		EXPECT_FALSE(Completed.IsActive());
		EXPECT_NE(Completed.GetLoadedAsset(), nullptr);
		++Calls;
	});
	ProcessAsyncLoadingForFrame(100);
	ASSERT_TRUE(Handle->HasLoadCompleted());
	Handle->ReleaseHandle();
	ProcessAsyncLoadingForFrame(100);
	EXPECT_EQ(Calls, 0u);
	ProcessAsyncLoadingForFrame(101);
	EXPECT_EQ(Calls, 1u);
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

TEST_F(FAsyncAssetLoadTests, CancelAllDrainsAndAllowsNewRequests)
{
	using namespace Durin;
	const auto Path = SaveAsset("AsyncCancelAll");
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](const auto&) { ADD_FAILURE(); });
	ProcessAsyncLoading();
	CancelAsyncLoading();
	EXPECT_TRUE(Handle->WasCanceled());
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

TEST_F(FAsyncAssetLoadTests, UnrelatedSavesDuringPostLoadAndNotificationPreserveSuccess)
{
	using namespace Durin;
	const auto Path = SaveAsset("StableAtPublish");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	int PostLoads = 0, Notifications = 0;
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() == Path && ++PostLoads == 1)
			SaveAsset("ChangedDuringPostLoad");
	};
	const auto Handle = OnAssetPackagesChanged().AddLambda([&](const FPackagePath* Changed) {
		if (Changed && *Changed == Path && ++Notifications == 1)
			SaveAsset("ChangedDuringNotification");
	});
	std::optional<UnifiedError::FError> Error;
	auto* Loaded = LoadPackage(Path, &Error);
	OnAssetPackagesChanged().Remove(Handle);
	GAuthoredPostLoadProbe = {};
	ASSERT_NE(Loaded, nullptr) << (Error ? Error->ToString() : "");
	EXPECT_EQ(Loaded, FindResidentPackage(Path));
	EXPECT_EQ(PostLoads, 1);
	EXPECT_EQ(Notifications, 1);
}

TEST_F(FAsyncAssetLoadTests, PublishedPackageReleasesReadAccessBeforeNotification)
{
	using namespace Durin;
	const auto Path = SaveAsset("ReusableAtPublish");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	const std::array Files{std::filesystem::path(Entry->PhysicalPath)};
	bool Notified = false;
	const auto Handle = OnAssetPackagesChanged().AddLambda([&](const FPackagePath* Changed) {
		if (!Changed || *Changed != Path) return;
		Notified = true;
		EXPECT_TRUE(FPackageFileAccess::TryAcquire(Files, true));
	});
	auto* Loaded = LoadPackage(Path);
	OnAssetPackagesChanged().Remove(Handle);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_TRUE(Notified);
	EXPECT_TRUE(SavePackage(Loaded));
}

TEST_F(FAsyncAssetLoadTests, RemovingTheSourceDuringPostLoadPreventsPublicationAndAllowsRetry)
{
	using namespace Durin;
	const auto Path = SaveAsset("RemovedAtPublish");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() == Path)
			EXPECT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {Path}}));
	};
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadPackage(Path, &Error), nullptr);
	GAuthoredPostLoadProbe = {};
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::StaleData)) << Error->ToString();
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Adds = {*Entry}}));
	EXPECT_NE(LoadPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, AsyncPostLoadCanLoadAnIndependentColdPackage)
{
	using namespace Durin;
	const auto Root = SaveAsset("AsyncPostLoadRoot");
	const auto Nested = SaveAsset("IndependentPostLoadTarget");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Root));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Nested));
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() != Root) return;
		EXPECT_NE(LoadPackage(Nested), nullptr);
	};
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Root));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	EXPECT_FALSE(Handle->HasError());
	EXPECT_NE(FindResidentPackage(Nested), nullptr);
}

namespace
{
	struct FPreparationGate
	{
		Durin::FThreadEvent Entered, Release;
		std::atomic_bool TimedOut = false;

		auto Block() -> void
		{
			Entered.Trigger();
			if (!Release.WaitFor(15.0)) TimedOut = true;
		}
	};

	struct FScopedPreparationGate
	{
		std::shared_ptr<FPreparationGate> Gate = std::make_shared<FPreparationGate>();
		~FScopedPreparationGate()
		{
			Gate->Release.Trigger();
			Durin::AssetPrivate::SetPreparationHooksForTests({});
		}
	};
}

TEST_F(FAsyncAssetLoadTests, SaturatedRootsAllowResidentHitsJoinsAndTargetedFlush)
{
	using namespace Durin;
	ASSERT_TRUE(Testing::AwaitAssetBaselineCapture());
	std::vector<FPackagePath> Paths;
	for (int i = 0; i < 10; ++i) Paths.push_back(SaveAsset(std::format("Bounded{}", i)));
	for (const auto& Path : Paths) ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto Resident = SaveAsset("BoundedResident");
	TStrongObjectPtr<DPackageAssetForTest> Pin(LoadObject<DPackageAssetForTest>(
		Testing::MakePackageLeafAssetObjectPathForTests(Resident)));

	FScopedPreparationGate Hold;
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Hold.Gate](const auto&) { Gate->Block(); }});
	auto& Manager = GetStreamableManager();
	std::vector<std::shared_ptr<FStreamableHandle>> Active;
	for (const auto& Path : Paths)
		Active.push_back(Manager.RequestAsyncLoad(FSoftObjectPath(Path), {}, nullptr, -1));
	ProcessAsyncLoading(0.001, 1);
	ProcessAsyncLoading(100, 100);
	ASSERT_TRUE(PumpUntil([&] { return Hold.Gate->Entered.IsTriggered(); }));
	auto Join = Manager.RequestAsyncLoad(FSoftObjectPath(Paths.front()), {}, nullptr, 100);
	auto Hit = Manager.RequestAsyncLoad(FSoftObjectPath(Resident), {}, nullptr, 101);
	ProcessAsyncLoading(100, 100);
	EXPECT_TRUE(Hit->HasLoadCompleted());
	EXPECT_FALSE(Join->IsComplete());
	Hold.Gate->Release.Trigger();
	ASSERT_NE(LoadPackage(Paths.front()), nullptr);
	ASSERT_TRUE(PumpUntil([&] {
		return Join->HasLoadCompleted() && std::ranges::all_of(Active, [](const auto& Handle) { return Handle->HasLoadCompleted(); });
	}));
	EXPECT_EQ(Join->GetLoadedAsset(), Active.front()->GetLoadedAsset());
	EXPECT_FALSE(Hold.Gate->TimedOut.load());
}


TEST_F(FAsyncAssetLoadTests, OldestPendingRequestProgressesUnderContinuousHigherPriority)
{
	using namespace Durin;
	const FSoftObjectPath Path(SaveAsset("Fairness"));
	FStreamableManager Manager;
	auto Oldest = Manager.RequestAsyncLoad(Path, {}, nullptr, std::numeric_limits<int32>::min());
	std::vector<std::shared_ptr<FStreamableHandle>> Later;
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!Oldest->IsComplete() && std::chrono::steady_clock::now() < Deadline)
	{
		Later.push_back(Manager.RequestAsyncLoad(Path, {}, nullptr, std::numeric_limits<int32>::max()));
		ProcessAsyncLoading(0.0, 1);
	}
	EXPECT_TRUE(Oldest->HasLoadCompleted());
	ASSERT_TRUE(PumpUntil([&] {
		return std::ranges::all_of(Later, [](const auto& Handle) { return Handle->IsComplete(); });
	}));
}

using FSingleWorkerPackageTests = TAssetLoadTests<Durin::Testing::TTaskTest<1>>;

TEST_F(FSingleWorkerPackageTests, NestedLoadResolvesDependenciesAndRejectsSelfReference)
{
	using namespace Durin;
	ASSERT_EQ(GetTaskSchedulerWorkerCount(), 1u);
	const auto Root = SaveAsset("NestedOuter");
	const auto Resident = SaveAsset("NestedResident");
	TStrongObjectPtr<DPackageAssetForTest> Pin(LoadObject<DPackageAssetForTest>(
		Testing::MakePackageLeafAssetObjectPathForTests(Resident)));
	FPackagePath Leaf;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NestedWorker", Leaf));
	DPrimaryDataAsset* Data = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Leaf, Data));
	ASSERT_TRUE(SavePackage(Data->GetPackage()));
	for (const auto& Path : {Root, Leaf}) ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_NE(FindResidentPackage(Resident), nullptr);
	FStreamableManager Manager;
	int Callbacks = 0;
	auto Delayed = Manager.RequestAsyncLoad(FSoftObjectPath(Resident), [&](auto&) { ++Callbacks; });
	ProcessAsyncLoadingForFrame(10, 100, 100);
	ASSERT_TRUE(Delayed->HasLoadCompleted());
	int Notifications = 0;
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() != Root) return;
		++Notifications;
		ProcessAsyncLoadingForFrame(11, 100, 100);
		EXPECT_EQ(LoadPackage(Resident), FindResidentPackage(Resident));
		EXPECT_NE(LoadPackage(Leaf), nullptr);
		std::optional<UnifiedError::FError> Cycle;
		EXPECT_EQ(LoadPackage(Root, &Cycle), nullptr);
		ASSERT_TRUE(Cycle);
		EXPECT_TRUE(Cycle->Is(AssetLoadErrors::CircularDependency));
		EXPECT_EQ(Callbacks, 0);
	};
	ASSERT_NE(LoadPackage(Root), nullptr);
	EXPECT_EQ(Notifications, 1);
	ProcessAsyncLoadingForFrame(10, 100, 100);
	EXPECT_EQ(Callbacks, 0);
	ProcessAsyncLoadingForFrame(11, 100, 100);
	EXPECT_EQ(Callbacks, 1);
}

TEST_F(FSingleWorkerPackageTests, RepeatedDrainsDiscardOldDelegatesAndAllowToolsRestart)
{
	using namespace Durin;
	const auto Path = SaveAsset("RepeatedDrains");
	int Stale = 0;
	for (int Round = 0; Round < 3; ++Round)
	{
		auto Request = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](auto&) { ++Stale; });
		ASSERT_TRUE(PumpUntil([&] { return Request->HasLoadCompleted(); }));
		CancelAsyncLoading();
		CancelAsyncLoading();
		ShutdownAssetRuntime();
		CollectGarbage(EObjectFlags::NoFlags);
		ASSERT_TRUE(InitializeAssetRuntime());
	}
	int Current = 0;
	auto Retry = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [&](auto&) { ++Current; });
	ASSERT_TRUE(PumpUntil([&] { return Current == 1; }));
	EXPECT_FALSE(Retry->HasError());
	EXPECT_EQ(Stale, 0);
}


#if DURIN_WITH_EDITORONLY_DATA
TEST_F(FAsyncAssetLoadTests, PostLoadNotifiesOnceAndRespectsOwnerOnlyObjectsAndOuters)
{
	using namespace Durin;
	const auto Path = SaveAsset("PostLoadLanes");
	const auto Nested = SaveAsset("OwnerNested");
	auto* Package = FindPackage(Path.GetView());
	ASSERT_NE(Package, nullptr);
	auto* Parent = NewObject<DImportMetadataOwnerForTest>(Package, "Holder", EObjectFlags::Public);
	Parent->Graph = {NewObject<DImportMetadataForTest>(Parent, "Child")};
	NewObject<DImportMetadataForTest>(Package, "Ready", EObjectFlags::Public);
	NewObject<DImportMetadataForTest>(Package, "NotReady", EObjectFlags::Public)->SourcePath = "owner";
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Nested));
	const auto Owner = std::this_thread::get_id();
	int Deferred = 0;
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() != Path) return;
		++Deferred;
		EXPECT_EQ(std::this_thread::get_id(), Owner);
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		EXPECT_NE(LoadPackage(Nested), nullptr);
	};
	auto Request = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Request->IsComplete(); }));
	ASSERT_FALSE(Request->HasError()) << Request->GetError()->ToString();
	Package = FindPackage(Path.GetView());
	ASSERT_NE(Package, nullptr);
	EXPECT_EQ(Deferred, 1);
	auto* Ready = Cast<DImportMetadataForTest>(Package->FindTopLevelAsset("Ready"));
	auto* NotReady = Cast<DImportMetadataForTest>(Package->FindTopLevelAsset("NotReady"));
	Parent = Cast<DImportMetadataOwnerForTest>(Package->FindTopLevelAsset("Holder"));
	ASSERT_TRUE(Ready && NotReady && Parent && Parent->Graph.size() == 1 && Parent->Graph.front());
	EXPECT_EQ(Ready->Notifications, 1u);
	EXPECT_EQ(NotReady->Notifications, 1u);
	EXPECT_EQ(NotReady->NotifiedOn, Owner);
	EXPECT_EQ(Parent->Graph.front()->Notifications, 1u);
	EXPECT_EQ(Parent->Graph.front()->NotifiedOn, Owner);
}

TEST_F(FAssetLoadStartupTests, ValidationFailurePrecedesPostLoadAndAllowsRetry)
{
	using namespace Durin;
	const auto Path = SaveAsset("PreparationFailure");
	auto* Package = FindPackage(Path.GetView());
	ASSERT_NE(Package, nullptr);
	NewObject<DImportMetadataForTest>(Package, "Metadata", EObjectFlags::Public);
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	int Deferred = 0;
	GAuthoredPostLoadProbe = [&](DObject&) { ++Deferred; };
	{
		TGuardValue Reject(DImportMetadataForTest::bRejectPreparation, true);
		std::optional<UnifiedError::FError> OwnerError, DefaultError;
		EXPECT_EQ(LoadPackage(Path, &OwnerError), nullptr);
		ASSERT_TRUE(OwnerError);
		Workers.emplace();
		EXPECT_EQ(LoadPackage(Path, &DefaultError), nullptr);
		ASSERT_TRUE(DefaultError);
		EXPECT_EQ(DefaultError->ToString(), OwnerError->ToString());
	}
	EXPECT_EQ(Deferred, 0);
	EXPECT_FALSE(IsPackageLoading(Path));
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	CollectGarbage(EObjectFlags::NoFlags);
	ASSERT_NE(LoadPackage(Path), nullptr);
	EXPECT_EQ(Deferred, 1);
}

TEST_F(FAssetLoadStartupTests, MissingRedirectDestinationReportsConsistentFailure)
{
	using namespace Durin;
	const auto Target = SaveAsset("MissingTarget");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MissingAlias", Path));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(Path, Target, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	const auto File = FindPackageExact(Target)->PhysicalPath;
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Target));
	ASSERT_TRUE(std::filesystem::remove(File));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));

	std::optional<UnifiedError::FError> OwnerError, DefaultError;
	EXPECT_EQ(LoadPackage(Path, &OwnerError), nullptr);
	ASSERT_TRUE(OwnerError);
	Workers.emplace();
	EXPECT_EQ(LoadPackage(Path, &DefaultError), nullptr);
	ASSERT_TRUE(DefaultError);
	EXPECT_EQ(OwnerError->ToString(), DefaultError->ToString());
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
}

TEST_F(FAsyncAssetLoadTests, CancelDuringPostLoadSuppressesCompletionAndAllowsRetry)
{
	using namespace Durin;
	const auto Path = SaveAsset("CancelDuringPostLoad");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto Request = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path), [](const auto&) { ADD_FAILURE(); });
	GAuthoredPostLoadProbe = [&](DObject&) { Request->CancelHandle(); };
	ASSERT_TRUE(PumpUntil([&] { return Request->IsComplete(); }));
	GAuthoredPostLoadProbe = {};
	EXPECT_TRUE(Request->WasCanceled());
	EXPECT_EQ(Request->GetLoadedAsset(), nullptr);
	ASSERT_NE(LoadPackage(Path), nullptr);
	ProcessAsyncLoading();
}

TEST_F(FAssetLoadStartupTests, AsyncMixedGraphMatchesOwnerLoad)
{
	using namespace Durin;
	const auto Root = SaveAsset("MixedOwner");
	FPackagePath Left, Right;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MixedPrimary", Left));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MixedConstant", Right));
	DPrimaryDataAsset* Data = nullptr;
	DMaterialExpressionScalarConstant* Value = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Left, Data));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Right, Value));
	Value->Value = 37.5f;
	FAssetImportDataState Metadata;
	for (int Index = 0; Index < 256; ++Index)
	{
		auto& Source = Metadata.SourceData.Sources.emplace_back();
		Source.Role = FName(std::format("source{:03}", Index));
		Source.Hint = std::format("Source/{}.png", Index);
		Source.ContentHashLow = Source.ContentHashHigh = Index + 1;
		Source.ByteCount = 1024 + Index;
	}
	ASSERT_TRUE(Metadata.Validate());
	for (auto* Package : {Data->GetPackage(), Value->GetPackage()})
		NewObject<DAssetImportData>(Package, "SourceInfo", EObjectFlags::Public)->SetState(Metadata);
	auto* Parent = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Root));
	ASSERT_NE(Parent, nullptr);
	Parent->ExternalReference = Data;
	Parent->DefaultChild = Value;
	for (auto* Package : {Data->GetPackage(), Value->GetPackage(), Parent->GetPackage()})
		ASSERT_TRUE(SavePackage(Package));
	auto Evict = [&] {
		for (const auto& Path : {Root, Left, Right})
			if (auto* Package = FindPackage(Path.GetView())) MarkObjectHierarchyAsGarbage(Package);
		CollectGarbage(EObjectFlags::NoFlags);
	};
	auto Check = [&](DPackageAssetForTest* Object) {
		ASSERT_NE(Object, nullptr);
		EXPECT_EQ(Object->ExternalReference.Get(), LoadObject<DPrimaryDataAsset>(Testing::MakePackageLeafAssetObjectPathForTests(Left)));
		auto* Constant = LoadObject<DMaterialExpressionScalarConstant>(Testing::MakePackageLeafAssetObjectPathForTests(Right));
		ASSERT_NE(Constant, nullptr);
		EXPECT_EQ(Object->DefaultChild.Get(), Constant);
		EXPECT_FLOAT_EQ(Constant->Value, 37.5f);
		for (const auto& Path : {Left, Right})
		{
			auto* Info = Cast<DAssetImportData>(FindPackage(Path.GetView())->FindTopLevelAsset("SourceInfo"));
			ASSERT_NE(Info, nullptr);
			EXPECT_EQ(Info->GetState(), Metadata);
		}
		EXPECT_EQ(Object->Value, 42);
	};
	Evict();
	Check(LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Root)));
	Evict();

	Workers.emplace();
	const auto Owner = std::this_thread::get_id();
	bool bOwnerPostLoad = false;
	GAuthoredPostLoadProbe = [&](DObject&) { bOwnerPostLoad = std::this_thread::get_id() == Owner; };
	auto Request = GetStreamableManager().RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Root));
	ASSERT_TRUE(PumpUntil([&] { return Request->IsComplete(); }));
	ASSERT_FALSE(Request->HasError()) << Request->GetError()->ToString();
	Check(Cast<DPackageAssetForTest>(Request->GetLoadedAsset()));
	EXPECT_TRUE(bOwnerPostLoad);
}

#endif

TEST_F(FAsyncAssetLoadTests, LargeExportSetSurvivesCollectionAndJoinsFlush)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ExportSlices", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(Package, nullptr);
	for (int Index = 0; Index < 75; ++Index)
	{
		auto* Asset = NewObject<DPackageAssetForTest>(Package, FName(std::format("Slice{}", Index)), EObjectFlags::Public);
		ASSERT_NE(Asset, nullptr);
		Asset->Value = Index;
	}
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto Request = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ProcessAsyncLoading(0.0, 1);
	CollectGarbage(EObjectFlags::NoFlags);
	auto* Loaded = LoadPackage(Path);
	ASSERT_NE(Loaded, nullptr);
	ASSERT_TRUE(PumpUntil([&] { return Request->IsComplete(); }));
	EXPECT_EQ(Request->GetLoadedAsset(), Loaded);
	EXPECT_EQ(Loaded->GetTopLevelAssets().size(), 75u);
	auto* Last = Cast<DPackageAssetForTest>(Loaded->FindTopLevelAsset("Slice74"));
	ASSERT_NE(Last, nullptr);
	EXPECT_EQ(Last->Value, 74);
}

TEST_F(FAsyncAssetLoadTests, ReadySiblingPublishesWhileSharedReadIsBlocked)
{
	using namespace Durin;
	const auto Root = SaveAsset("PipelineRoot");
	const auto Slow = SaveAsset("PipelineA");
	const auto Fast = SaveAsset("PipelineB");
	auto Get = [](const FPackagePath& Path) {
		return LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	};
	auto* Parent = Get(Root);
	auto* A = Get(Slow);
	auto* B = Get(Fast);
	ASSERT_TRUE(Parent && A && B);
	Parent->ExternalReference = A;
	Parent->DefaultChild = B;
	ASSERT_TRUE(SavePackage(Parent->GetPackage()));
	for (auto* Asset : {Parent, A, B}) MarkObjectHierarchyAsGarbage(Asset->GetPackage());
	CollectGarbage(EObjectFlags::NoFlags);
	FScopedPreparationGate Scope;
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Scope.Gate, Slow](const auto& Path) {
		if (Path == Slow) Gate->Block();
	}});
	auto Request = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Root));
	ASSERT_TRUE(PumpUntil([&] { return Scope.Gate->Entered.IsTriggered(); }));
	auto Peer = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Slow));
	ASSERT_TRUE(PumpUntil([&] { return FindResidentPackage(Fast) != nullptr; }));
	EXPECT_FALSE(Request->IsComplete());
	EXPECT_EQ(FindResidentPackage(Root), nullptr);
	Peer->CancelHandle();
	Scope.Gate->Release.Trigger();
	ASSERT_TRUE(PumpUntil([&] { return Request->IsComplete(); }));
	EXPECT_FALSE(Request->HasError());
	EXPECT_TRUE(Peer->WasCanceled());
	EXPECT_FALSE(Scope.Gate->TimedOut.load());
	const std::array Files{std::filesystem::path(FindPackageExact(Slow)->PhysicalPath)};
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(Files, true));
}

TEST_F(FAsyncAssetLoadTests, ReplacementDuringBulkPreparationRejectsGenerationAndReleasesLease)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PipelineBulk", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Asset->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x31})));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto File = std::filesystem::path(FindPackageExact(Path)->PhysicalPath).replace_extension(".dbulk");
	auto Bytes = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Bytes && !Bytes->empty());
	FScopedPreparationGate Scope;
	AssetPrivate::SetPreparationHooksForTests({.AfterBulkBinding = [Gate = Scope.Gate](const auto&, uint64) {
		Gate->Block();
	}});
	auto Request = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Scope.Gate->Entered.IsTriggered(); }));
	const std::array Files{File};
	EXPECT_FALSE(FPackageFileAccess::TryAcquire(Files, true));
	Bytes->back() ^= std::byte{1};
	WriteTestBytes(File, *Bytes);
	std::filesystem::last_write_time(File, std::filesystem::last_write_time(File) + std::chrono::seconds(2));
	Scope.Gate->Release.Trigger();
	ASSERT_TRUE(PumpUntil([&] { return Request->IsComplete(); }));
	ASSERT_TRUE(Request->GetError());
	EXPECT_TRUE(Request->GetError()->Is(AssetLoadErrors::StaleData));
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(Files, true));
	auto* Loaded = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Loaded, nullptr);
	const auto Bad = Loaded->Payload.GetPayload().GetResult();
	ASSERT_FALSE(Bad);
	EXPECT_EQ(Bad.error().Status, EPackageResourceReadStatus::SegmentDigestMismatch);
	Bytes->back() ^= std::byte{1};
	WriteTestBytes(File, *Bytes);
	EXPECT_TRUE(Loaded->Payload.GetPayload().GetResult());
	EXPECT_FALSE(Scope.Gate->TimedOut.load());
}

TEST_F(FAsyncAssetLoadTests, UnusedCatalogHintDoesNotBlockCompletion)
{
	using namespace Durin;
	const auto Path = SaveAsset("PipelineHintRoot");
	const auto Hint = SaveAsset("PipelineHint");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Hint));
	RewriteSchemaTestPackage(Path, [&](auto& Tables) { Tables.Metadata.HardPackageDependencies.push_back(Hint); });
	ASSERT_TRUE(std::ranges::contains(FindPackageExact(Path)->Dependencies, Hint));
	FScopedPreparationGate Scope;
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Scope.Gate, Hint](const auto& Target) {
		if (Target == Hint) Gate->Block();
	}});
	auto Request = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Request->IsComplete(); }));
	EXPECT_FALSE(Request->HasError());
	EXPECT_FALSE(Scope.Gate->TimedOut.load());
	EXPECT_EQ(FindResidentPackage(Hint), nullptr);
	Scope.Gate->Release.Trigger();
	const std::array Files{std::filesystem::path(FindPackageExact(Hint)->PhysicalPath)};
	EXPECT_TRUE(PumpUntil([&] { return !!FPackageFileAccess::TryAcquire(Files, true); }));
}

TEST_F(FAsyncAssetLoadTests, ReadMemoryTracksOverlappingExecutionsBeyondTwoGiB)
{
	using namespace Durin;
	FPackageReadMemory Memory;
	uint64 First = 0, Second = 0, Third = 0;
	constexpr uint64 GiB = 1ull << 30;
	Memory.Update(First, GiB);
	Memory.Update(Second, GiB);
	Memory.Update(Third, GiB);
	EXPECT_EQ(Memory.GetPeakBytes(), 3 * GiB);
	Memory.Update(First, 1024);
	Memory.Update(Second, 0);
	Memory.Update(Third, 0);
	Memory.Update(Second, 3 * GiB);
	EXPECT_EQ(Memory.GetPeakBytes(), 3 * GiB + 1024);
}

TEST_F(FAsyncAssetLoadTests, BulkPreparationTracksDirectoryAndSharesColdRetryAfterCancellation)
{
	using namespace Durin;
	ASSERT_TRUE(Testing::AwaitAssetBaselineCapture());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/RetainedBudget", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const uint64 Size = EditorBulkDataExternalThreshold + 1;
	ASSERT_TRUE(Asset->Payload.UpdatePayload(FByteBuffer(Size, std::byte{1})));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));

	const auto File = FindPackageExact(Path);
	ASSERT_TRUE(File);
	const auto Main = FFileHelper::LoadFileToArray(File->PhysicalPath);
	ASSERT_TRUE(Main);
	ObjectPackage::FLinkerTables Tables;
	std::vector<FPackageBulkDataEntry> Entries;
	uint64 Retained = 0;
	ASSERT_TRUE(ObjectPackage::ReadPackageMetadata(*Main, Size, Path, Tables, &Entries, &Retained));
	ASSERT_EQ(Entries.size(), 1u);
	const uint64 Peak = Retained + Entries.capacity() * sizeof(FPackageBulkDataEntry);
	ASSERT_GT(Retained, Main->size());
	ASSERT_LT(Peak, Size);

	FScopedPreparationGate Scope;
	auto& Manager = GetStreamableManager();
	auto Tracked = std::make_shared<std::atomic<uint64>>(0);
	AssetPrivate::SetPreparationHooksForTests({.AfterBulkBinding = [Gate = Scope.Gate, Tracked](const auto&, uint64 Bytes) {
		Tracked->store(Bytes);
		Gate->Block();
	}});
	auto Pending = Manager.RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Scope.Gate->Entered.IsTriggered(); }));
	EXPECT_EQ(Tracked->load(), Peak);
	Pending->CancelHandle();
	Scope.Gate->Release.Trigger();
	const std::array Files{std::filesystem::path(File->PhysicalPath)};
	ASSERT_TRUE(PumpUntil([&] { return bool(FPackageFileAccess::TryAcquire(Files, true)); }));
	EXPECT_TRUE(Pending->WasCanceled());
	// The file lease ends at publication. A canceled request can still retain the resident package
	// until its completion is processed. Require a checked unload before the cold retry.
	ASSERT_TRUE(PumpUntil([&] { return Testing::EnsurePackageNotResident(Path).has_value(); }));

	auto Reads = std::make_shared<std::atomic_uint32_t>(0);
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Reads, Path](const auto& Target) {
		if (Target == Path) ++*Reads;
	}});
	auto Retry = Manager.RequestAsyncLoad(FSoftObjectPath(Path));
	auto Joined = Manager.RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Retry->IsComplete() && Joined->IsComplete(); }));
	ASSERT_NE(Retry->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Retry->GetLoadedAsset(), Joined->GetLoadedAsset());
	EXPECT_EQ(Reads->load(), 1u);
	EXPECT_FALSE(Scope.Gate->TimedOut);
}

TEST_F(FAsyncAssetLoadTests, CatalogSizeBoundsApplyToFreshSyncAndAsyncReads)
{
	using namespace Durin;
	const auto Path = SaveAsset("CatalogBound");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	const auto File = Entry->PhysicalPath;
	auto Bytes = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Bytes);
	Bytes->push_back(std::byte{});
	WriteTestBytes(File, *Bytes);
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadPackage(Path, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::StaleData));
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete(); }));
	ASSERT_TRUE(Handle->GetError());
	EXPECT_TRUE(Handle->GetError()->Is(AssetLoadErrors::StaleData));
	Bytes->pop_back();
	WriteTestBytes(File, *Bytes);
	EXPECT_NE(LoadPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, UnrelatedSaveDuringReadKeepsSyncAndAsyncSubscribersTogether)
{
	using namespace Durin;
	const auto Path = SaveAsset("JoinedRead");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto Before = GPackageAssetPostLoadCount;
	FScopedPreparationGate Scope;
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Scope.Gate](const auto&) { Gate->Block(); }});
	auto Pending = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Scope.Gate->Entered.IsTriggered(); }));
	SaveAsset("JoinedCatalogChange");
	Scope.Gate->Release.Trigger();
	FStreamableManager Manager;
	auto Sync = Manager.RequestSyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Sync->GetLoadedAsset(), nullptr);
	ASSERT_TRUE(PumpUntil([&] { return Pending->IsComplete(); }));
	EXPECT_FALSE(Pending->HasError());
	EXPECT_EQ(Pending->GetLoadedAsset(), Sync->GetLoadedAsset()->GetPackage());
	EXPECT_EQ(GPackageAssetPostLoadCount, Before + 1);
	EXPECT_FALSE(Scope.Gate->TimedOut);
}

TEST_F(FAsyncAssetLoadTests, RemappingDuringReadRejectsTheOldFileEvenWhenItStillExists)
{
	using namespace Durin;
	const auto Path = SaveAsset("RemappedSource");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	auto Replacement = *Entry;
	const auto Copy = Testing::GetTestWorkDirectory() / "Alternate.dasset";
	std::filesystem::copy_file(Entry->PhysicalPath, Copy, std::filesystem::copy_options::overwrite_existing);
	Replacement.PhysicalPath = Copy.generic_string();
	FScopedPreparationGate Scope;
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Scope.Gate](const auto&) { Gate->Block(); }});
	auto Pending = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Path));
	ASSERT_TRUE(PumpUntil([&] { return Scope.Gate->Entered.IsTriggered(); }));
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Replacement}}));
	Scope.Gate->Release.Trigger();
	ASSERT_TRUE(PumpUntil([&] { return Pending->IsComplete(); }));
	ASSERT_TRUE(Pending->GetError());
	EXPECT_TRUE(Pending->GetError()->Is(AssetLoadErrors::StaleData));
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {*Entry}}));
	EXPECT_NE(LoadPackage(Path), nullptr);
}

TEST_F(FAsyncAssetLoadTests, DependencyUsesCurrentSourceWhenDemandPromotesAHint)
{
	using namespace Durin;
	const auto Root = SaveAsset("PromoteRoot");
	const auto Leaf = SaveAsset("PromoteLeaf");
	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Root);
	auto* Source = LoadObject<DPackageAssetForTest>(ObjectPath);
	ASSERT_NE(Source, nullptr);
	Source->ExternalReference = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Leaf));
	ASSERT_NE(Source->ExternalReference, nullptr);
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Root));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Leaf));
	const auto Entry = FindPackageExact(Leaf);
	ASSERT_TRUE(Entry);
	auto Replacement = *Entry;
	const auto Copy = Testing::GetTestWorkDirectory() / "Promoted.dasset";
	std::filesystem::copy_file(Entry->PhysicalPath, Copy, std::filesystem::copy_options::overwrite_existing);
	Replacement.PhysicalPath = Copy.generic_string();
	FScopedPreparationGate Scope;
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Scope.Gate, Root](const auto& Path) {
		if (Path == Root) Gate->Block();
	}});
	auto Pending = GetStreamableManager().RequestAsyncLoad(ObjectPath);
	ASSERT_TRUE(PumpUntil([&] { return Scope.Gate->Entered.IsTriggered(); }));
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = Entry.Revision, .Replaces = {Replacement}}));
	Scope.Gate->Release.Trigger();
	ASSERT_TRUE(PumpUntil([&] { return Pending->IsComplete(); }));
	auto* Loaded = Cast<DPackageAssetForTest>(Pending->GetLoadedAsset());
	ASSERT_NE(Loaded, nullptr) << (Pending->GetError() ? Pending->GetError()->ToString() : "");
	ASSERT_NE(Loaded->ExternalReference, nullptr);
	EXPECT_EQ(Loaded->ExternalReference->GetPackage()->GetPackagePathIdentity(), Leaf);
}

TEST_F(FAsyncAssetLoadTests, RedirectEditsAffectFreshResolutionOnly)
{
	using namespace Durin;
	const auto First = SaveAsset("FirstDestination");
	const auto Second = SaveAsset("SecondDestination");
	FPackagePath AliasPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ChangingAlias", AliasPath));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(AliasPath, First, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(First));
	const auto Requested = Testing::MakePackageLeafAssetObjectPathForTests(AliasPath);
	FScopedPreparationGate Scope;
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Scope.Gate, First](const auto& Path) {
		if (Path == First) Gate->Block();
	}});
	auto Pending = GetStreamableManager().RequestAsyncLoad(Requested);
	ASSERT_TRUE(PumpUntil([&] { return Scope.Gate->Entered.IsTriggered(); }));
	const auto Entry = FindPackageExact(AliasPath);
	ASSERT_TRUE(Entry);
	auto Redirect = *Entry;
	Redirect.Dependencies = {Second};
	Redirect.TopLevelAssets.front().RedirectDestination = Testing::MakePackageLeafAssetObjectPathForTests(Second);
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = Entry.Revision, .Replaces = {Redirect}}));
	Scope.Gate->Release.Trigger();
	ASSERT_TRUE(PumpUntil([&] { return Pending->IsComplete(); }));
	ASSERT_NE(Pending->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Pending->GetLoadedAsset()->GetPackage()->GetPackagePathIdentity(), First);
	auto* Fresh = LoadObject<DPackageAssetForTest>(Requested);
	ASSERT_NE(Fresh, nullptr);
	EXPECT_EQ(Fresh->GetPackage()->GetPackagePathIdentity(), Second);
	EXPECT_FALSE(Scope.Gate->TimedOut);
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

TEST_F(FAsyncAssetLoadTests, ImportersRecoverFromDependencyFailureAndResolveTheSameObject)
{
	using namespace Durin;
	const auto First = SaveAsset("SharedExecutionFirst");
	const auto Second = SaveAsset("SharedExecutionSecond");
	const auto Leaf = SaveAsset("SharedExecutionLeaf");
	auto* Dependency = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Leaf));
	ASSERT_NE(Dependency, nullptr);
	for (const auto& Root : {First, Second})
	{
		auto* Object = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Root));
		ASSERT_NE(Object, nullptr);
		Object->ExternalReference = Dependency;
		ASSERT_TRUE(SavePackage(Object->GetPackage()));
	}
	for (const auto& Path : {First, Second, Leaf}) ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));

	GAuthoredPostLoadProbe = [Leaf](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() == Leaf)
			throw std::runtime_error("shared dependency failed");
	};
	FStreamableManager Other;
	for (bool Retry : {false, true})
	{
		if (Retry) GAuthoredPostLoadProbe = {};
		auto A = GetStreamableManager().RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(First));
		auto B = Other.RequestAsyncLoad(Testing::MakePackageLeafAssetObjectPathForTests(Second));
		ASSERT_TRUE(PumpUntil([&] { return A->IsComplete() && B->IsComplete(); }));
		for (const auto& Handle : {A, B})
		{
			EXPECT_EQ(Handle->HasError(), !Retry);
			if (!Retry)
			{
				ASSERT_TRUE(Handle->GetError());
				EXPECT_NE(Handle->GetError()->ToString().find("shared dependency failed"), std::string::npos);
			}
		}
		if (Retry)
		{
			CollectGarbage(EObjectFlags::NoFlags);
			auto* Left = Cast<DPackageAssetForTest>(A->GetLoadedAsset());
			auto* Right = Cast<DPackageAssetForTest>(B->GetLoadedAsset());
			ASSERT_TRUE(Left && Right);
			ASSERT_NE(Left->ExternalReference.Get(), nullptr);
			EXPECT_EQ(Left->ExternalReference.Get(), Right->ExternalReference.Get());
			EXPECT_EQ(Left->ExternalReference.Get()->GetPackage()->GetPackagePathIdentity(), Leaf);
		}
	}
}


TEST_F(FAsyncAssetLoadTests, CancelingImporterDoesNotCancelIndependentDependencyRequest)
{
	using namespace Durin;
	const auto Root = SaveAsset("CanceledImporter");
	const auto Leaf = SaveAsset("SurvivingImport");
	const auto LeafPath = Testing::MakePackageLeafAssetObjectPathForTests(Leaf);
	auto* Object = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Root));
	ASSERT_NE(Object, nullptr);
	Object->ExternalReference = LoadObject<DPackageAssetForTest>(LeafPath);
	ASSERT_NE(Object->ExternalReference, nullptr);
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Root));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Leaf));
	FStreamableManager Manager;
	auto Importer = Manager.RequestAsyncLoad(FSoftObjectPath(Root));
	auto Target = Manager.RequestAsyncLoad(LeafPath);
	ProcessAsyncLoading();
	Importer->CancelHandle();
	ASSERT_TRUE(PumpUntil([&] { return Target->IsComplete(); }));
	ASSERT_NE(Target->GetLoadedAsset(), nullptr);
	EXPECT_TRUE(Importer->WasCanceled());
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

TEST_F(FAsyncAssetLoadTests, DeepPackageChainResolvesReferencesAcrossGCAndTargetedFlush)
{
	using namespace Durin;
	constexpr int32 Count = 96;
	std::vector<DPackageAssetForTest*> Assets;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/EventChain{}", Index), Path));
		DPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		Asset->Value = Index;
		Asset->ExternalReference = Assets.empty() ? Asset : Assets.back();
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		Assets.push_back(Asset);
	}
	const auto Root = Assets.back()->GetPackage()->GetPackagePathIdentity();
	const auto Dependency = Assets[Count - 2]->GetPackage()->GetPackagePathIdentity();
	for (auto* Asset : Assets) MarkObjectHierarchyAsGarbage(Asset->GetPackage());
	CollectGarbage(EObjectFlags::NoFlags);

	// Collect while the root is waiting for its import, regardless of PostLoad scheduling.
	FScopedPreparationGate Hold;
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Hold.Gate, Dependency](const auto& Path) {
		if (Path == Dependency) Gate->Block();
	}});
	auto Request = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(Root));
	ASSERT_TRUE(PumpUntil([&] { return Hold.Gate->Entered.IsTriggered() || Request->IsComplete(); }));
	ASSERT_TRUE(Hold.Gate->Entered.IsTriggered()) << (Request->GetError() ? Request->GetError()->ToString() : "Unexpected completion");
	CollectGarbage(EObjectFlags::NoFlags);
	Hold.Gate->Release.Trigger();

	auto* Loaded = LoadPackage(Root);
	ASSERT_NE(Loaded, nullptr);
	ASSERT_TRUE(PumpUntil([&] { return Request->IsComplete(); }));
	EXPECT_FALSE(Hold.Gate->TimedOut.load());
	ASSERT_EQ(Request->GetLoadedAsset(), Loaded);
	ASSERT_EQ(Loaded->GetTopLevelAssets().size(), 1u);
	auto* Asset = Cast<DPackageAssetForTest>(Loaded->GetTopLevelAssets().front());
	for (int32 Index = Count - 1; Index > 0; --Index)
	{
		ASSERT_NE(Asset, nullptr) << Index;
		EXPECT_EQ(Asset->Value, Index);
		Asset = Cast<DPackageAssetForTest>(Asset->ExternalReference.Get());
	}
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(Asset->Value, 0);
	EXPECT_EQ(Asset->ExternalReference.Get(), Asset);
}

TEST_F(FAsyncAssetLoadTests, DiamondRetryResolvesBothBranchesToTheSameAsset)
{
	using namespace Durin;
	const auto Root = SaveAsset("DiamondRoot");
	const auto Left = SaveAsset("DiamondLeft");
	const auto Right = SaveAsset("DiamondRight");
	const auto Leaf = SaveAsset("DiamondShared");
	auto Get = [](const FPackagePath& Path) {
		return LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	};
	auto* Parent = Get(Root);
	auto* A = Get(Left);
	auto* B = Get(Right);
	auto* Shared = Get(Leaf);
	ASSERT_TRUE(Parent && A && B && Shared);
	A->ExternalReference = Shared;
	B->ExternalReference = Shared;
	Parent->ExternalReference = A;
	Parent->DefaultChild = B;
	for (auto* Asset : {A, B, Parent}) ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	for (auto* Asset : {Parent, A, B, Shared}) MarkObjectHierarchyAsGarbage(Asset->GetPackage());
	CollectGarbage(EObjectFlags::NoFlags);
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() == Root) throw std::runtime_error("fail diamond root");
	};
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadPackage(Root, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_EQ(FindResidentPackage(Root), nullptr);
	GAuthoredPostLoadProbe = {};
	Parent = Get(Root);
	ASSERT_NE(Parent, nullptr);
	A = Cast<DPackageAssetForTest>(Parent->ExternalReference.Get());
	B = Cast<DPackageAssetForTest>(Parent->DefaultChild.Get());
	ASSERT_TRUE(A && B);
	EXPECT_EQ(A->ExternalReference.Get(), B->ExternalReference.Get());
	EXPECT_EQ(A->ExternalReference.Get(), Get(Leaf));
}

TEST_F(FAsyncAssetLoadTests, CycleCanRetryAfterSerializationAndPostLoadErrors)
{
	using namespace Durin;
	const auto A = SaveAsset("RollbackCycleA");
	const auto B = SaveAsset("RollbackCycleB");
	const auto C = SaveAsset("RollbackCycleC");
	std::array<DPackageAssetForTest*, 3> Assets{};
	size_t Index = 0;
	for (const auto& Path : {A, B, C})
	{
		auto* Asset = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
		ASSERT_NE(Asset, nullptr);
		Assets[Index++] = Asset;
	}
	for (size_t I = 0; I < Assets.size(); ++I)
	{
		Assets[I]->ExternalReference = Assets[(I + 1) % Assets.size()];
		ASSERT_TRUE(SavePackage(Assets[I]->GetPackage()));
	}
	for (auto* Asset : Assets) MarkObjectHierarchyAsGarbage(Asset->GetPackage());
	CollectGarbage(EObjectFlags::NoFlags);
	GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
		if (Object.GetPackage()->GetPackagePathIdentity() == B)
			Ar.SetError("injected cycle restore failure");
	};
	EXPECT_EQ(LoadPackage(A), nullptr);
	GAuthoredLoadProbe = {};
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() == B)
			throw std::runtime_error("injected cycle PostLoad failure");
	};
	EXPECT_EQ(LoadPackage(A), nullptr);
	GAuthoredPostLoadProbe = {};

	auto* Root = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(A));
	ASSERT_NE(Root, nullptr);
	auto* Peer = Cast<DPackageAssetForTest>(Root->ExternalReference.Get());
	ASSERT_NE(Peer, nullptr);
	auto* Last = Cast<DPackageAssetForTest>(Peer->ExternalReference.Get());
	ASSERT_NE(Last, nullptr);
	EXPECT_EQ(Last->ExternalReference.Get(), Root);
}

TEST_F(FAsyncAssetLoadTests, HardReferenceCycleResolvesPeerValuesAndPreloadedDependency)
{
	using namespace Durin;
	const auto APath = SaveAsset("AsyncCycleA");
	const auto BPath = SaveAsset("AsyncCycleB");
	const auto CPath = SaveAsset("AsyncCycleDependency");
	DPackageAssetForTest *A = nullptr, *B = nullptr;
	{
		auto LoadedValue = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(APath), Durin::EObjectLoadFlags::NoWarn);
		A = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	{
		auto LoadedValue = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(BPath), Durin::EObjectLoadFlags::NoWarn);
		B = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	auto* C = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(CPath));
	ASSERT_NE(C, nullptr);
	C->Value = 937;
	ASSERT_TRUE(SavePackage(C->GetPackage()));
	A->ExternalReference = B;
	B->ExternalReference = A;
	B->DefaultChild = C;
	ASSERT_TRUE(SavePackage(A->GetPackage()));
	ASSERT_TRUE(SavePackage(B->GetPackage()));
	MarkObjectHierarchyAsGarbage(A->GetPackage());
	MarkObjectHierarchyAsGarbage(B->GetPackage());
	MarkObjectHierarchyAsGarbage(C->GetPackage());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	uint32 Notifications = 0;
	int32 ImportedValue = 0;
	GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
		if (Object.GetPackage()->GetPackagePathIdentity() != BPath) return;
		auto* Dependency = Cast<DPackageAssetForTest>(static_cast<DPackageAssetForTest&>(Object).DefaultChild.Get());
		ASSERT_NE(Dependency, nullptr);
		Ar.Preload(Dependency);
		ASSERT_FALSE(Ar.IsError());
		ImportedValue = Dependency->Value;
	};
	GAuthoredPostLoadProbe = [&](DObject& Object) {
		if (Object.GetPackage()->GetPackagePathIdentity() == CPath) return;
		++Notifications;
		const auto* Peer = static_cast<DPackageAssetForTest&>(Object).ExternalReference.Get();
		ASSERT_NE(Peer, nullptr);
		EXPECT_EQ(static_cast<const DPackageAssetForTest*>(Peer)->Value, 42);
	};
	auto Handle = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(APath));
	auto Other = GetStreamableManager().RequestAsyncLoad(FSoftObjectPath(BPath));
	ASSERT_TRUE(PumpUntil([&] { return Handle->IsComplete() && Other->IsComplete(); }));
	ASSERT_FALSE(Other->HasError());
	EXPECT_EQ(Other->GetLoadedAsset(), FindResidentPackage(BPath));
	EXPECT_EQ(ImportedValue, 937);
	ASSERT_FALSE(Handle->HasError()) << (Handle->GetError() ? Handle->GetError()->ToString() : std::string{});
	EXPECT_EQ(Notifications, 2u);
	EXPECT_EQ(Handle->GetLoadedAsset(), FindResidentPackage(APath));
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
	EXPECT_EQ(Escaped->GetLoadedAsset(), nullptr);
	EXPECT_EQ(FindResidentPackage(Other), nullptr);
}

TEST_F(FPackageAssetTests, ObjectPreloadOrdersOutersAndSkipsDuplicates)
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
				EXPECT_FALSE(Ar.IsError());
			}
			else if (Asset.Value == 200) Order.push_back("Middle");
			else
			{
				Order.push_back("Leaf");
				Ar.Preload(Asset.ExternalReference.Get());
				EXPECT_EQ(static_cast<DPackageAssetForTest*>(Object.GetOuter())->Value, 200);
			}
			EXPECT_EQ(Notifications, 0u);
		};
		GAuthoredPostLoadProbe = [&](DObject&) { ++Notifications; };
		std::optional<UnifiedError::FError> Error;
		DPackage* Package = nullptr;
		EXPECT_NO_THROW(Package = LoadPackage(Path, &Error));
		EXPECT_TRUE(bPreloadReturned);
		EXPECT_EQ(Order, (std::vector<std::string>{"RootEnter", "Middle", "Leaf", "RootExit"}));
		ASSERT_NE(Package, nullptr);
		EXPECT_FALSE(Error);
		EXPECT_EQ(Notifications, 3u);
		GAuthoredLoadProbe = {}; GAuthoredPostLoadProbe = {};
		ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	}
	ASSERT_NE(LoadPackage(Path), nullptr);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, PackageLoadContextRetainsFirstFailureAndStopsLaterExports)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	TStrongObjectPtr<DImportMetadataForTest> Asset(NewObject<DImportMetadataForTest>());
	ObjectPackage::FPropertyTag Field{.DeclaringType = Asset->GetClass()->GetQualifiedName().ToString(),
		.FieldName = "SchemaVersion", .Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::U32), .Value = {.Unsigned = 7}};
	ObjectPackage::FLinkerTables Linker;
	DObject* Objects[] = {Asset.Get()};
	FPackageLoadContext Load(Linker);
	const auto OriginalType = Field.Type;
	Field.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::String);
	Load.SerializeExport(*Asset, std::span{&Field, 1}, Objects, {});
	ASSERT_TRUE(Load.IsError());
	const auto Diagnostic = Load.GetError().ToString();
	const auto OriginalValue = Asset->SchemaVersion;
	Field.Type = OriginalType;
	Field.Value.Unsigned = 9;
	Load.SerializeExport(*Asset, std::span{&Field, 1}, Objects, {});
	EXPECT_EQ(Load.GetError().ToString(), Diagnostic);
	EXPECT_EQ(Asset->SchemaVersion, OriginalValue);
	// An independent operation has independent error state and can read the same data.
	FPackageLoadContext Independent(Linker);
	Independent.SerializeExport(*Asset, std::span{&Field, 1}, Objects, {});
	EXPECT_FALSE(Independent.IsError());
	EXPECT_EQ(Asset->SchemaVersion, 9u);
	EXPECT_EQ(Load.GetError().ToString(), Diagnostic);
}

TEST_F(FPackageAssetTests, ObservedOverrideRestorationMatchesStrictAndRejectsFailedOrFilteredEvidence)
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
		.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::U32), .Provenance = ObjectPackage::EPropertyProvenance::Forced,
		.Value = {.Unsigned = 1}};
	ObjectPackage::FLinkerTables Linker;
	DObject* Objects[] = {Fast.Get()};
	FAuthoredOverrideDiagnostic Diagnostic;
	bool bObserved = false;
	const FPackageOverrideRestore Publish = [&](FPackageLoadContext& Load, std::unique_ptr<FOverriddenPropertyRestoreContext> Evidence) -> void {
		bObserved = true;
		if (!Evidence || !Evidence->IsEligible()) return Load.Fail(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Expected eligible reflected evidence."});
		EXPECT_EQ(Evidence->GetFallbackReason(), EOverrideRestoreFallbackReason::None);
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
	const std::array Entries{FAuthoredOverrideEntry{Path, EAuthoredOverrideProvenance::Forced}};
	ASSERT_TRUE(FOverridableManager::RestoreOverriddenPropertyOperation(*Strict, Entries, &Diagnostic));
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
	Field.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::String);
	bObserved = false;
	EXPECT_FALSE(ReadPackageExportForTest(*Fast, std::span{&Field, 1}, Linker, Objects, {}, {}, Publish));
	EXPECT_FALSE(bObserved);
	EXPECT_EQ(FOverridableManager::GetOverriddenProperties(*Fast), Published);
}

TEST_F(FPackageAssetTests, CompleteRoundTripLeavesClassDefaultsUninitialized)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CompleteContainers", Path));
	DObservedMathAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	auto* Class = Source->GetClass();
	ASSERT_EQ(Class->GetDefaultObjectState(), EClassDefaultObjectState::Uninitialized);
	Source->Values = {FVector3(7.0, 8.0, 9.0)};
	ASSERT_TRUE(SavePackage(Source->GetPackage(), {.Mode = EPackageSaveMode::Complete}));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto* Loaded = LoadObject<DObservedMathAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path),
		EObjectLoadFlags::NoWarn);
	ASSERT_NE(Loaded, nullptr);
	ASSERT_EQ(Loaded->Values.size(), 1u);
	EXPECT_EQ(Loaded->Values.front(), FVector3(7.0, 8.0, 9.0));
	EXPECT_EQ(Class->GetDefaultObjectState(), EClassDefaultObjectState::Uninitialized);
	EXPECT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, ObservedNestedContainerReplacementsMatchStrictNormalization)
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
	const auto Written = EncodeTestPackage(Source->GetPackage(), Encoded, Durin::EPackageSaveMode::Complete);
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
		Field.Type = bMap
			? ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::Map, {}, 0,
				std::array{Field.Type.GetParameter(0), Vector.Type})
			: ObjectPackage::FPropertyTypeName::TryIntern(Field.Type.GetKind(), {}, Field.Type.GetNumericParameter(),
				std::array{Vector.Type});
		if (bMap) Field.Value.Elements[1] = Vector.Value;
		else for (auto& Value : Field.Value.Elements) Value = Vector.Value;
		const size_t Count = bMap ? 1 : Field.Value.Elements.size();
		for (size_t Index = 0; Index < Count; ++Index)
		{
			auto Path = FieldPath(Field.FieldName.c_str());
			if (bMap)
			{
				FByteBuffer Token;
				ASSERT_TRUE(ObjectPackage::BuildCanonicalMapKeyToken(Field.Type.GetParameters()[0], Field.Value.Elements[0], Token));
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
	ASSERT_TRUE(FOverridableManager::RestoreOverriddenPropertyOperation(*Strict, StrictEntries));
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

TEST_F(FPackageAssetTests, RedirectingSharedTypesPreservesOtherLinkerSignatures)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate::LinkerSchema;
	using K = ObjectPackage::EValueKind;
	using T = ObjectPackage::FPropertyTypeName;
	const auto Key = T::TryIntern(K::Name);
	const auto Old = T::TryIntern(K::Struct, "Tests::OldValue");
	const auto Map = T::TryIntern(K::Map, {}, 0, std::array{Key, Old});
	ObjectPackage::FPropertyTag Original{.DeclaringType = "Tests::NativeProjection", .FieldName = "Values", .Type = Map};
	auto Redirected = Original;
	auto& Type = Redirected.Type;
	Type = RemapType(Type, [](K Kind, std::string& Name)
	{
		if (Kind == K::Struct && Name == "Tests::OldValue") Name = "Tests::NewValue";
	});
	ASSERT_FALSE(Type.IsEmpty());
	EXPECT_EQ(Type.GetParameter(0), Key);
	EXPECT_EQ(Type.GetParameter(1).GetQualifiedName(), "Tests::NewValue");
	EXPECT_EQ(Original.Type, Map);
	EXPECT_EQ(Map.GetParameter(1).GetQualifiedName(), "Tests::OldValue");
}

TEST_F(FPackageAssetTests, SchemaInspectionRetainsFailedReadEvidence)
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
	EXPECT_NE(Result.error().GetMessage().find(std::format("size {}", Handle.Size())), std::string::npos);
	const auto Cook = ToCookInputResult(Result.error());
	EXPECT_EQ(Cook.Status, ECookInputStatus::IoError);
	ASSERT_NE(Cook.GetError(), nullptr);
	EXPECT_TRUE(Cook.GetError()->Is(PackageReadErrors::IoError));
}


TEST_F(FPackageAssetTests, ByteSourceClearsOptionalDiagnosticAfterSuccessfulRead)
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

#if DURIN_WITH_EDITOR
TEST_F(FPackageAssetTests, CompatibilityAuditRetainsIoCauseWithoutLoadingObjects)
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
#endif

TEST_F(FPackageAssetTests, SaveOmitsTransientSubtreesAndTheirHardReferences)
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
		auto LoadedValue = LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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

TEST_F(FPackageAssetTests, NativeReferenceWithRetiredSpellingMustBindOrFail)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, TargetPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NativeOwner", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NativeTarget", TargetPath));
	DPackageAssetForTest* Source = nullptr;
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	const auto File = FindPackageExact(TargetPath)->PhysicalPath;
	struct FReset { ~FReset() { GPackageVersionProbe = {}; GAuthoredLoadProbe = {}; } } Reset;
	DObject* Reference = Target;
	GPackageVersionProbe = [&](DObject& Object, FStructuredArchive::FRecord& Record) {
		if (Object.GetPackage()->GetPackagePathIdentity() == Path)
			SerializeField(Record, {FName("Tests::DPackageAssetForTest"), FName("RetiredReference"),
				FArchiveLogicalTypeDescriptor::Object(DObject::StaticClass()->GetQualifiedName())}, Reference);
	};
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	const auto References = ReadAssetPackageReferences(FindPackageExact(Path)->PhysicalPath, Path);
	ASSERT_TRUE(References) << References.error().ToString();
	ASSERT_EQ(References->Edges.size(), 1u);
	EXPECT_EQ(References->Edges.front().TargetPath.GetPackagePath(), TargetPath);
	Reference = nullptr;
	RestartAssetRuntimeForTests();
	ASSERT_NE(LoadPackage(Path), nullptr);
	ASSERT_NE(Reference, nullptr);
	EXPECT_EQ(Reference->GetPackage()->GetPackagePathIdentity(), TargetPath);
	RestartAssetRuntimeForTests();
	ASSERT_TRUE(std::filesystem::remove(File));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadPackage(Path, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::MissingDependency)) << Error->ToString();
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FPackageAssetTests, RemovedAuthoredFieldsIgnoreUnavailableImportsAndPreserveSourceUntilSave)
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
	// Registry hints do not authorize a load of a removed field.
	auto Corrupt = FFileHelper::LoadFileToArray(TargetFile);
	ASSERT_TRUE(Corrupt);
	Corrupt->back() ^= std::byte{1};
	WriteTestBytes(TargetFile, *Corrupt);
	ASSERT_EQ(LoadPackage(TargetPath), nullptr);
		ASSERT_TRUE(FindPackageExact(TargetPath));
	ASSERT_TRUE(std::ranges::contains(FindPackageExact(Path)->Dependencies, TargetPath));
	auto* WithTarget = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(WithTarget, nullptr);
	EXPECT_EQ(WithTarget->ExternalReference.Get(), nullptr);
	EXPECT_EQ(FindResidentPackage(TargetPath), nullptr);
	const std::array Files{std::filesystem::path(TargetFile)};
	EXPECT_TRUE(FPackageFileAccess::TryAcquire(Files, true));
	RestartAssetRuntimeForTests();
	ASSERT_TRUE(std::filesystem::remove(TargetFile));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	DPackage* Loaded = nullptr;
	const auto Result = LoadPackage(Path, &ResultError);
	Loaded = Result;
	ASSERT_TRUE(Result) << (*ResultError);
	auto* Asset = Cast<DPackageAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(Asset->Value, 0);
	EXPECT_EQ(Asset->Label, "preserved");
	EXPECT_EQ(Asset->ExternalReference.Get(), nullptr);
	EXPECT_FALSE(Loaded->IsDirty());
	EXPECT_TRUE(Loaded->IsCanonicalResaveRecommended());
	EXPECT_EQ(FindPackage(TargetPath.GetView()), nullptr);
	auto AfterRead = FFileHelper::LoadFileToArray(SourceFile);
	ASSERT_TRUE(AfterRead) << AfterRead.error().GetMessage();
	After = std::move(*AfterRead);
	EXPECT_EQ(Before, After);
	FPackageSchemaInspection Inspection;
	AssetPrivate::FMemoryAssetPackageByteSource ByteSource(Before);
	ASSERT_TRUE(AssetPrivate::TaggedPackage::InspectSchema(ByteSource, Path,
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
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_FALSE(Loaded->IsCanonicalResaveRecommended());
}

TEST_F(FPackageAssetTests, RemovedNestedFieldsInStructArraysAreOmittedFromAuthoredIntent)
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
	const auto Result = LoadPackage(Path, &ResultError);
	Loaded = Result;
	ASSERT_TRUE(Result) << (*ResultError);
	auto* Asset = Cast<DContainerMigrationAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
	ASSERT_NE(Asset, nullptr);
	ASSERT_EQ(Asset->Values.size(), 2u);
	EXPECT_EQ(Asset->Values[0].Value, 0.0f);
	EXPECT_EQ(Asset->Values[1].Value, 0.0f);
	ASSERT_TRUE(SavePackage(Loaded));
	RestartAssetRuntimeForTests();
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
}

TEST_F(FPackageAssetTests, RemovedNestedReferenceDoesNotRequireCorruptTarget)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, TargetPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NestedRetired", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NestedRetiredTarget", TargetPath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	DMathStructAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->References.resize(2);
	Source->References.front().Reference = Target;
	Source->References.back().Reference = Target;
	ASSERT_TRUE(SavePackage(Source->GetPackage(), {.Mode = EPackageSaveMode::Complete}));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		auto& Tags = Linker.Exports.front().Properties;
		auto Array = std::ranges::find(Tags, "References", &ObjectPackage::FPropertyTag::FieldName);
		ASSERT_NE(Array, Tags.end());
		auto& Fields = Array->Value.Elements.at(0).Properties;
		auto Ref = std::ranges::find(Fields, "Reference", &ObjectPackage::FPropertyTag::FieldName);
		ASSERT_NE(Ref, Fields.end());
		Ref->FieldName = "RetiredReference";
	}));
	const auto Mixed = ReadAssetPackageReferences(FindPackageExact(Path)->PhysicalPath, Path);
	ASSERT_TRUE(Mixed);
	ASSERT_EQ(Mixed->Edges.size(), 1u);
	EXPECT_EQ(Mixed->Edges.front().DisplayRoute, "References[1].Reference");
	RestartAssetRuntimeForTests();
	auto* Live = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Live, nullptr);
	ASSERT_EQ(Live->References.size(), 2u);
	EXPECT_EQ(Live->References.front().Reference.Get(), nullptr);
	EXPECT_NE(Live->References.back().Reference.Get(), nullptr);
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		RenameSchemaTestField(Linker, "Tests::FDefaultReferenceValue", "Reference", "RetiredReference");
	}));
	const auto Retired = ReadAssetPackageReferences(FindPackageExact(Path)->PhysicalPath, Path);
	ASSERT_TRUE(Retired);
	EXPECT_TRUE(Retired->Edges.empty());
	RestartAssetRuntimeForTests();
	const auto File = FindPackageExact(TargetPath)->PhysicalPath;
	auto Bytes = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Bytes);
	Bytes->back() ^= std::byte{1};
	WriteTestBytes(File, *Bytes);
	ASSERT_EQ(LoadPackage(TargetPath), nullptr);
	auto* Loaded = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Loaded, nullptr);
	ASSERT_EQ(Loaded->References.size(), 2u);
	EXPECT_EQ(Loaded->References.front().Reference.Get(), nullptr);
	EXPECT_EQ(Loaded->References.back().Reference.Get(), nullptr);
	EXPECT_EQ(FindResidentPackage(TargetPath), nullptr);
}

TEST_F(FPackageAssetTests, CurrentFieldTypeMismatchIsNotDiscarded)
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
		for (auto& Export : Linker.Exports)
			for (auto& Property : Export.Properties)
				if (Property.FieldName == "Value")
				{
					Property.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::F32);
					Property.Value = {.FloatingBits = std::bit_cast<uint32>(13.0f)};
				}
	}));
	RestartAssetRuntimeForTests();
	DPackage* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::UnsupportedProperty));
	}
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
}

TEST_F(FPackageAssetTests, HistoricalRoutesStillConvertAndRejectIncompatibleStoredTypes)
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
			const ObjectPackage::FPropertyTypeName Type = ObjectPackage::FPropertyTypeName::TryIntern(bWrongType
				? ObjectPackage::EValueKind::String : ObjectPackage::EValueKind::I32);
			ObjectPackage::FSerializedValue Value;
			if (bWrongType) Value.Text = "invalid";
			else Value.Signed = 7;
			Linker.Exports.front().Properties.push_back({
				.DeclaringType = "Tests::DSchemaMigrationAssetForTest", .FieldName = "Left",
				.Type = Type, .Value = Value});
		}));
		RestartAssetRuntimeForTests();
		DPackage* Loaded = nullptr;
		FAssetLoadAudit Audit;
		FScopedAssetLoadAudit AuditScope(Audit);
		const auto Result = LoadPackage(Path, &ResultError);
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
		ASSERT_EQ(Audit.DeprecatedRouteEvidence.size(), 1u);
		EXPECT_EQ(Audit.DeprecatedRouteEvidence.front().DeprecatedPropertyName, "Left_DEPRECATED");
	}
}

TEST_F(FPackageAssetTests, LegacyFieldNormalizationPreservesCallbackMutationsAndSourceBytes)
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
	// LegacyValue sorts before Scores, but its current name Value sorts after it.
	Source->Label = "before";
	Source->NamedScores = {{"between", 43}};
	Source->Scores = {17, 29};
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		RenameSchemaTestField(Linker, "Tests::DPackageAssetForTest", "Value", "LegacyValue");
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
	const auto Ordinary = LoadPackage(Path, &OrdinaryError);
	ASSERT_TRUE(Ordinary);
	EXPECT_TRUE(Ordinary->IsCanonicalResaveRecommended());
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	FAssetLoadAudit Audit;
	FScopedAssetLoadAudit AuditScope(Audit);
	const auto Loaded = LoadPackage(Path, &LoadedError);
	ASSERT_TRUE(Loaded) << (*LoadedError);
	auto* Asset = Cast<DPackageAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(Asset->Value, 173);
	EXPECT_EQ(Asset->Label, "before");
	EXPECT_EQ(Asset->NamedScores.at("between"), 43);
	EXPECT_EQ(Asset->Scores, (std::vector<int32>{17, 29}));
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

TEST_F(FPackageAssetTests, NestedLegacyFieldsNormalizeForDeltaAndCompleteValues)
{
	using namespace Durin;
	for (auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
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
			RenameSchemaTestField(Linker, "Tests::FMigratingValue", "Value", "LegacyNestedValue");
			auto& Tags = Linker.Exports.front().Properties;
			auto Values = std::ranges::find(Tags, "Values", &ObjectPackage::FPropertyTag::FieldName);
			ASSERT_NE(Values, Tags.end());
			ASSERT_EQ(Values->Value.Elements.size(), 2u);
			for (auto& Element : Values->Value.Elements)
			{
				ASSERT_EQ(Element.Properties.size(), 1u);
				Element.Properties.front().Provenance = ObjectPackage::EPropertyProvenance::Forced;
			}
		}));
		const auto Bytes = FFileHelper::LoadFileToArray(Testing::GetTestWorkDirectory() / "Assets" / "NestedLegacyField.dasset");
		ASSERT_TRUE(Bytes);
		AssetPrivate::FMemoryAssetPackageByteSource ByteSource(*Bytes);
		FPackageSchemaInspection Inspection;
		ASSERT_TRUE(AssetPrivate::TaggedPackage::InspectSchema(ByteSource, Path,
			FReflectionSchemaCatalog::Capture(), Inspection, nullptr, true, {}));
		EXPECT_EQ(Inspection.CanonicalizationEvidence.size(), Source->Values.size());
		RestartAssetRuntimeForTests();
		FAssetLoadAudit Audit;
		FScopedAssetLoadAudit AuditScope(Audit);
		const auto Loaded = LoadPackage(Path, &LoadedError);
		ASSERT_TRUE(Loaded) << (*LoadedError);
		auto* Asset = Cast<DContainerMigrationAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
		ASSERT_NE(Asset, nullptr);
		ASSERT_EQ(Asset->Values.size(), 2u);
		EXPECT_FLOAT_EQ(Asset->Values[0].Value, 11.0f);
		EXPECT_FLOAT_EQ(Asset->Values[1].Value, 22.0f);
		EXPECT_TRUE(Audit.DeprecatedRouteEvidence.empty());
		const auto Overrides = FOverridableManager::GetOverriddenProperties(*Asset);
		ASSERT_TRUE(Overrides);
		ASSERT_EQ(Overrides->GetEntries().size(), 1u);
		const auto& Boundary = Overrides->GetEntries().front().Path;
		ASSERT_EQ(Boundary.size(), 1u);
		EXPECT_EQ(Boundary.front().FieldName, FName("Values"));
		ASSERT_EQ(Audit.CanonicalizationEvidence.size(), Asset->Values.size());
		for (const auto& Entry : Audit.CanonicalizationEvidence)
			EXPECT_EQ(Entry.StoredIdentity, "LegacyNestedValue");
		EXPECT_NE(Audit.CanonicalizationEvidence.front().LogicalPath, Audit.CanonicalizationEvidence.back().LogicalPath);
	}
}

TEST_F(FPackageAssetTests, RemovedContainersIgnoreNestedAliasesAndCollisions)
{
	using namespace Durin;
	for (bool Collision : {false, true})
	{
		InitializeAssetTests();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/RetiredContainer", Path));
		DContainerMigrationAssetForTest* Source = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
		Source->Values = {{11.0f, 0}};
		ASSERT_TRUE(SavePackage(Source->GetPackage()));
		ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [Collision](auto& Linker) {
			auto& Tags = Linker.Exports.front().Properties;
			auto Values = std::ranges::find(Tags, "Values", &ObjectPackage::FPropertyTag::FieldName);
			ASSERT_NE(Values, Tags.end());
			Values->FieldName = "RetiredValues";
			ASSERT_EQ(Values->Value.Elements.size(), 1u);
			auto& Members = Values->Value.Elements.front().Properties;
			auto Field = std::ranges::find(Members, "Value", &ObjectPackage::FPropertyTag::FieldName);
			ASSERT_NE(Field, Members.end());
			Field->FieldName = "LegacyNestedValue";
			if (Collision)
			{
				auto Current = *Field;
				Current.FieldName = "Value";
				Members.push_back(std::move(Current));
			}
		}));
		{
			using namespace Durin::AssetPrivate;
			auto Storage = FPreparedPackageResource::Read(Path, FindPackageExact(Path)->PhysicalPath, 1024 * 1024);
			ASSERT_TRUE(Storage);
			std::array<FPackageGraphSource, 1> Sources;
			Sources.front().PackagePath = Path;
			Sources.front().Storage = std::move(*Storage);
			FPackageGraphPrepareOptions Options;
			Options.AdmittedClasses = {DContainerMigrationAssetForTest::StaticClass(), DObject::StaticClass()};
			std::vector<FPreparedPackageGraph> Graphs;
			const auto Result = PreparePackageGraphs(Sources, Options, Graphs);
			ASSERT_TRUE(Result) << FormatPackageGraphPrepareError(Result);
			ASSERT_EQ(Graphs.size(), 1u);
			auto* Prepared = Cast<DContainerMigrationAssetForTest>(Graphs.front().GetPackage()->FindTopLevelAsset(FName(Path.GetPackageName())));
			ASSERT_TRUE(Prepared);
			EXPECT_TRUE(Prepared->Values.empty());
		}
		RestartAssetRuntimeForTests();
		FAssetLoadAudit Audit;
		FScopedAssetLoadAudit Scope(Audit);
		auto* Loaded = LoadPackage(Path);
		ASSERT_TRUE(Loaded);
		auto* Asset = Cast<DContainerMigrationAssetForTest>(Loaded->FindTopLevelAsset(FName(Path.GetPackageName())));
		ASSERT_TRUE(Asset);
		EXPECT_TRUE(Asset->Values.empty());
		EXPECT_TRUE(Audit.CanonicalizationEvidence.empty());
		EXPECT_TRUE(Loaded->IsCanonicalResaveRecommended());
	}
}

TEST_F(FPackageAssetTests, CanonicalFieldIdentityCollisionsPreventPostLoadAndPublication)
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
		auto& Tags = Linker.Exports.front().Properties;
		const auto Field = std::ranges::find(Tags, "Value", &ObjectPackage::FPropertyTag::FieldName);
		ASSERT_NE(Field, Tags.end());
		auto Alias = *Field;
		Alias.FieldName = "LegacyValue";
		Tags.push_back(std::move(Alias));
	}));
	RestartAssetRuntimeForTests();
	const uint32 Before = GPackageAssetPostLoadCount;
	const auto Loaded = LoadPackage(Path, &LoadedError);
	ASSERT_FALSE(Loaded);
	ASSERT_TRUE(LoadedError);
	EXPECT_TRUE(LoadedError->Is(PackageReadErrors::CorruptFile));
	EXPECT_EQ(GPackageAssetPostLoadCount, Before);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FPackageAssetTests, PreparedLinkerTablesKeepBatchPropertyRoutesIndependentOfInputLifetime)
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
		EXPECT_EQ(Package->IsCanonicalResaveRecommended(), Index == 1);
	}
}

TEST_F(FPackageAssetTests, SameNestedNameBindsByStoredTypeWithinOnePackage)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/MixedNestedTypes", Path));
	DContainerMigrationAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Values = {{11.0f, 0}, {22.0f, 0}, {33.0f, 0}};
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		auto& Tags = Linker.Exports.front().Properties;
		auto Values = std::ranges::find(Tags, "Values", &ObjectPackage::FPropertyTag::FieldName);
		ASSERT_NE(Values, Tags.end());
		ASSERT_EQ(Values->Value.Elements.size(), 3u);
		auto& Middle = Values->Value.Elements[1].Properties;
		ASSERT_EQ(Middle.size(), 1u);
		ASSERT_EQ(Middle.front().FieldName, "Value");
		Middle.front().Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::I32);
		Middle.front().Value = {.Signed = 7};
		Middle.front().Provenance = ObjectPackage::EPropertyProvenance::Forced;
	}));
	RestartAssetRuntimeForTests();
	FAssetLoadAudit Audit;
	FScopedAssetLoadAudit AuditScope(Audit);
	auto* Package = LoadPackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Asset = Cast<DContainerMigrationAssetForTest>(Package->FindTopLevelAsset(FName(Path.GetPackageName())));
	ASSERT_NE(Asset, nullptr);
	ASSERT_EQ(Asset->Values.size(), 3u);
	EXPECT_FLOAT_EQ(Asset->Values[0].Value, 11.0f);
	EXPECT_FLOAT_EQ(Asset->Values[1].Value, 70.0f);
	EXPECT_FALSE(FOverridableManager::HasOverriddenProperties(*Asset));
	EXPECT_FLOAT_EQ(Asset->Values[2].Value, 33.0f);
	ASSERT_EQ(Audit.DeprecatedRouteEvidence.size(), 1u);
	EXPECT_EQ(Audit.DeprecatedRouteEvidence.front().DeprecatedPropertyName, "Value_DEPRECATED");
}

TEST_F(FPackageAssetTests, CurrentNestedFieldTypeMismatchIsNotDiscarded)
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
		const ObjectPackage::FPropertyTypeName Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::String);
		for (auto& Property : Linker.Exports.front().Properties)
			if (Property.FieldName == "Values")
			{
				for (auto& Element : Property.Value.Elements)
				{
					ASSERT_EQ(Element.Properties.size(), 1u);
					Element.Properties[0].Type = Type;
					Element.Properties[0].Value = {.Text = "invalid"};
				}
			}
	}));
	RestartAssetRuntimeForTests();
	DPackage* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(Path, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::UnsupportedProperty));
	}
	EXPECT_EQ(Loaded, nullptr);
}

TEST_F(FPackageAssetTests, RemovedFieldsDoNotRelaxWireOrCookedConsumptionValidation)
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
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	const auto* Field = Testing::FindTestTag(Linker, "RetiredValue");
	ASSERT_NE(Field, nullptr);
	DObject* Objects[] = {Source};
	FArchiveState Cooked;
	Cooked.bCooking = true;
	Cooked.bFilterEditorOnly = true;
	const auto Result = ReadPackageExportForTest(*Source, std::span{Field, 1}, Linker, Objects, {}, Cooked);
	ASSERT_FALSE(Result);
	EXPECT_TRUE(Result.error().Is(AssetLoadErrors::UnsupportedProperty));
	EXPECT_NE(Result.error().ToString().find("RetiredValue"), std::string::npos);
	Bytes.back() ^= std::byte{1};
	ObjectPackage::FLinkerTables Corrupt;
	EXPECT_FALSE(ObjectPackage::ReadPackage(Bytes, {}, Path, Corrupt));
}

TEST_F(FEditorBulkDataTests, SharesImmutableBytesAndReplacesTransactionally)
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

TEST_F(FPackageAssetTests, PreparedGraphsLoadScopeRetainsOnlyAttemptDependenciesForExplicitAbort)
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
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	{
		FPackageLoadTransaction Scope;
		Options.DependencyLoadScope = &Scope;
		Options.IsCancelled = [&] { return FindResidentPackage(DependencyPath) != nullptr; };
		EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, EPackageGraphPrepareStatus::Cancelled);
		EXPECT_TRUE(Graphs.empty());
		EXPECT_NE(FindResidentPackage(DependencyPath), nullptr);
		EXPECT_NE(GetPackageResourceManager().FindPackage(BulkPath.ToString()), nullptr);
		// The saved roots still name the dependency. Their edited objects no longer reference it.
		ASSERT_TRUE(Scope.Unload());
		EXPECT_EQ(FindResidentPackage(DependencyPath), nullptr);
		EXPECT_EQ(FindResidentPackage(BulkPath), nullptr);
		EXPECT_FALSE(GetPackageResourceManager().FindPackage(BulkPath.ToString()));
	}
	FPackageLoadTransaction Scope;
	Options.DependencyLoadScope = &Scope;
	Options.IsCancelled = {};
	const auto Result = PreparePackageGraphs(Sources, Options, Graphs);
	ASSERT_TRUE(Result) << FormatPackageGraphPrepareError(Result);
	Dependency = static_cast<DPackageAssetForTest*>(FindResidentPackage(DependencyPath)->GetTopLevelAssets()[0]);
	const auto* Candidate = static_cast<DPackageAssetForTest*>(Graphs[0].GetPackage()->GetTopLevelAssets()[0]);
	EXPECT_EQ(Candidate->ExternalReference.Get(), Dependency);
	EXPECT_FALSE(Scope.Unload()); // candidate pins still own the dependency
	Graphs.clear();
	Live[0]->ExternalReference = Dependency;
	EXPECT_FALSE(Scope.Unload()); // real live edge always protects it
	Live[0]->ExternalReference = nullptr;
	TStrongObjectPtr<DObject> EditOwner(Dependency);
	Dependency->GetPackage()->MarkDirty();
	EXPECT_FALSE(Scope.Unload());
	Dependency->GetPackage()->ClearDirty();
	EditOwner.Reset();
	ASSERT_TRUE(Scope.Unload());
	EXPECT_EQ(FindResidentPackage(DependencyPath), nullptr);
	EXPECT_EQ(FindResidentPackage(BulkPath), nullptr);
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(BulkPath.ToString()));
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

TEST_F(FPackageAssetTests, PreparedGraphsRespectTargetAndResidentDependencyProjectionFences)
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
	}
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

TEST_F(FPackageAssetTests, ExplicitLoadScopeNeverClaimsPublishedReplacementWhileOldGraphIsAlive)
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

TEST_F(FPackageAssetTests, ScheduledResidencyReleasePreservesSharedDependencyUntilLastUserCloses)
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
	auto FirstHandle = GetStreamableManager().RequestSyncLoad(MakeFormerMainObjectPath(FirstPath));
	auto SecondHandle = GetStreamableManager().RequestSyncLoad(MakeFormerMainObjectPath(SecondPath));
	ASSERT_NE(FirstHandle->GetLoadedAsset(), nullptr);
	DPackage* LoadedFirst = FirstHandle->GetLoadedAsset()->GetPackage();
	ASSERT_NE(SecondHandle->GetLoadedAsset(), nullptr);
	DPackage* LoadedSecond = SecondHandle->GetLoadedAsset()->GetPackage();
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
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(BulkPath.ToString()));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(FirstPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(SecondPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(BulkPath));
}

TEST_F(FPackageAssetTests, StreamableReleaseKeepsOnlyIndependentOwners)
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
	Handle = GetStreamableManager().RequestSyncLoad(FSoftObjectPath(Path));
	ASSERT_FALSE(Handle->HasError());
	Package = Cast<DPackage>(Handle->GetLoadedAsset());
	ASSERT_NE(Package, nullptr);
	Package->MarkDirty();
	Handle->ReleaseHandle();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, RuntimeDirtyStateDoesNotRetainReleasedDependencies)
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
	ASSERT_NE(Handle->GetLoadedAsset(), nullptr);
	Handle->GetLoadedAsset()->GetPackage()->MarkDirty();
	Handle->ReleaseHandle();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(RootPath), nullptr);
	EXPECT_EQ(FindResidentPackage(DependencyPath), nullptr);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(RootPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(DependencyPath));
}

TEST_F(FPackageAssetTests, ExplicitLoadScopeRetainsIndependentDependenciesUntilRelease)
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
	FPackageLoadTransaction Scope;
	DPackage* Loaded = nullptr;
	const auto Result = Scope.LoadPackageDetailed(RootPath);
	Loaded = Result.value_or(nullptr);
	ASSERT_TRUE(Result);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(FindResidentPackage(RootPath), Loaded);
	ASSERT_NE(FindResidentPackage(BulkPath), nullptr);
	ASSERT_NE(GetPackageResourceManager().FindPackage(BulkPath.ToString()), nullptr);
	DBulkPackageAssetForTest* Retained = nullptr;
	{
		auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(BulkPath), Durin::EObjectLoadFlags::NoWarn);
		Retained = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Retained, nullptr);
	const auto Resource = GetPackageResourceManager().FindPackage(BulkPath.ToString());
	ASSERT_TRUE(Resource);
	EXPECT_TRUE(Scope.Unload());
	EXPECT_TRUE(Resource->IsRetired());
	EXPECT_EQ(FindResidentPackage(BulkPath), nullptr);
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(BulkPath.ToString()));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(RootPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(BulkPath));
}

TEST_F(FPackageAssetTests, DeltaReloadFollowsChangedDefaultsAndPreservesAuthoredSpellingAndIntent)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, Target;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DeltaIdentity", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DeltaSoftTarget", Target));
	DSoftPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const std::array Classes{Asset->GetClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Default = const_cast<DSoftPackageAssetForTest*>(
		static_cast<const DSoftPackageAssetForTest*>(Classes.front()->GetDefaultObject()));
	struct FRestoreDefaults
	{
		DSoftPackageAssetForTest* Object;
		FName Name;
		int32 Value;
		std::string Label;
		DSoftPackageAssetForTest::FWeak Weak;
		~FRestoreDefaults()
		{
			Object->DisplayName = Name;
			Object->Value = Value;
			Object->Label = Label;
			Object->Weak = Weak;
		}
	} Restore{Default, Default->DisplayName, Default->Value, Default->Label, Default->Weak};
	Default->DisplayName = FName("DeltaCase_3");
	Asset->DisplayName = FName("deltacase_3");
	const auto* Name = Asset->GetClass()->FindPropertyByName("DisplayName", EPropertyScope::IncludeInherited);
	ASSERT_NE(Name, nullptr);
	EXPECT_EQ(ComparePropertyValues(Name, Asset, 0, Default, 0), EPropertyIdentityResult::Identical);
	Default->Weak = Default->DefaultChild.Get();
	Asset->Weak = Asset->DefaultChild.Get();
	Asset->Direct = MakeFormerMainObjectPath(Target);
	Default->Value = Asset->Value = 42;
	Default->Label = Asset->Label = "Pinned";
	const FAuthoredOverridePath Label{FAuthoredOverridePathToken::Field(
		DPackageAssetForTest::StaticClass()->GetQualifiedName(), "Label")};
	ASSERT_TRUE(FOverridableManager::OverrideProperty(*Asset, Label));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));

	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(Testing::ReadTestLinker(Testing::GetTestWorkDirectory() / "Assets" / "DeltaIdentity.dasset", Path, Linker));
	EXPECT_FALSE(Testing::FindTestTag(Linker, "Weak"));
	EXPECT_FALSE(Testing::FindTestTag(Linker, "Value"));
	ASSERT_NE(Testing::FindTestTag(Linker, "DisplayName"), nullptr);
	const auto* Pinned = Testing::FindTestTag(Linker, "Label");
	ASSERT_NE(Pinned, nullptr);
	EXPECT_EQ(Pinned->Provenance, ObjectPackage::EPropertyProvenance::Forced);
	EXPECT_EQ(Linker.Metadata.SoftPackageDependencies, std::vector{Target});

	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	Default->Value = 53;
	Default->Label = "Changed";
	auto* Loaded = LoadObject<DSoftPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->Value, 53);
	EXPECT_EQ(Loaded->Label, "Pinned");
	EXPECT_EQ(Loaded->DisplayName.ToString(), "deltacase_3");
	EXPECT_EQ(Loaded->Weak.Get(), Loaded->DefaultChild.Get());
	EXPECT_EQ(Loaded->Direct.ToSoftObjectPath(), MakeFormerMainObjectPath(Target));
	EXPECT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, DeltaOmitsUnchangedExternalBulkAndCompletePinsIt)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DefaultPayload", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const std::array Classes{DBulkPackageAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Defaults = const_cast<DBulkPackageAssetForTest*>(
		static_cast<const DBulkPackageAssetForTest*>(Classes[0]->GetDefaultObject()));
	struct FRestore
	{
		DBulkPackageAssetForTest* Target;
		FEditorBulkData Original;
		~FRestore() { Target->Payload = Original; }
	} Restore{Defaults, Defaults->Payload};
	const FByteBuffer Bytes(EditorBulkDataExternalThreshold + 1, std::byte{0x71});
	ASSERT_TRUE(Defaults->Payload.UpdatePayload(Bytes));
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Bytes));
	for (auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
	{
		ObjectPackage::FLinkerTables Linker;
		ASSERT_TRUE(CapturePackage(Asset->GetPackage(), Linker, Mode));
		ASSERT_EQ(Linker.Exports.size(), 1u);
		EXPECT_EQ(Linker.Exports.front().Properties.empty(), Mode == EPackageSaveMode::Delta);
		FByteBuffer Main, Bulk;
		ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Main, Bulk));
		if (Mode == EPackageSaveMode::Delta) EXPECT_TRUE(Bulk.empty());
		else EXPECT_EQ(Bulk, Bytes);
	}
}

TEST_F(FPackageAssetTests, OmittedDefaultReferenceStillContributesImportAndDependency)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, External;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DefaultImport", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DefaultTarget", External));
	DPackageAssetForTest* Asset = nullptr;
	DObject* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(External, Target));
	const std::array Classes{DPackageAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Defaults = const_cast<DPackageAssetForTest*>(static_cast<const DPackageAssetForTest*>(Classes[0]->GetDefaultObject()));
	struct FRestore
	{
		DPackageAssetForTest* Defaults;
		DObject* Original;
		~FRestore() { Defaults->ExternalReference = Original; }
	} Restore{Defaults, Defaults->ExternalReference.Get()};
	Defaults->ExternalReference = Target;
	Asset->ExternalReference = Target;
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(CapturePackage(Asset->GetPackage(), Linker));
	ASSERT_FALSE(Linker.Exports.empty());
	const auto& Fields = Linker.Exports.front().Properties;
	EXPECT_EQ(std::ranges::find(Fields, "ExternalReference", &ObjectPackage::FPropertyTag::FieldName), Fields.end());
	EXPECT_EQ(Linker.Metadata.HardPackageDependencies, std::vector{External});
	ASSERT_EQ(Linker.Imports.size(), 1u);
	EXPECT_EQ(Linker.Imports.front().ObjectPath, MakeFormerMainObjectPath(External));
}

TEST_F(FPackageAssetTests, DeltaSoftDependenciesFollowRetainedContainerTags)
{
	using namespace Durin;
	InitializeAssetTests();
	const std::array Structs{GetDefaultReferenceStruct(), GetReferenceGroupStruct()};
	ASSERT_TRUE(Private::CreateDStructDefaultsForBatch(Structs));
	const std::array Classes{DMathStructAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Defaults = const_cast<DMathStructAssetForTest*>(static_cast<const DMathStructAssetForTest*>(Classes[0]->GetDefaultObject()));
	ASSERT_NE(Defaults, nullptr);
	struct FRestore
	{
		DMathStructAssetForTest* Object;
		std::vector<AssetStructTest::FReferenceGroup> Original;
		~FRestore() { Object->Groups = std::move(Original); }
	} Restore{Defaults, std::move(Defaults->Groups)};
	FPackagePath Path, Target;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DefaultGroup", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/GroupTarget", Target));
	DMathStructAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Groups.resize(1);
	Source->Groups.front().Target = MakeFormerMainObjectPath(Target);
	for (bool Populated : {false, true})
	{
		if (Populated) Source->Groups.front().Items.emplace_back();
		Defaults->Groups = Source->Groups;
		ObjectPackage::FLinkerTables Tables;
		const auto Result = CapturePackage(Source->GetPackage(), Tables, EPackageSaveMode::Delta);
		ASSERT_TRUE(Result) << ToString(Result.error());
		EXPECT_EQ(Testing::FindTestTag(Tables, "Groups") != nullptr, Populated);
		EXPECT_EQ(Tables.Metadata.SoftPackageDependencies, Populated ? std::vector{Target} : std::vector<FPackagePath>{});
	}
}

TEST_F(FPackageAssetTests, FixedBoolArrayRetainsItsDimensionAcrossReload)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/FixedBool", Path));
	DMathStructAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->Switches[1] = true;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	auto* Loaded = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Loaded, nullptr);
	EXPECT_FALSE(Loaded->Switches[0]);
	EXPECT_TRUE(Loaded->Switches[1]);
}

TEST_F(FPackageAssetTests, TypeDefaultReferencesRemainExplicitAcrossReload)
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
		~FRestore() { *Target = Original; } } Restore{Default, *Default};
	FPackagePath Path, DependencyPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TypeDefaultReferences", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TypeDefaultDependency", DependencyPath));
	DMathStructAssetForTest* Asset = nullptr;
	DObject* Dependency = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DependencyPath, Dependency));
	// A required member of the element type cannot force an empty default array.
	ObjectPackage::FLinkerTables Empty;
	ASSERT_TRUE(CapturePackage(Asset->GetPackage(), Empty));
	EXPECT_FALSE(Testing::FindTestTag(Empty, "References"));
	Default->Reference = Dependency;
	Default->Weak = Dependency;
	Asset->References = {*Default};
	// The parent array compares equal but a required descendant still needs a tag.
	const std::array Classes{DMathStructAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* CDO = const_cast<DMathStructAssetForTest*>(static_cast<const DMathStructAssetForTest*>(Classes[0]->GetDefaultObject()));
	struct FRestoreReferences
	{
		DMathStructAssetForTest* Target;
		std::vector<AssetStructTest::FDefaultReferenceValue> Original;
		~FRestoreReferences() { Target->References = std::move(Original); }
	} RestoreReferences{CDO, std::move(CDO->References)};
	CDO->References = Asset->References;
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	{ const auto Report = SavePackageDetailed(Asset->GetPackage()); ASSERT_TRUE(Report) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	FAssetPackageEncodedClosure Encoded;
	ASSERT_TRUE(EncodeTestPackage(Asset->GetPackage(), Encoded));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Encoded.PackageBytes, Encoded.BulkBytes, Path, Linker));
	auto Field = std::ranges::find(Linker.Exports.front().Properties, "References", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Field, Linker.Exports.front().Properties.end());
	auto& Value = Field->Value.Elements[0];
	EXPECT_EQ(Value.Baseline, EArchiveStructBaseline::TypeDefault);
	ASSERT_EQ(Value.Properties.size(), 3u);
	EXPECT_EQ(Value.Properties[2].FieldName, "Weak");
	EXPECT_TRUE(Value.Properties[2].Value.Reference.IsImport());
	EXPECT_EQ(Value.Properties[0].FieldName, "Reference");
	EXPECT_EQ(Value.Properties[1].FieldName, "Required");
	EXPECT_EQ(Value.Properties[1].Value.Baseline, EArchiveStructBaseline::Complete);
	EXPECT_EQ(Value.Properties[1].Value.Properties.size(), 3u);
	ASSERT_EQ(Linker.Imports.size(), 1u);
	// Only the live serializer knows which fields a sparse Struct omitted.
	Value.Properties.erase(Value.Properties.begin());
	const std::array<DObject*, 1> Objects{Asset};
	EXPECT_FALSE(ReadPackageExportForTest(*Asset, Linker.Exports.front().Properties, Linker, Objects, {}));
	CDO->References.clear();
	Default->Reference = nullptr;
	Default->Weak = nullptr;
	Default->Value = 13;
	Default->Nested = FVector3(4.0, 5.0, 6.0);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DependencyPath));
	AssetStructTest::DefaultReferenceCallbacks = 0;
	{
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_EQ(Asset->References.size(), 1u);
	EXPECT_EQ(Asset->References[0].Value, 13);
	EXPECT_EQ(Asset->References[0].Nested, Default->Nested);
	EXPECT_EQ(Asset->References[0].Required, FVector3(7.0, 8.0, 9.0));
	ASSERT_NE(Asset->References[0].Reference.Get(), nullptr);
	EXPECT_EQ(Asset->References[0].Weak.Get(), Asset->References[0].Reference.Get());
	EXPECT_EQ(Asset->References[0].Reference->GetPackage()->GetPackagePath(), DependencyPath.ToString());
	EXPECT_EQ(AssetStructTest::DefaultReferenceCallbacks, 1u);
	EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
	const std::array Paths{Path, DependencyPath};
	{ const auto Result = Testing::RemoveAssetPackagesForTests(Paths); EXPECT_TRUE(Result) << Result.error().ToString(); }
}

TEST_F(FPackageAssetTests, TypeDefaultContainersEvolveAndForcedSnapshotsRemainComplete)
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
	FAssetPackageEncodedClosure Sparse, Complete, Forced;
	{ const auto Report = SavePackageDetailed(Asset->GetPackage()); ASSERT_TRUE(Report) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	ASSERT_TRUE(EncodeTestPackage(Asset->GetPackage(), Sparse));
	ASSERT_TRUE(EncodeTestPackage(Asset->GetPackage(), Complete, Durin::EPackageSaveMode::Complete));
	const FAuthoredOverridePath ContainerPath{FAuthoredOverridePathToken::Field(Asset->GetClass()->GetQualifiedName(), FName("Vectors"))};
	ASSERT_TRUE(Durin::FOverridableManager::OverrideProperty(*Asset, ContainerPath, EAuthoredOverrideProvenance::Forced));
	ASSERT_TRUE(EncodeTestPackage(Asset->GetPackage(), Forced));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Sparse.PackageBytes, Sparse.BulkBytes, Path, Linker));
	auto& Properties = Linker.Exports.front().Properties;
	auto Vectors = std::ranges::find(Properties, "Vectors", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Vectors, Properties.end());
	ASSERT_EQ(Vectors->Value.Elements.size(), 3u);
	EXPECT_TRUE(Vectors->Value.Elements[0].Properties.empty());
	ASSERT_EQ(Vectors->Value.Elements[1].Properties.size(), 1u);
	EXPECT_EQ(Vectors->Value.Elements[1].Properties.front().FieldName, "x");
	EXPECT_TRUE(Vectors->Value.Elements[2].Properties.empty());
	for (const auto& Value : Vectors->Value.Elements) EXPECT_EQ(Value.Baseline, EArchiveStructBaseline::TypeDefault);
	const auto Map = std::ranges::find(Properties, "VectorMap", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Map, Properties.end());
	const auto& Pairs = Map->Value.Elements;
	ASSERT_EQ(Pairs.size(), 4u);
	for (size_t Index = 0; Index < Pairs.size(); Index += 2)
	{
		const auto& Key = Pairs[Index].Text;
		const auto& Value = Pairs[Index + 1];
		EXPECT_EQ(Value.Baseline, EArchiveStructBaseline::TypeDefault);
		if (Key == "empty") EXPECT_TRUE(Value.Properties.empty());
		else
		{
			ASSERT_EQ(Key, "changed");
			ASSERT_EQ(Value.Properties.size(), 1u);
			EXPECT_EQ(Value.Properties.front().FieldName, "x");
		}
	}
	auto Transforms = std::ranges::find(Properties, "Transforms", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Transforms, Properties.end());
	ASSERT_EQ(Transforms->Value.Elements[0].Properties.size(), 1u);
	const auto& Nested = Transforms->Value.Elements[0].Properties.front().Value;
	EXPECT_EQ(Nested.Baseline, EArchiveStructBaseline::Parent);
	ASSERT_EQ(Nested.Properties.size(), 1u);
	EXPECT_EQ(Nested.Properties.front().FieldName, "x");
	FByteBuffer Canonical, Bulk;
	ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Canonical, Bulk));
	EXPECT_EQ(Canonical, Sparse.PackageBytes);
	const auto Valid = Vectors->Value;
	for (const auto Invalid : {EArchiveStructBaseline::Parent, static_cast<EArchiveStructBaseline>(3)})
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
		ASSERT_TRUE(Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation));
		const auto Loaded = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadedError);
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
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Asset->Vectors, Expected);
	Asset->Vectors.clear();
	Asset->VectorMap.clear();
	{ const auto Report = SavePackageDetailed(Asset->GetPackage()); ASSERT_TRUE(Report) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_TRUE(Asset->Vectors.empty());
	EXPECT_TRUE(Asset->VectorMap.empty());
	{ const auto Removed = Testing::RemoveAssetPackageForTests(Path); ASSERT_TRUE(Removed) << Removed.error().ToString(); }
}

TEST_F(FPackageAssetTests, DeltaSavePreservesDynamicOwnedObjectsAndRejectsMissingDefaultChildren)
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
		auto LoadedValue = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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
	ASSERT_TRUE(SavePackage(Asset->GetPackage(), {.Mode = EPackageSaveMode::Complete}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	Defaults->Vector = FVector3(1.0, 2.0, 3.0);
	{
		auto LoadedValue = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Dynamic = static_cast<DMathStructAssetForTest*>(Asset->ExternalReference.Get());
	ASSERT_NE(Dynamic, nullptr);
	EXPECT_EQ(Dynamic->Vector, FVector3(7.0, 40.0, 9.0));
	Asset->DefaultChild->Rename("RenamedDefault");
	auto Result = SavePackageDetailed(Asset->GetPackage());
	EXPECT_FALSE(Result);
	ASSERT_TRUE(Result.Error);
	EXPECT_TRUE(Result.Error->Is({"PackageCapture", "InvalidObjectGraph"})) << Result.Error->ToString();
	ASSERT_TRUE(SavePackage(Asset->GetPackage(), {.Mode = EPackageSaveMode::Complete}));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, OrdinaryAndCompleteSavesDoNotCreateOverrides)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	const std::array Classes{DMathStructAssetForTest::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	for (const auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Mode == EPackageSaveMode::Delta
			? "/TestAssets/OrdinaryWithoutIntent" : "/TestAssets/CompleteWithoutIntent", Path));
		DMathStructAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		Asset->Vector = FVector3(1.0, 2.0, 3.0);
		Asset->Vectors.assign(65, FVector3(4.0, 0.0, 6.0));
		Asset->VectorMap = {{"entry", FVector3(0.0, 8.0, 0.0)}};
		FAssetPackageEncodedClosure Encoded;
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto WriteResult = EncodeTestPackage(Asset->GetPackage(), Encoded, Mode);
		ASSERT_TRUE(WriteResult) << WriteResult.Message;
		const auto File = Testing::GetTestWorkDirectory() / "Assets"
			/ (std::string(Path.GetPackageName()) + ".dasset");
		WriteTestBytes(File, Encoded.PackageBytes);
		ASSERT_TRUE(Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation));
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		{
			auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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
		ASSERT_TRUE(EncodeTestPackage(Asset->GetPackage(), Encoded));
		ObjectPackage::FLinkerTables Linker;
		ASSERT_TRUE(ObjectPackage::ReadPackage(Encoded.PackageBytes, Encoded.BulkBytes, Path, Linker));
		for (const auto& Export : Linker.Exports)
			EXPECT_TRUE(Export.Properties.empty());
		WriteTestBytes(File, Encoded.PackageBytes);
		ASSERT_TRUE(Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation));
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		{
			auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
			Asset = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		EXPECT_EQ(Asset->Vector, FVector3(0.0));
		EXPECT_TRUE(Asset->Vectors.empty());
		EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
		ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
	}
}

TEST_F(FPackageAssetTests, CustomBodyResponsesRoundTripAsNamedDifferences)
{
	using namespace Durin;
	using namespace Durin::ObjectPackage;
	InitializeAssetTests();
	const auto ProjectDir = Testing::CreateTestWorkSubdirectory("CollisionSettings");
	const auto Project = ProjectDir / "Collision.dproject";
	ASSERT_FALSE(HasCurrentProject());
	std::ofstream(Project) << R"({"ProjectName":"Collision","BaseModules":[]})";
	const auto File = ProjectDir / "Configs" / "Project.yaml";
	std::string Error;
	struct FRestoreDefaults
	{
		~FRestoreDefaults()
		{
			EXPECT_TRUE(InitializeCurrentProject({.bOpenProjectBrowser = true}));
			std::string Error;
			EXPECT_TRUE(ReloadProjectConfig(Error)) << Error;
			CollisionProfile::ApplyDefaultResponses();
		}
	} RestoreDefaults;
	ASSERT_TRUE(InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(), .bRecordInteractiveHistory = false}));
	constexpr std::string_view Config = "Collision: {DefaultResponses: {Camera: Ignore, Visibility: Overlap}}";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Config)), File));
	ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
	CollisionProfile::ApplyDefaultResponses();
	FCollisionResponse Fresh;
	EXPECT_TRUE(Fresh.GetResponseArray().empty());
	EXPECT_EQ(Fresh.GetResponse(ECollisionChannel::Camera), ECollisionResponse::Ignore);
	Fresh.SetResponse(ECollisionChannel::Camera, ECollisionResponse::Block);
	ASSERT_EQ(Fresh.GetResponseArray().size(), 1u);
	Fresh.SetResponse(ECollisionChannel::Camera, ECollisionResponse::Ignore);
	EXPECT_TRUE(Fresh.GetResponseArray().empty());
	constexpr std::string_view Invalid = "Collision: {DefaultResponses: {Camera: Block, Visibility: Invalid}}";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Invalid)), File));
	EXPECT_FALSE(ReloadProjectConfig(Error));
	EXPECT_EQ(GetCollisionSettings().DefaultResponses.GetResponse(ECollisionChannel::Camera), ECollisionResponse::Ignore);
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
	FAssetPackageEncodedClosure Encoded;
	const auto Saved = EncodeTestPackage(Level->GetPackage(), Encoded);
	ASSERT_TRUE(Saved) << Saved.Message;
	FLinkerTables Resaved;
	ASSERT_TRUE(ReadPackage(Encoded.PackageBytes, {}, Path, Resaved));
	const auto Export = std::ranges::find(Resaved.Exports, "CustomBox", &FPackageExport::ObjectName);
	ASSERT_NE(Export, Resaved.Exports.end());
	const auto SavedBody = std::ranges::find(Export->Properties, "BodyInstance", &FPropertyTag::FieldName);
	ASSERT_NE(SavedBody, Export->Properties.end());
	EXPECT_FALSE(std::ranges::contains(SavedBody->Value.Properties, "Responses", &FPropertyTag::FieldName));
	const auto Response = std::ranges::find(SavedBody->Value.Properties, "CollisionResponses", &FPropertyTag::FieldName);
	ASSERT_NE(Response, SavedBody->Value.Properties.end());
	const auto& Sparse = Response->Value.Properties;
	ASSERT_EQ(Sparse.size(), 1u);
	ASSERT_EQ(Sparse.front().FieldName, "ResponseArray");
	ASSERT_EQ(Sparse.front().Value.Elements.size(), 2u);

	// A removed channel drops out; repeated recognized channels apply in stored order.
	auto EditedBody = *SavedBody;
	auto& Entries = EditedBody.Value.Properties[Response - SavedBody->Value.Properties.begin()].Value.Properties.front().Value.Elements;
	auto RenameChannel = [](FSerializedValue& Entry, std::string Name) {
		const auto Field = std::ranges::find(Entry.Properties, "Channel", &FPropertyTag::FieldName);
		ASSERT_NE(Field, Entry.Properties.end());
		Field->Value.Text = std::move(Name);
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
	ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
	EXPECT_EQ(FCollisionResponseContainer::GetDefaultResponseContainer().GetResponse(ECollisionChannel::Visibility), ECollisionResponse::Overlap);
	CollisionProfile::ApplyDefaultResponses();
	const auto Reloaded = ReadPackageExportForTest(*Box, std::span{&*SavedBody, 1}, Resaved, Objects, {});
	ASSERT_TRUE(Reloaded) << Reloaded.error().ToString();
	EXPECT_EQ(Body->CollisionResponses.GetResponseArray().size(), 2u);
	EXPECT_EQ(Box->GetCollisionResponseToChannel(ECollisionChannel::Visibility), ECollisionResponse::Block);
	EXPECT_EQ(Box->GetCollisionResponseToChannel(static_cast<ECollisionChannel>(31)), ECollisionResponse::Overlap);

	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST_F(FPackageAssetTests, SparseReplacementsRoundTripWithoutPromotingStructParents)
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
	for (const auto Mode : {EPackageSaveMode::Delta, EPackageSaveMode::Complete})
	{
		FAssetPackageEncodedClosure Encoded;
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		const auto WriteResult = EncodeTestPackage(Asset->GetPackage(), Encoded, Mode);
		ASSERT_TRUE(WriteResult) << WriteResult.Message;
		const auto File = Testing::GetTestWorkDirectory() / "Assets" / "SparseReplacements.dasset";
		WriteTestBytes(File, Encoded.PackageBytes);
		ASSERT_TRUE(Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation));
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		{
			auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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
					EXPECT_EQ(Property.Value.Properties.size(), 3u);
					for (auto& Tag : Property.Value.Properties)
						Tag.Provenance = ObjectPackage::EPropertyProvenance::Forced;
				}
	}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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
		auto LoadedValue = LoadObject<DMathStructAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Asset));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, PreparedGraphsRestoreSavedBatchCyclesAndContainersWithoutPublishing)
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

TEST_F(FPackageAssetTests, PreparedSavedGraphsTransferToReplacementAndSurviveOwnerRelease)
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

TEST_F(FPackageAssetTests, PreparedGraphsRejectWholeBatchAndPreserveExistingOutput)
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
		LiveOwners[Index].Reset(Live[Index]);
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
	const auto Count = GDObjectArray.GetNum();
	auto CheckUnchanged = [&] {
		ASSERT_EQ(Graphs.size(), 2u);
		EXPECT_EQ(Graphs[0].GetPackage(), OriginalOutput);
		CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.GetNum(), Count);
		for (size_t Index = 0; Index < Live.size(); ++Index)
		{
			EXPECT_EQ(FindPackage(Sources[Index].PackagePath.GetView()), Live[Index]->GetPackage());
			EXPECT_EQ(Live[Index]->Value, 123);
			EXPECT_FALSE(Live[Index]->GetPackage()->IsDirty());
		}
	};
	--Options.MaximumRetainedBytes;
	const auto RetainedBudget = PreparePackageGraphs(Sources, Options, Graphs);
	EXPECT_EQ(RetainedBudget.Status, S::BudgetExceeded);
	EXPECT_EQ(RetainedBudget.Reason, EPackageGraphPrepareReason::RetainedByteBudget);
	EXPECT_EQ(RetainedBudget.PackagePath, Sources[1].PackagePath);
	EXPECT_GT(RetainedBudget.Actual, RetainedBudget.Maximum);
	CheckUnchanged();
	++Options.MaximumRetainedBytes;
	Options.AdmittedClasses = {DObject::StaticClass()};
	EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::Unsupported);
	CheckUnchanged();
	Options.AdmittedClasses.push_back(DPackageAssetForTest::StaticClass());
	Options.MaximumObjects = 5;
	EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::BudgetExceeded);
	CheckUnchanged();
	Options.MaximumObjects = 6;
	bool bCancel = false;
	Options.IsCancelled = [&] { return bCancel; };
	GPackageConstructorLoadProbe = [&] { bCancel = true; };
	const auto Cancelled = PreparePackageGraphs(Sources, Options, Graphs);
	GPackageConstructorLoadProbe = {};
	EXPECT_EQ(Cancelled.Status, S::Cancelled);
	ASSERT_TRUE(Cancelled.Cause);
	EXPECT_TRUE(Cancelled.Cause->Is(AssetLoadErrors::Cancelled));
	CheckUnchanged();
	Options.IsCancelled = {};
	const auto File = Testing::GetTestWorkDirectory() / "Assets" / "PreparedFailure0.dasset";
	FByteBuffer Changed(Sources[0].Storage.GetMainBytes().begin(), Sources[0].Storage.GetMainBytes().end());
	Changed.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Changed, File));
	EXPECT_EQ(PreparePackageGraphs(Sources, Options, Graphs).Status, S::Stale);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Sources[0].Storage.GetMainBytes(), File));
	CheckUnchanged();
	Graphs.clear();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	for (auto& Owner : LiveOwners) Owner.Reset();
	for (const auto& Source : Sources) ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Source.PackagePath));
}

TEST_F(FPackageAssetTests, PreparedGraphsReuseResidentDependencyAndRejectImplicitLoad)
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

TEST_F(FPackageAssetTests, PreparedGraphsRetainSavedLazyBulkWithoutReplacingLiveResource)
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
		auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Source.PackagePath), Durin::EObjectLoadFlags::NoWarn);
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

TEST_F(FPackageAssetTests, PackageLoadBindingsResolvePrivateObjectsWithoutLiveFallback)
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
		.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::HardReference, DObject::StaticClass()->GetQualifiedName().ToString())};
	ASSERT_TRUE(ObjectPackage::FPackageIndex::TryImport(0, Field.Value.Reference));
	DObject* Objects[] = {Candidate};
	const auto Count = GDObjectArray.GetNum();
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
	EXPECT_EQ(GDObjectArray.GetNum(), Count);
	EXPECT_TRUE(Candidate->GetPackage()->IsGraphPrivate());
	MarkObjectHierarchyAsGarbage(Private);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Live->GetPackage()->ClearDirty();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, StructuredLoadMatchesNamedFieldsOutOfOrderAndRejectsUnreadGaps)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	InitializeAssetTests();
	TStrongObjectPtr<DAuthoredArchiveAssetForTest> Asset(NewObject<DAuthoredArchiveAssetForTest>());
	DObject* Objects[] = {Asset.Get()};
	ObjectPackage::FLinkerTables Linker;
	const auto Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::I32);
	const std::string Owner = "Tests::DAuthoredArchiveAssetForTest";
	const ObjectPackage::FPropertyTag Fields[] = {
		{.DeclaringType = Owner, .FieldName = "A", .Type = Type, .Value = {.Signed = 1}, .bNative = true},
		{.DeclaringType = Owner, .FieldName = "B", .Type = Type, .Value = {.Signed = 2}, .bNative = true},
		{.DeclaringType = Owner, .FieldName = "C", .Type = Type, .Value = {.Signed = 3}, .bNative = true}};
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	struct FReset { ~FReset() { GCookedLoadProbe = {}; } } Reset;
	bool bSkipB = false;
	std::vector<int32> Values;
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		for (FName Name : {FName("C"), FName("Absent"), FName("A"), FName("B")})
		{
			if (bSkipB && Name == FName("B")) continue;
			int32 Value = -1;
			SerializeField(Record, {FName(Owner), Name, FArchiveLogicalTypeDescriptor::Scalar(true, 32)}, Value);
			Values.push_back(Value);
		}
	};
	ASSERT_TRUE(ReadPackageExportForTest(*Asset, Fields, Linker, Objects, {}, Context));
	EXPECT_EQ(Values, (std::vector<int32>{3, -1, 1, 2}));
	bSkipB = true;
	const auto Missing = ReadPackageExportForTest(*Asset, Fields, Linker, Objects, {}, Context);
	ASSERT_FALSE(Missing);
	EXPECT_TRUE(Missing.error().Is(AssetLoadErrors::UnsupportedProperty));
	EXPECT_TRUE(Missing.error().ToString().contains("::B"));
}

TEST_F(FPackageAssetTests, StructuredLoadRejectsMalformedContainerConsumption)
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
		.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::Array, {}, 0, std::array{ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::I32)})};
	Field.bNative = true;
	Field.Value.Bytes = {std::byte{17}, {}, {}, {}, std::byte{29}, {}, {}, {}};
	ObjectPackage::FLinkerTables Linker;
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	DObject* Objects[] = {Asset};
	enum class ERead { Valid, OverLimit, WrongWidth, MissingElement, WrongShape };
	ERead Mode = ERead::Valid;
	std::vector<int32> Values;
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		uint64 Count = 0;
		SerializeArrayField(Record, {FName(Field.DeclaringType), FName("Probe"),
			FArchiveLogicalTypeDescriptor::Array(FArchiveLogicalTypeDescriptor::Scalar(true, 32))},
			Count, Mode == ERead::OverLimit ? 1 : 2, [&](auto& Item, uint64) {
				if (Mode == ERead::WrongShape) { auto Wrong = Item.EnterRecord(); EXPECT_TRUE(Record.GetArchive().IsError()); }
				else if (Mode == ERead::WrongWidth) { int64 WrongValue = 0; Item << WrongValue; }
				else if (Mode != ERead::MissingElement) { int32 Value = 0; Item << Value; Values.push_back(Value); }
			});
	};
	auto Read = [&] { return ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context); };
	const auto Before = Field;
	ASSERT_TRUE(Read());
	EXPECT_EQ(Values, (std::vector<int32>{17, 29}));
	for (auto Invalid : {ERead::OverLimit, ERead::WrongWidth, ERead::MissingElement, ERead::WrongShape})
	{
		Mode = Invalid;
		EXPECT_FALSE(Read()) << "Malformed traversal mode " << static_cast<int>(Mode);
	}
	int32 Destination = 123;
	const auto ValidProbe = GCookedLoadProbe;
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		Record.EnterField("Probe") << Destination;
		EXPECT_TRUE(Record.GetArchive().IsError());
	};
	EXPECT_FALSE(Read());
	EXPECT_EQ(Destination, 123);
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		auto Optional = Record.TryEnterField("Probe", true);
		EXPECT_TRUE(Record.GetArchive().IsError());
	};
	EXPECT_FALSE(Read());
	Mode = ERead::Valid;
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		ValidProbe(Record);
		ValidProbe(Record);
	};
	EXPECT_FALSE(Read());
	GCookedLoadProbe = ValidProbe;
	EXPECT_EQ(Field, Before);
	Values.clear();
	ASSERT_TRUE(Read());
	EXPECT_EQ(Values, (std::vector<int32>{17, 29}));
}

TEST_F(FPackageAssetTests, EmptyNativeArrayChecksStructElementVersion)
{
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	using namespace Durin::ObjectPackage;
	InitializeAssetTests();
	TStrongObjectPtr<DAuthoredArchiveAssetForTest> Asset(NewObject<DAuthoredArchiveAssetForTest>());
	DObject* Objects[] = {Asset.Get()};
	const auto Element = FPropertyTypeName::TryIntern(EValueKind::Struct, "Tests::NativeElement", 2);
	const FPropertyTag Field{.DeclaringType = "Tests::DAuthoredArchiveAssetForTest", .FieldName = "Probe",
		.Type = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{Element}), .bNative = true};
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	struct FReset { ~FReset() { GCookedLoadProbe = {}; } } Reset;
	uint32 Version = 2;
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		uint64 Count = 0;
		SerializeArrayField(Record, {FName(Field.DeclaringType), FName(Field.FieldName),
			FArchiveLogicalTypeDescriptor::Array(FArchiveLogicalTypeDescriptor::Struct("Tests::NativeElement", Version))},
			Count, 0, [](auto&, uint64) {});
	};
	FLinkerTables Linker;
	auto Read = [&] { return ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context); };
	ASSERT_TRUE(Read());
	Version = 3;
	EXPECT_FALSE(Read());
}

TEST_F(FPackageAssetTests, StructuredLoadKeepsDeprecatedEvidenceInItsOwningScope)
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
	const ObjectPackage::FPropertyTypeName StructType = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::Struct, Owner);
	const ObjectPackage::FPropertyTypeName IntType = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::I32);
	ObjectPackage::FPropertyTag Field{.DeclaringType = "Tests::DAuthoredArchiveAssetForTest", .FieldName = "Probe", .Type = StructType};
	Field.bNative = true;
	Field.Value.Properties = {
		{.DeclaringType = Owner, .FieldName = "Nested", .Type = StructType, .bNative = true},
		{.DeclaringType = Owner, .FieldName = "Value", .Type = IntType, .Value = {.Signed = 17}}};
	ObjectPackage::FLinkerTables Linker;
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		SerializeStructField(Record, {FName(Field.DeclaringType), FName("Probe"), FArchiveLogicalTypeDescriptor::Struct(FName(Owner))},
			[&](FStructuredArchive::FRecord& Item) {
				auto& Ar = Item.GetArchive();
				auto* Property = GetMigratingValueStruct()->FindPropertyByName(FName("Value_DEPRECATED"), EPropertyScope::DeclaredOnly);
				ASSERT_NE(Property, nullptr);
				AssetStructTest::FMigratingValue Value{};
				SerializeReflectedField(Item, *Property, FName(Owner), &Value);
				EXPECT_EQ(Value.Value_DEPRECATED, 17);
				EXPECT_TRUE(std::ranges::contains(Ar.GetLoadedDeprecatedProperties(FName(Owner)), FName("Value_DEPRECATED")));
				SerializeStructField(Item, {FName(Owner), FName("Nested"), FArchiveLogicalTypeDescriptor::Struct(FName(Owner))},
					[&](auto&) { EXPECT_TRUE(Ar.GetLoadedDeprecatedProperties(FName(Owner)).empty()); });
				EXPECT_TRUE(std::ranges::contains(Ar.GetLoadedDeprecatedProperties(FName(Owner)), FName("Value_DEPRECATED")));
			});
	};
	DObject* Objects[] = {Asset};
	const auto Before = Field;
	const auto Result = ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context);
	ASSERT_TRUE(Result) << (Result ? std::string{} : Result.error().ToString());
	EXPECT_EQ(Field, Before);
}

TEST_F(FPackageAssetTests, StructuredLoadHonorsTextAndByteBoundsAndRejectsRawLogicalReads)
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
		.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::String), .Value = {.Text = "structured"}};
	Field.bNative = true;
	ObjectPackage::FLinkerTables Linker;
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	DObject* Objects[] = {Asset};
	uint64 Limit = 32;
	bool bRaw = false;
	std::string Text = "unchanged";
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		VisitField(Record, {FName(Field.DeclaringType), FName("Probe"), FArchiveLogicalTypeDescriptor::String()},
			[&](auto& Slot) {
				if (bRaw) { std::byte Byte{}; Slot.SerializeByte(Byte); }
				else Slot.SerializeString(Text, Limit);
			});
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

	Field.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::Bytes);
	Field.Value = {};
	FByteBuffer Payload{std::byte{17}, std::byte{29}};
	FCanonicalMemoryWriter Writer(Field.Value.Bytes);
	SerializeByteBuffer(Writer, Payload, Payload.size());
	ASSERT_FALSE(Writer.IsError());
	const FByteBuffer Sentinel{std::byte{77}};
	auto Destination = Sentinel;
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		VisitField(Record, {FName(Field.DeclaringType), FName("Probe"), FArchiveLogicalTypeDescriptor::Bytes()},
			[&](auto& Slot) { Slot.SerializeBytes(Destination, Limit); });
	};
	Limit = 1;
	EXPECT_FALSE(Read());
	EXPECT_EQ(Destination, Sentinel);
	Limit = Payload.size();
	ASSERT_TRUE(Read());
	EXPECT_EQ(Destination, Payload);
}

TEST_F(FPackageAssetTests, StructuredLoadChecksEnumStorageAndNativeBooleans)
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
	Field.bNative = true;
	ObjectPackage::FLinkerTables Linker;
	FArchiveState Context;
	Context.bCooking = Context.bFilterEditorOnly = true;
	Context.Target.Platform = "Win64";
	Context.Target.Profile = "Game";
	DObject* Objects[] = {Asset};
	auto Read = [&] {
		return ReadPackageExportForTest(*Asset, std::span{&Field, 1}, Linker, Objects, {}, Context);
	};
	auto CheckEnum = [&]<typename T>(K Storage) {
		Field.Type = ObjectPackage::FPropertyTypeName::TryIntern(K::Enum, "Tests::ELogicalEnum", static_cast<uint64>(Storage));
		if constexpr (std::is_signed_v<T>) Field.Value = {.Signed = -1};
		else Field.Value = {.Unsigned = std::numeric_limits<T>::max()};
		T Value = 0;
		GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
			SerializeField(Record, {FName(Field.DeclaringType), FName(Field.FieldName),
				FArchiveLogicalTypeDescriptor::Enum(FName(Field.Type.GetQualifiedName()), std::is_signed_v<T>, sizeof(T) * 8)}, Value);
		};
		EXPECT_TRUE(Read());
		EXPECT_EQ(Value, static_cast<T>(-1));
		if constexpr (sizeof(T) != 8)
		{
			Field.Type = ObjectPackage::FPropertyTypeName::TryIntern(K::Enum, Field.Type.GetQualifiedName(), static_cast<uint64>(K::U64));
			Value = 0;
			EXPECT_FALSE(Read());
			EXPECT_EQ(Value, 0);
		}
	};
	CheckEnum.operator()<int8>(K::I8); CheckEnum.operator()<uint8>(K::U8);
	CheckEnum.operator()<int16>(K::I16); CheckEnum.operator()<uint16>(K::U16);
	CheckEnum.operator()<int32>(K::I32); CheckEnum.operator()<uint32>(K::U32);
	CheckEnum.operator()<int64>(K::I64); CheckEnum.operator()<uint64>(K::U64);
	Field.Type = ObjectPackage::FPropertyTypeName::TryIntern(K::U8);
	bool Value = false;
	GCookedLoadProbe = [&](FStructuredArchive::FRecord& Record) {
		SerializeField(Record, {FName(Field.DeclaringType), FName(Field.FieldName),
			FArchiveLogicalTypeDescriptor::Scalar(false, 8)}, Value);
	};
	for (uint64 Encoded : {0u, 1u, 2u, 255u})
	{
		Field.Value = {.Unsigned = Encoded}; Value = false;
		const auto Result = Read();
		EXPECT_EQ(static_cast<bool>(Result), Encoded <= 1);
		EXPECT_EQ(Value, Encoded == 1);
	}
}

TEST_F(FPackageAssetTests, FailedGenerationCanRetryBeforeHostCollection)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DeferredLoadRetry", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	FObjectKey FailedKey;
	DPackage* Replacement = nullptr;
	TStrongObjectPtr<DPackage> ReplacementOwner;
	struct FReset { ~FReset() { GAuthoredLoadProbe = {}; } } Reset;
	{
		std::optional<Durin::UnifiedError::FError> RejectedError;
		std::optional<Durin::UnifiedError::FError> RetriedError;
		GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
			FailedKey = FObjectKey(Object.GetPackage());
			Ar.Fail(EArchiveFailureCode::InvalidData, "Rejected deferred generation");
		};
		const auto Rejected = LoadPackage(Path, &RejectedError);
		ASSERT_FALSE(Rejected);
		ASSERT_TRUE(RejectedError);
		EXPECT_TRUE(RejectedError->Is(PackageReadErrors::CorruptFile));
		auto* Failed = static_cast<DPackage*>(GDObjectArray.Resolve(FailedKey));
		ASSERT_NE(Failed, nullptr);
		EXPECT_TRUE(Failed->IsGarbage());
		EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		GAuthoredLoadProbe = {};
		const auto Retried = LoadPackage(Path, &RetriedError);
		ASSERT_TRUE(Retried) << (*RetriedError);
		Replacement = Retried;
		ReplacementOwner.Reset(Replacement);
		ASSERT_EQ(GDObjectArray.Resolve(FailedKey), Failed);
		EXPECT_NE(Replacement, Failed);
		EXPECT_EQ(FindPackage(Path.GetView()), Replacement);
		// A stale generation cannot withdraw the replacement's path registration.
		Failed->RetireGarbageRegistration();
		EXPECT_EQ(FindPackage(Path.GetView()), Replacement);
	}
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(GDObjectArray.Resolve(FailedKey), nullptr);
	EXPECT_EQ(FindPackage(Path.GetView()), Replacement);
	ReplacementOwner.Reset();
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, CyclicLoadsCompleteTogetherAndRejectPrematurePublicAccess)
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
		for (const auto& Path : {APath, BPath})
		{
			EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
			EXPECT_EQ(CreatePackage(Path), nullptr);
			EXPECT_EQ(GDObjectArray.FindObjectWithOuter(nullptr, FName(Path.GetView())), nullptr);
		}
		EXPECT_FALSE(std::ranges::contains(GDObjectArray.GetAll(EObjectQueryScope::LiveOnly), &Object));
		CollectGarbage(EObjectFlags::NoFlags);
		EXPECT_TRUE(IsValid(Peer));
		EXPECT_EQ(FindResidentPackage(APath), nullptr);
		EXPECT_EQ(FindResidentPackage(BPath), nullptr);
		DPackage* Premature = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(APath, &LoadedValueError);
			Premature = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::CircularDependency));
		}
		EXPECT_EQ(Premature, nullptr);
		DPackage* Completed = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(IndependentPath, &LoadedValueError);
			Completed = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		IndependentOwner.Reset(Completed);
		EXPECT_EQ(FindResidentPackage(IndependentPath), Completed);
		DPackage* Recursive = nullptr;
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = LoadPackage(ReentrantPath, &LoadedValueError);
			Recursive = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(AssetLoadErrors::CircularDependency));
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
		CollectGarbage(EObjectFlags::NoFlags);
		ASSERT_TRUE(IsValid(Peer));
		Ar.Preload(Peer);
		Ar.Preload(Peer);
		EXPECT_FALSE(Ar.IsError());
		EXPECT_EQ(Notifications, 0u);
	};
	DPackage* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadPackage(APath, &LoadedValueError);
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
		auto LoadedValue = LoadPackage(APath, &LoadedValueError);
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

TEST_F(FPackageAssetTests, PackageLoadBindingsAttachSnapshotWithoutUsingLiveBulkResource)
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
		auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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
	ObjectPackage::FLinkerTables Linker;
	const auto Main = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Main);
	ASSERT_TRUE(ObjectPackage::ReadPackageMetadata(*Main, Saved.size(), Path, Linker));
	const auto* StoredField = Testing::FindTestTag(Linker, "Payload");
	ASSERT_NE(StoredField, nullptr);
	const auto& Field = *StoredField;
	EXPECT_FALSE(Field.Value.bBulkPayloadAvailable);
	DPackage* Private = CreatePreparedPackage(Path);
	ASSERT_TRUE(Private);
	auto* Candidate = NewObject<DBulkPackageAssetForTest>(Private, Live->GetFName());
	DObject* Objects[] = {Candidate};
	// A live resource exists at the same path, but cannot satisfy a missing binding.
	EXPECT_FALSE(ReadPackageExportForTest(*Candidate, std::span{&Field, 1}, Linker, Objects, {}));
	FPackageLoadBindings Bindings{.BulkResource = Prepared.GetBulkResource()};
	ASSERT_TRUE(ReadPackageExportForTest(*Candidate, std::span{&Field, 1}, Linker, Objects, Bindings));
	EXPECT_FALSE(Candidate->Payload.IsMemoryResident());
	EXPECT_EQ(Candidate->Payload.GetPayloadId(), Field.Value.BulkContentHash);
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

TEST_F(FPackageAssetTests, PreparedClosureReadsSavedBytesWithoutChangingLivePackage)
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
	const auto ObjectCount = GDObjectArray.GetNum();
	const auto File = Testing::GetTestWorkDirectory() / "Assets" / "PreparedClosure.dasset";
	FPreparedPackageResource Prepared;
	const auto Result = FPreparedPackageResource::Read(Path, File, 1024 * 1024);
	if (Result) { Prepared = std::move(*Result); }
	ASSERT_TRUE(Result) << FormatPreparedPackageResourceError(Result.error());
	ASSERT_TRUE(Prepared.Revalidate());
	EXPECT_EQ(FindPackage(Path.GetView()), Live);
	EXPECT_EQ(GDObjectArray.GetNum(), ObjectCount);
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

TEST_F(FPackageAssetTests, OrdinarySaveSurvivesUnrelatedRegistryScanFailure)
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

#if DURIN_WITH_EDITORONLY_DATA
TEST_F(FPackageAssetTests, SavedThumbnailCanBeReadWithoutMakingThePackageResident)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ThumbnailRoundTrip", Path));
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const std::array Names{Asset->GetFName().ToString()};
	const FThumbnailMap Expected{{Names.front(), {1, 1, {std::byte{37}}}}};
	Asset->GetPackage()->SetThumbnailMap(std::make_unique<FThumbnailMap>(Expected));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	const auto Metadata = FindPackageExact(Path).Data;
	ASSERT_TRUE(Metadata);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	FThumbnailMap Found;
	ASSERT_TRUE(ObjectPackage::LoadThumbnailsFromPackage(Metadata->PhysicalPath, Names, Found));
	EXPECT_EQ(Found, Expected);
	EXPECT_EQ(FindPackage(Path.ToString()), nullptr);
	auto* Reloaded = LoadPackage(Path);
	ASSERT_NE(Reloaded, nullptr);
	ASSERT_TRUE(Reloaded->HasThumbnailMap());
	EXPECT_EQ(Reloaded->GetThumbnailMap(), Expected);
}
#endif

namespace
{
	struct FAsyncSaveScope
	{
		~FAsyncSaveScope() { (void)Durin::DPackage::DrainAsyncSaves(); }
	};
}

TEST_F(FPackageAssetTests, SaveTaskFailurePreservesLazyBulkSourceForRetry)
{
	using namespace Durin;
	InitializeAssetTests();
	FAsyncSaveScope Saves;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LazySaveRetry", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	FByteBuffer Payload(static_cast<size_t>(EditorBulkDataExternalThreshold + 17), std::byte{0x5a});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	{
		auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Asset = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_FALSE(Asset->Payload.IsMemoryResident());
	Asset->GetPackage()->MarkDirty();
	auto Access = FPackageFileAccess::TryReadPackage(FindPackageExact(Path)->PhysicalPath);
	ASSERT_TRUE(Access);
	auto Save = SavePackageAsync(Asset->GetPackage());
	ASSERT_TRUE(Save.IsValid());
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.IsCompleted());
	EXPECT_FALSE(Save.GetResult());
	Access.reset();
	EXPECT_EQ(Save.GetResult().State, EPackageWriteState::NotCommitted);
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
	const auto Reloaded = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
	ASSERT_TRUE(Reloaded);
	const auto SavedPayload = Reloaded->Payload.GetPayload().GetResult();
	ASSERT_TRUE(SavedPayload);
	EXPECT_TRUE(std::ranges::equal(SavedPayload->GetBytes(), Payload));
}

TEST_F(FPackageAssetTests, AsyncSaveCapturesNestedTagsBeforeContainerEdits)
{
	using namespace Durin;
	InitializeAssetTests();
	FAsyncSaveScope Saves;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/AsyncNestedTags", Path));
	DMathStructAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Vectors = {FVector3(8.0, 4.0, 5.0)};
	Asset->Transforms.resize(1);
	Asset->Transforms[0].Translation.x = 12.0;
	auto* Package = Asset->GetPackage();
	Package->MarkDirty();
	FAssetPackageEncodedClosure Expected;
	ASSERT_TRUE(EncodeTestPackage(Package, Expected));
	auto Save = SavePackageAsync(Package);
	ASSERT_TRUE(Save.IsValid());
	Asset->Transforms.clear();
	Asset->Vectors[0].x = 77.0;
	Package->MarkDirty();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.GetResult());
	const auto Saved = FFileHelper::LoadFileToArray(Testing::GetTestWorkDirectory() / "Assets" / "AsyncNestedTags.dasset");
	ASSERT_TRUE(Saved);
	EXPECT_TRUE(std::ranges::equal(*Saved, Expected.PackageBytes));
	EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty();
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FPackageAssetTests, AsyncSavePreservesPendingAndLaterEdits)
{
	using namespace Durin;
	InitializeAssetTests();
	FAsyncSaveScope Saves;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/EditedDuringSave", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Package = Asset->GetPackage();
	Asset->DisplayName = FName("Captured");
	Package->MarkDirty();
	auto Save = SavePackageAsync(Package, {.bKeepDirty = true});
	ASSERT_TRUE(Save.IsValid());
	EXPECT_TRUE(Package->IsDirty());
	Asset->DisplayName = FName("Edited");
	Package->MarkDirty();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.GetResult());
	EXPECT_TRUE(Package->IsDirty());
	Save = SavePackageAsync(Package);
	ASSERT_TRUE(Save.IsValid());
	EXPECT_TRUE(Package->IsDirty());
	Asset->DisplayName = FName("Later edit");
	Package->MarkDirty();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.GetResult());
	EXPECT_TRUE(Package->IsDirty());
	const auto Disk = FindPackageExact(Path);
	ASSERT_TRUE(Disk);
	ASSERT_EQ(Disk->TopLevelAssets.size(), 1u);
	const auto& Saved = Disk->TopLevelAssets.front();
	ASSERT_NE(Saved.FindTag("TestDisplayName"), nullptr);
	EXPECT_EQ(*Saved.FindTag("TestDisplayName"), "Edited");
	const auto Live = FindAssetExact(Saved.AssetPath, EAssetQuerySource::InMemory);
	ASSERT_TRUE(Live);
	ASSERT_NE(Live->FindTag("TestDisplayName"), nullptr);
	EXPECT_EQ(*Live->FindTag("TestDisplayName"), "Later edit");
	Package->ClearDirty(); // Discard the later edit to inspect the saved snapshot.
	ASSERT_TRUE(UnloadPackage(Path));
	Asset = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(Asset->DisplayName, FName("Edited"));
}

TEST_F(FPackageAssetTests, AsyncSavePublishesCapturedReferencesAfterCatalogRemoval)
{
	using namespace Durin;
	InitializeAssetTests();
	FAsyncSaveScope Saves;
	FPackagePath SourcePath, HardPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/AsyncSource", SourcePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/AsyncHard", HardPath));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	DPackageAssetForTest* Hard = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Source));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(HardPath, Hard));
	ASSERT_TRUE(SavePackage(Hard->GetPackage()));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	Source->HardReference = Hard;
	Source->GetPackage()->MarkDirty();
	auto Save = SavePackageAsync(Source->GetPackage());
	ASSERT_TRUE(Save.IsValid());
	DPackage::WaitForAsyncFileWrites();
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {SourcePath, HardPath}}));
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	ASSERT_TRUE(Save.GetResult()) << Save.GetResult().Error->ToString();
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(FindPackageExact(HardPath));
	const auto Saved = FindPackageExact(SourcePath);
	ASSERT_TRUE(Saved);
	EXPECT_TRUE(std::ranges::contains(Saved->Dependencies, HardPath));
}

TEST_F(FPackageAssetTests, DestinationConflictPreservesBothFilesAndRegistry)
{
	using namespace Durin;
	InitializeAssetTests();
	FAsyncSaveScope Saves;
	for (bool bBulk : {false, true})
	{
		SCOPED_TRACE(bBulk);
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/AsyncFileConflict{}", bBulk), Path));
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
		auto Save = SavePackageAsync(Asset->GetPackage());
		ASSERT_TRUE(Save.IsValid());
		DPackage::WaitForAsyncFileWrites();
		const auto& Changed = bBulk ? Bulk : Main;
		std::filesystem::resize_file(Changed, std::filesystem::file_size(Changed) + 1);
		const auto MainBefore = FFileHelper::LoadFileToArray(Main);
		const auto BulkBefore = FFileHelper::LoadFileToArray(Bulk);
		ASSERT_TRUE(MainBefore);
		ASSERT_TRUE(BulkBefore);
		ASSERT_TRUE(DPackage::DrainAsyncSaves());
		const auto& Result = Save.GetResult();
		ASSERT_TRUE(Result.Error);
		EXPECT_TRUE(Result.Error->Is(PackageWriteErrors::StaleData)) << Result.Error->ToString();
		EXPECT_EQ(Result.State, EPackageWriteState::NotCommitted);
		EXPECT_TRUE(Asset->GetPackage()->IsDirty());
		EXPECT_EQ(FindPackageExact(Path).Data, Metadata);
		const auto MainAfter = FFileHelper::LoadFileToArray(Main);
		const auto BulkAfter = FFileHelper::LoadFileToArray(Bulk);
		ASSERT_TRUE(MainAfter);
		ASSERT_TRUE(BulkAfter);
		EXPECT_EQ(*MainAfter, *MainBefore);
		EXPECT_EQ(*BulkAfter, *BulkBefore);
	}
}

TEST_F(FPackageAssetTests, HeadlessBatchWaitsForPendingSaveOfFirstMember)
{
	using namespace Durin;
	InitializeAssetTests();
	FAsyncSaveScope Saves;
	std::vector<DPackage*> Packages;
	std::vector<TStrongObjectPtr<DPackageAssetForTest>> Assets;
	for (int Index = 0; Index < 80; ++Index)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/Window{}", Index), Path));
		DPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		Asset->Value = Index;
		Assets.emplace_back(Asset);
		Packages.push_back(Asset->GetPackage());
		Packages.back()->MarkDirty();
	}

	// A pending save for the first batch member forces contention at any queue capacity.
	auto Pending = SavePackageAsync(Packages.front());
	ASSERT_TRUE(Pending.IsValid());
	auto Duplicate = SavePackageAsync(Packages.front());
	ASSERT_TRUE(Duplicate.IsCompleted());
	ASSERT_TRUE(Duplicate.GetResult().Error);
	EXPECT_TRUE(Duplicate.GetResult().Error->Is(PackageSaveErrors::Busy));
	FAssetSaveBatch Batch(Packages);
	EXPECT_FALSE(Batch.Tick());
	ASSERT_TRUE(Batch.Finish());
	ASSERT_TRUE(Pending.IsCompleted());
	EXPECT_TRUE(Pending.GetResult());
	EXPECT_EQ(Batch.NumCompleted(), Packages.size());
	for (auto* Package : Packages) EXPECT_TRUE(FindPackageExact(Package->GetPackagePathIdentity()));
}

TEST_F(FPackageAssetTests, ReferenceOrderDoesNotChangeIndividualWriteResults)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath OwnerPath, TargetPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/Owner", OwnerPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/Target", TargetPath));
	DPackageAssetForTest* Owner = nullptr;
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	Owner->ExternalReference = Target;
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	auto Access = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "Assets/Target.dasset");
	ASSERT_TRUE(Access);
	std::array Packages{Owner->GetPackage(), Target->GetPackage()};
	for (int Pass = 0; Pass < 2; ++Pass)
	{
		for (auto* Package : Packages) Package->MarkDirty();
		const auto Report = SavePackages(Packages);
		ASSERT_EQ(Report.Outcomes.size(), Packages.size());
		ASSERT_NE(Report.FirstFailure(), nullptr);
		EXPECT_EQ(Report.FirstFailure()->Path, TargetPath);
		EXPECT_TRUE(Report.Outcomes[Pass].Result);
		EXPECT_TRUE(Report.Outcomes[Pass].Result.IsCommitted());
		EXPECT_FALSE(Owner->GetPackage()->IsDirty());
		EXPECT_TRUE(Target->GetPackage()->IsDirty());
		std::ranges::reverse(Packages);
	}
}

TEST_F(FPackageAssetTests, BatchWaitsForPriorCaptureOfSamePackage)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/SameDestination", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Package = Asset->GetPackage();
	Asset->DisplayName = FName("First");
	auto First = SavePackageAsync(Package);
	Asset->DisplayName = FName("Later");
	Package->MarkDirty();
	FAssetSaveBatch Batch(std::array{Package});
	EXPECT_FALSE(Batch.Tick());
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Batch.Finish());
	EXPECT_TRUE(First.GetResult());
	const auto Disk = FindPackageExact(Path);
	ASSERT_TRUE(Disk);
	ASSERT_EQ(Disk->TopLevelAssets.size(), 1u);
	ASSERT_NE(Disk->TopLevelAssets.front().FindTag("TestDisplayName"), nullptr);
	EXPECT_EQ(*Disk->TopLevelAssets.front().FindTag("TestDisplayName"), "Later");
}

TEST_F(FPackageAssetTests, BlockingBatchRetriesOnlyFailedMemberWithoutPumpingUnrelatedWork)
{
	using namespace Durin;
	InitializeAssetTests();
	FAsyncSaveScope Saves;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/BatchRetry", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Package = Asset->GetPackage();
	Package->MarkDirty();
	FAssetSaveBatch Batch(std::array{Package});
	auto Reader = FPackageFileAccess::TryReadPackage(Testing::GetTestWorkDirectory() / "Assets/BatchRetry.dasset");
	ASSERT_TRUE(Reader);
	int Retries = 0;
	Batch.ShouldRetry = [&](const FAssetPackageOutcome& Row) {
		EXPECT_EQ(Row.Path, Path);
		EXPECT_EQ(Row.Result.State, EPackageWriteState::NotCommitted);
		EXPECT_TRUE(Package->IsDirty());
		Reader.reset();
		return ++Retries == 1;
	};
	bool Ran = false;
	auto Unrelated = Tasks::Launch("Unrelated to batch", [&] { Ran = true; },
		Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	const auto Result = Batch.Finish();
	EXPECT_FALSE(Ran);
	ASSERT_TRUE(Unrelated.Wait());
	ASSERT_TRUE(Result);
	EXPECT_EQ(Retries, 1);
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(FindPackageExact(Path));
}

TEST_F(FPackageAssetTests, BatchFailureKeepsIndependentCommitsAndReportsEachPackage)
{
	using namespace Durin;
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
	auto Access = FPackageFileAccess::TryReadPackage(Root / "Sequential0.dasset");
	ASSERT_TRUE(Access);
	const auto Batch = SavePackages(Input);
	Access.reset();
	EXPECT_FALSE(Batch);
	ASSERT_EQ(Batch.Outcomes.size(), Input.size());
	ASSERT_NE(Batch.FirstFailure(), nullptr);
	EXPECT_EQ(Batch.FirstFailure()->Path, Paths[0]);
	for (size_t I = 0; I < Input.size(); ++I)
	{
		EXPECT_EQ(Batch.Outcomes[I].Path, Input[I]->GetPackagePathIdentity());
		EXPECT_EQ(Batch.Outcomes[I].Result.IsCommitted(), I != 1);
	}
	EXPECT_TRUE(Packages[0]->IsDirty());
	EXPECT_FALSE(Packages[1]->IsDirty());
	EXPECT_FALSE(Packages[2]->IsDirty());
	for (size_t Index = 0; Index < 3; ++Index)
	{
		FByteBuffer Bytes;
		auto BytesRead = FFileHelper::LoadFileToArray(Root / std::format("Sequential{}.dbulk", Index));
		ASSERT_TRUE(BytesRead) << BytesRead.error().GetMessage();
		Bytes = std::move(*BytesRead);
		EXPECT_EQ(Bytes, Index == 0 ? Original : Edited);
		EXPECT_TRUE(FindPackageExact(Paths[Index]));
		EXPECT_FALSE(IsAssetRegistryProjectionFenced(Paths[Index]));
	}
	const auto Retry = SavePackages(std::array{Packages[0]});
	ASSERT_TRUE(Retry);
	EXPECT_FALSE(Packages[0]->IsDirty());
	for (const auto& Path : Paths) ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, CancellingABatchDrainsOnlySubmittedWrites)
{
	using namespace Durin;
	InitializeAssetTests();
	std::vector<TStrongObjectPtr<DPackageAssetForTest>> Owners;
	for (int Index = 0; Index < 16; ++Index)
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/SaveAll{}", Index), Path));
		DPackageAssetForTest* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		Asset->GetPackage()->MarkDirty();
		Owners.emplace_back(Asset);
	}
	std::vector<DPackage*> Packages;
	for (const auto& Asset : Owners) Packages.push_back(Asset->GetPackage());
	FAssetSaveBatch Batch(Packages);
	for (const auto& Asset : Owners) EXPECT_TRUE(Asset->GetPackage()->IsDirty());
	ASSERT_FALSE(Batch.Tick());
	for (const auto& Asset : Owners) EXPECT_TRUE(Asset->GetPackage()->IsDirty());
	Batch.Cancel();
	const auto Report = Batch.Finish();
	EXPECT_TRUE(Batch.IsCanceled());
	ASSERT_EQ(Report.Outcomes.size(), Owners.size());
	const auto Committed = std::ranges::count_if(Report.Outcomes, [](const auto& Row) {
		return Row.Result.IsCommitted();
	});
	EXPECT_GT(Committed, 0);
	EXPECT_LT(Committed, Owners.size());
	for (const auto& Row : Report.Outcomes)
	{
		auto* Package = FindResidentPackage(Row.Path);
		ASSERT_NE(Package, nullptr);
		EXPECT_EQ(Package->IsDirty(), !Row.Result.IsCommitted());
		if (Package->IsDirty()) EXPECT_TRUE(Row.Result.Error && Row.Result.Error->Is(AssetWriteErrors::Cancelled));
	}
}

#if DURIN_WITH_EDITOR
TEST_F(FPackageAssetTests, EditorBatchSavesSharedDependenciesAndResaves)
{
	using namespace Durin;
	InitializeAssetTests();
	ASSERT_TRUE(Testing::AwaitAssetBaselineCapture());
	for (const int Count : {10, 100, 500, 2000})
	{
		if (Count > 10 && !std::getenv("DURIN_ASSET_BASELINE")) break;
		std::vector<DPackage*> Packages;
		std::vector<TStrongObjectPtr<DPackageAssetForTest>> Assets;
		for (int Index = 0; Index < Count; ++Index)
		{
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/Batch{}/Leaf{}", Count, Index), Path));
			DPackageAssetForTest* Asset = nullptr;
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
			if (Index) Asset->ExternalReference = Assets.front().Get();
			Assets.emplace_back(Asset);
			Packages.push_back(Asset->GetPackage());
		}
		const char* Mode = std::getenv("DURIN_ASSET_BASELINE");
		if (Mode && std::string_view(Mode) == "tick")
		{
			for (auto* Package : Packages) Package->MarkDirty();
			using Clock = std::chrono::steady_clock;
			const auto Start = Clock::now();
			FAssetSaveBatch Batch(Packages);
			ASSERT_EQ(Batch.NumPackages(), Packages.size());
			const double BeginMs = std::chrono::duration<double, std::milli>(Clock::now() - Start).count();
			double MaxTickMs = 0;
			bool Done = false;
			while (!Done)
			{
				const auto Before = Clock::now();
				ASSERT_LT(Before - Start, std::chrono::minutes(3));
				ProcessThreadUntilIdle();
				Done = Batch.Tick();
				MaxTickMs = std::max(MaxTickMs, std::chrono::duration<double, std::milli>(Clock::now() - Before).count());
				std::this_thread::yield();
			}
			ASSERT_TRUE(Batch.Finish());
			std::printf("[AssetSaveBatch] count=%d begin_ms=%.3f max_tick_ms=%.3f elapsed_ms=%.3f\n", Count, BeginMs,
				MaxTickMs, std::chrono::duration<double, std::milli>(Clock::now() - Start).count());
			continue;
		}
		for (const std::string_view Pass : {"first", "resave", "mixed", "slow"})
		{
			if (Pass == "slow" && (Count != 10 || !std::getenv("DURIN_ASSET_BASELINE"))) continue;
			for (int Index = 0; Index < Count; ++Index)
			{
				++Assets[Index]->Value;
				if (Pass == "mixed" && Index % 100 == 0)
					Assets[Index]->Label.assign(256 * 1024, 'x');
				Packages[Index]->MarkDirty();
			}
			// A slow listener on one leaf exposes head-of-line blocking without a fake writer.
			const auto Listener = OnPackageSaved().AddLambda([&](DPackage& Package) {
				if (Pass == "slow" && &Package == Packages[1])
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
			});
			size_t Broadcasts = 0;
			const auto Handle = OnAssetCatalogChanged().AddLambda([&](const FContentChangeBatch&) { ++Broadcasts; });
			const auto Start = std::chrono::steady_clock::now();
			const bool Saved = DEditorLoadingAndSavingUtils::SavePackages(Packages, true);
			const double Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count();
			OnAssetCatalogChanged().Remove(Handle);
			OnPackageSaved().Remove(Listener);
			ASSERT_TRUE(Saved);
			uint64 Largest = 0;
			for (const auto* Package : Packages)
			{
				ASSERT_FALSE(Package->IsDirty());
				const auto Entry = FindPackageExact(Package->GetPackagePathIdentity());
				ASSERT_TRUE(Entry);
				Largest = std::max<uint64>(Largest, Entry->FileSize);
			}
			std::printf("[AssetBatch] count=%d pass=%s ms=%.3f per_sec=%.1f broadcasts=%zu largest_file=%llu\n",
				Count, Pass.data(), Ms, 1000.0 * Count / Ms, Broadcasts, static_cast<unsigned long long>(Largest));
		}
	}
}
#endif

TEST_F(FPackageAssetTests, BatchSaveFreezesInputOrderAcrossSaveCallbacks)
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
	const auto Handle = OnPackageSaved().AddLambda([&](DPackage& Package) {
		if (&Package == Packages[0]) Packages[1] = nullptr;
	});
	const auto Saved = SavePackages(Packages);
	OnPackageSaved().Remove(Handle);
	ASSERT_TRUE(Saved);
	EXPECT_EQ(Packages[1], nullptr);
	ASSERT_EQ(Saved.Outcomes.size(), 2u);
	EXPECT_EQ(Saved.Outcomes[0].Path, FirstPath);
	EXPECT_EQ(Saved.Outcomes[1].Path, SecondPath);
	for (const auto& Row : Saved.Outcomes) EXPECT_TRUE(Row.Result.IsCommitted());
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(FirstPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(SecondPath));
}

TEST_F(FPackageAssetTests, BatchInvalidLaterPackageKeepsNewlyCreatedFirstPackage)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/SequentialNew", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	const std::array<DPackage*, 2> Packages{Asset->GetPackage(), nullptr};
	const auto Batch = SavePackages(Packages);
	ASSERT_EQ(Batch.Outcomes.size(), 2u);
	ASSERT_TRUE(Batch.Outcomes[1].Result.Error);
	EXPECT_TRUE(Batch.Outcomes[1].Result.Error->Is(AssetWriteErrors::InvalidData));
	EXPECT_EQ(Batch.Outcomes.front().Path, Path);
	EXPECT_TRUE(Batch.Outcomes.front().Result.IsCommitted());
	EXPECT_FALSE(Asset->GetPackage()->IsDirty());
	EXPECT_FALSE(Asset->GetPackage()->IsNewlyCreated());
	EXPECT_TRUE(FindPackageExact(Path));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, ListenerFailureCannotUndoAnnouncedRevision)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ListenerFailure", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto* Package = Asset->GetPackage();
	ASSERT_TRUE(SavePackage(Package));
	Asset->DisplayName = FName("Updated");
	Package->MarkDirty();
	bool Notified = false;
	const auto Handle = OnPackageSaved().AddLambda([Package, Path, &Notified](DPackage& Saved) {
		if (&Saved != Package) return;
		Notified = true;
		const auto Entry = FindPackageExact(Path);
		ASSERT_TRUE(Entry);
		ASSERT_TRUE(FPackageFileAccess::TryReadPackage(Entry->PhysicalPath));
		ASSERT_EQ(Entry->TopLevelAssets.size(), 1u);
		const auto* Tag = Entry->TopLevelAssets.front().FindTag("TestDisplayName");
		ASSERT_NE(Tag, nullptr);
		EXPECT_EQ(*Tag, "Updated");
		throw std::runtime_error("Saved listener failed");
	});
	auto Save = SavePackageAsync(Package);
	const bool Drained = DPackage::DrainAsyncSaves();
	OnPackageSaved().Remove(Handle);
	ASSERT_TRUE(Drained);
	ASSERT_TRUE(Save.IsCompleted());
	const auto& Result = Save.GetResult();
	ASSERT_TRUE(Result);
	EXPECT_TRUE(Notified);
	EXPECT_TRUE(Result.IsCommitted());
	EXPECT_FALSE(Package->IsDirty());
	const auto Published = FindPackageExact(Path);
	ASSERT_TRUE(Published);
	ASSERT_EQ(Published->TopLevelAssets.size(), 1u);
	const auto* Tag = Published->TopLevelAssets.front().FindTag("TestDisplayName");
	ASSERT_NE(Tag, nullptr);
	EXPECT_EQ(*Tag, "Updated");
	ASSERT_TRUE(UnloadPackage(Path));
	auto* Reloaded = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Reloaded->DisplayName, FName("Updated"));
}

TEST_F(FPackageAssetTests, OrdinaryPublishesAndLoadsExternalClosure)
{
	std::optional<Durin::UnifiedError::FError> ReloadBulkResultError;
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/ExternalClosure", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Durin::FByteBuffer Payload(
		static_cast<size_t>(Durin::EditorBulkDataExternalThreshold + 17),
		std::byte{0x5a});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));

	auto SavedPackage = Durin::SavePackageDetailed(Asset->GetPackage());
	ASSERT_TRUE(SavedPackage) << (SavedPackage.Error ? SavedPackage.Error->ToString() : std::string{});
	const Durin::FPackageCatalogEntry SavedData =
		Durin::FindPackageExact(Path);
	ASSERT_TRUE(SavedData);
	EXPECT_EQ(SavedData->FormatVersion, Durin::ObjectPackage::DastFormatVersion);
	std::vector<Durin::FPackageBulkStoragePayload> Storage;
	const auto Header = Durin::ReadValidatedAssetPackageHeader(SavedData->PhysicalPath, Path, &Storage);
	ASSERT_TRUE(Header);
	EXPECT_EQ(Header->FormatVersion, Durin::ObjectPackage::DastFormatVersion);
	ASSERT_EQ(Storage.size(), 1u);
	EXPECT_EQ(Storage.front().Descriptor.StorageKind, Durin::EPackageBulkStorageKind::External);
	const auto Companion = std::filesystem::path(SavedData->PhysicalPath).replace_extension(".dbulk");
	EXPECT_TRUE(std::filesystem::is_regular_file(Companion));
	EXPECT_EQ(Companion.filename(), "ExternalClosure.dbulk");
	std::filesystem::path BackupPath = Companion;
	BackupPath += ".durin-backup";
	EXPECT_FALSE(std::filesystem::exists(BackupPath));
	std::filesystem::copy_file(
		Companion, BackupPath,
		std::filesystem::copy_options::overwrite_existing);

	Durin::FByteBuffer LoadedPayload;
	auto LoadedPayloadRead = Durin::FFileHelper::LoadFileToArray(Companion);
	ASSERT_TRUE(LoadedPayloadRead) << LoadedPayloadRead.error().GetMessage();
	LoadedPayload = std::move(*LoadedPayloadRead);
	EXPECT_TRUE(std::ranges::equal(LoadedPayload, Payload));
	EXPECT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	EXPECT_TRUE(std::filesystem::exists(BackupPath));
	ASSERT_TRUE(std::filesystem::remove(BackupPath));

	std::ranges::fill(Payload, std::byte{0x63});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	EXPECT_FALSE(std::filesystem::exists(BackupPath));
	EXPECT_FALSE(Durin::IsAssetRegistryProjectionFenced(Path));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	DBulkPackageAssetForTest* ReloadedBulk = nullptr;
	const auto ReloadBulkResult =
		Durin::LoadObject<DBulkPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &ReloadBulkResultError);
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
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/ExternalLiveLoad", LivePath));
	DPackageAssetForTest* LiveAsset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(LivePath, LiveAsset));
	LiveAsset->Value = 73;
	ASSERT_TRUE(Durin::SavePackage(LiveAsset->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(LivePath));
	DPackageAssetForTest* Reloaded = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(LivePath), Durin::EObjectLoadFlags::NoWarn);
		Reloaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Reloaded->Value, 73);
	const Durin::FPackageCatalogEntry LiveData =
		Durin::FindPackageExact(LivePath);
	ASSERT_TRUE(LiveData);
	EXPECT_EQ(Durin::FindPackageExact(LivePath)->FormatVersion,
		Durin::ObjectPackage::DastFormatVersion);
}

TEST_F(FPackageAssetTests, InlineSaveRemovesObsoleteCompanion)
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
		FByteBuffer MainBefore, MainAfter;
		auto MainBeforeRead = FFileHelper::LoadFileToArray(Main);
		ASSERT_TRUE(MainBeforeRead) << MainBeforeRead.error().GetMessage();
		MainBefore = std::move(*MainBeforeRead);
		ASSERT_TRUE(std::filesystem::exists(Bulk));
		Payload.resize(1);
		ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
		Asset->GetPackage()->MarkDirty();
		DPackage* Unit[] = {Asset->GetPackage()};
		const auto Saved = bBundle ? SavePackages(Unit).Outcomes.front().Result : SavePackageDetailed(Asset->GetPackage());
		ASSERT_TRUE(Saved) << Saved.Error->ToString();
		EXPECT_FALSE(Asset->GetPackage()->IsDirty());
		auto MainAfterRead = FFileHelper::LoadFileToArray(Main);
		ASSERT_TRUE(MainAfterRead) << MainAfterRead.error().GetMessage();
		MainAfter = std::move(*MainAfterRead);
		EXPECT_NE(MainAfter, MainBefore);
		EXPECT_FALSE(std::filesystem::exists(Bulk));
		for (const auto& Entry : std::filesystem::directory_iterator(Bulk.parent_path()))
			if (Entry.path().filename().string().starts_with(Bulk.stem().string() + "."))
				EXPECT_NE(Entry.path().extension(), ".tmp");
		EXPECT_FALSE(Asset->GetPackage()->IsDirty());
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		DBulkPackageAssetForTest* Reloaded = nullptr;
		{
			auto LoadedValue = LoadObject<DBulkPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
			Reloaded = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		const auto Read = Reloaded->Payload.GetPayload().GetResult();
		ASSERT_TRUE(Read);
		EXPECT_TRUE(std::ranges::equal(Read->GetBytes(), Payload));
	}
}

TEST_F(FAsyncAssetLoadTests, ExternalFieldsVerifyIndependentlyAndStrictValidationChecksPadding)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/IndependentBulk", Path));
	auto* Package = CreatePackage(Path);
	const FByteBuffer First(EditorBulkDataExternalThreshold + 1, std::byte{1});
	const FByteBuffer Second(2 * EditorBulkDataExternalThreshold + 3, std::byte{2});
	auto* A = NewObject<DBulkPackageAssetForTest>(Package, "A", EObjectFlags::Public);
	auto* B = NewObject<DBulkPackageAssetForTest>(Package, "B", EObjectFlags::Public);
	ASSERT_TRUE(A->Payload.UpdatePayload(First));
	ASSERT_TRUE(B->Payload.UpdatePayload(Second));
	ASSERT_TRUE(SavePackage(Package));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const std::filesystem::path File(FindPackageExact(Path)->PhysicalPath);
	const auto SegmentPath = std::filesystem::path(File).replace_extension(".dbulk");
	const auto Main = FFileHelper::LoadFileToArray(File);
	auto Segment = FFileHelper::LoadFileToArray(SegmentPath);
	ASSERT_TRUE(Main && Segment);
	ASSERT_GT(Segment->size(), First.size() + Second.size());
	ASSERT_EQ((*Segment)[First.size()], std::byte{0});
	ASSERT_TRUE(ValidateAssetPackageBytes(*Main, Path, *Segment));

	for (const bool bPadding : {false, true})
	{
		auto& Changed = bPadding ? (*Segment)[First.size()] : Segment->back();
		Changed ^= std::byte{1};
		WriteTestBytes(SegmentPath, *Segment);
		EXPECT_FALSE(ValidateAssetPackageBytes(*Main, Path, *Segment));
		Package = LoadPackage(Path);
		ASSERT_TRUE(Package);
		A = Cast<DBulkPackageAssetForTest>(Package->FindTopLevelAsset("A"));
		B = Cast<DBulkPackageAssetForTest>(Package->FindTopLevelAsset("B"));
		ASSERT_TRUE(A && B);
		const auto Good = A->Payload.GetPayload().GetResult();
		ASSERT_TRUE(Good);
		EXPECT_TRUE(std::ranges::equal(Good->GetBytes(), First));
		const auto Other = B->Payload.GetPayload().GetResult();
		if (bPadding)
		{
			ASSERT_TRUE(Other);
			EXPECT_TRUE(std::ranges::equal(Other->GetBytes(), Second));
		}
		else
		{
			ASSERT_FALSE(Other);
			EXPECT_EQ(Other.error().Status, EPackageResourceReadStatus::SegmentDigestMismatch);
			EXPECT_FALSE(SavePackage(Package));
			const auto Unchanged = FFileHelper::LoadFileToArray(File);
			ASSERT_TRUE(Unchanged);
			EXPECT_EQ(*Unchanged, *Main);
		}
		ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
		Changed ^= std::byte{1};
	}
}

TEST_F(FPackageAssetTests, FieldBulkClosurePreservesLazyPayloadAndRetiresResource)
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
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));

	DObject* LoadedObject = nullptr;
	{
		auto LoadedValue = LoadObject<DObject>(MakeFormerMainObjectPath(Path), Durin::EObjectLoadFlags::NoWarn);
		LoadedObject = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	auto* Loaded = Cast<DBulkPackageAssetForTest>(LoadedObject);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_FALSE(Loaded->Payload.IsMemoryResident());
	const FPackageResourceHandle Resource =
		GetPackageResourceManager().FindPackage(Path.ToString());
	ASSERT_NE(Resource, nullptr);
	EXPECT_EQ(Resource->GetSegmentExtent(), PayloadBytes);

	const FPackageResourceReadResult LoadedPayload = Loaded->Payload.GetPayload().GetResult();
	ASSERT_TRUE(LoadedPayload) << Durin::FormatPackageResourceReadError(LoadedPayload);
	EXPECT_EQ(LoadedPayload->GetSize(), PayloadBytes);
	EXPECT_TRUE(std::ranges::equal(LoadedPayload->GetBytes(), Payload));
	EXPECT_FALSE(Loaded->Payload.IsMemoryResident());

	ASSERT_TRUE(SavePackage(Loaded->GetPackage()));
	EXPECT_EQ(std::filesystem::file_size(SegmentPath), PayloadBytes);

	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));
}

#if DURIN_WITH_EDITOR
TEST_F(FPackageAssetTests, BundleAndRenamePreserveCurrentFormat)
{
	InitializeAssetTests();
	Durin::FPackagePath SourcePath;
	Durin::FPackagePath DestinationPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/ExternalMoveSource", SourcePath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TestAssets/ExternalMoveDestination", DestinationPath));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(SourcePath, Asset));
	Asset->Value = 91;
	Durin::DPackage* Packages[] = {Asset->GetPackage()};
	ASSERT_TRUE(Durin::SavePackages(Packages, {}));
	ASSERT_EQ(Durin::FindPackageExact(SourcePath)->FormatVersion,
		Durin::ObjectPackage::DastFormatVersion);

	ASSERT_TRUE(RenameAssetForTest(SourcePath, DestinationPath));
	const Durin::FPackageCatalogEntry Redirector =
		Durin::FindPackageExact(SourcePath);
	const Durin::FPackageCatalogEntry Moved =
		Durin::FindPackageExact(DestinationPath);
	ASSERT_TRUE(Redirector);
	ASSERT_TRUE(Moved);
	EXPECT_EQ(Redirector->FormatVersion,
		Durin::ObjectPackage::DastFormatVersion);
	EXPECT_EQ(Moved->FormatVersion, Durin::ObjectPackage::DastFormatVersion);
	EXPECT_TRUE(Redirector->TopLevelAssets.front().IsRedirector());
	DPackageAssetForTest* Resolved = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(SourcePath), Durin::EObjectLoadFlags::NoWarn);
		Resolved = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Resolved->Value, 91);
}

TEST_F(FPackageAssetTests, RenameAndDeletionOwnStableAuthoredCompanion)
{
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
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{SourcePath, DestinationPath}));
	EXPECT_FALSE(std::filesystem::exists(DestinationCompanion));
}

TEST_F(FPackageAssetTests, RedirectorFixupRewriteOnlyRetainsAlias)
{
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
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));

	auto* AliasPackage = Durin::LoadPackage(OldPath);
	ASSERT_NE(AliasPackage, nullptr);
	CreatedAlias = Durin::Cast<Durin::DAssetRedirector>(AliasPackage->FindTopLevelAsset(OldPath.GetPackageName()));
	ASSERT_NE(CreatedAlias, nullptr);
	Durin::IAssetTools::Get().FixupReferencers(std::span{&CreatedAlias, 1}, false,
		Durin::ERedirectFixupMode::LeaveFixedUpRedirectors);
	const auto Alias = Durin::FindPackageExact(OldPath);
	ASSERT_NE(Alias, nullptr);
	EXPECT_TRUE(Alias->TopLevelAssets.front().IsRedirector());
	DSoftPackageAssetForTest* ReloadedOwner = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), Durin::EObjectLoadFlags::NoWarn);
		ReloadedOwner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(ReloadedOwner->Direct.ToSoftObjectPath().GetPackagePath(), NewPath);
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(OwnerPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{OldPath, NewPath}));
}
#endif

TEST_F(FPackageAssetTests, HeaderReaderStopsBeforeLargeObjectPayload)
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
	EXPECT_EQ(Header.FormatVersion, Durin::ObjectPackage::DastFormatVersion);
	EXPECT_FALSE(Header.TopLevelAssets.front().IsRedirector());
	EXPECT_EQ(Header.ObjectCount, 2u);
	EXPECT_LT(Header.BytesRead, 1024u);
	EXPECT_EQ(Header.FileBytesRead, Header.BytesRead);
	EXPECT_LT(Header.FileBytesRead, std::filesystem::file_size(File));
}

TEST_F(FPackageAssetTests, OrdinaryWriterEmitsPackageSummary)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/PackageSummary", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));

	const auto File =
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "PackageSummary.dasset";
	Durin::FByteBuffer Bytes;
	auto BytesRead = Durin::FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(BytesRead) << BytesRead.error().GetMessage();
	Bytes = std::move(*BytesRead);
	Durin::ObjectPackage::FPackageFileSummary Summary;
	ASSERT_TRUE(Summary.Read(Bytes, Bytes.size()));
	EXPECT_TRUE(Summary.VerifyHeader(Durin::FByteView(Bytes).first(Summary.ImportOffset)));
	EXPECT_TRUE(Summary.VerifyDirectory(Bytes));
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST_F(FPackageAssetTests, SchemaInspectionDistinguishesUnsupportedPackagesFromCorruption)
{
	using namespace Durin;
	InitializeAssetTests();
	const auto File = Testing::GetTestWorkDirectory() / "unsupported-envelope-probe.dasset";
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/UnsupportedEnvelopeProbe", Path));
	const auto Catalog = FReflectionSchemaCatalog::Capture();
	auto Check = [&](uint32 Version, bool Corrupt = false) {
		FByteBuffer Bytes(ObjectPackage::FPackageFileSummary::SerializedSize);
		Bytes[0] = std::byte{'D'};
		Bytes[1] = std::byte{'A'};
		Bytes[2] = std::byte{'S'};
		Bytes[3] = std::byte{'T'};
		Bytes[4] = static_cast<std::byte>(Version);
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, File));
		auto Handle = IPlatformFile::GetPlatformPhysical().OpenRead(File,
			IPlatformFile::EOpenReadFlags::AllowWrite | IPlatformFile::EOpenReadFlags::AllowDelete);
		ASSERT_TRUE(Handle);
		FPackageSchemaInspection Inspection;
		const auto Result = InspectAssetPackageSchema(**Handle, Path, Catalog, Inspection);
		ASSERT_FALSE(Result);
		EXPECT_TRUE(Result.error().Is(Corrupt ? PackageReadErrors::CorruptFile : PackageReadErrors::UnsupportedVersion));
		EXPECT_EQ(Inspection.Status == EPackageSchemaStatus::Unsupported, !Corrupt);
	};
	Check(ObjectPackage::DastFormatVersion + 1);
	Check(ObjectPackage::DastFormatVersion, true);
}

TEST_F(FPackageAssetTests, TaggedPackagePreservesReferencesAndMetadataAcrossCookAndLoad)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	FPackagePath TargetPath;
	FPackagePath SourcePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TaggedTarget", TargetPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/TaggedSource", SourcePath));
	DPackageAssetForTest* Target = nullptr;
	DPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	Durin::TStrongObjectPtr<DPackageAssetForTest> TargetOwner(Target);
	auto TargetSave = SavePackageDetailed(Target->GetPackage());
	ASSERT_TRUE(TargetSave) << (TargetSave.Error ? TargetSave.Error->ToString() : std::string{});
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Source));
	Source->Value = 417;
	Source->DisplayName = FName("Editor metadata");
	Source->ExternalReference = Target;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));

	const FPackageCatalogEntry SourceData = FindPackageExact(SourcePath);
	ASSERT_TRUE(SourceData);
	Durin::FByteBuffer Main;
	auto SourceRead = FFileHelper::LoadFileToArray(SourceData->PhysicalPath);
	ASSERT_TRUE(SourceRead) << SourceRead.error().GetMessage();
	Main = std::move(*SourceRead);
	Durin::FByteBuffer Bulk;
	std::filesystem::path BulkPath(SourceData->PhysicalPath);
	BulkPath.replace_extension(".dbulk");
	if (std::filesystem::is_regular_file(BulkPath))
	{
		auto BulkRead = FFileHelper::LoadFileToArray(BulkPath);
		ASSERT_TRUE(BulkRead) << BulkRead.error().GetMessage();
		Bulk = std::move(*BulkRead);
	}
	const auto Header = ReadValidatedAssetPackageHeader(SourceData->PhysicalPath, SourcePath);
	ASSERT_TRUE(Header);
	EXPECT_EQ(Header->FormatVersion, ObjectPackage::DastFormatVersion);
	EXPECT_EQ(Header->ObjectCount, 2);
	EXPECT_EQ(Header->Dependencies, std::vector{TargetPath});
	EXPECT_GT(Header->BytesRead, 0u);
	const auto Snapshot = ReadAssetPackageReferences(SourceData->PhysicalPath, SourcePath);
	ASSERT_TRUE(Snapshot);
	EXPECT_EQ(Snapshot->Fingerprint.ReaderVersion, ObjectPackage::DastFormatVersion);
	const auto& References = Snapshot->Edges;
	ASSERT_EQ(References.size(), 1);
	EXPECT_EQ(References.front().SourceFingerprint.ContentHash, FXxHash128::HashBuffer(Main));
	EXPECT_EQ(std::ranges::count(References, MakeFormerMainObjectPath(TargetPath),
		&FAssetReferenceEdge::TargetPath), 1);
	const FReflectionSchemaCatalog Catalog = FReflectionSchemaCatalog::Capture();
	FPackageSchemaInspection SchemaInspection;
	FMemoryAssetPackageByteSource SchemaSource(Main);
	ASSERT_TRUE(TaggedPackage::InspectSchema(
		SchemaSource, SourcePath, Catalog, SchemaInspection, nullptr, false, {}));
	EXPECT_EQ(SchemaInspection.FormatVersion, ObjectPackage::DastFormatVersion);
	EXPECT_FALSE(TaggedPackage::InspectSchema(SchemaSource, SourcePath, Catalog, SchemaInspection,
		nullptr, false, [] { return true; }));

	FAssetPackageEncodedClosure DirectWrite;
	ASSERT_TRUE(EncodeTestPackage(Source->GetPackage(), DirectWrite));
	EXPECT_EQ(DirectWrite.PackageBytes, Main);
	EXPECT_EQ(DirectWrite.BulkBytes, Bulk);
	ASSERT_EQ(Header->TopLevelAssets.size(), 1u);
	ASSERT_NE(Header->TopLevelAssets.front().FindTag("TestDisplayName"), nullptr);
#if DURIN_WITH_EDITOR
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(Source->GetPackage()));
	std::vector<FCookSavePlan> Plans;
	ASSERT_TRUE(Cook.TakeSavePlans(Plans));
	ASSERT_EQ(Plans.size(), 1u);
	const auto& Capture = std::get<FCookCapturedPackage>(Plans.front().GetSource());
	ObjectPackage::FLinkerTables CookedTables;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Capture.PackageBytes, Capture.BulkBytes, SourcePath, CookedTables));
	ASSERT_EQ(CookedTables.Metadata.TopLevelAssets.size(), 1u);
	EXPECT_TRUE(CookedTables.Metadata.TopLevelAssets.front().TagsAndValues.empty());
	EXPECT_EQ(Plans.front().GetPackagePath(), SourcePath);
#endif
	EXPECT_EQ(FFileHelper::LoadFileToArray(SourceData->PhysicalPath).value(), Main);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(SourcePath));
	auto* Loaded = LoadPackage(SourcePath);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_FALSE(Loaded->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_FALSE(Loaded->HasAnyInternalFlags(EObjectInternalFlags::RootSet));
	auto* LoadedAsset = static_cast<DPackageAssetForTest*>(
		Loaded->FindTopLevelAsset(SourcePath.GetPackageName()));
	ASSERT_NE(LoadedAsset, nullptr);
	EXPECT_EQ(LoadedAsset->Value, 417);
	EXPECT_EQ(LoadedAsset->ExternalReference, Target);
	TargetOwner.Reset();
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{SourcePath, TargetPath}));
}

TEST_F(FPackageAssetTests, PreparedGraphsRejectIgnoredConstructorAndSerializerLiveReads)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	struct FResetProbes
	{
		~FResetProbes() { GPackageConstructorLoadProbe = {}; GAuthoredLoadProbe = {}; }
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
	auto Storage = FPreparedPackageResource::Read(SourcePath, FindPackageExact(SourcePath)->PhysicalPath, 1024 * 1024);
	ASSERT_TRUE(Storage);
	FPackageGraphSource Input{SourcePath, std::move(*Storage)};
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DPackageAssetForTest::StaticClass(), DObject::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	ASSERT_TRUE(Testing::EnsurePackageNotResident(SourcePath));
	const FSoftObjectPath TargetObjectPath = MakeFormerMainObjectPath(TargetPath);
	constexpr uint32 OperationCount = 5;
	for (const bool bDuringConstruction : {true, false})
	{
		for (uint32 Operation = 0; Operation < OperationCount; ++Operation)
		{
			TSoftObjectPtr<DPackageAssetForTest> Soft(TargetObjectPath);
			ASSERT_EQ(Soft.Get(), Target);
			if (Operation == 0) TargetOwner.Reset();
			ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(TargetPath));
			uint32 ProbeCalls = 0;
			auto Probe = [&] {
				++ProbeCalls;
				DPackage* Package = nullptr;
				if (Operation == 0 || Operation == 4)
				{
					std::optional<UnifiedError::FError> Error;
					auto Attempt = [&] { Package = LoadPackage(TargetPath, &Error); };
					if (Operation == 0) Attempt();
					else std::thread(Attempt).join();
					ASSERT_TRUE(Error);
					EXPECT_TRUE(Error->Is(AssetLoadErrors::InUse));
				}
				else if (Operation == 1)
				{
					std::optional<UnifiedError::FError> Error;
					EXPECT_EQ(LoadObject<DPackageAssetForTest>(TargetObjectPath, &Error), nullptr);
					ASSERT_TRUE(Error);
					EXPECT_TRUE(Error->Is(AssetLoadErrors::InUse));
				}
				else if (Operation == 2)
					EXPECT_EQ(Soft.Get(), nullptr);
				else
					EXPECT_EQ(Soft.LoadSynchronous(), nullptr);
				EXPECT_EQ(Package, nullptr);
			};
			if (bDuringConstruction) GPackageConstructorLoadProbe = Probe;
			else GAuthoredLoadProbe = [&](DObject&, FArchive&) { Probe(); };
			const auto Result = PreparePackageGraphs(std::span{&Input, 1}, Options, Graphs);
			GPackageConstructorLoadProbe = {};
			GAuthoredLoadProbe = {};
			if (Operation == 4)
			{
				// A foreign thread cannot load live objects or invalidate this scope.
				EXPECT_TRUE(Result) << FormatPackageGraphPrepareError(Result);
				EXPECT_EQ(Graphs.size(), 1u);
				Graphs.clear();
			}
			else
			{
				EXPECT_EQ(Result.Reason, EPackageGraphPrepareReason::LiveOperationRejected)
					<< FormatPackageGraphPrepareError(Result);
				EXPECT_TRUE(Graphs.empty());
			}
			EXPECT_EQ(FindPackage(SourcePath.GetView()), nullptr);
			EXPECT_EQ(ProbeCalls, 1u);
			{
				auto LoadedValue = LoadObject<DPackageAssetForTest>(TargetObjectPath, Durin::EObjectLoadFlags::NoWarn);
				Target = LoadedValue;
				ASSERT_TRUE(LoadedValue);
			}
		}
	}
	ASSERT_TRUE(PreparePackageGraphs(std::span{&Input, 1}, Options, Graphs));
	ASSERT_EQ(Graphs.size(), 1u);
	Graphs.clear();
	ASSERT_TRUE(Testing::RemoveAssetPackagesForTests(std::array{SourcePath, TargetPath}));
}

TEST_F(FPackageAssetTests, LoadsOwnedBulkWithoutGlobalRegistrationOrSourceFiles)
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
	ASSERT_TRUE(SavePackage(Asset->GetPackage(), {.Mode = EPackageSaveMode::Complete}));
	auto Prepared = FPreparedPackageResource::Read(Path, FindPackageExact(Path)->PhysicalPath, 1024 * 1024);
	ASSERT_TRUE(Prepared);
	FPackageGraphSource Input{Path, std::move(*Prepared)};
	FPackageGraphPrepareOptions Options;
	Options.AdmittedClasses = {DBulkPackageAssetForTest::StaticClass()};
	std::vector<FPreparedPackageGraph> Graphs;
	const auto Result = PreparePackageGraphs(std::span{&Input, 1}, Options, Graphs);
	ASSERT_TRUE(Result) << FormatPackageGraphPrepareError(Result);
	Input.Storage = {};
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
	ASSERT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));
	auto* Loaded = Graphs.front().GetPackage();
	ASSERT_NE(Loaded, nullptr);
	EXPECT_TRUE(Loaded->IsGraphPrivate());
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	EXPECT_EQ(std::ranges::count(GDObjectArray.GetAll(EObjectQueryScope::LiveOnly), Loaded), 0);
	EXPECT_FALSE(SavePackage(Loaded));
	FAssetPackageEncodedClosure Recaptured;
	ASSERT_TRUE(EncodeTestPackage(Loaded, Recaptured, EPackageSaveMode::Complete));
	EXPECT_TRUE(std::ranges::equal(Recaptured.PackageBytes, Graphs.front().GetStorage().GetMainBytes()));
	auto* LoadedAsset = static_cast<DBulkPackageAssetForTest*>(Loaded->FindTopLevelAsset(Path.GetPackageName()));
	ASSERT_NE(LoadedAsset, nullptr);
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));
	const auto Read = LoadedAsset->Payload.GetPayload().GetResult();
	ASSERT_TRUE(Read) << Durin::FormatPackageResourceReadError(Read);
	EXPECT_TRUE(std::ranges::equal(Read->GetBytes(), Payload));
	Graphs.clear();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_TRUE(std::ranges::equal(Read->GetBytes(), Payload));
}

TEST_F(FPackageAssetTests, PreservesExternalPayloadBytesAndPlacement)
{
	InitializeAssetTests();
	using namespace Durin;
	using namespace Durin;
	using namespace Durin::AssetPrivate;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ExternalPayload", Path));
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

TEST_F(FAsyncAssetLoadTests, RemovedBulkFieldStillParticipatesInPlacementValidation)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/RemovedBulk", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Asset->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{1})));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Tables) {
		auto& Field = Tables.Exports.front().Properties.front();
		Field.FieldName = "RemovedPayload";
		Field.Value.BulkAlignment = 8; // Legal DAST, unsupported by Engine loose storage.
	}));
	std::optional<UnifiedError::FError> Failure;
	EXPECT_EQ(LoadPackage(Path, &Failure), nullptr);
	ASSERT_TRUE(Failure);
	EXPECT_TRUE(Failure->Is(PackageReadErrors::CorruptFile));
	EXPECT_NE(Failure->ToString().find("External package bulk field"), std::string::npos);
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));
}

TEST_F(FPackageAssetTests, StorageInventoryMatchesInlineAndAlignedResourceBackedFields)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/StorageInventory", Path));
	DBulkPackageAssetForTest* First = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, First));
	auto* Second = NewObject<DBulkPackageAssetForTest>(First->GetPackage(), "Second", EObjectFlags::Public);
	auto* Third = NewObject<DBulkPackageAssetForTest>(First->GetPackage(), "Third", EObjectFlags::Public);
	const FByteBuffer Small(17, std::byte{0x12});
	const FByteBuffer Large(EditorBulkDataExternalThreshold + 3, std::byte{0x34});
	const FByteBuffer Other(EditorBulkDataExternalThreshold + 7, std::byte{0x56});
	ASSERT_TRUE(First->Payload.UpdatePayload(Small));
	ASSERT_TRUE(Second->Payload.UpdatePayload(Large));
	ASSERT_TRUE(Third->Payload.UpdatePayload(Other));
	ASSERT_TRUE(SavePackage(First->GetPackage()));
	const auto File = FindPackageExact(Path);
	ASSERT_TRUE(File);
	std::vector<FPackageBulkStoragePayload> Storage;
	const auto Header = ReadValidatedAssetPackageHeader(File->PhysicalPath, Path, &Storage);
	ASSERT_TRUE(Header) << Header.error().ToString();
	ASSERT_EQ(Storage.size(), 3u);
	auto Prepared = FPreparedPackageResource::Read(Path, File->PhysicalPath, 2 * 1024 * 1024);
	ASSERT_TRUE(Prepared) << FormatPreparedPackageResourceError(Prepared.error());
	ASSERT_TRUE(Prepared->GetBulkResource());
	EXPECT_EQ(Header->BulkSegmentExtent, Prepared->GetBulkResource()->GetSegmentExtent());
	uint64 End = 0;
	size_t External = 0;
	for (const auto& Item : Storage)
	{
		const auto& D = Item.Descriptor;
		EXPECT_TRUE(D.PayloadId.IsValid());
		EXPECT_EQ(D.LogicalByteCount, D.StoredByteCount);
		if (D.StorageKind == EPackageBulkStorageKind::Inline)
		{
			EXPECT_EQ(D.ContentHash, FXxHash128::HashBuffer(Small));
			EXPECT_EQ(D.StoredByteCount, Small.size());
			EXPECT_TRUE(Item.Buffer.IsEmpty());
			continue;
		}
		++External;
		EXPECT_EQ(D.Alignment, EditorBulkDataExternalAlignment);
		EXPECT_EQ(D.SegmentOffset, (End + D.Alignment - 1) & ~uint64(D.Alignment - 1));
		const auto& Expected = D.StoredByteCount == Large.size() ? Large : Other;
		EXPECT_EQ(D.ContentHash, FXxHash128::HashBuffer(Expected));
		EXPECT_TRUE(std::ranges::equal(Item.Buffer.GetBytes(), Expected));
		auto Bytes = Prepared->GetBulkResource()->ReadRange(D.SegmentOffset, D.StoredByteCount);
		ASSERT_TRUE(Bytes);
		EXPECT_TRUE(std::ranges::equal(*Bytes, Expected));
		End = D.SegmentOffset + D.StoredByteCount;
	}
	EXPECT_EQ(External, 2u);
	EXPECT_EQ(End, Header->BulkSegmentExtent);
}

TEST_F(FAsyncAssetLoadTests, FailedLoadsRetireBulkOnlyForTheFailedGeneration)
{
	using namespace Durin;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LoadBulkBinding", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(NewObject<DPackageAssetForTest>(Asset->GetPackage(), "Sibling", EObjectFlags::Public));
	FByteBuffer Payload(EditorBulkDataExternalThreshold + 1, std::byte{0x6b});
	ASSERT_TRUE(Asset->Payload.UpdatePayload(Payload));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	std::filesystem::path File = FindPackageExact(Path)->PhysicalPath;
	File.replace_extension(".dbulk");
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteView(Payload).first(Payload.size() - 1), File));
	std::optional<UnifiedError::FError> Failure;
	EXPECT_EQ(LoadPackage(Path, &Failure), nullptr);
	ASSERT_TRUE(Failure);
	EXPECT_TRUE(Failure->Is(PackageReadErrors::CorruptFile));
	EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));

	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Payload, File));
	FPackageResourceHandle FailedResource;
	GPackagePostLoadProbe = [&] {
		FailedResource = GetPackageResourceManager().FindPackage(Path.ToString());
		throw std::runtime_error("PostLoad failure after bulk registration");
	};
	EXPECT_FALSE(LoadPackage(Path, &Failure));
	GPackagePostLoadProbe = {};
	ASSERT_TRUE(FailedResource);
	EXPECT_TRUE(FailedResource->IsRetired());
	EXPECT_FALSE(IsGarbageCollectionRequested());
	EXPECT_FALSE(GetPackageResourceManager().FindPackage(Path.ToString()));
	ASSERT_TRUE(LoadPackage(Path));
	TStrongObjectPtr<DPackage> Replacement(FindResidentPackage(Path));
	const auto Current = GetPackageResourceManager().FindPackage(Path.ToString());
	ASSERT_TRUE(Current);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Current->IsRetired());
	EXPECT_EQ(GetPackageResourceManager().FindPackage(Path.ToString()), Current);
}

TEST_F(FPackageAssetTests, HeaderReaderRejectsMalformedAndUnboundedDeclarations)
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

	for (const uint32 Version : {Durin::ObjectPackage::DastFormatVersion - 1, Durin::ObjectPackage::DastFormatVersion + 1})
	{
		auto Unsupported = Valid;
		std::memcpy(Unsupported.data() + sizeof(uint32), &Version, sizeof(Version));
		const auto UnsupportedFile = Root / std::format("HeaderUnsupported{}.dasset", Version);
		WriteTestBytes(UnsupportedFile, Unsupported);
		EXPECT_EQ(
			Durin::ReadAssetPackageHeader(
				UnsupportedFile.generic_string(), Path, Header).Error,
			Durin::EAssetRegistryError::UnsupportedVersion);
		EXPECT_FALSE(Durin::ValidateAssetPackageBytes(Unsupported, Path));
	}

}

TEST_F(FPackageAssetTests, RedirectorsRoundTripAndResolveWithoutLoading)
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
	EXPECT_EQ(Header.FormatVersion, Durin::ObjectPackage::DastFormatVersion);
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
	std::vector<Durin::FPackagePath> Reverse;
	for (const auto& Edge : Durin::CaptureAssetReferenceIndex().FindReferencers(TargetPath))
		if (Edge.Kind == Durin::EAssetReferenceKind::Redirect) Reverse.push_back(Edge.SourcePackage);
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
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(MakeFormerMainObjectPath(AliasPath), &LoadedValueError);
		RedirectedTarget = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(RedirectedTarget, nullptr);

	EXPECT_EQ(RedirectedTarget->GetPackage()->GetPackagePath(), TargetPath.ToString());
	EXPECT_EQ(Durin::FindResidentPackage(AliasPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(TargetPath), RedirectedTarget->GetPackage());
	Redirector = nullptr;
	{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = Durin::LoadObject<Durin::DAssetRedirector>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AliasPath), &LoadedValueError);
			Redirector = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(Durin::AssetLoadErrors::TypeMismatch));
			const auto& Contexts = LoadedValueError->GetContexts();
			ASSERT_EQ(Contexts.size(), 2u);
			EXPECT_EQ(Contexts[0].Key, "redirect path");
			EXPECT_EQ(Contexts[0].Value, MakeFormerMainObjectPath(TargetPath).ToString());
			EXPECT_EQ(Contexts[1].Key, "requested object");
			EXPECT_EQ(Contexts[1].Value, MakeFormerMainObjectPath(AliasPath).ToString());
		}
	EXPECT_EQ(Redirector, nullptr);

	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(
		std::array{NormalizedAliasPath, AliasPath, TargetPath}
	));
}

TEST_F(FPackageAssetTests, HistoricalForcedNativeValueLoadsWithoutCreatingReflectedIntent)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ForcedNative", Path));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->NativeValue = 512;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	const auto File = Testing::GetTestWorkDirectory() / "Assets" / "ForcedNative.dasset";
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(Testing::ReadTestLinker(File, Path, Linker));
	ASSERT_EQ(Linker.Exports.size(), 1u);
	auto& Fields = Linker.Exports.front().Properties;
	auto It = std::ranges::find(Fields, "NativeValue", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(It, Fields.end());
	EXPECT_EQ(It->Provenance, ObjectPackage::EPropertyProvenance::Explicit);
	It->Provenance = ObjectPackage::EPropertyProvenance::Forced;
	FByteBuffer Main, Bulk;
	ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Main, Bulk));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	WriteTestBytes(File, Main);
	auto* Reloaded = LoadObject<DAuthoredArchiveAssetForTest>(MakeFormerMainObjectPath(Path));
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Reloaded->NativeValue, 512);
	EXPECT_FALSE(FOverridableManager::HasOverriddenProperties(*Reloaded));
}

TEST_F(FPackageAssetTests, AuthoredNativeReferenceUsesAdmittedImportAndFailsWhenMissing)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, TargetPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NativeImporter", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NativeImport", TargetPath));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	Source->HardReference = Target;
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	RestartAssetRuntimeForTests();
	auto* Loaded = LoadObject<DAuthoredArchiveAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Loaded, nullptr);
	ASSERT_NE(Loaded->HardReference.Get(), nullptr);
	EXPECT_EQ(Loaded->HardReference.Get()->GetPackage(), FindResidentPackage(TargetPath));
	RestartAssetRuntimeForTests();
	ASSERT_TRUE(std::filesystem::remove(FindPackageExact(TargetPath)->PhysicalPath));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadPackage(Path, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetLoadErrors::MissingDependency)) << Error->ToString();
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
}

TEST_F(FPackageAssetTests, AuthoredArchiveFreezesNativeFieldsReferencesAndFailures)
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
	EXPECT_FALSE(GAuthoredArchiveFormatVersions.empty());
	EXPECT_TRUE(std::ranges::all_of(GAuthoredArchiveFormatVersions, [](uint32 Version) {
		return Version == Durin::ObjectPackage::DastFormatVersion;
	}));

	const auto File = Durin::Testing::GetTestWorkDirectory()
		/ "Assets" / "AuthoredArchive.dasset";
	WriteTestBytes(File, FirstBytes);
	const uint64 ConstructCountBeforeTools = GAuthoredConstructCount;
	const size_t SerializeCountBeforeTools = GAuthoredArchivePurposes.size();
	Durin::ObjectPackage::FLinkerTables Tables;
	ASSERT_TRUE(Durin::Testing::ReadTestLinker(File, SourcePath, Tables));
	EXPECT_EQ(Tables.Metadata.HardPackageDependencies, std::vector{TargetPath});
	const auto* NativeField = Durin::Testing::FindTestTag(Tables, "NativeValue");
	ASSERT_NE(NativeField, nullptr);
	EXPECT_EQ(NativeField->DeclaringType, "Tests::DAuthoredArchiveAssetForTest");
	EXPECT_EQ(NativeField->Type.GetKind(), Durin::ObjectPackage::EValueKind::I32);
	EXPECT_EQ(NativeField->Value.Signed, Source->NativeValue);
	const auto* HardField = Durin::Testing::FindTestTag(Tables, "HardReference");
	ASSERT_NE(HardField, nullptr);
	const Durin::ObjectPackage::FPackageImport* Import = nullptr;
	ASSERT_TRUE(Tables.TryGetImport(HardField->Value.Reference, Import));
	EXPECT_EQ(Import->ObjectPath, MakeFormerMainObjectPath(TargetPath));
	ASSERT_NE(Durin::Testing::FindTestTag(Tables, "SoftReference"), nullptr);
	EXPECT_EQ(GAuthoredConstructCount, ConstructCountBeforeTools);
	EXPECT_EQ(GAuthoredArchivePurposes.size(), SerializeCountBeforeTools);

	auto ExpectAtomicFailure = [&](auto Configure, Durin::UnifiedError::FErrorId ExpectedError) {
		Source->bSkipSuper = false;
		Source->bDuplicateField = false;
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
	ExpectAtomicFailure([&] { Source->bUnsupportedCustomVersion = true; },
		Durin::UnifiedError::FErrorId{"PackageCapture", "UnsupportedVersion"});
}

#if DURIN_WITH_EDITOR
TEST_F(FPackageAssetTests, CookedArchiveDispatchesImmutableTargetProjection)
{
	Durin::FByteBuffer FixtureBulk;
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
	EXPECT_FALSE(Durin::Testing::EncodeCookFixture(Source->GetPackage(), Bytes, FixtureBulk, Options));
	EXPECT_EQ(Bytes, (Durin::FByteBuffer{std::byte{0x7f}}));

	Options.TargetPlatform = Durin::ECookTargetPlatform::Win64;
	Options.TargetProfile = Durin::ECookTargetProfile::Game;
	GCookedSerializeCount = 0;
	const auto CookResult =
		Durin::Testing::EncodeCookFixture(Source->GetPackage(), Bytes, FixtureBulk, Options);
	ASSERT_TRUE(CookResult) << CookResult.Diagnostic;
	EXPECT_GT(GCookedSerializeCount, 0u);
	Durin::ObjectPackage::FLinkerTables VersionLinker;
	ASSERT_TRUE(Durin::ObjectPackage::ReadPackage(Bytes, {}, Path, VersionLinker));
	ASSERT_EQ(VersionLinker.Metadata.CustomVersions.size(), 1u);
	EXPECT_EQ(VersionLinker.Metadata.CustomVersions.front().Version, 3);
	EXPECT_EQ(Source->NativeValue, 37);
	EXPECT_EQ(Source->CookedBulk.GetState(), Durin::EBulkDataState::Detached);

	const auto File = Durin::Testing::GetTestWorkDirectory()
		/ "Assets" / "CookedArchiveProjection.dasset";
	WriteTestBytes(File, Bytes);
	EXPECT_EQ(Durin::Testing::FindTestTag(VersionLinker, "NativeValue"), nullptr);
	const auto* CookedField = Durin::Testing::FindTestTag(VersionLinker, "CookedValue");
	ASSERT_NE(CookedField, nullptr);
	EXPECT_TRUE(VersionLinker.Metadata.Summary.bCooked);
	EXPECT_TRUE(CookedField->bNative);
	EXPECT_EQ(CookedField->Value.Signed, 74);
	EXPECT_NE(Durin::Testing::FindTestTag(VersionLinker, "CookedBulk"), nullptr);
	EXPECT_EQ(Source->NativeValue, 37);
	EXPECT_EQ(Source->CookedBulk.GetState(), Durin::EBulkDataState::Detached);
}

TEST_F(FPackageAssetTests, CookedBulkCanForceInlineAboveTheExternalThreshold)
{
	Durin::FByteBuffer FixtureBulk;
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ForceInline", Path));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	const FByteBuffer Payload(EditorBulkDataExternalThreshold + 1, std::byte{0x5a});
	auto Detached = FBulkData::TryCreateDetached(Payload);
	ASSERT_TRUE(Detached);
	Source->CookedBulk = std::move(*Detached);
	Source->CookedStoragePolicy = EArchiveBulkDataStoragePolicy::ForceInline;
	FByteBuffer Bytes;
	const auto Saved = Durin::Testing::EncodeCookFixture(Source->GetPackage(), Bytes, FixtureBulk,
		{.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game});
	ASSERT_TRUE(Saved) << Saved.Diagnostic;
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	const auto* Tag = Testing::FindTestTag(Linker, "CookedBulk");
	ASSERT_NE(Tag, nullptr);
	EXPECT_EQ(Tag->Value.BulkStorage, ObjectPackage::EBulkStorageKind::Inline);
	EXPECT_EQ(Tag->Value.Bytes, Payload);
}

namespace
{
	auto MakeCookSourceMounts(const std::filesystem::path& CookRoot)
	{
		std::filesystem::create_directories(CookRoot / "Content/Game");
		return std::array{Durin::FMountPoint{
			.VirtualRoot = "/Game/",
			.Owner = Durin::EMountOwner::Test,
			.Root = CookRoot.parent_path() / (CookRoot.filename().string() + "Source"),
			.ContentPath = ".",
			.bAutoScan = false}};
	}

	auto SetDetachedCookedBulk(DAuthoredArchiveAssetForTest& Source, Durin::FByteView Bytes) -> void
	{
		auto Value = Durin::FBulkData::TryCreateDetached(Bytes);
		ASSERT_TRUE(Value);
		Source.CookedBulk = std::move(*Value);
	}
}

TEST_F(FPackageAssetTests, CookedDirectorySchedulesRequiredImportsBeforeValues)
{
	using namespace Durin;
	InitializeAssetTests();
	const auto Root = Testing::CreateTestFixtureDirectory("CookedDirectory");
	std::array<FPackagePath, 12> Paths;
	std::array<DPackageAssetForTest*, Paths.size()> Assets{};
	for (size_t I = 0; I < Paths.size(); ++I)
	{
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TestAssets/Chain{}", I), Paths[I]));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Paths[I], Assets[I]));
		ASSERT_TRUE(SavePackage(Assets[I]->GetPackage()));
	}
	// Chain1 is required by both the root and a later member of the cycle.
	Assets[3]->DefaultChild = Assets[1];
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	for (size_t I = 0; I < Paths.size(); ++I)
	{
		Assets[I]->ExternalReference = Assets[(I + 1) % Paths.size()];
		ASSERT_TRUE(Cook.AddPackage(Assets[I]->GetPackage()));
	}
	ASSERT_TRUE(Testing::PublishCookFixture(Cook, Root));
	ShutdownAssetRuntime();
	CollectGarbage(EObjectFlags::NoFlags);
	const std::array Definitions{FMountPoint{.VirtualRoot = "/TestAssets/", .Root = Root / "Content/TestAssets"}};
	Testing::FScopedMountRegistryFixture RuntimeMounts(Definitions);
	ASSERT_TRUE(RuntimeMounts.IsValid()) << RuntimeMounts.GetError();
	auto Runtime = FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(FAssetRuntimeConfiguration::Cooked(Root, Runtime));
	ASSERT_TRUE(InitializeAssetRuntime(std::move(Runtime)));
	std::optional<UnifiedError::FError> Error;
	const auto File = Root / "Content/TestAssets/Chain1.dasset";
	auto Bytes = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Bytes && !Bytes->empty());
	Bytes->back() ^= std::byte{1};
	WriteTestBytes(File, *Bytes);
	EXPECT_EQ(LoadPackage(Paths.front(), &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(PackageReadErrors::CorruptFile)) << Error->ToString();
	for (const auto& Path : Paths) EXPECT_EQ(FindResidentPackage(Path), nullptr);
	Bytes->back() ^= std::byte{1};
	WriteTestBytes(File, *Bytes);

	// The grandchild must start while the root is still blocked before reading.
	FScopedPreparationGate Scope;
	auto Reads = std::make_shared<std::atomic_uint32_t>(0);
	AssetPrivate::SetPreparationHooksForTests({.BeforeRead = [Gate = Scope.Gate, Paths, Reads](const auto& Path) {
		if (Path == Paths.front()) Gate->Block();
		if (Path == Paths[1]) ++*Reads;
		if (Path == Paths[2]) Gate->Release.Trigger();
	}});
	auto* Loaded = LoadPackage(Paths.front(), &Error);
	ASSERT_TRUE(Loaded) << (Error ? Error->ToString() : "");
	EXPECT_TRUE(Scope.Gate->Entered.IsTriggered());
	EXPECT_FALSE(Scope.Gate->TimedOut.load());
	EXPECT_EQ(Reads->load(), 1u);
	auto* First = Cast<DPackageAssetForTest>(Loaded->FindTopLevelAsset(FName(Paths.front().GetPackageName())));
	auto* Current = First;
	for (size_t I = 0; I < Paths.size(); ++I)
	{
		ASSERT_TRUE(Current);
		EXPECT_EQ(Current->GetPackage()->GetPackagePathIdentity(), Paths[I]);
		if (I == 3) EXPECT_EQ(Current->DefaultChild.Get(), First->ExternalReference.Get());
		Current = Cast<DPackageAssetForTest>(Current->ExternalReference.Get());
	}
	EXPECT_EQ(Current, First);
	ShutdownAssetRuntime();
	CollectGarbage(EObjectFlags::NoFlags);
	ASSERT_TRUE(InitializeAssetRuntime());
}

TEST_F(FPackageAssetTests, CookPublishesHeaderlessRawPlatformDataFields)
{
	std::optional<Durin::UnifiedError::FError> LoadResultError;
	InitializeAssetTests();
	const auto CookRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CookedRawPlatformData");
	const auto MountDefinitions = MakeCookSourceMounts(CookRoot);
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
	ASSERT_NO_FATAL_FAILURE(SetDetachedCookedBulk(*Source, BulkBytes));
	auto* Inline = Durin::NewObject<DAuthoredArchiveAssetForTest>(
		Source->GetPackage(), "InlinePeer", Durin::EObjectFlags::Public);
	ASSERT_NE(Inline, nullptr);
	Inline->CookedStoragePolicy = Durin::EArchiveBulkDataStoragePolicy::ForceInline;
	ASSERT_NO_FATAL_FAILURE(SetDetachedCookedBulk(*Inline, BulkBytes));
	Durin::FCookContext Context(Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Context.AddPackage(Source->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(Context, CookRoot)) << Error;
	EXPECT_EQ(Source->CookedBulk.GetState(), Durin::EBulkDataState::Detached);

	std::filesystem::path PackagePath;
	ASSERT_TRUE(Durin::ResolveCookedPackagePath(
		CookRoot / "Content", Path.GetView(), Durin::EPackageExtension::Asset, PackagePath)) << Error;
	std::filesystem::path SegmentPath = PackagePath;
	SegmentPath.replace_extension(".dbulk");
	Durin::FByteBuffer Segment;
	auto SegmentRead = Durin::FFileHelper::LoadFileToArray(SegmentPath);
	ASSERT_TRUE(SegmentRead) << SegmentRead.error().GetMessage();
	Segment = std::move(*SegmentRead);
	EXPECT_EQ(Segment, BulkBytes);
	ASSERT_GE(Segment.size(), 4u);
	EXPECT_NE(std::string_view(reinterpret_cast<const char*>(Segment.data()), 4), "DAST");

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
	std::vector<Durin::FPackageBulkStoragePayload> Storage;
	ASSERT_TRUE(Durin::ReadValidatedAssetPackageHeader(PackagePath.generic_string(), Path, &Storage));
	ASSERT_EQ(Storage.size(), 2u);
	const auto External = std::ranges::find_if(Storage, [](const auto& Item) {
		return Item.Descriptor.StorageKind == Durin::EPackageBulkStorageKind::External;
	});
	ASSERT_NE(External, Storage.end());
	const auto& PlatformStorage = External->Descriptor;
	EXPECT_EQ(PlatformStorage.LogicalByteCount, BulkBytes.size());
	EXPECT_EQ(PlatformStorage.StoredByteCount, BulkBytes.size());
	const auto Prepared = Durin::FPreparedPackageResource::Read(Path, PackagePath, 2 * 1024 * 1024);
	ASSERT_TRUE(Prepared) << Durin::FormatPreparedPackageResourceError(Prepared.error());

	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
	auto RuntimeMountDefinitions = MountDefinitions;
	RuntimeMountDefinitions.front().Root = CookRoot / "Content/Game";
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
	const auto LoadResult = Durin::LoadObject<DAuthoredArchiveAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadResultError);
	Loaded = LoadResult;
	ASSERT_TRUE(LoadResult) << (*LoadResultError);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->CookedBulk.GetState(), Durin::EBulkDataState::Attached);
	auto* Peer = Durin::Cast<DAuthoredArchiveAssetForTest>(Loaded->GetPackage()->FindTopLevelAsset("InlinePeer"));
	ASSERT_NE(Peer, nullptr);
	EXPECT_EQ(Peer->CookedBulk.GetState(), Durin::EBulkDataState::Detached);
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
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);

	Segment.front() ^= std::byte{1};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(Segment, SegmentPath));
	auto CorruptRuntime = Durin::FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(Durin::FAssetRuntimeConfiguration::Cooked(CookRoot, CorruptRuntime));
	ASSERT_TRUE(Durin::InitializeAssetRuntime(std::move(CorruptRuntime)));
	auto* Dormant = Durin::LoadObject<DAuthoredArchiveAssetForTest>(
		Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Dormant, nullptr);
	EXPECT_EQ(Dormant->CookedBulk.GetState(), Durin::EBulkDataState::Attached);
	const auto CorruptRead = Dormant->CookedBulk.ReloadAsync().GetResult();
	ASSERT_FALSE(CorruptRead);
	EXPECT_EQ(CorruptRead.error().Status, Durin::EPackageResourceReadStatus::SegmentDigestMismatch);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));

	// Explicit admission must still audit the entire closure.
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
		auto LoadedValue = Durin::LoadObject<DAuthoredArchiveAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(Durin::AssetLoadErrors::NotFound));
	}
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(Durin::GetPackageResourceManager().FindPackage(Path.ToString()), nullptr);
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
}

TEST_F(FPackageAssetTests, CookedInlineOnlyProjectionLoadsWithoutBulkCompanion)
{
	std::optional<Durin::UnifiedError::FError> LoadResultError;
	InitializeAssetTests();
	const auto CookRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CookedInlineOnlyProjection");
	const auto MountDefinitions = MakeCookSourceMounts(CookRoot);
	Durin::Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/MetadataOnly", Path));
	DAuthoredArchiveAssetForTest* Source = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Source));
	Source->NativeValue = 41;
	const std::array InlineBytes{std::byte{2}, std::byte{4}, std::byte{6}};
	std::string Error;
	ASSERT_NO_FATAL_FAILURE(SetDetachedCookedBulk(*Source, InlineBytes));
	Durin::FCookContext Context(Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Context.AddPackage(Source->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(Context, CookRoot)) << Error;

	std::filesystem::path PackagePath;
	ASSERT_TRUE(Durin::ResolveCookedPackagePath(
		CookRoot / "Content", Path.GetView(), Durin::EPackageExtension::Asset, PackagePath)) << Error;
	std::filesystem::path SegmentPath = PackagePath;
	SegmentPath.replace_extension(".dbulk");
	EXPECT_FALSE(std::filesystem::exists(SegmentPath));
	Durin::FByteBuffer ManifestBytes;
	auto ManifestBytesRead = Durin::FFileHelper::LoadFileToArray(CookRoot / "CookManifest.bin");
	ASSERT_TRUE(ManifestBytesRead) << ManifestBytesRead.error().GetMessage();
	ManifestBytes = std::move(*ManifestBytesRead);
	Durin::FCookManifest Manifest;
	ASSERT_TRUE(Durin::DecodeCookManifest(ManifestBytes, Manifest)) << Error;
	ASSERT_EQ(Manifest.Entries.size(), 2u);
	EXPECT_EQ(Manifest.Entries.front().Kind, Durin::ECookManifestEntryKind::RegistryIndex);
	EXPECT_EQ(Manifest.Entries.back().Kind, Durin::ECookManifestEntryKind::CookedPackage);

	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
	auto RuntimeMountDefinitions = MountDefinitions;
	RuntimeMountDefinitions.front().Root = CookRoot / "Content/Game";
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
	const auto LoadResult = Durin::LoadObject<DAuthoredArchiveAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadResultError);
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
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
}
#endif

TEST_F(FPackageAssetTests, PerSaveOverridesOwnValuesOmitFieldsAndPreserveLiveState)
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
	Durin::ObjectPackage::FLinkerTables Tables;
	ASSERT_TRUE(Durin::Testing::ReadTestLinker(File, Path, Tables));
	ASSERT_EQ(Tables.Exports.size(), 1u);
	EXPECT_EQ(Tables.Metadata.HardPackageDependencies, std::vector{ForeignPath});
	const auto* ValueField = Durin::Testing::FindTestTag(Tables, "Value");
	ASSERT_NE(ValueField, nullptr);
	EXPECT_EQ(ValueField->Value.Signed, Replacement);
	EXPECT_EQ(Durin::Testing::FindTestTag(Tables, "Label"), nullptr);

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
	const auto* Fixed = SoftOwner->GetClass()->FindPropertyByName("Fixed");
	ASSERT_NE(Fixed, nullptr);
	const auto Partial = SoftOverrides->AddPropertyValue(*SoftOwner, *Fixed, ReplacementSoft);
	ASSERT_FALSE(Partial);
	EXPECT_EQ(Partial.error().Code, Durin::ESaveOverrideError::StorageMismatch);
	EXPECT_TRUE(SoftOverrides->IsEmpty());
	auto* WeakProperty = SoftOwner->GetClass()->FindPropertyByName("Weak");
	ASSERT_TRUE(WeakProperty);
	EXPECT_FALSE(SoftOverrides->AddPropertyValue(*SoftOwner, *WeakProperty, Durin::TWeakObjectPtr<DPackageAssetForTest>(Foreign)));
	ASSERT_TRUE(SoftOverrides->AddPropertyValue(*SoftOwner, *WeakProperty, DSoftPackageAssetForTest::FWeak(Foreign)));
	ASSERT_TRUE((OverrideResult = SoftOverrides->AddPropertyValue(
		*SoftOwner, *DirectProperty, ReplacementSoft))) << Durin::ToString(OverrideResult.error());
	Durin::FAssetPackageSerializationOptions SoftOptions;
	SoftOptions.SaveOverrides = std::move(SoftOverrides);
	Durin::FByteBuffer SoftBytes;
	ASSERT_TRUE(Durin::SerializeAssetPackageBytes(
		SoftOwner->GetPackage(), SoftBytes, SoftOptions));
	EXPECT_TRUE(SoftOwner->Direct.IsNull());
	EXPECT_FALSE(SoftOwner->Weak.Get());
	Durin::ObjectPackage::FLinkerTables OverrideLinker;
	ASSERT_TRUE(Durin::ObjectPackage::ReadPackage(SoftBytes, {}, SoftOwnerPath, OverrideLinker));
	EXPECT_TRUE(OverrideLinker.Imports.empty());
	EXPECT_TRUE(OverrideLinker.Metadata.HardPackageDependencies.empty());
	const auto* WeakTag = Durin::Testing::FindTestTag(OverrideLinker, "Weak");
	ASSERT_TRUE(WeakTag);
	EXPECT_TRUE(WeakTag->Value.Reference.IsNull());
	const Durin::FByteView ForeignPathBytes =
		std::as_bytes(std::span{ForeignPath.GetView().data(), ForeignPath.GetView().size()});
	EXPECT_NE(std::search(SoftBytes.begin(), SoftBytes.end(),
		ForeignPathBytes.begin(), ForeignPathBytes.end()), SoftBytes.end());
}

TEST_F(FPackageAssetTests, SavesLoadsContainersReferencesAndRegistryMetadata)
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

	auto* Loaded = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path));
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
	auto* Cached = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path));
	EXPECT_EQ(Cached, Loaded);

	Owner.Reset();
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST_F(FPackageAssetTests, PackageAndExactObjectLoadsSelectMultipleTopLevelAssets)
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
		Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), &OwnerLoadResultError);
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
		auto LoadedValue = Durin::LoadPackage(PackagePath, &LoadedValueError);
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
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(SecondaryObjectPath, Durin::EObjectLoadFlags::NoWarn);
		LoadedSecondary = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(LoadedSecondary, nullptr);
	EXPECT_EQ(LoadedSecondary->Value, 29);
	EXPECT_EQ(LoadedSecondary->GetFName(), Durin::FName("Secondary"));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(PackagePath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{OwnerPath, PackagePath}));
}

TEST_F(FPackageAssetTests, EditorOnlyInnerObjectPersistsInspectsAndPrunesForCook)
{
	Durin::FByteBuffer FixtureBulk;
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
	Durin::ObjectPackage::FLinkerTables Authored;
	ASSERT_TRUE(Durin::Testing::ReadTestLinker(Data->PhysicalPath, Data->PackagePath, Authored));
	EXPECT_EQ(GImportMetadataConstructionCount, ConstructionCountBeforeInspection);
	ASSERT_EQ(Authored.Exports.size(), 2u);
	const auto* ReferenceField = Durin::Testing::FindTestTag(Authored, "AssetImportData");
	ASSERT_NE(ReferenceField, nullptr);
	const Durin::ObjectPackage::FPackageExport* Inner = nullptr;
	ASSERT_TRUE(Authored.TryGetExport(ReferenceField->Value.Reference, Inner));
	ASSERT_TRUE(Inner->Outer.IsExport());
	EXPECT_EQ(Inner->Outer.GetTableIndex(), 0u);
	EXPECT_EQ(Inner->ClassName, "Tests::DReplayImportMetadataForTest");
	std::string InnerPath;
	ASSERT_TRUE(Authored.TryResolvePath(ReferenceField->Value.Reference, InnerPath));
	EXPECT_EQ(InnerPath, "EditorOnlyInnerObject/AssetImportData");
	const auto* SourceTag = Durin::Testing::FindTestTag(Inner->Properties, "SourcePath");
	ASSERT_NE(SourceTag, nullptr);
	EXPECT_EQ(SourceTag->Value.Text, ImportData->SourcePath);

	LoadedOwnerRoot.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	DImportMetadataOwnerForTest* LoadedOwner = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<DImportMetadataOwnerForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		LoadedOwner = LoadedValue;
		LoadedOwnerRoot.Reset(LoadedOwner);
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

#if DURIN_WITH_EDITOR
	Durin::FCookPackagePreparationOptions CookOptions;
	CookOptions.TargetPlatform = Durin::ECookTargetPlatform::Win64;
	CookOptions.TargetProfile = Durin::ECookTargetProfile::Game;
	Durin::FByteBuffer CookedBytes;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(LoadedOwner->GetPackage(), CookedBytes, FixtureBulk, CookOptions));
	const auto CookedFile = std::filesystem::path(Data->PhysicalPath);
	WriteTestBytes(CookedFile, CookedBytes);
	Durin::ObjectPackage::FLinkerTables Cooked;
	ASSERT_TRUE(Durin::Testing::ReadTestLinker(CookedFile, Data->PackagePath, Cooked));
	ASSERT_EQ(Cooked.Exports.size(), 1u);
	EXPECT_EQ(Durin::Testing::FindTestTag(Cooked, "AssetImportData"), nullptr);
	EXPECT_NE(Durin::Testing::FindTestTag(Cooked, "RuntimeValue"), nullptr);
	const auto ContainsText = [&](std::string_view Text) {
		const auto Bytes = std::as_bytes(std::span{Text.data(), Text.size()});
		return std::search(CookedBytes.begin(), CookedBytes.end(),
			Bytes.begin(), Bytes.end()) != CookedBytes.end();
	};
	EXPECT_FALSE(ContainsText("DReplayImportMetadataForTest"));
	EXPECT_FALSE(ContainsText("Tests.EditorOnlyTranslator"));
	EXPECT_FALSE(ContainsText("/TestSources/EditorOnlyInnerObject.png"));
	EXPECT_FALSE(ContainsText("SchemaVersion"));
#endif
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

TEST_F(FPackageAssetTests, LoadedGraphValidationSeesChildValuesAndRejectsBeforePostLoad)
{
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
		auto LoadedValue = LoadObject<DImportMetadataOwnerForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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
	const auto Result = LoadObject<DImportMetadataOwnerForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
	Owner = Result;
	EXPECT_FALSE(Result);

	EXPECT_EQ(Owner, nullptr);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	EXPECT_EQ(DImportMetadataOwnerForTest::GraphPostLoadCount, 0u);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST_F(FPackageAssetTests, PreparedBatchPreloadRoutesCyclesWithoutLivePublication)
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
	uint32 Reads = 0;
	const auto PostLoads = GPackageAssetPostLoadCount;
	GAuthoredLoadProbe = [&](DObject& Object, FArchive& Ar) {
		++Reads;
		EXPECT_TRUE(Object.GetPackage()->IsGraphPrivate());
		auto* Peer = static_cast<DPackageAssetForTest&>(Object).ExternalReference.Get();
		ASSERT_NE(Peer, nullptr);
		Ar.Preload(Peer);
		Ar.Preload(Peer);
	};
	ASSERT_TRUE(PreparePackageGraphs(Sources, Options, Graphs));
	EXPECT_EQ(Reads, 2u);
	ASSERT_EQ(Graphs.size(), 2u);
	EXPECT_EQ(GPackageAssetPostLoadCount, PostLoads);
	EXPECT_EQ(FindResidentPackage(Sources[0].PackagePath), Live[0]->GetPackage());
	EXPECT_EQ(Live[0]->Value, 100);
}

TEST_F(FPackageAssetTests, PreparedGraphValidationWaitsForBatchValuesAndPreservesOutputOnFailure)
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

TEST_F(FPackageAssetTests, PolymorphicEditorGraphDuplicatesAppliesAndStripsDescendants)
{
	Durin::FByteBuffer FixtureBulk;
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
		auto LoadedValue = LoadObject<DImportMetadataOwnerForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Owner = LoadedValue;
		LoadedOwnerRoot.Reset(Owner);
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

#if DURIN_WITH_EDITOR
	FCookPackagePreparationOptions Options;
	Options.TargetPlatform = ECookTargetPlatform::Win64;
	Options.TargetProfile = ECookTargetProfile::Game;
	FByteBuffer Bytes;
	ASSERT_TRUE(Durin::Testing::EncodeCookFixture(Owner->GetPackage(), Bytes, FixtureBulk, Options));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	ASSERT_EQ(Linker.Exports.size(), 1u);
	EXPECT_TRUE(std::ranges::none_of(Linker.Exports.front().Properties, [&](const auto& Property) {
		return Property.FieldName == "Graph";
	}));
#endif
	LoadedOwnerRoot.Reset();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, DetachedEditorGraphChildIsExcludedBeforeCollectionAndRestorable)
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
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, CoreRegisteredPackageIsResidentWithoutAssetLayerAdoption)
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

TEST_F(FPackageAssetTests, SoftObjectGetAndLoadSynchronousPreserveAuthoredPath)
{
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
		Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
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
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), Durin::EObjectLoadFlags::NoWarn);
		Owner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Owner, nullptr);
	EXPECT_EQ(Owner->Direct.ToSoftObjectPath().GetPackagePath(), AliasPath);
	EXPECT_FALSE(Owner->Direct.IsValid());
	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(OwnerPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{AliasPath, Path}));
}

TEST_F(FPackageAssetTests, ResidentUnloadRequiresExplicitUnsavedDiscard)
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
		auto LoadedValue = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(PublishedPath), Durin::EObjectLoadFlags::NoWarn);
		Published = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Published, nullptr);
	EXPECT_EQ(Published->Value, 17);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(PublishedPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(PublishedPath));
}

TEST_F(FPackageAssetTests, SoftObjectNullAndMissingPathsReturnNullWithoutChangingIdentity)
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

TEST_F(FPackageAssetTests, SoftArchiveUsesBoundedPathOnlyPayloadsTransactionally)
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
	Durin::FObjectMemoryWriter Writer(Bytes);
	Durin::SerializeReflectedPropertyValue(Writer, *Property, Owner);
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
	ASSERT_EQ(Bytes.front(), std::byte{1});
	Owner->Direct = MakeFormerMainObjectPath(SentinelPath);
	Durin::FObjectMemoryReader Reader(Bytes);
	Durin::SerializeReflectedPropertyValue(Reader, *Property, Owner);
	ASSERT_FALSE(Reader.IsError()) << Reader.GetError();
	EXPECT_EQ(Owner->Direct.ToSoftObjectPath().GetPackagePath(), TargetPath);
	EXPECT_FALSE(Owner->Direct.IsValid());

	Durin::FByteBuffer OversizedBytes;
	Durin::FObjectMemoryWriter OversizedWriter(OversizedBytes);
	uint8 ReferenceKind = 1;
	uint64 OversizedPathSize = 1024 * 1024 + 1;
	OversizedWriter << ReferenceKind << OversizedPathSize;
	Owner->Direct = MakeFormerMainObjectPath(SentinelPath);
	Durin::FObjectMemoryReader OversizedReader(OversizedBytes);
	Durin::SerializeReflectedPropertyValue(OversizedReader, *Property, Owner);
	ASSERT_TRUE(OversizedReader.IsError());
	EXPECT_NE(OversizedReader.GetError().find("1 MiB"), std::string_view::npos);
	EXPECT_EQ(Owner->Direct.ToSoftObjectPath().GetPackagePath(), SentinelPath);
	OversizedReader.SetError("must remain sticky");
	EXPECT_NE(OversizedReader.GetError().find("1 MiB"), std::string_view::npos);

	Durin::FByteBuffer NullBytes{std::byte{0}};
	Durin::FObjectMemoryReader NullReader(NullBytes);
	Durin::SerializeReflectedPropertyValue(NullReader, *Property, Owner);
	ASSERT_FALSE(NullReader.IsError());
	EXPECT_TRUE(Owner->Direct.IsNull());
}

namespace
{
	auto CheckLinkerReferences(const Durin::FPackagePath& Path, Durin::ObjectPackage::FLinkerTables& Linker,
		std::vector<Durin::FAssetReferenceEdge>& Edges) -> void
	{
		using namespace Durin;
		const auto File = FindPackageExact(Path);
		ASSERT_TRUE(File);
		const auto Main = FFileHelper::LoadFileToArray(File->PhysicalPath);
		ASSERT_TRUE(Main);
		ASSERT_TRUE(ObjectPackage::ReadPackage(*Main, {}, Path, Linker));
		const auto External = ReadAssetPackageReferences(File->PhysicalPath, Path);
		ASSERT_TRUE(External);
		EXPECT_EQ(External->Fingerprint.ContentHash, FXxHash128::HashBuffer(*Main));
		const auto Inventory = ReadAssetPackageInventory(File->PhysicalPath, Path);
		ASSERT_TRUE(Inventory);
		ASSERT_FALSE(Inventory->ReferenceError);
		EXPECT_EQ(Inventory->References, External->Edges);
		ASSERT_TRUE(AssetPrivate::TaggedPackage::ExtractReferences(Linker, External->Fingerprint, Edges, true));
	}
}

TEST_F(FPackageAssetTests, WeakImportsDependOnSaveContextAndExactObjectIdentity)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath SourcePath, TargetPath, WorldPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ExternalSource", SourcePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ExternalTarget", TargetPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LogicalWorld", WorldPath));
	DSoftPackageAssetForTest* Source = nullptr;
	DPackageAssetForTest* Target = nullptr;
	DObject* World = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Source));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(WorldPath, World));
	ASSERT_TRUE(SavePackage(World->GetPackage()));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	Source->Weak = Target;
	auto Check = [&](const ObjectPackage::FLinkerTables& Tables, bool bImported) {
		const auto* Weak = Testing::FindTestTag(Tables, "Weak");
		ASSERT_TRUE(Weak);
		EXPECT_EQ(Weak->Value.Reference.IsImport(), bImported);
		EXPECT_EQ(Weak->Value.Reference.IsNull(), !bImported);
		EXPECT_TRUE(Tables.Metadata.SoftPackageDependencies.empty());
		EXPECT_EQ(Tables.Imports.size(), bImported ? 1u : 0u);
		EXPECT_EQ(Tables.Metadata.HardPackageDependencies,
			bImported ? std::vector{TargetPath} : std::vector<FPackagePath>{});
	};
	auto Encode = [&](std::shared_ptr<const FExternalPackageRoots> Roots, bool bImported) {
		FByteBuffer Bytes;
		ASSERT_TRUE(SerializeAssetPackageBytes(Source->GetPackage(), Bytes, {.ExternalPackageRoots = Roots}));
		ObjectPackage::FLinkerTables Tables;
		ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, SourcePath, Tables));
		Check(Tables, bImported);
		EXPECT_EQ(Source->Weak.Get(), Target);
	};
	ASSERT_NO_FATAL_FAILURE(Encode(nullptr, false));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	EXPECT_TRUE(CaptureAssetReferenceIndex().FindReferencers(TargetPath).empty());
	EXPECT_EQ(Source->Weak.Get(), Target);
	auto Roots = std::make_shared<FExternalPackageRoots>();
	Roots->emplace(FObjectKey(Source), FObjectKey(World));
	ASSERT_NO_FATAL_FAILURE(Encode(Roots, false));
	Roots->emplace(FObjectKey(Target), FObjectKey(World));
	ASSERT_NO_FATAL_FAILURE(Encode(Roots, true));
#if DURIN_WITH_EDITOR
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(Source->GetPackage()));
	std::vector<FCookSavePlan> Plans;
	ASSERT_TRUE(Cook.TakeSavePlans(Plans));
	ASSERT_EQ(Plans.size(), 1u);
	const auto& Capture = std::get<FCookCapturedPackage>(Plans.front().GetSource());
	ObjectPackage::FLinkerTables Cooked;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Capture.PackageBytes, Capture.BulkBytes, SourcePath, Cooked));
	ASSERT_NO_FATAL_FAILURE(Check(Cooked, true));
#endif
	// A hard import of the parent does not implicitly import its child.
	Source->ExternalReference = Target;
	Source->Weak = Target->DefaultChild.Get();
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(SourcePath));
	Source = LoadObject<DSoftPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(SourcePath));
	ASSERT_TRUE(Source);
	EXPECT_TRUE(Source->ExternalReference.Get());
	EXPECT_FALSE(Source->Weak.Get());
	ASSERT_TRUE(Testing::EnsurePackageNotResident(SourcePath));
	const auto Removed = Testing::RemoveAssetPackagesForTests(std::array{SourcePath, TargetPath, WorldPath});
	ASSERT_TRUE(Removed) << Removed.error().ToString();
}

TEST_F(FPackageAssetTests, PersistentWeakFieldsUsePackageIndicesAndPreserveWeakOwnership)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, TargetPath, CachePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/WeakOwner", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/WeakExternal", TargetPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/WeakCache", CachePath));
	DSoftPackageAssetForTest* Owner = nullptr;
	DPackageAssetForTest *Target = nullptr, *Cache = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Owner));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(TargetPath, Target));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(CachePath, Cache));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(SavePackage(Cache->GetPackage()));
	Owner->Weak = Target;
	Owner->Cache = Cache;
	Owner->WeakFixed[1] = Owner->DefaultChild.Get();
	Owner->WeakArray.emplace_back(Target);
	Owner->WeakArray.emplace_back(Owner);
	auto* Retired = NewObject<DObject>(GetTransientPackage());
	Owner->WeakArray.emplace_back(Retired);
	MarkObjectHierarchyAsGarbage(Retired);
	Owner->WeakMap.emplace("External", Target);
	Owner->WeakMap.emplace("Internal", Owner->DefaultChild.Get());
	auto Roots = std::make_shared<FExternalPackageRoots>();
	Roots->emplace(FObjectKey(Target), FObjectKey(Owner));
	const auto Saved = SavePackageDetailed(Owner->GetPackage(), {.ExternalPackageRoots = Roots});
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	const auto Data = FindPackageExact(Path);
	ASSERT_TRUE(Data);
	EXPECT_EQ(Data->Dependencies, std::vector{TargetPath});
	ObjectPackage::FLinkerTables Linker;
	std::vector<FAssetReferenceEdge> Edges;
	ASSERT_NO_FATAL_FAILURE(CheckLinkerReferences(Path, Linker, Edges));
	ASSERT_EQ(Linker.Imports.size(), 1u);
	EXPECT_FALSE(Testing::FindTestTag(Linker, "Cache"));
	EXPECT_TRUE(Linker.Metadata.SoftPackageDependencies.empty());
	EXPECT_EQ(std::ranges::count_if(Edges, [&](const auto& Edge) {
		return Edge.Kind == EAssetReferenceKind::HardObject && Edge.TargetPath.GetPackagePath() == TargetPath;
	}), 3);
	EXPECT_TRUE(CaptureAssetReferenceIndex().FindReferencers(CachePath).empty());
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(TargetPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(CachePath));
	Owner = LoadObject<DSoftPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Owner);
	ASSERT_TRUE(Owner->Weak.Get());
	EXPECT_EQ(Owner->Weak.Get()->GetPackage()->GetPackagePathIdentity(), TargetPath);
	EXPECT_FALSE(Owner->Cache.Get());
	EXPECT_FALSE(FindResidentPackage(CachePath));
	EXPECT_FALSE(Owner->WeakFixed[0].Get());
	EXPECT_EQ(Owner->WeakFixed[1].Get(), Owner->DefaultChild.Get());
	ASSERT_EQ(Owner->WeakArray.size(), 3u);
	EXPECT_EQ(Owner->WeakArray[0].Get(), Owner->Weak.Get());
	EXPECT_EQ(Owner->WeakArray[1].Get(), Owner);
	EXPECT_TRUE(Owner->WeakArray[2].GetBase().GetKey().IsNull());
	EXPECT_EQ(Owner->WeakMap.at("External").Get(), Owner->Weak.Get());
	EXPECT_EQ(Owner->WeakMap.at("Internal").Get(), Owner->DefaultChild.Get());
	{
		TStrongObjectPtr<DObject> KeepOwner(Owner);
		auto* Observed = NewObject<DObject>(GetTransientPackage());
		Owner->Weak = Observed;
		Owner->WeakArray.emplace_back(Observed);
		ASSERT_EQ(Owner->Weak.Get(), Observed);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_FALSE(Owner->Weak.Get());
		EXPECT_FALSE(Owner->WeakArray.back().Get());
	}
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(Testing::RemoveAssetPackagesForTests(std::array{Path, TargetPath, CachePath}));
}

TEST_F(FPackageAssetTests, ExactReferenceReadsRequireMatchingIdentityAndBothFileLocks)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, Other;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ExactRead", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/Other", Other));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Owner));
	Owner->Direct = MakeFormerMainObjectPath(Other);
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	const auto File = FindPackageExact(Path);
	ASSERT_TRUE(File);
	const auto Snapshot = ReadAssetPackageReferences(File->PhysicalPath, Path);
	ASSERT_TRUE(Snapshot);
	ASSERT_EQ(Snapshot->Edges.size(), 1u);
	EXPECT_FALSE(ReadAssetPackageReferences(File->PhysicalPath, Other));
	for (const auto* Extension : {".dasset", ".dbulk"})
	{
		const std::array Files{std::filesystem::path(File->PhysicalPath).replace_extension(Extension)};
		auto Write = FPackageFileAccess::TryAcquire(Files, true);
		ASSERT_TRUE(Write);
		auto Read = ReadAssetPackageReferences(File->PhysicalPath, Path);
		ASSERT_FALSE(Read);
		EXPECT_TRUE(Read.error().Is(AssetLoadErrors::InUse));
	}
}

TEST_F(FPackageAssetTests, InventoryKeepsExportsWhenReferenceBindingFails)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, Target;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/PartialInventory", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/InventoryTarget", Target));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Owner));
	Owner->Direct = MakeFormerMainObjectPath(Target);
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	const auto File = FindPackageExact(Path);
	ASSERT_TRUE(File);
	const auto Original = ReadAssetPackageInventory(File->PhysicalPath, Path);
	ASSERT_TRUE(Original);
	ASSERT_EQ(Original->References.size(), 1u);
	ASSERT_FALSE(Original->Exports.empty());
	ASSERT_NO_FATAL_FAILURE(RewriteSchemaTestPackage(Path, [](auto& Linker) {
		auto& Tags = Linker.Exports.front().Properties;
		ASSERT_FALSE(Tags.empty());
		Tags.front().DeclaringType = "Tests::MissingOwner";
	}));
	const auto Inventory = ReadAssetPackageInventory(File->PhysicalPath, Path);
	ASSERT_TRUE(Inventory);
	ASSERT_EQ(Inventory->Exports.size(), Original->Exports.size());
	for (size_t Index = 0; Index < Original->Exports.size(); ++Index)
	{
		EXPECT_EQ(Inventory->Exports[Index].ObjectPath, Original->Exports[Index].ObjectPath);
		EXPECT_EQ(Inventory->Exports[Index].ClassName, Original->Exports[Index].ClassName);
		EXPECT_EQ(Inventory->Exports[Index].OuterId, Original->Exports[Index].OuterId);
	}
	EXPECT_TRUE(Inventory->References.empty());
	ASSERT_TRUE(Inventory->ReferenceError);
	EXPECT_TRUE(Inventory->ReferenceError->Is(AssetLoadErrors::TypeMismatch));
	EXPECT_FALSE(ReadAssetPackageInventory(File->PhysicalPath, Target));
}

TEST_F(FPackageAssetTests, LinkerReferencesPreserveNestedRoutesAndRejectIncompatibleBindings)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path, Target, AliasPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LinkerReferences", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LinkerTarget", Target));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LinkerAlias", AliasPath));
	DPackageAssetForTest* Dependency = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Target, Dependency));
	ASSERT_TRUE(SavePackage(Dependency->GetPackage()));
	DMathStructAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->References.resize(2);
	for (auto& Item : Asset->References) Item.Reference = Dependency;
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ObjectPackage::FLinkerTables Linker;
	std::vector<FAssetReferenceEdge> Edges;
	ASSERT_NO_FATAL_FAILURE(CheckLinkerReferences(Path, Linker, Edges));
	ASSERT_EQ(Edges.size(), 2u);
	EXPECT_EQ(Edges[1].DisplayRoute, "References[1].Reference");
	EXPECT_EQ(Edges[1].Kind, EAssetReferenceKind::HardObject);
	auto& Tags = Linker.Exports.front().Properties;
	auto Array = std::ranges::find(Tags, "References", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Array, Tags.end());
	auto& Fields = Array->Value.Elements.at(1).Properties;
	auto Field = std::ranges::find(Fields, "Reference", &ObjectPackage::FPropertyTag::FieldName);
	ASSERT_NE(Field, Fields.end());
	Field->FieldName = "RetiredReference";
	ASSERT_TRUE(AssetPrivate::TaggedPackage::ExtractReferences(Linker, {}, Edges, true));
	ASSERT_EQ(Edges.size(), 1u);
	EXPECT_EQ(Edges.front().DisplayRoute, "References[0].Reference");
	Field->FieldName = "Value";
	EXPECT_FALSE(AssetPrivate::TaggedPackage::ExtractReferences(Linker, {}, Edges));
	EXPECT_TRUE(Edges.empty());
	Array->FieldName = "RetiredArray";
	ASSERT_TRUE(AssetPrivate::TaggedPackage::ExtractReferences(Linker, {}, Edges, true));
	EXPECT_TRUE(Edges.empty());

	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(AliasPath, Target, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	ASSERT_NO_FATAL_FAILURE(CheckLinkerReferences(AliasPath, Linker, Edges));
	ASSERT_EQ(Edges.size(), 1u);
	EXPECT_EQ(Edges.front().Kind, EAssetReferenceKind::Redirect);
}

TEST_F(FPackageAssetTests, LinkerReferencesInheritEditorOnlyOnInternalArrayElements)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LinkerEditorGraph", Path));
	DImportMetadataOwnerForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Owner));
	Owner->Graph = {NewObject<DImportMetadataForTest>(Owner, "Child")};
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	ObjectPackage::FLinkerTables Linker;
	std::vector<FAssetReferenceEdge> Edges;
	ASSERT_NO_FATAL_FAILURE(CheckLinkerReferences(Path, Linker, Edges));
	ASSERT_EQ(Edges.size(), 1u);
	EXPECT_TRUE(Edges.front().bEditorOnly);
	EXPECT_EQ(Edges.front().DisplayRoute, "Graph[0]");
	ASSERT_TRUE(AssetPrivate::TaggedPackage::ExtractReferences(Linker, {}, Edges));
	EXPECT_TRUE(Edges.empty());
}

TEST_F(FPackageAssetTests, DastSoftFieldsRoundTripWithoutHardDependenciesOrTargetLoads)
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
	Durin::ObjectPackage::FLinkerTables Linker;
	std::vector<Durin::FAssetReferenceEdge> Extracted;
	ASSERT_NO_FATAL_FAILURE(CheckLinkerReferences(OwnerPath, Linker, Extracted));
	const auto* DirectField = Durin::Testing::FindTestTag(Linker, "Direct");
	ASSERT_NE(DirectField, nullptr);
	EXPECT_EQ(DirectField->Type.GetKind(), Durin::ObjectPackage::EValueKind::SoftReference);
	EXPECT_EQ(DirectField->Type.GetQualifiedName(), "Tests::DPackageAssetForTest");
	EXPECT_EQ(DirectField->Value.Text, MakeFormerMainObjectPath(TargetPath).ToString());
	const Durin::FReflectionSchemaCatalog Catalog =
		Durin::FReflectionSchemaCatalog::Capture();
	const auto* CatalogClass = Catalog.FindClass("Tests::DSoftPackageAssetForTest");
	ASSERT_NE(CatalogClass, nullptr);
	const auto* CatalogField = Catalog.FindField(
		*CatalogClass, "Tests::DSoftPackageAssetForTest", "Direct"
	);
	ASSERT_NE(CatalogField, nullptr);
	EXPECT_EQ(CatalogField->TypeSignature, "SoftObject:Tests::DPackageAssetForTest:v1");
	const auto* FixedField = Durin::Testing::FindTestTag(Linker, "Fixed");
	ASSERT_NE(FixedField, nullptr);
	ASSERT_EQ(FixedField->Value.Elements.size(), 2u);
	EXPECT_EQ(FixedField->Value.Elements[0].Text, MakeFormerMainObjectPath(MissingPath).ToString());
	EXPECT_TRUE(FixedField->Value.Elements[1].Text.empty());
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
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), Durin::EObjectLoadFlags::NoWarn);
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

TEST_F(FPackageAssetTests, MissingSoftFieldsProduceNoReferencesAndLoadWithDefaults)
{
	InitializeAssetTests();
	Durin::FPackagePath OldPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftInspectionOld", OldPath));
	DPackageAssetForTest* OldAsset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OldPath, OldAsset));
	ASSERT_TRUE(Durin::SavePackage(OldAsset->GetPackage()));
	const auto OldData = Durin::FindPackageExact(OldPath);
	ASSERT_NE(OldData, nullptr);
	const auto Original = Durin::ReadAssetPackageReferences(OldData->PhysicalPath, OldPath);
	ASSERT_TRUE(Original);
	EXPECT_TRUE(Original->Edges.empty());
	EXPECT_FALSE(Original->Fingerprint.ContentHash.IsZero());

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
			auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OmittedPath), &LoadedValueError);
			Omitted = LoadedValue;
			ASSERT_FALSE(LoadedValue);
			ASSERT_TRUE(LoadedValueError);
			EXPECT_TRUE(LoadedValueError->Is(Durin::AssetLoadErrors::NotFound));
		}
	ASSERT_TRUE(Durin::AdmitAssetPackageToCatalog(OmittedPath));
	const auto OmittedData = Durin::FindPackageExact(OmittedPath);
	ASSERT_TRUE(OmittedData);
	const auto Saved = Durin::ReadAssetPackageReferences(OmittedData->PhysicalPath, OmittedPath);
	ASSERT_TRUE(Saved);
	EXPECT_TRUE(Saved->Edges.empty());
	{
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OmittedPath), Durin::EObjectLoadFlags::NoWarn);
		Omitted = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Omitted, nullptr);
	EXPECT_TRUE(Omitted->Direct.IsNull());
	EXPECT_TRUE(Omitted->Fixed[0].IsNull());
	EXPECT_TRUE(Omitted->Array.empty());
	EXPECT_TRUE(Omitted->Map.empty());
}

#if DURIN_WITH_EDITOR
namespace
{
	struct FCookDiscoveryFixture
	{
		const Durin::FCookRequest Request{.TargetPlatform = Durin::ECookTargetPlatform::Win64, .TargetProfile = Durin::ECookTargetProfile::Game};
		Durin::TStrongObjectPtr<Durin::DAssetManager> Manager{Durin::NewObject<Durin::DAssetManager>()};
		Durin::FPackageLoadTransaction Loads;
		Durin::AssetPrivate::FCookDependencyDiscovery Discovery{Request, Durin::CaptureAssetRegistrySnapshot(), Loads};
	};
}

TEST_F(FPackageAssetTests, CookDiscoveryFollowsSoftCyclesAndRejectsMissingAndWrongTypes)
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
	using namespace Durin;
	auto Check = [&](std::vector<FPackagePath> Expected, UnifiedError::FErrorId Error = {}) {
		FCookDiscoveryFixture CookInputs;
		const auto Result = CookInputs.Discovery.Acquire(std::span{&OwnerPath, 1}, *CookInputs.Manager);
		if (Expected.empty())
		{
			ASSERT_EQ(Result.Status, ECookInputStatus::InvalidDependency) << Result.ToString();
			ASSERT_NE(Result.GetError(), nullptr) << Result.ToString();
			EXPECT_TRUE(Result.GetError()->Is(Error)) << Result.ToString();
		}
		else
			ASSERT_TRUE(Result) << Result.ToString();
		EXPECT_EQ(CookInputs.Discovery.GetPackages(), Expected);
	};
	Check({OwnerPath, TargetPath});

	Owner->Direct = MakeFormerMainObjectPath(MissingPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	Check({}, AssetLoadErrors::NotFound);

	DMathStructAssetForTest* WrongType = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(WrongTypePath, WrongType));
	ASSERT_TRUE(Durin::SavePackage(WrongType->GetPackage()));
	Owner->Direct = MakeFormerMainObjectPath(WrongTypePath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	Check({}, AssetLoadErrors::TypeMismatch);

	DSoftPackageAssetForTest* CycleTarget = nullptr;
	Durin::FPackagePath CyclePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/SoftCookCycle", CyclePath));
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(CyclePath, CycleTarget));
	CycleTarget->Direct = MakeFormerMainObjectPath(OwnerPath);
	ASSERT_TRUE(Durin::SavePackage(CycleTarget->GetPackage()));
	Owner->Direct = MakeFormerMainObjectPath(CyclePath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	Check({CyclePath, OwnerPath});
}

TEST_F(FPackageAssetTests, CookCanonicalizesRedirectedRootsReferencesAndPublishedBytes)
{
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
	Durin::FCookContext Cook(Durin::ECookTargetPlatform::Win64, Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(Owner->GetPackage()));
	ASSERT_TRUE(RenameAssetForTest(OldTargetPath, FinalTargetPath));

	{
		using namespace Durin;
		FCookDiscoveryFixture CookInputs;
		const auto Result = CookInputs.Discovery.Acquire(std::array{OwnerPath, OldTargetPath}, *CookInputs.Manager);
		ASSERT_TRUE(Result) << Result.ToString();
		EXPECT_EQ(CookInputs.Discovery.GetPackages(), (std::vector{OwnerPath, FinalTargetPath}));
	}

	// The editor rename may fix up authored files. Cook must leave that result untouched.
	const auto AuthoredBytes = Durin::FFileHelper::LoadFileToArray(OwnerPhysicalPath);
	ASSERT_TRUE(AuthoredBytes);
	const auto CookRoot = Durin::Testing::CreateTestFixtureDirectory("CanonicalCookOutput");
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(Cook, CookRoot));
	const auto CanonicalFile = CookRoot / "Content/TestAssets/CookCanonicalOwner.dasset";
	const auto Canonical = Durin::ReadAssetPackageInventory(CanonicalFile.generic_string(), OwnerPath);
	ASSERT_TRUE(Canonical);
	ASSERT_FALSE(Canonical->ReferenceError);
	EXPECT_EQ(Canonical->Header.Dependencies, std::vector{FinalTargetPath});
	const auto& CanonicalReferences = Canonical->References;
	ASSERT_EQ(CanonicalReferences.size(), 2u);
	EXPECT_EQ(std::ranges::count(CanonicalReferences, MakeTopLevelObjectPath(
		FinalTargetPath, OldTargetPath.GetPackageName()),
		&Durin::FAssetReferenceEdge::TargetPath), 1);
	EXPECT_EQ(std::ranges::count(CanonicalReferences,
		MakeFormerMainObjectPath(FinalTargetPath),
		&Durin::FAssetReferenceEdge::TargetPath), 1);
	EXPECT_EQ(Durin::FFileHelper::LoadFileToArray(OwnerPhysicalPath).value(), *AuthoredBytes);

	Durin::FCookContext RedirectorCook(Durin::ECookTargetPlatform::Win64, Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(RedirectorCook.AddPackage(Durin::LoadPackage(OldTargetPath)));
	std::vector<Durin::FCookSavePlan> Plans;
	const auto Rejected = RedirectorCook.TakeSavePlans(Plans);
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.Error.Code, Durin::ECookPlanError::Canonicalization);
	EXPECT_FALSE(Rejected.Error.CanonicalizationDiagnostic.empty());
	EXPECT_TRUE(Plans.empty());
}

TEST_F(FPackageAssetTests, ReferenceIndexInvalidatesSourceSaveMoveAndDeleteMutations)
{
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
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{SourcePath, MovedSourcePath}));
	EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().FindTargets(MovedSourcePath).empty());
	EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().FindReferencers(TargetPath).empty());
}

TEST_F(FPackageAssetTests, DeleteAnalysisTracksNestedHardReferencesAndSkipsJointlyDeletedOwners)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DeleteNested", Path));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Target));
	auto* Owner = NewObject<DMathStructAssetForTest>(Target->GetPackage(), "Owner", EObjectFlags::Public);
	Owner->References.resize(1);
	Owner->References.front().Reference = Target->DefaultChild;
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	FPendingDelete Pending(Target);
	Pending.CheckForReferences();
	EXPECT_EQ(Pending.DiskReferences, std::vector{Path});
	const std::array<DObject*, 2> Both{Target, Owner};
	Pending.CheckForReferences(Both);
	EXPECT_TRUE(Pending.DiskReferences.empty());
	const auto File = FindPackageExact(Path);
	ASSERT_TRUE(File);
	const std::array Files{std::filesystem::path(File->PhysicalPath)};
	auto Write = FPackageFileAccess::TryAcquire(Files, true);
	ASSERT_TRUE(Write);
	Pending.CheckForReferences(Both);
	EXPECT_EQ(Pending.DiskReferences, std::vector{Path});
}

TEST_F(FPackageAssetTests, ReachabilityAndFixupFollowTwoRedirectsAndPreserveMapRoute)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath First, Second, Final, Source;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ChainFirst", First));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ChainSecond", Second));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ChainFinal", Final));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/ChainSource", Source));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Final, Target));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	DAssetRedirector* Middle = nullptr;
	DAssetRedirector* Start = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(Second, Final, Middle));
	ASSERT_TRUE(SavePackage(Middle->GetPackage()));
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(First, Final, Start));
	Start->SetDestinationObject(Middle);
	ASSERT_TRUE(SavePackage(Start->GetPackage()));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source, Owner));
	Owner->Map.emplace("chain", DSoftPackageAssetForTest::FSoftReference(MakeFormerMainObjectPath(First)));
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	for (const auto& Path : {Source, First, Second}) ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	const auto File = FindPackageExact(Source);
	ASSERT_TRUE(File);
	const auto Before = ReadAssetPackageReferences(File->PhysicalPath, Source);
	ASSERT_TRUE(Before);
	ASSERT_EQ(Before->Edges.size(), 1u);
	ASSERT_EQ(Before->Edges.front().Route.size(), 1u);
	EXPECT_FALSE(Before->Edges.front().Route.front().MapKeyToken.empty());
	EXPECT_EQ(Before->Edges.front().TargetPath, MakeFormerMainObjectPath(First));
	EXPECT_EQ(ResolvePackagePath(First).RedirectChain, (std::vector{First, Second}));
	{
		FCookDiscoveryFixture CookInputs;
		const auto Result = CookInputs.Discovery.Acquire(std::span{&Source, 1}, *CookInputs.Manager);
		ASSERT_TRUE(Result) << Result.ToString();
		EXPECT_EQ(CookInputs.Discovery.GetPackages(), (std::vector{Final, Source}));
	}
	auto* AliasPackage = LoadPackage(Second);
	ASSERT_NE(AliasPackage, nullptr);
	Middle = Cast<DAssetRedirector>(AliasPackage->FindTopLevelAsset(Second.GetPackageName()));
	ASSERT_NE(Middle, nullptr);
	IAssetTools::Get().FixupReferencers(std::span{&Middle, 1});
	EXPECT_FALSE(FindPackageExact(First));
	EXPECT_FALSE(FindPackageExact(Second));
	const auto After = ReadAssetPackageReferences(File->PhysicalPath, Source);
	ASSERT_TRUE(After);
	ASSERT_EQ(After->Edges.size(), 1u);
	EXPECT_EQ(After->Edges.front().TargetPath, MakeFormerMainObjectPath(Final));
	EXPECT_EQ(After->Edges.front().Route, Before->Edges.front().Route);
	EXPECT_NE(After->Edges.front().SourceFingerprint.ContentHash, Before->Edges.front().SourceFingerprint.ContentHash);
}

TEST_F(FPackageAssetTests, RenameRepairsLoadedAndUnloadedSoftAuthoredPaths)
{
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
	for (const auto& Path : {LoadedOwnerPath, UnloadedOwnerPath})
	{
		const auto File = Durin::FindPackageExact(Path);
		ASSERT_TRUE(File);
		const auto Snapshot = Durin::ReadAssetPackageReferences(File->PhysicalPath, Path);
		ASSERT_TRUE(Snapshot);
		ASSERT_EQ(Snapshot->Edges.size(), 4u);
		for (const auto& Edge : Snapshot->Edges) EXPECT_EQ(Edge.TargetPath.GetPackagePath(), NewPath);
	}
	OwnerRoot.Reset();
	TargetRoot.Reset();
	RestartAssetRuntimeForTests();
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	EXPECT_EQ(Durin::CaptureAssetReferenceIndex().FindTargets(UnloadedOwnerPath), (std::vector<Durin::FPackagePath>{NewPath}));
	DSoftPackageAssetForTest* ReloadedOwner = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(UnloadedOwnerPath), Durin::EObjectLoadFlags::NoWarn);
		ReloadedOwner = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(ReloadedOwner->Direct.ToSoftObjectPath().GetPackagePath(), NewPath);
	EXPECT_EQ(ReloadedOwner->Fixed[1].ToSoftObjectPath().GetPackagePath(), NewPath);
	ASSERT_EQ(ReloadedOwner->Array.size(), 1u);
	EXPECT_EQ(ReloadedOwner->Array[0].ToSoftObjectPath().GetPackagePath(), NewPath);
	EXPECT_EQ(ReloadedOwner->Map.at("unloaded").ToSoftObjectPath().GetPackagePath(), NewPath);
}
#endif



#if DURIN_WITH_EDITOR
TEST_F(FPackageAssetTests, RenamePreservesAliasWhenReferencerCannotLoad)
{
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
}

TEST_F(FPackageAssetTests, RenamePreservesExternalAuthoredPathsAndRejectsRealCollision)
{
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
}

TEST_F(FPackageAssetTests, DirtyOwnerChecksDiskAtFirstMatchingPath)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Source;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/LateDiskCheck", Source));
	DPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source, Owner));
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	const auto File = FindPackageExact(Source)->PhysicalPath;
	const auto Original = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Original);
	Owner->GetPackage()->MarkDirty();
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/TestAssets/Before.Before", Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/TestAssets/After.After", New));
	const FAssetRenameData Repair{Old, New, true};
	auto Value = New;
	int Visits = 0;
	GPackageVersionProbe = [&](DObject&, FStructuredArchive::FRecord& Record) {
		auto& Ar = Record.GetArchive();
		if (!Ar.IsDiscovering()) return;
		++Visits;
		// A concurrent edit after traversal starts must still veto the first write.
		if (Value == Old) std::ofstream(File, std::ios::binary | std::ios::app).put('x');
		SerializeField(Record, {"Tests::DPackageAssetForTest", "First", FArchiveLogicalTypeDescriptor::SoftObject()}, Value);
		SerializeField(Record, {"Tests::DPackageAssetForTest", "Second", FArchiveLogicalTypeDescriptor::SoftObject()}, Value);
	};
	EXPECT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Repair, 1}));
	EXPECT_EQ(Visits, 1);
	EXPECT_TRUE(Owner->GetPackage()->IsDirty());
	Value = Old;
	const bool Repaired = IAssetTools::Get().RenameAssets(std::span{&Repair, 1});
	GPackageVersionProbe = {};
	const auto Modified = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Original, File));
	ASSERT_TRUE(Modified);
	EXPECT_EQ(Modified->size(), Original->size() + 1);
	EXPECT_EQ(Visits, 2);
	EXPECT_FALSE(Repaired);
	EXPECT_EQ(Value, Old);
	EXPECT_TRUE(Owner->GetPackage()->IsDirty());
}

TEST_F(FPackageAssetTests, SoftOnlyRepairVisitsIndexedDirtyNativeAndReflectedReferencesOnce)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Source;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/SoftRepair", Source));
	DAuthoredArchiveAssetForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source, Owner));
	auto* Sibling = NewObject<DSoftPackageAssetForTest>(Owner->GetPackage(), "Sibling", EObjectFlags::Public);
	ASSERT_NE(Sibling, nullptr);
	FSoftObjectPath Old, New;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/TestAssets/SoftRepair.SoftRepair:Before", Old));
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/TestAssets/SoftRepair.SoftRepair:After", New));
	Owner->SoftReference = Old;
	Sibling->Direct = Old;
	GAuthoredArchivePurposes.clear();
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	const auto SaveVisits = std::ranges::count(GAuthoredArchivePurposes, EArchivePurpose::Discovery);
	Owner->GetPackage()->MarkDirty();
	GAuthoredArchivePurposes.clear();
	const FAssetRenameData Repair{Old, New, true};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Repair, 1}));
	EXPECT_EQ(std::ranges::count(GAuthoredArchivePurposes, EArchivePurpose::Discovery), SaveVisits + 1);
	EXPECT_EQ(Sibling->Direct.ToSoftObjectPath(), New);
	EXPECT_EQ(Owner->SoftReference, New);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Source));
	auto* Reopened = LoadObject<DAuthoredArchiveAssetForTest>(MakeFormerMainObjectPath(Source));
	ASSERT_NE(Reopened, nullptr);
	EXPECT_EQ(Reopened->SoftReference, New);
}

TEST_F(FPackageAssetTests, FixupResavesCustomReferencesAndExternalBulkTogether)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Old, New, Source;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NativeOld", Old));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NativeNew", New));
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/NativeSource", Source));
	DPackageAssetForTest* Target = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(New, Target));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(Old, New, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	DAuthoredArchiveAssetForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source, Owner));
	Owner->NativeValue = 91;
	Owner->HardReference = Alias;
	Owner->SoftReference = MakeFormerMainObjectPath(Old);
	auto* Bulk = NewObject<DBulkPackageAssetForTest>(Owner->GetPackage(), "Bulk", EObjectFlags::Public);
	ASSERT_TRUE(Bulk->Payload.UpdatePayload(FByteBuffer(EditorBulkDataExternalThreshold + 1, std::byte{0x31})));
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	std::filesystem::path Companion(FindPackageExact(Source)->PhysicalPath);
	Companion.replace_extension(".dbulk");
	const auto Before = FFileHelper::LoadFileToArray(Companion);
	ASSERT_TRUE(Before);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Source));
	auto* AliasPackage = LoadPackage(Old);
	ASSERT_NE(AliasPackage, nullptr);
	Alias = Cast<DAssetRedirector>(AliasPackage->FindTopLevelAsset(Old.GetPackageName()));
	ASSERT_NE(Alias, nullptr);
	IAssetTools::Get().FixupReferencers(std::span{&Alias, 1});
	EXPECT_FALSE(FindPackageExact(Old));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Source));
	const auto After = FFileHelper::LoadFileToArray(Companion);
	ASSERT_TRUE(After);
	EXPECT_EQ(*After, *Before);
	auto* Reopened = LoadObject<DAuthoredArchiveAssetForTest>(MakeFormerMainObjectPath(Source));
	ASSERT_NE(Reopened, nullptr);
	EXPECT_EQ(Reopened->NativeValue, 91);
	EXPECT_EQ(Reopened->SoftReference, MakeFormerMainObjectPath(New));
	ASSERT_NE(Reopened->HardReference.Get(), nullptr);
	EXPECT_EQ(Reopened->HardReference->GetPackage()->GetPackagePathIdentity(), New);
}

TEST_F(FPackageAssetTests, RedirectorFixupRewritesHardAndSoftOccurrencesBeforeDeletion)
{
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
	Owner->Weak = CreatedAlias;
	Owner->Direct = MakeFormerMainObjectPath(OldPath);
	ASSERT_TRUE(Durin::SavePackage(Owner->GetPackage()));
	auto OwnerData = Durin::FindPackageExact(OwnerPath);
	ASSERT_NE(OwnerData, nullptr);
	Durin::ObjectPackage::FLinkerTables Before;
	ASSERT_TRUE(Durin::Testing::ReadTestLinker(OwnerData->PhysicalPath, OwnerPath, Before));
	const auto* BeforeLabel = Durin::Testing::FindTestTag(Before, "Label");
	ASSERT_NE(BeforeLabel, nullptr);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(OwnerPath));

	const auto Incoming = Durin::CaptureAssetReferenceIndex().FindReferencers(OldPath);
	// Strong and weak occurrences share one package-level hard dependency.
	ASSERT_EQ(Incoming.size(), 2u);
	EXPECT_TRUE(std::ranges::any_of(Incoming, [](const auto& Edge) {
		return Edge.Kind == Durin::EAssetReferenceKind::HardObject;
	}));
	EXPECT_TRUE(std::ranges::any_of(Incoming, [](const auto& Edge) {
		return Edge.Kind == Durin::EAssetReferenceKind::SoftObject;
	}));

	auto* AliasPackage = Durin::LoadPackage(OldPath);
	ASSERT_NE(AliasPackage, nullptr);
	CreatedAlias = Durin::Cast<Durin::DAssetRedirector>(AliasPackage->FindTopLevelAsset(OldPath.GetPackageName()));
	ASSERT_NE(CreatedAlias, nullptr);
	Durin::IAssetTools::Get().FixupReferencers(std::span{&CreatedAlias, 1});
	EXPECT_EQ(Durin::FindPackageExact(OldPath), nullptr);
	EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().FindReferencers(OldPath).empty());
	EXPECT_TRUE(Durin::CaptureAssetReferenceIndex().IsComplete());

	OwnerData = Durin::FindPackageExact(OwnerPath);
	ASSERT_NE(OwnerData, nullptr);
	Durin::ObjectPackage::FLinkerTables After;
	ASSERT_TRUE(Durin::Testing::ReadTestLinker(OwnerData->PhysicalPath, OwnerPath, After));
	const auto* AfterLabel = Durin::Testing::FindTestTag(After, "Label");
	ASSERT_NE(AfterLabel, nullptr);
	EXPECT_EQ(*AfterLabel, *BeforeLabel);
	const auto NewIncoming = Durin::CaptureAssetReferenceIndex().FindReferencers(NewPath);
	EXPECT_GE(NewIncoming.size(), 2u);
	auto* ReloadedOwner = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath));
	ASSERT_NE(ReloadedOwner, nullptr);
	EXPECT_EQ(ReloadedOwner->Direct.ToSoftObjectPath().GetPackagePath(), NewPath);
	EXPECT_EQ(ReloadedOwner->ExternalReference.Get(), Target);
	EXPECT_EQ(ReloadedOwner->Weak.Get(), Target);
}
#endif

TEST_F(FPackageAssetTests, SoftReferencedTargetDeletionLeavesDanglingPathWithoutBlockingDeletion)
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

#if DURIN_WITH_EDITOR
	using namespace Durin;
	FCookDiscoveryFixture CookInputs;
	const auto Missing = CookInputs.Discovery.Acquire(std::span{&OwnerPath, 1}, *CookInputs.Manager);
	ASSERT_NE(Missing.GetError(), nullptr) << Missing.ToString();
	EXPECT_TRUE(Missing.GetError()->Is(AssetLoadErrors::NotFound)) << Missing.ToString();
#endif
}

TEST_F(FPackageAssetTests, DastMapBytesAreCanonicalAcrossInsertionAndBucketHistory)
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

TEST_F(FPackageAssetTests, MathStructRegistrationPreservesDirectAndNestedSchemaIdentity)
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
	auto* Fixed = static_cast<Durin::FStructProperty*>(Class->FindPropertyByName("FixedVectors", Durin::EPropertyScope::DeclaredOnly));
	ASSERT_NE(Fixed, nullptr);
	EXPECT_EQ(Fixed->GetArrayDim(), 2);
	EXPECT_EQ(Fixed->GetStruct(), VectorStruct);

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

TEST_F(FPackageAssetTests, PrecisionSpecificMathStructsRoundTripThroughPackageLinker)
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
	const auto LoadResult = Durin::LoadObject<DMathStructAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadResultError);
	Loaded = LoadResult;
	ASSERT_TRUE(LoadResult) << (*LoadResultError);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->FloatQuat, Durin::FQuatf(0.5f, 0.25f, -0.5f, 0.75f));
	EXPECT_EQ(Loaded->FloatMatrix, ExpectedMatrix);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST_F(FPackageAssetTests, WriterUsesTypedPropertyTagsForLogicalEncodings)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/WireSignatures", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage(), {.Mode = Durin::EPackageSaveMode::Complete}));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	const auto File =
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "WireSignatures.dasset";
	Durin::ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(Durin::Testing::ReadTestLinker(File, Path, Linker));
	using K = Durin::ObjectPackage::EValueKind;
	const auto CheckType = [&](std::string_view Name, K Kind, std::initializer_list<K> Parameters = {}) {
		const auto* Tag = Durin::Testing::FindTestTag(Linker, Name);
		ASSERT_NE(Tag, nullptr) << Name;
		EXPECT_EQ(Tag->Type.GetKind(), Kind) << Name;
		ASSERT_EQ(Tag->Type.GetParameters().size(), Parameters.size()) << Name;
		size_t Index = 0;
		for (auto Expected : Parameters) EXPECT_EQ(Tag->Type.GetParameters()[Index++].GetKind(), Expected);
	};
	CheckType("Label", K::String);
	CheckType("DisplayName", K::Name);
	CheckType("PersistentId", K::Guid);
	CheckType("RelatedIds", K::Array, {K::Guid});
	CheckType("NamedScores", K::Map, {K::String, K::I32});
}

TEST_F(FPackageAssetTests, InventoryListsNestedExportsAndReferenceReadReturnsContentFingerprint)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/CompleteInspection", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Value = 17;
	Asset->DefaultChild->Rename("InspectedChild");
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage(), {.Mode = Durin::EPackageSaveMode::Complete}));

	const auto File =
		Durin::Testing::GetTestWorkDirectory() / "Assets" / "CompleteInspection.dasset";
	const auto Inventory = Durin::ReadAssetPackageInventory(File.generic_string(), Path);
	ASSERT_TRUE(Inventory);
	ASSERT_EQ(Inventory->Exports.size(), 2u);
	EXPECT_EQ(Inventory->Header.ObjectCount, 2u);
	EXPECT_EQ(Inventory->Exports[0].ClassName, "Tests::DPackageAssetForTest");
	EXPECT_EQ(Inventory->Exports[1].OuterId, 1u);
	EXPECT_EQ(Inventory->Exports[1].ObjectName, "InspectedChild");
	const auto Snapshot = Durin::ReadAssetPackageReferences(File.generic_string(), Path);
	ASSERT_TRUE(Snapshot);
	EXPECT_EQ(Snapshot->Fingerprint.FileSize, std::filesystem::file_size(File));
	EXPECT_FALSE(Snapshot->Fingerprint.ContentHash.IsZero());
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

#if DURIN_WITH_EDITOR
TEST_F(FPackageAssetTests, MountedPackageSnapshotIsDeterministicHashedAndReadOnly)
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

TEST_F(FPackageAssetTests, PackageSavesRejectReadOnlyContentMounts)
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
			std::span<Durin::DPackage* const>(&Package, 1), {}).Outcomes.front().Result;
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

TEST_F(FPackageAssetTests, PackageTransactionDoesNotClaimExistingStandaloneExports)
{
	InitializeAssetTests();
	Durin::FPackagePath ExistingPath;
	Durin::FPackagePath IntroducedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/ExistingOwnership", ExistingPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/IntroducedOwnership", IntroducedPath));

	DPackageAssetForTest* Existing = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(ExistingPath, Existing));
	Existing->SetFlags(Durin::EObjectFlags::Standalone);
	const auto* ExistingPackage = Existing->GetPackage();
	ASSERT_TRUE(Durin::SavePackage(Existing->GetPackage()));
	Durin::FPackageLoadTransaction Scope;

	DPackageAssetForTest* Introduced = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(IntroducedPath, Introduced));
	ASSERT_TRUE(Durin::SavePackage(Introduced->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(IntroducedPath));
	ASSERT_TRUE(Scope.LoadPackageDetailed(IntroducedPath));
	ASSERT_TRUE(Scope.LoadPackageDetailed(ExistingPath));
	ASSERT_TRUE(Scope.Unload());
	EXPECT_EQ(Durin::FindResidentPackage(ExistingPath), ExistingPackage);
	EXPECT_EQ(Durin::FindResidentPackage(IntroducedPath), nullptr);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(ExistingPath));
}

TEST_F(FPackageAssetTests, ExplicitLoadScopePreservesTransientReferencesAndRetriesAsBatch)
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
	ASSERT_TRUE(Scope.LoadPackageDetailed(TargetPath));
	ASSERT_TRUE(Scope.LoadPackageDetailed(PeerPath));
	ASSERT_TRUE(Scope.LoadPackageDetailed(FreePath));
	Target = Durin::LoadObject<DPackageAssetForTest>(MakeFormerMainObjectPath(TargetPath));
	Peer = Durin::LoadObject<DPackageAssetForTest>(MakeFormerMainObjectPath(PeerPath));
	ASSERT_NE(Target, nullptr);
	ASSERT_NE(Peer, nullptr);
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

TEST_F(FPackageAssetTests, ExplicitSoftLoadScopeTransfersSuccessAndReleasesOnAbort)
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
		ASSERT_TRUE(Scope.LoadPackageDetailed(Path));
		Asset = Soft.Get();
		ASSERT_NE(Asset, nullptr);
		ASSERT_TRUE(Scope.Unload());
		EXPECT_EQ(FindResidentPackage(Path), nullptr);
		EXPECT_EQ(Soft.Get(), nullptr);
	}
	{
		FPackageLoadTransaction Scope;
		ASSERT_TRUE(Scope.LoadPackageDetailed(Path));
		Asset = Soft.Get();
		ASSERT_NE(Asset, nullptr);
	}
	EXPECT_NE(FindResidentPackage(Path), nullptr);
	EXPECT_EQ(Soft.Get(), Asset);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST_F(FPackageAssetTests, ExplicitLoadScopeOwnsOnlyItsLoadClosureAndKeepsReplacementIdentity)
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
		auto LoadedValue = Durin::LoadPackage(OtherPath, &LoadedValueError);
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
		auto LoadedValue = Durin::LoadPackage(RootPath, &LoadedValueError);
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

TEST_F(FPackageAssetTests, RejectsInvalidPaths)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	EXPECT_FALSE(Durin::FPackagePath::TryCreate("TestAssets/Relative", Path));
	EXPECT_FALSE(Durin::FPackagePath::TryCreate("/TestAssets/../Escape", Path));
	EXPECT_FALSE(Durin::FPackagePath::TryCreate("/Unknown/Asset", Path));
	EXPECT_FALSE(Durin::FPackagePath::TryCreate("/TestAssets/With.dasset", Path));
}

TEST_F(FPackageAssetTests, InvalidPackagesAreRejectedBeforeWriting)
{
	using namespace Durin;
	InitializeAssetTests();
	auto* CppPackage = FindOrCreateCppPackage("AssetTests");
	ASSERT_NE(CppPackage, nullptr);
	for (auto* Package : std::array<DPackage*, 2>{nullptr, CppPackage})
	{
		const auto Result = SavePackageDetailed(Package);
		ASSERT_TRUE(Result.Error);
		EXPECT_TRUE(Result.Error->Is(AssetWriteErrors::InvalidData));
		EXPECT_EQ(Result.State, EPackageWriteState::NotCommitted);
	}
}

TEST_F(FPackageAssetTests, OnlyPersistentSaveBroadcastsPackageSaved)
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

TEST_F(FPackageAssetTests, SequentialPackageSavesPublishEarlierPackagesBeforeLaterFailure)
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

TEST_F(FPackageAssetTests, OrdinarySavesAreDeterministic)
{
	InitializeAssetTests();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TestAssets/OrdinaryPolicy", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Value = 41;
	auto InitialSave = Durin::SavePackageDetailed(Asset->GetPackage());
	ASSERT_TRUE(InitialSave) << (InitialSave.Error ? InitialSave.Error->ToString() : std::string{});

	const Durin::FPackageData Current = *Durin::FindPackageExact(Path);
	ASSERT_EQ(Current.FormatVersion, Durin::ObjectPackage::DastFormatVersion);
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

TEST_F(FPackageAssetTests, LoadsExternalDependenciesAndPreventsPrematureUnload)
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

	auto* LoadedOwner = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath));
	ASSERT_NE(LoadedOwner, nullptr);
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

TEST_F(FPackageAssetTests, RuntimeStrongReferencePreventsUnloadAndRestoresResidency)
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

TEST_F(FPackageAssetTests, RejectsTruncatedPackagesWithoutCachingPartialObjects)
{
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
	const auto Result = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
	Loaded = Result;
	EXPECT_FALSE(Result);
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
}

#if DURIN_WITH_EDITOR
TEST_F(FPackageAssetTests, RepeatedRenameKeepsSavedAliasesResolvable)
{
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
}

TEST_F(FPackageAssetTests, RenameSavesMountedReferencersToNewIdentity)
{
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
}
#endif

TEST_F(FPackageAssetTests, PackageRemovalValidatesEveryResidentBeforeRetiringAny)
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

TEST_F(FPackageAssetTests, PackageRemovalRejectsNativeAndUnsavedLiveReferencesBeforeRetiringBatch)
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

TEST_F(FPackageAssetTests, PackageRemovalReleasesInternalReferencesAndPublishesOnlyAbsentFiles)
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

TEST_F(FPackageAssetTests, DeletesUnreferencedAssetAndRegistryEntry)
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

TEST_F(FPackageAssetTests, UnloadsAndDeletesLoadedUnreferencedAsset)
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

TEST_F(FPackageAssetTests, RejectsDeletingReferencedAssetWithoutChangingDisk)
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

TEST_F(FPackageAssetTests, PackageInspectionDoesNotLeaveTemporaryDependenciesLoaded)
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

	const auto Data = Durin::FindPackageExact(OwnerPath);
	ASSERT_TRUE(Data);
	ASSERT_TRUE(Durin::ReadAssetPackageInventory(Data->PhysicalPath, OwnerPath));
	EXPECT_EQ(Durin::FindResidentPackage(OwnerPath), nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(DependencyPath), nullptr);
}

TEST_F(FPackageAssetTests, LegacyPackageIsExplicitlyUnsupportedWithoutCatalogMutation)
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
	auto Bytes = Durin::FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Bytes);
	ASSERT_GE(Bytes->size(), Durin::ObjectPackage::FPackageFileSummary::SerializedSize);
	constexpr uint32 Previous = Durin::ObjectPackage::DastFormatVersion - 1;
	std::memcpy(Bytes->data() + sizeof(uint32), &Previous, sizeof(Previous));
	WriteTestBytes(File, *Bytes);
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadedValueError);
		ASSERT_FALSE(LoadedValue);
		ASSERT_TRUE(LoadedValueError);
		EXPECT_TRUE(LoadedValueError->Is(Durin::PackageReadErrors::UnsupportedVersion));
	}
	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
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

TEST_F(FPackageAssetTests, ManualScanMountsRequireExplicitAdmissionBeforeLoading)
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
		const auto Missing =
			Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &MissingError);
			Loaded = Missing;
		EXPECT_FALSE(Missing);

		ASSERT_TRUE(MissingError);
		EXPECT_TRUE(MissingError->Is(Durin::AssetLoadErrors::NotFound));
		EXPECT_EQ(Loaded, nullptr);

		ASSERT_TRUE(Durin::AdmitAssetPackageToCatalog(Path));
		ASSERT_TRUE(Durin::FindPackageExact(Path));
		{
			std::optional<Durin::UnifiedError::FError> LoadedValueError;
			auto LoadedValue = Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadedValueError);
			Loaded = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		EXPECT_NE(Loaded, nullptr);

		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	}

	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FPackageAssetTests, PersistentRegistryReconcilesChangesAndRecoversFromInvalidCache)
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
	Durin::FPaths::SetDerivedDataCacheDir(CacheRoot.generic_string());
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
	Durin::FPaths::SetDerivedDataCacheDir(BlockedCacheRoot.generic_string());
	const auto BlockedCacheRefresh = Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(BlockedCacheRefresh);
	EXPECT_EQ(Durin::CaptureAssetCatalogSnapshot().Assets.size(), 2u);
	EXPECT_FALSE(BlockedCacheRefresh.CatalogCacheWarning.empty());
}

TEST_F(FPackageAssetTests, RegistryDuplicatePathsReadOnlyTheAcceptedReferenceSource)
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
	Durin::FPaths::SetDerivedDataCacheDir(CacheRoot.generic_string());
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

#if DURIN_WITH_EDITOR
TEST_F(FPackageAssetTests, PersistentRegistryFlushesSuccessfulMutationsAndIgnoresWriteFailures)
{
	InitializeAssetTests();
	const auto WorkRoot = Durin::Testing::GetTestWorkDirectory() / "RegistryMutationLifecycle";
	const auto ContentRoot = WorkRoot / "Content";
	const auto CacheRoot = WorkRoot / "DerivedDataCache";
	Durin::Testing::RemoveTestWorkDirectory(WorkRoot);
	std::filesystem::create_directories(ContentRoot);
	Durin::Testing::RegisterMountPointForTests("/TestAssets/", ContentRoot.generic_string() + "/");
	Durin::FPaths::SetDerivedDataCacheDir(CacheRoot.generic_string());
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
	EXPECT_EQ(Durin::FindResidentPackage(FirstPath), FirstAsset->GetPackage());
	ASSERT_TRUE(Durin::SavePackage(FirstAsset->GetPackage()));
	EXPECT_GT(Durin::GetAssetCatalogRevision(), EmptyRegistryRevision);
	RestartAssetRuntimeForTests();
	const auto FirstWarmRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(FirstWarmRefresh);
	EXPECT_EQ(FirstWarmRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(FirstWarmRefresh.CatalogStats.Reparsed, 0u);

	const uint64 RevisionBeforeLoad = Durin::GetAssetCatalogRevision();
	ASSERT_NE(Durin::LoadObject<Durin::DObject>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(FirstPath)), nullptr);
	EXPECT_EQ(Durin::GetAssetCatalogRevision(), RevisionBeforeLoad);
	RestartAssetRuntimeForTests();
	const auto SecondWarmRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(SecondWarmRefresh);
	EXPECT_EQ(SecondWarmRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(SecondWarmRefresh.CatalogStats.Reparsed, 0u);

	ASSERT_TRUE(RenameAssetForTest(FirstPath, MovedPath));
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

	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{FirstPath, MovedPath}));
	RestartAssetRuntimeForTests();
	const auto DeletedRefresh = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(DeletedRefresh);
	EXPECT_EQ(DeletedRefresh.CatalogStats.Reused, 1u);
	EXPECT_EQ(DeletedRefresh.CatalogStats.Reparsed, 0u);
	EXPECT_EQ(Durin::FindPackageExact(MovedPath), nullptr);

	const auto BlockedCacheRoot = WorkRoot / "BlockedCacheRoot";
	const std::array<std::byte, 3> Blocker = {std::byte{1}, std::byte{2}, std::byte{3}};
	WriteTestBytes(BlockedCacheRoot, Blocker);
	Durin::FPaths::SetDerivedDataCacheDir(BlockedCacheRoot.generic_string());
	ImportedAsset = Durin::LoadObject<DPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(ImportedPath));
	ASSERT_NE(ImportedAsset, nullptr);
	ImportedAsset->Value = 42;
	ASSERT_TRUE(Durin::SavePackage(ImportedAsset->GetPackage()));
	const auto AuthoredFile = ContentRoot / "LifecycleImported.dasset";
	const auto Before = Durin::FFileHelper::LoadFileToArray(AuthoredFile);
	ASSERT_TRUE(Before) << Before.error().GetMessage();
	RestartAssetRuntimeForTests();
	const auto After = Durin::FFileHelper::LoadFileToArray(AuthoredFile);
	ASSERT_TRUE(After) << After.error().GetMessage();
	EXPECT_EQ(*After, *Before);

	Durin::FPaths::SetDerivedDataCacheDir(CacheRoot.generic_string());
	RestartAssetRuntimeForTests();
	const auto Retried = Durin::RefreshAssetRegistry();
	ASSERT_TRUE(Retried);
	EXPECT_EQ(Retried.CatalogStats.Reused, 1u);
	EXPECT_EQ(Retried.CatalogStats.Reparsed, 0u);
}
#endif

TEST_F(FPackageAssetTests, SoftReferenceCacheUsesCheapMetadataAndFullValidationWithoutLoadingTargets)
{
	InitializeAssetTests();
	const auto CacheRoot =
		Durin::Testing::GetTestWorkDirectory() / "SoftReferenceDerivedDataCache";
	Durin::Testing::RemoveTestWorkDirectory(CacheRoot);
	Durin::FPaths::SetDerivedDataCacheDir(CacheRoot.generic_string());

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
		auto LoadedValue = Durin::LoadObject<DSoftPackageAssetForTest>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(OwnerPath), Durin::EObjectLoadFlags::NoWarn);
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

#if DURIN_WITH_EDITOR
using Durin::Testing::FScopedCookShaderModule;

TEST_F(FPackageAssetTests, CookPropagatesShaderCompletionWithoutPollingForClassification)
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

TEST_F(FPackageAssetTests, CookReusesDeclaredInputsAndLoadsOrdinaryPackages)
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
			auto LoadedValue = LoadPackage(IndependentPath, &LoadedValueError);
			LoadedOther = LoadedValue;
			IndependentOwner.Reset(LoadedOther);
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
	const auto PreviousWriteTime = std::filesystem::last_write_time(Data->PhysicalPath);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Changed, Data->PhysicalPath));
	std::filesystem::last_write_time(Data->PhysicalPath, PreviousWriteTime);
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
	auto StateBytesRead = FFileHelper::LoadFileToArray(Request.OutputRoot / "Metadata/CookState.bin");
	ASSERT_TRUE(StateBytesRead) << StateBytesRead.error().GetMessage();
	StateBytes = std::move(*StateBytesRead);
	FCookState State;
	const auto PublishedManifest = FFileHelper::LoadFileToArray(Request.OutputRoot / "CookManifest.bin");
	ASSERT_TRUE(PublishedManifest);
	ASSERT_TRUE(DecodeCookState(StateBytes, FXxHash128::HashBuffer(*PublishedManifest), State));
	ASSERT_EQ(State.Entries.size(), 1u);
	EXPECT_FALSE(State.Entries.front().BuildDependencies.empty());
	const auto Schema = std::ranges::find_if(State.Entries.front().BuildDependencies,
		[](const auto& Record) { return Record.LogicalName.starts_with("schema/"); });
	ASSERT_NE(Schema, State.Entries.front().BuildDependencies.end());
	EXPECT_EQ(Schema->Value.size(), 16u);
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
	const std::filesystem::path OutputPackage = Request.OutputRoot / "Content/TestAssets/CookCapture.dasset";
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

TEST_F(FPackageAssetTests, CookDeclaredFilesValuesAndBuildOnlyPackagesControlReuse)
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
    FScopedPackageCookHooks Hooks;
    DPackageAssetForTest::CookPrepareHook = [&](DObject&, std::string_view Name, FCookedPlatformData&) -> FObjectCookResult {
        ++Contributions; EXPECT_EQ(Name, Paths[0].GetView());
        return {};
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
	External = {std::byte{2}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(External, ExternalFile));
	Run(false);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{9}}, ExternalFile));
	Run(false); Run(true);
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
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "Content/TestAssets/BuildInput1.dasset"));
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "Content/TestAssets/BuildInput2.dasset"));
}

TEST_F(FPackageAssetTests, CookReadsOrdinaryLazyBulk)
{
	InitializeAssetTests();
	using namespace Durin;
	FScopedCookShaderModule ShaderModule;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/CookOwnedBulk", Path));
	DBulkPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	FByteBuffer Payload(static_cast<size_t>(EditorBulkDataExternalThreshold + 1024 * 1024 + 17), std::byte{0x6b});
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
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.ReusedSourceProjections, 1u);
	EXPECT_EQ(Result.Packages.front().Status, ECookPackageStatus::CookHit);
	const auto Time = std::filesystem::last_write_time(BulkFile);
	auto Corrupt = FFileHelper::LoadFileToArray(BulkFile);
	ASSERT_TRUE(Corrupt);
	ASSERT_GT(Corrupt->size(), 1024u * 1024u);
	Corrupt->back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Corrupt, BulkFile));
	std::filesystem::last_write_time(BulkFile, Time);
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	ASSERT_TRUE(Result.InputFailure.GetDiagnostic());
	EXPECT_EQ(Result.InputFailure.GetDiagnostic()->Error, ECookInputError::BulkIdentity);
	ASSERT_TRUE(std::filesystem::remove(BulkFile));
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_EQ(Result.InputFailure.Status, ECookInputStatus::IoError);
}

TEST_F(FPackageAssetTests, CookInvalidatesSoftReferenceWhenRedirectorChanges)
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
	FPackagePath OwnerPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/SoftRedirectOwner", OwnerPath));
	DSoftPackageAssetForTest* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	Owner->Direct = MakeFormerMainObjectPath(AliasPath);
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(OwnerPath));
	DAssetRedirector* Alias = nullptr;
	ASSERT_TRUE(Testing::CreateAssetRedirectorForTests(AliasPath, A, Alias));
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	MarkObjectHierarchyAsGarbage(Alias->GetPackage());
	for (const auto& Path : {A, B}) if (auto* Package = FindPackage(Path.GetView())) MarkObjectHierarchyAsGarbage(Package);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	FCookRequest Request{.OutputRoot = Testing::GetTestWorkDirectory() / "SoftRedirectCook",
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
	Request.ExplicitRoots = {OwnerPath};
	FCookRunResult Result;
	const auto File = std::filesystem::path("TestAssets/SoftRedirectOwner.dasset");
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_EQ(Result.ReusedSourceProjections, 0u);
	auto First = FFileHelper::LoadFileToArray(Request.OutputRoot / "Content" / File);
	ASSERT_TRUE(First);
	auto* AliasPackage = LoadPackage(AliasPath);
	ASSERT_NE(AliasPackage, nullptr);
	Alias = Cast<DAssetRedirector>(AliasPackage->FindTopLevelAsset(AliasPath.GetPackageName()));
	ASSERT_NE(Alias, nullptr);
	auto* Target = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(B), EObjectLoadFlags::NoWarn);
	ASSERT_NE(Target, nullptr);
	Alias->SetDestinationObject(Target);
	ASSERT_TRUE(SavePackage(Alias->GetPackage()));
	for (const auto& Path : {AliasPath, A, B})
		ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	EXPECT_GE(Result.ReusedSourceProjections, 1u); // Replay the owner and resolve the changed alias again.
	auto Updated = FFileHelper::LoadFileToArray(Request.OutputRoot / "Content" / File);
	ASSERT_TRUE(Updated);
	EXPECT_NE(*Updated, *First);
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	for (const auto& Package : Result.Packages) EXPECT_EQ(Package.Status, ECookPackageStatus::CookHit);
	Target = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(B), EObjectLoadFlags::NoWarn);
	ASSERT_NE(Target, nullptr);
	++Target->Value;
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(B));
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 2u);
	for (const auto& Package : Result.Packages)
	{
		EXPECT_EQ(Package.Status, Package.PackagePath == OwnerPath ? ECookPackageStatus::CookHit : ECookPackageStatus::Captured);
	}
	Request.OutputRoot /= "Fresh";
	Request.IncrementalPolicy = ECookIncrementalPolicy::Disabled;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << FormatCookRunError(Result);
	auto Fresh = FFileHelper::LoadFileToArray(Request.OutputRoot / "Content" / File);
	ASSERT_TRUE(Fresh);
	EXPECT_EQ(*Updated, *Fresh);
}

TEST_F(FPackageAssetTests, CookResolvesAliasesAndChangesExplicitRoots)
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
	FCookRequest Request{.OutputRoot = Testing::GetTestWorkDirectory() / "RootCookOutput",
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game};
	Request.ExplicitRoots = {AliasPath};
	FCookRunResult Result;
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_EQ(Result.Packages.front().PackagePath, A);
	EXPECT_FALSE(std::filesystem::exists(Request.OutputRoot / "Content/TestAssets/CookRootAlias.dasset"));
	Request.ExplicitRoots = {B};
	ASSERT_TRUE(FCookCoordinator().Run(Request, Result)) << Durin::FormatCookRunError(Result);
	ASSERT_EQ(Result.Packages.size(), 1u);
	EXPECT_EQ(Result.Packages.front().PackagePath, B);
}

TEST_F(FPackageAssetTests, CookOfflineMeshPreparationDoesNotScheduleEditorCompilation)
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
#endif

TEST_F(FPackageAssetTests, CustomVersionsPersistAndValidateBeforeConstruction)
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
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	const auto File = FindPackageExact(Path)->PhysicalPath;
	auto Bytes = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Bytes);
	ObjectPackage::FLinkerTables Original;
	ASSERT_TRUE(ObjectPackage::ReadPackage(*Bytes, {}, Path, Original));
	ASSERT_EQ(Original.Metadata.CustomVersions.size(), 1u);
	EXPECT_EQ(Original.Metadata.CustomVersions.front(), (FCustomVersion{ArchiveCustomVersionGuid, 3}));
	RestartAssetRuntimeForTests();
	for (int32 Mode = 0; Mode < 4; ++Mode)
	{
		auto Linker = Original;
		if (Mode == 0) Linker.Metadata.CustomVersions.front().Version = 4;
		if (Mode == 1) Linker.Metadata.CustomVersions.front().Guid = {0xac057, 9, 9, 9};
		if (Mode == 2) Linker.Metadata.CustomVersions.clear();
		if (Mode == 3) Linker.Metadata.CustomVersions.front().Version = 1;
		FByteBuffer Main, Bulk;
		ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Main, Bulk));
		WriteTestBytes(File, Main);
		ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		const auto Before = GAuthoredConstructCount;
		EXPECT_EQ(LoadPackage(Path), nullptr);
		EXPECT_EQ(FindPackage(Path.GetView()), nullptr);
		if (Mode < 2) EXPECT_EQ(GAuthoredConstructCount, Before);
	}
	WriteTestBytes(File, *Bytes);
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	GPostLoadCustomVersion = -1;
	auto* Loaded = LoadPackage(Path);
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(GPostLoadCustomVersion, 3);
	for (const auto* Object : Loaded->GetTopLevelAssets())
		EXPECT_FALSE(Object->GetLoadedCustomVersion(ArchiveCustomVersionGuid).has_value());
}

TEST_F(FPackageAssetTests, CustomVersionDeclarationsSurviveDefaultOmission)
{
	using namespace Durin;
	InitializeAssetTests();
	struct FProbeScope { ~FProbeScope() { GPackageVersionProbe = {}; } } Scope;
	GPackageVersionProbe = [](DObject&, FStructuredArchive::FRecord& Record) { Record.GetArchive().UsingCustomVersion(ArchiveCustomVersionGuid); };
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/DefaultCustomVersions", Path));
	DPackageAssetForTest* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	FByteBuffer Bytes;
	ASSERT_TRUE(SerializeAssetPackageBytes(Source->GetPackage(), Bytes));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	ASSERT_EQ(Linker.Metadata.CustomVersions.size(), 1u);
	EXPECT_EQ(Linker.Metadata.CustomVersions.front().Version, 3);
	EXPECT_TRUE(std::ranges::all_of(Linker.Exports, [](const auto& Export) { return Export.Properties.empty(); }));
	Source->ExternalReference = NewObject<DPackageAssetForTest>(Source, "VersionChild");
	ASSERT_TRUE(SerializeAssetPackageBytes(Source->GetPackage(), Bytes));
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	EXPECT_GT(Linker.Exports.size(), 2u);
	EXPECT_EQ(Linker.Metadata.CustomVersions.size(), 1u);
}

TEST_F(FPackageAssetTests, RuntimeShutdownCompletesSubmittedSave)
{
	using namespace Durin;
	InitializeAssetTests();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestAssets/SubmittedProtectedSave", Path));
	DPackageAssetForTest* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	Asset->Value = 42;
	Asset->GetPackage()->MarkDirty();
	auto Save = SavePackageAsync(Asset->GetPackage());
	ASSERT_TRUE(Save.IsValid());
	ShutdownAssetRuntime();
	ASSERT_TRUE(Save.IsCompleted());
	ASSERT_TRUE(Save.GetResult());
	EXPECT_TRUE(Save.GetResult().IsCommitted());
	CollectGarbage(EObjectFlags::NoFlags);
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	ASSERT_TRUE(FindPackageExact(Path));
	auto* Reloaded = LoadObject<DPackageAssetForTest>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Reloaded->Value, 42);
}
