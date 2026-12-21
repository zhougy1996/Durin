#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "SceneOwnership.h"
#include "RHIFeatureLevel.h"
#include "Engine/EndPlayReason.h"
#include "WorldPartition/WorldPartition.h"
#include "DObject/ObjectPtr.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Level.h"
#include "Engine/WorldSubsystem.h"
#include "Engine/TimerManager.h"
#include "Collision/CollisionTypes.h"
#include "Physics/PhysicsScene.h"

#include "World.gen.h"

namespace Durin
{
	class AActor;
	class DWorldPartition;
	class APawn;
	class AGameMode;
	class APlayerController;
	class DPrimitiveComponent;
	class DInstancedStaticMeshComponent;
	class FSceneInterface;
	class IRendererModule;
	class FGameInputState;
	class DEngine;
	class FStreamableHandle;

	struct FActorSpawnParameters
	{
		FName Name;
		DLevel* OverrideLevel = nullptr;
		AActor* Owner = nullptr;
		ESpawnActorNameMode NameMode = ESpawnActorNameMode::Requested;
	};

	// Distinguishes editor, play-session, and standalone game world behavior.
	enum class EWorldType : uint8
	{
		Editor,
		EditorPreview,
		PIE,
		Game
	};

	struct FWorldInitializationValues
	{
		EWorldType Type = EWorldType::Game;
		DEngine* Host = nullptr;
		// A null renderer leaves this World scene-free.
		IRendererModule* Renderer = nullptr;
		std::optional<ERHIFeatureLevel> FeatureLevel;
	};

	enum class EWorldPlayState : uint8
	{
		Stopped,
		BeginningPlay,
		Playing,
		EndingPlay
	};

	// Requests either lifecycle-only play or one native local-player gameplay session.
	struct FWorldPlayRequest
	{
		DClass* GameModeClass = nullptr;
		AActor* ViewTargetOverride = nullptr;
	};

	// Makes per-tick timing and the optional Engine-owned raw input source explicit.
	struct FWorldTickContext
	{
		float DeltaSeconds = 0.0f;
		const FGameInputState* GameInput = nullptr;
	};

	enum class EPlayerRestartError : uint8
	{
		None,
		NoGameplaySession,
		ControllerUnavailable,
		GameModeUnavailable,
		InvalidPawnClass,
		MissingPlayerStart,
		PawnSpawnFailed,
		PawnPlacementFailed,
		PossessionFailed,
		ViewTargetRejected,
		RestartAborted
	};

	struct FPlayerRestartRequest
	{
		AActor* ViewTargetOverride = nullptr;
	};

	struct FPlayerRestartResult
	{
		EPlayerRestartError Error = EPlayerRestartError::None;
		std::string Message;
		APawn* Pawn = nullptr;

		explicit operator bool() const { return Error == EPlayerRestartError::None; }
	};

