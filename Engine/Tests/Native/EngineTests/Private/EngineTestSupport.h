#pragma once

#include "NativeAssetRuntimeTestSupport.h"
#include "Tasks/TaskScheduler.h"

#include "CoreMinimal.h"

#include "NativeAssetTestSupport.h"

#include "Asset/PackageSerialization.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "CoreGlobals.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/Name.h"
#include "Modules/ModuleTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "World/WorldServiceTestSupport.h"

inline auto InitializeDObjectSystem() -> void
{
	// Registration is permanent, but a previous fixture may have stopped its workers.
	// Respect manually configured schedulers. The runner joins the legacy default.
	if (!Durin::IsTaskSchedulerRunning() && !Durin::InitializeTaskScheduler(2))
		throw std::runtime_error("Could not start the Engine test scheduler.");

	static const bool bInitialized = []() {
		Durin::Testing::InitializeAssetSystemForTests();
		RegisterWorldServicesForTests();
		return true;
	}();
	(void)bInitialized;
}

// Runtime fixture cleanup uses only the package removal primitives.
inline auto DeleteAssetClosureForTest(std::initializer_list<Durin::FPackagePath> Paths)
	-> std::expected<void, Durin::UnifiedError::FError>
{
	return Durin::Testing::RemoveAssetPackagesForTests(std::span{Paths.begin(), Paths.size()});
}
