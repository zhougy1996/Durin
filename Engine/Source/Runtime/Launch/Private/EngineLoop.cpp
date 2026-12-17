#if DURIN_WITH_EDITOR
#include "DerivedDataCache/DerivedDataCacheDiagnostics.h"
#include "Materials/MaterialProgramCompiler.h"
#endif
#include "Tasks/TaskScheduler.h"
#include "DObject/Package.h"
#include "Texture/Texture.h"
#include "EngineLoop.h"

#include "Async/AsyncFileHandle.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "ApplicationCore.h"
#include "Application/ModalLoopTick.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "RHI.h"
#include "RHIGlobals.h"
#include "Mona.h"
#include "Engine/Engine.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Asset/StreamableHandle.h"
#include "Components/PrimitiveComponent.h"
#include "Shader/ShaderData.h"

#include "RenderingThread.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "Misc/StartupFailure.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "Misc/RuntimePaths.h"
#include "Misc/MountPaths.h"
#include "Project/Project.h"
#include "Interfaces/IProjectManager.h"
#include "Plugins/PluginResources.h"
#include "Collision/CollisionTypes.h"
#include "Project/ProjectHistory.h"
#include "Misc/Time.h"
#include "Misc/Version.h"
#include "Modules/ModuleManager.h"
#include "Profiling/Profiling.h"

#include "Engine/EngineGlobals.h"
#include "EngineFrame.h"
#include "EngineFramePhases.h"
#include "ProcessCrashServices.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"

#if DURIN_WITH_EDITOR
	#include "Editor/EditorEngine.h"
	#include "MonaImGui.h"
#else
	#include "Engine/GameEngine.h"
#endif


namespace Durin
{
	static auto LoadRequiredModule(const char* Name) -> void
	{
		if (!FModuleManager::Get().LoadModule(Name))
			ExitOnStartupFailure(Name, "Required engine module could not start.");
	}

	auto FEngineLoop::PreInit(const FEngineStartupParams& Params, std::string& ProjectAdmissionError) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Startup.PreInit");
		DURIN_PROFILE_THREAD("GameThread");
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		FPlatformMisc::EnableUserBinaryDirectoriesSearch();
		FPlatformMisc::AddRuntimeBinaryDirectory(FPaths::EngineThirdPartyRuntimeBinariesDir().c_str());

		PublishProcessCrashRoot(FPaths::LaunchSavedDir());

		FNameInit(); // Initialize FName system.
		auto SelectedProject = Params.ProjectFile.value_or("");
#if DURIN_WITH_EDITOR
		if (!Params.bOpenProjectBrowser && SelectedProject.empty())
		{
			auto History = MakeDefaultProjectHistory();
			if (auto Loaded = History.Load(); Loaded) SelectedProject = History.GetRestoreProjectFile();
			else ProjectAdmissionError = Loaded.error().ToString();
		}
#endif
		const auto Project = InitializeCurrentProject({
			.bOpenProjectBrowser = Params.bOpenProjectBrowser,
			.RequestedProjectFile = SelectedProject,
			.bRecordInteractiveHistory = Params.bRecordInteractiveHistory});
		if (!Project)
		{
			ProjectAdmissionError = Project.error().ToString();
			DURIN_WARN("{}", ProjectAdmissionError);
		}
#if DURIN_WITH_EDITOR
		if (const auto Ownership = AcquireProjectEditOwnership(); !Ownership)
		{
			DURIN_ERROR("Editor project ownership failed: {}", Ownership.error().ToString());
			return false;
		}
#endif
		if (!IProjectManager::Get().PreparePluginStartup(DURIN_WITH_EDITOR != 0))
		{
			DURIN_ERROR("Plugin admission failed: {}", IProjectManager::Get().GetLastError());
			return false;
		}
		// The logger retains early diagnostics until the complete configuration is available.
		std::string ConfigError;
		if (!LoadRuntimeAppConfig(ConfigError))
		{
			DURIN_ERROR("Application configuration failed: {}", ConfigError);
			return false;
		}
		LoggerInit();
		DURIN_INFO(STR("Engine starting: Durin {}"), GetEngineVersionString());
#if DURIN_WITH_TRACY
		if (const char* TracyPort = std::getenv("TRACY_PORT"))
			DURIN_DEBUG("{}", Profiling::FormatPortOverrideDiagnostic(TracyPort));
#endif
		DURIN_DEBUG(STR("Launch directory: {}"), FPaths::LaunchDir());
		DURIN_DEBUG(STR("Engine directory: {}"), FPaths::EngineDir());

