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
		struct FArguments
		{
			std::shared_ptr<FWorkspaceDialog> Owner;
			float Width, Height;
			EKind Kind = EKind::Info;
		};
		DURINED_API auto Construct(FArguments Args) -> void;

		// Set InitialFocus before adding actions to focus an input. Otherwise Cancel is the safe default.
		DURINED_API auto AddActions(const std::shared_ptr<MButton>& Primary = {},
			const std::shared_ptr<MWidget>& Leading = {}) -> void;

	private:
		std::weak_ptr<FWorkspaceDialog> Dialog;
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (!Event.IsCancel()) return FMonaReply::Unhandled();
			if (auto Owner = Dialog.lock()) Owner->bCancelled = true;
			return FMonaReply::Handled();
		}
	};
}
