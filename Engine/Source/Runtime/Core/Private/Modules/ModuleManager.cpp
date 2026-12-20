#include "Modules/ModuleManager.h"

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformLibrary.h"
#include "Misc/Build.h"
#include "Misc/Paths.h"
#include "Misc/RuntimePaths.h"
#include "Misc/StringHelper.h"
#include "Modules/ModuleStartupScope.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	namespace
	{
		constexpr std::string_view GDefaultRuntimeVariant = "DurinEditor";

		auto ReleaseModule(FModuleInfo& Info, bool bIsShutdown, bool bAllowUnloadCode = true) -> bool
		{
			// Keep the instance and code intact if cleanup throws.
			Info.bIsReady = false;
			Info.bWasUnloadedAtShutdown = bIsShutdown;
			if (Info.Module)
			{
				Info.Module->ShutdownModule();
				Info.Module.reset();
			}
			if (Info.bWasUnloadedAtShutdown)
			{
				// The OS reclaims the library at process exit.
				Info.Handle = nullptr;
				return true;
			}
			if (Info.Handle && bAllowUnloadCode)
			{
				const auto Released = FPlatformLibrary::Unload(Info.Handle);
				if (!Released)
				{
					DURIN_ERROR("Library unload failed: {}", Released.error().ToString());
					return false;
				}
			}
			Info.Handle = nullptr;
			return true;
		}

		thread_local const FName* GCurrentStartupModule = nullptr;

		auto GetAvailableModule(const FModuleInfo& Info) -> IModuleInterface*
		{
			if (Info.bIsReady || (GCurrentStartupModule && *GCurrentStartupModule == Info.ModuleName))
				return Info.Module.get();
			return nullptr;
		}

		constexpr auto GetConfiguredRuntimeVariant() -> std::string_view
		{
#ifdef DURIN_RUNTIME_VARIANT
			return DURIN_RUNTIME_VARIANT;
#else
			return GDefaultRuntimeVariant;
#endif
		}

		auto GetDurinModuleFileName(const FName& InModuleName) -> std::string
		{
			return std::string(FPlatformMisc::FLibraryPrefix) + std::string(GetConfiguredRuntimeVariant())
				+ "-" + InModuleName.ToString() + FPlatformMisc::FLibraryExtension;
		}
	}

	namespace Detail
	{
		auto StartModule(const FName& ModuleName, IModuleInterface& Module) -> void
		{
			TGuardValue StartupScope(GCurrentStartupModule, &ModuleName);
			Module.StartupModule();
		}

		auto StartModule(FModuleInfo& Info) -> void
		{
			StartModule(Info.ModuleName, *Info.Module);
			// Nested modules finish first and must outlive the calling module.
			static uint32 NextLoadOrder = 0;
			Info.LoadOrder = NextLoadOrder++;
			Info.bIsReady = true;
		}
	}

	FModuleManager::FModuleManager()
		: ControlThreadId(FPlatformLTS::GetCurrentThreadId())
	{
	}

	auto FModuleManager::Get() -> FModuleManager&
	{
		// Construct the registry first so retained module instances may safely
		// release registrations when the manager is destroyed at process exit.
		(void)IModularFeatures::Get();
		static FModuleManager Instance;
		return Instance;
	}

	auto FModuleStartup::GetModuleName() -> FName
	{
		require(GCurrentStartupModule != nullptr);
		return *GCurrentStartupModule;
	}

	auto FModuleManager::IsControlThread() const -> bool
	{
		const uint32 ExpectedThread = GIsGameThreadIdInitialized ? GGameThreadId : ControlThreadId;
		return FPlatformLTS::GetCurrentThreadId() == ExpectedThread;
	}

	auto FModuleManager::FreezeModuleLoading(std::span<const FName> OrdinaryModules,
		std::span<const std::pair<FName, std::string>> ProcessModules) -> bool
	{
		if (!IsControlThread()) return false;
		std::lock_guard Lock(ModuleMapMutex);
		if (bAdmissionFrozen) return false;
		std::unordered_set<FName> Allowed(OrdinaryModules.begin(), OrdinaryModules.end());
		for (const auto& [Name, Info] : Modules)
			if (Info->bIsReady && !Allowed.contains(Name)) return false;
		std::unordered_map<FName, std::string> ExactPaths;
		for (const auto& [Name, Path] : ProcessModules)
			if (Allowed.contains(Name) || !std::filesystem::path(Path).is_absolute()
				|| !ExactPaths.emplace(Name, Path).second) return false;
		FrozenProcessModules = std::move(ExactPaths);
		AdmittedModules = std::move(Allowed);
		bAdmissionFrozen = true;
		return true;
	}
	auto FModuleManager::AdmitProcessModule(const FName& Name, const std::string& AbsolutePath) -> bool
	{
		if (!IsControlThread() || !std::filesystem::path(AbsolutePath).is_absolute()) return false;
		std::lock_guard Lock(ModuleMapMutex);
		if (!bAdmissionFrozen || AdmittedModules.contains(Name)) return false;
		const auto Frozen = FrozenProcessModules.find(Name);
		if (Frozen == FrozenProcessModules.end() || Frozen->second != AbsolutePath) return false;
		auto Info = std::make_shared<FModuleInfo>();
		Info->ModuleName = Name;
		Info->FileName = AbsolutePath;
		if (!Modules.emplace(Name, std::move(Info)).second) return false;
		AdmittedModules.insert(Name);
		return true;
	}

	auto FModuleManager::AddModule(const FName& InModuleName, const std::string& FileName) -> void
	{
		FindOrAddModule(InModuleName, &FileName);
	}

	auto FModuleManager::FindOrAddModule(const FName& Name, const std::string* FileName) -> FModuleInfoPtr
	{
		std::lock_guard Lock(ModuleMapMutex);
		if (bAdmissionFrozen && !AdmittedModules.contains(Name)) return nullptr;
		if (const auto It = Modules.find(Name); It != Modules.end()) return It->second;
		auto Info = std::make_shared<FModuleInfo>();
		Info->ModuleName = Name;
		Info->FileName = FileName ? *FileName : GetDurinModuleFileName(Name);
		Modules.emplace(Name, Info);
		return Info;
	}

	auto FModuleManager::FindModule(const FName& InModuleName) -> FModuleInfoPtr
	{
		std::lock_guard Lock(ModuleMapMutex);
		const auto Iter = Modules.find(InModuleName);
		return Iter == Modules.end() ? nullptr : Iter->second;
	}

	auto FModuleManager::IsModuleLoaded(const FName& InModuleName) -> bool
	{
		const auto ModuleInfo = FindModule(InModuleName);
		return ModuleInfo && ModuleInfo->bIsReady;
	}

	auto FModuleManager::LoadModuleChecked(const FName& InModuleName) -> IModuleInterface&
	{
		const auto Module = LoadModule(InModuleName);
		check(Module != nullptr);
		return *Module;
	}

	auto FModuleManager::GetModule(const FName& InModuleName) -> IModuleInterface*
	{
		const auto ModuleInfo = FindModule(InModuleName);
		return ModuleInfo ? GetAvailableModule(*ModuleInfo) : nullptr;
	}

	auto FModuleManager::LoadModule(const FName& InModuleName) -> IModuleInterface*
	{
		if (!IsControlThread())
		{
			DURIN_ERROR(STR("Module {} load was requested from the wrong control thread."), InModuleName.ToString());
			return nullptr;
		}

		const auto ModuleInfo = FindOrAddModule(InModuleName);
		if (!ModuleInfo)
		{
			DURIN_ERROR("Module {} is outside the admitted startup set or phase.", InModuleName.ToString());
			return nullptr;
		}

		if (ModuleInfo->Module) return GetAvailableModule(*ModuleInfo);
		if (ModuleInfo->bWasUnloadedAtShutdown || ModuleInfo->Handle) return nullptr;

		DURIN_TRACE(STR("Try load: {}"), ModuleInfo->FileName);
		const auto RequestedPath = std::filesystem::path(std::u8string(ModuleInfo->FileName.begin(), ModuleInfo->FileName.end()));
		const std::string_view ExecutablePath = FPlatformProcess::ExecutablePath();
		const auto ExecutableDirectory = std::filesystem::path(std::u8string(ExecutablePath.begin(), ExecutablePath.end())).parent_path();
		const auto InitialPath = RequestedPath.is_absolute() ? RequestedPath : (RuntimePathBinding("Binaries").empty() ? ExecutableDirectory : std::filesystem::path(RuntimePathBinding("Binaries"))) / RequestedPath;
        if (const auto* Context=GetRuntimePathContext(); Context && Context->bStaged)
        {
            bool Declared=false;
            try
            {
                const auto Key=StringUtils::FoldAscii(std::filesystem::weakly_canonical(InitialPath).generic_string());
                const auto Library=Context->NativeLibraries.find(Key);
                Declared=Library!=Context->NativeLibraries.end() && FileSha256(InitialPath)==Library->second;
            }
            catch (const std::exception&) {}
            if (!Declared)
            {
                DURIN_ERROR("Module {} is outside the verified deployment closure.",InModuleName.ToString());
                return nullptr;
            }
        }
		auto Loaded = FPlatformLibrary::Load(InitialPath);
		if (!Loaded && !RequestedPath.is_absolute() && !FPaths::ProjectDir().empty() && (!GetRuntimePathContext() || !GetRuntimePathContext()->bStaged))
		{
			// FPaths currently exposes native narrow filesystem strings, unlike the
			// UTF-8 executable path and explicitly registered module filenames.
			const auto ProjectModule = std::filesystem::path(FPaths::ProjectDir())
				/ "Binaries" / DURIN_BUILD_PLATFORM_STRING / DURIN_BUILD_TYPE_STRING
				/ "Runtime" / GetConfiguredRuntimeVariant() / RequestedPath;
			Loaded = FPlatformLibrary::Load(ProjectModule);
			if (Loaded)
			{
				const auto Utf8 = ProjectModule.generic_u8string();
				ModuleInfo->FileName.assign(reinterpret_cast<const char*>(Utf8.data()), Utf8.size());
			}
		}
		else if (Loaded)
		{
			const auto Utf8 = InitialPath.generic_u8string();
			ModuleInfo->FileName.assign(reinterpret_cast<const char*>(Utf8.data()), Utf8.size());
		}
		if (!Loaded)
		{
			DURIN_ERROR("Failed to load module \"{}\" from \"{}\": {}.",
				InModuleName.ToString(), ModuleInfo->FileName, Loaded.error().ToString());
			return nullptr;
		}
		ModuleInfo->Handle = *Loaded;
		// Process modules may register native types before the factory runs.
		const bool bProcessModule = FrozenProcessModules.contains(InModuleName);
		const auto Symbol = FPlatformLibrary::FindSymbol(ModuleInfo->Handle, "InitializeModule");
		if (!Symbol || !*Symbol)
		{
			ReleaseModule(*ModuleInfo, bProcessModule);
			DURIN_ERROR("Failed to get module interface: {}.",
				Symbol ? "Null InitializeModule export" : Symbol.error().ToString());
			return nullptr;
		}
		const auto InitializeModuleFunction = reinterpret_cast<InitializeModuleFunc>(*Symbol);

		try { ModuleInfo->Module.reset(InitializeModuleFunction()); }
		catch (...)
		{
			DURIN_ERROR("Module {} factory failed.", InModuleName.ToString());
		}
		if (!ModuleInfo->Module)
		{
			// Leave the catch block before unloading code that owns the exception.
			ReleaseModule(*ModuleInfo, bProcessModule);
			return nullptr;
		}

		bool bStartupFailed = false;
		try
		{
			if (bCanProcessNewlyLoadedObjects && ProcessLoadedObjectsCallback) ProcessLoadedObjectsCallback();
			Detail::StartModule(*ModuleInfo);
		}
		catch (...)
		{
			bStartupFailed = true;
		}
		if (bStartupFailed)
		{
			// Destroy the startup exception before any code library can be released.
			// A partially started module owns its rollback as well. If cleanup throws,
			// leave the instance and code mapped and propagate the contract failure.
			const bool bKeepMapped = bProcessModule || !ModuleInfo->Module->SupportsDynamicReloading();
			ReleaseModule(*ModuleInfo, bKeepMapped);
			DURIN_ERROR(STR("Module {} startup callback failed."), InModuleName.ToString());
			return nullptr;
		}
		DURIN_DEBUG(STR("Module loaded: {}"), InModuleName.ToString());
		return ModuleInfo->Module.get();
	}

	auto FModuleManager::UnloadModule(const FName& InModuleName, bool bIsShutdown, bool bAllowUnloadCode) -> bool
	{
		if (!IsControlThread())
		{
			DURIN_ERROR("Module unload must run on the module-control thread.");
			return false;
		}
		if (IsModularFeatureDispatching())
		{
			DURIN_ERROR("Module unload must be deferred until feature dispatch returns.");
			return false;
		}
		const auto Info = FindModule(InModuleName);
		if (!Info || !Info->bIsReady) return false;
		if ((!bIsShutdown && (FrozenProcessModules.contains(InModuleName) || !Info->Module->SupportsDynamicReloading()))
			|| !Info->Module->CanShutdownModule())
		{
			DURIN_ERROR(STR("Module {} does not permit unload at this point."), InModuleName.ToString());
			return false;
		}
		if (!ReleaseModule(*Info, bIsShutdown, bAllowUnloadCode)) return false;
		DURIN_DEBUG(STR("Module unloaded: {}"), InModuleName.ToString());
		return true;
	}

	auto FModuleManager::StartProcessingNewlyLoadedObjects() -> void
	{
		check(!bCanProcessNewlyLoadedObjects);
		bCanProcessNewlyLoadedObjects = true;
	}

	auto FModuleManager::SetProcessLoadedObjectsCallback(std::function<void()> Callback) -> void
	{
		ProcessLoadedObjectsCallback = std::move(Callback);
	}

	auto FModuleManager::UnloadModulesAtShutdown() -> void
	{
		require(IsControlThread());
		require(!IsModularFeatureDispatching());
		std::vector<FModuleInfoPtr> ModulesToStop;
		{
			std::lock_guard Lock(ModuleMapMutex);
			ModulesToStop.reserve(Modules.size());
			for (const auto& Info : Modules | std::views::values)
				if (Info->bIsReady) ModulesToStop.push_back(Info);
		}
		std::ranges::sort(ModulesToStop, [](const FModuleInfoPtr& A, const FModuleInfoPtr& B) {
			return A->LoadOrder > B->LoadOrder;
		});
		for (const auto& ModuleInfo : ModulesToStop)
		{
			if (!ModuleInfo->bIsReady) continue;
			requiref(ModuleInfo->Module->CanShutdownModule(),
				"Module {} shutdown requires its owning subsystem's safe point.", ModuleInfo->ModuleName.ToString());
			ReleaseModule(*ModuleInfo, true);
		}
	}
}