		const auto* ActiveProject = GetCurrentProject();
		if (!CollisionProfile::LoadDefaultResponses(ActiveProject, ConfigError))
		{
			DURIN_ERROR("Invalid collision configuration: {}", ConfigError);
			return false;
		}
		DURIN_PROFILE_PROGRAM_IDENTITY(
			DURIN_RUNTIME_VARIANT,
			ActiveProject ? std::string_view{ActiveProject->Name} : std::string_view{},
			FPlatformProcess::CurrentProcessId()
		);
		if (!FPaths::ProjectFile().empty()) DURIN_DEBUG(STR("Project file: {}"), FPaths::ProjectFile());
		std::string MountError;
		std::filesystem::path CookedMountRoot;
#if !DURIN_WITH_EDITOR
		CookedMountRoot = RuntimePathBinding("Cook");
		if (CookedMountRoot.empty()) CookedMountRoot = std::filesystem::path(FPaths::LaunchDir()).lexically_normal();
#endif
		if (!FMountPaths::InitDefaultMountPoints(&MountError, true, CookedMountRoot))
		{
			DURIN_ERROR("Failed to initialize mount registry: {}", MountError);
			return false;
		}
		if (!InitializeTaskScheduler())
			ExitOnStartupFailure("TaskScheduler", "Could not start the worker scheduler.");
		if (!InitializeGameThreadTaskExecutor())
			ExitOnStartupFailure("TaskScheduler", "Could not attach the game thread executor.");

		LoadRequiredModule("RenderCore");
		InitDObject();
#if DURIN_WITH_EDITOR
		LoadRequiredModule("DerivedDataCache");
		LoadRequiredModule("TextureCompressor");
		LoadRequiredModule("MeshBuilder");
		LoadRequiredModule("ShaderBuild");
		if (const char* Warmup = std::getenv("DURIN_MATERIAL_SHADER_WARMUP"); Warmup && std::string_view(Warmup) == "1")
			StartMaterialCompilerEnvironmentWarmup();
#else
		const auto Backend = ResolveRHIBackend(std::getenv("DURIN_RHI_BACKEND"));
		if (!Backend) ExitOnStartupFailure("RHI", "Invalid DURIN_RHI_BACKEND.");
		const auto ShaderPlatform = *Backend == ERHIBackend::Metal
			? EShaderTargetPlatform::MacOS : EShaderTargetPlatform::Win64;
		if (const auto Result = InitializeShaderData(FShaderDataConfiguration::Cooked(CookedMountRoot, ShaderPlatform)); !Result)
			ExitOnStartupFailure("Cooked shader data", Result.error().c_str());
#endif
		InitializeAssetCompilingManager();
		// Configure the final package domain before reflected registration creates CDOs.
		FAssetRuntimeConfiguration AssetConfiguration = FAssetRuntimeConfiguration::Authored();
#if !DURIN_WITH_EDITOR
		if (const auto Result = FAssetRuntimeConfiguration::Cooked(CookedMountRoot, AssetConfiguration); !Result)
			ExitOnStartupFailure("Cooked asset configuration", Result.error().ToString().c_str());
#endif
		if (const auto Result = InitializeAssetRuntime(std::move(AssetConfiguration)); !Result)
			ExitOnStartupFailure("Asset runtime", Result.error().ToString().c_str());
		InitializeDObjectClasses();
#if !DURIN_WITH_EDITOR
		// Register plugin shaders before the renderer freezes the cooked inventory.
		if (!IProjectManager::Get().LoadModulesForProject(ELoadingPhase::Providers))
		{
			DURIN_ERROR("Cooked Game providers could not start: {}", IProjectManager::Get().GetLastError());
			return false;
		}
#endif
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::PreInitComplete);
		return true;
	}

	static auto InitializeWindowingAndRendering() -> std::shared_ptr<MWindow>
	try
	{
		if (!InitializeApplicationCore())
			ExitOnStartupFailure("ApplicationCore", "Could not initialize GLFW.");
		Mona::InitializeApplication();
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Startup.RHIInitialization");
			RHIInit();
		}
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::RHIReady);

		const auto StartupWindow = std::make_shared<MWindow>();
#if DURIN_WITH_EDITOR
		StartupWindow->SetWindowDecorationMode(EWindowDecorationMode::CustomTitleBar);
		StartupWindow->SetTitle(GetCurrentProject()
			? std::format("Durin Editor - {}", GetCurrentProject()->Name)
			: "Durin Editor - Project Browser");
#else
		StartupWindow->SetTitle(GetCurrentProject()
			? GetCurrentProject()->Name : "DurinGame");
