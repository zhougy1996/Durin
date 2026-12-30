#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"

#include "MaterialGraphPresentation.gen.h"

namespace Durin
{
	inline constexpr uint32 CurrentMaterialGraphPresentationSchemaVersion = 2;
	inline constexpr int32 MaterialGraphPresentationCoordinateLimit = 1024 * 1024;

	// Stores one package-persisted editor position for a live material-program node.
	DSTRUCT()
	struct FMaterialGraphNodePresentation
	{
		GENERATED_BODY()

		DPROPERTY()
		FGuid NodeId;

		DPROPERTY()
		int32 X = 0;

		DPROPERTY()
		int32 Y = 0;

		DPROPERTY()
		std::string DisplayName;

		auto operator==(const FMaterialGraphNodePresentation&) const -> bool = default;
	};

	// Owns shared authored graph presentation without participating in shader semantics.
	DSTRUCT()
	struct FMaterialGraphPresentation
	{
		GENERATED_BODY()

		DPROPERTY()
		uint32 SchemaVersion = CurrentMaterialGraphPresentationSchemaVersion;

		DPROPERTY()
		std::vector<FMaterialGraphNodePresentation> Nodes;

		auto operator==(const FMaterialGraphPresentation&) const -> bool = default;
	};

#if DURIN_WITH_EDITOR
	ENGINE_API auto SanitizeMaterialGraphPresentation(
		const FMaterialGraphPresentation& Presentation,
		std::span<const FGuid> ExpressionIds) -> FMaterialGraphPresentation;
#endif
}
