#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Materials/MaterialParameters.h"

namespace Durin
{
	struct FMaterialInputIndex;
	struct FUniformExpressionSet;

	// Indexed by the declarations of one admitted program. Missing textures use slot fallbacks.
	struct FMaterialUniformInputs
	{
		using FLanes = std::array<float, 4>;
		FMaterialUniformInputs() = default;
		ENGINE_API explicit FMaterialUniformInputs(std::shared_ptr<const FUniformExpressionSet> Program);
		ENGINE_API auto SetParameter(const FMaterialInputIndex& Input, const FMaterialParameterValue& Value) -> bool;
		auto IsCompleteFor(const FUniformExpressionSet& Expressions) const -> bool
		{
			return Program.get() == &Expressions && Missing == 0;
		}
		auto GetNumeric() const -> const std::vector<FLanes>& { return Numeric; }
		auto GetTextures() const -> const std::vector<std::optional<FMaterialTextureValue>>& { return Textures; }
	private:
		std::shared_ptr<const FUniformExpressionSet> Program;
		std::vector<FLanes> Numeric;
		std::vector<std::optional<FMaterialTextureValue>> Textures;
		size_t Missing = 0;
	};
}