	// Owns the active level and drives actor lifetime, play state, ticking, and physics policy.
	DCLASS()
	class DWorld : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DWorld(const FObjectInitializer& ObjectInitializer);
		// Fully qualified native GameMode class for this map. None inherits the project setting.
		DPROPERTY(Edit)
		FName DefaultGameMode;
		~DWorld() override = default;
		auto GetMapAssetBaseClass() const -> DClass* final { return DWorld::StaticClass(); }
		auto GetPrimaryAssetId() const -> FPrimaryAssetId override { return {FPrimaryAssetType(FName("Map")), GetFName()}; }
		ENGINE_API auto CreateWorldPartition() -> DWorldPartition*;
		auto GetWorldPartition() const -> DWorldPartition* { return WorldPartition.Get(); }
		auto GetPersistentLevel() const -> DLevel* { return PersistentLevel.Get(); }
		// Shared by all placements per ordinary update. Startup and mandatory teardown drain synchronously.
		uint32 MaxLevelStreamingWorkPerUpdate = 256;
		ENGINE_API auto UpdateLevelStreaming() -> void;
		// Returns false while Game travel is pending. PIE resolves synchronously.
		ENGINE_API auto PrepareStartupLevels() -> std::expected<bool, std::string>;
		auto GetStreamingLevels() const -> const std::vector<TObjectPtr<DLevelStreaming>>& { return StreamingLevels; }
		ENGINE_API auto AddStreamingLevel(DLevelStreaming* StreamingLevel) -> bool;
		auto GetLevels() const -> const std::vector<TObjectPtr<DLevel>>& { return Levels; }
		ENGINE_API auto PostInitProperties() -> void override;
		ENGINE_API auto InitializePersistentLevel() -> DLevel*;
		ENGINE_API auto ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError> override;
		// Bind the host, role and initial scene before services run. Level activation stays explicit.
		ENGINE_API auto InitWorld(const FWorldInitializationValues& Values = {}) -> bool;
		// Closes admission. The owner still chooses when to end play and release resources.
		ENGINE_API auto BeginTearingDown() -> void;
		// Idempotent. During a World operation cleanup waits for its outer boundary.
		ENGINE_API auto CleanupWorld() -> void;
		auto AreSubsystemsInitialized() const -> bool { return Subsystems.IsInitialized(); }
		template<typename T> requires std::is_base_of_v<DWorldSubsystem, T>
		auto GetSubsystem() const -> T* { return static_cast<T*>(Subsystems.Find(T::StaticClass())); }
		auto GetSubsystem(DClass* Type) const -> DWorldSubsystem* { return static_cast<DWorldSubsystem*>(Subsystems.Find(Type)); }
		ENGINE_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void override;
		ENGINE_API auto BeginDestroy() -> void override;
		auto IsOperationIdle() const -> bool { return Operation == EOperation::Idle; }
		ENGINE_API auto IsReadyForFinishDestroy() -> bool override;
		ENGINE_API auto SpawnActor(DClass* ActorClass, FName InName = FName(), ESpawnActorNameMode NameMode = ESpawnActorNameMode::Requested) -> AActor*;

		template<typename T>
		auto SpawnActor(FName InName = FName(), ESpawnActorNameMode NameMode = ESpawnActorNameMode::Requested) -> T*
		{
			return static_cast<T*>(SpawnActor(T::StaticClass(), InName, NameMode));
		}

		ENGINE_API auto SpawnActor(DClass* ActorClass, const FActorSpawnParameters& Parameters) -> AActor*;
		template<typename T>
		auto SpawnActor(const FActorSpawnParameters& Parameters) -> T*
		{
			return static_cast<T*>(SpawnActor(T::StaticClass(), Parameters));
		}

