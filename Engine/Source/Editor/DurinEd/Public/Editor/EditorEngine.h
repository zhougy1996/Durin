#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"
#include "EditorModeManager.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Engine.h"
#include "Delegates/Delegate.h"
#include "Engine/HostStartup.h"
#include "Editor/EditorSubsystem.h"
#include "AssetDefinition/AssetOpenTypes.h"
#include "Transactions/Transactor.h"

#include "EditorEngine.gen.h"

namespace Durin
{
	class DLevel;
	class DLevelStreaming;
}

namespace Durin
{
	class FNotificationManager;
	struct FGlobalPlayWorldActions;
	struct FPlayWorldBindings;

	// Derived host admission; individual tools, documents and transactions retain their own vetoes.
	struct FEditorCapabilities
	{
		bool bTick = false;
		bool bRunTools = false;
		bool bEditWorld = false;
		bool bPresentWorkspace = false;
	};

	// Tracks the lifecycle transition of a play-in-editor session.
	enum class EPlayState : uint8
	{
		Stopped,
		Starting,
		Playing,
		Paused,
		Stopping
	};

	// Selects the initial player viewpoint for a play-in-editor session.
	enum class EPlayStartLocation : uint8
	{
		LevelStart,
		EditorCamera
	};

	// Selects whether play renders in the editor or a separate window.
	enum class EPlayDestination : uint8
	{
		EmbeddedViewport,
		NewWindow
	};

	// Tracks editor Play ownership of the native mouse independently of Play state.
	enum class EMouseCaptureState : uint8
	{
		Released,
		Captured,
		Suspended
	};

	// Describes the source world, viewpoint, and physics policy for starting play.
	struct FPlayRequest
	{
		DLevel* SourceLevel = nullptr;
		EPlayStartLocation StartLocation = EPlayStartLocation::LevelStart;
		EPlayDestination Destination = EPlayDestination::EmbeddedViewport;
		FVector3 CameraLocation{0.0};
		FVector3 CameraTarget{1.0, 0.0, 0.0};
		bool bSimulatePhysics = true;
		std::optional<DClass*> GameMode;
	};
}

namespace Durin
{
	enum class EMapChangeType : uint8 { TearDownWorld, LoadMap, NewMap, CloseMap, SaveMapAs };
	class DWorld;
	class AActor;
	class DObject;
	class DPackage;
	class FSceneViewport;
	class FViewportClient;
	class FRenderCommandFence;
	class MWindow;
	class FGenericWindow;
	struct FPackageReloadRequest;
	struct FEditorEngineTestAccess;
	class IMainFrameModule;

