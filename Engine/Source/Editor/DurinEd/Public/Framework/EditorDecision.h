#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class MWindow;
	class MWidget;
	enum class EEditorDecision { Cancel, Primary, Secondary };

	// Cancel is the default for Escape, native close, shutdown and unavailable presentation.
	DURINED_API auto ShowEditorDecision(std::string Title, std::string Message,
		std::string Primary, std::string Secondary,
		const std::function<bool(const std::shared_ptr<MWindow>&, const std::shared_ptr<MWidget>&)>& Mount = {})
		-> EEditorDecision;
}
