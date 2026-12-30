#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Misc/Guid.h"

namespace Durin
{
	inline constexpr uint32 MaterialProgramMaxDiagnosticCount = 64;

	struct FMaterialProgramDiagnostic
	{
#if DURIN_WITH_EDITOR
		FGuid NodeId;
#endif
		std::string Message;
#if DURIN_WITH_EDITOR
		std::string FunctionAssetPath;
		FGuid AttributeID;
#endif

		auto operator==(const FMaterialProgramDiagnostic&) const -> bool = default;
	};

	// Bounded presentation text assembled from compiler messages.
	ENGINE_API auto FormatMaterialProgramDiagnostics(
		std::span<const FMaterialProgramDiagnostic> Diagnostics, std::string_view Fallback = {}) -> std::string;

	struct FMaterialProgramValidationResult
	{
		bool bSucceeded = false;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;

		explicit operator bool() const { return bSucceeded; }
	};
}
