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
	class APostProcessVolume;
	struct FSceneView;
	class DWorldPartition;
	class AGameMode;
	class AGameState;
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
		// Applied to the native root before construction scripts and BeginPlay.
		std::optional<FTransform> Transform;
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
		Starting, // Creating gameplay roles before the subsystem BeginPlay batch.
		WaitingForBeginPlay,
		DispatchingBeginPlay,
		Playing
	};

	// Makes per-tick timing and the optional Engine-owned raw input source explicit.
	struct FWorldTickContext
	{
		float DeltaSeconds = 0.0f;
		const FGameInputState* GameInput = nullptr;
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
		// Milliseconds shared by ordinary streaming updates across all placements in this World.
		double LevelStreamingActorsUpdateTimeLimit = 5.0;
		double LevelStreamingUnregisterComponentsTimeLimit = 1.0;
		// The engine advances Game and PIE streaming after Tick. Standalone hosts call this explicitly.
		ENGINE_API auto UpdateLevelStreaming() -> void;
		// Returns false while Game travel is pending. PIE resolves synchronously.
		ENGINE_API auto PrepareStartupLevels() -> std::expected<bool, std::string>;
		auto GetLevelPlacements() const -> const std::vector<TObjectPtr<DLevelPlacement>>& { return LevelPlacements; }
		ENGINE_API auto AddLevelPlacement(DLevelPlacement* Placement) -> bool;
		auto GetLevels() const -> const std::vector<TObjectPtr<DLevel>>& { return Levels; }
		ENGINE_API auto AddPostProcessVolume(APostProcessVolume& Volume) -> void;
		ENGINE_API auto RemovePostProcessVolume(APostProcessVolume& Volume) -> void;
		ENGINE_API auto AddPostProcessingSettings(const FVector3& ViewLocation, FSceneView& View) const -> void;
		ENGINE_API auto PostInitProperties() -> void override;
		ENGINE_API auto InitializePersistentLevel() -> DLevel*;
		ENGINE_API auto ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError> override;
		// Initialize services and attach the persistent level for the lifetime of this World.
		ENGINE_API auto InitWorld(const FWorldInitializationValues& Values = {}) -> bool;
		// Closes admission. The owner still chooses when to end play and release resources.
		ENGINE_API auto BeginTearingDown() -> void;
		ENGINE_API auto FlushLevelStreamingForShutdown() -> void;
		// Release resources after the owner has ended play.
		ENGINE_API auto CleanupWorld() -> void;
		// Dependencies can be found during population, before the World is ready to tick or attach levels.
		auto HasEverBeenInitialized() const -> bool { return bHasEverBeenInitialized; }
		auto AreSubsystemsInitialized() const -> bool { return Subsystems.IsInitialized() && !Subsystems.IsPopulating(); }
		template<typename T> requires std::is_base_of_v<DWorldSubsystem, T>
		auto GetSubsystem() const -> T* { return static_cast<T*>(Subsystems.Find(T::StaticClass())); }
		auto GetSubsystem(DClass* Type) const -> DWorldSubsystem* { return static_cast<DWorldSubsystem*>(Subsystems.Find(Type)); }
		ENGINE_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void override;
		ENGINE_API auto BeginDestroy() -> void override;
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
		// A null class starts the lifecycle without a game mode or player.
		// Success starts the World lifecycle. The mode may defer Actor BeginPlay.
		// After an admitted startup fails the host must retire this World.
		ENGINE_API auto TryStartPlay(DClass* GameModeClass = nullptr) -> std::expected<void, std::string>;
		ENGINE_API auto Tick(const FWorldTickContext& Context) -> void;
		// Synchronous. Call from the owner once gameplay callbacks have returned.
		ENGINE_API auto EndPlay(EEndPlayReason Reason = EEndPlayReason::Quit) -> void;
		// During the initial Actor pass, nested spawns and overlaps already participate in play.
		auto IsActorPlayActive() const -> bool { return PlayState == EWorldPlayState::DispatchingBeginPlay || HasBegunPlay(); }
		auto HasBegunPlay() const -> bool { return PlayState == EWorldPlayState::Playing; }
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
		auto IsGameWorld() const -> bool { return WorldType == EWorldType::Game || WorldType == EWorldType::PIE; }
		auto GetRenderScene() const -> FSceneInterface* { return RenderScene.get(); }
		// Game thread. Publish before queuing scene readers. This does not wait for rendering.
		ENGINE_API auto SendAllEndOfFrameUpdates() -> void;
		// Uninitialized assets and cleaned Worlds have no current level.
		auto GetCurrentLevel() const -> DLevel* { return EditingLevel ? EditingLevel.Get() : (Levels.empty() ? nullptr : Levels.front().Get()); }
		// Mount an authored placement before selecting its level in an editor World.
		ENGINE_API auto MountEditorLevel(DLevelPlacement& Entry, DWorld& Source) -> bool;
		// Select an attached level in an editor world. Returns true when the selection changes.
		ENGINE_API auto SetCurrentLevel(DLevel* Level) -> bool;
		ENGINE_API auto GetGameMode() const -> AGameMode*;
		ENGINE_API auto GetGameState() const -> AGameState*;
		ENGINE_API auto GetLocalPlayerController() const -> APlayerController*;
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
		struct FVolumeEntry
		{
			TWeakObjectPtr<APostProcessVolume> Owner;
			double Size;
		};
		std::vector<FVolumeEntry> PostProcessVolumes;
		friend class DEngine;
		friend class DLevelStreaming;
		auto HasStreamingContent() const -> bool { return WorldPartition || !LevelPlacements.empty(); }
		auto RetireStreamingLevels() -> void;
		// Registration and streaming callbacks can update other Worlds, but cannot reenter this one.
		bool bUpdatingLevels = false;
		DPROPERTY()
		std::vector<TObjectPtr<DLevelPlacement>> LevelPlacements;
		DPROPERTY(Transient, NonTransactional)
		std::vector<TObjectPtr<DWorldPartitionLevelStreaming>> ParticipatingCells;
		uint32 CellActivationsThisFrame = 0;

		DPROPERTY(Transient)
		std::vector<TObjectPtr<DLevel>> Levels;
		double AddToWorldTime = 0;
		double RemoveFromWorldTime = 0;
		auto CanAddToWorld() const -> bool { return AddToWorldTime < LevelStreamingActorsUpdateTimeLimit; }
		auto CanRemoveFromWorld() const -> bool
		{
			return LevelStreamingUnregisterComponentsTimeLimit <= 0 || RemoveFromWorldTime < LevelStreamingUnregisterComponentsTimeLimit;
		}
		auto AddToWorld(DLevel* Level, bool bConsiderTimeLimit = false) -> void;
		auto RemoveFromWorld(DLevel* Level, bool bAllowIncrementalRemoval = false) -> void;
		auto FinishLevelRemoval(DLevel* Level) -> void;
		ENGINE_API auto AddLevelMembership(DLevel* Level) -> void;
		ENGINE_API auto RemoveLevelMembership(DLevel* Level) -> void;
		friend struct FWorldLevelTestAccess;
		auto ResolveSpawnLevel(const FActorSpawnParameters& Parameters) const -> DLevel*;
		friend class AGameMode;
		TWeakObjectPtr<DEngine> HostEngine;
		auto OnActorDestroyed(AActor* Actor) -> void;
		auto ClearPendingGameplayIntent() -> void;

		// A world may intentionally have no active level during project transitions.
		DPROPERTY()
		TObjectPtr<DLevel> PersistentLevel;
		DPROPERTY()
		TObjectPtr<DWorldPartition> WorldPartition;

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
		DPROPERTY(Transient, NonTransactional)
		TObjectPtr<AGameMode> AuthorityGameMode;
		TWeakObjectPtr<AGameState> GameState;
		TWeakObjectPtr<APlayerController> LocalPlayerController;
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
		static void DetachPendingRenderStates(std::span<DObject* const> Objects);
		FPhysicsScene PhysicsScene;
		FWorldSubsystemCollection Subsystems;
		FTimerManager Timers;
		bool bInTick = false;
		auto IsIdle() const -> bool { return !bInTick && !bUpdatingLevels; }
		// Explicit garbage marking can precede BeginDestroy and host teardown.
		auto IsLive() const -> bool { return !IsShutdownRequested() && !IsPendingKill(); }
		// Only initialized Worlds have scene levels. No work starts during root registration.
		auto CanRun() const -> bool { return !Levels.empty() && IsLive() && IsIdle(); }
		auto HasEnteredBeginPlay() const -> bool { return PlayState != EWorldPlayState::Stopped && PlayState != EWorldPlayState::Starting; }
		enum class ETeardown : uint8 { Live, Closing, Cleaned };
		bool bHasEverBeenInitialized = false;
		ETeardown Teardown = ETeardown::Live;
		auto SetGameMode(DClass* GameModeClass) -> std::expected<void, std::string>;
		auto SpawnPlayActor() -> std::expected<void, std::string>;
		auto BeginPlay() -> void;
		auto NotifyBeginPlay() -> void;
		auto AttachPersistentLevel() -> bool;
		friend class FWorldSubsystemCollection;
		friend class FTimerManager;


		friend class DLevel;
		friend class FTickRegistry;
	};
} // namespace Durin