	// Owns editor services and coordinates editor and play-world lifetimes.
	DCLASS(NoClassDefaultObject)
	class DEditorEngine : public DEngine
	{
		GENERATED_BODY()
	public:
		DURINED_API explicit DEditorEngine(const FObjectInitializer& ObjectInitializer);
		DURINED_API ~DEditorEngine() override;
		// Launch and headless hosts retain the engine until shutdown completes.
		// Construction alone never changes the process editor.
		// Explicit one-shot publication; Init and subsystem initialization require it.
		DURINED_API auto ActivateEditor() -> bool;
		auto GetInitialWorldType() const -> EWorldType override { return EWorldType::Editor; }
		DURINED_API auto Init(const FEngineInitContext& Context) -> bool override;
		DURINED_API auto Start() -> bool override;
		DURINED_API auto Tick(float DeltaSeconds, bool bIdleMode) -> void override;
		auto GetStartupState() const -> EHostStartupState override { return StartupState; }
		DURINED_API auto QueryAutomationStartup(std::string& OutError) const -> EHostStartupState;
		// The presenter reports the window containing the current offscreen scene image.
		auto SetSceneCompositionWindow(const std::shared_ptr<MWindow>& Window) -> void { SceneCompositionWindow = Window; }
		DURINED_API auto GetCapabilities() const -> FEditorCapabilities;
		auto GetStartupError() const -> const std::string& override { return StartupError; }
		DURINED_API auto PreExit() -> void override;
		DURINED_API auto BeginDestroy() -> void override;
		DURINED_API auto PreparePackageReload(FPackageReloadRequest& Request) -> bool;
		auto GetTransactor() const -> DTransactor* { return Trans.Get(); }
		DURINED_API auto BeginTransaction(std::string_view Description) -> int32;
		DURINED_API auto BeginTransaction(std::string_view Context, std::string_view Description, DObject* PrimaryObject = nullptr) -> int32 override;
		DURINED_API auto EndTransaction() -> int32 override;
		DURINED_API auto CancelTransaction(int32 StartIndex = 0) -> void override;
		DURINED_API auto CanTransact() const -> bool override;
		DURINED_API auto CanReplayTransactions() const -> bool;
		DURINED_API auto GetEditorSubsystem(DClass* Type) const -> DEditorSubsystem*;
		template<typename T> requires std::is_base_of_v<DEditorSubsystem, T>
		auto GetEditorSubsystem() const -> T* { return static_cast<T*>(EditorSubsystems.Find(T::StaticClass())); }
		auto AreEditorSubsystemsInitialized() const -> bool { return EditorSubsystems.IsInitialized(); }
		auto AreEditorSubsystemsUpdating() const -> bool { return EditorSubsystems.IsPopulating(); }
		// After module load batches and before consumers run; never called by ordinary Tick.
		DURINED_API auto AddRegisteredEditorSubsystems() -> void;
		DURINED_API auto AddEditorSubsystem(DClass* Type) -> DEditorSubsystem*;
		DURINED_API auto RemoveEditorSubsystem(DClass* Type) -> void;
		// Called by a stopping provider before releasing its registration tokens.
		DURINED_API auto RemoveEditorSubsystems(FName Provider) -> void;
		DURINED_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void override;
		// MainFrame phase: after transaction event publication and before notification drawing.
		DURINED_API auto GetNotificationManager() -> FNotificationManager&;
		DURINED_API auto StartPlaySession(DLevel* SourceLevel, std::string* OutError = nullptr) -> bool;
		DURINED_API auto StartPlaySession(const FPlayRequest& Request, std::string* OutError = nullptr) -> bool;
		// Queues a stop. The session remains active until the editor finishes ticking Worlds.
		DURINED_API auto RequestStopPlaySession() -> void;
		DURINED_API auto SetPlaySessionPaused(bool bPaused) -> void;
		DURINED_API auto StepPlaySession() -> void;
		DURINED_API auto UpdateEmbeddedPlayMouseTarget(
			const std::shared_ptr<FGenericWindow>& Window,
			bool bFocused,
			bool bCaptureClicked) -> void;
		DURINED_API auto RequestPlayMouseCapture(const std::shared_ptr<FGenericWindow>& Window) -> bool;
		DURINED_API auto ReleasePlayMouseCapture() -> void;
		using FPlayToEditorObjectMap = std::unordered_map<DObject*, DObject*>;
		// Keeps the counterpart map alive for one synchronous visitor, deferring a reentrant Stop.
		DURINED_API auto WithPlaySessionObjects(const std::function<void(const FPlayToEditorObjectMap&)>& Visit) -> bool;
		DURINED_API auto GetPlayViewportRenderSettingsClient() -> FViewportClient*;
		auto GetPlayState() const -> EPlayState { return PlayState; }
		auto IsPlaying() const -> bool { return PlayState != EPlayState::Stopped; }
		auto IsPlaySessionPaused() const -> bool { return PlayState == EPlayState::Paused; }
		// A workspace may reject teardown while the current world and its history are intact.
		TDelegate<bool(std::string&)> OnPrepareMapTeardown;
		// TearDownWorld releases references after admission. Other notifications publish the result.
		TMulticastDelegate<void(DWorld*, EMapChangeType)> MapChanged;
		// Synchronous engine operation with failure recovery and feedback.
		DURINED_API auto RequestMapOpen(const FSoftObjectPath& Path, std::function<bool(uint64)> Validate,
			std::function<void(const FMapChangeProgress&)> Complete) -> uint64;
		DURINED_API auto CancelMapOpen(uint64 Id) -> bool;
		using DEngine::GetMapChangeProgress;
		DURINED_API auto Map_Load(const FSoftObjectPath& Path) -> bool;
		// Dirty, saveable packages affected by a map load, excluding the current editor map.
		DURINED_API auto MakeLevelCurrent(DLevelStreaming* Placement, std::string& Error) -> bool;
		DURINED_API auto GetEditedSublevelPackages(bool bOnlyDirty = false) const -> std::vector<TWeakObjectPtr<DPackage>>;
		DURINED_API auto GetOtherDirtyMapPackagesForLoad() const -> std::vector<TWeakObjectPtr<DPackage>>;
		DURINED_API auto NewMap() -> DWorld*;
		DURINED_API auto CloseMap(std::string& Error) -> bool;
		DURINED_API auto SaveMapAs(const FPackagePath& Path, std::string& Error) -> bool;
		auto GetEditorWorld() const -> DWorld* { return EditorWorld.Get(); }
		auto GetPlayWorld() const -> DWorld* { return PlayWorld.Get(); }
		DURINED_API auto GetEditorWorldContext() const -> const FWorldContext&;
		DURINED_API auto GetPIEWorldContext() const -> const FWorldContext*;
		auto IsPlayingInNewWindow() const -> bool { return IsPlaying() && PlayDestination == EPlayDestination::NewWindow; }
		auto GetMouseCaptureState() const -> EMouseCaptureState { return MouseCaptureState; }
		auto IsPlayMouseCaptured() const -> bool { return MouseCaptureState == EMouseCaptureState::Captured; }

