#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Framework/RetainedWorkspace.h"
#include "Widgets/MControls.h"

namespace Durin
{
	// Keep secondary actions and status on the left, with Cancel and the primary action on the right.
	DURINED_API auto AddDialogFooter(MVerticalBox& Form, const std::shared_ptr<MButton>& Cancel,
		const std::shared_ptr<MButton>& Primary = {}, const std::shared_ptr<MWidget>& Leading = {}) -> void;

	class MWorkspaceDialogForm final : public MVerticalBox
	{
	public:
		enum class EKind { Info, Warning, Edit, Search };
		DURINED_API static auto Create(const std::shared_ptr<FWorkspaceDialog>& Owner, float Width, float Height,
			EKind Kind = EKind::Info) -> std::shared_ptr<MWorkspaceDialogForm>;

		// Set InitialFocus before adding actions to focus an input. Otherwise Cancel is the safe default.
		DURINED_API auto AddActions(const std::shared_ptr<MButton>& Primary = {},
			const std::shared_ptr<MWidget>& Leading = {}) -> void;

	private:
		std::weak_ptr<FWorkspaceDialog> Dialog;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (!Event.IsCancel()) return {};
			if (auto Owner = Dialog.lock()) Owner->bCancelled = true;
			return {true};
		}
	};
}
