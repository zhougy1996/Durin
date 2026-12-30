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
			auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				return FMonaReply::Handled().CaptureMouse(shared_from_this()).DetectDrag(shared_from_this(), EMouseButton::Left);
			}

			auto OnDragDetected(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				return FMonaReply::Handled().BeginDragDrop(std::move(Operation));
			}

			auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				if (!HasCapture()) return FMonaReply::Unhandled();
				return FMonaReply::Handled().ReleaseMouseCapture();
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
			Source.Dispatch({.Type = EMonaInput::Down, .Position = {4, 4}, .Id = Id});
			const FMonaInput Move{.Type = EMonaInput::Move, .Position = {16, 4}, .Id = Id};
			Source.Dispatch(Move);
			return Source.TransferDragTo(Destination, Move);
		}
	};
}
