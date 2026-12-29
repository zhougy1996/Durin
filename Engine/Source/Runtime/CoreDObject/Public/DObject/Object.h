#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"

#include "CoreDObjectAPI.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "DObject/OverriddenPropertySet.h"
#include "DObject/PropertyChange.h"
#include "DObject/ObjectValidation.h"
#include "DObject/CookLifecycle.h"
#include "DObject/AssetBundleData.h"
#include "DObject/AssetRegistryTags.h"
#include "DObjectGlobals.h"
#include "Misc/Guid.h"

namespace Durin
{
	namespace Private { struct FMarkCollector; }
	class FObjectInitializer;
	class FArchive;
	class FReferenceCollector;
	class DPackage;
	class ITransactionObjectAnnotation;
	struct FTransactionObjectEvent;

	enum class ERenameFlags : uint8 { None = 0, DoNotDirty = 1 << 2 };
	ENUM_CLASS_FLAGS(ERenameFlags);

	// Loaders validate owned graphs after all selected objects have values.
	struct FObjectGraphLoadContext
	{
		bool bCooked = false;
		bool bPrivateGraph = false;
	};

	using FClassRegisterFunc = DClass* (*)();
	using FEnumRegisterFunc = DEnum* (*)();

	template<typename T>
	struct FRegistrationInfo
	{
		using TType = T;

		TType* InnerSingleton = nullptr;
		TType* OuterSingleton = nullptr;
	};

	using FClassRegistrationInfo = FRegistrationInfo<DClass>;
	using FEnumRegistrationInfo = FRegistrationInfo<DEnum>;

	struct FClassRegisterCompiledInInfo
	{
		DClass* (*OuterRegister)();
		DClass* (*InnerRegister)();
		const char* Name;
		FClassRegistrationInfo* Info;
	};

	struct FEnumRegisterCompiledInInfo
	{
		DEnum* (*OuterRegister)();
		DEnum* (*InnerRegister)();
		const char* Name;
		FEnumRegistrationInfo* Info;
	};

	COREDOBJECT_API auto Z_Construct_DClass_DObject_NoRegister() -> DClass*;
	COREDOBJECT_API auto Z_Construct_DClass_DObject() -> DClass*;

	// Provides reflected identity, Outer ownership, serialization, and destruction hooks for managed objects.
	class DObject
	{
		DECLARE_CLASS(DObject, DObject, Z_Construct_DClass_DObject_NoRegister)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(DObject)

	public:
		COREDOBJECT_API DObject();

		COREDOBJECT_API DObject(const FObjectInitializer& ObjectInitializer);

		// Internal use only for statically-created objects, should not be called directly
		COREDOBJECT_API DObject(EStaticConstructor, EObjectFlags InFlags);

		virtual ~DObject() = default;
		// Only direct exports contribute to the owning package's map classification.
		// A map identifies its common base so construction can reject a second map before allocation.
		virtual auto GetMapAssetBaseClass() const -> DClass* { return nullptr; }
		auto IsMapAsset() const -> bool { return GetMapAssetBaseClass() != nullptr; }
		virtual auto GetPrimaryAssetId() const -> FPrimaryAssetId { return {}; }
		virtual auto GetAssetBundleData() const -> FAssetBundleData { return {}; }
		virtual auto GetAssetRegistryTags(FAssetRegistryTagsContext Context) const -> void {}

		COREDOBJECT_API auto Rename(FName Name, DObject* NewOuter = nullptr, ERenameFlags Flags = ERenameFlags::None) -> bool;
		// Internal identity update. Caller owns collision resolution and lifecycle checks.
		COREDOBJECT_API auto LowLevelRename(FName Name, DObject* Outer) -> bool;

		auto GetFName() const -> FName { return NamePrivate; }

		auto GetName() const -> std::string { return NamePrivate.ToString(); }

		auto GetClass() const -> DClass* { return ClassPrivate; }

		auto GetOuter() const -> DObject* { return OuterPrivate; }
		COREDOBJECT_API auto GetOutermost() const -> DObject*;
		COREDOBJECT_API auto GetPackage() const -> DPackage*;
		COREDOBJECT_API auto GetObjectPath() const -> std::string;
		COREDOBJECT_API auto MarkPackageDirty() -> void;
		// False requests transaction capture without an immediate package dirty mark.
		COREDOBJECT_API virtual auto Modify(bool bAlwaysMarkDirty = true) -> bool;
		COREDOBJECT_API auto SetFlags(EObjectFlags Flags) -> void;
		COREDOBJECT_API auto ClearFlags(EObjectFlags Flags) -> void;

