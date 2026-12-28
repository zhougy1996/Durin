#pragma once

#include "CoreMinimal.h"
#include "MaterialGraphOperations.h"

namespace Durin::MaterialEditor
{
	auto RankCreationActions(std::span<const FMaterialGraphCreationAction> Actions, std::string_view Query,
		std::span<const std::string> Recent, size_t& RecentCount) -> std::vector<size_t>;
	auto DefaultNodePresentation(const FMaterialGraphNodeDescriptor& Node, size_t Ordinal) -> FMaterialGraphNodePresentation;
}
