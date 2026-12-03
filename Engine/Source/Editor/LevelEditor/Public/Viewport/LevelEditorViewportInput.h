#pragma once

#include "CoreMinimal.h"
#include "Input/InputCoreTypes.h"

namespace Durin::LevelEditor
{
	// Captures one frame of normalized viewport navigation and gizmo input.
	struct FLevelEditorViewportInput
	{
		float DeltaSeconds = 0.0f;
		FVector2f MouseDelta{0.0f};
		float MouseWheel = 0.0f;
		bool bHovered = false;
		bool bFocused = false;
		bool bWantTextInput = false;
		bool bAlt = false;
		bool bShift = false;
		bool bCtrl = false;
		bool bSuper = false;
		bool bLeftMouseDown = false;
		bool bMiddleMouseDown = false;
		bool bRightMouseDown = false;
		bool bLeftMousePressed = false;
		bool bLeftMouseDoubleClicked = false;
		bool bMiddleMousePressed = false;
		bool bRightMousePressed = false;
		bool bMoveForward = false;
		bool bMoveBackward = false;
		bool bMoveLeft = false;
		bool bMoveRight = false;
		bool bMoveDown = false;
		bool bMoveUp = false;
		bool bFocusSelection = false;
		bool bRequestSelection = false;
		bool bCancel = false;
		std::vector<EKey> PressedKeys;
		FVector2f MousePosition{0.0f};
		FVector2f ViewportSize{0.0f};

		auto GetKeyModifiers() const -> EKeyModFlags
		{
			EKeyModFlags Mods = EKeyModFlags::None;
			if (bCtrl) Mods |= EKeyModFlags::Control;
			if (bShift) Mods |= EKeyModFlags::Shift;
			if (bAlt) Mods |= EKeyModFlags::Alt;
			if (bSuper) Mods |= EKeyModFlags::Super;
			return Mods;
		}
	};
}
