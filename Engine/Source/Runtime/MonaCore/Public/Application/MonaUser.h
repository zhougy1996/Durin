#pragma once

#include "CoreMinimal.h"
#include "Widgets/MonaWidgetPath.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class FMonaUser
	{
		friend class MWidget;
		friend class FMonaWidgetRoot;
		friend class FMenuStack;
		friend class FMonaApplicationBase;
		friend struct FMonaEventRouter;
		FWeakWidgetPath Focus;
		uint64 FocusVersion = 0;
		EMonaFocusCause FocusCause = EMonaFocusCause::Direct;
		auto ChangeFocus(FMonaWidgetRoot& Root, std::shared_ptr<MWidget> Next, EMonaFocusCause Cause,
			EMonaInputSource Source = EMonaInputSource::Direct) -> bool;
		auto FocusRoot() const -> FMonaWidgetRoot*
		{
			auto Target = Focus.Leaf();
			return Target ? Target->Root : nullptr;
		}

		// Never retain a row across recycling.
		struct FClick
		{
			std::weak_ptr<MWidget> Target;
			FVector2d Position{};
			double Time = 0;
			bool Released = false;
		};
		struct FSurfaceSample
		{
			FWeakWidgetPath Hover;
			FClick Click;
			struct FContextPress
			{
				std::weak_ptr<MWidget> Target;
				FVector2f Origin{};
				EKeyModFlags Mods = EKeyModFlags::None;
			} ContextPress;
			struct FDragDetection
			{
				FMonaWidgetAttachment Target;
				FVector2f Origin;
				EMouseButton Button;
			};
			std::optional<FDragDetection> DragDetection;
			std::optional<FVector2f> PointerPixels;
			uint8 PressedButtons = 0;
			EKeyModFlags Mods = EKeyModFlags::None;
			bool bSyntheticMove = false;
		};
		struct FPointerState
		{
			FWeakWidgetPath Capture;
			uint64 CaptureVersion = 0;
			std::map<const FMonaWidgetRoot*, FSurfaceSample> Samples;
			auto SetCapture(FMonaWidgetRoot& Surface, const FWidgetPath& Path) -> bool;
			auto CaptureRoot() const -> FMonaWidgetRoot*
			{
				auto Target = Capture.Leaf();
				return Target ? Target->Root : nullptr;
			}
		};
		std::map<FMonaInputId, FPointerState> Pointers;
		auto CaptureVersion(FMonaInputId Id) const -> uint64
		{
			auto It = Pointers.find(Id);
			return It == Pointers.end() ? 0 : It->second.CaptureVersion;
		}
		struct FDragState
		{
			FMonaDragDropEvent Event;
			EMouseButton Button{};
			FMonaWidgetRoot* Surface = nullptr;
			FWeakWidgetPath Path;
			std::weak_ptr<MWidget> Handler;
		} Drag;
		FMonaWidgetRoot* TipOwner = nullptr;
		std::weak_ptr<MWidget> ToolTipTarget;
		uint64 ToolTipGeneration = 0;
		auto ToolTipInput(FMonaWidgetRoot& Root, const FMonaInput& Event) -> void;
		auto ClearToolTip() -> void
		{
			ToolTipTarget.reset();
			TipOwner = nullptr;
			++ToolTipGeneration;
		}
	};
}