	protected:
		DURINED_API auto PublishWorld(DWorld* World, uint64 Generation) -> void override;
		DURINED_API auto HandleGameInputWindowFocus(const std::shared_ptr<FGenericWindow>& Window, bool bFocused) -> void override;
		DURINED_API auto HandleGameInputWindowClose(const std::shared_ptr<FGenericWindow>& Window) -> void override;
		DURINED_API auto HandleGameInputKeyDown(const std::shared_ptr<FGenericWindow>& Window, EKey Key, bool bRepeat) -> bool override;
		DURINED_API auto HandleGameInputMouseDown(const std::shared_ptr<FGenericWindow>& Window, EMouseButton Button) -> bool override;

	private:
		auto AreHostConsumersIdle() -> bool override
		{
			return PlayState != EPlayState::Starting && PlayState != EPlayState::Stopping
				&& !bLoadingEditorMap && !bApplyingPlayChanges && Super::AreHostConsumersIdle();
		}
		auto EditorDestroyWorld() -> void;
		auto PrepareEditorWorldTeardown(std::string& Error) -> bool;
		auto BroadcastMapChange(DWorld* World, EMapChangeType Type) -> void;
		// Runtime travel is not an editor map-loading API.
		using DEngine::OpenLevel;
		using DEngine::CancelPendingMapChange;
		using DEngine::IsPreparingMapChange;
		bool bLoadingEditorMap = false;
		friend class FPlayWorldCommands;
		friend struct FGlobalPlayWorldActions;
		auto StartPlaySession(const FPlayRequest& Request, std::string* OutError, const FPlayWorldBindings* Bindings) -> bool;
		auto TeardownPlaySession() -> void;
		std::shared_ptr<FGlobalPlayWorldActions> GlobalPlayWorldActions;

