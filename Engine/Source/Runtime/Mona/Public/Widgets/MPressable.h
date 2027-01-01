#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MBorder.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MPressable : public MBorder
	{
	protected:
		using MBorder::MBorder;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto IsPressed() const -> bool override { return bPressed; }
		virtual auto Activate(EMonaInputSource Source) -> void = 0;
		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			return OnMouseButtonDown(Geometry, Event);
		}

		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override;
		MONA_API auto OnFocusLost(const FMonaFocusEvent& Event) -> void override;
		auto CancelPress() -> void;

	private:
		bool bPressed = false;
	};
}
