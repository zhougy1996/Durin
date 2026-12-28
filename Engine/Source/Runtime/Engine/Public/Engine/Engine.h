#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "DObject/ObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Input/GameInputState.h"
#include "Engine/World.h"
#include "Engine/EngineSubsystem.h"
#include "Engine/HostStartup.h"
#include "Engine/MapChange.h"

#include "Engine.gen.h"

namespace Durin
{
	class MWindow;
	class DAssetManager;

	// Narrow Launch-owned capability available while a concrete engine initializes.
	struct FEngineInitContext
	{
		// Launch creates the real primary native window before RHI device
		// admission and transfers the Mona-level owner here for viewport setup.
		std::shared_ptr<MWindow> StartupWindow;
		std::string ProjectAdmissionError;
	};

	class FSceneViewport;
	class IRendererModule;
	class FRenderCommandFence;
	class FEngineInputEventHandler;
	class FGameSurface;
	class FGenericWindow;
	class DWorld;
	class FSceneInterface;
	class FMapChangeHandler;
	class FSoftObjectPath;
	struct FSceneView;
	struct FSceneViewFamily;

	// Identifies a World's role in one engine; it does not own an editor or window.
	struct FWorldContext
	{
		EWorldType WorldType = EWorldType::Game;
		auto World() const -> DWorld* { return CurrentWorld.Get(); }
	private:
		TWeakObjectPtr<DWorld> CurrentWorld;
		friend class DEngine;
	};

	// Coordinates the active world, scene viewports, input state, and renderer module.
	DCLASS(NoClassDefaultObject)
	class DEngine : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DEngine(const FObjectInitializer& ObjectInitializer);
		ENGINE_API ~DEngine() override;

		// Zero disables the foreground frame cap; lifecycle throttles remain independent.
		auto GetFrameRateLimit() const -> int32 { return FrameRateLimit; }
		auto SetFrameRateLimit(int32 FPS) -> void { FrameRateLimit = std::max(0, FPS); }
		// Zero disables editor focus throttling; minimized pacing remains independent.
		auto GetBackgroundFrameRateLimit() const -> int32 { return BackgroundFrameRateLimit; }
		auto SetBackgroundFrameRateLimit(int32 FPS) -> void { BackgroundFrameRateLimit = std::max(0, FPS); }

		virtual auto GetInitialWorldType() const -> EWorldType { return EWorldType::Game; }
		// Launch initializes the host, then starts project work before the first frame.
		ENGINE_API virtual auto Init(const FEngineInitContext& Context) -> bool;
		// Success admits the frame loop. A requested map may still be loading.
		virtual auto Start() -> bool { return !bShutdownRequested; }

		// Requests GC at the next admitted host safe point.
		ENGINE_API auto ForceGarbageCollection(bool bForcePurge = false) -> void;
		// Owner-only frame-end safe point, including frames with no World.
		// Never call from business callbacks or reentrant frame dispatch.
		ENGINE_API auto ConditionalCollectGarbage() -> void;

		ENGINE_API virtual auto Tick(float DeltaSeconds, bool bIdleMode) -> void;
		virtual auto GetStartupState() const -> EHostStartupState { return EHostStartupState::Ready; }
		ENGINE_API virtual auto GetStartupError() const -> const std::string&;
		// Closes admission without destroying resources; safe to call from host callbacks.
		ENGINE_API auto RequestShutdown() -> void;
		// Owner-only shutdown at an idle boundary, before the exit purge.
		ENGINE_API virtual auto PreExit() -> void;
		ENGINE_API virtual auto BeginTransaction(std::string_view Context, std::string_view Description, DObject* PrimaryObject = nullptr) -> int32;
		ENGINE_API virtual auto EndTransaction() -> int32;
		ENGINE_API virtual auto CancelTransaction(int32 StartIndex = 0) -> void;
		virtual auto CanTransact() const -> bool { return false; }

		ENGINE_API virtual auto RedrawViewports() -> void;

		ENGINE_API virtual auto SetMainSceneViewport(std::shared_ptr<FSceneViewport> InSceneViewport) -> void;
		ENGINE_API auto RegisterAuxiliarySceneViewport(const std::shared_ptr<FSceneViewport>& InSceneViewport) -> void;
		ENGINE_API auto UnregisterAuxiliarySceneViewport(const FSceneViewport* InSceneViewport) -> void;
		ENGINE_API auto SetWorld(DWorld* InWorld) -> bool;
		ENGINE_API auto CancelPendingMapChange() -> void;
		// Runtime-only map change; the owner frame prepares and commits it automatically.
		// A second pending change or closed host admission is rejected.
		ENGINE_API auto OpenLevel(FMapChangeRequest Request) -> bool;
		ENGINE_API auto OpenLevel(const FSoftObjectPath& Path) -> bool;
		ENGINE_API auto IsPreparingMapChange() const -> bool;
		ENGINE_API auto GetMapChangeProgress() const -> std::optional<FMapChangeProgress>;
		auto GetSceneGeneration() const -> uint64 { return SceneGeneration; }
		ENGINE_API auto GetWorldContextFromWorld(const DWorld* World) const -> const FWorldContext*;
		auto GetWorldContexts() const -> const std::vector<FWorldContext>& { return WorldContexts; }

		ENGINE_API auto BeginDestroy() -> void override;
		ENGINE_API auto IsReadyForFinishDestroy() -> bool override;
		ENGINE_API auto FinishDestroy() -> void override;