		auto RetirePlayWorld(DWorld* World) -> void;
		auto ReleaseRetiredPlaySessions(bool bReleaseAll = false) -> void;
		auto SetEmbeddedInputTarget(const std::shared_ptr<FGenericWindow>& Window) -> bool;
		auto SuspendPlayMouseCapture() -> void;
		DURINED_API auto InitializePlayWindowViewportClient(
			const FViewportClient* SourceClient) -> void;

		auto InitializeProjectWorkspace() -> bool;
		auto InitializeWorkspaces() -> bool;
		DURINED_API auto LoadDefaultMapAtStartup() -> void;
		auto ReplaceEditorMap(const FSoftObjectPath& Path, DWorld* Candidate) -> std::expected<void, std::string>;
		auto LoadEditorMap(const FSoftObjectPath& Path, std::string& Error, bool bStartupMap,
			bool* OutReplacementStarted = nullptr, DWorld* Candidate = nullptr) -> bool;
		auto RegisterPlayCommands() -> void;
		DURINED_API auto RequestSubsystemDeinitialization() -> void override;
		DURINED_API auto ShutdownHostConsumers() -> void override;
		FEditorSubsystemCollection EditorSubsystems;
		std::string StartupError;
		FSoftObjectPath InitialLevelPath;
		// Service-only hosts are usable without a shell; Init starts the production bootstrap.
		EHostStartupState StartupState = EHostStartupState::Ready;
	protected:
		DURINED_API auto InitializeEditorSubsystems() -> void;
	private:
		auto CheckEditorSubsystemUpdate() -> void;


		// Sole editor-session transaction history.
		DPROPERTY(Transient)
		TObjectPtr<DTransactor> Trans;

		// Authoritative world being edited; retained for the editor engine lifetime.
		DPROPERTY(Transient)
		TObjectPtr<DWorld> EditorWorld;
		// Keep unsaved source Worlds alive across changes of editing target.
		DPROPERTY(Transient)
		std::vector<TObjectPtr<DWorld>> EditedSublevelWorlds;

		// Duplicated runtime world while a play session is active.
		DPROPERTY(Transient)
		TObjectPtr<DWorld> PlayWorld;

		// Keep the play graph reachable through history cleanup and render retirement.
		struct FRetiredPlayWorld
		{
			DObject* World;
			std::unique_ptr<FRenderCommandFence> Fence;
		};
		std::vector<FRetiredPlayWorld> RetiredPlayWorlds;

		bool bPlayUndoBarrier = false;
		bool bPlayHistoryCleanupPending = false;
		bool bApplyingPlayChanges = false;
		bool bPlayStopRequested = false;
		EPlayState PlayState = EPlayState::Stopped;
		EPlayDestination PlayDestination = EPlayDestination::EmbeddedViewport;
		std::vector<std::pair<FObjectKey, FObjectKey>> PlayToEditorObjects;
		std::shared_ptr<FSceneViewport> PreviousSceneViewport;
		std::unique_ptr<FViewportClient> PlayWindowViewportClient;
		std::shared_ptr<FSceneViewport> PlayWindowViewport;
		std::shared_ptr<MWindow> PlayWindow;
		std::weak_ptr<FGenericWindow> CapturedMouseWindow;
		EMouseCaptureState MouseCaptureState = EMouseCaptureState::Released;
		std::vector<uint64> ConsoleCommandHandles;
		IMainFrameModule* MainFrameModule = nullptr;
		std::weak_ptr<MWindow> StartupWindow;
		std::weak_ptr<MWindow> SceneCompositionWindow;

		friend DURINED_API auto GLevelEditorModeTools(DEditorEngine&) -> LevelEditor::FEditorModeTools&;
		std::unique_ptr<LevelEditor::FEditorModeTools> LevelEditorModeTools;
		friend struct FEditorEngineTestAccess;
		friend class FEditorSubsystemCollection;
		friend class FSubsystemEditorHost;
	};

	extern DURINED_API DEditorEngine* GEditor;
}
