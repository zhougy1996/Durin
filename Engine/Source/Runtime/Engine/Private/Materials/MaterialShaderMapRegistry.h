#pragma once

#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	// The same lock protects ID lookup and the manager's consumer transactions.
	struct FMaterialShaderMapRegistry
	{
		struct FEntry
		{
			std::weak_ptr<const FMaterialShaderMap> Resident;
			uint64 CompilingId = 0;

			auto Publish(std::shared_ptr<const FMaterialShaderMap> Map) -> std::shared_ptr<const FMaterialShaderMap>;
		};

		static std::mutex Mutex;
		static auto Find(FMaterialShaderMapId Id) -> FEntry*;
		static auto FindOrAdd(FMaterialShaderMapId Id) -> FEntry&;

		static auto RegisterCooked(std::shared_ptr<const FMaterialShaderMap> Map) -> std::shared_ptr<const FMaterialShaderMap>;
		static auto Clear() -> void;
	};
}
