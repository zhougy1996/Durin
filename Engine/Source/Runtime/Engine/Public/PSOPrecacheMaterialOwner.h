#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"

namespace Durin
{
	class FMaterialPSOPrecacheRequestID;

	// GameThread owner. Invalidates only its observations, preserving shared work.
	class FMaterialPSOPrecacheOwner
	{
	public:
		ENGINE_API FMaterialPSOPrecacheOwner();
		ENGINE_API ~FMaterialPSOPrecacheOwner();
		FMaterialPSOPrecacheOwner(const FMaterialPSOPrecacheOwner&) = delete;
		auto operator=(const FMaterialPSOPrecacheOwner&) -> FMaterialPSOPrecacheOwner& = delete;
		ENGINE_API auto Observe(const FMaterialPSOPrecacheRequestID& Request) -> FMaterialPSOPrecacheRequestID;
		ENGINE_API auto Invalidate() -> void;
	private:
		struct FState;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
