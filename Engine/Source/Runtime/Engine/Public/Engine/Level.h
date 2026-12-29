#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "DObject/Object.h"
#include "DObject/ObjectPtr.h"
#include "DObject/ObjectKey.h"

#include "DObject/AssetPath.h"
#include "EngineAPI.h"
#include "Math/Transform.h"
#include "Engine/TickFunction.h"
#include "Misc/Guid.h"

#include "Level.gen.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	struct FActorSpawnParameters;
	class DEditorActorSubsystem;
	class DWorld;

	// Authored organization for the editor Outliner. An invalid parent denotes the level root.
	DSTRUCT()
	struct FActorFolder
	{
		GENERATED_BODY()

		DPROPERTY()
		FGuid Id;
		DPROPERTY()
		FGuid ParentId;
		DPROPERTY()
		std::string Name;
	};

	// Requested names may be uniquified; required names reject collisions before construction.
	DENUM(ScriptType)
	enum class ESpawnActorNameMode : uint8
	{
		Requested,
		RequiredErrorAndReturnNull,
		RequiredReturnNull
	};

	// A null key leaves visibility entirely to the primitive.
	struct FPrimitiveLevelVisibility
	{
		FObjectKey LevelKey;
		bool bForceHidden = false;
	};

	// Owns the ordered actor set and stable actor names.
	DCLASS()
	class DLevel : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DLevel(const FObjectInitializer& ObjectInitializer);
		ENGINE_API ~DLevel() override;
		ENGINE_API auto PreEditUndo() -> void override;
		ENGINE_API auto PostEditUndo() -> void override;
		using Super::PostEditUndo;
		ENGINE_API auto SpawnActor(DClass* ActorClass, FName InName = FName(), ESpawnActorNameMode NameMode = ESpawnActorNameMode::Requested) -> AActor*;

		template<typename T>
		auto SpawnActor(FName InName = FName(), ESpawnActorNameMode NameMode = ESpawnActorNameMode::Requested) -> T*
		{
			static_assert(std::is_base_of_v<AActor, T>, "T must derive from AActor");
			return static_cast<T*>(SpawnActor(T::StaticClass(), InName, NameMode));
		}

		ENGINE_API auto DestroyActor(AActor* Actor) -> bool;
		// The caller snapshots Level membership. True means admitted, even if a callback removes it.
		ENGINE_API auto AddActor(AActor* Actor) -> bool;
		ENGINE_API auto RemoveActor(AActor* Actor) -> bool;
		ENGINE_API auto DestroyAllActors() -> void;
		ENGINE_API auto ContainsActor(const AActor* Actor) const -> bool;
		ENGINE_API auto FindActorByName(FName Name) const -> AActor*;
		ENGINE_API auto RenameActor(AActor* Actor, FName RequestedName, ESpawnActorNameMode NameMode = ESpawnActorNameMode::Requested,
			ERenameFlags Flags = ERenameFlags::None) -> bool;
		// Includes unpublished preparations and undo-retained objects, not just Actors membership.
		ENGINE_API auto IsActorNameAvailable(FName Name, const AActor* IgnoredActor = nullptr) const -> bool;
		ENGINE_API auto ResolveActorName(FName RequestedName, ESpawnActorNameMode NameMode, const AActor* IgnoredActor = nullptr) const -> FName;
		ENGINE_API auto MakeUniqueActorName(FName RequestedName, const AActor* IgnoredActor = nullptr) const -> FName;
		// Labels are not object identities. Unique editor labels consider published Actors only.
		ENGINE_API auto MakeUniqueActorLabel(const std::string& RequestedLabel, const AActor* IgnoredActor = nullptr,
			std::span<const std::string> ReservedLabels = {}) const -> std::string;
		auto GetActors() const -> const std::vector<TObjectPtr<AActor>>& { return Actors; }
		auto GetActorFolders() const -> const std::vector<FActorFolder>& { return ActorFolders; }

		auto GetInstanceTransform() const -> const FTransform* { return InstanceTransform ? &*InstanceTransform : nullptr; }
		auto GetWorld() const -> DWorld* { return OwningWorld; }
		auto IsVisible() const -> bool { return bIsVisible; }
		auto GetPrimitiveLevelVisibility() const -> FPrimitiveLevelVisibility
		{
			if (!bRequireFullVisibilityToRender) return {};
			return {FObjectKey(this), !bIsVisible};
		}
		ENGINE_API auto ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto Serialize(FStructuredArchive::FRecord& Record) -> void override;
		ENGINE_API auto PostLoad() -> void override;

	private:
		auto SpawnActorInternal(DClass* ActorClass, const FActorSpawnParameters& Parameters) -> AActor*;
		auto FinishActorPublication(AActor* Actor) -> void;
		auto SetInstanceTransform(std::optional<FTransform> Transform) -> void;
		auto RefreshInstanceTransform(AActor& Actor) -> void;
		auto UpdateLevelComponents() -> void;
		auto ClearLevelComponents() -> void;
		auto SetVisible(bool bVisible) -> void;
		auto IncrementalUpdateComponents(uint32 NumComponentsToUpdate, double Deadline = 0) -> void;
		auto RouteActorInitialize(uint32 NumActorsToProcess) -> bool;
		auto IncrementalUnregisterComponents(uint32 NumComponentsToUnregister) -> bool;
		auto EraseActor(AActor* Actor) -> void;
		size_t CurrentActorIndexForIncrementalUpdate = 0;
		size_t RouteActorInitializationIndex = 0;
		size_t CurrentActorIndexForUnregisterComponents = 0;
		bool bAreComponentsCurrentlyRegistered = false;
		bool bIsVisible = false;
		bool bRequireFullVisibilityToRender = false;
		bool bIsBeingRemoved = false;
		auto CanEditActorMembership(const AActor* Actor) const -> bool;
		auto SetOwningWorld(DWorld* World) -> void { OwningWorld = World; ++WorldBindingSerial; }
#if DURIN_WITH_EDITORONLY_DATA
		auto FillMissingActorGuids() -> void;
		bool bFillMissingActorGuidsOnLoad = false;
#endif

		DPROPERTY()
		std::vector<TObjectPtr<AActor>> Actors;

		// Appends extend the indexed prefix lazily. Duplicate display labels are legal.
		mutable std::unordered_map<std::string, size_t> ActorLabelCounts;
		mutable size_t IndexedActorCount = 0;
		void InvalidateActorLabels()
		{
			ActorLabelCounts.clear();
			IndexedActorCount = 0;
		}

		DPROPERTY(EditorOnly)
		std::vector<FActorFolder> ActorFolders;

		DWorld* OwningWorld = nullptr;
		uint64 WorldBindingSerial = 0;
		std::optional<FTransform> InstanceTransform;
		bool bPendingDuplicatePostLoad = false;
		bool bStreamingInstance = false;
		std::optional<std::vector<FObjectKey>> PreUndoActors;
		FTickRegistry TickRegistry;

		friend class AActor;
		friend class DEditorActorSubsystem;
		friend class DWorld;
		friend class DLevelStreaming;
		friend class FWorldPartitionCook;
		friend struct FWorldLevelTestAccess;
		friend class FTickFunction;
		friend class FTickRegistry;
	};

	// Resolves a package-valued level setting to its unique top-level map World.
	// Package redirects are followed, and failure leaves OutLevelPath unchanged.
	ENGINE_API auto ResolveLevelPackage(
		const FPackagePath& PackagePath,
		FSoftObjectPath& OutLevelPath
	) -> std::expected<void, Durin::UnifiedError::FError>;
}
