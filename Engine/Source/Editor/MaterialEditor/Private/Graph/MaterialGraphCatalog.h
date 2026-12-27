#pragma once

#include "CoreMinimal.h"
#include "MaterialGraphOperations.h"

namespace Durin::MaterialEditor
{
	auto RankCreationActions(std::span<const FMaterialGraphCreationAction> Actions, std::string_view Query,
		std::span<const std::string> Recent, size_t& RecentCount) -> std::vector<size_t>;
	MATERIALEDITOR_API auto EnumerateCatalog()
		-> std::vector<FMaterialGraphCatalogEntry>;
	auto DefaultNodePresentation(const FMaterialGraphNodeDescriptor& Node, size_t Ordinal) -> FMaterialGraphNodePresentation;
	MATERIALEDITOR_API auto SearchCatalog(
		std::string_view Query,
		std::optional<EMaterialProgramValueType> SourceType = std::nullopt)
		-> std::vector<FMaterialGraphCatalogEntry>;
	MATERIALEDITOR_API auto SearchCatalog(
		std::span<const FMaterialGraphCatalogEntry> Catalog,
		std::string_view Query,
		std::optional<EMaterialProgramValueType> SourceType = std::nullopt)
		-> std::vector<FMaterialGraphCatalogEntry>;
	MATERIALEDITOR_API auto SearchCatalogIndices(
		std::span<const FMaterialGraphCatalogEntry> Catalog,
		std::string_view Query,
		std::optional<EMaterialProgramValueType> SourceType = std::nullopt)
		-> std::vector<size_t>;
}
