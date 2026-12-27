#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Misc/FeedbackContext.h"

namespace Durin
{
	// Inline startup and import content; returns Cancel. Hide elapsed time for projections without timing data.
	DURINED_API auto DrawSlowTaskProgress(const FSlowTaskSnapshot& Task, bool bShowCancel = false, bool bShowElapsed = true) -> bool;

	class MWindow;
	class MWidget;
	class MSlowTaskProgress;

	// An owner-driven modal. The task stays on its original thread and owns cancellation.
	class FSlowTaskDialogPresenter
	{
	public:
		using FMount = std::function<bool(const std::shared_ptr<MWindow>&, const std::shared_ptr<MWidget>&)>;
		explicit FSlowTaskDialogPresenter(FMount InMount = {}) : Mount(std::move(InMount)) {}
		DURINED_API ~FSlowTaskDialogPresenter();
		FSlowTaskDialogPresenter(const FSlowTaskDialogPresenter&) = delete;
		auto operator=(const FSlowTaskDialogPresenter&) -> FSlowTaskDialogPresenter& = delete;

		DURINED_API auto Tick(FFeedbackContext& Context) -> bool;
		// A projected task has no context. Its owner consumes the returned cancel request.
		DURINED_API auto Tick(const std::optional<FSlowTaskSnapshot>& Task) -> bool;
		// Call between bounded steps of synchronous editor work, outside native dispatch.
		DURINED_API auto TickBlocking(FFeedbackContext& Context) -> void;
		DURINED_API auto Close() -> void;

	private:
		auto Update(const std::optional<FSlowTaskSnapshot>& Task, const FFeedbackContext* Context) -> bool;
		FMount Mount;
		std::shared_ptr<MWindow> Window;
		std::shared_ptr<MSlowTaskProgress> View;
		const FFeedbackContext* Owner = nullptr;
		double NextRefresh = 0;
	};
}