#endif
		StartupWindow->ReshapeWindow({100.0f, 100.0f}, {1280.0f, 720.0f});
		Mona::FMonaApplication::Get().AddWindow(StartupWindow, false);
		const std::shared_ptr<FGenericWindow> StartupNativeWindow =
			StartupWindow->GetNativeWindow();
		if (!StartupNativeWindow || !StartupNativeWindow->GetOSNativeWindowHandle())
			ExitOnStartupFailure("Mona", "Could not create the primary native window.");

		// Start command admission before UI services publish render-thread work.
		InitRenderingThread();
		Mona::InitializeRendering();
#if DURIN_WITH_EDITOR
		MonaImGui::Initialize();
#endif
		return StartupWindow;
	}
	catch (const std::exception& Exception)
	{
		ExitOnStartupFailure("Windowing and rendering", Exception.what());
	}
	catch (...)
	{
		ExitOnStartupFailure("Windowing and rendering", "Unknown startup exception.");
	}

	auto FEngineLoop::Init(const FEngineStartupParams& Params) -> bool
	{
		FEngineInitContext EngineInitContext;
		if (!PreInit(Params, EngineInitContext.ProjectAdmissionError)) return false;

#if DURIN_WITH_EDITOR
		GIsEditor = true;
		GEngine = NewObject<DEditorEngine>();
#else
		GIsEditor = false;
		GEngine = NewObject<DGameEngine>();
#endif
		AddToRoot(GEngine);
#if DURIN_WITH_EDITOR
		if (!static_cast<DEditorEngine*>(GEngine)->ActivateEditor())
			ExitOnStartupFailure("Editor", "Could not activate the editor engine.");
#endif

		EngineInitContext.StartupWindow = InitializeWindowingAndRendering();
		if (!GEngine->Init(EngineInitContext)) return false;
		LastTickTime = FTime::Seconds();

		DURIN_INFO(STR("Engine initialized"));
		SetModalLoopTickCallback([this] { TickModalContinuation(); });
		return true;
	}

	auto FEngineLoop::Tick() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.Tick");
		auto& Application = Mona::FMonaApplication::Get();
		const double WaitTimeout = GetHostFrameWaitTimeout(GetHostFrameState(), LastTickTime, FTime::Seconds());
		RunInteractiveFramePhases(
			bAllowModalContinuation,
			WaitTimeout,
			[&Application](double PlatformWaitTimeout) {
				DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.PlatformInput");
				Application.PumpPlatformEvents(PlatformWaitTimeout);
			},
			[this]() { TickPostEventFrame(true); },
			[]() { return GIsRequestingExit; });
		// Native/UI callbacks and the complete host frame have now returned.
		if (GEngine->IsShutdownRequested())
		{
			RequestEngineExit();
		}
	}

	auto FEngineLoop::QueryStartupState(bool bWaitForPresentation, std::string& OutError) const -> EHostStartupState
	{
		if (bWaitForPresentation) return GEngine->GetStartupCompletion(OutError);

		const auto State = GEngine->GetStartupState();
		if (State == EHostStartupState::Failed) OutError = GEngine->GetStartupError();
		return State;
	}

	auto FEngineLoop::GetHostFrameState() const -> FHostFrameState
	{
		auto& Application = Mona::FMonaApplication::Get();
		return {
			.bStartupReady = GEngine->GetStartupState() == EHostStartupState::Ready,
			.bEditor = DURIN_WITH_EDITOR != 0,
			.bMinimized = Application.AreAllWindowsMinimized(),
			.bFocused = std::ranges::any_of(Application.GetWindows(), [](const auto& Window) {
				return Window && Window->GetNativeWindow() && Window->GetNativeWindow()->IsFocused();
			}),
			.FrameRateLimit = GEngine->GetFrameRateLimit(),
			.BackgroundFrameRateLimit = GEngine->GetBackgroundFrameRateLimit(),
			.bProfilerConnected = Profiling::GetConnectionState().bConnected,
		};
	}

	auto FEngineLoop::TickPostEventFrame(bool bAdvanceHost) -> void
	{
		const double CurrentTime = FTime::Seconds();
		auto& Application = Mona::FMonaApplication::Get();
		// Input can change the pacing policy or wake earlier than the frame deadline.
		if (GetHostFrameWaitTimeout(GetHostFrameState(), LastTickTime, CurrentTime) > 0.0) return;
		const float DeltaSeconds = static_cast<float>(std::clamp(CurrentTime - LastTickTime, 0.0, 0.1));
		LastTickTime = CurrentTime;
		// All admitted host work and frame-end GC share one collection identity.
		++GFrameCounter;
		if (GEngine->GetStartupState() == EHostStartupState::Pending || GEngine->IsPreparingMapChange())
		{
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
			ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread);
			PackageSavePrivate::PollAsyncSaves();
			const double Remaining = std::chrono::duration<double, std::milli>(Deadline - std::chrono::steady_clock::now()).count();
			if (Remaining > 0) ProcessAsyncLoadingForFrame(GFrameCounter, Remaining, 1);
			if (std::chrono::steady_clock::now() < Deadline)
				FAssetCompilingManager::Get().ProcessAsyncTasks({.Deadline = Deadline});
		}
		else
		{
			ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread);
			PackageSavePrivate::PollAsyncSaves();
			ProcessAsyncLoadingForFrame(GFrameCounter);
			FAssetCompilingManager::Get().ProcessAsyncTasks(true);
		}
		if (bAdvanceHost && !GIsRequestingExit)
		{
			GEngine->TickMapChange();
			GEngine->AdvanceStartup();
		}
		if (GIsRequestingExit) return;
		const double EngineTickStarted = FTime::Seconds();
		if (bAdvanceHost && GEngine->GetStartupState() == EHostStartupState::Ready)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.GameLogic");
			GEngine->Tick(DeltaSeconds, false);
			++CompletedRunningTicks;
		}
		else
		{
			PumpCookedMeshLoadManager();
			DPrimitiveComponent::ProcessPSOPrecacheRequests();
		}
		const float EngineTickMilliseconds = static_cast<float>(
			(FTime::Seconds() - EngineTickStarted) * 1000.0);

		RecordEngineFrameTickTiming(EngineTickMilliseconds);
		if (GIsRequestingExit) return;

		const bool bAllWindowsMinimized = Application.AreAllWindowsMinimized();
		if (!bAllWindowsMinimized)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.Rendering");
			RenderEngineFrame();
		}
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.GarbageCollection");
			GEngine->ConditionalCollectGarbage();
		}

		CalculateFPSTimings();
		DURIN_PROFILE_FRAME_MARK();
	}

	auto FEngineLoop::TickModalContinuation() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.ModalContinuation");
		TryRunModalContinuationFrame(
			bAllowModalContinuation,
			IsEngineExitRequested(),
			[this]() {
				TickPostEventFrame(false);
				// Keep resize and draw commands inside the current native callback.
				// Windows cannot advance the surface extent until this callback returns.
				FFrameSync::Sync(FFrameSync::EFlushMode::Threads);
			});
	}

	static auto ShutdownAssetsAndModules() -> void
	{
		ShutdownAssetRuntime();
		FCoreDelegates::OnExit.Broadcast();

		// Modules and executors outlive object destruction.
		FModuleManager::Get().ShutdownModulesAtExit();
#if DURIN_WITH_EDITOR
		DerivedData::LogCacheDiagnostics();
#endif
	}

	static auto ShutdownWorkers() -> void
	{
		ShutdownAsyncFileIOThreadPool();
		ShutdownTaskSystem();
	}

	auto FEngineLoop::Exit() -> void
	{
		RequestEngineExit();
		// Project and configuration errors return before tasks or runtime services start.
		if (!IsDObjectInitialized()) return;

		SetModalLoopTickCallback(nullptr);
		PackageSavePrivate::SetAsyncSaveAdmission(false);
		FCoreDelegates::OnPreExit.Broadcast();

		// Feature shutdown can still need the asset compilers and save publication.
		ShutdownAssetCompilingManager();
		std::optional<UnifiedError::FError> SaveDrainError;
		requiref(DPackage::DrainAsyncSaves(&SaveDrainError),
			"Cannot tear down the engine with pending package saves: {}", SaveDrainError->ToString());

		// Game providers can fail after object registration but before windowing and RHI.
		if (!GEngine)
		{
			CancelAsyncLoading();
			ShutdownAssetsAndModules();
			ShutdownWorkers();
			return;
		}

		GEngine->PreExit();
		CancelAsyncLoading();
#if DURIN_WITH_EDITOR
		MonaImGui::Shutdown();
#endif
		Mona::Shutdown();
		ShutdownCookedMeshLoadManager();
		RemoveFromRoot(GEngine);
		MarkObjectHierarchyAsGarbage(GEngine);
		GEngine = nullptr;

		ShutdownAssetsAndModules();
		ShutdownRenderingThread();
		RHIExit();
		ShutdownWorkers();
		ShutdownApplicationCore();
		DURIN_INFO(STR("Engine exited"));
	}
} // namespace Durin