		auto GetObjectFlags() const -> EObjectFlags { return ObjectFlags; }
		// Changes persistence admission without changing construction/template identity.
		COREDOBJECT_API auto SetTransient(bool bTransient) -> void;
		auto HasAnyObjectFlags(EObjectFlags InFlags) const -> bool { return EnumHasAnyFlags(ObjectFlags, InFlags); }
		auto IsClassDefaultObject() const -> bool { return HasAnyObjectFlags(EObjectFlags::ClassDefaultObject); }
		auto IsTemplateObject() const -> bool
		{
			return HasAnyObjectFlags(EObjectFlags::ClassDefaultObject | EObjectFlags::DefaultSubobject);
		}
		auto GetConstructionPurpose() const -> EObjectConstructionPurpose { return ConstructionPurpose; }

		COREDOBJECT_API auto GetInternalFlags() const -> EObjectInternalFlags;

		auto HasAnyInternalFlags(EObjectInternalFlags InFlags) const -> bool { return EnumHasAnyFlags(GetInternalFlags(), InFlags); }
		COREDOBJECT_API auto MarkAsGarbage() -> void;
		COREDOBJECT_API auto ClearGarbage() -> void;
		auto IsGarbage() const -> bool { return HasAnyInternalFlags(EObjectInternalFlags::Garbage | EObjectInternalFlags::Unreachable); }
		auto IsPendingKill() const -> bool { return HasAnyInternalFlags(PendingKillFlags); }

		COREDOBJECT_API auto IsA(const DClass* InClass) const -> bool;

		// Synchronously dispatches a reflected function through its native call frame.
		// Pass initialized storage for Function's parameter layout, or nullptr for void/no-argument calls.
		// Overrides must complete the invocation or propagate an exception.
		COREDOBJECT_API virtual auto ProcessEvent(const DFunction* Function, void* Parameters) -> void;

		template<typename T>
		auto IsA() const -> bool
		{
			return IsA(T::StaticClass());
		}

		// Loading Archives may update object state. Saving, discovery, and duplication
		// Archives must not modify persistent object semantics; transient diagnostics or
		// caches may change only when they cannot affect emitted bytes or later passes.
		COREDOBJECT_API virtual auto Serialize(FStructuredArchive::FRecord& Record) -> void;

		// Projects target-specific persistent state when a cooked Archive explicitly
		// selects it. The default preserves the ordinary serialization contract.
		COREDOBJECT_API virtual auto SerializeCooked(FStructuredArchive::FRecord& Record) -> void;

		// Preparation completes before capture; completion does not imply success.
		COREDOBJECT_API virtual auto BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void;
		COREDOBJECT_API virtual auto IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform) -> bool;
		COREDOBJECT_API virtual auto ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void;
		COREDOBJECT_API virtual auto ClearAllCachedCookedPlatformData() -> void;
		COREDOBJECT_API virtual auto WillNeverCacheCookedPlatformDataAgain() -> void;
		COREDOBJECT_API virtual auto IsEditorOnly() const -> bool;
		COREDOBJECT_API virtual auto NeedsLoadForTargetPlatform(const ITargetPlatform* Target) const -> bool;
		COREDOBJECT_API virtual auto OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void;
		COREDOBJECT_API virtual auto PreSave(FObjectPreSaveContext& Context) -> void;
		// Static binding permits schema queries for classes without a CDO.
		COREDOBJECT_API static auto AppendToClassSchema(FObjectCookContext& Context) -> void;

		// Publish a native reference during incremental tracing on the game thread.
		COREDOBJECT_API auto MarkAsReachable() const -> void;

		COREDOBJECT_API virtual auto AddReferencedObjects(FReferenceCollector& Collector) -> void;

		COREDOBJECT_API virtual auto BeginDestroy() -> void;

		COREDOBJECT_API virtual auto IsReadyForFinishDestroy() -> bool;

		COREDOBJECT_API virtual auto FinishDestroy() -> void;

		// Called once after native construction and object identity registration,
		// before loading or duplication can dispatch graph callbacks.
		COREDOBJECT_API virtual auto PostInitProperties() -> void;

		// Owner-side readiness for an exact class with AsyncValidate or AsyncPostLoad.
		// The class must account for every referenced object its worker callback reads.
		virtual auto IsReadyForAsyncPostLoad() const -> bool { return true; }

