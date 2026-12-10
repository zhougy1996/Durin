#if DURIN_WITH_EDITOR
#include "DerivedDataCache/DerivedDataCacheDiagnostics.h"
#include "Materials/MaterialProgramCompiler.h"
#endif
#include "DObject/Package.h"
#include "Texture/Texture.h"
#include "EngineLoop.h"

#include "Async/AsyncFileHandle.h"
#include "Threading/TaskRuntime.h"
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
#include "Misc/AppConfig.h"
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
#include "RuntimeStorage.h"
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
	namespace
	{
		FEngineLoop* GModalLoopFrameOwner = nullptr;
	}

	auto FEngineLoop::PreInit(const FEngineStartupParams& Params) -> bool
	{
		if (State != EEngineLoopState::Uninitialized) return false;
		State = EEngineLoopState::PreInitializing;
		DURIN_PROFILE_CPU_ZONE_NAMED("Startup.PreInit");
		DURIN_PROFILE_THREAD("GameThread");
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		FPlatformMisc::EnableUserBinaryDirectoriesSearch();
		FPlatformMisc::AddRuntimeBinaryDirectory(FPaths::EngineThirdPartyRuntimeBinariesDir().c_str());

		FRuntimeStoragePreparationResult RuntimeStorage = PrepareRuntimeStorage();
        if (GetRuntimePathContext() && GetRuntimePathContext()->bStaged && !RuntimeStorage.Warnings.empty())
        { for (const auto& Warning:RuntimeStorage.Warnings) std::fprintf(stderr,"Durin: %s\n",Warning.c_str()); return false; }
		PublishProcessCrashRoot(FPaths::LaunchSavedDir());
        if (GetRuntimePathContext() && GetRuntimePathContext()->bStaged)
        {
            const std::array Layers{std::filesystem::path(RuntimePathBinding("Defaults")),
                std::filesystem::path(RuntimePathBinding("AppConfig")),RuntimeStorage.AppConfigPath};
            std::string Error;
            if (!LoadAppConfigLayers(Layers,Error)) { std::fprintf(stderr,"Durin: invalid deployment/user configuration: %s\n",Error.c_str()); return false; }
        }
        else LoadAppConfig(RuntimeStorage.AppConfigPath.string());

		FNameInit(); // Initialize FName system.
		LoggerInit();
		bLoggerStarted = true;
		for (const std::string& Warning : RuntimeStorage.Warnings) DURIN_WARN("{}", Warning);
		DURIN_INFO(STR("Engine starting: Durin {}"), GetEngineVersionString());
#if DURIN_WITH_TRACY
		if (const char* TracyPort = std::getenv("TRACY_PORT"))
			DURIN_DEBUG("{}", Profiling::FormatPortOverrideDiagnostic(TracyPort));
#endif
		DURIN_DEBUG(STR("Launch directory: {}"), FPaths::LaunchDir());
		DURIN_DEBUG(STR("Engine directory: {}"), FPaths::EngineDir());
        auto SelectedProject=Params.ProjectFile.value_or("");
#if DURIN_WITH_EDITOR
        if (!Params.bOpenProjectBrowser && SelectedProject.empty())
        {
            auto History=MakeDefaultProjectHistory();
            if (auto Loaded=History.Load(); Loaded) SelectedProject=History.GetRestoreProjectFile();
            else ProjectAdmissionError=Loaded.error().ToString();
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
        // Bootstrap logging consumed only copied settings. Publish final module config
        // before loading any project/plugin-dependent providers.
        const auto ConfigName = std::string(DURIN_RUNTIME_VARIANT) + ".yaml";
        std::vector<std::filesystem::path> ConfigLayers{
            RuntimePathBinding("Defaults").empty() ? std::filesystem::path(FPaths::LaunchDir()) / "Templates" / ("TP_" + ConfigName) : std::filesystem::path(RuntimePathBinding("Defaults"))};
        for (const auto& Directory : GetActivePluginResources().ConfigDirectories) ConfigLayers.push_back(Directory / ConfigName);
        if (const auto* ActiveProject = GetCurrentProject()) ConfigLayers.emplace_back(RuntimePathBinding("AppConfig").empty() ? std::filesystem::path(ActiveProject->ProjectDir) / "Configs" / ConfigName : std::filesystem::path(RuntimePathBinding("AppConfig")));
        ConfigLayers.push_back(RuntimeStorage.AppConfigPath);
        std::string ConfigError;
        if (!LoadAppConfigLayers(ConfigLayers, ConfigError))
        { DURIN_ERROR("Plugin application configuration failed: {}", ConfigError); return false; }
		if (!CollisionProfile::LoadDefaultResponses(GetCurrentProject(), ConfigError))
		{
			DURIN_ERROR("Invalid collision configuration: {}", ConfigError);
			return false;
		}
		DURIN_PROFILE_PROGRAM_IDENTITY(
			DURIN_RUNTIME_VARIANT,
			GetCurrentProject() ? std::string_view{GetCurrentProject()->Name} : std::string_view{},
			FPlatformProcess::CurrentProcessId()
		);
		if (!FPaths::ProjectFile().empty()) DURIN_DEBUG(STR("Project file: {}"), FPaths::ProjectFile());
		std::string MountError;
		std::filesystem::path CookedMountRoot;
#if !DURIN_WITH_EDITOR
        CookedMountRoot=RuntimePathBinding("Cook").empty() ? std::filesystem::path(FPaths::LaunchDir()).lexically_normal() : std::filesystem::path(RuntimePathBinding("Cook"));
#endif
        if (!FMountPaths::InitDefaultMountPoints(&MountError,true,CookedMountRoot))
		{
			DURIN_ERROR("Failed to initialize mount registry: {}", MountError);
			return false;
		}
		if (!InitializeTaskScheduler())
		{
			DURIN_ERROR("Engine pre-initialization failed because the task scheduler could not start.");
			return false;
		}
		if (!InitializeGameThreadTaskExecutor())
		{
			DURIN_ERROR("Engine pre-initialization failed because the GameThread task executor could not start.");
			return false;
		}

		if (!FModuleManager::Get().LoadModule("RenderCore"))
		{
			DURIN_ERROR("Engine pre-initialization failed because RenderCore could not start.");
			return false;
		}
		InitDObject();
#if DURIN_WITH_EDITOR
		if (!FModuleManager::Get().LoadModule("DerivedDataCache"))
		{
			DURIN_ERROR("Engine pre-initialization failed because DerivedDataCache could not start.");
			return false;
		}
		if (!FModuleManager::Get().LoadModule("TextureCompressor")
			|| !FModuleManager::Get().LoadModule("MeshBuilder"))
		{
			DURIN_ERROR("Engine pre-initialization failed because asset producer modules could not start.");
			return false;
		}
		if (!FModuleManager::Get().LoadModule("ShaderBuild"))
		{
			DURIN_ERROR("Engine pre-initialization failed because ShaderBuild could not start.");
			return false;
		}
		if (const char* Warmup = std::getenv("DURIN_MATERIAL_SHADER_WARMUP"); Warmup && std::string_view(Warmup) == "1")
			StartMaterialCompilerEnvironmentWarmup();
#else
		const auto Backend = ResolveRHIBackend(std::getenv("DURIN_RHI_BACKEND"));
		if (!Backend)
		{
			DURIN_ERROR("Engine pre-initialization failed because the RHI backend selection is invalid.");
			return false;
		}
		const auto ShaderPlatform = *Backend == ERHIBackend::Metal
			? EShaderTargetPlatform::MacOS : EShaderTargetPlatform::Win64;
		FShaderOperationResult ShaderDataError;
		if (!(ShaderDataError = InitializeShaderData(FShaderDataConfiguration::Cooked(
				RuntimePathBinding("Cook").empty() ? std::filesystem::path(FPaths::LaunchDir()).lexically_normal() : std::filesystem::path(RuntimePathBinding("Cook")),
				ShaderPlatform))))
		{
			DURIN_ERROR("Engine pre-initialization failed because Cooked Shader data could not start: {}", std::string(ShaderDataError.error()));
			return false;
		}
#endif
		InitializeAssetCompilingManager();
		// Configure the final package domain before reflected registration creates CDOs.
		FAssetRuntimeConfiguration AssetConfiguration = FAssetRuntimeConfiguration::Authored();
#if !DURIN_WITH_EDITOR
		const auto ConfigurationResult = FAssetRuntimeConfiguration::Cooked(
			RuntimePathBinding("Cook").empty() ? std::filesystem::path(FPaths::LaunchDir()).lexically_normal() : std::filesystem::path(RuntimePathBinding("Cook")), AssetConfiguration);
		if (!ConfigurationResult)
		{
			DURIN_ERROR("Cooked asset configuration failed: {}", ConfigurationResult.error());
			return false;
		}
#endif
		const auto AssetResult = InitializeAssetRuntime(std::move(AssetConfiguration));
		if (!AssetResult)
		{
			DURIN_ERROR("Asset initialization failed: {}", (AssetResult ? std::string{} : AssetResult.error().ToString()));
			return false;
		}
		InitializeDObjectClasses();
#if !DURIN_WITH_EDITOR
        // Native plugin Shader declarations must exist before Mona/Renderer first
        // opens and freezes the cooked runtime inventory. EngineReady stays later.
        if (!IProjectManager::Get().LoadModulesForProject(ELoadingPhase::Providers))
        {
            DURIN_ERROR("Cooked Game providers could not start: {}",IProjectManager::Get().GetLastError());
            return false;
        }
#endif
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::PreInitComplete);
		State = EEngineLoopState::PreInitialized;
		return true;
	}

	auto FEngineLoop::Init() -> bool
	{
		if (State != EEngineLoopState::PreInitialized) return false;
		State = EEngineLoopState::Initializing;
#if DURIN_WITH_EDITOR
		GIsEditor = true;
		GEngine = NewObject<DEditorEngine>();
#else
		GIsEditor = false;
		GEngine = NewObject<DGameEngine>();
#endif
		AddToRoot(GEngine);
#if DURIN_WITH_EDITOR
		if (!static_cast<DEditorEngine*>(GEngine)->ActivateEditor()) return false;
#endif

		if (!InitializeApplicationCore())
		{
			DURIN_ERROR("Engine initialization stopped because ApplicationCore could not start.");
			return false;
		}

		if (!Mona::InitializeApplication())
		{
			DURIN_ERROR("Engine initialization stopped because Mona platform services could not start.");
			return false;
		}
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
		if (!StartupNativeWindow
			|| !StartupNativeWindow->GetOSNativeWindowHandle())
		{
			DURIN_ERROR("Engine initialization stopped because the primary native window could not be created.");
			return false;
		}
		const FRHIPresentationTarget PresentationTarget{
			.PlatformTarget = StartupNativeWindow->GetPresentationTarget()};
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Startup.RHIInitialization");
			if (!RHIInit(FRHIInitializationContext::Presentation(
					PresentationTarget)))
			{
				DURIN_ERROR(
					"Engine initialization stopped because the dynamic RHI could not start.");
				return false;
			}
		}
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::RHIReady);
		// Command admission must be running before Mona rendering or editor
		// modules can publish their first render-thread work.
		InitRenderingThread();
		if (!Mona::InitializeRendering(true))
		{
			DURIN_ERROR("Engine initialization stopped because Mona rendering services could not start.");
			return false;
		}
