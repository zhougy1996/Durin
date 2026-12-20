#pragma once

#include "Misc/CoreTypes.h"

#include "Misc/CoreStd.h"

#include "CoreAPI.h"
#include "Modules/ModularFeature.h"
#include "Templates/SmartPointers.h"

namespace Durin
{
	// Reports the module identity installed around StartupModule by the manager.
	class FModuleStartup final
	{
	public:
		[[nodiscard]] CORE_API static auto GetModuleName() -> FName;

	};

	// Defines parameterless lifecycle hooks for one native module instance.
	class IModuleInterface
	{
	public:
		virtual ~IModuleInterface() = default;
		virtual auto StartupModule() -> void {}
		// Runtime DLL release is opt-in; process shutdown does not consult this flag.
		virtual auto SupportsDynamicReloading() const -> bool { return false; }
		// Read-only safe-point check. False postpones the entire shutdown without cleanup.
		virtual auto CanShutdownModule() const -> bool { return true; }
		// Stop external entry points, drain work, and release every externally stored
		// callback/object before returning. Cleanup failure is a lifecycle contract error.
		// Also cleans partially initialized state if StartupModule throws.
		virtual auto ShutdownModule() -> void {}
	};

	// Owns one logical module record and its current load generation resources.
	class FModuleInfo
	{
	public:
		FName ModuleName;
		std::string FileName;
		FModuleHandle Handle = nullptr;
		std::unique_ptr<IModuleInterface> Module;
		// Build workers read this after FindModule releases the map lock.
		std::atomic<bool> bIsReady = false;
		bool bWasUnloadedAtShutdown = false;
		uint32 LoadOrder = 0;
	};

	using InitializeModuleFunc = IModuleInterface* (*)();

	// Orders lifecycle callbacks; modules own all resource and task cleanup.
	class FModuleManager
	{
	public:
		using FModuleInfoPtr = std::shared_ptr<FModuleInfo>;
		using FModuleMap = std::unordered_map<FName, FModuleInfoPtr>;

		CORE_API static auto Get() -> FModuleManager&;

		template<typename TModuleInterface>
		static auto LoadModule(const FName& InModuleName) -> TModuleInterface*
		{
			return static_cast<TModuleInterface*>(Get().LoadModule(InModuleName));
		}

		template<typename TModuleInterface>
		static auto LoadModuleChecked(const FName& InModuleName) -> TModuleInterface&
		{
			return static_cast<TModuleInterface&>(Get().LoadModuleChecked(InModuleName));
		}

		// One process-wide admission boundary; ordinary modules retain normal lookup.
		CORE_API auto FreezeModuleLoading(std::span<const FName> OrdinaryModules,
			std::span<const std::pair<FName, std::string>> ProcessModules) -> bool;
		// Projects starts each selected plugin at its loading phase using the frozen path.
		CORE_API auto LoadProcessModule(const FName& Name) -> IModuleInterface*;
		CORE_API auto AddModule(const FName& InModuleName, const std::string& FileName) -> void;
		CORE_API auto FindModule(const FName& InModuleName) -> FModuleInfoPtr;
		CORE_API auto LoadModule(const FName& InModuleName) -> IModuleInterface*;
		CORE_API auto LoadModuleChecked(const FName& InModuleName) -> IModuleInterface&;
		CORE_API auto IsModuleLoaded(const FName& InModuleName) -> bool;
		// Only the control thread may query an instance during startup.
		CORE_API auto GetModule(const FName& InModuleName) -> IModuleInterface*;
		// Shutdown destroys the instance, keeps code mapped and prevents reloading.
		// Runtime unload requires dynamic-reload support and a safe point.
		CORE_API auto UnloadModule(const FName& InModuleName, bool bIsShutdown = false,
			bool bAllowUnloadCode = true) -> bool;
		CORE_API auto StartProcessingNewlyLoadedObjects() -> void;
		CORE_API auto SetProcessLoadedObjectsCallback(std::function<void()> Callback) -> void;
		CORE_API auto UnloadModulesAtShutdown() -> void;

	private:
		FModuleManager();
		auto IsControlThread() const -> bool;
		auto FindOrAddModule(const FName& Name, const std::string* FileName = nullptr) -> FModuleInfoPtr;

		auto IsProcessModule(const FName& Name) const -> bool;

		std::mutex ModuleMapMutex;
		// Before freeze lookup is unrestricted. Empty paths use ordinary module lookup.
		std::optional<std::unordered_map<FName, std::string>> ModulePaths;
		uint32 ControlThreadId = 0;
		bool bCanProcessNewlyLoadedObjects = false;
		std::function<void()> ProcessLoadedObjectsCallback;
		// Keep the map last so module instances are destroyed before the mutex and
		// callbacks they may consult during process-exit teardown.
		FModuleMap Modules;
	};
}

// clang-format off
#define IMPLEMENT_MODULE(ModuleImplClass, ModuleName) \
	extern "C" DLLEXPORT IModuleInterface* InitializeModule() \
	{ \
		return new ModuleImplClass(); \
	} \
// clang-format on