		// Mark the restored graph before notifying any owner. Dependencies can
		// then complete a pending callback without replaying a finished one.
		auto MarkPendingPostLoad() -> void { bNeedsPostLoad = true; }
		COREDOBJECT_API auto ConditionalPostLoad() -> void;

		// Completes loaded-object initialization. Recoverable failures are logged and
		// leave safe object state; this notification does not reject or roll back a load.
		COREDOBJECT_API virtual auto PostLoad() -> void;

		// Read-only admission after graph values/links are restored, before PostLoad
		// and final publication. May inspect owned objects; must not load or mutate assets.
		// A typed failure rejects the load, duplicate, or prepared batch as a whole.
		COREDOBJECT_API virtual auto ValidateLoadedObjectGraph(
			const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>;

		// Exposes source-package versions only while authored PostLoad migration runs.
		COREDOBJECT_API auto GetLoadedCustomVersion(const FGuid& Key) const -> std::optional<int32>;
		COREDOBJECT_API auto WasDeprecatedPropertyLoaded(FName PropertyName) const -> bool;
		COREDOBJECT_API auto SetLoadedCustomVersions(std::span<const std::pair<FGuid, int32>> Versions) -> void;
		COREDOBJECT_API auto ClearLoadedCustomVersions() -> void;
		COREDOBJECT_API auto SetLoadedDeprecatedProperties(std::span<const FName> Properties) -> void;
		COREDOBJECT_API auto ClearLoadedDeprecatedProperties() -> void;

		COREDOBJECT_API virtual auto CanEditChange(const FProperty* Property) const -> bool;

		// Validates or normalizes detached reflected storage before a live write.
		COREDOBJECT_API virtual auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>;

		// Dispatches a committed full-object edit through PostEditChangeProperty.
		COREDOBJECT_API auto PostEditChange() -> void;

		// Called before any property records in an Undo/Redo transaction are applied.
		// Capture runtime state needed to reconcile restored fields in PostEditUndo.
		COREDOBJECT_API virtual auto PreEditUndo() -> void;

		// Called after replay. The default dispatches PostEditChange for a valid object.
		COREDOBJECT_API virtual auto PostEditUndo() -> void;
		// The default invokes the DObject implementation of the parameterless overload.
		COREDOBJECT_API virtual auto PostEditUndo(std::shared_ptr<ITransactionObjectAnnotation> Annotation) -> void;
		COREDOBJECT_API virtual auto FindOrCreateTransactionAnnotation() const -> std::shared_ptr<ITransactionObjectAnnotation>;
		// Synchronous object-level notification; default objects need no observer.
		COREDOBJECT_API virtual auto PostTransacted(const FTransactionObjectEvent& Event) -> void;

		// Editor mutation state stays outside DObject; this synchronous hook only
		// lets the object refresh state derived from a successfully changed value.
		COREDOBJECT_API virtual auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void;

		static void IntrinsicClassInit(DClass* Class);

		/**
		 * This is called to register the class with the object system
		 * Add the objec
		 */
		COREDOBJECT_API auto Register(FClassRegisterFunc InStaticClassFn, const char* InPackageName, const char* InName) -> void;

		/**
		 * Convert a bootstrap registered class into a fully registered class, adding it to the object array
		 *
		 * InDClassStaticClass is actually DClass::StaticClass()
		 */
		COREDOBJECT_API auto DeferredRegister(DClass* InDClassStaticClass, const char* InPackageName, const char* InName) -> void;


	private:
		COREDOBJECT_API static auto GetPrivateStaticClass() -> DClass*;

		auto AddObject(std::optional<uint32> ReusedSlot = {}, EObjectInternalFlags InitialFlags = EObjectInternalFlags::None) -> void;

		FName NamePrivate;

		EObjectFlags ObjectFlags = EObjectFlags::NoFlags;

		EObjectConstructionPurpose ConstructionPurpose = EObjectConstructionPurpose::RuntimeObject;

		bool bNeedsPostLoad = false;
		DObject* OuterPrivate = nullptr;

		DClass* ClassPrivate = nullptr;

		template<typename, typename> friend class TStrongObjectPtr;
		COREDOBJECT_API auto TryAddRef() const -> bool;
		COREDOBJECT_API auto CopyRef() const -> void;
		COREDOBJECT_API static auto ReleaseRef(const DObject* Object) -> void;

		static constexpr auto PendingKillFlags = EObjectInternalFlags::Garbage | EObjectInternalFlags::Unreachable
			| EObjectInternalFlags::BeginDestroyed;

		// Registry slot only. Its serial number belongs to FDObjectArray.
		static constexpr uint32 InvalidInternalIndex = std::numeric_limits<uint32>::max();
		uint32 InternalIndex = InvalidInternalIndex;
		// A native host need not be registered or still alive when its child retires.
		// After detachment only the original allocation alignment is needed.
		uint32 OuterIndexOrAlignment = InvalidInternalIndex;
		friend struct FUnreachableObjectGather;
		friend struct Private::FMarkCollector;

		std::shared_ptr<const FOverriddenPropertySet> OverriddenProperties;
		friend class FOverridableManager;
		std::vector<std::pair<FGuid, int32>> LoadedCustomVersions;
		std::vector<FName> LoadedDeprecatedProperties;

	public:
		COREDOBJECT_API auto SetInternalFlags(EObjectInternalFlags InFlags) -> void;
		COREDOBJECT_API auto ClearInternalFlags(EObjectInternalFlags InFlags) -> void;
		COREDOBJECT_API auto SetOuterPrivate(DObject* NewOuter) -> void;

	public:
		COREDOBJECT_API auto SetCookedPlatformData(const ITargetPlatform* Target, std::shared_ptr<ICookedPlatformData> Data) -> bool;
		COREDOBJECT_API auto GetCachedCookedPlatformData(const ITargetPlatform* Target) const -> std::shared_ptr<ICookedPlatformData>;
	private:
		std::unordered_map<const ITargetPlatform*, std::shared_ptr<ICookedPlatformData>> CookedPlatformDataCache;
		static constexpr auto NonExportFlags = EObjectFlags::Transient | EObjectFlags::ClassDefaultObject | EObjectFlags::DefaultSubobject;
		auto GetExportPackage() const -> DPackage*;
		friend class FSerializedObjectDataReader;
		// The reader has resolved the historical Outer and checked for cycles before displacement.
		COREDOBJECT_API auto RestoreTransactionMetadata(FName Name, DObject* Outer, bool bWasTransient) -> void;
		friend COREDOBJECT_API auto DObjectForceRegistration(DObject* Object) -> void;

		friend COREDOBJECT_API auto Z_Construct_DClass_DObject_NoRegister() -> DClass*;
		friend COREDOBJECT_API auto MarkAsGarbage(DObject* Object) -> void;
		friend struct FNativeObjectConstruction;
		friend COREDOBJECT_API auto StaticConstructObject(const FStaticConstructObjectParameters& Params) -> DObject*;
		friend class DFunction;
		friend class DPackage;
		friend class FDObjectArray;
	};