#if DURIN_WITH_EDITOR
		if (!MonaImGui::Initialize())
		{
			DURIN_ERROR("Engine initialization stopped because the MonaImGui editor backend could not start.");
			return false;
		}
#endif

		FEngineInitContext EngineInitContext;
		EngineInitContext.StartupWindow = StartupWindow;
		EngineInitContext.ProjectAdmissionError = ProjectAdmissionError;
		if (!GEngine->Init(EngineInitContext))
		{
			bInitializationCancelled = IsEngineExitRequested();
			if (bInitializationCancelled)
				DURIN_INFO("Engine initialization was cancelled.");
			return false;
		}
		LastTickTime = FTime::Seconds();

		DURIN_INFO(STR("Engine initialized"));
		State = EEngineLoopState::Running;
		GModalLoopFrameOwner = this;
		SetModalLoopTickCallback([]() {
			if (GModalLoopFrameOwner != nullptr)
			{
				GModalLoopFrameOwner->TickModalContinuation();
			}
		});
		return true;
	}

	auto FEngineLoop::Tick() -> void
	{
		check(State == EEngineLoopState::Running);
		DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.Tick");
		auto& Application = Mona::FMonaApplication::Get();
		RunInteractiveFramePhases(
			FrameState,
			[&Application]() {
				DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.PlatformInput");
				Application.PumpPlatformEvents();
			},
			[this]() { TickPostEventFrame(true); },
			[]() { return GIsRequestingExit; });
		// Native/UI callbacks and the complete host frame have now returned.
		if (GEngine && GEngine->IsShutdownRequested())
		{
			RequestEngineExit();
		}
	}

	auto FEngineLoop::GetStartupState() const -> EHostStartupState
	{
		return GEngine ? GEngine->GetStartupState() : EHostStartupState::Failed;
	}

	auto FEngineLoop::GetStartupError() const -> std::string
	{
		return GEngine ? GEngine->GetStartupError() : "The engine host is unavailable.";
	}

	auto FEngineLoop::GetStartupCompletion(std::string& OutError) const -> EHostStartupState
	{
		if (GEngine) return GEngine->GetStartupCompletion(OutError);
		OutError = "The engine host is unavailable.";
		return EHostStartupState::Failed;
	}

	auto FEngineLoop::GetHostFrameState() const -> FHostFrameState
	{
		auto& Application = Mona::FMonaApplication::Get();
		return {
			.bStartupReady = GetStartupState() == EHostStartupState::Ready,
			.bEditor = DURIN_WITH_EDITOR != 0,
			.bMinimized = Application.AreAllWindowsMinimized(),
			.bFocused = std::ranges::any_of(Application.GetWindows(), [](const auto& Window) {
				return Window && Window->GetNativeWindow() && Window->GetNativeWindow()->IsFocused();
			}),
			.FrameRateLimit = GEngine ? GEngine->GetFrameRateLimit() : 0,
			.BackgroundFrameRateLimit = GEngine ? GEngine->GetBackgroundFrameRateLimit() : 30,
			.bProfilerConnected = Profiling::GetConnectionState().bConnected,
		};
	}

	auto FEngineLoop::TickPostEventFrame(bool bAllowMinimizedWait, bool bAdvanceHost) -> void
	{
		const double CurrentTime = FTime::Seconds();
		auto& Application = Mona::FMonaApplication::Get();
		const double WaitTimeout = GetHostFrameWaitTimeout(GetHostFrameState(), LastTickTime, CurrentTime);
		if (WaitTimeout > 0.0)
		{
			if (bAllowMinimizedWait) Application.WaitForEvents(WaitTimeout);
			return;
		}
		const float DeltaSeconds = static_cast<float>(std::clamp(CurrentTime - LastTickTime, 0.0, 0.1));
		LastTickTime = CurrentTime;
		// All admitted host work and frame-end GC share one collection identity.
		++GFrameCounter;
		if (GetStartupState() == EHostStartupState::Pending || GEngine->IsPreparingMapChange())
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
		if (bAdvanceHost && GetStartupState() == EHostStartupState::Ready)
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
		const double RemainingWait = GetHostFrameWaitTimeout(GetHostFrameState(), LastTickTime, FTime::Seconds());
		if (RemainingWait > 0.0 && bAllowMinimizedWait)
		{
			Application.WaitForEvents(RemainingWait);
		}
		DURIN_PROFILE_FRAME_MARK();
	}

	auto FEngineLoop::TickModalContinuation() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.ModalContinuation");
		TryRunModalContinuationFrame(
			FrameState,
			State == EEngineLoopState::Running && !GIsRequestingExit,
			[this]() {
				TickPostEventFrame(false, false);
				// Keep resize and draw commands inside the current native callback.
				// Windows cannot advance the surface extent until this callback returns.
				FFrameSync::Sync(FFrameSync::EFlushMode::Threads);
			});
	}

	auto FEngineLoop::Exit() -> void
	{
		if (State == EEngineLoopState::Exited || State == EEngineLoopState::Uninitialized
			|| State == EEngineLoopState::ShuttingDown) return;
		SetModalLoopTickCallback(nullptr);
		GModalLoopFrameOwner = nullptr;
		FrameState = EInteractiveFrameState::ShuttingDown;
		State = EEngineLoopState::ShuttingDown;
		// Close admission and let feature owners drain while services are live.
		RequestEngineExit();
		PackageSavePrivate::SetAsyncSaveAdmission(false);
		FCoreDelegates::OnPreExit.Broadcast();

		// Feature shutdown can still need the asset compilers and save publication.
		ShutdownAssetCompilingManager();
		std::optional<UnifiedError::FError> SaveDrainError;
		requiref(DPackage::DrainAsyncSaves(&SaveDrainError),
			"Cannot tear down the engine with pending package saves: {}", SaveDrainError->ToString());

		// Retire the host and asset services before terminating DObject.
		if (GEngine) GEngine->PreExit();
		CancelAsyncLoading();

#if DURIN_WITH_EDITOR
		MonaImGui::Shutdown();
#endif

		Mona::Shutdown();

		ShutdownCookedMeshLoadManager();

		if (GEngine)
		{
			RemoveFromRoot(GEngine);
			MarkObjectHierarchyAsGarbage(GEngine);
			GEngine = nullptr;
		}
		ShutdownAssetRuntime();
		FCoreDelegates::OnExit.Broadcast();

		// Modules and executors outlive object destruction.
		FModuleManager::Get().ShutdownModulesAtExit();
#if DURIN_WITH_EDITOR
		DerivedData::LogCacheDiagnostics();
#endif

		if (GRenderingThread)
		{
			ShutdownRenderingThread();
		}
		if (GDynamicRHI)
		{
			RHIExit();
		}
		// Producers have retired through host, object and module shutdown.
		ShutdownAsyncFileIOThreadPool();
		ShutdownTaskSystem();

		ShutdownApplicationCore();
#if DURIN_WITH_EDITOR
		ReleaseProjectEditOwnership();
#endif
		if (bLoggerStarted) DURIN_INFO(STR("Engine exited"));
		State = EEngineLoopState::Exited;
	}
} // namespace Durin
