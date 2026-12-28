#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	enum class EEditorDecision { Cancel, Primary, Secondary };

	// Cancel is the default for Escape, native close, shutdown and unavailable presentation.
	DURINED_API auto ShowEditorDecision(std::string Title, std::string Message,
		std::string Primary, std::string Secondary) -> EEditorDecision;
}
