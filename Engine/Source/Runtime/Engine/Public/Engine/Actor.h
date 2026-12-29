#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"

#include "EngineAPI.h"
#include "Engine/EndPlayReason.h"
#include "DObject/ObjectPtr.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Delegates/Delegate.h"
#include "Components/SceneComponent.h"
#include "Engine/TickFunction.h"
#include "Engine/ActorConstruction.h"
#include "Misc/Guid.h"
#include "Math/Box.h"

#include "Actor.gen.h"

namespace Durin
{
	enum class EDuplicateMode : uint8;
	class DActorComponent;
	struct FMinimalViewInfo;
	class DLevel;
	class FScopedSuspendRerunConstructionScripts;

	enum class EActorPlayState : uint8
	{
		NotBegun,
		BeginningPlay,
		Playing,
		EndingPlay
	};

	enum class EActorDestructionState : uint8
	{
		Alive,
		Requested,
		Destroying
	};

	// Owns a root scene component plus default and runtime-added component lifecycles.
	DCLASS(ScriptType)
	class AActor : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit AActor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

		ENGINE_API ~AActor() override;
		ENGINE_API auto GetLevel() const -> DLevel*;
		auto GetOwner() const -> AActor* { return GameplayOwner.Get(); }

		// Human-readable editor label; legacy objects without a label use their object name.
		DFUNCTION(ScriptCallable)
		ENGINE_API auto GetActorLabel() const -> std::string;
		// Mechanism only. Editor callers use the Actor subsystem for admission and history.
		ENGINE_API auto SetActorLabel(const std::string& Label) -> bool;
		// Preparation before Level admission, without recording an ordinary edit.
		ENGINE_API auto SetInitialActorLabel(const std::string& Label) -> bool;

		// Internal ownership hooks used by component creation and destruction paths.
		ENGINE_API auto ResetOwnedComponents() -> void;
		ENGINE_API auto AddOwnedComponent(DActorComponent* Component) -> void;
		ENGINE_API auto RemoveOwnedComponent(DActorComponent* Component) -> void;

		// Only for internal use, should be called by DActorComponent functions
		auto RemoveInstanceComponent(DActorComponent* Component) -> void;

		FORCEINLINE auto GetRootComponent() const -> DSceneComponent* { return RootComponent; }

		ENGINE_API auto SetRootComponent(DSceneComponent* InRootComponent) -> bool;
		ENGINE_API auto AddInstanceComponent(DClass* ComponentClass, FName InName = FName()) -> DActorComponent*;
		ENGINE_API auto RenameComponent(DActorComponent* Component, FName RequestedName) -> bool;
		ENGINE_API auto DestroyInstanceComponent(DActorComponent* Component) -> bool;
		// Editor structural history retains the same object while it is absent. Removal
		// tears down registration/creation and attachments without marking it as garbage;
		// restoration publishes prepared fields without automatic attachment or root selection.
		// Gameplay, default subobjects and generated components are not admitted.
		ENGINE_API auto SetInstanceComponentPresence(DActorComponent* Component, bool bPresent, bool bRegister = true,
			size_t InstanceIndex = std::numeric_limits<size_t>::max()) -> bool;
		ENGINE_API auto IsInstanceComponent(const DActorComponent* Component) const -> bool;
		ENGINE_API auto OwnsComponent(const DActorComponent* Component) const -> bool;

		ENGINE_API auto GetActorTransform() const -> FTransform;
		ENGINE_API virtual auto GetActorEyesViewPoint(FVector3& Location, FQuat& Rotation) const -> void;
		ENGINE_API virtual auto CalcCamera() const -> FMinimalViewInfo;
		ENGINE_API auto SetActorTransform(const FTransform& InTransform) -> bool;
		// Only the root sweeps. Attached components follow its accepted world transform.
		ENGINE_API auto SetActorLocation(const FVector3& InLocation, bool bSweep = false, FHitResult* OutHit = nullptr) -> bool;
		ENGINE_API auto AddActorWorldOffset(const FVector3& Delta, bool bSweep = false, FHitResult* OutHit = nullptr) -> void;
		auto IsHidden() const -> bool { return bHidden; }
		// Assigns bHidden only; use SetActorHiddenInGame to synchronize components.
		ENGINE_API auto SetHidden(bool bInHidden) -> void;
		ENGINE_API virtual auto SetActorHiddenInGame(bool bNewHidden) -> void;

