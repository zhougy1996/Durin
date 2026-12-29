#pragma once

#include "Application/MonaHeadlessApplication.h"
#include "CoreMinimal.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin::Tests
{
	// Drive the same detection and cross-root transfer as a native desktop drag.
	class FMonaTestDrag
	{
		class MSource final : public MWidget
		{
		public:
			std::shared_ptr<FMonaDragDropOperation> Operation;
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bDetectDrag = true};
				if (Event.Type == EMonaInput::DragDetected) return {.bHandled = true, .DragDrop = std::move(Operation)};
				return {};
			}
		};

		FMonaHeadlessApplication Session;
	public:
		FMonaWidgetRoot Destination{Session};

		auto Start(std::shared_ptr<FMonaDragDropOperation> Operation, FMonaInputId Id = {}) -> bool
		{
			FMonaWidgetRoot Source{Session};
			auto Widget = std::make_shared<MSource>();
			Widget->Operation = std::move(Operation);
			Source.SetSurface({40, 20}, 1);
			Source.SetContent(Widget);
			Source.Update();
			Source.DispatchInput(Id, FMonaPointerEvent{EMonaInput::Down, {4, 4}});
			const FMonaInput Move{.Type = EMonaInput::Move, .Position = {16, 4}, .Id = Id};
			Source.Dispatch(Move);
			return Source.TransferDragTo(Destination, Move);
		}
	};
}
