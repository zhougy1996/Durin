#pragma once

#include "CoreMinimal.h"
#include "EditorToolbar.h"
#include "Widgets/MControls.h"

namespace Durin::MainFrame
{
	inline auto MakeActionButton(EEditorIcon Icon, const std::string& Caption, std::function<void()> OnClick) -> std::shared_ptr<MButton>
	{
		auto Content = std::make_shared<MHorizontalBox>();
		Content->AddChild(std::make_shared<MEditorIcon>(Icon), {},
			{.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Center});
		Content->AddChild(std::make_shared<MLabel>(Caption), {}, {.Vertical = EMonaAlign::Center});
		auto Button = MNew<MButton>({.OnClick = std::move(OnClick), .Content = Content,
			.Layout = {.Padding = {12, 5, 12, 5}, .Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center}});
		Button->SetName(FName(Caption));
		return Button;
	}
}
