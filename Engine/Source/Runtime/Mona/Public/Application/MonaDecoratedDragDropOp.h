#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Fonts/MonaTextMetrics.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	// A windowless decorator. Targets may supply feedback for the current drag-over only.
	class FMonaDecoratedDragDropOp : public FMonaDragDropOperation
	{
	public:
		explicit FMonaDecoratedDragDropOp(std::string Label) : DefaultText(std::move(Label)) {}
		auto SetToolTip(std::string Text) -> void { PendingText = std::move(Text); }
		// A rejecting child may still bubble to an accepting ancestor.
		auto SetRejection(std::string Text) -> void { if (Rejection.empty()) Rejection = std::move(Text); }
		auto GetToolTip() const -> const std::string& { return Feedback.empty() ? DefaultText : Feedback; }
		std::function<void()> OnFinished;
		auto OnDrop(EMonaDropResult, const FMonaPointerEvent&) -> void override
		{
			if (auto Finish = std::exchange(OnFinished, {})) Finish();
		}
		MONA_API auto OnDragged(const FMonaGeometry& Geometry, const FMonaPointerEvent& Pointer, bool Handled) -> void override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FVector2f Position, FMonaRect Clip) const -> void override;

	private:
		std::string DefaultText, PendingText, Rejection, Feedback;
		float Scale = 1;
		mutable Mona::FShapedGlyphSequencePtr Layout;
	};
}
