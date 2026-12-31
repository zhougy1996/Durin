#pragma once

#include "CoreMinimal.h"
#include "Widgets/MControls.h"
#include "Widgets/MTreeExpander.h"

namespace Durin
{
	// A reusable single-column tree row. The host binds a label and an icon pair
	// whenever a virtualized row is assigned to a new item.
	class MIconTreeRow final : public MTableRow
	{
	public:
		using FIconRole = FMonaIconStyle FMonaStyles::*;

		struct FArguments { float Indent = 16; };
		auto Construct(FArguments Args) -> void
		{
			SetStyleRole(&FMonaStyles::TreeRow);
			auto Text = MNew<MSizeBox>({.Width = {.Override = 42}, .Content = Label, .Layout = {.Vertical = EMonaAlign::Center}});
			auto Line = MNew<MHorizontalBox>({.Slots = {
				{MNew<MTreeExpander>({.Indent = Args.Indent, .Guides = true}),
					{.Rule = EMonaSizeRule::StretchContent, .Grow = 0, .Limits = {.Min = 16}}},
				{Image, {}, {.Padding = {.Left = 2, .Right = 6}, .Vertical = EMonaAlign::Center}},
				{Text, {.Rule = EMonaSizeRule::StretchContent, .Shrink = 0}}
			}});
			require(SetContent(Line, {.Padding = {8, 0, 8, 0}}));
		}

		auto Bind(std::string Text, FIconRole Icon, bool Emphasize = false) -> void
		{
			Label->SetStyleRole(Emphasize ? &FMonaStyles::Heading : &FMonaStyles::Label);
			Label->SetText(std::move(Text));
			Role = Icon;
			Image->SetCollapsed(!Role);
			RefreshIcon();
		}

	private:
		std::shared_ptr<MImage> Image = MNew<MImage>({});
		std::shared_ptr<MEllipsisLabel> Label = MNew<MEllipsisLabel>({.Text = ""});
		FIconRole Role = nullptr;
		bool Expanded = false;
		auto RefreshIcon() -> void
		{
			if (!Role) return;
			const auto& Icon = FMonaStyleSet::Resolve(GetStyleSet()).*Role;
			Image->SetBrush(Expanded ? Icon.Alternate : Icon.Normal);
		}
		auto OnStyleChanged() -> void override
		{
			MTableRow::OnStyleChanged();
			RefreshIcon();
		}
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			const auto Tree = std::dynamic_pointer_cast<MTreeViewBase>(GetOwnerList());
			const auto Index = GetIndexInList();
			const bool Open = Tree && Index && Tree->IsExpandedAt(*Index);
			if (Expanded == Open) return;
			Expanded = Open;
			RefreshIcon();
		}
	};
}