		ENGINE_API auto AttachToActor(AActor* ParentActor, EAttachmentTransformRule Rule = EAttachmentTransformRule::KeepWorld) -> bool;
		ENGINE_API auto DetachFromActor(EDetachmentTransformRule Rule = EDetachmentTransformRule::KeepWorld) -> bool;
		ENGINE_API auto GetAttachParentActor() const -> AActor*;
		auto GetIsSpatiallyLoaded() const -> bool { return bIsSpatiallyLoaded; }
		ENGINE_API auto SetIsSpatiallyLoaded(bool bSpatial) -> void;
		ENGINE_API virtual auto GetStreamingBounds(const ITargetPlatform* Target = nullptr) const -> FBox;
		auto GetActorGuid() const -> FGuid { return ActorGuid; }
		auto GetFolderId() const -> FGuid { return FolderId; }
		ENGINE_API auto DispatchBeginPlay() -> void;
		ENGINE_API auto RouteEndPlay(EEndPlayReason Reason) -> void;
		using FActorOverlapEvent = TMulticastDelegate<void(AActor&, TObjectKey<AActor>)>;
		FActorOverlapEvent OnActorBeginOverlap;
		FActorOverlapEvent OnActorEndOverlap;
		virtual auto NotifyActorBeginOverlap(TObjectKey<AActor> OtherActor) -> void {}
		virtual auto NotifyActorEndOverlap(TObjectKey<AActor> OtherActor) -> void {}
		ENGINE_API auto IsOverlappingActor(const AActor* OtherActor) const -> bool;
		ENGINE_API virtual auto BeginPlay() -> void;
		ENGINE_API virtual auto Tick(float DeltaSeconds) -> void;
		ENGINE_API virtual auto EndPlay(EEndPlayReason Reason) -> void;
		ENGINE_API auto BeginDestroy() -> void override;
		ENGINE_API auto Serialize(FStructuredArchive::FRecord& Record) -> void override;
		ENGINE_API auto PostLoad() -> void override;
		ENGINE_API auto Modify(bool bAlwaysMarkDirty = true) -> bool override;
		ENGINE_API auto CanEditChange(const FProperty* Property) const -> bool override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		ENGINE_API auto PreEditUndo() -> void override;
		ENGINE_API auto PostEditUndo() -> void override;
		ENGINE_API auto PostEditUndo(std::shared_ptr<ITransactionObjectAnnotation> Annotation) -> void override;
		ENGINE_API auto FindOrCreateTransactionAnnotation() const -> std::shared_ptr<ITransactionObjectAnnotation> override;
		auto HasBegunPlay() const -> bool { return PlayState != EActorPlayState::NotBegun; }
		auto IsBeginningPlay() const -> bool { return PlayState == EActorPlayState::BeginningPlay; }
		auto IsEndingPlay() const -> bool { return PlayState == EActorPlayState::EndingPlay; }
		auto IsBeingDestroyed() const -> bool { return DestructionState != EActorDestructionState::Alive; }
		DPROPERTY(Edit, Category = "Tick", MetaData = "AdvancedDisplay=true")
		FActorTickFunction PrimaryActorTick;