		ENGINE_API auto DestroyActor(AActor* Actor) -> bool;
		ENGINE_API auto ContainsActor(const AActor* Actor) const -> bool;
		ENGINE_API auto FindActorByName(FName Name) const -> AActor*;
		ENGINE_API auto GetActors() const -> std::vector<TObjectPtr<AActor>>;
		// Stopped hosts attach or suspend their own persistent level without replacing it.
		ENGINE_API auto ActivatePersistentLevel() -> bool;
		ENGINE_API auto DeactivatePersistentLevel() -> bool;
		// Reports rejection, callback failure or interruption after lifecycle requests settle.
		ENGINE_API auto BeginPlay(const FWorldPlayRequest& Request = {}) -> std::expected<void, std::string>;
		ENGINE_API auto Tick(const FWorldTickContext& Context) -> void;
		// During an operation, requests a stop; entered callbacks and the Tick frame finish first.
		ENGINE_API auto EndPlay(EEndPlayReason Reason = EEndPlayReason::Quit) -> void;
		ENGINE_API auto RestartPlayer(const FPlayerRestartRequest& Request = {}) -> FPlayerRestartResult;
		auto HasBegunPlay() const -> bool { return !bBeginningSubsystemPlay && (PlayState == EWorldPlayState::BeginningPlay || PlayState == EWorldPlayState::Playing); }
		auto IsEndingPlay() const -> bool { return PlayState == EWorldPlayState::EndingPlay; }
		// Includes subsystem BeginPlay, before HasBegunPlay becomes true for Actors.
		auto GetPlayState() const -> EWorldPlayState { return PlayState; }
		auto IsShutdownRequested() const -> bool { return Teardown != ETeardown::Live; }
		auto IsPaused() const -> bool { return bPaused; }
		// Finite nonnegative gameplay multiplier, captured once at Tick entry; zero is not pause.
		ENGINE_API auto SetTimeScale(float InTimeScale) -> bool;
		auto GetTimeScale() const -> float { return TimeScale; }
		auto GetTimerManager() -> FTimerManager& { return Timers; }
		auto GetTimerManager() const -> const FTimerManager& { return Timers; }
		ENGINE_API auto SetPaused(bool bInPaused) -> void;
		auto RequestSingleStep() -> void { bSingleStepRequested = true; }
		auto IsPhysicsSimulationEnabled() const -> bool { return bPhysicsSimulationEnabled; }
		auto SetPhysicsSimulationEnabled(bool bEnabled) -> void { bPhysicsSimulationEnabled = bEnabled; }
		auto GetWorldType() const -> EWorldType { return WorldType; }
		auto GetRenderScene() const -> FSceneInterface* { return RenderScene.get(); }
		// Game thread. Publish before queuing scene readers. This does not wait for rendering.
		ENGINE_API auto SendAllEndOfFrameUpdates() -> void;
		// A world is valid without an active level. Editor and runtime callers must handle nullptr.
		auto IsPersistentLevelActive() const -> bool { return !Levels.empty() && Levels.front().Get() == PersistentLevel.Get(); }
		auto GetCurrentLevel() const -> DLevel* { return EditingLevel ? EditingLevel.Get() : (IsPersistentLevelActive() ? GetPersistentLevel() : nullptr); }
		// Select an attached level in an editor world. Returns true when the selection changes.
		ENGINE_API auto SetCurrentLevel(DLevel* Level) -> bool;
		ENGINE_API auto GetGameMode() const -> AGameMode*;
		ENGINE_API auto GetLocalPlayerController() const -> APlayerController*;
		ENGINE_API auto GetDefaultPawn() const -> APawn*;
		auto GetPhysicsScene() -> FPhysicsScene& { return PhysicsScene; }
		auto GetPhysicsScene() const -> const FPhysicsScene& { return PhysicsScene; }
		ENGINE_API auto IsCollisionDebugDrawEnabled() const -> bool;
		ENGINE_API auto SetCollisionDebugDrawEnabled(bool bEnabled) -> void;
		ENGINE_API auto CaptureCollisionDebugSnapshot() const -> FCollisionDebugSnapshot;
		ENGINE_API auto LineTraceSingleByChannel(
			FHitResult& OutHit,
			const FVector3& Start,
			const FVector3& End,
			ECollisionChannel TraceChannel,
			const FCollisionQueryParams& QueryParams = {},
			const FCollisionResponseParams& ResponseParams = {}) const -> bool;
		ENGINE_API auto SweepSingleByChannel(
			FHitResult& OutHit,
			const FCollisionShape& Shape,
			const FTransform& StartTransform,
			const FVector3& Delta,
			ECollisionChannel TraceChannel,
			const FCollisionQueryParams& QueryParams = {},
			const FCollisionResponseParams& ResponseParams = {}) const -> bool;
		ENGINE_API auto OverlapMultiByChannel(
			std::vector<FOverlapResult>& OutOverlaps,
			const FCollisionShape& Shape,
			const FTransform& Transform,
			ECollisionChannel TraceChannel,
			const FCollisionQueryParams& QueryParams = {},
			const FCollisionResponseParams& ResponseParams = {}) const -> bool;

	private:
		friend class DEngine;
		friend class DLevelStreaming;
		friend class DWorldPartition;
		friend class DEditorEngine;
		ENGINE_API auto MountEditorLevel(DLevelStreaming& Entry, DWorld& Source) -> bool;
		auto AddStreamingLevelToWorld(DLevelStreaming& Entry, uint32& Remaining) -> bool;
		auto FinishPendingLevelRemovals() -> void;
		auto RetireStreamingLevels() -> void;
		uint64 StreamingActivationOrder = 0;
		DPROPERTY()
		std::vector<TObjectPtr<DLevelStreaming>> StreamingLevels;

