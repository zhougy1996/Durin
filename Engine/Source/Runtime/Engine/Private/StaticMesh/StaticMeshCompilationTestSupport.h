#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"

#if DURIN_WITH_EDITOR && DURIN_WITH_EDITORONLY_DATA
namespace Durin::DerivedData
{
	class ICacheBackend;
}
namespace Durin::AssetPrivate
{
	// Call only after all mesh owner requests retire. Null restores production.
	ENGINE_API auto SetStaticMeshAsyncCacheForTests(std::shared_ptr<DerivedData::ICacheBackend> Cache) -> void;
} // namespace Durin::AssetPrivate
#endif

namespace Durin::AssetPrivate
{
	struct FStaticMeshCompilationTestHooks
	{
		std::function<void()> BeforeBuild;
		std::function<void()> AfterBuild;
		// The result is stored, but the DDC callback has not retired yet.
		std::function<void()> AfterDerivedData;
	};
	ENGINE_API auto SetStaticMeshCompilationHooksForTests(FStaticMeshCompilationTestHooks Hooks) -> void;
}