		auto IsActorTickEnabled() const -> bool { return PrimaryActorTick.IsTickFunctionEnabled(); }
		auto SetActorTickEnabled(bool bEnabled) -> void { PrimaryActorTick.SetTickFunctionEnable(bEnabled); }
		// Returns every currently live component. Mutation invalidates iterators and references.
		auto GetComponents() const -> const std::vector<TObjectPtr<DActorComponent>>& { return OwnedComponents; }
		// Invalidates cached membership, order and creation methods, including reconstruction.
		auto GetComponentRevision() const -> uint64 { return ComponentRevision; }
		// Returns an explicit frozen entry set for mutation-capable callback boundaries.
		ENGINE_API auto GetComponentsSnapshot() const -> std::vector<TObjectPtr<DActorComponent>>;
		// Returns persistent native and instance-authored components only.
		auto GetInstanceComponents() const -> const std::vector<TObjectPtr<DActorComponent>>& { return InstanceComponents; }
		ENGINE_API auto RerunConstructionScripts() -> bool;
		ENGINE_API auto DestroyConstructedComponents() -> void;
		// Stable keys supplement UE's API until template/archetype identity is available.
		ENGINE_API auto AddComponentByClass(DClass* ComponentClass, bool bManualAttachment,
			const FTransform& RelativeTransform, bool bDeferredFinish = false,
			const FActorGeneratedComponentKey& Key = {}, FName RequestedName = {}) -> DActorComponent*;
		ENGINE_API auto FinishAddComponent(DActorComponent* Component, bool bManualAttachment,
			const FTransform& RelativeTransform) -> void;
		auto IsRunningConstructionScript() const -> bool { return bRunningConstructionScript; }
		ENGINE_API auto FindGeneratedComponent(const FActorGeneratedComponentKey& Key) const -> DActorComponent*;
		ENGINE_API auto GetGeneratedComponentKey(const DActorComponent* Component, FActorGeneratedComponentKey& Key) const -> bool;
		auto GetConstructionGeneration() const -> uint64 { return NativeConstructionGeneration; }
		auto GetConstructionError() const -> const std::string& { return NativeConstructionError; }

		template<typename T>
		auto FindComponentByExactClass() const -> T*
		{
			static_assert(std::is_base_of<DActorComponent, T>::value, "T must be derived from DActorComponent");
			for (const TObjectPtr<DActorComponent>& ComponentPtr : OwnedComponents)
			{
				DActorComponent* Component = ComponentPtr.Get();
				if (!Component)
				{
					continue;
				}
				if (Component->GetClass() == T::StaticClass())
				{
					return static_cast<T*>(Component);
				}
			}
			return nullptr;
		}

		template<typename T>
		auto FindComponentByClass() const -> T*
		{
			static_assert(std::is_base_of<DActorComponent, T>::value, "T must be derived from DActorComponent");
			for (const TObjectPtr<DActorComponent>& ComponentPtr : OwnedComponents)
			{
				DActorComponent* Component = ComponentPtr.Get();
				if (!Component)
				{
					continue;
				}
				if (auto* CastedComponent = Cast<T>(Component))
				{
					return CastedComponent;
				}
			}
			return nullptr;
		}

		template<typename T>
		auto GetComponents(std::vector<T*>& OutComponents) const -> void
		{
			static_assert(std::is_base_of<DActorComponent, T>::value, "T must be derived from DActorComponent");
			OutComponents.clear();
			for (const TObjectPtr<DActorComponent>& ComponentPtr : OwnedComponents)
			{
				DActorComponent* Component = ComponentPtr.Get();
				if (auto* CastedComponent = Cast<T>(Component)) OutComponents.push_back(CastedComponent);
			}
		}

		template<typename T>
		auto FindComponentsByClass() const -> std::vector<T*>
		{
			std::vector<T*> FoundComponents;
			GetComponents(FoundComponents);
			return FoundComponents;
		}

	private:
		// Unserialized hint only. The owning Level verifies the slot after edits or duplication.
		size_t LevelActorIndex = 0;
		uint64 ComponentRevision = 1;
		TWeakObjectPtr<AActor> GameplayOwner;
		struct FGeneratedComponentRecord
		{
			FActorGeneratedComponentKey Key;
			TObjectPtr<DActorComponent> Component;
		};

