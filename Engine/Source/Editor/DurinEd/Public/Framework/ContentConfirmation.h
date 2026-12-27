#pragma once

#include "Framework/RetainedWorkspace.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class MWindow;
	class FContentConfirmation final
	{
	public:
		struct FPrompt final : FWorkspaceDialog
		{
			bool bAccepted = false;
		};

		enum class EAction { Reload, Delete };
		using FPresenter = std::function<bool(const std::shared_ptr<FPrompt>&)>;

		// Only the window presenter lives for the editor lifetime. Every decision is synchronous.
		DURINED_API explicit FContentConfirmation(FPresenter Present);
		DURINED_API ~FContentConfirmation();
		FContentConfirmation(const FContentConfirmation&) = delete;
		auto operator=(const FContentConfirmation&) -> FContentConfirmation& = delete;

		DURINED_API static auto Confirm(EAction Action, std::vector<std::string> Details) -> bool;
		DURINED_API static auto ShowModal(const std::shared_ptr<FPrompt>& Prompt, const std::shared_ptr<MWindow>& Window) -> bool;
	};
}
