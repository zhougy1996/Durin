#include "Application/MonaUser.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto FMonaUser::ToolTipInput(FMonaWidgetRoot& Root, const FMonaInput& Event) -> void
	{
		switch (Event.Type)
		{
		case EMonaInput::Down: Root.Pointer().PressedButtons |= 1; break;
		case EMonaInput::Up: Root.Pointer().PressedButtons &= ~1; break;
		case EMonaInput::ContextMenu: Root.Pointer().PressedButtons |= 2; break;
		case EMonaInput::RightUp: Root.Pointer().PressedButtons &= ~2; break;
		case EMonaInput::MiddleDown: Root.Pointer().PressedButtons |= 4; break;
		case EMonaInput::MiddleUp: Root.Pointer().PressedButtons &= ~4; break;
		case EMonaInput::Move:
			if (!Root.Pointer().PressedButtons && !Root.Session.IsDragDropping() && !Root.Menus.GetOwner() && !Root.GetCapture() && !Event.bPointerOccluded)
			{
				if (TipOwner != &Root)
				{
					ClearToolTip();
					Root.bRefreshHover = true;
					TipOwner = &Root;
				}
				return;
			}
			break;
		default: break;
		}
		ClearToolTip();
	}
}
