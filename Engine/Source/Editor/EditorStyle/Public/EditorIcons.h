#pragma once

#include "CoreMinimal.h"
#include "EditorStyleAPI.h"
#include "Styling/MonaBrush.h"

namespace Durin
{
	enum class EEditorIcon
	{
#define EDITOR_ICON(Name, ...) Name,
#include "EditorIcons.inl"
#undef EDITOR_ICON
		Count
	};

	EDITORSTYLE_API auto EditorIcon(EEditorIcon Id, uint32 Tint = 0xffffffff) -> FMonaBrush;
}
