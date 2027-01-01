#pragma once

#include "CoreMinimal.h"
#include "EditorToolbar.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"

namespace Durin::MainFrame
{
	inline auto MakeActionButton(EEditorIcon Icon, const std::string& Caption, std::function<void()> OnClick) -> std::shared_ptr<MButton>
	{
		auto Content = MNew<MHorizontalBox>({});
		Content->AddSlot({.Content = MNew<MEditorIcon>({.Icon = Icon}),
			.Layout = {.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Center}});
		Content->AddSlot({.Content = MNew<MLabel>({.Text = Caption}), .Layout = {.Vertical = EMonaAlign::Center}});
		auto Button = MNew<MButton>({.OnClick = std::move(OnClick), .Content = Content,
			.Layout = {.Padding = {12, 5, 12, 5}, .Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center}});
		Button->SetName(FName(Caption));
		return Button;
	}
}