		DPROPERTY(Transient)
		std::vector<TObjectPtr<DLevel>> Levels;
		auto AddToWorld(DLevel* Level, uint32& Remaining, DLevelStreaming* Placement = nullptr, DLevel* Before = nullptr) -> bool;
		auto RemoveFromWorld(DLevel* Level, uint32& Remaining) -> bool;
		ENGINE_API auto AddLevelMembership(DLevel* Level, DLevel* Before = nullptr) -> void;
		ENGINE_API auto RemoveLevelMembership(DLevel* Level) -> void;
		friend struct FWorldLevelTestAccess;
		auto ResolveSpawnLevel(const FActorSpawnParameters& Parameters) const -> DLevel*;
		ENGINE_API auto SpawnActorInternal(DClass* ActorClass, const FActorSpawnParameters& Parameters, bool bDispatchBeginPlay) -> AActor*;
		TWeakObjectPtr<DEngine> HostEngine;
		struct FNativeGameplaySession
		{
			TObjectPtr<AGameMode> GameMode;
			TObjectPtr<APlayerController> LocalPlayerController;
			TObjectPtr<APawn> DefaultPawn;
			std::vector<TObjectPtr<AActor>> RuntimeActors;
		};

		auto OnActorDestroyed(AActor* Actor) -> void;
		auto ClearPendingGameplayIntent() -> void;
		auto CanContinueTicking(const DLevel* Level) const -> bool;

		// A world may intentionally have no active level during project transitions.
		DPROPERTY()
		TObjectPtr<DLevel> PersistentLevel;
		DPROPERTY()
		TObjectPtr<DWorldPartition> WorldPartition;
		friend class FWorldPartitionCook;

		DPROPERTY(Transient)
		TObjectPtr<DLevel> EditingLevel;
		// The adopted World keeps the map resident through temporary suspension.
		std::shared_ptr<FStreamableHandle> LevelResidency;
		TStrongObjectPtr<DWorld> PackageWorldResidency;
		friend class FMapChangeHandler;

		FScenePtr RenderScene;
		friend class DInstancedStaticMeshComponent;
		// Non-owning. Components cancel before unregistering or rebuilding their proxy.
		std::unordered_set<DPrimitiveComponent*> PendingRenderStateUpdates;
		std::unordered_set<DInstancedStaticMeshComponent*> PendingInstanceUpdates;
		EWorldType WorldType = EWorldType::Game;
		EWorldPlayState PlayState = EWorldPlayState::Stopped;
		bool bPaused = false;
		float TimeScale = 1.0f;
		bool bSingleStepRequested = false;
		bool bPhysicsSimulationEnabled = true;
		std::optional<FNativeGameplaySession> GameplaySession;
		struct FComponentOverlapNotification
		{
			TObjectKey<DPrimitiveComponent> First;
			TObjectKey<DPrimitiveComponent> Second;
			bool bBegin;
			// Set only for the first or last component pair between distinct owning Actors.
			TObjectKey<AActor> FirstActor;
			TObjectKey<AActor> SecondActor;
		};
		std::vector<FComponentOverlapNotification> PendingOverlapNotifications;
		auto DispatchOverlapNotifications() -> void;
		friend class DPrimitiveComponent;
		FPhysicsScene PhysicsScene;
		FWorldSubsystemCollection Subsystems;
		FTimerManager Timers;
		// Structural mutation commits only between complete World operations.
		enum class EOperation : uint8 { Idle, Initializing, BeginningPlay, Ticking, EndingPlay, ChangingLevel, ShuttingDown, RestartingPlayer, Streaming };
		class FOperationScope;
		EOperation Operation = EOperation::Idle;
		enum class ETeardown : uint8 { Live, Closing, CleanupPending, Cleaned };
		ETeardown Teardown = ETeardown::Live;
		std::optional<EEndPlayReason> PendingEndPlayReason;
		bool bBeginningSubsystemPlay = false;
		auto CanDispatchSubsystems() const -> bool;
		auto FinishOperation() -> void;
		auto BeginPlayInternal(const FWorldPlayRequest& Request) -> std::expected<void, std::string>;
		auto EndPlayInternal(EEndPlayReason Reason) -> void;
		auto DeactivatePersistentLevelInternal() -> void;
		friend class FWorldSubsystemCollection;
		friend class FTimerManager;


		friend class DLevel;
		friend class FTickRegistry;
	};
} // namespace Durin
