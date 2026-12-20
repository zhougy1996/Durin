#include "Modules/ModuleTestSupport.h"

#include "Modules/ModuleStartupScope.h"

namespace Durin
{
	FModuleTestHarness::FModuleTestHarness(FName InModuleName)
		: ModuleName(InModuleName)
	{
	}

	FModuleTestHarness::~FModuleTestHarness()
	{
		check(StartedModule == nullptr);
	}

	auto FModuleTestHarness::Start(IModuleInterface& Module) -> void
	{
		require(StartedModule == nullptr);
		Detail::StartModule(ModuleName, Module);
		StartedModule = &Module;
	}

	auto FModuleTestHarness::Shutdown() -> void
	{
		require(StartedModule != nullptr);
		StartedModule->ShutdownModule();
		require(!IsModularFeatureDispatching());
		StartedModule = nullptr;
	}

	auto FModuleTestHarness::InstallStartedModule(
		FName ModuleName,
		std::unique_ptr<IModuleInterface> Module) -> IModuleInterface*
	{
		if (!Module) return nullptr;
		auto& Manager = FModuleManager::Get();
		Manager.AddModule(ModuleName, "<core-test-module>");
		auto ModuleInfo = Manager.FindModule(ModuleName);
		if (!ModuleInfo) return nullptr;
		const EModuleState State = ModuleInfo->State.load();
		if (State != EModuleState::Registered && State != EModuleState::Unloaded) return nullptr;
		ModuleInfo->State = EModuleState::Loading;
		ModuleInfo->Module = std::move(Module);
		Detail::StartModule(*ModuleInfo);
		return ModuleInfo->Module.get();
	}
}
