#pragma once

#include "CoreMinimal.h"

namespace Durin::LevelEditor
{
	class FLevelEditorSelectionSet;

	class ILevelEditor
	{
	public:
		virtual ~ILevelEditor() = default;
		// The selection is available while the level workspace is open.
		virtual auto GetSelectionSet() const -> const FLevelEditorSelectionSet* = 0;
	};
}