	template<typename T>
	auto Cast(DObject* Object) -> T*
	{
		static_assert(std::is_base_of_v<DObject, T>, "T must be derived from DObject");
		return Object && Object->IsA(T::StaticClass()) ? static_cast<T*>(Object) : nullptr;
	}

	template<typename T>
	auto Cast(const DObject* Object) -> const T*
	{
		static_assert(std::is_base_of_v<DObject, T>, "T must be derived from DObject");
		return Object && Object->IsA(T::StaticClass()) ? static_cast<const T*>(Object) : nullptr;
	}

	/**
	 *  Process all auto-registered DObjects
	 *  Add them to the DObject array in the order they were registered
	 */
	auto DObjectProcessRegistrants() -> void;

	/**
	 *  Force a pending registrant to register now instead of in the natural order
	 */
	COREDOBJECT_API auto DObjectForceRegistration(DObject* Object) -> void;

	COREDOBJECT_API auto RegisterCompiledInInfo(FClassRegisterFunc InOuterRegister, FClassRegisterFunc InInnerRegister, const char* InName, FClassRegistrationInfo& InInfo) -> void;

	COREDOBJECT_API auto RegisterCompiledInInfo(const FClassRegisterCompiledInInfo* ClassInfo, size_t NumClassInfo) -> void;

	COREDOBJECT_API auto RegisterCompiledInInfo(FEnumRegisterFunc InOuterRegister, FEnumRegisterFunc InInnerRegister, const char* InName, FEnumRegistrationInfo& InInfo) -> void;

	COREDOBJECT_API auto RegisterCompiledInInfo(const FEnumRegisterCompiledInInfo* EnumInfo, size_t NumEnumInfo) -> void;

	COREDOBJECT_API auto ProcessNewlyLoadedDObjects() -> void;

	struct FRegisterCompiledInInfo
	{
		template<typename... ArgTypes>
		FRegisterCompiledInInfo(ArgTypes&&... Args)
		{
			RegisterCompiledInInfo(std::forward<ArgTypes>(Args)...);
		}
	};
}