		template<typename T> requires std::is_base_of_v<DEngineSubsystem, T>
		auto GetSubsystem() const -> T* { return static_cast<T*>(EngineSubsystems.Find(T::StaticClass())); }
		auto GetSubsystem(DClass* Type) const -> DEngineSubsystem* { return static_cast<DEngineSubsystem*>(EngineSubsystems.Find(Type)); }
		auto AreSubsystemsInitialized() const -> bool { return EngineSubsystems.IsInitialized(); }
		auto IsShutdownRequested() const -> bool { return bShutdownRequested; }
		ENGINE_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void override;

		ENGINE_API auto GetMainScene() const -> FSceneInterface*;
		auto GetMainSceneViewport() const -> const std::shared_ptr<FSceneViewport>& { return MainSceneViewport; }
		auto GetRendererModule() const -> IRendererModule* { return RendererModule; }
		auto GetWorld() const -> DWorld* { return MainWorld.Get(); }
		auto GetAssetManager() const -> DAssetManager* { return AssetManager.Get(); }
		auto GetGameInputState() const -> const FGameInputState& { return GameInputState; }
		ENGINE_API auto SetGameInputEnabled(bool bEnabled) -> void;
		ENGINE_API auto SetGameInputWindow(const std::shared_ptr<FGenericWindow>& InWindow) -> void;
		ENGINE_API auto ClearGameInputWindow() -> void;
		ENGINE_API auto ResetGameInputMouse() -> void;

	protected:
		ENGINE_API auto BeginMapChange(FMapChangeRequest Request, FMapHandoff Handoff) -> uint64;
		ENGINE_API virtual auto PublishWorld(DWorld* World, uint64 Generation) -> void;
		// Both hosts load Providers first. EngineReady must finish before the content scan.
		ENGINE_API auto InitializeProject() -> std::expected<void, std::string>;
		ENGINE_API static auto ShutdownWorld(DWorld& World, EEndPlayReason Reason) -> void;
		ENGINE_API virtual auto RequestSubsystemDeinitialization() -> void;
		virtual auto ShutdownHostConsumers() -> void {}
		ENGINE_API virtual auto AreHostConsumersIdle() -> bool;
		ENGINE_API auto InitializeEngineSubsystems() -> void;
		FEngineSubsystemCollection EngineSubsystems;
		bool bShutdownRequested = false;
		bool bShutdownComplete = false;
	private:
		// Last scheduling check, independent of Core collection telemetry.
		std::optional<uint64> LastGCFrame;
		friend class FEngineLoop;
		friend struct FMapChangeTestAccess;
		friend class FMapChangeHandler;
		auto ReleaseSceneWorld() -> void;
		ENGINE_API auto TickMapChange() -> void;
		auto FinishMapChange() -> void;
		std::vector<FWorldContext> WorldContexts;
		std::unique_ptr<FMapChangeHandler> MapChange;
		std::optional<FMapChangeProgress> LastMapChangeProgress;
		uint64 SceneGeneration = 0;
		auto BindWorld(DWorld& World, EWorldType Type) -> bool;
		ENGINE_API auto DestroyWorldContext(DWorld* World) -> void;
		friend class DWorld;
		int32 FrameRateLimit = 0;
		int32 BackgroundFrameRateLimit = 30;
		bool bPreparingShutdown = false;
	protected:
		auto BuildViewportViews(const FSceneViewport* Viewport, uint32 Width, uint32 Height,
			bool bAllowCameraFallback, FSceneViewFamily& Family) const -> bool;
		ENGINE_API auto BuildMainSceneView(uint32 Width, uint32 Height) const -> FSceneView;
		ENGINE_API auto BuildSceneView(const FSceneViewport* SceneViewport, uint32 Width, uint32 Height, bool bAllowCameraFallback, FSceneView& OutView) const -> bool;
		virtual auto HandleGameInputWindowFocus(const std::shared_ptr<FGenericWindow>& Window, bool bFocused) -> void {}
		virtual auto HandleGameInputWindowClose(const std::shared_ptr<FGenericWindow>& Window) -> void {}
		virtual auto HandleGameInputKeyDown(const std::shared_ptr<FGenericWindow>& Window, EKey Key, bool bRepeat) -> bool { return false; }
		virtual auto HandleGameInputMouseDown(const std::shared_ptr<FGenericWindow>& Window, EMouseButton Button) -> bool { return false; }

		IRendererModule* RendererModule = nullptr;
		std::shared_ptr<FSceneViewport> MainSceneViewport;
		std::vector<std::shared_ptr<FSceneViewport>> AuxiliarySceneViewports;
		std::unique_ptr<FRenderCommandFence> DestroyFence;

		// Active world is retained by GC while the engine owns it.
		DPROPERTY(Transient)
		TObjectPtr<DWorld> MainWorld;
		TObjectPtr<DAssetManager> AssetManager;
		std::shared_ptr<FGameSurface> GameSurface;
		FGameInputState GameInputState;
		std::weak_ptr<FGenericWindow> GameInputWindow;
		// Used only for worlds without a local player, including camera-only PIE.
		TWeakObjectPtr<AActor> PreviewViewTarget;
		mutable const DObject* LastCameraViewSource = nullptr;

		friend class FEngineInputEventHandler;
		friend class FGameSurface;
		friend struct FEngineInputTestAccess;
	};

	extern ENGINE_API DEngine* GEngine;
} // namespace Durin