		auto InitializeDefaults() -> void;
		auto NotifyComponentsVisibilityChanged() -> void;
		auto ExecuteConstruction(const FTransform& Transform, const class FComponentInstanceDataCache& InstanceData) -> bool;
		auto RerunConstructionScriptsImpl(const class FActorTransactionAnnotation* Annotation) -> bool;
		auto CompleteTransactionRestore(const class FActorTransactionAnnotation* Annotation) -> void;
		auto ValidateComponentOwnership() const -> void;
		auto MakeUniqueComponentName(FName RequestedName, const DActorComponent* IgnoredComponent = nullptr) const -> FName;
		auto IncrementalRegisterComponents(uint32 NumComponentsToRegister, double Deadline = 0) -> bool;
		auto RegisterTickFunction(DLevel* Level) -> void;
		auto UnregisterAllComponents() -> void;
		auto UnregisterTickFunction() -> void;

	protected:
		// Gather live dependencies without running gameplay callbacks. The registry owns execution.
		virtual auto GatherTickPrerequisites(std::vector<FTickFunction*>& Out) const -> void {}
		DPROPERTY()
		std::string ActorLabel;

		DPROPERTY(EditorOnly, Edit, Category = "World Partition")
		bool bIsSpatiallyLoaded = true;

		DPROPERTY(EditorOnly)
		FGuid ActorGuid;

		DPROPERTY(EditorOnly)
		FGuid FolderId;

		// Persistent script/application markers, independent of mutable display labels.
		DPROPERTY(Edit, Category = "Actor", MetaData = "AdvancedDisplay=true")
		std::vector<FName> Tags;

		// Called exactly once after Level accepts destruction and before EndPlay or component teardown.
		ENGINE_API virtual auto OnActorDestroyed() -> void;
		// Native construction notification. Recreated components are immediately actor-owned.
		// Override when construction creates native state that object duplication cannot copy.
		virtual auto RequiresConstructionOnPIEDuplicate() const -> bool { return false; }
		auto IsPendingDuplicatePostLoad() const -> bool { return PendingDuplicateMode.has_value(); }
		ENGINE_API virtual auto OnConstruction(const FTransform& Transform) -> void;

		template<typename T>
		auto CreateDefaultComponent(const FName& InComponentName = FName()) -> T*
		{
			static_assert(std::is_base_of<DActorComponent, T>::value, "T must be derived from DActorComponent");
			const EObjectConstructionPurpose ComponentPurpose = IsClassDefaultObject()
				? EObjectConstructionPurpose::ClassDefaultSubobject
				: GetConstructionPurpose();
			T* Component = NewObject<T>(this, InComponentName, EObjectFlags::NoFlags, ComponentPurpose);
			Component->SetCreationMethod(EComponentCreationMethod::Native);
			AddOwnedComponent(Component);
			return Component;
		}

		// Root component supplies the actor transform and attachment endpoint.
		DPROPERTY()
		TObjectPtr<DSceneComponent> RootComponent;

		// Every currently live component owned by this actor; never serialized.
		DPROPERTY(Transient, NonTransactional)
		std::vector<TObjectPtr<DActorComponent>> OwnedComponents;

		// Runtime-added subset used for explicit instance-component management.
		DPROPERTY()
		std::vector<TObjectPtr<DActorComponent>> InstanceComponents;

		std::vector<FGeneratedComponentRecord> GeneratedComponents;

		DPROPERTY()
		bool bHidden = false;

		EActorPlayState PlayState = EActorPlayState::NotBegun;
		EActorDestructionState DestructionState = EActorDestructionState::Alive;
		std::optional<EEndPlayReason> PendingEndPlayReason;
		std::optional<EDuplicateMode> PendingDuplicateMode;
		uint64 NativeConstructionGeneration = 0;
		bool bNativeConstructionRunning = false;
		bool bRunningConstructionScript = false;
		bool bExecutingConstruction = false;
		const class FComponentInstanceDataCache* ConstructionInstanceData = nullptr;
		bool bNativeConstructionRequested = false;
		uint32 ConstructionSuspensionDepth = 0;
		std::unique_ptr<FScopedSuspendRerunConstructionScripts> EditConstructionSuspension;
		std::string NativeConstructionError;

		friend struct FActorTickFunction;
		friend class DActorComponent;
		friend class DWorld;
		friend class DLevel;
		friend class DEditorActorSubsystem;
		friend class FScopedSuspendRerunConstructionScripts;
	};
} // namespace Durin
